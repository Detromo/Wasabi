// What the decoders of files share with the radio (radio.cpp): Ogg's page header and checksum, the Opus header, and the
// decoders that are fed one frame at a time. For aac.cpp, opus.cpp and radio.cpp only.
#pragma once
#include <opus_multistream.h>
#include <string.h>
#include <vector>
#include "audio_private.h"

namespace ogg {

using Byte = unsigned char;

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
inline constexpr Crc CRC;

inline unsigned word(const Byte* b) { return unsigned(b[0]) | unsigned(b[1]) << 8 | unsigned(b[2]) << 16 | unsigned(b[3]) << 24; }

struct Page {
    long long at = 0, end = 0, granule = -1;  // granule -1: none, or a lie
    int flags = 0, count = 0, size = 0;       // count: of lacing values; size: of the body
    unsigned serial = 0, sequence = 0;
    Byte head[27 + 255], body[255 * 255];
    const Byte* lacing() const { return head + 27; }
    bool continued() const { return flags & 1; }
    bool first() const { return flags & 2; }
    bool last() const { return flags & 4; }
    // The end of the stream, which may be marked on a page of its own. One with sound and no believable position is not it.
    bool closes() const { return last() && (granule >= 0 || !size); }
    bool checksum_right() const {  // head and body hold the whole page
        const Byte none[4] = {};
        unsigned crc = CRC.add(0, head, 22);
        crc = CRC.add(CRC.add(crc, none, 4), head + 26, 1 + count);
        return CRC.add(crc, body, size) == word(head + 22);
    }
};

struct Head {  // of an Opus stream
    int channels = 0, preskip = 0, gain = 0, streams = 1, coupled = 0;
    Byte map[8]{};
};

inline bool is_head(const Page& p) { return p.size >= 8 && !memcmp(p.body, "OpusHead", 8); }

// Only channel families 0 and 1: up to 8 speakers.
inline bool parse(const Page& page, Head& head) {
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

}  // namespace ogg

// opus.cpp: a decoder at 48 kHz whose channels come out in Windows' order, with the header's gain. null: refused
OpusMSDecoder* make_opus(const ogg::Head&);

// aac.cpp: Windows' AAC decoder, fed raw frames (without their ADTS headers). Use it on one
// thread at a time; it may be destroyed on any.
class AacFrames {
public:
    // config: AudioSpecificConfig. null: Windows cannot decode it
    static std::unique_ptr<AacFrames> create(const std::vector<unsigned char>& config, unsigned rate, int channels);
    ~AacFrames();
    // Puts one frame in, unless it is too large to be one. out gets what comes out, in the rate and channels given
    bool decode(const unsigned char* frame, unsigned size, std::vector<float>& out, int& rate, int& channels);

private:
    struct Impl;
    explicit AacFrames(Impl*);
    Impl* me;
};

extern "C" {  // miniaudio.c: stb_vorbis fed one page at a time, in memory that is the caller's. Nothing to close.
// data: the three header pages. null: refused, or it would need more memory than the arena can spare
void* vorbis_open(const unsigned char* data, int size, char* arena, int arena_size, int* rate, int* channels);
// Returns the bytes used of data (one page); out[channel][sample] gets *samples of sound
int vorbis_frame(void*, const unsigned char* data, int size, float*** out, int* samples);
}
