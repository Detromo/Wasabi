// run.ps1: fast links aac level miniaudio tags
// Opus in Ogg: the committed samples (small made-up tones, encoded with libopus 1.6.1), and files rebuilt from their
// packets with other headers, tags, chains and damage. Usage: opus_test.exe <temp folder> <samples folder>
#include "../src/audio.cpp"
static long long opus_false_bytes;  // checksummed for nothing
#define FALSE_PAGE(bytes) (opus_false_bytes += (bytes))
#include "../src/opus.cpp"  // here rather than linked, so that only the test counts
#include <opus.h>
#include <limits.h>
#include <string>
#include <vector>
#define Track ListTrack  // core.h and the player each have a Track
#include "../src/core.h"
#undef Track
#include "audio_check.h"

static Str samples;
constexpr int N48 = 144133;  // the sine and speech samples at 48 kHz; at 44.1 kHz they are TONE long
using Packets = std::vector<std::string>;

// ---------------------------------------------------------------- a page writer of the test's own

static unsigned crc(const std::string& data) {
    unsigned c = 0;
    for (unsigned char b : data) {
        c ^= unsigned(b) << 24;
        for (int k = 0; k < 8; k++) c = c << 1 ^ (c & 0x80000000u ? 0x04c11db7u : 0);
    }
    return c;
}

static std::string number64(long long v) { return le(unsigned(v), 4) + le(unsigned(v >> 32), 4); }

static std::string page(int flags, long long granule, unsigned serial, unsigned sequence, const std::string& lacing,
                        const std::string& body) {
    std::string out = "OggS" + le(0, 1) + le(flags, 1) + number64(granule) + le(serial, 4) + le(sequence, 4) + le(0, 4) +
                      le(unsigned(lacing.size()), 1) + lacing + body;
    out.replace(22, 4, le(crc(out), 4));
    return out;
}

static size_t page_size(const std::string& d, size_t at) {  // 0: no whole page here
    if (at + 27 > d.size() || d.compare(at, 4, "OggS")) return 0;
    size_t count = static_cast<unsigned char>(d[at + 26]), size = 27 + count;
    if (at + size > d.size()) return 0;
    for (size_t i = 0; i < count; i++) size += static_cast<unsigned char>(d[at + 27 + i]);
    return at + size > d.size() ? 0 : size;
}

static std::vector<std::string> pages_of(const std::string& d) {
    std::vector<std::string> out;
    for (size_t at = 0, n; (n = page_size(d, at)); at += n) out.push_back(d.substr(at, n));
    return out;
}

static std::string repaired(std::string d) {  // every whole page gets the checksum that fits what is in it now
    for (size_t at = d.find("OggS"); at != std::string::npos; at = d.find("OggS", at + 1)) {
        const size_t n = page_size(d, at);
        if (!n) continue;
        std::string one = d.substr(at, n);
        one.replace(22, 4, 4, 0);
        d.replace(at + 22, 4, le(crc(one), 4));
    }
    return d;
}

static Packets packets_of(const std::string& data) {
    Packets out;
    std::string one;
    for (const std::string& p : pages_of(data)) {
        const size_t count = static_cast<unsigned char>(p[26]);
        size_t from = 27 + count;
        for (size_t i = 0; i < count; i++) {
            const size_t n = static_cast<unsigned char>(p[27 + i]);
            one += p.substr(from, n), from += n;
            if (n < 255) out.push_back(one), one.clear();
        }
    }
    return out;
}

static int duration(const std::string& packet) {
    return std::max(0, opus_packet_get_nb_samples(reinterpret_cast<const unsigned char*>(packet.data()), int(packet.size()), 48000));
}

struct Make {  // an Ogg Opus file from a header and packets
    std::string head;
    Packets packets;
    long long end = 0;           // position of the last page
    long long from = 0;          // added to every position, as in a stream that was not captured from its start
    unsigned serial = 1;
    Packets comments;            // "name=value"
    int per_page = 25;           // packets
    int lacing = 255;            // most lacing values on a page: small ones make packets go on over pages
    bool finished = true;        // the last page is marked as the end

    std::string data() const {
        unsigned sequence = 0;
        std::string out;
        auto put_pages = [&](const Packets& list, bool sound) {
            std::string table, body;
            long long position = 0, done = -1;  // done: position of the last packet that ended on this page
            bool continued = false;
            auto flush = [&](bool last) {
                out += page((continued ? 1 : 0) | (sequence ? 0 : 2) | (last && finished ? 4 : 0),
                            !sound ? 0 : last ? from + end : done, serial, sequence, table, body);
                sequence++, table.clear(), body.clear(), done = -1;
            };
            for (size_t i = 0, in_page = 0; i < list.size(); i++) {
                const std::string& p = list[i];
                if (sound) position += duration(p);
                size_t at = 0;
                for (;;) {
                    const size_t n = std::min<size_t>(p.size() - at, 255);
                    table += char(n), body += p.substr(at, n), at += n;
                    const bool whole = n < 255;
                    if (whole) done = from + position, in_page++;
                    const bool last = whole && i + 1 == list.size();
                    if (last || int(table.size()) >= lacing || (whole && int(in_page) >= per_page)) {
                        flush(last && sound);
                        continued = !whole, in_page = 0;
                    }
                    if (whole) break;
                }
            }
        };
        std::string tags = "OpusTags" + le(4, 4) + "test" + le(unsigned(comments.size()), 4);
        for (const std::string& c : comments) tags += le(unsigned(c.size()), 4) + c;
        put_pages({head}, false);
        put_pages({tags}, false);
        put_pages(packets, true);
        return out;
    }
};

static Make taken_apart(const wchar_t* name) {
    const std::string data = get(samples + L"\\" + name);
    Packets all = packets_of(data);
    Make m;
    if (all.size() < 3) return that(false, "the sample to hold packets", __FILE__, __LINE__), m;
    m.head = all[0];
    m.packets.assign(all.begin() + 2, all.end());
    const std::vector<std::string> pages = pages_of(data);
    for (int i = 0; i < 8; i++) m.end |= static_cast<long long>(static_cast<unsigned char>(pages.back()[6 + i])) << 8 * i;
    return m;
}

