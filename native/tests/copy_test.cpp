// run.ps1: fast alone links audio aac level miniaudio opus
// Copies as M4A and FLAC (copy.cpp): the sound comes through, the original stays as it was, nothing is overwritten and
// a failure leaves nothing behind. Usage: copy_test.exe <temp folder>
// The source is included here, with flac_write.cpp, so that the test can stand between them and Windows: a full disk
// (never a real one), a hang, a missing Media Foundation, or something done to the files at a chosen moment.
// Alone: the waits for a hang and the looks at the percentage are times, which a busy PC would stretch.
// "copy_test.exe <temp folder> <samples> speed" times 10 minutes of sound instead; run.ps1 does not do that.
#include <windows.h>
#include <math.h>
#include <atomic>
#include <functional>
#include <string>
#include <thread>
#include <vector>
#include "check.h"

static std::atomic<long long> disk_left{-1};  // bytes that can still be written; -1: no limit
static std::function<void()> at_write;
static bool no_media = false;
static int flip = 0;                     // change one bit in the n-th full block of the temporary WAV
static bool fail_after = false;          // flac_from_wav writes its FLAC and then says it failed
static int slow_measure = 0;             // ms that measuring the original takes
static int slow_jump = 0;                // ms that the jump to the part takes, and then 0.5 s for the next write
static int slow_block = 0;               // ms that the fifth piece of the sound takes to read
static std::atomic<bool> late_write{false};
static bool garble = false;              // what is written reaches the disk as zeros, without any error

static BOOL WINAPI test_write(HANDLE h, const void* data, DWORD n, DWORD* wrote, OVERLAPPED* where) {
    if (at_write) at_write();
    if (late_write.exchange(false)) Sleep(500);
    if (disk_left >= 0) {
        if (n > disk_left) return *wrote = 0, SetLastError(ERROR_DISK_FULL), FALSE;
        disk_left -= n;
    }
    if (flip && n == 16384 && !--flip) {
        std::vector<char> changed(static_cast<const char*>(data), static_cast<const char*>(data) + n);
        changed[5000] ^= 0x40;
        return WriteFile(h, changed.data(), n, wrote, where);
    }
    if (garble) return WriteFile(h, std::vector<char>(n).data(), n, wrote, where);
    return WriteFile(h, data, n, wrote, where);
}
static HMODULE WINAPI test_load(const wchar_t* name, HANDLE file, DWORD flags) {
    if (no_media && !wcsncmp(name, L"mf", 2)) return SetLastError(ERROR_MOD_NOT_FOUND), nullptr;
    return LoadLibraryExW(name, file, flags);
}

#define WriteFile test_write
#define LoadLibraryExW test_load
#include "../src/flac_write.cpp"

// What copy.cpp hands to flac_from_wav, which deletes what it is given
static std::wstring protected_source;
static int flac_calls = 0, given_original = 0;

static bool file_id(const std::wstring& path, BY_HANDLE_FILE_INFORMATION& out) {
    HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    const bool ok = GetFileInformationByHandle(h, &out);
    CloseHandle(h);
    return ok;
}
static Str test_flac_from_wav(const Str& wav, Str& error, const volatile bool* quit) {
    BY_HANDLE_FILE_INFORMATION a, b;
    flac_calls++;
    if (!file_id(wav, a) || !file_id(protected_source, b) ||
        (a.nFileIndexLow == b.nFileIndexLow && a.nFileIndexHigh == b.nFileIndexHigh)) {
        given_original++;
        return error = L"the test keeps the original", Str();
    }
    Str made = flac_from_wav(wav, error, quit);
    if (fail_after) return error = L"the test says no", Str();
    return made;
}
static double test_file_seconds(const Str& path) {
    Sleep(slow_measure);
    return file_seconds(path);
}

// The decoder that copy.cpp reads through, which can be made to take long
struct TestDecoder : Decoder {
    std::unique_ptr<Decoder> real;
    int pieces = 0;
    bool original = false;  // only the original is made slow, not the copy that is read back
    static std::unique_ptr<TestDecoder> open(const Str& path, int channels, int rate) {
        auto file = Decoder::open(path, channels, rate);
        if (!file) return nullptr;
        auto slow = std::make_unique<TestDecoder>();
        slow->real = std::move(file);
        slow->original = path == protected_source;
        return slow;
    }
    int read(float* out, int frames) override {
        if (++pieces == 5 && slow_block && original) Sleep(slow_block);
        return real->read(out, frames);
    }
    bool seek(long long frame) override {
        if (slow_jump) Sleep(slow_jump), late_write = true;
        return real->seek(frame);
    }
    bool broken() const override { return real->broken(); }
    int source_channels() const override { return real->source_channels(); }
};

#define Decoder TestDecoder
#define file_seconds test_file_seconds
#define flac_from_wav test_flac_from_wav
#include "../src/copy.cpp"
#undef flac_from_wav
#undef file_seconds
#undef Decoder
#undef WriteFile
#undef LoadLibraryExW

using namespace check;

static Str dir;
static int folders = 0;
static bool can_make_m4a = true;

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

static std::string wav_bytes(int channels, int rate, const std::vector<short>& s, int bits = 16, int tag = 1) {
    std::string data(reinterpret_cast<const char*>(s.data()), s.size() * 2);
    return "RIFF" + le(unsigned(36 + data.size()), 4) + "WAVEfmt " + le(16, 4) + le(tag, 2) + le(channels, 2) + le(rate, 4) +
           le(rate * channels * bits / 8, 4) + le(channels * bits / 8, 2) + le(bits, 2) + "data" + le(unsigned(data.size()), 4) + data;
}

