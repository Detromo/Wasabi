// Titles, artists and ReplayGain from the files themselves. Reads only the few KB around them: sound and pictures are
// skipped. Every size in a file may be a lie, so all reading goes through File, which has a limit.
#include "core.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <cwctype>

namespace {

using Byte = unsigned char;
constexpr size_t MOST = 8192;  // bytes of one text; the rest is cut off

uint32_t big(const Byte* b) { return uint32_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3]; }
uint32_t little(const Byte* b) { return uint32_t(b[3]) << 24 | b[2] << 16 | b[1] << 8 | b[0]; }
uint32_t seven(const Byte* b) { return (b[0] & 127u) << 21 | (b[1] & 127u) << 14 | (b[2] & 127u) << 7 | (b[3] & 127u); }

class File {
public:
    uint64_t size = 0;
    explicit File(const Str& path) {
        handle = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_RANDOM_ACCESS, nullptr);
        LARGE_INTEGER end;
        if (handle != INVALID_HANDLE_VALUE && GetFileType(handle) == FILE_TYPE_DISK && GetFileSizeEx(handle, &end))
            size = uint64_t(end.QuadPart);
    }
    ~File() {
        if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;

    bool get(uint64_t at, void* to, size_t count) {  // all of it or false
        if (at > size || count > size - at) return false;
        for (Byte* out = static_cast<Byte*>(to); count;) {
            if (at < start || at >= start + filled) {
                OVERLAPPED where = {};
                where.Offset = DWORD(at);
                where.OffsetHigh = DWORD(at >> 32);
                filled = 0;
                if (!reads || !ReadFile(handle, buffer, sizeof buffer, &filled, &where) || !filled) return false;
                reads--;
                start = at;
            }
            size_t part = std::min(count, size_t(start + filled - at));
            memcpy(out, buffer + (at - start), part);
            out += part, at += part, count -= part;
        }
        return true;
    }

private:
    HANDLE handle;
    Byte buffer[4096];
    uint64_t start = 0;
    DWORD filled = 0;
    int reads = 4000;  // 16 MB in all; no honest file needs more
};

// ---------------------------------------------------------------- texts

Str decode(const Byte* data, size_t size, UINT page, DWORD flags = 0) {
    Str out;
    int need = size ? MultiByteToWideChar(page, flags, reinterpret_cast<const char*>(data), int(size), nullptr, 0) : 0;
    if (need <= 0) return out;
    out.resize(size_t(need));
    MultiByteToWideChar(page, flags, reinterpret_cast<const char*>(data), int(size), out.data(), need);
    return out;
}

Str guess(const Byte* data, size_t size) {  // where the encoding is not written down
    Str out = decode(data, size, CP_UTF8, MB_ERR_INVALID_CHARS);
    return out.empty() ? decode(data, size, CP_ACP) : out;
}

Str utf16(const Byte* data, size_t size, bool big_first) {
    Str out;
    for (size_t i = 0; i + 1 < size; i += 2) out += wchar_t(big_first ? data[i] << 8 | data[i + 1] : data[i + 1] << 8 | data[i]);
    return out;
}

void join(Str& to, const Str& values) {  // values are separated by nulls; to gets them as "one, two"
    for (size_t i = 0, end; i < values.size(); i = end + 1) {
        end = std::min(values.find(L'\0', i), values.size());
        Str one;
        for (size_t k = i; k < end; k++) {
            wchar_t c = values[k];
            if (c == L'\t' || c == L'\n' || c == L'\r') c = L' ';
            bool control = c < 32 || (c >= 127 && c < 160) || c == 0x2028 || c == 0x2029 || c == 0xFEFF;
            if (!control && (c != L' ' || !one.empty())) one += c;
        }
        while (!one.empty() && one.back() == L' ') one.pop_back();
        if (one.empty() || to.size() > 1000) continue;
        if (!to.empty()) to += L", ";
        to += one;
    }
}

