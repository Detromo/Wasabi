// run.ps1: fast links
// The MIDI player, with a tiny sound set and files made here, so that every expected number can be worked out by hand.
// One part uses Windows' own gm.dls, read in place, if it is there. Usage: midi_test.exe <temp folder>
#include <stdio.h>
static long long pitch_sums;  // worked out by the player: the measure of what hostile events cost
#define PITCH_SUM() (pitch_sums++)
#include "../src/midi.cpp"  // here rather than linked, so that only the test counts
#include <thread>
#include "check.h"

using check::le, check::be;
using std::string;

static std::wstring dir;
constexpr int SR = 44100;
constexpr double GAIN = .7, CENTRE = .70710678;  // of the player: its gain, and each side of a sound in the middle

// ---------------------------------------------------------------- the tiny sound set

static string chunk(const char* id, const string& body) { return id + le(unsigned(body.size()), 4) + body + string(body.size() & 1, 0); }
static string list(const char* type, const string& body) { return chunk("LIST", type + body); }

struct Join { int from, control, to; double value; };  // an articulation connection; value as the file's 16.16
static constexpr double SILENT_TIME = -32768;           // 0x80000000: no time at all

static string art(const std::vector<Join>& joins) {
    string body = le(8, 4) + le(unsigned(joins.size()), 4);
    for (const Join& j : joins)
        body += le(unsigned(j.from), 2) + le(unsigned(j.control), 2) + le(unsigned(j.to), 2) + le(0, 2) +
                le(unsigned(int(llround(j.value * 65536))), 4);
    return list("lart", chunk("art1", body));
}

static double timecents(double seconds) { return 1200 * log2(seconds); }
static Join attack(double s) { return {0, 0, 0x206, timecents(s)}; }
static Join decay(double s) { return {0, 0, 0x207, timecents(s)}; }
static Join release(double s) { return {0, 0, 0x209, timecents(s)}; }
static Join sustain(double part) { return {0, 0, 0x20a, part * 1000}; }
static Join panned(double part) { return {0, 0, 4, part * 1000}; }
static Join lfo_hz(double hz) { return {0, 0, 0x104, 1200 * log2(hz / 8.176)}; }

struct Sample {
    std::vector<short> pcm;
    int rate = SR, unity = 60, fine = 0;
    bool loop = true;
    int bits = 16;
    double decibels = 0;
    int loop_from = 0;
    bool own_info = false;  // the wave says its key and loop itself, not its regions
};

static string wsmp(int unity, int fine, double decibels, bool loop, int from, int length) {
    string body = le(20, 4) + le(unsigned(unity), 2) + le(unsigned(fine), 2) + le(unsigned(int(llround(decibels * 655360))), 4) +
                  le(0, 4) + le(loop, 4);
    if (loop) body += le(16, 4) + le(0, 4) + le(unsigned(from), 4) + le(unsigned(length), 4);
    return chunk("wsmp", body);
}

struct Zone {
    int low = 0, high = 127, sample = 0;
    std::vector<Join> joins;  // of the region itself; none: the instrument's
    int group = 0, soft = 0, loud = 127;
    bool overlap = false;
};
struct Sounding {
    unsigned bank = 0, program = 0;
    bool drums = false;
    std::vector<Zone> zones;
    std::vector<Join> joins;
};

static string dls(const std::vector<Sample>& samples, const std::vector<Sounding>& instruments) {
    string waves, cues;
    for (const Sample& s : samples) {
        cues += le(unsigned(waves.size()), 4);
        string data;
        for (short v : s.pcm) data += s.bits == 8 ? string(1, char((v >> 8) + 128)) : le(unsigned(v), 2);
        const string fmt = le(1, 2) + le(1, 2) + le(unsigned(s.rate), 4) + le(unsigned(s.rate * s.bits / 8), 4) +
                           le(unsigned(s.bits / 8), 2) + le(unsigned(s.bits), 2);
        waves += list("wave", chunk("fmt ", fmt) + chunk("data", data) +
                                  (s.own_info ? wsmp(s.unity, s.fine, s.decibels, s.loop, s.loop_from, int(s.pcm.size()) - s.loop_from) : ""));
    }
    string all;
    for (const Sounding& i : instruments) {
        string regions;
        for (const Zone& z : i.zones) {
            const Sample& s = samples[size_t(z.sample)];
            regions += list("rgn ", chunk("rgnh", le(unsigned(z.low), 2) + le(unsigned(z.high), 2) + le(unsigned(z.soft), 2) +
                                                      le(unsigned(z.loud), 2) + le(z.overlap, 2) + le(unsigned(z.group), 2)) +
                                        (s.own_info ? "" : wsmp(s.unity, s.fine, s.decibels, s.loop, s.loop_from,
                                                                int(s.pcm.size()) - s.loop_from)) +
                                        chunk("wlnk", le(0, 4) + le(1, 4) + le(unsigned(z.sample), 4)) +
                                        (z.joins.empty() ? "" : art(z.joins)));
        }
        all += list("ins ", chunk("insh", le(unsigned(i.zones.size()), 4) + le(i.bank | (i.drums ? 0x80000000u : 0), 4) +
                                              le(i.program, 4)) +
                                list("lrgn", regions) + (i.joins.empty() ? "" : art(i.joins)));
    }
    const string body = "DLS " + list("lins", all) +
                        chunk("ptbl", le(8, 4) + le(unsigned(samples.size()), 4) + cues) + list("wvpl", waves);
    return "RIFF" + le(unsigned(body.size()), 4) + body;
}

static Sample constant(short level) {  // the output then shows every gain as it is
    Sample s;
    s.pcm.assign(400, level);
    return s;
}
static Sample sine(int rate = SR) {  // 100 samples a turn: 441 Hz at 44100 for its own key, A4
    Sample s;
    s.rate = rate, s.unity = 69;
    for (int i = 0; i < 1000; i++) s.pcm.push_back(short(lround(16000 * sin(6.283185307179586 * i / 100))));
    return s;
}

// The instruments the tests play, by program
enum { DC, TONE, ENVELOPE, DYING, VELOCITY, LEFT, VIBRATO, TREMBLE, BENT, SHOT, SLOW, HALF, EIGHT, FINE, QUIET, LAYER, SWEEP, INTRO, QUICK, ITSELF, RING, OVERLAP, HUGE_GAIN };

