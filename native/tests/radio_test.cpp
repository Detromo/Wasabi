// run.ps1: fast links aac audio level miniaudio net opus tags
// An internet station (radio.cpp), against net_server.h on 127.0.0.1. Usage: radio_test.exe <temp folder> <samples folder>
// The sound is the committed samples (made-up tones) cut into streams. The radio's clock and its waits before connecting
// again are the test's own, so nothing here waits for time to pass. No sound device is opened.
#include "net_server.h"
#include "../src/radio.cpp"  // here rather than linked, so that the check of Vorbis headers can be asked directly
#include "check.h"
#include <math.h>
#include <algorithm>
#include <memory>
#include <thread>

using namespace check;

static std::string mp3, aac, vorbis, opus_sound, speech;  // the samples
static std::atomic<ULONGLONG> ticks{1000};
static std::mutex waits_lock;
static std::vector<int> waits;                 // ms of each wait before connecting again
static std::atomic<HANDLE> hold_wait{nullptr};  // if set, a wait before connecting again lasts until it is signalled

static bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
static bool has(const Str& text, const Str& part) { return text.find(part) != Str::npos; }

template <class F> static bool until(F&& happened) {  // for what another thread does; long, so no verdict depends on speed
    for (const ULONGLONG end = GetTickCount64() + 20000; GetTickCount64() < end; Sleep(1))
        if (happened()) return true;
    return false;
}

static std::vector<int> taken_waits() {
    std::lock_guard<std::mutex> hold(waits_lock);
    return waits;
}

static void fresh() {  // the rules of an ordinary case: the local server counts as the internet
    std::lock_guard<std::mutex> hold(waits_lock);
    waits.clear();
    hold_wait = nullptr;
}

// ---------------------------------------------------------------- servers

// The whole answer, and the connection stays open until the client closes it
static void give(net::Conn& c, const std::string& headers, const std::string& body) {
    c.send(net::head(headers) + body);
    c.gone();
}

struct Site {
    net::Server server;
    explicit Site(std::function<void(net::Conn&)> script) : server(script) { net_rules.outside = server.port; }
};

// A body with a block of song names every `every` bytes. blocks[i] follows the i-th stretch of sound; after the last, none
static std::string icy(const std::string& sound, size_t every, const std::vector<std::string>& blocks) {
    std::string out;
    size_t block = 0;
    for (size_t at = 0; at < sound.size(); at += every, block++) {
        out += sound.substr(at, every);
        if (sound.size() - at < every) break;
        std::string text = block < blocks.size() ? blocks[block] : std::string();
        text.resize((text.size() + 15) / 16 * 16, '\0');
        out += char(text.size() / 16) + text;
    }
    return out;
}
static std::string title(const std::string& name) { return "StreamTitle='" + name + "';StreamUrl='';"; }

// ---------------------------------------------------------------- listening

struct Heard {
    std::vector<float> sound;
    int rate = 0, channels = 0;
};

// Waits until this many bytes of sound are in, then lets the start time pass and returns the first part
static std::unique_ptr<Raw> start(Radio& radio, size_t bytes) {
    until([&] { return radio_buffered(radio) >= bytes || radio.over(); });
    ticks += 10000;
    std::unique_ptr<Raw> part;
    until([&] { return (part = radio.part()) || radio.over(); });
    return part;
}

// Reads until everything that is in has been played
static Heard play(Raw& part, Radio& radio, int most_reads = 4000) {
    Heard heard;
    heard.rate = part.rate, heard.channels = part.channels;
    float some[1024 * 8];
    for (int i = 0; i < most_reads; i++) {
        const int n = part.read(some, 1024);
        if (!n) break;
        if (n != 1024) {
            CHECK(false, "read() to give all that is asked for, or nothing");
            break;
        }
        heard.sound.insert(heard.sound.end(), some, some + n * part.channels);
        if (radio.state().phase != RadioPhase::Playing) break;  // ran empty, or the end
    }
    return heard;
}

static size_t frames(const Heard& h) { return h.channels ? h.sound.size() / h.channels : 0; }
static double seconds(const Heard& h) { return h.rate ? double(frames(h)) / h.rate : 0; }

// The made tone of the samples: 441.3 Hz at 12000 / 32768, looked at over one second from `from` seconds on
static bool is_tone(const Heard& h, double from = .5, double length = 1) {
    const size_t a = size_t(from * h.rate), b = a + size_t(length * h.rate);
    if (b > frames(h)) return false;
    double squares = 0;
    int crossings = 0;
    for (size_t i = a; i < b; i++) {
        const float v = h.sound[i * h.channels];
        squares += double(v) * v;
        if (i > a && (v >= 0) != (h.sound[(i - 1) * h.channels] >= 0)) crossings++;
    }
    const double rms = sqrt(squares / double(b - a)), hz = crossings / 2.0 / length;
    const bool yes = rms > .22 && rms < .30 && hz > 436 && hz < 447;
    if (!yes) printf("     tone: rms %f, %f Hz\n", rms, hz);
    return yes;
}
// The largest jump between neighbouring samples of the first channel, from `from` seconds on
static float biggest_step(const Heard& h, double from = 0) {
    float most = 0;
    for (size_t i = size_t(from * h.rate) + 1; i < frames(h); i++) most = std::max(most, fabsf(h.sound[i * h.channels] - h.sound[(i - 1) * h.channels]));
    return most;
}

// One answer, played to where it runs out
static Heard listen(const std::string& headers, const std::string& body, size_t sound_bytes, RadioState* state = nullptr) {
    fresh();
    Site station([&](net::Conn& c) { give(c, headers, body); });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    Heard heard;
    if (auto part = start(radio, sound_bytes)) heard = play(*part, radio);
    if (state) *state = radio.state();
    return heard;
}

// ---------------------------------------------------------------- Ogg pages of the test's own

static unsigned crc(const std::string& data) {
    unsigned c = 0;
    for (unsigned char b : data) {
        c ^= unsigned(b) << 24;
        for (int k = 0; k < 8; k++) c = c << 1 ^ (c & 0x80000000u ? 0x04c11db7u : 0);
    }
    return c;
}
static std::string page(int flags, unsigned serial, unsigned sequence, const std::string& packet) {
    std::string lacing(packet.size() / 255, char(255));
    lacing += char(packet.size() % 255);
    std::string out = "OggS" + le(0, 1) + le(flags, 1) + le(0, 4) + le(0, 4) + le(serial, 4) + le(sequence, 4) + le(0, 4) +
                      le(unsigned(lacing.size()), 1) + lacing + packet;
    out.replace(22, 4, le(crc(out), 4));
    return out;
}
static std::vector<std::string> packets_of(const std::string& d) {
    std::vector<std::string> out;
    std::string one;
    for (size_t at = 0; at + 27 <= d.size() && !d.compare(at, 4, "OggS");) {
        const size_t count = static_cast<unsigned char>(d[at + 26]);
        size_t from = at + 27 + count;
        for (size_t i = 0; i < count; i++) {
            const size_t n = static_cast<unsigned char>(d[at + 27 + i]);
            one += d.substr(from, n), from += n;
            if (n < 255) out.push_back(one), one.clear();
        }
        at = from;
    }
    return out;
}
static std::string ogg_of(const std::vector<std::string>& packets, unsigned serial) {  // a page for each packet
    std::string out;
    for (size_t i = 0; i < packets.size(); i++) out += page(i ? 0 : 2, serial, unsigned(i), packets[i]);
    return out;
}
static std::string tags(bool is_vorbis, const std::vector<std::string>& comments) {
    std::string out = std::string(is_vorbis ? "\x03vorbis" : "OpusTags") + le(4, 4) + "test" + le(unsigned(comments.size()), 4);
    for (const std::string& c : comments) out += le(unsigned(c.size()), 4) + c;
    if (is_vorbis) out += '\x01';
    return out;
}
static std::string retagged(const std::string& file, const std::vector<std::string>& comments, unsigned serial) {
    std::vector<std::string> packets = packets_of(file);
    packets[1] = tags(packets[0][0] == 1, comments);
    return ogg_of(packets, serial);
}

