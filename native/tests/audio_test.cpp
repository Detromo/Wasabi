// run.ps1: fast links aac miniaudio opus
// Saving recordings, clips and decoding. Usage: audio_test.exe <temp folder> <samples folder>
// It includes audio.cpp to reach the recorder's file writing without a microphone, and the playback thread without a
// speaker. No Player, Recorder or MicLevel is made, and a stand-in is the only output, so no sound device is opened.
#include "../src/audio.cpp"
#include <string>
#include <vector>
#include "audio_check.h"

static Str samples_dir;  // the committed sine_* files

// ---------------------------------------------------------------- a leveller that can be seen
// In place of level.cpp, so that how the engine uses the leveller shows: this one doubles the sound and counts.

static int levelled = 0, level_resets = 0;  // frames it was given; times it was reset
struct Leveller::State {};
Leveller::Leveller() = default;
Leveller::~Leveller() = default;
void Leveller::reset() { level_resets++; }
void Leveller::process(float* data, int frames) {
    for (int i = 0; i < frames * 2; i++) data[i] *= 2;
    levelled += frames;
}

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

// Hands over a packet and goes on trying as the recorder does, until it is saved or given up
static bool lasts(Tape* t, const short* data, int n) {
    Watch watch("a failing save");
    if (!t->take(data, n)) return false;
    while (t->failing) {
        Sleep(100);
        if (!t->save()) return false;
    }
    return true;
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
    bool wrote = lasts(t, packet.data(), RATE / 4);
    DWORD why = GetLastError();
    CHECK(!wrote, "a failed write to be reported");
    CHECK(why == ERROR_ACCESS_DENIED, "Windows' reason for the failure (access denied) to be kept");
    CHECK(get(t->path) == before && read16(t->path).valid, "what was saved before to stay a valid file");
    t->release();

    t = tape(dir + L"\\locked");
    CHECK(t->take(packet.data(), RATE / 4), "the first save to succeed");
    HANDLE other = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(LockFile(other, 0, 0, 44, 0), "the test to be able to lock the header");
    CHECK(!lasts(t, packet.data(), RATE / 4), "a header that cannot be updated to be reported");
    UnlockFile(other, 0, 0, 44, 0);
    CloseHandle(other);
    t->release();

    t = tape(dir + L"\\data locked");  // the samples cannot be written, the header still could be
    CHECK(t->take(packet.data(), RATE / 4), "the first save to succeed");
    before = get(t->path);
    other = CreateFileW(t->path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(LockFile(other, DWORD(before.size()), 0, 1 << 20, 0), "the test to be able to lock the space after the sound");
    CHECK(!lasts(t, packet.data(), RATE / 4), "samples that cannot be written to be reported");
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
                          Kept{L"sine_a.m4a", "M4A", 0.02}, Kept{L"sine_a.opus", "Opus", 0.02}}) {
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

// ---------------------------------------------------------------- pieces of a file

static std::unique_ptr<Engine> engine_of(std::unique_ptr<Decoder> file, const Sound& sound = [] { Sound s; s.volume = 100; return s; }()) {
    auto engine = std::make_unique<Engine>();
    engine->now.source.token = 1;
    engine->now.file = std::move(file);
    engine->chain.target = sound;
    if (engine->now.file) engine->jump(0);
    return engine;
}

static std::vector<float> render_all(Engine& engine, int block = 1024) {
    std::vector<float> out, part(size_t(block) * 2);
    for (int n; out.size() < 4000000 && (n = engine.render(part.data(), block)) > 0;) out.insert(out.end(), part.begin(), part.begin() + n * 2);
    return out;
}

// frames a .. b of decoded stereo sound
static std::vector<float> frames_of(const std::vector<float>& all, size_t a, size_t b) {
    if (a > b || b * 2 > all.size()) return {};
    return std::vector<float>(all.begin() + a * 2, all.begin() + b * 2);
}

static void joined_pieces(const Str& path, const char* what) {
    char text[200];
    auto expect = [&](bool ok, const char* expected) {
        snprintf(text, sizeof text, "%s: %s", what, expected);
        that(ok, text, __FILE__, __LINE__);
    };
    const std::vector<float> whole = render_all(*engine_of(Decoder::open(path, 2)));
    const long long count = static_cast<long long>(whole.size() / 2);
    expect(count > 100000, "the whole file to play");
    if (count <= 100000) return;
    for (long long edge : {588ll * 100, 77777ll}) {  // a CD frame's edge, and any other
        auto engine = engine_of(Decoder::open_piece(path, 2, Piece{0, edge, L""}));
        engine->next.source.token = 2;
        engine->next.file = Decoder::open_piece(path, 2, Piece{edge, -1, L""});
        expect(engine->now.file && engine->next.file, "both pieces to open");
        if (!engine->now.file || !engine->next.file) return;
        const std::vector<float> both = render_all(*engine);
        expect(both == whole, "two joined pieces to equal the whole file bit for bit");
        expect(engine->now.source.token == 2 && engine->join_at == edge, "the second piece to begin where the first ends");
    }
    auto middle = Decoder::open_piece(path, 2, Piece{30000, 90000, L""});
    expect(bool(middle), "a piece in the middle to open");
    if (!middle) return;
    const std::vector<float> straight = decode_all(*Decoder::open(path, 2));
    expect(decode_all(*middle) == frames_of(straight, 30000, 90000), "a piece to hold exactly its own frames");
    float part[2048];
    for (int at : {50000, 0, 59000}) {
        const int n = middle->seek(at) ? middle->read(part, 1024) : -1;
        expect(n == std::min(1024, 60000 - at) && std::vector<float>(part, part + std::max(0, n) * 2) == frames_of(straight, 30000 + at, 30000 + at + n),
               "a jump to count from the start of the piece and not to pass its end");
    }
    for (long long at : {60000ll, 61000ll, 1000000000ll})
        expect(middle->seek(at) && middle->read(part, 1024) == 0, "no sound past the end of a piece");
    auto engine = engine_of(Decoder::open_piece(path, 2, Piece{30000, 90000, L""}));
    engine->jump(50000);
    expect(render_all(*engine).size() == 2 * 10000 && engine->place(0) == 50000, "the player's positions to be those in the piece");
}

// A loop inside a piece counts within it; an empty piece gives nothing and is no trouble
static void loops_and_empty_pieces(const Str& path) {
    const std::vector<float> straight = decode_all(*Decoder::open(path, 2));
    auto engine = engine_of(Decoder::open_piece(path, 2, Piece{30000, 90000, L""}));
    engine->first = 1000, engine->last = 3000;
    std::vector<float> got(size_t(8000) * 2), want = frames_of(straight, 30000, 33000);
    CHECK(engine->render(got.data(), 8000) == 8000, "a loop inside a piece to go on");
    for (int round = 0; round < 3; round++) {
        std::vector<float> part = frames_of(straight, 31000, 33000);
        want.insert(want.end(), part.begin(), part.end());
    }
    want.resize(got.size());
    // The frames around each jump are compared as they are: a jump in a plain file is exact
    CHECK(got == want, "the loop's times to count from the start of the piece");

    engine = engine_of(Decoder::open_piece(path, 2, Piece{30000, 90000, L""}));
    engine->first = 59000, engine->last = -1;
    engine->jump(59000);
    CHECK(engine->render(got.data(), 3000) == 3000 && engine->place(2500) >= 59000 && engine->place(2500) < 60000,
          "a loop to the end to turn back where the piece ends");

    Watch watch("an empty piece");
    auto empty = Decoder::open_piece(path, 2, Piece{30000, 30000, L""});
    float part[2048];
    CHECK(empty && empty->read(part, 1024) == 0 && empty->seek(5) && empty->read(part, 1024) == 0 && !empty->broken(),
          "an empty piece to open and give nothing");
    engine = engine_of(std::move(empty));
    engine->first = 0;
    CHECK(engine->render(part, 1024) == 0 && engine->empty, "an empty piece, also looped, to end at once");
    Str error;
    CHECK(save_clip(path, 0, -1, false, false, error, Piece{30000, 30000, L""}).empty() && error == L"nothing would be left",
          "no clip of an empty piece");
}

static void pieces() {
    Str folder = dir + L"\\pieces", error;
    CreateDirectoryW(folder.c_str(), nullptr);
    Str source = folder + L"\\album.wav", at48 = folder + L"\\48.wav", flac = folder + L"\\album.flac";
    put(source, wav(1, 2, RATE, 16, bytes(stereo(0, 4 * RATE))));
    put(at48, wav(1, 2, 48000, 16, bytes(stereo(0, 3 * 48000))));
    CHECK(CopyFileW((samples_dir + L"\\sine_a.flac").c_str(), flac.c_str(), FALSE), "the sample file to be there");
    joined_pieces(source, "WAV");
    joined_pieces(at48, "48 kHz WAV");
    joined_pieces(flac, "FLAC");
    loops_and_empty_pieces(source);
    CHECK(!Decoder::open_piece(folder + L"\\none.wav", 2, Piece{10, 20, L""}), "a piece of a missing file to be unreadable");

    // Clips count within the piece: seconds 1 to 3 of the file
    const Piece piece{RATE, 3 * RATE, L"album - 05 Song"};
    Str clip = save_clip(source, 0.5, 1, false, false, error, piece);
    CHECK(clip == folder + L"\\album - 05 Song clip.wav", "the clip to be named after the piece, beside the file");
    CHECK(read16(clip).samples == stereo(RATE * 3 / 2, 2 * RATE), "a clip's times to count from the start of the piece");
    CHECK(read16(save_clip(source, 1, -1, false, false, error, piece)).samples == stereo(2 * RATE, 3 * RATE),
          "a clip to the end to stop where the piece ends");
    std::vector<short> left = read16(save_clip(source, 0.5, 1.5, true, false, error, piece)).samples;
    CHECK(left.size() == size_t(RATE) * 2, "cutting a second out of a piece to leave the rest of the piece only");
    if (left.size() == size_t(RATE) * 2) {
        CHECK(std::vector<short>(left.begin(), left.begin() + 2000) == stereo(RATE, RATE + 1000) &&
                  std::vector<short>(left.end() - 2000, left.end()) == stereo(3 * RATE - 1000, 3 * RATE),
              "what is left to begin and end where the piece does");
    }
    CHECK(save_clip(source, 2, 3, false, false, error, piece).empty() && error == L"nothing would be left", "nothing to be saved past the end of a piece");
    CHECK(save_clip(source, 0, 1, false, false, error, Piece{0, RATE, L"..\\..\\a/b:c*?"}) == folder + L"\\....abc clip.wav",
          "nothing in a piece's name to lead out of the folder");
    CHECK(save_clip(source, 0, 1, false, false, error, Piece{0, RATE, L""}) == folder + L"\\album clip.wav", "a piece without a name to use the file's");
    CHECK(save_clip(source, 0, 1, false, false, error, Piece{0, RATE, L"/:*?"}) == folder + L"\\album clip 2.wav",
          "a name with nothing usable in it to give the file's");

    Opening* opening = new Opening;  // how the player opens the next track
    opening->path = source, opening->piece = piece;
    opening->run();
    CHECK(opening->file && decode_all(*opening->file).size() == size_t(2 * RATE) * 2, "the next track to be opened as its piece");
    opening->release();
}

// The waveform of a piece is that of the piece alone. Each second of the file has its own level.
static void piece_waves() {
    Str folder = dir + L"\\waves";
    CreateDirectoryW(folder.c_str(), nullptr);
    for (int rate : {RATE, 48000}) {
        std::vector<short> samples;
        for (int second : {1000, 3000, 5000}) samples.insert(samples.end(), size_t(rate), short(second));
        Str path = folder + L"\\" + std::to_wstring(rate) + L".wav";
        put(path, wav(1, 1, rate, 16, bytes(samples)));
        Wave wave(nullptr, path, Piece{RATE, 2 * RATE, L""});
        auto wait = [&] {
            for (int i = 0; i < 4000 && wave.busy(); i++) Sleep(5);
            return !wave.busy() && !wave.failed();
        };
        CHECK(wait(), "the waveform of a piece to be read");
        CHECK(fabs(wave.seconds() - 1) < 0.01, "the waveform to be as long as the piece");
        short low[100], high[100];
        auto level = [&](double start, double span) {  // the middle of every column; the edges may be rounded by the resampler
            wave.columns(start, span, 100, low, high);
            bool ok = true;
            for (int i = 2; i < 98; i++) ok &= abs(high[i] - 3000) <= 30 && abs(low[i] - 3000) <= 30;
            return ok;
        };
        CHECK(level(0, 1), "the outline to show the piece's own sound from its start to its end");
        wave.ask(0.25, 0.75);
        CHECK(wait() && wave.has_detail(0.25, 0.75) && level(0.25, 0.5), "exact samples to be counted from the start of the piece");
        wave.ask(0.9, 1.5);
        CHECK(wait(), "samples around the end of the piece to be read");
        wave.columns(1.1, 0.4, 100, low, high);
        CHECK(*std::max_element(high, high + 100) == 0, "nothing to be shown past the end of the piece");
    }
}

// ---------------------------------------------------------------- the leveller's place in the engine

static void leveller_wiring() {
    Str path = dir + L"\\level.wav";
    put(path, wav(1, 2, RATE, 16, bytes(std::vector<short>(size_t(RATE) * 2, 4000))));
    const float plain = 4000 / 32768.f;
    Sound sound;
    sound.volume = 100;
    CHECK(!sound.leveller, "the leveller to be off unless switched on");

    levelled = level_resets = 0;
    auto engine = engine_of(Decoder::open(path, 2), sound);
    CHECK(render_all(*engine) == std::vector<float>(size_t(RATE) * 2, plain) && !levelled, "switched off, the leveller to be left out");

    sound.leveller = true;
    sound.volume = 50;  // a quarter of the loudness
    engine = engine_of(Decoder::open(path, 2), sound);
    float block[2048], shown[64];
    level_resets = levelled = 0;
    CHECK(engine->render(block, 1024) == 1024 && block[0] == plain / 2 && block[2047] == plain / 2 && levelled == 1024,
          "switched on, the sound to go through the leveller once");
    CHECK(engine->display(1024, shown, 64) == 64 && shown[0] == 2 * plain, "the leveller to come before the equalizer and the volume");
    engine->jump(100);
    CHECK(level_resets == 1, "a jump to reset the leveller");

    level_resets = levelled = 0;
    engine = engine_of(Decoder::open_piece(path, 2, Piece{0, 5000, L""}), sound);
    engine->next.source.token = 2, engine->next.file = Decoder::open_piece(path, 2, Piece{5000, 10000, L""});
    render_all(*engine);
    CHECK(level_resets == 1 && levelled == 10000, "a join not to reset the leveller");

    sound.leveller = false, sound.volume = 100;
    engine = engine_of(Decoder::open(path, 2), sound);
    engine->render(block, 1024);
    engine->chain.target.leveller = true;
    level_resets = 0;
    engine->render(block, 1024);
    CHECK(level_resets == 1 && block[0] == plain && block[2046] > 1.99f * plain && fabsf(block[1024] - 1.5f * plain) < 0.01f * plain,
          "switched on while playing, the leveller to fade in over one block");
    engine->render(block, 1024);
    CHECK(block[0] == 2 * plain && block[2047] == 2 * plain, "then to work on all of the sound");
    engine->chain.target.leveller = false;
    engine->render(block, 1024);
    CHECK(block[0] == 2 * plain && block[2046] < 1.01f * plain && fabsf(block[1024] - 1.5f * plain) < 0.01f * plain,
          "switched off while playing, the leveller to fade out over one block");
    levelled = 0;
    engine->render(block, 1024);
    CHECK(block[0] == plain && !levelled, "then to be left out");
}

// ---------------------------------------------------------------- a disk that cannot be read

// Part of the file is locked by another handle, so reading it fails as on a damaged disk.
struct Locked {
    HANDLE file;
    DWORD from, size;
    bool ok;
    Locked(const Str& path, DWORD f, DWORD n) : from(f), size(n) {
        file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
        ok = file != INVALID_HANDLE_VALUE && LockFile(file, from, 0, size, 0);
    }
    ~Locked() {
        if (ok) UnlockFile(file, from, 0, size, 0);
        if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
    }
};

static void read_error(const Str& path, const char* what, DWORD from = 0) {  // from: what to lock; 0: the middle
    char text[200];
    auto expect = [&](bool ok, const char* expected) {
        snprintf(text, sizeof text, "%s: %s", what, expected);
        that(ok, text, __FILE__, __LINE__);
    };
    auto file = Decoder::open(path, 2);
    expect(bool(file), "the file to open");
    if (!file) return;
    const size_t whole = decode_all(*file).size();
    expect(whole > 0 && !file->broken(), "a readable file not to count as damaged");
    file.reset();

    Locked part(path, from ? from : DWORD(get(path).size() / 2), 2000);
    expect(part.ok, "the test to be able to lock a part of the file");
    Str error;
    Str saved = save_clip(path, 0, -1, false, false, error);
    expect(saved.empty() && error == L"part of the file cannot be read", "a clip over the unreadable part to be refused");
    if (!saved.empty()) DeleteFileW(saved.c_str());
    auto piece = Decoder::open_piece(path, 2, Piece{0, 1ll << 40, L""});  // the whole file, as a piece
    expect(bool(piece), "the start of the file to open all the same");
    if (!piece) return;
    decode_all(*piece);
    expect(piece->broken(), "a read error to count as damage, also seen through a piece");
}

// stb_vorbis reads the whole of the small sample at once, so its sound pages are written fourteen times over. The place
// locked in it is far enough from the end that finding the length, which reads the last 64 KB, does not come across it.
static std::string long_ogg(const std::string& data) {
    std::vector<size_t> pages;
    for (size_t at = data.find("OggS"); at != std::string::npos; at = data.find("OggS", at + 4)) pages.push_back(at);
    if (pages.size() < 3) return data;
    std::string body = data.substr(pages[2]);
    for (size_t at = body.find("OggS"); at != std::string::npos; at = body.find("OggS", at + 4)) body[at + 5] &= ~4;  // not the end yet
    std::string out = data.substr(0, pages[2]);
    for (int i = 0; i < 13; i++) out += body;
    return out + data.substr(pages[2]);
}

static void read_errors() {
    Str folder = dir + L"\\errors";
    CreateDirectoryW(folder.c_str(), nullptr);
    put(folder + L"\\a.wav", wav(1, 2, RATE, 16, bytes(stereo(0, 3 * RATE))));
    read_error(folder + L"\\a.wav", "WAV");
    put(folder + L"\\a.ogg", long_ogg(get(samples_dir + L"\\sine_a.ogg")));
    CHECK(get(folder + L"\\a.ogg").size() > 26000 + 65536 + (1 << 14), "the long OGG to be long enough");
    read_error(folder + L"\\a.ogg", "OGG", 24000);
    for (const wchar_t* name : {L"sine_a.flac", L"sine_a.mp3", L"sine_a.m4a"}) {
        const bool m4a = !wcscmp(name, L"sine_a.m4a");
        if (m4a && !media_foundation()) {
            not_checked("M4A read errors");
            continue;
        }
        Str path = folder + L"\\" + name;
        CHECK(CopyFileW((samples_dir + L"\\" + name).c_str(), path.c_str(), FALSE), "the sample file to be there");
        read_error(path, m4a ? "M4A" : wcsstr(name, L"mp3") ? "MP3" : "FLAC");
    }
}

// ---------------------------------------------------------------- a speaker that goes to sleep
// The playback thread as it is, with a stand-in for the output device. No time passes for the device but what the test
// lets pass, in frames: between two turns of the thread it plays as long as the thread asked to sleep.

struct FakeDevice : IAudioClient, IAudioRenderClient, IAudioClock, IAudioStreamVolume {
    static constexpr int SIZE = 6616;
    std::vector<float> queue, out, buffer = std::vector<float>(SIZE * 2);  // queue, out: the left channel
    long long played = 0;   // of the stream since its last reset
    float volume = 1;
    bool running = false, gone = false;
    int stuck = -1;         // frames of the buffer that are never played; -1: all are

    void pass(int frames) {  // what comes out of the speaker; nothing while the stream is stopped
        if (!running) return;
        const int n = std::clamp(int(queue.size()) - std::max(stuck, 0), 0, frames);
        for (int i = 0; i < n; i++) out.push_back(queue[i] * volume);
        queue.erase(queue.begin(), queue.begin() + n);
        played += n;
        out.insert(out.end(), size_t(frames - n), 0.f);
    }
    ULONG __stdcall AddRef() override { return 1; }
    ULONG __stdcall Release() override { return 1; }
    HRESULT __stdcall QueryInterface(REFIID, void**) override { return E_NOINTERFACE; }
    // the client
    HRESULT __stdcall Initialize(AUDCLNT_SHAREMODE, DWORD, REFERENCE_TIME, REFERENCE_TIME, const WAVEFORMATEX*, LPCGUID) override { return E_NOTIMPL; }
    HRESULT __stdcall GetBufferSize(UINT32* n) override { return *n = SIZE, S_OK; }
    HRESULT __stdcall GetStreamLatency(REFERENCE_TIME*) override { return E_NOTIMPL; }
    HRESULT __stdcall GetCurrentPadding(UINT32* n) override { return *n = UINT32(queue.size()), gone ? E_FAIL : S_OK; }
    HRESULT __stdcall IsFormatSupported(AUDCLNT_SHAREMODE, const WAVEFORMATEX*, WAVEFORMATEX**) override { return E_NOTIMPL; }
    HRESULT __stdcall GetMixFormat(WAVEFORMATEX**) override { return E_NOTIMPL; }
    HRESULT __stdcall GetDevicePeriod(REFERENCE_TIME*, REFERENCE_TIME*) override { return E_NOTIMPL; }
    HRESULT __stdcall Start() override { return running = true, gone ? E_FAIL : S_OK; }
    HRESULT __stdcall Stop() override { return running = false, S_OK; }
    HRESULT __stdcall Reset() override { return queue.clear(), played = 0, S_OK; }
    HRESULT __stdcall SetEventHandle(HANDLE) override { return E_NOTIMPL; }
    HRESULT __stdcall GetService(REFIID, void**) override { return E_NOTIMPL; }
    // the render client
    HRESULT __stdcall GetBuffer(UINT32 n, BYTE** to) override {
        if (queue.size() + n > SIZE) return E_FAIL;
        std::fill(buffer.begin(), buffer.end(), 0.5f);  // whatever is not written over is heard
        return *to = reinterpret_cast<BYTE*>(buffer.data()), S_OK;
    }
    HRESULT __stdcall ReleaseBuffer(UINT32 n, DWORD flags) override {
        for (UINT32 i = 0; i < n; i++) queue.push_back(flags & AUDCLNT_BUFFERFLAGS_SILENT ? 0.f : buffer[i * 2]);
        return S_OK;
    }
    // the clock
    HRESULT __stdcall GetFrequency(UINT64* f) override { return *f = RATE, S_OK; }
    HRESULT __stdcall GetPosition(UINT64* at, UINT64* time) override { return *at = UINT64(played), time ? *time = 0 : 0, S_OK; }
    HRESULT __stdcall GetCharacteristics(DWORD*) override { return E_NOTIMPL; }
    // the volume
    HRESULT __stdcall GetChannelCount(UINT32* n) override { return *n = 2, S_OK; }
    HRESULT __stdcall SetChannelVolume(UINT32, float) override { return E_NOTIMPL; }
    HRESULT __stdcall GetChannelVolume(UINT32, float*) override { return E_NOTIMPL; }
    HRESULT __stdcall SetAllVolumes(UINT32, const float* v) override { return volume = v[0], S_OK; }
    HRESULT __stdcall GetAllVolumes(UINT32, float*) override { return E_NOTIMPL; }
};

constexpr int LEAD = Speaker::LEAD_IN, AWAKE = Speaker::KEEP_AWAKE, SOON = RATE * 160 / 1000;  // SOON: at once

static unsigned long long passed, slept;  // the thread's clock: frames played, and ms that went by besides
static ULONGLONG bench_ms() { return 1000000 + passed * 1000 / RATE + slept; }

// The sound of the tracks below: every sample tells its place, and none is silence.
static short track_sample(int i) { return short(1000 + i % 20000); }
static float track_at(int i) { return track_sample(i) / 32768.f; }

struct Bench : Worker {
    FakeDevice device;  // the newest one; an old one is let go of before the next is opened
    int devices = 0, failures = 0, slow = 0;  // opens that are still to fail; ms that the next jump takes
    HANDLE go = CreateEventW(nullptr, FALSE, FALSE, nullptr), asleep = CreateEventW(nullptr, FALSE, FALSE, nullptr), turns;
    DWORD asked = 0;

    Bench() {
        player_ms = bench_ms;
        window = nullptr;
        turns = CreateThread(nullptr, 0, [](void* me) -> DWORD { return static_cast<Bench*>(me)->run(), 0; }, this, 0, nullptr);
        sleeping();
        ask([](Wish& w) { w.sound.volume = 100; });
    }
    ~Bench() override {
        quit = true;
        SetEvent(go);
        WaitForSingleObject(turns, 20000);
        CloseHandle(turns), CloseHandle(go), CloseHandle(asleep);
    }
    bool summon() override {
        device.running = device.gone = false, device.queue.clear(), device.played = 0, devices++;
        speaker = new Speaker;
        speaker->client.p = &device, speaker->render.p = &device, speaker->clock.p = &device, speaker->volume.p = &device;
        speaker->ok = failures-- <= 0, speaker->room = RATE * Speaker::BUFFER / 1000, speaker->frequency = RATE;
        SetEvent(speaker->done);
        return true;
    }
    void jumped(double to) override {  // where a slow disk holds the thread up, the stream halted
        slept += unsigned(std::exchange(slow, 0));
        Worker::jumped(to);
    }
    DWORD wait(DWORD, const HANDLE*, DWORD ms) override {
        asked = ms;
        if (opening) WaitForSingleObject(opening->done, 10000);
        SetEvent(asleep);
        WaitForSingleObject(go, INFINITE);
        return WAIT_TIMEOUT;
    }
    void sleeping() {
        if (WaitForSingleObject(asleep, 20000) != WAIT_OBJECT_0) {
            printf("FAIL the playback thread hung\n");
            fflush(stdout);
            ExitProcess(1);
        }
    }
    void turn() { SetEvent(go), sleeping(); }
    void pass(int frames) {
        while (frames > 0) {
            int n = asked == INFINITE ? frames : std::min(frames, std::max(1, int(asked) * RATE / 1000));
            device.pass(n);
            passed += unsigned(n);
            frames -= n;
            turn();
        }
    }
    template <class F> void ask(F&& change) {  // as Player does, then the thread has its turn
        change(wish);
        news = true;
        turn();
    }
    void play(const Str& path, double start = 0, bool paused = false) {
        ask([&](Wish& w) {
            w.round++, w.seeks++, w.nexts++;
            w.on = true, w.quick = false, w.paused = paused, w.has_next = false;
            w.source.path = path, w.source.token++, w.target = start;
        });
    }
    void stop(bool quickly = false) { ask([&](Wish& w) { w.quick = quickly, w.round++, w.nexts++, w.on = w.paused = false, w.target = -1; }); }
    void pause(bool on) { ask([&](Wish& w) { w.paused = on; }); }
    void seek(double to) { ask([&](Wish& w) { w.seeks++, w.target = to; }); }
    size_t mark() const { return device.out.size(); }
    int silence_from(size_t at) const {  // frames of silence that come out before the next sound; -1: there is none
        for (size_t i = at; i < device.out.size(); i++)
            if (device.out[i]) return int(i - at);
        return -1;
    }
    // The sound that starts in the middle of a track, after `quiet` frames: its first one is faded to nothing
    bool resumes(size_t at, int quiet, int frame) const { return quiet >= 1 && sounds(at + size_t(quiet) - 1 + 300, frame + 300, 1000); }
    // Sound from frame `frame` of the track, `count` frames of it, begins at `at`
    bool sounds(size_t at, int frame, int count) const {
        if (at + size_t(count) > device.out.size()) return false;
        for (int i = 0; i < count; i++)
            if (device.out[at + i] != track_at(frame + i)) return false;
        return true;
    }
};

static Str track(const wchar_t* name, int frames) {
    std::vector<short> samples(size_t(frames) * 2);
    for (int i = 0; i < frames; i++) samples[i * 2] = samples[i * 2 + 1] = track_sample(i);
    Str path = dir + L"\\" + name;
    put(path, wav(1, 2, RATE, 16, bytes(samples)));
    return path;
}

static void lead_in(const Str& path) {
    Watch watch("the lead-in");
    Bench b;
    CHECK(!b.device.running && b.devices == 1, "a device opened ahead of time to be left stopped");
    b.play(path);
    b.pass(RATE / 2);
    float shown[64];
    CHECK(b.position() == 0 && b.shown(shown, 64) == 0, "during the lead-in the clock to stay at the start and nothing to be shown");
    b.pass(RATE * 6 / 10);
    CHECK(b.silence_from(0) == LEAD, "a speaker that may be asleep to get silence first");
    CHECK(b.sounds(LEAD, 0, RATE / 2), "then the track from its first sample");
    CHECK(b.position() > 0.45 && b.position() < 0.6, "the clock to count the sound that was heard, not the lead-in");

    Bench late;
    late.play(path, 2);
    late.pass(RATE / 2);
    CHECK(late.position() == 2, "the clock to stay where the track starts");
    late.pass(RATE);
    CHECK(late.silence_from(0) >= LEAD && late.silence_from(0) < LEAD + 8 && late.sounds(LEAD + 300, 2 * RATE + 300, 1000),
          "a start in the middle to lead in the same way");
}

static void stays_awake(const Str& path, const Str& other) {
    Watch watch("keeping awake");
    Bench b;
    b.play(path);
    b.pass(RATE * 2);

    b.pause(true);
    size_t at = b.mark();
    const double paused = b.position();  // where it stopped: exact once it has
    b.pass(RATE * 5);
    CHECK(b.device.running && b.silence_from(at) == -1, "a paused stream to go on with silence");
    at = b.mark();
    b.pause(false);
    b.pass(RATE);
    int quiet = b.silence_from(at);
    CHECK(quiet >= 0 && quiet < SOON, "after a pause the sound to come at once");
    CHECK(b.resumes(at, quiet, int(llround(paused * RATE))), "and to go on where it was paused");

    at = b.mark();
    b.seek(1);
    b.pass(RATE);
    quiet = b.silence_from(at);
    CHECK(quiet < SOON && b.resumes(at, quiet, RATE), "a jump to be heard at once");

    b.stop();
    at = b.mark();
    b.pass(AWAKE - RATE);
    CHECK(b.device.running && b.silence_from(at) == -1, "after a stop the stream to be kept running with silence");
    at = b.mark();
    b.play(other);
    b.pass(RATE);
    quiet = b.silence_from(at);
    CHECK(quiet >= 0 && quiet < SOON && b.sounds(at + quiet, 0, 1000), "another track then to start at once, from its first sample");

    b.stop();
    b.pass(AWAKE + RATE);
    CHECK(!b.device.running && b.asked >= 3000, "after that long the stream to stop and the thread to sleep again");
    b.play(path);
    at = b.mark();
    b.pass(RATE);
    CHECK(b.silence_from(at) == LEAD && b.sounds(at + LEAD, 0, 1000), "the next start then to lead in again");
    CHECK(b.devices == 1, "all on one device");
}

static void interrupted_lead_in(const Str& path, bool fade) {
    Watch watch("interrupting the lead-in");
    Bench b;
    b.wish.sound.fade = fade;
    b.play(path);
    b.pass(RATE * 3 / 10);
    b.pause(true);
    CHECK(b.position() == 0, "a pause in the lead-in to stay at the start");
    b.pass(RATE);
    size_t at = b.mark();
    CHECK(b.silence_from(0) == -1, "nothing of the track to be heard by then");
    b.pause(false);
    b.pass(RATE);
    int quiet = b.silence_from(at);
    CHECK(quiet >= 0 && quiet < SOON && b.sounds(at + quiet, 0, 1000), "and to go on from the first sample");

    // Fading pauses: nothing was heard, so nothing is to fade, neither out nor back in
    Bench d;
    d.wish.sound.fade = fade;
    d.play(path, 1);
    d.pass(RATE * 3 / 10);
    d.pause(true);
    d.pass(RATE);
    at = d.mark();
    d.pause(false);
    d.pass(RATE);
    CHECK(d.resumes(at, d.silence_from(at), RATE), "a start in the middle, paused in the lead-in, to go on at full loudness");

    // A jump or another track in the lead-in: the speaker is not awake yet, so the rest of the lead-in still comes
    for (bool another : {false, true}) {
        Bench c;
        c.wish.sound.fade = fade;
        c.play(path);
        c.pass(RATE / 10);
        if (another) c.play(path);
        else c.seek(1);
        CHECK(c.position() == (another ? 0 : 1), "the clock to be at the new place");
        c.pass(RATE);
        quiet = c.silence_from(0);
        CHECK(quiet >= LEAD && quiet < LEAD + SOON, "the speaker still to get the whole lead-in");
        CHECK(another ? quiet >= 0 && c.sounds(size_t(quiet), 0, 1000) : c.resumes(0, quiet, RATE), "then the sound asked for");
    }
}

static void ends_and_devices(const Str& path, const Str& other) {
    Watch watch("ends, joins and devices");
    const Str brief = track(L"brief.wav", RATE / 10), joined = track(L"joined.wav", RATE);
    {
        Bench b;
        b.play(brief);  // shorter than the lead-in
        b.pass(RATE);
        CHECK(!b.wish.on && b.silence_from(0) == LEAD && b.sounds(LEAD, 0, RATE / 10), "a track shorter than the lead-in to be heard whole");
        CHECK(b.device.running, "after the end of a track the stream to be kept running");
        size_t at = b.mark();
        b.play(joined);
        b.ask([&](Wish& w) { w.nexts++, w.has_next = true, w.next.path = other, w.next.token = 99; });
        b.pass(RATE * 3 / 2);
        int quiet = b.silence_from(at);
        CHECK(quiet >= 0 && quiet < SOON && b.sounds(at + quiet, 0, RATE) && b.sounds(at + quiet + RATE, 0, 1000),
              "the next track to start at once and the one after it to join without a gap");
        CHECK(b.engine.now.source.token == 99 && b.position() > 0.3 && b.position() < 0.7, "the clock then to count the second one");
    }
    {
        Bench b;
        b.play(path);
        b.pass(RATE);
        b.stop(true);
        CHECK(WaitForSingleObject(b.closed, 0) == WAIT_OBJECT_0 && b.device.running, "a stop to let go of the file while the stream goes on");
        HANDLE alone = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        CHECK(alone != INVALID_HANDLE_VALUE, "the file not to be held open");
        if (alone != INVALID_HANDLE_VALUE) CloseHandle(alone);

        b.device.gone = true;  // while kept awake
        b.pass(RATE);
        CHECK(b.devices == 2 && !b.device.running, "a new device to be opened ahead of time, and left stopped");
        b.play(path);
        size_t at = b.mark();
        b.pass(RATE);
        CHECK(b.silence_from(at) == LEAD && b.sounds(at + LEAD, 0, 1000), "a new device to get the lead-in");

        b.device.gone = true;  // while playing
        b.turn();
        const double there = b.position();
        at = b.mark();
        b.turn();
        b.pass(RATE);
        int quiet = b.silence_from(at);
        CHECK(b.devices == 3 && quiet >= LEAD && quiet < LEAD + 8, "after the device is lost, the next one to get it too");
        CHECK(b.resumes(at, quiet, int(llround(there * RATE))), "and the sound to go on from there");
    }
    {
        Bench b;
        b.play(path, 1, true);
        b.pass(RATE);
        CHECK(!b.device.running && b.position() == 1, "a track loaded paused to leave the stream stopped");
        b.pause(false);
        b.pass(RATE);
        CHECK(b.silence_from(0) >= LEAD && b.silence_from(0) < LEAD + 8, "and to lead in when it is started");
    }
}

// The stream stood still while the disk was slow, or the whole PC slept: the speaker may be asleep again.
static void dozed_off(const Str& path, const Str& other) {
    Watch watch("a speaker that dozed off");
    for (bool jump : {false, true}) {
        Bench b;
        b.play(path);
        b.pass(RATE * 2);
        size_t at = b.mark();
        b.slow = 100;
        if (jump) b.seek(1);
        else b.play(other);
        b.pass(RATE);
        CHECK(b.silence_from(at) >= 0 && b.silence_from(at) < SOON, "a quick open or jump to need no lead-in");
        at = b.mark();
        b.slow = 3000;
        if (jump) b.seek(1);
        else b.play(other);
        b.pass(RATE);
        const int quiet = b.silence_from(at);
        CHECK(quiet >= LEAD && quiet < LEAD + 8, "after the stream stood still for long, the lead-in to come again");
        CHECK(jump ? b.resumes(at, quiet, RATE) : b.sounds(at + size_t(quiet), 0, 1000), "and then the sound asked for");
    }
    {
        Bench b;  // the same, with the sound asked for paused: the silence that follows wakes the speaker from the start
        b.play(path);
        b.pass(RATE * 2);
        b.slow = 3000;
        b.play(other, 0, true);
        size_t at = b.mark();
        b.pass(RATE / 10);
        b.pause(false);
        b.pass(RATE);
        CHECK(b.silence_from(at) == LEAD && b.sounds(at + LEAD, 0, 1000), "a stream started late by the silence to count from there");
    }
    for (bool noticed : {false, true}) {
        Bench b;
        b.play(path);
        b.pass(RATE * 2);
        b.stop();
        b.pass(RATE);
        size_t at = b.mark();
        slept += 2000;  // busy, not asleep
        b.play(other);
        b.pass(RATE);
        CHECK(b.silence_from(at) >= 0 && b.silence_from(at) < SOON, "a short hold-up to need no lead-in");
        b.stop();
        b.pass(RATE);
        slept += 10000;  // the PC sleeps, and the stream lives through it
        at = b.mark();
        if (noticed) b.turn(), b.pass(RATE / 10);
        b.play(other);
        b.pass(RATE);
        CHECK(b.silence_from(at) == LEAD && b.sounds(at + LEAD, 0, 1000), "after the PC slept, the lead-in to come again");
    }
}

// A device that stops taking sound must not keep the thread busy for ever.
static void stalled(const Str& path) {
    Watch watch("a stalled device");
    for (int stuck : {100, SOON}) {
        Bench b;
        b.play(path);
        b.pass(RATE);
        b.stop();
        b.device.stuck = stuck;
        b.pass(AWAKE - RATE);
        CHECK(b.device.running, "the stream to be kept for the whole time");
        b.pass(RATE * 5);
        CHECK(!b.device.running && b.asked >= 3000, "a device that never empties to be stopped all the same");
    }
}

// Windows audio restarts: for some seconds no device can be opened.
static void restarting(const Str& path) {
    Watch watch("Windows audio restarting");
    for (int failing : {2, 1000}) {
        Bench b;
        b.play(path);
        b.pass(RATE);
        b.stop();
        b.pass(RATE);
        b.failures = failing;
        b.device.gone = true;
        b.pass(RATE * 2);
        CHECK(b.devices == 2 && !b.open, "a second try not to come at once");
        b.pass(RATE * 28);
        if (failing == 2) CHECK(b.devices == 4 && b.open && !b.device.running, "a speaker to be held ready once it can be opened again");
        else CHECK(b.devices == 5 && !b.open && b.asked == INFINITE, "the tries to end after a few");
    }
    Bench b;
    b.play(path);
    b.pass(RATE);
    b.stop();
    b.failures = 1;
    b.device.gone = true;
    b.pass(RATE);
    b.play(path);
    CHECK(b.devices == 3 && b.device.running, "Play not to wait for the next try");
}

static void sleeping_speaker() {
    const Str path = track(L"song.wav", 5 * RATE), other = track(L"other.wav", 3 * RATE);
    lead_in(path);
    stays_awake(path, other);
    interrupted_lead_in(path, false);
    interrupted_lead_in(path, true);
    ends_and_devices(path, other);
    dozed_off(path, other);
    stalled(path);
    restarting(path);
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
    pieces();
    piece_waves();
    leveller_wiring();
    read_errors();
    sleeping_speaker();
    return finish("audio");
}
