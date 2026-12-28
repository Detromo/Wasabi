// Saving recordings, clips and decoding. Usage: audio_test.exe <temp folder> <samples folder>
// It includes audio.cpp to reach the recorder's file writing without a microphone. No Player, Recorder or MicLevel is
// made, so no sound device is opened.
#include "../src/audio.cpp"
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <string>
#include <vector>
#include "check.h"

using namespace check;

static Str dir, samples_dir;  // made files; the committed sine_* files

// ---------------------------------------------------------------- WAV files by hand

struct Read16 {  // what a WAV file on disk says, read independently of the program
    bool valid = false;  // every header field agrees with the file
    int channels = 0;
    std::vector<short> samples;
};

static unsigned number(const std::string& d, size_t at, int bytes) {
    unsigned n = 0;
    for (int i = 0; i < bytes; i++) n |= unsigned(static_cast<unsigned char>(d[at + i])) << 8 * i;
    return n;
}

static Read16 read16(const Str& path) {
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

static std::string wav(int tag, int channels, int rate, int bits, const std::string& data) {
    return "RIFF" + le(unsigned(36 + data.size()), 4) + "WAVEfmt " + le(16, 4) + le(tag, 2) + le(channels, 2) + le(rate, 4) +
           le(rate * channels * bits / 8, 4) + le(channels * bits / 8, 2) + le(bits, 2) + "data" + le(unsigned(data.size()), 4) + data;
}

static std::string bytes(const std::vector<short>& s) { return std::string(reinterpret_cast<const char*>(s.data()), s.size() * 2); }

// ---------------------------------------------------------------- saving a recording

static short heard(long long i) { return short(i * 31 % 65521 - 32760); }  // every sample tells its place

static std::vector<short> heard_from(long long from, int n) {
    std::vector<short> out(n);
    for (int i = 0; i < n; i++) out[i] = heard(from + i);
    return out;
}

static Tape* tape(const Str& folder) {
    Tape* t = new Tape;
    t->window = nullptr, t->folder = folder;
    return t;
}

static void recording() {
    Tape* t = tape(dir + L"\\rec\\new folder");
    long long fed = 0, most_lost = 0;
    int saves = 0;
    bool taken = true, headers = true, content = true;
    for (int i = 0; fed < 3 * RATE; i++) {
        int n = 441 + i % 7 * 100;  // packets of different sizes, as from a microphone
        std::vector<short> packet = heard_from(fed, n);
        taken &= t->take(packet.data(), n);
        fed += n;
        std::string disk = get(t->path);  // what would be there after a crash at this moment
        long long kept = disk.size() < 44 ? 0 : (static_cast<long long>(disk.size()) - 44) / 2;
        most_lost = std::max(most_lost, fed - kept);
        if (disk.empty()) continue;  // nothing saved yet
        Read16 now = read16(t->path);
        headers &= now.valid && now.channels == 1;
        content &= now.samples == heard_from(0, int(now.samples.size()));
        if (t->waiting.empty()) saves++;
    }
    CHECK(taken, "every packet to be taken");
    CHECK(saves >= 10, "the recording to be saved as it goes, not only at the end");
    CHECK(headers, "the WAV header to be valid after every save");
    CHECK(content, "the saved samples to be the ones fed in");
    CHECK(most_lost < RATE / 4, "a crash to lose less than a quarter of a second");
    CHECK(t->frames == fed, "the recorded length to count every sample");

    CHECK(t->take(nullptr, RATE / 2), "silence to be taken");
    CHECK(t->save(), "the last save to succeed");
    Str path = t->path;
    t->release();
    std::vector<short> expected = heard_from(0, int(fed));
    expected.resize(size_t(fed) + RATE / 2, 0);
    Read16 whole = read16(path);
    CHECK(whole.valid && whole.samples == expected, "the finished file to hold all samples, silence as zeros");
    auto file = Decoder::open(path, 1);
    std::vector<float> back(expected.size() + 10);
    int n = file ? file->read(back.data(), int(back.size())) : 0;
    bool same = n == int(expected.size());
    for (int i = 0; same && i < n; i++) same = back[i] == expected[i] / 32768.f;
    CHECK(same, "the program's own reader to give back the recording");
}

static void no_overwrite() {
    Str folder = dir + L"\\taken";
    CreateDirectoryW(folder.c_str(), nullptr);
    // Every name that could be chosen in the next half minute is already there
    FILETIME time;
    GetSystemTimeAsFileTime(&time);
    ULARGE_INTEGER from{{time.dwLowDateTime, time.dwHighDateTime}};
    std::vector<Str> old;
    for (int s = -2; s < 30; s++) {
        ULARGE_INTEGER at{};
        at.QuadPart = from.QuadPart + static_cast<long long>(s) * 10000000;
        FILETIME when{at.LowPart, at.HighPart};
        SYSTEMTIME utc, local;
        FileTimeToSystemTime(&when, &utc);
        SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local);
        wchar_t name[40];
        swprintf(name, 40, L"\\%04d-%02d-%02d_%02d-%02d-%02d.wav", local.wYear, local.wMonth, local.wDay, local.wHour, local.wMinute, local.wSecond);
        old.push_back(folder + name);
        put(old.back(), "an earlier recording");
    }
    Tape* t = tape(folder);
    std::vector<short> packet = heard_from(0, RATE / 4);
    CHECK(t->take(packet.data(), RATE / 4), "a recording to start although the usual names are taken");
    Str path = t->path;
    t->release();
    bool intact = true, fresh = !path.empty();
    for (const Str& one : old) intact &= get(one) == "an earlier recording", fresh &= path != one;
    CHECK(intact, "no earlier recording to be changed");
    CHECK(fresh && read16(path).samples == packet, "the new recording to go to a new dated file");

    WaveFile again;
    CHECK(!again.create(old[0], 1) && get(old[0]) == "an earlier recording", "creating a WAV file never to overwrite one");
}