// ---------------------------------------------------------------- the formats

static void formats() {
    struct Case { const std::string* body; const char* type; const wchar_t* format; int rate, channels; double seconds; };
    for (const Case& c : {Case{&mp3, "audio/mpeg", L"MP3", 44100, 2, 3}, {&aac, "audio/aacp", L"AAC", 44100, 2, 1.5},
                          {&vorbis, "application/ogg", L"Ogg Vorbis", 44100, 2, 3}, {&opus_sound, "audio/ogg", L"Opus", 48000, 2, 3},
                          {&speech, "audio/ogg", L"Opus", 48000, 1, 3}}) {
        RadioState state;
        // With the right type, a wrong one and none: the content decides
        for (const std::string& type : {std::string("Content-Type: ") + c.type + "\r\n", std::string("Content-Type: text/plain\r\n")}) {
            const Heard h = listen(type + "icy-name: Test FM\r\n", *c.body, c.body->size(), &state);
            CHECK(h.rate == c.rate && h.channels == c.channels, "the stream's own rate and channels");
            CHECK(seconds(h) > c.seconds - .2 && seconds(h) < c.seconds + .25, "all of the sound and no more");
            CHECK(is_tone(h, .3, std::min(1.0, c.seconds - .5)), "the known tone");
            CHECK(state.format == c.format && state.station == L"Test FM", "format and station");
            CHECK(c.format == Str(L"Opus") ? state.kbps == 0 : state.kbps > 20 && state.kbps < 400, "the bit rate of the frames; unknown for Opus");
            CHECK(fabs(state.heard - seconds(h)) < .05, "the time listened to be the sound handed out");
        }
    }
    // Joined in the middle: cut inside a frame or a page
    for (const std::string* body : {&mp3, &aac}) {
        const Heard h = listen("Content-Type: audio/mpeg\r\n", body->substr(1234), body->size() - 1234);
        CHECK(h.rate == 44100 && is_tone(h, .2), "a stream joined inside a frame to play");
    }
    for (const std::string* body : {&vorbis, &opus_sound}) {
        std::vector<std::string> packets = packets_of(*body);
        const std::string whole = ogg_of(packets, 7);
        // The headers, then a tail of the sound that begins inside a page
        size_t headers = 0;
        for (size_t i = 0; i < (body == &vorbis ? 3u : 2u); i++) headers += page(0, 7, 0, packets[i]).size();
        const std::string joined = whole.substr(0, headers) + whole.substr(headers + (whole.size() - headers) / 4 + 11);
        const Heard h = listen("", joined, joined.size());
        CHECK(seconds(h) > 1.5 && seconds(h) < 2.6 && is_tone(h, .2), "Ogg joined inside a page to play from the next one");
    }
}

// ---------------------------------------------------------------- song names between the sound

static void song_blocks() {
    const Heard plain = listen("", opus_sound, opus_sound.size());
    // A block at every place in the sound: every length of stretch up to 40, and some longer ones
    for (size_t every : {1, 2, 3, 5, 7, 11, 13, 16, 17, 23, 31, 40, 255, 256, 1000, 4096, 8192, 16000, 24000}) {
        const std::vector<std::string> blocks = {title("One"), "", "rubbish without a name", "StreamTitle='no end",
                                                 std::string("StreamTitle='\xff\xfe\x01';"), std::string(4080, 'x'), title("Two")};
        const Heard h = listen("icy-metaint: " + std::to_string(every) + "\r\n", icy(opus_sound, every, blocks), opus_sound.size());
        CHECK(h.sound == plain.sound, "the blocks, damaged ones too, to leave the sound exactly as it was");
    }
    // A block that claims more or less than it holds shifts the stream; that must only be survived
    for (int claim : {0, 1, 200, 255}) {
        std::string bad = icy(opus_sound, 2000, {title("One"), title("Two")});
        bad[2000] = char(claim);
        // The answer ends and there is nothing after it, so that the radio comes to an end whatever it made of this
        fresh();
        Site once([&](net::Conn& c) {
            if (c.index) c.send(net::answer("404 Gone", ""));
            else c.send(net::head("icy-metaint: 2000\r\n") + bad);
        });
        Radio radio(nullptr, once.server.url(), Home::Refuse);
        float some[2048];
        std::unique_ptr<Raw> part;
        CHECK(until([&] {
                  ticks += 10000;
                  if (!part) part = radio.part();
                  else if (!part->read(some, 1024)) part.reset();
                  return radio.over();
              }),
              "a false length to be survived, without a hang");
    }

    // A name appears when its place is reached, not when it arrives
    fresh();
    const size_t every = mp3.size() / 3;
    Site station([&](net::Conn& c) { give(c, "icy-metaint: " + std::to_string(every) + "\r\n", icy(mp3, every, {title("Second"), title("Third")})); });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    auto part = start(radio, mp3.size());
    CHECK(part && radio.state().song.empty(), "no name before its place");
    if (!part) return;
    float some[2048];
    double second = -1, third = -1;
    for (int i = 0; i < 200; i++) {
        part->read(some, 1024);
        const RadioState s = radio.state();
        if (second < 0 && s.song == L"Second") second = s.heard;
        if (third < 0 && s.song == L"Third") third = s.heard;
    }
    CHECK(second > .8 && second < 1.2 && third > 1.8 && third < 2.2, "each name a third of the way further on");

    // The text: UTF-8, else the Windows code page; nothing that reorders or controls; at most 200 characters
    auto named = [&](const std::string& text) {
        RadioState state;
        listen("icy-metaint: 100\r\n", icy(mp3.substr(0, 20000), 100, {title(text)}), 20000, &state);
        return state.song;
    };
    CHECK(named("Caf\xc3\xa9 - It's 'here'") == L"Caf\x00e9 - It's 'here'", "UTF-8 and quotes inside a name");
    wchar_t ansi[8] = {};
    MultiByteToWideChar(CP_ACP, 0, "Caf\xe9", -1, ansi, 8);
    CHECK(named("Caf\xe9") == ansi, "a name that is not UTF-8 read in the Windows code page");
    CHECK(named("a\x01\tb\xe2\x80\xae" "c\xe2\x81\xa6" "d\xef\xbb\xbf\x7f") == L"abcd", "control and direction characters removed");
    CHECK(named(std::string(1000, 'n')) == Str(200, L'n'), "a name cut at 200 characters");
}

