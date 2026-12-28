// A small General MIDI synthesizer for DLS Level 1 sounds. Both files are untrusted: every size, offset and count is
// checked. Sound is made in blocks of 64 frames, and all that a voice does in a block follows from the number of that block
// and the events before it, never from the blocks mixed earlier. So a jump only goes through the events, and what follows
// is bit for bit what straight playing gives.
#include "midi.h"
#include <windows.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <vector>

#ifndef PITCH_SUM  // tests define it, to count how much work hostile events cause
#define PITCH_SUM() ((void)0)
#endif

namespace {

using Byte = unsigned char;
using i64 = long long;

constexpr int HZ = 44100, BLOCK = 64, VOICES = 64, DRUMS = 9;
constexpr i64 TAIL = 2 * HZ, FADE = HZ;                    // after the last event; faded out over the end of that
constexpr i64 MOST_FILE = 4 << 20, MOST_SOUNDS = 64 << 20;
constexpr int MOST_EVENTS = 500000, MOST_TRACKS = 1024;
constexpr double MOST_SECONDS = 12 * 3600;
constexpr int MOST_ONSETS = 256;                           // notes started in one block; more could not be heard
constexpr int MOST_CHUNKS = 200000, MOST_WAVES = 4096;
constexpr int MOST_INSTRUMENTS = 1024, MOST_REGIONS = 128;    // Windows' set has 235, the largest of them 62
constexpr int FRACTION = 20;                               // bits of a place in a sample
constexpr i64 NEVER = 1ll << 60;
constexpr float MASTER = .7f;                              // room for many voices at once

unsigned le16(const Byte* p) { return unsigned(p[0] | p[1] << 8); }
unsigned le32(const Byte* p) { return le16(p) | le16(p + 2) << 16; }
unsigned be16(const Byte* p) { return unsigned(p[0] << 8 | p[1]); }
unsigned be32(const Byte* p) { return be16(p) << 16 | be16(p + 2); }
bool is(const Byte* p, const char* id) { return !memcmp(p, id, 4); }

// ---------------------------------------------------------------- the MIDI file

struct Event {
    unsigned frame;
    Byte status, a, b;  // status 0xf0: reset all (General MIDI on)
};

struct Song {
    std::vector<Event> events;
    i64 total = 0;  // frames, with the tail
};

struct Track {
    const Byte *at, *end;
    i64 tick = 0;
    Byte running = 0;
    int number = 0;

