"""Runs a copy of Wasabi in a temp folder and works it through window messages, for ui_test.py and measure.py.

Safe to run while another Wasabi is open:
- RECORDER_DATA moves the settings and skips the single-instance check.
- Recordings go where the .env three folders above the program says, so the copy is <temp>\\a\\b\\Wasabi.exe.
- The copy runs on a hidden Windows desktop of its own, never shown, so that it cannot take the keyboard from the
  person at the PC and FindWindow on their desktop (a file they open) cannot find it. There is no way back to their
  desktop: if the hidden one cannot be had, nothing is started. A watcher on their desktop counts what got through.
- Only the window of the process started here is used, with window messages only. It is also disabled.

Run by itself it only says whether there is a desktop to test on.
"""
import ctypes
import json
import os
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from ctypes import wintypes

user32 = ctypes.WinDLL("user32", use_last_error=True)
kernel32 = ctypes.WinDLL("kernel32", use_last_error=True)
psapi = ctypes.WinDLL("psapi", use_last_error=True)


def _declare(library, name, result, *arguments):
    function = getattr(library, name)
    function.restype, function.argtypes = result, arguments


_WINDOWS_PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)
_declare(user32, "EnumWindows", wintypes.BOOL, _WINDOWS_PROC, wintypes.LPARAM)
_declare(user32, "EnumDesktopWindows", wintypes.BOOL, wintypes.HANDLE, _WINDOWS_PROC, wintypes.LPARAM)
_declare(user32, "CreateDesktopW", wintypes.HANDLE, wintypes.LPCWSTR, wintypes.LPCWSTR, ctypes.c_void_p, wintypes.DWORD,
         wintypes.DWORD, ctypes.c_void_p)
_declare(user32, "SetThreadDesktop", wintypes.BOOL, wintypes.HANDLE)
_declare(user32, "GetThreadDesktop", wintypes.HANDLE, wintypes.DWORD)
_declare(user32, "GetForegroundWindow", wintypes.HWND)
_declare(user32, "FindWindowW", wintypes.HWND, wintypes.LPCWSTR, wintypes.LPCWSTR)
_declare(kernel32, "CreateProcessW", wintypes.BOOL, wintypes.LPCWSTR, wintypes.LPWSTR, ctypes.c_void_p, ctypes.c_void_p,
         wintypes.BOOL, wintypes.DWORD, ctypes.c_void_p, wintypes.LPCWSTR, ctypes.c_void_p, ctypes.c_void_p)