static string test_set() {
    Sample shot = constant(16384), half_rate = sine(22050), eight = constant(16384), fine = sine(), quiet = constant(256);
    shot.loop = false, shot.pcm.assign(4410, 16384);
    eight.bits = 8, fine.fine = 100;
    Sample softer = constant(16384);
    softer.decibels = -20;
    Sample intro = constant(8192);  // 0.1 s at full height, then a loop at half of it
    intro.pcm.assign(4510, 8192), std::fill(intro.pcm.begin(), intro.pcm.begin() + 4410, short(16384)), intro.loop_from = 4410;
    Sample itself = sine();
    itself.own_info = true;
    Sample ring = constant(0);  // a loop of ten samples, shorter than what one block goes through
    ring.pcm.clear();
    for (int i = 0; i < 10; i++) ring.pcm.push_back(short(i * 1000));
    Sample huge = constant(256);
    huge.decibels = 40;
    const std::vector<Sample> samples = {constant(16384), sine(), shot, half_rate, eight, fine, quiet,
                                         constant(8192), constant(4096), softer, intro, itself, ring, huge};
    auto one = [](unsigned program, int sample, std::vector<Join> joins = {}) {
        return Sounding{0, program, false, {{0, 127, sample, {}}}, std::move(joins)};
    };
    std::vector<Sounding> all = {
        one(DC, 0), one(TONE, 1),
        one(ENVELOPE, 0, {attack(1), decay(1), sustain(.5), release(1)}),
        one(DYING, 0, {decay(1), sustain(0)}),
        one(VELOCITY, 0, {attack(1), {2, 0, 0x206, -2400}, decay(1), {3, 0, 0x207, -2400}, sustain(0)}),
        one(LEFT, 0, {panned(-.5)}),
        one(VIBRATO, 1, {lfo_hz(5), {0, 0, 0x105, SILENT_TIME}, {1, 0x81, 3, 100}}),
        one(TREMBLE, 0, {lfo_hz(2.5), {0, 0, 0x105, timecents(1)}, {1, 0, 1, 40}, {1, 0x81, 1, 40}}),
        one(BENT, 1, {{0, 0, 0x30a, timecents(1)}, {0, 0, 0x30e, 1000}, {5, 0, 3, 1200}}),
        one(SHOT, 2), one(SLOW, 3), one(HALF, 7), one(EIGHT, 4), one(FINE, 5), one(QUIET, 6, {release(2)}),
        {0, LAYER, false, {{0, 59, 0, {}, 0, 0, 127}, {60, 127, 7, {}, 0, 0, 63}, {60, 127, 8, {}, 0, 64, 127}}, {}},
        {0x800, DC, false, {{0, 127, 7, {}}}, {}},  // another bank's variation of program 0
        // the second envelope moves the pitch by up to an octave; how hard and how high the key change its times
        one(SWEEP, 1, {{0, 0, 0x30a, timecents(1)}, {2, 0, 0x30a, -2400}, {0, 0, 0x30b, timecents(2)}, {3, 0, 0x30b, -2400},
                       {0, 0, 0x30e, 500}, {0, 0, 0x30d, timecents(1)}, {5, 0, 3, 1200}, release(5)}),
        one(INTRO, 10), one(QUICK, 0, {attack(.005)}), one(ITSELF, 11), one(RING, 12),
        {0, OVERLAP, false, {{0, 127, 0, {}, 0, 0, 127, true}}, {}},
        one(HUGE_GAIN, 13),
        {0x0001, DC, false, {{0, 127, 8, {}}}, {}},  // a variation named by the bank's low byte
        // two kits, as channel 10 sees them: the region has its own articulation
        {0, 0, true,
         {{36, 36, 0, {release(1)}}, {42, 42, 7, {release(.01)}, 1}, {46, 46, 8, {release(1)}, 1}, {49, 49, 9, {release(1)}}},
         {}},
        {0, 8, true, {{36, 36, 7, {release(1)}}}, {}},
    };
    return dls(samples, all);
}

// ---------------------------------------------------------------- MIDI files

static string vlq(unsigned v) {
    string out(1, char(v & 127));
    while (v >>= 7) out.insert(out.begin(), char(128 | (v & 127)));
    return out;
}

struct Notes {  // one track, built with times in ticks of its own
    string data;
    unsigned now = 0;
    Notes& at(unsigned tick, const string& event) {
        data += vlq(tick - now) + event, now = tick;
        return *this;
    }
    static string three(int a, int b, int c) { return {char(a), char(b), char(c)}; }
    Notes& on(unsigned t, int key, int velocity = 127, int ch = 0) { return at(t, three(0x90 | ch, key, velocity)); }
    Notes& off(unsigned t, int key, int ch = 0) { return at(t, three(0x80 | ch, key, 0)); }
    Notes& cc(unsigned t, int number, int value, int ch = 0) { return at(t, three(0xb0 | ch, number, value)); }
    Notes& program(unsigned t, int p, int ch = 0) { return at(t, {char(0xc0 | ch), char(p)}); }
    Notes& bend(unsigned t, int value, int ch = 0) { return at(t, three(0xe0 | ch, value & 127, value >> 7)); }
    Notes& tempo(unsigned t, unsigned micro) { return at(t, "\xff\x51\x03" + be(micro, 3)); }
    Notes& end(unsigned t) { return at(t, string("\xff\x2f\0", 3)); }
};

static string smf(const std::vector<string>& tracks, int format = -1, int division = 500) {  // 500: a tick is 1 ms
    string out = "MThd" + be(6, 4) + be(unsigned(format < 0 ? tracks.size() > 1 : format), 2) + be(unsigned(tracks.size()), 2) +
                 be(unsigned(division), 2);
    for (const string& t : tracks) out += "MTrk" + be(unsigned(t.size()), 4) + t;
    return out;
}
static string midi(const Notes& n) { return smf({n.data}); }

// ---------------------------------------------------------------- playing

static std::wstring set_path, song_path;

static FILE* opened(const string& data) {
    check::put(song_path, data);
    return _wfopen(song_path.c_str(), L"rb");
}
static std::unique_ptr<Raw> play(const string& data, const std::wstring& sounds = L"") {
    FILE* f = opened(data);
    return f ? open_midi(f, sounds.empty() ? set_path : sounds) : nullptr;
}
static double seconds_of(const string& data) {
    FILE* f = opened(data);
    const double s = midi_seconds(f);
    fclose(f);
    return s;
}

struct Audio {
    std::vector<float> s;
    size_t frames() const { return s.size() / 2; }
    float left(double t) const { const size_t i = size_t(t * SR); return i < frames() ? s[2 * i] : -9; }
    float right(double t) const { const size_t i = size_t(t * SR); return i < frames() ? s[2 * i + 1] : -9; }
    double peak(double from, double to) const {
        double p = 0;
        for (size_t i = size_t(from * SR) * 2; i < size_t(to * SR) * 2 && i < s.size(); i++) p = std::max(p, double(fabsf(s[i])));
        return p;
    }
    // From the rising zero crossings of the left side
    double hertz(double from, double to) const {
        double first = -1, last = 0;
        int turns = -1;
        for (size_t i = size_t(from * SR) + 1; i < size_t(to * SR) && i < frames(); i++) {
            const float a = s[2 * i - 2], b = s[2 * i];
            if (a >= 0 || b < 0) continue;
            last = double(i - 1) + a / (a - b), turns++;
            if (first < 0) first = last;
        }
        return turns > 0 ? turns * SR / (last - first) : 0;
    }
};

static Audio whole(Raw& raw, int step = 4096) {
    Audio a;
    std::vector<float> block(size_t(step) * 2);
    for (int n; (n = raw.read(block.data(), step)) > 0 && a.frames() < 40u * SR;) a.s.insert(a.s.end(), block.begin(), block.begin() + 2 * n);
    return a;
}
static Audio sound(const Notes& n) {
    auto raw = play(midi(n));
    CHECK(raw, "the test's own file to be accepted");
    return raw ? whole(*raw) : Audio();
}

static bool close_to(double got, double want, double tolerance, const char* what) {
    const bool ok = fabs(got - want) <= tolerance;
    if (!ok) printf("  %s: got %.6f, expected %.6f\n", what, got, want);
    return ok;
}
#define EXPECT_NEAR(got, want, tolerance, what) CHECK(close_to(got, want, tolerance, what), what)

constexpr double FULL = GAIN * CENTRE * .5;  // one side of a constant of half scale, everything at its most
static double squared(int v) { return v * v / (127. * 127); }
static double db(double d) { return pow(10, d / 20); }

static Notes one(int program, int key = 60, int velocity = 127, unsigned length = 3000) {
    Notes n;
    n.program(0, program).cc(0, 7, 127).on(0, key, velocity).off(length, key).end(length);
    return n;
}

// ---------------------------------------------------------------- tests

