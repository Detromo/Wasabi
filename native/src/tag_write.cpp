// The only code that changes music files. The order of saving: the new file is written beside the original and flushed,
// read back and compared, the original is checked to be untouched, and only then are the two swapped by ReplaceFileW,
// which keeps attributes, creation date, permissions and alternate streams. Every size in a file may be a lie.
#include "tag_write.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>

namespace {

using Byte = unsigned char;
using Bytes = std::string;

constexpr size_t MOST_TAG = 32 << 20;    // an ID3v2 tag, pictures and all
constexpr size_t MOST_META = 64 << 20;   // all FLAC blocks together
constexpr size_t MOST_VALUE = 4000;      // characters of one field
constexpr size_t MOST_ITEMS = 10000;     // frames, blocks or comments
constexpr DWORD CHUNK = 1 << 16;
constexpr DWORD ONLINE_ONLY = FILE_ATTRIBUTE_OFFLINE | 0x00040000 | 0x00400000;  // recall on open, on data access

enum { TITLE, ARTIST, ALBUM, TRACK, YEAR, GENRE, FIELDS };
Str TagFields::* const MEMBER[FIELDS] = {&TagFields::title, &TagFields::artist, &TagFields::album,
                                         &TagFields::track, &TagFields::year, &TagFields::genre};

const wchar_t* const DAMAGED = L"The tags in this file are damaged, so it is not safe to change";
const wchar_t* const TOO_LARGE = L"The tags in this file are too large to change";
const wchar_t* const UNREAD = L"The file cannot be read";

// ---------------------------------------------------------------- bytes and texts

uint32_t big(const Byte* b) { return uint32_t(b[0]) << 24 | b[1] << 16 | b[2] << 8 | b[3]; }
uint32_t little(const Byte* b) { return uint32_t(b[3]) << 24 | b[2] << 16 | b[1] << 8 | b[0]; }
uint32_t seven(const Byte* b) { return (b[0] & 127u) << 21 | (b[1] & 127u) << 14 | (b[2] & 127u) << 7 | (b[3] & 127u); }
bool syncsafe(const Byte* b) { return !((b[0] | b[1] | b[2] | b[3]) & 128); }
const Byte* bytes(const Bytes& b) { return reinterpret_cast<const Byte*>(b.data()); }

void add_big(Bytes& to, uint32_t v) {
    for (int i = 24; i >= 0; i -= 8) to += char(v >> i);
}
void add_little(Bytes& to, uint32_t v) {
    for (int i = 0; i < 32; i += 8) to += char(v >> i);
}
void add_seven(Bytes& to, uint32_t v) {
    for (int i = 21; i >= 0; i -= 7) to += char(v >> i & 127);
}

Str decode(const char* data, size_t size, UINT page, DWORD flags = 0) {
    int need = size ? MultiByteToWideChar(page, flags, data, int(size), nullptr, 0) : 0;
    Str out(size_t(need > 0 ? need : 0), 0);
    if (need > 0) MultiByteToWideChar(page, flags, data, int(size), out.data(), need);
    return out;
}
Str guess(const char* data, size_t size) {  // where the encoding is not written down, or is often wrong
    Str out = decode(data, size, CP_UTF8, MB_ERR_INVALID_CHARS);
    return out.empty() ? decode(data, size, CP_ACP) : out;
}
Bytes utf8(const Str& text) {
    int size = int(text.size()), need = size ? WideCharToMultiByte(CP_UTF8, 0, text.data(), size, nullptr, 0, nullptr, nullptr) : 0;
    Bytes out(size_t(need), 0);
    if (need) WideCharToMultiByte(CP_UTF8, 0, text.data(), size, out.data(), need, nullptr, nullptr);
    return out;
}

bool control(wchar_t c) { return c < 32 || (c >= 127 && c < 160); }

bool writable(const Str& value) {  // what may go into a file
    if (value.size() > MOST_VALUE) return false;
    for (size_t i = 0; i < value.size(); i++) {
        wchar_t c = value[i];
        if (control(c) || c == 0xFEFF || c == 0xFFFE) return false;
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < value.size() && value[i + 1] >= 0xDC00 && value[i + 1] < 0xE000) i++;
        else if (c >= 0xD800 && c < 0xE000) return false;  // half a character
    }
    return true;
}

// ---------------------------------------------------------------- files

struct Handle {
    HANDLE h;
    explicit Handle(HANDLE handle) : h(handle) {}
    ~Handle() { close(); }
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    void close() {
        if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
        h = INVALID_HANDLE_VALUE;
    }
};

HANDLE open(const Str& path, DWORD access, DWORD share, DWORD flags = 0) {
    return CreateFileW(path.c_str(), access, share, nullptr, OPEN_EXISTING, flags, nullptr);
}
constexpr DWORD ALL = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;

bool read_at(HANDLE file, uint64_t at, void* to, size_t count) {  // all of it or false
    for (char* out = static_cast<char*>(to); count;) {
        OVERLAPPED where = {};
        where.Offset = DWORD(at);
        where.OffsetHigh = DWORD(at >> 32);
        DWORD got = 0;
        if (!ReadFile(file, out, DWORD(std::min<size_t>(count, CHUNK)), &got, &where) || !got) return false;
        out += got, at += got, count -= got;
    }
    return true;
}

bool write_all(HANDLE file, const void* from, size_t count) {
    for (const char* in = static_cast<const char*>(from); count;) {
        DWORD done = 0, part = DWORD(std::min<size_t>(count, CHUNK));
        if (!WriteFile(file, in, part, &done, nullptr)) return false;
        if (done != part) return SetLastError(ERROR_DISK_FULL), false;
        in += done, count -= done;
    }
    return true;
}

