// run.ps1: fast links level
// The volume leveller and the sleep timer's arithmetic. Usage: level_test.exe <temp folder>
// Everything is made in memory; no file is written and no sound device is opened.
#include "../src/level.h"
#include "../src/sleep.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <vector>
#include "check.h"

using Sound = std::vector<float>;  // stereo, at 44.1 kHz

constexpr int RATE = 44100;
constexpr double PI = 3.14159265358979323846;
static const double CEILING = pow(10, -1 / 20.0);

static double db(double x) { return 20 * log10(x); }
static float amplitude(double dbfs) { return float(pow(10, dbfs / 20)); }

// A sine or square wave with this RMS level, both sides alike
static void add(Sound& s, double seconds, double rms_db, double hertz = 997, bool square = false) {
    const double top = amplitude(rms_db) * (square ? 1 : sqrt(2.0));
    for (int i = 0, n = int(seconds * RATE); i < n; i++) {
        double v = sin(2 * PI * hertz * (i + .5) / RATE);
        if (square) v = v < 0 ? -1 : 1;
        s.push_back(float(v * top)), s.push_back(float(v * top));
    }
}
static Sound tone(double seconds, double rms_db, double hertz = 997, bool square = false) {
    Sound s;
    add(s, seconds, rms_db, hertz, square);
    return s;
}
static Sound run(Leveller& l, Sound s) {
    for (size_t at = 0, frames = s.size() / 2; at < frames; at += 1024)
        l.process(&s[at * 2], int(std::min<size_t>(1024, frames - at)));
    return s;
}
static Sound run(const Sound& s) {
    Leveller l;
    return run(l, s);
}
static double rms(const Sound& s, double from, double to, int side = 0) {
    double sum = 0;
    const size_t first = size_t(from * RATE), end = size_t(to * RATE);
    for (size_t i = first; i < end; i++) sum += double(s[i * 2 + side]) * s[i * 2 + side];
    return db(sqrt(sum / double(end - first)));
}
static bool safe(const Sound& s) {  // finite and at most -1 dBFS
    for (float v : s) if (!(std::fabs(double(v)) <= CEILING)) return false;
    return true;
}
static double top(const Sound& s) {
    double most = 0;
    for (float v : s) most = std::max(most, std::fabs(double(v)));
    return most;
}

static void table() {
    const struct { double in, out; const char* what; } rows[] = {
        {-50, -41, "-50 dBFS to come out at -41"}, {-40, -31, "-40 dBFS to come out at -31"},
        {-30, -21, "-30 dBFS to come out at -21"}, {-20, -17, "-20 dBFS to come out at -17"},
        {-10, -13, "-10 dBFS to come out at -13"},
    };
    for (double hertz : {100.0, 997.0, 8000.0}) for (const auto& row : rows) {
        const Sound out = run(tone(4, row.in, hertz));
        const double left = rms(out, 3, 4), right = rms(out, 3, 4, 1);
        if (hertz == 997) printf("tone %.0f dBFS in, %.2f out\n", row.in, left);
        CHECK(std::fabs(left - row.out) <= .5 && std::fabs(right - row.out) <= .5, row.what);
    }
}

static void both_sides() {  // one gain for both, taken from their level together
    Sound s = tone(3, -10);
    for (size_t i = 1; i < s.size(); i += 2) s[i] *= .1f;
    const Sound out = run(s);
    const double left = rms(out, 2, 3), right = rms(out, 2, 3, 1);
    CHECK(std::fabs(left - right - 20) < .1, "a side 20 dB quieter to stay 20 dB quieter");
    // together -13 dBFS, so the gain is 9 - 0.6 * 17 = -1.2 dB
    CHECK(std::fabs(left - (-10 - 1.2)) <= .5, "the gain to come from the level of both sides together");
}

static void silence() {
    const Sound out = run(Sound(size_t(60 * RATE) * 2, 0.f));
    CHECK(top(out) == 0, "silence to stay exactly silent");
}

static void peaks() {
    Leveller l;
    run(l, Sound(size_t(2 * RATE) * 2, 0.f));  // the gain is now at its highest
    Sound burst = tone(1, 0, 997, true);       // full scale at once
    Sound out = run(l, burst);
    CHECK(safe(out), "a full-scale burst after silence to stay at or below -1 dBFS");
    CHECK(out[0] > .88f, "the first sample of the burst to be held at the ceiling, not later or lower");
    CHECK(std::fabs(rms(out, .9, 1) - -9) <= .5, "a 0 dBFS square wave to settle at -9 dBFS");
    l.reset();
    CHECK(safe(run(l, tone(1, 12, 60))), "a tone far beyond full scale to stay at or below -1 dBFS");

    Sound click = tone(2, -40);
    click[RATE] = 1, click[RATE + 1] = -1;
    out = run(click);
    CHECK(safe(out) && out[RATE] > .88f && out[RATE + 1] < -.88f, "one loud click to be held at -1 dBFS on both sides");
}