static void failed_writes() {
    std::vector<short> packet = heard_from(0, RATE / 4);

    put(dir + L"\\in the way", "a file");
    Tape* t = tape(dir + L"\\in the way");
    CHECK(!t->take(packet.data(), RATE / 4) && t->path.empty(), "failure when the recording cannot be created");
    t->release();

    t = tape(dir + L"\\broken");
    CHECK(t->take(packet.data(), RATE / 4), "the first save to succeed");
    std::string before = get(t->path);
    CloseHandle(t->file.file);  // from now on every write fails: the handle can only read
    t->file.file = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    SetLastError(0);
    bool wrote = t->take(packet.data(), RATE / 4);
    DWORD why = GetLastError();
    CHECK(!wrote, "a failed write to be reported");
    CHECK(why == ERROR_ACCESS_DENIED, "Windows' reason for the failure (access denied) to be kept");
    CHECK(get(t->path) == before && read16(t->path).valid, "what was saved before to stay a valid file");
    t->release();

    t = tape(dir + L"\\locked");
    CHECK(t->take(packet.data(), RATE / 4), "the first save to succeed");
    HANDLE other = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(LockFile(other, 0, 0, 44, 0), "the test to be able to lock the header");
    CHECK(!t->take(packet.data(), RATE / 4), "a header that cannot be updated to be reported");
    UnlockFile(other, 0, 0, 44, 0);
    CloseHandle(other);
    t->release();

    t = tape(dir + L"\\data locked");  // the samples cannot be written, the header still could be
    CHECK(t->take(packet.data(), RATE / 4), "the first save to succeed");
    before = get(t->path);
    other = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(LockFile(other, DWORD(before.size()), 0, 1 << 20, 0), "the test to be able to lock the space after the sound");
    CHECK(!t->take(packet.data(), RATE / 4), "samples that cannot be written to be reported");
    CHECK(get(t->path) == before && read16(t->path).valid, "the header not to promise samples that were not written");
    UnlockFile(other, DWORD(before.size()), 0, 1 << 20, 0);
    CloseHandle(other);
    t->release();

    WaveFile full;
    CHECK(full.create(dir + L"\\full.wav", 1), "a WAV file to be created");
    full.bytes = 0xffffff00u - 44 - 2;
    SetLastError(0);
    CHECK(!full.write(packet.data(), 2) && GetLastError() == ERROR_FILE_TOO_LARGE, "samples past the WAV size limit to be refused");
}

// ---------------------------------------------------------------- clips

static short left_at(int i) { return short(i * 7 % 20001 - 10000); }

static std::vector<short> stereo(int from, int to) {  // left tells its place, right is its mirror
    std::vector<short> out;
    for (int i = from; i < to; i++) out.push_back(left_at(i)), out.push_back(short(-left_at(i)));
    return out;
}

static std::vector<short> level(int value, int frames) { return std::vector<short>(frames, short(value)); }

