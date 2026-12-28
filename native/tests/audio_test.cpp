// run.ps1: fast links aac miniaudio
// Saving recordings, clips and decoding. Usage: audio_test.exe <temp folder> <samples folder>
// It includes audio.cpp to reach the recorder's file writing without a microphone. No Player, Recorder or MicLevel is
// made, so no sound device is opened.
#include "../src/audio.cpp"
#include <string>
#include <vector>
#include "audio_check.h"

static Str samples_dir;  // the committed sine_* files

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