// Tones with some noise; each second has its own loudness, so that a copy that is shifted or mixed up shows
static std::vector<short> sound(int channels, int rate, double seconds, double left = 441.3, double right = 1000) {
    std::vector<short> out(size_t(seconds * rate) * channels);
    unsigned seed = 1;
    for (size_t i = 0; i < out.size(); i++) {
        const size_t frame = i / channels;
        const double loud = 4000 + 2500 * double(frame / rate % 4);
        seed = seed * 1103515245 + 12345;
        out[i] = short(loud * sin(2 * 3.14159265358979 * (i % channels ? right : left) * double(frame) / rate) + int(seed >> 16 & 511) - 256);
    }
    return out;
}

struct Made {  // an original, and whether it is still the same
    Str folder_path, path;
    std::string bytes;
    bool intact() const { return get(path) == bytes; }
};
static Made source(const std::string& bytes, const wchar_t* name = L"in.wav") {
    Made s{folder(), L"", bytes};
    s.path = s.folder_path + L"\\" + name;
    put(s.path, bytes);
    protected_source = s.path;
    return s;
}

static std::vector<short> decode(const Str& path, int channels, int rate = RATE) {
    std::vector<short> out;
    auto file = Decoder::open(path, channels, rate);
    if (!file) return out;
    float block[2048];
    for (int n; (n = file->read(block, 1024)) > 0;)
        for (int i = 0; i < n * channels; i++) out.push_back(short(std::clamp(lrintf(block[i] * 32768), -32768l, 32767l)));
    return out;
}

static std::vector<short> part(const std::vector<short>& s, int channels, long long from, long long to) {
    return std::vector<short>(s.begin() + from * channels, s.begin() + to * channels);
}

// How loud a pitch is in one channel of the middle of the sound
static double pitch(const std::vector<short>& s, int channels, int channel, int rate, double hertz) {
    const int count = int(s.size()) / channels, edge = std::min(count / 4, rate / 4);
    double a = 0, b = 0;
    for (int i = edge; i < count - edge; i++) {
        const double at = 2 * 3.14159265358979 * hertz * i / rate, v = s[size_t(i) * channels + channel];
        a += v * sin(at), b += v * cos(at);
    }
    return count > 2 * edge ? 2 * hypot(a, b) / (count - 2 * edge) : 0;
}

struct Copy { Str saved, error; int percent = -1; };
static Copy copy(const Made& s, CopyKind kind, const wchar_t* target, double start = 0, double end = -1, Piece piece = {},
                 const volatile bool* quit = nullptr) {
    Copy c;
    volatile int percent = -1;
    c.saved = save_copy(s.path, piece, start, end, s.folder_path + L"\\" + target, kind, c.error, quit, &percent);
    c.percent = percent;
    return c;
}

// ---------------------------------------------------------------- FLAC

static void flac_is_exact() {
    auto s = sound(2, 44100, 5.3);
    const short edges[] = {-32768, 32767, -32767, 32766, 20000, -25000};  // the whole range, not only quiet sound
    std::copy(edges, edges + 6, s.begin() + 1000);
    Made in = source(wav_bytes(2, 44100, s));
    const Copy c = copy(in, CopyKind::Flac, L"out.flac");
    CHECK(c.saved == in.folder_path + L"\\out.flac" && c.error.empty() && c.percent == 100, "a FLAC under the wanted name, at 100 %");
    CHECK(!c.saved.empty() && get(c.saved).compare(0, 4, "fLaC") == 0 && decode(c.saved, 2) == s, "the FLAC to equal the source sample for sample");
    CHECK(in.intact(), "the original to stay byte for byte the same");
    CHECK(listing(in.folder_path) == L"in.wav|out.flac|", "nothing but the copy to be added");
    CHECK(flac_calls >= 1 && !given_original, "flac_from_wav never to be given the original");
}

static void flac_parts_and_tracks() {
    const auto s = sound(1, 48000, 5);
    Made in = source(wav_bytes(1, 48000, s));
    Copy c = copy(in, CopyKind::Flac, L"part.flac", 1, 2.5);
    CHECK(!c.saved.empty() && decode(c.saved, 1, 48000) == part(s, 1, 48000, 120000), "1 s to 2.5 s of a 48 kHz WAV, exactly, still at 48 kHz");
    const Piece track{44100, 3 * 44100, L"track"};  // 1 s to 3 s, counted at 44.1 kHz as cue sheets are
    c = copy(in, CopyKind::Flac, L"track.flac", 0, -1, track);
    CHECK(!c.saved.empty() && decode(c.saved, 1, 48000) == part(s, 1, 48000, 144000), "a whole cue track, exactly");
    c = copy(in, CopyKind::Flac, L"in track.flac", .5, 9, track);
    CHECK(!c.saved.empty() && decode(c.saved, 1, 48000) == part(s, 1, 72000, 144000), "a part of a cue track to end where the track does");
    c = copy(in, CopyKind::Flac, L"to end.flac", 4, -1);
    CHECK(!c.saved.empty() && decode(c.saved, 1, 48000) == part(s, 1, 192000, 240000), "a part to the end of the file");
    const Str before = listing(in.folder_path);
    c = copy(in, CopyKind::Flac, L"none.flac", 2, -1, track);
    CHECK(c.saved.empty() && c.error == L"There is nothing to save in this part.", "a start past the track to be refused");
    c = copy(in, CopyKind::Flac, L"none.flac", 7, 8);
    CHECK(c.saved.empty() && c.error == L"There is nothing to save in this part.", "a start past the file to be refused");
    CHECK(listing(in.folder_path) == before && in.intact() && !given_original, "nothing left behind, and the original as it was");
}

