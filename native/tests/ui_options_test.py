"""Recording options, the leveller, the sleep timer and the screen-reader names in the real window.
Usage: ui_options_test.py <test build of Wasabi.exe>

As ui_test.py, whose helpers it uses: a hidden desktop, no global hotkeys, no microphone. No recording is ever started
(ui_flac_test.py does, with a stand-in recorder). The sound files are silent, so that the volume can be above 0, but for
one tone 60 dB below full, by which the fade of the sleep timer is measured. A "minute" of the sleep timer is made short through
WASABI_TEST_MINUTE_MS, which Wasabi reads only together with RECORDER_DATA.
"""
import ctypes
import json
import os
import re
import sys
import time
import unittest
import uuid
import wave
from ctypes import wintypes

import drive
import ui_test
from drive import Failed, user32
from ui_test import RATE, SPEAKER_LIMIT, WindowTest

WM_RBUTTONUP, WM_MOUSEWHEEL, WM_CANCELMODE, MN_GETHMENU = 0x205, 0x20A, 0x1F, 0x1E1
VK_ESCAPE, VK_RIGHT, VK_DOWN = 0x1B, 0x27, 0x28
PANEL = (8, 60)  # a bare place of the main panel, in skin pixels
BUTTON, LISTITEM, TEXT, SLIDER, CHECK, RADIO = 43, 34, 41, 51, 44, 45
SELECTED, FOCUSABLE, CHECKED, UNAVAILABLE = 0x2, 0x100000, 0x10, 0x1
OTHERS, FLAC = "Record other programs instead of the microphone", "Save smaller files, same quality (FLAC)"
STEREO, HIGH = "Stereo (two channels)", "Higher sample rate (48 kHz, larger files)"
ALWAYS = "Stereo (always on for other programs)"
WM_HOTKEY, WM_LBUTTONUP, WM_LBUTTONDBLCLK, WM_RBUTTONDOWN, HOTKEY_PLAY = 0x312, 0x202, 0x203, 0x204, 2
RECORDING = ["Microphone", OTHERS, FLAC, STEREO, HIGH, "Shortcut key for recording"]
LEVELLER = "Within a song: quiet parts louder, loud parts softer"
SLEEP_OFF = ("Sleep timer (stops the music)", ["Off"])

for name, result, arguments in (
        ("GetMenuItemCount", ctypes.c_int, [wintypes.HMENU]), ("GetSubMenu", wintypes.HMENU, [wintypes.HMENU, ctypes.c_int]),
        ("GetMenuState", wintypes.UINT, [wintypes.HMENU, wintypes.UINT, wintypes.UINT]),
        ("GetMenuStringW", ctypes.c_int, [wintypes.HMENU, wintypes.UINT, wintypes.LPWSTR, ctypes.c_int, wintypes.UINT]),
        ("ClientToScreen", wintypes.BOOL, [wintypes.HWND, ctypes.POINTER(wintypes.POINT)])):
    function = getattr(user32, name)
    function.restype, function.argtypes = result, arguments


def silence(path, seconds):
    with wave.open(path, "wb") as f:
        f.setparams((2, 2, RATE, 0, "NONE", ""))
        f.writeframes(bytes(int(RATE * seconds) * 4))


# ---- menus

def read_menu(menu):
    """{text without the key: (checked, enabled, its submenu or None, place among the items that are not lines)}"""
    items, place = {}, 0
    for i in range(user32.GetMenuItemCount(menu)):
        text = ctypes.create_unicode_buffer(200)
        user32.GetMenuStringW(menu, i, text, 200, 0x400)  # MF_BYPOSITION
        state = user32.GetMenuState(menu, i, 0x400)
        child = user32.GetSubMenu(menu, i)
        if not text.value:
            continue  # a line
        items[text.value.split("\t")[0]] = (bool(state & 0x8), not state & 0x3, read_menu(child) if child else None, place)
        place += 1
    return items


class Menu:
    """The right-click menu of the main panel, open; with keys, the one that the Menu key and Shift+F10 open."""

    def __init__(self, app, keys=False, point=PANEL):
        self.app = app
        at = round(point[1] * app.scale) << 16 | round(point[0] * app.scale)
        if keys:  # WM_CONTEXTMENU without a place, as Windows sends for those keys; it makes none of a posted key
            user32.PostMessageW(app.window, 0x7B, app.window, -1)
        else:
            user32.PostMessageW(app.window, WM_RBUTTONUP, 0, at)  # posted: the menu has a loop of its own
        self.window = app.wait(self._window, "the menu to open")
        self.items = read_menu(app.send(MN_GETHMENU, window=self.window))

    def _window(self):
        for window in self.app.process.windows():
            name = ctypes.create_unicode_buffer(16)
            user32.GetClassNameW(window, name, 16)
            if name.value == "#32768":
                return window

    def _key(self, code, times=1):
        for _ in range(times):
            user32.PostMessageW(self.app.window, 0x100, code, 0)

    def show(self, name):
        """Opens the submenu of this name."""
        self._key(VK_DOWN, self.items[name][3] + 1)
        self._key(VK_RIGHT)

    def choose(self, *path):
        items = self.items
        for depth, name in enumerate(path):
            name = next(n for n in items if n == name or n.startswith(name + " ("))  # the timer's line has more
            place = items[name][3]
            self._key(VK_DOWN, place + 1 if depth == 0 else place)  # a submenu opens with its first item chosen
            if depth + 1 < len(path):
                self._key(VK_RIGHT)
                items = items[name][2]
        self._key(13)
        self.app.wait(lambda: not self._window(), "the menu to close")
        self.app.send(0)

    def close(self):
        self.app.send(WM_CANCELMODE)
        self.app.wait(lambda: not self._window(), "the menu to close")


