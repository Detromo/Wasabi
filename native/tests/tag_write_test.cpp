// run.ps1: fast links tags miniaudio
// Writing tags (tag_write.cpp). Usage: tag_write_test.exe <temp folder> <samples folder>
// It includes tag_write.cpp so that the Windows calls it saves with can be made to fail: a full disk, a swap that stops
// half way, a file changed by someone else. Results are read with the parser below, which shares nothing with the program.
#include <windows.h>
#include <string>

namespace fault {
int writes = -1;       // WriteFile calls that still work before the disk is "full"; -1: all
int spoil = -1;        // the WriteFile call that writes one byte wrong
int flush = 0;         // 1: FlushFileBuffers fails; 2: only from the second call on
int flushes = 0;
int stuck = 0;         // 1: the old version cannot be deleted
void (*before_swap)() = nullptr;
int fat = 0;           // 1: a file's index changes when it is renamed, as on FAT and exFAT
int busy = 0;          // this many opens for the last flush fail, as while a virus scanner holds the new file
int swap = 0;          // the error ReplaceFileW gives; 1177 first leaves things as Windows does then
int move = 0;          // 1: MoveFileExW fails
void (*meanwhile)() = nullptr;  // runs while the new file is being saved

BOOL about(HANDLE file, BY_HANDLE_FILE_INFORMATION* info) {
    if (!GetFileInformationByHandle(file, info)) return FALSE;
    if (fat) {  // an index made from where the file is now
        wchar_t name[1024] = {};
        GetFinalPathNameByHandleW(file, name, 1024, 0);
        DWORD index = 2166136261u;
        for (const wchar_t* c = name; *c; c++) index = (index ^ *c) * 16777619u;
        info->nFileIndexHigh = 0, info->nFileIndexLow = index;
    }
    return TRUE;
}
HANDLE create(const wchar_t* path, DWORD access, DWORD share, SECURITY_ATTRIBUTES* security, DWORD how, DWORD flags, HANDLE model) {
    if (busy && access == GENERIC_WRITE && how == OPEN_EXISTING) {
        busy--;
        SetLastError(ERROR_SHARING_VIOLATION);
        return INVALID_HANDLE_VALUE;
    }
    return CreateFileW(path, access, share, security, how, flags, model);
}
BOOL write(HANDLE file, const void* from, DWORD size, DWORD* done, OVERLAPPED* where) {
    if (!writes) return SetLastError(ERROR_DISK_FULL), FALSE;
    if (writes > 0) writes--;
    if (spoil >= 0 && !spoil-- && size) {
        std::string copy(static_cast<const char*>(from), size);
        copy[size / 2] ^= 1;
        return WriteFile(file, copy.data(), size, done, where);
    }
    return WriteFile(file, from, size, done, where);
}
BOOL flushed(HANDLE file) {
    if (meanwhile) meanwhile();
    flushes++;
    if (flush == 1 || (flush == 2 && flushes > 1)) return SetLastError(ERROR_DISK_FULL), FALSE;
    return FlushFileBuffers(file);
}
BOOL replace(const wchar_t* path, const wchar_t* made, const wchar_t* backup, DWORD flags, void* a, void* b) {
    if (before_swap) before_swap();
    if (!swap) return ReplaceFileW(path, made, backup, flags, a, b);
    if (swap == 1177) MoveFileW(path, backup);
    SetLastError(DWORD(swap));
    return FALSE;
}
BOOL deleted(const wchar_t* path) {
    if (stuck && wcsstr(path, L".old")) return SetLastError(ERROR_ACCESS_DENIED), FALSE;
    return DeleteFileW(path);
}
BOOL moved(const wchar_t* from, const wchar_t* to, DWORD flags) {
    if (move) return SetLastError(ERROR_ACCESS_DENIED), FALSE;
    return MoveFileExW(from, to, flags);
}
}  // namespace fault

#define WriteFile fault::write
#define FlushFileBuffers fault::flushed
#define ReplaceFileW fault::replace
#define MoveFileExW fault::moved
#define DeleteFileW fault::deleted
#define GetFileInformationByHandle fault::about
#define CreateFileW fault::create
#include "../src/tag_write.cpp"
#undef WriteFile
#undef FlushFileBuffers
#undef ReplaceFileW
#undef MoveFileExW
#undef DeleteFileW
#undef GetFileInformationByHandle
#undef CreateFileW

#include <sddl.h>
#define MA_NO_DEVICE_IO
#define MA_NO_THREADING
#define MA_NO_ENCODING
#define MA_NO_GENERATION
#define MA_NO_ENGINE
#define MA_NO_NODE_GRAPH
#define MA_NO_RESOURCE_MANAGER
#define MA_NO_VORBIS
#define MA_DR_MP3_FLOAT_OUTPUT
#include "miniaudio.h"
#include "check.h"

using check::be;
using check::le;
using std::string;

static Str dir, samples;
static string mp3_sound_bytes, flac_info, flac_sound;  // from the committed samples

// ---------------------------------------------------------------- building files

static string syncs(size_t v) { return {char(v >> 21 & 127), char(v >> 14 & 127), char(v >> 7 & 127), char(v & 127)}; }
static string fr(int version, const char* id, const string& data, int flags = 0) {
    return id + (version == 4 ? syncs(data.size()) : be(unsigned(data.size()), 4)) + be(unsigned(flags), 2) + data;
}
static string latin(const string& text) { return '\0' + text; }
static string wide(const string& text) {
    string out;
    for (char c : text) out += c, out += '\0';
    return out;
}
static string id3(int version, const string& body, size_t padding = 0, int flags = 0) {
    string out = string("ID3") + char(version) + '\0' + char(flags) + syncs(body.size() + padding) + body + string(padding, '\0');
    if (flags & 0x10) out += string("3DI") + char(version) + '\0' + char(flags) + syncs(body.size() + padding);
    return out;
}
static string field(const string& text, size_t size) {
    string out = text.substr(0, size);
    out.resize(size, '\0');
    return out;
}
static string v1(const string& title, const string& artist, const string& album, const string& year, int track, int genre) {
    return "TAG" + field(title, 30) + field(artist, 30) + field(album, 30) + field(year, 4) + field("a comment", 29) + char(track) + char(genre);
}
static string comments(const std::vector<string>& list, const string& vendor = "tester") {
    string out = le(unsigned(vendor.size()), 4) + vendor + le(unsigned(list.size()), 4);
    for (const string& one : list) out += le(unsigned(one.size()), 4) + one;
    return out;
}
using Metadata = std::vector<std::pair<int, string>>;
static string flac(const Metadata& more, const string& front = "") {
    Metadata all{{0, flac_info}};
    all.insert(all.end(), more.begin(), more.end());
    string out = front + "fLaC";
    for (size_t i = 0; i < all.size(); i++)
        out += char(all[i].first | (i + 1 == all.size() ? 128 : 0)) + be(unsigned(all[i].second.size()), 3) + all[i].second;
    return out + flac_sound;
}

// ---------------------------------------------------------------- reading them again

struct Read {
    int version = 0;
    std::vector<std::pair<string, string>> frames;  // id, the whole frame
    std::vector<std::pair<int, string>> blocks;
    std::vector<string> comments;
    string v1, sound;
    bool good = true;
};

