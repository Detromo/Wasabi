// run.ps1: fast links miniaudio
// WAV to FLAC (flac_write.cpp): every sample comes back, and any failure keeps the WAV. Usage: flac_test.exe <temp folder>
// The source is included here, so that the test can stand between it and Windows: a full disk (never a real one), a
// failing call, damage to the file just written, or a change to the WAV at the worst moment.
// "flac_test.exe <temp folder> <samples> speed" times 10 minutes of sound instead; run.ps1 does not do that.
#include <windows.h>
#include <cmath>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "check.h"

static long long disk_left = -1;                 // bytes that can still be written; -1: no limit
static int flip_read = 0;                        // change one sample in the n-th read of 64 bytes or more
static std::function<void()> at_write, at_move, at_moved, at_delete;
static std::function<void(HANDLE)> at_flush;
static bool fail_flush = false, fail_move = false;

static BOOL WINAPI test_write(HANDLE h, const void* data, DWORD n, DWORD* wrote, OVERLAPPED* where) {
    if (at_write) at_write();
    if (disk_left >= 0) {
        if (n > disk_left) return *wrote = 0, SetLastError(ERROR_DISK_FULL), FALSE;
        disk_left -= n;
    }
    return WriteFile(h, data, n, wrote, where);
}
static BOOL WINAPI test_read(HANDLE h, void* to, DWORD n, DWORD* got, OVERLAPPED* where) {
    BOOL ok = ReadFile(h, to, n, got, where);
    if (ok && n >= 64 && flip_read && !--flip_read) static_cast<unsigned char*>(to)[10] ^= 1;
    return ok;
}
static BOOL WINAPI test_flush(HANDLE h) {
    if (at_flush) at_flush(h);
    if (fail_flush) return SetLastError(ERROR_WRITE_FAULT), FALSE;
    return FlushFileBuffers(h);
}
static BOOL WINAPI test_move(const wchar_t* from, const wchar_t* to, DWORD flags) {
    if (at_move) at_move();
    if (fail_move) return SetLastError(ERROR_ACCESS_DENIED), FALSE;
    BOOL ok = MoveFileExW(from, to, flags);
    if (ok && at_moved) at_moved();
    return ok;
}
static HANDLE WINAPI test_open(const wchar_t* path, DWORD access, DWORD share, SECURITY_ATTRIBUTES* s, DWORD how, DWORD flags, HANDLE like) {
    if ((access & DELETE) && at_delete) at_delete();
    return CreateFileW(path, access, share, s, how, flags, like);
}

#define WriteFile test_write
#define ReadFile test_read
#define FlushFileBuffers test_flush
#define MoveFileExW test_move
#define CreateFileW test_open
#include "../src/flac_write.cpp"
#undef WriteFile
#undef ReadFile
#undef FlushFileBuffers
#undef MoveFileExW
#undef CreateFileW

using namespace check;

static Str dir;
static int folders = 0;

static Str folder() {
    Str path = dir + L"\\" + std::to_wstring(++folders);
    CreateDirectoryW(path.c_str(), nullptr);
    return path;
}

static Str listing(const Str& path) {  // "a.flac|a.wav|"
    Str out;
    WIN32_FIND_DATAW found;
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &found);
    if (h == INVALID_HANDLE_VALUE) return out;
    do if (!(found.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) out += Str(found.cFileName) + L"|";
    while (FindNextFileW(h, &found));
    FindClose(h);
    return out;
}

static std::string wav(const std::vector<short>& s, int channels, int rate = 44100) {  // as Wasabi writes it
    unsigned bytes = unsigned(s.size() * 2);
    std::string out = "RIFF" + le(36 + bytes, 4) + "WAVEfmt " + le(16, 4) + le(1, 2) + le(channels, 2) + le(rate, 4) +
                      le(rate * channels * 2, 4) + le(channels * 2, 2) + le(16, 2) + "data" + le(bytes, 4);
    out.append(reinterpret_cast<const char*>(s.data()), bytes);
    return out;
}

enum Kind { SILENCE, SQUARE, NOISE, TONE, VOICE, EQUAL, OPPOSITE, STEP };