static void ogg_names() {
    for (const std::string* body : {&vorbis, &opus_sound}) {
        const std::string one = retagged(*body, {"ARTIST=A", "title=First"}, 11), two = retagged(*body, {"TITLE=Second"}, 12);
        const std::string both = one + two;
        fresh();
        Site station([&](net::Conn& c) { give(c, "", both); });
        Radio radio(nullptr, station.server.url(), Home::Refuse);
        auto part = start(radio, both.size());
        CHECK(bool(part), "a part");
        if (!part) continue;
        CHECK(radio.state().song == L"A - First", "artist and title from the comments");
        const Heard h = play(*part, radio);
        CHECK(radio.state().song == L"Second", "the name of the stream that followed");
        CHECK(seconds(h) > 5.8 && seconds(h) < 6.2, "both streams, without a new part");
        int silent = 0, longest = 0;
        for (size_t i = h.rate / 10; i + h.rate / 10 < frames(h); i++) {
            silent = fabsf(h.sound[i * h.channels]) < .002f ? silent + 1 : 0;
            longest = std::max(longest, silent);
        }
        CHECK(longest < h.rate / 500, "no gap between them");
    }
    // Hostile lengths in the comments
    std::vector<std::string> packets = packets_of(vorbis);
    for (const std::string& comments : {std::string("\x03vorbis\xff\xff\xff\xff", 11), "\x03vorbis" + le(0, 4) + le(0xffffffff, 4),
                                        "\x03vorbis" + le(0, 4) + le(1, 4) + le(0xfffffff0, 4) + "TITLE=x", std::string("\x03vorbis"),
                                        tags(true, {"TITLE=" + std::string(200000, 'p')})}) {
        std::vector<std::string> bad = packets;
        bad[1] = comments;
        std::string body = page(2, 5, 0, bad[0]);
        unsigned sequence = 1;
        if (bad[1].size() < 60000) body += page(0, 5, sequence++, bad[1]);
        else {  // over several pages
            for (size_t at = 0; at < bad[1].size(); at += 255 * 255, sequence++) {
                const std::string part = bad[1].substr(at, 255 * 255);
                const bool last = at + part.size() == bad[1].size();
                std::string lacing(part.size() / 255, char(255));
                if (last) lacing += char(part.size() % 255);
                std::string p = "OggS" + le(0, 1) + le(at ? 1 : 0, 1) + le(0, 4) + le(0, 4) + le(5, 4) + le(sequence, 4) +
                                le(0, 4) + le(unsigned(lacing.size()), 1) + lacing + part;
                p.replace(22, 4, le(crc(p), 4));
                body += p;
            }
        }
        for (size_t i = 2; i < bad.size(); i++) body += page(0, 5, sequence++, bad[i]);
        const Heard h = listen("", body, body.size());
        CHECK(seconds(h) > 2.8 && is_tone(h), "the sound whatever the comments claim");
    }
}

// A new format starts a new part
static void format_change() {
    fresh();
    const std::string both = retagged(vorbis, {}, 21) + retagged(speech, {}, 22);
    Site station([&](net::Conn& c) { give(c, "", both); });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    auto part = start(radio, both.size());
    CHECK(part && part->rate == 44100 && part->channels == 2, "the first stream's format");
    if (!part) return;
    const Heard first = play(*part, radio);
    float some[2048];
    CHECK(seconds(first) > 2.8 && seconds(first) < 3.2 && part->read(some, 1024) == 0, "read() to give 0 where the format changes");
    CHECK(!radio.over(), "that not to be the end");
    auto next = radio.part();
    CHECK(next && next->rate == 48000 && next->channels == 1, "a part in the new format");
    if (!next) return;
    const Heard second = play(*next, radio);
    CHECK(seconds(second) > 2.8 && is_tone(second), "the second stream's sound");
}

// ---------------------------------------------------------------- stalls, drops and giving up

static void stall() {
    fresh();
    const size_t half = mp3.size() / 2;
    Site station([&](net::Conn& c) {
        c.send(net::head() + mp3.substr(0, half));
        if (c.wait()) c.send(mp3.substr(half));
        c.gone();
    });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    CHECK(until([&] { return radio_buffered(radio) == half; }), "the first half to arrive");
    CHECK(!radio.part() && radio.state().phase == RadioPhase::Filling, "no start with half of the three seconds");
    ticks += 9999;
    CHECK(!radio.part(), "no start just before ten seconds");
    ticks += 1;
    auto part = radio.part();
    CHECK(bool(part), "a start with what is there after ten seconds");
    if (!part) return;
    const Heard first = play(*part, radio);
    CHECK(seconds(first) > 1.3 && radio.state().phase == RadioPhase::Filling, "silence and filling when it runs empty");
    // From .2 s on: the decoder itself starts abruptly, two frames into a stream
    CHECK(biggest_step(first, .2) < .05f, "no click into the silence");
    float some[2048];
    bool silent = part->read(some, 1024) == 1024;
    for (float v : some) silent = silent && v == 0;
    CHECK(silent, "full reads of silence while nothing comes");
    station.server.go();
    CHECK(until([&] { return radio_buffered(radio) >= mp3.size() - half - 4096; }), "the rest to arrive");
    part->read(some, 1024);
    CHECK(radio.state().phase == RadioPhase::Filling, "the refill to need more than what is there");
    ticks += 10000;
    Heard second = play(*part, radio);
    CHECK(seconds(second) > 1.3 && is_tone(second, .1), "playing again after the refill");
    CHECK(biggest_step(second) < .05f, "no click out of the silence");
    CHECK(station.server.count() == 1, "a stall on one connection to be no reason for another");
}

static void drop() {
    fresh();
    HANDLE go_on = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    hold_wait = go_on;
    Site station([&](net::Conn& c) {
        if (c.index == 0) {
            c.send(net::head("icy-name: One\r\n") + mp3);
            if (c.wait()) c.drop();
        } else give(c, "icy-name: Two\r\n", opus_sound);
    });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    auto part = start(radio, mp3.size());
    CHECK(bool(part), "a part");
    if (!part) return;
    const Heard first = play(*part, radio);
    station.server.go();
    CHECK(until([&] { return radio.state().phase == RadioPhase::Reconnecting; }), "Reconnecting after a lost connection");
    CHECK(has(radio.state().problem, L"lost") && !radio.over() && taken_waits() == std::vector<int>{1000}, "one second's wait first");
    float some[2048];
    CHECK(part->read(some, 1024) == 1024, "silence meanwhile, not an end");
    SetEvent(go_on);
    CHECK(until([&] { return radio_buffered(radio) >= opus_sound.size(); }), "the next connection's sound");
    ticks += 10000;
    int n = 1024;
    for (int i = 0; i < 20 && n; i++) n = part->read(some, 1024);
    CHECK(!n, "read() to give 0 where the new connection has another rate");
    auto next = radio.part();
    CHECK(next && next->rate == 48000, "a new part");
    if (next) CHECK(is_tone(play(*next, radio)), "the new connection's sound");
    CHECK(radio.state().station == L"Two" && radio.state().format == L"Opus" && radio.state().problem.empty(), "the new station data");
    CloseHandle(go_on);
}

static void gives_up() {
    fresh();
    Site station([](net::Conn& c) { c.send(net::answer("503 Busy", "")); });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    CHECK(until([&] { return radio.over(); }), "an end to the trying");
    CHECK(station.server.count() == 9, "the first try and eight more");
    CHECK(taken_waits() == std::vector<int>({1000, 2000, 4000, 8000, 16000, 30000, 30000, 30000}), "the waits of 1 to 30 s");
    const RadioState s = radio.state();
    CHECK(s.phase == RadioPhase::Failed && has(s.problem, L"503") && !s.home && !radio.part(), "Failed, with the reason");
    CHECK(until([] { return radio_threads() == 0; }), "the thread to end");
}