static void kinds_and_length() {
    const string song = midi(one(DC));
    FILE* f = opened(song);
    fseek(f, 3, SEEK_SET);
    CHECK(is_midi(f) && ftell(f) == 0, "a MIDI file to be known, and left at its start");
    CHECK(midi_seconds(f) == 5 && ftell(f) == 0, "the length to be the last event and two seconds more");
    fclose(f);
    const string body = "RMID" + chunk("JUNK", "abc") + chunk("data", song) + chunk("RIFF", "DLS rubbish");
    const string rmi = "RIFF" + le(unsigned(body.size()), 4) + body;
    for (const string& other : {string("RIFF\4\0\0\0WAVE", 12), string("MTr"), string("")}) {
        f = opened(other);
        CHECK(!is_midi(f) && midi_seconds(f) == -1, "a WAV, a short file and an empty one not to be MIDI");
        fclose(f);
    }
    f = opened(rmi);
    CHECK(is_midi(f) && midi_seconds(f) == 5, "a RIFF MIDI file to be known, with its sounds ignored");
    fclose(f);
    auto a = play(rmi), b = play(song);
    CHECK(a && b && whole(*a).s == whole(*b).s, "a RIFF MIDI file to sound as the file inside it");

    auto raw = play(song);
    CHECK(raw && raw->rate == SR && raw->channels == 2 && raw->length() == 5 * SR && !raw->broken, "44.1 kHz stereo, 5 s");
    const Audio all = whole(*raw, 1000);
    EXPECT_NEAR(double(all.frames()), 5 * SR, 0, "as many frames as the length says");
    float rest[2];
    CHECK(raw->read(rest, 1) == 0, "nothing after the end");
    CHECK(raw->seek(99999999) && raw->read(rest, 1) == 0 && raw->seek(-5) && raw->read(rest, 1) == 1, "jumps outside to be held");
    // The note is still held when the last second fades out
    Notes held;
    held.program(0, DC).cc(0, 7, 127).on(0, 60).end(2000);
    const Audio faded = sound(held);
    EXPECT_NEAR(faded.left(2.9), FULL, 1e-4, "full loudness before the fade");
    EXPECT_NEAR(faded.left(3.5), FULL / 2, 1e-3, "half of it in the middle of the last second");
    EXPECT_NEAR(faded.left(4 - 1. / SR), 0, 1e-4, "silence at the end");
}

static void pitch() {
    EXPECT_NEAR(sound(one(TONE, 69)).hertz(.5, 2.5), 441, .05, "the sample's own key at its own speed");
    EXPECT_NEAR(sound(one(TONE, 81)).hertz(.5, 2.5), 882, .1, "an octave up");
    EXPECT_NEAR(sound(one(TONE, 57)).hertz(.5, 2.5), 220.5, .05, "an octave down");
    EXPECT_NEAR(sound(one(SLOW, 69)).hertz(.5, 2.5), 220.5, .05, "a sample of 22050 Hz");
    EXPECT_NEAR(sound(one(ITSELF, 69)).hertz(.5, 2.5), 441, .05, "the wave's own key, where the region names none");
    EXPECT_NEAR(sound(one(FINE, 69)).hertz(.5, 2.5), 441 * pow(2, 1 / 12.), .1, "a fine tuning of 100 cents");
    EXPECT_NEAR(sound(one(TONE, 69)).peak(.5, 2.5), 16000 / 32768. * GAIN * CENTRE, 1e-4, "the sine at its height");

    Notes n = one(TONE, 69, 127, 8000);
    n = Notes();
    n.program(0, TONE).on(0, 69).bend(1000, 16383).bend(2000, 0).cc(3000, 101, 0).cc(3000, 100, 0).cc(3000, 6, 12)
        .bend(3000, 16383).cc(4000, 38, 50).cc(5000, 101, 127).cc(5000, 6, 2).bend(6000, 8192).end(7000);
    const Audio a = sound(n);
    const double nearly = 8191 / 8192.;
    EXPECT_NEAR(a.hertz(1.1, 1.9), 441 * pow(2, 2 * nearly / 12), .2, "bent up by the usual two semitones");
    EXPECT_NEAR(a.hertz(2.1, 2.9), 441 * pow(2, -2 / 12.), .2, "and down");
    EXPECT_NEAR(a.hertz(3.1, 3.9), 441 * pow(2, 12 * nearly / 12), .4, "a range of twelve semitones");
    EXPECT_NEAR(a.hertz(4.1, 4.9), 441 * pow(2, 12.5 * nearly / 12), .4, "and fifty cents");
    EXPECT_NEAR(a.hertz(5.1, 5.9), 441 * pow(2, 12.5 * nearly / 12), .4, "no range change after the parameter was let go");
    EXPECT_NEAR(a.hertz(6.1, 6.9), 441, .1, "back in the middle");

    Notes other;  // a non-registered parameter's number takes the place of the range's
    other.program(0, TONE).cc(0, 101, 0).cc(0, 100, 0).cc(0, 99, 1).cc(0, 98, 8).cc(0, 6, 12).on(0, 69).bend(0, 16383).end(2000);
    EXPECT_NEAR(sound(other).hertz(.5, 1.5), 441 * pow(2, 2 * nearly / 12), .2, "data for another parameter to leave the range");
}

static void loudness_and_pan() {
    EXPECT_NEAR(sound(one(DC)).left(1), FULL, 1e-4, "everything at its most, in the middle");
    EXPECT_NEAR(sound(one(DC)).right(1), FULL, 1e-4, "the same on the right");
    EXPECT_NEAR(sound(one(DC, 60, 64)).left(1), FULL * squared(64), 1e-4, "velocity counts squared");
    EXPECT_NEAR(sound(one(EIGHT)).left(1), FULL, 1e-4, "an 8-bit sample");
    for (int number : {7, 11}) {
        Notes n;
        n.program(0, DC).cc(0, 7, 127).on(0, 60).cc(1000, number, 64).cc(2000, number, 0).end(3000);
        const Audio a = sound(n);
        EXPECT_NEAR(a.left(.5), FULL, 1e-4, "full before the controller");
        EXPECT_NEAR(a.left(1.5), FULL * squared(64), 1e-4, "volume and expression count squared");
        EXPECT_NEAR(a.left(2.5), 0, 1e-6, "and can silence");
    }
    Notes usual;
    usual.program(0, DC).on(0, 60).end(1000);
    EXPECT_NEAR(sound(usual).left(.5), FULL * squared(100), 1e-4, "the channel volume begins at 100");
    Notes pan;
    pan.program(0, DC).cc(0, 7, 127).on(0, 60).cc(1000, 10, 0).cc(2000, 10, 1).cc(3000, 10, 127).cc(4000, 10, 96).end(5000);
    const Audio a = sound(pan);
    const double side = GAIN * .5;
    EXPECT_NEAR(a.left(1.5), side, 1e-4, "all to the left");
    EXPECT_NEAR(a.right(1.5), 0, 1e-6, "none to the right");
    EXPECT_NEAR(a.left(2.5), side, 1e-4, "1 is as far left as 0");
    EXPECT_NEAR(a.left(3.5), 0, 1e-6, "all to the right");
    EXPECT_NEAR(a.right(3.5), side, 1e-4, "at full");
    const double angle = (.5 + 32 / 126.) * 1.5707963;
    EXPECT_NEAR(a.left(4.5), side * cos(angle), 1e-4, "part way right, with constant power, left");
    EXPECT_NEAR(a.right(4.5), side * sin(angle), 1e-4, "part way right, right");
    const Audio left = sound(one(LEFT));
    EXPECT_NEAR(left.left(1), side, 1e-4, "the instrument's own place: left");
    EXPECT_NEAR(left.right(1), 0, 1e-6, "and nothing right");
    EXPECT_NEAR(sound(one(HUGE_GAIN)).left(1), GAIN * CENTRE * 256 / 32768 * db(12), 1e-4, "a sample's gain to stop at +12 dB");
    // A change in the middle of a note moves over one block, without a step
    Notes step;
    step.program(0, DC).cc(0, 7, 127).on(0, 60).cc(1000, 7, 0).end(2000);
    const Audio s = sound(step);
    double jump = 0;
    for (size_t i = 1; i < size_t(1.5 * SR); i++)
        if (i > SR / 2) jump = std::max(jump, double(fabsf(s.s[2 * i] - s.s[2 * i - 2])));
    CHECK(jump < FULL / 50, "a volume change to move smoothly");
}

