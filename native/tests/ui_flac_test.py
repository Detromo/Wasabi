r"""Recording, and what is made of a recording afterwards, in the real window. No microphone and no sound card is
recorded: run.ps1 builds build\test\fake\WasabiFake.exe, the test build with fake_recorder.cpp for its recorder.
Usage: ui_flac_test.py <test build of Wasabi.exe>   (the stand-in build is looked for beside that build's folder)

As ui_test.py, whose helpers it uses: a hidden desktop, no global hotkeys, volume 0. MUTE and GAIN are never clicked:
they are the real microphone's.
"""
import contextlib
import ctypes
from ctypes import wintypes
import os
import shutil
import stat
import sys
import time
import unittest

import drive
import ui_test
from ui_options_test import PANEL, SLEEP_OFF, Accessible, Menu, client_point, menu_of, said, silence, sleep_menu
from drive import user32
from ui_test import WindowTest

LONG, SHORT = 2400, 3  # seconds of "recording": the long one takes some seconds to make into FLAC
TOO_SOON = "this PC made the FLAC before the test could act during it: raise LONG in ui_flac_test.py"
WM_HOTKEY, WM_COPYDATA, HOTKEY_RECORD, HOTKEY_NEXT = 0x312, 0x4A, 1, 5
START = "Recording other programs, not Wasabi"
CONVERSION = 120  # at most this long for that
WM_CLOSE, WM_ENDSESSION = 0x10, 0x16
NOT_MADE = "Not made into FLAC. Your recording is safe as a WAV file"
STILL = "Still making the FLAC of that file"


