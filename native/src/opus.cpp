// Ogg Opus (RFC 7845) through libopus, with our own Ogg reader. Always 48 kHz. Files are untrusted: every size is checked,
// every loop goes forward in the file, and what a damaged file makes us read twice has a limit.
#include "audio_private.h"
#include <opus_multistream.h>
#include <string.h>
#include <algorithm>

#ifndef FALSE_PAGE  // tests define it, to count the bytes checksummed for nothing
#define FALSE_PAGE(bytes) ((void)0)
#endif

namespace {

using Byte = unsigned char;
using Id = unsigned;  // a stream's serial number

constexpr int HZ = 48000, LONGEST = 5760;          // samples in the longest packet, 120 ms
// Decoded and dropped before a jump's target. RFC 7845 asks 80 ms, after which music still differs audibly in places; after
// 400 ms it is the same as playing straight through.
constexpr int ROLL = HZ * 2 / 5;
constexpr size_t MOST_LINKS = 4096;                // of a chained file
constexpr long long MOST_HEADERS = 32 << 20;       // bytes of comment header gone through; pictures can be large
constexpr int STREAM_PACKET = 61440;               // no valid packet of one stream is longer
constexpr long long FAR_ON = 1ll << 52;            // positions beyond this are lies; so are sums with them
constexpr long long MOST_WASTE = 8 << 20;          // checksummed for nothing before false pages are given up on
constexpr long long SMALL = 8 << 20;               // bytes of a file whose every page header is looked at when opened

struct Crc {
    unsigned t[256];
    constexpr Crc() : t() {
        for (unsigned i = 0; i < 256; i++) {
            unsigned r = i << 24;
            for (int k = 0; k < 8; k++) r = r << 1 ^ (r & 0x80000000u ? 0x04c11db7u : 0);
            t[i] = r;
        }
    }
    unsigned add(unsigned crc, const Byte* data, int n) const {
        for (int i = 0; i < n; i++) crc = crc << 8 ^ t[(crc >> 24 ^ data[i]) & 255];
        return crc;
    }
};
constexpr Crc CRC;

unsigned word(const Byte* b) { return unsigned(b[0]) | unsigned(b[1]) << 8 | unsigned(b[2]) << 16 | unsigned(b[3]) << 24; }

// ---------------------------------------------------------------- pages

struct Page {
    long long at = 0, end = 0, granule = -1;  // granule -1: none, or a lie
    int flags = 0, count = 0, size = 0;       // count: of lacing values; size: of the body
    Id serial = 0, sequence = 0;
    Byte head[27 + 255], body[255 * 255];
    const Byte* lacing() const { return head + 27; }
    bool continued() const { return flags & 1; }
    bool first() const { return flags & 2; }
    bool last() const { return flags & 4; }
    // The end of the stream, which may be marked on a page of its own. One with sound and no believable position is not it.
    bool closes() const { return last() && (granule >= 0 || !size); }
};

struct Pages {
    FILE* file;
    long long size = 0, here = -1, waste = 0;  // waste: bytes of pages that turned out to be false
    bool failed = false;                       // the disk could not be read
    Page page;