static void timing() {
    auto starts = [](const string& song) {
        auto raw = play(song);
        if (!raw) return -1.;
        const Audio a = whole(*raw);
        for (size_t i = 0; i < a.frames(); i++)
            if (a.s[2 * i] > .01f) return double(i) / SR;
        return -2.;
    };
    const double block = 64. / SR;
    Notes n;
    n.program(0, DC).on(1234, 60).end(2000);
    EXPECT_NEAR(starts(midi(n)), 1.234, block, "a note at 1234 ticks of 1 ms");
    Notes changed;
    changed.program(0, DC).tempo(1000, 1000000).on(2000, 60).end(2500);
    EXPECT_NEAR(starts(midi(changed)), 3, block, "1 s at the first tempo and 2 s at half of it");
    EXPECT_NEAR(seconds_of(midi(changed)), 6, 1e-4, "the length with a tempo change");
    Notes tempo, part;
    tempo.tempo(0, 250000).end(0);
    part.program(0, DC).on(1000, 60).end(1000);
    EXPECT_NEAR(starts(smf({tempo.data, part.data})), .5, block, "the first track's tempo for the second");
    // 25 frames a second, 40 ticks a frame: a tick is 1 ms whatever the tempo says
    EXPECT_NEAR(starts(smf({changed.data}, 0, 0xe728)), 2, block, "ticks of time code, without tempo");
    EXPECT_NEAR(starts(smf({n.data}, 0, 0xe350)), 1.234 * 1000 / (80 * 30000 / 1001.), block, "29.97 frames a second");
    // Running status: the second and third note have no status byte of their own, and a meta event lies between
    const string running = string("\0\xc0\0", 3) + vlq(500) + "\x90\x3c\x7f" + vlq(500) + string("\x3c\0", 2) +
                           string("\0\xff\x01\x02hi", 6) + vlq(500) + "\x3c\x7f" + vlq(100) + string("\xff\x2f\0", 3);
    auto raw = play(smf({running}));
    CHECK(raw, "running status to be accepted");
    if (raw) {
        const Audio a = whole(*raw);
        CHECK(a.peak(.6, .9) > .01 && a.peak(1.1, 1.4) < .001 && a.peak(1.6, 1.9) > .01, "running status to go on with note on");
    }
}

static void envelopes() {
    const Audio a = sound(one(ENVELOPE, 60, 127, 3000));
    EXPECT_NEAR(a.left(.25), FULL * .25, 2e-3, "a quarter of the way up a rise of 1 s");
    EXPECT_NEAR(a.left(.75), FULL * .75, 2e-3, "three quarters");
    EXPECT_NEAR(a.left(1.25), FULL * db(-24), 2e-4, "a quarter second of a fall of 96 dB a second");
    EXPECT_NEAR(a.left(1.9), FULL * db(-48), 2e-5, "stopped at half of 96 dB");
    EXPECT_NEAR(a.left(2.9), FULL * db(-48), 2e-5, "and held");
    EXPECT_NEAR(a.left(3.25), FULL * db(-48 - 24), 2e-6, "let go, at 96 dB a second");
    EXPECT_NEAR(a.left(3.6), 0, 1e-9, "silent after 96 dB");
    Notes early;
    early.program(0, ENVELOPE).cc(0, 7, 127).on(0, 60).off(500, 60).end(1000);
    EXPECT_NEAR(sound(early).left(.625), FULL * .5 * db(-12), 2e-3, "let go while rising: from where it was");
    const Audio dying = sound(one(DYING, 60));
    EXPECT_NEAR(dying.left(.5), FULL * db(-48), 2e-4, "falling to nothing");
    EXPECT_NEAR(dying.left(1.2), 0, 1e-9, "gone");
    // Velocity 64 shortens the rise by an octave of time (2400 * 64/128), key 64 the fall in the same way
    const Audio v = sound(one(VELOCITY, 64, 64));
    EXPECT_NEAR(v.left(.25), FULL * squared(64) * .5, 2e-3, "a harder note rises faster");
    EXPECT_NEAR(v.left(.5 + .25), FULL * squared(64) * db(-48), 2e-4, "a higher note falls faster");
    // Off in the same tick as on: still heard
    Notes blip;
    blip.program(0, DC).cc(0, 7, 127).on(100, 60).off(100, 60).end(500);
    CHECK(sound(blip).peak(.09, .12) > .05, "a note of no length to be heard");
    Notes zero;
    zero.program(0, QUIET).cc(0, 7, 127).on(0, 60).on(500, 60, 0).end(1000);
    const Audio z = sound(zero);  // a release of 2 s: 48 dB a second
    EXPECT_NEAR(z.left(.75), z.left(.4) * db(-12), 1e-4, "velocity 0 to end a note as note off does");
    Notes soon;
    soon.program(0, QUICK).cc(0, 7, 127).on(100, 60).off(100, 60).end(500);
    CHECK(sound(soon).peak(.09, .12) > .05, "a note of no length to get its first block of the rise");

    const Audio shot = sound(one(SHOT));
    CHECK(shot.peak(.01, .09) > .1 && shot.peak(.11, 2) == 0, "a sample without a loop to end where it ends, at 0.1 s");
    CHECK(sound(one(DC)).peak(2.5, 2.9) > .1, "a looped one to go on");
    const Audio intro = sound(one(INTRO));
    EXPECT_NEAR(intro.left(.05), FULL, 1e-4, "what comes before a loop, once");
    for (double t : {.15, 1.0, 2.5}) EXPECT_NEAR(intro.left(t), FULL / 2, 1e-4, "then only the loop");
}

static void modulation() {
    Notes n;
    n.program(0, VIBRATO).on(0, 69).cc(1000, 1, 127).cc(2000, 1, 0).end(3000);
    const Audio a = sound(n);
    auto spread = [&](double from) {  // the highest and lowest pitch over windows of 40 ms
        double low = 1e9, high = 0;
        for (int i = 0; i < 20; i++) {
            const double f = a.hertz(from + i * .04, from + i * .04 + .04);
            low = std::min(low, f), high = std::max(high, f);
        }
        return high - low;
    };
    CHECK(spread(.1) < 1, "no vibrato with the wheel down");
    EXPECT_NEAR(spread(1.1), 2 * 441 * 100 * log(2.) / 1200, 6, "100 cents up and down with the wheel up");
    CHECK(spread(2.1) < 1, "none again");
    EXPECT_NEAR(a.hertz(1.0, 2.0), 441, .5, "and the middle stays where it was");

    Notes tremble;
    tremble.program(0, TREMBLE).cc(0, 7, 127).on(0, 60, 64).cc(2000, 1, 127).end(3000);
    const Audio t = sound(tremble);
    const double plain = FULL * squared(64);
    EXPECT_NEAR(t.left(.5), plain, 1e-4, "no tremble before its delay of 1 s");
    EXPECT_NEAR(t.left(1.1), plain * db(4), 2e-3, "4 dB up a quarter turn of 2.5 Hz later");
    EXPECT_NEAR(t.left(1.3), plain * db(-4), 2e-3, "and down");
    EXPECT_NEAR(t.left(2.3), plain * db(8), 4e-3, "twice as deep with the wheel up");

    const Audio b = sound(one(BENT, 69));
    EXPECT_NEAR(b.hertz(1.5, 2.5), 882, .2, "the second envelope lifts an octave");
    EXPECT_NEAR(b.hertz(.45, .55), 441 * pow(2, .5), 3, "half an octave half way up");

    // Velocity 64: a rise of 0.5 s. Key 64: a fall that would take 1 s for the whole way, so 0.5 s to the half.
    const Audio s = sound(one(SWEEP, 64, 64, 2000));
    const double key = 441 * pow(2, -5 / 12.);  // five semitones below the sample's own A4
    EXPECT_NEAR(s.hertz(.2, .3), key * pow(2, .5), 3, "the rise, shortened by the velocity");
    EXPECT_NEAR(s.hertz(.7, .8), key * pow(2, .75), 3, "the fall, shortened by the key");
    EXPECT_NEAR(s.hertz(1.2, 1.9), key * pow(2, .5), .2, "held at half");
    EXPECT_NEAR(s.hertz(2.2, 2.3), key * pow(2, .25), 2, "and falling from there when let go");
    EXPECT_NEAR(s.hertz(2.6, 3.5), key, .2, "to none");
}

