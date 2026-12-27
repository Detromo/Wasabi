"""Voice recorder and small music player (WAV, MP3, FLAC, OGG) with a hand-drawn retro window.
Recordings go to Documents\\Recordings\\YYYY-MM-DD_HH-MM-SS.wav, or to RECORDINGS_DIR from the .env file in the
repo root. Settings live in %APPDATA%\\Workstation\\recorder.json.
Layout: file and playlist logic, then audio threads, then the window. Only the window code touches tkinter.
"""
import array
import cmath
import collections
import ctypes
import datetime
import functools
import json
import math
import operator
import os
import queue
import random
import struct
import subprocess
import sys
import threading
import time
import tkinter as tk
import wave
from ctypes import wintypes
from pathlib import Path
from tkinter import filedialog, font as tkfont, messagebox

import miniaudio
import sounddevice as sd

RATE = 44100
BLOCK = 1024  # frames per playback write, about 23 ms
FORMATS = {".wav", ".mp3", ".flac", ".ogg"}
EQ_BANDS = (60, 125, 250, 500, 1000, 2000, 4000, 8000, 12000, 16000)  # Hz
EQ_MOST = 12  # dB up or down
EQ_PRESETS = {  # dB for each band
    "Flat": (0, 0, 0, 0, 0, 0, 0, 0, 0, 0), "Voice": (-10, -6, -2, 0, 1, 4, 4, 1, 0, -2),
    "Bass": (7, 6, 4, 1, 0, 0, 0, 0, 0, 0), "Treble": (0, 0, 0, 0, 0, 1, 3, 5, 6, 6),
    "Loudness": (6, 4, 1, 0, -1, 0, 1, 3, 5, 5)}


# ---------------------------------------------------------------- files, settings, playlist (no UI, no audio)

def recordings_dir():
    default = Path.home() / "Documents" / "Recordings"
    try:
        lines = (Path(__file__).resolve().parent.parent / ".env").read_text(encoding="utf-8-sig").splitlines()
    except (OSError, UnicodeDecodeError):
        return default
    for line in lines:
        name, _, value = line.partition("=")
        if name.strip() == "RECORDINGS_DIR" and value.strip(" \t\"'"):
            return Path(os.path.expandvars(value.strip(" \t\"'")))
    return default


DEFAULTS = {"x": -99999, "y": -99999, "folder": "", "mic": "", "volume": 70, "shuffle": False, "repeat": "off",
            "on_top": False, "sort": "name", "visual": "spectrum", "playlist": False, "list_height": 190,
            "cut": False, "skin": "Glass Classic", "skins": False, "boost": False, "speed": 1.0,
            "hotkey": "Ctrl+Alt+R", "eq": False, "eq_open": False,
            "eq_bands": [0] * 10}  # eq: sound on or off, eq_open: panel, eq_bands: dB for each of EQ_BANDS
CHOICES = {"repeat": ("off", "all", "one"), "sort": ("name", "date"), "visual": ("spectrum", "scope", "off"),
           "volume": range(101), "list_height": range(100, 3000), "speed": (0.75, 1.0, 1.25, 1.5, 1.75, 2.0),
           "hotkey": ("Ctrl+Alt+R", "Ctrl+Alt+F9", "Ctrl+Shift+F9", "off")}


def load_settings(path):
    """Saved settings; anything missing, damaged or out of range gets its default."""
    try:
        saved = json.loads(Path(path).read_text(encoding="utf-8"))
        saved = saved if isinstance(saved, dict) else {}
    except (OSError, ValueError, RecursionError):
        saved = {}
    good = {k: v for k, v in saved.items() if type(v) is type(DEFAULTS.get(k)) and v in CHOICES.get(k, (v,))}
    bands = good.get("eq_bands", [])
    if len(bands) != len(EQ_BANDS) or not all(type(b) is int and abs(b) <= EQ_MOST for b in bands):
        good.pop("eq_bands", None)
    return DEFAULTS | good


def save_json(path, settings):
    path.parent.mkdir(parents=True, exist_ok=True)
    temp = path.with_suffix(".tmp")
    temp.write_text(json.dumps(settings, indent=1), encoding="utf-8")
    os.replace(temp, path)


class Bookmarks:
    """Marked moments of files, in seconds, kept in one small file of our own so that recordings are never changed."""

    def __init__(self, path):
        self.path = Path(path)
        try:
            saved = json.loads(self.path.read_text(encoding="utf-8"))
            self.all = {k: sorted(float(t) for t in v) for k, v in saved.items()}
        except (OSError, ValueError, TypeError, AttributeError, RecursionError):
            self.all = {}

    def of(self, path):
        return self.all.get(os.path.normcase(path), [])

    def put(self, path, times):
        """Replace the bookmarks of a file."""
        key = os.path.normcase(path)
        if times or key in self.all:
            self.all[key] = sorted(times)
            if not times:
                del self.all[key]
            save_json(self.path, self.all)

    def toggle(self, path, seconds, near=0.0):
        """Add a bookmark, or remove the ones this near. Returns True if one was added."""
        times = self.of(path)
        far = [t for t in times if abs(t - seconds) > near]
        added = len(far) == len(times)
        self.put(path, far + [seconds] * added)
        return added

    def beside(self, path, seconds, delta):
        """The next (delta 1) or previous (-1) bookmark, or None."""
        times = [t for t in self.of(path) if (t > seconds if delta > 0 else t < seconds)]
        return (min(times) if delta > 0 else max(times)) if times else None


def carry_over(times, start, end, remove):
    """Where bookmarks end up in a file made by save_clip()."""
    end = math.inf if end is None else end
    if remove:
        return [t if t < start else t - (end - start) for t in times if not start <= t <= end]
    return [t - start for t in times if start <= t <= end]


RESERVED = {"CON", "PRN", "AUX", "NUL", "CONIN$", "CONOUT$"}
RESERVED |= {port + n for port in ("COM", "LPT") for n in "123456789¹²³"}


def rename_file(path, stem):
    """Rename, keeping folder and extension. Returns the new path; raises ValueError with a message to show."""
    stem = stem.strip()
    if not stem:
        raise ValueError("Type a name")
    if any(c in '<>:"/\\|?*' or ord(c) < 32 for c in stem):
        raise ValueError('Not allowed in names: < > : " / \\ | ? *')
    if stem.split(".")[0].rstrip().upper() in RESERVED:
        raise ValueError("Windows reserves that name")
    target = path.parent / (stem + path.suffix)
    try:
        if target.exists() and not target.samefile(path):
            raise FileExistsError
        os.rename(path, target)  # on Windows this never overwrites, even if a file appeared just now
    except FileExistsError:
        raise ValueError("That name is already taken") from None
    except OSError as e:
        raise ValueError(f"Cannot rename: {e.strerror}") from None
    return target


class FileOp(ctypes.Structure):
    _fields_ = [("hwnd", wintypes.HWND), ("func", wintypes.UINT), ("source", ctypes.c_void_p),
                ("target", ctypes.c_void_p), ("flags", ctypes.c_uint16), ("aborted", wintypes.BOOL),
                ("mappings", ctypes.c_void_p), ("title", wintypes.LPCWSTR)]


def recycle(path):
    """Move a file to the Recycle Bin. Windows itself warns if the drive has none. True if the file is gone."""
    names = ctypes.create_unicode_buffer(str(Path(path).absolute()) + "\0")  # the list ends with two nulls
    # FO_DELETE; ALLOWUNDO | NOCONFIRMATION | SILENT | NOERRORUI | WANTNUKEWARNING
    op = FileOp(func=3, source=ctypes.addressof(names), flags=0x40 | 0x10 | 0x4 | 0x400 | 0x4000)
    ctypes.windll.shell32.SHFileOperationW(ctypes.byref(op))
    return not os.path.exists(path)


def ogg_seconds(path):
    """Length from the first and last OGG page. miniaudio's own reader fails on non-English file names."""
    with open(path, "rb") as f:
        head = f.read(4096)
        f.seek(max(0, os.path.getsize(path) - 70000))
        tail = f.read()
    start, last = head.find(b"\x01vorbis"), tail.rfind(b"OggS")
    if start < 0 or last < 0:
        raise ValueError("not OGG Vorbis")
    return struct.unpack_from("<q", tail, last + 6)[0] / struct.unpack_from("<I", head, start + 12)[0]


def file_seconds(path):
    """Length in seconds, or -1 if the file cannot be read."""
    try:
        return ogg_seconds(path) if path.suffix.lower() == ".ogg" else miniaudio.get_file_info(str(path)).duration
    except Exception:
        return -1


FADE = 220  # frames, 5 ms: long enough to hide the click of a cut


def read_part(source, channels, start, end, soft):
    """The samples of start..end seconds (end None: to the end), in chunks. soft: fade in and out where it was cut."""
    first, done = round(start * RATE), 0
    total = math.inf if end is None else round(end * RATE) - first
    chunks = miniaudio.stream_file(str(source), nchannels=channels, sample_rate=RATE, seek_frame=first)
    try:
        for chunk in chunks:
            if total < done + len(chunk) // channels:
                chunk = chunk[:(total - done) * channels]
            size = len(chunk) // channels
            if soft and (first and done < FADE or done + size > total - FADE):
                for i in range(len(chunk)):
                    at = done + i // channels
                    chunk[i] = int(chunk[i] * min(1, at / FADE if first else 1, (total - 1 - at) / FADE))
            done += size
            if chunk:
                yield chunk
            if done >= total:
                return
    finally:
        chunks.close()


def save_clip(source, start, end, remove=False, boost=False):
    """Copy start..end seconds (end None: to the end) to a new "<name> clip.wav" beside the source; returns its path.
    remove: copy everything else instead, to "<name> cut.wav". boost: as loud as possible without distortion."""
    try:
        channels = min(2, miniaudio.get_file_info(str(source)).nchannels)
    except miniaudio.DecodeError:  # OGG with a non-English name
        channels = 2
    parts = [(start, end)]
    if remove:
        parts = [(0, start)] * (start > 0) + [(end, None)] * (end is not None)

    def samples():
        for part in parts:
            yield from read_part(source, channels, *part, soft=remove or boost)

    louder = None
    if boost:
        peak = max((max(max(chunk), -min(chunk)) for chunk in samples()), default=0)
        gain = max(1, min(20, 32000 / max(1, peak)))  # at most 26 dB, so that silence stays silent
        louder = [max(-32768, min(32767, round(s * gain))) for s in (*range(32768), *range(-32768, 0))]
    kind, written = "cut" if remove else "clip", 0
    part = source.with_name(f"{source.stem} {kind}.{os.getpid()}.part")
    try:
        with open(part, "xb") as file, wave.open(file, "wb") as writer:
            writer.setparams((channels, 2, RATE, 0, "NONE", ""))
            for chunk in samples():
                writer.writeframesraw(array.array("h", map(louder.__getitem__, chunk)) if louder else chunk)
                written += len(chunk)
        if not written:
            raise ValueError("nothing would be left")
        for number in range(1, 1000):
            target = source.with_name(f"{source.stem} {kind}{f' {number}' if number > 1 else ''}.wav")
            try:
                os.rename(part, target)  # on Windows this never overwrites
                return target
            except FileExistsError:
                pass
        raise ValueError("too many clips of this file")
    finally:
        part.unlink(missing_ok=True)


def exact(seconds):
    """Minutes, seconds and thousandths."""
    if seconds is None:
        return "end"
    ms = round(seconds * 1000)
    return f"{ms // 60000}:{ms // 1000 % 60:02d}.{ms % 1000:03d}"


def clock(seconds):
    if seconds is None or seconds < 0:
        return "" if seconds is None else "--:--"
    return f"{int(seconds) // 60}:{int(seconds) % 60:02d}"


class Track:
    def __init__(self, path, modified, seconds=None):
        self.path, self.modified, self.seconds = path, modified, seconds


class Playlist:
    def __init__(self, sort="name", shuffle=False, repeat="off"):
        self.sort, self.shuffle, self.repeat = sort, shuffle, repeat
        self.folder, self.tracks, self.order = None, [], []  # order: the shuffled tracks

    def load(self, folder):
        """List a folder. Unchanged files keep their Track, so lengths and the current track survive a refresh."""
        old = {(t.path, t.modified): t for t in self.tracks}
        self.folder, self.tracks = Path(folder), []
        with os.scandir(folder) as entries:
            for e in entries:
                if os.path.splitext(e.name)[1].lower() in FORMATS and e.is_file():
                    key = Path(e.path), e.stat().st_mtime
                    self.tracks.append(old.get(key) or Track(*key))
        self.arrange()

    def arrange(self):
        self.tracks.sort(key=lambda t: t.path.name.casefold())
        if self.sort == "date":
            self.tracks.sort(key=lambda t: t.modified, reverse=True)  # newest first
        listed, ordered = set(self.tracks), set(self.order)
        new = [t for t in self.tracks if t not in ordered]
        self.order = [t for t in self.order if t in listed] + random.sample(new, len(new))

    def add(self, path, seconds):
        track = Track(path, path.stat().st_mtime, seconds)
        self.tracks = [t for t in self.tracks if t.path != path] + [track]
        self.arrange()
        return track

    def remove(self, track):
        self.tracks.remove(track)
        self.arrange()

    def find(self, text):
        return [t for t in self.tracks if text.casefold() in t.path.name.casefold()]

    def reshuffle(self, first=None):
        self.order = random.sample(self.tracks, len(self.tracks))
        self.order.sort(key=lambda t: t is not first)

    def step(self, current, delta, auto=False):
        """The next (delta 1) or previous (-1) track, or None at the end. auto: the current one has finished."""
        if auto and self.repeat == "one":
            return current
        order = self.order if self.shuffle else self.tracks
        if current not in order:
            return order[0] if order else None
        i = order.index(current) + delta
        if 0 <= i < len(order):
            return order[i]
        if self.repeat != "all":
            return None
        if self.shuffle and delta > 0:  # new round; never the same track twice in a row
            self.reshuffle(first=current)
            return self.order[1 % len(self.order)]
        return order[i % len(order)]


# ---------------------------------------------------------------- audio (threads; no tkinter)

# Some drivers drop a device for a moment, or hang inside Windows. So only the two thread classes below open, close or
# wait for audio devices, they reconnect after a dropout, and the window never waits long for them.
PA_LOCK = threading.Lock()  # PortAudio cannot open and close streams from two threads at once


def refresh_devices():
    """PortAudio lists devices once; restart it to see changes. Skipped while another thread is using audio."""
    if not PA_LOCK.acquire(timeout=1):
        return
    try:
        me = threading.current_thread()
        if not any(isinstance(t, AudioThread) and t is not me for t in threading.enumerate()):
            sd._terminate()
            sd._initialize()
    finally:
        PA_LOCK.release()


def microphones():
    """{name: device number}. DirectSound: full names, converts sample rates, lists each microphone once."""
    for api in sd.query_hostapis():
        if "DirectSound" in api["name"]:
            devices = [(i, sd.query_devices(i)) for i in api["devices"] if i != api["default_input_device"]]
            return {d["name"]: i for i, d in devices if d["max_input_channels"]}
    return {}


def com_call(pointer, index, *args):
    """Call method number `index` of a Windows COM object."""
    table = ctypes.cast(pointer, ctypes.POINTER(ctypes.POINTER(ctypes.c_void_p)))[0]
    kinds = [type(a) if isinstance(a, ctypes._SimpleCData) else ctypes.c_void_p for a in args]
    return ctypes.WINFUNCTYPE(ctypes.HRESULT, ctypes.c_void_p, *kinds)(table[index])(pointer, *args)


def guid(text):
    data = (ctypes.c_byte * 16)()
    ctypes.windll.ole32.CLSIDFromString(ctypes.c_wchar_p(text), data)
    return data


class MicLevel(threading.Thread):
    """Reads and sets the microphone's level and mute in Windows, the same ones as in Settings > Sound."""

    def __init__(self):
        super().__init__(daemon=True)
        self.level, self.muted = None, False  # level: 0-100, None if unknown
        self.requests = queue.Queue()
        self.start()

    def ask(self, mic, level=None, muted=None):
        """Change what is given, then read both back."""
        self.requests.put((mic, level, muted))

    def run(self):
        ctypes.windll.ole32.CoInitializeEx(None, 0)
        while True:
            request = self.requests.get()
            while not self.requests.empty():  # a slider sends many; only the last counts
                request = self.requests.get()
            self.objects = []
            try:
                self.update(*request)
            except OSError:
                self.level = None
            for pointer in reversed(self.objects):
                com_call(pointer, 2)  # Release

    def new_object(self, pointer, index, *args):
        """Call a method whose last parameter returns a COM object."""
        result = ctypes.c_void_p()
        com_call(pointer, index, *args, ctypes.byref(result))
        self.objects.append(result)
        return result

    def update(self, mic, level, muted):
        volume_kind = guid("{5CDF2C82-841E-4546-9722-0CF74078229A}")
        volume = self.new_object(self.find(mic), 3, volume_kind, ctypes.c_int(23), None)
        if level is not None:
            com_call(volume, 7, ctypes.c_float(level / 100), None)  # SetMasterVolumeLevelScalar
        if muted is not None:
            com_call(volume, 14, ctypes.c_int(muted), None)  # SetMute
        share, mute = ctypes.c_float(), ctypes.c_int()
        com_call(volume, 9, ctypes.byref(share))
        com_call(volume, 15, ctypes.byref(mute))
        self.level, self.muted = round(share.value * 100), bool(mute.value)

    def find(self, mic):
        """The microphone with this name, or the Windows default."""
        devices = ctypes.c_void_p()
        problem = ctypes.windll.ole32.CoCreateInstance(
            guid("{BCDE0395-E52F-467C-8E3D-C4579291692E}"), None, 23, guid("{A95664D2-9614-4F35-A746-DE8DB63617E6}"),
            ctypes.byref(devices))
        if problem:
            raise OSError("no audio service")
        self.objects.append(devices)
        capture, name_key = ctypes.c_int(1), (ctypes.c_byte * 20)()
        name_key[:16], name_key[16] = guid("{A45C254E-DF1C-4EFD-8020-67D146A850E0}"), 14  # friendly name
        if mic:
            active = self.new_object(devices, 3, capture, ctypes.c_uint(1))
            count = ctypes.c_uint()
            com_call(active, 3, ctypes.byref(count))
            for i in range(count.value):
                device = self.new_object(active, 4, ctypes.c_uint(i))
                store, value = self.new_object(device, 4, ctypes.c_uint(0)), (ctypes.c_void_p * 3)()
                com_call(store, 5, name_key, value)
                name = ctypes.wstring_at(value[1]) if value[1] else ""
                ctypes.windll.ole32.PropVariantClear(value)
                if name == mic:
                    return device
        return self.new_object(devices, 4, capture, ctypes.c_int(0))