    explicit Pages(FILE* f) : file(f) {
        if (!_fseeki64(f, 0, SEEK_END)) size = std::max(0ll, _ftelli64(f));
    }
    bool get(long long at, void* to, int n) {
        if (at < 0 || n < 0 || at > size - n) return false;
        if (at != here && _fseeki64(file, at, SEEK_SET)) return here = -1, failed = true, false;
        if (fread(to, 1, size_t(n), file) != size_t(n)) {
            if (ferror(file)) failed = true, clearerr(file);
            here = -1;
            return false;
        }
        here = at + n;
        return true;
    }
    // The page's header alone: enough to step over it.
    bool header(long long at) {
        Byte* h = page.head;
        if (!get(at, h, 27) || memcmp(h, "OggS", 4) || h[4] || !get(at + 27, h + 27, h[26])) return false;
        page.at = at, page.flags = h[5], page.count = h[26], page.size = 0;
        for (int i = 0; i < page.count; i++) page.size += page.lacing()[i];
        page.end = at + 27 + page.count + page.size;
        const unsigned long long granule = word(h + 6) | static_cast<unsigned long long>(word(h + 10)) << 32;
        page.granule = granule < FAR_ON ? static_cast<long long>(granule) : -1;
        page.serial = word(h + 14), page.sequence = word(h + 18);
        return page.end <= size;
    }
    // The whole page, if its checksum is right.
    bool load(long long at) {
        if (!header(at) || !get(at + 27 + page.count, page.body, page.size)) return false;
        const Byte none[4] = {};
        unsigned crc = CRC.add(0, page.head, 22);
        crc = CRC.add(CRC.add(crc, none, 4), page.head + 26, 1 + page.count);
        if (CRC.add(crc, page.body, page.size) == word(page.head + 22)) return true;
        waste += std::max(page.end - at, 4096ll);  // even a tiny one costs a read
        FALSE_PAGE(page.end - at);
        return false;
    }
    // The next good page that begins at from or later, before to. Loads it.
    bool find(long long from, long long to) {
        Byte chunk[4096];
        for (long long at = std::max(0ll, from); at < to && at <= size - 27;) {
            const int n = int(std::min<long long>(sizeof chunk, size - at));
            if (!get(at, chunk, n)) return false;
            for (int i = 0; i + 4 <= n; i++) {
                if (chunk[i] != 'O' || memcmp(chunk + i, "OggS", 4)) continue;
                // A crafted file can hold a false page at every few bytes, each as long as a page can be
                if (at + i >= to || waste > std::min(2 * size, MOST_WASTE) + (1 << 22)) return false;
                if (load(at + i)) return true;
            }
            at += n - 3;
        }
        return false;
    }
    bool cut_off(long long at) {  // a page begins here and the file ends before it does
        Byte start[4];
        const int n = int(std::clamp<long long>(size - at, 0, 4));
        return n && get(at, start, n) && !memcmp(start, "OggS", size_t(n)) && !load(at);
    }
};

// ---------------------------------------------------------------- the stream's own header

struct Head {
    int channels = 0, preskip = 0, gain = 0, streams = 1, coupled = 0;
    Byte map[8]{};
};

bool is_head(const Page& p) { return p.size >= 8 && !memcmp(p.body, "OpusHead", 8); }

// Only channel families 0 and 1: up to 8 speakers.
bool parse(const Page& page, Head& head) {
    int n = 0;
    for (int i = 0; i < page.count; i++) {
        n += page.lacing()[i];
        if (page.lacing()[i] < 255) break;
    }
    const Byte* p = page.body;
    if (!is_head(page) || n < 19 || p[8] > 15) return false;
    const int family = p[18];
    head.channels = p[9], head.preskip = p[10] | p[11] << 8, head.gain = short(p[16] | p[17] << 8);
    if (family == 0) {
        head.streams = 1, head.coupled = head.channels - 1;
        head.map[0] = 0, head.map[1] = 1;
        return head.channels == 1 || head.channels == 2;
    }
    if (family != 1 || head.channels < 1 || head.channels > 8 || n < 21 + head.channels) return false;
    head.streams = p[19], head.coupled = p[20];
    if (head.streams < 1 || head.streams > 8 || head.coupled > head.streams) return false;
    for (int i = 0; i < head.channels; i++) {
        head.map[i] = p[21 + i];
        if (head.map[i] != 255 && head.map[i] >= head.streams + head.coupled) return false;
    }
    return true;
}

// The first pages of a file, and of each link of a chain, name its streams. The Opus one among them is loaded.
bool find_opus(Pages& pages, long long at) {
    for (int i = 0; i < 16 && pages.load(at) && pages.page.first(); i++, at = pages.page.end)
        if (is_head(pages.page)) return true;
    return false;
}

// ---------------------------------------------------------------- packets

struct Link {
    long long begin = 0, end = 0, data = 0;    // places in the file; data: the first page of sound
    long long final_at = -1, earlier_at = -1;  // the last two pages that end a packet
    long long start = 0, length = 0, before = 0;  // start: position of the first sample; before: samples of earlier links
    long long stop = 0;                        // position where its sound ends
    Id serial = 0;
    bool marked = false;                       // one of its pages says that the stream ends
    bool ends = false;                         // and the sound up to there is known
    bool flawed = false, lost = false;         // damage in its headers; something is missing after it
    Head head;
};

// The packets of one stream, in order, from one place on.
struct Cursor {
    Pages& pages;
    std::vector<Byte> packet;
    long long next = 0, limit = 0, jumped = -1;  // jumped: after a loss, the position before this page's first packet
    long long granule = -1;                      // of the page the packet ended on
    size_t most = 0, offset = 0;
    Id serial = 0, sequence = 0;
    int segment = 0;
    bool loaded = false, open = false, skip = false, done = false, over = false, damaged = false;