static unsigned number(const string& s, size_t at, int count, int bits, bool big_first) {
    unsigned v = 0;
    for (int i = 0; i < count; i++) v |= unsigned(static_cast<unsigned char>(s[at + i])) << bits * (big_first ? count - 1 - i : i);
    return v;
}

static Read look(const string& file) {
    Read r;
    string s = file;
    if (s.size() >= 128 && s.compare(s.size() - 128, 3, "TAG") == 0) r.v1 = s.substr(s.size() - 128), s.resize(s.size() - 128);
    size_t at = 0;
    if (s.compare(0, 3, "ID3") == 0) {
        r.version = s[3];
        size_t end = 10 + number(s, 6, 4, 7, true);
        r.good &= end <= s.size();
        for (at = 10; r.good && at + 10 <= end && s[at];) {
            size_t size = 10 + number(s, at + 4, 4, r.version == 4 ? 7 : 8, true);
            r.good &= at + size <= end;
            if (r.good) r.frames.push_back({s.substr(at, 4), s.substr(at, size)});
            at += size;
        }
        for (; r.good && at < end; at++) r.good &= !s[at];
        at = end + (s[5] & 0x10 ? 10 : 0);
    } else if (s.compare(0, 4, "fLaC") == 0) {
        bool last = false;
        for (at = 4; r.good && !last;) {
            r.good = at + 4 <= s.size();
            if (!r.good) break;
            last = s[at] & 128;
            size_t size = number(s, at + 1, 3, 8, true);
            r.good = at + 4 + size <= s.size();
            if (!r.good) break;
            r.blocks.push_back({s[at] & 127, s.substr(at + 4, size)});
            if ((s[at] & 127) == 4) {
                const string& c = r.blocks.back().second;
                size_t p = 4 + number(c, 0, 4, 8, false);
                unsigned count = number(c, p, 4, 8, false);
                for (p += 4; count--; p += 4 + r.comments.back().size()) r.comments.push_back(c.substr(p + 4, number(c, p, 4, 8, false)));
                r.good &= p == c.size();
            }
            at += 4 + size;
        }
    }
    r.sound = s.substr(std::min(at, s.size()));
    return r;
}

static std::vector<float> decoded(const string& file) {
    ma_decoder_config config = ma_decoder_config_init(ma_format_f32, 0, 0);
    ma_uint64 count = 0;
    void* pcm = nullptr;
    if (ma_decode_memory(file.data(), file.size(), &config, &count, &pcm) != MA_SUCCESS) return {};
    const float* from = static_cast<float*>(pcm);
    std::vector<float> out(from, from + count);  // the first channel's worth is enough beside the byte comparison
    ma_free(pcm, nullptr);
    return out;
}

// ---------------------------------------------------------------- one file in a folder of its own

struct Case {
    Str folder, path;
    Case(const Str& name, const string& data) {
        static int made = 0;
        folder = dir + L"\\" + std::to_wstring(++made);
        CreateDirectoryW(folder.c_str(), nullptr);
        path = folder + L"\\" + name;
        check::put(path, data);
    }
    string now() const { return check::get(path); }
    std::vector<Str> files() const {
        std::vector<Str> out;
        WIN32_FIND_DATAW found;
        HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &found);
        if (h == INVALID_HANDLE_VALUE) return out;
        do
            if (found.cFileName[0] != L'.') out.push_back(found.cFileName);
        while (FindNextFileW(h, &found));
        FindClose(h);
        return out;
    }
};

#define NOTE(ok, what) check::that(bool(ok), (string(label) + ": " + (what)).c_str(), __FILE__, __LINE__)

static bool equal(const TagFields& a, const TagFields& b) {
    return a.title == b.title && a.artist == b.artist && a.album == b.album && a.track == b.track && a.year == b.year && a.genre == b.genre;
}
static string narrow(const Str& text) {
    string out;
    for (wchar_t c : text) out += c < 128 ? char(c) : '?';
    return out;
}

// Saves `edit` applied to what the file holds, and checks all that must hold after every save
template <class Edit>
static Read saved(const char* label, const Case& c, Edit edit) {
    const string before = c.now();
    const Read old = look(before);
    TagFields was;
    Str why;
    NOTE(read_tag_fields(c.path, was, why), "to be readable, not: " + narrow(why));
    TagFields wanted = was;
    edit(wanted);
    NOTE(write_tags(c.path, was, wanted, why) && why.empty(), "to be saved, not: " + narrow(why));
    const string after = c.now();
    const Read made = look(after);
    NOTE(made.good, "a file that another parser reads exactly");
    NOTE(made.sound == old.sound, "the sound bytes unchanged");
    const std::vector<float> a = decoded(before), b = decoded(after);
    NOTE(!a.empty() && a == b, "the decoded sound unchanged");
    NOTE(c.files().size() == 1, "nothing left beside the file");
    TagFields again;
    NOTE(read_tag_fields(c.path, again, why) && equal(again, wanted), "the fields to read back as wanted");
    // Wasabi's own reader must see the same
    const Tags tags = read_tags(c.path);
    NOTE(wanted.title.size() > 1000 || tags.title == wanted.title, "the program's tag reader to see the title");
    if (wanted.artist.find(L';') == Str::npos)  // two of them: it joins them with a comma
        NOTE(tags.artist == wanted.artist && tags.album == wanted.album, "the program's tag reader to see artist and album");
    NOTE(tags.number == wcstol(wanted.track.c_str(), nullptr, 10), "the program's tag reader to see the track number");
    return made;
}

// Refused: a reason, the same bytes, nothing beside
static void refused(const char* label, const Case& c, const wchar_t* part = L"") {
    const string before = c.now();
    TagFields fields, none;
    Str why, error;
    NOTE(!read_tag_fields(c.path, fields, why) && !why.empty(), "reading to be refused with a reason");
    NOTE(why.find(part) != Str::npos, "another reason than: " + narrow(why));
    TagFields wanted;
    wanted.title = L"new";
    NOTE(!write_tags(c.path, none, wanted, error) && !error.empty(), "saving to be refused with a reason");
    NOTE(c.now() == before && c.files().size() == 1, "the file byte for byte the same, and nothing beside it");
}

// A save that fails: false, a reason, the same bytes, nothing beside
static Str failed_save(const char* label, const Case& c) {
    const string before = c.now();
    TagFields was;
    Str why;
    NOTE(read_tag_fields(c.path, was, why), "to be readable");
    TagFields wanted = was;
    wanted.title = L"a new title";
    NOTE(!write_tags(c.path, was, wanted, why) && !why.empty(), "the save to fail with a reason");
    NOTE(c.now() == before && c.files().size() == 1, "the file byte for byte the same, and nothing beside it");
    return why;
}

static string frame_of(const Read& r, const string& id, int which = 0) {
    for (const auto& f : r.frames)
        if (f.first == id && !which--) return f.second;
    return "";
}
static int count_of(const Read& r, const string& id) {
    int n = 0;
    for (const auto& f : r.frames) n += f.first == id;
    return n;
}

static const string PICTURE_DATA = [] {
    string out = latin("image/png") + string("\0\x03\0", 3);
    for (int i = 0; i < 70000; i++) out += char(i * 7 + i / 251);
    return out;
}();