static unsigned preskip(const Make& m) { return number(m.head, 10, 2); }

// ---------------------------------------------------------------- helpers

static Str made(const wchar_t* name, const std::string& data) {
    Str path = dir + L"\\" + name;
    put(path, data);
    return path;
}

struct Got {
    bool opened = false, broken = false;
    int channels = 0;
    double seconds = -1;
    std::vector<float> sound;  // stereo
    long long frames() const { return static_cast<long long>(sound.size() / 2); }
};

static Got decode(const Str& path, int rate = 48000) {
    Got got;
    got.seconds = file_seconds(path);
    auto file = Decoder::open(path, 2, rate);
    if (!file) return got;
    got.opened = true, got.channels = file->source_channels();
    got.sound = decode_all(*file, 4000000);
    got.broken = file->broken();
    return got;
}

static float farthest(const std::vector<float>& a, const std::vector<float>& b) {
    if (a.size() != b.size()) return 1000;
    float most = 0;
    for (size_t i = 0; i < a.size(); i++) most = std::max(most, fabsf(a[i] - b[i]));
    return most;
}

// Jumps at 48 kHz against playing straight through. A place wrong by one sample would differ by more than 0.001.
static void jumps(const Str& path, const char* what, float allowed) {
    Watch watch(std::string(what) + ": jumps");
    const Got whole = decode(path);
    auto file = Decoder::open(path, 2, 48000);
    char text[200];
    const long long count = whole.frames();
    snprintf(text, sizeof text, "%s: to have sound to jump in", what);
    that(file && count > 2000, text, __FILE__, __LINE__);
    if (!file || count <= 2000) return;
    std::vector<long long> places = {0, 1, 311, 312, 3839, 3840, 24000, 47999, 48000, count / 2, count - 1, count - 1025, 100};
    for (long long at = 997; at < count; at += 9973) places.push_back(at);
    float worst = 0;
    long long where = -1;
    bool sizes = true;
    float part[2048];
    for (long long at : places) {
        const int n = file->seek(at) ? file->read(part, 1024) : -1;
        sizes &= n == int(std::min<long long>(1024, count - at));
        for (int i = 0; i < n * 2; i++)
            if (!(fabsf(part[i] - whole.sound[size_t(at) * 2 + i]) <= worst))
                worst = fabsf(part[i] - whole.sound[size_t(at) * 2 + i]), where = at;
    }
    if (!(worst < allowed)) printf("     %s: off by %f after a jump to %lld\n", what, worst, where);
    snprintf(text, sizeof text, "%s: every jump to give the frames asked for", what);
    that(sizes, text, __FILE__, __LINE__);
    snprintf(text, sizeof text, "%s: a jump to give the same sound as playing there", what);
    that(worst < allowed, text, __FILE__, __LINE__);
    snprintf(text, sizeof text, "%s: no sound at or past the end", what);
    that(file->seek(count) && !file->read(part, 1024) && file->seek(1ll << 60) && !file->read(part, 1024) && !file->broken(), text,
         __FILE__, __LINE__);
}

// ---------------------------------------------------------------- the samples

static void exact() {
    struct One { const wchar_t* name; const char* what; int frames, channels; };
    for (const One& o : {One{L"sine_a.opus", "stereo", N48, 2}, One{L"opus_speech.ogg", "speech", N48, 1},
                         One{L"surround.opus", "5.1", 72000, 6}, One{L"split_1.opus", "first half", 72000, 2},
                         One{L"split_2.opus", "second half", 72000, 2}}) {
        const Got got = decode(samples + L"\\" + o.name);
        char text[200];
        snprintf(text, sizeof text, "%s: exactly the encoded length, channels and seconds, and nothing damaged", o.what);
        that(got.opened && !got.broken && got.frames() == o.frames && got.channels == o.channels &&
                 fabs(got.seconds - o.frames / 48000.) < 1e-9, text, __FILE__, __LINE__);
    }
    format(samples + L"\\sine_a.opus", "Opus", TONE, 0.02, 2);
    // SILK shifts the phase of a tone a little, so only its pitch, level and length are known
    const Got speech = decode(samples + L"\\opus_speech.ogg", RATE);
    CHECK(speech.frames() == TONE && speech.channels == 1 && is_tone(speech.sound, 6000, 0.06, true, "speech"), "speech to sound as the tone");
    jumps(samples + L"\\sine_a.opus", "stereo", 0.001f);
    jumps(samples + L"\\opus_speech.ogg", "speech", 0.003f);  // SILK never settles quite, however far back one starts
    jumps(samples + L"\\surround.opus", "5.1", 0.001f);

    Str error;
    const Str copy = made(L"clip me.opus", get(samples + L"\\sine_a.opus"));
    const Read16 clip = read16(save_clip(copy, 1, 2, false, false, error));
    bool same = clip.valid && clip.channels == 2 && clip.samples.size() == size_t(RATE) * 2;
    for (int i = 0; same && i < RATE; i++) same = fabs(clip.samples[i * 2] / 32768. - tone(RATE + i)) < 0.02;
    CHECK(same, "a clip of an Opus file to hold the second asked for");
}

// How loud the tone of one pitch is on one side
static double level_of(const std::vector<float>& sound, int side, double hertz) {
    double s = 0, c = 0;
    const int count = int(sound.size() / 2), edge = 4800;
    if (count <= 2 * edge) return -1;
    for (int i = edge; i < count - edge; i++) {
        s += sound[i * 2 + side] * sin(2 * PI * hertz * i / 48000);
        c += sound[i * 2 + side] * cos(2 * PI * hertz * i / 48000);
    }
    return 2 * hypot(s, c) / (count - 2 * edge);
}

