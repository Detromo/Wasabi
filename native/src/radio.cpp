// The network thread puts the station's bytes, without its song-name blocks, into a ring; the playback thread decodes
// from it. A list of marks says at which byte a new connection or a new song begins, so that names appear when their
// place in the sound is reached. Everything from the station is untrusted: every size is checked and every store has a
// limit. No lock is held while anything waits.
// The station's clock and the sound card's differ by up to about 0.4 s an hour. Nothing is resampled: a full ring makes
// the server wait, and an empty one gives a short pause and a refill, at most about once in many hours.
#include "radio.h"
#include "net.h"
#include "stream.h"
#include <stdint.h>
#include <algorithm>
#include <atomic>
#include <string>

namespace {

using Byte = unsigned char;

constexpr size_t RING = 512 * 1024;            // about 32 s at 128 kbit/s
constexpr size_t SNIFF = 16 * 1024;            // most looked at to tell what a stream is
constexpr size_t PLAYLIST = 64 * 1024;
constexpr size_t SONGS = 64;                   // song names waiting for their place
constexpr size_t MOST_PACKET = 128 * 1024;     // of an Ogg stream
constexpr size_t MOST_TAGS = 64 * 1024;        // of its comments; the rest (pictures) is passed over
constexpr int ARENA = 1 << 20;                 // all the memory stb_vorbis gets
constexpr long long DRY = 1 << 20;             // bytes without any sound before giving up
constexpr long long REFUSED = 768 * 1024;      // what a refused Vorbis stream counts as, on top of its own bytes
constexpr uint64_t SILENT = 128 * 1024;          // bytes without sound that one part() call goes through
// Setting up a decoder takes milliseconds, and a station can ask for one every few bytes. At most this many at once,
// then one more for each SECONDS_EACH of sound handed out: no honest station begins a new stream so often
constexpr double MOST_BUILDS = 10, SECONDS_EACH = 2;
constexpr const wchar_t* CANNOT = L"This station's sound cannot be decoded";
constexpr int WAITS[] = {1, 2, 4, 8, 16, 30, 30, 30};  // seconds before connecting again
constexpr ULONGLONG LONGEST_FILL = 10000;      // ms; then start with what is there

enum class Kind { Song, Mp3, Aac, Opus, Vorbis, Playlist, More, Refused };

std::atomic<int> threads{0}, builds{0};

ULONGLONG now() { return radio_rules.now ? radio_rules.now() : GetTickCount64(); }

struct Lock {
    SRWLOCK& l;
    explicit Lock(SRWLOCK& s) : l(s) { AcquireSRWLockExclusive(&l); }
    ~Lock() { ReleaseSRWLockExclusive(&l); }
};

// ---------------------------------------------------------------- texts

// Without control, text-direction and other characters that are not seen; 200 characters
Str visible(const Str& wide) {
    Str out;
    for (size_t i = 0; i < wide.size() && out.size() < 200; i++) {
        const wchar_t c = wide[i];
        if (c == 0xdb40 && i + 1 < wide.size() && wide[i + 1] >= 0xdc00 && wide[i + 1] <= 0xdc7f) {  // U+E0000, "tags"
            i++;
            continue;
        }
        if (c < 32 || (c >= 127 && c < 160) || c == 0xad || c == 0x61c || c == 0x180e || (c >= 0x200b && c <= 0x200f) ||
            (c >= 0x2028 && c <= 0x202e) || (c >= 0x2060 && c <= 0x2069) || c == 0xfeff || (c >= 0xfff9 && c <= 0xfffb))
            continue;
        out += c;
    }
    if (!out.empty() && out.back() >= 0xd800 && out.back() < 0xdc00) out.pop_back();
    return out;
}

// UTF-8, else the Windows code page; then visible()
Str clean_text(const char* bytes, size_t size) {
    if (size > 1200) {  // no further than a whole UTF-8 character
        size = 1200;
        for (int i = 0; i < 3 && (bytes[size] & 0xc0) == 0x80; i++) size--;
    }
    Str wide(size, 0);
    if (!size) return wide;
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes, int(size), wide.data(), int(size));
    if (!n) n = MultiByteToWideChar(CP_ACP, 0, bytes, int(size), wide.data(), int(size));
    wide.resize(size_t(n));
    return visible(wide);
}

// The name in a block such as "StreamTitle='A - B';StreamUrl='';". false: there is none
bool stream_title(const std::string& block, Str& title) {
    size_t from = block.find("StreamTitle='");
    if (from == std::string::npos) return false;
    from += 13;
    size_t to = block.find("';", from);
    if (to == std::string::npos) to = block.rfind('\'');
    if (to == std::string::npos || to < from) return false;
    title = clean_text(block.data() + from, to - from);
    return true;
}

// "Artist - Title" from Ogg comments, which begin at d. Lengths are never trusted
Str comment_song(const Byte* d, size_t size) {
    size_t at = 0;
    auto number = [&](unsigned& n) {
        if (size - at < 4) return false;
        n = ogg::word(d + at), at += 4;
        return true;
    };
    unsigned length, count;
    if (!number(length) || length > size - at) return L"";
    at += length;
    if (!number(count)) return L"";
    Str artist, title;
    for (unsigned i = 0; i < count && number(length) && length <= size - at; i++, at += length) {
        const char* text = reinterpret_cast<const char*>(d + at);
        if (length > 6 && !_strnicmp(text, "title=", 6)) title = clean_text(text + 6, length - 6);
        else if (length > 7 && !_strnicmp(text, "artist=", 7)) artist = clean_text(text + 7, length - 7);
    }
    if (artist.empty() || title.empty()) return title;
    Str both = artist + L" - " + title;
    if (both.size() > 200) both.resize(200);
    return both;
}

// ---------------------------------------------------------------- frames of MP3 and AAC