static string v23() {
    return fr(3, "TPE2", latin("Band")) + fr(3, "TIT2", latin("Old title")) + fr(3, "APIC", PICTURE_DATA) +
           fr(3, "TPE1", latin("Old artist")) + fr(3, "TALB", latin("Old album")) + fr(3, "TRCK", latin("3/12")) +
           fr(3, "TYER", latin("1999")) + fr(3, "TCON", latin("Rock")) +
           fr(3, "TXXX", latin(string("replaygain_track_gain\0-6.00 dB", 30))) + fr(3, "PRIV", string("me\0\xFF\xFB secret", 11), 0x8000);
}

// ---------------------------------------------------------------- MP3

static void id3_tags() {
    const Str long_text = Str(3000, L'x') + L"\u00E9 \u041F\u0440\u0438\u0432\u0435\u0442 \u65E5\u672C \U0001F3B5";
    for (int version : {3, 4}) {
        const char* label = version == 3 ? "ID3v2.3" : "ID3v2.4";
        const string body = version == 3 ? v23()
            : fr(4, "TPE2", latin("Band")) + fr(4, "TIT2", "\x03Old title") + fr(4, "APIC", PICTURE_DATA) + fr(4, "TPE1", latin("Old artist")) +
              fr(4, "TALB", latin("Old album")) + fr(4, "TRCK", latin("3/12")) + fr(4, "TDRC", latin("1999-05-01")) + fr(4, "TCON", latin("Rock")) +
              fr(4, "TXXX", latin(string("replaygain_track_gain\0-6.00 dB", 30))) + fr(4, "PRIV", string("me\0\xFF\xFB secret", 11));
        Case c(L"a.mp3", id3(version, body, 500) + mp3_sound_bytes);
        const Read old = look(c.now());
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.title == L"Old title" && was.artist == L"Old artist" && was.album == L"Old album" &&
                 was.track == L"3/12" && was.year == (version == 3 ? L"1999" : L"1999-05-01") && was.genre == L"Rock",
             "the fields of the file as they are, track with its total");

        Read made = saved(label, c, [&](TagFields& f) { f.title = long_text; });
        NOTE(made.version == version, "the tag's version kept");
        for (const auto& f : old.frames)
            if (f.first != "TIT2") NOTE(frame_of(made, f.first) == f.second, "every other frame byte for byte: " + f.first);
        NOTE(made.frames.size() == old.frames.size() && made.frames[1].first == "TIT2", "the new frame where the old one was");
        const string title = frame_of(made, "TIT2");
        if (version == 3) NOTE(title.size() > 13 && title.substr(10, 5) == string("\x01\xFF\xFE" "x\0", 5), "UTF-16 with a mark in ID3v2.3");
        else NOTE(title.size() > 11 && title.substr(10, 2) == "\x03x", "UTF-8 in ID3v2.4");

        made = saved(label, c, [](TagFields& f) { f.year = L"2024", f.track = L"4/12", f.genre = L"", f.artist = L"\u00C5sa"; });
        NOTE(!count_of(made, "TCON"), "an emptied field to be removed");
        NOTE(count_of(made, version == 3 ? "TYER" : "TDRC") == 1, "the year in the frame of the version");
        NOTE(frame_of(made, "APIC") == frame_of(old, "APIC") && frame_of(made, "TXXX") == frame_of(old, "TXXX"), "picture and gain kept");
        saved(label, c, [](TagFields& f) { f.genre = L"Jazz", f.album = L""; });
    }
    {
        const char* label = "several frames of a kind";
        const string body = fr(3, "TIT2", latin("One")) + fr(3, "TPE1", latin("Ann")) + fr(3, "TIT2", latin("Two")) + fr(3, "TPE1", latin("Bo")) +
                            fr(3, "TDRC", latin("2001")) + fr(3, "TYER", latin("1999"));
        Case c(L"a.mp3", id3(3, body) + mp3_sound_bytes);
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.title == L"One; Two" && was.year == L"1999", "both titles shown, TYER first in ID3v2.3");
        TagFields now = was;
        now.title = L"Three", now.year = L"2010";
        NOTE(write_tags(c.path, was, now, why), "to be saved");
        const Read made = look(c.now());
        NOTE(count_of(made, "TIT2") == 1 && count_of(made, "TYER") == 1 && !count_of(made, "TDRC"), "one frame for a changed field");
        NOTE(count_of(made, "TPE1") == 2 && frame_of(made, "TPE1", 1) == fr(3, "TPE1", latin("Bo")), "an unchanged field never rewritten");
        NOTE(made.sound == mp3_sound_bytes, "the sound bytes unchanged");
    }
    {
        const char* label = "v2.4 year in TYER";
        Case c(L"a.mp3", id3(4, fr(4, "TYER", latin("1980"))) + mp3_sound_bytes);
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.year == L"1980", "TYER read when there is no TDRC");
        const Read made = saved(label, c, [](TagFields& f) { f.year = L"1981"; });
        NOTE(count_of(made, "TDRC") == 1 && !count_of(made, "TYER"), "written as TDRC");
    }
    {
        const char* label = "no tag";
        Case c(L"a.mp3", mp3_sound_bytes);
        Read made = saved(label, c, [](TagFields& f) { f.title = L"T", f.artist = L"A", f.album = L"B", f.track = L"7", f.year = L"2000", f.genre = L"Pop"; });
        NOTE(made.version == 3 && made.frames.size() == 6 && made.v1.empty(), "a new ID3v2.3 tag, and no old one");
        made = saved(label, c, [](TagFields& f) { f = {}; });
        NOTE(!made.version && c.now() == mp3_sound_bytes, "with all fields emptied, the file as it was without a tag");
    }
    {
        const char* label = "ID3v1 only";
        const string old_tag = v1("Old title", "Old artist", "Old album", "1990", 5, 17);
        Case c(L"a.mp3", mp3_sound_bytes + old_tag);
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.title == L"Old title" && was.year == L"1990" && was.track == L"5" && was.genre == L"Rock",
             "the old tag's fields");
        Read made = saved(label, c, [](TagFields& f) { f.title = L"A title that is longer than thirty characters", f.genre = L"jazz"; });
        NOTE(made.v1.substr(3, 30) == "A title that is longer than th" && made.v1[127] == 8, "the old tag updated, cut to its size");
        NOTE(made.v1.substr(33, 94) == old_tag.substr(33, 94), "the rest of the old tag as it was");
        for (const char* id : {"TIT2", "TPE1", "TALB", "TRCK", "TYER", "TCON"}) NOTE(count_of(made, id) == 1, string("the new tag to hold every field: ") + id);
        NOTE(frame_of(made, "COMM") == fr(3, "COMM", string("\x01" "eng" "\xFF\xFE\0\0\xFF\xFE", 10) + wide("a comment")), "the old comment taken along");
        made = saved(label, c, [](TagFields& f) { f.artist = L"", f.track = L"", f.year = L"", f.genre = L"Polka Metal"; });
        NOTE(made.v1.substr(33, 30) == string(30, '\0') && !made.v1[126] && static_cast<unsigned char>(made.v1[127]) == 255,
             "emptied fields cleared in the old tag too");
    }
    {
        const char* label = "ID3v1.0 comment";
        string old_tag = v1("t", "a", "b", "1990", 'z', 0);
        old_tag[125] = 'y';
        Case c(L"a.mp3", id3(3, fr(3, "TIT2", latin("t"))) + mp3_sound_bytes + old_tag);
        const Read made = saved(label, c, [](TagFields& f) { f.track = L"9"; });
        NOTE(made.v1 == old_tag, "the end of a long comment not to be overwritten by a track number");
    }
    {
        const char* label = "extended header, padding and footer";
        const string one = fr(3, "TIT2", latin("t")), two = fr(4, "TIT2", latin("t"));
        for (const string& data : {id3(3, be(6, 4) + be(0, 2) + be(20, 4) + one, 20, 0x40), id3(4, syncs(6) + string("\x01\0", 2) + two, 30, 0x40),
                                   id3(4, two, 0, 0x10), id3(3, one, 100000)}) {
            Case c(L"a.mp3", data + mp3_sound_bytes);
            const Read made = saved(label, c, [](TagFields& f) { f.title = L"new"; });
            NOTE(made.frames.size() == 1 && !(c.now()[5] & 0x50), "a plain tag after saving");
            NOTE(c.now().size() < mp3_sound_bytes.size() + 2000, "no huge padding carried over");
        }
        Case c(L"a.mp3", id3(3, one, 400) + mp3_sound_bytes);
        const size_t size = c.now().size();
        saved(label, c, [](TagFields& f) { f.title = L"longer title"; });
        NOTE(c.now().size() == size, "the padding used, so the tag keeps its size");
    }
    {
        const char* label = "syncsafe sizes";
        // A large frame before padding: read as a plain size it would reach into the padding, and still be itself
        const string body = fr(4, "TIT2", latin("t")) + fr(4, "COMM", string(200, 'c'));
        Case c(L"a.mp3", id3(4, body, 1000) + mp3_sound_bytes);
        const Read made = saved(label, c, [](TagFields& f) { f.title = L"new"; });
        NOTE(frame_of(made, "COMM") == fr(4, "COMM", string(200, 'c')), "a frame over 127 bytes kept");
        const string plain = fr(3, "COMM", string(200, 'c')) + fr(3, "TIT2", latin("t"));
        refused("plain sizes in ID3v2.4", Case(L"a.mp3", id3(4, plain, 10) + mp3_sound_bytes), L"sizes");
        // 256 written plainly reads as 128 when taken as syncsafe, and here both ways fill the tag exactly
        const string two_ways = "COMM" + be(256, 4) + be(0, 2) + string(128, 'c') + fr(4, "PRIV", string(118, 'p'));
        refused("sizes that read two ways", Case(L"a.mp3", id3(4, two_ways) + mp3_sound_bytes), L"sizes");
    }
}

