// What audio_test.cpp and media_test.cpp share: WAV files by hand, the known tone and checks of decoded sound.
// Include it after audio.cpp.
#pragma once
#include <memory>
#include <string>
#include <vector>
#include "check.h"

using namespace check;

inline Str dir;  // made files

// ---------------------------------------------------------------- WAV files by hand

struct Read16 {  // what a WAV file on disk says, read independently of the program
    bool valid = false;  // every header field agrees with the file
    int channels = 0;
    std::vector<short> samples;
};

inline unsigned number(const std::string& d, size_t at, int bytes) {
    unsigned n = 0;
    for (int i = 0; i < bytes; i++) n |= unsigned(static_cast<unsigned char>(d[at + i])) << 8 * i;
    return n;
}

inline Read16 read16(const Str& path) {
    Read16 out;
    std::string d = get(path);
    if (d.size() < 44) return out;
    out.channels = int(number(d, 22, 2));
    unsigned data = number(d, 40, 4), c = unsigned(out.channels);
    out.valid = d.compare(0, 4, "RIFF") == 0 && number(d, 4, 4) == d.size() - 8 && d.compare(8, 8, "WAVEfmt ") == 0 &&
                number(d, 16, 4) == 16 && number(d, 20, 2) == 1 && (c == 1 || c == 2) && number(d, 24, 4) == 44100 &&
                number(d, 28, 4) == 44100 * c * 2 && number(d, 32, 2) == c * 2 && number(d, 34, 2) == 16 &&
                d.compare(36, 4, "data") == 0 && data == d.size() - 44;
    out.samples.resize((d.size() - 44) / 2);
    memcpy(out.samples.data(), d.data() + 44, out.samples.size() * 2);
    return out;
}

inline std::string wav(int tag, int channels, int rate, int bits, const std::string& data) {
    return "RIFF" + le(unsigned(36 + data.size()), 4) + "WAVEfmt " + le(16, 4) + le(tag, 2) + le(channels, 2) + le(rate, 4) +
           le(rate * channels * bits / 8, 4) + le(channels * bits / 8, 2) + le(bits, 2) + "data" + le(unsigned(data.size()), 4) + data;
}

inline std::string bytes(const std::vector<short>& s) { return std::string(reinterpret_cast<const char*>(s.data()), s.size() * 2); }

// ---------------------------------------------------------------- decoding and seeking

// The test tone: 441.3 Hz at 12000 of 32768. The committed samples are this, 3 s and 123 frames of it, in stereo.
constexpr int TONE = 3 * 44100 + 123;
inline double tone(double frame) { return 12000 / 32768. * sin(2 * PI * 441.3 * frame / 44100); }
inline short tone16(int i, int rate = RATE) { return short(12000 * sin(2 * PI * 441.3 * i / rate)); }

inline std::vector<float> decode_all(Decoder& file, int most = 2000000) {  // stereo; stops a runaway decoder
    std::vector<float> out, block(2048);
    for (int n; int(out.size() / 2) < most && (n = file.read(block.data(), 1024)) > 0;) out.insert(out.end(), block.begin(), block.begin() + n * 2);
    return out;
}

// Only the test's own look at Windows decides that M4A and the made formats cannot be checked, never the program's.
inline HMODULE system_library(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }
inline bool media_foundation() { return system_library(L"mfplat.dll") && system_library(L"mfreadwrite.dll"); }

inline void not_checked(const char* what) {  // run.ps1 repeats this in the last line of the run
    printf("%s NOT CHECKED\n", what);
    std::string before = get(dir + L"\\..\\not-checked.txt");
    put(dir + L"\\..\\not-checked.txt", (before == "<no file>" ? "" : before) + what + " NOT CHECKED\n");
}

// Largest difference from the known tone, or (any_start) from a tone of that pitch and level starting at any point, as
// encoders put silence in front. Written so that sound that is not a number fails.
inline bool is_tone(const std::vector<float>& all, int edge, double allowed, bool any_start, const char* what) {
    const int count = int(all.size() / 2);
    if (count <= 2 * edge) return false;
    double s = 0, c = 0;
    for (int i = edge; i < count - edge; i++) s += all[i * 2] * sin(2 * PI * 441.3 * i / RATE), c += all[i * 2] * cos(2 * PI * 441.3 * i / RATE);
    s *= 2. / (count - 2 * edge), c *= 2. / (count - 2 * edge);
    if (any_start && !(fabs(hypot(s, c) - 12000 / 32768.) < allowed)) return false;
    double worst = 0;
    bool ok = true;
    for (int i = edge; i < count - edge; i++) {
        double want = any_start ? s * sin(2 * PI * 441.3 * i / RATE) + c * cos(2 * PI * 441.3 * i / RATE) : tone(i);
        for (int side = 0; side < 2; side++) {
            double error = fabs(all[i * 2 + side] - want);
            if (!(error < allowed)) ok = false;
            if (!(error <= worst)) worst = error;
        }
    }
    if (!ok) printf("     %s: largest error %f\n", what, worst);
    return ok;
}