static void controllers() {
    Notes pedal;
    pedal.program(0, DC).cc(0, 64, 127).on(0, 60).off(500, 60).cc(1500, 64, 0).end(2000);
    Audio a = sound(pedal);
    CHECK(a.peak(1.0, 1.4) > .05 && a.peak(1.6, 1.9) == 0, "the pedal to hold a note until it is lifted");
    Notes off;
    off.program(0, DC).on(0, 60).on(0, 64).cc(500, 123, 0).end(1000);
    a = sound(off);
    CHECK(a.peak(.3, .4) > .05 && a.peak(.6, .9) == 0, "all notes off to end them");
    Notes held;
    held.program(0, QUIET).cc(0, 64, 127).on(0, 60).cc(500, 123, 0).cc(1000, 120, 0).end(2000);
    a = sound(held);
    CHECK(a.peak(.6, .9) > .001, "all notes off to leave what the pedal holds");
    CHECK(a.peak(1.02, 1.9) == 0, "all sound off to end it at once, whatever pedal and release say");
    Notes reset;
    reset.program(0, TONE).cc(0, 7, 64).cc(0, 11, 0).bend(0, 16383).cc(0, 64, 127).on(0, 69).off(100, 69)
        .cc(500, 121, 0).on(1000, 69).end(2000);
    a = sound(reset);
    CHECK(a.peak(.6, .9) == 0, "reset all controllers to lift the pedal");
    EXPECT_NEAR(a.peak(1.5, 1.9), 16000 / 32768. * GAIN * CENTRE * squared(64), 1e-4, "expression back, volume kept");
    EXPECT_NEAR(a.hertz(1.1, 1.9), 441, .1, "and the bend back");
    Notes gm;
    gm.program(0, TONE).cc(0, 7, 127).cc(0, 10, 0).on(0, 69).at(500, string("\xf0\x05\x7e\x7f\x09\x01\xf7", 7)).program(1000, DC)
        .on(1000, 60).end(2000);
    a = sound(gm);
    CHECK(a.peak(.6, .9) == 0, "GM on to silence everything");
    EXPECT_NEAR(a.left(1.5), FULL * squared(100), 1e-4, "and to set volume and pan as at the start");
    Notes gm2;
    gm2.program(0, DC).on(0, 60).at(500, string("\xf0\x05\x7e\x7f\x09\x03\xf7", 7)).end(1000);
    CHECK(sound(gm2).peak(.6, .9) == 0, "General MIDI 2 on to do the same");
}

static void instruments() {
    auto level = [](const Notes& n) { return double(sound(n).left(.5)) / FULL; };
    Notes n;
    n.program(0, HALF).on(0, 60).cc(0, 7, 127).end(1000);
    Notes loud;
    loud.cc(0, 7, 127).program(0, HALF).on(0, 60).end(1000);
    EXPECT_NEAR(level(loud), .5, 1e-3, "program change");
    Notes bank;
    bank.cc(0, 0, 8).program(0, DC).cc(0, 7, 127).on(0, 60).end(1000);
    EXPECT_NEAR(level(bank), .5, 1e-3, "the other bank's variation");
    Notes unchanged;
    unchanged.program(0, DC).cc(0, 0, 8).cc(0, 7, 127).on(0, 60).end(1000);
    EXPECT_NEAR(level(unchanged), 1, 1e-3, "a bank only takes effect at a program change");
    Notes fine_bank;
    fine_bank.cc(0, 32, 1).program(0, DC).cc(0, 7, 127).on(0, 60).end(1000);
    EXPECT_NEAR(level(fine_bank), .25, 1e-3, "the bank's low byte");
    Notes unknown;
    unknown.cc(0, 0, 9).cc(0, 32, 3).program(0, DC).cc(0, 7, 127).on(0, 60).end(1000);
    EXPECT_NEAR(level(unknown), 1, 1e-3, "an unknown bank falls back to the first");
    Notes missing_program;
    missing_program.program(0, 100).cc(0, 7, 127).on(0, 60).end(1000);
    EXPECT_NEAR(level(missing_program), 0, 1e-9, "a program the set lacks is silent");
    for (const auto& [key, velocity, want] : {std::tuple{59, 127, 1.}, std::tuple{60, 63, .5}, std::tuple{60, 64, .25}}) {
        Notes layer;
        layer.program(0, LAYER).cc(0, 7, 127).on(0, key, velocity).end(1000);
        EXPECT_NEAR(level(layer) / squared(velocity), want, 1e-3, "the region for this key and velocity");
    }
    Notes drum;
    drum.program(0, HALF, 9).cc(0, 7, 127, 9).on(0, 36, 127, 9).end(1000);
    EXPECT_NEAR(level(drum), 1, 1e-3, "channel 10 to play drums; a kit that is not there gives the standard one");
    Notes standard;
    standard.cc(0, 7, 127, 9).on(0, 36, 127, 9).end(1000);
    EXPECT_NEAR(level(standard), 1, 1e-3, "the standard kit");
    Notes kit;
    kit.program(0, 8, 9).cc(0, 7, 127, 9).on(0, 36, 127, 9).end(1000);
    EXPECT_NEAR(level(kit), .5, 1e-3, "another kit");
    Notes quieter;
    quieter.cc(0, 7, 127, 9).on(0, 49, 127, 9).end(1000);
    EXPECT_NEAR(level(quieter), .1, 1e-3, "a sample's own gain of -20 dB");
    Notes nothing;
    nothing.cc(0, 7, 127, 9).on(0, 60, 127, 9).end(1000);
    EXPECT_NEAR(level(nothing), 0, 1e-9, "a key with no drum is silent");

    Notes twice;
    twice.program(0, OVERLAP).cc(0, 7, 127).on(0, 60).on(500, 60).end(1000);
    EXPECT_NEAR(sound(twice).left(.7) / FULL, 2, 1e-3, "a sound that may overlap itself to do so");
    Notes first, second;  // at one tick the first track's events come first
    first.program(100, HALF).cc(100, 7, 127).end(1000);
    second.on(100, 60).end(1000);
    auto ordered = play(smf({first.data, second.data})), other = play(smf({second.data, first.data}));
    CHECK(ordered && other, "both files to be accepted");
    if (ordered && other) {
        EXPECT_NEAR(whole(*ordered).left(.5) / FULL, .5, 1e-3, "the program set by the first track for the note of the second");
        EXPECT_NEAR(whole(*other).left(.5) / FULL, squared(127), 1e-3, "and not for a note that comes before it");
    }
    Notes hats;
    hats.cc(0, 7, 127, 9).on(0, 46, 127, 9).on(500, 42, 127, 9).end(1000);
    const Audio a = sound(hats);
    EXPECT_NEAR(a.left(.4) / FULL, .25, 1e-3, "the open hi-hat");
    EXPECT_NEAR(a.left(.6) / FULL, .5, 1e-3, "ended by the closed one of the same group");
    Notes again;
    again.program(0, DC).cc(0, 7, 127).on(0, 60).on(500, 60).on(500, 62).end(1000);
    EXPECT_NEAR(sound(again).left(.7) / FULL, 2, 1e-3, "a key struck again to end its first note, not add to it");
}