static std::vector<short> sound(Kind kind, int frames, int channels) {
    std::vector<short> out(size_t(frames) * channels);
    unsigned seed = 12345;
    double low = 0;
    for (int i = 0; i < frames; i++)
        for (int c = 0; c < channels; c++) {
            seed = seed * 1103515245 + 12345;
            int random = int(seed >> 16 & 0xffff) - 32768, v = 0;
            double t = i / 44100., wave = sin(2 * 3.14159265358979 * 441.3 * t * (c + 1));
            switch (kind) {
                case SILENCE: break;
                case SQUARE: v = i / 50 % 2 ? 32767 : -32768; break;
                case NOISE: v = random; break;
                case TONE: v = int(12000 * wave); break;
                case VOICE:  // a buzz that rises and falls like words, over a little hiss
                    low = 0.9 * low + 0.1 * (i % 300 < 20 ? 20000 : 0);
                    v = int(low * fabs(sin(7 * t)) * (sin(2.3 * t) > -0.3)) + random / 500;
                    break;
                case EQUAL: v = int(9000 * sin(i * 0.031)) + i % 7; break;
                case OPPOSITE: v = i % 100 < 50 ? (c ? -32768 : 32767) : (c ? 32767 : -32768); break;
                case STEP: v = i < frames / 2 ? -7 : 30000; break;  // whole blocks of one value
            }
            out[size_t(i) * channels + c] = short(v);
        }
    return out;
}

// Reads the FLAC with miniaudio, without any of the code under test
static bool decodes_to(const Str& path, const std::vector<short>& expected, int channels, int rate) {
    FILE* f = _wfopen(path.c_str(), L"rb");
    if (!f) return false;
    int got_rate = 0, got_channels = 0;
    long long length = 0, frames = static_cast<long long>(expected.size()) / channels;
    void* flac = flac_open(f, &got_rate, &got_channels, &length);
    bool ok = flac && got_rate == rate && got_channels == channels && length == (frames ? frames : -1);
    std::vector<float> block(size_t(4096) * 2);
    std::vector<short> all;
    for (int n; ok && (n = flac_read(flac, block.data(), 4096)) > 0;)
        for (int i = 0; i < n * channels; i++) all.push_back(short(lrintf(block[i] * 32768)));
    if (flac) flac_close(flac);
    fclose(f);
    return ok && all == expected;
}

static double round_trip(Kind kind, int frames, int channels, int rate, const char* what) {
    Str here = folder(), from = here + L"\\a.wav", error = L"old";
    std::vector<short> samples = sound(kind, frames, channels);
    std::string whole = wav(samples, channels, rate);
    put(from, whole);
    Str made = flac_from_wav(from, error);
    bool same = made == here + L"\\a.flac" && error.empty() && decodes_to(made, samples, channels, rate);
    if (!same) printf("  %s, %d frames, %d channels, %d Hz: %ls\n", what, frames, channels, rate, error.c_str());
    CHECK(same, "the FLAC to give back every sample, the length, the rate and the channels");
    CHECK(listing(here) == L"a.flac|", "only the FLAC to be left, no WAV and no .part");
    return double(get(made).size()) / double(whole.size());
}

static void round_trips() {
    const Kind kinds[] = {SILENCE, SQUARE, NOISE, TONE, VOICE, EQUAL, OPPOSITE, STEP};
    const char* names[] = {"silence", "square", "noise", "tone", "voice", "equal sides", "opposite sides", "step"};
    for (int k = 0; k < 8; k++)
        for (int channels = 1; channels <= 2; channels++)
            round_trip(kinds[k], 10000, channels, channels == 1 ? 44100 : 48000, names[k]);
    for (int frames : {0, 1, 2, 5, 33, 4095, 4096, 4097, 8192})
        for (Kind k : {NOISE, TONE}) round_trip(k, frames, 1 + (k == NOISE), 44100, "length");
    round_trip(TONE, 4096 * 200 + 3, 1, 44100, "frame numbers of two bytes");

    double tone = round_trip(TONE, 441000, 1, 44100, "tone"), voice = round_trip(VOICE, 441000, 1, 44100, "voice-like");
    double same = round_trip(EQUAL, 100000, 2, 44100, "equal sides"), noise = round_trip(NOISE, 100000, 2, 44100, "noise");
    double quiet = round_trip(SILENCE, 100000, 2, 44100, "silence");
    printf("FLAC size of the WAV's: tone %.1f %%, voice-like %.1f %%, equal sides %.1f %%, noise %.2f %%, silence %.2f %%\n",
           tone * 100, voice * 100, same * 100, noise * 100, quiet * 100);
    CHECK(tone < 0.3, "a tone to get much smaller: LPC should predict it well");
    CHECK(voice < 0.55, "a voice-like signal to get smaller");
    CHECK(same < 0.3, "two equal sides to be stored about once");
    CHECK(noise < 1.01, "noise to cost hardly more than the WAV");
    CHECK(quiet < 0.005, "silence to be almost nothing");
}