// The 5.1 sample has its own pitch in every channel, so a wrong order shows in the mix to two sides.
static void surround() {
    const Got got = decode(samples + L"\\surround.opus");
    const double one = .25 / 2.4, other = .7 * .25 / 2.4;
    struct Pitch { double hertz, left, right; const char* what; };
    for (const Pitch& p : {Pitch{441, one, 0, "front left"}, Pitch{661, other, other, "centre"}, Pitch{883, 0, one, "front right"},
                           Pitch{1323, other, 0, "rear left"}, Pitch{1763, 0, other, "rear right"}, Pitch{60, 0, 0, "bass"}}) {
        char text[200];
        snprintf(text, sizeof text, "5.1: %s to come out where it belongs", p.what);
        that(fabs(level_of(got.sound, 0, p.hertz) - p.left) < 0.008 && fabs(level_of(got.sound, 1, p.hertz) - p.right) < 0.008, text,
             __FILE__, __LINE__);
    }
    // Every layout from 1 to 8 channels: one channel at a time gets the front left sound, the others nothing.
    // L, R: front; C: centre; l, r: sides and rears; -: left out of the mix
    static const char* const LAYOUTS[] = {"LCR", "LRlr", "LCRlr", "LCRlr-", "LCRlr--", "LCRlrlr-"};
    static const double SHARE[] = {1.7, 1.7, 2.4, 2.4, 2.4, 3.1};
    Make m = taken_apart(L"surround.opus");
    for (int k = 0; k < 6; k++) {
        const int channels = int(strlen(LAYOUTS[k]));
        for (int at = 0; at < channels; at++) {
            std::string map(size_t(channels), char(255));
            map[at] = 0;
            Make one_channel = m;
            one_channel.head = m.head.substr(0, 9) + char(channels) + m.head.substr(10, 9) + char(4) + char(2) + map;
            const Got out = decode(made(L"layout.opus", one_channel.data()));
            const char role = LAYOUTS[k][at];
            const double share = .25 / SHARE[k];
            const double left = role == 'L' ? share : role == 'C' || role == 'l' ? .7 * share : 0;
            const double right = role == 'R' ? share : role == 'C' || role == 'r' ? .7 * share : 0;
            char text[200];
            snprintf(text, sizeof text, "%d channels: number %d of Vorbis order to be taken for what it is", channels, at + 1);
            that(out.opened && out.channels == channels && fabs(level_of(out.sound, 0, 441) - left) < 0.008 &&
                     fabs(level_of(out.sound, 1, 441) - right) < 0.008, text, __FILE__, __LINE__);
        }
    }
    for (int family : {2, 3, 255}) {
        Make no = m;
        no.head[18] = char(family);
        const Str path = made(L"family.opus", no.data());
        char text[200];
        snprintf(text, sizeof text, "channel family %d to be refused", family);
        that(!Decoder::open(path, 2) && file_seconds(path) == -1, text, __FILE__, __LINE__);
    }
}

// One continuous tone encoded once and cut into two files: joined by the player it must be the tone again.
static void split_join() {
    for (int rate : {48000, RATE}) {
        Engine engine;
        engine.now.source.token = 1, engine.next.source.token = 2;
        engine.now.file = Decoder::open(samples + L"\\split_1.opus", 2, rate);
        engine.next.file = Decoder::open(samples + L"\\split_2.opus", 2, rate);
        engine.chain.target.volume = 100;
        CHECK(engine.now.file && engine.next.file, "both halves to open");
        if (!engine.now.file || !engine.next.file) return;
        engine.jump(0);
        std::vector<float> all, part(2048);
        for (int n; all.size() < 1000000 && (n = engine.render(part.data(), 1024)) > 0;) all.insert(all.end(), part.begin(), part.begin() + n * 2);
        const int half = rate * 3 / 2;
        CHECK(int(all.size()) == half * 4, "the two halves to be exactly as long as the whole tone");
        if (int(all.size()) != half * 4) continue;
        double worst = 0, step = 0;
        for (int i = half - 2000; i < half + 2000; i++) {
            worst = std::max(worst, fabs(all[i * 2] - 12000 / 32768. * sin(2 * PI * 441.3 * i / rate)));
            step = std::max(step, double(fabsf(all[i * 2] - all[i * 2 - 2])));
        }
        const double natural = 12000 / 32768. * 2 * PI * 441.3 / rate;
        CHECK(worst < 0.02, "the tone to go on unchanged through the join");
        CHECK(step < natural + 0.008, "no step at the join");
    }
}

// ---------------------------------------------------------------- tags and gain

static void tags() {
    Make m = taken_apart(L"sine_a.opus");
    auto read = [&](const Packets& comments, int lacing = 255) {
        m.comments = comments, m.lacing = lacing;
        return read_tags(made(L"tags.opus", m.data()));
    };
    Tags t = read({"TITLE=A title", "artist=One", "ARTIST=Two", "album=An album", "TRACKNUMBER=4/9", "R128_TRACK_GAIN=-256"});
    CHECK(t.title == L"A title" && t.artist == L"One, Two" && t.album == L"An album" && t.number == 4, "the texts of an Opus file");
    CHECK(t.gain == 4 && t.album_gain == 4 && std::isnan(t.peak) && std::isnan(t.album_peak),
          "R128_TRACK_GAIN=-256 to be +4 dB, also for the album that has none");
    t = read({"R128_TRACK_GAIN=-256", "r128_album_gain=512"});
    CHECK(t.gain == 4 && t.album_gain == 7, "the album's R128 gain to be +7 dB for 512");
    t = read({"R128_ALBUM_GAIN=-1280"});
    CHECK(t.gain == 0 && t.album_gain == 0, "an album gain alone to serve for the track too");
    t = read({"R128_TRACK_GAIN=-256", "REPLAYGAIN_TRACK_GAIN=-3.5 dB", "R128_ALBUM_GAIN=512", "replaygain_album_gain=-2 dB",
              "replaygain_track_peak=0.5", "replaygain_album_peak=0.75"});
    CHECK(t.gain == -3.5f && t.album_gain == -2 && t.peak == 0.5f && t.album_peak == 0.75f, "ReplayGain tags to win over R128");
    for (const char* bad : {"R128_TRACK_GAIN=", "R128_TRACK_GAIN=1.5", "R128_TRACK_GAIN=40000", "R128_TRACK_GAIN=12x",
                            "R128_TRACK_GAIN=99999999999999999999", "R128_TRACK_GAIN=20000"}) {
        t = read({bad});
        CHECK(std::isnan(t.gain) && std::isnan(t.album_gain), "a gain that is no sensible whole number to be left out");
    }
    const std::string picture = "METADATA_BLOCK_PICTURE=" + std::string(700000, 'A');
    t = read({"TITLE=before", picture, "ALBUM=after"});
    CHECK(t.title == L"before" && t.album == L"after", "a large picture among the comments to be stepped over");
    const Got got = decode(dir + L"\\tags.opus");
    CHECK(got.frames() == N48 && !got.broken, "a comment header over many pages to be stepped over when playing");
    t = read({"TITLE=in pieces"}, 1);
    CHECK(t.title == L"in pieces", "tags of one lacing value to a page");

    m.comments.clear(), m.lacing = 255;
    const Got plain = decode(made(L"plain.opus", m.data()));
    Make quiet = m;
    quiet.head.replace(16, 2, le(unsigned(-1541), 2));  // -6.02 dB
    const Got half = decode(made(L"quiet.opus", quiet.data()));
    bool halved = half.frames() == plain.frames() && plain.frames() == N48;
    for (size_t i = 0; halved && i < plain.sound.size(); i++) halved = fabsf(half.sound[i] - plain.sound[i] / 2) < 0.001f;
    CHECK(halved, "the header's output gain to be applied");
    auto file = Decoder::open(dir + L"\\quiet.opus", 2, 48000);
    float a[2048], b[2048];
    CHECK(file && file->seek(100000) && file->read(a, 1024) == 1024 && file->seek(5000) && file->read(a, 1) == 1 && file->seek(100000) &&
              file->read(b, 1024) == 1024 && fabsf(b[0] - half.sound[200000]) < 0.001f,
          "the gain to stay after jumps");
    quiet.head.replace(16, 2, le(32767, 2));
    bool bounded = true;
    for (float v : decode(made(L"loud.opus", quiet.data())).sound) bounded &= fabsf(v) <= 8;
    CHECK(bounded, "a huge header gain not to give boundless numbers");
}