static void voices() {
    const double each = GAIN * CENTRE * 256 / 32768;  // a quiet constant: 64 of them stay below full scale
    Notes n;
    n.program(0, QUIET).cc(0, 7, 127);
    for (int key = 0; key < 64; key++) n.on(0, key, key == 40 ? 20 : 100);
    n.on(500, 64, 100).end(1000);
    const Audio a = sound(n);
    EXPECT_NEAR(a.left(.4), each * (63 * squared(100) + squared(20)), 2e-4, "64 voices");
    EXPECT_NEAR(a.left(.6), each * 64 * squared(100), 2e-4, "the quietest makes room for a 65th");
    Notes old;
    old.program(0, QUIET).cc(0, 7, 127);
    for (int key = 0; key < 64; key++) old.on(unsigned(key) * 10, key, 100);
    old.on(700, 64, 100).off(800, 0).end(4000);
    EXPECT_NEAR(sound(old).left(1.5), each * 64 * squared(100), 2e-4, "of equals, the oldest makes room");
    Notes done;  // 63 short sounds that have ended make room before the quietest one that still sounds
    done.program(0, QUIET).cc(0, 7, 127).program(0, SHOT, 1).cc(0, 7, 127, 1).on(0, 1, 20);
    for (int key = 0; key < 63; key++) done.on(0, 60 + key, 100, 1);  // above its own key: over in 0.1 s
    done.on(500, 64, 100).end(1000);
    EXPECT_NEAR(sound(done).left(.6), each * (squared(20) + squared(100)), 2e-5, "a finished sound's place to be free");
    Notes many;
    many.program(0, QUIET).cc(0, 7, 127);
    for (int i = 0; i < 100; i++) many.on(0, i, 100);
    many.end(1000);
    EXPECT_NEAR(sound(many).left(.5), each * 64 * squared(100), 2e-4, "never more than 64");
    Notes flood;  // more note starts in one moment than could ever be heard are not even looked at
    for (int ch = 0; ch < 3; ch++) flood.program(0, QUIET, ch).cc(0, 7, 127, ch);
    for (int i = 0; i < 256; i++) flood.on(0, i % 128, 100, i / 128);
    flood.on(0, 5, 127, 2).end(1000);
    EXPECT_NEAR(sound(flood).left(.5), each * 64 * squared(100), 2e-4, "the 257th note of one block to be passed over");
    Notes choked;  // a voice that is being ended makes room before the quietest one that goes on
    choked.program(0, QUIET).cc(0, 7, 127);
    for (int key = 0; key < 64; key++) choked.on(0, key, key == 40 ? 60 : 100);
    choked.on(500, 5, 100).end(1000);
    EXPECT_NEAR(sound(choked).left(.6), each * (63 * squared(100) + squared(60)), 1e-4, "an ended voice's place to be taken first");
}

// A note that starts and ends within one block, on a loop shorter than what the block goes through
static void short_loops() {
    auto check_block = [](const Notes& n, size_t first, int step, const char* what) {
        const Audio a = sound(n);
        int wrong = 0;
        for (int i = 0; i <= 64; i++) {  // the first block, and the frame that follows it
            const double want = (step * i % 10) * 1000 / 32768. * GAIN * CENTRE;
            wrong += a.frames() <= first + size_t(i) || fabs(a.s[2 * (first + size_t(i))] - want) > 1e-4;
        }
        CHECK(!wrong, what);
    };
    for (const auto& [key, step] : {std::pair{60, 1}, std::pair{72, 2}, std::pair{96, 8}}) {
        Notes n;
        n.program(0, RING).cc(0, 7, 127).on(0, key).off(0, key).end(100);
        check_block(n, 0, step, "a short note from the start of its sample");
    }
    // The bend is set in an earlier block: 12 semitones down from two octaves up. 200 ms is in the block at frame 8768.
    Notes bent;
    bent.program(0, RING).cc(0, 7, 127).cc(0, 101, 0).cc(0, 100, 0).cc(0, 6, 12).bend(100, 0).on(200, 84).off(200, 84).end(300);
    check_block(bent, 8768, 2, "a short bent note from the start of its sample");
    // Ended at once in the same way by all sound off and by another note of its key
    Notes cut;
    cut.program(0, RING).cc(0, 7, 127).on(0, 72).cc(0, 120, 0).end(100);
    check_block(cut, 0, 2, "all sound off in the first block");
}

// What one moment full of events costs, counted rather than timed
static void hostile_events() {
    auto work = [](const std::string& events) {
        std::string t = std::string("\0\xc0", 2) + char(QUIET);
        for (int key = 0; key < 64; key++) t += std::string("\0\x90", 2) + char(key) + char(100);
        auto raw = play(smf({t + events + std::string("\0\xff\x2f\0", 4)}));
        float out[2 * 4096];
        pitch_sums = 0;
        if (!raw) return -1ll;
        for (int i = 0; i < 4; i++) raw->read(out, 4096);
        return pitch_sums;
    };
    std::string off("\0\xb0\x78\0", 4), reset, again = std::string("\0\x90\x3c\x64", 4);
    for (int i = 0; i < 20000; i++) off += std::string("\0\x78\0", 3);
    for (int i = 0; i < 20000; i++) reset += std::string("\0\xf0\x05\x7e\x7f\x09\x01\xf7", 8);
    for (int i = 1; i < 20000; i++) again += vlq(i % 250 == 0) + std::string("\x3c\x64", 2);
    const long long a = work(off), b = work(reset), c = work(again);
    CHECK(a > 0 && a < 30000, "20,000 times all sound off to cost each voice once");
    CHECK(b > 0 && b < 30000, "20,000 resets likewise");
    CHECK(c > 0 && c < 300000, "one key struck 250 times a block to cost each note once");
    // A bend for each of 1,000 blocks, with vibrato: one sum a voice and bend
    std::string bends("\0\xb0\x01\x7f", 4);
    for (int i = 0; i < 64; i++) bends += std::string("\0\xc0", 2) + char(VIBRATO) + std::string("\0\x90", 2) + char(i + 64) + char(100);
    bends += std::string("\0\xe0\0\x40", 4);
    for (int i = 0; i < 1000; i++) bends += std::string("\x02", 1) + char(i % 100) + char(60);  // 2 ms apart
    auto raw = play(smf({bends + std::string("\0\xff\x2f\0", 4)}));
    pitch_sums = 0;
    CHECK(raw && raw->seek(2 * SR) && pitch_sums >= 64 * 999 && pitch_sums < 64 * 1100, "a jump over bends to sum once for each");
}

// ---------------------------------------------------------------- jumps

static string busy() {
    Notes a, b, drums;
    a.tempo(0, 500000).program(0, VIBRATO).cc(0, 1, 60).program(0, BENT, 1).program(0, ENVELOPE, 2).program(0, TREMBLE, 3);
    for (int i = 0; i < 60; i++) {
        const unsigned t = unsigned(i) * 97;
        a.on(t, 50 + i % 17).bend(t + 13, 8192 + (i % 7 - 3) * 900).cc(t + 31, 11, 70 + i % 50).off(t + 90, 50 + i % 17);
    }
    a.tempo(6000, 400000).end(6500);
    for (int i = 0; i < 40; i++) {
        const unsigned t = unsigned(i) * 139;
        b.on(t, 45 + i % 23, 90, 1).on(t + 1, 70 - i % 11, 80, 2).cc(t + 40, 64, i % 3 ? 127 : 0, 2).off(t + 60, 45 + i % 23, 1)
            .off(t + 70, 70 - i % 11, 2).on(t + 75, 40 + i % 9, 70, 3).cc(t + 100, 10, i * 3, 1).off(t + 130, 40 + i % 9, 3);
    }
    b.end(5600);
    drums.program(0, SHOT, 4);
    for (int i = 0; i < 90; i++) drums.on(unsigned(i) * 31, i % 2 ? 42 : 46, 100, 9).on(unsigned(i) * 31, 40 + i % 60, 90, 4);
    for (int i = 0; i < 80; i++) drums.on(2800 + unsigned(i) * 2, 20 + i, 50, 3);  // more than 64 at once
    drums.cc(4000, 121, 0, 1).cc(4500, 120, 0, 3).end(4600);
    return smf({a.data, b.data, drums.data});
}