// Jumping in a long file relies on the frame numbers: what follows a jump must be the sound from that very place
static void seeking() {
    Str here = folder(), error;
    const int frames = 4096 * 2100 + 100;
    std::vector<short> samples = sound(VOICE, frames, 1);
    put(here + L"\\a.wav", wav(samples, 1, 48000));
    Str made = flac_from_wav(here + L"\\a.wav", error);
    CHECK(!made.empty() && decodes_to(made, samples, 1, 48000), "a long file to come back whole");
    FILE* f = _wfopen(made.c_str(), L"rb");
    int rate = 0, channels = 0;
    long long length = 0;
    void* flac = f ? flac_open(f, &rate, &channels, &length) : nullptr;
    CHECK(flac, "the long FLAC to open");
    for (long long at : {2048 * 4096 + 4095, 127 * 4096 + 7, 128 * 4096, 0, 2047 * 4096 + 1, frames - 50, 4095, 4096}) {
        float got[50];
        bool ok = flac && flac_seek(flac, at) && flac_read(flac, got, 50) == 50;
        for (int i = 0; ok && i < 50; i++) ok = got[i] * 32768 == samples[size_t(at) + i];
        if (!ok) printf("  after a jump to sample %lld\n", at);
        CHECK(ok, "the right samples after a jump");
    }
    if (flac) flac_close(flac);
    if (f) fclose(f);
}

// The frame number where its length changes, up to four bytes, without making hours of sound
static void frame_numbers() {
    auto e = std::make_unique<Encoder>();
    std::vector<short> pcm = sound(TONE, BLOCK, 1);
    const std::pair<uint32_t, std::string> cases[] = {
        {0, std::string(1, 0)}, {127, "\x7f"}, {128, "\xc2\x80"}, {2047, "\xdf\xbf"}, {2048, "\xe0\xa0\x80"},
        {65535, "\xef\xbf\xbf"}, {65536, "\xf0\x90\x80\x80"}};
    for (auto& [number, bytes] : cases) {
        e->frame(pcm.data(), BLOCK, 1, 44100, number);
        std::string made(e->b.out.begin(), e->b.out.end());
        bool ok = made.compare(0, 4, std::string("\xff\xf8\xc9\x08", 4)) == 0 && made.compare(4, bytes.size(), bytes) == 0;
        if (!ok) printf("  frame number %u\n", number);
        CHECK(ok, "the frame number written as UTF-8 is");
    }
}

// Full-scale jumps in half of a block need Rice parameters above 14, which take 5 bits each
static void wide_parameters() {
    std::vector<short> samples = sound(NOISE, BLOCK * 3, 1);
    for (size_t i = 0; i < samples.size(); i++) samples[i] = i % BLOCK < BLOCK / 2 ? 0 : samples[i] < 0 ? -32768 : 32767;
    auto e = std::make_unique<Encoder>();
    e->frame(samples.data(), BLOCK, 1, 44100, 0);
    CHECK(e->sub[0].type != 1 && e->sub[0].rice.wide, "5-bit parameters to be what is tried here");
    Str here = folder(), error;
    put(here + L"\\a.wav", wav(samples, 1));
    Str made = flac_from_wav(here + L"\\a.wav", error);
    CHECK(!made.empty() && decodes_to(made, samples, 1, 44100), "5-bit parameters to be read back");
}