// ---------------------------------------------------------------- positions and chains

static void positions() {
    Make m = taken_apart(L"sine_a.opus");
    const Got plain = decode(made(L"base.opus", m.data()));
    CHECK(plain.frames() == N48 && !plain.broken, "the rebuilt sample to be as the original");

    Make late = m;
    late.from = 1000000007;
    const Str path = made(L"late.opus", late.data());
    Got got = decode(path);
    CHECK(got.sound == plain.sound && !got.broken && fabs(got.seconds - N48 / 48000.) < 1e-9,
          "positions that do not start at 0 to change nothing");
    jumps(path, "late start", 0.001f);

    Make tiny = m;  // packets over many pages, one lacing value each, and one packet to a page
    tiny.lacing = 1;
    got = decode(made(L"tiny pages.opus", tiny.data()));
    CHECK(got.sound == plain.sound && !got.broken, "packets that go on over pages to be put together");
    jumps(dir + L"\\tiny pages.opus", "continued packets", 0.001f);
    tiny.lacing = 255, tiny.per_page = 1;
    got = decode(made(L"one a page.opus", tiny.data()));
    CHECK(got.sound == plain.sound && !got.broken, "one packet to a page");
    jumps(dir + L"\\one a page.opus", "one packet a page", 0.001f);

    got = decode(made(L"with tail.opus", m.data() + "TAG" + std::string(125, 'x')));
    CHECK(got.sound == plain.sound && !got.broken, "an ID3v1 tag behind the last page not to count as damage");

    Make video = m;  // another stream beside it, as in a file with more than sound
    video.serial = 9;
    const std::vector<std::string> ours = pages_of(m.data());
    const std::string other = page(2, 0, 77, 0, std::string(1, 30), std::string(30, 'v'));
    std::string mixed = other + ours[0];
    for (size_t i = 1; i < ours.size(); i++) mixed += ours[i] + page(i + 1 == ours.size() ? 4 : 0, static_cast<long long>(i), 77, unsigned(i), std::string(1, 9), "something");
    got = decode(made(L"mixed.opus", mixed));
    CHECK(got.sound == plain.sound && !got.broken, "the Opus stream to be found among others");

    Make short_one = m;
    short_one.head.replace(10, 2, le(65000, 2));
    short_one.packets.resize(10), short_one.end = 9600;
    got = decode(made(L"all skipped.opus", short_one.data()));
    CHECK(got.opened && got.frames() == 0 && got.seconds == 0 && !got.broken, "a pre-skip larger than the file to leave nothing");

    for (long long end : {LLONG_MAX, 1ll << 51, 1ll << 40, -1ll, -5000ll, 0ll, 100ll}) {
        Make lie = m;
        lie.end = end;
        Watch watch("lying position " + std::to_string(end));
        got = decode(made(L"lie.opus", lie.data()));
        const bool more = end > m.end;
        char text[200];
        snprintf(text, sizeof text, "last position %lld: no more sound than there is, and damage only if sound is promised", end);
        // Without a last position that can be believed, the one before it gives the length
        that(got.opened && got.frames() <= N48 + 2000 && (!more || got.broken) && (end < 100 || got.seconds >= 0), text, __FILE__, __LINE__);
        auto file = Decoder::open(dir + L"\\lie.opus", 2, 48000);
        float part[2048];
        if (file)
            for (long long at : {1000ll, 1ll << 20, 1ll << 45}) file->seek(at), file->read(part, 1024);
    }
    std::string backwards = m.data();  // every position in the middle counts down
    std::vector<std::string> list = pages_of(backwards);
    backwards.clear();
    for (size_t i = 0; i < list.size(); i++) {
        if (i > 2 && i + 1 < list.size()) list[i].replace(6, 8, number64(1000000 - static_cast<long long>(i) * 7000));
        backwards += list[i];
    }
    const Str falling = made(L"falling.opus", repaired(backwards));
    got = decode(falling);
    CHECK(got.frames() == N48 && got.sound == plain.sound, "falling positions in the middle not to disturb playing through");
    Watch watch("jumps with falling positions");
    auto file = Decoder::open(falling, 2, 48000);
    float part[2048];
    bool ends = bool(file);
    for (long long at = 0; ends && at < N48; at += 11111) ends = file->seek(at) && file->read(part, 1024) <= 1024;
    CHECK(ends, "jumps with falling positions to end");
}

