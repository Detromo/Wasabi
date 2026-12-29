r""""Edit title, artist, album..." in the real window. Usage: ui_tags_test.py <test build of Wasabi.exe>

As ui_test.py, whose helpers it uses: a hidden desktop, no global hotkeys, volume 0, no microphone. The editor only ever
opens files that are made here, in the test's temp folder. What needs a recording uses the stand-in of ui_flac_test.py,
and is skipped when run.ps1 has not built it (a run of this script alone).

About two minutes, not one: what is done while a save or a read runs can only be shown by holding it back for seconds.
"""
import contextlib
import ctypes
import os
import stat
import struct
import sys
import threading
import time
import unittest
from ctypes import wintypes

import drive
import ui_test
from drive import user32
from ui_options_test import LISTITEM, SELECTED, Accessible, Menu, picture, said, silence
from ui_test import WindowTest

# Window messages and keys
WM_CLOSE, WM_KEYDOWN, WM_GETTEXT = 0x10, 0x100, 0x0D
EM_GETLIMITTEXT = 0xD5
VK_TAB, VK_RETURN, VK_ESCAPE, VK_SPACE = 9, 13, 0x1B, 0x20
TITLE, ARTIST, ALBUM, TRACK, YEAR, GENRE, HINT, OK, CANCEL = 100, 101, 102, 103, 104, 105, 120, 1, 2
EDIT = "Edit title, artist, album\u2026"
STILL_SAVING = "Still saving the song details"
WM_ENDSESSION = 0x16
COMMANDS, PLAY, PAUSE = 0x31435257, 3, 4
EVEN_OUT, MEASURE = "Even out song volume", "Measure new songs"
MEASURED = "Songs measured. Now choose Even out song volume in the menu"
ALL_MEASURED, MEASURING = "All songs are already measured", "Measuring songs\u2026"
SAVING, SAVED = "Saving the song details\u2026", "Song details saved"
UNSAFE = "Wasabi cannot safely edit this file. It was not changed."
READING = "Reading the song details\u2026"
CLOSING = "Wasabi is closing, so please make the changes again next time."
EM_GETSEL, EM_GETFIRSTVISIBLE = 0xB0, 0xCE
WM_HOTKEY, HOTKEY_PLAY, HOTKEY_NEXT = 0x312, 2, 5
WM_MEDIA, MEDIA_PAUSE = 0x8005, 2
WM_COPYDATA, WM_COMMAND, IDYES, IDNO, VK_DELETE, GUI_INMENUMODE = 0x4A, 0x111, 6, 7, 0x2E, 4
SLOW = 3000  # ms that a save is held back, to act while it runs
FAKE = None

user32.GetDlgItem.restype, user32.GetDlgItem.argtypes = wintypes.HWND, [wintypes.HWND, ctypes.c_int]
user32.GetDlgCtrlID.argtypes = [wintypes.HWND]
user32.IsWindow.argtypes = user32.IsWindowEnabled.argtypes = [wintypes.HWND]


class Focus(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("flags", wintypes.DWORD), ("active", wintypes.HWND), ("focus", wintypes.HWND),
                ("capture", wintypes.HWND), ("menu", wintypes.HWND), ("move", wintypes.HWND), ("caret", wintypes.HWND),
                ("rect", wintypes.RECT)]


# ---- files made here

def crc(data, bits, poly):
    value = 0
    for byte in data:
        value ^= byte << (bits - 8)
        for _ in range(8):
            value = (value << 1 ^ (poly if value >> (bits - 1) else 0)) & ((1 << bits) - 1)
    return value


def utf8_number(n):
    return chr(n).encode("utf-8")


def flac_sound(seconds):
    """Stereo FLAC frames of 4096 samples, each one a constant that differs from its neighbours."""
    frames = bytearray()
    count = seconds * 44100 // 4096
    for i in range(count):
        head = b"\xff\xf8\xc9\x18" + utf8_number(i)
        head += bytes([crc(head, 8, 0x07)])
        frame = head + (b"\x00" + struct.pack(">h", i % 7 * 4000)) * 2
        frames += frame + struct.pack(">H", crc(frame, 16, 0x8005))
    return count * 4096, bytes(frames)


def block(kind, data, last=False):
    return bytes([kind | (128 if last else 0)]) + len(data).to_bytes(3, "big") + data


def make_flac(path, comments, seconds=30):
    samples, sound = flac_sound(seconds)
    info = struct.pack(">HH", 4096, 4096) + bytes(6) + (44100 << 44 | 1 << 41 | 15 << 36 | samples).to_bytes(8, "big") + bytes(16)
    body = struct.pack("<I", 4) + b"test" + struct.pack("<I", len(comments))
    for c in comments:
        body += struct.pack("<I", len(c.encode())) + c.encode()
    with open(path, "wb") as f:
        f.write(b"fLaC" + block(0, info) + block(4, body) + block(1, bytes(500), True) + sound)


def flac_parts(path):
    """(comments, the sound bytes)"""
    with open(path, "rb") as f:
        data = f.read()
    at, last, comments = 4, False, []
    while not last:
        kind, length = data[at] & 127, int.from_bytes(data[at + 1:at + 4], "big")
        last, part = bool(data[at] & 128), data[at + 4:at + 4 + length]
        at += 4 + length
        if kind == 4:
            p = 4 + struct.unpack_from("<I", part)[0]
            count, p = struct.unpack_from("<I", part, p)[0], p + 4
            for _ in range(count):
                n = struct.unpack_from("<I", part, p)[0]
                comments.append(part[p + 4:p + 4 + n].decode())
                p += 4 + n
    return comments, data[at:]


def syncsafe(n):
    return bytes(n >> s & 127 for s in (21, 14, 7, 0))


def frame(name, data, version=3):
    return name.encode() + (syncsafe(len(data)) if version == 4 else struct.pack(">I", len(data))) + bytes(2) + data


def mp3_sound(seconds=10):
    """Silent frames of 128 kbit/s; each is numbered in the bytes that a decoder passes over."""
    return b"".join(b"\xff\xfb\x90\x64" + bytes(409) + struct.pack(">I", i) for i in range(int(seconds * 38.28)))


def make_mp3(path, frames, version=3, v1=False, seconds=10):
    body = b"".join(frame(name, data, version) for name, data in frames) + bytes(200)
    with open(path, "wb") as f:
        f.write(b"ID3" + bytes([version, 0, 0]) + syncsafe(len(body)) + body + mp3_sound(seconds))
        if v1:
            f.write(b"TAG" + b"Old title".ljust(30, b"\0") + b"Old artist".ljust(30, b"\0") + bytes(30) + b"1990" + bytes(30) + b"\xff")