static void what_can_be_copied() {
    const std::vector<short> s(8820);
    const Str f = folder();
    Str why;
    auto refused = [&](const std::string& bytes, const wchar_t* words, const char* what) {
        const Str path = f + L"\\x";
        put(path, bytes);
        const bool no = !can_copy(path, CopyKind::Flac, why) && why.find(words) != Str::npos;
        Str error;
        const bool saved = !save_copy(path, {}, 0, -1, f + L"\\y.flac", CopyKind::Flac, error).empty();
        check::that(no && !saved && error == why && listing(f) == L"x|", what, __FILE__, __LINE__);
    };
    refused("ID3\3\0\0\0\0\0\0 not a WAV", L"only be made from a WAV file", "a FLAC copy of an MP3 to be refused, with the reason");
    refused(wav_bytes(2, 44100, s, 8), L"16-bit", "a FLAC copy of an 8-bit WAV to be refused");
    refused(wav_bytes(2, 44100, s, 32, 3), L"16-bit", "a FLAC copy of a float WAV to be refused");
    refused(wav_bytes(6, 44100, s), L"mono or stereo", "a FLAC copy of 6 channels to be refused");
    refused(wav_bytes(2, 96000, s), L"44.1 or 48 kHz", "a FLAC copy of 96 kHz to be refused");
    put(f + L"\\x", wav_bytes(2, 44100, s));
    CHECK(can_copy(f + L"\\x", CopyKind::Flac, why) && why.empty(), "a 16-bit WAV to be accepted for FLAC");
    CHECK(!can_copy(L"http://127.0.0.1/a.mp3", CopyKind::M4a, why) && why == L"A radio station cannot be copied.", "a station to be refused");
    CHECK(!can_copy(f + L"\\none.wav", CopyKind::M4a, why) && why == L"The file is no longer there.", "a missing file to be refused");
    put(f + L"\\x", "this is no sound at all, only some words");
    const Copy c = copy(Made{f, f + L"\\x", ""}, CopyKind::M4a, L"z.m4a");
    CHECK(c.saved.empty() && (c.error == CANNOT_READ || !can_make_m4a) && listing(f) == L"x|", "an unreadable file to give an error and nothing");

    // "Extensible" WAV, as other programs write 16-bit: a longer format block
    std::string plain = wav_bytes(2, 44100, sound(2, 44100, 1)), extra = le(22, 2) + le(16, 2) + le(3, 4) + le(1, 2) +
        std::string("\0\0\0\0\x10\0\x80\0\0\xaa\0\x38\x9b\x71", 14);
    std::string long_one = plain.substr(0, 36) + extra + plain.substr(36);
    long_one.replace(4, 4, le(unsigned(long_one.size() - 8), 4)).replace(16, 4, le(40, 4)).replace(20, 2, le(0xfffe, 2));
    Made in = source(long_one);
    const Copy e = copy(in, CopyKind::Flac, L"e.flac");
    CHECK(!e.saved.empty() && decode(e.saved, 2) == sound(2, 44100, 1) && in.intact(), "an extensible 16-bit WAV to become an exact FLAC");
}

// ---------------------------------------------------------------- M4A

static unsigned big16(const std::string& d, size_t at) { return unsigned(static_cast<unsigned char>(d[at])) << 8 | static_cast<unsigned char>(d[at + 1]); }

static void says(const Str& path, int channels, int rate, double seconds, int bytes_a_second, const char* what) {
    const std::string d = get(path);
    const size_t at = d.find("mp4a");
    const bool format = at != std::string::npos && at + 32 < d.size() && big16(d, at + 20) == unsigned(channels) && big16(d, at + 28) == unsigned(rate);
    const double per = double(d.size()) / seconds;
    check::that(format && per > bytes_a_second * .8 && per < bytes_a_second * 1.25, what, __FILE__, __LINE__);
}