    explicit Cursor(Pages& p) : pages(p) {}

    void start(const Link& link, long long at) {
        next = at, limit = link.end, serial = link.serial;
        most = size_t(link.head.streams) * STREAM_PACKET;
        packet.clear();
        jumped = granule = -1, segment = 0;
        loaded = open = skip = done = over = false;
        pages.page.count = 0;
    }
    bool turn() {  // load the stream's next page
        while (next < limit) {
            if (!pages.load(next)) {
                const long long from = next;
                if (!pages.find(from + 1, limit)) return next = limit, false;
                damaged = true;
            }
            next = pages.page.end;
            if (pages.page.serial == serial) return true;
        }
        return false;
    }
    // Samples of the packets that lie wholly on the page
    static long long whole(const Page& p) {
        long long all = 0;
        bool part = p.continued();
        for (int i = 0, from = 0, size = 0; i < p.count; i++) {
            size += p.lacing()[i];
            if (p.lacing()[i] == 255) continue;
            if (!part && size) all += std::max(0, opus_packet_get_nb_samples(p.body + from, size, HZ));
            part = false, from += size, size = 0;
        }
        return all;
    }
    void page() {  // take in the page just loaded
        const Page& p = pages.page;
        const bool lost = loaded && p.sequence != sequence + 1;
        sequence = p.sequence;
        if (lost || (loaded && open && !p.continued())) damaged = true, packet.clear(), open = skip = false;
        if (p.continued() && !open) skip = true;  // its start is lost, or before the place started from
        if (lost && p.granule >= 0) jumped = std::max(0ll, p.granule - whole(p));
        loaded = true, segment = 0, offset = 0, done = p.last();
    }
    bool read() {  // the next packet into `packet`; false: no more
        if (over) packet.clear(), over = false;
        for (;;) {
            if (segment >= pages.page.count) {
                if (done) return false;
                const long long from = next;
                const bool had = damaged;
                damaged = false;
                if (!turn()) return damaged |= had, false;
                const bool gap = damaged && pages.page.at != from;  // bytes were passed over
                damaged |= had;
                page();
                if (gap && pages.page.granule >= 0) jumped = std::max(0ll, pages.page.granule - whole(pages.page));
                continue;
            }
            const int n = pages.page.lacing()[segment++];
            if (!skip) {
                if (packet.size() + size_t(n) > most) skip = damaged = true, packet.clear();
                else packet.insert(packet.end(), pages.page.body + offset, pages.page.body + offset + n);
            }
            offset += size_t(n);
            open = n == 255;
            if (open) continue;
            if (skip) {
                skip = false, packet.clear();
                continue;
            }
            granule = pages.page.granule;
            over = true;
            return true;
        }
    }
    bool last_of_page() const {
        for (int i = segment; i < pages.page.count; i++)
            if (pages.page.lacing()[i] < 255) return false;
        return true;
    }
    // Start at a page, after the last packet that ends on it: its granule is where the next one begins.
    bool start_after(const Link& link, long long at) {
        start(link, at);
        if (!turn()) return false;
        page();
        jumped = -1;
        int after = 0;
        for (int i = 0; i < pages.page.count; i++)
            if (pages.page.lacing()[i] < 255) after = i + 1;
        for (; segment < after; segment++) offset += pages.page.lacing()[segment];
        open = skip = false;
        return true;
    }
};

// ---------------------------------------------------------------- the links of a file

struct Index {
    Pages pages;
    std::vector<Link> links;
    long long total = 0;

    explicit Index(FILE* f) : pages(f) {}