static void chains() {
    Make a = taken_apart(L"sine_a.opus"), b = taken_apart(L"opus_speech.ogg"), c = taken_apart(L"surround.opus");
    a.serial = 11, b.serial = 22, c.serial = 33;
    const Got one = decode(made(L"a.opus", a.data())), two = decode(made(L"b.opus", b.data())), three = decode(made(L"c.opus", c.data()));
    const Str path = made(L"chain.opus", a.data() + b.data() + c.data());
    const Got got = decode(path);
    std::vector<float> all = one.sound;
    all.insert(all.end(), two.sound.begin(), two.sound.end());
    all.insert(all.end(), three.sound.begin(), three.sound.end());
    CHECK(got.opened && !got.broken && got.channels == 2 && fabs(got.seconds - (2 * N48 + 72000) / 48000.) < 1e-9,
          "a chain to be as long as its links, with the first one's channels");
    CHECK(farthest(got.sound, all) < 0.001f, "the links of a chain to play one after the other, mono and 5.1 brought to stereo");
    jumps(path, "chain", 0.001f);
    const Got reversed = decode(made(L"mono first.opus", b.data() + a.data()));
    CHECK(reversed.channels == 1 && reversed.frames() == 2 * N48 && !reversed.broken, "stereo brought to the mono of the first link");

    Make unfinished = a;
    unfinished.finished = false;
    Got cut = decode(made(L"open link.opus", unfinished.data() + b.data()));
    CHECK(cut.frames() == 2 * N48 && cut.broken, "a link without its end page to count as damaged, and the next to play");
    const std::string second = b.data();
    for (size_t keep : {size_t(2), size_t(20), size_t(50), pages_of(second)[0].size() + pages_of(second)[1].size(), second.size() - 100}) {
        cut = decode(made(L"cut chain.opus", a.data() + second.substr(0, keep)));
        char text[200];
        snprintf(text, sizeof text, "a chain cut %zu bytes into its second link: the first to play, and damage to be said", keep);
        that(cut.broken && cut.frames() >= N48, text, __FILE__, __LINE__);
    }

    // Thousands of links of one packet each, more than are kept
    Make small = a;
    small.packets.resize(1), small.end = 960;
    std::string many;
    for (int i = 0; i < 6000; i++) {
        small.serial = 100 + i;
        many += small.data();
    }
    Watch watch("thousands of links");
    const Got lots = decode(made(L"many.opus", many));
    CHECK(lots.opened && lots.broken && fabs(lots.seconds - 4096 * (960 - preskip(a)) / 48000.) < 1e-9 &&
              lots.frames() == 4096 * static_cast<long long>(960 - preskip(a)),
          "of thousands of tiny links the first 4096 to play, and the rest to be said missing");
}

// ---------------------------------------------------------------- damage

// Packets of 20 ms made into packets of 120 ms: the same sound in the longest form.
static Make longest(const Make& m) {
    Make out = m;
    out.packets.clear();
    for (size_t i = 0; i < m.packets.size(); i += 6) {
        const size_t n = std::min<size_t>(6, m.packets.size() - i);
        std::string table, frames;
        for (size_t k = 0; k < n; k++) {
            const std::string frame = m.packets[i + k].substr(1);
            if (k + 1 < n) {
                if (frame.size() < 252) table += char(frame.size());
                else {
                    const size_t first = 252 + (frame.size() & 3);
                    table += char(first), table += char((frame.size() - first) / 4);
                }
            }
            frames += frame;
        }
        out.packets.push_back(std::string(1, char(m.packets[i][0] | 3)) + char(0x80 | n) + table + frames);
    }
    return out;
}

static void damage() {
    Make m = taken_apart(L"sine_a.opus");
    const std::string whole = m.data();
    const std::vector<std::string> list = pages_of(whole);
    const Got plain = decode(made(L"base.opus", whole));
    CHECK(list.size() >= 7, "the rebuilt sample to have pages to damage");
    if (list.size() < 7) return;
    auto join = [](const std::vector<std::string>& pages) {
        std::string out;
        for (const std::string& p : pages) out += p;
        return out;
    };

    for (size_t cut : {whole.size() - 1, whole.size() - list.back().size(), whole.size() - list.back().size() + 30,
                       whole.size() / 2, list[0].size() + list[1].size() + list[2].size()}) {
        const Got got = decode(made(L"cut.opus", whole.substr(0, cut)));
        char text[200];
        snprintf(text, sizeof text, "cut to %zu bytes: damaged, and what is there to play", cut);
        const std::vector<float> start(plain.sound.begin(), plain.sound.begin() + std::min(got.sound.size(), plain.sound.size()));
        that(got.opened && got.broken && got.frames() >= 20000 && got.frames() < N48 && farthest(got.sound, start) < 0.001f &&
                 fabs(got.seconds - double(got.frames()) / 48000) < 1e-9, text, __FILE__, __LINE__);
    }
    Make open = m;
    open.finished = false;
    Got got = decode(made(L"no end.opus", open.data()));
    CHECK(got.broken && got.sound == plain.sound, "a file without its end page to play, and to count as damaged");

    std::vector<std::string> pages = list;
    pages[3][pages[3].size() / 2] ^= 1;  // the checksum no longer fits
    got = decode(made(L"bad page.opus", join(pages)));
    CHECK(got.broken && got.frames() == N48 - 24000, "a page with a wrong checksum to be left out, and damage to be said");
    CHECK(got.frames() == N48 - 24000 && !got.sound.empty() && fabsf(got.sound.back() - plain.sound.back()) < 0.001f,
          "playing to go on with the next good page, up to the same end");
    pages = list;
    pages.erase(pages.begin() + 3);
    got = decode(made(L"lost page.opus", join(pages)));
    CHECK(got.broken && got.frames() == N48 - 24000, "a missing page to be noticed by its number");
    pages = list;
    pages.insert(pages.begin() + 3, "junk that is no page, OggS or not");
    got = decode(made(L"junk.opus", join(pages)));
    CHECK(got.broken && got.sound == plain.sound, "junk between pages to be passed over and said");
    for (size_t i : {size_t(2), list.size() - 1}) {
        pages = list;
        pages[i][40] ^= 1;
        got = decode(made(L"end pages.opus", join(pages)));
        CHECK(got.broken && got.frames() >= N48 - 26000 && got.frames() < N48, "a bad first or last page of sound to cost only itself");
    }

    // Packets that no decoder should see
    for (const std::string& bad : {std::string(), std::string("\xff\x3f", 2), std::string("\x03", 1), std::string("\xfb\x30", 2),
                                   std::string("\xfc", 1) + std::string(70000, 'x')}) {
        Make odd = m;
        odd.packets.insert(odd.packets.begin() + 60, bad);
        got = decode(made(L"odd packet.opus", odd.data()));
        CHECK(got.broken && got.frames() > 60000, "a packet that cannot be right to be left out and said");
    }

    // A comment header and a packet that never end, and a file full of places that look like pages
    const std::string endless(255, char(255));
    std::string forever = list[0];
    for (unsigned i = 1; i < 200; i++) forever += page(i > 1 ? 1 : 0, -1, 1, i, endless, std::string(255 * 255, 'x'));
    {
        Watch watch("endless comment header");
        got = decode(made(L"endless tags.opus", forever));
        CHECK(!got.frames(), "a comment header without an end to give no sound");
    }
    forever = list[0] + list[1];
    for (unsigned i = 2; i < 200; i++) forever += page(i > 2 ? 1 : 0, -1, 1, i, endless, std::string(255 * 255, 'x'));
    {
        Watch watch("endless packet");
        got = decode(made(L"endless packet.opus", forever));
        CHECK(got.opened && !got.frames() && got.broken, "a packet without an end to be given up on");
    }
    std::string fakes = list[0] + list[1] + list[2];
    while (fakes.size() < 8 << 20) fakes += std::string("OggS\0", 5);
    {
        Watch watch("false pages");
        got = decode(made(L"fakes.opus", fakes));
        CHECK(got.opened && got.broken && got.frames() == 24000 - static_cast<long long>(preskip(m)),
              "millions of false pages to be given up on, after the sound that is real");
    }
    damaged(samples + L"\\sine_a.opus", "Opus");
}