struct Result {
    Tags tags;
    float gain[2] = {NAN, NAN}, peak[2] = {NAN, NAN};  // of the track, of the album
    float r128[2] = {NAN, NAN};                        // Opus's own gains, as ReplayGain

    void text(Str& to, const Str& values) {  // the first place that has it wins
        if (to.empty()) join(to, values);
    }
    void number(const Str& text) {  // "3" or "3/12"
        long value = wcstol(text.c_str(), nullptr, 10);
        if (!tags.number && value > 0 && value < 10000) tags.number = int(value);
    }
    void gains(const Str& name, Str value) {  // other names are ignored
        static const wchar_t* const NAMES[] = {L"track_gain", L"album_gain", L"track_peak", L"album_peak"};
        if (_wcsnicmp(name.c_str(), L"replaygain_", 11)) return;
        std::replace(value.begin(), value.end(), L',', L'.');
        wchar_t* end;
        double number = _wcstod_l(value.c_str(), &end, nullptr);
        if (end == value.c_str() || !std::isfinite(number)) return;
        for (int i = 0; i < 4; i++) {
            if (_wcsicmp(name.c_str() + 11, NAMES[i])) continue;
            if (i < 2 ? std::abs(number) <= 60 : number > 0 && number <= 100) (i < 2 ? gain : peak)[i % 2] = float(number);
        }
    }
    void loudness(const Str& name, const Str& value) {  // a whole number of 1/256 dB against -23 LUFS
        const bool track = !_wcsicmp(name.c_str(), L"R128_TRACK_GAIN");
        if (!track && _wcsicmp(name.c_str(), L"R128_ALBUM_GAIN")) return;
        wchar_t* end;
        long number = wcstol(value.c_str(), &end, 10);
        if (end == value.c_str() || *end || number < -32768 || number > 32767) return;
        const float db = float(number) / 256 + 5;  // ReplayGain aims 5 dB higher, at -18
        if (std::abs(db) <= 60) r128[track ? 0 : 1] = db;
    }
    Tags finish() {
        for (int i = 0; i < 2; i++)
            if (std::isnan(gain[i])) gain[i] = r128[i];  // ReplayGain tags win
        tags.gain = std::isnan(gain[0]) ? gain[1] : gain[0];
        tags.peak = std::isnan(peak[0]) ? peak[1] : peak[0];
        tags.album_gain = std::isnan(gain[1]) ? gain[0] : gain[1];
        tags.album_peak = std::isnan(peak[1]) ? peak[0] : peak[1];
        return std::move(tags);
    }
};

// ---------------------------------------------------------------- ID3

class Id3Bytes {  // the inside of a tag. Older tags may have a 0 after every FF, which is not counted in any size
public:
    uint64_t at, end;
    bool stuffed = false;
    Id3Bytes(File& f, uint64_t from, uint64_t to) : at(from), end(to), file(f) {}

    size_t read(Byte* to, size_t count) {  // fewer: the end
        if (!stuffed) {
            count = size_t(std::min<uint64_t>(count, end - at));
            if (!file.get(at, to, count)) return 0;
            at += count;
            return count;
        }
        for (size_t i = 0; i < count; i++)
            if (!next(to[i])) return i;
        return count;
    }
    bool skip(uint64_t count) {
        if (!stuffed) return count <= end - at && (at += count, true);
        for (Byte b; count; count--)
            if (!next(b)) return false;
        return true;
    }

private:
    File& file;
    bool after_ff = false;
    bool next(Byte& b) {
        if (at >= end || !file.get(at++, &b, 1)) return false;
        if (after_ff && !b && (at >= end || !file.get(at++, &b, 1))) return false;
        after_ff = b == 0xFF;
        return true;
    }
};

bool frame_name(const Byte* b, size_t size) {
    for (size_t i = 0; i < size; i++)
        if (!((b[i] >= 'A' && b[i] <= 'Z') || (b[i] >= '0' && b[i] <= '9'))) return false;
    return true;
}