_declare(kernel32, "OpenProcess", wintypes.HANDLE, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
_declare(kernel32, "ResumeThread", wintypes.DWORD, wintypes.HANDLE)
_declare(kernel32, "TerminateProcess", wintypes.BOOL, wintypes.HANDLE, wintypes.UINT)
_declare(kernel32, "WaitForSingleObject", wintypes.DWORD, wintypes.HANDLE, wintypes.DWORD)
_declare(kernel32, "GetExitCodeProcess", wintypes.BOOL, wintypes.HANDLE, ctypes.POINTER(wintypes.DWORD))
_declare(kernel32, "CloseHandle", wintypes.BOOL, wintypes.HANDLE)
_declare(kernel32, "GetCurrentThreadId", wintypes.DWORD)
_declare(user32, "EnumChildWindows", wintypes.BOOL, wintypes.HWND, _WINDOWS_PROC, wintypes.LPARAM)
_declare(user32, "GetWindowThreadProcessId", wintypes.DWORD, wintypes.HWND, ctypes.POINTER(wintypes.DWORD))
_declare(user32, "GetClassNameW", ctypes.c_int, wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
_declare(user32, "GetWindowTextW", ctypes.c_int, wintypes.HWND, wintypes.LPWSTR, ctypes.c_int)
_declare(user32, "IsWindowVisible", wintypes.BOOL, wintypes.HWND)
_declare(user32, "EnableWindow", wintypes.BOOL, wintypes.HWND, wintypes.BOOL)
_declare(user32, "GetDpiForWindow", wintypes.UINT, wintypes.HWND)
_declare(user32, "SetProcessDpiAwarenessContext", wintypes.BOOL, ctypes.c_void_p)
_declare(user32, "SendMessageTimeoutW", ctypes.c_size_t, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, ctypes.c_void_p,
         wintypes.UINT, wintypes.UINT, ctypes.POINTER(ctypes.c_size_t))
_declare(user32, "PostMessageW", wintypes.BOOL, wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM)
_declare(user32, "OpenInputDesktop", wintypes.HANDLE, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD)
_declare(user32, "CloseDesktop", wintypes.BOOL, wintypes.HANDLE)
_declare(user32, "GetUserObjectInformationW", wintypes.BOOL, wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p,
         wintypes.DWORD, ctypes.c_void_p)
_declare(user32, "GetSystemMetrics", ctypes.c_int, ctypes.c_int)
_declare(user32, "RegisterHotKey", wintypes.BOOL, wintypes.HWND, ctypes.c_int, wintypes.UINT, wintypes.UINT)
_declare(user32, "UnregisterHotKey", wintypes.BOOL, wintypes.HWND, ctypes.c_int)
_declare(kernel32, "CreateJobObjectW", wintypes.HANDLE, ctypes.c_void_p, wintypes.LPCWSTR)
_declare(kernel32, "SetInformationJobObject", wintypes.BOOL, wintypes.HANDLE, ctypes.c_int, ctypes.c_void_p, wintypes.DWORD)
_declare(kernel32, "AssignProcessToJobObject", wintypes.BOOL, wintypes.HANDLE, wintypes.HANDLE)
_declare(kernel32, "GetProcessTimes", wintypes.BOOL, wintypes.HANDLE, *[ctypes.c_void_p] * 4)
_declare(psapi, "GetProcessMemoryInfo", wintypes.BOOL, wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD)

user32.SetProcessDpiAwarenessContext(ctypes.c_void_p(-4))  # per monitor: window pixels as the program sees them

WM_CLOSE, WM_SETTEXT, WM_GETTEXT = 0x10, 0x0C, 0x0D
WM_KEYDOWN, WM_LBUTTONDOWN, WM_LBUTTONUP = 0x100, 0x201, 0x202
VK_RETURN, VK_UP, VK_RIGHT, VK_DOWN, VK_F2, VK_PERIOD, VK_SLOWER, VK_FASTER = 13, 0x26, 0x27, 0x28, 0x71, 0xBE, 0xDB, 0xDD


class Failed(AssertionError):
    pass


def desktop_problem():
    """Why windows cannot be tested now, or None."""
    desktop = user32.OpenInputDesktop(0, False, 1)
    name = ctypes.create_unicode_buffer(64)
    if desktop:
        user32.GetUserObjectInformationW(desktop, 2, name, ctypes.sizeof(name), None)
        user32.CloseDesktop(desktop)
    if name.value.lower() != "default":
        return "the screen is locked, or there is no desktop. Unlock it and run again"
    if not user32.GetSystemMetrics(80):  # SM_CMONITORS
        return "Windows reports no screen"


def wait_for(condition, what, seconds=15, process=None):
    """The first true value of condition(). A file that is not there or half written yet counts as not yet."""
    end, last = time.monotonic() + seconds, ""
    while True:
        try:
            value = condition()
            if value:
                return value
        except (OSError, ValueError, EOFError) as error:
            last = f" ({type(error).__name__})"
        if process and process.poll() is not None:
            raise Failed(f"Wasabi ended with code {process.returncode} while waiting for {what}")
        if time.monotonic() > end:
            raise Failed(f"not within {seconds} s: {what}{last}")
        time.sleep(0.05)


def under_temp(path):
    temp = os.path.normcase(os.path.realpath(tempfile.gettempdir())) + os.sep
    return os.path.normcase(os.path.realpath(path)).startswith(temp)


def _kill_with_us():
    """A job that ends the test copies if this process is stopped half way."""
    class Basic(ctypes.Structure):
        _fields_ = [("times", ctypes.c_int64 * 2), ("flags", wintypes.DWORD), ("sizes", ctypes.c_size_t * 2),
                    ("processes", wintypes.DWORD), ("affinity", ctypes.c_size_t), ("classes", wintypes.DWORD * 2)]

    class Extended(ctypes.Structure):
        _fields_ = [("basic", Basic), ("io", ctypes.c_uint64 * 6), ("memory", ctypes.c_size_t * 4)]

    job = kernel32.CreateJobObjectW(None, None)
    limits = Extended()
    limits.basic.flags = 0x2000  # JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
    if not job or not kernel32.SetInformationJobObject(job, 9, ctypes.byref(limits), ctypes.sizeof(limits)):
        raise ctypes.WinError(ctypes.get_last_error())
    return job


_JOB = _kill_with_us()


def _end_with(parent):
    """Ends this process, and with it the job and the test copies, when the process with this id ends: run.ps1 names
    itself, and killing it would not otherwise stop Python."""
    handle = kernel32.OpenProcess(0x00100000, False, parent)  # SYNCHRONIZE
    if not handle:
        sys.exit(f"Refusing to start: cannot watch the test run that started this (Windows error {ctypes.get_last_error()})")

    def watch():
        if kernel32.WaitForSingleObject(handle, 0xFFFFFFFF) == 0:  # INFINITE
            os._exit(1)

    threading.Thread(target=watch, daemon=True).start()


if os.environ.get("WASABI_TEST_PARENT"):
    _end_with(int(os.environ["WASABI_TEST_PARENT"]))


def desktop_name(desktop):
    name = ctypes.create_unicode_buffer(128)
    if not desktop or not user32.GetUserObjectInformationW(desktop, 2, name, ctypes.sizeof(name), None):  # UOI_NAME
        return ""
    return name.value


def _owner(window):
    owner = wintypes.DWORD()
    thread = user32.GetWindowThreadProcessId(window, ctypes.byref(owner))
    return owner.value, thread


class _Watcher(threading.Thread):
    """Stays on the person's desktop and looks, every 20 ms, for anything of a running test copy there."""

    def __init__(self):
        super().__init__(daemon=True)
        self.running = {}  # process id: _Process
        self.samples = self.in_front = self.visible_there = self.found_by_name = 0
        self.desktop, self.ready = "", threading.Event()

    def run(self):
        self.desktop = desktop_name(user32.GetThreadDesktop(kernel32.GetCurrentThreadId()))
        self.ready.set()
        there = []

        def look(window, _):
            there.append(_owner(window)[0])
            return True

        callback = _WINDOWS_PROC(look)
        while True:
            pids = {pid for pid, process in list(self.running.items()) if process.poll() is None}
            if pids:
                there.clear()
                user32.EnumWindows(callback, 0)
                front, named = user32.GetForegroundWindow(), user32.FindWindowW("WorkstationRecorder", None)
                self.samples += 1
                self.in_front += bool(front) and _owner(front)[0] in pids
                self.visible_there += not pids.isdisjoint(there)
                self.found_by_name += bool(named) and _owner(named)[0] in pids
            time.sleep(0.02)


_desktop = None  # (handle, name) of the hidden desktop, once this thread is on it
_watcher = None


def join_test_desktop():
    """Puts this thread on a new hidden desktop, before it has anything to do with a window. Never SwitchDesktop."""
    global _desktop, _watcher
    if _desktop:
        return
    watcher = _Watcher()
    watcher.start()
    name = f"WasabiTest-{os.getpid()}-{os.urandom(4).hex()}"
    desktop = user32.CreateDesktopW(name, None, None, 0, 0x10000000, None)  # GENERIC_ALL
    if not desktop or not user32.SetThreadDesktop(desktop):
        sys.exit(f"Refusing to start: no separate desktop to test on (Windows error {ctypes.get_last_error()})")
    if not watcher.ready.wait(5) or watcher.desktop.lower() != "default":
        sys.exit("Refusing to start: cannot watch the desktop in use")
    _desktop, _watcher = (desktop, name), watcher


def isolation_report():
    """Prints what the watcher saw; true if no test copy ever reached the person's desktop."""
    w = _watcher
    clean = bool(w and w.samples) and not (w.in_front or w.visible_there or w.found_by_name)
    print(f"Isolation: {w.samples if w else 0} samples while a test copy ran; on your desktop: in front "
          f"{w.in_front if w else '?'}, a window {w.visible_there if w else '?'}, found by FindWindow "
          f"{w.found_by_name if w else '?'}")
    if not clean:
        print("FAIL: isolation was not shown")
    return clean


class _StartupInfo(ctypes.Structure):
    _fields_ = [("cb", wintypes.DWORD), ("reserved", wintypes.LPWSTR), ("desktop", wintypes.LPWSTR),
                ("title", wintypes.LPWSTR), ("numbers", wintypes.DWORD * 8), ("show", wintypes.WORD),
                ("reserved_size", wintypes.WORD), ("reserved_bytes", ctypes.c_void_p), ("handles", wintypes.HANDLE * 3)]


class _ProcessInfo(ctypes.Structure):
    _fields_ = [("process", wintypes.HANDLE), ("thread", wintypes.HANDLE), ("pid", wintypes.DWORD), ("tid", wintypes.DWORD)]


class _Process:
    """A program started on the hidden desktop: suspended, put in the job, and only then let run. subprocess cannot
    name a desktop."""

    def __init__(self, command, env, cwd):
        join_test_desktop()
        startup, info = _StartupInfo(), _ProcessInfo()
        startup.cb, startup.desktop = ctypes.sizeof(startup), "WinSta0\\" + _desktop[1]
        line = ctypes.create_unicode_buffer(subprocess.list2cmdline(command))
        block = ctypes.create_unicode_buffer(
            "".join(f"{k}={v}\0" for k, v in sorted(env.items(), key=lambda item: item[0].upper())))
        flags = 0x4 | 0x400  # CREATE_SUSPENDED, CREATE_UNICODE_ENVIRONMENT
        if not kernel32.CreateProcessW(command[0], line, None, None, False, flags, block, cwd,
                                       ctypes.byref(startup), ctypes.byref(info)):
            raise ctypes.WinError(ctypes.get_last_error())
        self.handle, self.pid, self.returncode = info.process, info.pid, None
        try:
            if not kernel32.AssignProcessToJobObject(_JOB, self.handle):
                raise ctypes.WinError(ctypes.get_last_error())
            _watcher.running[self.pid] = self  # the handle stays open, so the id is not given to another program
            if kernel32.ResumeThread(info.thread) == 0xFFFFFFFF:
                raise ctypes.WinError(ctypes.get_last_error())
        except BaseException:
            self.kill()
            raise
        finally:
            kernel32.CloseHandle(info.thread)

    def poll(self):
        if self.returncode is None and not kernel32.WaitForSingleObject(self.handle, 0):
            code = wintypes.DWORD()
            kernel32.GetExitCodeProcess(self.handle, ctypes.byref(code))
            self.returncode = code.value
        return self.returncode

    def wait(self, seconds):
        kernel32.WaitForSingleObject(self.handle, int(seconds * 1000))
        if self.poll() is None:
            raise subprocess.TimeoutExpired("Wasabi", seconds)
        return self.returncode

    def kill(self):
        if self.poll() is None:
            kernel32.TerminateProcess(self.handle, 1)
            self.wait(10)

    def windows(self):
        """Its visible top-level windows on the hidden desktop."""
        found = []

        def look(window, _):
            if _owner(window)[0] == self.pid and user32.IsWindowVisible(window):
                found.append(window)
            return True

        user32.EnumDesktopWindows(_desktop[0], _WINDOWS_PROC(look), 0)
        return found

    def check_is_hidden(self, window):
        name = desktop_name(user32.GetThreadDesktop(_owner(window)[1]))
        if name != _desktop[1]:
            self.kill()
            raise Failed(f"the window is on the desktop '{name}', not on the test desktop, so the program was ended")


class Sandbox:
    """A temp folder with a copy of the program, its settings, its recordings folder and some music."""

    def __init__(self, program):
        real = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))), "Wasabi.exe")
        if os.path.normcase(os.path.abspath(program)) == os.path.normcase(real):
            sys.exit("Give a test build, not native\\Wasabi.exe")
        if not os.path.isfile(program):  # before anything is made, so that nothing is left behind
            raise Failed(f"there is no program at {program}")
        self.root = os.path.realpath(tempfile.mkdtemp(prefix="wasabi ui "))  # full names, not PROFES~1: Wasabi writes those
        try:
            self._fill(program)
        except BaseException:
            self.remove()
            raise

    def _fill(self, program):
        self.data, self.music, self.recordings, profile, binary = (
            os.path.join(self.root, *p) for p in (("data",), ("music",), ("recordings",), ("profile",), ("a", "b")))
        for folder in (self.data, self.music, self.recordings, profile, binary):
            os.makedirs(folder)
        self.program = os.path.join(binary, "Wasabi.exe")
        shutil.copyfile(program, self.program)
        env_file = os.path.join(self.root, ".env")
        with open(env_file, "w", encoding="utf-8") as f:
            f.write(f"RECORDINGS_DIR={self.recordings}\n")
        self.env = os.environ | {"RECORDER_DATA": self.data, "APPDATA": self.data, "USERPROFILE": profile}
        three_up = os.path.dirname(os.path.dirname(os.path.dirname(self.program)))
        if three_up != self.root or not all(map(under_temp, (self.program, env_file, self.data, self.recordings))):
            sys.exit("Refusing to start: the program, its settings and its recordings must all be under temp")

    def path(self, name):
        return os.path.join(self.music, name)

    def settings_file(self):
        return os.path.join(self.data, "recorder.json")

    def write_settings(self, **more):
        quiet = dict(volume=0, hotkey="off", media_keys=False)
        usual = dict(visual="off", skin="Glass Classic", playlist=True, folder=self.music, x=80, y=60)
        with open(self.settings_file(), "w", encoding="utf-8") as f:
            json.dump(usual | more | quiet, f)

    def read_json(self, name="recorder.json"):
        with open(os.path.join(self.data, name), encoding="utf-8") as f:
            return json.load(f)

    def bookmarks(self):
        """{file name: [seconds]}; empty before the first one."""
        if not os.path.exists(os.path.join(self.data, "bookmarks.json")):
            return {}
        return {os.path.basename(path): times for path, times in self.read_json("bookmarks.json").items()}

    def recorded(self):
        """Sound files in the recordings folder. No test records, so any is from the microphone."""
        return [name for _, _, files in os.walk(self.recordings) for name in files if name.lower().endswith((".wav", ".flac"))]

    def remove(self):
        for attempt in range(50):
            try:
                return shutil.rmtree(self.root)
            except OSError:  # the virus scanner may hold the program for a moment after it ends
                time.sleep(0.2)
        print(f"WARNING: could not remove the test folder {self.root}")