int hertz(const Byte* p) {  // as Mp3 in audio.cpp
    static const int base[3] = {44100, 48000, 32000};
    return base[p[2] >> 2 & 3] >> (p[1] & 8 ? 0 : p[1] & 16 ? 1 : 2);
}
int samples(const Byte* p) {
    int layer = 4 - (p[1] >> 1 & 3);
    return layer == 1 ? 384 : layer == 3 && !(p[1] & 8) ? 576 : 1152;
}
int mp3_size(const Byte* p) {  // of the frame in bytes; 0: not a header
    static const Byte rates[5][14] = {  // kbit/s / 8 (layers of MPEG 1, then 1 and 2/3 of MPEG 2)
        {4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56}, {4, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40, 48},
        {4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40}, {4, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22, 24, 28, 32},
        {1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20}};
    int layer = 4 - (p[1] >> 1 & 3), rate = p[2] >> 4, version = p[1] >> 3 & 3;
    if (p[0] != 0xff || (p[1] & 0xe0) != 0xe0 || version == 1 || layer == 4 || rate == 0 || rate == 15 || (p[2] & 12) == 12) return 0;
    int bps = rates[version == 3 ? layer - 1 : layer == 1 ? 3 : 4][rate - 1] * 8000, pad = p[2] >> 1 & 1;
    return layer == 1 ? (12 * bps / hertz(p) + pad) * 4 : samples(p) / 8 * bps / hertz(p) + pad;
}
bool mp3_alike(const Byte* a, const Byte* b) { return (a[1] & 0xfe) == (b[1] & 0xfe) && (a[2] & 0x0c) == (b[2] & 0x0c); }

int adts_size(const Byte* p) {  // 7 bytes; 0: not a header
    if (p[0] != 0xff || (p[1] & 0xf6) != 0xf0 || (p[2] >> 2 & 15) > 12 || p[6] & 3) return 0;  // several blocks in one: very rare
    const int size = (p[3] & 3) << 11 | p[4] << 3 | p[5] >> 5, channels = (p[2] & 1) << 2 | p[3] >> 6;
    return channels && size > (p[1] & 1 ? 7 : 9) ? size : 0;
}
bool adts_alike(const Byte* a, const Byte* b) { return a[1] == b[1] && a[2] == b[2] && (a[3] & 0xc0) == (b[3] & 0xc0); }

// ---------------------------------------------------------------- what a stream is

struct Sniffed {
    Kind kind = Kind::More;
    unsigned bytes_per_second = 0;  // 0: unknown
    const wchar_t* why = nullptr;   // Refused
};

Sniffed refuse(const wchar_t* why) { return {Kind::Refused, 0, why}; }

// By content first, then by type. ended: nothing more will come
Sniffed sniff(const Byte* d, size_t n, const Str& type, bool ended) {
    const Sniffed video = refuse(L"This address sends video, which Wasabi does not play");
    const Sniffed unknown = refuse(L"Wasabi cannot play this kind of stream");
    const Sniffed page = refuse(L"This address is a web page, not a station");
    size_t at = n >= 3 && !memcmp(d, "\xef\xbb\xbf", 3) ? 3 : 0;
    while (at < n && (d[at] == ' ' || d[at] == '\r' || d[at] == '\n' || d[at] == '\t')) at++;
    auto starts = [&](const char* text) {
        const size_t length = strlen(text);
        return n - at >= length && !_strnicmp(reinterpret_cast<const char*>(d + at), text, length);
    };
    if (n < 12 && !ended) return {};
    if (starts("#EXTM3U") || starts("[playlist]") || starts("http://") || starts("https://")) return {Kind::Playlist};
    if (starts("<")) return page;
    if (n >= 4 && !memcmp(d, "OggS", 4)) {
        if (n < 27 || n < 27u + d[26] + 16) return ended || n >= SNIFF ? unknown : Sniffed{};
        const Byte* first = d + 27 + d[26];
        if (!memcmp(first, "OpusHead", 8)) return {Kind::Opus, 12000};
        if (!memcmp(first, "\x01vorbis", 7)) {
            if (n < size_t(first - d) + 28) return ended ? unknown : Sniffed{};
            const unsigned nominal = ogg::word(first + 20);
            return {Kind::Vorbis, nominal >= 8000 && nominal <= 1000000 ? nominal / 8 : 16000};
        }
        if (!memcmp(first, "\x7f" "FLAC", 5)) return refuse(L"Wasabi does not play FLAC stations");
        if (!memcmp(first, "\x80theora", 7) || !memcmp(first, "fishead", 7)) return video;
        return unknown;
    }
    if (n >= 8 && !memcmp(d + 4, "ftyp", 4)) return video;
    if (n >= 4 && (!memcmp(d, "\x1a\x45\xdf\xa3", 4) || !memcmp(d, "FLV\x01", 4))) return video;
    if (n > 376 && d[0] == 0x47 && d[188] == 0x47 && d[376] == 0x47) return video;
    size_t from = 0;
    if (n >= 10 && !memcmp(d, "ID3", 3)) {
        from = 10 + ((d[6] & 127) << 21 | (d[7] & 127) << 14 | (d[8] & 127) << 7 | (d[9] & 127)) + (d[5] & 16 ? 10 : 0);
        if (from >= n && !ended && n < SNIFF) return {};
    }
    for (size_t i = from; i + 7 <= n; i++) {  // two headers in a row
        if (d[i] != 0xff) continue;
        if (const int size = adts_size(d + i)) {
            const size_t next = i + size;
            if (next + 7 <= n && adts_size(d + next) && adts_alike(d + i, d + next)) {
                static const int HZ[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
                long long bytes = 0, frames = 0;
                for (size_t p = i; p + 7 <= n && frames < 32 && adts_size(d + p); p += adts_size(d + p)) bytes += adts_size(d + p), frames++;
                return {Kind::Aac, unsigned(bytes * HZ[d[i + 2] >> 2 & 15] / (1024 * frames))};
            }
        } else if (const int length = mp3_size(d + i)) {
            const size_t next = i + length;
            if (next + 4 <= n && mp3_size(d + next) && mp3_alike(d + i, d + next))
                return {Kind::Mp3, unsigned((long long)length * hertz(d + i) / samples(d + i))};
        }
    }
    if (n < SNIFF && !ended) return {};
    if (type == L"audio/x-scpls" || type == L"audio/scpls" || type == L"audio/x-mpegurl" || type == L"audio/mpegurl" ||
        type == L"application/pls+xml" || type == L"application/x-mpegurl" || type == L"application/vnd.apple.mpegurl")
        return {Kind::Playlist};
    if (!type.compare(0, 6, L"video/")) return video;
    if (type == L"text/html") return page;
    // A sound type: keep looking for frames further on
    if (type == L"audio/mpeg" && n >= SNIFF) return {Kind::Mp3, 16000};
    if ((type == L"audio/aac" || type == L"audio/aacp") && n >= SNIFF) return {Kind::Aac, 16000};
    return unknown;
}

struct Mark {  // at this byte: a new connection (kind: of its stream) or a new song
    uint64_t at;
    Kind kind;
    int kbps;
    Str song;
};

}  // namespace

// ---------------------------------------------------------------- what the three threads share