Str frame_text(const Byte* data, size_t size) {
    if (size < 2 || data[0] > 3) return Str();
    int kind = *data++;
    size--;
    if (kind == 0) return decode(data, size, 1252);
    if (kind == 3) return decode(data, size, CP_UTF8);
    bool marked = size > 1 && data[0] == 0xFE && data[1] == 0xFF;
    return utf16(data, size, kind == 2 || marked);
}

void id3_frame(Result& r, const Byte* name, const Byte* data, size_t size) {
    static const struct {
        char names[2][5];
        Str Tags::*to;
    } TEXTS[] = {{{"TIT2", "TT2"}, &Tags::title}, {{"TPE1", "TP1"}, &Tags::artist}, {{"TALB", "TAL"}, &Tags::album}};
    const char* id = reinterpret_cast<const char*>(name);
    Str text = frame_text(data, size);
    for (const auto& one : TEXTS)
        if (!strcmp(id, one.names[0]) || !strcmp(id, one.names[1])) r.text(r.tags.*one.to, text);
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);
    if (!strcmp(id, "TRCK") || !strcmp(id, "TRK")) r.number(text);
    if (!strcmp(id, "TXXX") || !strcmp(id, "TXX")) {
        size_t middle = text.find(L'\0');
        if (middle == Str::npos) return;
        size_t value = middle + 1;
        if (value < text.size() && (text[value] == 0xFEFF || text[value] == 0xFFFE)) value++;
        r.gains(text.substr(0, middle), text.substr(value));
    }
}

uint64_t id3v2(File& file, uint64_t from, uint64_t limit, Result& r) {  // returns where the tag ends; from if there is none
    Byte head[10];
    if (!file.get(from, head, 10) || memcmp(head, "ID3", 3) || (head[6] | head[7] | head[8] | head[9]) & 128) return from;
    int version = head[3], flags = head[5];
    uint64_t end = std::min(from + 10 + seven(head + 6), limit), after = std::min(end + (version == 4 && flags & 16 ? 10 : 0), limit);
    if (version < 2 || version > 4 || (version == 2 && flags & 64) || end < from + 10) return after;
    Id3Bytes in(file, from + 10, end);
    in.stuffed = version < 4 && flags & 128;
    if (version > 2 && flags & 64) {
        Byte size[4];
        if (in.read(size, 4) < 4 || !in.skip(version == 3 ? big(size) : std::max(seven(size), 4u) - 4)) return after;
    }
    std::string data;
    const size_t name_size = version == 2 ? 3 : 4, head_size = version == 2 ? 6 : 10;
    for (;;) {
        Byte frame[11] = {}, name[5] = {};
        if (in.read(frame, head_size) < head_size || !frame_name(frame, name_size)) return after;
        memcpy(name, frame, name_size);
        uint32_t size = version == 2 ? big(frame + 2) & 0xFFFFFF : big(frame + 4);
        if (version == 4 && size > 127) {  // old iTunes wrote plain sizes here; the right one leads to another frame
            uint32_t right = seven(frame + 4);
            auto leads = [&](uint32_t to) {
                Byte next[4];
                uint64_t there = in.at + to;
                return there == end || (there < end && file.get(there, next, 4) && (frame_name(next, 4) || !next[0]));
            };
            if (!(size & 0x80808080) && (leads(right) || !leads(size))) size = right;
        }
        bool wanted = name[0] == 'T' && (!strncmp(reinterpret_cast<char*>(name), "TXX", 3) || strstr("TIT2 TPE1 TALB TRCK TT2 TP1 TAL TRK", reinterpret_cast<char*>(name)));
        size_t extra = 0;  // bytes before the text
        bool stuffed = false;
        if (version == 3) {
            wanted &= !(frame[9] & 0xC0);  // packed or encrypted
            extra = frame[9] & 0x20 ? 1 : 0;
        } else if (version == 4) {
            wanted &= !(frame[9] & 0x0C);
            extra = (frame[9] & 0x40 ? 1 : 0) + (frame[9] & 1 ? 4 : 0);
            stuffed = frame[9] & 2 || flags & 128;
        }
        if (!wanted) {
            if (!in.skip(size)) return after;
            continue;
        }
        size_t part = std::min<size_t>(size, MOST);
        data.resize(part);
        Byte* bytes = reinterpret_cast<Byte*>(data.data());
        part = in.read(bytes, part);
        size_t used = part;
        if (stuffed) {
            used = 0;
            for (size_t i = 0; i < part; i++)
                if (bytes[i] || !i || bytes[i - 1] != 0xFF) bytes[used++] = bytes[i];
        }
        if (used > extra) id3_frame(r, name, bytes + extra, used - extra);
        if (part < size && !in.skip(size - part)) return after;
    }
}