// ---------------------------------------------------------------- FLAC

static void flac_tags() {
    const string picture = be(3, 4) + be(9, 4) + "image/png" + string(16, '\0') + be(70000, 4) + PICTURE_DATA.substr(0, 70000);
    const std::vector<string> old{"TiTlE=Old title", "COMMENT=keep me", "artist=Ann", "Artist=Bo", "ALBUM=Old album", "TRACKNUMBER=3",
                                  "year=1990", "Date=1999", "GENRE=Rock", "REPLAYGAIN_TRACK_GAIN=-6.00 dB", "not a pair"};
    const Metadata more{{4, comments(old)}, {6, picture}, {2, "appl data"}, {1, string(5000, '\0')}, {6, picture + "x"}, {1, string(50, '\0')}};
    {
        const char* label = "FLAC";
        Case c(L"a.FLAC", flac(more));
        const size_t size = c.now().size();
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.title == L"Old title" && was.artist == L"Ann; Bo" && was.year == L"1999" && was.track == L"3",
             "comments whatever their letter case; DATE before YEAR");
        Read made = saved(label, c, [](TagFields& f) { f.title = L"\u65E5\u672C " + Str(3000, L'y'), f.year = L"2024"; });
        std::vector<string> want = old;
        want[0] = "TiTlE=\xE6\x97\xA5\xE6\x9C\xAC " + string(3000, 'y');
        want[7] = "Date=2024";
        want.erase(want.begin() + 6);
        NOTE(made.comments == want, "only the changed comments rewritten, in place, with their spelling");
        NOTE(made.blocks.size() == 6 && made.blocks[2] == std::make_pair(6, picture) && made.blocks[4] == std::make_pair(6, picture + "x") &&
                 made.blocks[3] == std::make_pair(2, string("appl data")) && made.blocks[0] == std::make_pair(0, flac_info),
             "stream information, pictures and other blocks byte for byte");
        NOTE(made.blocks.size() == 6 && made.blocks[5].first == 1, "one padding block at the end");
        NOTE(c.now().size() == size, "the padding used, so the sound stays where it was");
        made = saved(label, c, [](TagFields& f) { f.title = L"s", f.artist = L"Cy", f.genre = L""; });
        NOTE(c.now().size() == size, "freed room given back to the padding");
        NOTE(std::count(made.comments.begin(), made.comments.end(), "artist=Cy") == 1 && made.comments.size() == 8,
             "one comment for a changed field that was there twice, none for an emptied one");
        saved(label, c, [](TagFields& f) { f = {}; });
        NOTE(look(c.now()).comments == (std::vector<string>{"COMMENT=keep me", "REPLAYGAIN_TRACK_GAIN=-6.00 dB", "not a pair"}), "only the six fields removed");
    }
    {
        const char* label = "FLAC without comments";
        Case c(L"a.flac", flac({}));
        const Read made = saved(label, c, [](TagFields& f) { f.title = L"T", f.track = L"2/9"; });
        NOTE(made.blocks.size() == 3 && made.blocks[1].first == 4 && made.blocks[2].first == 1, "a comment block and padding added");
        NOTE(made.comments == (std::vector<string>{"TITLE=T", "TRACKNUMBER=2/9"}), "the new comments");
    }
    {
        const char* label = "FLAC with an old tag at its end";
        Case c(L"a.flac", flac({{4, comments({"TITLE=t"})}}) + v1("t", "a", "b", "1990", 1, 2));
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.artist.empty(), "the old tag not shown for FLAC");
        const Read made = saved(label, c, [](TagFields& f) { f.title = L"new"; });
        NOTE(made.v1.substr(3, 4) == string("new\0", 4) && made.v1.substr(33, 30) == field("a", 30), "the old tag updated");
    }
    {  // the 24-bit size of a block: "TITLE=ab" adds 12 bytes to the block
        const char* label = "FLAC block limit";
        const size_t fixed = 4 + 6 + 4 + 4;  // vendor, count, the large comment's length
        Case fits(L"a.flac", flac({{4, comments({"X=" + string(0xFFFFFF - 12 - fixed - 2, 'x')})}}));
        const Read made = saved(label, fits, [](TagFields& f) { f.title = L"ab"; });
        NOTE(made.blocks.size() > 1 && made.blocks[1].second.size() == 0xFFFFFF, "a block of just the largest size");
        Case over(L"a.flac", flac({{4, comments({"X=" + string(0xFFFFFF - 11 - fixed - 2, 'x')})}}));
        TagFields was, now;
        now.title = L"ab";
        const string before = over.now();
        Str why;
        NOTE(!write_tags(over.path, was, now, why) && why.find(L"too large") != Str::npos, "one byte more to be refused");
        NOTE(over.now() == before && over.files().size() == 1, "the file unchanged");
    }
}

