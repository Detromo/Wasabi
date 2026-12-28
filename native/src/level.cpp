// Volume leveller. The level of both sides together, taken over 50 ms, sets one gain for both: above -30 dBFS it rises
// 1 dB for every 2.5 dB that go in, and everything is then raised by 9 dB. A limiter keeps every sample at -1 dBFS or
// less. It reacts on the sample itself, so nothing is delayed, and
// holds for a moment, so that the waves of a low tone keep their shape. The result does not depend on how the sound is cut up.
#include "level.h"
#include <algorithm>
#include <cmath>

namespace {
constexpr float CEILING = .8912f;  // -1 dBFS
constexpr float WILD = 8;          // input beyond this is from a damaged file
constexpr float FLOOR = 1e-12f;    // added to the level, so that long silence does not end in very slow tiny numbers
constexpr float START = .0158f;    // -18 dBFS: assumed until something was heard, so a loud start is not raised first
constexpr int STEP = 32;           // samples between two looks at the level
constexpr int HOLD = 500;          // samples the limiter keeps hold after a peak: over a half wave at 50 Hz

float share(double seconds) { return float(1 - exp(-1 / (seconds * 44100))); }  // of the way there, per sample
const float SLOW = share(.05), ATTACK = share(.01), RELEASE = share(.3), LET_GO = share(.1);

float wanted(float power) {  // the gain for this mean square
    constexpr float RAISE = 2.8184f;  // +9 dB
    return power > .001f ? RAISE * powf(power * 1000, -.3f) : RAISE;  // .001: -30 dBFS; .3: (1 - 1/2.5) / 2
}
float sane(float x) { return std::fabs(x) <= 3.4e38f ? std::clamp(x, -WILD, WILD) : 0; }  // no NaN, no infinity
}

struct Leveller::State {
    float power = START, target = wanted(START), gain = wanted(START);
    float limit = 1;  // of the limiter, on top of gain
    int left = 0;     // samples until the next look
    int hold = 0;     // samples until the limiter may let go
};

Leveller::Leveller() : me(new State) {}
Leveller::~Leveller() = default;
void Leveller::reset() { *me = State{}; }

void Leveller::process(float* stereo, int frames) {
    State s = *me;
    for (float* end = stereo + frames * 2; stereo < end; stereo += 2) {
        const float l = sane(stereo[0]), r = sane(stereo[1]);
        s.power += ((l * l + r * r) / 2 + FLOOR - s.power) * SLOW;
        if (!s.left--) s.target = wanted(s.power), s.left = STEP - 1;
        s.gain += (s.target - s.gain) * (s.target < s.gain ? ATTACK : RELEASE);
        const float peak = std::max(std::fabs(l), std::fabs(r)) * s.gain;
        if (s.hold) s.hold--;
        else s.limit += (1 - s.limit) * LET_GO;
        if (peak * s.limit > CEILING * .999f) s.limit = CEILING / peak, s.hold = HOLD;  // .999: an equal peak holds on too
        const float g = s.gain * s.limit;
        stereo[0] = std::clamp(l * g, -CEILING, CEILING);  // the clamp is for rounding only
        stereo[1] = std::clamp(r * g, -CEILING, CEILING);
    }
    *me = s;
}