void id3v1(File& file, Result& r) {
    Byte tag[128];
    Tags& t = r.tags;
    if ((!t.title.empty() && !t.artist.empty() && !t.album.empty() && t.number) || file.size < 128) return;
    if (!file.get(file.size - 128, tag, 128) || memcmp(tag, "TAG", 3)) return;
    Str Tags::*const to[] = {&Tags::title, &Tags::artist, &Tags::album};
    for (int i = 0; i < 3; i++) {
        const Byte* text = tag + 3 + i * 30;
        r.text(t.*to[i], guess(text, strnlen(reinterpret_cast<const char*>(text), 30)));
    }
    if (!tag[125] && !t.number) t.number = tag[126];
}

// ---------------------------------------------------------------- Vorbis comments (FLAC, OGG, Opus)

class Packets {  // plain bytes, or the packets of an OGG stream, which can go on over many pages
public:
    Packets(File& f, uint64_t from, uint64_t to) : file(f), at(from), end(to) {}
    explicit Packets(File& f, uint64_t from) : file(f), at(from), end(f.size), ogg(true) {
        good = page();
    }
    bool read(void* to, size_t count) {  // to null: skip
        Byte* out = static_cast<Byte*>(to);
        if (!ogg) {
            if (count > end - at || (out && !file.get(at, out, count))) return false;
            at += count;
            return true;
        }
        while (count) {
            if (!left && !more()) return false;
            size_t part = std::min(count, left);
            if (out) {
                if (!file.get(at, out, part)) return false;
                out += part;
            }
            at += part, left -= part, count -= part;
        }
        return true;
    }
    bool next_packet() {
        while (good && !last) {
            at += left, left = 0;
            more();
        }
        at += left, left = 0, last = false;
        return good;
    }

private:
    File& file;
    uint64_t at, end;
    bool ogg = false, good = true, first = true, last = false;  // last: this piece ends the packet
    Byte serial[4] = {}, sizes[255] = {};
    int piece = 0, pieces = 0;
    size_t left = 0;  // in this piece

    bool page() {  // at the start of one; those of other streams are passed over
        for (Byte head[27];; ) {
            if (!file.get(at, head, 27) || memcmp(head, "OggS", 4) || !file.get(at + 27, sizes, head[26])) return false;
            at += 27u + head[26];
            piece = 0, pieces = head[26];
            if (first) memcpy(serial, head + 14, 4), first = false;
            if (!memcmp(serial, head + 14, 4)) return true;
            for (int i = 0; i < pieces; i++) at += sizes[i];
        }
    }
    bool more() {
        if (last || !good) return false;
        while (piece == pieces)
            if (!page()) return good = false;
        left = sizes[piece++];
        last = left < 255;
        return true;
    }
};