    bool vlq(unsigned& v) {
        v = 0;
        for (int i = 0; i < 4 && at < end; i++) {
            const Byte b = *at++;
            v = v << 7 | (b & 127);
            if (b < 128) return true;
        }
        return false;
    }
    bool delta() {
        unsigned d;
        if (!vlq(d)) return false;
        tick += d;
        return true;
    }
    bool before(const Track& o) const { return tick < o.tick || (tick == o.tick && number < o.number); }
};

void sink(std::vector<Track*>& heap, size_t i) {
    for (size_t child; (child = 2 * i + 1) < heap.size(); i = child) {
        if (child + 1 < heap.size() && heap[child + 1]->before(*heap[child])) child++;
        if (!heap[child]->before(*heap[i])) return;
        std::swap(heap[i], heap[child]);
    }
}

bool parse_song(const Byte* d, size_t size, Song& song) {
    if (size >= 12 && is(d, "RIFF") && is(d + 8, "RMID")) {  // the data chunk holds the file; sounds beside it are ignored
        size_t at = 12;
        for (;;) {
            if (size - at < 8) return false;
            const size_t n = le32(d + at + 4);
            if (n > size - at - 8) return false;
            if (is(d + at, "data")) {
                d += at + 8, size = n;
                break;
            }
            at += 8 + n;
            if (n & 1 && at < size) at++;
        }
    }
    if (size < 14 || !is(d, "MThd")) return false;
    const size_t header = be32(d + 4);
    const unsigned format = be16(d + 8), count = be16(d + 10), division = be16(d + 12);
    if (header < 6 || header > size - 8 || format > 1 || !count || count > MOST_TRACKS) return false;
    double tick_seconds;
    const bool timed = division & 0x8000;  // SMPTE: ticks are a fixed part of a second, and tempo does not count
    if (timed) {
        const int fps = 256 - int(division >> 8), per = int(division & 255);
        if ((fps != 24 && fps != 25 && fps != 29 && fps != 30) || !per) return false;
        tick_seconds = 1 / ((fps == 29 ? 30000 / 1001. : fps) * per);
    } else {
        if (!division) return false;
        tick_seconds = .5 / division;  // 120 beats a minute until the file says otherwise
    }
    std::vector<Track> tracks;
    tracks.reserve(count);
    for (size_t at = 8 + header; tracks.size() < count;) {
        if (size - at < 8) return false;
        const size_t n = be32(d + at + 4);
        if (n > size - at - 8) return false;
        if (is(d + at, "MTrk")) tracks.push_back({d + at + 8, d + at + 8 + n, 0, 0, int(tracks.size())});
        at += 8 + n;
    }
    std::vector<Track*> heap;
    for (Track& t : tracks)
        if (t.at < t.end) {
            if (!t.delta()) return false;
            heap.push_back(&t);
        }
    for (size_t i = heap.size() / 2; i-- > 0;) sink(heap, i);

    double seconds = 0;
    i64 tick = 0, frame = 0, block = -1;
    int events = 0, onsets = 0;
    while (!heap.empty()) {
        Track& t = *heap[0];
        seconds += double(t.tick - tick) * tick_seconds;
        tick = t.tick;
        if (seconds > MOST_SECONDS || ++events > MOST_EVENTS || t.at >= t.end) return false;
        frame = llround(seconds * HZ);
        if (frame / BLOCK != block) block = frame / BLOCK, onsets = 0;
        bool over = false;
        Byte status = *t.at;
        if (status & 0x80) t.at++;
        else status = t.running;
        if (status < 0x80) return false;
        if (status < 0xf0) {
            t.running = status;
            const int kind = status >> 4, n = kind == 0xc || kind == 0xd ? 1 : 2;
            if (t.end - t.at < n) return false;
            const Byte a = t.at[0], b = n > 1 ? t.at[1] : 0;
            t.at += n;
            if (a > 127 || b > 127) return false;
            const bool onset = kind == 9 && b;
            if (kind != 0xa && kind != 0xd && !(onset && ++onsets > MOST_ONSETS))
                song.events.push_back({unsigned(frame), status, a, b});
        } else if (status == 0xff || status == 0xf0 || status == 0xf7) {
            Byte type = 0;
            if (status == 0xff) {
                if (t.at >= t.end) return false;
                type = *t.at++;
            }
            unsigned n;
            if (!t.vlq(n) || n > size_t(t.end - t.at)) return false;
            const Byte* body = t.at;
            t.at += n;
            if (status == 0xff && type == 0x2f) over = true;
            else if (status == 0xff && type == 0x51 && n == 3 && !timed)
                tick_seconds = std::max(1u, unsigned(body[0]) << 16 | be16(body + 1)) / 1e6 / division;
            else if (status == 0xf0 && n >= 4 && body[0] == 0x7e && body[2] == 9 && (body[3] == 1 || body[3] == 3))
                song.events.push_back({unsigned(frame), 0xf0, 0, 0});
        } else return false;
        if (over || t.at >= t.end) heap[0] = heap.back(), heap.pop_back();
        else if (!t.delta()) return false;
        sink(heap, 0);
    }
    song.total = frame + TAIL;
    return true;
}

bool load_song(FILE* f, Song& song) {
    if (_fseeki64(f, 0, SEEK_END)) return false;
    const i64 size = _ftelli64(f);
    if (size < 14 || size > MOST_FILE || _fseeki64(f, 0, SEEK_SET)) return false;
    std::vector<Byte> data(static_cast<size_t>(size));
    return fread(data.data(), 1, data.size(), f) == data.size() && parse_song(data.data(), data.size(), song);
}

// ---------------------------------------------------------------- the sound set

constexpr float NONE = -1e9f;  // a time of nothing, in time cents

struct Art {  // times in time cents, levels 0..1, depths in cents and dB
    float lfo_hz = 5, lfo_delay = -7973;  // 10 ms
    float attack = NONE, decay = NONE, sustain = 1, release = NONE, vel_attack = 0, key_decay = 0;
    float attack2 = NONE, decay2 = NONE, sustain2 = 1, release2 = NONE, vel_attack2 = 0, key_decay2 = 0;
    float pan = 0;  // -.5 left .. .5 right
    float lfo_pitch = 0, lfo_gain = 0, wheel_pitch = 0, wheel_gain = 0, eg_pitch = 0;
};

struct Wave {
    const Byte* data = nullptr;
    int length = 0, rate = 0, width = 0;  // samples, Hz, bytes of a sample
    int unity = 60, fine = 0, start = 0, end = 0;  // end 0: no loop
    float gain = 1;
    bool looked = false;
};

struct Region {
    Byte low = 0, high = 127, soft = 0, loud = 127;
    bool overlap = false;  // a note does not end an earlier one of the same key
    unsigned group = 0;    // notes of one group end each other, as open and closed hi-hat
    int art = -1;
    Wave wave;
};

struct Instrument {
    unsigned bank = 0, program = 0;
    bool drums = false;
    int art = -1, first = 0, count = 0;  // of regions
};

struct Span {
    const Byte* p = nullptr;
    size_t n = 0;
};

struct Chunk {
    const Byte* id;  // the list's type for a list
    Span body;
};

class Sounds {
    HANDLE mapping = nullptr;
    const Byte* view = nullptr;
    int budget = MOST_CHUNKS;  // chunks looked at, so that no crafted file is walked again and again for long
    Span pool, table;          // the waves, and the offsets to them
    std::vector<Wave> waves;

public:
    std::vector<Instrument> instruments;
    std::vector<Region> regions;
    std::vector<Art> arts;