class AudioThread(threading.Thread):
    """Owns one audio stream. Subclasses supply make_stream()."""

    def __init__(self):
        super().__init__(daemon=True)
        self.stream, self.opening = None, 0  # opening: since when, while waiting for the device
        self.quit = self.paused = False

    def open(self, patience):
        self.opening = time.monotonic()
        while True:
            try:
                with PA_LOCK:
                    self.stream = self.make_stream()
                    self.stream.start()
                self.opening = 0
                return
            except sd.PortAudioError:
                self.close()
                if time.monotonic() > self.opening + patience or self.quit:
                    raise
                time.sleep(0.3)
                refresh_devices()

    def close(self):
        with PA_LOCK:
            stream, self.stream = self.stream, None
            if stream:
                stream.abort()
                stream.close()

    def stuck(self):
        return self.opening and time.monotonic() - self.opening > 8


class Recorder(AudioThread):
    """Microphone to a new WAV file. The callback only queues bytes; the thread writes them, so little is lost in a
    crash. path is None until sound arrives; error and note are messages for the user."""

    def __init__(self, folder, mic=""):
        super().__init__()
        self.folder, self.mic, self.queue = folder, mic, queue.Queue()
        self.path = self.error = self.note = None
        self.frames = self.peak = 0
        self.recent = array.array("h")
        self.start()

    @property
    def seconds(self):  # counted from the audio written, so pauses are never included
        return self.frames / RATE

    def make_stream(self):
        device = microphones().get(self.mic)
        if self.mic and device is None:
            self.note = f"Using the default microphone; not found: {self.mic}"
        return sd.RawInputStream(samplerate=RATE, channels=1, dtype="int16", device=device,
                                 callback=lambda data, *_: self.queue.put(bytes(data)))

    def run(self):
        try:
            refresh_devices()
            self.open(patience=1.5)
            if not self.quit:
                self.folder.mkdir(parents=True, exist_ok=True)
                with self.new_file() as file, wave.open(file, "wb") as writer:
                    writer.setparams((1, 2, RATE, 0, "NONE", ""))
                    self.write(file, writer)
        except sd.PortAudioError:
            self.error = "the microphone stopped responding" if self.path else "no microphone. See Settings > Privacy"
        except Exception as e:  # disk full, drive unplugged
            self.error = getattr(e, "strerror", None) or str(e)
        finally:
            self.close()

    def new_file(self):
        when = datetime.datetime.now()
        while True:
            path = self.folder / (when.strftime("%Y-%m-%d_%H-%M-%S") + ".wav")
            try:
                file = open(path, "xb")
                self.path = path
                return file
            except FileExistsError:
                when += datetime.timedelta(seconds=1)

    def write(self, file, writer):
        synced = time.monotonic()
        while True:
            try:
                data = self.queue.get(timeout=1)
            except queue.Empty:  # audio arrives even in a pause, so the microphone is gone
                self.close()
                self.open(patience=10)
                self.note = self.note or "The microphone dropped out for a moment; still recording"
                continue
            if data is None:
                return
            if self.paused:
                continue
            writer.writeframes(data)  # also updates the header, so the file is always playable
            samples = array.array("h", data)
            self.frames += len(samples)
            self.peak = max(self.peak, max(samples), -min(samples))
            self.recent = (self.recent + samples)[-FFT_SIZE:]
            if time.monotonic() - synced > 5:
                synced = time.monotonic()
                os.fsync(file.fileno())

    def samples(self):
        return list(self.recent)

    def pause(self, paused):
        self.paused = paused

    def stop(self):
        self.quit = True
        self.queue.put(None)
        self.join(5)
        if self.is_alive():
            self.error = "Windows audio is not responding"
        return self.path