void vorbis(Packets& in, Result& r, bool opus = false) {
    Byte raw[4];
    if (!in.read(raw, 4) || !in.read(nullptr, little(raw)) || !in.read(raw, 4)) return;
    Str title, artist, album;
    std::string data;
    for (uint32_t count = little(raw); count && in.read(raw, 4); count--) {
        const size_t size = little(raw), start = std::min<size_t>(size, 24);
        data.resize(start);
        if (!in.read(data.data(), start)) break;
        size_t equals = data.find('=');
        Str name;
        if (equals != data.npos) name.assign(data.begin(), data.begin() + int(equals));
        Str* to = !_wcsicmp(name.c_str(), L"title") ? &title : !_wcsicmp(name.c_str(), L"artist") ? &artist
                  : !_wcsicmp(name.c_str(), L"album") ? &album : nullptr;
        bool number = !_wcsicmp(name.c_str(), L"tracknumber"), gain = !_wcsnicmp(name.c_str(), L"replaygain_", 11);
        bool loud = opus && !_wcsnicmp(name.c_str(), L"R128_", 5);
        size_t part = to || number || gain || loud ? std::min(size, MOST) : start;
        data.resize(part);
        if (!in.read(data.data() + start, part - start)) break;
        if (to || number || gain || loud) {
            Str value = decode(reinterpret_cast<Byte*>(data.data()) + equals + 1, part - equals - 1, CP_UTF8);
            if (to) join(*to, value);
            if (number) r.number(value);
            if (gain) r.gains(name, value);
            if (loud) r.loudness(name, value);
        }
        if (!in.read(nullptr, size - part)) break;
    }
    r.text(r.tags.title, title);
    r.text(r.tags.artist, artist);
    r.text(r.tags.album, album);
}

void flac(File& file, uint64_t at, Result& r) {
    Byte head[4];
    for (int blocks = 0; blocks < 1000 && file.get(at, head, 4); blocks++) {
        uint32_t size = big(head) & 0xFFFFFF;
        at += 4;
        if ((head[0] & 127) == 4) {
            Packets in(file, at, std::min(at + size, file.size));
            return vorbis(in, r);
        }
        if (head[0] & 128) return;
        at += size;
    }
}

void ogg(File& file, uint64_t at, Result& r) {
    Packets in(file, at);
    Byte head[8];
    if (!in.read(head, 7)) return;
    if (!memcmp(head, "OpusHea", 7)) {
        if (in.next_packet() && in.read(head, 8) && !memcmp(head, "OpusTags", 8)) vorbis(in, r, true);
    } else if (!memcmp(head, "\x01vorbis", 7) && in.next_packet() && in.read(head, 7) && !memcmp(head, "\x03vorbis", 7))
        vorbis(in, r);
}

// ---------------------------------------------------------------- WAV

void wav(File& file, uint64_t at, Result& r) {
    uint64_t info = 0, info_end = 0;
    Byte head[12];
    for (at += 12; file.get(at, head, 8);) {
        uint64_t body = at + 8, size = little(head + 4), end = std::min(body + size, file.size);
        if (!_strnicmp(reinterpret_cast<char*>(head), "id3 ", 4)) id3v2(file, body, end, r);
        if (!memcmp(head, "LIST", 4) && file.get(body, head + 8, 4) && !memcmp(head + 8, "INFO", 4)) info = body + 4, info_end = end;
        at = body + size + (size & 1);
    }
    std::string data;
    while (info + 8 <= info_end && file.get(info, head, 8)) {  // after ID3, which knows its encoding
        uint32_t size = little(head + 4);
        bool title = !memcmp(head, "INAM", 4), artist = !memcmp(head, "IART", 4), album = !memcmp(head, "IPRD", 4);
        bool number = !memcmp(head, "ITRK", 4) || !memcmp(head, "IPRT", 4);
        if (title || artist || album || number) {
            data.resize(size_t(std::min<uint64_t>({size, MOST, info_end - info - 8})));
            if (!file.get(info + 8, data.data(), data.size())) return;
            Str text = guess(reinterpret_cast<Byte*>(data.data()), strnlen(data.data(), data.size()));
            if (number) r.number(text);
            else r.text(title ? r.tags.title : artist ? r.tags.artist : r.tags.album, text);
        }
        info += 8 + uint64_t(size) + (size & 1);
    }
}