static void jumps() {
    const string song = busy();
    auto raw = play(song);
    CHECK(raw, "the busy file to be accepted");
    if (!raw) return;
    const Audio straight = whole(*raw, 441);
    CHECK(straight.peak(0, 3) > .1 && straight.s.size() > 8u * SR, "it to be heard");
    auto again = play(song);
    CHECK(again && whole(*again, 37).s == straight.s, "the same samples whatever the size of the reads");
    std::vector<long long> places = {0, 1, 63, 64, 65, 127, 128, 44100, 123457, 2800 * 441 / 10, 100, static_cast<long long>(straight.frames()) - 1};
    for (unsigned i = 0, x = 12345; i < 60; i++) x = x * 1103515245u + 12345, places.push_back(x % (straight.s.size() / 2));
    int wrong = 0;
    float got[2 * 500];
    for (long long place : places) {
        CHECK(raw->seek(place), "the jump to be made");
        const int n = raw->read(got, 500);
        const long long want = std::min<long long>(500, static_cast<long long>(straight.frames()) - place);
        if (n != want || memcmp(got, &straight.s[size_t(place) * 2], size_t(n) * 2 * sizeof(float))) wrong++;
    }
    CHECK(!wrong, "every jump to give bit for bit what straight playing gave");
    raw->seek(SR);
    Audio rest = whole(*raw);
    CHECK(rest.s.size() == straight.s.size() - 2 * SR && !memcmp(rest.s.data(), &straight.s[2 * SR], rest.s.size() * sizeof(float)),
          "and the whole of the rest to be the same after a jump");
}

// ---------------------------------------------------------------- damage

static bool refused(const string& data) {
    FILE* f = opened(data);
    const double s = midi_seconds(f);
    fclose(f);
    auto raw = play(data);
    CHECK(!midi_sounds_missing(), "a bad file not to be blamed on the sounds");
    return s == -1 && !raw;
}

// Open, play some, jump about: nothing here may crash or hang
static void use(const string& data, const std::wstring& sounds) {
    auto raw = play(data, sounds);
    if (!raw) return;
    float got[2 * 300];
    raw->read(got, 300);
    raw->seek(raw->length() / 7), raw->read(got, 300);
    raw->seek(3), raw->read(got, 300);
}

static void damaged_files() {
    const string end("\0\xff\x2f\0", 4), note("\0\x90\x3c\x7f", 4);
    auto track = [&](const string& events) { return smf({events + end}); };
    CHECK(!refused(track(note)), "a small file to be accepted");
    CHECK(refused(smf({note + end}, 2)), "format 2 to be refused");
    CHECK(refused(smf({}, 0)), "a file without tracks");
    CHECK(!refused(smf(std::vector<string>(1024, end), 1)), "1024 tracks to be accepted");
    CHECK(refused(smf(std::vector<string>(1025, end), 1)), "1025 tracks");
    CHECK(refused(smf({end}, 0, 0)), "no ticks in a quarter");
    CHECK(refused(smf({end}, 0, 0xe700)), "no ticks in a frame");
    CHECK(refused(smf({end}, 0, 0xf028)), "a frame rate there is none of");
    CHECK(refused(track(string("\0\x3c\x7f", 3))), "data before any status");
    CHECK(refused(track(string("\0\x90\x80\x40", 4))), "a key above 127");
    CHECK(refused(track(string("\0\x90\x40\x80", 4))), "a velocity above 127");
    CHECK(refused(track(string("\0\xf4", 2))), "a status a file cannot have");
    CHECK(refused(track(string("\x80\x80\x80\x80\0", 5) + "\x90\x3c\x7f")), "a time of five bytes");
    CHECK(refused(track(string("\0\xff\x01\x7f", 4))), "a text longer than its track");
    CHECK(refused(track(string("\0\xf0\xff\xff\xff\x7f", 6))), "a system message longer than the file");
    CHECK(refused(smf({note + "\x05"})), "a track ending after a time");
    CHECK(refused(smf({string("\0\x90\x3c", 3)})), "a track ending inside a note");
    CHECK(refused("MThd" + be(6, 4) + be(0, 2) + be(2, 2) + be(500, 2) + "MTrk" + be(4, 4) + end), "a track that is not there");
    CHECK(refused("MThd" + be(6, 4) + be(0, 2) + be(1, 2) + be(500, 2) + "MTrk" + be(0x7fffffff, 4) + end), "a huge track length");
    CHECK(refused("MThd" + be(0xfffffff0u, 4) + be(0, 2) + be(1, 2) + be(500, 2)), "a huge header length");
    CHECK(!refused("MThd" + be(8, 4) + be(0, 2) + be(1, 2) + be(500, 2) + "??XFIH" + be(2, 4) + "hiMTrk" + be(4, 4) + end),
          "a longer header and an unknown chunk to be passed over");
    CHECK(refused("RIFF" + le(100, 4) + "RMID" + "data" + le(1000, 4) + smf({end})), "a RIFF chunk longer than the file");
    CHECK(refused("RIFF" + le(100, 4) + "RMID"), "a RIFF MIDI file with nothing in it");

    // 12 hours: at 8 s a tick (tempo 16 s, 2 ticks a quarter)
    Notes slow;
    slow.tempo(0, 16000000).end(5400);
    CHECK(!refused(smf({slow.data}, 0, 2)), "12 hours to be accepted");
    Notes slower;
    slower.tempo(0, 16000000).end(5401);
    CHECK(refused(smf({slower.data}, 0, 2)), "more than 12 hours");
    CHECK(refused(track(string("\xff\xff\xff\x7f\x90\x3c\x7f", 7))), "a time far beyond 12 hours");

    string many;  // running status: a time and two bytes a note
    many = string("\0\x90\x3c\x7f", 4);
    for (int i = 1; i < 499999; i++) many += string("\0\x3c\x7f", 3);
    CHECK(seconds_of(smf({many + end})) == 2, "500,000 events to be accepted");
    CHECK(seconds_of(smf({many + string("\0\x3c\x7f", 3) + end})) == -1, "500,001 events");
    auto raw = play(smf({many + end}));
    float got[2 * 4096];
    CHECK(raw && raw->read(got, 4096) == 4096 && got[2 * 2000] != 0, "500,000 notes at once to play");
    CHECK(seconds_of(smf({end + string(4 << 20, 0)})) == -1, "a file over 4 MB");

    const string good = smf({Notes().program(0, DC).on(0, 60).tempo(5, 400000).bend(20, 100).cc(30, 64, 127).off(90, 60)
                                  .at(95, string("\xf0\x05\x7e\x7f\x09\x01\xf7", 7)).end(100).data,
                              Notes().on(10, 36, 90, 9).end(40).data});
    CHECK(seconds_of(smf({string("\0\xff\x51\x03\x07\xa1\x20", 7)})) == 2,
          "a tempo as the very last bytes of a file");
    CHECK(!refused(good), "the file to be damaged to be good");
    int accepted = 0;
    for (size_t n = 0; n < good.size(); n++) accepted += seconds_of(good.substr(0, n)) >= 0;
    CHECK(!accepted, "a file cut off at any byte to be refused");
    const string rmi = "RIFF" + le(unsigned(good.size() + 12), 4) + "RMID" + chunk("data", good);
    for (const string& file : {good, rmi})
        for (size_t i = 0; i < file.size(); i++)
            for (int to : {0x00, 0x7f, 0x80, 0xff, file[i] ^ 1}) {
                string bad = file;
                bad[i] = char(to);
                use(bad, set_path);
            }
    CHECK(true, "no changed byte to crash the player");
}