static void clips() {
    Str folder = dir + L"\\clips", error;
    CreateDirectoryW(folder.c_str(), nullptr);
    Str source = folder + L"\\talk.wav";
    const std::string original = wav(1, 2, RATE, 16, bytes(stereo(0, 3 * RATE)));
    put(source, original);

    Str clip = save_clip(source, 1, 2, false, false, error);
    CHECK(clip == folder + L"\\talk clip.wav", "the clip beside the source as <name> clip.wav");
    Read16 r = read16(clip);
    CHECK(r.valid && r.channels == 2 && r.samples == stereo(RATE, 2 * RATE), "the clip to hold exactly second 1 to 2, both channels");
    std::string first = get(clip);
    Str second = save_clip(source, 2, -1, false, false, error);
    CHECK(second == folder + L"\\talk clip 2.wav" && get(clip) == first, "a second clip under a new name, the first untouched");
    CHECK(read16(second).samples == stereo(2 * RATE, 3 * RATE), "a clip to the end to hold the last second");

    put(folder + L"\\talk cut.wav", "mine");
    Str cut = save_clip(source, 1, 2, true, false, error);
    CHECK(cut == folder + L"\\talk cut 2.wav" && get(folder + L"\\talk cut.wav") == "mine", "an existing file never to be overwritten");
    r = read16(cut);
    CHECK(r.valid && r.samples.size() == size_t(2 * RATE) * 2, "cutting out one second of three to leave two");
    if (r.samples.size() == size_t(2 * RATE) * 2) {
        const int join = RATE, fade = 220;  // 5 ms fade on each side of the cut
        std::vector<short> head(r.samples.begin(), r.samples.begin() + (join - fade) * 2);
        std::vector<short> tail(r.samples.begin() + (join + fade) * 2, r.samples.end());
        CHECK(head == stereo(0, join - fade), "everything before the cut unchanged");
        CHECK(tail == stereo(2 * RATE + fade, 3 * RATE), "everything after the cut unchanged");
        CHECK(r.samples[(join - 1) * 2] == 0 && r.samples[join * 2] == 0, "the cut edges to fade to silence");
        CHECK(abs(r.samples[(join + 110) * 2] - left_at(2 * RATE + 110) / 2) <= 1, "half the level half way through the fade");
    }
    CHECK(get(source) == original, "the original to stay byte for byte the same");

    Str quiet = folder + L"\\quiet.wav";
    put(quiet, wav(1, 1, RATE, 16, bytes(level(4000, RATE))));
    r = read16(save_clip(quiet, 0, -1, false, true, error));
    CHECK(r.valid && r.channels == 1 && r.samples.size() == size_t(RATE) && r.samples[RATE / 2] == 32000,
          "boost to bring a peak of 4000 to 32000, a mono clip staying mono");
    put(quiet, wav(1, 1, RATE, 16, bytes(level(100, RATE))));
    r = read16(save_clip(quiet, 0, -1, false, true, error));
    CHECK(r.samples.size() == size_t(RATE) && r.samples[RATE / 2] == 2000, "boost to stop at 20 times");

    auto count = [&] {
        WIN32_FIND_DATAW found;
        HANDLE search = FindFirstFileW((folder + L"\\*").c_str(), &found);
        int n = 0;
        do n++; while (FindNextFileW(search, &found));
        FindClose(search);
        return n;
    };
    int files = count();
    CHECK(save_clip(source, 0, -1, true, false, error).empty() && error == L"nothing would be left", "an error when everything is cut out");
    CHECK(save_clip(source, 10, 11, false, false, error).empty() && error == L"nothing would be left", "an error for a part past the end");
    CHECK(save_clip(folder + L"\\none.wav", 0, 1, false, false, error).empty() && error == L"the file cannot be read", "an error for a missing file");
    CHECK(count() == files, "failed clips to leave no file behind");
}

// ---------------------------------------------------------------- decoding and seeking

// The test tone: 441.3 Hz at 12000 of 32768. The committed samples are this, 3 s and 123 frames of it, in stereo.
constexpr int TONE = 3 * 44100 + 123;
static double tone(double frame) { return 12000 / 32768. * sin(2 * PI * 441.3 * frame / 44100); }
static short tone16(int i, int rate = RATE) { return short(12000 * sin(2 * PI * 441.3 * i / rate)); }

static std::vector<float> decode_all(Decoder& file, int most = 2000000) {  // stereo; stops a runaway decoder
    std::vector<float> out, block(2048);
    for (int n; int(out.size() / 2) < most && (n = file.read(block.data(), 1024)) > 0;) out.insert(out.end(), block.begin(), block.begin() + n * 2);
    return out;
}

// Only the test's own look at Windows decides that M4A and the made formats cannot be checked, never the program's.
static HMODULE system_library(const wchar_t* name) { return LoadLibraryExW(name, nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32); }
static bool media_foundation() { return system_library(L"mfplat.dll") && system_library(L"mfreadwrite.dll"); }

