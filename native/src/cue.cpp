// Reading cue sheets. A sheet is untrusted: its size is limited, and a name in it is checked as a text before
// Windows is asked about it, so that nothing outside the sheet's folder, on a server or a device is ever touched.
#include "cue.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <cmath>
#include <cwctype>

constexpr DWORD MOST_SHEET = 1 << 20;  // bytes
constexpr size_t MOST_WORDS = 500;     // characters in a title, performer or file name

bool is_cue(const Str& path) {
    size_t size = path.size();
    return size > 4 && !_wcsicmp(path.c_str() + size - 4, L".cue") && path[size - 5] != L'\\' && path[size - 5] != L'/';
}

static int digits(const wchar_t*& p, int most) {  // -1: none, or more than that many
    int value = 0, count = 0;
    for (; *p >= L'0' && *p <= L'9'; p++, count++)
        if (count < most) value = value * 10 + (*p - L'0');
    return count && count <= most ? value : -1;
}

bool split_cue_path(const Str& path, Str& cue, int& number) {
    size_t bar = path.find(L'|');
    if (bar == Str::npos) return false;
    const wchar_t* p = path.c_str() + bar + 1;
    size_t length = path.size() - bar - 1;
    if (length != 2 && (length != 3 || *p == L'0')) return false;  // one way only to write each track
    int value = digits(p, 3);
    if (value < 1 || p != path.c_str() + path.size() || !is_cue(path.substr(0, bar))) return false;
    cue = path.substr(0, bar), number = value;
    return true;
}

// ---------------------------------------------------------------- the sheet as text

static void touch(const Str& path) {
    if (sheet_world.touch) sheet_world.touch(path);
}

static bool read_text(const Str& path, Str& text, Str& error) {
    touch(path);
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return error = L"Cannot open the cue sheet", false;
    LARGE_INTEGER size;
    std::string data;
    DWORD done = 0;
    bool good = GetFileType(file) == FILE_TYPE_DISK && GetFileSizeEx(file, &size);
    if (good && size.QuadPart > MOST_SHEET) {
        CloseHandle(file);
        return error = L"The cue sheet is too large", false;
    }
    if (good) {
        data.resize(size_t(size.QuadPart));
        good = ReadFile(file, data.data(), DWORD(data.size()), &done, nullptr);
        data.resize(done);
    }
    CloseHandle(file);
    if (!good) return error = L"Cannot read the cue sheet", false;

    auto decode = [&](size_t skip, UINT page, DWORD flags) {
        int bytes = int(data.size() - skip);
        int need = bytes ? MultiByteToWideChar(page, flags, data.data() + skip, bytes, nullptr, 0) : 0;
        text.assign(size_t(need > 0 ? need : 0), 0);
        if (need > 0) MultiByteToWideChar(page, flags, data.data() + skip, bytes, text.data(), need);
        return !bytes || need > 0;
    };
    unsigned first = data.size() > 1 ? (unsigned char)data[0] << 8 | (unsigned char)data[1] : 0;
    if (first == 0xFFFE || first == 0xFEFF) {  // UTF-16, either way round
        text.assign(data.size() / 2 - 1, 0);
        for (size_t i = 0; i < text.size(); i++) {
            unsigned a = (unsigned char)data[2 * i + 2], b = (unsigned char)data[2 * i + 3];
            text[i] = wchar_t(first == 0xFFFE ? a | b << 8 : a << 8 | b);
        }
    } else if (!data.compare(0, 3, "\xEF\xBB\xBF")) {
        decode(3, CP_UTF8, 0);
    } else if (!decode(0, CP_UTF8, MB_ERR_INVALID_CHARS)) {
        decode(0, CP_ACP, 0);
    }
    return true;
}

static bool blank(wchar_t c) { return c == L' ' || c == L'\t'; }

static Str word(const Str& line, size_t& at) {  // the next word; empty at the end
    while (at < line.size() && blank(line[at])) at++;
    size_t from = at;
    while (at < line.size() && !blank(line[at])) at++;
    return line.substr(from, at - from);
}