static void header() {  // by hand, not through any decoder
    Str here = folder(), from = here + L"\\m.wav", error;
    const char* text = "message digest";  // RFC 1321 gives its MD5
    std::vector<short> samples(7);
    memcpy(samples.data(), text, 14);
    put(from, wav(samples, 1, 48000));
    std::string d = get(flac_from_wav(from, error));
    CHECK(d.size() > 42 && d.compare(0, 8, std::string("fLaC") + be(0x80000022, 4)) == 0, "fLaC and one last STREAMINFO of 34 bytes");
    if (d.size() <= 42) return;
    CHECK(d.compare(8, 4, be(4096, 2) + be(4096, 2)) == 0, "blocks of 4096");
    std::string frame = be(unsigned(d.size() - 42), 3);
    CHECK(d.compare(12, 6, frame + frame) == 0, "the smallest and largest frame size to be that of the only frame");
    CHECK(d.compare(18, 8, be(48000u << 12 | 0 << 9 | 15 << 4, 4) + be(7, 4)) == 0, "48 kHz, mono, 16 bits, 7 samples");
    CHECK(d.compare(26, 16, "\xf9\x6b\x69\x7d\x7c\xb7\x93\x8d\x52\x5a\x2f\x31\xaa\xf1\x61\xd0") == 0, "the MD5 of the samples");
}

// Nothing may have happened: the WAV byte for byte as it was, and nothing beside it
static void kept(const Str& here, const std::string& before, const Str& made, const Str& error, const char* what) {
    bool ok = made.empty() && !error.empty() && get(here + L"\\a.wav") == before && listing(here) == L"a.wav|";
    if (!ok) printf("  %s: made \"%ls\", error \"%ls\", folder %ls\n", what, made.c_str(), error.c_str(), listing(here).c_str());
    CHECK(ok, "an error, the WAV untouched and nothing beside it");
}

static void attempt(const char* what, const std::function<void()>& arrange, const volatile bool* quit = nullptr,
                    int frames = 10000) {
    Str here = folder(), error;
    std::string before = wav(sound(NOISE, frames, 1), 1);
    put(here + L"\\a.wav", before);
    arrange();
    Str made = flac_from_wav(here + L"\\a.wav", error, quit);
    disk_left = -1, flip_read = 0, fail_flush = fail_move = false, at_write = nullptr, at_delete = nullptr, at_flush = nullptr;
    kept(here, before, made, error, what);
}

static void overwrite(HANDLE h, long long at, const std::string& bytes) {
    LARGE_INTEGER where{.QuadPart = at};
    DWORD wrote = 0;
    SetFilePointerEx(h, where, nullptr, FILE_BEGIN);
    WriteFile(h, bytes.data(), DWORD(bytes.size()), &wrote, nullptr);
}

static void failures() {
    for (long long room : {0, 10, 42, 5000, 19000}) attempt("disk full", [&] { disk_left = room; });
    // Everything fits but the header that is written again at the end
    Str probe = folder(), error;
    put(probe + L"\\a.wav", wav(sound(NOISE, 10000, 1), 1));
    size_t needed = get(flac_from_wav(probe + L"\\a.wav", error)).size();
    attempt("disk full at the last write", [&] { disk_left = static_cast<long long>(needed); });

    attempt("flush fails", [] { fail_flush = true; });
    attempt("rename fails", [] { fail_move = true; });
    attempt("a sample read wrongly while encoding", [] { flip_read = 1; });
    attempt("damage inside a frame", [] { at_flush = [](HANDLE h) { overwrite(h, 3000, "\xa5\x5a\xa5\x5a"); }; });
    attempt("the last frame lost", [] { at_flush = [](HANDLE h) {
        LARGE_INTEGER where{.QuadPart = 17000};
        SetFilePointerEx(h, where, nullptr, FILE_BEGIN), SetEndOfFile(h);
    }; });
    attempt("a wrong length in the header", [] { at_flush = [](HANDLE h) { overwrite(h, 22, be(9999, 4)); }; });
    attempt("a wrong MD5 in the header", [] { at_flush = [](HANDLE h) { overwrite(h, 30, "????"); }; });

    static volatile bool quit;
    quit = true;
    attempt("quit before the start", [] {}, &quit);
    quit = false;
    attempt("quit while writing", [] { at_write = [] { static int n = 0; if (++n % 3 == 0) quit = true; }; }, &quit, 50000);
    quit = false;
    attempt("quit while checking", [] { at_flush = [](HANDLE) { quit = true; }; }, &quit);
}

static HANDLE hold(const Str& path, DWORD access, DWORD share) {
    HANDLE h = CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(h != INVALID_HANDLE_VALUE, "the test to be able to open its own file");
    return h;
}