static void not_checked(const char* what) {  // run.ps1 repeats this in the last line of the run
    printf("%s NOT CHECKED\n", what);
    std::string before = get(dir + L"\\..\\not-checked.txt");
    put(dir + L"\\..\\not-checked.txt", (before == "<no file>" ? "" : before) + what + " NOT CHECKED\n");
}

// Largest difference from the known tone, or (any_start) from a tone of that pitch and level starting at any point, as
// encoders put silence in front. Written so that sound that is not a number fails.
static bool is_tone(const std::vector<float>& all, int edge, double allowed, bool any_start, const char* what) {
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
static void format(const Str& path, const char* what, int frames, double allowed, int channels, bool any_start = false) {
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

// Damage that once made Media Foundation wait for ever while opening: the version of the index at the end of a file in
// fragments.
static void damaged_index(const Str& good) {
    std::string bad = get(good);
    size_t at = bad.rfind("tfra");
    CHECK(at != std::string::npos && at + 4 < bad.size(), "the fragmented MP4 to end with an index");
    if (at == std::string::npos || at + 4 >= bad.size()) return;
    bad[at + 4] = char(178);
    Str path = dir + L"\\damaged index.mp4";
    put(path, bad);
    Watch watch("fragmented MP4 with a damaged index");
    auto file = Decoder::open(path, 2);
    CHECK(file && decode_all(*file).size() / 2 >= size_t(TONE), "a file with a damaged index to play all the same");
}

// Everything after the index used to be cut off, although sound can follow it: the index moved to the middle.
static void moved_index(const Str& good) {
    std::string whole = get(good);
    size_t at = whole.rfind("mfra"), middle = 0;
    for (int i = 0; i < 3 && middle != std::string::npos; i++) middle = whole.find("moof", middle + 1);
    CHECK(at != std::string::npos && at > 4 && middle != std::string::npos && middle < at, "the fragmented MP4 to have fragments and an index");
    if (at == std::string::npos || middle == std::string::npos || middle >= at) return;
    const std::string index = whole.substr(at - 4);
    whole.resize(at - 4);
    whole.insert(middle - 4, index);
    Str path = dir + L"\\moved index.mp4";
    put(path, whole);
    Watch watch("fragmented MP4 with the index in the middle");
    auto file = Decoder::open(path, 2);
    CHECK(file && decode_all(*file).size() / 2 >= size_t(TONE), "a file with its index in the middle to play fully");
}

static int files_like(const Str& pattern) {
    WIN32_FIND_DATAW found;
    HANDLE search = FindFirstFileW(pattern.c_str(), &found);
    if (search == INVALID_HANDLE_VALUE) return 0;
    int n = 0;
    do n++; while (FindNextFileW(search, &found));
    FindClose(search);
    return n;
}

// A clip of a file that can only partly be read must not pass for saved.
struct Cut { double start, end; bool remove, boost; const char* what; };

static void broken_clips(const Str& path, const char* damage, std::initializer_list<Cut> cuts) {
    const std::string original = get(path);
    const int before = files_like(dir + L"\\*");
    char text[200];
    for (const Cut& c : cuts) {
        Watch watch(std::string(damage) + ": " + c.what);
        Str error, saved = save_clip(path, c.start, c.end, c.remove, c.boost, error);
        snprintf(text, sizeof text, "%s, %s: an error that part of the file cannot be read", damage, c.what);
        that(saved.empty() && error == L"part of the file cannot be read", text, __FILE__, __LINE__);
        if (!saved.empty()) DeleteFileW(saved.c_str());
    }
    snprintf(text, sizeof text, "%s: no clip and no unfinished file to be left behind", damage);
    that(files_like(dir + L"\\*") == before, text, __FILE__, __LINE__);
    snprintf(text, sizeof text, "%s: the damaged original to stay byte for byte the same", damage);
    that(get(path) == original, text, __FILE__, __LINE__);
}

// A header that states less than there is: the file plays to the end, but a jump past the stated end is refused.
static void short_header(const Str& good) {
    std::string bad = get(good);
    const size_t at = bad.find("mvhd");  // the length of the whole movie; version 1 has 64-bit times
    const bool known = at != std::string::npos && at + 36 <= bad.size() && bad[at + 4] == 1;
    CHECK(known, "the fragmented MP4 to state its length as Windows writes it");
    if (!known) return;
    bad.replace(at + 28, 8, be(0, 4) + bad.substr(at + 24, 4));  // as many units as one second has
    Str path = dir + L"\\short header.mp4";
    put(path, bad);
    {
        Watch watch("fragmented MP4 whose header states too little");
        auto file = Decoder::open(path, 2);
        CHECK(file && decode_all(*file).size() / 2 >= size_t(TONE), "a file whose header states too little to play fully");
    }
    broken_clips(path, "header states too little",
                 {{1.5, 2, true, false, "cutting a part out"}, {1.5, 2, true, true, "cutting a part out, boosted"},
                  {2.5, 2.9, false, false, "a clip past the stated end"}});
}

// A file that has lost its end: a jump into what is missing is refused.
static void lost_end(const Str& good) {
    const std::string whole = get(good);
    Str path = dir + L"\\lost end.wma";
    put(path, whole.substr(0, whole.size() * 2 / 5));
    broken_clips(path, "WMA without its end",
                 {{2.5, 2.9, true, false, "cutting a part out"}, {2.5, 2.9, true, true, "cutting a part out, boosted"}});

    put(path, whole);
    Watch watch("WMA that loses its end while open");
    auto file = Decoder::open(path, 2);
    CHECK(bool(file), "the whole WMA to open");
    if (!file) return;
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER to{};
    to.QuadPart = static_cast<long long>(whole.size() / 2);
    const bool cut = h != INVALID_HANDLE_VALUE && SetFilePointerEx(h, to, nullptr, FILE_BEGIN) && SetEndOfFile(h);
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    CHECK(cut, "the test to be able to cut the open file short");
    float piece[2048];
    file->seek(120000);
    CHECK(file->read(piece, 1024) == 0 && file->broken(), "a refused jump before the end to count as damage");
}

// Playing must not go on into the next file as if this one had ended: the player then says that it cannot be read.
static void broken_play(const Str& bad, const Str& good) {
    Watch watch("playing a file with a damaged frame length");
    auto engine = std::make_unique<Engine>();
    engine->now.source.token = 1, engine->next.source.token = 2;
    engine->now.file = Decoder::open(bad, 2), engine->next.file = Decoder::open(good, 2);
    CHECK(engine->now.file && engine->next.file, "both files to open");
    if (!engine->now.file || !engine->next.file) return;
    engine->jump(0);
    std::vector<float> block(2048);
    for (int i = 0; i < 1000 && engine->join_at < 0 && engine->render(block.data(), 1024) > 0; i++) {}
    CHECK(engine->join_at < 0 && engine->now.source.token == 1 && engine->now.file->broken(), "a broken file not to be joined to the next");
}

// Damage that once made Media Foundation wait for ever after a jump: how long one sound frame in the fourth fragment
// lasts. The program has to give up on it, and open other files as before.
static void damaged_length(const Str& good) {
    std::string bad = get(good);
    size_t at = 0;
    for (int i = 0; i < 4 && at != std::string::npos; i++) at = bad.find("moof", at + 1);
    if (at != std::string::npos) at = bad.find(std::string("\0\0\4\0", 4), at + 200);  // 1024, as written for every frame
    CHECK(at != std::string::npos, "the fragmented MP4 to have a fourth fragment with frame lengths");
    if (at == std::string::npos) return;
    bad[at] = char(195);
    Str path = dir + L"\\damaged length.mp4";
    put(path, bad);
    // Above normal, as the player is: a call is then given up sooner, so that this does not take long
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_ABOVE_NORMAL);
    broken_clips(path, "damaged frame length",
                 {{1.5, 2, true, false, "cutting a part out"}, {1.5, 2, true, true, "cutting a part out, boosted"},
                  {0.5, 2.9, false, false, "a clip"}, {2.5, 2.9, false, true, "a boosted clip past the damage"}});
    broken_play(path, good);
    Watch watch("fragmented MP4 with a damaged frame length");
    auto file = Decoder::open(path, 2);
    CHECK(bool(file), "a file with a damaged frame length to open");
    if (!file) return;
    size_t count = decode_all(*file).size() / 2;
    CHECK(count > 0 && count < size_t(TONE), "what comes before the damaged frame to play");
    float piece[2048];
    CHECK(file->seek(0) && file->read(piece, 1024) >= 0, "a jump in a file that was given up to be survived");
    HANDLE alone = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);  // shared with nobody
    CHECK(alone != INVALID_HANDLE_VALUE, "a file that was given up to be let go of");
    if (alone != INVALID_HANDLE_VALUE) CloseHandle(alone);
    file.reset();
    auto next = Decoder::open(good, 2);
    CHECK(next && decode_all(*next).size() / 2 >= size_t(TONE) && !next->broken(), "the next file to play as before");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_NORMAL);
}