// A minute of good sound starts the waits afresh; less does not
static void count_reset() {
    for (const int repeats : {25, 15}) {  // 75 s and 45 s
        fresh();
        std::string body;
        for (int i = 0; i < repeats; i++) body += mp3;
        Site station([&](net::Conn& c) {
            if (c.index == 3) {
                c.send(net::head() + body);
                if (c.wait()) c.drop();
            } else c.send(net::answer(c.index < 6 ? "503 Busy" : "404 Gone", ""));
        });
        Radio radio(nullptr, station.server.url(), Home::Refuse);
        auto part = start(radio, mp3.size() * 3);
        CHECK(bool(part), "a part");
        if (!part) continue;
        until([&] { return radio_buffered(radio) >= std::min<size_t>(body.size(), 500000); });
        float some[2048];
        const double want = repeats * 3 - 1;
        for (int i = 0; i < 200000 && radio.state().heard < want; i++) {
            part->read(some, 1024);
            ticks += 23;
        }
        station.server.go();
        CHECK(until([&] { return station.server.count() == 7 && radio_threads() == 0; }), "the tries to end at the refusal");
        const std::vector<int> w = taken_waits();
        const std::vector<int> want_waits = repeats == 25 ? std::vector<int>{1000, 2000, 4000, 1000, 2000, 4000}
                                                          : std::vector<int>{1000, 2000, 4000, 8000, 16000, 30000};
        CHECK(w == want_waits, repeats == 25 ? "the waits to start again after a minute" : "the waits to go on after less than a minute");
    }
}

// What is refused, with one line each, and never tried again
static void refused() {
    const std::string flac = page(2, 1, 0, std::string("\x7f" "FLAC\x01\x00\x00\x01" "fLaC", 13) + std::string(40, 'x'));
    const std::string theora = page(2, 1, 0, std::string("\x80theora", 7) + std::string(40, 'x'));
    std::string noise(20000, 0);
    for (size_t i = 0; i < noise.size(); i++) noise[i] = char((i * 7919 + i / 251) % 251);
    struct Case { std::string answer; const wchar_t* says; };
    for (const Case& c : {Case{net::answer("404 Not Found", ""), L"404"},
                          {net::answer("401 Unauthorized", ""), L"password"},
                          {net::head("Content-Type: text/html\r\n") + "<!DOCTYPE html><title>x</title>", L"web page"},
                          {net::head("Content-Type: video/mp4\r\n") + std::string("\0\0\0\x20" "ftypisom", 12) + noise, L"video"},
                          {net::head("Content-Type: video/ogg\r\n") + theora, L"video"},
                          {net::head("Content-Type: application/ogg\r\n") + flac, L"FLAC"},
                          {net::head("Content-Type: application/vnd.apple.mpegurl\r\n") + "#EXTM3U\n#EXT-X-TARGETDURATION:6\nhttp://127.0.0.1:1/a.ts\n", L"HLS"},
                          {net::head("Content-Type: audio/x-mpegurl\r\n") + "#EXTM3U\nrelative.mp3\n", L"names no station"},
                          {net::head("Content-Type: audio/mpeg\r\n") + noise.substr(0, 1000), L"cannot play"},
                          {net::head("Content-Type: application/octet-stream\r\n") + noise, L"cannot play"}}) {
        fresh();
        Site station([&](net::Conn& s) { s.send(c.answer); });
        Radio radio(nullptr, station.server.url(), Home::Refuse);
        CHECK(until([&] { return radio.over(); }), "a refusal");
        const RadioState s = radio.state();
        CHECK(has(s.problem, c.says), "the reason named");
        if (!has(s.problem, c.says)) printf("     said: %ls\n", s.problem.c_str());
        CHECK(station.server.count() == 1 && taken_waits().empty() && !s.home, "no second try");
    }
    fresh();
    Radio bad(nullptr, L"ftp://127.0.0.1/x", Home::Allow);
    CHECK(until([&] { return bad.over(); }) && !bad.state().problem.empty() && taken_waits().empty(), "an address of another kind refused");
}

// ---------------------------------------------------------------- the home network

static void home() {
    fresh();
    net::Server server([&](net::Conn& c) {
        if (has(c.request, "GET /list"))
            c.send(net::answer("200 OK", "[playlist]\nFile1=http://127.0.0.1:" + std::to_string(net_rules.outside ? net_rules.outside : 1) + "/never\n"
                                         "File2=http://127.0.0.1:1/never\n", "Content-Type: audio/x-scpls\r\n"));
        else give(c, "", mp3);
    });
    net_rules.outside = 0;  // 127.0.0.1 is what it is: in the home network
    {
        Radio radio(nullptr, server.url(), Home::Refuse);
        CHECK(until([&] { return radio.over(); }), "a refusal");
        CHECK(radio.state().home && server.count() == 0 && taken_waits().empty(), "home named, nothing contacted");
    }
    {
        Radio radio(nullptr, server.url(), Home::Allow);
        CHECK(start(radio, mp3.size()) != nullptr && server.count() == 1, "an address that was typed to be opened");
    }
    // A playlist that was typed and allowed does not carry that to what it names, even on its own server
    net::Server typed([&](net::Conn& c) {
        if (has(c.request, "GET /list")) {
            const std::string self = "#EXTM3U\nhttp://127.0.0.1:" + std::to_string(typed.port) + "/stream\nhttp://localhost:" + std::to_string(typed.port) + "/stream\n";
            c.send(net::answer("200 OK", self, "Content-Type: audio/x-mpegurl\r\n"));
        } else give(c, "", mp3);
    });
    Radio radio(nullptr, typed.url(L"/list"), Home::Allow);
    CHECK(until([&] { return radio.over(); }), "the playlist's addresses refused");
    CHECK(typed.count() == 1, "only the playlist itself fetched");
    CHECK(has(radio.state().problem, L"home network") && !radio.state().home && taken_waits().empty(), "said, but `home` is for the given address only");
}

// ---------------------------------------------------------------- unencrypted stations

// No TLS here: with net_rules.as_https a port's addresses count as https, for net.cpp's redirects and for the radio's lists
static void unencrypted() {
    std::atomic<int> plain_port{0}, safe_port{0};
    net::Server plain([&](net::Conn& c) { give(c, "", mp3); });
    plain_port = plain.port;
    net::Server safe([&](net::Conn& c) {
        auto to = [](int port, const char* path) { return "http://127.0.0.1:" + std::to_string(port) + path; };
        auto list = [&](const std::string& address) { c.send(net::answer("200 OK", address + "\n", "Content-Type: audio/x-mpegurl\r\n")); };
        if (has(c.request, "GET /to-plain ")) list(to(plain_port, "/"));
        else if (has(c.request, "GET /to-safe ")) list(to(safe_port, "/stream"));
        else if (has(c.request, "GET /moved ")) c.send(net::answer("302 Found", "", "Location: " + to(plain_port, "/") + "\r\n"));
        else give(c, "", mp3);
    });
    safe_port = safe.port;
    struct Case { const wchar_t* path; bool from_safe, downgraded; const char* what; };
    for (const Case& c : {Case{L"/to-plain", true, true, "a list fetched safely that names a plain stream to be reported"},
                          {L"/to-safe", true, false, "a list and a stream that are both safe not to be"},
                          {L"/stream", true, false, "a safe station not to be"},
                          {L"/moved", true, true, "a redirect from safe to plain to be reported"},
                          {L"/to-plain", false, false, "a plain list naming a plain stream not to be"}}) {
        fresh();
        // The given address may be at home (Allow); what a list or a redirect names must count as the internet
        net_rules.outside = wcscmp(c.path, L"/to-safe") ? plain.port : safe.port;
        net_rules.as_https = c.from_safe ? safe.port : 0;
        Radio radio(nullptr, safe.url(c.path), Home::Allow);
        CHECK(start(radio, mp3.size()) != nullptr, "the station to play");
        CHECK(radio.state().downgraded == c.downgraded, c.what);
    }
    net_rules.as_https = 0;
}

// ---------------------------------------------------------------- playlists