class Stretcher:
    """Faster or slower at the same pitch: skips or repeats short pieces and joins them where their waves match."""
    SIZE, JOIN, SEARCH, STEP = 2 * BLOCK, 384, 640, 8  # frames: a piece, the crossfade, how far to look, how finely

    def __init__(self, frame, speed):
        self.speed, self.place = speed, float(frame)  # place: where in the file the next piece should begin
        self.first, self.data, self.tail = frame, array.array("h"), None  # tail: what would follow the last piece

    def feed(self, chunk):
        """Add stereo samples; returns the pieces that are ready, as (frame in the file, samples)."""
        self.data += chunk
        ready = []
        while len(self.data) // 2 >= (at := int(self.place) - self.first) + self.SEARCH + self.SIZE + self.JOIN:
            if self.tail:
                at += self.best(at)
            ready += self.join(self.data[at * 2:(at + self.SIZE) * 2], self.speed)
            self.tail = self.data[(at + self.SIZE) * 2:(at + self.SIZE + self.JOIN) * 2]
            self.place += self.SIZE * self.speed
            used = min(int(self.place) - self.first, len(self.data) // 2)
            del self.data[:used * 2]
            self.first += used
        return ready

    def flush(self):
        """The rest, at normal speed."""
        rest = self.data[(int(self.place) - self.first) * 2:]
        ready = self.join(rest, 1) if rest else [(int(self.place), self.tail)] if self.tail else []
        self.data, self.tail = array.array("h"), None
        return ready

    def best(self, at):
        """How many frames further on the wave looks most like the tail."""
        step, area = self.STEP, self.data[at * 2:(at + self.SEARCH + self.JOIN) * 2]
        wanted = [a + b for a, b in zip(self.tail[::2 * step], self.tail[1::2 * step])]
        mono = [a + b for a, b in zip(area[::2], area[1::2])]

        def match(offset):
            part = mono[offset:offset + self.JOIN:step]
            return sum(map(operator.mul, wanted, part)) / math.sqrt(sum(map(operator.mul, part, part)) + 1)

        rough = max(range(0, self.SEARCH, step), key=match)
        return max(range(max(0, rough - step + 1), rough + step), key=match)

    def join(self, piece, speed):
        """Crossfade from the tail into a piece and split it into blocks."""
        if self.tail:
            for i in range(min(len(piece), len(self.tail))):
                share = i // 2 / self.JOIN
                piece[i] = int(self.tail[i] * (1 - share) + piece[i] * share)
        return [(int(self.place + i // 2 * speed), piece[i:i + BLOCK * 2]) for i in range(0, len(piece), BLOCK * 2)]


class Equalizer:
    """Raises or lowers ten bands of stereo sound. Boosts turn the whole sound down to match, so it rarely clips."""
    WIDTH = 1.4  # Q: higher makes a band narrower

    def __init__(self):
        self.bands = (0,) * len(EQ_BANDS)
        self.state = {}  # (channel, band): what the filter remembers between blocks

    @classmethod
    @functools.cache
    def filter(cls, hertz, db):
        """Coefficients of one peaking filter (from the Audio EQ Cookbook)."""
        angle, a = 2 * math.pi * hertz / RATE, 10 ** (db / 40)
        alpha, middle = math.sin(angle) / (2 * cls.WIDTH), -2 * math.cos(angle)
        whole = 1 + alpha / a
        return ((1 + alpha * a) / whole, middle / whole, (1 - alpha * a) / whole, middle / whole,
                (1 - alpha / a) / whole)

    @classmethod
    @functools.cache
    def headroom(cls, bands):
        """The level at which the loudest point of the whole curve is no louder than without the equalizer."""
        filters, most = [cls.filter(hertz, db) for hertz, db in zip(EQ_BANDS, bands) if db], 1.0
        for i in range(200):
            z = cmath.exp(-2j * math.pi * 20 * 1000 ** (i / 199) / RATE)  # 20 Hz to 20 kHz
            most = max(most, math.prod(abs((b0 + b1 * z + b2 * z * z) / (1 + a1 * z + a2 * z * z))
                                       for b0, b1, b2, a1, a2 in filters))
        return 1 / most

    def feed(self, chunk, bands):
        """The same samples, equalized. A change fades in over the block, so nothing clicks."""
        before, self.bands = self.bands, bands
        if bands == before:
            return self.run(chunk, bands, self.state) if any(bands) else chunk
        old = self.run(chunk, before, dict(self.state))
        new = self.run(chunk, bands, self.state)
        self.state = {k: v for k, v in self.state.items() if bands[k[1]]}
        size = max(1, len(chunk))
        return array.array("h", [int(a + (b - a) * i / size) for i, (a, b) in enumerate(zip(old, new))])

    def run(self, chunk, bands, state):
        out, level = array.array("h", chunk), self.headroom(bands)
        for channel in (0, 1):
            samples = chunk[channel::2]
            for i, db in enumerate(bands):
                if db:
                    b0, b1, b2, a1, a2 = self.filter(EQ_BANDS[i], db)
                    z1, z2 = state.get((channel, i), (0.0, 0.0))
                    done = []
                    add = done.append
                    for x in samples:
                        y = b0 * x + z1
                        z1 = b1 * x - a1 * y + z2
                        z2 = b2 * x - a2 * y
                        add(y)
                    samples, state[channel, i] = done, (z1, z2)
            out[channel::2] = array.array("h", [max(-32768, min(32767, int(v * level))) for v in samples])
        return out


class Session(AudioThread):
    """Plays one file from one position. A new one per track, so a slow seek never holds up the window.
    The thread decodes into a short buffer; the audio callback only copies from it.
    Reports ("end" | "file" | "device", self, message) on the events queue."""

    def __init__(self, path, events, volume, start=0.0, paused=False, loop=None, speed=1.0,
                 bands=(0,) * len(EQ_BANDS)):
        super().__init__()
        self.path, self.events, self.volume, self.paused = path, events, volume, paused
        self.loop, self.speed = loop, speed  # loop: (first, last) frame to repeat, or None
        self.bands, self.equalizer = bands, Equalizer()  # bands: dB for each, all 0 when the equalizer is off
        self.start_frame = self.frame = int(start * RATE)  # frame: last one handed to the speaker
        self.target, self.delay, self.played = None, 0, False
        self.lock, self.wake = threading.Lock(), threading.Event()
        self.buffer = queue.Queue(maxsize=4)
        self.recent = collections.deque(maxlen=20)  # (frame, samples) still on their way to the speaker
        self.start()

    def run(self):
        decoder, stretcher, event = None, None, ("end", self, "")
        try:
            decoder, frame = self.decode(self.frame), self.frame
            self.open(patience=1.5)
            while not self.quit:
                if self.paused:
                    self.wait_paused()
                if self.target is not None:
                    frame = self.target
                    decoder.close()
                    decoder = self.decode(frame)
                    self.jump(frame)
                    stretcher = None
                if stretcher and self.speed == 1:
                    self.send_all(stretcher.flush())
                    stretcher = None
                elif stretcher:
                    stretcher.speed = self.speed
                elif self.speed != 1:
                    stretcher = Stretcher(frame, self.speed)
                chunk, loop = next(decoder, None), self.loop
                if loop and (frame < loop[1] <= frame + len(chunk) // 2 if chunk else frame > loop[0]):
                    if chunk:
                        chunk = chunk[:(loop[1] - frame) * 2]
                        self.send_all(stretcher.feed(chunk) + stretcher.flush() if stretcher else [(frame, chunk)])
                    stretcher = None
                    decoder.close()
                    decoder, frame = self.decode(loop[0]), loop[0]
                    self.start_frame = frame
                    continue
                if chunk is None:
                    if stretcher:
                        self.send_all(stretcher.flush())
                    self.play_out()
                    if self.target is None and not self.paused:
                        break
                    continue
                self.send_all(stretcher.feed(chunk) if stretcher else [(frame, chunk)])
                frame += len(chunk) // 2
        except sd.PortAudioError as e:
            event = ("device", self, str(e))
        except Exception as e:
            event = ("file", self, str(e))
        finally:
            if decoder:
                decoder.close()
            self.close()
        if not self.quit:
            self.events.put(event)

    def decode(self, frame):
        return miniaudio.stream_file(str(self.path), sample_rate=RATE, frames_to_read=BLOCK, seek_frame=frame)

    def send_all(self, chunks):
        for frame, chunk in chunks:
            if self.target is None:  # a seek makes the rest useless
                chunk = self.equalizer.feed(chunk, self.bands)
                self.recent.append((frame, chunk))
                self.send(frame, chunk)

    def send(self, frame, chunk):
        gain = (self.volume / 100) ** 2
        if gain < 1:
            chunk = array.array("h", [int(s * gain) for s in chunk])
        while not self.quit:
            try:
                self.buffer.put((frame, chunk.tobytes()), timeout=1)
                self.played = True
                return
            except queue.Full:  # nothing was taken for a second: the speaker is gone
                self.close()
                self.open(patience=10)

    def fill(self, out, *_):
        try:
            frame, data = self.buffer.get_nowait()
            self.frame = frame
        except queue.Empty:
            data = b""
        out[:] = data.ljust(len(out), b"\0")

    def play_out(self):
        """Let the end of the file be heard."""
        give_up = time.monotonic() + 1
        while not self.buffer.empty() and time.monotonic() < give_up and not self.quit:
            time.sleep(0.02)
        time.sleep(self.delay / RATE)

    def wait_paused(self):
        self.close()
        while self.paused and not self.quit:
            self.wake.wait()
            self.wake.clear()
        if not self.quit:
            self.open(patience=1.5)

    def make_stream(self):
        stream = sd.RawOutputStream(samplerate=RATE, channels=2, dtype="int16", latency=0.12, blocksize=BLOCK,
                                    callback=self.fill)
        self.delay = int(stream.latency * RATE)
        return stream

    @property
    def seconds(self):
        with self.lock:
            if self.target is not None:
                return self.target / RATE
            return max(self.start_frame, self.frame - self.delay * self.speed) / RATE

    def seek(self, seconds):
        with self.lock:
            self.target = round(max(0, seconds) * RATE)

    def jump(self, frame):
        """Continue from here, unless another seek came in meanwhile."""
        with self.lock:
            while not self.buffer.empty():
                try:
                    self.buffer.get_nowait()
                except queue.Empty:
                    break
            self.frame = self.start_frame = frame
            if self.target == frame:
                self.target = None

    def pause(self, paused):
        self.paused = paused
        self.wake.set()

    def stop(self, wait=False):
        self.quit = True
        self.wake.set()
        if wait:  # needed when the file must be released, or the speaker silent
            self.join(5)

    def samples(self):
        """What is audible now, as mono."""
        audible = self.frame - self.delay * self.speed
        for frame, chunk in list(self.recent):
            if frame + BLOCK * self.speed > audible:
                return [(a + b) / 2 for a, b in zip(chunk[:FFT_SIZE * 2:2], chunk[1:FFT_SIZE * 2:2])]
        return []


class Hotkey(threading.Thread):
    """A key combination that works while other programs are in front. Counts how often it was pressed."""

    def __init__(self, keys):
        super().__init__(daemon=True)
        *held, key = keys.split("+")
        self.held = sum({"Ctrl": 2, "Alt": 1, "Shift": 4}[name] for name in held) | 0x4000  # not again while held down
        self.key = ord(key) if len(key) == 1 else 0x6F + int(key[1:])  # a letter, or F1 to F12
        self.pressed, self.works, self.ready = 0, False, threading.Event()
        self.start()
        self.ready.wait(2)

    def run(self):
        user, message = ctypes.windll.user32, wintypes.MSG()
        user.PeekMessageW(ctypes.byref(message), None, 0, 0, 0)  # gives this thread a message queue
        self.works = bool(user.RegisterHotKey(None, 1, self.held, self.key))
        self.ready.set()
        while self.works and user.GetMessageW(ctypes.byref(message), None, 0, 0) > 0:
            self.pressed += message.message == 0x312  # WM_HOTKEY
        user.UnregisterHotKey(None, 1)

    def stop(self):
        ctypes.windll.user32.PostThreadMessageW(self.native_id, 0x12, 0, 0)  # WM_QUIT
        self.join(2)


class Wave(threading.Thread):
    """Reads the shape of a file: a coarse outline of all of it, and the exact samples of a part zoomed into."""
    RATE, STEP = 11025, 64  # the outline keeps the lowest and highest of every 64 samples, about 6 ms

    def __init__(self, path):
        super().__init__(daemon=True)
        self.path, self.lows, self.highs = path, array.array("h"), array.array("h")
        self.detail = (0, 0, array.array("h"))  # from second, to second, samples at the full rate
        self.requests, self.asked, self.answered = queue.Queue(), 0, 0
        self.loudest = 700
        self.version, self.outlined, self.failed, self.quit = 0, False, False, False
        self.start()

    @property
    def busy(self):
        return not self.outlined or self.asked != self.answered

    @property
    def seconds(self):
        return len(self.highs) * self.STEP / self.RATE

    def ask(self, start, end):
        """Load the exact samples of this part."""
        self.asked += 1
        self.requests.put((self.asked, max(0, start), end))

    def stop(self):
        self.quit = True
        self.requests.put(None)
        self.join(5)

    def decode(self, rate, frame):
        return miniaudio.stream_file(str(self.path), nchannels=1, sample_rate=rate, frames_to_read=8192,
                                     seek_frame=frame)

    def run(self):
        outline = None
        try:
            outline, rest = self.decode(self.RATE, 0), array.array("h")
            while not self.quit:
                if self.outlined or not self.requests.empty():
                    request = self.requests.get()
                    while not self.requests.empty():  # zooming sends many; only the last counts
                        request = self.requests.get()
                    if request:
                        self.read_detail(*request)
                elif chunk := next(outline, None):
                    rest += chunk
                    whole = len(rest) - len(rest) % self.STEP
                    parts = [rest[i:i + self.STEP] for i in range(0, whole, self.STEP)]
                    self.lows.extend(map(min, parts))
                    self.highs.extend(map(max, parts))
                    self.loudest = max(self.loudest, max(rest), -min(rest))
                    rest = rest[whole:]
                else:
                    outline.close()
                    self.outlined = True
                self.version += 1
        except Exception:
            self.failed = self.outlined = True
            self.answered = self.asked
            self.version += 1
        finally:
            if outline:
                outline.close()

    def read_detail(self, number, start, end):
        first, samples = round(start * RATE), array.array("h")
        stream = self.decode(RATE, first)
        while len(samples) < end * RATE - first and not self.quit and (chunk := next(stream, None)):
            samples += chunk
        stream.close()
        self.detail = first / RATE, end, samples
        self.answered = number

    def has_detail(self, start, end):
        return self.detail[0] <= start and end <= self.detail[1]

    def columns(self, start, span, count):
        """(lowest, highest) sample for each of `count` screen columns."""
        if self.has_detail(start, start + span):
            offset, lows, rate = self.detail[0], self.detail[2], RATE
            highs = lows
        else:
            offset, lows, highs, rate = 0, self.lows, self.highs, self.RATE / self.STEP
        edges = [int((start - offset + span * i / count) * rate) for i in range(count + 1)]
        columns = []
        for a, b in zip(edges, edges[1:]):
            low, high = lows[a:max(b, a + 1)], highs[a:max(b, a + 1)]
            columns.append((min(low), max(high)) if low and high else (0, 0))
        return columns


# ---------------------------------------------------------------- spectrum

FFT_SIZE = 512
WINDOW = [0.5 - 0.5 * math.cos(2 * math.pi * i / FFT_SIZE) for i in range(FFT_SIZE)]
TWIDDLE = {n: [cmath.exp(-2j * math.pi * i / n) for i in range(n // 2)] for n in (2 ** p for p in range(1, 10))}


@functools.cache
def bar_edges(count):
    """Where each bar starts and ends in FFT bins: evenly spaced to the ear, each at least one bin wide."""
    edges = [1]
    for i in range(1, count + 1):
        edges.append(max(edges[-1] + 1, round(190 ** (i / count))))
    return edges


def fft(x):
    n = len(x)
    if n == 1:
        return x
    even, odd = fft(x[::2]), [w * v for w, v in zip(TWIDDLE[n], fft(x[1::2]))]
    return [a + b for a, b in zip(even, odd)] + [a - b for a, b in zip(even, odd)]


def spectrum(samples, count):
    """Bar heights 0..1 for the last FFT_SIZE samples."""
    if len(samples) < FFT_SIZE:
        return [0.0] * count
    bins = [abs(v) for v in fft([s * w for s, w in zip(samples, WINDOW)])[:FFT_SIZE // 2]]
    full, edges, heights = 32768 * FFT_SIZE / 4, bar_edges(count), []
    for i in range(count):
        loudness = 20 * math.log10(max(bins[edges[i]:edges[i + 1]]) / full + 1e-9)
        heights.append(min(1.0, max(0.0, (loudness + 62 + i * 19 / count) / 62)))  # music has less energy up high
    return heights


# ---------------------------------------------------------------- skins: colours and positions, in 96-dpi pixels

W, BAR_H, STRIP_H = 380, 20, 62  # window width, its title bar, the skin selector
LCD, GREEN, AMBER, RED, BLUE = "#060a07", "#35e867", "#ffb83d", "#ff3b3b", "#7fd0ff"
GLYPHS = {  # in a 12 x 10 box
    "prev": "M0 0H2V10H0ZM11 0V10L3 5Z", "play": "M2 0L11 5L2 10Z", "pause": "M1 0H4V10H1ZM7 0H10V10H7Z",
    "stop": "M1.5 .5H10.5V9.5H1.5Z", "next": "M0 0L8 5L0 10ZM9 0H11V10H9Z",
}
SEGMENTS = {"a": (2, 0, 9, 0), "b": (11, 2, 11, 9), "c": (11, 13, 11, 20), "d": (2, 22, 9, 22), "e": (0, 13, 0, 20),
            "f": (0, 2, 0, 9), "g": (2, 11, 9, 11)}  # LED digit strokes
DIGITS = dict(zip("0123456789 ", "abcdef bc abged abgcd fgbc afgcd afgedc abc abcdefg abcdfg".split() + [""]))
PANEL_OF = {  # which panel a button is on; the ones not here are on the main panel
    **dict.fromkeys(("zoom out", "zoom in", "zoom clip", "zoom all", "clear", "boost", "cut out", "save clip"), "cut"),
    **dict.fromkeys(("eq on", "eq flat", "eq preset"), "eq"),
    **dict.fromkeys(("browse", "refresh", "sort"), "playlist")}

# The equalizer panel is the same in every skin; only colours and materials differ.
EQ_H, EQ_X, EQ_STEP, EQ_TOP, EQ_TALL = 126, 28, 36, 43, 60  # height, first slider, next slider, highest place, travel

# Buttons: x, y (in the CUT and EQ panels: from the top; below 0: from the bottom of the playlist), width, height, label.
# Sliders: x and y where the knob's middle starts, how far it goes, half the knob's width.
TITLE_BUTTONS = {
    "equalizer": (262, 4, 24, 13, "EQ"),
    "skins": (289, 4, 30, 13, "SKIN"), "minimize": (322, 4, 14.5, 13, "–"), "shade": (339.5, 4, 14.5, 13, "▴"),
    "close": (357, 4, 14.5, 13, "×")}
PANEL_BUTTONS = {
    "eq on": (206, 5, 34, 18, "ON"), "eq flat": (244, 5, 40, 18, "FLAT"), "eq preset": (288, 5, 82, 18, ""),
    "zoom out": (10, 126, 22, 18, "–"), "zoom in": (34, 126, 22, 18, "+"), "zoom clip": (58, 126, 52, 18, "FIT CLIP"),
    "zoom all": (112, 126, 30, 18, "ALL"), "clear": (144, 126, 44, 18, "CLEAR"), "boost": (190, 126, 46, 18, "BOOST"),
    "cut out": (238, 126, 56, 18, "CUT OUT"), "save clip": (296, 126, 74, 18, "SAVE CLIP"),
    "browse": (10, -28, 54, 18, "BROWSE"), "refresh": (67, -28, 58, 18, "REFRESH"), "sort": (128, -28, 58, 18, "")}


def orbs(y, record, *sizes):
    """Round buttons in a row, from (middle, radius) pairs."""
    names = zip(("prev", "play", "pause", "stop", "next", "record"), (*sizes, record))
    return {name: (x - r, y - r, 2 * r, 2 * r, "") for name, (x, r) in names}


GLASS = {  # what the glass skins have in common
    "flat": False, "amber": AMBER, "orbs": False, "plain": False, "font": "Bahnschrift SemiBold",
    "title font": "Bahnschrift SemiBold", "brand": AMBER, "strip": GREEN, "unlit": "#aab1c2", "unlit clip": "#a06a6c",
    "row font": ("Bahnschrift SemiBold", 9.5), "row": 15.5, "label": 8.5, "text": "#c0c6d4", "head": (12, 11),
    "name": (11, 11, "w"), "lines": None, "cards": (), "cut height": 150, "wave": (10, 18, 360, 104, 5),
    "rows": (10, 18, 360, -52, 4), "find": (221, -27, 148, 16), "find label": (196, -19), "entry": "#08140c",
    "marks": (8.6, 6.2), "volume text": None, "span": 440, "aura": (), "brushed": False, "lcd glow": 0.12, "gap": 0.28,
    "radius": 4, "screen radius": 5, "gloss": 0.42, "curve": 1.5, "screen gloss": 0.2, "lcd": ("#030705", "#0a1a10"),
    "button": ("#7a8297", "#4d5466", "#2d313d", "#454c5f"), "red": ("#ff8f86", "#d2232a", "#8d0b12", "#d8322f")}
CLASSIC = GLASS | {
    "height": 164, "lines": 78, "screens": ((10, 28, 140, 84), (158, 28, 212, 18), (186, 65, 150, 10)),
    "labels": ((159, 70, "MIC"), (159, 86, "GAIN"), (159, 102, "VOL")), "glyph": (15, 41, 1), "digits": (47, 35, 1, 2),
    "bars": (18, 66, 124, 41, 19), "visual": (10, 62, 140, 50), "title": (164, 37, 11, 200, "#8dffae"),
    "info": (159, 55, 178, "#c0c6d4"), "message": ((164, 37, 200), (159, 55, 178)), "speed": (341, 48.5, 29, 12),
    "meter": (188, 67, 146, 6),
    "clip": (341, 64, 29, 12), "mute": (341, 80, 29, 12), "gain": (193, 86, 136, 7), "volume": (193, 102, 170, 7),
    "seek": (17, 122, 346, 7), "buttons": TITLE_BUTTONS | PANEL_BUTTONS | {
        "prev": (10, 134, 31.5, 22, ""), "play": (43.5, 134, 31.5, 22, ""), "pause": (77, 134, 31.5, 22, ""),
        "stop": (110.5, 134, 31.5, 22, ""), "next": (144, 134, 31.5, 22, ""), "record": (181, 134, 43, 22, "REC"),
        "shuffle": (230, 134, 35, 22, "SHUF"), "repeat": (267.5, 134, 37, 22, "REP"), "cut": (307, 134, 31, 22, "CUT"),
        "playlist": (340.5, 134, 29.5, 22, "PL")}}
WIDE = GLASS | {
    "height": 182, "name": (190, 11, "center"), "orbs": True, "plain": True,
    "screens": ((10, 24, 360, 84), (234, 135.5, 50, 7)),
    "labels": ((210, 139, "MIC"), (210, 151, "GAIN"), (210, 164, "VOL")), "glyph": (22, 81.5, 0.85),
    "digits": (22, 36, 1.45, 2), "bars": (150, 54, 208, 46, 34), "visual": (146, 52, 216, 54),
    "title": (150, 38, 15, 184, "#b6ffca"), "info": (36, 86, 112, GREEN), "speed": (338, 31, 25, 13),
    "message": ((150, 34, 184), (150, 48, 212)),
    "meter": (235, 136.8, 48, 4.4), "clip": (285, 133, 23, 11.5), "mute": (285, 145, 23, 11.5),
    "volume text": (308, 164), "gain": (239.5, 151, 39, 5.5), "volume": (239.5, 164, 39, 5.5),
    "seek": (19.5, 118, 341, 5.5), "buttons": TITLE_BUTTONS | PANEL_BUTTONS | orbs(
        150, (184, 17), (24, 12.5), (58, 17), (92, 12.5), (120, 12.5), (148, 12.5)) | {
        "shuffle": (312, 132, 28, 17, "SHUF"), "repeat": (342, 132, 28, 17, "REP"), "cut": (312, 152, 28, 17, "CUT"),
        "playlist": (342, 152, 28, 17, "PL")}}
CARDS = GLASS | {
    "height": 186, "orbs": True, "plain": True, "cards": ((8, 24, 364, 78), (8, 122, 176, 40), (190, 122, 182, 40)),
    "screens": ((225, 127.5, 110, 7),), "labels": ((198, 131, "MIC"), (198, 142, "GAIN"), (198, 153, "VOL")),
    "glyph": (130, 45.5, 1.1), "digits": (20, 36, 1.3, 2), "bars": (176, 40, 186, 52, 30),
    "visual": (170, 32, 198, 66), "title": (20, 80, 11.5, 146, "#ffffff"), "info": (20, 92.5, 146, "#c0c6d4"),
    "message": ((20, 79, 146), (20, 92, 146)), "speed": (339, 26, 25, 12),
    "meter": (226, 128.8, 108, 4.4), "clip": (338, 125.5, 26, 11),
    "mute": (338, 136.5, 26, 11), "volume text": (364, 153), "gain": (230.5, 142, 99, 5.5),
    "volume": (230.5, 153, 99, 5.5), "seek": (21.5, 112, 337, 5.5), "buttons": TITLE_BUTTONS | PANEL_BUTTONS | orbs(
        142, (166, 11.5), (26, 11.5), (56, 15.5), (86, 11.5), (112, 11.5), (138, 11.5)) | {
        "shuffle": (8, 167.5, 88, 15, "SHUFFLE"), "repeat": (100, 167.5, 88, 15, "REPEAT"),
        "cut": (192, 167.5, 88, 15, "CUT"), "playlist": (284, 167.5, 88, 15, "PLAYLIST")}}
SKINS = {
    "Glass Classic": CLASSIC | {
        "body": ((0, "#5a6072"), (0.05, "#3c404e"), (0.36, "#262932"), (1, "#1b1d25")), "sheen": (60, 0.16)},
    "Black Glass": WIDE | {
        "body": ((0, "#2c2f39"), (0.04, "#14151b"), (0.4, "#08090c"), (1, "#101218")), "sheen": (150, 0.17),
        "radius": 6, "screen radius": 9, "gloss": 0.5, "curve": 2.5, "screen gloss": 0.24, "lcd glow": 0.16,
        "button": ("#5b6172", "#2b2e39", "#0f1015", "#2b2f3b")},
    "Frosted Glass": CARDS | {
        "body": ((0, "#2b3044"), (0.5, "#171a26"), (1, "#10131c")), "sheen": None,
        "aura": ((60, 40, 230, "#1f9d4d", 0.42), (350, 170, 230, "#c27a18", 0.36), (60, 400, 260, "#2c4fa0", 0.42),
                 (330, 440, 200, "#1f9d4d", 0.28)),
        "radius": 8, "screen radius": 8, "gloss": 0.4, "curve": 2, "screen gloss": 0.13, "lcd": ("#05090a", "#0b1713"),
        "gap": 0.35, "button": ("#8b95ad", "#535c72", "#363d4e", "#58627a")},
    "Liquid Metal": CLASSIC | {
        "body": ((0, "#aab1c2"), (0.04, "#7d8598"), (0.36, "#535a6b"), (1, "#3a3f4d")), "sheen": (40, 0.25),
        "brushed": True, "brand": "#2b303d", "strip": "#0c2a15", "unlit": "#2f3646", "unlit clip": "#7a1a20",
        "text": "#eef1f7", "info": (159, 55, 178, "#eef1f7"), "radius": 9, "screen radius": 7,
        "gloss": 0.6, "curve": 2, "screen gloss": 0.26, "button": ("#c4cbdb", "#7d869b", "#4b5367", "#7a8398")},
    "Winamp Classic": CLASSIC | {  # flat metal with hard edges, no glass
        "flat": True, "amber": "#e0a93f", "brand": "#e0a93f", "unlit": "#ffffff", "font": "Tahoma",
        "body": ((0, "#3c3f48"), (1, "#2c2f38")), "span": 164, "sheen": None,
        "title font": "Consolas", "row font": ("Consolas", 12), "row": 14, "label": 9, "text": "#b9bdca",
        "head": (10, 10), "name": (8, 10, "w"), "lines": 76, "cut height": 152, "wave": (10, 20, 360, 102, 0),
        "rows": (10, 20, 360, -56, 0), "find": (228, -30, 144, 19), "find label": (200, -20), "entry": LCD,
        "marks": (9.5, 5.5), "gap": 0.23, "glyph": (20, 41, 1), "digits": (53, 35, 1, 3),
        "title": (163, 37, 12.5, 202, GREEN), "info": (159, 55, 178, GREEN), "speed": (340, 49.5, 30, 11),
        "clip": (340, 65, 30, 10),
        "mute": (340, 80, 30, 12), "gain": (193, 86.5, 136, 7), "volume": (193, 102.5, 170, 7),
        "seek": (24, 122.5, 332, 14), "buttons": CLASSIC["buttons"] | {
            "equalizer": (264, 3, 24, 14, "EQ"), "skins": (291, 3, 32, 14, "SKIN"),
            "minimize": (326, 3, 15, 14, "–"), "shade": (343, 3, 15, 14, "▴"),
            "close": (360, 3, 15, 14, "×"),
            "prev": (10, 134, 32, 22, ""), "play": (43, 134, 32, 22, ""), "pause": (76, 134, 32, 22, ""),
            "stop": (109, 134, 32, 22, ""), "next": (142, 134, 32, 22, ""), "record": (180, 134, 44, 22, "REC"),
            "shuffle": (230, 134, 36, 22, "SHUF"), "repeat": (267, 134, 38, 22, "REP"),
            "cut": (308, 134, 30, 22, "CUT"), "playlist": (340, 134, 30, 22, "PL"),
            "zoom out": (8, 127, 23, 19, "–"), "zoom in": (33, 127, 23, 19, "+"),
            "zoom clip": (58, 127, 52, 19, "FIT CLIP"), "zoom all": (112, 127, 30, 19, "ALL"),
            "clear": (144, 127, 44, 19, "CLEAR"), "boost": (190, 127, 48, 19, "BOOST"),
            "cut out": (240, 127, 56, 19, "CUT OUT"), "save clip": (298, 127, 74, 19, "SAVE CLIP"),
            "browse": (8, -30, 54, 19, "BROWSE"), "refresh": (64, -30, 58, 19, "REFRESH"),
            "sort": (124, -30, 62, 19, "")}},
}
CHOICES["skin"] = tuple(SKINS)


class Svg:
    """Draws one picture out of shapes; Tk 9 turns it into pixels at exactly the size the screen needs.
    The parts (button, knob, digit...) all begin with x, y, width, height."""

    def __init__(self, skin, scale, x=0, y=0):
        self.skin, self.scale, self.x, self.y = skin, scale, x, y  # x, y: the picture's top left corner
        self.flat, self.defs, self.shapes = skin["flat"], [], []

    def image(self, w, h):
        k = self.scale
        return tk.PhotoImage(format="svg", data=(
            f'<svg xmlns="http://www.w3.org/2000/svg" width="{round(w * k)}" height="{round(h * k)}"><defs>'
            f'{"".join(self.defs)}</defs><g transform="scale({k}) translate({-self.x} {-self.y})">'
            f'{"".join(self.shapes)}</g></svg>'))

    # ---- shapes

    def fade(self, *stops, across=False, span=None, spot=None):
        """A gradient of (place 0..1, colour, opacity): down or across the shape, between two heights, or in a spot."""
        name = f"g{len(self.defs)}"
        inside = "".join(f'<stop offset="{at}" stop-color="{color}" stop-opacity="{alpha[0] if alpha else 1}"/>'
                         for at, color, *alpha in stops)
        if spot:
            kind, where = "radialGradient", 'cx="{}" cy="{}" r="{}"'.format(*spot)
        elif span:
            kind, where = "linearGradient", 'x1="0" y1="{}" x2="0" y2="{}"'.format(*span)
        else:  # percent signs matter: without them Tk's SVG reader shows one flat colour
            kind = "linearGradient"
            where = 'x1="0%" y1="0%" ' + ('x2="100%" y2="0%"' if across else 'x2="0%" y2="100%"')
        units = ' gradientUnits="userSpaceOnUse"' if spot or span else ""
        self.defs.append(f'<{kind} id="{name}" {where}{units}>{inside}</{kind}>')
        return f"url(#{name})"

    def shape(self, what, fill="none", alpha=1.0, line=None, width=1.0, line_alpha=1.0):
        stroke = (f' stroke="{line}" stroke-width="{width}" stroke-opacity="{line_alpha}" stroke-linecap="round" '
                  f'stroke-linejoin="round"') if line else ""
        self.shapes.append(f'<{what} fill="{fill}" fill-opacity="{alpha}"{stroke}/>')

    def rect(self, x, y, w, h, fill, r=0.0, alpha=1.0, line=None, width=1.0):
        if self.flat:  # hard edges on whole screen pixels
            left, top, right, bottom = (round((v - o) * self.scale) / self.scale + o for v, o in (
                (x, self.x), (y, self.y), (x + w, self.x), (y + h, self.y)))
            x, y, w, h = left, top, right - left, bottom - top
        self.shape(f'rect x="{x}" y="{y}" width="{max(0, w)}" height="{max(0, h)}" rx="{r}"', fill, alpha, line, width)

    def path(self, d, *args, **more):
        self.shape(f'path d="{d}"', *args, **more)

    def circle(self, x, y, r, fill, alpha=1.0):
        self.shape(f'circle cx="{x}" cy="{y}" r="{r}"', fill, alpha)

    def glow(self, x, y, r, color, alpha):
        if not self.flat:
            self.circle(x, y, r, self.fade((0, color, alpha), (1, color, 0), spot=(x, y, r)))

    def box(self, x, y, w, h, fill, sunken=False):
        """The flat skin's bevelled box."""
        light, shadow = ("#14151a", "#6b7080") if sunken else ("#6b7080", "#14151a")
        self.rect(x, y, w, h, light)
        self.rect(x + 1, y + 1, w - 1, h - 1, shadow)
        self.rect(x + 1, y + 1, w - 2, h - 2, fill)

    def shine(self, x, y, w, h, r, alpha, curve, part=0.5):
        """The reflection on the upper part of something made of glass."""
        low, right = y + h * part, x + w - 1
        self.path(f"M{x + 1} {low}V{y + r}Q{x + 1} {y + 1} {x + r} {y + 1}H{x + w - r}Q{right} {y + 1} {right} {y + r}"
                  f"V{low}Q{x + w / 2} {low + curve * 2} {x + 1} {low}Z",
                  self.fade((0, "#ffffff", alpha), (1, "#ffffff", alpha * 0.12)))

    # ---- parts

    def glyph(self, x, y, w, h, name, color=GREEN):
        k = w / 12
        if name == "record":
            self.glow(x + w / 2, y + h / 2, w, RED, 0.5)
            return self.circle(x + w / 2, y + h / 2, 6 * k, RED)
        self.glow(x + w / 2, y + h / 2, w, color, 0.3)
        self.symbol(name, x, y, k, color)

    def symbol(self, name, x, y, k, color, alpha=1.0):
        self.shapes.append(f'<g transform="translate({x} {y}) scale({k})">')
        self.path(GLYPHS[name], color, alpha)
        self.shapes.append("</g>")

    def button(self, x, y, w, h, red=False, glyph="", lit=None, down=False):
        """lit: None if it has no light."""
        s, middle = self.skin, y + h / 2
        if self.flat:
            self.box(x, y, w, h, "#a81e22" if red else "#434754", down)
            if lit is not None and h > 16:
                self.rect(x + 5, middle - 7, w - 10, 2, GREEN if lit else "#20281f")
            if glyph:
                self.symbol(glyph, x + w / 2 - 6 + down, middle - 5 + down, 1, "#e6e8ef")
            return
        r, tone = min(s["radius"], h / 2), s["red" if red else "button"]
        self.rect(x - 0.5, y + 1.2, w + 1, h + 0.8, "#000000", r + 0.5, 0.55)
        self.rect(x, y, w, h, self.fade(*zip((0, 0.48, 0.52, 1), tone)), r)
        light, alpha = ("#ff8a6a", 1.0 if lit else 0.75) if red else (GREEN, 0.6) if lit else ("#9fb4e8", 0.22)
        top = 0.5 if lit else 0.58
        self.rect(x + 2, y + h * top, w - 4, h * (0.97 - top), self.fade((0, light, 0), (1, light, alpha)), r * 0.8)
        self.shine(x, y, w, h, r, s["gloss"], s["curve"])
        edge = self.fade((0, "#ffffff", 0.65), (0.5, "#ffffff", 0.12), (1, "#000000", 0.5))
        self.rect(x + 0.4, y + 0.4, w - 0.8, h - 0.8, "none", r, 1, edge, 0.8)
        if glyph:
            self.symbol(glyph, x + w / 2 - 6, middle - 4.2, 1, "#000000", 0.6)
            self.symbol(glyph, x + w / 2 - 6, middle - 5, 1, "#b9ffd0" if lit else "#e8ecf6")
        if down:
            self.rect(x, y, w, h, "#000000", r, 0.35)

    def orb(self, x, y, w, h, red=False, glyph="", lit=None, down=False):
        """A round button."""
        r, tone = w / 2, self.skin["red" if red else "button"]
        x, y, k = x + r, y + r, r * 0.068
        if red or lit:
            self.glow(x, y, r * 1.6, RED if red else GREEN, 0.7 if red and lit else 0.4)
        self.circle(x, y + 0.8, r + 1.6, "#000000", 0.6)
        self.circle(x, y, r + 1, self.fade((0, "#8b93a8"), (0.5, "#2a2d37"), (1, "#5b6274")))
        self.circle(x, y, r, self.fade(*zip((0, 0.5, 0.53, 1), tone)))
        light = "#ff9a7a" if red else GREEN if lit else "#9fb4e8"
        self.circle(x, y, r - 0.5, self.fade((0, light, 0.65 if red or lit else 0.3), (1, "#000000", 0),
                                             spot=(x, y + r * 0.95, r * 1.1)))
        self.path(f"M{x - r * 0.86} {y - r * 0.08}A{r * 0.88} {r * 0.88} 0 0 1 {x + r * 0.86} {y - r * 0.08}"
                  f"Q{x} {y + r * 0.28} {x - r * 0.86} {y - r * 0.08}Z",
                  self.fade((0, "#ffffff", 0.75), (1, "#ffffff", 0.08)))
        if glyph:
            self.symbol(glyph, x - 6 * k, y - 5 * k + 0.7, k, "#000000", 0.55)
            self.symbol(glyph, x - 6 * k, y - 5 * k, k, "#ffffff")
        elif red:
            self.circle(x, y, r * 0.34, "#ffffff")
        if down:
            self.circle(x, y, r, "#000000", 0.35)

    def light(self, x, y, w, h, on, off):
        """The boxes behind CLIP and MUTE."""
        if self.flat:
            self.box(x, y, w, h, RED if on else off, True)
        else:
            self.button(x, y, w, h, on)

    def screen(self, x, y, w, h):
        s = self.skin
        if self.flat:
            return self.box(x, y, w, h, LCD, True)
        r, shine = min(s["screen radius"], h / 2), s["screen gloss"]
        edge = self.fade((0, "#000000", 0.75), (0.6, "#0a0b10", 0.6), (1, "#ffffff", 0.32))
        self.rect(x - 1.5, y - 1.5, w + 3, h + 3, edge, r + 1.5)
        self.rect(x, y, w, h, self.fade((0, s["lcd"][0]), (1, s["lcd"][1])), r)
        self.rect(x, y, w, h, self.fade((0, GREEN, 0), (1, GREEN, s["lcd glow"])), r)
        self.rect(x, y, w, min(7, h / 2), self.fade((0, "#000000", 0.7), (1, "#000000", 0)), min(r, h / 4))
        if h < 12:
            return
        m, right = h * 0.42, x + w - 1
        self.path(f"M{x + 1} {y + m * 1.25}V{y + r}Q{x + 1} {y + 1} {x + r} {y + 1}H{x + w - r}"
                  f"Q{right} {y + 1} {right} {y + r}V{y + m * 0.55}Q{x + w / 2} {y + m * 0.8} {x + 1} {y + m * 1.25}Z",
                  self.fade((0, "#ffffff", shine), (1, "#ffffff", shine * 0.15)))
        edge = self.fade((0, "#ffffff", 0.05), (1, "#ffffff", 0.2))
        self.rect(x + 0.5, y + 0.5, w - 1, h - 1, "none", r, 1, edge, 0.7)

    def card(self, x, y, w, h):
        """A sheet of frosted glass."""
        self.rect(x, y + 1.5, w, h, "#000000", 10, 0.35)
        self.rect(x, y, w, h, self.fade((0, "#ffffff", 0.17), (0.5, "#ffffff", 0.07), (1, "#ffffff", 0.04)), 10)
        edge = self.fade((0, "#ffffff", 0.6), (0.4, "#ffffff", 0.12), (1, "#ffffff", 0.16))
        self.rect(x + 0.4, y + 0.4, w - 0.8, h - 0.8, "none", 10, 1, edge, 0.8)

    def track(self, name):
        """The groove of a slider."""
        x, y, w, half = self.skin[name]
        x, w = x - half, w + 2 * half
        if self.flat:
            h, color = {"gain": (5, "#3a321d"), "volume": (5, "#1d3a25"), "seek": (9, "#17181e")}[name]
            return self.box(x, y - h / 2, w, h, color, True)
        self.rect(x, y - 2.2, w, 4.4, self.fade((0, "#000000", 0.9), (1, "#2a2d38", 0.9)), 2.2)
        edge = self.fade((0, "#000000", 0.5), (1, "#ffffff", 0.3))
        self.rect(x, y - 2.2, w, 4.4, "none", 2.2, 1, edge, 0.6)

    def fill(self, x, y, w, h, color):
        """The lit part of a slider, full length."""
        self.rect(x + 0.6, y, w - 1.2, h, self.fade((0, color), (1, color, 0.45)), h / 2)

    def groove(self, x, y, w, h):
        """The groove of an upright slider, with a line at the middle."""
        middle = y + h / 2
        self.rect(x - 7, middle - 0.5, w + 14, 1, self.skin["text"], 0, 0.45)
        if self.flat:
            return self.box(x, y, w, h, "#17181e", True)
        self.rect(x, y, w, h, self.fade((0, "#000000", 0.9), (1, "#2a2d38", 0.9), across=True), w / 2)
        edge = self.fade((0, "#000000", 0.5), (1, "#ffffff", 0.3), across=True)
        self.rect(x, y, w, h, "none", w / 2, 1, edge, 0.6)

    def rise(self, x, y, w, h, color):
        """The lit part of an upright slider, from the middle to the knob."""
        self.rect(x, y, w, h, color, 0 if self.flat else w / 2, 0.85)

    def knob(self, x, y, w, h, color, upright=False):
        if self.flat:
            return self.box(x, y, w, h, "#b08a3c" if w > 20 else "#7c8294")
        cx, cy = x + w / 2, y + h / 2
        self.glow(cx, cy, 9, color, 0.35)
        if self.skin["orbs"]:
            self.circle(cx, cy + 0.8, 6.1, "#000000", 0.55)
            self.circle(cx, cy, 5.5, self.fade((0, "#eef2fb"), (0.5, "#9aa3b8"), (0.53, "#6b748a"), (1, "#b4bdd2")))
            return self.shape(f'ellipse cx="{cx}" cy="{cy - 2.2}" rx="3.7" ry="2.3"', "#ffffff", 0.75)
        self.rect(x, y + 1, w, h, "#000000", 3.4, 0.5)
        self.rect(x, y, w, h, self.fade((0, "#dfe5f2"), (0.48, "#949db3"), (0.52, "#69728a"), (1, "#a4adc4")), 3.2)
        edge = self.fade((0, "#ffffff", 0.9), (1, "#000000", 0.4))
        self.rect(x + 0.4, y + 0.4, w - 0.8, h - 0.8, "none", 3, 1, edge, 0.7)
        notch = (cx - 3, cy - 0.5, 6, 1) if upright else (cx - 0.5, cy - 3, 1, 6)
        self.rect(*notch, "#1c202b", 0.4, 0.6)

    def digit(self, x, y, w, h, char):
        k = w / 11
        for name, (x0, y0, x1, y1) in SEGMENTS.items():
            on = name in DIGITS[char]
            if self.flat:
                self.rect(x + x0 - 1.2, y + y0 - 1.2, x1 - x0 + 2.4, y1 - y0 + 2.4, GREEN if on else "#0d2414")
                continue
            stroke = f"M{x + x0 * k} {y + y0 * k}L{x + x1 * k} {y + y1 * k}"
            layers = ((8, 0.07), (5.5, 0.12), (3.8, 0.22), (2.4, 1)) if on else ((2.4, 0.07),)
            for width, alpha in layers:
                self.path(stroke, line=GREEN, width=width * k, line_alpha=alpha)
            if on:
                self.path(stroke, line="#d9ffe4", width=0.8 * k, line_alpha=0.7)

    def colon(self, x, y, w, h):
        k = w / 3
        for top in (y + 6 * k, y + 15 * k):
            self.glow(x + w / 2, top + w / 2, 6 * k, GREEN, 0.5)
            self.rect(x, top, w, w, GREEN, 0 if self.flat else 0.9 * k)

    def bar(self, x, y, w, h, tall):
        """One spectrum bar, h of tall high."""
        bottom = y + h
        if self.flat:
            for low, high, color in ((0, 0.5, GREEN), (0.5, 0.8, self.skin["amber"]), (0.8, 1, RED)):
                if h > low * tall:
                    self.rect(x, bottom - min(h, high * tall), w, min(h, high * tall) - low * tall, color)
            return
        colors = self.fade((0, "#ff5040"), (0.28, self.skin["amber"]), (0.6, GREEN), (1, "#12a546"),
                           span=(bottom - tall, bottom))
        self.rect(x, y, w, h, colors, min(1, w / 2))
        self.rect(x + w * 0.12, y + 0.5, w * 0.32, h - 1, "#ffffff", 0.5, 0.28)

    def level(self, x, y, w, h):
        """The microphone meter, full length."""
        self.rect(x, y, w, h, self.fade((0, GREEN), (0.6, GREEN), (0.85, self.skin["amber"]), (1, RED), across=True), 2)
        self.rect(x, y, w, h * 0.43, "#ffffff", 1.5, 0.35)

    def chosen(self, x, y, w, h):
        """Behind the selected playlist row."""
        if self.flat:
            return self.rect(x, y, w, h, "#1c4a2c")
        self.rect(x, y, w, h, self.fade((0, GREEN, 0.42), (0.5, GREEN, 0.22), (0.52, GREEN, 0.12), (1, GREEN, 0.26)),
                  self.skin["radius"] * 0.4)

    def marked(self, x, y, w, h):
        """Laid over the marked part of the waveform."""
        if self.flat:
            return self.rect(x, y, w, h, "#12351d")
        self.rect(x, y, w, h, self.fade((0, GREEN, 0.26), (0.5, GREEN, 0.08), (1, GREEN, 0.26)))

    def marker(self, x, y, w, h, side):
        """A draggable bar in the middle, with a tab on one side."""
        x += w / 2
        self.glow(x, y + h / 2, 14, self.skin["amber"], 0.22)
        bar, tab = self.skin["amber"], self.skin["amber"]
        if not self.flat:
            bar = self.fade((0, "#ffe3a3"), (1, "#e08a14"))
            tab = self.fade((0, "#ffe9b8"), (0.5, "#f2a52a"), (1, "#b86a08"))
        self.rect(x - 0.75, y, 1.5, h, bar)
        self.path(f"M{x} {y}H{x + side * 9.5}V{y + 8.5}L{x} {y + 15.5}Z", tab)

    def panel(self, x, y, w, h, kind):
        """The background of one panel with everything on it that never changes. y counts from the window's top."""
        s, main = self.skin, kind == "main"
        if self.flat and y:
            self.box(x, y, w, h, "#2f323c")
        else:
            self.rect(x - 2, y - 2, w + 4, h + 4, self.fade(*s["body"], span=(0, s["span"])))
        if s["brushed"]:
            noise = random.Random(y)
            for i in range(int(h * 1.3)):
                self.rect(x, y + i / 1.3, w, 0.5, noise.choice(("#ffffff", "#000000")), 0, noise.random() * 0.055)
        for spot_x, spot_y, r, color, alpha in s["aura"]:
            self.glow(spot_x, spot_y, r, color, alpha)
        if s["sheen"] and not y:
            low, alpha = s["sheen"]
            self.path(f"M0 0H{W}V{low * 0.55}Q{W / 2} {low * 0.75} 0 {low}Z",
                      self.fade((0, "#ffffff", alpha), (1, "#ffffff", 0.015)))
        if y and s["cards"]:
            self.card(4, y + 1, W - 8, h - 4)
        elif y and not self.flat:
            self.rect(0, y - 0.1, W, 0.7, "#000000", 0, 0.7)
            self.rect(0, y + 0.6, W, 0.7, "#ffffff", 0, 0.18)
        elif not y and self.flat:
            self.box(0, 0, W, BAR_H, "#23252e")
        elif not y:
            self.rect(0, 0, W, 0.8, "#ffffff", 0, 0.5)
        if main:
            self.face()
        elif kind == "eq":
            for i in range(len(EQ_BANDS)):
                self.groove(EQ_X + i * EQ_STEP - 2.5, y + EQ_TOP - 4, 5, EQ_TALL + 8)
        elif kind == "cut":
            left, top, wide, high, _ = s["wave"]
            rim = 2 * self.flat
            self.screen(left - rim, y + top - rim, wide + 2 * rim, high + 2 * rim)
        elif kind == "playlist":
            left, top, wide, less, _ = s["rows"]
            rim = 2 * self.flat
            self.screen(left - rim, y + top - rim, wide + 2 * rim, h + less + 2 * rim)
            left, top, wide, high = s["find"]
            self.screen(left, y + h + top, wide, high)
            for i in range(5):  # grip
                self.rect(W / 2 - 14 + i * 6, y + h - 7, 3, 3, "#6b7080", 0 if self.flat else 1.5)

    def face(self):
        """What is fixed on the main panel."""
        s = self.skin
        if s["lines"]:
            left, right = s["lines"], min(s["buttons"][name][0] for name in TITLE_BUTTONS) - 7
            for y in (6, 9, 12) if self.flat else (7.6, 10.6, 13.6):
                self.rect(left, y, right - left, 1 if self.flat else 0.8,
                          "#7a6331" if self.flat else s["brand"], 0, 1 if self.flat else 0.4)
        for i, card in enumerate(s["cards"]):
            self.card(*card)
            if not i:
                self.shine(*card, 10, 0.2, 2, 0.4)
        for screen in s["screens"]:
            self.screen(*screen)
        for name in ("gain", "volume", "seek"):
            self.track(name)

    def chip(self, x, y, w, h):
        """A small sample of a skin for the selector."""
        s, r = self.skin, 0 if self.flat else 4
        self.rect(x, y, w, h, self.fade(*s["body"]), r)
        for spot_x, spot_y, _, color, alpha in s["aura"][:2]:
            self.glow(x + 12 + w * 0.7 * (spot_x > 100), y + h / 2, 20, color, alpha)
        self.screen(x + 5, y + 5, w - 10, h * 0.45)
        tall = h * 0.45 - 4
        for i in range(12):
            high = tall * (0.35 + 0.6 * abs(math.sin(i * 0.9 + 1)))
            self.bar(x + 9 + i * (w - 18) / 12, y + 3 + h * 0.45 - high, (w - 18) / 12 * 0.7, high, tall)
        for i in range(4):
            if s["orbs"]:
                self.orb(x + w / 2 - 23 + i * 12.5, y + h * 0.62, 8, 8, i == 3)
            else:
                self.button(x + 6 + i * (w - 11) / 4, y + h * 0.65, (w - 11) / 4 - 2, h * 0.24, i == 3)


def crop(image, x, y, w, h):
    """Part of a picture, in screen pixels."""
    part = tk.PhotoImage(width=max(1, w), height=max(1, h))
    if w > 0 and h > 0:
        part.tk.call(part, "copy", image, "-from", x, y, x + w, y + h)
    return part


def fit(font, text, width, end="…"):
    """Shorten a text to a width in screen pixels."""
    if font.measure(text) <= width:
        return text
    low, high = 0, len(text)
    while low < high:
        middle = (low + high + 1) // 2
        low, high = (middle, high) if font.measure(text[:middle] + end) <= width else (low, middle - 1)
    return text[:low] + end


# ---------------------------------------------------------------- window

KEYS = {32: "play/pause", 179: "play/pause", 178: "stop", 177: "prev", 176: "next",  # space, keyboard media keys
        90: "prev", 88: "play", 67: "pause", 86: "stop", 66: "next", 82: "record", 77: "mute sound",
        36: "to start", 73: "mark start", 79: "mark end", 83: "save clip", 75: "skins", 69: "equalizer",
        78: "bookmark", 188: "last bookmark", 190: "next bookmark", 219: "slower", 221: "faster"}  # N , . [ ]
REPEATING = {187: "zoom in", 107: "zoom in", 189: "zoom out", 109: "zoom out"}  # these also repeat while held down
CTRL_KEYS = {84: "on top", 70: "find", 79: "browse", 83: "save clip", 88: "cut out", 66: "bookmark", 37: "prev",
             39: "next"}
CTRL_REPEATING = {38: "louder", 40: "quieter"}
# key codes, not letters, so other keyboard languages work too


class Rows:
    """The playlist's rows. Only the visible ones are drawn."""

    def __init__(self, app):
        self.app, self.c = app, tk.Canvas(app.c, highlightthickness=0)
        self.chosen, self.top, self.back = None, 0, None
        self.high, self.pad, self.row = 0, 0, 1

    def dress(self, back, font, height, pad):
        self.back, self.font, self.high, self.pad = back, font, height, pad
        self.row = max(self.app.u(self.app.skin["row"]), font.metrics("linespace"))
        self.choose(self.chosen)

    @property
    def room(self):
        """How many whole rows fit."""
        return max(1, (self.high - 2 * self.pad) // self.row)

    def scroll(self, rows):
        self.top = max(0, min(self.top + rows, len(self.app.view) - self.room))
        self.draw()

    def choose(self, i):
        self.chosen = i
        if i is not None:
            self.top = min(max(self.top, i - self.room + 1), i)
        self.scroll(0)

    def nearest(self, y):
        return max(0, min(len(self.app.view) - 1, self.top + (y - self.pad) // self.row))

    def place(self, box, i):
        """Put the rename box over a row's name."""
        box.place(x=self.pad + self.font.measure("000. "), y=self.pad + (i - self.top) * self.row,
                  width=self.app.u(W - 75), height=self.row)

    def draw(self):
        if not self.back:
            return
        app, c, width = self.app, self.c, self.app.u(W - 20)
        c.delete("all")
        c.create_image(0, 0, image=self.back, anchor="nw")
        number = {t: i for i, t in enumerate(app.list.tracks, 1)}
        left, right = self.pad + self.font.measure("000. "), width - self.pad - app.u(2)
        for i, t in enumerate(app.view[self.top:self.top + self.room + self.app.skin["flat"]], self.top):
            y = self.pad + (i - self.top) * self.row
            if i == self.chosen:
                size = (width - self.pad) / app.scale, self.row / app.scale
                c.create_image(self.pad // 2, y, image=app.picture("chosen", *size), anchor="nw")
            color = "#ffffff" if t is app.current else "#b6ffca" if i == self.chosen else \
                GREEN if app.skin["flat"] else "#7df2a0"
            y, length = y + self.row // 2, clock(t.seconds)
            name = fit(self.font, t.path.name, right - left - self.font.measure(length + "  "))
            for x, text, anchor in ((left - self.font.measure(" "), f"{number[t]}.", "e"), (left, name, "w"),
                                    (right, length, "e")):
                c.create_text(x, y, text=text, fill=color, anchor=anchor, font=self.font)


class WaveView:
    """The CUT panel's waveform: wheel to zoom, a draggable bar at each end of the clip, click to move the playhead."""
    TALL, RULER, SMALLEST, DETAIL = 80, 92, 0.02, 8  # wave and ruler bottom; shortest view; exact samples below 8 s

    def __init__(self, app):
        self.app, self.c = app, tk.Canvas(app.c, highlightthickness=0)
        self.track = self.loader = self.grab = None
        self.marks, self.cursor = [None, None], 0  # clip start and end, and where Play begins, in seconds
        self.left, self.span, self.focus = 0, 0, 0  # first second shown, seconds shown (0: all), what to zoom in on
        self.version, self.polling = None, False
        # background picture, empty edge and wave width in pixels
        self.back, self.pad, self.width = None, 0, app.u(W - 20)
        for event, action in (("<Button-1>", self.press), ("<B1-Motion>", self.motion),
                              ("<ButtonRelease-1>", self.release), ("<MouseWheel>", self.wheel)):
            self.c.bind(event, action)

    # ---- what is shown

    def show(self, track):
        """Switch to a track; marks belong to one track."""
        if track is not self.track:
            self.track, self.marks = track, [None, None]
            self.left = self.span = self.focus = self.cursor = 0
            self.load()

    def load(self):
        self.unload()
        if self.track and self.app.set["cut"]:
            self.loader = Wave(self.track.path)
            self.poll()
        self.draw()

    def unload(self):
        """Also lets go of the file."""
        if self.loader:
            self.loader.stop()
            self.loader = None

    def poll(self):
        """Redraw while the loader has news."""
        self.polling = False
        if self.loader:
            busy = self.loader.busy
            if self.loader.version != self.version:
                self.version = self.loader.version
                self.draw()
            if busy and not self.polling:
                self.polling = True
                self.app.root.after(60, self.poll)

    @property
    def total(self):
        known = self.track.seconds if self.track else None
        return known if known and known > 0 else self.loader.seconds if self.loader else 0

    @property
    def shown(self):
        return min(self.span or self.total, self.total)

    @property
    def position(self):
        return self.app.session.seconds if self.app.session else self.cursor

    @property
    def ends(self):
        """Clip start and end; an unmarked side is the end of the file."""
        return self.marks[0] or 0, self.total if self.marks[1] is None else self.marks[1]

    def x(self, seconds):
        return self.pad + (seconds - self.left) / self.shown * self.width

    def at(self, x):
        return max(0, min(self.total, self.left + (x - self.pad) / self.width * self.shown))

    def look(self, left, span):
        """Show this part of the file."""
        self.span = max(self.SMALLEST, min(span, self.total))
        self.left = max(0, min(left, self.total - self.span))
        self.draw()

    def zoom(self, factor, around=None):
        if self.total:
            around, shown = self.focus if around is None else around, self.shown
            if not self.left <= around <= self.left + shown:
                self.left = around - shown / 2
            span = max(self.SMALLEST, min(self.total, shown * factor))
            self.look(around - (around - self.left) * span / shown, span)

    def zoom_clip(self):
        start, end = self.ends
        self.look(start - (end - start) * 0.05, (end - start) * 1.1)

    # ---- drawing

    def dress(self, back, height, pad):
        """Take over a new background from the skin."""
        self.back, self.pad, self.width = back, pad, self.app.u(W - 20) - 2 * pad
        self.lit = crop(back, 0, 0, back.width(), height)  # the same with the marked colour over it
        overlay = self.app.picture("marked", W - 20, self.TALL)
        self.lit.tk.call(self.lit, "copy", overlay, "-to", 0, 0)
        self.draw()

    def draw(self):
        if not self.app.set["cut"] or not self.back:
            return
        c, u, width, pad, skin = self.c, self.app.u, self.width, self.pad, self.app.skin
        c.delete("all")
        c.create_image(0, 0, image=self.back, anchor="nw")
        if not self.total or not self.loader or self.loader.failed:
            text = "Reading the file" if self.loader and not self.loader.failed else "Select or play a file to cut it"
            c.create_text(pad + width // 2, u(self.TALL / 2), text=text, fill="#5f8a6b", font=self.app.font(11))
            return
        middle, half, top = u(self.TALL / 2), u(self.TALL / 2 - 4), pad // 3
        edges = [pad + max(-9, min(width + 9, self.x(t) - pad)) for t in self.ends]
        first, last = (round(max(pad, min(pad + width, x))) for x in edges)
        self.part = crop(self.lit, first, top, last - first, u(self.TALL) - top)
        c.create_image(first, top, image=self.part, anchor="nw")
        if self.shown < self.DETAIL and not self.loader.has_detail(self.left, self.left + self.shown):
            self.loader.ask(self.left - self.shown / 2, self.left + self.shown * 1.5)
            if not self.polling:
                self.polling = True
                self.app.root.after(30, self.poll)
        columns = self.loader.columns(self.left, self.shown, width)
        loudest = self.loader.loudest  # drawn to fit, so quiet files show too
        if skin["flat"]:
            layers = [(1, pad, pad + width, GREEN)]
        else:  # light edges around a dark middle, and dim outside the marks
            layers = [(size, *part, colors[dim]) for size, colors in ((1, ("#8dffb0", "#3c6b4a")),
                                                                      (0.6, ("#25b457", "#1c4a2c")))
                      for part, dim in (((pad, first), 1), ((first, last), 0), ((last, pad + width), 1))]
        for size, start, end, color in layers:
            points = []
            for x in range(start, end):
                low, high = columns[x - pad]
                points += x, middle - high * half / loudest * size, x, middle - low * half / loudest * size + 1
            if points:
                c.create_line(points, fill=color)
        self.draw_ruler(width)
        for t in self.app.bookmarks.of(self.track.path):
            x = self.x(t)
            if pad <= x <= pad + width:
                c.create_line(x, top, x, u(self.TALL), fill=BLUE, width=max(1, u(0.6)))
                c.create_polygon(x - u(4), u(self.TALL), x + u(4), u(self.TALL), x, u(self.TALL - 7), fill=BLUE)
        for x, side in zip(edges, (1, -1)):  # the bars, with a tab to grab
            c.create_image(x, top, image=self.app.picture("marker", 28, self.TALL - 1, side), anchor="n")
        c.create_line(0, 0, 0, 0, fill="#ffffff", width=max(1, u(1)), tags="playhead")
        self.move_playhead()

    def draw_ruler(self, width):
        c, u, shown, pad = self.c, self.app.u, self.shown, self.pad
        steps = [n * 10 ** p for p in range(-3, 4) for n in (1, 2, 5)] + [15, 30, 60, 120, 300, 600, 1200, 3600]
        step = min((n for n in steps if self.x(self.left + n) - pad >= u(62)), default=7200)
        decimals = 0 if step >= 1 else max(1, math.ceil(-math.log10(step) - 1e-9))
        for i in range(math.ceil(self.left / step), int((self.left + shown) / step) + 1):
            x, minutes = self.x(i * step), int(i * step + 1e-9) // 60
            seconds = f"{i * step - minutes * 60:.{decimals}f}".zfill(2 if not decimals else decimals + 3)
            c.create_line(x, u(self.TALL), x, u(self.TALL + 3), fill="#8fa396")
            c.create_text(x + u(2), u(self.TALL + 6), text=f"{minutes}:{seconds}", anchor="w", fill="#b9c4bd",
                          font=self.app.font(8))
        left, right = self.left / self.total * width, (self.left + shown) / self.total * width
        c.create_rectangle(pad, u(self.RULER + 2), pad + width, u(self.RULER + 9), fill="#17181e", width=0)
        right = max(right, left + u(10))
        c.create_rectangle(pad + left, u(self.RULER + 2), pad + right, u(self.RULER + 9), fill="#7c8294", width=0)

    def move_playhead(self):
        if self.loader and self.total:
            now = self.position
            playing = self.app.session and not self.app.session.paused
            if playing and self.marks == [None, None] and not self.grab and now > self.left + self.shown:
                return self.look(now, self.shown)  # turn the page
            x = self.x(now)
            if not self.pad <= x <= self.pad + self.width:
                x = -99
            self.c.coords("playhead", x, self.pad // 3, x, self.app.u(self.TALL))

    # ---- mouse

    def press(self, e):
        self.app.root.focus_force()
        if not self.loader or not self.total:
            return
        if e.y > self.app.u(self.RULER):
            self.grab = "scroll"
            return self.motion(e)
        near = [(abs(e.x - self.x(t)), i) for i, t in enumerate(self.ends)]
        distance, side = min(near)
        if near[0][0] == near[1][0]:  # both bars in one place: take the one on this side
            side = int(e.x > self.x(self.ends[0]))
        self.grab = side if distance <= self.app.u(9) else "new"
        self.origin, self.moved = e.x, False

    def motion(self, e):
        now, (start, end) = self.at(e.x), self.ends
        if self.grab == "scroll":
            self.look((e.x - self.pad) / self.width * self.total - self.shown / 2, self.shown)
        elif self.grab == 0:
            self.set_ends(min(now, end - 0.01), end)
        elif self.grab == 1:
            self.set_ends(start, max(now, start + 0.01))
        elif self.grab == "new" and (self.moved or abs(e.x - self.origin) > self.app.u(4)):
            first = self.at(self.origin)
            if abs(now - first) >= 0.01:
                self.moved = True
                self.set_ends(min(now, first), max(now, first))
        self.focus = now if self.grab != "scroll" else self.focus

    def set_ends(self, start, end):
        self.app.set_marks(start if start > 0 else None, end if end < self.total else None)

    def release(self, e):
        """After moving a bar, play from it (for the end bar, from just before it) so the cut can be heard."""
        grab, self.grab = self.grab, None
        start, end = self.ends
        if grab == "new" and not self.moved:
            self.focus = self.at(e.x)
            self.go(self.focus)
        elif grab in (0, 1, "new"):
            self.cursor = start
            if self.app.session and not self.app.session.paused:
                self.go(max(start, end - 1.5) if grab == 1 else start)

    def go(self, seconds):
        self.cursor = max(0, min(seconds, self.total))
        self.app.seek(self.cursor)
        self.move_playhead()

    def wheel(self, e):
        if self.total:
            if e.state & 1:  # Shift: sideways
                self.look(self.left - (1 if e.delta > 0 else -1) * self.shown / 8, self.shown)
            else:
                self.zoom(0.7 if e.delta > 0 else 1 / 0.7, self.at(e.x))


class App:
    def __init__(self, root, out, settings_path):
        self.root, self.out, self.settings_path = root, Path(out), Path(settings_path)
        self.set = load_settings(settings_path)
        self.recorder = self.session = self.current = None  # the first two exist only while in use
        self.events = queue.Queue()
        self.list = Playlist(self.set["sort"], self.set["shuffle"], self.set["repeat"])
        self.view, self.failures, self.scan = [], 0, threading.Event()
        self.timer = self.drag = self.edit = self.message = None
        self.shaded = self.clipped = False
        self.level = self.level_peak = self.peak_time = 0.0
        self.fonts, self.parts = {}, {}  # Tk forgets pictures and fonts that nobody holds on to
        self.mic_level, self.hotkey = MicLevel(), None
        self.bookmarks = Bookmarks(self.settings_path.with_name("bookmarks.json"))
        self.scale = root.winfo_fpixels("1i") / 96
        self.commands = {
            "minimize": lambda: ctypes.windll.user32.ShowWindow(self.hwnd, 6), "shade": self.shade, "close": self.close,
            "prev": lambda: self.skip(-1), "play": self.play_key, "pause": self.pause, "stop": self.stop,
            "next": lambda: self.skip(1), "record": self.record, "shuffle": self.toggle_shuffle,
            "repeat": lambda: self.cycle("repeat"), "playlist": self.toggle_playlist, "browse": self.browse,
            "refresh": lambda: self.open_folder(self.list.folder), "sort": lambda: self.cycle("sort"),
            "mark start": lambda: self.mark(0), "mark end": lambda: self.mark(1), "save clip": self.save_clip,
            "play/pause": lambda: self.pause() if self.recorder or self.session else self.play_key(),
            "to start": lambda: self.cut.go(self.cut.ends[0] if self.set["cut"] else 0), "find": self.focus_find,
            "on top": self.toggle_top, "mute sound": self.mute,
            "louder": lambda: self.set_volume(self.set["volume"] + 5),
            "quieter": lambda: self.set_volume(self.set["volume"] - 5),
            "cut": self.toggle_cut, "skins": self.toggle_skins,
            "equalizer": self.toggle_eq, "eq on": self.switch_eq, "eq preset": self.eq_menu,
            "eq flat": lambda: self.set_eq(EQ_PRESETS["Flat"]), "clear": lambda: self.set_marks(None, None),
            "boost": self.toggle_boost, "cut out": lambda: self.save_clip(remove=True), "bookmark": self.bookmark,
            "last bookmark": lambda: self.go_bookmark(-1), "next bookmark": lambda: self.go_bookmark(1),
            "slower": lambda: self.set_speed(-1), "faster": lambda: self.set_speed(1),
            "zoom clip": lambda: self.cut.zoom_clip(),
            "zoom in": lambda: self.cut.zoom(0.5), "zoom out": lambda: self.cut.zoom(2),
            "zoom all": lambda: self.cut.look(0, self.cut.total)}
        self.commands |= {"skin " + name: functools.partial(self.set_skin, name) for name in SKINS}
        self.build()
        x, y = self.set["x"], self.set["y"]
        middle = wintypes.POINT(x + self.u(W / 2), y + self.u(BAR_H / 2))
        if not ctypes.windll.user32.MonitorFromPoint(middle, 0):  # off every screen
            x, y = (root.winfo_screenwidth() - self.u(W)) // 2, root.winfo_screenheight() // 4
        self.resize(x, y)
        self.join_taskbar()
        folder = Path(self.set["folder"] or self.out)
        self.open_folder(folder if folder.is_dir() else self.out)
        self.set_hotkey(self.set["hotkey"])
        self.watch_hotkey()

    def u(self, value):
        return round(value * self.scale)

    # ---- window frame

    def build(self):
        root = self.root
        root.title("Recorder")
        try:
            root.iconbitmap(default=str(Path(__file__).with_name("recorder.ico")))
        except tk.TclError:
            pass
        root.overrideredirect(True)
        root.attributes("-topmost", self.set["on_top"])
        root.protocol("WM_DELETE_WINDOW", self.close)
        self.held, self.volume_before_mute = set(), 70
        root.bind("<Key>", self.key)
        root.bind("<KeyRelease>", lambda e: self.held.discard(e.keycode))
        root.bind("<FocusOut>", lambda e: self.held.clear())
        root.bind("<FocusIn>", lambda e: e.widget is root and self.set_mic())  # it may have changed in Windows
        self.c = tk.Canvas(root, bg="#16181e", highlightthickness=0)
        self.c.pack(fill="both", expand=True)
        for event, action in (("<Button-1>", self.press), ("<B1-Motion>", self.motion), ("<Button-3>", self.main_menu),
                              ("<ButtonRelease-1>", self.release), ("<Double-Button-1>", self.double)):
            self.c.bind(event, action)
        self.rows = Rows(self)
        self.rows.c.bind("<Button-1>", self.row_press)
        self.rows.c.bind("<Double-Button-1>", lambda e: self.play(self.selected))
        self.rows.c.bind("<Button-3>", self.row_menu)
        self.rows.c.bind("<MouseWheel>", lambda e: self.rows.scroll(-3 if e.delta > 0 else 3))
        self.cut = WaveView(self)
        self.find_text = tk.StringVar(root)
        self.find_text.trace_add("write", lambda *_: self.refilter())
        self.find_box = tk.Entry(self.c, textvariable=self.find_text, fg=GREEN, insertbackground=GREEN, bd=0)
        for key, action in (("<Return>", lambda: self.play(self.selected)), ("<Up>", lambda: self.move_selection(-1)),
                            ("<Down>", lambda: self.move_selection(1)),
                            ("<Escape>", lambda: (self.find_text.set(""), root.focus_set()))):
            self.find_box.bind(key, lambda e, run=action: run())
        self.wear()

    def join_taskbar(self):
        """Windows hides borderless windows from the taskbar and Alt+Tab; ask it to list this one."""
        self.root.update_idletasks()
        self.hwnd = int(self.root.wm_frame(), 16)
        self.root.withdraw()
        get, put = ctypes.windll.user32.GetWindowLongW, ctypes.windll.user32.SetWindowLongW
        put(self.hwnd, -20, get(self.hwnd, -20) & ~0x80 | 0x40000)  # extended style: not TOOLWINDOW, APPWINDOW
        put(self.hwnd, -16, get(self.hwnd, -16) | 0x20000)  # style: MINIMIZEBOX, so a taskbar click minimizes
        self.round_corners()
        self.root.deiconify()
        self.root.after(50, self.root.focus_force)

    def round_corners(self):
        """Windows 11 rounds the corners if asked; Windows 10 ignores this."""
        choice = ctypes.c_int(1 if self.skin["flat"] else 2)
        ctypes.windll.dwmapi.DwmSetWindowAttribute(self.hwnd, 33, ctypes.byref(choice), 4)

    def resize(self, x=None, y=None):
        x, y = self.root.winfo_x() if x is None else x, self.root.winfo_y() if y is None else y
        self.tops, height = {}, 0  # where each open panel starts, from top to bottom
        for name, tall, shown in (("main", self.skin["height"], True), ("skins", STRIP_H, self.set["skins"]),
                                  ("eq", EQ_H, self.set["eq_open"]),
                                  ("cut", self.skin["cut height"], self.set["cut"]),
                                  ("playlist", self.set["list_height"], self.set["playlist"])):
            if shown and not (self.shaded and height):  # shrunk to the title bar: only the first
                self.tops[name], height = height, height + tall
        self.height = BAR_H if self.shaded else height
        self.root.geometry(f"{self.u(W)}x{self.u(self.height)}+{x}+{y}")
        self.draw_frame()

    def shade(self):
        self.shaded = not self.shaded
        self.root.focus_set()
        self.resize()

    def toggle_top(self):
        self.set["on_top"] = not self.set["on_top"]
        self.root.attributes("-topmost", self.set["on_top"])
        self.say("Always on top: " + ("on" if self.set["on_top"] else "off"))

    def close(self):
        if self.recorder:
            self.recorder.stop()
        self.halt(wait=True)
        self.cut.unload()
        self.scan.set()
        if self.hotkey:
            self.hotkey.stop()
        for timer in filter(None, (self.timer, self.watching)):
            self.root.after_cancel(timer)
        if not ctypes.windll.user32.IsIconic(self.hwnd):
            self.set["x"], self.set["y"] = self.root.winfo_x(), self.root.winfo_y()
        try:
            save_json(self.settings_path, self.set)
        except OSError:
            pass  # nothing useful to do while closing
        self.root.destroy()

    # ---- skins

    def wear(self):
        """Start using the skin in the settings."""
        self.skin = SKINS[self.set["skin"]]
        self.pictures, self.panels, self.dressed = {}, {}, {}
        self.peaks = [0.0] * self.skin["bars"][4]
        self.find_box.config(bg=self.skin["entry"], font=self.font(11))

    def set_skin(self, name):
        if name != self.set["skin"]:
            self.set["skin"] = name
            self.cancel_edit()
            self.wear()
            self.round_corners()
            self.resize()

    def toggle_skins(self):
        """Open or close the skin selector; it is hidden while the window is shrunk to its title bar."""
        self.set["skins"], self.shaded = self.shaded or not self.set["skins"], False
        self.resize()

    def font(self, size, face="font"):
        """Fonts are kept, because measuring with a new one is slow."""
        key = self.skin[face], size
        if key not in self.fonts:
            self.fonts[key] = tkfont.Font(self.root, family=key[0], size=-self.u(size),
                                          weight="bold" if key[0] == "Tahoma" else "normal")
        return self.fonts[key]

    def picture(self, part, w, h, *args, margin=0, skin=None):
        """A part drawn by Svg, kept for the next time."""
        key = part, round(w, 2), round(h, 2), args, margin, skin
        if key not in self.pictures:
            svg = Svg(SKINS[skin] if skin else self.skin, self.scale, -margin, -margin)
            getattr(svg, part)(0, 0, w, h, *args)
            self.pictures[key] = svg.image(w + 2 * margin, h + 2 * margin)
        return self.pictures[key]

    def panel(self, kind, top, height):
        """The background of a panel. Only the last one is kept, as the playlist changes height."""
        if self.panels.get(kind, [None])[0] != (top, height):
            svg = Svg(self.skin, self.scale, 0, top)
            svg.panel(0, top, W, height, kind)
            self.panels[kind] = (top, height), svg.image(W, height)
        return self.panels[kind][1]

    # ---- drawing: draw_frame when a state changes, draw_live every second, draw_motion 20 times a second

    def put(self, tag, x, y, part, w, h, *args, margin=0, skin=None):
        self.c.create_image(self.u(x - margin), self.u(y - margin), anchor="nw", tags=tag,
                            image=self.picture(part, w, h, *args, margin=margin, skin=skin))

    def text(self, x, y, text, color, tag, size=None, anchor="w", face="font"):
        self.c.create_text(self.u(x), self.u(y), text=text, fill=color, anchor=anchor, tags=tag,
                           font=self.font(size or self.skin["label"], face))

    def draw_frame(self):
        self.c.delete("frame")
        tag, skin, tops, amber = "frame", self.skin, self.tops, self.skin["amber"]
        ends = [*tops.values(), self.height][1:]
        for (kind, top), end in zip(tops.items(), ends):
            kind = "shade" if self.shaded else kind
            self.c.create_image(0, self.u(top), image=self.panel(kind, top, end - top), anchor="nw", tags=tag)
        x, y, anchor = skin["name"]
        self.text(x, y, "RECORDER", skin["brand"], tag, 10, anchor)
        for x, y, label in skin["labels"]:
            self.text(x, y, label, skin["text"], tag)
        (left, indent), bottom, detail = skin["head"], self.height, amber if skin["flat"] else skin["text"]
        if "skins" in tops:
            self.text(left, tops["skins"] + indent, "SKINS", amber, tag)
        if "eq" in tops:
            self.text(left, tops["eq"] + indent, "EQUALIZER", amber, tag)
            for i, hertz in enumerate(EQ_BANDS):
                self.text(EQ_X + i * EQ_STEP, tops["eq"] + EQ_H - 11, f"{hertz // 1000}K" if hertz >= 1000 else hertz,
                          skin["text"], tag, anchor="center")
                self.draw_band(i)
        if "cut" in tops:
            self.text(left, tops["cut"] + indent - 1, "CUT", amber, tag)
        if "playlist" in tops:
            y = tops["playlist"] + indent - 1
            self.text(left, y, "PLAYLIST", amber, tag)
            folder = str(self.list.folder)[::-1]  # shortened at the front
            self.text(left + 56, y, fit(self.font(skin["label"]), folder, self.u(300))[::-1], detail, tag)
            x, y = skin["find label"]
            self.text(x, bottom + y, "FIND", skin["text"], tag)
            x, y, w, h = skin["find"]
            self.find_box.place(x=self.u(x + 4), y=self.u(bottom + y + 2), width=self.u(w - 8), height=self.u(h - 4))
        else:
            self.find_box.place_forget()
        self.inset("cut", self.cut, *skin["wave"], lambda *look: self.cut.dress(*look))
        x, y, w, less, pad = skin["rows"]
        self.inset("playlist", self.rows, x, y, w, self.set["list_height"] + less, pad,
                   lambda back, *look: self.rows.dress(back, self.row_font, *look))
        self.place_buttons()
        for name in self.places:
            self.draw_button(name)
        self.draw_live()

    def inset(self, kind, view, x, y, w, h, pad, dress):
        """Place a smaller canvas on a panel, showing the same background so that no edge is visible."""
        if kind not in self.tops:
            return view.c.place_forget()
        x, y, w, h, pad = (self.u(v) for v in (x, y, w, h, pad))
        view.c.place(x=x, y=self.u(self.tops[kind]) + y, width=w, height=h)
        panel = self.panels[kind][1]
        if self.dressed.get(kind) is not panel:
            self.dressed[kind] = panel
            dress(crop(panel, x, y, w, h), h, pad)

    @property
    def row_font(self):
        face, size = self.skin["row font"]
        return self.font(size, "title font" if face == self.skin["title font"] else "font")

    def place_buttons(self):
        """Where every button that can be seen is: x, y, width, height, label."""
        self.places = {}
        for name, (x, y, w, h, label) in self.skin["buttons"].items():
            panel = PANEL_OF.get(name, "main")
            if panel in self.tops and (not self.shaded or y < 10):
                self.places[name] = x, y + (self.height if y < 0 else self.tops[panel]), w, h, label
        if "skins" in self.tops:
            w = (W - 20 + 5) / len(SKINS)
            for i, name in enumerate(SKINS):
                self.places["skin " + name] = 10 + i * w, self.tops["skins"] + 18, w - 5, 28, name

    def draw_button(self, name, down=False):
        x, y, w, h, label = self.places[name]
        skin, tag = self.skin, ("frame", "button_" + name.replace(" ", "_"))
        self.c.delete(tag[1])
        if name.startswith("skin "):
            self.put(tag, x, y, "chip", w, h, skin=label)
            chosen = label == self.set["skin"]
            if chosen:
                self.c.create_rectangle(self.u(x - 1.5), self.u(y - 1.5), self.u(x + w + 1), self.u(y + h + 1),
                                        tags=tag, outline=GREEN, width=self.u(1))
            return self.text(x + w / 2, y + h + 8, label, "#ffffff" if chosen else skin["text"], tag, 8, "center")
        playing = bool(self.session and self.live)
        lit = {"record": bool(self.recorder), "shuffle": self.set["shuffle"], "repeat": self.set["repeat"] != "off",
               "playlist": self.set["playlist"], "cut": self.set["cut"], "boost": self.set["boost"],
               "skins": self.set["skins"], "equalizer": self.set["eq_open"], "eq on": self.set["eq"],
               "play": playing or None, "pause": (self.recorder or self.session) and not self.live or None,
               "save clip": self.cut.marks != [None, None] or None}.get(name)
        if skin["flat"] and name in ("play", "pause", "save clip"):
            lit = None  # no lights on these
        glyph, record = name if name in GLYPHS else "", name == "record"
        self.put(tag, x, y, "orb" if skin["orbs"] and (glyph or record) else "button", w, h, record, glyph, lit, down,
                 margin=8 if skin["orbs"] and (glyph or record) else 2)
        if name == "sort":
            label = "BY " + self.set["sort"].upper()
        elif name == "eq preset":
            label = self.eq_preset.upper()
        elif name == "repeat" and self.set["repeat"] == "one":
            label += " 1"
        lamp = 3 if skin["flat"] and lit is not None and h > 16 else 0
        self.text(x + w / 2 + down, y + h / 2 + down + lamp, label, tag=tag, anchor="center",
                  color=skin["unlit"] if lit is False and not record else "#ffffff",
                  size=8 if h < 19 and not skin["flat"] else None)

    def draw_live(self):
        self.c.delete("live")
        recorder, session, tag, skin = self.recorder, self.session, "live", self.skin
        source = recorder or session
        seconds = source.seconds if source else 0
        self.drawn = int(seconds), bool(recorder and recorder.path)
        minutes, rest = divmod(int(seconds), 60)
        if self.shaded:
            return self.text(80, 11 - skin["flat"], f"{'REC  ' if recorder else ''}{minutes:02d}:{rest:02d}",
                             skin["strip"], tag, 11)
        x, y, k, places = skin["digits"]
        minutes = f"{minutes:02d}".rjust(places)
        k *= 0.8 if len(minutes) > places else 1
        for i, char in enumerate(minutes[-3:] + ":" + f"{rest:02d}"):
            if char == ":":
                self.put(tag, x - 2 * k, y, "colon", 3 * k, 22 * k, margin=5 * k)
            else:
                self.put(tag, x, y, "digit", 11 * k, 22 * k, char, margin=4.5 * k)
            x += (6 if char == ":" else 18) * k
        x, y, k = skin["glyph"]
        state = "record" if recorder and recorder.path and not recorder.paused else \
            "stop" if not source else "pause" if source.paused else "play"
        self.put(tag, x, y, "glyph", 12 * k, 10 * k, state, margin=8)
        self.draw_title()
        self.draw_meter()
        self.draw_motion()
        level, muted = self.mic_level.level, self.mic_level.muted
        self.draw_slider("volume", self.set["volume"] / 100, GREEN)
        if level is not None:
            self.draw_slider("gain", level / 100, skin["amber"])
        self.draw_light("mute", muted, "MUTE" if muted else "--" if level is None else f"{level}%", tag)
        self.draw_speed()
        if skin["volume text"]:
            self.text(*skin["volume text"], f"{self.set['volume']}%", "#ffffff", tag, 7.5, "e")
        if self.set["cut"]:
            (left, y), (start, end) = skin["head"], self.cut.ends
            y, color = y + self.tops["cut"] - 1, skin["amber" if skin["flat"] else "text"]
            self.text(left + 24, y, f"{exact(start)} to {exact(end)}", color, tag)
            self.text(W - left, y, f"LENGTH {exact(end - start)}", color, tag, anchor="e")
            self.cut.move_playhead()
        total = self.current.seconds if session else None
        if total and total > 0:
            seconds = self.drag[1] if self.drag and self.drag[0] == "seek" else seconds
            x, y, w, _ = skin["seek"]
            if self.cut.marks != [None, None]:
                (start, end), (high, low) = self.cut.ends, skin["marks"]
                self.c.create_rectangle(self.u(x + start / total * w), self.u(y - high),
                                        self.u(x + 2 + end / total * w), self.u(y - low), fill=GREEN, width=0, tags=tag)
            for t in self.bookmarks.of(self.current.path):
                left = x + min(1, t / total) * w
                self.c.create_rectangle(self.u(left - 0.8), self.u(y - 5), self.u(left + 0.8), self.u(y + 5), fill=BLUE,
                                        width=0, tags=tag)
            self.draw_slider("seek", min(1, seconds / total), skin["amber"])

    def draw_band(self, i):
        """One slider of the equalizer."""
        db, x, top, tag = self.set["eq_bands"][i], EQ_X + i * EQ_STEP, self.tops["eq"] + EQ_TOP, ("frame", f"band_{i}")
        self.c.delete(tag[1])
        middle, y = top + EQ_TALL / 2, top + (EQ_MOST - db) / (2 * EQ_MOST) * EQ_TALL
        color = GREEN if self.set["eq"] else "#7c8294"
        if db:
            self.put(tag, x - 1.5, min(y, middle), "rise", 3, abs(y - middle), color)
        self.put(tag, x - 7, y - 5.5, "knob", 14, 11, color, True, margin=5)
        self.text(x, self.tops["eq"] + 32, f"{db:+d}" if db else "0", self.skin["text"], tag, 8, "center")

    def draw_speed(self):
        x, y, w, h = self.skin["speed"]
        label, changed = f"{self.set['speed']:g}x", self.set["speed"] != 1
        color = self.skin["amber"] if changed else "#ffffff" if self.skin["flat"] else self.skin["unlit"]
        if self.skin["plain"]:
            return self.text(x + w, y + h / 2, label, color, "live", 9, "e")
        if self.skin["flat"]:
            self.put("live", x, y, "light", w, h, False, "#2c2f38", margin=2)
        else:
            self.put("live", x, y, "button", w, h, False, "", changed, margin=2)
            color = "#ffffff" if changed else color
        self.text(x + w / 2, y + h / 2, label, color, "live", 8 if self.skin["flat"] else 7.5, "center")

    def draw_slider(self, name, value, color):
        x, y, w, half = self.skin[name]
        if not self.skin["flat"]:
            whole = w + 2 * half
            self.draw_part("live", x - half, y - 1.4, "fill", whole, 2.8, color, share=(half + value * w) / whole)
        h = 11 if not self.skin["flat"] else 9 if name == "seek" else 13
        self.put("live", x + value * w - half, y - h / 2, "knob", 2 * half, h, color, margin=5)

    def draw_part(self, tag, x, y, part, w, h, *args, share):
        """The left part of a picture, for sliders and the meter."""
        whole = self.picture(part, w, h, *args)
        self.parts[part, w] = shown = crop(whole, 0, 0, round(whole.width() * share), whole.height())
        self.c.create_image(self.u(x), self.u(y), image=shown, anchor="nw", tags=tag)

    def draw_light(self, name, on, label, tag):
        x, y, w, h = self.skin[name]
        off = {"clip": "#3a1214", "mute": "#2c2f38"}[name]
        color = "#ffffff" if on or name == "mute" else self.skin["unlit clip"]
        if self.skin["plain"]:
            return self.text(x + w, y + h / 2, label, RED if on else color, tag, 7.5, "e")
        self.put(tag, x, y, "light", w, h, bool(on), off, margin=2)
        self.text(x + w / 2, y + h / 2, label, color, tag, (9 if name == "mute" else 8) if self.skin["flat"] else 7.5,
                  "center")

    def draw_motion(self):
        """Only what moves: Tk repaints one rectangle around all changes, so a small one saves most of the CPU."""
        source = self.recorder or self.session
        if source and (int(source.seconds), bool(self.recorder and self.recorder.path)) != self.drawn:
            return self.draw_live()
        if self.shaded:
            return
        self.draw_visual(source.samples() if source else [])
        if self.recorder:
            self.draw_meter()
        if self.scrolling:
            self.draw_title()
        if self.set["cut"]:
            self.cut.move_playhead()

    def draw_title(self):
        self.c.delete("title")
        self.scrolling = False
        x, y, size, width, color = self.skin["title"]
        width = self.u(width)
        if self.message:  # up to two short lines
            font, words, width = self.font(10), self.message.split(" "), self.u(self.skin["message"][0][2])
            n = next((n for n in range(len(words), 1, -1) if font.measure(" ".join(words[:n])) <= width), 1)
            for (x, y, w), line in zip(self.skin["message"], (words[:n], words[n:])):
                self.text(x, y, fit(font, " ".join(line), self.u(w)), self.skin["amber"], "title", 10)
            return
        track, recording = self.current, self.recorder
        title = track.path.stem if track else "Press R to record"
        if recording:
            title = recording.path.name if recording.path else "Starting the microphone"
        font = self.font(size, "title font")
        if font.measure(title) > width:
            self.scrolling = self.live
            shift = int(time.monotonic() * 5) % (len(title) + 7) if self.live else 0
            title = fit(font, ((title + "  ***  ") * 2)[shift:], width, "")
        self.text(x, y, title, color, "title", size, face="title font")
        info = f"{len(self.list.tracks)} files"
        if recording:
            info = "44.1 kHz mono   " + ("PAUSED" if recording.paused else "RECORDING" if recording.path else "WAIT")
            if self.skin["glyph"][1] > 60:  # there the information has to fit under the clock
                info = info.split("   ")[1]
        elif track:
            info = f"{track.path.suffix[1:].upper()}   {clock(track.seconds)}"
            if self.cut.marks != [None, None] and not self.set["cut"]:
                info = f"{exact(self.cut.marks[0] or 0)} to {exact(self.cut.marks[1])}"
            if self.session and self.session.paused:
                info += f"   at {exact(self.session.seconds)}"
        x, y, width, color = self.skin["info"]
        self.text(x, y, fit(self.font(self.skin["label"]), info, self.u(width)), color, "title")

    def draw_visual(self, samples):
        """Spectrum bars with falling peaks, or the waveform."""
        self.c.delete("visual")
        x, y, w, h, count = self.skin["bars"]
        if not self.live or len(samples) < FFT_SIZE or self.set["visual"] == "off":
            self.peaks = [0.0] * count
        elif self.set["visual"] == "scope":
            points = [((x + i * w / FFT_SIZE) * self.scale, (y + h / 2 - samples[i] / 32768 * h / 2) * self.scale)
                      for i in range(0, FFT_SIZE, 4)]
            self.c.create_line(points, fill=GREEN, width=max(1, self.u(1)), tags="visual")
        else:
            wide = w / count * (1 - self.skin["gap"])
            for i, height in enumerate(spectrum(samples, count)):
                self.peaks[i] = peak = max(height, self.peaks[i] - 0.035)
                left, step = x + i * w / count, round(height * 40)  # 40 different heights are enough
                if step:
                    self.put("visual", left, y + h - step / 40 * h, "bar", wide, step / 40 * h, h)
                self.c.create_rectangle(self.u(left), self.u(y + h - 1 - peak * h), self.u(left + wide),
                                        self.u(y + h - peak * h), fill="#c9d6cc", width=0, tags="visual")

    def draw_meter(self):
        """Microphone level (-60 to 0 dB) with peak hold. The clip light stays on until clicked."""
        self.c.delete("meter")
        peak, now, recording = 0, time.monotonic(), self.recorder and self.live
        if recording:
            peak, self.recorder.peak = self.recorder.peak, 0
        self.clipped = self.clipped or bool(recording and peak >= 32767)
        self.level = max(1 + math.log10(peak / 32768 + 1e-9) / 3, self.level - 0.04, 0) if recording else 0
        if self.level >= self.level_peak or not recording:
            self.level_peak, self.peak_time = self.level, now
        elif now - self.peak_time > 1.2:
            self.level_peak = max(self.level, self.level_peak - 0.03)
        x, y, w, h = self.skin["meter"]
        if self.level_peak:
            if self.skin["flat"]:
                color = RED if self.level > 0.95 else self.skin["amber"] if self.level > 0.8 else GREEN
                self.c.create_rectangle(self.u(x), self.u(y), self.u(x + self.level * w), self.u(y + h), fill=color,
                                        width=0, tags="meter")
            else:
                self.draw_part("meter", x, y, "level", w, h, share=self.level)
            left = x + self.level_peak * (w - 1)
            self.c.create_rectangle(self.u(left - 1), self.u(y), self.u(left + 1), self.u(y + h), fill="#ffffff",
                                    width=0, tags="meter")
        self.draw_light("clip", self.clipped, "CLIP", "meter")

    def say(self, text):
        """Show a short message where the title is."""
        if self.message:
            self.root.after_cancel(self.message_timer)
        self.message, self.message_timer = text, self.root.after(4000, self.say_no_more)
        self.draw_live()

    def say_no_more(self):
        self.message = None
        self.draw_live()

    # ---- animation: the timer runs only while playing or recording

    @property
    def live(self):
        source = self.recorder or self.session
        return bool(source and not source.paused)

    def tick(self):
        self.timer = None
        self.handle_events()
        if self.recorder and self.recorder.error:
            self.stop_recording()
        source = self.recorder or self.session
        if self.recorder and self.recorder.note:
            self.say(self.recorder.note)
            self.recorder.note = None
        elif source and source.stuck() and not self.message:
            self.say("Windows audio is not responding. If this stays, restart the PC")
        if self.live:
            if not ctypes.windll.user32.IsIconic(self.hwnd):
                self.draw_motion()
            self.timer = self.root.after(45, self.tick)

    def show(self):
        """Something changed: redraw, and animate if there is something to animate."""
        self.root.title("Recording" if self.recorder else "Recorder")  # seen in the taskbar
        self.draw_frame()
        if self.live and not self.timer:
            self.timer = self.root.after(0, self.tick)

    # ---- mouse and keys

    def hit(self, e):
        x, y, skin = e.x / self.scale, e.y / self.scale, self.skin
        for name, (left, top, w, h, _) in self.places.items():
            if left <= x < left + w and 0 <= y - top < h:
                return name
        for name in ("speed", "visual", "clip", "mute"):
            left, top, w, h = skin[name]
            if left <= x < left + w and -1 <= y - top < h + 1:
                return name
        for name in ("gain", "volume", "seek"):
            left, top, w, half = skin[name]
            if left - half <= x < left + w + half and abs(y - top) < 6.5:
                return name
        if "eq" in self.tops:
            i, up = round((x - EQ_X) / EQ_STEP), y - self.tops["eq"] - EQ_TOP
            if 0 <= i < len(EQ_BANDS) and abs(x - EQ_X - i * EQ_STEP) < 12 and -18 < up < EQ_TALL + 7:
                return f"band {i}" if up > -7 else f"level {i}"  # level: the number above the slider
        return "move" if y < BAR_H else "grip" if y > self.height - 9 and self.set["playlist"] else None

    def slide(self, name, e):
        """Where the mouse is on a slider, 0 to 1."""
        x, _, w, _ = self.skin[name]
        return max(0, min(1, (e.x / self.scale - x) / w))

    def press(self, e):
        self.root.focus_force()
        name = self.hit(e)
        self.drag = [name, 0, e.x_root - self.root.winfo_x(), e.y_root - self.root.winfo_y(), self.set["list_height"]]
        if name in self.places:
            self.draw_button(name, True)
        elif name in ("visual", "speed"):
            self.cycle(name)
        elif name == "clip":
            self.clipped = False
            self.draw_live()
        elif name == "mute":
            self.set_mic(muted=not self.mic_level.muted)
        elif name == "seek" and not (self.session and (self.current.seconds or 0) > 0):
            self.drag = None
        else:
            self.motion(e)

    def motion(self, e):
        name, _, dx, dy, height = self.drag or [None] * 5
        if name == "move":
            self.root.geometry(f"+{e.x_root - dx}+{e.y_root - dy}")
        elif name == "volume":
            self.set_volume(round(self.slide(name, e) * 100))
        elif name == "gain":
            self.set_mic(level=round(self.slide(name, e) * 100))
        elif name == "seek" and self.session:
            self.drag[1] = self.slide(name, e) * self.current.seconds
            self.draw_live()
        elif name and name.startswith("band "):
            up = 1 - (e.y / self.scale - self.tops["eq"] - EQ_TOP) / EQ_TALL
            self.set_band(int(name[5:]), round((2 * max(0, min(1, up)) - 1) * EQ_MOST))
        elif name == "grip":
            room = (self.root.winfo_screenheight() - self.root.winfo_y()) / self.scale - self.tops["playlist"]
            moved = (e.y_root - self.root.winfo_y() - dy) / self.scale
            self.set["list_height"] = int(max(100, min(room, height + moved)))
            self.resize()

    def release(self, e):
        drag, self.drag = self.drag, None
        if drag and drag[0] in self.places:
            self.draw_button(drag[0])
            if self.hit(e) == drag[0]:
                self.commands[drag[0]]()
        elif drag and drag[0] == "seek":
            self.seek(drag[1])

    def double(self, e):
        name = self.hit(e)
        if name == "move":
            self.shade()
        elif name and name.startswith("band "):
            self.set_band(int(name[5:]), 0)
        elif name and name.startswith("level "):
            self.type_band(int(name[6:]))
        else:
            self.press(e)

    def key(self, e):
        if isinstance(e.widget, (tk.Entry, str)) or e.state & 0x20000:  # typing (str: that box just closed), or Alt
            return
        ctrl = e.state & 4
        once, repeating = (CTRL_KEYS, CTRL_REPEATING) if ctrl else (KEYS, REPEATING)
        if e.keycode in once:
            if e.keycode not in self.held:  # holding a key must not start and stop over and over
                self.held.add(e.keycode)
                self.commands[once[e.keycode]]()
        elif e.keycode in repeating:
            self.commands[repeating[e.keycode]]()
        elif ctrl:
            return
        elif e.keysym in ("Left", "Right") and (self.session or self.set["cut"]):
            step = 5
            if e.state & 1:  # Shift: fine steps, finer when zoomed in
                step = min(0.1, self.cut.shown / 200) if self.set["cut"] else 0.1
            self.cut.go(self.cut.position + (step if e.keysym == "Right" else -step))
        elif e.keysym == "Escape":
            self.set_marks(None, None)
        elif e.keysym in ("Up", "Down"):
            self.move_selection(1 if e.keysym == "Down" else -1)
        elif e.keysym in ("Prior", "Next"):  # Page Up, Page Down
            self.move_selection(10 if e.keysym == "Next" else -10)
        elif e.keysym == "Return":
            self.play(self.selected)
        elif e.keysym in ("F2", "Delete") and self.set["playlist"] and not self.shaded:
            self.rename() if e.keysym == "F2" else self.delete()

    def set_volume(self, volume):
        self.set["volume"] = max(0, min(100, volume))
        if self.session:
            self.session.volume = self.set["volume"]
        self.draw_live()

    def set_speed(self, delta):
        """One step slower (-1) or faster (1)."""
        speeds = CHOICES["speed"]
        self.set["speed"] = speeds[max(0, min(len(speeds) - 1, speeds.index(self.set["speed"]) + delta))]
        if self.session:
            self.session.speed = self.set["speed"]
        self.draw_live()

    def eq_bands(self):
        """What playback should use now."""
        return tuple(self.set["eq_bands"]) if self.set["eq"] else (0,) * len(EQ_BANDS)

    @property
    def eq_preset(self):
        return next((name for name, bands in EQ_PRESETS.items() if [*bands] == self.set["eq_bands"]), "Custom")

    def toggle_eq(self):
        """Open or close the equalizer panel; the sound does not change."""
        self.set["eq_open"], self.shaded = self.shaded or not self.set["eq_open"], False
        self.resize()

    def switch_eq(self):
        self.set["eq"] = not self.set["eq"]
        self.use_eq()

    def set_eq(self, bands):
        """All bands at once; choosing a sound also switches the equalizer on."""
        self.set["eq_bands"], self.set["eq"] = [*bands], self.set["eq"] or any(bands)
        self.use_eq()

    def set_band(self, i, db):
        bands = self.set["eq_bands"]
        if bands[i] == db:
            return
        was = self.set["eq"], self.eq_preset
        self.set["eq_bands"], self.set["eq"] = bands[:i] + [db] + bands[i + 1:], True
        if not was[0]:
            return self.use_eq()
        if self.session:
            self.session.bands = self.eq_bands()
        self.draw_band(i)  # only this one, so that dragging stays smooth
        if self.eq_preset != was[1]:
            self.draw_button("eq preset")

    def type_band(self, i):
        """Type a band's level in place of its number."""
        self.cancel_edit()
        box = tk.Entry(self.c, font=self.font(9), justify="center", fg=GREEN, bg=self.skin["entry"], bd=0,
                       insertbackground=GREEN)
        box.insert(0, self.set["eq_bands"][i])
        box.select_range(0, "end")
        x, y = EQ_X + i * EQ_STEP, self.tops["eq"] + 32
        box.place(x=self.u(x - 14), y=self.u(y - 6.5), width=self.u(28), height=self.u(13))
        box.bind("<Return>", lambda e: self.finish_band(i))
        box.bind("<KP_Enter>", lambda e: self.finish_band(i))
        for event in ("<Escape>", "<FocusOut>"):
            box.bind(event, lambda e: self.cancel_edit())
        self.edit = box
        box.focus_set()

    def finish_band(self, i):
        """Decimals are rounded, and too much becomes the most there is."""
        try:
            db = float(self.edit.get().lower().replace("db", "").replace("\u2212", "-").replace(",", "."))
            db = round(max(-EQ_MOST, min(EQ_MOST, db)))
        except ValueError:
            return self.say(f"Type a number from -{EQ_MOST} to {EQ_MOST}")
        self.cancel_edit()
        self.set_band(i, db)

    def use_eq(self):
        if self.session:
            self.session.bands = self.eq_bands()
        if "eq" in self.tops:
            for i in range(len(EQ_BANDS)):
                self.draw_band(i)
            for name in ("eq on", "eq preset"):
                self.draw_button(name)

    def eq_menu(self):
        """The presets, below their button."""
        x, y, _, h, _ = self.places["eq preset"]
        self.menu, self.preset = tk.Menu(self.root, tearoff=0), tk.StringVar(self.root, self.eq_preset)
        for name, bands in EQ_PRESETS.items():
            self.menu.add_radiobutton(label=name, variable=self.preset, value=name,
                                      command=functools.partial(self.set_eq, bands))
        self.menu.tk_popup(self.root.winfo_x() + self.u(x), self.root.winfo_y() + self.u(y + h))

    def mute(self):
        """Silence playback, or go back to the volume before."""
        before = self.set["volume"]
        self.set_volume(0 if before else self.volume_before_mute)
        self.volume_before_mute = before or self.volume_before_mute

    def focus_find(self):
        if self.set["playlist"] and not self.shaded:
            self.find_box.focus_set()

    def main_menu(self, e):
        self.root.focus_force()
        if not self.recorder:
            refresh_devices()
        self.menu, self.mic = tk.Menu(self.root, tearoff=0), tk.StringVar(self.root, self.set["mic"])
        for name in ["", *microphones()]:
            self.menu.add_radiobutton(label=name or "Default microphone", variable=self.mic, value=name,
                                      command=self.pick_mic)
        self.menu.add_separator()
        self.keys, keys = tk.StringVar(self.root, self.set["hotkey"]), tk.Menu(self.menu, tearoff=0)
        for name in CHOICES["hotkey"]:
            keys.add_radiobutton(label=name.capitalize() if name == "off" else name, variable=self.keys, value=name,
                                 command=lambda: self.set_hotkey(self.keys.get()))
        self.menu.add_cascade(label="Record from any program", menu=keys)
        self.menu.add_command(label="Bookmark", accelerator="N", command=self.bookmark)
        self.menu.add_command(label="Equalizer", accelerator="E", command=self.toggle_eq)
        self.menu.add_command(label="Skins", accelerator="K", command=self.toggle_skins)
        self.menu.add_command(label="Always on top", accelerator="Ctrl+T", command=self.toggle_top)
        self.menu.tk_popup(e.x_root, e.y_root)

    def pick_mic(self):
        self.set["mic"] = self.mic.get()
        self.set_mic()

    def cycle(self, name):
        """Next value of a setting that has a few choices."""
        values = CHOICES[name]
        self.set[name] = values[(values.index(self.set[name]) + 1) % len(values)]
        self.list.repeat, self.list.sort = self.set["repeat"], self.set["sort"]
        if self.session:
            self.session.speed = self.set["speed"]
        if name == "sort":
            self.list.arrange()
            self.refilter()
        self.draw_frame()

    # ---- recording

    def set_mic(self, level=None, muted=None):
        """Change the microphone's level or mute in Windows; without arguments, only read them again."""
        self.mic_level.ask(self.set["mic"], level, muted)
        self.root.after(100, self.draw_live)

    def record(self):
        if self.recorder:
            return self.stop_recording()
        self.halt(wait=True)
        self.clipped = False
        self.recorder = Recorder(self.out, self.set["mic"])
        self.show()

    def set_hotkey(self, keys):
        """Listen for these keys in all programs."""
        self.set["hotkey"] = keys
        if self.hotkey:
            self.hotkey.stop()
        self.hotkey = Hotkey(keys) if keys != "off" else None
        if self.hotkey and not self.hotkey.works:
            self.hotkey = None
            self.say(f"Another program uses {keys}. Right-click to pick other keys")

    def watch_hotkey(self):
        if self.hotkey and self.hotkey.pressed:
            self.hotkey.pressed = 0
            self.show_window()
            self.record()
        self.watching = self.root.after(100, self.watch_hotkey)

    def show_window(self):
        """Come to the front to show what happened, without taking the keyboard from the other program."""
        user = ctypes.windll.user32
        front = user.GetForegroundWindow()
        user.ShowWindow(self.hwnd, 4 if user.IsIconic(self.hwnd) else 8)  # both mean: do not activate
        for place in (-1, -1 if self.set["on_top"] else -2):  # above everything, then back to normal
            user.SetWindowPos(self.hwnd, wintypes.HWND(place), 0, 0, 0, 0, 0x1 | 0x2 | 0x10)
        if front != self.hwnd == user.GetForegroundWindow():
            user.SetForegroundWindow(front)  # restoring a minimized window sometimes takes the keyboard anyway

    def stop_recording(self):
        recorder, self.recorder = self.recorder, None
        path = recorder.stop()
        if path and path.exists():
            self.add_file(path, recorder.seconds)
            self.show_cut()
        self.show()
        if recorder.error:
            self.say(("Recording stopped: " if path else "Cannot record: ") + recorder.error)
        else:
            self.say(f"Saved {path.name}" if path else "Nothing was recorded")

    def add_file(self, path, seconds):
        """List and select a file this program just made, if its folder is open."""
        if self.list.folder == path.parent:
            track = self.list.add(path, seconds)
            if track not in self.list.find(self.find_text.get()):
                self.find_text.set("")
            self.refilter(track)

    # ---- clips: mark a section, hear it repeat, save it as a new file

    def toggle_cut(self):
        self.set["cut"] = not self.set["cut"]
        self.cut.cursor = 0
        self.resize()
        if self.set["cut"] and not self.session:
            self.cut.show(self.selected)
        self.cut.load()
        self.draw_live()

    def show_cut(self):
        """The CUT panel follows the selection, except while something is playing or recording."""
        if self.set["cut"] and not self.session and not self.recorder:
            self.cut.show(self.selected)
            self.draw_live()

    def set_marks(self, start, end):
        self.cut.marks = [start, end]
        if self.session:
            self.session.loop = self.loop()
        self.draw_live()
        if "save clip" in self.places:
            self.draw_button("save clip")  # it lights up when there is something to save
        self.cut.draw()

    def loop(self):
        """The marked section in frames; an open end means the end of the file."""
        start, end = self.cut.marks
        if start is None and end is None:
            return None
        return round((start or 0) * RATE), sys.maxsize if end is None else round(end * RATE)

    def mark(self, which):
        if self.recorder or not self.session and not (self.set["cut"] and self.cut.track):
            return self.say("Locked while recording" if self.recorder else "Play a file first, then mark it")
        (start, end), now = self.cut.marks, self.cut.position
        self.cut.focus = now
        if which == 0:
            return self.set_marks(now, end if end is not None and end >= now + 0.01 else None)
        if now < (start or 0) + 0.01:
            return self.say("The end must come after the start")
        self.set_marks(start, now)
        self.cut.cursor = start or 0
        if self.session and not self.session.paused:
            self.seek(start or 0)  # let the section be heard

    def toggle_boost(self):
        self.set["boost"] = not self.set["boost"]
        self.say("Saved clips are " + ("made as loud as possible" if self.set["boost"] else "as loud as the original"))
        self.draw_button("boost")

    def save_clip(self, remove=False):
        if self.recorder or not self.cut.track or self.cut.marks == [None, None]:
            return self.say("Locked while recording" if self.recorder else "Mark a section first: I = start, O = end")
        results, (start, end), source, boost = queue.Queue(), self.cut.marks, self.cut.track.path, self.set["boost"]
        times = carry_over(self.bookmarks.of(source), start or 0, end, remove)

        def work():
            try:
                path = save_clip(source, start or 0, end, remove, boost)
                results.put((path, file_seconds(path)))
            except Exception as e:
                results.put((None, getattr(e, "strerror", None) or str(e)))

        threading.Thread(target=work).start()  # not a daemon: closing lets it finish
        self.say("Saving without the marked section" if remove else "Saving the clip")
        self.finish_clip(results, times)

    def finish_clip(self, results, times):
        if results.empty():
            return self.root.after(100, self.finish_clip, results, times)
        path, detail = results.get()
        if path:
            self.keep_bookmarks(path, times)
            self.add_file(path, detail)
        self.say(f"Saved {path.name}" if path else f"Not saved: {detail}")

    # ---- bookmarks

    def keep_bookmarks(self, path, times):
        try:
            self.bookmarks.put(path, times)
        except OSError as e:
            self.say(f"Bookmarks not saved: {e.strerror}")

    def bookmark(self):
        """Mark this moment; again in the same place takes it away. Works while recording."""
        path, now = self.recorder.path if self.recorder else None, 0
        if path:
            now = self.recorder.seconds
        elif not self.recorder and (self.session or self.set["cut"] and self.cut.track):
            path, now = self.cut.track.path, self.cut.position
        if not path:
            return self.say("Play or record something first")
        try:
            added = self.bookmarks.toggle(path, now, near=0.0 if self.recorder else 0.3)
        except OSError as e:
            return self.say(f"Bookmark not saved: {e.strerror}")
        self.say(f"Bookmark {len(self.bookmarks.of(path))} at {exact(now)[:-2]}" if added else "Bookmark removed")
        self.cut.draw()

    def go_bookmark(self, delta):
        if self.recorder or not self.session and not (self.set["cut"] and self.cut.track):
            return self.say("Locked while recording" if self.recorder else "Play a file first")
        now = self.cut.position
        slack = 1 if delta < 0 and self.live else 0.01  # while playing, back must get past the one just reached
        to = self.bookmarks.beside(self.cut.track.path, now + slack * delta, delta)
        if to is None:
            return self.say("No bookmark " + ("after this" if delta > 0 else "before this") + ". N adds one")
        self.cut.go(to)

    # ---- playback

    def play(self, track, at=0.0, paused=False, chosen=True):
        if self.recorder:
            return self.say("Locked while recording")
        if not track:
            return self.say("Nothing to play")
        self.halt()
        if chosen:
            self.failures = 0
            self.list.reshuffle(track)
        self.current = track
        self.cut.show(track)
        at = at or self.set["cut"] and self.cut.cursor or self.cut.marks[0] or 0
        self.session = Session(track.path, self.events, self.set["volume"], at, paused, self.loop(),
                               self.set["speed"], self.eq_bands())
        if track.seconds is None:
            self.scan_lengths()
        self.rows.draw()
        self.show()

    def halt(self, wait=False):
        if self.session:
            self.session.stop(wait)
            self.session = None

    def handle_events(self):
        while not self.events.empty():
            kind, session, _ = self.events.get()
            if session is not self.session:
                continue
            following = None
            if kind == "end" and session.played:
                self.failures, following = 0, self.list.step(self.current, 1, auto=True)
            elif kind == "device":
                self.say("Cannot play: no working speaker or headphones")
            else:
                self.failures += 1
                self.say(f"Skipped, cannot read: {session.path.name}")
                if self.failures < len(self.list.tracks):
                    following = self.list.step(self.current, 1)
            self.follow(following) if following else self.stop()

    def follow(self, track):
        """Move on to another track; the selection comes along if it was on the old one."""
        if self.selected in (self.current, None):
            self.select(track)
        self.cut.cursor = 0
        self.play(track, chosen=False)

    def play_key(self):
        if self.session and self.session.paused:
            return self.pause()
        shown = self.cut.track if self.set["cut"] else None  # the file in the CUT panel goes first
        self.play(self.current if self.session else shown or self.selected)

    def skip(self, delta):
        self.failures = 0
        track = self.list.step(self.current, delta)
        if track:
            self.follow(track)

    def pause(self):
        source = self.recorder or self.session
        if source:
            end = self.cut.marks[1]
            if source is self.session and source.paused and end and source.seconds > end - 0.005:
                self.seek(self.cut.marks[0] or 0)
            source.pause(not source.paused)
            self.show()

    def stop(self):
        if self.recorder:
            return self.stop_recording()
        self.halt()
        self.show()

    def seek(self, seconds):
        if self.session:
            total = self.current.seconds or 0
            self.session.seek(min(seconds, total - 0.2) if total > 0 else seconds)
            self.draw_live()

    def toggle_shuffle(self):
        self.set["shuffle"] = self.list.shuffle = not self.list.shuffle
        self.list.reshuffle(self.current)
        self.draw_frame()

    # ---- playlist panel

    @property
    def selected(self):
        return self.view[self.rows.chosen] if self.rows.chosen is not None else None

    def select(self, track):
        self.rows.choose(self.view.index(track) if track in self.view else None)

    def move_selection(self, delta):
        if self.view:
            i = self.view.index(self.selected) + delta if self.selected else 0
            self.select(self.view[max(0, min(len(self.view) - 1, i))])
            self.show_cut()

    def refilter(self, select=None):
        """Show the tracks that match the find box, keeping the selection if it is still listed."""
        self.cancel_edit()
        select = select or self.selected
        self.view = self.list.find(self.find_text.get())
        self.select(select if select in self.view else self.view[0] if self.view else None)

    def row_press(self, e):
        self.root.focus_force()
        if self.view:
            self.select(self.view[self.rows.nearest(e.y)])
            self.show_cut()

    def row_menu(self, e):
        self.row_press(e)
        track = self.selected
        if track:
            self.menu = tk.Menu(self.root, tearoff=0)
            for label, keys, command in (
                    ("Play", "Enter", lambda: self.play(track)), ("Rename", "F2", self.rename),
                    ("Delete", "Del", self.delete),
                    ("Show in Explorer", "", lambda: subprocess.Popen(f'explorer /select,"{track.path}"'))):
                self.menu.add_command(label=label, accelerator=keys, command=command)
            self.menu.tk_popup(e.x_root, e.y_root)

    def toggle_playlist(self):
        self.set["playlist"] = not self.set["playlist"]
        self.resize()

    def browse(self):
        folder = filedialog.askdirectory(parent=self.root, initialdir=self.list.folder, title="Folder to play from")
        if folder:
            self.find_text.set("")
            self.open_folder(Path(folder))

    def open_folder(self, folder):
        try:
            self.list.load(folder)
        except OSError as e:
            if folder != self.out:  # the recordings folder appears with the first recording
                self.say(f"Cannot open the folder: {e.strerror}")
        self.set["folder"] = "" if folder == self.out else str(folder)
        self.refilter()
        self.draw_frame()
        self.scan_lengths()

    def scan_lengths(self):
        """Read missing lengths in a background thread, the current track first."""
        self.scan.set()  # cancels the previous scan
        self.scan, results = threading.Event(), queue.Queue()
        todo = sorted((t for t in self.list.tracks if t.seconds is None), key=lambda t: t is not self.current)

        def work(cancelled):
            for track in todo:
                if not cancelled.is_set():
                    results.put((track, file_seconds(track.path)))

        self.scanner = threading.Thread(target=work, args=(self.scan,), daemon=True)
        self.scanner.start()
        self.collect_lengths(self.scanner, self.scan, results)

    def collect_lengths(self, scanner, cancelled, results):
        running, changed = scanner.is_alive(), not results.empty()
        while not results.empty():
            track, track.seconds = results.get()
        if changed:
            self.rows.draw()
            self.draw_live()
            self.cut.draw()
        if running and not cancelled.is_set():
            self.root.after(150, self.collect_lengths, scanner, cancelled, results)

    # ---- rename and delete

    def busy(self, track):
        """True, with a message, for the file being recorded."""
        if self.recorder and track.path == self.recorder.path:
            self.say("That file is being recorded")
            return True

    def release_file(self, track):
        """Let go of a file so Windows allows changing it. Returns (position, paused) if it was playing."""
        self.scan.set()
        self.scanner.join(3)
        if self.cut.track is track:
            self.cut.unload()
        if self.session and self.current is track:
            playing = self.session.seconds, self.session.paused
            self.halt(wait=True)
            return playing
        for thread in threading.enumerate():
            if isinstance(thread, Session) and thread.quit:
                thread.join(5)  # stopped a moment ago and still closing its file

    def rename(self):
        track = self.selected
        if not track or self.edit or self.busy(track):
            return
        self.select(track)  # scrolls to it
        box = tk.Entry(self.rows.c, bg="#e9f5ec", fg="#000000", bd=0, font=self.row_font)
        box.insert(0, track.path.stem)
        box.select_range(0, "end")
        box.icursor("end")
        self.rows.place(box, self.view.index(track))
        box.bind("<Return>", lambda e: self.finish_rename(track))
        for event in ("<Escape>", "<FocusOut>", "<MouseWheel>"):
            box.bind(event, lambda e: self.cancel_edit())
        self.edit = box
        box.focus_set()

    def cancel_edit(self):
        if self.edit:
            box, self.edit = self.edit, None
            box.destroy()
            self.root.focus_set()

    def finish_rename(self, track):
        playing = self.release_file(track)
        try:
            times, old = self.bookmarks.of(track.path), track.path
            track.path = rename_file(old, self.edit.get())
            self.keep_bookmarks(old, [])
            self.keep_bookmarks(track.path, times)
            self.cancel_edit()
            self.list.arrange()
            self.refilter(track)
        except ValueError as e:
            self.say(str(e))
        if playing:
            self.play(track, *playing, chosen=False)
        if self.cut.track is track:
            self.cut.load()
        self.scan_lengths()
        self.draw_live()

    def delete(self):
        track = self.selected
        if not track or self.busy(track) or not messagebox.askyesno(
                "Recorder", f"Move this file to the Recycle Bin?\n\n{track.path.name}", parent=self.root):
            return
        playing, i = self.release_file(track), self.view.index(track)
        if recycle(track.path):
            self.keep_bookmarks(track.path, [])
            if self.current is track:
                self.current = None
            if self.cut.track is track:
                self.cut.show(None)
            self.list.remove(track)
            self.refilter((self.view[i + 1:i + 2] or self.view[i - 1:i] or [None])[0])
            self.show()
        else:
            self.say(f"Could not delete {track.path.name}")
            if playing:
                self.play(track, *playing, chosen=False)
            self.cut.load()
        self.scan_lengths()


def main():
    ctypes.windll.shell32.SetCurrentProcessExplicitAppUserModelID("Workstation.Recorder")  # own taskbar icon
    ctypes.windll.shcore.SetProcessDpiAwareness(1)  # sharp on high-DPI screens
    root = tk.Tk()
    if tk.TkVersion < 9:  # the first version that can draw SVG
        root.withdraw()
        return messagebox.showerror("Recorder", "This needs a newer Python, one that comes with Tk 9. Install it from "
                                                "python.org, delete the venv folder and run install.ps1 again.")
    App(root, recordings_dir(), Path(os.environ.get("APPDATA", Path.home())) / "Workstation" / "recorder.json")
    root.mainloop()
    if any(isinstance(t, AudioThread) for t in threading.enumerate()):
        os._exit(0)  # stuck inside Windows; everything is saved, and a normal exit would wait for it forever


if __name__ == "__main__":
    main()