class Wasabi:
    """One run of the test copy. Leaving the with-block ends it if close() did not."""

    def __init__(self, box, *arguments):
        if not under_temp(box.data):
            sys.exit("Refusing to start: the settings are not under temp")
        started = time.monotonic()
        self.process = _Process([box.program, *arguments], box.env, box.root)
        try:
            self.window = wait_for(self._find, "its window", 60, self.process)
            self.process.check_is_hidden(self.window)
            user32.EnableWindow(self.window, False)
            self.send(0)  # answered: its message loop runs
        except BaseException:
            self.kill()
            raise
        self.start_seconds = time.monotonic() - started
        self.scale = user32.GetDpiForWindow(self.window) / 96

    def __enter__(self):
        return self

    def __exit__(self, *_):
        self.kill()

    def kill(self):
        if self.process.poll() is None:
            self.process.kill()
            self.process.wait(10)

    def _find(self):
        if _watcher.visible_there or _watcher.in_front:
            raise Failed("a window of the test copy reached your desktop")
        for window in self.process.windows():
            name = ctypes.create_unicode_buffer(64)
            user32.GetClassNameW(window, name, 64)
            if name.value == "WorkstationRecorder":
                return window

    def send(self, message, wparam=0, lparam=0, window=None):
        answer = ctypes.c_size_t()
        if not user32.SendMessageTimeoutW(window or self.window, message, wparam, lparam, 2, 10000, ctypes.byref(answer)):
            raise Failed(f"Wasabi did not answer message {message:#x} within 10 s")
        return answer.value

    def key(self, code, window=None):
        self.send(WM_KEYDOWN, code if isinstance(code, int) else ord(code), 0, window)

    def click(self, x, y):
        """At skin coordinates: the 96 dpi pixels of skin.cpp."""
        at = round(y * self.scale) << 16 | round(x * self.scale)
        self.send(WM_LBUTTONDOWN, 1, at)
        self.send(WM_LBUTTONUP, 0, at)

    def title(self):
        text = ctypes.create_unicode_buffer(300)
        user32.GetWindowTextW(self.window, text, 300)
        return text.value

    def edit_box(self, text):
        """The text box inside the window that holds this text, or None."""
        found = []

        def look(child, _):
            value = ctypes.create_unicode_buffer(300)
            self.send(WM_GETTEXT, 300, ctypes.addressof(value), child)
            if value.value == text:
                found.append(child)
            return True

        user32.EnumChildWindows(self.window, _WINDOWS_PROC(look), 0)
        return found[0] if len(found) == 1 else None

    def set_text(self, box, text):
        value = ctypes.create_unicode_buffer(text)
        self.send(WM_SETTEXT, 0, ctypes.addressof(value), box)

    def wait(self, condition, what, seconds=15):
        return wait_for(condition, what, seconds, self.process)

    def close(self):
        """As the X button does; fails unless the program ends by itself with code 0."""
        user32.PostMessageW(self.window, WM_CLOSE, 0, 0)
        try:
            code = self.process.wait(20)
        except subprocess.TimeoutExpired:
            raise Failed("Wasabi was still running 20 s after it was told to close")
        if code:
            raise Failed(f"Wasabi closed with code {code}")

    def cpu_seconds(self):
        times = [ctypes.c_uint64() for _ in range(4)]  # created, ended, kernel, user; in 100 ns
        if not kernel32.GetProcessTimes(self.process.handle, *map(ctypes.byref, times)):
            raise ctypes.WinError(ctypes.get_last_error())
        return (times[2].value + times[3].value) / 1e7

    def memory(self):
        """(working set, private) in bytes."""
        class Counters(ctypes.Structure):
            _fields_ = [("cb", wintypes.DWORD), ("faults", wintypes.DWORD)] + [
                (name, ctypes.c_size_t) for name in ("peak", "working_set", "a", "b", "c", "d", "page", "peak_page", "private")]

        counters = Counters()
        counters.cb = ctypes.sizeof(counters)
        if not psapi.GetProcessMemoryInfo(self.process.handle, ctypes.byref(counters), counters.cb):
            raise ctypes.WinError(ctypes.get_last_error())
        return counters.working_set, counters.private