// frames: the length of the sound. An encoder that pads (any_start) may give up to 6000 more.
inline void format(const Str& path, const char* what, int frames, double allowed, int channels, bool any_start = false) {
    auto file = Decoder::open(path, 2);
    char text[200];
    auto check_that = [&](bool ok, const char* expected, int line) {
        snprintf(text, sizeof text, "%s: %s", what, expected);
        that(ok, text, __FILE__, line);
    };
    check_that(bool(file), "the file to open", __LINE__);
    if (!file) return;
    check_that(file->source_channels() == channels, "the right number of channels", __LINE__);

    std::vector<float> all = decode_all(*file);
    const int count = int(all.size() / 2), most = any_start ? frames + 6000 : frames;
    check_that(count >= frames && count <= most, "the expected number of frames", __LINE__);
    check_that(fabs(file_seconds(path) - double(any_start ? count : frames) / RATE) < (any_start ? 0.15 : 0.05), "the right length in seconds", __LINE__);
    // The outermost frames are left to the codec and the resampler
    check_that(is_tone(all, any_start ? 6000 : 200, allowed, any_start, what), "the known tone", __LINE__);
    if (count < frames || count > most) return;

    for (int at : {100000, 5000, 0, 77777, count - 500, 30000, 30001}) {  // forwards and backwards
        float piece[2048];
        int n = file->seek(at) ? file->read(piece, 1024) : -1;
        bool ok = n == std::min(1024, count - at);
        double off = 0;
        for (int i = 0; i < n * 2; i++) {
            double differs = fabs(piece[i] - all[at * 2 + i]);
            if (!(differs < 0.001)) ok = false, off = differs;
        }
        if (!ok) printf("     %s: seek to %d gave %d frames, off by %f\n", what, at, n, off);
        check_that(ok, "a jump to give the same sound as playing there", __LINE__);
    }
    float piece[2048];
    file->seek(count + 100000);
    check_that(file->read(piece, 1024) == 0, "no sound past the end", __LINE__);
}

// Ends the test with the case's name if it is still going after 20 s: a hang must not pass for a slow run.
struct Watch {
    std::string what;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr), thread;
    explicit Watch(const std::string& w) : what(w) {
        thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
            Watch* w = static_cast<Watch*>(p);
            if (WaitForSingleObject(w->done, 20000) != WAIT_TIMEOUT) return 0;
            printf("FAIL %s: hung\n", w->what.c_str());
            fflush(stdout);
            ExitProcess(1);
        }, this, 0, nullptr);
    }
    ~Watch() {
        SetEvent(done);
        WaitForSingleObject(thread, INFINITE);
        CloseHandle(thread), CloseHandle(done);
    }
};

// Cut off and damaged copies must neither crash, hang nor produce endless sound.
inline void damaged(const Str& good, const char* what) {
    const std::string whole = get(good);
    Str path = dir + L"\\damaged" + good.substr(good.rfind(L'.'));
    unsigned seed = 7;
    auto luck = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
    std::vector<std::string> copies;
    for (size_t n : {size_t(0), size_t(1), size_t(10), size_t(44), size_t(200), size_t(4000), whole.size() / 3, whole.size() - 1})
        copies.push_back(whole.substr(0, n));
    for (int i = 0; i < 40; i++) {
        std::string bad = whole;
        size_t reach = i % 2 ? bad.size() : std::min<size_t>(bad.size(), 300);  // half of them hit the headers
        for (int k = 0; k < 1 + i % 12; k++) bad[luck() % reach] = char(k % 3 ? luck() : 0xFF);
        copies.push_back(bad);
    }
    size_t most = 0;
    for (size_t i = 0; i < copies.size(); i++) {
        const std::string& copy = copies[i];
        Watch watch(std::string(what) + ": damaged copy " + std::to_string(i));
        put(path, copy);
        file_seconds(path);
        auto file = Decoder::open(path, 2);
        if (!file) continue;
        most = std::max(most, decode_all(*file).size() / 2);
        float piece[2048];
        for (long long at : {0ll, 50000ll, 1000000000ll})
            if (file->seek(at)) file->read(piece, 1024);
    }
    char text[200];
    snprintf(text, sizeof text, "%s: cut off and damaged files to be survived, without endless sound", what);
    that(most < 2000000, text, __FILE__, __LINE__);
}