// Part of a long file is locked by another handle, so reading it fails as on a damaged disk.
static void read_error() {
    Make m = taken_apart(L"sine_a.opus");
    const Packets once = m.packets;
    for (int i = 0; i < 19; i++) m.packets.insert(m.packets.end(), once.begin(), once.end());
    m.end = static_cast<long long>(m.packets.size()) * 960;
    const Str path = made(L"long read.opus", m.data());
    const Got good = decode(path);
    CHECK(good.frames() == m.end - preskip(m) && !good.broken && get(path).size() > 300000, "the long file to play in full");
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    const bool locked = file != INVALID_HANDLE_VALUE && LockFile(file, 100000, 0, 2000, 0);
    CHECK(locked, "the test to be able to lock a part of the file");
    Got got = decode(path);
    CHECK(got.opened && got.broken && got.frames() > 24000 && got.frames() < good.frames(),
          "a read error to count as damage, after the sound before it");
    Str error;
    const Str saved = save_clip(path, 0, -1, false, false, error);
    CHECK(saved.empty() && error == L"part of the file cannot be read", "a clip over the unreadable part to be refused");
    if (locked) UnlockFile(file, 100000, 0, 2000, 0);
    if (file != INVALID_HANDLE_VALUE) CloseHandle(file);
}

// A comment that makes a file too large for every page of it to be looked at when it is opened
static const std::string LARGE = "PADDING=" + std::string(9 << 20, 'p');

static std::string empty_end(const Make& m) {  // the end marked on a page of its own, with no packet and no position
    Make open = m;
    open.finished = false;
    const std::string data = open.data();
    return data + page(4, -1, m.serial, unsigned(pages_of(data).size()), "", "");
}

static bool clip_of(const Str& path, double start, double end) {
    Str error;
    const Str saved = save_clip(path, start, end, false, false, error);
    if (!saved.empty()) DeleteFileW(saved.c_str());
    return !saved.empty();
}

static void end_pages() {
    Make m = taken_apart(L"sine_a.opus");
    const Got plain = decode(made(L"base.opus", m.data()));
    for (bool large : {false, true}) {
        m.comments = large ? Packets{LARGE} : Packets{};
        const Str path = made(L"empty end.opus", empty_end(m));
        const Got got = decode(path);
        CHECK(got.sound == plain.sound && !got.broken && clip_of(path, 0, -1),
              "an empty end page without a position to end a healthy file");
    }
}

static void vanished_links() {
    Make a = taken_apart(L"sine_a.opus"), b = taken_apart(L"opus_speech.ogg"), c = taken_apart(L"surround.opus");
    a.serial = 11, b.serial = 22, c.serial = 33;
    std::string bad = b.data();
    bad[30] ^= 1;  // inside OpusHead: the checksum no longer fits
    Make refused = b;
    refused.head[18] = char(255);
    for (const std::string& second : {bad, refused.data()})
        for (const std::string& third : {std::string(), c.data()}) {
            const Got got = decode(made(L"vanished.opus", a.data() + second + third));
            CHECK(got.broken && got.frames() == N48 + (third.empty() ? 0 : 72000),
                  "a link of a chain that cannot be read to be left out, and damage to be said");
        }
}