static void playlists() {
    fresh();
    std::atomic<int> port{0};
    Site station([&](net::Conn& c) {
        const std::string base = "http://127.0.0.1:" + std::to_string(port) + "/";
        auto m3u = [&](const std::string& names) {
            std::string out = "#EXTM3U\n";
            for (size_t at = 0, end; at < names.size(); at = end + 1) {
                end = std::min(names.find(' ', at), names.size());
                out += base + names.substr(at, end - at) + "\n";
            }
            c.send(net::answer("200 OK", out, "Content-Type: audio/x-mpegurl\r\n"));
        };
        if (has(c.request, "GET /pls ")) c.send(net::answer("200 OK", "[playlist]\nFile1=" + base + "gone\nFile2=" + base + "stream\n", "Content-Type: audio/x-scpls\r\n"));
        else if (has(c.request, "GET /one ")) m3u("two");
        else if (has(c.request, "GET /two ")) m3u("three");
        else if (has(c.request, "GET /three ")) m3u("stream");
        else if (has(c.request, "GET /zero ")) m3u("one");
        else if (has(c.request, "GET /loop ")) m3u("back loop");
        else if (has(c.request, "GET /back ")) m3u("loop back");
        else if (has(c.request, "GET /many ")) {
            m3u("m1 m2 m3 m4 m5");
        } else if (has(c.request, "GET /m")) {
            const std::string name = c.request.substr(5, c.request.find(' ', 5) - 5);
            m3u(name + "a " + name + "b many");
        }
        else if (has(c.request, "GET /untyped ")) c.send(net::head("Content-Type: text/plain\r\n") + base + "stream\r\n");
        else if (has(c.request, "GET /stream ")) give(c, "", mp3);
        else c.send(net::answer("404 Not Found", ""));
    });
    port = station.server.port;
    for (const wchar_t* path : {L"/pls", L"/one", L"/untyped"}) {
        Radio radio(nullptr, station.server.url(path), Home::Refuse);
        auto part = start(radio, mp3.size());
        CHECK(part && is_tone(play(*part, radio)), "a playlist, three deep too, to lead to its stream");
    }
    struct Case { const wchar_t* path; int most; const wchar_t* says; };
    for (const Case& c : {Case{L"/zero", 4, L"too many further"}, {L"/loop", 3, L""}, {L"/many", 13, L""}}) {
        const int before = station.server.count();
        Radio radio(nullptr, station.server.url(c.path), Home::Refuse);
        CHECK(until([&] { return radio.over() || !taken_waits().empty(); }), "an end to going through playlists");
        const int asked = station.server.count() - before;
        CHECK(asked <= c.most, "a limit on the requests");
        if (asked > c.most) printf("     %ls: %d requests\n", c.path, asked);
        CHECK(has(radio.state().problem, c.says), "the reason");
    }
}

// ---------------------------------------------------------------- long runs, silence and the end

static void long_run() {
    fresh();
    const long long month = 30 * 86400ll;
    radio_rules.bytes = month * 16000, radio_rules.heard = double(month);
    std::atomic<bool> enough{false};
    Site station([&](net::Conn& c) {
        c.send(net::head());
        const std::string one = retagged(vorbis, {}, 31);
        while (!enough && c.send(one)) {}
        c.gone();
    });
    {
        Radio radio(nullptr, station.server.url(), Home::Refuse);
        radio_rules.bytes = 0, radio_rules.heard = 0;
        auto part = start(radio, 100000);
        CHECK(bool(part), "a part after thirty days' counting");
        if (!part) return;
        float some[2048];
        bool always = true;
        for (const ULONGLONG end = GetTickCount64() + 60000; GetTickCount64() < end && radio.state().heard < month + 3600;) {
            if (radio_buffered(radio) < 64 * 1024) Sleep(1);  // reading is faster than the server sends: wait for it
            for (int k = 0; k < 64; k++) always = part->read(some, 1024) == 1024 && always, ticks += 23;
        }
        const RadioState s = radio.state();
        CHECK(always && s.heard >= month + 3600 && s.phase != RadioPhase::Failed, "an hour of sound, every read full");
        CHECK(radio_buffered(radio) <= 512 * 1024 && station.server.count() == 1, "one connection, held back by a full ring");
        enough = true;
    }
}

static void silence_and_end() {
    fresh();
    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    auto messages = [&] {
        MSG m;
        int n = 0;
        while (PeekMessageW(&m, window, WM_RADIO, WM_RADIO, PM_REMOVE)) n++;
        return n;
    };
    net::Server nothing([](net::Conn& c) { c.gone(); }), headers([](net::Conn& c) { give(c, "", ""); }),
        sound([](net::Conn& c) { give(c, "", mp3); });
    for (net::Server* server : {&nothing, &headers}) {
        net_rules.outside = server->port;
        auto radio = std::make_unique<Radio>(window, server->url(), Home::Refuse);
        CHECK(until([&] { return server->count() == 1 && (server == &nothing || radio->state().phase == RadioPhase::Filling); }), "connected");
        ticks += 100000;
        CHECK(!radio->part() && !radio->over(), "no part and no waiting with a server that sends nothing");
        CHECK(radio->state().phase == (server == &nothing ? RadioPhase::Connecting : RadioPhase::Filling), "the phase");
        radio.reset();
        messages();
        CHECK(until([] { return radio_threads() == 0; }), "the thread to end once the radio is gone");
        CHECK(until([&] { return server->left == 1; }), "the connection to be closed");
        CHECK(messages() == 0, "no message once the radio is gone");
    }
    net_rules.outside = sound.port;
    auto radio = std::make_unique<Radio>(window, sound.url(), Home::Refuse);
    auto part = start(*radio, mp3.size());
    CHECK(part && messages() > 0, "messages while it lives");
    radio.reset();
    messages();
    if (part) {
        float some[2048];
        for (int i = 0; i < 300 && part->read(some, 1024); i++) {}
        CHECK(part->read(some, 1024) == 0, "a part that outlives its radio to come to an end");
    }
    CHECK(until([] { return radio_threads() == 0; }) && messages() == 0, "silent afterwards");
    DestroyWindow(window);
}

// ---------------------------------------------------------------- damage

static void damaged() {
    unsigned seed = 3;
    auto luck = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
    double most = 0;
    for (const std::string* body : {&mp3, &aac, &vorbis, &opus_sound}) {
        for (int i = 0; i < 24; i++) {
            std::string bad = *body;
            const size_t reach = i % 2 ? bad.size() : std::min<size_t>(bad.size(), 400);
            for (int k = 0; k < 1 + i % 12 * 3; k++) bad[luck() % reach] = char(k % 3 ? luck() : 0xff);
            fresh();
            net::Server server([&](net::Conn& c) { c.send(net::head() + bad); });
            net_rules.outside = server.port;
            hold_wait = CreateEventW(nullptr, TRUE, FALSE, nullptr);
            HANDLE event = hold_wait;
            {
                Radio radio(nullptr, server.url(), Home::Refuse);
                until([&] { return radio.over() || !taken_waits().empty(); });
                ticks += 10000;
                if (auto part = radio.part()) most = std::max(most, seconds(play(*part, radio, 600)));
            }
            SetEvent(event);
            until([] { return radio_threads() == 0; });
            CloseHandle(event);
        }
    }
    CHECK(most < 8, "damaged streams to be survived, without endless sound");

    // Vorbis setup headers, which stb_vorbis cannot be trusted with. Straight to the check and to stb_vorbis, as the radio
    // hands them on: a radio itself sets up only a few decoders before it gives up
    const std::vector<std::string> packets = packets_of(vorbis);
    auto bytes = [](const std::string& text) { return std::vector<Byte>(text.begin(), text.end()); };
    std::vector<long long> arena(ARENA / sizeof(long long));
    int opened = 0;
    std::string hostile;
    for (int i = 0; i < 1500; i++) {
        std::string bad = packets[2];
        const size_t reach = i % 3 ? bad.size() : 60;
        for (int k = 0; k < 1 + i % 5; k++) bad[7 + luck() % (reach - 7)] ^= char(1 << luck() % 8);
        if (i < 3) hostile += ogg_of({packets[0], tags(true, {}), bad, packets[3], packets[4], packets[5]}, 100 + i);
        if (!safe_setup(reinterpret_cast<const Byte*>(bad.data()), bad.size(), 2)) continue;
        std::vector<Byte> pages;
        paged(pages, 2, bytes(packets[0]));
        paged(pages, 0, bytes(tags(true, {})));
        paged(pages, 0, bytes(bad));
        arena.assign(arena.size(), 0);
        int hz = 0, c = 0;
        void* v = vorbis_open(pages.data(), int(pages.size()), reinterpret_cast<char*>(arena.data()), ARENA, &hz, &c);
        if (!v) continue;
        opened++;
        for (size_t j = 3; j < 6; j++) {
            pages.clear();
            paged(pages, 0, bytes(packets[j]));
            float** pcm = nullptr;
            int got = 0;
            vorbis_frame(v, pages.data(), int(pages.size()), &pcm, &got);
        }
    }
    CHECK(opened > 100, "hostile headers that reach stb_vorbis to be survived");
    const std::string body = hostile + retagged(vorbis, {}, 200);
    RadioState state;
    const Heard h = listen("", body, body.size(), &state);
    CHECK(seconds(h) > 2, "a good stream to play after hostile ones");
    if (!(seconds(h) > 2)) printf("     %zu bytes, %d Hz, %.2f s, %ls\n", body.size(), h.rate, seconds(h), state.problem.c_str());
}

