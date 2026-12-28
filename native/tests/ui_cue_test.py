"""Cue sheets and Opus files in the real window. Usage: ui_cue_test.py <test build of Wasabi.exe>

As ui_test.py, whose helpers it uses: volume 0, no global hotkeys, no microphone, a hidden desktop. Delete is never
pressed. Titles are read from the window title and from the playlists Wasabi writes.
"""
import ctypes
import os
import shutil
import struct
import subprocess
import sys
import time
import unittest

import drive
import ui_test
from ui_test import RATE, SPEAKER_LIMIT, WindowTest, frames, listed, tone

SAMPLES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "samples")
REFRESH = (96, 164 + 190 - 28 + 9)  # with only the main panel and the playlist
REFRESH_BELOW_CUT = (96, 164 + 150 + 190 - 28 + 9)
CUT_OUT = (266, 164 + 135)  # the button of that name, with only the main and CUT panels above it
# Tracks of 12, 25 and 23 s in a file of 60 s (75 parts to the second), and one that starts after its end
STARTS = ("00:00:00", "00:12:00", "00:37:00", "05:00:00")
TITLES = ("One", "Two", "Three", "Four")


def sheet(path, sound="album.wav", starts=STARTS[:3], titles=TITLES):
    lines = ['PERFORMER "Band"', f'FILE "{sound}" WAVE']
    for number, start in enumerate(starts, 1):
        lines += [f"  TRACK {number:02} AUDIO", f"    INDEX 01 {start}"]
        if titles:
            lines.insert(-1, f'    TITLE "{titles[number - 1]}"')
    with open(path, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")


def extinf(path):
    """[(seconds, label)] of a playlist."""
    with open(path, encoding="utf-8-sig") as f:
        rows = [line[8:].rstrip("\r\n").split(",", 1) for line in f if line.startswith("#EXTINF:")]
    return [(int(seconds), label) for seconds, label in rows]


def write_list(path, *rows):
    with open(path, "w", encoding="utf-8") as f:
        f.write("#EXTM3U\n" + "".join(row + "\n" for row in rows))


def slow_sheets(folder, count=200):
    """Cue sheets that take longer to read than Wasabi gives a folder (3 s), so that a later one by name is left unread.
    Each names 999 files that are not there, and every name is looked for with each ending. They list nothing."""
    text = "".join(f'FILE "no{n}.wav" WAVE\n TRACK {n} AUDIO\n  INDEX 01 00:00:00\n' for n in range(1, 1000))
    for i in range(count):
        with open(os.path.join(folder, f"a{i:03}.cue"), "w", encoding="utf-8") as f:
            f.write(text)


def contents(path):
    with open(path, "rb") as f:
        return f.read()


class Tests(WindowTest):
    def album(self, **more):
        tone(self.box.path("album.wav"), 60)
        sheet(self.box.path("album.cue"), **more)
        return self.box.path("album.cue")

    def title_is(self, app, title):
        app.wait(lambda: app.title() == title, f"the title {title!r}, not {app.title()!r}", SPEAKER_LIMIT)

    def mark_when_read(self, app, what="the length of the track to be read"):
        """As ui_test.py's, from the start of the track, and waiting until the whole of its length is read."""
        def five():
            app.key(0x24)  # Home
            return ui_test.WindowTest.mark_when_read(self, app) == 5

        app.wait(five, what)
        return 5

    def edit_boxes(self, app):
        """How many text boxes the window has; the find box is one."""
        found = []
        look = drive._WINDOWS_PROC(lambda child, _: found.append(child) or True)
        drive.user32.EnumChildWindows(app.window, look, 0)
        return len(found)

    def data(self, name):
        return os.path.join(self.box.data, name)

    def hand_over(self, app, path):
        """As a second copy of Wasabi passes a file from Explorer to the one that is open."""
        text = struct.pack("<I", 1) + (path + "\0").encode("utf-16-le")

        class Message(ctypes.Structure):
            _fields_ = [("kind", ctypes.c_size_t), ("size", ctypes.c_uint32), ("at", ctypes.c_void_p)]

        held = ctypes.create_string_buffer(text, len(text))
        message = Message(0x31465257, len(text), ctypes.addressof(held))
        app.send(0x4A, 0, ctypes.addressof(message))  # WM_COPYDATA

    def undo(self, app):
        """Ctrl+Z. This thread and Wasabi's are both on the hidden desktop, so it can hold Ctrl down for that one."""
        theirs = drive.user32.GetWindowThreadProcessId(app.window, None)
        ours = ctypes.windll.kernel32.GetCurrentThreadId()
        keys = (ctypes.c_ubyte * 256)()
        self.assertTrue(drive.user32.AttachThreadInput(ours, theirs, True))
        try:
            keys[0x11] = 0x80  # VK_CONTROL
            drive.user32.SetKeyboardState(keys)
            app.key("Z")
        finally:
            drive.user32.SetKeyboardState((ctypes.c_ubyte * 256)())
            drive.user32.AttachThreadInput(ours, theirs, False)

    def deny_reading(self, path):
        """Takes away one's own right to read or list this, in the test's temp folder, until the test ends."""
        self.assertTrue(os.path.abspath(path).startswith(self.box.root + os.sep))
        user = os.environ["USERNAME"]

        def icacls(*change):
            subprocess.run(["icacls", path, *change], check=True, capture_output=True)

        icacls("/deny", f"{user}:(RD)")
        allow = lambda: icacls("/remove:d", user)
        self.addCleanup(allow)
        return allow

    def test_01_opening_a_sheet_lists_its_tracks_and_plays_the_first(self):
        cue = self.album(starts=STARTS)
        self.box.write_settings(folder="")
        app = self.open(cue)
        self.title_is(app, "Band - One - Wasabi")
        app.key("B")
        self.title_is(app, "Band - Two - Wasabi")
        app.key("Z")
        self.title_is(app, "Band - One - Wasabi")
        app.key("V")
        expected = [(12, "Band - One"), (25, "Band - Two"), (23, "Band - Three"), (-1, "Band - Four")]

        clicked = [0.0]

        def written():  # REFRESH writes a list of one's own anew, with what the scan has found so far
            if extinf(self.data("list.m3u8")) == expected:
                return True
            if time.monotonic() - clicked[0] > 2:  # it also starts the scan anew, which needs time to get somewhere
                clicked[0] = time.monotonic()
                app.click(*REFRESH)

        app.wait(written, "the lengths of the tracks, the last one past the end of the file", 60)
        app.close()
        self.assertEqual(listed(self.data("list.m3u8")), [f"album.cue|0{n}" for n in (1, 2, 3, 4)])
        self.assertEqual(extinf(self.data("list.m3u8")), expected)
        self.assertTrue(self.box.read_json()["own_list"], "the sheet's tracks are not a list of their own")

    def test_02_playback_goes_on_into_the_next_track(self):
        self.album(starts=("00:00:00", "00:05:00", "00:37:00"), titles=None)
        self.box.write_settings()
        app = self.open()
        app.key(drive.VK_RETURN)
        self.title_is(app, "album 01 - Wasabi")  # without a title: the sheet's name and number, never "album.cue|01"
        self.title_is(app, "album 02 - Wasabi")
        app.close()
        self.assertTrue(self.box.read_json()["last_file"].endswith("album.cue|02"))

    def test_03_a_cue_track_cannot_be_renamed(self):
        cue = self.album()
        tone(self.box.path("b.wav"), 1)
        before = contents(self.box.path("album.wav")), contents(cue)
        self.box.write_settings()
        app = self.open()
        app.key(drive.VK_F2)
        self.assertEqual(self.edit_boxes(app), 1, "F2 opened a box for a cue track")
        app.key(drive.VK_RETURN, app.window)
        for _ in range(3):
            app.key(drive.VK_DOWN)
        app.key(drive.VK_F2)  # an ordinary file, to see that the count finds a box that is there
        self.assertEqual(self.edit_boxes(app), 2)
        app.close()
        self.assertEqual((contents(self.box.path("album.wav")), contents(cue)), before)

    def test_04_bookmarks_and_resume_are_within_the_track(self):
        self.album()
        self.box.write_settings(cut=True)
        app = self.open()
        app.key(drive.VK_DOWN)
        self.assertEqual(self.mark_when_read(app), 5)
        app.key("N")
        app.wait(lambda: self.box.bookmarks() == {"album.cue|02": [5]}, "a bookmark 5 s into the second track")
        app.key(drive.VK_RETURN)  # plays from the cursor
        self.title_is(app, "Band - Two - Wasabi")
        app.key("C")  # paused at once: where it stands is what is kept
        app.close()
        saved = self.box.read_json()
        self.assertTrue(saved["last_file"].endswith("album.cue|02"), saved["last_file"])
        # counted in the file it would be 17 s or more
        self.assertTrue(4000 <= saved["last_at"] < 17000, f"resume at {saved['last_at']} ms, not counted in the track")
        app = self.open()

        def jumped_and_removed():  # N where the bookmark is takes it away: so jumping went to it
            app.key(drive.VK_PERIOD)
            app.key("N")
            if not self.box.bookmarks():
                return True
            app.key("N")

        app.key(0x24)  # Home
        app.wait(jumped_and_removed, "the jump to the saved bookmark")
        app.close()
        self.assertEqual(self.box.read_json()["last_file"], saved["last_file"])

    def test_05_clip_and_cut_out_stay_inside_the_track(self):
        self.album()
        original = contents(self.box.path("album.wav"))
        self.box.write_settings(cut=True, boost=False)
        app = self.open()
        app.key(drive.VK_DOWN)  # the second track: 12 s to 37 s of the file
        self.assertEqual(self.mark_when_read(app), 5)
        app.key("I")
        app.key(drive.VK_RIGHT)
        app.key("O")
        app.key("S")
        clip = self.box.path("album - 02 Two clip.wav")
        app.wait(lambda: len(frames(clip)) == 5 * RATE * 4, "a finished 5 s clip of the track")
        whole = frames(self.box.path("album.wav"))
        self.assertTrue(frames(clip) == whole[17 * RATE * 4:22 * RATE * 4], "the clip is not seconds 17 to 22 of the file")
        app.click(*CUT_OUT)
        cut = self.box.path("album - 02 Two cut.wav")
        app.wait(lambda: abs(len(frames(cut)) - 20 * RATE * 4) <= 4410 * 4, "the track without those 5 s")
        rest = frames(cut)
        self.assertTrue(rest[:4 * RATE * 4] == whole[12 * RATE * 4:16 * RATE * 4], "it does not start with the track")
        self.assertTrue(rest[-4 * RATE * 4:] == whole[33 * RATE * 4:37 * RATE * 4], "it does not end with the track")
        app.close()
        self.assertTrue(contents(self.box.path("album.wav")) == original, "the album was changed")

    def test_06_the_whole_file_opens_as_its_first_track(self):
        self.album()
        self.box.write_settings()
        app = self.open(self.box.path("album.wav"))
        self.title_is(app, "Band - One - Wasabi")
        for _ in range(5):
            app.key(drive.VK_DOWN)
        app.key("Q")  # the last row
        app.close()
        self.assertEqual(listed(self.data("queue.m3u8")), ["album.cue|03"], "the big file was added beside its tracks")

    def test_07_add_to_wasabi_takes_a_sheet(self):
        cue = self.album()
        self.box.write_settings(folder="")
        app = self.open("--add", cue)
        app.close()
        self.assertEqual(listed(self.data("list.m3u8")), [f"album.cue|0{n}" for n in (1, 2, 3)])
        self.assertEqual(listed(self.data("queue.m3u8")), ["album.cue|02", "album.cue|03"])  # the first is selected

    def test_08_a_damaged_sheet_changes_nothing(self):
        tone(self.box.path("a.wav"), 30)
        tone(self.box.path("b.wav"), 30)
        bad = self.box.path("bad.cue")
        with open(bad, "wb") as f:
            f.write(b"\x00\x01FILE \"a.wav\" WAVE\n  TRACK 01 AUDIO\n    INDEX 01 xx:yy:zz\n")
        self.box.write_settings()
        app = self.open()
        app.close()
        app = self.open(bad)
        app.key(drive.VK_RETURN)
        self.title_is(app, "a - Wasabi")
        app.key("B")  # the list is still there, both rows
        self.title_is(app, "b - Wasabi")
        app.close()
        self.assertFalse(self.box.read_json()["own_list"], "a damaged sheet replaced the list")

    def test_09_opus_plays_and_a_damaged_one_is_skipped(self):
        shutil.copyfile(os.path.join(SAMPLES, "sine_a.opus"), self.box.path("b.opus"))
        with open(self.box.path("a.opus"), "wb") as f:
            f.write(b"OggS" + bytes(200))
        self.box.write_settings()
        app = self.open()
        app.key(drive.VK_RETURN)  # a.opus cannot be read, so the next one plays
        self.title_is(app, "b - Wasabi")
        app.close()
        self.assertTrue(self.box.read_json()["last_file"].endswith("b.opus"))

    def test_10_a_list_of_ones_own_keeps_its_queue_over_a_restart(self):
        for name in ("a.wav", "b.wav", "c.wav"):
            tone(self.box.path(name), 1)
        write_list(self.data("list.m3u8"), *(self.box.path(n) for n in ("a.wav", "b.wav", "c.wav")))
        write_list(self.data("queue.m3u8"), self.box.path("c.wav"), self.box.path("b.wav"))
        self.box.write_settings(folder="", own_list=True)
        for start in ("first", "second"):
            app = self.open()
            app.close()
            self.assertTrue(os.path.exists(self.data("queue.m3u8")), f"the queue was lost at the {start} start")
            self.assertEqual(listed(self.data("queue.m3u8")), ["c.wav", "b.wav"])

    def test_11_cue_rows_of_a_saved_list_are_kept_and_named_after_a_restart(self):
        self.album()
        write_list(self.data("list.m3u8"), self.box.path("album.cue|03"), self.box.path("gone.cue|01"))
        write_list(self.data("queue.m3u8"), self.box.path("album.cue|03"))
        self.box.write_settings(folder="", own_list=True)
        app = self.open()
        app.key(drive.VK_RETURN)
        self.title_is(app, "Band - Three - Wasabi")
        app.key(drive.VK_DOWN)
        app.key(drive.VK_F2)  # a row whose sheet is not there: still a cue track
        self.assertEqual(self.edit_boxes(app), 1)
        app.close()
        self.assertEqual(listed(self.data("list.m3u8")), ["album.cue|03", "gone.cue|01"])

    def test_12_a_pls_file_opens_as_a_playlist(self):
        for name in ("a.wav", "b.wav"):
            tone(self.box.path(name), 30)
        with open(self.box.path("mine.pls"), "w", encoding="utf-8") as f:
            f.write("[playlist]\nFile1=b.wav\nFile2=a.wav\nNumberOfEntries=2\n")
        self.box.write_settings()
        app = self.open(self.box.path("mine.pls"))
        self.title_is(app, "b - Wasabi")
        app.key("B")
        self.title_is(app, "a - Wasabi")
        app.close()
        self.assertTrue(self.box.read_json()["list_file"].endswith("mine.pls"))

    def own_list(self, rows, queue):
        write_list(self.data("list.m3u8"), *(self.box.path(n) for n in rows))
        write_list(self.data("queue.m3u8"), *(self.box.path(n) for n in queue))
        self.box.write_settings(folder="", own_list=True)

    def test_13_files_that_cannot_be_used_leave_ones_own_list_alone(self):
        for name in ("a.wav", "b.wav"):
            tone(self.box.path(name), 1)
        for name in ("one.cue", "two.cue"):
            with open(self.box.path(name), "w") as f:
                f.write("nonsense\n")
        with open(self.box.path("radio.pls"), "w") as f:  # stations only: nothing Wasabi can list
            f.write("[playlist]\nFile1=http://127.0.0.1:9/a\nNumberOfEntries=1\n")
        write_list(self.box.path("radio.m3u"), "http://127.0.0.1:9/a")
        self.own_list(["a.wav", "b.wav"], ["b.wav"])
        for given in (("one.cue", "two.cue"), ("no.cue", "no.wav"), ("no.wav",), ("one.cue",), ("radio.pls",), ("radio.m3u",)):
            app = self.open(*(self.box.path(n) for n in given))
            app.close()
            self.assertEqual(listed(self.data("list.m3u8")), ["a.wav", "b.wav"], f"the list after opening {given}")
            self.assertTrue(os.path.exists(self.data("queue.m3u8")), f"the queue was deleted by opening {given}")
            self.assertEqual(listed(self.data("queue.m3u8")), ["b.wav"])
            self.assertTrue(self.box.read_json()["own_list"], f"the list was given up for {given}")

    def test_14_the_whole_file_is_not_taken_for_a_track_of_ones_own_list(self):
        self.album()
        self.own_list(["album.cue|03"], [])
        app = self.open(self.box.path("album.wav"))
        self.title_is(app, "Band - One - Wasabi")  # its folder, from the start of the file
        app.close()

    def test_15_playback_going_on_passes_rows_whose_sheet_is_not_there(self):
        for name in ("a.wav", "b.wav"):
            tone(self.box.path(name), 1)
        self.own_list(["a.wav", "gone.cue|01", "b.wav", "gone.cue|02"], [])
        app = self.open()
        app.key(drive.VK_RETURN)
        self.title_is(app, "Wasabi")  # both files have played
        app.close()
        last = self.box.read_json()["last_file"]
        self.assertTrue(last.endswith("b.wav"), f"an unread row was opened on the way: {last}")

    def test_16_new_times_in_a_sheet_clear_the_marks_made_on_the_old_ones(self):
        self.album()
        self.box.write_settings(cut=True, boost=False)
        app = self.open()
        app.key(drive.VK_DOWN)
        self.assertEqual(self.mark_when_read(app), 5)
        app.key("I")
        app.key(drive.VK_RIGHT)
        app.key("O")
        sheet(self.box.path("album.cue"), starts=("00:00:00", "00:20:00", "00:37:00"))
        app.click(*REFRESH_BELOW_CUT)
        app.key("S")  # the marks are gone, so this saves nothing
        self.mark_when_read(app, "a playhead and no marks from the start of the new track")
        app.key("I")
        app.key(drive.VK_RIGHT)
        app.key("O")
        app.key("S")
        clip = self.box.path("album - 02 Two clip.wav")
        app.wait(lambda: len(frames(clip)) == 5 * RATE * 4, "a finished 5 s clip")
        app.close()
        self.assertTrue(frames(clip) == frames(self.box.path("album.wav"))[25 * RATE * 4:30 * RATE * 4], "not the new track")
        self.assertFalse(os.path.exists(self.box.path("album - 02 Two clip 2.wav")), "the old marks were still there")

    def test_17_queue_and_resume_are_kept_when_a_folders_sheet_was_not_read_in_time(self):
        slow_sheets(self.box.music)
        tone(self.box.path("zz_album.wav"), 60)
        sheet(self.box.path("zz_album.cue"), sound="zz_album.wav")
        tone(self.box.path("zz_unread.wav"), 30)  # nothing wants its sheet: shows that sheets were left unread
        sheet(self.box.path("zz_unread.cue"), sound="zz_unread.wav", starts=STARTS[:2])
        queued = ["zz_album.cue|03", "zz_album.cue|02"]
        write_list(self.data("queue.m3u8"), *(self.box.path(n) for n in queued))
        self.box.write_settings(last_file=self.box.path("zz_album.cue|02"), last_at=3000)

        def kept(when):
            self.assertTrue(os.path.exists(self.data("queue.m3u8")), f"the queue was lost {when}")
            self.assertEqual(listed(self.data("queue.m3u8")), queued, when)
            saved = self.box.read_json()
            self.assertEqual((os.path.basename(saved["last_file"]), saved["last_at"]), ("zz_album.cue|02", 3000), when)

        app = self.open()
        app.close()
        kept("at the start")
        app = self.open()
        sheet(self.box.path("zz_album.cue"), sound="zz_album.wav", titles=("Uno", "Dos", "Tres"))  # read anew by REFRESH
        app.click(*REFRESH)
        app.close()
        kept("by REFRESH")
        app = self.open()
        for _ in range(8):
            app.key(drive.VK_UP)
        for _ in range(4):  # in or out of the queue, row by row: shows which rows there are
            app.key("Q")
            app.key(drive.VK_DOWN)
        app.close()
        self.assertEqual(listed(self.data("queue.m3u8")), ["zz_album.cue|01", "zz_unread.wav"],
                         "the big file stayed beside its tracks, or the other sheet was read after all")

    def test_18_rows_that_cannot_be_matched_are_written_again(self):
        slow_sheets(self.box.music)
        tone(self.box.path("zz.wav"), 1)
        with open(self.box.path("zz_bad.cue"), "w") as f:
            f.write("nonsense\n")
        write_list(self.data("queue.m3u8"), self.box.path("zz_bad.cue|01"))
        self.box.write_settings(last_file=self.box.path("zz_bad.cue|02"), last_at=3000)
        for start in ("first", "second"):
            app = self.open()
            app.close()
            self.assertTrue(os.path.exists(self.data("queue.m3u8")), f"the queued row was lost at the {start} start")
            self.assertEqual(listed(self.data("queue.m3u8")), ["zz_bad.cue|01"])
            saved = self.box.read_json()
            self.assertEqual((os.path.basename(saved["last_file"]), saved["last_at"]), ("zz_bad.cue|02", 3000))

    def test_19_playback_going_on_reads_a_sheet_there_was_no_time_for(self):
        slow_sheets(self.box.music, 60)
        tone(self.box.path("zz_a.wav"), 1)
        tone(self.box.path("zz_album.wav"), 30)
        sheet(self.box.path("zz_album.cue"), sound="zz_album.wav")
        self.own_list(["zz_a.wav", *(f"a{n:03}.cue|01" for n in range(60)), "zz_album.cue|02"], [])
        app = self.open()
        app.key(drive.VK_RETURN)  # 60 rows that cannot be read lie between the two that can
        self.title_is(app, "Band - Two - Wasabi")
        app.close()

    def folder_with_queue(self):
        """A saved folder of two files, both queued; returns it and the two paths."""
        folder = os.path.join(self.box.music, "usb")
        os.mkdir(folder)
        files = [os.path.join(folder, name) for name in ("a.wav", "b.wav")]
        for name in files:
            tone(name, 30)
        write_list(self.data("queue.m3u8"), files[1], files[0])
        self.box.write_settings(folder=folder, last_file=files[0], last_at=3000)
        return folder, files

    def test_20_refresh_while_the_folder_is_away_keeps_the_list_and_queue(self):
        folder, _ = self.folder_with_queue()
        app = self.open()
        app.wait(lambda: os.rename(folder, folder + " away") or True, "the folder to be let go of")
        app.click(*REFRESH)
        app.close()
        self.assertTrue(os.path.exists(self.data("queue.m3u8")), "the queue was lost")
        self.assertEqual(listed(self.data("queue.m3u8")), ["b.wav", "a.wav"])

    def test_21_a_start_while_the_folder_or_playlist_is_away_keeps_them(self):
        folder, files = self.folder_with_queue()
        mine = os.path.join(folder, "mine.m3u8")
        write_list(mine, *files)
        for given in ({}, {"list_file": mine}):
            write_list(self.data("queue.m3u8"), files[1], files[0])
            self.box.write_settings(folder=folder, last_file=files[0], last_at=3000, **given)
            os.rename(folder, folder + " away")
            app = self.open()
            app.click(*REFRESH)  # reading what is shown instead anew is not opening something else
            app.close()
            saved = self.box.read_json()
            self.assertEqual((saved["folder"], saved["list_file"]), (folder, given.get("list_file", "")), given)
            self.assertEqual((saved["last_file"], saved["last_at"]), (files[0], 3000), given)
            self.assertTrue(os.path.exists(self.data("queue.m3u8")), f"the queue was lost {given}")
            self.assertEqual(listed(self.data("queue.m3u8")), ["b.wav", "a.wav"])
            os.rename(folder + " away", folder)
        app = self.open()  # back again: as it was
        app.close()
        self.assertEqual(listed(self.data("queue.m3u8")), ["b.wav", "a.wav"])
        for given, opened in (({}, folder), ({"list_file": mine}, mine)):  # back while Wasabi runs, and opened
            write_list(self.data("queue.m3u8"), files[1], files[0])
            self.box.write_settings(folder=folder, last_file=files[0], last_at=3000, **given)
            os.rename(folder, folder + " away")
            app = self.open()
            app.wait(lambda: os.rename(folder + " away", folder) or True, "the folder to be let go of")
            self.hand_over(app, opened)
            self.title_is(app, "a - Wasabi")
            app.close()
            self.assertTrue(os.path.exists(self.data("queue.m3u8")), f"the kept queue was lost on opening {opened}")
            self.assertEqual(listed(self.data("queue.m3u8")), ["b.wav", "a.wav"])

    def test_22_an_own_list_that_cannot_be_read_is_not_written_over(self):
        tone(self.box.path("a.wav"), 1)
        os.mkdir(self.data("list.m3u8"))  # there, and not readable as a file
        write_list(self.data("queue.m3u8"), self.box.path("a.wav"))
        self.box.write_settings(folder="", own_list=True)
        app = self.open()
        app.close()
        self.assertTrue(self.box.read_json()["own_list"], "the list of one's own was given up")
        self.assertTrue(os.path.exists(self.data("queue.m3u8")), "the queue was lost")
        os.rmdir(self.data("list.m3u8"))
        write_list(self.data("list.m3u8"), self.box.path("a.wav"))
        before = contents(self.data("list.m3u8"))
        allow = self.deny_reading(self.data("list.m3u8"))  # unreadable, but it can be written over
        app = self.open()
        app.close()
        allow()
        self.assertEqual(contents(self.data("list.m3u8")), before, "the list of one's own was written over")

    def test_23_a_folder_that_cannot_be_listed_changes_nothing(self):
        tone(self.box.path("a.wav"), 30)
        locked = self.box.path("locked")
        os.mkdir(locked)
        tone(os.path.join(locked, "c.wav"), 1)
        self.deny_reading(locked)
        write_list(self.data("queue.m3u8"), self.box.path("a.wav"))
        self.box.write_settings()
        app = self.open()
        self.hand_over(app, locked)
        time.sleep(1.5)  # files handed over are opened 0.3 s later, and nothing is meant to show
        self.assertEqual(app.title(), "Wasabi", "it played a row of the list that was there")
        app.close()
        self.assertEqual(self.box.read_json()["folder"], self.box.music)
        self.assertEqual(listed(self.data("queue.m3u8")), ["a.wav"])
        write_list(self.data("queue.m3u8"), os.path.join(locked, "c.wav"))
        self.box.write_settings(folder=locked)
        app = self.open()
        app.close()
        self.assertEqual(self.box.read_json()["folder"], locked, "the saved folder was given up")
        self.assertTrue(os.path.exists(self.data("queue.m3u8")), "the queue was lost")
        self.assertEqual(listed(self.data("queue.m3u8")), ["c.wav"])

    def test_24_undo_after_a_start_with_the_folder_away_still_keeps_it(self):
        folder, _ = self.folder_with_queue()
        os.rename(folder, folder + " away")
        shown = [os.path.join(self.box.recordings, name) for name in ("x.wav", "y.wav")]
        for name in shown:
            tone(name, 1)
        app = self.open()
        row = round(197 * app.scale) << 16 | round(60 * app.scale)  # the first row of the playlist
        below = round(250 * app.scale) << 16 | round(60 * app.scale)
        app.send(drive.WM_LBUTTONDOWN, 1, row)  # dragged below the second: now a list of one's own
        app.send(0x200, 1, below)  # WM_MOUSEMOVE
        app.send(drive.WM_LBUTTONUP, 0, below)
        app.wait(lambda: listed(self.data("list.m3u8")), "the row to have been moved")
        self.undo(app)
        app.close()
        for name in shown:  # made by this test, not recorded
            os.remove(name)
        saved = self.box.read_json()
        self.assertEqual((saved["folder"], saved["own_list"]), (folder, False), "the saved folder was forgotten")
        self.assertTrue(os.path.exists(self.data("queue.m3u8")), "the queue was lost")
        self.assertEqual(listed(self.data("queue.m3u8")), ["b.wav", "a.wav"])

    def test_25_undo_does_not_write_over_an_own_list_that_could_not_be_read(self):
        for name in ("a.wav", "b.wav"):
            tone(self.box.path(name), 1)
        other = self.box.path("other")
        os.mkdir(other)
        tone(os.path.join(other, "c.wav"), 30)
        write_list(self.data("list.m3u8"), self.box.path("b.wav"))
        before = contents(self.data("list.m3u8"))
        allow = self.deny_reading(self.data("list.m3u8"))  # it can still be written over
        self.box.write_settings(own_list=True)
        app = self.open()
        self.hand_over(app, other)
        self.title_is(app, "c - Wasabi")
        self.undo(app)
        app.close()
        allow()
        self.assertEqual(contents(self.data("list.m3u8")), before, "the list of one's own was written over")
        self.assertTrue(self.box.read_json()["own_list"], "the list of one's own was given up")


def main():
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    ui_test.PROGRAM = os.path.abspath(sys.argv[1])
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