// ---------------------------------------------------------------- what is refused

static void refusals() {
    const string tit = fr(3, "TIT2", latin("t")), tit4 = fr(4, "TIT2", latin("t"));
    const string mp3 = id3(3, tit) + mp3_sound_bytes, good_flac = flac({{4, comments({"TITLE=t"})}});
    auto bad = [](const char* label, const string& data, const wchar_t* part = L"", const wchar_t* name = L"a.mp3") {
        refused(label, Case(name, data), part);
    };
    for (const wchar_t* name : {L"sine_a.m4a", L"sine_a.ogg"}) bad("other format", check::get(samples + L"\\" + name), L"FLAC files only", name);
    for (const wchar_t* name : {L"a.wav", L"a.wma", L"a.aac", L"a.aiff", L"a.opus", L"mp3"}) bad("other ending", mp3, L"FLAC files only", name);
    bad("FLAC called .mp3", good_flac, L"not an MP3");
    bad("MP3 called .flac", mp3_sound_bytes, L"not a FLAC", L"a.flac");
    bad("empty", "", L"not an MP3");
    bad("zeros", string(5000, '\0'), L"not an MP3");
    bad("ID3v2.2", id3(2, "TT2" + be(2, 3) + latin("t")) + mp3_sound_bytes, L"2.2");
    bad("ID3v2.5", id3(5, tit) + mp3_sound_bytes);
    bad("unsynchronised tag", id3(3, tit, 0, 0x80) + mp3_sound_bytes, L"unsynchronised");
    bad("unsynchronised frame", id3(4, fr(4, "PRIV", "x", 0x02)) + mp3_sound_bytes, L"unsynchronised");
    bad("encrypted 2.3", id3(3, fr(3, "PRIV", "x", 0x40)) + mp3_sound_bytes, L"encrypted");
    bad("encrypted 2.4", id3(4, fr(4, "PRIV", "x", 0x04)) + mp3_sound_bytes, L"encrypted");
    bad("compressed title", id3(3, fr(3, "TIT2", "xxxx", 0x80)) + mp3_sound_bytes, L"damaged");
    bad("unknown text encoding", id3(3, fr(3, "TIT2", "\x07t")) + mp3_sound_bytes, L"damaged");
    bad("unknown header flag", id3(3, tit, 0, 0x04) + mp3_sound_bytes, L"damaged");
    bad("frame past the tag", id3(3, "TIT2" + be(500, 4) + be(0, 2) + "t") + mp3_sound_bytes, L"damaged");
    bad("rubbish in the padding", id3(3, tit + string(20, '\0') + "x") + mp3_sound_bytes, L"damaged");
    bad("bad frame name", id3(3, tit + fr(3, "ab!d", "x")) + mp3_sound_bytes, L"damaged");
    bad("tag longer than the file", string("ID3\x03\0\0", 6) + syncs(1 << 27) + mp3_sound_bytes);
    bad("extended header too long", id3(3, be(600, 4) + tit, 0, 0x40) + mp3_sound_bytes, L"damaged");
    bad("wrong footer", [&] { string s = id3(4, tit4, 0, 0x10); s[s.size() - 10] = 'x'; return s; }() + mp3_sound_bytes, L"damaged");
    bad("two tags", id3(3, tit) + mp3, L"two tags");
    bad("tag at the end", mp3 + "3DI\x04" + string(6, '\0'), L"at its end");
    const string ape = "APETAGEX" + string(24, '\0');
    bad("APE at the end", mp3 + ape, L"APE");
    bad("APE before ID3v1", mp3 + ape + v1("t", "", "", "", 0, 0), L"APE");
    bad("APE before Lyrics3", mp3 + ape + "LYRICSBEGIN000011LYRICS200" + v1("t", "", "", "", 0, 0), L"APE");
    bad("APE at the start", id3(3, tit) + ape + mp3_sound_bytes, L"APE");
    bad("APE on FLAC", good_flac + ape, L"APE", L"a.flac");
    bad("APE before ID3v1 on FLAC", good_flac + ape + v1("t", "", "", "", 0, 0), L"APE", L"a.flac");
    bad("APE before Lyrics3 on FLAC", good_flac + ape + "LYRICSBEGIN000011LYRICS200" + v1("t", "", "", "", 0, 0), L"APE", L"a.flac");
    bad("extended old tag", mp3 + "TAG+" + string(223, '\0') + v1("t", "", "", "", 0, 0), L"TAG+");
    bad("very long title", id3(3, fr(3, "TIT2", latin(string(5000, 't')))) + mp3_sound_bytes, L"too large");

    auto bad_flac = [&](const char* label, const string& data, const wchar_t* part = L"damaged") { bad(label, data, part, L"a.flac"); };
    bad_flac("FLAC with ID3 in front", id3(3, tit) + good_flac, L"in front");
    bad_flac("two comment blocks", flac({{4, comments({})}, {4, comments({})}}));
    bad_flac("second stream information", flac({{0, flac_info}}));
    bad_flac("comment longer than its block", flac({{4, le(0, 4) + le(1, 4) + le(100, 4) + "a=b"}}));
    bad_flac("more comments than there are", flac({{4, le(0, 4) + le(2, 4) + le(3, 4) + "a=b"}}));
    bad_flac("bytes left in the comment block", flac({{4, comments({"a=b"}) + "x"}}));
    bad_flac("block past the file", "fLaC" + string("\x80\xFF\xFF\xFF", 4) + flac_sound);
    bad_flac("cut off in the blocks", good_flac.substr(0, 50));
    bad_flac("no sound frame", good_flac.substr(0, good_flac.size() - flac_sound.size()) + "nothing");

    {  // a cue track is refused without touching anything
        Case c(L"a.cue", "FILE \"a.flac\" WAVE\n");
        TagFields fields, now;
        now.title = L"x";
        Str why;
        CHECK(!read_tag_fields(c.path + L"|01", fields, why) && why.find(L"cue") != Str::npos, "a cue track to be refused");
        CHECK(!write_tags(c.path + L"|01", fields, now, why) && c.files().size() == 1, "nothing made for a cue track");
    }
    {
        Case c(L"a.mp3", mp3);
        SetFileAttributesW(c.path.c_str(), FILE_ATTRIBUTE_READONLY);
        refused("read-only", c, L"read-only");
        SetFileAttributesW(c.path.c_str(), FILE_ATTRIBUTE_OFFLINE);
        refused("online only", c, L"online");
        SetFileAttributesW(c.path.c_str(), FILE_ATTRIBUTE_NORMAL);
    }
    {
        Case c(L"a.mp3", mp3);
        const Str other = dir + L"\\second name.mp3";
        CHECK(CreateHardLinkW(other.c_str(), c.path.c_str(), nullptr), "the test to make a hard link");
        refused("hard link", c, L"hard link");
        DeleteFileW(other.c_str());
    }
    {
        Case target(L"target.mp3", mp3), c(L"other.txt", "x");
        const Str link = c.folder + L"\\a.mp3";
        if (CreateSymbolicLinkW(link.c_str(), target.path.c_str(), 2)) {
            TagFields fields, now;
            now.title = L"x";
            Str why;
            CHECK(!read_tag_fields(link, fields, why) && why.find(L"link") != Str::npos, "a link to be refused");
            CHECK(!write_tags(link, fields, now, why) && target.now() == mp3, "nothing written through a link");
        } else check::put(dir + L"\\..\\not-checked.txt", "a symbolic link (not allowed on this PC)");
    }
    {
        Case c(L"a.mp3", mp3);
        TagFields was, now;
        Str why;
        read_tag_fields(c.path, was, why);
        for (const Str& value : {Str(4001, L'x'), Str(L"a\nb"), Str(L"a\0b", 3), Str(1, wchar_t(0xD800)), Str(L"\uFEFFa")}) {
            now = was, now.album = value;
            CHECK(!write_tags(c.path, was, now, why) && !why.empty() && c.now() == mp3 && c.files().size() == 1,
                  "a value that cannot go into a file to be refused");
        }
        WIN32_FILE_ATTRIBUTE_DATA before, after;
        GetFileAttributesExW(c.path.c_str(), GetFileExInfoStandard, &before);
        CHECK(write_tags(c.path, was, was, why), "nothing changed to be a success");
        GetFileAttributesExW(c.path.c_str(), GetFileExInfoStandard, &after);
        CHECK(!CompareFileTime(&before.ftLastWriteTime, &after.ftLastWriteTime) && c.now() == mp3, "and the file not to be written");
        CHECK(!write_tags(c.folder + L"\\none.mp3", {}, now, why) && c.files().size() == 1, "a missing file to be refused");
    }
}