struct Radio::Core {
    SRWLOCK lock = SRWLOCK_INIT;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);    // for good: destroyed, or nothing can be played
    HANDLE space = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // the decoder has taken something out of the ring
    void* window = nullptr;
    Str address;
    Home home{};
    Download* current = nullptr;  // the request in progress, to cancel it
    bool dead = false;            // no more messages
    bool posted = false;          // a message is waiting: no other until the state has been asked for
    ULONGLONG posted_at = 0;      // or until a second has gone by, in case one was taken without asking
    std::vector<Byte> ring = std::vector<Byte>(RING);
    // Bytes since the start: taken out, may be decoded, put in. Between ready and written: a stream not yet recognised
    uint64_t taken = 0, ready = 0, written = 0;
    std::vector<Mark> marks;
    bool connected = false, again = false, given_up = false, drained = false, playing = false;
    size_t byte_rate = 0;     // of the latest stream; 0: there has been none
    bool refill = false;      // ran empty: collect more than at the start
    ULONGLONG since = now();  // when the filling began
    RadioState now_state;     // all but the phase
    double good_from = 0;     // heard, when the latest connection began

    ~Core() {
        CloseHandle(stop);
        CloseHandle(space);
    }
    // The lock is held in all of these
    void news() {
        if (dead || !window || (posted && now() - posted_at < 1000)) return;
        posted = PostMessageW(static_cast<HWND>(window), WM_RADIO, 0, 0) != 0;
        posted_at = now();
    }
    RadioPhase phase() const {
        if (given_up && (drained || !byte_rate)) return RadioPhase::Failed;
        if (playing) return RadioPhase::Playing;
        if (again) return RadioPhase::Reconnecting;
        return connected ? RadioPhase::Filling : RadioPhase::Connecting;
    }
    void end() {  // stop the network for good
        given_up = true, again = connected = false;
        if (current) current->cancel();
        SetEvent(stop);
    }
    void fail(const wchar_t* why) {
        Lock hold(lock);
        now_state.problem = why;
        end();
        news();
    }
    void add(Mark&& mark) {
        if (mark.kind == Kind::Song) {
            size_t songs = 0;
            for (const Mark& m : marks) songs += m.kind == Kind::Song;
            // Too many: the newest replaces the one before it
            if (songs >= SONGS && marks.back().kind == Kind::Song) marks.pop_back();
            else if (songs >= SONGS) return;
        }
        marks.push_back(std::move(mark));
    }
    void rewind(uint64_t to) {  // drop a stream that was not one
        written = to;
        while (!marks.empty() && marks.back().at >= to && marks.back().kind == Kind::Song) marks.pop_back();
    }
};

namespace {

// ---------------------------------------------------------------- the network thread

struct Outcome {
    bool streamed = false;  // sound came and then stopped
    bool ended = false;     // all of a file of a stated length has come
    bool permanent = false;
    Str why;
};

struct Net {
    std::shared_ptr<Radio::Core> core;
    std::vector<Str> tried;  // in this attempt
    std::vector<Byte> chunk = std::vector<Byte>(16384);

    bool stopped() const { return WaitForSingleObject(core->stop, 0) == WAIT_OBJECT_0; }