class RealFolders:
    """Names, sizes and times of the user's own recordings and settings, to see that a test run left them alone.
    Nothing is opened and no name is printed."""

    def __init__(self):
        self.folders = {"Documents\\Recordings": os.path.join(os.environ["USERPROFILE"], "Documents", "Recordings"),
                        "%APPDATA%\\Workstation": os.path.join(os.environ["APPDATA"], "Workstation")}
        self.before = self._look()

    def _look(self):
        seen = {}
        for label, folder in self.folders.items():
            found = seen[label] = set()
            for parent, _, files in os.walk(folder):
                for name in files:
                    path = os.path.join(parent, name)
                    try:
                        info = os.stat(path)
                    except OSError:
                        continue
                    found.add((path, info.st_size, info.st_mtime_ns))
        return seen

    def report(self):
        now = self._look()
        for label in self.folders:
            if now[label] != self.before[label]:
                print(f"WARNING: {label} changed during the run ({len(self.before[label] ^ now[label])} differences). "
                      "Your own Wasabi may have done that; please look.")
            else:
                print(f"Unchanged: {label} ({len(now[label])} files)")


def require_desktop():
    problem = desktop_problem()
    if problem:
        print(f"FAIL: cannot test the window: {problem}.")
        sys.exit(3)
    join_test_desktop()


if __name__ == "__main__":
    require_desktop()