    Sounds() = default;
    Sounds(const Sounds&) = delete;
    Sounds& operator=(const Sounds&) = delete;
    ~Sounds() {
        if (view) UnmapViewOfFile(view);
        if (mapping) CloseHandle(mapping);
    }

    bool open(const Str& path) {
        HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
        if (file == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER size{};
        if (GetFileSizeEx(file, &size) && size.QuadPart >= 12 && size.QuadPart <= MOST_SOUNDS)
            mapping = CreateFileMappingW(file, nullptr, PAGE_READONLY, 0, 0, nullptr);
        CloseHandle(file);
        if (mapping) view = static_cast<const Byte*>(MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0));
        if (!view || !is(view, "RIFF") || !is(view + 8, "DLS ")) return false;
        const Span all{view + 12, std::min(size_t(size.QuadPart) - 12, size_t(std::max(4u, le32(view + 4))) - 4)};
        Span list, rest = all;
        Chunk c;
        while (next(rest, c)) {
            if (is(c.id, "lins")) list = c.body;
            else if (is(c.id, "wvpl")) pool = c.body;
            else if (is(c.id, "ptbl") && c.body.n >= 8) {
                const size_t head = le32(c.body.p), cues = le32(c.body.p + 4);
                if (head >= 8 && head <= c.body.n && cues <= MOST_WAVES && cues <= (c.body.n - head) / 4)
                    table = {c.body.p + head, cues * 4};
            }
        }
        waves.resize(table.n / 4);
        while (next(list, c))
            if (is(c.id, "ins ") && instruments.size() < MOST_INSTRUMENTS) instrument(c.body);
        return !instruments.empty() && budget > 0;
    }

private:
    bool next(Span& rest, Chunk& c) {
        if (rest.n < 8 || budget <= 0) return false;
        budget--;
        const size_t n = le32(rest.p + 4);
        if (n > rest.n - 8) return false;
        c = {rest.p, {rest.p + 8, n}};
        if ((is(rest.p, "LIST") || is(rest.p, "RIFF")) && n >= 4) c = {rest.p + 8, {rest.p + 12, n - 4}};
        const size_t step = std::min(rest.n, 8 + n + (n & 1));
        rest.p += step, rest.n -= step;
        return true;
    }
    int articulation(Span list) {  // of a "lart" list; -1: none
        Chunk c;
        int found = -1;
        while (next(list, c)) {
            if (!is(c.id, "art1") || c.body.n < 8) continue;
            const size_t head = le32(c.body.p), count = le32(c.body.p + 4);
            if (head < 8 || head > c.body.n || count > (c.body.n - head) / 12) continue;
            Art a;
            for (size_t i = 0; i < count; i++) connect(a, c.body.p + head + 12 * i);
            found = int(arts.size());
            arts.push_back(a);
        }
        return found;
    }
    static void connect(Art& a, const Byte* p) {
        const unsigned from = le16(p), control = le16(p + 2), to = le16(p + 4);
        const int raw = int(le32(p + 8));
        const float v = float(raw) / 65536, time = raw == INT32_MIN ? NONE : v;
        const float level = std::clamp(v / 1000, 0.f, 1.f), decibels = std::clamp(v / 10, -96.f, 96.f);
        switch (from << 16 | control << 8 | to >> 8 << 4 | (to & 15)) {
            // source, control, destination; 0x2xx and 0x3xx are the two envelopes, 0x1xx the slow oscillator
            case 0x004: a.pan = std::clamp(v / 1000, -.5f, .5f); break;
            case 0x014: a.lfo_hz = std::clamp(8.176f * powf(2, std::clamp(v, -12000.f, 12000.f) / 1200), .1f, 20.f); break;
            case 0x015: a.lfo_delay = time; break;
            case 0x026: a.attack = time; break;
            case 0x027: a.decay = time; break;
            case 0x029: a.release = time; break;
            case 0x02a: a.sustain = level; break;
            case 0x03a: a.attack2 = time; break;  // the second envelope's are numbered A, B, D and E
            case 0x03b: a.decay2 = time; break;
            case 0x03d: a.release2 = time; break;
            case 0x03e: a.sustain2 = level; break;
            case 0x10001: a.lfo_gain = decibels; break;
            case 0x10003: a.lfo_pitch = v; break;
            case 0x18101: a.wheel_gain = decibels; break;  // control 0x81: the modulation wheel
            case 0x18103: a.wheel_pitch = v; break;
            case 0x20026: a.vel_attack = v; break;  // source 2: how hard the key was struck
            case 0x2003a: a.vel_attack2 = v; break;
            case 0x30027: a.key_decay = v; break;   // source 3: the key's number
            case 0x3003b: a.key_decay2 = v; break;
            case 0x50003: a.eg_pitch = std::clamp(v, -1200.f, 1200.f); break;  // source 5: the second envelope
        }
    }
    static void sample_info(Wave& w, Span s) {  // a "wsmp" chunk
        if (s.n < 20) return;
        const size_t head = le32(s.p);
        if (head < 20 || head > s.n) return;
        w.unity = int(std::min(127u, le16(s.p + 4)));
        w.fine = int(short(le16(s.p + 6)));
        // In 1/655360 dB, and never above 0 in an honest file
        w.gain = float(pow(10., std::min(12., int(le32(s.p + 8)) / 655360.) / 20));
        w.start = w.end = 0;
        if (le32(s.p + 16) && s.n - head >= 16) {
            const i64 start = le32(s.p + head + 8), length = le32(s.p + head + 12);
            if (length > 0 && start + length <= w.length) w.start = int(start), w.end = int(start + length);
        }
    }
    const Wave& wave(unsigned index) {
        Wave& w = waves[index];
        if (w.looked) return w;
        w.looked = true;
        const size_t offset = le32(table.p + 4 * index);
        if (offset >= pool.n) return w;
        Span rest{pool.p + offset, pool.n - offset}, info;
        Chunk c;
        if (!next(rest, c) || !is(c.id, "wave")) return w;
        rest = c.body;
        Span data;
        unsigned rate = 0, width = 0;
        while (next(rest, c)) {
            if (is(c.id, "data")) data = c.body;
            else if (is(c.id, "wsmp")) info = c.body;
            else if (is(c.id, "fmt ") && c.body.n >= 16 && le16(c.body.p) == 1 && le16(c.body.p + 2) == 1) {
                rate = le32(c.body.p + 4);
                width = le16(c.body.p + 14) == 16 ? 2 : le16(c.body.p + 14) == 8 ? 1 : 0;
            }
        }
        if (!width || rate < 1000 || rate > 200000 || data.n < width) return w;
        w.data = data.p, w.width = int(width), w.rate = int(rate), w.length = int(data.n / width);
        sample_info(w, info);
        return w;
    }
    void instrument(Span body) {
        Instrument one;
        one.first = int(regions.size());
        Span list;
        Chunk c;
        bool named = false;
        while (next(body, c)) {
            if (is(c.id, "insh") && c.body.n >= 12) {
                const unsigned bank = le32(c.body.p + 4);
                one.drums = bank >> 31, one.bank = bank & 0x7f7f, one.program = le32(c.body.p + 8) & 127;
                named = true;
            } else if (is(c.id, "lrgn")) list = c.body;
            else if (is(c.id, "lart")) one.art = articulation(c.body);
        }
        while (named && next(list, c))
            if ((is(c.id, "rgn ") || is(c.id, "rgn2")) && regions.size() < size_t(one.first) + MOST_REGIONS) region(c.body);
        one.count = int(regions.size()) - one.first;
        if (one.count) instruments.push_back(one);
    }
    void region(Span body) {
        Region r;
        Span info;
        Chunk c;
        unsigned index = ~0u;
        bool ranged = false;
        while (next(body, c)) {
            if (is(c.id, "rgnh") && c.body.n >= 12) {
                const Byte* p = c.body.p;
                r.low = Byte(std::min(127u, le16(p))), r.high = Byte(std::min(127u, le16(p + 2)));
                r.soft = Byte(std::min(127u, le16(p + 4))), r.loud = Byte(std::min(127u, le16(p + 6)));
                r.overlap = le16(p + 8) & 1, r.group = le16(p + 10);
                ranged = true;
            } else if (is(c.id, "wlnk") && c.body.n >= 12) index = le32(c.body.p + 8);
            else if (is(c.id, "wsmp")) info = c.body;
            else if (is(c.id, "lart")) r.art = articulation(c.body);
        }
        if (!ranged || index >= waves.size()) return;
        r.wave = wave(index);
        if (!r.wave.data) return;
        sample_info(r.wave, info);  // the region's own comes before the wave's
        regions.push_back(r);
    }
};

// ---------------------------------------------------------------- voices

// The sum of exp(k * value) over the first n blocks of a value that goes from a to b in len blocks and then stays. A jump
// asks for this very often, so what does not depend on n is worked out once.
struct Ramp {
    double first = 1, step = 0, below = 0, after = 1, whole = 0;
    i64 len = 0;
    void set(double k, double a, double b, i64 blocks) {
        len = blocks, first = exp(k * a), after = exp(k * b);
        step = len ? k * (b - a) / double(len) : 0;
        below = step ? expm1(step) : 0;
        whole = part(len);
    }
    double part(i64 n) const { return first * (step ? expm1(step * double(n)) / below : double(n)); }  // n <= len
    double sum(i64 n) const { return n < len ? part(n) : whole + double(n - len) * after; }
};

struct Voice {
    const Region* region = nullptr;
    const Art* art = nullptr;
    int channel = 0, key = 0;
    bool held = false;                      // let go while the pedal was down
    bool choked = false;                    // ended by another note or all sound off: the first to make room
    unsigned order = 0;                     // of striking: the oldest has the lowest
    i64 start = 0;                          // block
    // In blocks since the start
    i64 let_go = NEVER, over = NEVER;       // the release begins; nothing more is heard
    i64 attack = 0, decay = 0, release = 0;
    i64 attack2 = 0, decay2 = 0, release2 = 0;
    i64 delay = 0;                          // of the oscillator
    double sustain_db = 0, released_db = 0;
    double sustain2 = 1, released2 = 0;
    double w = 0;                           // the oscillator's radians in a block
    double turn0 = 1, turns = 0;            // cos(w / 2) and 1 / (2 sin(w / 2)), for the sum of its turns
    Ramp up, down, off;                     // the second envelope's attack, decay and release
    double before_off = 0;                  // its sum up to the release
    double note_base = 0;                   // the step without pitch bend
    double bend = 0;                        // the second envelope's part of the pitch, as a natural exponent
    double base = 0, vibrato = 0, tremolo = 0;
    i64 anchor_place = 0, anchor_sum = 0;   // place in the sample, and sum of steps, when the pitch was last set
    float velocity = 0, left = 0, right = 0, old_left = 0, old_right = 0;
    i64 ramp = -1;                          // the block in which left and right move from the old values