// Cut off and damaged copies must neither crash, hang nor produce endless sound.
static void damaged(const Str& good, const char* what) {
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

// ---------------------------------------------------------------- files made by Windows' own encoders

// Missing from this compiler's headers
static const GUID ALAC = {0x00006c61, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71}};
static const GUID FRAGMENTED_MP4 = {0x9ba876f1, 0x419f, 0x4b77, {0xa1, 0xe0, 0x35, 0x95, 0x9d, 0x9d, 0x40, 0x04}};

enum class Made { yes, no_encoder, failed };

// Writes the test tone in stereo with Media Foundation's writer. container: needed where the name does not say it.
static Made encode(const Str& path, const GUID& codec, const GUID* container) {
    HMODULE plat = system_library(L"mfplat.dll"), rw = system_library(L"mfreadwrite.dll"), mf = system_library(L"mf.dll");
#define GET(from, name) auto p##name = from ? reinterpret_cast<decltype(&name)>(reinterpret_cast<void*>(GetProcAddress(from, #name))) : nullptr
    GET(plat, MFStartup); GET(plat, MFShutdown); GET(plat, MFTEnumEx); GET(plat, MFCreateMediaType); GET(plat, MFCreateAttributes);
    GET(plat, MFCreateSample); GET(plat, MFCreateMemoryBuffer); GET(rw, MFCreateSinkWriterFromURL);
    GET(mf, MFTranscodeGetAudioOutputAvailableTypes);
#undef GET
    if (!pMFStartup || !pMFShutdown || !pMFTEnumEx || !pMFCreateMediaType || !pMFCreateAttributes || !pMFCreateSample ||
        !pMFCreateMemoryBuffer || !pMFCreateSinkWriterFromURL || FAILED(pMFStartup(MF_VERSION, MFSTARTUP_LITE))) return Made::failed;
    auto run = [&] {
        MFT_REGISTER_TYPE_INFO out{MFMediaType_Audio, codec};
        IMFActivate** found = nullptr;
        UINT32 encoders = 0;
        if (FAILED(pMFTEnumEx(MFT_CATEGORY_AUDIO_ENCODER, MFT_ENUM_FLAG_ALL, nullptr, &out, &found, &encoders))) return Made::failed;
        for (UINT32 i = 0; i < encoders; i++) found[i]->Release();
        CoTaskMemFree(found);
        if (!encoders) return Made::no_encoder;

        auto pcm_or_codec = [&](const GUID& kind, UINT32 bytes_per_second) {
            IMFMediaType* type = nullptr;
            if (FAILED(pMFCreateMediaType(&type))) return type;
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            type->SetGUID(MF_MT_SUBTYPE, kind);
            type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, RATE);
            type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
            type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            if (bytes_per_second) type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, bytes_per_second);
            return type;
        };
        Com<IMFMediaType> to, from;
        if (codec == MFAudioFormat_WMAudioV8) {  // WMA's headers carry settings that only the encoder knows
            Com<IMFCollection> types;
            DWORD n = 0;
            if (!pMFTranscodeGetAudioOutputAvailableTypes || FAILED(pMFTranscodeGetAudioOutputAvailableTypes(codec, MFT_ENUM_FLAG_ALL, nullptr, &types.p)) ||
                FAILED(types->GetElementCount(&n))) return Made::failed;
            for (DWORD i = 0; i < n && !to.p; i++) {
                Com<IUnknown> one;
                Com<IMFMediaType> type;
                if (FAILED(types->GetElement(i, &one.p)) || FAILED(one->QueryInterface(__uuidof(IMFMediaType), reinterpret_cast<void**>(&type.p)))) continue;
                UINT32 r = 0, c = 0, b = 0;
                type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &r), type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &c);
                type->GetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, &b);
                if (r == RATE && c == 2 && b >= 15000 && b <= 25000) to.p = type.p, type.p->AddRef();
            }
        } else {
            to.p = pcm_or_codec(codec, codec == MFAudioFormat_AAC ? 24000 : 0);
        }
        from.p = pcm_or_codec(MFAudioFormat_PCM, RATE * 4);
        if (!to.p || !from.p) return Made::failed;
        from->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);

        Com<IMFAttributes> about;
        if (FAILED(pMFCreateAttributes(&about.p, 1)) || (container && FAILED(about->SetGUID(MF_TRANSCODE_CONTAINERTYPE, *container)))) return Made::failed;
        Com<IMFSinkWriter> writer;
        DWORD stream = 0;
        if (FAILED(pMFCreateSinkWriterFromURL(path.c_str(), nullptr, about.p, &writer.p)) || FAILED(writer->AddStream(to.p, &stream)) ||
            FAILED(writer->SetInputMediaType(stream, from.p, nullptr)) || FAILED(writer->BeginWriting())) return Made::failed;
        for (int at = 0; at < TONE; at += 4410) {
            const int n = std::min(4410, TONE - at);
            Com<IMFMediaBuffer> memory;
            Com<IMFSample> sample;
            BYTE* bytes_to = nullptr;
            if (FAILED(pMFCreateMemoryBuffer(DWORD(n) * 4, &memory.p)) || FAILED(memory->Lock(&bytes_to, nullptr, nullptr))) return Made::failed;
            for (int i = 0; i < n; i++) reinterpret_cast<short*>(bytes_to)[i * 2] = reinterpret_cast<short*>(bytes_to)[i * 2 + 1] = tone16(at + i);
            memory->Unlock();
            memory->SetCurrentLength(DWORD(n) * 4);
            if (FAILED(pMFCreateSample(&sample.p)) || FAILED(sample->AddBuffer(memory.p))) return Made::failed;
            sample->SetSampleTime(at * 10000000ll / RATE);
            sample->SetSampleDuration(n * 10000000ll / RATE);
            if (FAILED(writer->WriteSample(stream, sample.p))) return Made::failed;
        }
        return SUCCEEDED(writer->Finalize()) ? Made::yes : Made::failed;
    };
    Made made = run();
    pMFShutdown();
    return made;
}