// ---------------------------------------------------------------- AIFF and WMA

void aiff(File& file, uint64_t at, Result& r) {
    Byte head[8];
    for (at += 12; file.get(at, head, 8);) {
        uint64_t body = at + 8, size = big(head + 4), end = std::min(body + size, file.size);
        bool name = !memcmp(head, "NAME", 4), author = !memcmp(head, "AUTH", 4);
        if (!memcmp(head, "ID3 ", 4)) id3v2(file, body, end, r);
        else if (name || author) {
            std::string data(size_t(std::min<uint64_t>(end - body, 1000)), 0);
            if (file.get(body, data.data(), data.size()))
                r.text(name ? r.tags.title : r.tags.artist, guess(reinterpret_cast<Byte*>(data.data()), strnlen(data.data(), data.size())));
        }
        at = body + size + (size & 1);
    }
}

void wma(File& file, Result& r) {
    static const Byte SHORT[] = {0x33, 0x26, 0xB2, 0x75, 0x8E, 0x66, 0xCF, 0x11, 0xA6, 0xD9, 0, 0xAA, 0, 0x62, 0xCE, 0x6C};
    static const Byte LONG[] = {0x40, 0xA4, 0xD0, 0xD2, 0x07, 0xE3, 0xD2, 0x11, 0x97, 0xF0, 0, 0xA0, 0xC9, 0x5E, 0xA8, 0x50};
    auto text = [&](uint64_t from, size_t size) {
        std::string data(std::min<size_t>(size, 4000) & ~size_t(1), 0);
        return file.get(from, data.data(), data.size()) ? utf16(reinterpret_cast<Byte*>(data.data()), data.size(), false) : Str();
    };
    auto two = [](const Byte* b) { return size_t(b[0] | b[1] << 8); };
    Byte head[34];
    if (!file.get(16, head, 8)) return;
    uint64_t end = std::min<uint64_t>(little(head) | uint64_t(little(head + 4)) << 32, file.size);
    for (uint64_t at = 30; at + 24 <= end && file.get(at, head, 24);) {
        uint64_t size = little(head + 16) | uint64_t(little(head + 20)) << 32, stop = at + size;
        if (size < 24 || size > end - at) return;
        if (!memcmp(head, SHORT, 16) && file.get(at + 24, head + 24, 10)) {
            size_t title = two(head + 24), artist = two(head + 26);
            r.text(r.tags.title, text(at + 34, title));
            r.text(r.tags.artist, text(at + 34 + title, artist));
        } else if (!memcmp(head, LONG, 16) && file.get(at + 24, head + 24, 2)) {
            uint64_t place = at + 26;
            for (size_t left = two(head + 24); left && place + 6 <= stop && file.get(place, head + 24, 2); left--) {
                size_t length = two(head + 24);
                Str name = text(place + 2, length);
                place += 2 + length;
                if (!file.get(place, head + 24, 4)) return;
                size_t type = two(head + 24), bytes = two(head + 26);
                Str value;
                if (type == 0) value = text(place + 4, bytes);
                else if (type == 3 && bytes == 4 && file.get(place + 4, head + 28, 4)) value = std::to_wstring(little(head + 28));
                place += 4 + bytes;
                name = name.c_str();
                if (!_wcsicmp(name.c_str(), L"WM/AlbumTitle")) r.text(r.tags.album, value);
                else if (!_wcsicmp(name.c_str(), L"WM/TrackNumber")) r.number(value);
                else r.gains(name, value);
            }
        }
        at = stop;
    }
}

// ---------------------------------------------------------------- M4A

struct Box {
    uint64_t at, end;  // of the inside
    Byte name[4];
    bool is(const char* other) const { return !memcmp(name, other, 4); }
};