    double level2(i64 age) const {  // the second envelope, 0..1
        if (age > let_go) {
            const i64 n = i64(llround(double(release2) * released2)), t = age - let_go;
            return t >= n ? 0 : released2 * (1 - double(t) / double(n));
        }
        if (age < attack2) return double(age) / double(attack2);
        const i64 t = age - attack2, n = i64(llround(double(decay2) * (1 - sustain2)));
        return t >= n ? sustain2 : 1 - (1 - sustain2) * double(t) / double(n);
    }
    double held_sum(i64 age) const { return age <= attack2 ? up.sum(age) : up.whole + down.sum(age - attack2); }
    // The frequency ratios of all blocks before `age`, added up: the envelope's, and the oscillator's swing
    double shape(i64 age) const {
        PITCH_SUM();
        double s = !bend ? double(age) : age <= let_go ? held_sum(age) : before_off + off.sum(age - let_go);
        if (vibrato && age > delay) s += vibrato * (turn0 - cos(w * (double(age - delay) - .5))) * turns;
        return s;
    }
    // Every step a block takes, added up: the place follows from it for any block at once
    i64 sum(i64 age) const { return llround(base * shape(age)); }
    i64 wrap(i64 place) const {
        const Wave& v = region->wave;
        const i64 end = i64(v.end) << FRACTION;
        if (!v.end || place < end) return place;
        const i64 begin = i64(v.start) << FRACTION;
        return begin + (place - begin) % (end - begin);
    }
    i64 place(i64 age) const { return wrap(anchor_place + BLOCK * (sum(age) - anchor_sum)); }
    double wave_at(i64 age) const { return age < delay ? 0 : sin(w * double(age - delay)); }
    double envelope(i64 age) const {  // the first: loudness, 0..1
        double db;
        if (age >= let_go) db = released_db + 96. * double(age - let_go) / double(release);
        else if (age < attack) return double(age) / double(attack);
        else db = decay ? std::min(sustain_db, 96. * double(age - attack) / double(decay)) : sustain_db;
        return db >= 96 ? 0 : exp(db * -.11512925464970229);
    }
    bool alive(i64 block) const {
        if (!region) return false;
        const i64 age = block - start;
        return age < over && (region->wave.end || place(age) < i64(region->wave.length) << FRACTION);
    }
    void release_at(i64 block, i64 quick = 0) {  // quick: in this many blocks
        const i64 age = std::max<i64>(block - start, 1);  // the first block is always heard, however short the note
        // Nothing left to do: already let go, or already ended this quickly, or silent for good
        if (let_go <= age && (!quick || (choked && let_go == age) || age >= over)) return;
        // Where it is now, which in the first block is before `age`: the place must never be asked for before this one
        const i64 real = block - start, here = place(real);
        const double now = envelope(age), now2 = level2(age);
        const double db = now > 0 ? std::min(96., -8.685889638065037 * log(now)) : 96;
        let_go = age, released_db = db, released2 = now2;
        if (quick) release = quick, choked = true;
        over = std::min(over, age + i64(ceil(double(release) * (96 - db) / 96)));
        if (bend) before_off = held_sum(age), off.set(bend, released2, 0, llround(double(release2) * released2));
        anchor_place = here, anchor_sum = sum(real);
        held = false;
    }
};

i64 blocks_of(float cents) {  // of a time in time cents
    return cents < -30000 ? 0 : llround(std::min(40., pow(2., cents / 1200.)) * HZ / BLOCK);
}

constexpr int GAINS = 1, PITCH = 2;

struct Channel {
    int program = 0, bank_high = 0, bank_low = 0;
    int volume = 100, expression = 127, pan = 64, wheel = 0, bend = 0, range = 200;  // range: cents
    int rpn_high = 127, rpn_low = 127;
    double ratio = 1;  // of frequencies, from bend and range
    void bent() { ratio = exp(double(bend) * range / 8192 * 5.776226504666211e-4); }
    int latched = 0;   // the bank at the last program change
    int dirty = 0;     // GAINS, PITCH: what the sounding voices have yet to learn
    bool pedal = false;
    const Instrument* instrument = nullptr;  // looked up when a note needs it
};

// ---------------------------------------------------------------- the player

class Midi : public Raw {
    Song song;
    std::unique_ptr<Sounds> sounds;
    Channel channels_[16];
    Voice voices[VOICES];
    size_t next_event = 0;
    i64 at = 0, made = -1;  // frame to give next; block in mix
    unsigned struck = 0;    // notes so far
    float mix[2 * BLOCK];

public:
    Midi(Song&& s, std::unique_ptr<Sounds>&& set) : song(std::move(s)), sounds(std::move(set)) {
        rate = HZ, channels = 2;
        reset();
    }
    long long length() override { return song.total; }