// The end of a healthy file, and a jump past it, are not damage; and it is let go of as soon as it is closed.
static void healthy(const Str& path, const char* what) {
    Watch watch(std::string(what) + ": healthy");
    Str error;
    auto file = Decoder::open(path, 2);
    if (!file) return;
    const long long count = static_cast<long long>(decode_all(*file).size() / 2);
    float piece[2048];
    for (long long at : {count - 1, count, count + 1, count + 100, count + 9000, count + 100000, 1000000000ll})
        file->seek(at), file->read(piece, 1024);
    char text[200];
    snprintf(text, sizeof text, "%s: the end of the file, or a jump past it, not to count as damage", what);
    that(!file->broken(), text, __FILE__, __LINE__);
    snprintf(text, sizeof text, "%s: a part past the end to leave nothing", what);
    that(save_clip(path, 10, 11, false, true, error).empty() && error == L"nothing would be left", text, __FILE__, __LINE__);
    int held = 0;
    for (int i = 0; i < 30; i++) {
        file = Decoder::open(path, 2);
        if (file) file->read(piece, 1024);
        file.reset();
        HANDLE alone = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);  // shared with nobody
        if (alone == INVALID_HANDLE_VALUE) held++;
        else CloseHandle(alone);
    }
    snprintf(text, sizeof text, "%s: the file to be let go of when it is closed (held %d of 30 times)", what, held);
    that(!held, text, __FILE__, __LINE__);
}

