"""The Even out song volume menu, measuring, and commands from another start of Wasabi, in the real window.
Usage: ui_commands_test.py <test build of Wasabi.exe>

As ui_test.py, whose helpers it uses: a hidden desktop, no global hotkeys, no microphone. Sound is played at volume 5,
where the tones are too quiet to hear, and read back from Windows' own meter of this process. Second starts of the
program use WASABI_TEST_INSTANCE, a single-instance name of the test's own, so they can only find the test copy.
--record is only ever given to the stand-in build (see ui_flac_test.py); without a fresh one those tests are skipped.
"""
import array
import contextlib
import ctypes
import math
import os
import re
import struct
import subprocess
import sys
import time
import unittest
import wave
from ctypes import wintypes

import drive
import ui_test
from drive import Failed, user32
from ui_options_test import Accessible, Menu, menu_of, peak, said, silence
from ui_test import RATE, SPEAKER_LIMIT, WindowTest

WM_COPYDATA, WM_HOTKEY, HOTKEY_NEXT = 0x4A, 0x312, 5
WM_CLOSE, WM_COMMAND, WM_TIMER, T_MESSAGE, VK_DELETE, IDNO = 0x10, 0x111, 0x113, 2, 0x2E, 7
COMMANDS, FILES = 0x31435257, 0x31465257
VOLUME, PREVIOUS, NEXT, PLAY, PAUSE, STOP, RECORD, STOP_RECORDING, SLEEP, SHOW = range(10)
SUBMENU = "Even out song volume"
MEASURE, STOP_MEASURING = "Measure new songs", "Stop measuring songs"
OFF = "Off: play songs as they are"
TRACK = "Same volume for every song (best for mixed songs)"
ALBUM = "Same volume for every album (keeps its quiet songs quiet)"
LEVELLER = "Within a song: quiet parts louder, loud parts softer"
CHOSE_OFF = "Songs play at their own volume"
CHOSE_TRACK = "Songs now play at about the same volume"
CHOSE_ALBUM = "Albums now play at about the same volume"
EVENED = "Songs evened out. Turn VOL up if it is too quiet"
NOW_CHOOSE = "Songs measured. Now choose Even out song volume in the menu"
READING = "Still reading the files. Try again in a moment"
STARTED = "Measuring songs\u2026"
CHOSE_FIRST = "Measuring songs first, then evening them out"
CHOSE_READING = "Reading the files first, then measuring"
NEXT_ONE = "Songs evened out from the next one on"
LOCKED = "Measuring is locked while recording"
CANNOT_SAVE = "Wasabi cannot save its settings. Changes are lost when you close it"
PROGRESS = r"(?:Measuring (\d+) of (\d+)|\b(\d+)/(\d+))"
QUIET = 5  # volume; the sound is this squared, in ten thousandths
NOT_MADE = "Not made into FLAC. Your recording is safe as a WAV file"
FAKE = None


class CopyData(ctypes.Structure):
    _fields_ = [("kind", ctypes.c_size_t), ("size", wintypes.DWORD), ("data", ctypes.c_void_p)]


def pack(*commands):
    return struct.pack("<i", len(commands)) + b"".join(struct.pack("<ii", *c) for c in commands)