    bool seek(long long frame) override {
        at = std::clamp<i64>(frame, 0, song.total), made = -1;
        reset();
        catch_up(at / BLOCK);
        return true;
    }
    int read(float* out, int frames) override {
        int done = 0;
        while (done < frames && at < song.total) {
            const i64 block = at / BLOCK;
            if (block != made) render(block);
            const int from = int(at % BLOCK);
            const int n = int(std::min<i64>({frames - done, BLOCK - from, song.total - at}));
            memcpy(out + 2 * done, mix + 2 * from, size_t(n) * 2 * sizeof(float));
            done += n, at += n;
        }
        return done;
    }

private:
    void reset() {
        next_event = 0, struck = 0;
        for (Voice& v : voices) v.region = nullptr;
        for (Channel& c : channels_) c = Channel();
    }
    const Instrument* find(int channel, int latched, unsigned program) const {
        const bool drums = channel == DRUMS;
        const unsigned want[] = {unsigned(latched), unsigned(latched & 0x7f00), 0};
        for (unsigned bank : want)
            for (const Instrument& i : sounds->instruments)
                if (i.drums == drums && i.program == program && (drums || i.bank == bank)) return &i;
        for (const Instrument& i : sounds->instruments)  // another bank's, or the first drum kit
            if (i.drums == drums && i.program == (drums ? 0 : program)) return &i;
        return nullptr;
    }