def mp3_parts(path):
    """({frame: its bytes}, the sound bytes, the ID3v1 tag)"""
    with open(path, "rb") as f:
        data = f.read()
    size = 0
    for byte in data[6:10]:
        size = size << 7 | byte
    frames, at = {}, 10
    while at < 10 + size and data[at]:
        raw = data[at + 4:at + 8]
        n = struct.unpack(">I", raw)[0] if data[3] == 3 else raw[0] << 21 | raw[1] << 14 | raw[2] << 7 | raw[3]
        frames[data[at:at + 4].decode()] = data[at + 10:at + 10 + n]
        at += 10 + n
    tail = data[-128:] if data[-128:-125] == b"TAG" else b""
    return frames, data[10 + size:len(data) - len(tail)], tail


def text(value):
    return b"\x00" + value.encode("latin-1")


def whole(path):
    with open(path, "rb") as f:
        return f.read(), os.stat(path).st_mtime_ns


class Tests(WindowTest):
    def setUp(self):
        super().setUp()
        self.addCleanup(self.only_our_files, self.box.music)

    def only_our_files(self, music):
        left = [n for n in os.listdir(music) if n.startswith("~wasabi")]
        self.assertEqual(left, [], "a file of the save was left beside the music")

    def flac(self, name="a.flac", comments=("TITLE=Alpha", "ARTIST=Ann", "ARTIST=Bo", "REPLAYGAIN_TRACK_GAIN=-3.00 dB", "MOOD=calm")):
        make_flac(self.box.path(name), list(comments))
        return self.box.path(name)

    def start(self, **settings):
        self.box.write_settings(**settings)
        return self.open()

    # ---- the window

    def select(self, app, row):
        for _ in range(8):
            app.key(drive.VK_UP)
        for _ in range(row):
            app.key(drive.VK_DOWN)

    def dialogs(self, app):
        found = []
        for window in app.process.windows():
            name = ctypes.create_unicode_buffer(32)
            user32.GetClassNameW(window, name, 32)
            if name.value == "#32770":
                title = ctypes.create_unicode_buffer(300)
                user32.GetWindowTextW(window, title, 300)
                found.append((window, title.value))
        return found

    def dialog(self, app, begins="Song details"):
        return app.wait(lambda: next((w for w, t in self.dialogs(app) if t.startswith(begins)), None), f"the dialog '{begins}'")

    def choose_edit(self, app):
        Menu(app, keys=True).choose(EDIT)

    def edit(self, app):
        self.choose_edit(app)
        return self.dialog(app)

    def item(self, box, number):
        return user32.GetDlgItem(box, number)

    def read(self, app, window):
        value = ctypes.create_unicode_buffer(1000)
        app.send(WM_GETTEXT, 1000, ctypes.addressof(value), window)
        return value.value

    def type(self, app, box, number, value):
        app.set_text(self.item(box, number), value)

    def focus(self, app, box):
        """The id of the control that has the keyboard, in the dialog."""
        about = Focus(cb=ctypes.sizeof(Focus))
        user32.GetGUIThreadInfo(user32.GetWindowThreadProcessId(box, None), ctypes.byref(about))
        return user32.GetDlgCtrlID(about.focus)

    def press(self, app, box, key):
        """As the keyboard would: posted to the control, so that the dialog's own loop takes it."""
        about = Focus(cb=ctypes.sizeof(Focus))
        user32.GetGUIThreadInfo(user32.GetWindowThreadProcessId(box, None), ctypes.byref(about))
        user32.PostMessageW(about.focus or self.item(box, TITLE), WM_KEYDOWN, key, 0)

    def gone(self, app, window):
        app.wait(lambda: not user32.IsWindow(window), "the dialog to close")

    def save(self, app, box, **values):
        for name, value in values.items():
            self.type(app, box, {"title": TITLE, "artist": ARTIST, "album": ALBUM, "year": YEAR}[name], value)
        self.press(app, box, VK_RETURN)
        self.gone(app, box)

    def message(self, app):
        """The text of the message box that is up, which is then closed."""
        box = self.dialog(app, "Wasabi")
        texts = []

        def look(child, _):
            texts.append(self.read(app, child))
            return True

        user32.EnumChildWindows(box, drive._WINDOWS_PROC(look), 0)
        user32.PostMessageW(box, WM_CLOSE, 0, 0)
        self.gone(app, box)
        return max(texts, key=len)

    def says(self, app, message):
        app.wait(lambda: said(app) == message, f"'{message}', not '{said(app)}'")

    def rows(self, app):
        """[(name, selected)] of the rows shown."""
        reader = Accessible(app.window)
        try:
            return [(reader.name(c), bool(reader.state(c) & SELECTED))
                    for c in range(1, reader.count() + 1) if reader.role(c) == LISTITEM]
        finally:
            reader.close()

    def clock(self, app):
        reader = Accessible(app.window)
        try:
            value = reader.value(reader.find("Time played or time left"))
        finally:
            reader.close()
        minutes, seconds = value.lstrip("-").split(":")
        return int(minutes) * 60 + int(seconds)

    def cut_panel(self, app):
        """The pixels of the CUT panel, which is below the main one."""
        rect = wintypes.RECT()
        user32.GetWindowRect(app.window, ctypes.byref(rect))
        line = (rect.right - rect.left) * 4
        return picture(app.window)[line * round(170 * app.scale):line * round(250 * app.scale)]

    def entry(self, app):
        """(what the menu says after "Edit title, artist, album...", whether it can be chosen)"""
        menu = Menu(app, keys=True)
        menu.close()
        name, item = next((n, i) for n, i in menu.items.items() if n.startswith(EDIT))
        return name[len(EDIT):].strip(), item[1]

    def boxes(self, app):
        return [w for w, t in self.dialogs(app) if t == "Wasabi"]

    def playing(self, app, seconds=1):
        app.wait(lambda: app.title() != "Wasabi" and self.clock(app) >= seconds, "music", ui_test.SPEAKER_LIMIT)

    # ---- tests

    def test_01_the_dialog(self):
        path = self.flac()
        before = whole(path)
        app = self.start()
        box = self.edit(app)
        self.assertEqual(self.dialogs(app)[0][1], "Song details: a.flac")
        self.assertEqual([self.read(app, self.item(box, n)) for n in range(TITLE, GENRE + 1)], ["Alpha", "Ann; Bo", "", "", "", ""])
        names = []
        for n in range(TITLE, GENRE + 1):
            reader = Accessible(self.item(box, n))
            names.append(reader.name(0))
            reader.close()
        self.assertEqual(names, ["Title", "Artist", "Album", "Track", "Year", "Genre"], "what a screen reader reads")
        self.assertFalse(self.item(box, HINT), "FLAC takes any year")
        limits = [app.send(EM_GETLIMITTEXT, window=self.item(box, n)) for n in range(TITLE, GENRE + 1)]
        self.assertEqual(limits, [4000, 4000, 4000, 32, 32, 4000], "how much can be typed")
        seen = [self.focus(app, box)]
        for _ in range(8):
            self.press(app, box, VK_TAB)
            app.wait(lambda: self.focus(app, box) != seen[-1], "the next field")
            seen.append(self.focus(app, box))
        self.assertEqual(seen, [TITLE, ARTIST, ALBUM, TRACK, YEAR, GENRE, OK, CANCEL, TITLE])
        self.type(app, box, TITLE, "Not wanted")
        self.press(app, box, VK_ESCAPE)
        self.gone(app, box)
        box = self.edit(app)
        self.press(app, box, VK_RETURN)  # nothing changed: nothing is written
        self.gone(app, box)
        self.assertEqual(said(app).count(SAVED), 0)
        app.close()
        self.assertEqual(whole(path), before)

    def test_02_flac(self):
        path = self.flac()
        comments, sound = flac_parts(path)
        self.flac("b.flac", ["TITLE=Beta", "ARTIST=Ann", "ARTIST=Bo"])
        app = self.start(sort="title")
        app.wait(lambda: "Alpha" in self.rows(app)[0][0], "the titles, in order")
        self.save(app, self.edit(app), title="Gamma\t\x7f\x85\u00e9\u4e16")
        self.says(app, SAVED)
        app.wait(lambda: any("Gamma   \u00e9\u4e16" in name for name, _ in self.rows(app)), "the row to show the new title")
        app.wait(lambda: "Beta" in self.rows(app)[0][0], "the list to be in order of title again")
        self.assertTrue(self.rows(app)[1][1], "another row is selected now")
        now, sound_now = flac_parts(path)
        self.assertEqual(sound_now, sound, "the sound changed")
        self.assertEqual(now, ["TITLE=Gamma   \u00e9\u4e16"] + comments[1:], "only the title may change")
        app.close()

    def test_03_mp3(self):
        path = self.box.path("a.mp3")
        make_mp3(path, [("TIT2", text("One")), ("TPE1", text("Two")), ("TYER", text("98")), ("TXXX", text("keep\0me"))], v1=True)
        frames, sound, _ = mp3_parts(path)
        app = self.start()
        box = self.edit(app)
        self.assertEqual(self.read(app, self.item(box, HINT)), "Four digits, such as 1998")
        self.save(app, box, artist="Three")  # the odd year that is there already does not stand in the way
        self.says(app, SAVED)
        now, sound_now, v1 = mp3_parts(path)
        self.assertEqual(sound_now, sound, "the sound changed")
        self.assertEqual({k: v for k, v in now.items() if k != "TPE1"}, {k: v for k, v in frames.items() if k != "TPE1"})
        self.assertEqual(now["TPE1"], b"\x01\xff\xfe" + "Three".encode("utf-16-le"))
        self.assertEqual(v1[33:63].rstrip(b"\0"), b"Three")
        app.wait(lambda: any("Three - One" in name for name, _ in self.rows(app)), "the row")

        before = whole(path)
        box = self.edit(app)
        self.type(app, box, YEAR, "99")
        self.press(app, box, VK_RETURN)
        app.wait(lambda: self.read(app, self.item(box, HINT)) == "Type four digits, or leave it empty", "to be told beside the year")
        self.assertTrue(user32.IsWindow(box), "the dialog closed with a year that cannot be saved")
        self.assertEqual(self.boxes(app), [])
        app.wait(lambda: self.focus(app, box) == YEAR, "the year to be typed again")
        self.assertEqual(whole(path), before)
        self.type(app, box, YEAR, "199")
        self.assertEqual(self.read(app, self.item(box, HINT)), "Four digits, such as 1998", "the hint, once the year changes")
        self.save(app, box, year="1999")
        self.says(app, SAVED)
        self.assertEqual(mp3_parts(path)[0]["TYER"], b"\x01\xff\xfe" + "1999".encode("utf-16-le"))
        app.close()

    def test_04_a_year_in_id3_24(self):
        path = self.box.path("a.mp3")
        make_mp3(path, [("TIT2", text("One"))], version=4)
        app = self.start()
        box = self.edit(app)
        self.assertFalse(self.item(box, HINT), "this kind of tag takes a whole date")
        self.save(app, box, year="1998-05-01")
        self.says(app, SAVED)
        self.assertEqual(mp3_parts(path)[0]["TDRC"], b"\x031998-05-01")
        app.close()

    def test_05_refused(self):
        silence(self.box.path("b.wav"), 5)
        make_mp3(self.box.path("c.mp3"), [("TIT2", text("One"))])
        with open(self.box.path("c.mp3"), "r+b") as f:
            f.seek(5)
            f.write(b"\x80")  # unsynchronised
        self.flac()
        app = self.start()
        self.assertEqual(self.entry(app), ("", True))
        self.plain(app, drive.VK_DOWN)
        self.assertEqual(self.entry(app), ("(MP3 and FLAC only)", False))
        self.plain(app, drive.VK_DOWN)
        self.choose_edit(app)
        self.says(app, UNSAFE)
        self.assertEqual(self.dialogs(app), [])
        self.control(app, ord("A"))  # all of them
        self.assertEqual(self.entry(app), ("(one file at a time)", False))
        app.close()

    def test_06_a_cue_track_is_refused(self):
        silence(self.box.path("album.wav"), 20)
        with open(self.box.path("album.cue"), "w") as f:
            f.write('FILE "album.wav" WAVE\n TRACK 01 AUDIO\n  INDEX 01 00:00:00\n TRACK 02 AUDIO\n  INDEX 01 00:10:00\n')
        app = self.start()
        app.wait(lambda: len(self.rows(app)) == 2, "the tracks of the sheet")
        self.assertEqual(self.entry(app), ("(not for part of a larger file)", False))
        app.close()

    def test_07_while_it_plays(self):
        path = self.flac()
        sound = flac_parts(path)[1]
        app = self.start(cut=True)
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "Ann, Bo - Alpha - Wasabi", "music", ui_test.SPEAKER_LIMIT)
        app.key(drive.VK_RIGHT)
        app.key(drive.VK_RIGHT)
        app.wait(lambda: self.clock(app) >= 10, "10 s on", ui_test.SPEAKER_LIMIT)
        app.key(VK_SPACE)
        place = self.clock(app)
        time.sleep(1)  # the waveform is read and drawn
        wave = self.cut_panel(app)
        self.save(app, self.edit(app), title="Paused")
        app.wait(lambda: app.title() == "Ann, Bo - Paused - Wasabi", "the file to be open again, with its new title")
        time.sleep(1.5)
        self.assertEqual(self.clock(app), place, "not paused at the same place")
        app.wait(lambda: self.cut_panel(app) == wave, "the waveform to be back, as it was")
        app.key(VK_SPACE)
        app.wait(lambda: self.clock(app) > place, "to play on", ui_test.SPEAKER_LIMIT)
        place = self.clock(app)
        self.save(app, self.edit(app), title="Playing")
        app.wait(lambda: app.title() == "Ann, Bo - Playing - Wasabi", "the file to be open again")
        self.assertIn(self.clock(app) - place, range(0, 5), "not the same place")
        app.wait(lambda: self.clock(app) > place + 1, "to play on, not paused", ui_test.SPEAKER_LIMIT)
        self.assertEqual(flac_parts(path)[1], sound)
        app.close()

    def test_08_what_was_there_stays(self):
        for name in ("a.flac", "b.flac", "c.flac"):
            self.flac(name, [f"TITLE=Song {name[0]}"])
        app = self.start()
        app.wait(lambda: any("Song c" in n for n, _ in self.rows(app)), "the titles")
        self.select(app, 2)
        app.key("Q")  # c is queued
        self.select(app, 0)
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "Song a - Wasabi", "music", ui_test.SPEAKER_LIMIT)
        app.key(drive.VK_RIGHT)
        app.key("N")
        app.wait(lambda: list(self.box.bookmarks()) == ["a.flac"], "a bookmark")
        marks = self.box.bookmarks()
        app.key(ord("V"))  # stop
        self.select(app, 1)
        Menu(app, keys=True).choose("Take off this list")
        app.wait(lambda: len(self.rows(app)) == 2, "b to go")
        find = app.edit_box("")
        app.set_text(find, "song")
        self.select(app, 0)
        self.save(app, self.edit(app), title="Changed")  # no longer found: it stays until the text does
        self.says(app, SAVED)
        app.wait(lambda: "Changed" in self.rows(app)[0][0], "the row")
        rows = self.rows(app)
        self.assertEqual((len(rows), [chosen for _, chosen in rows]), (2, [True, False]), f"rows and selection: {rows}")
        self.assertEqual(app.edit_box("song"), find, "the find text is gone")
        self.assertEqual(self.box.bookmarks(), marks)
        app.set_text(find, "")
        Menu(app, keys=True).choose("Undo the last change to the list")
        app.wait(lambda: len(self.rows(app)) == 3, "Ctrl+Z still brings b back")
        app.close()
        self.assertEqual(ui_test.listed(os.path.join(self.box.data, "queue.m3u8")), ["c.flac"], "the queue")

    def test_09_held_by_another_program(self):
        path = self.flac()
        before = whole(path)
        app = self.start()
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() != "Wasabi", "music", ui_test.SPEAKER_LIMIT)
        with open(path, "rb"):  # lets others read, not replace
            self.save(app, self.edit(app), title="Held")
            self.assertEqual(self.message(app), "The changes to a.flac were not saved. Another program is using the file. "
                                                "Close that program and try again. Wasabi did not change the song.")
            box = self.dialog(app)  # again, with what was typed
            self.assertEqual(self.read(app, self.item(box, TITLE)), "Held")
        self.assertEqual(whole(path), before)
        app.wait(lambda: app.title() == "Ann, Bo - Alpha - Wasabi", "music to go on")
        self.press(app, box, VK_RETURN)  # as typed, and now it can be saved
        self.gone(app, box)
        self.says(app, SAVED)
        self.assertEqual(flac_parts(path)[0][0], "TITLE=Held")
        app.close()

    def test_10_saved_but_something_to_tell(self):
        """The old version of the file cannot be removed: it is taken hold of the moment the swap gives it its name."""
        path = self.flac()
        app = self.start()
        for attempt in range(5):  # the moment is short; only a caught one says anything
            with self.holding_the_old_version() as held:
                self.save(app, self.edit(app), title=f"Told {attempt}")
                app.wait(lambda: self.dialogs(app) or said(app) == SAVED, "the save to end")
            if held:
                break
        self.assertTrue(held, "the old version was never caught")
        message = self.message(app)
        self.assertRegex(message, r"^Saved\. The old version could not be removed and is kept as .*~wasabi-\w+\.old\.$")
        self.assertIn(f"TITLE=Told {attempt}", flac_parts(path)[0])
        app.wait(lambda: any(f"Told {attempt}" in n for n, _ in self.rows(app)), "the row")
        app.close()
        for name in os.listdir(self.box.music):
            if name.startswith("~wasabi"):
                os.remove(self.box.path(name))

    @contextlib.contextmanager
    def holding_the_old_version(self):
        kernel = ctypes.WinDLL("kernel32")
        kernel.CreateFileW.restype = ctypes.c_void_p
        kernel.CloseHandle.argtypes = [ctypes.c_void_p]
        held, stop = [], threading.Event()

        def watch():
            while not held and not stop.is_set():
                for name in os.listdir(self.box.music):
                    if name.endswith(".old"):  # opened so that it may be read and written, not deleted
                        handle = kernel.CreateFileW(self.box.path(name), 0x80000000, 3, None, 3, 0, None)
                        if handle != ctypes.c_void_p(-1).value:
                            held.append(handle)
                            break

        watcher = threading.Thread(target=watch)
        watcher.start()
        try:
            yield held
        finally:
            time.sleep(1.5)  # longer than Wasabi goes on trying to delete it
            stop.set()
            watcher.join()
            for handle in held:
                kernel.CloseHandle(handle)

    def test_11_while_a_save_runs(self):
        path = self.flac()
        self.flac("b.flac", ["TITLE=Other"])
        self.box.env["WASABI_TEST_SAVE_MS"] = "8000"
        app = self.start()
        self.save(app, self.edit(app), title="Slow")
        self.says(app, SAVING)
        self.assertIn("TITLE=Alpha", flac_parts(path)[0], "the window waited for the save")
        self.assertEqual(self.entry(app), ("(still saving)", False))
        for what, key in (("rename", drive.VK_F2), ("play", drive.VK_RETURN)):
            app.key(key)
            app.wait(lambda: said(app) == STILL_SAVING, f"{what} to be refused: {said(app)}")
            self.assertEqual(app.title(), "Wasabi", what)
        time.sleep(4.5)  # longer than an ordinary message stays
        self.assertEqual(said(app), SAVING)
        app.key(drive.VK_DOWN)
        app.key(drive.VK_RETURN)  # another file plays meanwhile
        app.wait(lambda: app.title() == "Other - Wasabi", "the other file")
        app.wait(lambda: "TITLE=Slow" in flac_parts(path)[0], "the save")
        self.says(app, SAVED)
        self.assertEqual(app.title(), "Other - Wasabi")
        app.close()

    def test_12_stop_during_a_save_is_kept(self):
        self.flac()
        self.box.env["WASABI_TEST_SAVE_MS"] = str(SLOW)
        app = self.start()
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() != "Wasabi", "music", ui_test.SPEAKER_LIMIT)
        self.save(app, self.edit(app), title="Slow")
        self.says(app, SAVING)  # said once the file has been let go of
        self.assertEqual(app.title(), "Wasabi", "the file was not let go of before the save")
        app.key(ord("V"))  # stop
        self.says(app, SAVED)
        time.sleep(1)
        self.assertEqual(app.title(), "Wasabi", "it played again although Stop was pressed")
        app.close()

    def test_13_closing_waits_for_the_save(self):
        path = self.flac()
        self.box.env["WASABI_TEST_SAVE_MS"] = str(SLOW)
        app = self.start()
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() != "Wasabi", "music", ui_test.SPEAKER_LIMIT)
        app.key(drive.VK_RIGHT)
        app.wait(lambda: self.clock(app) >= 5, "5 s on", ui_test.SPEAKER_LIMIT)
        self.save(app, self.edit(app), title="Last")
        user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
        self.says(app, SAVING)
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself")
        self.assertIn("TITLE=Last", flac_parts(path)[0])
        self.assertGreaterEqual(self.box.read_json()["last_at"], 5000, "the place in the file was lost")

    def test_14_closing_tells_of_a_failed_save(self):
        path = self.flac()
        before = whole(path)
        self.box.env["WASABI_TEST_SAVE_MS"] = str(SLOW)
        app = self.start()
        with open(path, "rb"):
            self.save(app, self.edit(app), title="Never")
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            self.assertIn("were not saved", self.message(app))
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself")
        self.assertEqual(whole(path), before)

    def test_15_closing_with_the_dialog_open(self):
        path = self.flac()
        before = whole(path)
        app = self.start()
        box = self.edit(app)
        self.type(app, box, TITLE, "Never")
        app.close()
        self.assertEqual(whole(path), before)

    def test_16_no_editing_while_made_into_flac(self):
        if not os.path.isfile(FAKE) or os.path.getmtime(FAKE) < os.path.getmtime(ui_test.PROGRAM):
            self.skipTest("there is no stand-in recorder of this build: run the slow set")
        ui_test.PROGRAM, real = FAKE, ui_test.PROGRAM
        try:
            self.box = ui_test.Sandbox(FAKE)
        finally:
            ui_test.PROGRAM = real
        self.addCleanup(self.box.remove)
        self.box.env["FAKE_SECONDS"] = "2400"
        self.box.write_settings(record_flac=True, folder=self.box.recordings)
        app = self.open()
        app.key("R")
        wav = os.path.join(self.box.recordings, "fake 1.wav")
        app.wait(lambda: os.path.exists(wav) and app.title() == "Recording", "the recording", 30)
        app.key("R")
        app.wait(lambda: len(self.rows(app)) == 1, "the row")
        self.assertEqual(self.entry(app), ("(being made into FLAC)", False))
        app.wait(lambda: not os.path.exists(wav), "the FLAC", 120)

    def test_17_the_selection_moves_while_the_menu_is_open(self):
        self.flac()
        self.flac("b.flac", ["TITLE=Other"])
        app = self.start()
        for what in (EDIT, "Rename the file"):
            self.select(app, 0)
            app.key(drive.VK_RETURN)
            app.wait(lambda: app.title() == "Ann, Bo - Alpha - Wasabi", "the first song", ui_test.SPEAKER_LIMIT)
            menu = Menu(app, keys=True)
            app.send(WM_HOTKEY, HOTKEY_NEXT)  # as at the end of a song: the selection goes along
            app.wait(lambda: app.title() == "Other - Wasabi", "the next song")
            menu.choose(what)
            if what == EDIT:
                box = self.dialog(app)
                self.assertEqual(self.dialogs(app)[0][1], "Song details: a.flac")
                self.press(app, box, VK_ESCAPE)
                self.gone(app, box)
            else:
                box = app.wait(lambda: app.edit_box("a"), "the box for the name of the first song")
                app.key(VK_ESCAPE, box)
        app.close()

    def test_18_saved_before_the_length_was_known(self):
        self.flac()
        self.box.env["WASABI_TEST_SCAN_MS"] = "4000"
        app = self.start()

        def length():
            reader = Accessible(app.window)
            try:
                return next((reader.value(c) for c in range(1, reader.count() + 1) if reader.role(c) == LISTITEM), None)
            finally:
                reader.close()

        self.assertEqual(length(), "", "the scan was not held back")
        self.save(app, self.edit(app), title="Early")
        self.says(app, SAVED)
        app.wait(lambda: length() == "0:29", "the length of the saved file")
        app.close()

    def test_19_it_does_not_play_again_against_what_was_asked(self):
        self.flac()
        self.box.env["WASABI_TEST_SAVE_MS"] = "4000"
        self.box.env["WASABI_TEST_MINUTE_MS"] = "100"
        app = self.start()
        acts = (("Space", lambda: app.key(VK_SPACE)), ("Play/Pause of a keyboard", lambda: app.send(WM_HOTKEY, HOTKEY_PLAY)),
                ("Pause", lambda: app.key("C")), ("Pause from the media controls", lambda: app.send(WM_MEDIA, HOTKEY_PLAY, MEDIA_PAUSE)), ("the sleep timer", lambda: Menu(app).choose("Sleep timer", "15 minutes")),
                ("taking the row off", lambda: self.control(app, 0x2E)))
        for number, (what, act) in enumerate(acts):
            app.key(drive.VK_RETURN)
            app.wait(lambda: app.title() != "Wasabi", "music", ui_test.SPEAKER_LIMIT)
            self.save(app, self.edit(app), title=f"Save {number}")
            self.says(app, SAVING)
            act()
            self.says(app, SAVED)
            time.sleep(0.5)
            self.assertEqual(app.title(), "Wasabi", f"it played again after {what}")
        app.close()

    def closing_setup(self):
        """Two files, saves held back, and a window that is enabled, as HH's is: what Wasabi does to that is looked at."""
        paths = self.flac(), self.flac("b.flac", ["TITLE=Other"])
        self.box.env["WASABI_TEST_SAVE_MS"] = "5000"
        app = self.start()
        user32.EnableWindow(app.window, True)
        return app, paths

    def test_20_save_after_close_was_asked_for(self):
        app, (a, b) = self.closing_setup()
        before = whole(b)
        self.save(app, self.edit(app), title="Saved")
        app.key(drive.VK_DOWN)
        box = self.edit(app)
        self.type(app, box, TITLE, "Too late")
        user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
        self.says(app, SAVING)
        self.press(app, box, VK_RETURN)
        self.assertEqual(self.message(app), "The changes to b.flac were not saved. Wasabi is closing.")
        self.assertFalse(user32.IsWindowEnabled(app.window), "the window takes input while it waits to close")
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself")
        self.assertIn("TITLE=Saved", flac_parts(a)[0])
        self.assertEqual(whole(b), before)

    def test_21_two_results_while_closing(self):
        app, (a, b) = self.closing_setup()
        with open(a, "rb"), open(b, "rb"):
            self.save(app, self.edit(app), title="One")
            app.key(drive.VK_DOWN)
            self.save(app, self.edit(app), title="Two")
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            app.wait(lambda: len(self.boxes(app)) == 2, "both failures")
            first = self.message(app)
            time.sleep(1)
            self.assertEqual(len(self.boxes(app)), 1, "the other result went unread")
            second = self.message(app)
        self.assertEqual(sorted(m.split()[3] for m in (first, second)), ["a.flac", "b.flac"])
        for said_there in (first, second):
            self.assertIn(CLOSING, said_there)
            self.assertNotIn("try again", said_there)
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself")

    def test_22_close_while_a_result_is_up(self):
        path = self.flac()
        app = self.start()
        with open(path, "rb"):
            self.save(app, self.edit(app), title="Never")
            box = self.dialog(app, "Wasabi")
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            time.sleep(1)
            self.assertTrue(user32.IsWindow(box), "the result went away unread")
            self.message(app)
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself")

    def test_28_a_closed_result_leaves_the_waiting_window_disabled(self):
        app, (a, b) = self.closing_setup()
        with open(a, "rb"):
            self.save(app, self.edit(app), title="Never")
            time.sleep(3)  # so that the second save still runs when the first has failed
            app.key(drive.VK_DOWN)
            self.save(app, self.edit(app), title="Last")
            self.dialog(app, "Wasabi")
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            app.send(0)
            self.message(app)
            app.send(0)
            self.assertFalse(user32.IsWindowEnabled(app.window), "the window takes input while it waits to close")
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself")
        self.assertIn("TITLE=Last", flac_parts(b)[0])

    def test_23_a_file_that_is_slow_to_read(self):
        self.flac()
        self.flac("b.flac", ["TITLE=Other"])
        self.box.env["WASABI_TEST_ASK_MS"] = "3000"
        app = self.start()
        self.choose_edit(app)
        self.assertEqual(self.dialogs(app), [], "the window waited for the file")
        self.says(app, READING)
        app.key(drive.VK_DOWN)
        self.choose_edit(app)  # this one instead
        box = self.dialog(app)
        self.assertEqual(self.dialogs(app)[0][1], "Song details: b.flac")
        self.assertNotEqual(said(app), READING)
        time.sleep(0.5)
        self.assertEqual(len(self.dialogs(app)), 1)
        self.press(app, box, VK_ESCAPE)
        self.gone(app, box)
        self.choose_edit(app)
        self.control(app, 0x2E)  # the row is gone before it has been read
        time.sleep(4)
        self.assertEqual(self.dialogs(app), [])
        self.assertNotEqual(said(app), READING)
        self.choose_edit(app)
        app.close()  # nothing waits for the read

    def test_24_its_turn_comes_while_it_is_saved(self):
        make_flac(self.box.path("a.flac"), ["TITLE=First"], seconds=6)
        self.flac("b.flac", ["TITLE=Second"])
        self.box.env["WASABI_TEST_SAVE_MS"] = "9000"
        app = self.start()
        app.key(drive.VK_RETURN)
        self.playing(app)
        app.key(drive.VK_DOWN)
        self.save(app, self.edit(app), title="Next")
        app.wait(lambda: app.title() == "Wasabi", "the first song to end", 30)
        self.assertIn("TITLE=Second", flac_parts(self.box.path("b.flac"))[0], "saved before the first song ended")
        app.wait(lambda: app.title() == "Next - Wasabi", "the saved song to play")
        app.close()

    def test_25_cut_marks_are_kept(self):
        self.flac()
        app = self.start(cut=True)
        app.key(drive.VK_RETURN)
        self.playing(app, 0)
        app.key(drive.VK_RIGHT)
        app.wait(lambda: self.clock(app) >= 5, "5 s on", ui_test.SPEAKER_LIMIT)
        app.key("I")
        app.key(drive.VK_RIGHT)
        app.key("O")
        app.key(VK_SPACE)
        time.sleep(1)
        marked = self.cut_panel(app)
        self.save(app, self.edit(app), title="Marked")
        self.says(app, SAVED)
        app.wait(lambda: self.cut_panel(app) == marked, "the marks and the waveform, as they were")
        app.close()

    def test_26_a_sorted_list_follows_the_song(self):
        for n in range(30):
            make_flac(self.box.path(f"{n:02}.flac"), [f"TITLE=s{n:02}"], seconds=1)
        app = self.start(sort="title")
        app.wait(lambda: "s29" in self.rows(app)[-1][0], "the titles")
        self.select(app, 0)
        self.save(app, self.edit(app), title="zzz")
        self.says(app, SAVED)

        def shown():
            reader = Accessible(app.window)
            try:
                child = next(c for c in range(reader.count(), 0, -1) if "zzz" in reader.name(c) and reader.role(c) == LISTITEM)
                place = reader.place(child)
                return bool(reader.state(child) & SELECTED) and bool(place) and place[3] > 0
            finally:
                reader.close()

        app.wait(shown, "the song to be in sight where it went")
        app.close()

    def test_27_a_long_title_shows_its_beginning(self):
        self.flac(comments=["TITLE=" + "long " * 80, "ARTIST=Ann"])
        app = self.start()
        box = self.edit(app)
        title = self.item(box, TITLE)

        def look(when):
            about = Focus(cb=ctypes.sizeof(Focus))

            def at_start():  # the program posts what takes the caret there, after the box has the keyboard
                user32.GetGUIThreadInfo(user32.GetWindowThreadProcessId(box, None), ctypes.byref(about))
                return (app.send(EM_GETSEL, window=title) >> 16, app.send(EM_GETFIRSTVISIBLE, window=title)) == (0, 0) \
                    and about.rect.left < 40 * app.scale

            app.wait(at_start, f"the beginning of the title, {when}", 5)
            self.assertEqual((app.send(EM_GETFIRSTVISIBLE, window=title), app.send(EM_GETSEL, window=title) >> 16), (0, 0), when)
            self.assertEqual(about.caret, title, when)
            self.assertLess(about.rect.left, 40 * app.scale, f"the caret is not at the start, {when}")

        app.wait(lambda: self.focus(app, box) == TITLE, "the title to have the keyboard")
        look("as it opens")
        for n in range(8):
            last = self.focus(app, box)
            self.press(app, box, VK_TAB)
            app.wait(lambda: self.focus(app, box) != last, "the next field")
            if n == 0:
                chosen = app.send(EM_GETSEL, window=self.item(box, ARTIST))
                self.assertEqual((chosen & 0xFFFF, chosen >> 16), (0, 3), "a short text is all selected, as Windows does it")
        app.wait(lambda: self.focus(app, box) == TITLE, "round to the title")
        look("after Tab")
        self.press(app, box, VK_ESCAPE)
        self.gone(app, box)
        app.close()

    def control(self, app, key):
        """Ctrl with a key, as ui_flac_test.py does."""
        self.holding(app, key, 0x11)

    def plain(self, app, key):
        """A key with nothing held: a Shift held at the real keyboard must not reach a test."""
        self.holding(app, key)

    def holding(self, app, key, *held):
        thread = user32.GetWindowThreadProcessId(app.window, None)
        mine = drive.kernel32.GetCurrentThreadId()
        ctypes.windll.user32.AttachThreadInput(mine, thread, True)
        try:
            state = (ctypes.c_ubyte * 256)()
            for one in held:
                state[one] = 0x80
            ctypes.windll.user32.SetKeyboardState(state)
            app.key(key)
            ctypes.windll.user32.SetKeyboardState((ctypes.c_ubyte * 256)())
        finally:
            ctypes.windll.user32.AttachThreadInput(mine, thread, False)

    def hand_over(self, app, path):
        """As a second copy of Wasabi passes a file from Explorer to the one that is open (as ui_cue_test.py does)."""
        data = struct.pack("<I", 1) + (path + "\0").encode("utf-16-le")

        class Message(ctypes.Structure):
            _fields_ = [("kind", ctypes.c_size_t), ("size", ctypes.c_uint32), ("at", ctypes.c_void_p)]

        held = ctypes.create_string_buffer(data, len(data))
        message = Message(0x31465257, len(data), ctypes.addressof(held))
        app.send(WM_COPYDATA, 0, ctypes.addressof(message))

    def test_29_the_list_is_replaced_while_the_dialog_is_open(self):
        path = self.flac()
        elsewhere = os.path.join(os.path.dirname(self.box.music), "elsewhere")  # not under the music folder
        os.makedirs(elsewhere)
        other = os.path.join(elsewhere, "b.flac")
        make_flac(other, ["TITLE=Elsewhere"])
        app = self.start()
        box = self.edit(app)
        self.hand_over(app, other)
        app.wait(lambda: [("Elsewhere" in n, "Alpha" in n) for n, _ in self.rows(app)] == [(True, False)], "the other folder's list")
        self.type(app, box, TITLE, "Kept")
        user32.PostMessageW(box, WM_COMMAND, OK, 0)  # Save clicked: the file from Explorer took the keyboard away
        self.gone(app, box)
        self.says(app, SAVED)
        self.assertIn("TITLE=Kept", flac_parts(path)[0])
        app.close()

    def test_30_not_over_the_question_about_deleting(self):
        path = self.flac()
        before = whole(path)
        self.box.env["WASABI_TEST_ASK_MS"] = "2000"
        app = self.start()
        self.choose_edit(app)
        user32.PostMessageW(app.window, WM_KEYDOWN, VK_DELETE, 0)
        question = self.dialog(app, "Wasabi")
        time.sleep(3)
        self.assertEqual([t for _, t in self.dialogs(app)], ["Wasabi"], "the editor opened over the question")
        user32.PostMessageW(question, WM_COMMAND, IDNO, 0)
        self.gone(app, question)
        self.assertEqual(whole(path), before)
        app.close()

    def test_31_a_menu_is_open_when_the_file_has_been_read(self):
        self.flac()
        self.box.env["WASABI_TEST_ASK_MS"] = "2000"
        app = self.start()
        self.choose_edit(app)
        Menu(app, keys=True)
        box = self.dialog(app)
        time.sleep(0.5)
        about = Focus(cb=ctypes.sizeof(Focus))
        user32.GetGUIThreadInfo(user32.GetWindowThreadProcessId(box, None), ctypes.byref(about))
        self.assertFalse(about.flags & GUI_INMENUMODE, "the dialog opened inside the menu's loop")
        self.press(app, box, VK_ESCAPE)
        self.gone(app, box)
        app.close()

    def test_32_a_read_only_song(self):
        path = self.flac()
        os.chmod(path, stat.S_IREAD)
        self.addCleanup(os.chmod, path, stat.S_IREAD | stat.S_IWRITE)
        app = self.start()
        self.choose_edit(app)
        self.says(app, "The file is read-only. Untick Read-only in its properties")
        self.assertEqual(self.dialogs(app), [])
        app.close()

    # ---- with the measured loudness

    def measure(self, app, then=MEASURED):
        Menu(app).choose(EVEN_OUT, MEASURE)
        app.wait(lambda: said(app) == then, f"'{then}', not '{said(app)}'", 60)

    def measured_files(self):
        """The file names that loudness.txt has."""
        path = os.path.join(self.box.data, "loudness.txt")
        if not os.path.exists(path):
            return set()
        with open(path, encoding="utf-8") as f:
            return {os.path.basename(line.split("\t")[0]) for line in f if "\t" in line}

    def listed(self, app, count):
        app.wait(lambda: len(self.rows(app)) == count, "the list")
        time.sleep(0.7)  # its own reading of the files

    def test_33_a_saved_song_keeps_what_was_measured(self):
        self.flac(comments=["TITLE=Alpha"])
        app = self.start()
        self.listed(app, 1)
        self.measure(app)
        self.save(app, self.edit(app), title="Anew")
        self.says(app, SAVED)
        self.measure(app, ALL_MEASURED)
        app.close()

    def test_34_windows_shutting_down_during_a_save_keeps_what_was_measured(self):
        path = self.flac(comments=["TITLE=Alpha"])
        self.box.env["WASABI_TEST_SAVE_MS"] = str(SLOW)
        app = self.start()
        self.listed(app, 1)
        self.measure(app)
        self.save(app, self.edit(app), title="Anew")
        self.says(app, SAVING)
        app.send(WM_ENDSESSION, 1, 0)  # returns when the save is done and all is let go of
        self.assertIn("TITLE=Anew", flac_parts(path)[0])
        app.kill()
        app = self.open()
        self.listed(app, 1)
        self.measure(app, ALL_MEASURED)
        app.close()

    def test_35_measuring_leaves_a_file_that_is_being_saved_alone(self):
        path = self.flac(comments=["TITLE=Alpha"])
        self.flac("b.flac", ["TITLE=Other"])
        self.box.env["WASABI_TEST_SAVE_MS"] = "8000"
        app = self.start()
        self.listed(app, 2)
        self.save(app, self.edit(app), title="Slow")
        self.says(app, SAVING)
        self.measure(app)
        self.assertEqual(self.measured_files(), {"b.flac"}, "the file that is being saved was opened")
        self.measure(app, STILL_SAVING)
        app.wait(lambda: said(app) == SAVED, "the save", 30)
        self.assertIn("TITLE=Slow", flac_parts(path)[0])
        self.measure(app)
        self.assertEqual(self.measured_files(), {"a.flac", "b.flac"})
        app.close()

    def test_36_a_song_saved_during_a_scan_is_measured_after(self):
        silence(self.box.path("b.wav"), 1200)  # takes a while
        os.link(self.box.path("b.wav"), self.box.path("b1.wav"))
        os.link(self.box.path("b.wav"), self.box.path("b2.wav"))
        for what, save_ms in (("the scan still runs", 500), ("the scan has ended", 20000)):
            with self.subTest(what):
                path = self.flac("z.flac", ["TITLE=Alpha"])
                store = os.path.join(self.box.data, "loudness.txt")
                if os.path.exists(store):
                    os.remove(store)
                self.box.env["WASABI_TEST_SAVE_MS"] = str(save_ms)
                app = self.start()
                self.listed(app, 4)
                self.select(app, 3)
                Menu(app).choose(EVEN_OUT, MEASURE)
                self.save(app, self.edit(app), title="Anew")
                app.wait(lambda: "TITLE=Anew" in flac_parts(path)[0], "the save", 40)
                app.wait(lambda: "z.flac" in self.measured_files(), "the saved song to be measured", 60)
                app.wait(lambda: len(self.measured_files()) == 4, "all of them", 60)
                self.assertNotIn("could not be read", said(app))
                app.close()

    def command(self, app, verb):
        """As a second start of Wasabi with --play or --pause."""
        class Message(ctypes.Structure):
            _fields_ = [("kind", ctypes.c_size_t), ("size", ctypes.c_uint32), ("at", ctypes.c_void_p)]

        data = ctypes.create_string_buffer(struct.pack("<iii", 1, verb, 0), 12)
        message = Message(COMMANDS, 12, ctypes.addressof(data))
        self.assertEqual(app.send(WM_COPYDATA, 0, ctypes.addressof(message)), 1)
        time.sleep(0.1)

    def saving_what_plays(self):
        self.flac()
        self.box.env["WASABI_TEST_SAVE_MS"] = str(SLOW)
        app = self.start()
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() != "Wasabi", "music", ui_test.SPEAKER_LIMIT)
        self.save(app, self.edit(app), title="Slow")
        self.says(app, SAVING)  # said once the file has been let go of
        return app

    def test_38_pause_from_another_start_during_a_save_is_kept(self):
        app = self.saving_what_plays()
        self.command(app, PAUSE)
        self.says(app, SAVED)
        time.sleep(1)
        self.assertEqual(app.title(), "Wasabi", "it played again although --pause was sent")
        app.close()

    def test_39_play_from_another_start_does_not_lose_the_song_that_is_saved(self):
        app = self.saving_what_plays()
        self.command(app, PLAY)
        self.says(app, SAVED)
        app.wait(lambda: app.title().endswith("Slow - Wasabi"), f"the song to come back, not '{app.title()}'", ui_test.SPEAKER_LIMIT)
        app.close()

    def test_37_a_failed_save_comes_back_also_after_the_list_was_replaced(self):
        path = self.flac()
        before = whole(path)
        elsewhere = os.path.join(os.path.dirname(self.box.music), "elsewhere")
        os.makedirs(elsewhere)
        other = os.path.join(elsewhere, "b.flac")
        make_flac(other, ["TITLE=Elsewhere"])
        app = self.start()
        box = self.edit(app)
        self.hand_over(app, other)
        app.wait(lambda: [("Elsewhere" in n, "Alpha" in n) for n, _ in self.rows(app)] == [(True, False)], "the other folder's list")
        create = ctypes.windll.kernel32.CreateFileW
        create.restype = wintypes.HANDLE
        held = create(path, 0x80000000, 0, None, 3, 0, None)  # as a program that shares it with nothing
        self.assertNotEqual(held, wintypes.HANDLE(-1).value)
        try:
            self.type(app, box, TITLE, "Kept")
            user32.PostMessageW(box, WM_COMMAND, OK, 0)
            self.gone(app, box)
            self.assertIn("were not saved", self.message(app))
            box = self.dialog(app)
            self.assertEqual(self.read(app, self.item(box, TITLE)), "Kept", "what was typed is gone")
        finally:
            drive.kernel32.CloseHandle(wintypes.HANDLE(held))
        self.assertEqual(whole(path), before)
        user32.PostMessageW(box, WM_COMMAND, OK, 0)
        self.gone(app, box)
        self.says(app, SAVED)
        self.assertIn("TITLE=Kept", flac_parts(path)[0])
        app.close()


def main():
    global FAKE
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    ui_test.PROGRAM = os.path.abspath(sys.argv[1])
    FAKE = os.path.join(os.path.dirname(os.path.dirname(ui_test.PROGRAM)), "fake", "WasabiFake.exe")
    sys.stdout.reconfigure(encoding="utf-8", errors="replace", line_buffering=True)
    drive.require_desktop()
    real = drive.RealFolders()
    tests = unittest.defaultTestLoader.loadTestsFromTestCase(Tests)
    result = unittest.TextTestRunner(stream=sys.stdout, verbosity=2).run(tests)
    real.report()
    isolated = drive.isolation_report()
    sys.exit(not (result.wasSuccessful() and isolated))


if __name__ == "__main__":
    main()