// ---------------------------------------------------------------- failures while saving

static Str changing;
static void touch() {
    HANDLE h = CreateFileW(changing.c_str(), FILE_WRITE_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME time{1, 30000000};
    SetFileTime(h, nullptr, nullptr, &time);
    CloseHandle(h);
}
static void replace_it() {  // as a program that saves through a new file does
    const Str other = changing + L".other";
    MoveFileW(changing.c_str(), other.c_str());  // the file the save holds cannot be overwritten, only moved away
    check::put(changing, "another program's file");
    DeleteFileW(other.c_str());
}

static void failures() {
    const string data = id3(3, v23()) + mp3_sound_bytes + v1("t", "a", "b", "1990", 1, 2);
    const string other = flac({{4, comments({"TITLE=t"})}});
    for (const auto& [name, bytes_] : {std::pair<Str, string>{L"a.mp3", data}, {L"a.flac", other}}) {
        // One write after another fails, until the save gets through
        int failures_seen = 0;
        for (int after = 0; after < 40; after++) {
            Case c(name, bytes_);
            TagFields was, now;
            Str why;
            read_tag_fields(c.path, was, why);
            now = was, now.title = L"new";
            fault::writes = after;
            const bool ok = write_tags(c.path, was, now, why);
            fault::writes = -1;
            if (ok) break;
            failures_seen++;
            CHECK(why.find(L"room") != Str::npos && c.now() == bytes_ && c.files().size() == 1, "a full disk to leave the file as it was, and nothing beside");
        }
        CHECK(failures_seen >= 2, "a full disk to have been tried at several places");
        for (int at = 0; at < failures_seen; at++) {
            Case c(name, bytes_);
            fault::spoil = at;
            failed_save("a wrong byte in the new file", c);
            fault::spoil = -1;
        }
    }
    {
        Case c(L"a.mp3", data);
        fault::flush = 1;
        failed_save("flush fails", c);
        fault::flush = 0;
    }
    for (int code : {1175, 1176, 1177}) {
        Case c(L"a.mp3", data);
        fault::swap = code;
        failed_save("the swap stops", c);
        fault::swap = 0;
    }
    {
        const char* label = "the swap stops and nothing can be moved back";
        Case c(L"a.mp3", data);
        TagFields was, now;
        Str why;
        read_tag_fields(c.path, was, why);
        now = was, now.title = L"new";
        fault::swap = 1177, fault::move = 1;
        NOTE(!write_tags(c.path, was, now, why), "the save to fail");
        fault::swap = 0, fault::move = 0;
        const std::vector<Str> left = c.files();
        NOTE(left.size() == 1 && left[0].find(L".old") != Str::npos && check::get(c.folder + L"\\" + left[0]) == data,
             "the original kept, whole, under the other name");
        NOTE(!left.empty() && why.find(left[0]) != Str::npos, "the message to say where it is");
    }
    for (auto meanwhile : {touch, replace_it}) {
        const char* label = "changed meanwhile";
        Case c(L"a.mp3", data);
        changing = c.path;
        TagFields was, now;
        Str why;
        read_tag_fields(c.path, was, why);
        now = was, now.title = L"new";
        fault::meanwhile = meanwhile;
        NOTE(!write_tags(c.path, was, now, why) && why.find(L"changed") != Str::npos, "a file changed meanwhile to be left alone");
        fault::meanwhile = nullptr;
        NOTE(c.now() == (meanwhile == touch ? data : "another program's file") && c.files().size() == 1, "the other program's work kept");
    }
    struct Holder {
        DWORD access, share;
        bool works;
    };
    for (const Holder& h : {Holder{GENERIC_READ, FILE_SHARE_READ, false}, Holder{GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, false},
                            Holder{GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, false},
                            Holder{GENERIC_READ, 0, false}, Holder{GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, true}}) {
        const char* label = "held open by another program";
        Case c(L"a.mp3", data);
        TagFields was, now;
        Str why;
        read_tag_fields(c.path, was, why);
        now = was, now.title = L"new";
        HANDLE held = CreateFileW(c.path.c_str(), h.access, h.share, nullptr, OPEN_EXISTING, 0, nullptr);
        const bool ok = write_tags(c.path, was, now, why);
        CloseHandle(held);
        NOTE(ok == h.works, h.works ? "a polite reader not to stop the save" : "the save to be refused");
        if (!h.works) NOTE(why.find(L"using") != Str::npos && c.now() == data && c.files().size() == 1, "the file as it was: " + narrow(why));
    }
}

// ---------------------------------------------------------------- what stays with the file

static Str permissions(const Str& path) {
    alignas(8) unsigned char buffer[4096];
    DWORD need = 0;
    wchar_t* text = nullptr;
    if (!GetFileSecurityW(path.c_str(), DACL_SECURITY_INFORMATION, buffer, sizeof buffer, &need) ||
        !ConvertSecurityDescriptorToStringSecurityDescriptorW(buffer, SDDL_REVISION_1, DACL_SECURITY_INFORMATION, &text, nullptr)) return L"";
    Str out = text;
    LocalFree(text);
    // "AI" only notes that Windows has handled inheritance; ReplaceFileW adds it. Who may do what, and protection, count
    if (const size_t at = out.find(L"AI("); at != Str::npos) out.erase(at, 2);
    return out;
}

static void kept() {
    const char* label = "what stays with the file";
    Case c(L"a.mp3", id3(3, v23()) + mp3_sound_bytes);
    check::put(c.path + L":note", "a stream beside the sound");
    PSECURITY_DESCRIPTOR own = nullptr;
    ConvertStringSecurityDescriptorToSecurityDescriptorW(L"D:P(A;;FA;;;WD)(A;;FR;;;BU)", SDDL_REVISION_1, &own, nullptr);
    NOTE(own && SetFileSecurityW(c.path.c_str(), DACL_SECURITY_INFORMATION, own), "the test to set permissions");
    LocalFree(own);
    HANDLE h = CreateFileW(c.path.c_str(), FILE_WRITE_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, 0, nullptr);
    const FILETIME made{12345, 30000000};
    SetFileTime(h, &made, nullptr, nullptr);
    CloseHandle(h);
    SetFileAttributesW(c.path.c_str(), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_ARCHIVE);
    const Str before = permissions(c.path);
    saved(label, c, [](TagFields& f) { f.title = L"new"; });
    WIN32_FILE_ATTRIBUTE_DATA about = {};
    GetFileAttributesExW(c.path.c_str(), GetFileExInfoStandard, &about);
    NOTE(about.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN, "the attributes kept");
    NOTE(!CompareFileTime(&about.ftCreationTime, &made), "the creation date kept");
    NOTE(!before.empty() && permissions(c.path) == before, "the permissions kept");
    NOTE(check::get(c.path + L":note") == "a stream beside the sound", "the other stream kept");
    SetFileAttributesW(c.path.c_str(), FILE_ATTRIBUTE_NORMAL);  // so that run.ps1 can remove it
}

// ---------------------------------------------------------------- what a review found

static void old_tag_taken_over() {
    {
        const char* label = "an old tag taken over with fields cleared";
        Case c(L"a.mp3", mp3_sound_bytes + v1("t", "a", "b", "99", 0, 178));
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.genre == L"Shoegaze", "genres from 80 up by name");
        const Read made = saved(label, c, [](TagFields& f) { f.artist = L""; });
        NOTE(!count_of(made, "TPE1") && count_of(made, "TIT2") == 1 && count_of(made, "TCON") == 1, "a cleared field never copied");
        NOTE(!count_of(made, "TYER") && made.v1.substr(93, 4) == field("99", 4), "a year of two digits left in the old tag only");
        NOTE(made.v1[127] == char(178), "the genre's number kept");
    }
}