// Not tested here: HE-AAC, and M4A tags for gapless length other than the committed sample's.
static void made_formats(const Str& folder) {
    struct Want { const wchar_t* name; const char* what; GUID codec; const GUID* container; double allowed; bool any_start; };
    const Want wanted[] = {
        {L"made.wma", "WMA", MFAudioFormat_WMAudioV8, nullptr, 0.03, true},
        {L"made.aac", "raw AAC", MFAudioFormat_AAC, &MFTranscodeContainerType_ADTS, 0.02, true},
        {L"alac.m4a", "ALAC", ALAC, &MFTranscodeContainerType_MPEG4, 0.001, true},
        {L"fragments.mp4", "fragmented MP4", MFAudioFormat_AAC, &FRAGMENTED_MP4, 0.02, true},
    };
    const bool present = media_foundation();
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    for (const Want& w : wanted) {
        Str path = folder + L"\\" + w.name;
        Made made = present ? encode(path, w.codec, w.container) : Made::no_encoder;
        if (made == Made::no_encoder) {
            not_checked(w.what);
            continue;
        }
        char text[200];
        snprintf(text, sizeof text, "%s: the test to be able to make the file with Windows' encoder", w.what);
        that(made == Made::yes, text, __FILE__, __LINE__);
        if (made != Made::yes) continue;
        format(path, w.what, TONE, w.allowed, 2, w.any_start);
        healthy(path, w.what);
        if (w.codec == MFAudioFormat_WMAudioV8) lost_end(path);
        damaged(path, w.what);
        if (w.container == &FRAGMENTED_MP4) moved_index(path), damaged_index(path), damaged_length(path), short_header(path);
    }
    if (com) CoUninitialize();
}

