"""Drives the real Wasabi through its window and checks what it writes. Usage: ui_test.py <test build of Wasabi.exe>

Volume 0, no global hotkeys, no microphone. Nothing is deleted or sent to the Recycle Bin. See drive.py for why it is
safe beside a Wasabi that is already open. The test window is on a hidden desktop and is never seen.
"""
import array
import contextlib
import os
import sys
import time
import unittest
import wave

import drive
from drive import Failed, Sandbox, Wasabi

PROGRAM = None
RATE = 44100
SPEAKER_LIMIT = 60  # seconds; Windows has been seen to need 35 to open the speaker

# Places in the Glass Classic skin (skin.cpp), in its 96 dpi pixels
SHUFFLE, REPEAT = (247, 145), (285, 145)
EQ_TOP = 164 + 43  # where an equalizer slider is at +12; 60 lower it is at -12
EQ_ON, EQ_FLAT = (223, 178), (264, 178)
VOLUME_HALF = (193 + 170 / 2, 102)

# Messages from outside the window (shell.h). Never send id 1: that is the record hotkey.
WM_COMMAND, WM_HOTKEY, WM_MEDIA, TASKBAR_CLICK = 0x111, 0x312, 0x8005, 0x1800
PLAY, STOP, PREVIOUS, NEXT = 2, 3, 4, 5
VK_MEDIA_NEXT, VK_MEDIA_PREVIOUS, VK_MEDIA_STOP = 0xB0, 0xB1, 0xB2


def tone(path, seconds, seed=1):
    """A quiet stereo WAV in which every sample depends on its place, so that a cut part can be recognised."""
    samples = array.array("h", (((i * 31 * seed) % 4001) - 2000 for i in range(int(RATE * seconds) * 2)))
    with wave.open(path, "wb") as f:
        f.setparams((2, 2, RATE, 0, "NONE", ""))
        f.writeframes(samples.tobytes())


def frames(path):
    with wave.open(path, "rb") as f:
        data = f.readframes(f.getnframes())
        if len(data) != f.getnframes() * 4:
            raise ValueError("still being written")
        return data


def listed(path):
    """The file names in an M3U playlist."""
    with open(path, encoding="utf-8-sig") as f:
        return [os.path.basename(line.strip()) for line in f if line.strip() and not line.startswith("#")]


class WindowTest(unittest.TestCase):
    def setUp(self):
        self.box = Sandbox(PROGRAM)
        self.addCleanup(self.box.remove)  # runs after the program has been ended
        self.addCleanup(self.nothing_recorded)  # and this before the folder goes

    def nothing_recorded(self):
        self.assertEqual(self.box.recorded(), [], "the test copy recorded from the microphone")

    def open(self, *arguments):
        app = Wasabi(self.box, *arguments)
        self.addCleanup(app.kill)
        return app

    def mark_when_read(self, app):
        """Steps 5 s into the selected file, once its length is known, and returns that; a bookmark shows where."""
        def stepped():
            app.key(drive.VK_RIGHT)
            app.key("N")
            at = next(iter(self.box.bookmarks().values()))
            app.key("N")  # away again
            app.wait(lambda: not self.box.bookmarks(), "the bookmark to be removed")
            return at[0]

        return app.wait(stepped, "the length of the file to be read")