class Tests(WindowTest):
    def nothing_recorded(self):
        """Here the stand-in does record: nothing but its own files may be there."""
        self.assertEqual([n for n in self.box.recorded() if not n.startswith(("fake ", "other."))], [])

    def start(self, seconds=LONG, spare=None, bad=False, minute=None, **settings):
        self.box.env["FAKE_SECONDS"] = str(seconds)
        if spare is not None:
            self.box.env["WASABI_TEST_SPARE_MB"] = str(spare)
        if bad:
            self.box.env["FAKE_BAD"] = "1"
        if minute:
            self.box.env["WASABI_TEST_MINUTE_MS"] = str(minute)
        self.box.write_settings(**({"record_flac": True, "folder": self.box.recordings} | settings))
        return self.open()

    def file(self, name):
        return os.path.join(self.box.recordings, name)

    def record(self, app):
        """Record and stop: what follows finds the FLAC in the making."""
        app.key("R")
        app.wait(lambda: os.path.exists(self.file("fake 1.wav")) and app.title() != "Wasabi", "the recording", 30)
        app.key("R")

    def made(self, app, wav_goes=True):
        app.wait(lambda: os.path.exists(self.file("fake 1.flac")) and not (wav_goes and os.path.exists(self.file("fake 1.wav"))),
                 "the FLAC", CONVERSION)

    def making(self):
        self.assertTrue(os.path.exists(self.file("fake 1.wav")), TOO_SOON)

    @contextlib.contextmanager
    def while_making(self):
        """For what only holds while the FLAC is being made: a failure after it is done says that instead."""
        try:
            yield
            self.making()
        except Exception as error:
            if not os.path.exists(self.file("fake 1.wav")):
                raise self.failureException(TOO_SOON) from error
            raise

    def hotkey(self, app, which=HOTKEY_RECORD):
        user32.PostMessageW(app.window, WM_HOTKEY, which, 0)

    def rows(self, app):
        reader = Accessible(app.window)
        try:
            return [reader.name(c) for c in range(1, reader.count() + 1) if "fake" in reader.name(c) and reader.role(c) == 34]
        finally:
            reader.close()

    def test_01_a_flac_is_made(self):
        app = self.start()
        app.key("R")
        app.wait(lambda: "RECORDING MIC" in said(app), "what is recorded, under the title", 30)
        self.assertNotIn("Locked", said(app))
        self.assertIn("Locked while recording", menu_of(app)["Recording"][2])
        app.key("R")
        self.assertEqual(said(app), "Saved fake 1.wav. Making the FLAC\u2026")
        with self.while_making():
            app.wait(lambda: not said(app).startswith("Saved"), "the message to go")
            self.assertIn("Making the FLAC\u2026", said(app), "nothing shows that it is still at work")
        self.made(app)
        app.wait(lambda: said(app) == "Saved fake 1.flac", "the news")
        self.assertNotIn("Making", said(app))
        app.close()

    def test_02_bookmarks_move_and_rename_waits(self):
        app = self.start()
        self.record(app)
        with self.while_making():
            app.key(drive.VK_F2)
            self.assertEqual(said(app), STILL)
            self.assertFalse(app.edit_box("fake 1"), "the file can be renamed while it is read")
        app.key(drive.VK_RETURN)  # playing it is fine
        app.wait(lambda: app.title() == "fake 1 - Wasabi", "the WAV to play")
        app.key("N")
        app.wait(lambda: list(self.box.bookmarks()) == ["fake 1.wav"], "a bookmark in the WAV")
        self.making()
        self.made(app)
        app.wait(lambda: list(self.box.bookmarks()) == ["fake 1.flac"], "the bookmark to follow")
        self.assertEqual(app.title(), "fake 1 - Wasabi", "playing did not go on")
        app.close()
        self.assertTrue(self.box.read_json()["last_file"].endswith("fake 1.flac"))

    def test_03_undo_afterwards_brings_back_the_flac(self):
        app = self.start()
        self.record(app)
        self.control(app, 0x2E)  # Ctrl+Del: off the list; the file stays
        app.wait(lambda: not self.rows(app), "the row to go")
        self.making()
        self.made(app)
        self.control(app, ord("Z"))
        app.wait(lambda: len(self.rows(app)) == 1, "the row to come back")
        app.key(drive.VK_DOWN)
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "fake 1 - Wasabi", "the row to play: it names a file that is there")
        app.close()
        self.assertTrue(self.box.read_json()["last_file"].endswith("fake 1.flac"), "Ctrl+Z brought back the WAV")

    def test_04_what_is_being_typed_survives(self):
        silence(self.file("other.wav"), 5)
        app = self.start()
        self.record(app)
        app.key(drive.VK_DOWN)  # to "other"
        app.key(drive.VK_F2)
        box = app.edit_box("other")
        self.assertTrue(box, "no box to type in")
        app.set_text(box, "half a na")
        self.making()
        self.made(app)
        time.sleep(1)
        self.assertEqual(app.edit_box("half a na"), box, "what was typed is gone")
        app.key(0x1B, box)
        app.close()

    def test_05_a_wav_that_cannot_be_deleted_stays(self):
        app = self.start()
        self.record(app)
        wav = self.file("fake 1.wav")
        os.chmod(wav, stat.S_IREAD)
        self.addCleanup(lambda: os.path.exists(wav) and os.chmod(wav, stat.S_IWRITE))
        self.made(app, wav_goes=False)
        app.wait(lambda: said(app) == "FLAC saved. The WAV could not be deleted", "the news", 30)
        app.wait(lambda: sorted(n.split(",")[0] for n in self.rows(app)) == ["fake 1.flac", "fake 1.wav"],
                 "two rows that can be told apart")
        app.close()
        self.assertTrue(os.path.exists(wav))

    def test_06_closing_waits_silently(self):
        silence(self.file("other.wav"), 600)
        app = self.start()
        self.record(app)
        app.key(drive.VK_DOWN)
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "other - Wasabi", "music")
        app.key(drive.VK_RIGHT)  # 5 s on, whether or not the sound card is open yet
        reader = Accessible(app.window)
        clock = reader.find("Time played or time left")
        before = (f"before closing: playing {app.title() != 'Wasabi'}, title {app.title()!r}, clock {reader.value(clock)!r}, "
                  f"on screen {said(app)!r}")  # for the failure of the place saved, which once was 0
        reader.close()
        with self.while_making():
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            app.wait(lambda: said(app).startswith("Finishing the FLAC"), "to be told why the window stays")
            self.assertEqual(app.title(), "Wasabi", "music plays on in a window that takes no input")
            saved = self.box.read_json()
            self.assertTrue(saved["last_file"].endswith("other.wav") and saved["last_at"] > 0,
                            f"not saved before the wait: {saved.get('last_file')}, {saved.get('last_at')}; {before}")
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself", CONVERSION)
        self.assertTrue(os.path.exists(self.file("fake 1.flac")))
        self.assertFalse(os.path.exists(self.file("fake 1.wav")))

    def test_07_windows_shutting_down_keeps_the_wav(self):
        app = self.start()
        self.record(app)
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == "fake 1 - Wasabi", "the WAV to play")
        self.making()
        app.send(WM_ENDSESSION, 1, 0)
        self.assertTrue(os.path.exists(self.file("fake 1.wav")), "the recording is gone")
        self.assertFalse(os.path.exists(self.file("fake 1.flac")), "it waited for the FLAC")
        self.assertTrue(self.box.read_json()["last_file"].endswith("fake 1.wav"))

    def test_08_a_full_disk_keeps_the_wav(self):
        spare = 999999  # MB that must stay free
        if shutil.disk_usage(self.box.recordings).free >= spare << 20:
            self.skipTest("more than 976 GB are free")
        app = self.start(SHORT, spare=spare)
        self.record(app)
        self.stays(app, NOT_MADE)

    def test_09_a_failed_conversion_is_told_until_seen(self):
        app = self.start(SHORT, bad=True)
        self.record(app)
        self.stays(app, NOT_MADE)

    def stays(self, app, message):
        app.wait(lambda: said(app).startswith(message), "the failure")
        time.sleep(4.5)  # longer than an ordinary message stays
        self.assertTrue(said(app).startswith(message), f"the message is gone: {said(app)}")
        app.click(*PANEL)
        self.assertNotIn("Not made", said(app))
        self.assertTrue(os.path.exists(self.file("fake 1.wav")))
        self.assertFalse(os.path.exists(self.file("fake 1.flac")))
        app.close()

    def test_10_other_programs_and_the_sleep_timer(self):
        app = self.start(SHORT, minute=100, record_playing=True, record_flac=False)
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        level = reader.find("Microphone level")
        app.key("R")
        self.assertRegex(said(app), rf"^{START}(\. Heard on: .+)?$")
        app.click(*PANEL)
        app.wait(lambda: "RECORDING OTHER PROGRAMS" in said(app), "what is recorded, under the title")
        self.assertEqual(reader.value(level), "", "the microphone is shown as in use")
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: said(app) == "Sleep time is up. Recording goes on until you stop it", "the news", 30)
        time.sleep(4.5)
        self.assertEqual(said(app), "Sleep time is up. Recording goes on until you stop it")
        app.click(*PANEL)
        self.assertIn("RECORDING OTHER PROGRAMS", said(app), "the sleep timer ended the recording")
        app.key("R")
        app.wait(lambda: said(app) == "Saved fake 1.wav", "the recording")
        app.close()

    def test_11_time_is_up_goes_by_itself_and_with_the_recording(self):
        app = self.start(SHORT, minute=100, record_flac=False)
        up = "Sleep time is up. Recording goes on until you stop it"
        app.key("R")
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: said(app) == up, "the news", 30)
        began = time.monotonic()
        app.wait(lambda: "RECORDING MIC" in said(app), "what is recorded to show again by itself", 40)
        self.assertGreater(time.monotonic() - began, 20, "gone too soon to be read")
        self.assertEqual(app.title(), "Recording")
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: said(app) == up, "the news", 30)
        self.hotkey(app)
        app.wait(lambda: said(app) == "Saved fake 1.wav", "the recording to end")
        time.sleep(4.5)
        self.assertNotIn("Sleep time", said(app), "still says that the recording goes on")
        app.close()

    def test_12_a_failure_not_yet_seen_stays(self):
        silence(self.file("fake 0.wav"), 120)  # first in the list
        app = self.start(SHORT, bad=True, minute=600)
        self.record(app)
        app.wait(lambda: said(app).startswith(NOT_MADE), "the failure")
        Menu(app).choose("Recording", "Save smaller files, same quality (FLAC)")  # the menu leaves it be

        def still(after):
            time.sleep(4.5)
            self.assertTrue(said(app).startswith(NOT_MADE), f"gone after {after}: {said(app)}")

        self.hotkey(app)
        app.wait(lambda: app.title() == "Recording", "the second recording")
        still("the record hotkey")
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: sleep_menu(app) == SLEEP_OFF, "the time to be up", 30)
        still("the time was up while recording")
        self.hotkey(app)
        app.wait(lambda: app.title() == "Wasabi", "the end of the recording")
        still("the recording ended")
        self.hotkey(app, HOTKEY_NEXT)
        app.wait(lambda: app.title() == "fake 0 - Wasabi", "music", 60)
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: app.title() == "Wasabi", "the sleep timer to stop it", 30)
        still("the sleep timer stopped the music")
        app.click(*PANEL)
        self.assertNotIn("Not made", said(app))
        app.close()

    def test_13_closing_ends_a_recording_that_is_not_to_be_a_flac(self):
        app = self.start()
        self.record(app)
        with self.while_making():
            Menu(app).choose("Recording", "Save smaller files, same quality (FLAC)")
            self.hotkey(app)
            app.wait(lambda: app.title() == "Recording", "the second recording")
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            app.wait(lambda: said(app).startswith("Finishing the FLAC"), "to be told why the window stays")
            self.assertNotEqual(app.title(), "Recording", "it records on in a window that takes no input")
        app.wait(lambda: not user32.IsWindow(app.window), "Wasabi to close by itself", CONVERSION)
        self.assertTrue(os.path.exists(self.file("fake 2.wav")))

    def test_14_while_it_waits_it_can_be_brought_up(self):
        app = self.start()
        self.record(app)
        user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
        user32.IsIconic.argtypes = [wintypes.HWND]

        def height():
            rect = wintypes.RECT()
            user32.GetWindowRect(app.window, ctypes.byref(rect))
            return rect.bottom - rect.top

        data = (ctypes.c_size_t * 3)(0, 0, 0)  # an empty COPYDATASTRUCT: Windows carries no other
        with self.while_making():
            full = height()
            app.click(*client_point(app, "Shrink to a strip, or back"))
            self.assertLess(height(), full / 2, "no strip")
            user32.PostMessageW(app.window, WM_CLOSE, 0, 0)
            app.wait(lambda: height() > full / 2, "the strip to open, to say why it stays", 5)
            for what, message, which in (("the record hotkey", WM_HOTKEY, HOTKEY_RECORD), ("files from Explorer", WM_COPYDATA, 0)):
                user32.ShowWindow(app.window, 6)  # minimized
                self.assertTrue(user32.IsIconic(app.window))
                user32.PostMessageW(app.window, message, which, 0) if message == WM_HOTKEY else app.send(message, 0, ctypes.addressof(data))
                app.wait(lambda: not user32.IsIconic(app.window), f"{what} to bring the window up", 5)

    def control(self, app, key):
        """Ctrl with a key: Wasabi asks Windows whether Ctrl is down, so the test desktop's keyboard says so."""
        keyboard = drive.kernel32, ctypes.windll.user32
        thread = keyboard[1].GetWindowThreadProcessId(app.window, None)
        mine = drive.kernel32.GetCurrentThreadId()
        user32.AttachThreadInput(mine, thread, True)
        try:
            state = (ctypes.c_ubyte * 256)()
            state[0x11] = 0x80
            user32.SetKeyboardState(state)
            app.key(key)
            user32.SetKeyboardState((ctypes.c_ubyte * 256)())
        finally:
            user32.AttachThreadInput(mine, thread, False)


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    build = os.path.dirname(os.path.dirname(os.path.abspath(sys.argv[1])))
    ui_test.PROGRAM = os.path.join(build, "fake", "WasabiFake.exe")
    if not os.path.isfile(ui_test.PROGRAM):
        sys.exit(f"There is no stand-in build at {ui_test.PROGRAM}: run.ps1 makes it")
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