static void m4a_keeps_the_sound() {
    const auto s = sound(2, 44100, 8);
    Made in = source(wav_bytes(2, 44100, s));
    Copy c = copy(in, CopyKind::M4a, L"out.m4a");
    CHECK(c.saved == in.folder_path + L"\\out.m4a" && c.error.empty() && c.percent == 100, "an M4A under the wanted name, at 100 %");
    says(c.saved, 2, 44100, 8, 20000, "stereo at 44.1 kHz and about 160 kbit/s");
    auto got = decode(c.saved, 2);
    CHECK(llabs(static_cast<long long>(got.size() / 2) - 8 * 44100) <= 4410, "the length to 0.1 s");
    CHECK(pitch(got, 2, 0, 44100, 441.3) > 3000 && pitch(got, 2, 1, 44100, 1000) > 3000 && pitch(got, 2, 0, 44100, 1000) < 300 &&
          pitch(got, 2, 1, 44100, 441.3) < 300, "each tone in its own channel");
    CHECK(in.intact() && listing(in.folder_path) == L"in.wav|out.m4a|", "only the copy added, the original as it was");

    const auto mono = sound(1, 48000, 6, 2000);
    Made one = source(wav_bytes(1, 48000, mono));
    c = copy(one, CopyKind::M4a, L"mono.m4a");
    CHECK(!c.saved.empty(), "a mono 48 kHz file to be copied");
    says(c.saved, 1, 48000, 6, 12000, "mono at 48 kHz and about 96 kbit/s");
    CHECK(pitch(decode(c.saved, 1, 48000), 1, 0, 48000, 2000) > 3000 && one.intact(), "its tone, and the original as it was");

    std::vector<short> three;  // 3 s of each of three pitches
    for (double hertz : {500., 1500., 3000.}) {
        const auto x = sound(2, 44100, 3, hertz, hertz);
        three.insert(three.end(), x.begin(), x.end());
    }
    Made parts = source(wav_bytes(2, 44100, three));
    auto is = [&](const Copy& made, double hertz, long long frames, const char* what) {
        const auto g = decode(made.saved, 2);
        check::that(!made.saved.empty() && llabs(static_cast<long long>(g.size() / 2) - frames) <= 4410 && pitch(g, 2, 0, 44100, hertz) > 3000,
                    what, __FILE__, __LINE__);
    };
    is(copy(parts, CopyKind::M4a, L"part.m4a", 3, 6), 1500, 3 * 44100, "the marked part, and only it");
    is(copy(parts, CopyKind::M4a, L"track.m4a", 0, -1, Piece{6 * 44100, -1, L"t"}), 3000, 3 * 44100, "a cue track to the end of the file");
    is(copy(parts, CopyKind::M4a, L"in track.m4a", 1, 2, Piece{3 * 44100, 6 * 44100, L"t"}), 1500, 44100, "a part of a cue track");
    const Copy tiny = copy(parts, CopyKind::M4a, L"tiny.m4a", 1, 1.05);
    CHECK(!tiny.saved.empty(), "a part of 50 ms to be saved too");
    CHECK(parts.intact(), "the original to stay byte for byte the same");

    // From other files: a 48 kHz FLAC keeps its rate, and six channels become two
    Made flac48 = source(wav_bytes(1, 48000, mono));
    const Copy made = copy(flac48, CopyKind::Flac, L"x.flac");
    Made from = source(get(made.saved), L"in.flac");
    c = copy(from, CopyKind::M4a, L"from flac.m4a");
    CHECK(!c.saved.empty() && from.intact(), "a FLAC to be copied to an M4A");
    says(c.saved, 1, 48000, 6, 12000, "a 48 kHz FLAC to stay at 48 kHz");
    Made six = source(wav_bytes(6, 44100, sound(6, 44100, 3)));
    c = copy(six, CopyKind::M4a, L"six.m4a");
    CHECK(!c.saved.empty() && six.intact(), "six channels to be copied");
    says(c.saved, 2, 44100, 3, 20000, "as stereo");

    // A copy of a copy: from a file that is not WAV
    Made again = source(get(tiny.saved), L"in.m4a");
    CHECK(!copy(again, CopyKind::M4a, L"again.m4a").saved.empty() && again.intact(), "an M4A to be copied to an M4A");
}

static void the_check_refuses() {
    constexpr int R = 44100;
    auto levels = [](const std::vector<short>& s) {
        Loudness l;
        l.add(s.data(), int(s.size()), 1, R);
        return l;
    };
    std::vector<short> s(size_t(R) * 3);
    for (size_t i = 0; i < s.size(); i++) s[i] = short((i / R == 1 ? 8000 : 2000) * (i % 2 ? 1 : -1));
    auto scaled = [&](size_t from, size_t to, double by) {
        auto x = s;
        for (size_t i = from; i < to; i++) x[i] = short(x[i] * by);
        return x;
    };
    const Loudness src = levels(s);
    auto passes = [](const Loudness& a, const Loudness& b, int channels, int rate) { return alike(a, b, channels, rate) == Match::same; };
    CHECK(passes(src, levels(s), 1, R), "the same sound to pass");
    CHECK(passes(src, levels(scaled(0, s.size(), .8)), 1, R), "2 dB quieter to pass");
    CHECK(!passes(src, levels(scaled(0, s.size(), .6)), 1, R), "4.4 dB quieter to be refused");
    CHECK(!passes(src, levels(scaled(R, 2 * R, .5)), 1, R), "one second 6 dB too quiet to be refused");
    CHECK(!passes(src, levels(scaled(0, R, 2)), 1, R), "one second 6 dB too loud to be refused");
    CHECK(!passes(src, levels(scaled(2 * R, 3 * R, 0)), 1, R), "a silent second to be refused");
    std::vector<short> late(2112);  // the encoder's delay, with its silence
    late.insert(late.end(), s.begin(), s.end());
    CHECK(passes(src, levels(late), 1, R), "sound that starts 2112 frames late to pass");
    std::vector<short> longer = s, shorter = s;
    longer.resize(s.size() + R / 5), shorter.resize(s.size() - R / 5);
    CHECK(!passes(src, levels(longer), 1, R) && !passes(src, levels(shorter), 1, R), "0.2 s more or less to be refused");

    // Digital silence is no copy of a quiet recording; far below that, nothing is left to miss
    auto tone = [&](double dbfs, double hertz) {
        std::vector<short> x(size_t(R) * 3);
        for (size_t i = 0; i < x.size(); i++) x[i] = short(lrint(32768 * pow(10, dbfs / 20) * sqrt(2.) * sin(2 * 3.14159265358979 * hertz * i / R)));
        return levels(x);
    };
    const Loudness nothing = levels(std::vector<short>(size_t(R) * 3));
    CHECK(!passes(tone(-57, 300), nothing, 1, R) && !passes(tone(-68, 300), nothing, 1, R), "silence to be refused for a quiet recording");
    CHECK(passes(tone(-85, 300), nothing, 1, R), "silence to pass for sound below -75 dBFS");
    CHECK(passes(nothing, tone(-63, 300), 1, R), "a little noise in place of silence to pass");
    CHECK(alike(tone(-20, 19000), nothing, 1, R) == Match::high && alike(tone(-20, 1000), nothing, 1, R) == Match::different,
          "lost sound above 16 kHz to be told apart from other lost sound");
}