    // Puts sound into the ring, waiting while it is full. false: stop
    bool push(const Byte* d, size_t n) {
        while (n) {
            {
                Lock hold(core->lock);
                size_t free = RING - size_t(core->written - core->taken);
                size_t at = size_t(core->written % RING);
                const size_t part = std::min({n, free, RING - at});
                if (part) {
                    memcpy(&core->ring[at], d, part);
                    core->written += part, d += part, n -= part;
                    continue;
                }
            }
            HANDLE both[2] = {core->stop, core->space};
            if (WaitForMultipleObjects(2, both, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) return false;
        }
        return !stopped();
    }

    struct Icy {  // splits the song-name blocks out of the sound
        int every = 0, left = 0, block = -1;  // block: bytes of it still to come; -1: its length is next
        std::string text;
    };
    bool sort(Icy& icy, const Byte* d, size_t n) {
        while (n) {
            if (!icy.every || icy.left) {
                const size_t part = icy.every ? std::min<size_t>(n, size_t(icy.left)) : n;
                if (!push(d, part)) return false;
                d += part, n -= part;
                if (icy.every) icy.left -= int(part);
            } else if (icy.block < 0) {
                icy.block = *d * 16;  // at most 4,080
                d++, n--;
                icy.text.clear();
                if (!icy.block) icy.left = icy.every, icy.block = -1;
            } else {
                const size_t part = std::min<size_t>(n, size_t(icy.block));
                icy.text.append(reinterpret_cast<const char*>(d), part);
                d += part, n -= part, icy.block -= int(part);
                if (icy.block) continue;
                icy.left = icy.every, icy.block = -1;
                Str title;
                if (stream_title(icy.text, title)) {
                    Lock hold(core->lock);
                    core->add({core->written, Kind::Song, 0, title});
                }
            }
        }
        return true;
    }

    // Whether an address is https. The tests' as_https counts as it does for net.cpp's redirects
    static bool encrypted(const Str& address) {
        if (!_wcsnicmp(address.c_str(), L"https:", 6)) return true;
        return net_rules.only_this_pc && net_rules.as_https &&
               address.find(L":" + std::to_wstring(net_rules.as_https) + L"/") != Str::npos;
    }
    struct Path {  // how an address was come by
        bool safe = false;        // something above it was fetched over https
        bool downgraded = false;  // and then plain http took over
    };

    // One address: a stream is played until it ends, a playlist is gone through. depth: playlists above it
    Outcome visit(const Str& address, Home home, int depth, Path path) {
        Outcome out;
        std::vector<Str> list;
        {
            Download download;  // closed again before what a playlist names is opened
            {
                Lock hold(core->lock);
                if (stopped()) return out;
                core->current = &download;
            }
            play(download, address, home, depth, path, out, list);
            Lock hold(core->lock);
            core->current = nullptr;
            core->connected = false;
        }
        if (list.empty()) return out;
        bool all_permanent = true;
        for (const Str& next : list) {
            if (stopped() || tried.size() >= 12) break;
            if (std::find(tried.begin(), tried.end(), next) != tried.end()) continue;
            tried.push_back(next);
            // What a playlist from outside names is never in the home network, whatever its own address was
            Outcome one = visit(next, Home::Refuse, depth + 1, path);
            if (one.streamed) return one;
            all_permanent &= one.permanent;
            out.why = one.why;
        }
        out.permanent = all_permanent;
        if (out.why.empty()) out.why = L"The playlist leads nowhere";
        return out;
    }

    void play(Download& download, const Str& address, Home home, int depth, Path& path, Outcome& out, std::vector<Str>& list) {
        Reply reply;
        if (!download.open(address, home, true, reply, out.why)) {
            out.permanent = reply.home || (reply.status >= 300 && reply.status < 500);
            if (reply.home && !depth) {
                Lock hold(core->lock);
                core->now_state.home = true;
            }
            return;
        }
        const bool safe = encrypted(address);
        path.downgraded |= reply.downgraded || (path.safe && !safe);
        path.safe |= safe;
        uint64_t start;
        {
            Lock hold(core->lock);
            if (core->given_up) return;
            start = core->written;
            core->connected = true, core->again = false;
            const Str name = visible(reply.name);
            if (!depth || !name.empty()) core->now_state.station = name;
            core->news();
        }
        Icy icy;
        icy.every = icy.left = reply.meta_every;
        const ULONGLONG until = now() + 60000;
        std::vector<Byte> head;
        Sniffed is;
        for (;;) {  // until it is clear what this is
            const int n = download.read(chunk.data(), int(chunk.size()));
            if (n > 0 && !sort(icy, chunk.data(), size_t(n))) return;
            {
                Lock hold(core->lock);
                const size_t have = size_t(std::min<uint64_t>(core->written - start, SNIFF));
                head.resize(have);
                for (size_t i = 0; i < have; i++) head[i] = core->ring[size_t((start + i) % RING)];
            }
            is = sniff(head.data(), head.size(), reply.type, n <= 0);
            if (is.kind != Kind::More) break;
            if (n <= 0 || now() > until) {
                is = refuse(L"Wasabi cannot play this kind of stream");
                break;
            }
        }
        if (is.kind == Kind::Refused || is.kind == Kind::Playlist) {
            std::string text(head.begin(), head.end());
            {
                Lock hold(core->lock);
                // All of what has arrived, which may be more than was looked at
                for (uint64_t i = start + head.size(); i < core->written && text.size() < PLAYLIST; i++) text += char(core->ring[size_t(i % RING)]);
                core->rewind(start);
            }
            if (stopped()) return;
            if (is.kind == Kind::Refused) {
                // Nothing at all came: that is a broken connection, not a wrong kind of thing
                out.permanent = !head.empty();
                out.why = head.empty() ? Str(L"The station sent nothing") : Str(is.why);
                return;
            }
            out.permanent = true;
            for (int n; text.size() < PLAYLIST && now() <= until && (n = download.read(chunk.data(), int(chunk.size()))) > 0;)
                text.append(chunk.begin(), chunk.begin() + n);
            if (text.find("#EXT-X-") != std::string::npos) out.why = L"This station uses HLS, which Wasabi does not play";
            else if (depth >= 3) out.why = L"The playlist leads to too many further playlists";
            else if (list = addresses_in(text); list.empty()) out.why = L"The playlist names no station";
            return;
        }
        {
            Lock hold(core->lock);
            if (core->given_up) return;  // the decoding side has the last word
            size_t songs = core->marks.size();  // those that came with the first bytes belong after the start
            while (songs && core->marks[songs - 1].kind == Kind::Song && core->marks[songs - 1].at >= start) songs--;
            const unsigned rate = reply.kbps && (is.kind == Kind::Opus || is.kind == Kind::Vorbis) ? reply.kbps * 125u : is.bytes_per_second;
            const int kbps = reply.kbps ? reply.kbps : is.kind == Kind::Opus ? 0 : int((rate + 62) / 125);
            core->marks.insert(core->marks.begin() + songs, {start, is.kind, kbps, {}});
            core->byte_rate = std::clamp<size_t>(rate, 1000, 96000);
            if (!core->playing && !core->refill) core->since = now();
            core->ready = core->written;
            core->good_from = core->now_state.heard;
            core->now_state.problem.clear();
            core->now_state.downgraded = path.downgraded;
            core->news();
        }
        out.streamed = true;
        int n;
        while ((n = download.read(chunk.data(), int(chunk.size()))) > 0) {
            if (!sort(icy, chunk.data(), size_t(n))) return;
            Lock hold(core->lock);
            core->ready = core->written;
        }
        // A stated length and nothing a station says of itself: a file, and fetching it again would play it again
        out.ended = !n && reply.length >= 0 && !reply.meta_every && reply.name.empty();
        out.why = out.ended ? L"The file has ended" : L"The connection to the station was lost";
    }

    void run() {
        Str address, why;
        if (!clean_address(core->address, address, why)) {
            Lock hold(core->lock);
            core->now_state.problem = why;
            core->end();
            core->news();
            return;
        }
        int failures = 0;
        while (!stopped()) {
            tried.assign(1, address);
            const Outcome out = visit(address, core->home, 0, {});
            if (stopped()) return;
            {
                Lock hold(core->lock);
                if (core->given_up) return;  // the reason is there already
                if (out.streamed && core->now_state.heard - core->good_from >= 60) failures = 0;
                core->now_state.problem = out.why;
                if (out.permanent || out.ended || failures >= int(sizeof WAITS / sizeof *WAITS)) {
                    core->end();
                    core->news();
                    return;
                }
                core->again = true, core->connected = false;
                core->news();
            }
            const int ms = WAITS[failures++] * 1000;
            if (radio_rules.pause ? !radio_rules.pause(core->stop, ms) : WaitForSingleObject(core->stop, DWORD(ms)) != WAIT_TIMEOUT) return;
        }
    }
};

DWORD WINAPI network(void* p) {
    {
        std::unique_ptr<Net> net(static_cast<Net*>(p));
        net->run();
    }
    threads--;
    return 0;
}

// ---------------------------------------------------------------- what stb_vorbis may be given

struct Bits {  // Vorbis packs from the lowest bit up
    const Byte* d;
    size_t size, at = 0;
    bool bad = false;
    unsigned get(int n) {
        unsigned v = 0;
        for (int i = 0; i < n; i++, at++) {
            if (at / 8 >= size) return bad = true, 0;
            v |= unsigned(d[at / 8] >> at % 8 & 1) << i;
        }
        return v;
    }
};
int bits_of(unsigned n) {
    int b = 0;
    for (; n; n >>= 1) b++;
    return b;
}

// stb_vorbis overflows its own arithmetic and tables on some headers, so the setup header is gone through first: no size
// that could wrap, no empty codebook (it reads before a table it did not make), no more than 15 submaps (it has room for
// 15). Its time to set up grows with the codebooks' entries: libvorbis writes at most 6,561 in a book and 11,813 in all
bool safe_setup(const Byte* d, size_t size, int channels) {
    if (size < 8 || size > 65000 || memcmp(d, "\x05vorbis", 7)) return false;
    Bits b{d + 7, size - 7};
    const unsigned books = b.get(8) + 1;
    unsigned all = 0;
    for (unsigned i = 0; i < books; i++) {
        if (b.get(24) != 0x564342) return false;
        const unsigned dims = b.get(16), entries = b.get(24);
        if (!dims || dims > 256 || !entries || entries > 8192 || (all += entries) > 32768 ||
            dims * static_cast<unsigned long long>(entries) > 1u << 20) return false;
        unsigned used = 0;
        if (!b.get(1)) {
            const bool sparse = b.get(1);
            for (unsigned j = 0; j < entries && !b.bad; j++)
                if (!sparse || b.get(1)) {
                    if (b.get(5) == 31) return false;
                    used++;
                }
        } else {
            unsigned length = b.get(5) + 1;
            for (unsigned done = 0; done < entries; length++) {
                const unsigned n = b.get(bits_of(entries - done));
                if (b.bad || length >= 32 || n > entries - done) return false;
                done += n;
            }
            used = entries;
        }
        const unsigned lookup = b.get(4);
        if (!used || lookup > 2) return false;
        if (lookup) {
            b.get(32), b.get(32);
            const int width = int(b.get(4)) + 1;
            b.get(1);
            unsigned long long values = entries * static_cast<unsigned long long>(dims);
            if (lookup == 1) {  // the largest r with r^dims <= entries
                for (values = 1;; values++) {
                    unsigned long long power = 1;
                    for (unsigned k = 0; k < dims && power <= entries; k++) power *= values + 1;
                    if (power > entries) break;
                }
            }
            if (values * width > (b.size * 8)) return false;
            b.at += size_t(values * width);
        }
        if (b.bad) return false;
    }
    for (unsigned n = b.get(6) + 1; n; n--)
        if (b.get(16)) return false;
    for (unsigned n = b.get(6) + 1; n && !b.bad; n--) {  // floors
        if (b.get(16) != 1) return false;
        const unsigned partitions = b.get(5);
        unsigned of[32], dims[16], classes = 0;
        for (unsigned j = 0; j < partitions; j++) of[j] = b.get(4), classes = std::max(classes, of[j] + 1);
        for (unsigned j = 0; j < classes; j++) {
            dims[j] = b.get(3) + 1;
            const unsigned sub = b.get(2);
            if (sub && b.get(8) >= books) return false;
            for (unsigned k = 0; k < 1u << sub; k++)
                if (b.get(8) > books) return false;
        }
        b.get(2);
        const int range = int(b.get(4));
        for (unsigned j = 0; j < partitions; j++)
            for (unsigned k = 0; k < dims[of[j]]; k++) b.get(range);
    }
    for (unsigned n = b.get(6) + 1; n && !b.bad; n--) {  // residues
        if (b.get(16) > 2) return false;
        b.get(24), b.get(24), b.get(24);
        const unsigned classes = b.get(6) + 1;
        if (b.get(8) >= books) return false;
        unsigned cascade[64];
        for (unsigned j = 0; j < classes; j++) {
            cascade[j] = b.get(3);
            if (b.get(1)) cascade[j] |= b.get(5) << 3;
        }
        for (unsigned j = 0; j < classes; j++)
            for (int k = 0; k < 8; k++)
                if (cascade[j] >> k & 1 && b.get(8) >= books) return false;
    }
    for (unsigned n = b.get(6) + 1; n && !b.bad; n--) {  // mappings
        if (b.get(16)) return false;
        const unsigned submaps = b.get(1) ? b.get(4) + 1 : 1;
        if (submaps > 15) return false;
        if (b.get(1))
            for (unsigned k = b.get(8) + 1; k && !b.bad; k--) b.get(bits_of(unsigned(channels - 1))), b.get(bits_of(unsigned(channels - 1)));
        if (b.get(2)) return false;
        if (submaps > 1)
            for (int j = 0; j < channels; j++) b.get(4);
        for (unsigned j = 0; j < submaps; j++) b.get(24);
    }
    return !b.bad;
}

// One Ogg page around one packet, as stb_vorbis wants to be fed
void paged(std::vector<Byte>& out, int flags, const std::vector<Byte>& packet) {
    const size_t start = out.size(), count = packet.size() / 255 + 1;
    const Byte head[27] = {'O', 'g', 'g', 'S', 0, Byte(flags), 255, 255, 255, 255, 255, 255, 255, 255, 1, 0, 0, 0,
                           0, 0, 0, 0, 0, 0, 0, 0, Byte(count)};
    out.insert(out.end(), head, head + 27);
    out.insert(out.end(), count - 1, 255);
    out.push_back(Byte(packet.size() % 255));
    out.insert(out.end(), packet.begin(), packet.end());
    const unsigned crc = ogg::CRC.add(0, &out[start], int(out.size() - start));
    for (int i = 0; i < 4; i++) out[start + 22 + i] = Byte(crc >> 8 * i);
}

float tame(float v) { return v == v ? std::clamp(v, -8.f, 8.f) : 0; }  // no NaN may reach the equalizer

}  // namespace

// ---------------------------------------------------------------- the decoding side: the playback thread only

struct Radio::Feed {
    enum Step { SOUND, HUNGRY, SKIP };
    enum Made { MADE, WAIT, END };