static void others() {  // who else has the WAV open
    Str here = folder(), from = here + L"\\a.wav", error;
    std::vector<short> samples = sound(TONE, 10000, 1);
    std::string before = wav(samples, 1);
    put(from, before);
    const DWORD all = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

    HANDLE h = hold(from, GENERIC_READ, 0);
    Str made = flac_from_wav(from, error);
    CloseHandle(h);
    kept(here, before, made, error, "opened by another for itself alone");

    h = hold(from, GENERIC_WRITE, all);  // as a recording that is still going on
    made = flac_from_wav(from, error);
    CloseHandle(h);
    kept(here, before, made, error, "still being written");

    h = hold(from, GENERIC_READ, all);
    LockFile(h, 5000, 0, 100, 0);
    made = flac_from_wav(from, error);
    CloseHandle(h);
    kept(here, before, made, error, "a part locked");

    // While it works, others may read and nothing else
    static bool wrote_refused, deleted_refused, read_allowed;
    wrote_refused = deleted_refused = read_allowed = false;
    at_flush = [from](HANDLE) {
        HANDLE w = CreateFileW(from.c_str(), GENERIC_WRITE, all, nullptr, OPEN_EXISTING, 0, nullptr);
        wrote_refused = w == INVALID_HANDLE_VALUE;
        if (!wrote_refused) CloseHandle(w);
        deleted_refused = !DeleteFileW(from.c_str());
        HANDLE r = CreateFileW(from.c_str(), GENERIC_READ, all, nullptr, OPEN_EXISTING, 0, nullptr);
        read_allowed = r != INVALID_HANDLE_VALUE;
        if (read_allowed) CloseHandle(r);
    };
    fail_move = true;
    made = flac_from_wav(from, error);
    at_flush = nullptr, fail_move = false;
    CHECK(wrote_refused && deleted_refused && read_allowed, "the WAV to be readable but not writable or removable meanwhile");

    // In use by a program that does not let it be deleted
    h = hold(from, GENERIC_READ, FILE_SHARE_READ);
    made = flac_from_wav(from, error);
    CloseHandle(h);
    CHECK(made == here + L"\\a.flac" && error.empty() && get(from) == before && decodes_to(made, samples, 1, 44100),
          "the FLAC, and the WAV kept, when the WAV is in use");

    DeleteFileW(made.c_str());
    SetFileAttributesW(from.c_str(), FILE_ATTRIBUTE_READONLY);
    made = flac_from_wav(from, error);
    CHECK(made == here + L"\\a.flac" && get(from) == before, "a read-only WAV to be kept, beside its FLAC");
    SetFileAttributesW(from.c_str(), FILE_ATTRIBUTE_NORMAL);
}

static void changed() {  // the WAV is changed just before it would be deleted
    std::vector<short> samples = sound(TONE, 40000, 1), last = samples;
    last.back()++;
    std::vector<short> longer = samples;
    longer.push_back(5);
    for (const std::string& after : {wav(last, 1), wav(longer, 1), wav(samples, 1, 48000), std::string("gone wrong")}) {
        Str here = folder(), from = here + L"\\a.wav", error;
        put(from, wav(samples, 1));
        at_delete = [&] { at_delete = nullptr, put(from, after); };
        Str made = flac_from_wav(from, error);
        at_delete = nullptr;
        CHECK(made.empty() && !error.empty() && get(from) == after, "a changed WAV to be kept, and an error");
        CHECK(listing(here) == L"a.flac|a.wav|" && decodes_to(here + L"\\a.flac", samples, 1, 44100),
              "the FLAC of the sound as it was to be kept too");
    }
}

// From the comparison until the WAV is gone, nobody can write to the FLAC
static void held() {
    Str here = folder(), from = here + L"\\a.wav", error;
    std::vector<short> samples = sound(TONE, 10000, 1);
    put(from, wav(samples, 1));
    static int refused;
    refused = 0;
    auto try_write = [](const Str& path) {
        HANDLE w = CreateFileW(path.c_str(), GENERIC_WRITE, 7, nullptr, OPEN_EXISTING, 0, nullptr);
        if (w == INVALID_HANDLE_VALUE) refused += GetLastError() == ERROR_SHARING_VIOLATION;
        else CloseHandle(w);
    };
    at_move = [&] { try_write(here + L"\\a." + std::to_wstring(GetCurrentThreadId()) + L".part"); };
    at_delete = [&] { try_write(here + L"\\a.flac"); };
    Str made = flac_from_wav(from, error);
    at_move = nullptr, at_delete = nullptr;
    CHECK(refused == 2, "no writing to the FLAC before the rename, nor before the WAV is deleted");
    CHECK(made == here + L"\\a.flac" && listing(here) == L"a.flac|", "and the work to end as usual");
}