    // for_length: only the listed length is wanted, so no walk through a file whose two ends agree. A chain whose links
    // share one serial number then lists a wrong length until it is opened.
    bool open(bool for_length = false) {
        if (!find_opus(pages, 0)) return false;
        Link one;
        one.serial = pages.page.serial, one.end = pages.size;
        if (!parse(pages.page, one.head)) return false;
        // Going through every page also finds links that share one serial number, but would read all of a large file
        if ((for_length || pages.size > SMALL) && tail(one)) links.push_back(one);
        else walk();
        if (links.empty()) return false;
        for (Link& link : links) measure(link);
        return true;
    }

private:
    // The end of an ordinary file, from its last pages. false: another stream ends it, so it may be a chain.
    bool tail(Link& link) {
        for (long long window = 1 << 17;; window *= 8) {
            const long long from = std::max(0ll, pages.size - window);
            long long after = from;
            Id serial = 0;
            link.final_at = link.earlier_at = -1;
            link.marked = false;
            for (long long at = from; pages.find(at, pages.size); at = after) {
                const Page& p = pages.page;
                after = p.end, serial = p.serial;
                if (p.serial != link.serial) continue;
                link.marked |= p.closes();
                if (p.granule >= 0) link.earlier_at = link.final_at, link.final_at = p.at;
            }
            if (link.final_at < 0 && from && window < 1 << 23) continue;
            link.lost = pages.cut_off(after);
            return link.final_at >= 0 && serial == link.serial;
        }
    }
    void walk() {  // the headers of all pages; only a link's first page is checked here
        pages.waste = 0;
        Link* link = nullptr;
        bool group = false;  // among the first pages of a link
        bool early = false;  // damage before the first link
        auto lose = [&] {
            if (links.empty()) early = true;
            else links.back().lost = true;
        };
        for (long long at = 0; at < pages.size;) {
            if (!pages.header(at)) {
                if (!pages.find(at + 1, pages.size)) {
                    if (pages.cut_off(at) || pages.failed) lose();
                    break;
                }
                lose();
                at = pages.page.at;
            }
            const Page& p = pages.page;
            const long long after = p.end;
            // Only a right checksum makes it a first page: a damaged page of sound must not end the link it is in
            const bool marked = p.first(), first = marked && pages.load(at);
            if (marked && !first) lose();  // if it did begin a link, that one is left out
            if (first) {
                if (!group && link) link->end = at, link = nullptr;
                group = true;
                Head head;
                if (!link && parse(p, head)) {
                    if (links.size() >= MOST_LINKS) {
                        lose();
                        break;
                    }
                    link = &links.emplace_back();
                    link->begin = at, link->end = pages.size, link->serial = p.serial, link->head = head;
                    link->flawed = early;
                } else if (!link && is_head(p)) lose();  // Opus that is refused
            } else {
                group = false;
                if (link && p.serial == link->serial) {
                    link->marked |= p.closes();
                    if (p.granule >= 0) link->earlier_at = link->final_at, link->final_at = at;
                }
            }
            at = after;
        }
    }
    // Where the sound begins, where it starts to count, and how long it is.
    void measure(Link& link) {
        Cursor cursor(pages);
        // Over the comment header, which ends with a page. It is not kept.
        link.data = link.end;
        cursor.start(link, link.begin);
        for (int number = 0; cursor.turn();) {
            const Page& p = pages.page;
            if (p.first()) continue;
            for (int i = 0; i < p.count; i++) number += p.lacing()[i] < 255;
            if (number) link.data = p.end;
            if (number || p.end - link.begin > MOST_HEADERS) break;
        }
        link.flawed |= cursor.damaged;  // decoding starts behind the headers and would not come across it
        // The first page that ends a packet says where its sound ends; what its packets hold says where it began
        cursor.start(link, link.data);
        for (long long held = 0; cursor.read();) {
            if (!cursor.packet.empty())
                held += std::max(0, opus_packet_get_nb_samples(cursor.packet.data(), int(cursor.packet.size()), HZ));
            if (cursor.last_of_page() && cursor.granule >= 0) {
                link.start = std::max(0ll, cursor.granule - held);
                break;
            }
            if (pages.page.end - link.data > MOST_HEADERS) break;  // no honest file waits this long for a position
        }
        for (long long at : {link.final_at, link.earlier_at}) {
            if (at < 0 || !pages.load(at) || pages.page.granule < 0) continue;
            link.ends = link.marked && at == link.final_at;
            const long long most = std::max(0ll, link.end - link.data) * 2880;  // two bytes can be a packet of 120 ms
            link.length = std::clamp(pages.page.granule - link.start - link.head.preskip, 0ll, most);
            // Less than the pre-skip can be all there is
            link.stop = std::clamp(pages.page.granule, link.start, link.start + link.head.preskip + link.length);
            break;
        }
        link.before = total;
        total += link.length;
    }
};

// ---------------------------------------------------------------- decoding

class Opus : public Raw {
    FILE* file;
    Index index;
    Cursor cursor{index.pages};
    OpusMSDecoder* decoder = nullptr;
    size_t at = 0;                      // the link being decoded
    long long position = 0;             // of the next sample to decode, counted as the pages count
    long long target = 0;               // samples before this one are dropped
    std::vector<float> pcm, ready;      // one packet as decoded; and in the channels that go out
    size_t from = 0;                    // what of ready has gone out

public:
    explicit Opus(FILE* f) : file(f), index(f) {
        rate = HZ;
        if (!index.open()) return;
        channels = index.links[0].head.channels;
        enter(0);
    }
    ~Opus() override {
        if (decoder) opus_multistream_decoder_destroy(decoder);
        fclose(file);
    }
    long long length() override { return index.total; }