def tone(path, level, seconds=60, album=None, gain=None, spike=None):
    """A stereo 441 Hz sine of this amplitude (1 is full scale); album: WAV's own INFO tag; gain: ReplayGain in ID3."""
    one = array.array("h")
    for i in range(100):  # 441 Hz: 100 frames a wave
        sample = round(level * 32767 * math.sin(2 * math.pi * i / 100))
        one.extend((sample, sample))
    data = one.tobytes() * (int(RATE * seconds) // 100)
    if spike:  # one loud sample at the very start: what the file's peak is
        data = struct.pack("<hh", round(spike * 32767), round(spike * 32767)) + data[4:]

    def chunk(name, body):
        return name + struct.pack("<I", len(body)) + body + b"\0" * (len(body) & 1)

    body = chunk(b"fmt ", struct.pack("<HHIIHH", 1, 2, RATE, RATE * 4, 4, 16)) + chunk(b"data", data)
    if album:
        body += chunk(b"LIST", b"INFO" + chunk(b"IPRD", album.encode() + b"\0"))
    if gain is not None:
        text = b"\0replaygain_track_gain\0" + f"{gain} dB".encode()
        frame = b"TXXX" + struct.pack(">I", len(text)) + b"\0\0" + text
        body += chunk(b"id3 ", b"ID3\3\0\0" + bytes((0, 0, len(frame) >> 7, len(frame) & 127)) + frame)
    with open(path, "wb") as f:
        f.write(b"RIFF" + struct.pack("<I", len(body) + 4) + b"WAVE" + body)


@contextlib.contextmanager
def held(path):
    """No other program can open this file while this lasts."""
    create = ctypes.windll.kernel32.CreateFileW
    create.restype = wintypes.HANDLE
    handle = create(path, 0x80000000, 0, None, 4, 0, None)  # GENERIC_READ, no sharing, OPEN_ALWAYS
    if handle == wintypes.HANDLE(-1).value:
        raise ctypes.WinError()
    open_still = [True]

    def release():
        if open_still.pop() if open_still else False:
            drive.kernel32.CloseHandle(handle)

    try:
        yield release
    finally:
        release()


def focused(app):
    """Whether Wasabi took the keyboard, as far as its own thread knows."""
    class Info(ctypes.Structure):
        _fields_ = [("size", wintypes.DWORD), ("flags", wintypes.DWORD), ("windows", wintypes.HWND * 6), ("caret", wintypes.RECT)]

    info = Info(size=ctypes.sizeof(Info))
    ctypes.windll.user32.GetGUIThreadInfo(user32.GetWindowThreadProcessId(app.window, None), ctypes.byref(info))
    return bool(info.windows[0] or info.windows[1])  # hwndActive, hwndFocus


class Commands(WindowTest):
    def send(self, app, *commands, raw=None, kind=COMMANDS):
        assert not any(c[0] == RECORD for c in commands) or ui_test.PROGRAM == FAKE, "--record to a real recorder"
        data = ctypes.create_string_buffer(raw if raw is not None else pack(*commands))
        message = CopyData(kind, len(data) - 1, ctypes.addressof(data))
        answer = app.send(WM_COPYDATA, 0, ctypes.addressof(message))
        app.send(0)  # and what was posted before this has been carried out
        time.sleep(0.05)
        app.send(0)
        return answer

    def settings(self, **more):
        self.box.write_settings(**more)
        if "volume" in more:  # write_settings always makes it 0
            saved = self.box.read_json() | {"volume": more["volume"]}
            with open(self.box.settings_file(), "w", encoding="utf-8") as f:
                __import__("json").dump(saved, f)

    def value(self, app, name):
        reader = Accessible(app.window)
        try:
            return reader.value(reader.find(name))
        finally:
            reader.close()

    def volume(self, app):
        return self.value(app, "Volume (the wheel works anywhere up here)")

    def settle(self, app):
        """As when the message's four seconds are over."""
        app.send(WM_TIMER, T_MESSAGE)

    def progress(self, app):
        """(the song that is measured, of how many) as the details line has it, else None."""
        found = re.search(PROGRESS, said(app))
        return found and tuple(int(n) for n in found.groups() if n)

    def lock_out(self, path):
        everyone = "*S-1-1-0"

        def rights(*arguments):
            subprocess.run(["icacls", path, *arguments], check=True, capture_output=True)

        rights("/deny", everyone + ":(WD)")  # no new files; only this test's own folder
        self.addCleanup(rights, "/remove:d", everyone)

    def box_texts(self, app, process):
        """The message box of this process: its window and every text on it."""
        box = app.wait(lambda: process.windows(), "a message box")[0]
        texts = []

        def look(child, _):
            text = ctypes.create_unicode_buffer(1000)
            user32.GetWindowTextW(child, text, 1000)
            texts.append(text.value)
            return True

        user32.EnumChildWindows(box, drive._WINDOWS_PROC(look), 0)
        return box, texts


class Tests(Commands):
    def playing(self, app, name):
        app.wait(lambda: app.title() == (f"{name} - Wasabi" if name else "Wasabi"), f"{name or 'nothing'} to play", SPEAKER_LIMIT)

    def paused(self, app):
        return "   at " in said(app)

    def test_01_the_player_commands(self):
        silence(self.box.path("a.wav"), 60)
        silence(self.box.path("b.wav"), 60)
        self.settings()
        app = self.open()
        self.assertEqual(self.send(app, (PLAY, 0)), 1)  # the selected row
        self.playing(app, "a")
        self.send(app, (PAUSE, 0))
        app.wait(lambda: self.paused(app), "to pause")
        self.send(app, (PAUSE, 0))
        self.assertTrue(self.paused(app), "--pause toggled")
        self.send(app, (PLAY, 0))
        app.wait(lambda: not self.paused(app), "to go on")
        self.send(app, (PLAY, 0))
        self.assertFalse(self.paused(app), "--play toggled")
        self.send(app, (NEXT, 0))
        self.playing(app, "b")
        self.send(app, (PREVIOUS, 0))
        self.playing(app, "a")
        self.send(app, (STOP, 0))
        self.playing(app, None)
        self.send(app, (STOP, 0))
        self.send(app, (PAUSE, 0))
        self.playing(app, None)
        self.send(app, (VOLUME, 37), (NEXT, 0))
        self.assertEqual(self.volume(app), "37%")
        self.playing(app, "b")
        self.send(app, (SLEEP, 1))
        self.assertEqual(said(app), "Sleep timer: stops in 1 minute")
        self.send(app, (SLEEP, 0))
        app.close()

    def test_02_damaged_messages_and_the_sleep_timer(self):
        silence(self.box.path("a.wav"), 60)
        self.box.env["WASABI_TEST_MINUTE_MS"] = "100"
        self.settings()
        app = self.open()
        good = pack((VOLUME, 40))
        for what, raw in (("cut short", good[:-1]), ("too long", good + b"\0"), ("no verb", pack((99, 0))),
                          ("a huge count", struct.pack("<i", 1 << 30)), ("volume 101", pack((VOLUME, 101))),
                          ("two that contradict", pack((PLAY, 0), (STOP, 0))), ("empty", b"")):
            self.assertEqual(self.send(app, raw=raw), 0, what)
        self.assertEqual(self.send(app, raw=good, kind=COMMANDS + 1), 0, "another marker")
        self.assertEqual(self.volume(app), "0%")
        self.send(app, (PLAY, 0))
        self.playing(app, "a")
        self.send(app, (SLEEP, 30))  # 3 s
        self.assertEqual(said(app), "Sleep timer: stops in 30 minutes")
        app.wait(lambda: said(app) == "Sleep timer stopped the music", "the time to be up", 30)
        self.playing(app, None)
        app.close()

    # ---- second starts

    def start(self, *arguments):
        process = drive._Process([self.box.program, *arguments], self.box.env, self.box.root)
        self.addCleanup(process.kill)
        return process

    def ends(self, *arguments):
        process = self.start(*arguments)
        try:
            return process.wait(20)
        except subprocess.TimeoutExpired:
            raise Failed(f"{arguments} did not end; it has {len(process.windows())} windows")

    def test_03_without_a_copy_open(self):
        silence(self.box.path("a.wav"), 60)
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}a"
        self.settings()
        for word in ("--pause", "--stop", "--next", "--previous", "--volume=5", "--sleep=5", "--stop-recording"):
            self.assertEqual(self.ends(word), 2, word)
        app = self.open()  # a plain start takes the keyboard, so that the check below means something
        app.wait(lambda: focused(app), "a plain start to take the keyboard", 5)
        app.close()
        app = self.open("--play")
        self.playing(app, "a")
        self.assertFalse(focused(app), "--play took the keyboard")
        app.close()
        app = self.open("--show")
        app.wait(lambda: focused(app), "--show to take the keyboard", 5)
        app.close()

    def test_04_with_a_copy_open(self):
        silence(self.box.path("a.wav"), 60)
        silence(self.box.path("b.wav"), 60)
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}b"
        self.settings()
        app = self.open()
        self.assertEqual(self.ends("--volume=40", "--next"), 0)
        app.wait(lambda: self.volume(app) == "40%", "the volume")
        self.playing(app, "a")
        app.send(WM_HOTKEY, 3)  # stop
        self.assertEqual(self.ends(self.box.path("b.wav"), "--pause"), 0)
        self.playing(app, "b")
        app.wait(lambda: self.paused(app), "--pause to act after its file has opened")
        user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
        user32.IsIconic.argtypes = [wintypes.HWND]
        user32.ShowWindow(app.window, 6)
        self.assertEqual(self.ends("--volume=41"), 0)
        app.wait(lambda: self.volume(app) == "41%", "the volume")
        self.assertTrue(user32.IsIconic(app.window), "a command without --show brought the window up")
        self.assertEqual(self.ends("--show"), 0)
        app.wait(lambda: not user32.IsIconic(app.window), "--show to bring the window up")

        wrong = self.start("--volume=50", "--pley")
        box, texts = self.box_texts(app, wrong)
        told = [x for x in texts if x.startswith('Wasabi does not know "--pley". Nothing was done.')]
        self.assertTrue(told and "--volume=" in told[0] and "--stop-recording" in told[0], texts)
        user32.PostMessageW(box, WM_CLOSE, 0, 0)
        self.assertEqual(wrong.wait(20), 1)
        self.assertEqual(self.volume(app), "41%", "part of a refused line was done")
        asked = self.start("--help")
        box, texts = self.box_texts(app, asked)
        self.assertTrue(any(x.startswith("Options:") and "--sleep=" in x for x in texts), texts)
        user32.PostMessageW(box, WM_CLOSE, 0, 0)
        self.assertEqual(asked.wait(20), 0)
        self.assertEqual(self.ends("--VOLUME=42"), 0)
        app.wait(lambda: self.volume(app) == "42%", "capitals to be taken")
        app.close()

    def test_05_a_data_folder_that_cannot_be_written(self):
        silence(self.box.path("a.wav"), 3)
        self.settings()
        self.lock_out(self.box.data)
        app = self.open()
        app.wait(lambda: said(app) == CANNOT_SAVE, "to be told")
        time.sleep(4.5)
        self.assertEqual(said(app), CANNOT_SAVE, "gone before it was seen")
        app.click(8, 60)
        self.assertNotIn("cannot save", said(app))
        Menu(app).choose(SUBMENU, MEASURE)
        app.wait(lambda: said(app) == "Songs measured, but only until you close Wasabi", "the end", 30)
        app.close()

    def test_06_commands_while_a_menu_a_dialog_or_a_rename_is_open(self):
        silence(self.box.path("a.wav"), 60)
        silence(self.box.path("b.wav"), 60)
        self.settings()
        app = self.open()
        menu = Menu(app)
        self.send(app, (VOLUME, 40), (PLAY, 0))
        self.playing(app, "a")
        menu.close()
        self.assertEqual(self.volume(app), "40%")
        user32.PostMessageW(app.window, 0x100, VK_DELETE, 0)  # posted: the question has a loop of its own
        box = app.wait(lambda: [w for w in app.process.windows() if w != app.window and self.kind(w) == "#32770"], "the question")[0]
        self.send(app, (VOLUME, 20), (NEXT, 0))
        self.playing(app, "b")
        user32.PostMessageW(box, WM_COMMAND, IDNO, 0)
        app.wait(lambda: box not in app.process.windows(), "the question to go")
        self.assertEqual(self.volume(app), "20%")
        self.assertTrue(os.path.exists(self.box.path("a.wav")))
        app.key(drive.VK_F2)
        edit = app.edit_box("b")  # the selected row
        self.assertTrue(edit, "no box to type in")
        self.send(app, (VOLUME, 25), (PREVIOUS, 0))
        self.playing(app, "a")
        app.set_text(edit, "renamed")
        app.key(drive.VK_RETURN, edit)
        self.assertTrue(os.path.exists(self.box.path("renamed.wav")), f"not renamed: {said(app)}")
        self.assertFalse(os.path.exists(self.box.path("b.wav")), "another file was renamed")
        self.assertEqual(self.volume(app), "25%")
        app.close()

    def kind(self, window):
        name = ctypes.create_unicode_buffer(16)
        user32.GetClassNameW(window, name, 16)
        return name.value

    def test_07_no_more_commands_are_taken_than_can_wait(self):
        silence(self.box.path("a.wav"), 3)
        self.settings()
        app = self.open()

        def give(raw, kind):
            data = ctypes.create_string_buffer(raw, len(raw))
            message = CopyData(kind, len(raw), ctypes.addressof(data))
            return app.send(WM_COPYDATA, 0, ctypes.addressof(message))

        files = struct.pack("<I", 1) + (self.box.path("a.wav") + "\0").encode("utf-16-le")
        answers = []
        for n in range(1, 63):  # commands wait until the files have opened, and each file starts that wait anew
            self.assertEqual(give(files, FILES), 1)
            answers.append(give(pack((VOLUME, n)), COMMANDS))
        self.assertEqual(answers, [1] * 60 + [0, 0])
        app.wait(lambda: self.volume(app) == "60%", "what was taken to be done")
        app.close()
    def test_08_a_line_that_opens_nothing_creates_nothing(self):
        data = os.path.join(self.box.data, "not yet")
        self.box.env["RECORDER_DATA"] = data
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}d"
        for word, code in (("--pley", 1), ("--help", 0)):
            process = self.start(word)
            box = drive.wait_for(lambda: process.windows(), "a message box", 20, process)[0]
            self.assertFalse(os.path.exists(data), f"{word} made the data folder")
            user32.PostMessageW(box, WM_CLOSE, 0, 0)
            self.assertEqual(process.wait(20), code, word)
            self.assertFalse(os.path.exists(data), f"{word} made the data folder")
        self.assertEqual(self.ends("--pause"), 2)
        self.assertFalse(os.path.exists(data), "--pause with no copy open made the data folder")

    def test_09_add_in_capitals_only_adds(self):
        silence(self.box.path("a.wav"), 60)
        silence(self.box.path("b.wav"), 60)
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}e"
        self.settings()
        app = self.open()
        self.send(app, (PLAY, 0))
        self.playing(app, "a")
        self.assertEqual(self.ends("--ADD", self.box.path("b.wav")), 0)
        time.sleep(1.5)  # files from another start wait a moment before they open
        self.playing(app, "a")
        app.close()

    def test_10_a_copy_that_does_not_answer_is_told(self):
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}f"
        self.settings()
        app = self.open()
        ntdll = ctypes.windll.ntdll
        ntdll.NtSuspendProcess.argtypes = ntdll.NtResumeProcess.argtypes = [wintypes.HANDLE]
        ntdll.NtSuspendProcess(app.process.handle)  # only the copy this test started
        try:
            second = self.start("--volume=40")
            box = drive.wait_for(lambda: second.windows(), "to be told", 20, second)[0]
            user32.PostMessageW(box, WM_CLOSE, 0, 0)
            self.assertEqual(second.wait(20), 1)
        finally:
            ntdll.NtResumeProcess(app.process.handle)
        app.close()