static void decoding() {
    Str folder = dir + L"\\decode";
    CreateDirectoryW(folder.c_str(), nullptr);
    std::vector<short> mono, two, tone48;
    for (int i = 0; i < TONE; i++) mono.push_back(tone16(i)), two.push_back(tone16(i)), two.push_back(tone16(i));
    for (int i = 0; i < TONE * 48000ll / RATE; i++) tone48.push_back(tone16(i, 48000));
    std::string b8, b24, f32, aiff;
    for (short s : mono) {
        b8 += char((s >> 8) + 128);
        b24 += le(unsigned(s) << 8, 3);
        float f = s / 32768.f;
        f32.append(reinterpret_cast<char*>(&f), 4);
        aiff += be(unsigned(s), 2);
    }
    aiff = "COMM" + be(18, 4) + be(1, 2) + be(TONE, 4) + be(16, 2) + std::string("\x40\x0E\xAC\x44\0\0\0\0\0\0", 10) +  // 44100
           "SSND" + be(unsigned(8 + aiff.size()), 4) + be(0, 8) + aiff;
    aiff = "FORM" + be(unsigned(4 + aiff.size()), 4) + "AIFF" + aiff;

    struct Made { const wchar_t* name; const char* what; std::string data; double allowed; int frames, channels; };
    const Made made[] = {
        {L"mono.wav", "WAV 16-bit mono", wav(1, 1, RATE, 16, bytes(mono)), 0.001, TONE, 1},
        {L"stereo.wav", "WAV 16-bit stereo", wav(1, 2, RATE, 16, bytes(two)), 0.001, TONE, 2},
        {L"8.wav", "WAV 8-bit", wav(1, 1, RATE, 8, b8), 0.01, TONE, 1},
        {L"24.wav", "WAV 24-bit", wav(1, 1, RATE, 24, b24), 0.001, TONE, 1},
        {L"float.wav", "WAV float", wav(3, 1, RATE, 32, f32), 0.001, TONE, 1},
        {L"48.wav", "WAV at 48000 Hz", wav(1, 1, 48000, 16, bytes(tone48)), 0.001, TONE, 1},
        {L"mono.aiff", "AIFF", aiff, 0.001, TONE, 1},
    };
    for (const Made& m : made) {
        Str path = folder + L"\\" + m.name;
        put(path, m.data);
        format(path, m.what, m.frames, m.allowed, m.channels);
    }
    damaged(folder + L"\\stereo.wav", "WAV");
    damaged(folder + L"\\float.wav", "WAV float");
    damaged(folder + L"\\mono.aiff", "AIFF");

    // A WAV cut off by a crash, its header still promising more: what is there must play
    put(folder + L"\\short.wav", wav(1, 1, RATE, 16, bytes(mono)).substr(0, 44 + 2 * 50000));
    auto file = Decoder::open(folder + L"\\short.wav", 2);
    std::vector<float> got = file ? decode_all(*file) : std::vector<float>();
    CHECK(got.size() == 100000 && got[2 * 49999] == mono[49999] / 32768.f, "a cut-off WAV to play up to where it was cut");

    struct Kept { const wchar_t* name; const char* what; double allowed; };
    for (const Kept& k : {Kept{L"sine_a.flac", "FLAC", 0.001}, Kept{L"sine_a.ogg", "OGG", 0.02}, Kept{L"sine_a.mp3", "MP3", 0.02},
                          Kept{L"sine_a.m4a", "M4A", 0.02}}) {
        if (!wcscmp(k.name, L"sine_a.m4a") && !media_foundation()) {
            not_checked(k.what);
            continue;
        }
        Str path = folder + L"\\" + k.name;
        CHECK(CopyFileW((samples_dir + L"\\" + k.name).c_str(), path.c_str(), FALSE), "the sample file to be there");
        format(path, k.what, TONE, k.allowed, 2);
        damaged(path, k.what);
    }
    made_formats(folder);
    put(folder + L"\\text.mp3", std::string(100000, 'a'));
    auto text = Decoder::open(folder + L"\\text.mp3", 2);
    CHECK(!text || decode_all(*text).empty(), "a text file called .mp3 to give no sound");
    CHECK(!Decoder::open(folder + L"\\none.wav", 2) && file_seconds(folder + L"\\none.wav") == -1, "a missing file to be unreadable");
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    if (argc < 3) return 2;
    samples_dir = argv[2];
    recording();
    no_overwrite();
    failed_writes();
    clips();
    decoding();
    return finish("audio");
}
