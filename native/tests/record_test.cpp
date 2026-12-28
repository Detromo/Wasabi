// run.ps1: fast links aac flac_write level miniaudio opus
// The recording options: stereo, 48 kHz and "what is playing". Usage: record_test.exe <temp folder> <samples folder>
// It includes audio.cpp and feeds Tape by hand, or runs its loop with a stand-in for the device and the clock. No
// Recorder, Player or MicLevel is made and Tape::open is never the real one, so no sound device is opened.
#include "../src/audio.cpp"
// aac.cpp once more, for Media Foundation's reader (Apple Lossless, files in pieces) and what it is told about a file.
// In a namespace of its own, as some names are in audio.cpp too. What it includes comes first, to stay outside.
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <atomic>
namespace aac {
#include "../src/aac.cpp"
}
#include <winioctl.h>
#include <functional>
#include <string>
#include <vector>
#include "audio_check.h"
// From flac_write.h, which cannot be included here: its core.h has a Track of its own
Str flac_from_wav(const Str& wav, Str& error, const volatile bool* quit = nullptr);

struct Format {
    int channels, rate;
    const char* what;
};
static const Format FORMATS[] = {{1, 44100, "44.1 kHz mono"}, {2, 44100, "44.1 kHz stereo"}, {1, 48000, "48 kHz mono"}, {2, 48000, "48 kHz stereo"}};

static void expect(bool ok, const char* what, const char* expected, int line) {
    char text[250];
    snprintf(text, sizeof text, "%s: %s", what, expected);
    that(ok, text, __FILE__, line);
}

static short heard(long long i) { return short(i * 31 % 65521 - 32760); }  // every sample tells its place

static std::vector<short> heard_from(long long from, size_t n) {
    std::vector<short> out(n);
    for (size_t i = 0; i < n; i++) out[i] = heard(from + static_cast<long long>(i));
    return out;
}

// The only WAV header this program may write, built by hand
static std::string plain_wav(const Format& f, const std::vector<short>& samples) {
    return wav(1, f.channels, f.rate, 16, bytes(samples));
}

static Str folder_for(const wchar_t* name) {
    Str folder = dir + L"\\" + name;
    CreateDirectoryW(folder.c_str(), nullptr);
    return folder;
}

static Tape* tape(const Str& folder, const Format& f) {
    Tape* t = new Tape;
    t->window = nullptr, t->folder = folder, t->channels = f.channels, t->rate = f.rate;
    return t;
}

static long long size_of(const Str& path) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d);
    return static_cast<long long>(d.nFileSizeHigh) << 32 | d.nFileSizeLow;
}

// ---------------------------------------------------------------- every format

static void formats() {
    for (const Format& f : FORMATS) {
        Tape* t = tape(folder_for((L"format " + std::to_wstring(f.channels) + L" " + std::to_wstring(f.rate)).c_str()), f);
        long long frames = 0;
        bool taken = true, whole = true;
        int most_lost = 0, saves = 0;
        for (int i = 0; frames < 2 * f.rate; i++) {
            int n = 441 + i % 7 * 100;
            std::vector<short> packet = heard_from(frames * f.channels, size_t(n) * f.channels);
            taken &= t->take(packet.data(), n);
            frames += n;
            std::string disk = get(t->path);  // what a crash at this moment would leave
            long long kept = disk.size() < 44 ? 0 : static_cast<long long>(disk.size() - 44) / (2 * f.channels);
            most_lost = std::max(most_lost, int(frames - kept));
            if (disk.empty()) continue;
            whole &= disk == plain_wav(f, heard_from(0, size_t(kept) * f.channels));
            saves += t->waiting.empty();
        }
        expect(taken, f.what, "every packet to be taken", __LINE__);
        expect(saves >= 7 && whole, f.what, "a valid file with the right header and samples after every save", __LINE__);
        expect(most_lost < f.rate / 4, f.what, "a crash to lose less than a quarter of a second", __LINE__);
        expect(t->frames == frames, f.what, "the length to be counted in frames", __LINE__);
        expect(t->take(nullptr, f.rate) && t->save(), f.what, "silence to be taken", __LINE__);
        std::vector<short> all = heard_from(0, size_t(frames) * f.channels);
        all.resize(all.size() + size_t(f.rate) * f.channels, 0);
        Str path = t->path;
        t->file.close();
        t->release();
        expect(get(path) == plain_wav(f, all), f.what, "the finished file to hold every sample, silence as zeros", __LINE__);
        auto file = Decoder::open(path, f.channels, f.rate);
        expect(file && file->source_channels() == f.channels, f.what, "the program's reader to see the channels", __LINE__);
        expect(fabs(file_seconds(path) - double(all.size() / f.channels) / f.rate) < 0.001, f.what, "the right length", __LINE__);
        Str error, flac = flac_from_wav(path, error);
        expect(!flac.empty() && error.empty() && !exists(path), f.what, "the FLAC step to take the recording as it is", __LINE__);
    }

    // The display gets a mono mix, the level meter the louder side
    Tape* t = tape(folder_for(L"mix"), FORMATS[1]);
    std::vector<short> packet;
    for (int i = 0; i < 100; i++) packet.push_back(1000), packet.push_back(-3000);
    t->take(packet.data(), 100);
    CHECK(t->recent[0] == -1000 && t->recent[99] == -1000 && t->recent[100] == 0, "the display to get the mix of both sides");
    CHECK(t->peak == 3000, "the peak to be that of the louder side");
    t->release();
}

// A tape with the test's own clock, whose header and flush can be made to fail
struct Clocked : Tape {
    long long clock = 100 * Quiet::SECOND;
    int header_fails = 0;             // how many more times the header cannot be written
    std::function<DWORD()> flushes;   // Windows' error for a flush; 0 or unset: the real one
    ULONGLONG ms = 0;                 // how long the device has been given: moves only as the loop waits
    int removals = 0, unlocked = 0;   // files removed; how many of those with the lock free
    int unnamed = 0;                  // and how many with the path already taken back
    int rests = 0;                    // waits before a device that does not work is opened again
    long long now() override { return clock; }
    ULONGLONG uptime() override { return ms; }
    void nap(DWORD time) override { ms += time, rests += time == 300; }  // no test waits
    bool out_of_patience(ULONGLONG until) override { return ms > until; }
    bool remove_file(const Str& name) override {
        removals++, unnamed += path.empty();
        if (TryAcquireSRWLockExclusive(&lock)) unlocked++, ReleaseSRWLockExclusive(&lock);
        return Tape::remove_file(name);
    }
    bool write_header() override {
        if (header_fails) return header_fails--, SetLastError(ERROR_WRITE_FAULT), false;
        return Tape::write_header();
    }
    bool flush() override {
        const DWORD reason = flushes ? flushes() : 0;
        return reason ? (SetLastError(reason), false) : Tape::flush();
    }
};