def menu_of(app):
    menu = Menu(app)
    menu.close()
    return menu.items


def sleep_menu(app):
    """(the text of the sleep timer's line, the checked choice)"""
    items = menu_of(app)
    name = next(n for n in items if n.startswith("Sleep timer"))
    checked = [choice for choice, item in items[name][2].items() if item[0]]
    return name, checked


# ---- the screen reader's view, through oleacc as another program sees it

class GUID(ctypes.Structure):
    _fields_ = [("data", ctypes.c_ubyte * 16)]


class VARIANT(ctypes.Structure):
    _fields_ = [("vt", ctypes.c_ushort), ("reserved", ctypes.c_ushort * 3), ("value", ctypes.c_longlong), ("more", ctypes.c_longlong)]


IID_IAccessible = GUID((ctypes.c_ubyte * 16)(0xE0, 0x36, 0x87, 0x61, 0x3D, 0x3C, 0xCF, 0x11, 0x81, 0x0C, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71))


def number(n):
    return VARIANT(3, value=n)  # VT_I4


class Accessible:
    def __init__(self, window):
        ctypes.windll.ole32.CoInitializeEx(None, 2)
        self.it = ctypes.c_void_p()
        hr = ctypes.windll.oleacc.AccessibleObjectFromWindow(wintypes.HWND(window), wintypes.DWORD(0xFFFFFFFC),  # OBJID_CLIENT
                                                              ctypes.byref(IID_IAccessible), ctypes.byref(self.it))
        if hr or not self.it:
            raise Failed(f"no accessible object ({hr:#x})")

    def _call(self, slot, types, *arguments):
        table = ctypes.cast(ctypes.cast(self.it, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
        return ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, *types)(table[slot])(self.it, *arguments)

    def count(self):
        n = ctypes.c_long()
        self._call(8, [ctypes.c_void_p], ctypes.byref(n))
        return n.value

    def _text(self, slot, child):
        text = ctypes.c_void_p()
        hr = self._call(slot, [VARIANT, ctypes.c_void_p], number(child), ctypes.byref(text))
        if hr or not text:
            return ""
        value = ctypes.wstring_at(text.value)
        ctypes.windll.oleaut32.SysFreeString(text)
        return value

    def name(self, child):
        return self._text(10, child)

    def value(self, child):
        return self._text(11, child)

    def _number(self, slot, child):
        out = VARIANT()
        hr = self._call(slot, [VARIANT, ctypes.c_void_p], number(child), ctypes.byref(out))
        return out.value & 0xFFFFFFFF if not hr and out.vt == 3 else None

    def role(self, child):
        return self._number(13, child)

    def state(self, child):
        return self._number(14, child)

    def focus(self):
        out = VARIANT()
        hr = self._call(18, [ctypes.c_void_p], ctypes.byref(out))
        return out.value & 0xFFFFFFFF if not hr and out.vt == 3 else None

    def place(self, child):
        x, y, w, h = (ctypes.c_long() for _ in range(4))
        hr = self._call(22, [ctypes.c_void_p] * 4 + [VARIANT], *map(ctypes.byref, (x, y, w, h)), number(child))
        return None if hr else (x.value, y.value, w.value, h.value)

    def at(self, x, y):
        out = VARIANT()
        hr = self._call(24, [ctypes.c_long, ctypes.c_long, ctypes.c_void_p], x, y, ctypes.byref(out))
        return out.value & 0xFFFFFFFF if not hr and out.vt == 3 else None

    def press(self, child):
        return self._call(25, [VARIANT], number(child))

    def find(self, name):
        for child in range(1, self.count() + 1):
            if self.name(child) == name:
                return child
        raise Failed(f"nothing is called {name!r}: {[self.name(c) for c in range(1, self.count() + 1)]}")

    def close(self):
        self._call(2, [])


def said(app):
    """The title area as a screen reader reads it: the message, or the title and the line under it."""
    reader = Accessible(app.window)
    try:
        return next(reader.name(c) for c in range(1, reader.count() + 1) if reader.role(c) == TEXT)
    finally:
        reader.close()


def com(pointer, slot, types, *arguments):
    table = ctypes.cast(ctypes.cast(pointer, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    hr = ctypes.WINFUNCTYPE(ctypes.c_long, ctypes.c_void_p, *types)(table[slot])(pointer, *arguments)
    if hr < 0:
        raise Failed(f"Windows audio answered {hr & 0xFFFFFFFF:#x}")


def guid(text):
    return (ctypes.c_ubyte * 16)(*uuid.UUID(text).bytes_le)


def got(pointer, slot, types, *arguments):
    out = ctypes.c_void_p()
    com(pointer, slot, [*types, ctypes.c_void_p], *arguments, ctypes.byref(out))
    return out


def audio_device(flow, interface):
    """Of Windows' default speaker (flow 0) or microphone (1): the named interface. Only ever read from."""
    ole32 = ctypes.windll.ole32
    ole32.CoInitializeEx(None, 2)
    devices = ctypes.c_void_p()
    hr = ole32.CoCreateInstance(guid("BCDE0395-E52F-467C-8E3D-C4579291692E"), None, 23,
                                guid("A95664D2-9614-4F35-A746-DE8DB63617E6"), ctypes.byref(devices))
    if hr:
        raise Failed(f"no audio devices ({hr:#x})")
    device = got(devices, 4, [ctypes.c_int, ctypes.c_int], flow, 0)
    return got(device, 3, [ctypes.c_void_p, wintypes.DWORD, ctypes.c_void_p], guid(interface), 23, None)


def peak(pid):
    """The loudest sample just now of what this process gives the default speaker, 0 to 1. None: it plays nothing."""
    manager = audio_device(0, "77AA99A0-1BD6-484F-8BC7-2C654C9A9B6F")  # IAudioSessionManager2
    sessions = got(manager, 5, [])
    count = ctypes.c_int()
    com(sessions, 3, [ctypes.c_void_p], ctypes.byref(count))
    found = None
    for i in range(count.value):
        session = got(sessions, 4, [ctypes.c_int], i)
        control = got(session, 0, [ctypes.c_void_p], guid("bfb7ff88-7239-4fc9-8fa2-07c950be9c6d"))  # IAudioSessionControl2
        owner = wintypes.DWORD()
        com(control, 14, [ctypes.c_void_p], ctypes.byref(owner))
        if owner.value == pid:
            meter = got(session, 0, [ctypes.c_void_p], guid("C02216F6-8C67-4B5B-9D00-D008E73E0064"))
            value = ctypes.c_float()
            com(meter, 3, [ctypes.c_void_p], ctypes.byref(value))
            found = max(found or 0.0, value.value)
    return found


def microphone_muted():
    """Windows' mute of the default microphone; None without one. Read, never set."""
    try:
        volume = audio_device(1, "5CDF2C82-841E-4546-9722-0CF74078229A")  # IAudioEndpointVolume
    except Failed:
        return None
    muted = wintypes.BOOL()
    com(volume, 15, [ctypes.c_void_p], ctypes.byref(muted))
    return bool(muted.value)


def client_point(app, name):
    """The middle of the control of this name, in skin coordinates."""
    reader = Accessible(app.window)
    try:
        x, y, w, h = reader.place(reader.find(name))
    finally:
        reader.close()
    point = wintypes.POINT(x + w // 2, y + h // 2)
    user32.ScreenToClient(wintypes.HWND(app.window), ctypes.byref(point))
    return point.x / app.scale, point.y / app.scale


def picture(window):
    """The window's pixels, as it draws them."""
    gdi = ctypes.windll.gdi32
    user32.GetDC.restype = gdi.CreateCompatibleDC.restype = gdi.CreateCompatibleBitmap.restype = wintypes.HANDLE
    gdi.CreateCompatibleDC.argtypes = gdi.DeleteObject.argtypes = gdi.DeleteDC.argtypes = [wintypes.HANDLE]
    gdi.CreateCompatibleBitmap.argtypes = [wintypes.HANDLE, ctypes.c_int, ctypes.c_int]
    gdi.SelectObject.argtypes = [wintypes.HANDLE, wintypes.HANDLE]
    gdi.GetDIBits.argtypes = [wintypes.HANDLE, wintypes.HANDLE, wintypes.UINT, wintypes.UINT, ctypes.c_void_p, ctypes.c_void_p, wintypes.UINT]
    user32.PrintWindow.argtypes = [wintypes.HWND, wintypes.HANDLE, wintypes.UINT]
    rect = wintypes.RECT()
    user32.GetWindowRect(wintypes.HWND(window), ctypes.byref(rect))
    w, h = rect.right - rect.left, rect.bottom - rect.top
    screen = user32.GetDC(None)
    dc = gdi.CreateCompatibleDC(screen)
    bitmap = gdi.CreateCompatibleBitmap(screen, w, h)
    gdi.SelectObject(dc, bitmap)
    user32.PrintWindow(window, dc, 2)
    header = (ctypes.c_uint32 * 11)(40, w, -h & 0xFFFFFFFF, 1 | 32 << 16)
    bits = ctypes.create_string_buffer(w * h * 4)
    gdi.GetDIBits(dc, bitmap, 0, h, bits, header, 0)
    gdi.DeleteObject(bitmap)
    gdi.DeleteDC(dc)
    return bits.raw


class Events:
    """What a screen reader is told about one window, as (event, item)."""

    def __init__(self, window):
        self.seen = []
        kind = ctypes.WINFUNCTYPE(None, wintypes.HANDLE, wintypes.DWORD, wintypes.HWND, wintypes.LONG, wintypes.LONG,
                                  wintypes.DWORD, wintypes.DWORD)
        self.callback = kind(lambda _h, event, hwnd, what, child, _t, _ms:
                             self.seen.append((event, child)) if hwnd == window and what == -4 else None)
        user32.SetWinEventHook.restype = wintypes.HANDLE
        user32.SetWinEventHook.argtypes = [wintypes.DWORD, wintypes.DWORD, wintypes.HMODULE, kind, wintypes.DWORD,
                                           wintypes.DWORD, wintypes.DWORD]
        user32.UnhookWinEvent.argtypes = [wintypes.HANDLE]
        owner = wintypes.DWORD()
        user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
        self.hook = user32.SetWinEventHook(0x8000, 0x800F, None, self.callback, owner.value, 0, 0)

    def pump(self):
        message = wintypes.MSG()
        while user32.PeekMessageW(ctypes.byref(message), None, 0, 0, 1):
            user32.DispatchMessageW(ctypes.byref(message))
        return self.seen

    def close(self):
        user32.UnhookWinEvent(self.hook)


class Tests(WindowTest):
    def settings(self, **more):
        """write_settings keeps the volume at 0; the files here are silent, so it may be higher."""
        self.box.write_settings(**more)
        if "volume" in more:
            with open(self.box.settings_file(), encoding="utf-8") as f:
                saved = json.load(f)
            saved["volume"] = more["volume"]
            with open(self.box.settings_file(), "w", encoding="utf-8") as f:
                json.dump(saved, f)

    def play(self, app, name="a"):
        app.key(drive.VK_RETURN)
        app.wait(lambda: app.title() == f"{name} - Wasabi", "the title to name the file", SPEAKER_LIMIT)

    def test_01_the_menu(self):
        self.box.write_settings()
        app = self.open()
        items = menu_of(app)
        self.assertEqual(list(items["Recording"][2]), RECORDING)
        for name in RECORDING:
            self.assertTrue(items["Recording"][2][name][1], f"{name} is greyed out while nothing records")
        self.assertFalse(any(items["Recording"][2][n][0] for n in RECORDING[1:5]), "an option is on by default")
        self.assertNotIn("Locked while recording", items["Recording"][2])
        self.assertEqual(list(items[SLEEP_OFF[0]][2]), ["Off"] + [f"{n} minutes" for n in (15, 30, 45, 60, 90)])
        self.assertEqual(sleep_menu(app), SLEEP_OFF)
        self.assertFalse(items["Even out song volume"][2][LEVELLER][0])
        self.assertIn("Off: play songs as they are", items["Even out song volume"][2])
        for moved in ("Microphone", "Shortcut key for recording"):
            self.assertNotIn(moved, items, "still in the main menu as well")
        app.close()

    def test_02_options_survive_a_restart(self):
        self.box.write_settings()
        app = self.open()
        for name, message in ((FLAC, "Next recordings: FLAC"), (STEREO, "Next recordings: stereo"), (HIGH, "Next recordings: 48 kHz")):
            Menu(app).choose("Recording", name)
            self.assertEqual(said(app), message)
        Menu(app).choose("Even out song volume", LEVELLER)
        self.assertEqual(said(app), "Quiet and loud parts evened out")
        app.close()
        keys = ("record_flac", "record_stereo", "record_48k", "record_playing", "leveller")
        self.assertEqual([self.box.read_json()[k] for k in keys], [True, True, True, False, True])
        app = self.open()
        items = menu_of(app)
        self.assertEqual([items["Recording"][2][n][:2] for n in RECORDING[1:5]],
                         [(False, True), (True, True), (True, True), (True, True)])
        self.assertTrue(items["Even out song volume"][2][LEVELLER][0])
        Menu(app).choose("Recording", STEREO)  # off again
        Menu(app).choose("Recording", OTHERS)
        self.assertEqual(said(app), "Next recordings: other programs, not the mic")
        stereo = menu_of(app)["Recording"][2][ALWAYS]
        self.assertEqual(stereo[:2], (True, False), "what is playing is always stereo: checked and greyed out")
        app.close()
        self.assertEqual([self.box.read_json()[k] for k in keys], [True, False, True, True, True])

    def test_03_screen_reader(self):
        silence(self.box.path("a.wav"), 30)
        silence(self.box.path("b.wav"), 30)
        self.settings(volume=40, eq_open=True, skins=True)
        app = self.open()
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        play, volume = reader.find("Play (X)"), reader.find("Volume (the wheel works anywhere up here)")
        self.assertEqual(reader.role(play), BUTTON)
        self.assertEqual((reader.role(volume), reader.value(volume)), (SLIDER, "40%"))
        band = reader.find("1 kilohertz")
        self.assertEqual((reader.role(band), reader.value(band)), (SLIDER, "0 dB"))
        self.assertEqual(reader.value(reader.find("Playback speed ([ and ])")), "1x")
        self.assertEqual(reader.value(reader.find("Time played or time left")), "0:00")
        self.assertEqual(reader.role(reader.find("Press R to record, 2 files")), TEXT)
        skin = reader.find("Skin Glass Classic")
        self.assertEqual((reader.role(skin), reader.state(skin) & CHECKED), (RADIO, CHECKED))
        a, b = reader.find("a"), reader.find("b")
        self.assertEqual((reader.role(a), reader.value(a), b), (LISTITEM, "0:30", a + 1))
        self.assertEqual(reader.focus(), a, "the selected row is the focus")
        self.assertTrue(reader.state(a) & SELECTED)
        self.assertFalse(reader.state(b) & SELECTED)
        app.key(VK_DOWN)
        self.assertEqual(reader.focus(), b)
        x, y, w, h = reader.place(b)
        self.assertEqual(reader.at(x + w // 2, y + h // 2), b)
        x, y, w, h = reader.place(play)
        self.assertEqual(reader.at(x + w // 2, y + h // 2), play)
        self.assertIsNotNone(app.edit_box(""), "the find box")
        found = []
        look = drive._WINDOWS_PROC(lambda child, _: found.append(child) or True)
        user32.EnumChildWindows(app.window, look, 0)
        boxes = [Accessible(child) for child in found]
        self.assertEqual([box.name(0) for box in boxes], ["Find in the list"])
        for box in boxes:
            box.close()

        shuffle = reader.find("Play in random order")
        self.assertEqual((reader.role(shuffle), reader.state(shuffle) & CHECKED), (CHECK, 0))
        self.assertTrue(reader.state(shuffle) & UNAVAILABLE, "behind a dialog nothing can be pressed")
        user32.EnableWindow(app.window, True)  # it is on the hidden desktop: nothing else can touch it
        self.assertEqual(reader.press(shuffle), 0)
        app.wait(lambda: reader.state(shuffle) & CHECKED, "the press to switch shuffle on")
        self.assertEqual(reader.press(a), 0)
        app.wait(lambda: app.title() == "a - Wasabi", "the pressed row to play", SPEAKER_LIMIT)
        app.key("V")
        user32.EnableWindow(app.window, False)
        app.close()
        self.assertTrue(self.box.read_json()["shuffle"])

    def test_07_mute_is_checked_when_muted(self):
        self.box.write_settings()
        app = self.open()
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        mute = reader.find("Mute the microphone")
        self.assertEqual(reader.role(mute), CHECK)
        muted = microphone_muted()
        level = reader.find("Microphone level")  # every control reads as unavailable: the hidden window takes no input
        if muted is not None:  # as Windows has it, once Wasabi has asked
            app.wait(lambda: reader.value(level), "Wasabi to have asked Windows about the microphone")
            self.assertEqual(bool(reader.state(mute) & CHECKED), muted, "checked, as the microphone is muted or not")
        app.close()

    def test_08_other_programs_can_be_seen_before_recording(self):
        self.box.write_settings(record_playing=True)
        app = self.open()
        self.assertEqual(said(app), "Press R to record other programs, 0 files")
        reader = Accessible(app.window)
        level = reader.find("Microphone level")
        time.sleep(1)
        self.assertEqual(reader.value(level), "", "the microphone's level is shown, though it is not to be recorded")
        Menu(app).choose("Recording", OTHERS)
        app.wait(lambda: reader.value(level), "the microphone's level to come back", 10)
        Menu(app).choose("Recording", OTHERS)
        app.wait(lambda: not reader.value(level), "the level to go again", 10)
        reader.close()
        app.close()
        silence(self.box.path("a.wav"), 30)
        self.box.write_settings(record_playing=True, last_file=self.box.path("a.wav"))
        app = self.open()  # a track is shown instead of the invitation: the line under it says so
        app.wait(lambda: said(app).startswith("a, ") and said(app).endswith("R: OTHER PROGRAMS"), "the warning")
        Menu(app).choose("Recording", OTHERS)
        app.wait(lambda: "OTHER" not in said(app) and said(app).startswith("a, "), "the warning to go", 10)
        app.close()

    def test_09_the_menu_key(self):
        silence(self.box.path("a.wav"), 30)
        self.box.write_settings()
        app = self.open()
        menu = Menu(app, keys=True)
        self.assertIn("Play", menu.items, "not the menu of the chosen row")
        self.assertIn("Take off this list", menu.items)
        here, window = wintypes.RECT(), wintypes.RECT()
        user32.GetWindowRect.argtypes = [wintypes.HWND, ctypes.c_void_p]
        user32.GetWindowRect(menu.window, ctypes.byref(here))
        user32.GetWindowRect(app.window, ctypes.byref(window))
        self.assertTrue(window.left <= here.left < window.right and window.top <= here.top < window.bottom,
                        "the menu is not at the window")
        self.assertEqual(list(menu.items)[-1], "Wasabi menu\u2026", "no way from the keys to the rest")
        menu._key(VK_DOWN, menu.items["Wasabi menu\u2026"][3] + 1)
        menu._key(13)

        def main_menu():
            found = menu._window()
            return found and "Recording" in read_menu(app.send(MN_GETHMENU, window=found))

        app.wait(main_menu, "the main menu")
        menu.close()
        menu = Menu(app, point=client_point(app, "a"))
        self.assertIn("Take off this list", menu.items)
        self.assertNotIn("Wasabi menu\u2026", menu.items, "the mouse's menu changed")
        menu.close()
        app.close()
        self.box.write_settings(playlist=False)
        app = self.open()
        menu = Menu(app, keys=True)
        self.assertIn("Recording", menu.items)
        menu.close()
        app.close()

    def test_10_changes_are_told_to_a_screen_reader(self):
        self.box.write_settings()
        app = self.open()
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        speed, repeat = reader.find("Playback speed ([ and ])"), reader.find("Repeat: off, all, one")
        text = next(c for c in range(1, reader.count() + 1) if reader.role(c) == TEXT)
        events = Events(app.window)
        self.addCleanup(events.close)
        app.key(drive.VK_FASTER)
        app.click(*ui_test.REPEAT)
        app.key("V")
        app.key(drive.VK_RETURN)  # nothing to play: a message
        for event, child, what in ((0x800E, speed, "the speed"), (0x800E, repeat, "Repeat"), (0x800C, text, "the message")):
            app.wait(lambda: (event, child) in events.pump(), f"the news of {what}")
        self.assertLess(len(events.seen), 20, "a flood of events")
        app.close()

    def wheel(self, app, turns):
        point = wintypes.POINT(round(100 * app.scale), round(60 * app.scale))
        user32.ClientToScreen(app.window, ctypes.byref(point))
        app.send(WM_MOUSEWHEEL, (120 * turns & 0xFFFF) << 16, (point.y & 0xFFFF) << 16 | point.x & 0xFFFF)

    def test_04_the_sleep_timer_fades_stops_and_keeps_the_place(self):
        silence(self.box.path("a.wav"), 120)
        self.box.env["WASABI_TEST_MINUTE_MS"] = "1200"  # "15 minutes" are 18 s, all of them in the fade
        self.settings(volume=60)
        app = self.open()
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        volume, clock = reader.find("Volume (the wheel works anywhere up here)"), reader.find("Time played or time left")
        self.play(app)
        pressed = time.monotonic()
        for _ in range(8):
            app.key(drive.VK_RIGHT)  # 40 s in; a seek later would cancel the timer
        try:
            app.wait(lambda: reader.value(clock) >= "0:40", "the seek")
        except Failed as error:  # once failed here without telling why
            raise AssertionError(f"{error}; {time.monotonic() - pressed:.1f} s after the keys: playing {app.title() != 'Wasabi'}, "
                                 f"title {app.title()!r}, clock {reader.value(clock)!r}, on screen {said(app)!r}") from error
        began = time.monotonic()
        Menu(app).choose("Sleep timer", "15 minutes")
        line, checked = sleep_menu(app)
        self.assertRegex(line, r"^Sleep timer \(0:\d\d left\)$")
        self.assertEqual(checked, ["15 minutes"])
        self.assertEqual(reader.value(volume), "60%", "the fade moved the volume slider")
        app.wait(lambda: re.search(r"sleep \d+ min$", said(app)), "the minutes left, under the title")
        app.wait(lambda: app.title() == "Wasabi", "the sleep timer to stop playback", 40)
        self.assertGreater(time.monotonic() - began, 17, "stopped before the time was up")
        time.sleep(4.5)  # longer than an ordinary message stays
        self.assertEqual(said(app), "Sleep timer stopped the music")
        self.assertEqual(sleep_menu(app), SLEEP_OFF)
        self.assertEqual(reader.value(volume), "60%")
        app.click(*PANEL)
        self.assertRegex(said(app), r"^a, .*from 0:[45]\d", "the place was not kept")
        app.close()
        saved = self.box.read_json()
        self.assertEqual(saved["volume"], 60)
        self.assertTrue(40000 <= saved["last_at"] < 70000, f"saved at {saved['last_at']} ms")
        app = self.open()
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        self.play(app)
        app.wait(lambda: reader.value(reader.find("Time played or time left")) >= "0:40", "Play to go on there")
        Menu(app).choose("Sleep timer", "15 minutes")
        app.key("C")  # paused when the time is up
        app.wait(lambda: said(app) == "Sleep timer stopped the music", "the timer to end a paused track", 40)
        app.close()
        self.assertGreaterEqual(self.box.read_json()["last_at"], 40000, "a paused track lost its place")

    def test_05_what_the_user_does_during_the_fade_cancels(self):
        silence(self.box.path("a.wav"), 300)
        silence(self.box.path("b.wav"), 300)
        silence(self.box.path("c.wav"), 2)
        self.box.env["WASABI_TEST_MINUTE_MS"] = "2000"  # 15 "minutes" are inside the fade, 90 are not yet
        self.settings(volume=60)
        app = self.open()
        self.play(app)

        def set_timer(choice):
            Menu(app).choose("Sleep timer", choice)
            self.assertEqual(sleep_menu(app)[1], [choice])

        def cancelled(what, message="Sleep timer off, playing on"):
            self.assertEqual(said(app), message, what)
            self.assertEqual(sleep_menu(app), SLEEP_OFF, f"{what} did not cancel")

        set_timer("90 minutes")  # not fading: nothing cancels
        self.wheel(app, 1)
        app.key("X")
        app.key(drive.VK_RIGHT)
        app.key("B")
        self.assertEqual(sleep_menu(app)[1], ["90 minutes"], "cancelled before the fade")
        app.key("Z")
        set_timer("15 minutes")
        self.wheel(app, -1)
        cancelled("a volume change", "Sleep timer off")
        set_timer("15 minutes")
        app.key("X")
        cancelled("Play")
        app.key("C")  # paused
        set_timer("15 minutes")
        app.key("C")  # and on again
        cancelled("going on after a pause")
        set_timer("15 minutes")
        app.key("B")
        cancelled("Next")
        set_timer("15 minutes")
        app.key("Z")
        cancelled("Previous")
        set_timer("15 minutes")
        app.key(drive.VK_RIGHT)
        cancelled("a seek")
        set_timer("30 minutes")
        Menu(app).choose("Sleep timer", "Off")
        self.assertEqual(sleep_menu(app), SLEEP_OFF)
        app.key("B")
        app.key("B")  # c, 2 s long: what follows it by itself is a again
        app.wait(lambda: app.title() == "c - Wasabi", "the short file")
        set_timer("15 minutes")
        app.wait(lambda: app.title() == "a - Wasabi" or app.title() == "Wasabi", "the next track", 20)
        self.assertEqual(sleep_menu(app)[1], ["15 minutes"], "going on to the next track cancelled")
        app.close()
        self.assertEqual(self.box.read_json()["volume"], 60)  # one step up and one down

    def end_of_the_timer(self, **more):
        """The sleep timer stops a playing file within 2 s."""
        silence(self.box.path("a.wav"), 120)
        self.box.env["WASABI_TEST_MINUTE_MS"] = "100"
        self.box.write_settings(**more)
        app = self.open()
        self.play(app)
        return app

    def test_12_no_warning_pushes_out_another(self):
        silence(self.box.path("a.wav"), 30)
        for skin in ("Glass Classic", "Black Glass", "Frosted Glass", "Liquid Metal", "Winamp Classic"):
            with self.subTest(skin):
                self.box.write_settings(skin=skin, record_playing=True, last_file=self.box.path("a.wav"))
                app = self.open()
                Menu(app).choose("Sleep timer", "90 minutes")
                app.wait(lambda: said(app).startswith("a, "), "the message to go", 10)
                line = said(app)
                self.assertRegex(line, r"R: OTHER(S| PROGRAMS)\b.*sleep \d+", "a warning is missing")
                app.close()

    def test_13_stopped_the_music_goes_when_it_plays_again(self):
        app = self.end_of_the_timer()
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: said(app) == "Sleep timer stopped the music", "the end", 20)
        user32.PostMessageW(app.window, WM_HOTKEY, HOTKEY_PLAY, 0)  # a global hotkey or media key: no key or click here
        app.wait(lambda: app.title() == "a - Wasabi", "it to play again", SPEAKER_LIMIT)
        self.assertNotIn("stopped the music", said(app))
        app.close()

    def test_14_the_strip_keeps_the_message(self):
        app = self.end_of_the_timer(playlist=False)
        app.click(*client_point(app, "Shrink to a strip, or back"))
        Menu(app, keys=True).choose("Sleep timer", "15 minutes")
        app.wait(lambda: app.title() == "Wasabi", "the end", 20)
        time.sleep(0.5)
        waiting = picture(app.window)
        app.send(WM_RBUTTONDOWN, 2, 8 << 16 | 60)  # a click that starts no drag: there is no mouse on the hidden desktop
        app.key("Y")  # nothing is on this key
        app.send(WM_LBUTTONDBLCLK, 1, round(8 * app.scale) << 16 | round(60 * app.scale))  # opens the window
        app.send(WM_LBUTTONUP, 0, round(8 * app.scale) << 16 | round(60 * app.scale))
        self.assertEqual(said(app), "Sleep timer stopped the music", "gone before it could be seen")
        app.click(*PANEL)
        app.click(*client_point(app, "Shrink to a strip, or back"))
        time.sleep(0.5)
        self.assertNotEqual(picture(app.window), waiting, "the strip did not show that a message waits")
        app.close()

    def test_15_a_jump_before_the_length_is_read(self):
        """Right after a file starts its length may not be read yet: a jump then went to the start."""
        silence(self.box.path("a.wav"), 120)
        with open(os.path.join(self.box.data, "bookmarks.json"), "w", encoding="utf-8") as f:
            json.dump({self.box.path("a.wav").lower(): [30]}, f)
        self.box.env["WASABI_TEST_SCAN_MS"] = "90000"
        self.box.write_settings()
        app = self.open()
        reader = Accessible(app.window)
        self.addCleanup(reader.close)
        clock, row = reader.find("Time played or time left"), reader.find("a")
        self.play(app)
        app.key("C")  # paused: the place moves only by the jumps

        def reads(what, expected):
            with self.subTest(what):
                app.wait(lambda: reader.value(clock) == expected, f"{what} to reach {expected}, not {reader.value(clock)}", 5)
            app.key(0x24)  # Home
            app.wait(lambda: reader.value(clock) == "0:00", "the start", 5)

        for _ in range(4):
            app.key(drive.VK_RIGHT)
        reads("Right", "0:20")
        for _ in range(4):
            app.key(drive.VK_RIGHT)
        app.key(0x25)  # Left
        reads("Left", "0:15")
        app.key(drive.VK_PERIOD)
        reads("a bookmark", "0:30")

        def type_a_time(text):
            Menu(app).choose("Go to a time\u2026")
            box = app.edit_box("0:00")
            self.assertTrue(box, "no box to type a time in")
            app.set_text(box, text)
            app.key(drive.VK_RETURN, box)

        type_a_time("1:00")
        reads("a typed time", "1:00")
        type_a_time("9:00")  # past the end of the file, which nothing knows yet
        app.key("C")
        # Playing again may have to open the speaker, which on this PC has taken over half a minute
        app.wait(lambda: app.title() == "Wasabi", "the file to end", 70)
        self.assertNotIn("cannot read", said(app))
        self.assertEqual(reader.value(row), "", "the length was read before the end of the test, which so proves nothing")
        app.close()

    def test_11_the_fade_is_heard_by_windows(self):
        """By Windows' own meter of what this process plays: a tone 60 dB below full, which nobody hears."""
        with wave.open(self.box.path("a.wav"), "wb") as f:
            f.setparams((2, 2, RATE, 0, "NONE", ""))
            f.writeframes(b"".join(int(33 * (1 if i // 50 % 2 else -1)).to_bytes(2, "little", signed=True) * 2 for i in range(RATE)) * 60)
        self.box.env["WASABI_TEST_MINUTE_MS"] = "600"  # 9 s, all in the fade: from 0.3 of the volume down
        self.settings(volume=100, fade=False)
        app = self.open()
        self.play(app)
        pid = app.process.pid

        def loud():
            values = []
            for _ in range(10):
                values.append(peak(pid) or 0.0)
                time.sleep(0.05)
            return max(values)

        full = app.wait(lambda: loud() > 0.0005 and loud(), "the tone to reach Windows", SPEAKER_LIMIT)
        Menu(app).choose("Sleep timer", "15 minutes")
        time.sleep(4)  # 5 s left: a sixth of the volume
        self.assertEqual(app.title(), "a - Wasabi", "the machine was too slow for this measurement")
        faded = loud()
        self.assertLess(faded, full / 4, f"no fade: {faded} of {full}")
        app.close()

    def test_06_the_time_is_up_with_nothing_playing(self):
        self.box.env["WASABI_TEST_MINUTE_MS"] = "100"
        self.box.write_settings()
        app = self.open()
        Menu(app).choose("Sleep timer", "15 minutes")
        app.wait(lambda: sleep_menu(app) == SLEEP_OFF, "the timer to end by itself")
        self.assertEqual(app.title(), "Wasabi")
        app.close()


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