class Loudness(Commands):
    def heard(self, app, expected, what):
        """Waits until the loudest sample Windows gets from the test copy is this, within 0.5 dB."""
        seen = []

        def look():
            value = max(peak(app.process.pid) or 0 for _ in range(5))
            seen.append(value)
            return value and abs(20 * math.log10(value / (expected * (QUIET / 100) ** 2))) < 0.5

        try:
            app.wait(look, what, SPEAKER_LIMIT)
        except Failed as error:
            got = [round(v / (QUIET / 100) ** 2, 4) for v in seen[:4] + seen[-4:]]
            raise AssertionError(f"{error}: expected a peak of {expected:.4f}; first and last seen {got}, "
                                 f"title {app.title()!r}, on screen {said(app)!r}") from None

    def figures(self):
        """{file name: LUFS, None for silence} of loudness.txt."""
        path = os.path.join(self.box.data, "loudness.txt")
        if not os.path.exists(path):
            return {}
        with open(path, encoding="utf-8") as f:
            return {os.path.basename(line.split("\t")[0]): None if line.split("\t")[5] == "-" else float(line.split("\t")[5]) for line in f if line.strip()}

    def choose(self, app, name):
        Menu(app).choose(SUBMENU, name)

    def start(self, *arguments):
        return Tests.start(self, *arguments)

    def ends(self, *arguments):
        return Tests.ends(self, *arguments)

    def items(self, app):
        return menu_of(app)[SUBMENU][2]

    def checked(self, app):
        items = self.items(app)
        return [items[n][0] for n in (OFF, TRACK, ALBUM)]

    def test_01_the_menu_and_what_is_heard(self):
        tone(self.box.path("a.wav"), 0.25, album="One")
        tone(self.box.path("b.wav"), 0.125, album="One")
        tone(self.box.path("c own.wav"), 0.25, gain=-12)
        tone(self.box.path("d peak.wav"), 0.01, spike=0.5)
        self.settings(volume=QUIET)
        app = self.open()
        names = list(menu_of(app))
        self.assertEqual(names[names.index("Play on") + 1], SUBMENU)
        self.assertEqual(list(self.items(app)), [OFF, TRACK, ALBUM, MEASURE, LEVELLER])
        self.assertEqual(self.checked(app), [True, False, False])
        app.key(drive.VK_RETURN)
        self.playing_a(app)
        self.heard(app, 0.25, "a, not measured yet, as it is")
        self.choose(app, TRACK)  # measures by itself
        self.assertEqual(said(app), CHOSE_FIRST)
        app.wait(lambda: said(app) == NEXT_ONE, "the end of the measuring", 30)
        time.sleep(1.5)
        self.heard(app, 0.25, "the song that is heard to keep its volume when the measuring ends")
        figures = self.figures()
        self.assertEqual(sorted(figures), ["a.wav", "b.wav", "d peak.wav"], "what has its own value was measured")
        self.assertAlmostEqual(figures["a.wav"], -12, delta=1)
        self.assertAlmostEqual(figures["b.wav"], -18, delta=1)
        a = 10 ** ((-18 - figures["a.wav"]) / 20)
        self.choose(app, TRACK)
        self.heard(app, 0.25 * a, "a, turned down once this is chosen")
        time.sleep(1)
        self.assertEqual(said(app), CHOSE_TRACK, "it measured again")
        self.choose(app, MEASURE)
        self.assertEqual(said(app), "All songs are already measured")
        album = 10 * math.log10((10 ** (figures["a.wav"] / 10) + 10 ** (figures["b.wav"] / 10)) / 2)
        whole = 10 ** ((-18 - album) / 20)
        self.choose(app, ALBUM)
        self.assertEqual(said(app), CHOSE_ALBUM)
        self.heard(app, 0.25 * whole, "a at the album's gain")
        app.key("B")
        self.heard(app, 0.125 * whole, "b at the same gain: it stays quieter than a")
        app.key("B")
        self.heard(app, 0.25 * 10 ** (-12 / 20), "c at its own tag's gain")
        # c's gain is the same either way: a start anew would not find the file under its old name
        os.rename(self.box.path("c own.wav"), self.box.path("moved.wav"))
        self.choose(app, TRACK)
        time.sleep(1.5)
        self.assertEqual(app.title(), "c own - Wasabi", "the song was started anew")
        self.assertEqual(said(app), CHOSE_TRACK)
        self.heard(app, 0.25 * 10 ** (-12 / 20), "c to go on")
        os.rename(self.box.path("moved.wav"), self.box.path("c own.wav"))
        app.key("B")
        self.heard(app, 0.02, "d turned up no further than its peak allows, so the tone stays below")
        self.choose(app, OFF)
        self.assertEqual(said(app), CHOSE_OFF)
        app.key("Z")
        app.key("Z")
        app.key("Z")
        self.heard(app, 0.25, "a as it is")
        self.assertEqual(self.checked(app), [True, False, False])
        self.choose(app, ALBUM)
        app.close()
        saved = self.box.read_json()
        self.assertEqual((saved["replaygain"], saved["album_gain"]), (True, True))

        # the album is whole only when the list's scan has read every file of the folder
        self.box.env["WASABI_TEST_SCAN_MS"] = "3000"
        app = self.open()
        self.assertEqual(self.checked(app), [False, False, True])
        app.key(drive.VK_RETURN)
        self.heard(app, 0.25 * whole, "the album's gain once the folder is read")
        app.close()

        # before the files are read: the file's own value is read for what is heard, and measuring waits
        self.settings(volume=QUIET, replaygain=False)
        self.box.env["WASABI_TEST_SCAN_MS"] = "60000"  # the list is never read in this part
        app = self.open()
        app.key(drive.VK_DOWN)
        app.key(drive.VK_DOWN)
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "c own - Wasabi", "c to play", SPEAKER_LIMIT)
        self.heard(app, 0.25, "c as it is")
        self.choose(app, TRACK)
        self.assertEqual(said(app), CHOSE_READING)
        self.heard(app, 0.25 * 10 ** (-12 / 20), "c at its own gain before the list is read")
        self.choose(app, MEASURE)
        self.assertEqual(said(app), READING)
        app.close()

        # what was measured before is used, also for a file that starts before loudness.txt is read
        del self.box.env["WASABI_TEST_SCAN_MS"]
        self.settings(volume=QUIET, replaygain=True)
        for attempt in range(5):
            started = time.monotonic()
            with held(os.path.join(self.box.data, "loudness.txt")) as release:
                app = self.open("--play")
                self.playing_a(app)
                release()
            if time.monotonic() - started < 1.2:  # it is given up 1.4 s after the reading began
                break
            app.close()
        else:
            self.fail("this computer never started a file before the reading of loudness.txt was given up")
        self.heard(app, 0.25 * a, "a turned down once loudness.txt has been read")
        app.close()

    def playing_a(self, app):
        app.wait(lambda: app.title() == "a - Wasabi", "a to play", SPEAKER_LIMIT)

    def test_02_cancel_unreadable_and_the_end_messages(self):
        def damaged(name):
            with open(self.box.path(name), "wb") as f:
                f.write(b"RIFF\0\0\0\0WAVEjunk" + bytes(5000))

        silence(self.box.path("a.wav"), 3)
        silence(self.box.path("b.wav"), 3)
        damaged("c.wav")
        self.settings()
        store = os.path.join(self.box.data, "loudness.txt")
        with held(store):  # so that it is not read at the start, and is read again by the scan, which waits
            app = self.open()
            time.sleep(2.5)  # given up
            self.choose(app, MEASURE)
            self.assertEqual(said(app), STARTED)
            self.settle(app)
            self.assertEqual(self.progress(app), (1, 3), said(app))
            self.assertEqual(list(self.items(app))[3], STOP_MEASURING)
            self.choose(app, STOP_MEASURING)
            self.assertEqual(said(app), "Stopped measuring")
            self.assertIn(MEASURE, self.items(app))
        time.sleep(2)
        self.settle(app)
        self.assertNotIn("measured", said(app), "a stopped scan reports")
        self.assertEqual(self.figures(), {}, "it measured on after it was stopped")
        self.choose(app, MEASURE)
        told = "2 songs measured. Could not read: c.wav"
        app.wait(lambda: said(app) == told, "the end", 30)
        time.sleep(4.5)
        self.assertEqual(said(app), told, "gone before it was seen")
        app.close()
        self.assertEqual(sorted(self.figures()), ["a.wav", "b.wav"])

        damaged("d.wav")
        app = self.open()
        app.wait(lambda: "4 files" in said(app), "the list")
        time.sleep(0.5)
        self.choose(app, MEASURE)
        app.wait(lambda: said(app) == "0 songs measured. 2 could not be read", "the end, two damaged", 30)
        app.close()

        os.remove(self.box.path("c.wav"))
        os.remove(self.box.path("d.wav"))
        silence(self.box.path("e.wav"), 3)
        app = self.open()
        app.wait(lambda: "3 files" in said(app), "the list")
        time.sleep(0.5)
        self.choose(app, MEASURE)
        app.wait(lambda: said(app) == NOW_CHOOSE, "the end with evening out off", 30)
        app.close()

    def long_scan(self, songs):
        """a.wav, quickly done, and this many names of one long file, measured one after the other."""
        silence(self.box.path("a.wav"), 3)
        silence(self.box.path("b.wav"), 1200)  # takes a while
        for i in range(1, songs):
            os.link(self.box.path("b.wav"), self.box.path(f"b{i:02}.wav"))
        self.settings()
        app = self.open()
        app.wait(lambda: f"{songs + 1} files" in said(app), "the list")
        time.sleep(0.5)  # its own reading of lengths
        return app

    def test_03_progress(self):
        app = self.long_scan(20)
        app.key(drive.VK_RETURN)
        self.playing_a(app)
        self.send(app, (SLEEP, 30))
        self.settle(app)
        self.choose(app, MEASURE)
        self.assertEqual(said(app), STARTED)
        app.wait(lambda: said(app) != STARTED, "the start message to go", 8)
        first = self.progress(app)
        self.assertTrue(first and first[1] == 21, said(app))
        self.assertTrue(said(app).startswith(app.title().removesuffix(" - Wasabi")), f"the song's name is hidden: {said(app)}")
        self.assertLess(re.search(PROGRESS, said(app)).start(), said(app).index("sleep"), said(app))
        self.choose(app, TRACK)  # a scan that runs is not stopped
        self.assertIn(STOP_MEASURING, self.items(app))
        self.settle(app)
        app.wait(lambda: (self.progress(app) or (0,))[0] > first[0], "it to go on", 30)
        print(f"\nDURING A SCAN: {app.memory()[1] / 2 ** 20:.1f} MB private", flush=True)
        app.close()

    def two_to_measure(self):
        app = self.long_scan(1)
        self.choose(app, MEASURE)
        self.settle(app)
        app.wait(lambda: self.progress(app) == (2, 2), "the second file", 30)
        return app

    def test_04_the_file_being_measured_can_be_renamed(self):
        app = self.two_to_measure()
        app.key(drive.VK_DOWN)
        app.key(drive.VK_DOWN)
        app.key(drive.VK_F2)
        box = app.edit_box("b")
        self.assertTrue(box, "no box to type in")
        app.set_text(box, "renamed")
        self.assertEqual(self.progress(app), (2, 2), "it was done before it could be renamed")
        app.key(drive.VK_RETURN, box)
        self.assertTrue(os.path.exists(self.box.path("renamed.wav")), f"not renamed: {said(app)}")
        app.wait(lambda: said(app) == NOW_CHOOSE, "the end, with no file counted as failed", 30)
        app.close()

    def test_05_closing_keeps_what_was_measured_and_takes_commands(self):
        app = self.two_to_measure()
        self.assertEqual(self.progress(app), (2, 2))
        user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
        for command in ((PLAY, 0), (VOLUME, 30), (SHOW, 0)):
            raw = pack(command)
            data = ctypes.create_string_buffer(raw, len(raw))
            message = CopyData(COMMANDS, len(raw), ctypes.addressof(data))
            with contextlib.suppress(Failed):  # the window may be gone
                app.send(WM_COPYDATA, 0, ctypes.addressof(message))
        self.assertEqual(app.process.wait(20), 0)
        self.assertEqual(list(self.figures()), ["a.wav"])

    def test_07_a_list_that_has_been_read_is_evened_out_by_itself(self):
        silence(self.box.path("a.wav"), 3)
        with open(self.box.path("c.wav"), "wb") as f:
            f.write(b"RIFF\0\0\0\0WAVEjunk" + bytes(5000))
        self.settings(replaygain=True)  # chosen before: nothing is chosen now
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}g"
        app = self.open()
        app.wait(lambda: "a.wav" in self.figures(), "the list to be measured by itself", 30)
        time.sleep(1)
        other = os.path.join(os.path.dirname(self.box.music), "later.wav")
        silence(other, 3)
        self.assertEqual(self.ends("--add", other), 0)
        app.wait(lambda: "later.wav" in self.figures(), "a song added later to be measured", 30)
        app.close()
        app = self.open()  # nothing left to do
        time.sleep(2.5)
        self.settle(app)
        self.assertNotIn("Measuring", said(app))
        self.assertNotIn("measured", said(app))
        self.assertNotIn("evened", said(app))
        app.close()

    def test_08_chosen_while_the_files_are_read(self):
        silence(self.box.path("a.wav"), 3)
        self.box.env["WASABI_TEST_SCAN_MS"] = "4000"
        self.settings()
        app = self.open()
        self.choose(app, TRACK)
        self.assertEqual(said(app), CHOSE_READING)
        app.wait(lambda: "a.wav" in self.figures(), "it to be measured once the list is read", 30)
        app.close()

    def test_09_a_file_that_failed_is_not_tried_again_unless_asked(self):
        silence(self.box.path("a.wav"), 3)
        silence(self.box.path("c.wav"), 3)
        self.settings()
        app = self.open()
        app.wait(lambda: "2 files" in said(app), "the list")
        time.sleep(0.7)
        with held(self.box.path("c.wav")):  # read for the list, but not to be opened now
            self.choose(app, TRACK)
            app.wait(lambda: said(app) == "1 song measured. Could not read: c.wav", "the failure", 30)
        self.choose(app, ALBUM)
        time.sleep(1.5)
        self.assertEqual(said(app), CHOSE_ALBUM, "it was tried again")
        self.assertEqual(sorted(self.figures()), ["a.wav"])
        self.choose(app, MEASURE)
        app.wait(lambda: sorted(self.figures()) == ["a.wav", "c.wav"], "asked: tried again", 30)
        app.close()

    def test_10_a_song_added_during_a_scan_is_measured_after_it(self):
        silence(self.box.path("b.wav"), 1200)  # takes a while
        for i in range(1, 6):
            os.link(self.box.path("b.wav"), self.box.path(f"b{i}.wav"))
        self.settings(replaygain=True)
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}h"
        app = self.open()  # measures by itself
        app.wait(lambda: "6 files" in said(app) and self.progress(app), "the scan", 30)
        other = os.path.join(os.path.dirname(self.box.music), "later.wav")
        silence(other, 3)
        self.assertEqual(self.ends("--add", other), 0)
        app.wait(lambda: "later.wav" in self.figures(), "the song added during the scan to be measured", 90)
        app.close()

    def test_06_a_renamed_song_keeps_what_was_measured(self):
        tone(self.box.path("a.wav"), 0.25)
        self.settings(volume=QUIET)
        app = self.open()
        app.wait(lambda: "1 files" in said(app), "the list")
        time.sleep(0.5)
        self.choose(app, TRACK)
        app.wait(lambda: said(app) == EVENED, "the end", 30)
        a = 10 ** ((-18 - self.figures()["a.wav"]) / 20)
        app.key(drive.VK_RETURN)
        self.playing_a(app)
        self.heard(app, 0.25 * a, "a turned down")
        app.key(drive.VK_F2)
        box = app.edit_box("a")
        app.set_text(box, "renamed")
        app.key(drive.VK_RETURN, box)
        app.wait(lambda: app.title() == "renamed - Wasabi", "the renamed song to go on", SPEAKER_LIMIT)
        time.sleep(1)
        self.heard(app, 0.25 * a, "the renamed song at the same volume")
        app.close()
        self.assertIn("renamed.wav", self.figures())