// The limiter turns a whole wave down; it does not cut off its tops. A loud tone after silence: its first crest is
// caught, and no later one may sit at the ceiling.
static void low_burst(double hertz, const char* expected) {
    Sound s(size_t(2 * RATE) * 2, 0.f);
    add(s, .3, -3.0103, hertz);  // peaks at full scale
    const Sound out = run(s);
    int pinned = 0;
    for (size_t i = size_t(2 * RATE + RATE / (2 * hertz)) * 2; i < out.size(); i += 2)
        if (std::fabs(double(out[i])) > CEILING - .001) pinned++;
    printf("%.0f Hz burst: %d samples at the ceiling after the first wave\n", hertz, pinned);
    CHECK(safe(out), "the burst to stay at or below -1 dBFS");
    CHECK(pinned <= 4, expected);
}

// A 50 Hz drum: short full-scale crests 10 ms apart, so little power and the limiter at work all the time. The right side
// is far too quiet to matter and shows the gain between the crests. Once settled, one gain must serve the whole wave.
static void low_drum() {
    Sound s;
    for (int i = 0; i < 2 * RATE; i++)
        s.push_back(float(pow(sin(2 * PI * 50 * (i + .5) / RATE), 201))), s.push_back(1e-4f);
    const Sound out = run(s);
    double low = 100, high = -100;
    int caught = 0;
    for (size_t i = size_t(1.5 * RATE) * 2; i < out.size(); i++) {
        if (i % 2 == 0 && std::fabs(double(out[i])) > CEILING - .001) caught++;
        if (std::fabs(s[i]) < .05f && i % 2 == 0) continue;
        const double v = db(out[i] / double(s[i]));
        low = std::min(low, v), high = std::max(high, v);
    }
    printf("50 Hz drum: the gain moves %.3f dB, %d samples at the ceiling in 0.5 s\n", high - low, caught);
    CHECK(safe(out), "the drum to stay at or below -1 dBFS");
    CHECK(caught > 0, "the crests of the drum to reach the limiter, or this test shows nothing");
    CHECK(high - low < .15, "the gain to hold still between the crests of a 50 Hz drum, and at them");
}

static void damaged() {
    const float inf = std::numeric_limits<float>::infinity(), nan = std::numeric_limits<float>::quiet_NaN();
    for (float bad : {nan, inf, -inf, 3e38f, -3e38f}) {
        Sound s = tone(.5, -30);
        for (size_t i = 1000; i < 3000; i++) s[i] = bad;
        add(s, 3, -30);
        const Sound out = run(s);
        CHECK(safe(out), "damaged input to give finite output at or below -1 dBFS");
        CHECK(std::fabs(rms(out, 2.5, 3.5) - -21) <= .5, "the leveller to recover within 2 s of damaged input");
    }
}

// The same sound in other block sizes, as Engine::render gives them
static void blocks() {
    Sound s = tone(.5, -40);
    add(s, .5, -6, 220), add(s, .5, -25), add(s, .2, 3, 80);
    const Sound whole = [&] { Sound w = s; Leveller l; l.process(w.data(), int(w.size() / 2)); return w; }();
    const int sizes[] = {1, 7, 0, 31, 32, 33, 1024, 5, 977};
    Leveller l;
    Sound cut = s;
    for (size_t at = 0, k = 0, frames = s.size() / 2; at < frames; k++) {
        const int n = int(std::min<size_t>(sizes[k % 9], frames - at));
        l.process(cut.data() + at * 2, n);
        at += size_t(n);
    }
    CHECK(!memcmp(whole.data(), cut.data(), whole.size() * sizeof(float)), "the block size to change nothing at all");

    l.reset();
    Sound again = s;
    l.process(again.data(), int(again.size() / 2));
    CHECK(again == whole, "after reset() the same output as from a new leveller");
}

// Square waves, so that the gain can be read from every sample
static std::vector<double> gains(const Sound& in) {
    const Sound out = run(in);
    std::vector<double> g;
    for (size_t i = 0; i < in.size(); i += 2) g.push_back(db(out[i] / double(in[i])));
    return g;
}

static void timing() {
    Sound s = tone(2, -40, 997, true);
    add(s, 2, -16, 997, true), add(s, 2, -40, 997, true);
    const std::vector<double> g = gains(s);
    auto at = [&](double seconds) { return g[size_t(seconds * RATE)]; };
    const double quiet = 9, loud = 9 - .6 * 14;  // dB of gain when settled
    CHECK(std::fabs(at(1.999) - quiet) < .1 && std::fabs(at(3.999) - loud) < .1, "the settled gains of the two parts");
    CHECK(at(2.005) > quiet - 2, "the gain not to drop at once when a loud part begins");
    CHECK(at(2.15) < loud + 1, "the gain to be down 0.15 s after a loud part begins");
    CHECK(at(4.1) < loud + 3, "the gain to come back slowly, not within 0.1 s");
    CHECK(at(5.5) > quiet - .5, "the gain to be back 1.5 s after the loud part");
}