// quit once the FLAC is in place: the WAV is not read again to the end, and stays
static void late_quit() {
    Str here = folder(), from = here + L"\\a.wav", error = L"old";
    std::vector<short> samples = sound(TONE, 100000, 1);
    put(from, wav(samples, 1));
    static volatile bool quit;
    quit = false;
    at_delete = [] { quit = true; };
    Str made = flac_from_wav(from, error, &quit);
    at_delete = nullptr;
    CHECK(made == here + L"\\a.flac" && error.empty() && get(from) == wav(samples, 1), "the FLAC's path, and the WAV kept");
    CHECK(listing(here) == L"a.flac|a.wav|" && decodes_to(made, samples, 1, 44100), "both files whole");
}

// Another program (a virus scanner, a sync tool, the user) goes for one of the two files at a bad moment. Whatever it
// does, the sound must still be in a file afterwards.
static void meddled() {
    std::vector<short> samples = sound(TONE, 40000, 1);
    const std::string whole = wav(samples, 1);
    const Str none;
    struct Case {
        const char* what;
        std::function<void(const Str& here)> act;
    };
    const Case cases[] = {
        {"deletes the FLAC", [](const Str& here) { DeleteFileW((here + L"\\a.flac").c_str()); }},
        {"renames the FLAC", [](const Str& here) { MoveFileExW((here + L"\\a.flac").c_str(), (here + L"\\b.flac").c_str(), 0); }},
        {"replaces the FLAC", [](const Str& here) {
            // Windows does not move one file over another that is open, so it goes aside first, and is then thrown away
            if (!MoveFileExW((here + L"\\a.flac").c_str(), (here + L"\\aside").c_str(), 0)) return;
            DeleteFileW((here + L"\\aside").c_str());
            put(here + L"\\a.flac", "something else");
        }}};
    for (bool early : {false, true})  // while the WAV is read again; right after the FLAC got its name
        for (auto& [what, act] : cases) {
            Str here = folder(), from = here + L"\\a.wav", error;
            put(from, whole);
            auto once = [&] { at_moved = at_delete = nullptr, act(here); };
            if (early) at_moved = [&, once] { auto f = once; f(); };
            else at_delete = [&, once] { auto f = once; f(); };
            Str made = flac_from_wav(from, error);
            at_moved = at_delete = nullptr;
            bool in_wav = get(from) == whole;
            bool in_flac = decodes_to(here + L"\\a.flac", samples, 1, 44100) || decodes_to(here + L"\\b.flac", samples, 1, 44100);
            if (!(in_wav || in_flac)) printf("  lost: %s, %s\n", what, early ? "after the rename" : "before the delete");
            CHECK(in_wav || in_flac, "the recording to be in a file still");
            CHECK(made.empty() ? !error.empty() && in_wav : decodes_to(made, samples, 1, 44100),
                  "a returned path to be the whole FLAC, or else an error and the WAV");
        }

    // Another file takes the WAV's name, even one with the same content: it is not the one that was compared
    Str here = folder(), from = here + L"\\a.wav", error;
    put(from, whole);
    at_delete = [&] {
        at_delete = nullptr;
        MoveFileExW(from.c_str(), (here + L"\\moved.wav").c_str(), 0);
        put(from, whole);
    };
    Str made = flac_from_wav(from, error);
    at_delete = nullptr;
    CHECK(get(from) == whole && get(here + L"\\moved.wav") == whole, "the file that took the WAV's name to be left alone");
    CHECK(made.empty() && !error.empty(), "and an error");

    // Somebody holds the new FLAC so that it could be taken away: for a moment, or for good
    for (bool brief : {true, false}) {
        Str place = folder(), wanted = place + L"\\a.wav";
        put(wanted, whole);
        HANDLE held = INVALID_HANDLE_VALUE;
        std::thread release;
        at_moved = [&] {
            held = CreateFileW((place + L"\\a.flac").c_str(), DELETE, 7, nullptr, OPEN_EXISTING, 0, nullptr);
            if (brief) release = std::thread([&] { Sleep(250), CloseHandle(held); });
        };
        Str got = flac_from_wav(wanted, error);
        at_moved = nullptr;
        if (release.joinable()) release.join();
        else CloseHandle(held);
        if (brief) CHECK(got == place + L"\\a.flac" && listing(place) == L"a.flac|", "a short wait, then all as usual");
        else CHECK(got.empty() && !error.empty() && get(wanted) == whole && listing(place) == L"a.flac|a.wav|",
                   "an error, and the WAV kept beside the FLAC");
    }
}