    // The voice's gains from its channel's controllers
    void gains(const Voice& v, float& left, float& right) const {
        const Channel& c = channels_[v.channel];
        const float volume = float(c.volume) / 127, expression = float(c.expression) / 127;
        const float g = MASTER * v.velocity * volume * volume * expression * expression;
        const float x = std::clamp(.5f + v.art->pan + float(c.pan - 64) / 126, 0.f, 1.f);
        left = g * cosf(x * 1.5707963f), right = g * sinf(x * 1.5707963f);
    }
    // And its pitch and depths, from where it now is
    void tune(Voice& v, i64 age) const {
        const Channel& c = channels_[v.channel];
        const float wheel = float(c.wheel) / 127;
        const double vibrato = std::clamp((v.art->lfo_pitch + v.art->wheel_pitch * wheel) * 5.776226504666211e-4, -.2, .2);
        const double shape = age ? v.shape(age) : 0;
        const i64 place = age ? v.wrap(v.anchor_place + BLOCK * (llround(v.base * shape) - v.anchor_sum)) : 0;
        const bool same = vibrato == v.vibrato;  // then the shape is as it was, and a bend costs one of them
        v.base = std::clamp(v.note_base * c.ratio, 1., double(64 << FRACTION));
        v.vibrato = vibrato;
        v.tremolo = (v.art->lfo_gain + v.art->wheel_gain * wheel) * .11512925464970229;
        v.anchor_place = place, v.anchor_sum = age ? llround(v.base * (same ? shape : v.shape(age))) : 0;
    }