// ---------------------------------------------------------------- Vorbis headers that stb_vorbis must never see

struct BitWriter {
    std::string out;
    size_t at = 0;
    void put(unsigned value, int n) {
        for (int i = 0; i < n; i++, at++) {
            if (at % 8 == 0) out += '\0';
            out.back() = char(out.back() | (value >> i & 1) << at % 8);
        }
    }
};

// The smallest setup header there is, for two channels, with one thing wrong if asked
static std::string setup(unsigned dims = 1, bool empty_book = false, unsigned submaps = 1, unsigned entries = 2, unsigned books = 1,
                         unsigned modes = 1) {
    BitWriter b;
    b.put(books - 1, 8);
    for (unsigned book = 0; book < books; book++) {
        b.put(0x564342, 24), b.put(dims, 16), b.put(entries, 24);
        if (entries > 2) {  // all of one length, said in one go
            b.put(1, 1);
            b.put(bits_of(entries - 1) - 1, 5), b.put(entries, bits_of(entries));
        } else {
            b.put(0, 1), b.put(empty_book, 1);
            for (unsigned i = 0; i < entries; i++) {
                if (empty_book) b.put(0, 1);
                else b.put(0, 5);
            }
        }
        if (book + 1 < books) b.put(0, 4);
    }
    b.put(0, 4);                           // no values
    b.put(0, 6), b.put(0, 16);             // times
    b.put(0, 6), b.put(1, 16), b.put(0, 5), b.put(0, 2), b.put(8, 4);  // a floor without partitions
    b.put(0, 6), b.put(0, 16), b.put(0, 24), b.put(0, 24), b.put(0, 24), b.put(0, 6), b.put(0, 8), b.put(0, 3), b.put(0, 1);
    b.put(0, 6), b.put(0, 16), b.put(1, 1), b.put(submaps - 1, 4), b.put(0, 1), b.put(0, 2);
    if (submaps > 1) b.put(0, 4), b.put(0, 4);
    for (unsigned i = 0; i < submaps; i++) b.put(0, 24);
    b.put(modes - 1, 6);
    for (unsigned i = 0; i < modes; i++) b.put(0, 41);
    b.put(1, 1);  // framing
    return "\x05vorbis" + b.out;
}

static bool passes(const std::string& header) { return safe_setup(reinterpret_cast<const Byte*>(header.data()), header.size(), 2); }

static void vorbis_headers() {
    CHECK(passes(packets_of(vorbis)[2]), "a real setup header to pass");
    CHECK(passes(setup()) && passes(setup(1, false, 15)), "a plain header, with up to 15 submaps, to pass");
    CHECK(!passes(setup(1, false, 16)), "16 submaps refused: stb_vorbis has room for 15");
    CHECK(!passes(setup(1, true)), "an empty codebook refused");
    CHECK(!passes(setup(0)) && !passes(setup(65535)) && !passes(setup(1, false, 1, 0xffffff)), "codebook sizes that could wrap refused");
    // Real libvorbis encoders write at most 6,561 entries in a book and 11,813 in all
    CHECK(passes(setup(1, false, 1, 8192)) && passes(setup(1, false, 1, 8192, 4)), "books as large as any encoder writes, and more");
    CHECK(!passes(setup(1, false, 1, 8193)), "a book of more than 8,192 entries refused");
    CHECK(!passes(setup(1, false, 1, 8192, 5)), "more than 32,768 entries in all refused");
    const std::string good = setup();
    // The modes at the end are left to stb_vorbis
    for (size_t n = 0; n + 8 < good.size(); n++) CHECK(!passes(good.substr(0, n)), "a cut header refused");
}

// ---------------------------------------------------------------- what a hostile station costs

// Takes parts and reads until the radio gives up or has taken everything out of the ring, or `calls` are used up
static int worst_builds;  // most decoders built in one call
static void drive(Radio& radio, int calls = 3000) {
    std::unique_ptr<Raw> part;
    float some[1024 * 8];
    for (int i = 0; i < calls && !radio.over(); i++) {
        const int before = radio_builds();
        const bool was = bool(part);
        if (!part) part = radio.part();
        else if (!part->read(some, 1024)) part.reset();
        worst_builds = std::max(worst_builds, radio_builds() - before);
        // Nothing in the ring and nothing set up: the decoder has nothing left to go through
        if (!was && !part && !radio_buffered(radio) && radio_builds() == before && i > 100) break;
        ticks += 23;
    }
}

struct Cost { int builds, worst; bool failed; double heard; Str problem; };
static Cost cost(const std::string& body) {
    fresh();
    Site station([&](net::Conn& c) { give(c, "", body); });
    Radio radio(nullptr, station.server.url(), Home::Refuse);
    until([&] { return radio_buffered(radio) >= body.size(); });
    ticks += 10000;
    const int before = radio_builds();
    worst_builds = 0;
    drive(radio);
    const RadioState s = radio.state();
    return {radio_builds() - before, worst_builds, radio.over(), s.heard, s.problem};
}