static void names() {
    Str here = folder(), from = here + L"\\my.take.wav", error;
    std::vector<short> samples = sound(TONE, 100, 1);
    put(here + L"\\my.take.flac", "somebody else's");
    Str part = here + L"\\my.take." + std::to_wstring(GetCurrentThreadId()) + L".part";
    put(from, wav(samples, 1));
    CHECK(flac_from_wav(from, error) == here + L"\\my.take 2.flac", "\" 2\" when the name is taken");
    put(from, wav(samples, 1));
    CHECK(flac_from_wav(from, error) == here + L"\\my.take 3.flac", "\" 3\" when that is taken too");
    CHECK(get(here + L"\\my.take.flac") == "somebody else's", "the file that was there to be as it was");
    put(from, wav(samples, 1));
    put(part, "a .part left by a crash");
    CHECK(flac_from_wav(from, error).empty() && get(part) == "a .part left by a crash" && get(from) == wav(samples, 1),
          "a file already where the work would go to be left alone, and the WAV with it");
}

static void refused() {
    std::vector<short> samples = sound(TONE, 100, 2);
    const std::string good = wav(samples, 2);
    auto with = [&](size_t at, unsigned value, int bytes) { return std::string(good).replace(at, bytes, le(value, bytes)); };
    std::string extra = good + "LIST" + le(4, 4) + "INFO";
    extra.replace(4, 4, le(unsigned(extra.size() - 8), 4));
    std::string half = good.substr(0, good.size() - 2);  // half a stereo frame, with sizes that agree
    half.replace(4, 4, le(unsigned(half.size() - 8), 4)), half.replace(40, 4, le(unsigned(half.size() - 44), 4));
    const std::pair<const char*, std::string> bad[] = {
        {"empty", ""}, {"ten bytes", good.substr(0, 10)}, {"header cut", good.substr(0, 43)}, {"data cut", good.substr(0, good.size() - 4)},
        {"longer than it says", good + "abcd"}, {"not RIFF", with(0, 0, 4)}, {"RIFF size", with(4, 1, 4)}, {"not WAVE", with(8, 0, 4)},
        {"fmt size", with(16, 18, 4)}, {"float", with(20, 3, 2)}, {"3 channels", with(22, 3, 2)}, {"no channel", with(22, 0, 2)},
        {"22050 Hz", wav(samples, 2, 22050)}, {"byte rate", with(28, 1, 4)}, {"align", with(32, 2, 2)}, {"8 bits", with(34, 8, 2)},
        {"not data", with(36, 0, 4)}, {"data size", with(40, 396, 4)}, {"a chunk after the data", extra}, {"half a frame", half}};
    for (auto& [what, bytes] : bad) {
        Str here = folder(), error;
        put(here + L"\\a.wav", bytes);
        Str made = flac_from_wav(here + L"\\a.wav", error);
        kept(here, bytes, made, error, what);
    }
    Str error;
    CHECK(flac_from_wav(folder() + L"\\none.wav", error).empty() && !error.empty(), "an error for a file that is not there");
}

static void speed() {
    for (int channels = 1; channels <= 2; channels++)
        for (Kind kind : {VOICE, NOISE}) {
            Str here = folder(), from = here + L"\\a.wav", error;
            {
                std::string whole = wav(sound(kind, 44100 * 600, channels), channels);
                put(from, whole);
            }
            ULONGLONG start = GetTickCount64();
            Str made = flac_from_wav(from, error);
            double seconds = double(GetTickCount64() - start) / 1000;
            CHECK(!made.empty(), "the 10 minute file to be turned into FLAC");
            printf("10 minutes, %d channel(s), %s: %.1f s\n", channels, kind == VOICE ? "voice-like" : "noise", seconds);
            DeleteFileW(made.c_str());
        }
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    if (argc > 3) {
        speed();
        return finish("flac speed");
    }
    round_trips();
    seeking();
    frame_numbers();
    wide_parameters();
    header();
    failures();
    others();
    changed();
    held();
    late_quit();
    meddled();
    names();
    refused();
    return finish("flac_test");
}