    void note_on(int channel, int key, int velocity, i64 block) {
        Channel& c = channels_[channel];
        if (!c.instrument) c.instrument = find(channel, c.latched, unsigned(c.program));
        const Instrument* instrument = c.instrument;
        if (!instrument) return;
        const Region* region = nullptr;
        for (int i = instrument->first; i < instrument->first + instrument->count && !region; i++) {
            const Region& r = sounds->regions[size_t(i)];
            if (key >= r.low && key <= r.high && velocity >= r.soft && velocity <= r.loud) region = &r;
        }
        if (!region) return;
        static const Art PLAIN;
        const int art = region->art >= 0 ? region->art : instrument->art;
        Voice *free = nullptr, *quietest = nullptr;
        float least = 0;
        for (Voice& v : voices) {
            if (!v.alive(block)) {
                free = &v;
                continue;
            }
            if (v.channel == channel && ((v.key == key && !region->overlap) || (region->group && v.region->group == region->group)))
                v.release_at(block, 7);  // 10 ms, so that it does not click
            const i64 age = block - v.start;
            const float heard = v.choked ? 0 : float(age < v.attack && age < v.let_go ? 1. : v.envelope(age)) * (v.left + v.right);
            if (!quietest || heard < least || (heard == least && v.order < quietest->order)) quietest = &v, least = heard;
        }
        Voice& v = free ? *free : *quietest;
        v = Voice();
        const Art& a = art >= 0 ? sounds->arts[size_t(art)] : PLAIN;
        const float strength = float(velocity) / 128, place = float(key) / 128;
        v.region = region, v.art = &a, v.channel = channel, v.key = key, v.start = block, v.order = struck++;
        v.velocity = float(velocity * velocity) / (127 * 127) * region->wave.gain;
        v.attack = blocks_of(a.attack + a.vel_attack * strength);
        v.decay = blocks_of(a.decay + a.key_decay * place);
        v.release = std::max<i64>(4, blocks_of(a.release));
        v.sustain_db = 96. * (1 - a.sustain);
        if (v.sustain_db >= 96) v.over = v.attack + v.decay + 1;
        v.attack2 = blocks_of(a.attack2 + a.vel_attack2 * strength);
        v.decay2 = blocks_of(a.decay2 + a.key_decay2 * place);
        v.release2 = blocks_of(a.release2);
        v.sustain2 = a.sustain2;
        v.bend = a.eg_pitch * 5.776226504666211e-4;
        v.delay = blocks_of(a.lfo_delay);
        v.w = 6.283185307179586 * a.lfo_hz * BLOCK / HZ;
        v.turn0 = cos(v.w / 2), v.turns = .5 / sin(v.w / 2);
        if (v.bend) {
            v.up.set(v.bend, 0, 1, v.attack2);
            v.down.set(v.bend, 1, v.sustain2, llround(double(v.decay2) * (1 - v.sustain2)));
        }
        const Wave& wave = region->wave;
        v.note_base = exp(((key - wave.unity) * 100. + wave.fine) * 5.776226504666211e-4) * wave.rate / HZ * (1 << FRACTION);
        tune(v, 0);
        gains(v, v.left, v.right);
    }

    void control(int channel, int number, int value, i64 block) {
        Channel& c = channels_[channel];
        auto set = [&](int& what, int to, int bit) {
            if (what != to) what = to, c.dirty |= bit;
        };
        auto pedal = [&](bool down) {
            c.pedal = down;
            if (down) return;
            for (Voice& v : voices)
                if (v.region && v.channel == channel && v.held) v.release_at(block);
        };
        switch (number) {
            case 0: c.bank_high = value; break;
            case 32: c.bank_low = value; break;
            case 1: set(c.wheel, value, PITCH); break;  // PITCH brings the depths of the oscillator too
            case 7: set(c.volume, value, GAINS); break;
            case 10: set(c.pan, value, GAINS); break;
            case 11: set(c.expression, value, GAINS); break;
            case 6:
                if (!c.rpn_high && !c.rpn_low) set(c.range, std::min(value, 24) * 100 + c.range % 100, PITCH), c.bent();
                break;
            case 38:
                if (!c.rpn_high && !c.rpn_low) set(c.range, c.range / 100 * 100 + std::min(value, 99), PITCH), c.bent();
                break;
            case 98: case 99: c.rpn_high = c.rpn_low = 127; break;
            case 100: c.rpn_low = value; break;
            case 101: c.rpn_high = value; break;
            case 64: pedal(value >= 64); break;
            case 120:  // all sound off
                for (Voice& v : voices)
                    if (v.region && v.channel == channel) v.release_at(block, 7);
                break;
            case 121:  // reset all controllers; volume, pan, program and bend range stay
                set(c.wheel, 0, PITCH), set(c.bend, 0, PITCH), set(c.expression, 127, GAINS), c.bent();
                c.rpn_high = c.rpn_low = 127;
                pedal(false);
                break;
            case 123: case 124: case 125: case 126: case 127:  // all notes off
                for (Voice& v : voices)
                    if (v.region && v.channel == channel && v.let_go == NEVER) {
                        if (c.pedal) v.held = true;
                        else v.release_at(block);
                    }
                break;
        }
    }

    void apply(const Event& e, i64 block) {
        const int channel = e.status & 15;
        Channel& c = channels_[channel];
        switch (e.status >> 4) {
            case 8:
            case 9:
                if (e.status >> 4 == 9 && e.b) note_on(channel, e.a, e.b, block);
                else
                    for (Voice& v : voices)
                        if (v.region && v.channel == channel && v.key == e.a && v.let_go == NEVER) {
                            if (c.pedal) v.held = true;
                            else v.release_at(block);
                        }
                break;
            case 0xb: control(channel, e.a, e.b, block); break;
            case 0xc:
                c.program = e.a, c.latched = c.bank_high << 8 | c.bank_low;
                c.instrument = nullptr;
                break;
            case 0xe: {
                const int bend = (e.b << 7 | e.a) - 8192;
                if (bend != c.bend) c.bend = bend, c.dirty |= PITCH, c.bent();
                break;
            }
            case 0xf:
                for (Voice& v : voices)
                    if (v.region) v.release_at(block, 7);
                for (Channel& one : channels_) one = Channel();
                break;
        }
    }