static bool is(const Str& a, const wchar_t* b) { return !_wcsicmp(a.c_str(), b); }

static Str rest(const Str& line, size_t at) {  // what is left of the line, without the blanks around it
    while (at < line.size() && blank(line[at])) at++;
    size_t end = line.size();
    while (end > at && blank(line[end - 1])) end--;
    return line.substr(at, end - at);
}

static Str words(const Str& value) {  // a title or performer, with or without quotes
    Str out = value;
    if (!out.empty() && out[0] == L'"') {
        size_t end = out.rfind(L'"');
        out = out.substr(1, end ? end - 1 : Str::npos);
    }
    if (out.size() > MOST_WORDS) out.resize(MOST_WORDS);
    for (wchar_t& c : out)
        if (c < 32) c = L' ';
    return out;
}

static Str file_name(const Str& value) {  // of a FILE line: "name" WAVE, or without quotes
    if (!value.empty() && value[0] == L'"') {
        size_t end = value.find(L'"', 1);
        return end == Str::npos ? Str() : value.substr(1, end - 1);
    }
    size_t end = value.find_last_of(L" \t");  // the last word is the kind of file
    if (end == Str::npos) return value;
    while (end && blank(value[end - 1])) end--;
    return value.substr(0, end);
}

static int frames(const Str& text) {  // mm:ss:ff in 1/75 s; -1: not a time
    const wchar_t* p = text.c_str();
    int minutes = digits(p, 5);
    if (minutes < 0 || *p++ != L':') return -1;
    const wchar_t* from = p;
    int seconds = digits(p, 2);
    if (seconds < 0 || seconds > 59 || p - from != 2 || *p++ != L':') return -1;
    from = p;
    int parts = digits(p, 2);
    if (parts < 0 || parts > 74 || p - from != 2 || *p) return -1;
    return (minutes * 60 + seconds) * 75 + parts;
}

// ---------------------------------------------------------------- the sound file