bool exists(const Str& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

struct Stamp {  // which file it is, how long, and when it was written
    uint64_t volume = 0, index = 0, size = 0, written = 0;
    DWORD links = 0;
    bool get(HANDLE file) {
        BY_HANDLE_FILE_INFORMATION about;
        if (!GetFileInformationByHandle(file, &about)) return false;
        volume = about.dwVolumeSerialNumber;
        index = uint64_t(about.nFileIndexHigh) << 32 | about.nFileIndexLow;
        size = uint64_t(about.nFileSizeHigh) << 32 | about.nFileSizeLow;
        written = uint64_t(about.ftLastWriteTime.dwHighDateTime) << 32 | about.ftLastWriteTime.dwLowDateTime;
        links = about.nNumberOfLinks;
        return true;
    }
    bool same(const Stamp& o) const { return volume == o.volume && index == o.index && size == o.size && written == o.written; }
};

// Everything that rules a file out before its content is looked at
const wchar_t* refused_file(const Str& path, bool& flac) {
    if (path.find(L'|') != Str::npos) return L"This is a track of a cue sheet, which has no tags of its own";
    size_t dot = path.find_last_of(L".\\/");
    const wchar_t* ending = dot != Str::npos && path[dot] == L'.' ? path.c_str() + dot : L"";
    flac = !_wcsicmp(ending, L".flac");
    if (!flac && _wcsicmp(ending, L".mp3")) return L"Tags can be edited in MP3 and FLAC files only";

    Handle entry(open(path, FILE_READ_ATTRIBUTES, ALL, FILE_FLAG_OPEN_REPARSE_POINT));  // the link, not what it leads to
    FILE_ATTRIBUTE_TAG_INFO info;
    if (!entry || !GetFileInformationByHandleEx(entry.h, FileAttributeTagInfo, &info, sizeof info)) return L"The file cannot be opened";
    DWORD about = info.FileAttributes;
    if (about & FILE_ATTRIBUTE_DIRECTORY) return L"This is a folder";
    if (about & ONLINE_ONLY) return L"This file is only online. Download it first";
    // Files of OneDrive and the like that are here are reparse points too, and are fine
    if (about & FILE_ATTRIBUTE_REPARSE_POINT && (info.ReparseTag & 0xFFFF0FFF) != 0x9000001A) return L"This is a link to another file";
    if (about & FILE_ATTRIBUTE_READONLY) return L"The file is read-only";
    Stamp stamp;
    if (!stamp.get(entry.h)) return L"The file cannot be opened";
    if (stamp.links > 1) return L"The file is also under another name (a hard link)";
    return nullptr;
}

// ---------------------------------------------------------------- what a file holds

struct Item {  // one ID3 frame or Vorbis comment, as it is in the file
    Bytes raw;
    int field = -1;
    bool other = false;  // the field's second name: TDRC in ID3v2.3, TYER in 2.4, YEAR in FLAC
};
struct Block {
    int type;
    Bytes data;
};
struct Layout {
    bool flac = false;
    int version = 0;              // of the ID3v2 tag; 0: none
    Byte experimental = 0;        // its one flag that is kept
    uint64_t from = 0, to = 0;    // the sound, which is copied as it is
    size_t room = 0;              // of the ID3v2 tag, after its header
    Bytes v1;                     // the ID3v1 tag, or empty
    std::vector<Item> items;
    std::vector<Block> blocks;    // FLAC, all of them
    Bytes vendor;
    bool comments = false;        // FLAC has a comment block
    std::vector<Str> values[FIELDS][2];
    TagFields shown;
    const std::vector<Str>& found(int f) const { return values[f][0].empty() ? values[f][1] : values[f][0]; }
    bool several(int f) const { return found(f).size() > 1; }
};

void note(std::vector<Str>& to, Str value) {  // each different one once
    for (wchar_t& c : value)
        if (control(c)) c = L' ';
    if (!value.empty() && to.size() < 100 && std::find(to.begin(), to.end(), value) == to.end()) to.push_back(std::move(value));
}

// ---------------------------------------------------------------- ID3

// The genres of ID3v1, by number: the original 80, then those that Winamp added
const wchar_t* const GENRES[] = {
    L"Blues", L"Classic Rock", L"Country", L"Dance", L"Disco", L"Funk", L"Grunge", L"Hip-Hop", L"Jazz", L"Metal", L"New Age",
    L"Oldies", L"Other", L"Pop", L"R&B", L"Rap", L"Reggae", L"Rock", L"Techno", L"Industrial", L"Alternative", L"Ska",
    L"Death Metal", L"Pranks", L"Soundtrack", L"Euro-Techno", L"Ambient", L"Trip-Hop", L"Vocal", L"Jazz+Funk", L"Fusion",
    L"Trance", L"Classical", L"Instrumental", L"Acid", L"House", L"Game", L"Sound Clip", L"Gospel", L"Noise",
    L"AlternRock", L"Bass", L"Soul", L"Punk", L"Space", L"Meditative", L"Instrumental Pop", L"Instrumental Rock",
    L"Ethnic", L"Gothic", L"Darkwave", L"Techno-Industrial", L"Electronic", L"Pop-Folk", L"Eurodance", L"Dream",
    L"Southern Rock", L"Comedy", L"Cult", L"Gangsta", L"Top 40", L"Christian Rap", L"Pop/Funk", L"Jungle",
    L"Native American", L"Cabaret", L"New Wave", L"Psychadelic", L"Rave", L"Showtunes", L"Trailer", L"Lo-Fi", L"Tribal",
    L"Acid Punk", L"Acid Jazz", L"Polka", L"Retro", L"Musical", L"Rock & Roll", L"Hard Rock",
    L"Folk", L"Folk-Rock", L"National Folk", L"Swing", L"Fast Fusion", L"Bebop", L"Latin", L"Revival", L"Celtic",
    L"Bluegrass", L"Avantgarde", L"Gothic Rock", L"Progressive Rock", L"Psychedelic Rock", L"Symphonic Rock", L"Slow Rock",
    L"Big Band", L"Chorus", L"Easy Listening", L"Acoustic", L"Humour", L"Speech", L"Chanson", L"Opera", L"Chamber Music",
    L"Sonata", L"Symphony", L"Booty Bass", L"Primus", L"Porn Groove", L"Satire", L"Slow Jam", L"Club", L"Tango", L"Samba",
    L"Folklore", L"Ballad", L"Power Ballad", L"Rhythmic Soul", L"Freestyle", L"Duet", L"Punk Rock", L"Drum Solo",
    L"A Cappella", L"Euro-House", L"Dance Hall", L"Goa", L"Drum & Bass", L"Club-House", L"Hardcore Techno", L"Terror",
    L"Indie", L"BritPop", L"Afro-Punk", L"Polsk Punk", L"Beat", L"Christian Gangsta Rap", L"Heavy Metal", L"Black Metal",
    L"Crossover", L"Contemporary Christian", L"Christian Rock", L"Merengue", L"Salsa", L"Thrash Metal", L"Anime", L"JPop",
    L"Synthpop", L"Abstract", L"Art Rock", L"Baroque", L"Bhangra", L"Big Beat", L"Breakbeat", L"Chillout", L"Downtempo",
    L"Dub", L"EBM", L"Eclectic", L"Electro", L"Electroclash", L"Emo", L"Experimental", L"Garage", L"Global", L"IDM",
    L"Illbient", L"Industro-Goth", L"Jam Band", L"Krautrock", L"Leftfield", L"Lounge", L"Math Rock", L"New Romantic",
    L"Nu-Breakz", L"Post-Punk", L"Post-Rock", L"Psytrance", L"Shoegaze", L"Space Rock", L"Trop Rock", L"World Music",
    L"Neoclassical", L"Audiobook", L"Audio Theatre", L"Neue Deutsche Welle", L"Podcast", L"Indie Rock", L"G-Funk",
    L"Dubstep", L"Garage Rock", L"Psybient"};

// "(17)" and "17" mean a genre by its number; "(17)Name" means the name
Str genre_name(const Str& text) {
    const size_t open = !text.empty() && text[0] == L'(', close = open ? text.find(L')') : text.size();
    if (close == Str::npos || close <= open || close - open > 3) return text;
    size_t number = 0;
    for (size_t i = open; i < close; i++) {
        if (text[i] < L'0' || text[i] > L'9') return text;
        number = number * 10 + size_t(text[i] - L'0');
    }
    if (open && close + 1 < text.size()) return text[close + 1] == L'(' ? text : text.substr(close + 1);
    return number < std::size(GENRES) ? Str(GENRES[number]) : text;
}

// The values of a field as one text for the box, and back
Str joined(const std::vector<Str>& values) {
    Str out;
    for (const Str& one : values) {
        if (!out.empty()) out += L"; ";
        out += one;
    }
    return out;
}
std::vector<Str> parts(const Str& text, bool several, bool genre) {  // no empty one, none twice
    std::vector<Str> out;
    for (size_t i = 0, end; i < text.size(); i = end + 2) {
        end = several ? std::min(text.find(L"; ", i), text.size()) : text.size();
        Str one = text.substr(i, end - i);
        if (genre) one = genre_name(one);
        if (!one.empty() && std::find(out.begin(), out.end(), one) == out.end()) out.push_back(std::move(one));
    }
    return out;
}

struct V1Text {
    int field, at, size;
};
const V1Text V1_TEXTS[] = {{TITLE, 3, 30}, {ARTIST, 33, 30}, {ALBUM, 63, 30}, {YEAR, 93, 4}};

Str clean(Str value) {
    for (wchar_t& c : value)
        if (control(c)) c = L' ';
    return value;
}

Str v1_value(const Bytes& v1, int field) {
    for (const V1Text& t : V1_TEXTS) {
        if (t.field != field) continue;
        size_t size = strnlen(v1.data() + t.at, size_t(t.size));
        while (size && v1[t.at + size - 1] == ' ') size--;
        return clean(guess(v1.data() + t.at, size));
    }
    if (field == TRACK) return !v1[125] && v1[126] ? std::to_wstring(Byte(v1[126])) : Str();
    return Byte(v1[127]) < std::size(GENRES) ? GENRES[Byte(v1[127])] : Str();
}

Str v1_comment(const Bytes& v1) {  // ID3v1.1 gives its last two bytes to the track number
    size_t size = strnlen(v1.data() + 97, !v1[125] && v1[126] ? 28 : 30);
    while (size && v1[97 + size - 1] == ' ') size--;
    return guess(v1.data() + 97, size);
}

void v1_put(Bytes& v1, int field, const Str& value) {
    for (const V1Text& t : V1_TEXTS) {
        if (t.field != field) continue;
        char text[64] = {};
        int need = value.empty() ? 0 : WideCharToMultiByte(1252, 0, value.data(), int(value.size()), nullptr, 0, nullptr, nullptr);
        Bytes all(size_t(need), 0);
        if (need) WideCharToMultiByte(1252, 0, value.data(), int(value.size()), all.data(), need, nullptr, nullptr);
        memcpy(text, all.data(), std::min(all.size(), size_t(t.size)));
        v1.replace(t.at, t.size, text, t.size);
        return;
    }
    if (field == TRACK) {  // ID3v1.0 has no number: there these bytes are the end of the comment
        long number = wcstol(value.c_str(), nullptr, 10);
        if (!v1[125]) v1[126] = char(number > 0 && number < 256 ? number : 0);
        return;
    }
    int genre = 255;
    for (int i = 0; i < int(std::size(GENRES)); i++)
        if (!_wcsicmp(value.c_str(), GENRES[i])) genre = i;
    v1[127] = char(genre);
}

bool frame_text(const Byte* data, size_t size, std::vector<Str>& to) {
    if (!size) return true;
    int kind = *data++;
    size--;
    if (kind > 3 || size > 4 * MOST_VALUE) return false;
    const char* text = reinterpret_cast<const char*>(data);
    if (kind == 0 || kind == 3) {
        for (size_t i = 0, end; i < size; i = end + 1) {
            end = i + strnlen(text + i, size - i);
            note(to, kind ? guess(text + i, end - i) : decode(text + i, end - i, 1252));
        }
        return true;
    }
    if (size % 2 && data[size - 1]) return false;
    bool big_first = kind == 2;
    Str one;
    for (size_t i = 0; i + 1 < size; i += 2) {
        wchar_t c = wchar_t(big_first ? data[i] << 8 | data[i + 1] : data[i + 1] << 8 | data[i]);
        if (one.empty() && (c == 0xFEFF || c == 0xFFFE)) {  // says which way round this value is
            if (c == 0xFFFE) big_first = !big_first;
        } else if (c) one += c;
        else note(to, one), one.clear();
    }
    note(to, one);
    return true;
}

using Frames = std::vector<std::pair<size_t, size_t>>;  // where each starts, and its length with the header

bool frames(const Bytes& tag, size_t at, bool safe_sizes, Frames& out) {  // false: they do not fill the tag exactly
    while (at < tag.size() && tag[at]) {
        const Byte* head = bytes(tag) + at;
        if (tag.size() - at < 10 || out.size() >= MOST_ITEMS) return false;
        for (int i = 0; i < 4; i++)
            if (!((head[i] >= 'A' && head[i] <= 'Z') || (head[i] >= '0' && head[i] <= '9'))) return false;
        if (safe_sizes && !syncsafe(head + 4)) return false;
        size_t size = safe_sizes ? seven(head + 4) : big(head + 4);
        if (size > tag.size() - at - 10) return false;
        out.push_back({at, 10 + size});
        at += 10 + size;
    }
    return tag.find_first_not_of('\0', at) == Bytes::npos;  // only padding after the last one
}

const wchar_t* read_id3(HANDLE file, uint64_t size, Layout& l) {  // sets from, to the end of the tag
    Byte head[10];
    if (size < 10 || !read_at(file, 0, head, 10) || memcmp(head, "ID3", 3)) return nullptr;
    int version = head[3], flags = head[5];
    if (version == 2) return L"This MP3 has an old kind of tag (ID3v2.2), which Wasabi does not change";
    if ((version != 3 && version != 4) || head[4] == 255 || !syncsafe(head + 6)) return DAMAGED;
    if (flags & 128) return L"The tag is in an unusual form (unsynchronised), which Wasabi does not change";
    if (flags & (version == 3 ? 0x1F : 0x0F)) return DAMAGED;
    const size_t room = seven(head + 6), footer = version == 4 && flags & 16 ? 10 : 0;
    if (room > MOST_TAG) return TOO_LARGE;
    if (10 + room + footer > size) return DAMAGED;
    Bytes tag(room, 0);
    if (!read_at(file, 10, tag.data(), room)) return UNREAD;
    l.version = version, l.experimental = Byte(flags & 0x20), l.room = room, l.from = 10 + room + footer;
    if (footer) {
        Byte end[10];
        if (!read_at(file, 10 + room, end, 10) || memcmp(end, "3DI", 3) || end[3] != head[3] || memcmp(end + 5, head + 5, 5)) return DAMAGED;
        if (!tag.empty() && !tag.back()) return DAMAGED;  // a footer and padding cannot go together
    }
    size_t at = 0;
    if (flags & 0x40) {  // an extended header: checked, and left out of the new tag
        if (tag.size() < 6 || (version == 4 && !syncsafe(bytes(tag)))) return DAMAGED;
        size_t length = version == 3 ? size_t(big(bytes(tag))) + 4 : seven(bytes(tag));
        if (version == 3 ? length != 10 && length != 14 : length < 6) return DAMAGED;
        if (length > tag.size()) return DAMAGED;
        at = length;
    }
    Frames found;
    bool good = frames(tag, at, version == 4, found);
    if (version == 4) {  // some programs wrote plain sizes: then the two readings differ
        Frames plain;
        if (frames(tag, at, false, plain)) {
            bool agree = plain.size() == found.size();
            for (size_t i = 0; agree && i < plain.size(); i++) agree = plain[i].first == found[i].first;
            if (!good || !agree) return L"The frame sizes in this tag were written wrongly, so it is not safe to change";
        }
    }
    if (!good) return DAMAGED;

    static const char* const IDS[] = {"TIT2", "TPE1", "TALB", "TRCK", "TYER", "TCON", "TDRC"};
    for (auto [start, length] : found) {
        Item item;
        item.raw = tag.substr(start, length);
        const Byte* frame = bytes(item.raw);
        const int form = frame[9];
        if (form & (version == 3 ? 0x40 : 0x04)) return L"The tag has encrypted parts, which Wasabi does not change";
        if (version == 4 && form & 0x02) return L"The tag is in an unusual form (unsynchronised), which Wasabi does not change";
        for (int i = 0; i < 7; i++)
            if (!memcmp(frame, IDS[i], 4)) item.field = i == 6 ? YEAR : i;
        if (item.field == YEAR) item.other = !memcmp(frame, version == 3 ? "TDRC" : "TYER", 4);
        if (item.field >= 0 && (form || !frame_text(frame + 10, length - 10, l.values[item.field][item.other]))) return DAMAGED;
        l.items.push_back(std::move(item));
    }
    return nullptr;
}

Bytes frame(int version, const char* id, const Bytes& data) {
    Bytes out = id;
    if (version == 3) add_big(out, uint32_t(data.size()));
    else add_seven(out, uint32_t(data.size()));
    out.append(2, '\0');
    return out + data;
}

Bytes make_frame(int version, int field, const Str& value) {
    static const char* const IDS[] = {"TIT2", "TPE1", "TALB", "TRCK", "TYER", "TCON"};
    Bytes data;
    if (version == 3) {  // UTF-16
        data = "\x01\xFF\xFE";
        for (wchar_t c : value) data += char(c), data += char(c >> 8);
    } else data = '\x03' + utf8(value);
    return frame(version, version == 4 && field == YEAR ? "TDRC" : IDS[field], data);
}

// ---------------------------------------------------------------- FLAC

int comment_field(const Bytes& raw, bool& other) {
    static const char* const NAMES[] = {"title", "artist", "album", "tracknumber", "date", "genre", "year"};
    size_t equals = raw.find('=');
    if (equals == Bytes::npos) return -1;
    for (int i = 0; i < 7; i++)
        if (equals == strlen(NAMES[i]) && !_strnicmp(raw.data(), NAMES[i], equals)) {
            other = i == 6;
            return other ? YEAR : i;
        }
    return -1;
}

const wchar_t* read_comments(const Bytes& data, Layout& l) {
    size_t at = 0;
    auto number = [&](uint32_t& value) {
        if (data.size() - at < 4) return false;
        value = little(bytes(data) + at);
        at += 4;
        return true;
    };
    auto text = [&](Bytes& to) {
        uint32_t size;
        if (!number(size) || size > data.size() - at) return false;
        to = data.substr(at, size);
        at += size;
        return true;
    };
    uint32_t count;
    if (!text(l.vendor) || !number(count) || count > MOST_ITEMS) return DAMAGED;
    while (count--) {
        Item item;
        if (!text(item.raw)) return DAMAGED;
        item.field = comment_field(item.raw, item.other);
        if (item.field >= 0) {
            size_t value = item.raw.find('=') + 1;
            if (item.raw.size() - value > 4 * MOST_VALUE) return TOO_LARGE;
            note(l.values[item.field][item.other], guess(item.raw.data() + value, item.raw.size() - value));
        }
        l.items.push_back(std::move(item));
    }
    return at == data.size() ? nullptr : DAMAGED;
}

const wchar_t* read_flac(HANDLE file, uint64_t size, Layout& l) {
    Byte head[4];
    if (size < 4 || !read_at(file, 0, head, 4)) return UNREAD;
    if (!memcmp(head, "ID3", 3)) return L"This FLAC file has an MP3-style tag in front, which Wasabi does not change";
    if (memcmp(head, "fLaC", 4)) return L"This is not a FLAC file inside";
    uint64_t at = 4;
    size_t total = 0;
    for (bool last = false; !last;) {
        if (size - at < 4 || !read_at(file, at, head, 4) || l.blocks.size() >= 1000) return DAMAGED;
        last = head[0] & 128;
        Block block{head[0] & 127, {}};
        const size_t length = big(head) & 0xFFFFFF;
        at += 4;
        if (block.type == 127 || length > size - at || (l.blocks.empty() != (block.type == 0))) return DAMAGED;
        if (block.type == 0 && length != 34) return DAMAGED;
        if ((total += length) > MOST_META) return TOO_LARGE;
        block.data.resize(length);
        if (!read_at(file, at, block.data.data(), length)) return UNREAD;
        at += length;
        if (block.type == 4) {
            if (l.comments) return DAMAGED;
            l.comments = true;
            if (const wchar_t* why = read_comments(block.data, l)) return why;
        }
        l.blocks.push_back(std::move(block));
    }
    l.from = at;
    if (size - at < 2 || !read_at(file, at, head, 2) || head[0] != 0xFF || (head[1] & 0xFE) != 0xF8) return DAMAGED;
    return nullptr;
}

// ---------------------------------------------------------------- both

// A tag only if a whole sound frame ends right before it, as its checksum shows: compressed sound can hold "TAG" by chance
bool flac_frame_ends(HANDLE file, uint64_t from, uint64_t end) {
    Bytes last(size_t(std::min<uint64_t>(end - from, 1 << 20)), 0);
    if (last.size() < 8 || !read_at(file, end - last.size(), last.data(), last.size())) return false;
    const Byte* b = bytes(last);
    auto crc = [](const Byte* at, size_t count, int bits, unsigned poly) {
        unsigned sum = 0;
        for (size_t i = 0; i < count; i++) {
            sum ^= unsigned(at[i]) << (bits - 8);
            for (int k = 0; k < 8; k++) sum = sum & 1u << (bits - 1) ? sum << 1 ^ poly : sum << 1;
            sum &= (1u << bits) - 1;
        }
        return sum;
    };
    const unsigned stored = b[last.size() - 2] << 8 | b[last.size() - 1];
    for (size_t at = last.size() - 8, tried = 0; tried < 64; at--) {
        if (b[at] == 0xFF && (b[at + 1] & 0xFE) == 0xF8) {
            const int block = b[at + 2] >> 4, rate = b[at + 2] & 15;
            int ones = 0;  // of the frame's number, which is written as in UTF-8
            while (ones < 8 && b[at + 4] & 0x80 >> ones) ones++;
            size_t head = 4 + (ones ? ones : 1) + (block == 6 ? 1 : block == 7 ? 2 : 0) + (rate == 12 ? 1 : rate == 13 || rate == 14 ? 2 : 0);
            if (at + head + 3 <= last.size() && crc(b + at, head, 8, 0x07) == b[at + head]) {
                if (crc(b + at, last.size() - 2 - at, 16, 0x8005) == stored) return true;
                tried++;
            }
        }
        if (!at) break;
    }
    return false;
}

int mpeg_frame(const Byte* h) {  // its length if h starts a layer III frame, else 0
    static const int RATES[2][15] = {{0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320},
                                     {0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160}};
    static const int SPEEDS[3] = {44100, 48000, 32000};
    int version = h[1] >> 3 & 3, rate = h[2] >> 4, speed = h[2] >> 2 & 3;
    if (h[0] != 0xFF || (h[1] & 0xE0) != 0xE0 || (h[1] >> 1 & 3) != 1 || version == 1 || !rate || rate == 15 || speed == 3) return 0;
    bool first = version == 3;
    int hz = SPEEDS[speed] >> (first ? 0 : version == 2 ? 1 : 2);
    return (first ? 144000 : 72000) * RATES[first ? 0 : 1][rate] / hz + (h[2] >> 1 & 1);
}

bool mp3_sound(HANDLE file, uint64_t from, uint64_t to) {  // two frames in a row near the start, or one that is all there is
    Bytes start(size_t(std::min<uint64_t>(to - from, CHUNK + 4096)), 0);
    if (!read_at(file, from, start.data(), start.size())) return false;
    for (size_t i = 0; i < CHUNK && i + 4 <= start.size(); i++) {
        const Byte* h = bytes(start) + i;
        int length = mpeg_frame(h);
        if (!length) continue;
        size_t next = i + size_t(length);
        if (from + next == to) return true;
        if (next + 4 <= start.size() && mpeg_frame(h + length) && h[length + 1] == h[1] && (h[length + 2] & 0x0C) == (h[2] & 0x0C)) return true;
    }
    return false;
}

bool marked(HANDLE file, uint64_t size, uint64_t back, const char* mark) {  // the mark stands `back` bytes before the end
    char found[16];
    size_t length = strlen(mark);
    return back <= size && read_at(file, size - back, found, length) && !memcmp(found, mark, length);
}

const wchar_t* parse(HANDLE file, uint64_t size, bool flac, Layout& l) {
    l.flac = flac;
    if (const wchar_t* why = flac ? read_flac(file, size, l) : read_id3(file, size, l)) return why;
    l.to = size;
    char mark[9];
    const bool tag_like = size - l.from >= 128 && marked(file, size, 128, "TAG");
    if (tag_like && (!flac || flac_frame_ends(file, l.from, size - 128))) {
        l.v1.resize(128);
        if (!read_at(file, size - 128, l.v1.data(), 128)) return UNREAD;
        l.to = size - 128;
        if (marked(file, size, 128 + 227, "TAG+")) return L"The file has an extended old tag (TAG+), which Wasabi does not change";
    }
    // APE tags, at either end or before a Lyrics3 tag; and ID3 tags that are not where they are looked for
    auto ape_ends_at = [&](uint64_t end) {
        uint64_t lyrics = 0;
        if (marked(file, end, 9, "LYRICS200") && marked(file, end, 15, "") && read_at(file, end - 15, mark, 6))
            mark[6] = 0, lyrics = 15 + strtoul(mark, nullptr, 10);
        return marked(file, end, lyrics + 32, "APETAGEX");
    };
    // Before a "TAG" too that was not taken for a tag: in a FLAC, an APE tag in front of it is why
    if (ape_ends_at(l.to) || (tag_like && ape_ends_at(size - 128)) ||
        (size - l.from >= 8 && read_at(file, l.from, mark, 8) && !memcmp(mark, "APETAGEX", 8)))
        return L"The file has an APE tag, which Wasabi does not change";
    if (marked(file, l.to, 10, "3DI")) return L"The file has a tag at its end, which Wasabi does not change";
    if (!flac) {
        if (size - l.from >= 3 && read_at(file, l.from, mark, 3) && !memcmp(mark, "ID3", 3)) return L"The file has two tags, so it is not safe to change";
        if (!mp3_sound(file, l.from, l.to)) return L"This is not an MP3 file inside, or its start is damaged";
    }
    for (int f = 0; f < FIELDS; f++) {
        Str& to = l.shown.*MEMBER[f];
        std::vector<Str> from = l.found(f);
        if (!flac && f == GENRE)
            for (Str& one : from) one = genre_name(one);
        to = joined(from);
        if (to.empty() && !flac && !l.v1.empty()) to = v1_value(l.v1, f);
        if (to.size() > MOST_VALUE) return TOO_LARGE;
    }
    return nullptr;
}

bool four_digits(const Str& year) {
    return year.size() == 4 && std::all_of(year.begin(), year.end(), [](wchar_t c) { return c >= L'0' && c <= L'9'; });
}

Bytes comment_frame(int version, const Str& text) {  // no language in particular, no description
    Bytes data;
    if (version == 3) {
        data.assign("\x01" "eng" "\xFF\xFE\0\0\xFF\xFE", 10);
        for (wchar_t c : text) data += char(c), data += char(c >> 8);
    } else {
        data.assign("\x03" "eng\0", 5);
        data += utf8(text);
    }
    return frame(version, "COMM", data);
}

// The new front of the file and its new ID3v1 tag. The sound goes between them, unchanged.
const wchar_t* build(const Layout& l, const TagFields& now, const bool (&changed)[FIELDS], Bytes& front, Bytes& v1) {
    const int version = l.version ? l.version : 3;
    int place[FIELDS];  // the item that the new value takes the place of
    std::fill_n(place, FIELDS, -1);
    for (int other = 0; other < 2; other++)
        for (int i = 0; i < int(l.items.size()); i++) {
            int f = l.items[i].field;
            if (f >= 0 && place[f] < 0 && int(l.items[i].other) == other) place[f] = i;
        }
    // A first ID3v2 tag takes over all of an ID3v1 tag: many players look no further once there is one
    const bool first = !l.flac && !l.version && !l.v1.empty();
    std::vector<Bytes> out;
    auto add = [&](int f, const Item* old) {
        const Str& value = now.*MEMBER[f];
        const std::vector<Str> each = parts(value, l.several(f), false);
        if (each.empty()) return;
        if (l.flac) {
            static const char* const NAMES[] = {"TITLE", "ARTIST", "ALBUM", "TRACKNUMBER", "DATE", "GENRE"};
            const Bytes name = old ? old->raw.substr(0, old->raw.find('=')) : Bytes(NAMES[f]);  // its spelling is kept
            for (const Str& one : each) out.push_back(name + '=' + utf8(one));
            return;
        }
        Str text = value;
        if (version == 4 && l.several(f)) {  // ID3v2.4 keeps them apart with a NUL; 2.3 has no way, so there it is one text
            text = each[0];
            for (size_t i = 1; i < each.size(); i++) text += L'\0' + each[i];
        }
        out.push_back(make_frame(version, f, text));
    };
    for (int i = 0; i < int(l.items.size()); i++) {
        const Item& item = l.items[i];
        if (item.field < 0 || !changed[item.field]) out.push_back(item.raw);
        else if (i == place[item.field]) add(item.field, &item);
    }
    for (int f = 0; f < FIELDS; f++)
        if ((changed[f] || first) && place[f] < 0 && (f != YEAR || version != 3 || four_digits(now.year))) add(f, nullptr);
    if (first && !v1_comment(l.v1).empty()) out.push_back(comment_frame(version, v1_comment(l.v1)));

    v1 = l.v1;
    if (!v1.empty())
        for (int f = 0; f < FIELDS; f++)
            if (changed[f]) v1_put(v1, f, now.*MEMBER[f]);

    if (!l.flac) {
        front.clear();
        Bytes body;
        for (const Bytes& one : out) body += one;
        if (body.empty()) return nullptr;  // a tag without frames is not allowed
        size_t padding = l.room >= body.size() && l.room - body.size() <= 65536 ? l.room - body.size() : 1024;
        if (body.size() + padding > MOST_TAG) return L"The new tag would be too large";
        front = "ID3";
        front += char(version);
        front += '\0';
        front += char(l.experimental);
        add_seven(front, uint32_t(body.size() + padding));
        front += body;
        front.append(padding, '\0');
        return nullptr;
    }

    Bytes comments;
    add_little(comments, uint32_t(l.comments ? l.vendor.size() : 6));
    comments += l.comments ? l.vendor : Bytes("Wasabi");
    add_little(comments, uint32_t(out.size()));
    for (const Bytes& one : out) {
        add_little(comments, uint32_t(one.size()));
        comments += one;
        if (comments.size() > 0xFFFFFF) return L"The new tag would be too large for a FLAC file";
    }
    std::vector<std::pair<int, const Bytes*>> blocks;
    size_t used = 0;
    for (const Block& block : l.blocks)
        if (block.type != 1) blocks.push_back({block.type, block.type == 4 ? &comments : &block.data});
    if (!l.comments && !out.empty()) blocks.insert(blocks.begin() + 1, {4, &comments});
    for (const auto& block : blocks) used += 4 + block.second->size();
    // Padding takes up the difference, so that the sound stays where it was
    const size_t before = size_t(l.from) - 4, spare = before - used;
    Bytes padding;
    if (before != used) {
        padding.assign(before >= used + 4 && spare - 4 <= 1 << 20 ? spare - 4 : 4096, '\0');
        blocks.push_back({1, &padding});
    }
    front = "fLaC";
    for (size_t i = 0; i < blocks.size(); i++) {
        const uint32_t size = uint32_t(blocks[i].second->size());
        add_big(front, uint32_t(blocks[i].first | (i + 1 == blocks.size() ? 128 : 0)) << 24 | size);
        front += *blocks[i].second;
    }
    return nullptr;
}

// ---------------------------------------------------------------- saving

Str trouble(const wchar_t* what, DWORD code) {
    if (code == ERROR_DISK_FULL || code == ERROR_HANDLE_DISK_FULL) return L"There is not enough room on the disk";
    if (code == ERROR_SHARING_VIOLATION || code == ERROR_LOCK_VIOLATION) return L"Another program is using the file";
    if (code == ERROR_ACCESS_DENIED) return L"Windows does not allow this file to be changed";
    return Str(what) + L" (Windows error " + std::to_wstring(code) + L")";
}

bool remove_file(const Str& path) {
    for (int i = 0; i < 20; i++) {  // a virus scanner may hold it for a moment
        if (DeleteFileW(path.c_str()) || GetLastError() == ERROR_FILE_NOT_FOUND) return true;
        Sleep(50);
    }
    return false;
}

bool flush_file(const Str& path) {
    for (int i = 0; i < 20; i++) {  // as above. Only the opening is tried again: a flush that failed must count
        Handle file(open(path, GENERIC_WRITE, ALL));
        if (file) return FlushFileBuffers(file.h);
        Sleep(50);
    }
    return false;
}

struct Temporary {  // removed, unless it has become the file itself
    Str path;
    bool mine = false;
    ~Temporary() {
        if (mine) remove_file(path);
    }
};

bool is_file(const Str& path, const Stamp& wanted) {  // that very file, under whatever name
    Handle file(open(path, FILE_READ_ATTRIBUTES, ALL));
    Stamp found;
    return file && found.get(file.h) && found.volume == wanted.volume && found.index == wanted.index;
}

// front + the original's sound + v1
bool write_new(HANDLE out, HANDLE in, const Layout& l, const Bytes& front, const Bytes& v1, Byte* buffer) {
    if (!write_all(out, front.data(), front.size())) return false;
    for (uint64_t at = l.from; at < l.to;) {
        size_t part = size_t(std::min<uint64_t>(CHUNK, l.to - at));
        if (!read_at(in, at, buffer, part) || !write_all(out, buffer, part)) return false;
        at += part;
    }
    return write_all(out, v1.data(), v1.size()) && FlushFileBuffers(out);
}

bool read_back(HANDLE made, HANDLE original, const Layout& l, const Bytes& front, const Bytes& v1, const TagFields& wanted, Byte* buffer) {
    const uint64_t sound = l.to - l.from;
    Stamp stamp;
    if (!stamp.get(made) || stamp.size != front.size() + sound + v1.size()) return false;
    Bytes found(front.size(), 0);
    if (!read_at(made, 0, found.data(), found.size()) || found != front) return false;
    found.resize(v1.size());
    if (!read_at(made, front.size() + sound, found.data(), found.size()) || found != v1) return false;
    for (uint64_t at = 0; at < sound;) {
        size_t part = size_t(std::min<uint64_t>(CHUNK, sound - at));
        if (!read_at(made, front.size() + at, buffer, part) || !read_at(original, l.from + at, buffer + CHUNK, part) ||
            memcmp(buffer, buffer + CHUNK, part)) return false;
        at += part;
    }
    Layout again;
    if (parse(made, stamp.size, l.flac, again) || again.from != front.size() || again.to - again.from != sound) return false;
    for (int f = 0; f < FIELDS; f++)
        if (again.shown.*MEMBER[f] != wanted.*MEMBER[f]) return false;
    return true;
}

bool save(const Str& path, const TagFields& now, const bool (&changed)[FIELDS], Str& error) {
    bool flac;
    if (const wchar_t* why = refused_file(path, flac)) return error = why, false;
    {   // permissions, which the swap alone would not ask about. Who holds the file is looked at below
        Handle may(open(path, FILE_WRITE_DATA, ALL));
        if (!may && GetLastError() != ERROR_SHARING_VIOLATION) return error = trouble(L"The file cannot be changed", GetLastError()), false;
    }
    // Held until the swap is done: nothing else can write into it meanwhile
    Handle original(open(path, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE));
    if (!original) return error = trouble(UNREAD, GetLastError()), false;
    Stamp before;
    if (!before.get(original.h)) return error = UNREAD, false;
    Layout l;
    if (const wchar_t* why = parse(original.h, before.size, flac, l)) return error = why, false;
    // What the fields will read as: parts that are empty or double are left out, and a genre's number becomes its name
    TagFields goal = now;
    for (int f = 0; f < FIELDS; f++)
        if (changed[f]) goal.*MEMBER[f] = joined(parts(now.*MEMBER[f], l.several(f), !flac && f == GENRE));
    if (!flac && l.version != 4 && changed[YEAR] && !goal.year.empty() && !four_digits(goal.year))
        return error = L"In this file the year must be four digits", false;
    Bytes front, v1;
    if (const wchar_t* why = build(l, goal, changed, front, v1)) return error = why, false;
    TagFields wanted = l.shown;
    for (int f = 0; f < FIELDS; f++)
        if (changed[f]) wanted.*MEMBER[f] = goal.*MEMBER[f];

    // Short names beside the file, so that a long path that can be played can be saved too
    const Str folder = path.substr(0, path.find_last_of(L"\\/") + 1);
    LARGE_INTEGER moment;
    QueryPerformanceCounter(&moment);
    Str name, backup;
    for (unsigned i = 0; i < 100; i++) {
        wchar_t number[5];
        swprintf(number, 5, L"%04x", unsigned(moment.QuadPart + GetCurrentProcessId() + i) & 0xFFFF);
        name = folder + L"~wasabi-" + number;
        backup = name + L".old";
        if (!exists(backup) && !exists(name + L".new")) break;
    }
    Temporary temporary;
    temporary.path = name + L".new";
    const std::unique_ptr<Byte[]> buffer(new Byte[2 * CHUNK]);
    {
        Handle out(CreateFileW(temporary.path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr));
        if (!out) return error = trouble(L"The new file cannot be made", GetLastError()), false;
        temporary.mine = true;
        if (!write_new(out.h, original.h, l, front, v1, buffer.get())) return error = trouble(L"The new file cannot be written", GetLastError()), false;
    }
    {
        Handle made(open(temporary.path, GENERIC_READ, ALL));
        if (!made || !read_back(made.h, original.h, l, front, v1, wanted, buffer.get()))
            return error = L"The new file did not read back as it should", false;
    }
    {
        Handle current(open(path, FILE_READ_ATTRIBUTES, ALL));
        Stamp after;
        if (!current || !after.get(current.h) || !after.same(before)) return error = L"The file was changed by another program meanwhile", false;
    }
    if (exists(backup)) return error = L"A file is in the way of saving", false;  // ReplaceFileW would overwrite it
    // On FAT and exFAT a file's index changes with its name, so after a rename the original is asked again
    auto held = [&] {
        Stamp found;
        return found.get(original.h) ? found : before;
    };
    if (!ReplaceFileW(path.c_str(), temporary.path.c_str(), backup.c_str(), 0, nullptr, nullptr)) {
        const DWORD code = GetLastError();
        error = trouble(L"The file could not be replaced", code);
        if (!exists(path) && exists(backup)) MoveFileExW(backup.c_str(), path.c_str(), 0);
        const Stamp mine = held();
        if (!is_file(path, mine)) {  // say where things are only after looking
            if (is_file(backup, mine)) error += L". Your original is kept as " + backup;
            else if (exists(backup)) error += L". A file is kept as " + backup;
        } else if (exists(backup)) error += L". A copy is kept as " + backup;
        // The new file only goes while something else is left
        temporary.mine = exists(path) || exists(backup);
        if (!temporary.mine) error += L". The new version is kept as " + temporary.path;
        return false;
    }
    temporary.mine = false;
    // What was moved aside must be the file that was read: another program may have saved just before the swap
    if (!is_file(backup, held())) {
        if (MoveFileExW(backup.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) error = L"The file was changed by another program meanwhile";
        else error = L"The file was changed by another program meanwhile. Its version is kept as " + backup;
        return false;
    }
    original.close();
    if (!flush_file(path))
        return error = L"Saved, but Windows did not confirm that it is on the disk. The old version is kept as " + backup, true;
    if (!remove_file(backup)) error = L"Saved. The old version could not be removed and is kept as " + backup;
    return true;
}

}  // namespace

bool read_tag_fields(const Str& path, TagFields& fields, Str& why) {
    fields = {};
    why.clear();
    try {
        bool flac;
        if (const wchar_t* refusal = refused_file(path, flac)) return why = refusal, false;
        Handle file(open(path, GENERIC_READ, ALL));
        Stamp stamp;
        if (!file || !stamp.get(file.h)) return why = trouble(UNREAD, GetLastError()), false;
        Layout l;
        if (const wchar_t* refusal = parse(file.h, stamp.size, flac, l)) return why = refusal, false;
        fields = l.shown;
        return true;
    } catch (...) {
        why = L"There is not enough memory";
        return false;
    }
}

bool write_tags(const Str& path, const TagFields& was, const TagFields& now, Str& error) {
    error.clear();
    bool changed[FIELDS], any = false;
    for (int f = 0; f < FIELDS; f++) {
        changed[f] = was.*MEMBER[f] != now.*MEMBER[f];
        any |= changed[f];
        if (changed[f] && !writable(now.*MEMBER[f])) return error = L"A field is too long, or has a character that cannot be saved", false;
    }
    if (!any) return true;
    try {
        return save(path, now, changed, error);
    } catch (...) {
        error = L"There is not enough memory";
        return false;
    }
}