    // All events up to and in this block; changed controllers reach the sounding voices once for each block
    void catch_up(i64 block) {
        const std::vector<Event>& events = song.events;
        while (next_event < events.size() && events[next_event].frame / BLOCK <= block) {
            const i64 now = events[next_event].frame / BLOCK;
            while (next_event < events.size() && events[next_event].frame / BLOCK == now) apply(events[next_event++], now);
            for (Voice& v : voices) {
                const int dirty = v.region ? channels_[v.channel].dirty : 0;
                if (!dirty || !v.alive(now)) continue;
                const i64 age = now - v.start;
                if (dirty & PITCH) tune(v, age);
                if (!(dirty & GAINS)) continue;
                float left, right;
                gains(v, left, right);
                if (left == v.left && right == v.right) continue;
                if (age) v.old_left = v.left, v.old_right = v.right, v.ramp = now;
                v.left = left, v.right = right;
            }
            for (Channel& c : channels_) c.dirty = 0;
        }
    }

    void render(i64 block) {
        catch_up(block);
        made = block;
        memset(mix, 0, sizeof mix);
        for (Voice& v : voices) {
            if (!v.alive(block)) continue;
            const i64 age = block - v.start;
            const Wave& wave = v.region->wave;
            double from = v.envelope(age), to = v.envelope(age + 1);
            if (v.tremolo) from *= exp(v.tremolo * v.wave_at(age)), to *= exp(v.tremolo * v.wave_at(age + 1));
            const bool moving = v.ramp == block;
            float left = float(from) * (moving ? v.old_left : v.left), right = float(from) * (moving ? v.old_right : v.right);
            const float more_left = (float(to) * v.left - left) / BLOCK, more_right = (float(to) * v.right - right) / BLOCK;
            const i64 step = v.sum(age + 1) - v.sum(age);
            const i64 length = i64(wave.length) << FRACTION;
            i64 place = v.place(age);
            for (int i = 0; i < BLOCK; i++, left += more_left, right += more_right, place = v.wrap(place + step)) {
                if (place >= length) break;
                const int a = int(place >> FRACTION);
                int b = a + 1;
                if (wave.end && b >= wave.end) b = wave.start;
                const float x = sample(wave, a), y = b < wave.length ? sample(wave, b) : 0;
                const float s = x + (y - x) * (float(place & ((1 << FRACTION) - 1)) / (1 << FRACTION));
                mix[2 * i] += s * left, mix[2 * i + 1] += s * right;
            }
        }
        const i64 first = block * BLOCK, fade = song.total - FADE;
        for (int i = 0; i < BLOCK; i++) {
            const float g = first + i < fade ? 1.f : std::max(0.f, float(song.total - first - i) / FADE);
            for (int k = 2 * i; k < 2 * i + 2; k++) mix[k] = std::clamp(mix[k] * g, -1.f, 1.f);
        }
    }
    static float sample(const Wave& w, int i) {
        if (w.width == 1) return float(w.data[i] - 128) / 128;
        short s;
        memcpy(&s, w.data + 2 * size_t(i), 2);
        return float(s) / 32768;
    }
};

thread_local bool missing = false;  // each thread learns of its own failure

}  // namespace

bool is_midi(FILE* f) {
    Byte d[12] = {};
    _fseeki64(f, 0, SEEK_SET);
    const size_t n = fread(d, 1, sizeof d, f);
    _fseeki64(f, 0, SEEK_SET);
    return (n >= 4 && is(d, "MThd")) || (n == 12 && is(d, "RIFF") && is(d + 8, "RMID"));
}

double midi_seconds(FILE* f) {
    Song song;
    const bool ok = load_song(f, song);
    _fseeki64(f, 0, SEEK_SET);
    return ok ? double(song.total) / HZ : -1;
}

bool midi_sounds_missing() { return missing; }

std::unique_ptr<Raw> open_midi(FILE* f, const Str& sounds) {
    missing = false;
    Song song;
    const bool ok = load_song(f, song);
    fclose(f);
    if (!ok) return nullptr;
    Str path = sounds;
    if (path.empty()) {
        wchar_t system[MAX_PATH];
        const UINT n = GetSystemDirectoryW(system, MAX_PATH);
        if (n && n < MAX_PATH) path = Str(system) + L"\\drivers\\gm.dls";
    }
    auto set = std::make_unique<Sounds>();
    if (!set->open(path)) {
        missing = true;
        return nullptr;
    }
    return std::make_unique<Midi>(std::move(song), std::move(set));
}