static void damaged_sounds() {
    const string song = midi(Notes().on(0, 60).on(0, 36, 90, 9).bend(20, 100).off(90, 60).end(100));
    const std::wstring other = dir + L"\\bad.dls";
    auto result = [&](const string& set) {  // 1: plays, 0: refused for the sounds, -1: refused otherwise
        check::put(other, set);
        auto raw = play(song, other);
        return raw ? 1 : midi_sounds_missing() ? 0 : -1;
    };
    CHECK(!play(song, dir + L"\\none.dls") && midi_sounds_missing(), "no sound set: said so");
    CHECK(play(song) && !midi_sounds_missing(), "and forgotten at the next success");
    play(song, dir + L"\\none.dls");
    bool theirs = true;
    std::thread([&] { theirs = !play(song) || midi_sounds_missing(); }).join();
    CHECK(!theirs && midi_sounds_missing(), "each thread to learn of its own failure only");
    CHECK(result("") == 0 && result("RIFF\4\0\0\0WAVE") == 0 && result(string(5000, 'x')) == 0, "no sound set in these");
    Sample small = constant(16384);
    small.pcm.assign(8, 16384);
    const Sounding melodic{0, 0, false, {{0, 127, 0, {attack(.01), release(.1)}}}, {release(.2)}}, kit{0, 0, true, {{36, 36, 0, {}}}, {}};
    const string good = dls({small}, {melodic, kit});
    CHECK(result(good) == 1, "the small set to play");
    for (size_t n = 0; n < good.size(); n++) result(good.substr(0, n));
    for (size_t i = 0; i < good.size(); i++)
        for (int to : {0x00, 0x01, 0x7f, 0x80, 0xff}) {
            string bad = good;
            bad[i] = char(to);
            check::put(other, bad);
            use(song, other);
        }
    CHECK(true, "no cut or changed sound set to crash the player");

    // Lies about sizes, with the sample at the very end of a file of whole pages: reading past it would fault
    Sample last = constant(16384);
    last.loop = false, last.pcm.assign(64, 16384);
    string padded = dls({last}, {melodic});
    last.pcm.assign(64 + (4096 - padded.size() % 4096) / 2, 16384);
    padded = dls({last}, {melodic});
    CHECK(padded.size() % 4096 == 0 && result(padded) == 1, "the set of whole pages to play");
    if (auto ends = play(song, other)) CHECK(whole(*ends).peak(0, .03) > .1, "its sample to play through to the very end");
    auto lie = [&](const char* id, size_t offset, unsigned value) {
        string bad = padded;
        const size_t at = bad.find(id);
        bad.replace(at + 8 + offset, 4, le(value, 4));
        check::put(other, bad);
        use(song, other);
        return result(bad);
    };
    CHECK(lie("ptbl", 4, 0x40000000) == 0, "a count of waves beyond the table to leave no wave");
    CHECK(lie("ptbl", 8, 0x7ffffff0) == 0, "a wave beyond the file");
    CHECK(lie("wlnk", 8, 1) == 0, "a wave the table does not have");
    CHECK(lie("art1", 4, 0x15555556) == 1, "a count of connections beyond its chunk to be left out");
    CHECK(lie("data", size_t(-4), 0x7fffffff) == 0, "a sample longer than the file");
    for (unsigned from : {0u, 0xffffffffu, 5000u})
        for (unsigned length : {0xffffffffu, 0x80000000u, 4096u}) {
            Sample looped = constant(16384);
            looped.loop_from = 0;
            string bad = dls({looped}, {melodic});
            const size_t at = bad.find("wsmp") + 8 + 20;
            bad.replace(at + 8, 8, le(from, 4) + le(length, 4));
            check::put(other, bad);
            use(song, other);
        }
    CHECK(true, "no loop outside its sample to crash the player");
    // The table of waves at the very end, claiming far more entries than it has
    string table_last = padded;
    const size_t from = table_last.find("ptbl"), size = 8 + 8 + 4;
    const string table = table_last.substr(from, size);
    table_last.erase(from, size), table_last += table;
    CHECK(result(table_last) == 1, "the table may come last");
    table_last.replace(table_last.size() - 8, 4, le(4096, 4));
    table_last.replace(table_last.find("wlnk") + 16, 4, le(4095, 4));
    CHECK(result(table_last) == 0, "a table that claims more than it holds to be left out");
    Sounding crowd{0, 0, false, std::vector<Zone>(200, Zone{0, 127, 0, {}}), {}};
    crowd.zones[150].low = crowd.zones[150].high = 100;
    for (int i = 0; i < 150; i++) crowd.zones[size_t(i)].low = crowd.zones[size_t(i)].high = 1;
    check::put(other, dls({small}, {crowd}));
    auto raw = play(midi(Notes().on(0, 100).end(100)), other);
    CHECK(raw && whole(*raw).peak(0, 1) == 0, "no more than 128 regions of an instrument to be read");
}

// ---------------------------------------------------------------- Windows' own sounds

static void real_sounds() {
    wchar_t system[MAX_PATH] = {};
    GetSystemDirectoryW(system, MAX_PATH);
    if (!check::exists(std::wstring(system) + L"\\drivers\\gm.dls")) {
        check::put(dir + L"\\..\\not-checked.txt", "MIDI with Windows' own sounds (gm.dls is not there) NOT CHECKED");
        return;
    }
    auto open = [](const Notes& n) {
        FILE* f = opened(midi(n));
        return f ? open_midi(f) : nullptr;
    };
    // Every program on its own second, then the drums of the standard kit
    int silent = 0, loud = 0;
    for (int program = 0; program < 128; program++) {
        Notes n;
        n.program(0, program).on(0, 60, 100).off(900, 60).end(900);
        auto raw = open(n);
        if (!raw) {
            CHECK(false, "Windows' own sound set to be readable");
            return;
        }
        const double p = whole(*raw).peak(0, 1);
        silent += p < .003, loud += p >= .7;
    }
    CHECK(!silent, "every General MIDI program to be heard on middle C");
    CHECK(!loud, "one note not to come near full scale");
    int quiet_drums = 0;
    for (int key = 35; key <= 81; key++) {
        Notes n;
        n.on(0, key, 100, 9).off(100, key, 9).end(500);
        auto raw = open(n);
        quiet_drums += !raw || whole(*raw).peak(0, .5) < .003;
    }
    CHECK(!quiet_drums, "every General MIDI drum, keys 35 to 81, to be heard");
    // A4 of instruments with a clear pitch: the strongest period in half a second
    for (int program : {0, 19, 40, 56, 71, 73}) {
        Notes n;
        n.program(0, program).on(0, 69, 100).end(1500);
        auto raw = open(n);
        if (!raw) return;
        const Audio a = whole(*raw);
        double best = -1e30, period = 0, before = 0, after = 0;
        auto match = [&](int lag) {  // how alike the sound is to itself, this much later
            double sum = 0, one = 0, two = 0;
            for (size_t i = SR / 2; i < SR; i++) {
                const double x = a.s[2 * i], y = a.s[2 * (i + size_t(lag))];
                sum += x * y, one += x * x, two += y * y;
            }
            return sum / sqrt(one * two + 1e-30);
        };
        // Ten periods of 440 Hz, give or take half of one: finer than one, and free of the octave above
        for (int lag = 952; lag <= 1052; lag++) {
            const double m = match(lag);
            if (m > best) best = m, period = lag;
        }
        before = match(int(period) - 1), after = match(int(period) + 1);
        period += (before - after) / 2 / (before - 2 * best + after);
        EXPECT_NEAR(1200 * log2(10. * SR / period / 440), 0, 15, "A4 within 15 cents of 440 Hz");
    }
}

int wmain(int argc, wchar_t** argv) {
    dir = check::start(argc, argv);
    set_path = dir + L"\\tiny.dls", song_path = dir + L"\\song.mid";
    check::put(set_path, test_set());
    kinds_and_length();
    pitch();
    loudness_and_pan();
    timing();
    envelopes();
    modulation();
    controllers();
    instruments();
    voices();
    jumps();
    short_loops();
    hostile_events();
    damaged_files();
    damaged_sounds();
    real_sounds();
    return check::finish("midi_test");
}