static void same_serial() {
    Make a = taken_apart(L"sine_a.opus"), b = taken_apart(L"opus_speech.ogg"), c = taken_apart(L"surround.opus");
    a.serial = b.serial = 5;
    const Got one = decode(made(L"a.opus", a.data())), two = decode(made(L"b.opus", b.data()));
    Make shorter = b;
    shorter.packets.resize(50), shorter.end = 48000;
    for (const std::string& chain : {a.data() + a.data(), a.data() + b.data() + a.data(), a.data() + shorter.data(),
                                     shorter.data() + a.data()}) {
        const Str path = made(L"same.opus", chain);
        const Got got = decode(path);
        const long long all = chain.size() > 2 * a.data().size() + 1000 ? 3ll * N48
                              : chain == a.data() + a.data() ? 2ll * N48 : N48 + 48000 - static_cast<long long>(preskip(b));
        CHECK(got.frames() == all && !got.broken, "links with one serial number all to play");
    }
    jumps(made(L"same.opus", a.data() + b.data() + a.data()), "one serial", 0.003f);

    // Too large to be gone through when opened: what does not play must at least be said
    for (const Make* second : {&a, &shorter}) {
        for (bool first_large : {true, false}) {
            Make x = a, y = *second;
            (first_large ? x : y).comments = {LARGE};
            const Got got = decode(made(L"large same.opus", x.data() + y.data()));
            CHECK(got.opened && (got.broken || got.frames() == N48 + (second == &a ? N48 : 48000 - static_cast<long long>(preskip(b)))),
                  "a large chain with one serial number to play fully or to say that it did not");
        }
    }
    Make large = a;
    large.comments = {LARGE};
    const Got got = decode(made(L"large.opus", large.data()));
    CHECK(got.frames() == N48 && !got.broken, "a large ordinary file to be healthy");
}

// What Windows counts as read by this program, so buffers that are filled and thrown away count too
static unsigned long long bytes_read() {
    IO_COUNTERS io{};
    GetProcessIoCounters(GetCurrentProcess(), &io);
    return io.ReadTransferCount;
}

// A folder scan asks every song for its length: that must not read the whole song.
static void quick_length() {
    Make m = taken_apart(L"sine_a.opus");
    const Packets once = m.packets;
    for (int i = 0; i < 159; i++) m.packets.insert(m.packets.end(), once.begin(), once.end());
    m.end = static_cast<long long>(m.packets.size()) * 960;
    const Str path = made(L"song.opus", m.data());
    const size_t size = get(path).size();
    const unsigned long long before = bytes_read();
    const double seconds = file_seconds(path);
    const unsigned long long took = bytes_read() - before;
    printf("     length of a %zu KB song: %llu KB read\n", size >> 10, took >> 10);
    CHECK(size > 3 << 20 && size < 8 << 20 && fabs(seconds - (m.end - preskip(m)) / 48000.) < 1e-9, "the length of a long song");
    CHECK(took > 0 && took < 600 << 10, "the length to come from the start and the end of the file alone");
}

// A damaged page of sound that happens to say it is the first of a stream ends nothing.
static void false_first_page() {
    Make m = taken_apart(L"sine_a.opus");
    std::vector<std::string> pages = pages_of(m.data());
    pages[3][5] |= 2;  // the checksum no longer fits
    std::string data;
    for (const std::string& p : pages) data += p;
    const Got got = decode(made(L"false first.opus", data));
    CHECK(got.broken && got.frames() == N48 - 24000, "a damaged page marked as a first one to cost only itself");
}

// Damage is said when it is reached, not from the start.
static void damage_when_reached() {
    Make m = taken_apart(L"sine_a.opus");
    for (bool large : {false, true}) {
        m.comments = large ? Packets{LARGE} : Packets{};
        const std::string whole = m.data();
        const std::vector<std::string> list = pages_of(whole);
        std::string bad_page = whole;
        bad_page[whole.size() - list.back().size() - 100] ^= 1;
        std::string next = whole + whole.substr(0, 20);  // a second link of which only the start of a page is there
        struct One { std::string data; const char* what; };
        for (const One& o : {One{whole.substr(0, whole.size() - 100), "cut off"}, One{next, "cut in the next link"},
                             One{bad_page, "a bad page near the end"}}) {
            const Str path = made(L"reached.opus", o.data);
            auto file = Decoder::open(path, 2, 48000);
            std::vector<float> part(96000);
            char text[200];
            snprintf(text, sizeof text, "%s%s: no damage to be said before it is reached", o.what, large ? ", large" : "");
            that(file && file->read(part.data(), 48000) == 48000 && !file->broken() && clip_of(path, 0, 1), text, __FILE__, __LINE__);
            if (!file) continue;
            decode_all(*file, 4000000);
            snprintf(text, sizeof text, "%s%s: damage to be said once it is reached, and a clip over it refused", o.what,
                     large ? ", large" : "");
            that(file->broken() && !clip_of(path, 0, -1), text, __FILE__, __LINE__);
            auto jumped = Decoder::open(path, 2, 48000);
            float some[2048];
            if (jumped && jumped->seek(1ll << 30))
                while (jumped->read(some, 1024) > 0) {}
            snprintf(text, sizeof text, "%s%s: damage to be said also after a jump past it", o.what, large ? ", large" : "");
            that(jumped && (jumped->broken() || std::string(o.what) == "a bad page near the end"), text, __FILE__, __LINE__);
        }
    }
}

// Work counted in bytes checksummed for nothing, not in time.
static void bounded_work() {
    Make m = taken_apart(L"sine_a.opus");
    const std::vector<std::string> list = pages_of(m.data());
    std::string fakes = list[0] + list[1] + list[2];
    while (fakes.size() < 24 << 20) fakes += std::string("OggS\0", 5);
    const Str path = made(L"work.opus", fakes);
    opus_false_bytes = 0;
    file_seconds(path);
    printf("     false pages: %lld MB checksummed for a file of %zu MB\n", opus_false_bytes >> 20, fakes.size() >> 20);
    CHECK(opus_false_bytes > 0 && opus_false_bytes <= 26 << 20, "the work on false pages to stop at a fixed amount, not to grow with the file");
}

static void after_surround() {
    Make a = taken_apart(L"surround.opus"), b = taken_apart(L"sine_a.opus");
    a.serial = 1, b.serial = 2;
    const Got alone = decode(made(L"b.opus", b.data()));
    const Got both = decode(made(L"six then two.opus", a.data() + b.data()));
    CHECK(both.frames() == 72000 + N48 && both.channels == 6 &&
              farthest(std::vector<float>(both.sound.begin() + std::min<size_t>(both.sound.size(), 144000), both.sound.end()), alone.sound) < 0.001f,
          "stereo after 5.1 to be as loud as on its own");
}