static void a_wrong_m4a_is_not_kept() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 6)));
    const Copy good = copy(in, CopyKind::M4a, L"good.m4a");
    std::atomic<unsigned> ticks{0};
    std::atomic<int> percent{0};
    Loudness other;
    const auto quiet = sound(2, 44100, 6);
    std::vector<short> half = quiet;
    for (short& v : half) v = short(v / 2);
    other.add(half.data(), int(half.size() / 2), 2, 44100);
    Loudness same;
    same.add(quiet.data(), int(quiet.size() / 2), 2, 44100);
    CHECK(same_loudness(good.saved, same, 2, 44100, nullptr, ticks, percent) == Match::same, "the M4A to read back as what went in");
    CHECK(same_loudness(good.saved, other, 2, 44100, nullptr, ticks, percent) != Match::same, "an M4A that is 6 dB off to be refused");

    // All the way through: the drive keeps rubbish and reports nothing
    const Str before = listing(in.folder_path);
    garble = true;
    const Copy c = copy(in, CopyKind::M4a, L"rubbish.m4a");
    garble = false;
    CHECK(c.saved.empty() && c.error == L"The M4A file did not come out right, so it was not kept." && listing(in.folder_path) == before,
          "a written file that is not the sound to be noticed and removed");

    // A stretch of the file itself is wiped
    std::string m4a = get(good.saved);
    for (size_t i = m4a.size() / 4; i < m4a.size() / 2; i++) m4a[i] = 0;
    put(in.folder_path + L"\\bad.m4a", m4a);
    CHECK(same_loudness(in.folder_path + L"\\bad.m4a", same, 2, 44100, nullptr, ticks, percent) != Match::same, "an M4A with a wiped stretch to be refused");
}

static void quiet_and_high_sound() {
    for (const double dbfs : {-57., -65., -72.}) {
        auto s = sound(1, 44100, 3, 300);
        for (short& v : s) v = short(lrint(v * pow(10, dbfs / 20) * 32768 / 4600));
        Made in = source(wav_bytes(1, 44100, s));
        CHECK(!copy(in, CopyKind::M4a, L"q.m4a").saved.empty(), "a very quiet recording to be copied to M4A");
    }
    std::vector<short> s(3 * 44100);
    for (size_t i = 0; i < s.size(); i++) s[i] = short(16000 * sin(2 * 3.14159265358979 * 20000 * i / 44100));
    Made in = source(wav_bytes(1, 44100, s));
    const Copy c = copy(in, CopyKind::M4a, L"high.m4a");
    CHECK(c.saved.empty() && c.error.find(L"above 16 kHz") != Str::npos && listing(in.folder_path) == L"in.wav|",
          "a 20 kHz tone, which the encoder leaves out, to be refused with that reason");
}

static void slow_drive() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 2)));
    copy_patience = 20;  // 2 s; ten times that while the original is read
    slow_measure = 3000;
    const Copy c = copy(in, CopyKind::M4a, L"slow.m4a");
    slow_measure = 0, copy_patience = 300;
    CHECK(!c.saved.empty() && c.error.empty(), "an original that is slow to measure not to count as Windows hanging");
    copy_patience = 20;
    slow_jump = 3000;
    const Copy jumped = copy(in, CopyKind::M4a, L"jump.m4a", 1);
    slow_jump = 0, late_write = false;
    CHECK(!jumped.saved.empty() && jumped.error.empty(), "a slow jump to the part not to count as Windows hanging");
    slow_block = 3000;
    const Copy halted = copy(in, CopyKind::M4a, L"block.m4a");
    slow_block = 0, copy_patience = 300;
    CHECK(!halted.saved.empty() && halted.error.empty(), "one slow piece half way through the sound not to count as Windows hanging");
}

// ---------------------------------------------------------------- the FLAC against the original

