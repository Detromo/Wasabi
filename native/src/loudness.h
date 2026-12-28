// How loud a file is (ITU-R BS.1770-4), the file that keeps the results, and a background scan. Reads music, never writes it.
#pragma once
#include <cmath>
#include <memory>
#include <string>
#include <vector>
#include "core.h"

constexpr unsigned WM_LOUDNESS = 0x8006;  // WM_APP + 6. wParam says what:
// PROGRESS: files were done, at most one every 250 ms; ENDED: once when a scan ends; READ: reading has ended, perhaps without success
enum LoudnessNews { LOUDNESS_PROGRESS, LOUDNESS_ENDED, LOUDNESS_READ };
constexpr float LOUDNESS_TARGET = -18;    // LUFS, the level of ReplayGain

struct Loudness {
    float lufs = NAN;     // NaN: none, as of silence or of less than 0.4 s
    float peak = 0;       // highest sample, 1 is full scale
    std::string blocks;   // how many 0.4 s blocks at each level, packed; for albums
    bool none() const { return std::isnan(lufs); }
    float gain() const { return LOUDNESS_TARGET - lufs; }  // dB, not limited by the peak; NaN: none
};

struct Biquad { double b0, b1, b2, a1, a2; };
void k_weighting(double rate, Biquad& shelf, Biquad& high_pass);  // the two filters of BS.1770 at this sample rate

class Meter {  // stereo at 44.1 kHz, as the decoder gives it; a mono file is the same on both sides
public:
    Meter();
    void add(const float* stereo, int frames);
    Loudness result() const;

private:
    static constexpr int STEP = 4410;  // 100 ms; a block is four of these
    Biquad filter[2];
    double state[2][4] = {}, step[4] = {}, sum = 0;
    std::vector<double> blocks;  // mean square of each
    int filled = 0, steps = 0;
    float peak = 0;
};

Loudness together(const std::vector<Loudness>&);  // gated as one, as of an album; peak: the highest
bool same_album(const Track& a, const Track& b);  // same folder and same album tag, which must not be empty

struct Stamp { long long size = 0, modified = 0; };  // of a sound file; a changed one counts as not measured
bool stamp_of(const Str& file, Stamp&);

// loudness.txt. Copies of this object share their contents. Safe from any thread. It is read on a thread of its own, and
// until that has ended find() knows only what was put here; no call but save() and wait() waits for a disk or a writer
// of loudness.txt. find() does look at the date of the sound file.
class LoudnessStore {
public:
    explicit LoudnessStore(const Str& file, void* window = nullptr);  // starts reading; the window gets LOUDNESS_READ
    void read();                              // again, if it could not be read; else nothing
    bool wait(unsigned ms) const;             // for reading to end, perhaps without success; false: it has not
    bool find(const Track&, Loudness&) const;  // false: not measured, the file changed since, or not read yet
    bool put(const Track&, const Stamp&, const Loudness&);  // kept until save(); false: a name that cannot be kept
    bool save();  // adds what was put to what the file has now, so another copy's entries stay. false: try again later
    // The members together. Returns how many of them are not measured and so are left out.
    int album(const std::vector<Track>& members, Loudness&) const;

private:
    struct Impl;
    std::shared_ptr<Impl> me;
    std::shared_ptr<void> alive;  // gone with the last copy: then nothing more is tried
};

struct ScanProgress {
    int done = 0, total = 0, unreadable = 0;  // done includes those measured before
    bool running = false, not_saved = false;
};

class LoudnessScan {  // one thread, low priority, one file at a time; there is none while there is nothing to do
public:
    LoudnessScan(void* window, const LoudnessStore&);
    ~LoudnessScan();                        // cancels, waits at most 5 s; what was measured is saved
    void start(const std::vector<Track>&);  // returns at once; adds to what is waiting. Cue tracks must be resolved
    void cancel();                          // returns at once; the open file is closed within a moment
    // Before renaming, deleting or writing: drops this sound file. Waits for it to be closed, 0: not at all. false: still open
    bool release(const Str& file, unsigned wait_ms = 5000);
    ScanProgress progress() const;

private:
    struct Impl;
    std::shared_ptr<Impl> me;
};