// Seeded changes and cuts all over, with checksums left wrong and repaired: nothing may crash, hang or go on for ever.
static void fuzz() {
    Make a = taken_apart(L"sine_a.opus"), b = taken_apart(L"opus_speech.ogg"), c = taken_apart(L"surround.opus");
    for (Make* m : {&a, &b, &c}) m->packets.resize(24), m->end = 24 * 960 - 100, m->per_page = 5, m->comments = {"TITLE=x", "R128_TRACK_GAIN=1"};
    b.serial = 2, b.lacing = 2, c.serial = 3;
    const std::string bases[] = {a.data(), a.data() + b.data(), c.data(), longest(a).data(), longest(b).data()};
    unsigned seed = 12345;
    auto luck = [&](size_t below) { return seed = seed * 1103515245 + 12345, size_t(seed >> 8) % below; };
    const Str path = dir + L"\\fuzz.opus";
    const ULONGLONG start = GetTickCount64();
    Watch* watch = nullptr;
    long long most = 0;
    int rounds = 0;
    for (; rounds < 1500; rounds++) {
        if (rounds % 100 == 0) delete watch, watch = new Watch("fuzz from round " + std::to_string(rounds));
        std::string bad = bases[rounds % 5];
        switch (rounds / 5 % 4) {
            case 0: case 1:
                for (size_t k = 0, n = 1 + luck(10); k < n; k++) {
                    // Page starts and the headers are where the dangerous fields are
                    size_t at = k % 2 ? luck(bad.size()) : bad.find("OggS", luck(bad.size()));
                    at = at == std::string::npos ? luck(bad.size()) : std::min(bad.size() - 1, at + (k % 2 ? 0 : 4 + luck(60)));
                    bad[at] = char(luck(3) ? luck(256) : luck(2) * 255);
                }
                break;
            case 2: bad.resize(luck(bad.size())); break;
            default: {
                const size_t from = luck(bad.size()), n = 1 + luck(600);
                if (luck(2)) bad.erase(from, n);
                else bad.insert(luck(bad.size()), bad.substr(from, n));
            }
        }
        if (rounds / 20 % 2) bad = repaired(bad);
        put(path, bad);
        file_seconds(path);
        read_tags(path);
        auto file = Decoder::open(path, 2, 48000);
        if (!file) continue;
        most = std::max(most, static_cast<long long>(decode_all(*file, 4000000).size() / 2));
        float part[2048];
        for (int i = 0; i < 4; i++)
            if (file->seek(static_cast<long long>(luck(60000)))) file->read(part, 1024);
    }
    delete watch;
    CHECK(rounds == 1500 && most < 1000000, "changed and cut files to be survived, without endless sound");
    printf("     fuzz: %d files in %llu ms\n", rounds, GetTickCount64() - start);
}

// ---------------------------------------------------------------- the decoder's stack

static size_t stack_used;

// The playback thread has 512 KB. What Windows has committed of a thread's stack is as deep as it ever went.
static void stack() {
    const Make a = taken_apart(L"sine_a.opus"), b = taken_apart(L"opus_speech.ogg");
    made(L"long.opus", longest(a).data());
    made(L"long speech.opus", longest(b).data());
    Got one = decode(dir + L"\\long.opus"), two = decode(dir + L"\\long speech.opus");
    CHECK(one.frames() == N48 && two.frames() == N48 && !one.broken && !two.broken, "packets of 120 ms to play in full");
    static std::vector<Str> files;
    files = {dir + L"\\long.opus", dir + L"\\long speech.opus", samples + L"\\surround.opus", samples + L"\\sine_a.opus",
             samples + L"\\opus_speech.ogg", dir + L"\\bad page.opus"};
    HANDLE thread = CreateThread(nullptr, 1 << 19, [](void*) -> DWORD {
        float part[2048];
        for (const Str& path : files) {
            file_seconds(path);
            auto file = Decoder::open(path, 2);
            if (!file) continue;
            while (file->read(part, 1024) > 0) {}
            if (file->seek(30000)) file->read(part, 1024);
        }
        MEMORY_BASIC_INFORMATION region;
        VirtualQuery(&region, &region, sizeof region);  // somewhere on this stack
        const ULONG_PTR low = reinterpret_cast<ULONG_PTR>(region.AllocationBase);
        const ULONG_PTR high = reinterpret_cast<ULONG_PTR>(reinterpret_cast<NT_TIB*>(NtCurrentTeb())->StackBase);
        for (ULONG_PTR at = low; at < high; at = reinterpret_cast<ULONG_PTR>(region.BaseAddress) + region.RegionSize) {
            if (!VirtualQuery(reinterpret_cast<void*>(at), &region, sizeof region)) break;
            if (region.State == MEM_COMMIT && !(region.Protect & PAGE_GUARD)) {
                stack_used = high - at;
                break;
            }
        }
        return 0;
    }, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    CHECK(thread && WaitForSingleObject(thread, 30000) == WAIT_OBJECT_0, "the thread to finish");
    if (thread) CloseHandle(thread);
    printf("     largest stack use while decoding: %zu KB\n", stack_used / 1024);
    CHECK(stack_used > 0 && stack_used < 256 * 1024, "decoding to need less than half of the playback thread's stack");
}

static void speed() {  // only printed: it depends on the PC
    for (const wchar_t* name : {L"sine_a.ogg", L"sine_a.opus"}) {
        LARGE_INTEGER a, b, per;
        QueryPerformanceFrequency(&per);
        QueryPerformanceCounter(&a);
        double seconds = 0;
        float part[2048];
        for (int i = 0; i < 10; i++) {
            auto file = Decoder::open(samples + L"\\" + name, 2);
            for (int n; file && (n = file->read(part, 1024)) > 0;) seconds += double(n) / RATE;
        }
        QueryPerformanceCounter(&b);
        printf("     %ls decodes %.0f times as fast as it plays\n", name, seconds / (double(b.QuadPart - a.QuadPart) / per.QuadPart));
    }
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    if (argc < 3) return 2;
    samples = argv[2];
    exact();
    surround();
    split_join();
    tags();
    positions();
    chains();
    damage();
    read_error();
    end_pages();
    vanished_links();
    same_serial();
    damage_when_reached();
    bounded_work();
    after_surround();
    quick_length();
    false_first_page();
    stack();
    fuzz();
    speed();
    return finish("opus");
}