static void flac_against_the_original() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 3)));
    const Str before = listing(in.folder_path);
    flip = 3;
    Copy c = copy(in, CopyKind::Flac, L"x.flac");
    CHECK(!flip && c.saved.empty() && c.error.find(L"not come out the same") != Str::npos && listing(in.folder_path) == before,
          "one bit changed in the temporary WAV: no FLAC, nothing left");
    fail_after = true;
    c = copy(in, CopyKind::Flac, L"x.flac");
    fail_after = false;
    CHECK(c.saved.empty() && c.error == L"The FLAC copy could not be made (the test says no)." && listing(in.folder_path) == before,
          "a FLAC left by flac_from_wav when it fails to be removed");
    int seen = 0, playable = 0;
    at_write = [&] {
        seen++;
        const Str now = listing(in.folder_path);  // "in.wav|" and names of work in progress
        for (size_t at = 0, bar; (bar = now.find(L'|', at)) != Str::npos; at = bar + 1) {
            const Str name = now.substr(at, bar - at);
            if (name != L"in.wav" && (name.size() < 5 || name.compare(name.size() - 5, 5, L".part"))) playable++;
        }
    };
    c = copy(in, CopyKind::Flac, L"x.flac");
    at_write = nullptr;
    CHECK(!c.saved.empty() && seen > 3 && !playable, "only .part files while the work goes on, which a killed program would leave");

    // While the finished FLAC is compared with the original (the percentage is then in the nineties)
    Made longer = source(wav_bytes(2, 44100, sound(2, 44100, 60)));
    volatile int percent = 0;
    std::atomic<bool> done{false};
    int looks = 0, bare = 0;
    std::thread watcher([&] {
        while (!done) {
            const int before = percent;
            const Str now = L"|" + listing(longer.folder_path);
            if (before >= 90 && percent < 100 && now.find(L"|x.flac|") == Str::npos) looks++, bare += now.find(L".flac|") != Str::npos;
            Sleep(1);
        }
    });
    Str error;
    const Str saved = save_copy(longer.path, {}, 0, -1, longer.folder_path + L"\\x.flac", CopyKind::Flac, error, nullptr, &percent);
    done = true;
    watcher.join();
    CHECK(!saved.empty() && looks > 0 && !bare, "no playable file of work in progress while the FLAC is compared");
    CHECK(in.intact(), "the original as it was");

    // A file that happens to have the name flac_from_wav would give its FLAC
    Str others;
    at_write = [&] {
        const Str now = L"|" + listing(in.folder_path);
        const size_t at = now.find(L"|wc"), end = now.find(L".part|", at);
        if (others.empty() && at != Str::npos && end != Str::npos) {
            others = in.folder_path + L"\\" + now.substr(at + 1, end - at - 1) + L".flac";
            put(others, "mine");
        }
    };
    fail_after = true;
    c = copy(in, CopyKind::Flac, L"y.flac");
    fail_after = false;
    at_write = nullptr;
    CHECK(c.saved.empty() && !others.empty() && get(others) == "mine", "a file that was there before the call to be left alone");
}

// ---------------------------------------------------------------- long and odd names

static void long_and_odd_names() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 1)));
    auto deep = [&](size_t length) {
        Str path = in.folder_path;
        while (path.size() < length) {
            path += L"\\" + Str(std::min<size_t>(40, length - path.size() - 1), L'd');
            CreateDirectoryW(path.c_str(), nullptr);
        }
        return path;
    };
    for (const CopyKind kind : {CopyKind::Flac, CopyKind::M4a}) {
        if (kind == CopyKind::M4a && !can_make_m4a) continue;
        Str error;
        const Str room = deep(228), full = deep(245);
        const Str saved = save_copy(in.path, {}, 0, -1, room + L"\\a.x", kind, error);
        CHECK(saved == room + L"\\a.x", "a long folder, with little room left, to be used");
        DeleteFileW(saved.c_str());
        CHECK(save_copy(in.path, {}, 0, -1, full + L"\\a.x", kind, error).empty() && error == L"The folder or file name is too long." &&
                  listing(full).empty(), "a folder too full of letters to be called too long");
    }
    Str error;
    CHECK(save_copy(in.path, {}, 0, -1, in.folder_path + L"\\" + Str(300, L'n') + L".flac", CopyKind::Flac, error).empty() &&
              error == L"The folder or file name is too long." && listing(in.folder_path) == L"in.wav|",
          "a name of 300 letters to be called too long, and nothing left");
    Copy c = copy(in, CopyKind::Flac, L"dot.flac. .");
    CHECK(c.saved == in.folder_path + L"\\dot.flac" && exists(c.saved), "dots and spaces at the end of a name to be dropped");
    c = copy(in, CopyKind::Flac, L"in.wav ");
    CHECK(c.saved == in.folder_path + L"\\in 2.wav" && in.intact(), "the source's name with a space after it to leave the source");
    CreateHardLinkW((in.folder_path + L"\\link.flac").c_str(), in.path.c_str(), nullptr);
    c = copy(in, CopyKind::Flac, L"link.flac");
    CHECK(c.saved == in.folder_path + L"\\link 2.flac" && in.intact() && get(in.folder_path + L"\\link.flac") == in.bytes,
          "another name of the original (a hard link) to be left alone");
}

// ---------------------------------------------------------------- names, failures, quit

static void nothing_is_overwritten() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 2)));
    const Str f = in.folder_path;
    for (const CopyKind kind : {CopyKind::Flac, CopyKind::M4a}) {
        if (kind == CopyKind::M4a && !can_make_m4a) continue;
        const Str end = kind == CopyKind::Flac ? L".flac" : L".m4a", wanted = L"a" + end;
        put(f + L"\\" + wanted, "mine");
        Copy c = copy(in, kind, wanted.c_str());
        CHECK(c.saved == f + L"\\a 2" + end && get(f + L"\\" + wanted) == "mine", "a taken name to get \" 2\"");
        c = copy(in, kind, wanted.c_str());
        CHECK(c.saved == f + L"\\a 3" + end, "and then \" 3\"");
        const Str later = L"b" + end;
        at_write = [&] {
            if (!exists(f + L"\\" + later)) put(f + L"\\" + later, "appeared");
        };
        c = copy(in, kind, later.c_str());
        at_write = nullptr;
        CHECK(c.saved == f + L"\\b 2" + end && get(f + L"\\" + later) == "appeared", "a name that is taken during the work to be left alone");
    }
    const Copy c = copy(in, CopyKind::Flac, L"in.wav");
    CHECK(c.saved == f + L"\\in 2.wav" && in.intact() && !given_original, "the source as target to stay, and the copy to get another name");
    const Copy none = copy(in, CopyKind::Flac, L"missing folder\\x.flac");
    CHECK(none.saved.empty() && none.error == L"That folder does not exist.", "a plain message for a folder that is not there");
}