class Recording(Commands):
    """With the stand-in recorder, which opens no microphone."""

    def setUp(self):
        program = ui_test.PROGRAM
        real = os.path.join(os.path.dirname(os.path.dirname(FAKE)), "app", "Wasabi.exe")
        if not os.path.isfile(FAKE) or os.path.getmtime(FAKE) < os.path.getmtime(real):
            self.skipTest("no fresh stand-in build: run it together with ui_flac_test")
        ui_test.PROGRAM = FAKE
        self.addCleanup(setattr, ui_test, "PROGRAM", program)
        super().setUp()

    def nothing_recorded(self):
        self.assertEqual([n for n in self.box.recorded() if not n.startswith("fake ")], [])

    def recordings(self):
        return sorted(self.box.recorded())

    def recording(self, app):
        app.wait(lambda: app.title() == "Recording", "the recording", 30)

    def test_01_commands_while_recording(self):
        self.box.env["FAKE_SECONDS"] = "3"
        silence(os.path.join(self.box.recordings, "a.wav"), 3)
        self.box.recorded = lambda: [n for n in os.listdir(self.box.recordings) if n != "a.wav"]
        self.settings(folder=self.box.recordings)
        with held(os.path.join(self.box.data, "loudness.txt")):  # the scan waits for it, about 1.5 s
            app = self.open()
            time.sleep(2.5)  # the store has given up at the start
            Menu(app).choose(SUBMENU, MEASURE)
            self.assertEqual(said(app), STARTED)
            self.send(app, (RECORD, 0))
            self.recording(app)
        self.assertEqual(said(app), "Stopped measuring to record")
        items = menu_of(app)[SUBMENU][2]
        self.assertEqual(items[MEASURE][1], False, "measuring is offered while recording")
        self.assertEqual(list(items)[0], LOCKED)
        self.assertEqual(items[LOCKED][1], False)
        self.assertTrue(items[TRACK][1] and items[LEVELLER][1], "what is not locked is greyed")
        Menu(app).choose(SUBMENU, TRACK)  # does not start to measure
        self.assertEqual(said(app), CHOSE_TRACK)
        self.settle(app)
        self.assertIsNone(self.progress(app), "it measures while recording")
        for verb in (STOP, PAUSE, NEXT, PREVIOUS, PLAY, RECORD):
            self.send(app, (verb, 0))
            self.assertEqual(app.title(), "Recording", f"command {verb} ended the recording")
            self.assertNotIn("PAUSED", said(app), f"command {verb} paused it")
            self.assertNotIn("Locked", said(app), f"command {verb} was not simply passed over")
        self.assertEqual(self.recordings(), ["fake 1.wav"], "--record started another")
        self.send(app, (VOLUME, 30))
        self.assertEqual(self.volume(app), "30%")
        self.send(app, (STOP_RECORDING, 0))
        app.wait(lambda: app.title() == "Wasabi", "--stop-recording to end it")
        self.send(app, (STOP_RECORDING, 0))
        self.assertEqual(app.title(), "Wasabi")
        app.close()

    def test_02_an_unseen_failure_and_a_cold_start(self):
        self.box.env["FAKE_SECONDS"] = "3"
        self.box.env["FAKE_BAD"] = "1"
        self.box.env["WASABI_TEST_INSTANCE"] = f"t{os.getpid()}c"
        self.settings(folder=self.box.recordings, record_flac=True)
        app = self.open("--record")
        self.recording(app)
        self.assertFalse(focused(app), "--record took the keyboard")
        self.assertEqual(self.ends("--stop-recording"), 0)
        app.wait(lambda: said(app).startswith(NOT_MADE), "the failure", 30)
        self.send(app, (RECORD, 0))
        self.recording(app)
        time.sleep(4.5)
        self.assertTrue(said(app).startswith(NOT_MADE), f"--record cleared the failure: {said(app)}")
        app.send(WM_HOTKEY, 1)
        app.close()

    def test_03_other_programs_and_a_folder_that_cannot_be_written(self):
        self.box.env["FAKE_SECONDS"] = "3"
        silence(os.path.join(self.box.recordings, "a.wav"), 3)
        self.box.recorded = lambda: [n for n in os.listdir(self.box.recordings) if n != "a.wav"]
        self.settings(folder=self.box.recordings, record_playing=True)
        with held(os.path.join(self.box.data, "loudness.txt")):
            app = self.open()
            time.sleep(2.5)
            Menu(app).choose(SUBMENU, MEASURE)
            app.send(WM_HOTKEY, 1)
            app.wait(lambda: app.title() == "Recording", "the recording", 30)
        self.assertEqual(said(app), "Stopped measuring to record")
        app.send(WM_HOTKEY, 1)
        app.close()
        self.lock_out(self.box.data)
        app = self.open("--record")
        self.recording(app)
        app.send(WM_HOTKEY, 1)
        time.sleep(4.5)
        self.assertEqual(said(app), CANNOT_SAVE, "--record wiped the warning")
        app.close()

    start = Tests.start
    ends = Tests.ends


def main():
    global FAKE
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    ui_test.PROGRAM = os.path.abspath(sys.argv[1])
    FAKE = os.path.join(os.path.dirname(os.path.dirname(ui_test.PROGRAM)), "fake", "WasabiFake.exe")
    sys.stdout.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
    drive.require_desktop()
    real = drive.RealFolders()
    loader = unittest.defaultTestLoader
    tests = unittest.TestSuite(loader.loadTestsFromTestCase(c) for c in (Tests, Loudness, Recording))
    result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(tests)
    if result.skipped:
        print(f"\nWARNING: {len(result.skipped)} recording-safety tests were NOT RUN. "
              "Use: run.ps1 -Only ui_commands_test,ui_flac_test")
    real.report()
    isolated = drive.isolation_report()
    sys.exit(not (result.wasSuccessful() and isolated))


if __name__ == "__main__":
    main()