    std::shared_ptr<Core> core;
    std::vector<Byte> in;  // taken from the ring; used up to pos
    size_t pos = 0;
    Kind kind = Kind::More;
    long long dry = 0;  // bytes taken since the last sound
    uint64_t eaten = 0;  // all bytes taken
    // Decoder setups left, as of `refilled` seconds heard; how many were made; broken: no more will be decoded
    double tokens = MOST_BUILDS, refilled = 0;
    int built = 0;
    bool broken = false;

    std::vector<float> unit;  // the sound just decoded, and what it is
    int unit_rate = 0, unit_channels = 0;

    std::vector<float> queue;  // decoded and not yet handed out, in rate and channels
    size_t out_at = 0;
    int rate = 0, channels = 0;
    bool switching = false;  // unit is in another rate or channel count: the current part ends after the queue
    bool fade_in = true, faded = false;

    // MP3 and AAC
    bool synced = false;
    Byte last[7]{};  // the header synced on
    void* mp3 = nullptr;
    std::unique_ptr<AacFrames> aac;
    // Ogg
    std::unique_ptr<ogg::Page> page;
    int segment = 0;
    size_t offset = 0;
    std::vector<Byte> packet, id, arena_pages;
    bool open_packet = false, skip_packet = false;
    unsigned serial = 0, sequence = 0;
    int stage = 0;  // 0: no stream; 1: its header; 2: comments; 3: setup (Vorbis); 4: sound
    bool is_vorbis = false;
    ogg::Head opus_head;
    OpusMSDecoder* opus = nullptr;
    int preskip = 0;
    std::vector<long long> arena;
    void* vorbis = nullptr;
    long long waste = 0;  // bytes checksummed for nothing