static void full_disk() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 4)));
    const Str before = listing(in.folder_path);
    auto full = [&](CopyKind kind, long long room, const char* what) {
        disk_left = room;
        const Copy c = copy(in, kind, L"out.x");
        disk_left = -1;
        check::that(c.saved.empty() && c.error.find(L"not enough room") != Str::npos && c.percent < 100 &&
                        listing(in.folder_path) == before && in.intact(), what, __FILE__, __LINE__);
    };
    full(CopyKind::Flac, 0, "a disk full before the WAV starts: an error, nothing left");
    full(CopyKind::Flac, 300000, "a disk full in the temporary WAV: an error, nothing left");
    if (can_make_m4a) {
        // Many times over: Windows' MP4 writer, told of a failed write, hung about one time in five
        copy_patience = 100;
        for (int i = 0; i < 20; i++) full(CopyKind::M4a, 0, "a disk full before the M4A starts: an error, nothing left");
        copy_patience = 300;
        full(CopyKind::M4a, 30000, "a disk full while the M4A is encoded: an error, nothing left");
        full(CopyKind::M4a, 79000, "a disk full as the M4A is finished: an error, nothing left");
    }
    // The WAV fits, and then flac_write.cpp's own file does not
    disk_left = static_cast<long long>(in.bytes.size()) + 100 + 20000;
    const Copy c = copy(in, CopyKind::Flac, L"out.flac");
    disk_left = -1;
    CHECK(c.saved.empty() && c.error == L"There is not enough room on the drive." && listing(in.folder_path) == before && in.intact(),
          "a disk full in the FLAC itself: an error, nothing left");
}

static void quitting() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 20)));
    const Str before = listing(in.folder_path);
    for (const CopyKind kind : {CopyKind::Flac, CopyKind::M4a}) {
        if (kind == CopyKind::M4a && !can_make_m4a) continue;
        volatile bool quit = true;
        Copy c = copy(in, kind, L"q.x", 0, -1, {}, &quit);
        CHECK(c.saved.empty() && c.error == STOPPED && listing(in.folder_path) == before, "quit before the start: stopped, nothing made");
        int all = 0;
        at_write = [&] { all++; };
        c = copy(in, kind, L"count.x");
        at_write = nullptr;
        DeleteFileW(c.saved.c_str());
        CHECK(all > 3, "the copy to be written in pieces");
        if (kind == CopyKind::Flac) {
            std::atomic<int> after{0};
            quit = false;
            at_write = [&] {
                if (quit) after++;
                quit = true;
            };
            c = copy(in, kind, L"q.x", 0, -1, {}, &quit);
            at_write = nullptr;
            CHECK(c.saved.empty() && after <= 3, "quit to end the writing at the next piece, not at the end of the sound");
        }
        for (const int when : {1, all / 4, all / 2, all - 2, all}) {
            std::atomic<int> n{0};
            quit = false;
            at_write = [&] {
                if (++n == when) quit = true, Sleep(150);
            };
            c = copy(in, kind, L"q.x", 0, -1, {}, &quit);
            at_write = nullptr;
            CHECK(c.saved.empty() && c.error == STOPPED && c.percent < 100, "quit during the work: stopped");
            CHECK(listing(in.folder_path) == before, "nothing left behind after quit");
        }
    }
    CHECK(in.intact(), "the original to stay byte for byte the same after every quit");
}