static void no_pumping() {
    Sound s;
    for (int i = 0; i < 6; i++) add(s, .4, -16, 150, true), add(s, .4, -40, 150, true);
    const std::vector<double> g = gains(s);
    double most = 0;
    for (size_t i = 1; i < g.size(); i++) most = std::max(most, std::fabs(g[i] - g[i - 1]));
    printf("largest gain step between two samples, loud and quiet parts: %.4f dB\n", most);
    CHECK(most < .05, "the gain never to step by 0.05 dB or more between two samples");

    const Sound steady = tone(4, -10, 100);  // the level of a low tone swings within each wave
    const Sound out = run(steady);
    double low = 100, high = -100;
    for (size_t i = size_t(3 * RATE) * 2; i < out.size(); i += 2)
        if (std::fabs(steady[i]) > .2f) {
            const double v = db(out[i] / double(steady[i]));
            low = std::min(low, v), high = std::max(high, v);
        }
    CHECK(high - low < .2, "the gain to hold still on a steady low tone");
}

static void sleeping() {
    SleepTimer t;
    CHECK(t.level(0) == 1 && t.level(~0ull) == 1, "off: full loudness at any time");
    CHECK(!t.over(0) && !t.over(~0ull), "off: never over");
    CHECK(t.wait(0) == SleepTimer::NEVER && t.wait(~0ull) == SleepTimer::NEVER, "off: nothing to wait for");

    const unsigned long long now = 1000000, quarter = 15 * 60 * 1000;
    t.end = now + quarter;
    CHECK(t.level(now) == 1 && !t.over(now) && t.wait(now) == quarter - 30000, "one long wait up to the fade");
    CHECK(t.level(t.end - 30001) == 1 && t.wait(t.end - 30001) == 1, "1 ms before the fade");
    CHECK(t.level(t.end - 30000) == 1 && t.wait(t.end - 30000) == 200, "the fade to begin 30 s before the end");
    CHECK(t.level(t.end - 29999) == 29999 / 30000.0, "1 ms into the fade");
    CHECK(t.level(t.end - 15000) == .5 && t.wait(t.end - 15000) == 200, "half way down with 15 s left");
    CHECK(t.level(t.end - 3000) == .1, "a tenth with 3 s left");
    CHECK(t.wait(t.end - 201) == 200 && t.wait(t.end - 200) == 200 && t.wait(t.end - 199) == 199 && t.wait(t.end - 1) == 1,
          "the last wait to end exactly at the end");
    CHECK(!t.over(t.end - 1) && t.level(t.end - 1) > 0, "not over 1 ms early");
    CHECK(t.over(t.end) && t.level(t.end) == 0 && t.wait(t.end) == 0, "over at the end");
    CHECK(t.over(t.end + 5000) && t.level(t.end + 5000) == 0 && t.wait(t.end + 5000) == 0, "a time in the past stays over");

    unsigned long long clock = now;  // following wait() from the start arrives exactly at the end
    int looks = 0;
    while (!t.over(clock) && looks < 1000) clock += t.wait(clock), looks++;
    CHECK(clock == t.end && looks == 151, "one long wait and 150 steps, ending exactly on time");

    const unsigned long long fading = t.end - 10000;
    t.end = fading + quarter;
    CHECK(t.level(fading) == 1 && t.wait(fading) == quarter - 30000, "a new time while fading: full loudness again");
    t.end = fading + 6000;
    CHECK(t.level(fading) == .2 && t.wait(fading) == 200, "a time nearer than the fade: part way down");
    t.end = 0;
    CHECK(t.level(fading) == 1 && !t.over(fading), "switched off while fading: full loudness again");
    t.end = 1;
    CHECK(t.over(now) && t.level(now) == 0 && t.wait(now) == 0, "an end long ago is over");

    t.end = ~0ull;
    CHECK(t.level(0) == 1 && !t.over(0) && t.wait(0) == SleepTimer::NEVER, "the largest end: a capped wait");
    CHECK(t.level(~0ull - 15000) == .5 && t.over(~0ull), "the largest times still count exactly");
    t.end = 30000ull + (1ull << 32) + 5;
    CHECK(t.wait(0) == SleepTimer::NEVER, "a wait past 32 bits to be capped, not cut off");
}

int wmain(int argc, wchar_t** argv) {
    check::start(argc, argv);
    table();
    both_sides();
    silence();
    peaks();
    low_burst(100, "a loud 100 Hz tone not to be clipped after its first crest");
    low_burst(50, "a loud 50 Hz tone not to be clipped after its first crest");
    low_drum();
    damaged();
    blocks();
    timing();
    no_pumping();
    sleeping();
    return check::finish("level_test");
}