static void several_values() {
    for (int version : {3, 4}) {
        const char* label = version == 3 ? "several values, ID3v2.3" : "several values, ID3v2.4";
        Case c(L"a.mp3", id3(version, fr(version, "TPE1", latin(string("Ann\0Bo", 6)))) + mp3_sound_bytes);
        const Read made = saved(label, c, [](TagFields& f) { f.artist = L"Ann; Cy"; });
        NOTE(frame_of(made, "TPE1") == (version == 4 ? fr(4, "TPE1", string("\x03" "Ann\0Cy", 7)) : fr(3, "TPE1", "\x01\xFF\xFE" + wide("Ann; Cy"))),
             "NUL between them in ID3v2.4, one text in ID3v2.3");
    }
    {
        const char* label = "several values, FLAC";
        Case c(L"a.flac", flac({{4, comments({"Artist=Ann", "X=1", "ARTIST=Bo", "TITLE=one; two"})}}));
        Read made = saved(label, c, [](TagFields& f) { f.artist = L"Ann; Bo; Cy", f.title = L"three; four"; });
        NOTE(made.comments == (std::vector<string>{"Artist=Ann", "Artist=Bo", "Artist=Cy", "X=1", "TITLE=three; four"}),
             "several stay several, one stays one");
        TagFields was;
        Str why;
        read_tag_fields(c.path, was, why);
        TagFields now = was;
        now.artist = L"Di; ; Di; ";
        NOTE(write_tags(c.path, was, now, why), "empty and doubled parts not to stop a save");
        NOTE(look(c.now()).comments == (std::vector<string>{"Artist=Di", "X=1", "TITLE=three; four"}), "and to be left out");
    }
}

static void years_and_genres() {
    for (const Str& year : {Str(L"99"), Str(L"2001-05-01"), Str(L"soon")}) {
        Case c(L"a.mp3", id3(3, fr(3, "TIT2", latin("t"))) + mp3_sound_bytes);
        TagFields was, now;
        Str why;
        read_tag_fields(c.path, was, why);
        now = was, now.year = year;
        const string before = c.now();
        CHECK(!write_tags(c.path, was, now, why) && why.find(L"four digits") != Str::npos && c.now() == before && c.files().size() == 1,
              "a year that is not four digits to be refused in ID3v2.3");
    }
    const char* label = "numbered genres";
    for (const auto& [text, name] : {std::pair<const char*, const wchar_t*>{"(17)", L"Rock"}, {"17", L"Rock"}, {"(17)Britpop", L"Britpop"},
                                     {"(191)", L"Psybient"}, {"(250)", L"(250)"}, {"1999", L"1999"}}) {
        Case c(L"a.mp3", id3(3, fr(3, "TCON", latin(text))) + mp3_sound_bytes);
        TagFields was;
        Str why;
        NOTE(read_tag_fields(c.path, was, why) && was.genre == name, string("the genre of ") + text);
        const Read made = saved(label, c, [](TagFields& f) { f.title = L"new"; });
        NOTE(frame_of(made, "TCON") == fr(3, "TCON", latin(text)), "an unchanged genre left as written");
    }
    Case c(L"a.mp3", id3(3, fr(3, "TIT2", latin("t"))) + mp3_sound_bytes);
    TagFields was, now;
    Str why;
    read_tag_fields(c.path, was, why);
    now = was, now.genre = L"(8)";
    NOTE(write_tags(c.path, was, now, why) && read_tag_fields(c.path, now, why) && now.genre == L"Jazz", "a typed number saved as its name");
}

static void chance_tag_in_flac() {
    string data = flac({{4, comments({"TITLE=t"})}});
    data.replace(data.size() - 128, 3, "TAG");  // inside the last frame, which then is no tag
    Case c(L"a.flac", data);
    TagFields was, now;
    Str why;
    CHECK(read_tag_fields(c.path, was, why), "such a file to be readable");
    now = was, now.title = L"new";
    CHECK(write_tags(c.path, was, now, why), "and to be saved");
    const string after = c.now();
    CHECK(after.size() >= flac_sound.size() && after.substr(after.size() - flac_sound.size()) == data.substr(data.size() - flac_sound.size()),
          "bytes that only look like an old tag not to be touched");
}

static Str only_with(const std::vector<Str>& names, const wchar_t* ending) {
    for (const Str& name : names)
        if (name.find(ending) != Str::npos) return name;
    return L"";
}