    explicit Feed(std::shared_ptr<Core> c) : core(std::move(c)) {}
    ~Feed() { reset(); }

    void reset() {  // the state of one connection's stream
        if (mp3) free(mp3), mp3 = nullptr;
        aac.reset();
        drop_stream();
        page.reset();
        segment = 0, synced = false, waste = 0;
    }
    void drop_stream() {
        if (opus) opus_multistream_decoder_destroy(opus), opus = nullptr;
        vorbis = nullptr, arena = {};
        stage = 0;
        packet.clear();
        open_packet = skip_packet = false;
    }

    void cannot(const wchar_t* why) {
        broken = true;
        core->fail(why);
    }
    // Before every decoder that is set up or tried. Not to be called with the lock held
    bool may_build() {
        double heard;
        {
            Lock hold(core->lock);
            heard = core->now_state.heard;
        }
        tokens = std::min(MOST_BUILDS, tokens + (heard - refilled) / SECONDS_EACH);
        refilled = heard;
        if (tokens < 1) return cannot(CANNOT), false;
        tokens--, built++, builds++;
        return true;
    }

    size_t left() const { return in.size() - pos; }
    const Byte* at() const { return in.data() + pos; }

    // Songs whose place has been reached. The lock is held
    void names() {
        const uint64_t here = core->taken - left();
        for (size_t i = 0; i < core->marks.size() && core->marks[i].at <= here;) {
            Mark& m = core->marks[i];
            if (m.kind != Kind::Song) break;
            if (m.song != core->now_state.song) core->now_state.song = m.song, core->news();
            core->marks.erase(core->marks.begin() + i);
        }
    }

    // More bytes from the ring, not beyond the next connection's. false: there are none
    bool more() {
        if (pos >= 32 * 1024) in.erase(in.begin(), in.begin() + pos), pos = 0;
        Lock hold(core->lock);
        uint64_t limit = core->ready;
        for (const Mark& m : core->marks)
            if (m.kind != Kind::Song) {
                limit = std::min(limit, m.at);
                break;
            }
        if (limit <= core->taken) return false;
        const size_t from = size_t(core->taken % RING);
        const size_t n = size_t(std::min<uint64_t>({limit - core->taken, 8192, RING - from}));
        in.insert(in.end(), core->ring.begin() + from, core->ring.begin() + from + n);
        core->taken += n, dry += static_cast<long long>(n), eaten += n;
        SetEvent(core->space);
        return true;
    }

    // At the first byte of a new connection
    bool next_connection() {
        Lock hold(core->lock);
        for (size_t i = 0; i < core->marks.size(); i++) {
            const Mark& m = core->marks[i];
            if (m.kind == Kind::Song) continue;
            if (m.at > core->taken) return false;
            static const wchar_t* const NAMES[] = {L"", L"MP3", L"AAC", L"Opus", L"Ogg Vorbis"};
            kind = m.kind;
            core->now_state.format = NAMES[int(kind)];
            core->now_state.kbps = m.kbps;
            core->marks.erase(core->marks.begin() + i);
            core->news();
            reset();
            in.clear(), pos = 0, dry = 0;
            return true;
        }
        return false;
    }

    Made produce() {
        {
            Lock hold(core->lock);
            if (core->drained) return END;
            if (!core->playing) {
                const size_t need = core->byte_rate * (core->refill ? 4 : 3);
                const uint64_t have = core->ready - core->taken;
                const bool full = core->written - core->taken >= RING;
                if (!core->given_up && !(have && ((need && have >= need) || full || now() - core->since >= LONGEST_FILL))) return WAIT;
                core->playing = true;
                core->news();
            }
        }
        const int first = built;
        const uint64_t before = eaten;
        for (;;) {
            if (dry > DRY) cannot(CANNOT);
            if (broken) return stop();
            // Back to the caller between setups, so that the playback thread hears of Stop
            if (built - first >= 2) return WAIT;
            // And after a good many bytes without sound, for the same reason
            if (dry && eaten - before >= SILENT) return WAIT;
            const Step step = kind == Kind::Mp3 ? mp3_step() : kind == Kind::Aac ? aac_step()
                              : kind == Kind::Opus || kind == Kind::Vorbis ? ogg_step() : HUNGRY;
            {
                Lock hold(core->lock);
                names();
            }
            if (step == SOUND) {
                dry = 0;
                return MADE;
            }
            if (step == SKIP) continue;
            if (more() || next_connection()) continue;
            Lock hold(core->lock);
            if (core->given_up) {
                core->drained = true, core->playing = false;
                core->news();
                return END;
            }
            core->playing = false;
            core->refill = true;
            core->since = now();
            core->news();
            return WAIT;
        }
    }
    Made stop() {
        Lock hold(core->lock);
        core->drained = true, core->playing = false;
        core->news();
        return END;
    }

    // ---- MP3: two matching headers in a row, then frame by frame

    Step mp3_step() {
        if (left() < 10) return HUNGRY;
        const Byte* p = at();
        if (!memcmp(p, "ID3", 3)) {  // a tag, also between songs
            const size_t size = 10 + ((p[6] & 127) << 21 | (p[7] & 127) << 14 | (p[8] & 127) << 7 | (p[9] & 127)) + (p[5] & 16 ? 10 : 0);
            if (size <= 64 * 1024) {
                if (left() < size) return HUNGRY;
                pos += size, synced = false;
                return SKIP;
            }
        }
        const int size = mp3_size(p);
        if (!size || (synced && !mp3_alike(p, last))) return pos++, synced = false, SKIP;
        if (left() < size_t(size)) return HUNGRY;
        if (!synced) {
            if (left() < size_t(size) + 4) return HUNGRY;
            if (!mp3_size(p + size) || !mp3_alike(p, p + size)) return pos++, SKIP;
            synced = true;
            memcpy(last, p, 4);
        }
        if (!mp3) {
            mp3 = mp3_new();
            if (!mp3) return pos += size, SKIP;
            mp3_reset(mp3);
        }
        float pcm[1152 * 2];
        int c = 0;
        const int n = mp3_decode(mp3, p, size, pcm, &c);
        const int hz = hertz(p);
        pos += size;
        if (n <= 0 || (c != 1 && c != 2)) return SKIP;
        unit.assign(pcm, pcm + n * c);
        for (float& v : unit) v = tame(v);
        unit_rate = hz, unit_channels = c;
        return SOUND;
    }