static void decoder_builds() {
    // AAC whose sample rate, as its headers say it, changes every third frame
    std::string hostile_aac;
    for (int round = 0, frame = 0; round < 4; round++)
        for (size_t at = 0; at + 7 <= aac.size() && adts_size(reinterpret_cast<const Byte*>(&aac[at]));) {
            const int size = adts_size(reinterpret_cast<const Byte*>(&aac[at]));
            std::string one = aac.substr(at, size);
            one[2] = char((one[2] & ~0x3c) | ((frame++ / 3 % 2 ? 3 : 4) << 2));
            hostile_aac += one, at += size;
        }
    // Vorbis and Opus streams that stop after their headers, over and over
    const std::vector<std::string> v = packets_of(vorbis), o = packets_of(opus_sound);
    std::string hostile_vorbis, hostile_opus;
    for (unsigned i = 0; i < 40; i++) {
        hostile_vorbis += ogg_of({v[0], v[1], v[2]}, 1000 + i);
        hostile_opus += ogg_of({o[0], o[1]}, 1000 + i);
    }
    struct Case { const std::string* body; const char* name; };
    for (const Case& c : {Case{&hostile_aac, "AAC"}, {&hostile_vorbis, "Vorbis"}, {&hostile_opus, "Opus"}}) {
        const Cost got = cost(*c.body);
        printf("     %s: %d decoders, at most %d in one call, %.2f s heard\n", c.name, got.builds, got.worst, got.heard);
        CHECK(got.builds <= 11 + got.heard / 2, "10 decoders at once, then one for each 2 s heard");
        CHECK(got.failed && has(got.problem, L"cannot be decoded"), "and then an end, with the reason");
        CHECK(got.worst <= 2, "at most two in one call, so that Stop is heard between them");
    }
    // A station with a new stream for every song of 3 s is never stopped for it
    std::string songs;
    for (unsigned i = 0; i < 15; i++) songs += retagged(vorbis, {}, 2000 + i);
    const Cost got = cost(songs);
    CHECK(got.builds == 15 && got.heard > 44 && !got.failed, "15 songs, 15 decoders, all heard");
    // A stray byte now and then loses the place but not the format: the decoder stays
    std::string plain, stray;
    for (int round = 0, frame = 0; round < 10; round++)
        for (size_t at = 0; at + 7 <= aac.size() && adts_size(reinterpret_cast<const Byte*>(&aac[at]));) {
            const int size = adts_size(reinterpret_cast<const Byte*>(&aac[at]));
            plain += aac.substr(at, size), stray += aac.substr(at, size), at += size;
            if (++frame % 4 == 0) stray += 'x';
        }
    const Cost whole = cost(plain), broken = cost(stray);
    printf("     AAC with stray bytes: %d decoders, %.2f s heard of %.2f\n", broken.builds, broken.heard, whole.heard);
    CHECK(whole.builds == 1 && broken.builds == 1 && !broken.failed && broken.heard > whole.heard * .9, "one decoder for one format");
}

// A refused Vorbis stream counts as much sound, so that the reason is said after a few, not after minutes
static void cannot_decode() {
    const std::vector<std::string> v = packets_of(vorbis);
    std::string body;
    for (unsigned i = 0; i < 6; i++) body += ogg_of({v[0], v[1], setup(1, false, 16), v[3], v[4]}, 3000 + i);
    const Cost got = cost(body);
    CHECK(got.failed && has(got.problem, L"cannot be decoded"), "six refused streams to be enough to give up, with the reason");

    // One is enough, after a little more of it. And no one call goes through all of that
    std::string one = ogg_of({v[0], v[1], setup(1, false, 16)}, 3100);
    for (unsigned i = 3; one.size() < 400000; i++) one += page(0, 3100, i, v[3 + i % (v.size() - 3)]);
    fresh();
    {
        Site station([&](net::Conn& c) { give(c, "", one); });
        Radio radio(nullptr, station.server.url(), Home::Refuse);
        until([&] { return radio_buffered(radio) >= one.size(); });
        ticks += 10000;
        auto part = radio.part();
        CHECK(!part && !radio.over() && radio_buffered(radio) + 150000 >= one.size(), "back after a part of the silent bytes");
    }
    const Cost single = cost(one);
    CHECK(single.failed && has(single.problem, L"cannot be decoded"), "one refused stream to be enough, with the reason");
}

// A packet that stb_vorbis cannot decode costs that packet, not the rest of the stream
static void bad_packet() {
    std::vector<std::string> packets = packets_of(vorbis);
    std::string id = packets[0];
    id[28] = char(0xdd);
    std::string body = ogg_of({id, packets[1], setup(1, false, 1, 2, 1, 3)}, 3200);
    for (unsigned i = 0; i < 200; i++) body += page(0, 3200, 3 + i, std::string(40, i == 50 ? char(0xfe) : '\0'));
    const Heard h = listen("", body, body.size());
    printf("     %.2f s heard around one bad packet\n", seconds(h));
    CHECK(seconds(h) > 15, "sound again after a bad packet");
}

// The next stream is taken although the one before it never got as far as sound
static void cut_headers() {
    const std::vector<std::string> v = packets_of(vorbis);
    const std::string body = ogg_of({v[0], v[1]}, 1) + retagged(speech, {}, 2);
    RadioState state;
    const Heard h = listen("", body, body.size(), &state);
    CHECK(h.rate == 48000 && seconds(h) > 2.8 && is_tone(h), "a new stream after one that stopped in its headers");
}

// ---------------------------------------------------------------- a file, the window and the playlist's connection

static void file_ends() {
    fresh();
    Site file([&](net::Conn& c) { c.send(net::answer("200 OK", mp3, "Content-Type: audio/mpeg\r\n")); });
    Radio radio(nullptr, file.server.url(), Home::Refuse);
    until([&] { return radio_buffered(radio) >= mp3.size(); });
    ticks += 10000;
    auto part = radio.part();
    CHECK(bool(part), "a part");
    if (!part) return;
    float some[2048];
    double length = 0;
    for (int i = 0; i < 2000 && part->read(some, 1024); i++) length += 1024. / 44100;
    CHECK(length > 2.9 && length < 3.3, "the file once");
    CHECK(until([&] { return radio.over(); }) && radio.state().problem == L"The file has ended", "the end, and said so");
    CHECK(file.server.count() == 1 && taken_waits().empty(), "not fetched again");

    // Broken off before the length it said: that is a lost connection
    fresh();
    Site broken([&](net::Conn& c) {
        if (!c.index) c.send("HTTP/1.1 200 OK\r\nContent-Length: " + std::to_string(mp3.size() + 1000) + "\r\nConnection: close\r\n\r\n" + mp3);
        else give(c, "", mp3);
    });
    Radio again(nullptr, broken.server.url(), Home::Refuse);
    CHECK(until([&] { return broken.server.count() == 2; }) && taken_waits() == std::vector<int>{1000}, "a file cut short to be fetched again");

    // A station that states a length is still a station: it says its name, or sends song names
    const std::string with_names = icy(mp3, 8192, {});
    struct Live { const char* headers; const std::string* body; const char* what; };
    for (const Live& live : {Live{"icy-name: Live FM\r\n", &mp3, "a named station connected to again"},
                             {"icy-metaint: 8192\r\n", &with_names, "a station with song names connected to again"}}) {
        fresh();
        Site station([&](net::Conn& c) {
            const std::string length = "Content-Length: " + std::to_string(live.body->size()) + "\r\n";
            if (!c.index) give(c, length + live.headers, *live.body);
            else {
                c.send(net::head() + mp3);
                if (c.wait()) c.drop();
            }
        });
        Radio radio(nullptr, station.server.url(), Home::Refuse);
        until([&] { return station.server.count() == 2 || radio.over(); });
        CHECK(station.server.count() == 2 && !radio.over() && taken_waits() == std::vector<int>{1000}, live.what);
    }
}

static void one_message() {
    fresh();
    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    auto messages = [&] {
        MSG m;
        int n = 0;
        while (PeekMessageW(&m, window, WM_RADIO, WM_RADIO, PM_REMOVE)) n++;
        return n;
    };
    Site station([&](net::Conn& c) {
        c.send(net::head("icy-name: One\r\n") + mp3);
        if (c.wait()) c.drop();
    });
    {
        Radio radio(window, station.server.url(), Home::Refuse);
        until([&] { return radio_buffered(radio) >= mp3.size(); });
        ticks += 10000;
        auto part = radio.part();
        float some[2048];
        for (int i = 0; i < 300 && part; i++) part->read(some, 1024);
        CHECK(messages() == 2, "one for the connection and one for a second or more later, not one for each change");
        CHECK(radio.state().station == L"One", "the news there for who asks");
        station.server.go();
        CHECK(until([&] { return !taken_waits().empty(); }), "a change after that");
        CHECK(until([&] { return messages() == 1; }), "a message again once the state has been asked for");
    }
    DestroyWindow(window);
}