static void after_the_swap() {
    const string data = id3(3, fr(3, "TIT2", latin("t"))) + mp3_sound_bytes;
    struct Run {
        Case c{L"a.mp3", ""};
        TagFields was, now;
        Str why;
        bool ok = false;
        explicit Run(const string& data) {
            check::put(c.path, data);
            changing = c.path;
            read_tag_fields(c.path, was, why);
            now = was, now.title = L"new";
            fault::flushes = 0;
            ok = write_tags(c.path, was, now, why);
        }
        string old() const { return check::get(c.folder + L"\\" + only_with(c.files(), L".old")); }
        bool says_where(const wchar_t* ending) const {
            const Str name = only_with(c.files(), ending);
            return !name.empty() && why.find(name) != Str::npos;
        }
    };
    {
        fault::before_swap = replace_it;
        Run r(data);
        CHECK(!r.ok && r.why.find(L"another program") != Str::npos, "a save by another program just before the swap to be reported");
        CHECK(r.c.now() == "another program's file" && r.c.files().size() == 1, "its file put back, and nothing beside it");
        fault::move = 1;
        Run stays(data);
        fault::move = 0, fault::before_swap = nullptr;
        CHECK(!stays.ok && stays.says_where(L".old") && stays.old() == "another program's file", "and if it cannot be put back, kept and named");
    }
    {
        fault::flush = 2;
        Run r(data);
        fault::flush = 0;
        CHECK(r.ok && r.says_where(L".old") && r.old() == data && r.c.files().size() == 2,
              "the old version kept and named when the new one is not confirmed on the disk");
    }
    {
        fault::stuck = 1;
        Run r(data);
        fault::stuck = 0;
        CHECK(r.ok && r.says_where(L".old") && r.old() == data, "an old version that cannot be removed to be named");
    }
    {  // the original is moved away by someone, and then the swap fails: it must not be claimed
        fault::before_swap = [] { MoveFileW(changing.c_str(), (changing + L".elsewhere").c_str()); };
        fault::swap = 1175;
        Run r(data);
        fault::swap = 0, fault::before_swap = nullptr;
        CHECK(!r.ok && r.why.find(L"original is kept") == Str::npos, "no claim that the original is kept where it is not");
        CHECK(r.says_where(L".new"), "the new version kept and named when nothing else is left");
    }
}

static void second_review() {
    const string data = id3(3, fr(3, "TIT2", latin("t"))) + mp3_sound_bytes;
    TagFields was, now;
    Str why;
    auto start = [&](const Case& c) {
        read_tag_fields(c.path, was, why);
        now = was, now.title = L"new";
    };
    {
        fault::fat = 1;
        Case c(L"a.mp3", data);
        start(c);
        CHECK(write_tags(c.path, was, now, why) && why.empty() && c.files().size() == 1 && c.now() != data,
              "a save where renaming changes a file's index not to be taken for another program's");
        Case stopped(L"a.mp3", data);
        start(stopped);
        fault::swap = 1177, fault::move = 1;
        CHECK(!write_tags(stopped.path, was, now, why) && why.find(L"original is kept") != Str::npos,
              "and there too the original to be known under its other name");
        fault::swap = 0, fault::move = 0;
        Case others(L"a.mp3", data);
        changing = others.path;
        start(others);
        fault::before_swap = replace_it;
        CHECK(!write_tags(others.path, was, now, why) && others.now() == "another program's file", "and another program's save still to be seen");
        fault::before_swap = nullptr, fault::fat = 0;
    }
    {
        Case c(L"a.mp3", data);
        start(c);
        fault::busy = 3;
        CHECK(write_tags(c.path, was, now, why) && why.empty() && c.files().size() == 1,
              "a file held for a moment after the swap not to leave the old version");
        Case held(L"a.mp3", data);
        start(held);
        fault::busy = 1000;
        CHECK(write_tags(held.path, was, now, why) && why.find(L"old version is kept") != Str::npos && held.files().size() == 2,
              "one that stays held to keep it, and say so");
        fault::busy = 0;
    }
}

static void long_paths() {
    const char* label = "a long path";
    const Str folder = dir + L"\\long";
    CreateDirectoryW(folder.c_str(), nullptr);
    Case c(Str(250 - dir.size() - 12, L'n') + L".mp3", id3(3, fr(3, "TIT2", latin("t"))) + mp3_sound_bytes);
    NOTE(c.path.size() > 235 && c.path.size() < 259, "the test's path to be near the limit");
    saved(label, c, [](TagFields& f) { f.title = L"new"; });
}

// ---------------------------------------------------------------- damaged files

static void damaged() {
    const string sound = mp3_sound_bytes.substr(0, 3000);
    const std::vector<std::pair<Str, string>> files{
        {L"a.mp3", id3(3, fr(3, "TIT2", latin("t")) + fr(3, "TXXX", latin("a")) + fr(3, "TRCK", latin("1")), 30) + sound + v1("t", "a", "b", "1990", 1, 2)},
        {L"a.mp3", id3(4, syncs(6) + string("\x01\0", 2) + fr(4, "TIT2", "\x01\xFF\xFE" + string("t\0", 2)) + fr(4, "APIC", string(300, 'p')), 40, 0x40) + sound},
        {L"a.flac", flac({{4, comments({"TITLE=t", "ARTIST=a"})}, {1, string(40, '\0')}}).substr(0, 600)}};
    unsigned seed = 7;
    auto random = [&](size_t below) { return (seed = seed * 1103515245 + 12345) / 65536 % below; };
    bool held = true;
    int saves = 0, refusals_ = 0;
    for (const auto& [name, good] : files) {
        for (int round = 0; round < 250; round++) {
            string data = good;
            if (round < 80) data.resize(size_t(round) * 2);
            else
                for (size_t i = random(4) + 1; i; i--) data[random(150)] = char(random(3) ? random(256) : 0xFF);
            Case c(name, data);
            TagFields was, now;
            Str why;
            const bool readable = read_tag_fields(c.path, was, why);
            now = was, now.title = was.title == L"new" ? L"newer" : L"new";
            const bool ok = write_tags(c.path, was, now, why);
            const string after = c.now();
            held &= c.files().size() == 1 && (readable || !ok);
            if (ok) {
                saves++;
                const size_t tail = std::min<size_t>(data.size() > 400 ? data.size() - 400 : 0, 200);
                held &= after.size() >= tail && data.size() >= 128 + tail;
                if (held && data.compare(data.size() - 128, 3, "TAG")) held &= !after.compare(after.size() - tail, tail, data, data.size() - tail, tail);
                TagFields again;
                held &= read_tag_fields(c.path, again, why) && again.title == now.title;
            } else refusals_++, held &= after == data && !why.empty();
            DeleteFileW(c.path.c_str());
        }
    }
    CHECK(held, "every damaged file to be saved rightly or left byte for byte as it was, with nothing beside it");
    CHECK(saves > 20 && refusals_ > 100, "damaged files of both kinds to have been tried");
}

int wmain(int argc, wchar_t** argv) {
    dir = check::start(argc, argv);
    samples = argv[2];
    mp3_sound_bytes = check::get(samples + L"\\sine_a.mp3");
    const Read sample = look(check::get(samples + L"\\sine_a.flac"));
    CHECK(mp3_sound_bytes.size() > 1000 && !sample.blocks.empty() && sample.sound.size() > 1000, "the sample files");
    flac_info = sample.blocks.at(0).second;
    flac_sound = sample.sound;
    id3_tags();
    flac_tags();
    refusals();
    failures();
    kept();
    damaged();
    old_tag_taken_over();
    several_values();
    years_and_genres();
    chance_tag_in_flac();
    after_the_swap();
    long_paths();
    second_review();
    return check::finish("tag_write_test");
}