class Tests(WindowTest):
    def test_01_speaker_opens_and_queued_file_plays_next(self):
        for seed, name in enumerate(("a.wav", "b.wav", "c.wav"), 1):
            tone(self.box.path(name), 3 if name == "a.wav" else 30, seed)
        self.box.write_settings()
        app = self.open()
        app.key(drive.VK_DOWN)
        app.key(drive.VK_DOWN)
        app.key("Q")  # c is queued
        app.key(drive.VK_UP)
        app.key(drive.VK_UP)
        began = time.monotonic()
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "a - Wasabi", "the title to name the file that was started")

        def heard():  # a bookmark records how far the sound has got; it stays 0 until the speaker is open
            app.key("N")
            if app.title() == "Wasabi":
                raise Failed("Wasabi stopped instead of playing: no working speaker?")
            now = time.monotonic()
            times = [t for all_of_one in self.box.bookmarks().values() for t in all_of_one]
            return next(((t, now) for t in times if t > 0.4), None)

        position, seen = app.wait(heard, "sound to start playing", SPEAKER_LIMIT)
        opening = max(0.0, seen - began - position)
        print(f"\nSPEAKER: {'SLOW, ' if opening > 5 else ''}opened in about {opening:.1f} s", flush=True)
        note = os.environ.get("WASABI_TEST_NOTE")  # run.ps1 repeats it in its last line
        if note and opening > 5:
            with open(note, "w", encoding="utf-8") as f:
                f.write(f"speaker SLOW (opened in about {opening:.1f} s)\n")
        app.wait(lambda: app.title() == "c - Wasabi", "the queued file c to play after a, not b", 30)
        app.close()

    def test_02_starts_and_closes_cleanly(self):
        tone(self.box.path("a.wav"), 1)
        self.box.write_settings()
        app = self.open()
        self.assertEqual(app.title(), "Wasabi")
        app.close()
        saved = self.box.read_json()
        self.assertEqual(saved["volume"], 0)
        self.assertEqual(saved["folder"], self.box.music)
        self.assertIn("sort", saved, "the program did not save its settings")  # the test itself never writes this one

    def test_03_settings_are_saved_and_read_after_a_restart(self):
        tone(self.box.path("a.wav"), 1)
        self.box.write_settings()
        app = self.open()
        app.click(*SHUFFLE)
        app.click(*REPEAT)
        app.key(drive.VK_FASTER)
        app.key("E")
        app.close()
        expected = {"shuffle": True, "repeat": "all", "speed": 1.25, "eq_open": True}
        saved = self.box.read_json()
        self.assertEqual({k: saved[k] for k in expected}, expected)
        app = self.open()
        app.key(drive.VK_FASTER)  # one step on from what it read
        app.click(*REPEAT)
        app.close()
        expected |= {"speed": 1.5, "repeat": "one"}
        saved = self.box.read_json()
        self.assertEqual({k: saved[k] for k in expected}, expected)

    def test_04_equalizer(self):
        self.box.write_settings(eq_open=True)
        app = self.open()
        app.click(28, EQ_TOP)        # first band, all the way up
        app.click(56, EQ_TOP + 60)   # second band, all the way down
        app.click(324, EQ_TOP + 15)  # PRE, half way up
        app.click(352, EQ_TOP)       # BAL, all the way to the right
        app.close()
        saved = self.box.read_json()
        self.assertEqual(saved["eq_bands"], [12, -12] + [0] * 8)
        self.assertEqual((saved["eq"], saved["preamp"], saved["balance"]), (True, 6, 100))
        app = self.open()
        app.click(*EQ_ON)  # off again, sliders kept
        app.close()
        saved = self.box.read_json()
        self.assertEqual((saved["eq"], saved["eq_bands"][:2], saved["preamp"]), (False, [12, -12], 6))
        app = self.open()
        app.click(*EQ_FLAT)
        app.close()
        saved = self.box.read_json()
        self.assertEqual((saved["eq_bands"], saved["preamp"]), ([0] * 10, 0))

    def test_05_volume_slider(self):
        self.box.write_settings()  # nothing plays in this test
        app = self.open()
        app.click(*VOLUME_HALF)
        app.close()
        self.assertIn(self.box.read_json()["volume"], range(49, 52))

    def test_06_clip(self):
        original = self.box.path("a.wav")
        tone(original, 12)
        with open(original, "rb") as f:
            before = f.read()
        self.box.write_settings(cut=True, boost=False)
        app = self.open()
        self.assertEqual(self.mark_when_read(app), 5)
        app.key("I")  # from 5 s
        app.key(drive.VK_RIGHT)
        app.key("O")  # to 10 s
        app.key("S")
        clip = self.box.path("a clip.wav")
        app.wait(lambda: len(frames(clip)) == 5 * RATE * 4, "a finished 5 s clip beside the original")
        app.close()
        self.assertTrue(frames(clip) == frames(original)[5 * RATE * 4:10 * RATE * 4], "the clip is not seconds 5 to 10")
        with open(original, "rb") as f:
            self.assertTrue(f.read() == before, "the original file was changed")

    def test_07_bookmark(self):
        tone(self.box.path("a.wav"), 12)
        self.box.write_settings(cut=True)
        app = self.open()
        self.assertEqual(self.mark_when_read(app), 5)
        app.key("N")
        app.wait(lambda: self.box.bookmarks() == {"a.wav": [5]}, "a bookmark at 5 s")
        app.close()
        app = self.open()

        def jumped_and_removed():  # N where the bookmark is takes it away: so it was read, and jumping went to it
            app.key(drive.VK_PERIOD)
            app.key("N")
            if not self.box.bookmarks():
                return True
            app.key("N")  # still at the start: take back the one just added

        app.wait(jumped_and_removed, "the jump to the saved bookmark")
        app.close()
        self.assertEqual(self.box.bookmarks(), {})

    def test_08_queue_is_kept(self):
        for name in ("a.wav", "b.wav", "c.wav"):
            tone(self.box.path(name), 1)
        self.box.write_settings()
        queue = os.path.join(self.box.data, "queue.m3u8")
        app = self.open()
        app.key(drive.VK_DOWN)
        app.key(drive.VK_DOWN)
        app.key("Q")
        app.close()
        self.assertEqual(listed(queue), ["c.wav"])
        app = self.open()
        app.close()  # untouched: it stays only if it was read
        self.assertEqual(listed(queue), ["c.wav"])
        app = self.open()
        app.key(drive.VK_DOWN)
        app.key(drive.VK_DOWN)
        app.key("Q")  # out again
        app.close()
        self.assertFalse(os.path.exists(queue), "the empty queue was not removed")

    def test_09_rename(self):
        old, new = self.box.path("a.wav"), self.box.path("Zoë 日本.wav")
        tone(old, 12)
        tone(self.box.path("b.wav"), 1)
        with open(old, "rb") as f:
            content = f.read()
        self.box.write_settings(cut=True)
        app = self.open()
        self.mark_when_read(app)
        app.key("N")
        app.wait(lambda: self.box.bookmarks() == {"a.wav": [5]}, "a bookmark to follow the file")
        app.key(drive.VK_F2)
        box = app.edit_box("a")
        self.assertTrue(box, "F2 did not open a box with the file name")
        app.set_text(box, "Zoë 日本")
        app.key(drive.VK_RETURN, box)
        app.wait(lambda: os.path.exists(new), "the file to have its new name")
        app.close()
        self.assertFalse(os.path.exists(old))
        with open(new, "rb") as f:
            self.assertTrue(f.read() == content, "renaming changed the file")
        self.assertEqual(self.box.bookmarks(), {"zoë 日本.wav": [5]})

    def test_10_playlist_file(self):
        for name in ("a.wav", "b.wav", "c.wav"):
            tone(self.box.path(name), 20)
        playlist = self.box.path("list.m3u8")
        text = "#EXTM3U\nc.wav\nb.wav\n"
        with open(playlist, "w", encoding="utf-8", newline="") as f:
            f.write(text)
        self.box.write_settings()
        app = self.open(playlist)
        app.wait(lambda: app.title() == "c - Wasabi", "the first file of the playlist to start")
        app.close()
        self.assertEqual(os.path.normcase(self.box.read_json()["list_file"]), os.path.normcase(playlist))
        app = self.open()  # without the file named: it opens the same playlist again
        app.key(drive.VK_DOWN)
        app.key("Q")
        app.close()
        self.assertEqual(listed(os.path.join(self.box.data, "queue.m3u8")), ["b.wav"], "the second row is not b.wav")
        with open(playlist, encoding="utf-8", newline="") as f:
            self.assertEqual(f.read(), text, "the playlist file was rewritten")

    def test_11_damaged_settings_do_not_stop_it_starting(self):
        with open(self.box.settings_file(), "w", encoding="utf-8") as f:
            f.write('{"volume": 0, "hotkey": "off", "folder": ')  # cut off half way
        # Damaged settings mean the defaults, which take global keys, and those are shared with your desktop: held here
        # only while the copy starts (it asks once), so a press of yours in that second does nothing.
        with held_hotkeys():
            app = self.open()
        self.assertEqual(app.title(), "Wasabi")
        app.close()
        saved = self.box.read_json()
        self.assertEqual((saved["volume"], saved["hotkey"], saved["folder"]), (70, "Ctrl+Alt+R", ""))


    def test_12_media_keys_work_when_not_recording(self):
        # Ignoring them while recording cannot be tested: no test records from the microphone.
        for name in ("a.wav", "b.wav"):
            tone(self.box.path(name), 30)
        self.box.write_settings()
        app = self.open()
        app.key(drive.VK_RETURN)
        for way, message, wparam in (("hotkey", WM_HOTKEY, NEXT), ("media controls", WM_MEDIA, PREVIOUS),
                                     ("taskbar button", WM_COMMAND, TASKBAR_CLICK << 16 | NEXT),
                                     ("key in the window", drive.WM_KEYDOWN, VK_MEDIA_PREVIOUS),
                                     ("key in the window", drive.WM_KEYDOWN, VK_MEDIA_NEXT),
                                     ("hotkey", WM_HOTKEY, PREVIOUS)):
            before = app.title()
            app.send(message, wparam)
            expected = "b - Wasabi" if before == "a - Wasabi" else "a - Wasabi"
            self.assertEqual(app.title(), expected, f"the {way} did not change the track")
        app.send(WM_HOTKEY, STOP)
        self.assertEqual(app.title(), "Wasabi", "the Stop hotkey did not stop")
        app.send(WM_HOTKEY, PLAY)
        self.assertEqual(app.title(), "a - Wasabi", "the Play hotkey did not play")
        app.key(VK_MEDIA_STOP)
        self.assertEqual(app.title(), "Wasabi")
        app.close()


@contextlib.contextmanager
def held_hotkeys():
    """Keeps Wasabi's default global keys to this test, so that the copy cannot have them: otherwise a press by the
    person at the PC could start it recording. A key another program has is safe already; any other refusal fails."""
    keys = [(3, ord("R"))] + [(0, media) for media in (0xB3, 0xB2, 0xB1, 0xB0)]  # Ctrl+Alt+R, the media keys
    held = []
    try:
        for i, (modifiers, key) in enumerate(keys, 1):
            if drive.user32.RegisterHotKey(None, i, modifiers | 0x4000, key):
                held.append(i)
            elif (code := drive.ctypes.get_last_error()) != 1409:  # ERROR_HOTKEY_ALREADY_REGISTERED
                raise Failed(f"could not hold global key {key:#x}: Windows error {code}")
        yield
    finally:
        for i in held:
            drive.user32.UnregisterHotKey(None, i)


def main():
    global PROGRAM
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    PROGRAM = os.path.abspath(sys.argv[1])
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