    // ---- AAC: ADTS frames

    Step aac_step() {
        if (left() < 10) return HUNGRY;
        const Byte* p = at();
        const int size = adts_size(p);
        if (!size || (synced && !adts_alike(p, last))) return pos++, synced = false, SKIP;
        if (left() < size_t(size)) return HUNGRY;
        if (!synced) {
            if (left() < size_t(size) + 7) return HUNGRY;
            if (!adts_size(p + size) || !adts_alike(p, p + size)) return pos++, SKIP;
            synced = true;
            // Only the place was lost: the decoder there is does for the same format
            const bool same = aac && adts_alike(p, last);
            memcpy(last, p, 7);
            const int index = p[2] >> 2 & 15, c = (p[2] & 1) << 2 | p[3] >> 6;
            static const int HZ[13] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};
            const std::vector<unsigned char> config = {Byte(((p[2] >> 6) + 1) << 3 | index >> 1), Byte((index & 1) << 7 | c << 3)};
            if (!same) {
                aac.reset();
                if (!may_build()) return SKIP;
                aac = AacFrames::create(config, HZ[index], c == 7 ? 8 : c);
                if (!aac) return cannot(L"Windows cannot decode this station's AAC sound"), SKIP;
            }
        }
        if (!aac) return pos++, synced = false, SKIP;
        const int head = p[1] & 1 ? 7 : 9;
        unit.clear();
        const bool sound = aac->decode(p + head, unsigned(size - head), unit, unit_rate, unit_channels);
        pos += size;
        if (!sound) return SKIP;
        for (float& v : unit) v = tame(v);
        return SOUND;
    }

    // ---- Ogg: one forward reader for Vorbis and Opus

    Step ogg_step() {
        if (page && segment < page->count) return packets();
        if (left() < 27) return HUNGRY;
        const Byte* p = at();
        if (memcmp(p, "OggS", 4) || p[4]) {
            const Byte* next = static_cast<const Byte*>(memchr(p + 1, 'O', left() - 1));
            pos += next ? size_t(next - p) : left();
            return SKIP;
        }
        const int count = p[26];
        if (left() < size_t(27 + count)) return HUNGRY;
        int size = 0;
        for (int i = 0; i < count; i++) size += p[27 + i];
        if (left() < size_t(27 + count + size)) return HUNGRY;
        if (!page) page = std::make_unique<ogg::Page>();
        ogg::Page& g = *page;
        memcpy(g.head, p, size_t(27 + count));
        memcpy(g.body, p + 27 + count, size_t(size));
        g.flags = p[5], g.count = count, g.size = size, g.serial = ogg::word(p + 14), g.sequence = ogg::word(p + 18);
        segment = count;  // nothing of it is read unless taken below
        if (!g.checksum_right()) {
            // A false page can be claimed at every few bytes, each as long as a page can be: after much of that, whole
            // claimed pages are stepped over
            waste += size + 4096;
            pos += waste > (8 << 20) ? size_t(27 + count + size) : 1;
            return SKIP;
        }
        waste = std::max(0ll, waste - size - 4096);
        pos += size_t(27 + count + size);
        const bool vorbis_head = g.size >= 30 && !memcmp(g.body, "\x01vorbis", 7);
        // A new stream, such as a new song; also one that begins before the last got as far as its sound
        if (g.first() && (ogg::is_head(g) || vorbis_head) && (stage == 0 || stage == 4 || g.serial != serial)) {
            drop_stream();
            serial = g.serial, is_vorbis = vorbis_head, stage = 1;
        } else {
            if (!stage || g.serial != serial) return SKIP;
            if (g.sequence != sequence + 1 || (open_packet && !g.continued())) packet.clear(), open_packet = skip_packet = false;
        }
        sequence = g.sequence;
        if (g.continued() && !open_packet) skip_packet = true;  // its start was not received
        segment = 0, offset = 0;
        return packets();
    }

    Step packets() {  // gather the page's next packet and use it
        const ogg::Page& g = *page;
        while (segment < g.count) {
            const size_t n = g.lacing()[segment++];
            if (!skip_packet) {
                const size_t most = stage == 2 ? MOST_TAGS : MOST_PACKET;
                if (packet.size() + n <= most) packet.insert(packet.end(), g.body + offset, g.body + offset + n);
                else if (stage != 2) packet.clear(), skip_packet = true;  // comments are only cut short
            }
            offset += n;
            open_packet = n == 255;
            if (open_packet) continue;
            const bool skipped = skip_packet;
            skip_packet = false;
            const Step step = skipped || !stage ? SKIP : use();
            packet.clear();
            if (step == SOUND) return SOUND;
        }
        return SKIP;
    }

    Step refused() {  // this stream cannot be decoded; a later one may
        if (is_vorbis) dry += REFUSED;
        drop_stream();
        return SKIP;
    }