bool next_box(File& file, uint64_t& at, uint64_t end, Box& box) {
    Byte head[16];
    if (at + 8 > end || !file.get(at, head, 8)) return false;
    uint64_t size = big(head), start = 8;
    memcpy(box.name, head + 4, 4);
    if (size == 1) {
        if (!file.get(at + 8, head + 8, 8)) return false;
        size = uint64_t(big(head + 8)) << 32 | big(head + 12);
        start = 16;
    } else if (!size) size = end - at;
    if (size < start || size > end - at) return false;
    box.at = at + start;
    box.end = at += size;
    return true;
}

bool find_box(File& file, uint64_t at, uint64_t end, const char* name, Box& box) {
    while (next_box(file, at, end, box))
        if (box.is(name)) return true;
    return false;
}

void m4a(File& file, Result& r) {
    Box box, moov;
    if (!find_box(file, 0, file.size, "moov", moov)) return;
    bool found = find_box(file, moov.at, moov.end, "udta", box) && find_box(file, box.at, box.end, "meta", box);
    if (!found && !find_box(file, moov.at, moov.end, "meta", box)) return;
    Byte head[16];
    if (!file.get(box.at, head, 8)) return;
    if (memcmp(head + 4, "hdlr", 4)) box.at += 4;  // version and flags; QuickTime leaves them out
    if (box.at > box.end || !find_box(file, box.at, box.end, "ilst", box)) return;
    std::string data;
    Box item, piece;
    for (uint64_t at = box.at; next_box(file, at, box.end, item);) {
        Str* to = item.is("\251nam") ? &r.tags.title : item.is("\251ART") ? &r.tags.artist : item.is("\251alb") ? &r.tags.album : nullptr;
        bool number = item.is("trkn"), free_form = item.is("----");
        if (!to && !number && !free_form) continue;
        Str name, values;
        for (uint64_t inside = item.at; next_box(file, inside, item.end, piece);) {
            bool is_name = piece.is("name");
            const size_t start = is_name ? 4 : 8;
            if ((!is_name && !piece.is("data")) || piece.end - piece.at < start || !file.get(piece.at, head, start)) continue;
            data.resize(size_t(std::min<uint64_t>(piece.end - piece.at - start, MOST)));
            Byte* bytes = reinterpret_cast<Byte*>(data.data());
            if (!file.get(piece.at + start, bytes, data.size())) return;
            if (number) {
                if (data.size() >= 4 && !r.tags.number) r.tags.number = bytes[2] << 8 | bytes[3];
                continue;
            }
            Str text = !is_name && big(head) == 2 ? utf16(bytes, data.size(), true) : decode(bytes, data.size(), CP_UTF8);
            if (is_name) name = text;
            else if (values.size() < MOST) values += text + L'\0';
        }
        if (to) r.text(*to, values);
        if (free_form) r.gains(name, values);
    }
}

}  // namespace

Tags read_tags(const Str& path) {
    Result r;
    File file(path);
    Byte head[12] = {};
    uint64_t at = id3v2(file, 0, file.size, r);  // can also stand before FLAC and others
    file.get(at, head, size_t(std::min<uint64_t>(12, file.size - at)));
    if (!memcmp(head, "fLaC", 4)) flac(file, at + 4, r);
    else if (!memcmp(head, "OggS", 4)) ogg(file, at, r);
    else if (!memcmp(head, "RIFF", 4) && !memcmp(head + 8, "WAVE", 4)) wav(file, at, r);
    else if (!memcmp(head, "FORM", 4)) aiff(file, at, r);
    else if (!memcmp(head, "\x30\x26\xb2\x75\x8e\x66\xcf\x11", 8)) wma(file, r);
    else if (!memcmp(head + 4, "ftyp", 4)) m4a(file, r);
    else id3v1(file, r);
    return r.finish();
}