    int read(float* out, int frames) override {
        int done = 0;
        while (done < frames && (from < ready.size() || fill())) {
            const int n = int(std::min<size_t>(size_t(frames - done), (ready.size() - from) / size_t(channels)));
            memcpy(out + done * channels, &ready[from], size_t(n * channels) * sizeof(float));
            from += size_t(n * channels), done += n;
        }
        broken |= cursor.damaged;
        return done;
    }
    bool seek(long long frame) override {
        ready.clear(), from = 0;
        index.pages.waste = 0;
        frame = std::clamp(frame, 0ll, index.total);
        size_t i = std::upper_bound(index.links.begin(), index.links.end(), frame,
                                    [](long long f, const Link& l) { return f < l.before; }) - index.links.begin() - 1;
        if (!enter(i)) return false;
        const Link& link = index.links[i];
        target = link.start + link.head.preskip + (frame - link.before);
        const long long want = target - ROLL;
        if (want <= link.start) return true;
        // Halve the file until near, then go on page by page to the last page that ends before `want`
        Pages& pages = index.pages;
        long long low = link.data, high = link.end, best = -1, reached = 0;
        while (high - low > 1 << 16) {
            const long long middle = low + (high - low) / 2;
            bool found = pages.find(middle, high);
            while (found && (pages.page.serial != link.serial || pages.page.granule < 0)) found = pages.find(pages.page.end, high);
            if (found && pages.page.granule <= want) low = pages.page.at;
            else high = middle;
        }
        for (long long p = low; p < link.end && (pages.load(p) || pages.find(p + 1, link.end)); p = pages.page.end) {
            if (pages.page.serial != link.serial || pages.page.granule < 0) continue;
            if (pages.page.granule > want) break;
            best = pages.page.at, reached = pages.page.granule;
        }
        if (best >= 0 && cursor.start_after(link, best)) position = reached;
        else cursor.start(link, link.data);
        return true;
    }

private:
    bool enter(size_t i) {  // a link from its start, with a fresh decoder
        at = i;
        if (decoder) opus_multistream_decoder_destroy(decoder), decoder = nullptr;
        if (i >= index.links.size()) return false;
        const Link& link = index.links[i];
        const Head& h = link.head;
        // Vorbis order to left, right, centre, bass, then pairs: what Reader::fetch expects. A lone rear centre last.
        static const Byte ORDER[8][8] = {{0}, {0, 1}, {0, 2, 1}, {0, 1, 2, 3}, {0, 2, 1, 3, 4}, {0, 2, 1, 5, 3, 4},
                                         {0, 2, 1, 6, 3, 4, 5}, {0, 2, 1, 7, 5, 6, 3, 4}};
        Byte map[8];
        for (int k = 0; k < h.channels; k++) map[k] = h.map[ORDER[h.channels - 1][k]];
        int error = OPUS_OK;
        decoder = opus_multistream_decoder_create(HZ, h.channels, h.streams, h.coupled, map, &error);
        if (!decoder || opus_multistream_decoder_ctl(decoder, OPUS_SET_GAIN(h.gain)) != OPUS_OK) return broken = true, false;
        position = link.start;
        target = link.start + h.preskip;
        cursor.start(link, link.data);
        return true;
    }
    bool fill() {  // decode into ready; false: the end
        ready.clear(), from = 0;
        while (decoder && at < index.links.size()) {
            const Link& link = index.links[at];
            const long long stop = link.stop;
            broken |= link.flawed;
            index.pages.failed = false;  // what could not be read while opening is said when playing gets there
            const bool more = position < stop && cursor.read();
            broken |= index.pages.failed || cursor.damaged;
            if (!more) {
                // Without its end page, or with less sound than that page promised, the link was cut short
                if (position < stop || !link.ends || link.lost) broken = true;
                else if (link.end == index.pages.size && followed()) broken = true;
                enter(at + 1);
                continue;
            }
            if (cursor.jumped >= 0) position = std::max(position, cursor.jumped), cursor.jumped = -1;
            const Byte* data = cursor.packet.data();
            const int size = int(cursor.packet.size()), c = link.head.channels;
            const int samples = size ? opus_packet_get_nb_samples(data, size, HZ) : 0;
            if (samples <= 0 || samples > LONGEST) {  // not Opus; an empty one would ask the decoder to make sound up
                broken = true;
                continue;
            }
            pcm.resize(size_t(LONGEST) * c);
            int n = opus_multistream_decode_float(decoder, data, size, pcm.data(), LONGEST, 0);
            if (n <= 0) {
                broken = true;
                n = samples;
                std::fill(pcm.begin(), pcm.begin() + n * c, 0.f);
            }
            const long long first = std::max(position, target), last = std::min(position + n, stop), was = position;
            position += n;
            if (last <= first) continue;
            give(&pcm[size_t(first - was) * c], int(last - first), c);
            return true;
        }
        return false;
    }
    // A large chain with one serial number was taken for one link: then another begins behind the end of what was played.
    bool followed() {
        Pages& pages = index.pages;
        if (pages.size <= SMALL) return false;
        for (long long p = cursor.next; pages.header(p); p = pages.page.end)
            if (pages.page.first()) return true;
        return false;
    }
    void give(float* in, int n, int c) {  // into ready, in as many channels as the file began with
        // A header's gain can be huge, and one number that is none would stay in the equalizer for ever
        for (int i = 0; i < n * c; i++) in[i] = in[i] == in[i] ? std::clamp(in[i], -8.f, 8.f) : 0;
        if (c == channels) {
            ready.assign(in, in + n * c);
            return;
        }
        ready.assign(size_t(n) * channels, 0);
        float* out = ready.data();
        for (int i = 0; i < n; i++, in += c, out += channels) {
            float l = in[0], r = c > 1 ? in[1] : l;
            if (c > 2) {  // as Reader::fetch mixes down
                float share = 1;
                if (c != 4) l += .7f * in[2], r += .7f * in[2], share += .7f;
                for (int k = c == 4 ? 2 : c == 5 ? 3 : 4; k + 1 < c; k += 2) l += .7f * in[k], r += .7f * in[k + 1], share += .7f;
                l /= share, r /= share;
            }
            if (channels == 1) out[0] = (l + r) / 2;
            else {
                // Reader::fetch mixes more than two channels down and divides by the sum of its shares: make up for it
                const float up = channels < 3 ? 1.f : channels == 3 || channels == 4 ? 1.7f : channels < 8 ? 2.4f : 3.1f;
                out[0] = l * up, out[1] = r * up;
            }
        }
    }
};

}  // namespace

bool is_opus(FILE* f) {
    auto pages = std::make_unique<Pages>(f);
    const bool yes = find_opus(*pages, 0);
    _fseeki64(f, 0, SEEK_SET);
    return yes;
}

std::unique_ptr<Raw> open_opus(FILE* f) {  // takes the file over
    auto opus = std::make_unique<Opus>(f);
    if (!opus->channels) return nullptr;
    return opus;
}

double opus_seconds(FILE* f) {  // from the first and last pages, without setting up a decoder; a chain needs more
    auto index = std::make_unique<Index>(f);
    const double seconds = index->open(true) ? double(index->total) / HZ : -1;
    _fseeki64(f, 0, SEEK_SET);
    return seconds;
}