    Step use() {
        const Byte* d = packet.data();
        const size_t n = packet.size();
        if (stage == 1) {
            if (is_vorbis) {
                // stb_vorbis sees a header made here from checked numbers
                if (n != 30 || ogg::word(d + 7) || d[11] < 1 || d[11] > 2 || ogg::word(d + 12) < 8000 || ogg::word(d + 12) > 96000 ||
                    (d[28] & 15) < 6 || d[28] >> 4 > 13 || (d[28] & 15) > d[28] >> 4)
                    return refused();
                id.assign(d, d + n);
            } else if (!ogg::parse(*page, opus_head)) {
                return refused();
            } else if (!may_build()) {
                return SKIP;
            } else if (!(opus = make_opus(opus_head))) {
                return refused();
            }
            preskip = opus_head.preskip;
            stage = 2;
        } else if (stage == 2) {
            const size_t magic = is_vorbis ? 7 : 8;
            if (n >= magic && !memcmp(d, is_vorbis ? "\x03vorbis" : "OpusTags", magic)) {
                const Str song = comment_song(d + magic, n - magic);
                if (!song.empty()) {
                    Lock hold(core->lock);
                    if (song != core->now_state.song) core->now_state.song = song, core->news();
                }
            }
            stage = is_vorbis ? 3 : 4;
        } else if (stage == 3) {
            if (!may_build()) return SKIP;
            if (!safe_setup(d, n, id[11])) return refused();
            // Its comment header is made here too: the station's is never seen by stb_vorbis
            std::vector<Byte> comments = {3, 'v', 'o', 'r', 'b', 'i', 's', 0, 0, 0, 0, 0, 0, 0, 0, 1};
            arena_pages.clear();
            paged(arena_pages, 2, id);
            paged(arena_pages, 0, comments);
            paged(arena_pages, 0, packet);
            arena.assign(ARENA / sizeof(long long), 0);
            int hz = 0, c = 0;
            vorbis = vorbis_open(arena_pages.data(), int(arena_pages.size()), reinterpret_cast<char*>(arena.data()), ARENA, &hz, &c);
            if (!vorbis) return refused();
            unit_rate = hz, unit_channels = c;
            stage = 4;
        } else if (is_vorbis) {
            if (!n || n > 65000) return SKIP;
            arena_pages.clear();
            paged(arena_pages, 0, packet);
            float** pcm = nullptr;
            int got = 0;
            vorbis_frame(vorbis, arena_pages.data(), int(arena_pages.size()), &pcm, &got);
            if (got <= 0 || got > 8192) return SKIP;
            const int c = id[11];
            unit.resize(size_t(got) * c);
            for (int i = 0; i < got; i++)
                for (int k = 0; k < c; k++) unit[size_t(i) * c + k] = tame(pcm[k][i]);
            unit_rate = int(ogg::word(&id[12])), unit_channels = c;
            return SOUND;
        } else {
            const int most = 5760, c = opus_head.channels;  // samples in the longest packet, 120 ms
            const int size = int(n);
            const int count = size && n <= size_t(opus_head.streams) * 61440 ? opus_packet_get_nb_samples(d, size, 48000) : 0;
            if (count <= 0 || count > most) return SKIP;  // an empty one would ask the decoder to make sound up
            unit.resize(size_t(most) * c);
            const int got = opus_multistream_decode_float(opus, d, size, unit.data(), most, 0);
            if (got <= 0) return SKIP;
            const int drop = std::min(preskip, got);
            preskip -= drop;
            unit.resize(size_t(got) * c);
            unit.erase(unit.begin(), unit.begin() + size_t(drop) * c);
            if (unit.empty()) return SKIP;
            for (float& v : unit) v = tame(v);
            unit_rate = 48000, unit_channels = c;
            return SOUND;
        }
        return SKIP;
    }

    // ---- handing out

    size_t queued() const { return channels ? (queue.size() - out_at) / channels : 0; }

    void take_unit() {  // unit goes into the queue, fading in after a silence
        if (out_at) queue.erase(queue.begin(), queue.begin() + out_at), out_at = 0;
        if (fade_in && unit_channels) {
            const int ramp = unit_rate / 200, n = std::min(ramp, int(unit.size()) / unit_channels);
            for (int i = 0; i < n; i++)
                for (int k = 0; k < unit_channels; k++) unit[size_t(i) * unit_channels + k] *= float(i) / float(ramp);
            fade_in = false;
        }
        queue.insert(queue.end(), unit.begin(), unit.end());
        faded = false;
    }
    void fade_out() {  // the last 5 ms of the queue, once
        if (faded) return;
        const int ramp = rate / 200, have = int(queued()), n = std::min(ramp, have);
        for (int i = 0; i < n; i++)
            for (int k = 0; k < channels; k++) queue[out_at + size_t(have - 1 - i) * channels + k] *= float(i) / float(ramp);
        faded = true, fade_in = true;
    }
    // The next part's rate and channels, if there is sound for one
    bool begin() {
        if (!switching && queued()) return true;
        if (!switching && produce() != MADE) return false;
        switching = false;
        rate = unit_rate, channels = unit_channels;
        queue.clear(), out_at = 0;
        fade_in = true;
        take_unit();
        return true;
    }

    int read(float* out, int frames, int hz, int c) {
        if (hz != rate || c != channels || (switching && !queued())) return 0;
        const size_t hold = size_t(rate / 200);  // kept back, so that it can be faded out if nothing follows
        int done = 0;
        bool ended = false;
        auto give = [&](size_t n) {
            n = std::min(n, size_t(frames - done));
            memcpy(out + done * channels, queue.data() + out_at, n * channels * sizeof(float));
            out_at += n * channels, done += int(n);
        };
        while (done < frames) {
            if (queued() > hold) {
                give(queued() - hold);
                continue;
            }
            if (!switching) {
                const Made made = produce();
                if (made == MADE && unit_rate == rate && unit_channels == channels) {
                    take_unit();
                    continue;
                }
                switching = made == MADE;
                ended = made == END;
            }
            fade_out();
            give(queued());
            break;
        }
        const int real = done;
        if (real) {
            Lock hold_lock(core->lock);
            core->now_state.heard += double(real) / rate;
        }
        if (ended && !real) {
            stop();
            return 0;
        }
        if (switching && !real) return 0;
        memset(out + done * channels, 0, size_t(frames - done) * channels * sizeof(float));
        return frames;
    }
};

namespace {

struct Station : Raw {  // what part() hands out: one rate and channel count
    std::shared_ptr<Radio::Feed> feed;
    int read(float* out, int frames) override { return feed->read(out, frames, rate, channels); }
    bool seek(long long) override { return true; }  // there is no going back in a live stream
    long long length() override { return -1; }
};

}  // namespace

// ---------------------------------------------------------------- the radio

Radio::Radio(void* window, const Str& address, Home home) : core(std::make_shared<Core>()), feed(std::make_shared<Feed>(core)) {
    core->window = window, core->address = address, core->home = home;
    core->taken = core->ready = core->written = uint64_t(radio_rules.bytes);
    core->now_state.heard = core->good_from = radio_rules.heard;
    Net* net = new Net;
    net->core = core;
    threads++;
    const HANDLE thread = CreateThread(nullptr, 256 * 1024, network, net, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread) CloseHandle(thread);
    else {
        delete net;
        threads--;
        core->fail(L"Windows could not start the radio");
    }
}

Radio::~Radio() {
    Lock hold(core->lock);
    core->dead = true;  // from here on nothing is posted
    core->end();
}

std::unique_ptr<Raw> Radio::part() {
    if (!feed->begin()) return nullptr;
    auto one = std::make_unique<Station>();
    one->feed = feed, one->rate = feed->rate, one->channels = feed->channels;
    return one;
}

bool Radio::over() const {
    Lock hold(core->lock);
    return core->phase() == RadioPhase::Failed;
}

RadioState Radio::state() const {
    Lock hold(core->lock);
    core->posted = false;
    RadioState s = core->now_state;
    s.phase = core->phase();
    return s;
}

int radio_threads() { return threads; }
int radio_builds() { return builds; }

size_t radio_buffered(const Radio& radio) {
    Lock hold(radio.core->lock);
    return size_t(radio.core->ready - radio.core->taken);
}