static bool is_device(Str name) {  // one part of a path
    name = name.substr(0, name.find(L'.'));
    while (!name.empty() && name.back() == L' ') name.pop_back();
    for (const wchar_t* one : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$", L"CLOCK$"})
        if (is(name, one)) return true;
    return name.size() == 4 && (!_wcsnicmp(name.c_str(), L"COM", 3) || !_wcsnicmp(name.c_str(), L"LPT", 3)) &&
           wcschr(L"0123456789\u00B9\u00B2\u00B3", name[3]);
}

// The name as a path below the sheet's folder; empty if it could lead anywhere else. Looks at the text only.
static Str safe_name(Str name) {
    if (name.empty() || name.size() > MOST_WORDS) return Str();
    for (wchar_t& c : name) {
        if (c == L'/') c = L'\\';
        if (c < 32 || wcschr(L"<>:\"|?*", c)) return Str();  // a colon: a drive or a stream
    }
    Str out;
    for (size_t at = 0, end; at <= name.size(); at = end + 1) {
        end = name.find(L'\\', at);
        if (end == Str::npos) end = name.size();
        Str part = name.substr(at, end - at);
        if (part == L".") continue;
        // empty: a rooted or server path. Windows drops dots and spaces at the end, so ".. " would be ".."
        if (part.empty() || part.back() == L'.' || part.back() == L' ' || is_device(part)) return Str();
        out += (out.empty() ? L"" : L"\\") + part;
    }
    return out;
}

// A junction or symbolic link, which could lead anywhere. Cloud files are reparse points too, but not links.
static bool is_link(const Str& path) {
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileW(path.c_str(), &entry);
    if (search == INVALID_HANDLE_VALUE) return true;  // not known: refused
    FindClose(search);
    return IsReparseTagNameSurrogate(entry.dwReserved0);
}

// Is name a file below folder, with no link on the way? Looked at one part after the other, so no link is followed.
// doubt is set when the answer is no for another reason than that there is nothing of that name.
static bool is_file(const Str& folder, const Str& name, bool& doubt) {
    for (size_t at = 0;;) {
        size_t end = name.find(L'\\', at);
        Str path = folder + name.substr(0, end);
        touch(path);
        DWORD about = GetFileAttributesW(path.c_str());
        if (about == INVALID_FILE_ATTRIBUTES) {
            DWORD why = GetLastError();  // access denied, a network that is away, a name too long ...
            // Windows also says "not found" for a path too long for it to open
            doubt |= (why != ERROR_FILE_NOT_FOUND && why != ERROR_PATH_NOT_FOUND) || path.size() >= MAX_PATH;
            return false;
        }
        if (about & FILE_ATTRIBUTE_REPARSE_POINT && is_link(path)) return doubt = true, false;
        if (end == Str::npos) return about & FILE_ATTRIBUTE_DIRECTORY ? doubt = true, false : true;
        at = end + 1;
    }
}

static Str with_ending(const Str& folder, const Str& stem, bool& doubt) {  // the first of the kinds that is there; lossless first
    for (const wchar_t* ending : {L".flac", L".wav", L".aiff", L".aif", L".ogg", L".opus", L".mp3", L".m4a", L".aac", L".wma"})
        if (is_file(folder, stem + ending, doubt)) return folder + stem + ending;
    return Str();
}

// Empty: not found. doubt: it may be there all the same
static Str sound_file(const Str& cue, const Str& written, bool only, bool& doubt) {
    size_t slash = cue.find_last_of(L"\\/");
    Str folder = cue.substr(0, slash == Str::npos ? 0 : slash + 1), name = safe_name(written), found;
    if (name.empty()) {
        doubt = true;  // a refused name is not looked at
    } else {
        if (is_file(folder, name, doubt)) {
            if (is_audio(name)) return folder + name;
            doubt = true;  // there, but of a kind that cannot be played
        }
        size_t dot = name.rfind(L'.'), part = name.rfind(L'\\');
        if (dot != Str::npos && dot > (part == Str::npos ? 0 : part + 1) && name.size() - dot <= 5 &&
            name.find(L' ', dot) == Str::npos)  // else the dot belongs to the name, as in "1. First song"
            name.resize(dot);
        found = with_ending(folder, name, doubt);
    }
    if (found.empty() && only) found = with_ending(folder, cue.substr(folder.size(), cue.size() - folder.size() - 4), doubt);
    return found;
}

// ---------------------------------------------------------------- the sheet

static void gain_line(const Str& line, size_t at, Tags& tags) {  // REM REPLAYGAIN_..._GAIN or _PEAK
    Str key = word(line, at), value = rest(line, at);
    float Tags::*field = is(key, L"REPLAYGAIN_TRACK_GAIN") ? &Tags::gain : is(key, L"REPLAYGAIN_TRACK_PEAK") ? &Tags::peak
                       : is(key, L"REPLAYGAIN_ALBUM_GAIN") ? &Tags::album_gain : is(key, L"REPLAYGAIN_ALBUM_PEAK") ? &Tags::album_peak
                                                                                                                   : nullptr;
    if (!field) return;
    Str number = words(value);
    wchar_t* end;
    double read = _wcstod_l(number.c_str(), &end, nullptr);
    bool peak = field == &Tags::peak || field == &Tags::album_peak;
    if (end != number.c_str() && std::isfinite(read) && read >= (peak ? 0 : -100) && read <= 100) tags.*field = float(read);
}

std::vector<CueTrack> read_cue(const Str& cue, Str& error, std::vector<int>* missing) {
    std::vector<CueTrack> none, tracks;
    Str text;
    error.clear();
    if (!read_text(cue, text, error)) return none;

    std::vector<Str> names;  // of the FILE lines
    std::vector<int> in;     // for each track: which of them, -1 until INDEX 01
    Tags album;              // what stands before the first TRACK; its title is the album
    enum { ALBUM, AUDIO, OTHER } now = ALBUM;
    int last = 0;
    for (size_t i = 0, end; i < text.size(); i = end + 1) {
        end = text.find_first_of(L"\r\n", i);
        if (end == Str::npos) end = text.size();
        Str line = text.substr(i, end - i);
        size_t at = 0;
        Str command = word(line, at);
        Tags& tags = now == AUDIO ? tracks.back().tags : album;
        if (is(command, L"FILE")) {
            names.push_back(file_name(rest(line, at)));
        } else if (is(command, L"TRACK")) {
            Str number = word(line, at);
            now = is(word(line, at), L"AUDIO") ? AUDIO : OTHER;
            if (now == OTHER) continue;
            const wchar_t* p = number.c_str();
            int value = digits(p, 3);
            if (value < 1 || *p) return error = L"The cue sheet has a track number it should not have", none;
            if (value <= last) return error = L"The cue sheet's track numbers repeat or go backwards", none;
            tracks.push_back({});
            tracks.back().number = last = value;
            in.push_back(-1);
        } else if (now == OTHER) {
            continue;
        } else if (is(command, L"INDEX") && now == AUDIO) {
            Str number = word(line, at);
            if (number != L"01" && number != L"1") continue;
            int time = frames(rest(line, at));
            if (time < 0 || in.back() >= 0) return error = L"The cue sheet has a start time that cannot be read", none;
            if (names.empty()) return error = L"The cue sheet names no sound file", none;
            tracks.back().from = time;
            in.back() = int(names.size()) - 1;
        } else if (is(command, L"TITLE")) {
            tags.title = words(rest(line, at));
        } else if (is(command, L"PERFORMER")) {
            tags.artist = words(rest(line, at));
        } else if (is(command, L"REM")) {
            gain_line(line, at, tags);
        }
    }
    if (tracks.empty()) return error = L"The cue sheet has no tracks", none;

    std::vector<Str> files(names.size());
    std::vector<char> looked(names.size()), doubtful(names.size());  // once for each, also when it is not there
    std::vector<CueTrack> present;
    std::vector<int> absent;
    bool only = names.size() == 1;
    for (size_t i = 0; i < tracks.size(); i++) {
        CueTrack& t = tracks[i];
        if (in[i] < 0) return error = L"A track in the cue sheet has no start time", none;
        size_t n = size_t(in[i]);
        if (!looked[n]) {
            bool doubt = false;
            looked[n] = 1, files[n] = sound_file(cue, names[n], only, doubt), doubtful[n] = doubt;
        }
        if (files[n].empty()) {
            if (!doubtful[n]) absent.push_back(t.number);
            continue;
        }
        t.file = files[n];
        Tags& tags = t.tags;
        tags.number = t.number;
        tags.album = album.title;
        if (tags.artist.empty()) tags.artist = album.artist;
        if (std::isnan(tags.gain)) tags.gain = album.album_gain;
        if (std::isnan(tags.peak)) tags.peak = album.album_peak;
        tags.album_gain = std::isnan(album.album_gain) ? tags.gain : album.album_gain;
        tags.album_peak = std::isnan(album.album_peak) ? tags.peak : album.album_peak;
        present.push_back(std::move(t));
    }
    if (present.empty()) {
        if (missing) *missing = std::move(absent);
        return error = L"Cannot find the sound file that the cue sheet names", none;
    }
    tracks = std::move(present);
    // A track ends where the next one starts in the same file. One without any length is left out.
    std::vector<CueTrack> out;
    std::vector<Str> done;  // files that another has followed
    for (size_t i = 0; i < tracks.size(); i++) {
        CueTrack& t = tracks[i];
        if (i + 1 < tracks.size()) {
            const CueTrack& next = tracks[i + 1];
            if (!_wcsicmp(next.file.c_str(), t.file.c_str())) {
                if (next.from < t.from) return error = L"The cue sheet's times go backwards", none;
                t.to = next.from;
            } else {
                done.push_back(t.file);
                for (const Str& one : done)
                    if (!_wcsicmp(one.c_str(), next.file.c_str())) return error = L"The cue sheet goes back to an earlier file", none;
            }
        }
        if (t.to != t.from) out.push_back(std::move(t));
    }
    if (missing) *missing = std::move(absent);
    return out;
}