// A window that takes a message and never asks for the state is told again, a second later
static void message_lost() {
    fresh();
    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    int messages = 0;
    auto take = [&] {
        MSG m;
        while (PeekMessageW(&m, window, WM_RADIO, WM_RADIO, PM_REMOVE)) messages++;
        return messages;
    };
    Site station([&](net::Conn& c) {
        c.send(net::head() + mp3);
        if (c.wait()) c.drop();
    });
    {
        Radio radio(window, station.server.url(), Home::Refuse);
        until([&] { return radio_buffered(radio) >= mp3.size() && take() >= 1; });
        const int first = take();
        ticks += 2000;
        station.server.go();
        CHECK(first == 1 && until([&] { return take() > first; }), "told again although the state was never asked for");
    }
    DestroyWindow(window);
}

static void playlist_closed() {
    fresh();
    std::atomic<int> port{0};
    Site station([&](net::Conn& c) {
        if (has(c.request, "GET /list "))
            c.send(net::answer("200 OK", "http://127.0.0.1:" + std::to_string(port) + "/stream\n", "Content-Type: audio/x-mpegurl\r\n"));
        else give(c, "", mp3);
    });
    port = station.server.port;
    until([] { return radio_threads() == 0 && net_open_requests() == 0; });
    Radio radio(nullptr, station.server.url(L"/list"), Home::Refuse);
    CHECK(until([&] { return radio_buffered(radio) >= mp3.size(); }), "the stream");
    CHECK(until([] { return net_open_requests() == 1; }) && taken_waits().empty(), "only the stream's request open while it plays");
}

// What the decoder found out is not written over by what the network then finds
static void first_problem_stays() {
    fresh();
    Site station([](net::Conn& c) { c.send(net::answer("404 Not Found", "")); });
    auto core = std::make_shared<Radio::Core>();
    core->address = station.server.url();
    core->home = Home::Refuse;
    core->given_up = true;  // as if it had failed between the network's last look and its next word
    core->now_state.problem = L"the decoder's reason";
    Net net;
    net.core = core;
    net.run();
    CHECK(core->now_state.problem == L"the decoder's reason", "the reason for giving up to stay");
}

static void invisible() {
    const std::string hidden = "a\xc2\xad" "b\xe1\xa0\x8e" "c\xef\xbf\xb9" "d\xef\xbf\xbb" "e\xf3\xa0\x80\x81" "f\xf3\xa0\x81\x81\xf3\xa0\x81\xbf" "g";
    RadioState state;
    listen("icy-name: " + hidden + "\r\nicy-metaint: 100\r\n", icy(mp3.substr(0, 20000), 100, {title(hidden)}), 20000, &state);
    CHECK(state.song == L"abcdefg", "soft hyphens, separators, annotation marks and tag characters taken out of a song name");
    CHECK(state.station == L"abcdefg", "and out of a station's name");
    listen("icy-metaint: 100\r\n", icy(mp3.substr(0, 20000), 100, {title("x \xf0\x9f\x8e\xb5 y")}), 20000, &state);
    CHECK(state.song == L"x \xd83c\xdfb5 y", "other characters outside the first 65,536 kept");
}

// ---------------------------------------------------------------- the playback thread's stack

// ---------------------------------------------------------------- let go of on another thread

// The playback thread made the AAC decoder and has ended; the last owner lets go elsewhere. Run before anything else:
// COM left behind by another case would hide what this is about
static void released_elsewhere() {
    for (int how = 0; how < 3; how++) {
        printf("     let go on another thread: %s\n",
               how == 0 ? "after a plain thread" : how == 1 ? "after a thread that had COM" : "before any part()");
        fflush(stdout);
        fresh();
        Site station([&](net::Conn& c) { give(c, "", aac); });
        std::shared_ptr<Radio> radio;
        std::unique_ptr<Raw> part;
        float some[2048];
        std::thread([&] {
            const bool com = how == 1 && SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
            radio = std::make_shared<Radio>(nullptr, station.server.url(), Home::Refuse);
            until([&] { return radio_buffered(*radio) >= aac.size(); });
            ticks += 10000;
            if (how < 2 && (part = radio->part())) part->read(some, 1024);
            if (com) CoUninitialize();
        }).join();
        if (how < 2) {
            CHECK(part && part->read(some, 1024) == 1024, "sound from a part made on a thread that has ended");
        }
        part.reset();
        radio.reset();
        CHECK(until([] { return radio_threads() == 0; }), "let go of");
    }
}

static size_t deepest;
static DWORD WINAPI on_small_stack(void*) {
    listen("", vorbis, vorbis.size());
    listen("", opus_sound, opus_sound.size());
    listen("", mp3, mp3.size());
    listen("", aac, aac.size());
    NT_TIB* tib = reinterpret_cast<NT_TIB*>(NtCurrentTeb());
    deepest = size_t(static_cast<char*>(tib->StackBase) - static_cast<char*>(tib->StackLimit));
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    net_rules.only_this_pc = true;  // first of all: nothing may leave this PC
    const Str folder = start(argc, argv);
    const Str samples = argc > 2 ? argv[2] : L"";
    mp3 = check::get(samples + L"\\sine_a.mp3"), aac = check::get(samples + L"\\radio_tone.aac");
    vorbis = check::get(samples + L"\\sine_a.ogg"), opus_sound = check::get(samples + L"\\sine_a.opus");
    speech = check::get(samples + L"\\opus_speech.ogg");
    radio_rules.now = [] { return ULONGLONG(ticks); };
    radio_rules.pause = [](HANDLE stop, int ms) {
        {
            std::lock_guard<std::mutex> hold(waits_lock);
            waits.push_back(ms);
        }
        HANDLE both[2] = {stop, hold_wait};
        if (both[1]) return WaitForMultipleObjects(2, both, FALSE, INFINITE) != WAIT_OBJECT_0;
        return WaitForSingleObject(stop, 0) != WAIT_OBJECT_0;
    };
    released_elsewhere();
    HANDLE thread = CreateThread(nullptr, 512 * 1024, on_small_stack, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    WaitForSingleObject(thread, INFINITE);
    CloseHandle(thread);
    printf("     largest stack use while playing: %zu KB\n", deepest / 1024);
    CHECK(deepest && deepest < 256 * 1024, "less than half of the playback thread's stack");

    struct Case { const char* name; void (*run)(); };
    for (const Case& c : {Case{"formats", formats}, {"song blocks", song_blocks}, {"Ogg names", ogg_names}, {"format change", format_change},
                          {"stall", stall}, {"drop", drop}, {"gives up", gives_up}, {"count reset", count_reset}, {"refused", refused},
                          {"home", home}, {"unencrypted", unencrypted}, {"playlists", playlists}, {"long run", long_run}, {"silence and end", silence_and_end},
                          {"damaged", damaged}, {"Vorbis headers", vorbis_headers},
                          {"decoder builds", decoder_builds}, {"cannot decode", cannot_decode}, {"cut headers", cut_headers},
                          {"file ends", file_ends}, {"one message", one_message}, {"message lost", message_lost}, {"bad packet", bad_packet}, {"playlist closed", playlist_closed},
                          {"first problem stays", first_problem_stays}, {"invisible", invisible}}) {
        const int failed_before = check::failed;
        const ULONGLONG began = GetTickCount64();
        c.run();
        printf("     %s: %llu ms%s\n", c.name, GetTickCount64() - began, check::failed > failed_before ? ", FAILED" : "");
    }
    CHECK(until([] { return radio_threads() == 0 && net_open_requests() == 0; }), "nothing left running");
    return finish("radio");
}