static Clocked* clocked(const Str& folder, const Format& f) {
    Clocked* t = new Clocked;
    t->window = nullptr, t->folder = folder, t->channels = f.channels, t->rate = f.rate;
    return t;
}

struct Lock {  // part of a file cannot be written while this lives
    HANDLE file;
    DWORD from, size;
    bool ok;
    Lock(const Str& path, DWORD f, DWORD n) : from(f), size(n) {
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        ok = file != INVALID_HANDLE_VALUE && LockFile(file, from, 0, size, 0);
    }
    void open() {
        if (ok) UnlockFile(file, from, 0, size, 0), ok = false;
    }
    ~Lock() {
        open();
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

static void failed_saves() {
    constexpr long long SEC = Quiet::SECOND;
    for (const Format& f : FORMATS) {
        const int quarter = f.rate / 4;
        const std::vector<short> packet = heard_from(0, size_t(quarter) * f.channels);
        std::vector<short> twice = packet;
        twice.insert(twice.end(), packet.begin(), packet.end());
        const Str folder = folder_for((L"failed " + std::to_wstring(f.channels) + L" " + std::to_wstring(f.rate)).c_str());
        for (int locked : {0, 1}) {  // the header cannot be written; the samples cannot be written
            for (int lasts : {0, 1}) {
                Clocked* t = clocked(folder, f);
                expect(t->take(packet.data(), quarter), f.what, "the first save to succeed", __LINE__);
                const std::string before = get(t->path);
                Lock part(t->path, locked ? DWORD(before.size()) + 100 : 0, locked ? 1 << 20 : 44);
                expect(part.ok, f.what, "the test to be able to lock a part", __LINE__);
                expect(t->take(packet.data(), quarter) && t->failing, f.what, "a failure of a moment not to end the recording", __LINE__);
                expect(size_of(t->path) == static_cast<long long>(before.size()) && t->waiting == packet, f.what, "the file left as long as it was and the sound kept", __LINE__);
                t->clock += SEC;
                expect(t->save() && t->waiting == packet, f.what, "it to be tried for a second and more", __LINE__);
                if (lasts) {
                    t->clock += SEC;
                    SetLastError(0);
                    const bool saved = t->save();
                    const DWORD why = GetLastError();
                    expect(!saved && why == ERROR_LOCK_VIOLATION, f.what, "a lasting failure and Windows' reason to be reported", __LINE__);
                    part.open();
                    expect(get(t->path) == before, f.what, "the file left exactly as after the last good save", __LINE__);
                } else {
                    part.open();
                    expect(t->save() && !t->failing && t->waiting.empty(), f.what, "the next try to succeed", __LINE__);
                    expect(get(t->path) == plain_wav(f, twice), f.what, "nothing to be lost by a passing failure", __LINE__);
                }
                t->release();
            }
        }

        // The samples are written and only the header fails, once: tried again at once, with the new size
        Clocked* t = clocked(folder, f);
        t->take(packet.data(), quarter);
        t->header_fails = 1;
        expect(t->take(packet.data(), quarter) && t->waiting.empty() && !t->failing && get(t->path) == plain_wav(f, twice), f.what,
               "a header that fails once to be written again, keeping the samples", __LINE__);
        t->release();

        // The very first save cannot write the header
        for (int lasts : {0, 1}) {
            t = clocked(folder, f);
            expect(t->create(), f.what, "the file to be created", __LINE__);
            Lock header(t->path, 0, 44);
            expect(header.ok && t->take(packet.data(), quarter), f.what, "a first save to be tried again", __LINE__);
            expect(size_of(t->path) == 44, f.what, "nothing but the header to be there meanwhile", __LINE__);
            if (lasts) {
                t->clock += 2 * SEC;
                expect(!t->save(), f.what, "a lasting failure to be reported", __LINE__);
                header.open();
                expect(get(t->path) == plain_wav(f, {}), f.what, "a lasting failure to leave a whole file", __LINE__);
            } else {
                header.open();
                expect(t->save() && get(t->path) == plain_wav(f, packet), f.what, "the sound to be saved once it can be", __LINE__);
            }
            t->release();
        }
    }

    // At the end there is no later call: it goes on trying by itself, and gives up
    Clocked* t = clocked(folder_for(L"at the end"), FORMATS[0]);
    const std::vector<short> little = heard_from(0, 100);
    t->take(little.data(), 100);
    t->header_fails = 6;
    CHECK(t->save_all() && get(t->path) == plain_wav(FORMATS[0], little), "the last save to be tried until it works");
    t->take(little.data(), 100);
    t->header_fails = 1000;
    SetLastError(0);
    CHECK(!t->save_all() && GetLastError() == ERROR_WRITE_FAULT && get(t->path) == plain_wav(FORMATS[0], little),
          "the last save to give up with the reason, leaving a whole file");
    t->release();

    // Which speaker may be taken when the recording is opened again
    t = clocked(dir, FORMATS[1]);
    t->follows = false;
    CHECK(t->stand_in(), "the default to stand in at the start for a speaker that is not there");
    t->opened = L"the named one";
    CHECK(!t->stand_in(), "only the named speaker to be opened again");
    t->follows = true;
    CHECK(t->stand_in(), "the new default to be taken when the default was recorded");
    t->release();
}

// Past 2 GB and at the size limit of WAV. The file is sparse, so the gigabytes take no room.
static void large_files() {
    const Str folder = folder_for(L"large");
    for (const Format& f : FORMATS) {
        const int quarter = f.rate / 4;
        const unsigned block = unsigned(quarter * f.channels) * 2;
        std::vector<short> packet = heard_from(0, size_t(quarter) * f.channels);
        Tape* t = tape(folder, f);
        t->take(packet.data(), quarter);
        DWORD got;
        if (!DeviceIoControl(t->file.file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &got, nullptr)) {
            not_checked("WAV files past 2 GB");
            t->release();
            return;
        }
        auto header = [&] {  // every field, against the size on disk
            const std::string h = [&] {
                HANDLE in = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                std::string d(44, 0);
                DWORD n = 0;
                ReadFile(in, d.data(), 44, &n, nullptr);
                CloseHandle(in);
                return d;
            }();
            const long long size = size_of(t->path);
            return number(h, 4, 4) == size - 8 && number(h, 40, 4) == size - 44 && number(h, 22, 2) == unsigned(f.channels) &&
                   number(h, 24, 4) == unsigned(f.rate) && number(h, 28, 4) == unsigned(f.rate * f.channels * 2) &&
                   (size - 44) % (2 * f.channels) == 0 && h.compare(0, 4, "RIFF") == 0 && h.compare(36, 4, "data") == 0;
        };
        t->file.bytes = (0x80000000u - block / 2) / 4 * 4;  // the next save goes over the 2 GB line
        expect(t->take(packet.data(), quarter) && header() && size_of(t->path) > 0x80000000ll, f.what, "a valid header past 2 GB", __LINE__);
        const unsigned limit = 0xffffff00u - 44;
        t->file.bytes = (limit - block) / 4 * 4;  // room for exactly one more save
        expect(t->take(packet.data(), quarter) && header(), f.what, "a valid header just under the limit", __LINE__);
        const long long size = size_of(t->path);
        SetLastError(0);
        const bool wrote = t->take(packet.data(), quarter);
        const DWORD why = GetLastError();
        expect(!wrote && why == ERROR_FILE_TOO_LARGE, f.what, "the size limit to end the recording with a reason", __LINE__);
        expect(header() && size_of(t->path) == size, f.what, "the file at the limit to stay whole", __LINE__);
        const Str path = t->path;
        t->release();
        DeleteFileW(path.c_str());
    }
}

// ---------------------------------------------------------------- silence, counted by the clock

constexpr long long SECOND = Quiet::SECOND;

static void silence_filling() {
    Quiet q{48000};
    q.start(1000 * SECOND);
    CHECK(q.missing(1000 * SECOND) == 0 && q.missing(999 * SECOND) == 0, "nothing to be missing at the start or before it");
    CHECK(q.missing(1000 * SECOND + SECOND / 200) == 0, "a gap of 5 ms between packets to be left alone");
    CHECK(q.missing(1001 * SECOND) == 48000 && q.missing(1001 * SECOND) == 0, "a second of quiet to be filled once");
    CHECK(q.missing(1001 * SECOND + SECOND / 200) == 240, "a gap that has begun to be filled to the frame");
    q.start(0);
    CHECK(q.missing(3600 * SECOND) == 0 && q.end() == 3600 * SECOND, "an hour at once (sleep) not to be filled, only passed over");

    // Hours of it: sound and pauses in turn. The stamps wobble by 1 ms and the speaker's clock is 100 parts in a
    // million off, both ways. Every pause must be as long as it was, whatever the sound before it did.
    for (double skew : {1.0001, 0.9999}) {
        for (int rate : {44100, 48000}) {
            Quiet quiet{rate};
            long long at = 5 * SECOND, filled = 0, inside_sound = 0, worst = 0, pauses = 0;
            quiet.start(at);
            unsigned seed = 1;
            auto luck = [&](int below) { return seed = seed * 1103515245 + 12345, int((seed >> 8) % unsigned(below)); };
            const int packet = rate / 100;
            const long long length = static_cast<long long>(packet * double(SECOND) / rate * skew);
            for (int turn = 0; turn < 600; turn++) {
                const long long silent = (20 + luck(20000)) * (SECOND / 1000);  // 20 ms to 20 s
                const long long sound_ended = at;
                for (long long now = at + SECOND / 20; now < at + silent; now += SECOND / 20)
                    pauses += quiet.missing(now - SECOND / 5);  // as the recorder asks while nothing comes
                at += silent;
                pauses += quiet.missing(at);
                const long long exact = (at - sound_ended) * rate / SECOND;
                // pauses counts whole gaps; the first 1 ms of each may be the wobble of the last stamp
                worst = std::max(worst, llabs(pauses - exact));
                filled += pauses, pauses = 0;
                quiet.heard(at, packet);
                at += length;
                // Some stretches go on for 10 minutes without a pause, long enough for the speaker's clock to matter
                for (int i = 1, count = turn % 200 == 5 ? 60000 : 100 + luck(1000); i < count; i++) {
                    const long long stamp = at + (luck(21) - 10) * (SECOND / 10000);
                    inside_sound += quiet.missing(stamp);
                    quiet.heard(stamp, packet);
                    at += length;
                }
            }
            const char* what = rate == 44100 ? "silence at 44.1 kHz" : "silence at 48 kHz";
            expect(at > 2 * 3600 * SECOND && filled > 3600ll * rate, what, "the trial to cover hours", __LINE__);
            expect(inside_sound == 0, what, "no silence to be put into sound that goes on", __LINE__);
            expect(worst <= rate * 3 / 2000, what, "every pause to be its own length to within 1.5 ms, with no drift", __LINE__);
        }
    }
}

// What whole frames leave over of each pause is carried on, so that hundreds of pauses lose nothing
static void silence_adds_up() {
    for (int rate : {44100, 48000}) {
        Quiet q{rate};
        long long at = 0, filled = 0, quiet = 0;
        q.start(at);
        for (int i = 0; i < 600; i++) {
            const long long pause = SECOND / 2 + 12345 + i * 37;  // no whole number of frames
            filled += q.missing(at + pause / 2);
            at += pause, quiet += pause;
            filled += q.missing(at);
            q.heard(at, rate / 100);
            at += SECOND / 100;
        }
        const long long exact = quiet * rate / SECOND;
        expect(llabs(filled - exact) <= 1, rate == 44100 ? "44.1 kHz" : "48 kHz", "600 pauses to be as long together as they were", __LINE__);
    }
}

// ---------------------------------------------------------------- the recording loop, with a stand-in device

struct Packet {
    long long stamp;
    std::vector<short> data;
    DWORD flags = 0;
};
struct Turn {  // what one look at the device brings
    std::function<void()> before;
    std::vector<Packet> packets;
    HRESULT result = S_OK;
};

struct FakeCapture final : IAudioCaptureClient {
    std::vector<Turn> turns;
    size_t turn = 0, packet = 0;
    bool fresh = true;
    int channels = 2;
    std::function<void()> done;
    HRESULT after = S_OK;  // what every look gives once the script is over
    ULONG __stdcall AddRef() override { return 1; }
    ULONG __stdcall Release() override { return 1; }
    HRESULT __stdcall QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    HRESULT __stdcall GetNextPacketSize(UINT32* n) override {
        *n = 0;
        if (turn >= turns.size()) return done(), after;
        Turn& t = turns[turn];
        if (fresh && t.before) t.before();
        fresh = false;
        if (packet < t.packets.size()) return *n = UINT32(t.packets[packet].data.size() / channels), S_OK;
        const HRESULT r = t.result;
        turn++, packet = 0, fresh = true;
        return r;
    }
    HRESULT __stdcall GetBuffer(BYTE** data, UINT32* n, DWORD* flags, UINT64*, UINT64* stamp) override {
        Packet& p = turns[turn].packets[packet];
        *data = reinterpret_cast<BYTE*>(p.data.data()), *n = UINT32(p.data.size() / channels), *flags = p.flags;
        if (stamp) *stamp = UINT64(p.stamp);
        return S_OK;
    }
    HRESULT __stdcall ReleaseBuffer(UINT32) override { packet++; return S_OK; }
};

struct FakeClient final : IAudioClient {
    bool stopped = false;
    ULONG __stdcall AddRef() override { return 1; }
    ULONG __stdcall Release() override { return 1; }
    HRESULT __stdcall QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    HRESULT __stdcall Stop() override { stopped = true; return S_OK; }
    HRESULT __stdcall Initialize(AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID) override { return E_NOTIMPL; }
    HRESULT __stdcall GetBufferSize(UINT32*) override { return E_NOTIMPL; }
    HRESULT __stdcall GetStreamLatency(REFERENCE_TIME*) override { return E_NOTIMPL; }
    HRESULT __stdcall GetCurrentPadding(UINT32*) override { return E_NOTIMPL; }
    HRESULT __stdcall IsFormatSupported(AUDCLNT_SHAREMODE, const WAVEFORMATEX*, WAVEFORMATEX**) override { return E_NOTIMPL; }
    HRESULT __stdcall GetMixFormat(WAVEFORMATEX**) override { return E_NOTIMPL; }
    HRESULT __stdcall GetDevicePeriod(REFERENCE_TIME*, REFERENCE_TIME*) override { return E_NOTIMPL; }
    HRESULT __stdcall Start() override { return E_NOTIMPL; }
    HRESULT __stdcall SetEventHandle(HANDLE) override { return E_NOTIMPL; }
    HRESULT __stdcall Reset() override { return E_NOTIMPL; }
    HRESULT __stdcall GetService(REFIID, void**) override { return E_NOTIMPL; }
};

struct FakeTape final : Clocked {
    FakeClient client_;
    FakeCapture capture_;
    int opens = 0;
    int refuse = 0;  // how often opening it again fails
    bool other_default = false;
    HANDLE opening = nullptr, go_on = nullptr;  // set: opening it again hangs until go_on
    int waits = 0;                              // of shut() for the file
    Str hang_error;                             // an error that is there already while it hangs
    ULONGLONG open_takes = 0;                   // ms
    bool absent = false;                        // it cannot be opened at all
    bool open(Com<IAudioClient>& client, Com<IAudioCaptureClient>& capture) override {
        ms += open_takes;
        if (absent) return opens++, false;
        if (opens++) {
            if (opening) {
                if (!hang_error.empty()) error = hang_error;
                SetEvent(opening);
                WaitForSingleObject(go_on, 10000);
                header_fails = 0;  // the disk works again
                return false;
            }
            if (refuse) return refuse--, false;
            other_default = false;
        }
        client.p = &client_, capture.p = &capture_;
        return true;
    }
    bool moved() override { return other_default; }
    bool done_within(DWORD time) override {
        if (!opening) return Tape::done_within(time);
        if (!waits++) return false;  // shut() looks once at what it may close, then the device answers
        SetEvent(go_on);
        return Tape::done_within(10000);
    }
};

static FakeTape* fake(const wchar_t* name, const Format& f, bool playing) {
    FakeTape* t = new FakeTape;
    t->window = nullptr, t->folder = folder_for(name), t->channels = f.channels, t->rate = f.rate, t->playing = playing;
    t->capture_.channels = f.channels;
    t->capture_.done = [t] { t->quit = true; };  // the script is over: the user presses stop
    return t;
}

static const long long T = 100 * SECOND;  // when the stand-in's clock starts
static long long at_ms(int ms) { return T + ms * (SECOND / 1000); }

static std::vector<short> quiet_for(const Format& f, int ms) { return std::vector<short>(size_t(f.rate / 1000.0 * ms + .5) * f.channels, 0); }
static void add(std::vector<short>& to, const std::vector<short>& more) { to.insert(to.end(), more.begin(), more.end()); }

static std::string run_and_read(FakeTape* t) {
    Watch watch("the recording loop");
    t->run();
    return t->path.empty() ? std::string() : get(t->path);
}

static void playing_loop() {
    for (const Format& f : {FORMATS[1], FORMATS[3]}) {
        // Sound, quiet, sound, quiet, stop. The file must be as long as that took, with each sound at its own time.
        FakeTape* t = fake(f.rate == 48000 ? L"loop 48" : L"loop 44", f, true);
        const std::vector<short> a = heard_from(0, size_t(f.rate / 10) * 2), b = heard_from(777, size_t(f.rate / 10) * 2);
        auto at = [t](int ms) { return [t, ms] { t->clock = at_ms(ms); }; };
        t->capture_.turns = {{at(100), {{at_ms(0), a}}}, {at(1500), {}}, {at(3100), {}}, {at(3600), {{at_ms(3500), b}}}, {at(5600), {}}};
        std::vector<short> expected = a;
        add(expected, quiet_for(f, 3400));
        add(expected, b);
        add(expected, quiet_for(f, 2000));
        const std::string disk = run_and_read(t);
        expect(disk == plain_wav(f, expected), f.what, "quiet filled by the clock, each sound at its own time", __LINE__);
        expect(t->error.empty() && t->client_.stopped && t->id.empty(), f.what, "a clean stop, and no microphone named", __LINE__);
        t->release();
    }

    const Format f = FORMATS[1];
    const std::vector<short> a = heard_from(0, 8820), b = heard_from(5, 8820);

    // Quiet from the first moment: a recording all the same
    FakeTape* t = fake(L"only quiet", f, true);
    t->capture_.turns = {{[t] { t->clock = at_ms(2000); }, {}}};
    CHECK(run_and_read(t) == plain_wav(f, quiet_for(f, 2000)), "two quiet seconds to be recorded as two seconds of silence");
    t->release();

    // A pause is left out, and so is what came during it
    t = fake(L"pause", f, true);
    t->capture_.turns = {
        {[t] { t->clock = at_ms(100); }, {{at_ms(0), a}}},
        {[t] { t->clock = at_ms(1000), t->paused = true; }, {}},
        {[t] { t->clock = at_ms(4000); }, {{at_ms(3000), heard_from(9, 8820)}}},
        {[t] { t->clock = at_ms(9000); }, {}},
        {[t] { t->clock = at_ms(9100), t->paused = false; }, {}},
        {[t] { t->clock = at_ms(9600); }, {{at_ms(9500), b}}},
    };
    // Quiet up to the pause, then from the turn that ends it: that one still counted as paused
    std::string disk = run_and_read(t);
    std::vector<short> after = a;
    add(after, quiet_for(f, 900));
    add(after, quiet_for(f, 400));
    add(after, b);
    CHECK(disk == plain_wav(f, after), "a pause to be left out, with the quiet before and after it kept");
    t->release();

    // The speaker goes away, or Windows makes another one its default: it is opened again and the recording goes on
    const char* notes = "a note that the speaker changed";
    for (int how : {0, 1, 2}) {  // removed; another default; removed and back only at the third try
        t = fake(how == 1 ? L"moved" : how ? L"away" : L"removed", f, true);
        t->capture_.turns = {{[t] { t->clock = at_ms(100); }, {{at_ms(0), a}}}};
        if (how == 1) t->capture_.turns.push_back({[t] { t->clock = at_ms(1200), t->other_default = true; }, {}});
        else t->capture_.turns.push_back({[t] { t->clock = at_ms(4000); }, {}, AUDCLNT_E_DEVICE_INVALIDATED});
        t->capture_.turns.push_back({[t] { t->clock = at_ms(5000); }, {{at_ms(4900), b}}});
        t->refuse = how == 2 ? 2 : 0;
        const std::string disk = run_and_read(t);
        // The gap itself is left out, as for a microphone; quiet after the opening is counted again
        std::vector<short> expected = a;
        if (how == 1) add(expected, quiet_for(f, 900)), add(expected, quiet_for(f, 3700));  // opened at 1200, sound at 4900
        else add(expected, quiet_for(f, 900));
        add(expected, b);
        CHECK(disk == plain_wav(f, expected), "the recording to go on in the same file and format");
        that(t->error.empty() && t->note == L"The speaker changed or dropped out; still recording", notes, __FILE__, __LINE__);
        CHECK(t->opens == (how == 2 ? 4 : 2), "it to be opened again until it works");
        t->release();
    }

    // It does not come back: after 10 s the recording ends, saved
    t = fake(L"gone", f, true);
    ULONGLONG lost = 0;
    t->capture_.turns = {{[t] { t->clock = at_ms(100); }, {{at_ms(0), a}}}, {[t, &lost] { lost = t->ms; }, {}, AUDCLNT_E_DEVICE_INVALIDATED}};
    t->refuse = 1000000;
    const std::string kept = run_and_read(t);
    CHECK(t->error == L"the speaker stopped responding" && t->ms - lost >= 10000 && t->ms - lost < 12000, "a clear error after 10 s of trying");
    CHECK(kept == plain_wav(f, a) && t->opens > 3, "what was recorded until then to be saved");
    t->release();
}

// Packets that arrive late, with stamps from before
static void late_and_odd_packets() {
    const Format f = FORMATS[1];
    const std::vector<short> tenth = heard_from(3, 8820);
    FakeTape* t = fake(L"late", f, true);
    std::vector<short> expected;
    for (int k = 0; k < 20; k++) {
        t->capture_.turns.push_back({[t, k] { t->clock = at_ms(100 * k + 400); }, {{at_ms(100 * k), tenth}}});
        add(expected, tenth);
    }
    t->capture_.turns.push_back({[t] { t->clock = at_ms(2450); }, {}});  // 150 ms without one, then stop
    CHECK(run_and_read(t) == plain_wav(f, expected), "no silence to be added to sound that arrives 300 ms late");
    t->release();

    for (int pause : {0, 1}) {
        t = fake(pause ? L"pause at once" : L"stop at once", f, true);
        t->capture_.turns = {{[t] { t->clock = at_ms(100); }, {{at_ms(0), tenth}}},
                             {[t, pause] { t->clock = at_ms(115), t->paused = pause != 0; }, {}}};
        CHECK(run_and_read(t) == plain_wav(f, tenth), "nothing to be added by stopping or pausing during sound");
        t->release();
    }

    // A packet whose stamp Windows calls wrong follows the one before it
    t = fake(L"bad stamp", f, true);
    t->capture_.turns = {{[t] { t->clock = at_ms(100); }, {{at_ms(0), tenth}}},
                         {[t] { t->clock = at_ms(200); }, {{at_ms(190), tenth, AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR}}},
                         {[t] { t->clock = at_ms(350); }, {{at_ms(250), tenth}}}};
    expected = tenth;
    add(expected, tenth);
    add(expected, quiet_for(f, 50));
    add(expected, tenth);
    CHECK(run_and_read(t) == plain_wav(f, expected), "a stamp marked as wrong to be passed over");
    t->release();

    // One stamp far ahead, not marked, and then quiet: the quiet is still recorded
    t = fake(L"future stamp", f, true);
    t->capture_.turns = {{[t] { t->clock = at_ms(100); }, {{at_ms(0), tenth}}},
                         {[t] { t->clock = at_ms(200); }, {{at_ms(60000), tenth}}},
                         {[t] { t->clock = at_ms(9000); }, {}}};
    expected = tenth;
    add(expected, tenth);
    add(expected, quiet_for(f, 8800));
    CHECK(run_and_read(t) == plain_wav(f, expected), "a stamp from the future not to hide the quiet after it");
    t->release();
}

static void save_failures() {
    const Format f = FORMATS[0];
    const std::vector<short> a = heard_from(0, 44100 / 2), b = heard_from(3, 1000), c = heard_from(9, 44100 / 2);
    std::vector<short> all = a;
    add(all, b);
    add(all, c);
    auto at = [](FakeTape* t, int ms) { return [t, ms] { t->clock = at_ms(ms); }; };

    // The save every 5 seconds fails for good: in writing, or in making sure it is on the disk (nothing waits then)
    for (int flush : {0, 1}) {
        FakeTape* t = fake(flush ? L"flush" : L"sync", f, false);
        t->capture_.turns = {
            {nullptr, {{at_ms(0), a}}},  // saved at once
            {[t] {
                 CloseHandle(t->file.file);  // from now on every write fails: the handle can only read
                 t->file.file = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
                 t->clock = at_ms(6000);
             },
             flush ? std::vector<Packet>() : std::vector<Packet>{{at_ms(100), b}}},
            {at(t, 7000), {}},
            {at(t, 8000), {}},
            {nullptr, {{at_ms(200), b}}},  // must not be asked for any more
        };
        const std::string disk = run_and_read(t);
        const char* what = flush ? "a lasting failed flush" : "a lasting failed save";
        expect(t->error == system_text(ERROR_ACCESS_DENIED), what, "an error with Windows' reason", __LINE__);
        expect(t->capture_.turn == 4, what, "it to be tried for a second and more, then the recording to stop", __LINE__);
        expect(disk == plain_wav(f, a), what, "what was saved before to stay a whole file", __LINE__);
        t->release();
    }

    // It fails for a moment, or the drive cannot flush at all: the recording goes on
    struct Case { const wchar_t* name; const char* what; DWORD flush; int times; };
    for (const Case& k : {Case{L"passing write", "a passing failed save", 0, 0}, Case{L"passing flush", "a passing failed flush", ERROR_WRITE_FAULT, 1},
                          Case{L"invalid", "a drive without flush", ERROR_INVALID_FUNCTION, 100},
                          Case{L"unsupported", "a drive that does not support flush", ERROR_NOT_SUPPORTED, 100}}) {
        FakeTape* t = fake(k.name, f, false);
        int flushed = 0;
        t->flushes = [&] { return flushed++ < k.times ? k.flush : 0ul; };
        std::unique_ptr<Lock> part;
        t->capture_.turns = {
            {nullptr, {{at_ms(0), a}}},
            {[&, t] {
                 t->clock = at_ms(6000);
                 if (!k.flush) part = std::make_unique<Lock>(t->path, 0, 44);
             },
             {{at_ms(100), b}}},
            {[&, t] { t->clock = at_ms(7000), part.reset(); }, {}},
            {at(t, 9000), {}},
            {at(t, 13000), {{at_ms(200), c}}},
        };
        const std::string disk = run_and_read(t);
        expect(t->error.empty() && t->capture_.turn == 5, k.what, "the recording to go on", __LINE__);
        expect(disk == plain_wav(f, all), k.what, "nothing to be lost", __LINE__);
        expect(!k.flush || flushed > 0, k.what, "the flush to have been asked", __LINE__);
        t->release();
    }
}

// The disk fails from the first save on: no file without sound is left behind
static void nothing_saved() {
    const Format f = FORMATS[0];
    FakeTape* t = fake(L"nothing saved", f, false);
    const Str folder = t->folder;
    t->header_fails = 1000000;
    t->capture_.turns = {{nullptr, {{at_ms(0), heard_from(0, 22050)}}}, {[t] { t->clock = at_ms(2000); }, {}}, {nullptr, {}}};
    run_and_read(t);
    CHECK(t->error == system_text(ERROR_WRITE_FAULT), "the reason alone to be given");
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW((folder + L"\\*.wav").c_str(), &found);
    CHECK(search == INVALID_HANDLE_VALUE && t->path.empty(), "the file without sound to be removed, and no path given");
    CHECK(t->removals == 1 && t->unlocked == 1, "the lock to be free while the file is deleted: a drive that is away is slow");
    CHECK(t->unnamed == 1, "no path to be given out for a file that is being deleted");
    if (search != INVALID_HANDLE_VALUE) FindClose(search);
    t->release();

    // It stays, and that is said: when it cannot be removed, and when it holds more than a header
    for (int held : {1, 0}) {
        Clocked* c = clocked(folder_for(held ? L"held" : L"with data"), f);
        CHECK(c->create(), "the file to be created");
        HANDLE other = INVALID_HANDLE_VALUE;
        if (held) other = CreateFileW(c->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        else c->file.put(44, "sound", 5);
        const Str path = c->path;
        c->error = L"reason";
        c->discard_empty();
        CHECK(exists(path) && c->path == path && c->error == L"reason. The unfinished file is left: " + path.substr(path.find_last_of(L'\\') + 1),
              "a file that cannot or must not be removed to stay, and to be named");
        if (other != INVALID_HANDLE_VALUE) CloseHandle(other);
        c->release();
    }
    Clocked* c = clocked(folder_for(L"with sound"), f);
    const std::vector<short> little = heard_from(0, 100);
    c->take(little.data(), 100);
    c->save();
    c->error = L"reason";
    c->discard_empty();
    CHECK(exists(c->path) && c->error == L"reason", "a recording with sound in it never to be removed");
    c->release();
}

// A microphone that gives nothing for a second is opened again, and the recording goes on
static void lost_microphone() {
    const Format f = FORMATS[0];
    const std::vector<short> a = heard_from(0, 4410), b = heard_from(21, 4410);
    FakeTape* t = fake(L"mic back", f, false);
    t->capture_.turns = {{nullptr, {{at_ms(0), a}}}, {[t] { t->ms += 1100; }, {}}, {nullptr, {{at_ms(100), b}}}};
    std::vector<short> both = a;
    add(both, b);
    CHECK(run_and_read(t) == plain_wav(f, both), "a lost microphone to be opened again, into the same file");
    CHECK(t->opens == 2 && t->error.empty() && t->note == L"The microphone dropped out for a moment; still recording", "and a note to say so");
    t->release();

    t = fake(L"mic gone", f, false);
    ULONGLONG lost = 0;
    t->capture_.turns = {{nullptr, {{at_ms(0), a}}}, {[t, &lost] { t->ms += 1100, lost = t->ms; }, {}}};
    t->refuse = 1000000;
    const std::string disk = run_and_read(t);
    CHECK(t->error == L"the microphone stopped responding" && t->ms - lost >= 10000, "a clear error when it does not come back");
    CHECK(disk == plain_wav(f, a), "what was recorded until then to be saved");
    t->release();
}

// A device that opens and then fails at once, or gives nothing: it is not opened for ever
static void useless_devices() {
    const std::vector<short> a = heard_from(0, 8820);
    struct Case { const wchar_t* name; const char* what; bool playing, recorded; const wchar_t* error; };
    for (const Case& k : {Case{L"fails at once", "a speaker that fails at once", true, true, L"the speaker stopped responding"},
                          Case{L"never works", "a speaker that never works", true, false, L"no speaker to record from"},
                          Case{L"silent mic", "a microphone that gives nothing", false, true, L"the microphone stopped responding"}}) {
        const Format f = FORMATS[k.playing ? 1 : 0];
        FakeTape* t = fake(k.name, f, k.playing);
        if (k.recorded) t->capture_.turns = {{[t] { t->clock = at_ms(100); }, {{at_ms(0), a}}}};
        t->capture_.after = k.playing ? AUDCLNT_E_DEVICE_INVALIDATED : S_OK;
        t->capture_.done = [t] { if (t->opens > 1000) t->quit = true; };  // so that a failure ends
        const std::string disk = run_and_read(t);
        expect(t->error == k.error && t->opens > 1 && t->opens < 1000, k.what, "to end the recording with an error", __LINE__);
        expect(disk == (k.recorded ? plain_wav(f, a) : std::string()), k.what, "what was recorded to be saved", __LINE__);
        expect(t->ms >= 10000 && t->ms < 12000, k.what, "10 s to be given to a device that opens", __LINE__);
        t->release();
    }

    // One that works each time is opened again, however often: a second without a failure, or a packet
    for (bool packet : {false, true}) {
        const Format f = FORMATS[1];
        FakeTape* t = fake(packet ? L"gives each time" : L"works each time", f, true);
        for (int i = 0; i < 12; i++)
            t->capture_.turns.push_back({[t, packet] { t->ms += packet ? 10 : 1100; },
                                         packet ? std::vector<Packet>{{at_ms(0), a}} : std::vector<Packet>(), AUDCLNT_E_DEVICE_INVALIDATED});
        run_and_read(t);
        expect(t->error.empty() && t->opens == 13, packet ? "a speaker that gives sound each time" : "a speaker that works a second each time",
               "to be opened again every time", __LINE__);
        t->release();
    }
}

// How long a device is given at the start, and stopping while one is failing
static void starting() {
    const Format f = FORMATS[0];
    const std::vector<short> a = heard_from(0, 4410);
    // As a Bluetooth headset: slow to open, and more than a second before the first sound
    FakeTape* t = fake(L"slow start", f, false);
    t->open_takes = 500;
    t->capture_.turns = {{[t] { t->ms += 1100; }, {}}, {nullptr, {{at_ms(0), a}}}};
    CHECK(run_and_read(t) == plain_wav(f, a) && t->error.empty() && t->opens == 2, "a microphone that is slow to start to be recorded");
    t->release();

    t = fake(L"absent", f, false);
    t->absent = true;
    t->capture_.done = [t] { if (t->opens > 1000) t->quit = true; };
    run_and_read(t);
    CHECK(t->error == L"no microphone. See Settings > Privacy" && t->ms >= 1500 && t->ms < 2500,
          "a microphone that cannot be opened to be given up after 1.5 s");
    t->release();

    t = fake(L"stop failing", f, false);
    t->capture_.turns = {{[t] { t->quit = true; }, {}}, {nullptr, {}, AUDCLNT_E_DEVICE_INVALIDATED}};
    run_and_read(t);
    CHECK(t->capture_.turn == 2 && t->rests == 0 && t->error.empty(), "stop not to wait for a device that does not work");
    t->release();
}

// Stopping while a lost device is being opened again and that hangs
static void stop_while_opening() {
    const Format f = FORMATS[0];
    const std::vector<short> a = heard_from(0, 22050), b = heard_from(5, 22050);
    for (int how : {0, 1, 2}) {  // sound waits to be saved; none does; none does and there is an error already
        const bool unsaved = how == 0;
        Watch watch("stopping while the device is opened again");
        FakeTape* t = fake(unsaved ? L"stop unsaved" : how == 1 ? L"stop saved" : L"stop failed", f, false);
        if (how == 2) t->hang_error = L"the reason";
        t->opening = CreateEventW(nullptr, TRUE, FALSE, nullptr), t->go_on = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        t->capture_.turns = {{nullptr, {{at_ms(0), a}}},
                             {[t, unsaved] { t->header_fails = unsaved ? 1000000 : 0; }, {{at_ms(500), b}}, AUDCLNT_E_DEVICE_INVALIDATED}};
        t->launch();
        CHECK(WaitForSingleObject(t->opening, 10000) == WAIT_OBJECT_0, "the device to be opened again");
        t->shut();
        const Str error = t->error;
        const int waits = t->waits;
        SetEvent(t->go_on);
        WaitForSingleObject(t->thread, 10000);
        std::vector<short> both = a;
        add(both, b);
        CHECK(get(t->path) == plain_wav(f, both), "nothing to be lost by stopping");
        if (unsaved) CHECK(error.empty() && waits > 1, "stop to wait for the file while sound is still waiting to be saved");
        else if (how == 1) CHECK(error == L"Windows audio is not responding" && waits == 1, "stop not to wait for a hanging device otherwise");
        else CHECK(error == L"the reason" && waits == 1, "stop not to replace an error that is there");
        CloseHandle(t->opening), CloseHandle(t->go_on);
        t->release();
    }
}

// Media Foundation's reader must not pass for whole what could not all be read
static void unread_file(const Str& samples) {
    if (!media_foundation()) return not_checked("M4A read errors in Media Foundation's reader");
    const Str path = folder_for(L"unread") + L"\\a.m4a";
    CHECK(CopyFileW((samples + L"\\sine_a.m4a").c_str(), path.c_str(), FALSE), "the sample file to be there");
    Watch watch("Media Foundation's reader");
    CHECK(aac::open_aac(path) != nullptr, "the file to open");  // also loads Media Foundation
    for (bool unread : {false, true}) {
        aac::Layout plan = aac::layout(path, true);
        plan.unread = unread;
        auto reader = std::make_unique<aac::Other>(path, std::move(plan));
        CHECK(reader->open() && reader->broken == unread, "a file that could not all be read to count as damaged, and only that one");
    }
}

static void default_recording() {
    // The default goes through the loop exactly as before: mono 44.1 kHz, and no silence made up from the clock
    FakeTape* t = new FakeTape;  // set up as Recorder does it when no option is given
    t->window = nullptr, t->folder = folder_for(L"default"), t->capture_.channels = 1;
    t->capture_.done = [t] { t->quit = true; };
    t->choose(L"", RecordOptions());
    const std::vector<short> a = heard_from(0, 4410), b = heard_from(100, 30000);
    t->capture_.turns = {{nullptr, {{at_ms(0), a}}}, {[t] { t->clock = at_ms(3000); }, {}}, {nullptr, {{at_ms(9000), b}}},
                         {nullptr, {{at_ms(9100), a, AUDCLNT_BUFFERFLAGS_SILENT}}}};
    const std::string disk = run_and_read(t);
    std::vector<short> all = a;
    add(all, b);
    add(all, std::vector<short>(4410, 0));
    // Every byte, as the version before the recording options wrote it
    std::string expected("RIFF\0\0\0\0WAVEfmt \x10\0\0\0\x01\0\x01\0\x44\xac\0\0\x88\x58\x01\0\x02\0\x10\0data\0\0\0\0", 44);
    expected.replace(4, 4, le(unsigned(36 + all.size() * 2), 4));
    expected.replace(40, 4, le(unsigned(all.size() * 2), 4));
    expected += bytes(all);
    CHECK(disk == expected, "the default recording to be byte for byte as before");
    CHECK(t->error.empty(), "no error from a plain recording");
    t->release();
    CHECK(!RecordOptions().stereo && !RecordOptions().high_rate && !RecordOptions().playing, "the options to be off unless chosen");
}

// What each option asks of the device. Recorder itself is not made: it would open one.
static void options() {
    for (int bits = 0; bits < 8; bits++) {
        const bool stereo = bits & 1, high = bits & 2, playing = bits & 4;
        Tape* t = new Tape;
        t->choose(L"a microphone", RecordOptions{stereo, high, playing, L"a speaker"});
        CHECK(t->channels == (stereo || playing ? 2 : 1), "stereo when asked for, and always for what is playing");
        CHECK(t->rate == (high ? 48000 : 44100), "48 kHz only when asked for");
        CHECK(t->playing == playing && t->mic == (playing ? L"a speaker" : L"a microphone"), "the speaker only for what is playing");
        t->release();
    }
}

// ---------------------------------------------------------------- clips and waveform of each kind

static void clips_and_waves() {
    const Str folder = folder_for(L"clips");
    for (const Format& f : FORMATS) {
        const Str name = std::to_wstring(f.channels) + L" " + std::to_wstring(f.rate);
        const Str source = folder + L"\\" + name + L".wav";
        std::vector<short> all;
        for (int second : {1000, 3000, 5000}) all.insert(all.end(), size_t(f.rate) * f.channels, short(second));
        for (size_t i = size_t(f.rate) * f.channels; i < size_t(2 * f.rate) * f.channels; i++) all[i] = heard(static_cast<long long>(i));
        put(source, plain_wav(f, all));
        auto part = [&](double from, double to) {
            return std::vector<short>(all.begin() + size_t(from * f.rate) * f.channels, all.begin() + size_t(to * f.rate) * f.channels);
        };
        Str error;
        Str clip = save_clip(source, 1, 2, false, false, error);
        expect(!clip.empty() && get(clip) == plain_wav(f, part(1, 2)), f.what, "the clip in the file's own format, sample for sample", __LINE__);
        Read16 cut;
        std::string d = get(save_clip(source, 1, 2, true, false, error));
        const int fade = f.rate / 200;
        expect(d.size() == 44 + size_t(2 * f.rate) * f.channels * 2 && number(d, 24, 4) == unsigned(f.rate), f.what,
               "cutting out one second of three to leave two at the same rate", __LINE__);
        if (d.size() == 44 + size_t(2 * f.rate) * f.channels * 2) {
            auto sample = [&](int frame) { return short(number(d, 44 + size_t(frame) * f.channels * 2, 2)); };
            expect(sample(f.rate - 1) == 0 && sample(f.rate) == 0 && abs(sample(f.rate - fade / 2) - 500) <= 10 &&
                       sample(f.rate - fade - 2) == 1000 && sample(f.rate + fade + 2) == 5000,
                   f.what, "a 5 ms fade on both sides of the cut", __LINE__);
        }

        // A piece, such as a cue track, is counted at 44.1 kHz and gives a clip at 44.1 kHz
        std::string piece = get(save_clip(source, 0, -1, false, false, error, Piece{RATE, 2 * RATE, L"part"}));
        expect(piece.size() == 44 + size_t(RATE) * f.channels * 2 && number(piece, 24, 4) == 44100, f.what, "a piece's clip at 44.1 kHz", __LINE__);

        Wave wave(nullptr, source);
        auto wait = [&] {
            for (int i = 0; i < 4000 && wave.busy(); i++) Sleep(5);
            return !wave.busy() && !wave.failed();
        };
        expect(wait() && fabs(wave.seconds() - 3) < 0.01, f.what, "the waveform to be as long as the recording", __LINE__);
        short low[100], high[100];
        wave.ask(2.25, 2.75);
        expect(wait(), f.what, "exact samples to be read", __LINE__);
        wave.columns(2.25, 0.5, 100, low, high);
        bool level = true;
        for (int i = 2; i < 98; i++) level &= abs(high[i] - 5000) <= 50 && abs(low[i] - 5000) <= 50;
        expect(level, f.what, "the waveform to show the sound at its time", __LINE__);
    }
}

// ---------------------------------------------------------------- numbers near the largest

static void huge_numbers() {
    const Str folder = folder_for(L"huge"), source = folder + L"\\a.wav", at48 = folder + L"\\b.wav";
    put(source, wav(1, 2, RATE, 16, bytes(heard_from(0, 2 * RATE))));
    put(at48, wav(1, 2, 48000, 16, bytes(heard_from(0, 2 * 48000))));
    for (const Str& path : {source, at48}) {
        Watch watch("huge numbers");
        float out[2048];
        auto file = Decoder::open(path, 2);
        CHECK(file && file->seek(LLONG_MAX) && file->read(out, 1024) == 0, "no sound at the largest place");
        CHECK(file->seek(0) && file->read(out, 1024) == 1024, "the file to play again after it");
        for (const Piece& piece : {Piece{LLONG_MAX, -1, L""}, Piece{LLONG_MAX - 5, LLONG_MAX, L""}, Piece{LLONG_MIN, -1, L""}}) {
            auto part = Decoder::open_piece(path, 2, piece);
            const bool past = piece.first > 0;
            CHECK(part && (part->read(out, 1024) == 0) == past, "a piece beginning past the end to be empty");
            CHECK(part && part->seek(LLONG_MAX) && part->read(out, 1024) == 0, "no sound at the largest place of a piece");
            Str error;
            const Str clip = save_clip(path, 0, -1, false, false, error, piece);
            CHECK(past ? clip.empty() && error == L"nothing would be left" : !clip.empty(), "a clip of such a piece to say there is nothing");
            Wave wave(nullptr, path, piece);
            for (int i = 0; i < 4000 && wave.busy(); i++) Sleep(5);
            CHECK(!wave.busy() && !wave.failed() && (wave.seconds() == 0) == past, "the waveform of such a piece to be empty");
        }
        auto all = Decoder::open_piece(path, 2, Piece{0, LLONG_MAX, L""});
        CHECK(all && all->read(out, 1024) == 1024, "a piece ending at the largest place to be the whole file");
        Str error;
        CHECK(save_clip(path, 1e300, -1, false, false, error).empty() && error == L"nothing would be left", "a clip from far past the end");
        CHECK(!save_clip(path, 0, 1e300, false, false, error).empty(), "a clip to far past the end to be the whole file");
        Wave wave(nullptr, path);
        wave.ask(1e300, 1e301);
        for (int i = 0; i < 4000 && wave.busy(); i++) Sleep(5);
        CHECK(!wave.busy(), "a waveform asked far past the end to answer");
        auto engine = std::make_unique<Engine>();
        engine->now.file = Decoder::open(path, 2);
        engine->jump(1e300);
        CHECK(engine->frame > 0 && engine->render(out, 1024) == 0, "a jump far past the end to stay past the end");
    }
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    if (argc < 3) return 2;
    formats();
    failed_saves();
    large_files();
    silence_filling();
    silence_adds_up();
    options();
    default_recording();
    playing_loop();
    late_and_odd_packets();
    save_failures();
    nothing_saved();
    lost_microphone();
    useless_devices();
    starting();
    stop_while_opening();
    unread_file(argv[2]);
    clips_and_waves();
    huge_numbers();
    return finish("record");
}