static void source_is_held() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 10)));
    const Str f = in.folder_path;
    for (const CopyKind kind : {CopyKind::Flac, CopyKind::M4a}) {
        if (kind == CopyKind::M4a && !can_make_m4a) continue;
        std::atomic<int> tried{0}, got_in{0};
        at_write = [&] {
            tried++;
            HANDLE h = CreateFileW(in.path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            if (h != INVALID_HANDLE_VALUE) got_in++, CloseHandle(h);
            if (DeleteFileW(in.path.c_str()) || MoveFileW(in.path.c_str(), (f + L"\\moved").c_str())) got_in++;
        };
        const Copy c = copy(in, kind, L"held.x");
        at_write = nullptr;
        CHECK(!c.saved.empty() && tried > 0 && !got_in && in.intact(), "nothing able to change, remove or rename the original during the copy");
        DeleteFileW(c.saved.c_str());
    }
    const Str before = listing(f);
    HANDLE writer = CreateFileW(in.path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    Copy c = copy(in, CopyKind::M4a, L"w.m4a");
    CloseHandle(writer);
    CHECK(c.saved.empty() && c.error.find(L"still writing") != Str::npos && listing(f) == before, "a file that is being written to be refused");

    // A part of the source cannot be read, as when a drive goes away half way
    HANDLE other = CreateFileW(in.path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    for (const CopyKind kind : {CopyKind::Flac, CopyKind::M4a}) {
        if (kind == CopyKind::M4a && !can_make_m4a) continue;
        OVERLAPPED at{};
        at.Offset = DWORD(in.bytes.size() / 2);
        LockFileEx(other, LOCKFILE_EXCLUSIVE_LOCK, 0, 1 << 30, 0, &at);
        c = copy(in, kind, L"lost.x");
        UnlockFileEx(other, 0, 1 << 30, 0, &at);
        CHECK(c.saved.empty() && c.error == PART_UNREADABLE && listing(f) == before, "a source that cannot be read half way: an error, nothing left");
    }
    CloseHandle(other);
    CHECK(in.intact() && !given_original, "the original as it was");
}

static void percent_rises() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 20)));
    for (const CopyKind kind : {CopyKind::Flac, CopyKind::M4a}) {
        if (kind == CopyKind::M4a && !can_make_m4a) continue;
        volatile int percent = 77;  // of an earlier copy
        std::vector<int> seen;
        std::atomic<int> n{0};
        SRWLOCK lock = SRWLOCK_INIT;
        at_write = [&] {
            if (++n % 3) return;
            if (seen.size() < 12) Sleep(150);  // longer than the 0.1 s between two looks
            AcquireSRWLockExclusive(&lock);
            seen.push_back(int(percent));
            ReleaseSRWLockExclusive(&lock);
        };
        Str error;
        const Str saved = save_copy(in.path, {}, 0, -1, in.folder_path + L"\\p.x", kind, error, nullptr, &percent);
        at_write = nullptr;
        bool rising = true;
        int different = 0;
        for (size_t i = 1; i < seen.size(); i++) rising = rising && seen[i] >= seen[i - 1], different += seen[i] != seen[i - 1];
        CHECK(!saved.empty() && percent == 100, "100 % at the end");
        CHECK(!seen.empty() && seen.front() < 50 && rising && different >= 3, "the percentage to start low and rise without going back");
        DeleteFileW(saved.c_str());
    }
}

static void windows_hangs() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 10)));
    const Str before = listing(in.folder_path);
    for (const bool quits : {false, true}) {
        HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr), left = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::atomic<int> n{0};
        volatile bool quit = false;
        copy_patience = quits ? 300 : 100;  // 10 s; a stuck writer goes on taking a piece a second
        at_write = [&] {
            if (++n != 2) return;
            if (quits) quit = true;
            if (WaitForSingleObject(go, 20000) == WAIT_TIMEOUT) SetEvent(left);
        };
        const Copy c = copy(in, CopyKind::M4a, L"h.m4a", 0, -1, {}, &quit);
        const bool gave_up = WaitForSingleObject(left, 0) == WAIT_TIMEOUT;
        CHECK(gave_up && c.saved.empty() && c.error == (quits ? Str(STOPPED) : Str(L"Windows stopped answering while making the M4A file.")),
              "a hang in Windows to be given up, by itself or on quit");
        CHECK(listing(in.folder_path) == before && in.intact(), "nothing left behind by it");
        SetEvent(go);
        Sleep(500);  // the thread that was left ends; what it still does must not bring a file back
        CHECK(listing(in.folder_path) == before, "nothing to appear afterwards");
        at_write = nullptr;
        copy_patience = 300;
        CloseHandle(go), CloseHandle(left);
    }
}

static void without_media_foundation() {
    Made in = source(wav_bytes(2, 44100, sound(2, 44100, 1)));
    const Str before = listing(in.folder_path);
    no_media = true;
    Str why;
    CHECK(!can_copy(in.path, CopyKind::M4a, why) && why == NO_ENCODER, "a plain message when Windows has no Media Foundation");
    const Copy c = copy(in, CopyKind::M4a, L"out.m4a");
    CHECK(c.saved.empty() && c.error == NO_ENCODER && listing(in.folder_path) == before, "the same from save_copy, and nothing made");
    CHECK(can_copy(in.path, CopyKind::Flac, why) && !copy(in, CopyKind::Flac, L"out.flac").saved.empty(), "FLAC to work without it");
    no_media = false;
}

static void speed() {
    for (const CopyKind kind : {CopyKind::M4a, CopyKind::Flac}) {
        Made in = source(wav_bytes(2, 44100, sound(2, 44100, 600)));
        const ULONGLONG began = GetTickCount64();
        const Copy c = copy(in, kind, L"long.x");
        printf("%s of 10 minutes: %.1f s %ls\n", kind == CopyKind::M4a ? "M4A" : "FLAC", double(GetTickCount64() - began) / 1000, c.error.c_str());
    }
}

int wmain(int argc, wchar_t** argv) {
    dir = check::start(argc, argv);
    if (argc > 3) return speed(), 0;
    can_make_m4a = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32) &&
                   LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);

    flac_is_exact();
    flac_parts_and_tracks();
    what_can_be_copied();
    the_check_refuses();
    nothing_is_overwritten();
    full_disk();
    quitting();
    source_is_held();
    percent_rises();
    flac_against_the_original();
    long_and_odd_names();
    without_media_foundation();
    if (can_make_m4a) {
        m4a_keeps_the_sound();
        quiet_and_high_sound();
        slow_drive();
        a_wrong_m4a_is_not_kept();
        windows_hangs();
    } else {
        printf("M4A copies NOT CHECKED\n");
        put(dir + L"\\..\\not-checked.txt", "M4A copies NOT CHECKED\n");
    }
    return check::finish("copy_test");
}
