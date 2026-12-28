// Files, settings, bookmarks, playlist and queue. Settings and bookmark files that already exist must keep loading.
#include "core.h"
#include "cue.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <algorithm>
#include <climits>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <cwctype>

// ---------------------------------------------------------------- texts

static Str mapped(const Str& text, DWORD how) {
    if (text.empty()) return text;
    Str out(text.size(), 0);  // lower case never changes the length
    int size = int(text.size());
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, how, text.data(), size, out.data(), size, nullptr, nullptr, 0)) return text;
    return out;
}

static Str normcase(Str path) {  // as os.path.normcase
    std::replace(path.begin(), path.end(), L'/', L'\\');
    return mapped(path, LCMAP_LOWERCASE);
}

static Str casefold(const Str& text) {  // for sorting and searching
    if (std::all_of(text.begin(), text.end(), [](wchar_t c) { return c < 128; })) {
        Str out = text;
        for (wchar_t& c : out)
            if (c >= 'A' && c <= 'Z') c += 32;
        return out;
    }
    Str out = mapped(text, LCMAP_LOWERCASE);
    std::replace(out.begin(), out.end(), L'\u03C2', L'\u03C3');  // the Greek s at the end of a word
    for (size_t i = 0; (i = out.find(L'\u00DF', i)) != Str::npos; i += 2) out.replace(i, 1, L"ss");
    return out;
}

static bool same_name(const wchar_t* a, int a_size, const wchar_t* b, int b_size) {
    return a_size == b_size && CompareStringOrdinal(a, a_size, b, b_size, TRUE) == CSTR_EQUAL;
}

static bool same_path(const Str& a, const Str& b) {
    return same_name(a.data(), int(a.size()), b.data(), int(b.size()));
}

static bool decode(const char* data, size_t size, UINT page, DWORD flags, Str& out) {  // false: not in this encoding
    out.clear();
    if (!size) return true;
    int need = MultiByteToWideChar(page, flags, data, int(size), nullptr, 0);
    if (need <= 0) return false;
    out.resize(size_t(need));
    MultiByteToWideChar(page, flags, data, int(size), out.data(), need);
    return true;
}

static std::string utf8(const Str& text) {
    int size = int(text.size()), need = size ? WideCharToMultiByte(CP_UTF8, 0, text.data(), size, nullptr, 0, nullptr, nullptr) : 0;
    std::string out(size_t(need), 0);
    if (need) WideCharToMultiByte(CP_UTF8, 0, text.data(), size, out.data(), need, nullptr, nullptr);
    return out;
}

static Str strip(const Str& text, const wchar_t* what) {
    size_t first = text.find_first_not_of(what);
    return first == Str::npos ? Str() : text.substr(first, text.find_last_not_of(what) - first + 1);
}

static Str system_text(DWORD code) {  // Windows' own words for an error
    wchar_t text[512];
    DWORD size = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, code, 0, text, 512, nullptr);
    while (size && (text[size - 1] <= L' ' || text[size - 1] == L'.')) size--;
    if (!size) return L"error " + std::to_wstring(code);
    return Str(text, size);
}

Str exact(double seconds) {
    if (seconds < 0) return L"end";
    long long ms = seconds < 1e12 ? llrint(seconds * 1000) : 0;
    wchar_t text[48];
    swprintf(text, 48, L"%lld:%02d.%03d", ms / 60000, int(ms / 1000 % 60), int(ms % 1000));
    return text;
}

Str clock_text(double seconds) {
    if (seconds == UNKNOWN) return L"";
    if (!(seconds >= 0 && seconds < 1e12)) return L"--:--";
    wchar_t text[32];
    swprintf(text, 32, L"%lld:%02d", (long long)seconds / 60, int((long long)seconds % 60));
    return text;
}

Str long_time(double seconds) {
    long long all = seconds > 0 && seconds < 1e12 ? (long long)seconds : 0;
    wchar_t text[40];
    if (all >= 3600) swprintf(text, 40, L"%lld:%02d:%02d", all / 3600, int(all / 60 % 60), int(all % 60));
    else swprintf(text, 40, L"%d:%02d", int(all / 60), int(all % 60));
    return text;
}

double parse_time(const Str& text) {
    double all = 0;
    int parts = 0, digits = 0;
    double decimal = 0;  // the place of the next digit after the point
    double now = 0;
    for (wchar_t c : text) {
        if (c == L' ') continue;
        if (c >= L'0' && c <= L'9') {
            digits++;
            if (decimal > 0) now += (c - L'0') * decimal, decimal /= 10;
            else now = now * 10 + (c - L'0');
        } else if (c == L':' && digits && !(decimal > 0) && parts < 2) {
            all = (all + now) * 60, now = 0, digits = 0, parts++;
        } else if ((c == L'.' || c == L',') && !(decimal > 0)) decimal = 0.1;
        else return -1;
    }
    all += now;
    return digits && all < 1e7 ? all : -1;
}

// ---------------------------------------------------------------- files

static size_t name_at(const Str& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == Str::npos ? 0 : slash + 1;
}

static size_t dot_at(const Str& path) {  // where the extension starts, or the end. ".mp3" is a name without one
    size_t name = path.find_first_not_of(L'.', name_at(path)), dot = path.rfind(L'.');
    return dot == Str::npos || name == Str::npos || dot < name ? path.size() : dot;
}

Str Track::name() const { return path.substr(name_at(path)); }
Str Track::stem() const {
    size_t from = name_at(path);
    if (!piece()) return path.substr(from, dot_at(path) - from);
    size_t bar = path.find(L'|');  // a cue track: "album 05"
    Str cue = path.substr(0, bar);
    return cue.substr(from, dot_at(cue) - from) + L" " + path.substr(bar + 1);
}
Str Track::label() const {
    if (tags.title.empty()) return stem();
    return tags.artist.empty() ? tags.title : tags.artist + L" - " + tags.title;
}

bool is_audio(const Str& path) {
    const wchar_t* ending = path.c_str() + dot_at(path);
    for (const wchar_t* one : {L".wav", L".mp3", L".flac", L".ogg", L".m4a", L".aac", L".wma", L".aif", L".aiff", L".opus"})
        if (!_wcsicmp(ending, one)) return true;
    return false;
}

static Str full_path(const Str& path) {  // absolute, only backslashes, none at the end
    DWORD need = GetFullPathNameW(path.c_str(), 0, nullptr, nullptr);
    if (!need) return path;
    Str out(need, 0);
    DWORD size = GetFullPathNameW(path.c_str(), need, out.data(), nullptr);
    if (!size || size >= need) return path;
    out.resize(size);
    while (out.size() > 3 && out.back() == L'\\') out.pop_back();
    return out;
}

static Str inside(const Str& folder, const Str& name) {
    return !folder.empty() && folder.back() == L'\\' ? folder + name : folder + L"\\" + name;
}

static int64_t ticks(FILETIME t) { return int64_t(uint64_t(t.dwHighDateTime) << 32 | t.dwLowDateTime); }

static bool look(const Str& path, bool& folder, int64_t& modified) {  // false: does not exist
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &about)) return false;
    folder = about.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY;
    modified = ticks(about.ftLastWriteTime);
    return true;
}

constexpr DWORD MOST_TEXT = 16 << 20;  // bytes in a settings, bookmark or playlist file

static bool read_file(const Str& path, std::string& out) {  // on failure GetLastError() tells why
    HANDLE file = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size;
    DWORD done = 0, error = 0;
    if (!GetFileSizeEx(file, &size)) error = GetLastError();
    else if (size.QuadPart > MOST_TEXT) error = ERROR_FILE_TOO_LARGE;
    else {
        out.resize(size_t(size.QuadPart));
        if (!ReadFile(file, out.data(), DWORD(out.size()), &done, nullptr)) error = GetLastError();
        out.resize(done);
    }
    CloseHandle(file);
    SetLastError(error);
    return !error;
}

static bool write_file(const Str& path, const std::string& data) {  // all or nothing; GetLastError() tells why not
    Str temp = path + L".tmp";
    HANDLE file = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    bool good = WriteFile(file, data.data(), DWORD(data.size()), &done, nullptr) && done == data.size() && FlushFileBuffers(file);
    DWORD error = GetLastError();
    CloseHandle(file);
    if (good) {
        if (MoveFileExW(temp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
        error = GetLastError();
    }
    DeleteFileW(temp.c_str());
    SetLastError(error);
    return false;
}

static void make_parents(const Str& path) {
    for (size_t i = 0; (i = path.find_first_of(L"\\/", i + 1)) != Str::npos;) CreateDirectoryW(path.substr(0, i).c_str(), nullptr);
}

Str rename_file(const Str& path, const Str& wanted, Str& error) {
    size_t first = 0, last = wanted.size();
    while (first < last && iswspace(wanted[first])) first++;
    while (last > first && iswspace(wanted[last - 1])) last--;
    Str stem = wanted.substr(first, last - first);
    error.clear();
    if (path.find(L'|') != Str::npos) return error = L"That is part of a file and cannot be renamed", Str();
    if (stem.empty()) return error = L"Type a name", Str();
    for (wchar_t c : stem)
        if (c < 32 || wcschr(L"<>:\"/\\|?*", c)) return error = L"Not allowed in names: < > : \" / \\ | ? *", Str();
    Str device = stem.substr(0, stem.find(L'.'));
    while (!device.empty() && iswspace(device.back())) device.pop_back();
    bool reserved = false;
    for (const wchar_t* one : {L"CON", L"PRN", L"AUX", L"NUL", L"CONIN$", L"CONOUT$"}) reserved |= !_wcsicmp(device.c_str(), one);
    if (device.size() == 4 && (!_wcsnicmp(device.c_str(), L"COM", 3) || !_wcsnicmp(device.c_str(), L"LPT", 3)))
        reserved |= wcschr(L"123456789\u00B9\u00B2\u00B3", device[3]) != nullptr;
    if (reserved) return error = L"Windows reserves that name", Str();
    Str target = path.substr(0, name_at(path)) + stem + path.substr(dot_at(path));
    if (MoveFileExW(path.c_str(), target.c_str(), 0)) return target;  // without flags this never overwrites
    DWORD code = GetLastError();
    error = code == ERROR_ALREADY_EXISTS || code == ERROR_FILE_EXISTS ? Str(L"That name is already taken")
                                                                      : L"Cannot rename: " + system_text(code);
    return Str();
}

bool recycle(void* window, const Str& path) {
    if (path.empty() || path.find_first_of(L"*?|") != Str::npos) return false;  // a pattern, or part of a file
    Str names = full_path(path);
    names.push_back(0);  // the list ends with two nulls
    SHFILEOPSTRUCTW op = {};
    op.hwnd = HWND(window);
    op.wFunc = FO_DELETE;
    op.pFrom = names.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI | FOF_WANTNUKEWARNING;
    SHFileOperationW(&op);
    return GetFileAttributesW(names.c_str()) == INVALID_FILE_ATTRIBUTES;
}

static bool variable(const Str& name, Str& out) {
    SetLastError(0);
    DWORD need = GetEnvironmentVariableW(name.c_str(), nullptr, 0);
    if (!need) return out.clear(), GetLastError() == 0 && !name.empty();
    out.resize(need);
    out.resize(GetEnvironmentVariableW(name.c_str(), out.data(), need));
    return true;
}

static Str expand(const Str& text) {  // %NAME%, $NAME and ${NAME}, not between ' '. Unknown ones stay
    Str out, value;
    for (size_t i = 0, end; i < text.size(); i = end) {
        wchar_t c = text[i], next = i + 1 < text.size() ? text[i + 1] : 0;
        Str name;
        if (c == L'\'') {
            end = text.find(c, i + 1);
            end = end == Str::npos ? text.size() : end + 1;
        } else if ((c == L'%' || c == L'$') && next == c) {
            out += c;
            end = i + 2;
            continue;
        } else if (c == L'%' || (c == L'$' && next == L'{')) {
            size_t from = c == L'%' ? i + 1 : i + 2;
            end = text.find(c == L'%' ? L'%' : L'}', from);
            if (end == Str::npos) end = text.size();
            else name = text.substr(from, end - from), end++;
        } else {
            end = i + 1;
            if (c == L'$') {
                while (end < text.size() && text[end] < 128 && (isalnum(text[end]) || text[end] == L'_' || text[end] == L'-')) end++;
                name = text.substr(i + 1, end - i - 1);
            }
        }
        out += variable(name, value) ? value : text.substr(i, end - i);
    }
    return out;
}

Str recordings_dir(const Str& env_file) {
    std::string data;
    Str text, value;
    if (read_file(env_file, data) && decode(data.data(), data.size(), CP_UTF8, MB_ERR_INVALID_CHARS, text)) {
        if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);
        for (size_t i = 0, end; i < text.size(); i = end + 1) {
            end = std::min(text.find_first_of(L"\r\n", i), text.size());
            Str line = text.substr(i, end - i);
            size_t equals = line.find(L'=');
            if (equals == Str::npos || strip(line.substr(0, equals), L" \t") != L"RECORDINGS_DIR") continue;
            value = strip(line.substr(equals + 1), L" \t\"'");
            if (!value.empty()) return full_path(expand(value));
        }
    }
    variable(L"USERPROFILE", value);
    return full_path(inside(value, L"Documents\\Recordings"));  // not the OneDrive one
}

// ---------------------------------------------------------------- JSON, only as much as our two files need

struct Value {
    enum { TEXT, INT, FLOAT, BOOL, LIST, OTHER } kind = OTHER;
    Str text;
    double number = 0;         // also of a BOOL
    std::vector<double> list;  // the numbers in it
    bool ints = true;          // the list holds nothing but whole numbers
};

class Json {  // reads {"name": value, ...}. Anything deeper than a list of numbers is checked and skipped
public:
    explicit Json(const Str& text) : p(text.data()), end(p + text.size()) {
        good = sign(L'{');
        done = good && sign(L'}');
    }
    bool next(Str& name, Value& value) {  // false: no more, or damaged
        if (!good || done) return false;
        good = string(&name) && sign(L':') && read(value, 0);
        if (good && !sign(L',')) good = done = sign(L'}');
        return good;
    }
    bool intact() {  // after the last next()
        space();
        return good && done && p == end;
    }

private:
    const wchar_t *p, *end;
    bool good, done;

    void space() {
        while (p < end && (*p == L' ' || *p == L'\t' || *p == L'\r' || *p == L'\n')) p++;
    }
    bool sign(wchar_t c) {
        space();
        return p < end && *p == c && ++p;
    }
    bool word(const wchar_t* w) {
        size_t size = wcslen(w);
        return size_t(end - p) >= size && !wmemcmp(p, w, size) && (p += size);
    }
    int digits() {
        int count = 0;
        for (; p < end && *p >= L'0' && *p <= L'9'; p++) count++;
        return count;
    }
    bool string(Str* out) {
        if (!sign(L'"')) return false;
        if (out) out->clear();
        while (p < end && *p >= 32) {
            wchar_t c = *p++;
            if (c == L'"') return true;
            if (c == L'\\') {
                if (p == end) return false;
                static const wchar_t from[] = L"\"\\/bfnrt", to[] = L"\"\\/\b\f\n\r\t";
                c = *p++;
                if (c == L'u') {
                    int code = 0;
                    for (int i = 0; i < 4; i++, p++) {
                        if (p == end || *p >= 128 || !isxdigit(*p)) return false;
                        code = code * 16 + (*p <= L'9' ? *p - L'0' : (*p | 32) - L'a' + 10);
                    }
                    c = wchar_t(code);  // surrogates come as two of these, just as UTF-16 wants them
                } else {
                    const wchar_t* found = c ? wcschr(from, c) : nullptr;
                    if (!found) return false;
                    c = to[found - from];
                }
            }
            if (out) *out += c;
        }
        return false;
    }
    bool read(Value& v, int depth) {
        space();
        if (p == end || depth > 100) return false;
        v = Value();
        const wchar_t* from = p;
        if (*p == L'"') return v.kind = Value::TEXT, string(&v.text);
        if (word(L"true")) return v.kind = Value::BOOL, v.number = 1, true;
        if (word(L"false")) return v.kind = Value::BOOL, true;
        if (word(L"null")) return true;
        if (word(L"NaN") || word(L"Infinity") || word(L"-Infinity")) return v.kind = Value::FLOAT, v.number = NAN, true;
        if (*p == L'[' || *p == L'{') {
            bool list = *p++ == L'[';
            const wchar_t close = list ? L']' : L'}';
            if (list) v.kind = Value::LIST;
            if (sign(close)) return true;
            do {
                Value item;
                if ((!list && !(string(nullptr) && sign(L':'))) || !read(item, depth + 1)) return false;
                v.ints &= item.kind == Value::INT;
                if (list && (item.kind == Value::INT || item.kind == Value::FLOAT)) v.list.push_back(item.number);
            } while (sign(L','));
            return sign(close);
        }
        v.kind = Value::INT;
        if (*p == L'-') p++;
        const wchar_t* whole = p;
        int count = digits();
        if (!count || (count > 1 && *whole == L'0')) return false;
        if (p < end && *p == L'.') {
            v.kind = Value::FLOAT, p++;
            if (!digits()) return false;
        }
        if (p < end && (*p | 32) == L'e') {
            v.kind = Value::FLOAT, p++;
            if (p < end && (*p == L'+' || *p == L'-')) p++;
            if (!digits()) return false;
        }
        v.number = _wcstod_l(from, nullptr, nullptr);
        return true;
    }
};

static bool read_json(const Str& file, Str& text) {
    std::string data;
    if (!read_file(file, data) || !decode(data.data(), data.size(), CP_UTF8, MB_ERR_INVALID_CHARS, text)) return false;
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);  // edited in Notepad
    return true;
}

static void put_text(std::string& out, const Str& text) {  // plain ASCII, as Python writes it
    out += '"';
    for (wchar_t c : text) {
        if (c == L'"' || c == L'\\') out += '\\';
        if (c >= 32 && c < 127) out += char(c);
        else {
            char code[8];
            snprintf(code, 8, "\\u%04x", unsigned(c));
            out += code;
        }
    }
    out += '"';
}

static void put_number(std::string& out, double number) {  // the shortest text that reads back the same; always a float
    char text[40];
    for (int digits = 15; digits <= 17; digits++) {
        snprintf(text, 40, "%.*g", digits, number);
        if (_strtod_l(text, nullptr, nullptr) == number) break;
    }
    out += text;
    if (!strpbrk(text, ".e")) out += ".0";
}

// ---------------------------------------------------------------- settings

static const struct Field {
    const wchar_t* name;
    enum { INT, BOOL, TEXT, SPEED, EQ } kind;
    size_t at;
    int low, high;
    const wchar_t* choices;  // null: any text
} FIELDS[] = {
#define FIELD(name, kind, ...) {L"" #name, Field::kind, offsetof(Settings, name), __VA_ARGS__}
    FIELD(x, INT, INT_MIN, INT_MAX, nullptr),
    FIELD(y, INT, INT_MIN, INT_MAX, nullptr),
    FIELD(folder, TEXT, 0, 0, nullptr),
    FIELD(mic, TEXT, 0, 0, nullptr),
    FIELD(volume, INT, 0, 100, nullptr),
    FIELD(shuffle, BOOL, 0, 0, nullptr),
    FIELD(repeat, TEXT, 0, 0, L"|off|all|one|"),
    FIELD(on_top, BOOL, 0, 0, nullptr),
    FIELD(sort, TEXT, 0, 0, L"|name|date|title|album|path|"),
    FIELD(visual, TEXT, 0, 0, L"|spectrum|scope|off|"),
    FIELD(playlist, BOOL, 0, 0, nullptr),
    FIELD(list_height, INT, 100, 2999, nullptr),
    FIELD(cut, BOOL, 0, 0, nullptr),
    FIELD(skin, TEXT, 0, 0, nullptr),
    FIELD(skins, BOOL, 0, 0, nullptr),
    FIELD(boost, BOOL, 0, 0, nullptr),
    FIELD(speed, SPEED, 0, 0, nullptr),
    FIELD(hotkey, TEXT, 0, 0, L"|Ctrl+Alt+R|Ctrl+Alt+F9|Ctrl+Shift+F9|off|"),
    FIELD(eq, BOOL, 0, 0, nullptr),
    FIELD(eq_open, BOOL, 0, 0, nullptr),
    FIELD(eq_bands, EQ, -EQ_MOST, EQ_MOST, nullptr),
    FIELD(output, TEXT, 0, 0, nullptr),
    FIELD(preamp, INT, -12, 12, nullptr),
    FIELD(balance, INT, -100, 100, nullptr),
    FIELD(replaygain, BOOL, 0, 0, nullptr),
    FIELD(media_keys, BOOL, 0, 0, nullptr),
    FIELD(list_file, TEXT, 0, 0, nullptr),
    FIELD(last_file, TEXT, 0, 0, nullptr),
    FIELD(last_at, INT, 0, INT_MAX, nullptr),
    FIELD(own_list, BOOL, 0, 0, nullptr),
    FIELD(fade, BOOL, 0, 0, nullptr),
    FIELD(remaining, BOOL, 0, 0, nullptr),
    FIELD(subfolders, BOOL, 0, 0, nullptr),
    FIELD(reverse, BOOL, 0, 0, nullptr),
    FIELD(presets, TEXT, 0, 0, nullptr),
    FIELD(album_gain, BOOL, 0, 0, nullptr),
    FIELD(leveller, BOOL, 0, 0, nullptr),
    FIELD(record_flac, BOOL, 0, 0, nullptr),
    FIELD(record_stereo, BOOL, 0, 0, nullptr),
    FIELD(record_48k, BOOL, 0, 0, nullptr),
    FIELD(record_playing, BOOL, 0, 0, nullptr),
#undef FIELD
};

template <class T> static T& part(const Settings& s, const Field& f) {
    return *reinterpret_cast<T*>(reinterpret_cast<char*>(const_cast<Settings*>(&s)) + f.at);
}

static void take(Settings& s, const Field& f, const Value& v) {  // a value that does not fit gives the default
    static const Settings defaults;
    auto fits = [&](double n) { return n >= f.low && n <= f.high; };
    switch (f.kind) {
    case Field::INT: part<int>(s, f) = v.kind == Value::INT && fits(v.number) ? int(v.number) : part<int>(defaults, f); break;
    case Field::BOOL: part<bool>(s, f) = v.kind == Value::BOOL ? v.number != 0 : part<bool>(defaults, f); break;
    case Field::TEXT: {
        bool good = v.kind == Value::TEXT;
        if (good && f.choices) good = v.text.find(L'|') == Str::npos && wcsstr(f.choices, (L"|" + v.text + L"|").c_str());
        part<Str>(s, f) = good ? v.text : part<Str>(defaults, f);
        break;
    }
    case Field::SPEED:
        s.speed = 1;
        for (double one : {0.75, 1.25, 1.5, 1.75, 2.0})
            if (v.kind == Value::FLOAT && v.number == one) s.speed = one;
        break;
    case Field::EQ: {
        bool good = v.kind == Value::LIST && v.ints && v.list.size() == BANDS && std::all_of(v.list.begin(), v.list.end(), fits);
        for (int i = 0; i < BANDS; i++) s.eq_bands[i] = good ? int(v.list[size_t(i)]) : 0;
    }
    }
}

void Settings::load(const Str& file) {
    *this = Settings();
    Str text, name;
    if (!read_json(file, text)) return;
    Json json(text);
    for (Value value; json.next(name, value);)
        for (const Field& f : FIELDS)
            if (name == f.name) take(*this, f, value);
    if (!json.intact()) *this = Settings();
}

bool Settings::save(const Str& file) const {
    std::string out = "{";
    for (const Field& f : FIELDS) {
        out += out.size() > 1 ? ",\n " : "\n ";
        put_text(out, f.name);
        out += ": ";
        switch (f.kind) {
        case Field::INT: out += std::to_string(part<int>(*this, f)); break;
        case Field::BOOL: out += part<bool>(*this, f) ? "true" : "false"; break;
        case Field::TEXT: put_text(out, part<Str>(*this, f)); break;
        case Field::SPEED: put_number(out, speed); break;
        case Field::EQ:
            for (int i = 0; i < BANDS; i++) out += (i ? ", " : "[") + std::to_string(eq_bands[i]);
            out += "]";
        }
    }
    make_parents(file);
    return write_file(file, out + "\n}");
}

// ---------------------------------------------------------------- bookmarks

static void tidy(std::vector<double>& times) {
    times.erase(std::remove_if(times.begin(), times.end(), [](double t) { return !std::isfinite(t); }), times.end());
    qsort(times.data(), times.size(), sizeof(double), [](const void* a, const void* b) {
        double x = *static_cast<const double*>(a), y = *static_cast<const double*>(b);
        return x < y ? -1 : x > y;
    });
}

Bookmarks::Bookmarks(const Str& path) : file(path) {
    Str text, name;
    if (!read_json(file, text)) return;
    Json json(text);
    for (Value value; json.next(name, value);) {
        std::vector<double>& times = value.list;
        tidy(times);
        if (times.empty()) all.erase(name);
        else all[name] = std::move(times);
    }
    if (!json.intact()) all.clear();
}

const std::vector<double>& Bookmarks::of(const Str& path) const {
    static const std::vector<double> none;
    auto found = all.find(normcase(path));
    return found == all.end() ? none : found->second;
}

void Bookmarks::put(const Str& path, std::vector<double> times) {
    Str key = normcase(path);
    tidy(times);
    if (times.empty()) {
        if (!all.erase(key)) return;
    } else {
        all[key] = std::move(times);
    }
    std::string out = "{";
    for (const auto& [name, list] : all) {
        out += out.size() > 1 ? ",\n " : "\n ";
        put_text(out, name);
        out += ": [";
        for (size_t i = 0; i < list.size(); i++) {
            if (i) out += ", ";
            put_number(out, list[i]);
        }
        out += "]";
    }
    make_parents(file);
    write_file(file, out + "\n}");
}

bool Bookmarks::toggle(const Str& path, double seconds, double near_) {
    std::vector<double> kept;
    const std::vector<double>& times = of(path);
    for (double t : times)
        if (std::abs(t - seconds) > near_) kept.push_back(t);
    bool added = kept.size() == times.size();
    if (added) kept.push_back(seconds);
    put(path, std::move(kept));
    return added;
}

double Bookmarks::beside(const Str& path, double seconds, int delta) const {
    double best = -1;
    for (double t : of(path)) {  // sorted
        if (delta > 0 && t > seconds) return t;
        if (delta <= 0 && t < seconds) best = t;
    }
    return best;
}

std::vector<double> carry_over(const std::vector<double>& times, double start, double end, bool remove) {
    if (end < 0) end = INFINITY;
    std::vector<double> out;
    for (double t : times) {
        bool in = start <= t && t <= end;
        if (in != remove) out.push_back(!remove ? t - start : t < start ? t : t - (end - start));
    }
    return out;
}

// ---------------------------------------------------------------- playlist

static uint64_t noise(uint64_t& state) {  // splitmix64
    uint64_t z = state += 0x9E3779B97F4A7C15;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9;
    z = (z ^ z >> 27) * 0x94D049BB133111EB;
    return z ^ z >> 31;
}

static uint64_t luck() {
    static uint64_t state = 0;
    if (!state) {
        LARGE_INTEGER now;
        QueryPerformanceCounter(&now);
        state = uint64_t(now.QuadPart) ^ uint64_t(GetCurrentProcessId()) << 40;
    }
    return noise(state);
}

static uint64_t next_round = 0;  // decides the next shuffle round, so that peek and the real step agree

static void mix(std::vector<TrackId>& ids, size_t from, uint64_t seed) {
    for (size_t i = ids.size(); i > from + 1; i--) std::swap(ids[i - 1], ids[from + size_t(noise(seed) % (i - from))]);
}

static void mix_after(std::vector<TrackId>& ids, TrackId first, uint64_t seed) {
    mix(ids, 0, seed);
    auto found = std::find(ids.begin(), ids.end(), first);
    if (found != ids.end()) std::rotate(ids.begin(), found, found + 1);
}

class Index {  // finds tracks by path, so that big folders stay fast
public:
    Index(std::vector<Track>& tracks, const std::vector<TrackId>& first, size_t more) : all(tracks) {
        size_t size = 64;
        while (size < (all.size() + more) * 2) size *= 2;
        slots.assign(size, {0, -1});
        for (TrackId id : first) id_of(all[size_t(id)].path, id);  // these win if a path is there twice
        for (size_t id = 0; id < all.size(); id++) id_of(all[id].path, TrackId(id));
    }
    TrackId enter(const Str& path, int64_t modified) {  // modified 0: not known
        TrackId id = id_of(path, TrackId(all.size()));
        if (size_t(id) == all.size()) {
            all.emplace_back();
            all.back().modified = modified;
        }
        Track& t = all[size_t(id)];
        if (modified && t.modified && t.modified != modified) t = Track();  // changed: read it again
        t.path = path;
        if (modified) t.modified = modified;
        return id;
    }

private:
    struct Slot {
        size_t hash;
        TrackId id;
    };
    std::vector<Track>& all;
    std::vector<Slot> slots;

    TrackId id_of(const Str& path, TrackId otherwise) {
        size_t hash = 14695981039346656037u;
        for (wchar_t c : normcase(path)) hash = (hash ^ c) * 1099511628211u;
        hash ^= hash >> 32;
        for (size_t i = hash;; i++) {
            Slot& slot = slots[i & (slots.size() - 1)];
            if (slot.id < 0) return slot = {hash, otherwise}, otherwise;
            if (slot.hash == hash && same_path(all[size_t(slot.id)].path, path)) return slot.id;
        }
    }
};

struct Found {
    Str path;
    int64_t modified;
    CueTrack cue = {};  // cue.file empty: an ordinary file
};

static Str cue_track_path(const Str& cue, int number) {
    return cue + (number < 10 ? L"|0" : L"|") + std::to_wstring(number);
}

// The later date of sheet and sound file, so that an edit of either is noticed.
static int64_t cue_date(int64_t sheet, const Str& sound) {
    bool folder;
    int64_t modified = 0;
    return look(sound, folder, modified) ? std::max(sheet, modified) : sheet;
}

// What the sheet says about the track. A changed piece is measured again.
static void take_cue(Track& t, const CueTrack& c, int64_t modified) {
    bool changed = t.file.empty() ? t.scanned : t.from != c.from || t.to != c.to || !same_path(t.file, c.file);
    if (changed || (t.modified && modified != t.modified)) t.seconds = UNKNOWN, t.scanned = false, t.tags = Tags();
    t.file = c.file, t.from = c.from, t.to = c.to, t.modified = modified;
    Tags before = t.tags;  // gain found in the sound file stays if the sheet says nothing
    t.tags = c.tags;
    for (float Tags::*field : {&Tags::gain, &Tags::peak, &Tags::album_gain, &Tags::album_peak})
        if (std::isnan(t.tags.*field)) t.tags.*field = before.*field;
}

// All tracks of a sheet that was opened by itself.
static void list_cue(const Str& cue, int64_t modified, std::vector<Found>& out) {
    Str error;
    for (CueTrack& c : read_cue(cue, error)) {
        int64_t date = cue_date(modified, c.file);
        out.push_back({cue_track_path(cue, c.number), date, std::move(c)});
    }
}

// Reading sheets is given this long for one folder, list or drop, so that the window does not stand still. Only the
// time spent in them counts.
constexpr ULONGLONG SHEET_TIME = 3000;
constexpr int CUE_LEAD = 3 * 75;  // a first track that starts later than this leaves sound before it: the file stays listed

static std::vector<CueTrack> timed_cue(const Str& cue, std::vector<int>* missing, ULONGLONG* spent) {  // spent: none, not timed
    auto now = [] { return sheet_world.clock ? sheet_world.clock() : GetTickCount64(); };
    Str error;
    ULONGLONG start = spent ? now() : 0;
    std::vector<CueTrack> tracks = read_cue(cue, error, missing);
    if (spent) *spent += now() - start;
    return tracks;
}

// The folder rule: a sheet with two or more tracks in one of the files takes that file's place. If two sheets claim
// a file, the first by name has it. For each file: what stands there instead; nothing: the file as it is.
// Of a sheet that there is no time to read, the tracks already known are used if neither file has a new date; if there
// are none, left is set and the file stays as it is. spent null: not timed.
static std::vector<std::vector<Found>> claim(const std::vector<Found>& found, const std::vector<Found>& sheets, ULONGLONG* spent,
                                             const std::vector<Track>& known, bool& left) {
    std::vector<std::vector<Found>> parts(found.size());
    if (sheets.empty()) return parts;
    std::map<Str, size_t> by_name, files;
    for (size_t i = 0; i < sheets.size(); i++) by_name[normcase(sheets[i].path)] = i;
    for (size_t i = 0; i < found.size(); i++) files[normcase(found[i].path)] = i;
    std::map<Str, std::map<int, const Track*>> read_before;  // by sheet and number; made when first needed
    bool sorted = false;
    size_t count = 0;
    for (const auto& [name, index] : by_name) {
        if (count >= 50000) break;
        const Found& sheet = sheets[index];
        std::vector<CueTrack> tracks;
        if (!spent || *spent < SHEET_TIME) tracks = timed_cue(sheet.path, nullptr, spent);
        else {
            if (!sorted) {
                Str cue;
                int number;
                for (const Track& t : known)
                    if (!t.file.empty() && split_cue_path(t.path, cue, number)) read_before[normcase(cue)][number] = &t;
                sorted = true;
            }
            for (const auto& [number, t] : read_before[name]) {
                auto file = files.find(normcase(t->file));
                if (file != files.end() && t->modified == std::max(sheet.modified, found[file->second].modified))
                    tracks.push_back({number, t->file, t->from, t->to, t->tags});
            }
            if (tracks.empty()) left = true;
        }
        for (size_t i = 0, end; i < tracks.size(); i = end) {  // the tracks of one file stand together
            for (end = i + 1; end < tracks.size() && same_path(tracks[end].file, tracks[i].file);) end++;
            auto file = files.find(normcase(tracks[i].file));
            if (end - i < 2 || file == files.end() || !parts[file->second].empty()) continue;
            const Found& sound = found[file->second];
            if (tracks[i].from > CUE_LEAD) parts[file->second].push_back(sound);
            for (size_t k = i; k < end; k++) {
                tracks[k].file = sound.path;
                parts[file->second].push_back({cue_track_path(sheet.path, tracks[k].number),
                                               std::max(sheet.modified, sound.modified), tracks[k]});
            }
            count += end - i;
        }
    }
    return parts;
}

// On failure GetLastError() tells why. deep: also what is inside its folders, as far as is reasonable.
static bool walk_folder(const Str& folder, std::vector<Found>& out, std::vector<Found>& sheets, bool deep, int level = 0,
                        ULONGLONG until = 0) {
    if (!until) until = GetTickCount64() + 5000;
    std::vector<Str> inner;
    WIN32_FIND_DATAW entry;
    HANDLE search = FindFirstFileExW(inside(folder, L"*").c_str(), FindExInfoBasic, &entry, FindExSearchNameMatch, nullptr,
                                     FIND_FIRST_EX_LARGE_FETCH);
    if (search == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND;  // an empty drive
    do {
        if (!(entry.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
            if (is_audio(entry.cFileName)) out.push_back({inside(folder, entry.cFileName), ticks(entry.ftLastWriteTime)});
            else if (is_cue(entry.cFileName)) sheets.push_back({inside(folder, entry.cFileName), ticks(entry.ftLastWriteTime)});
        } else if (deep && level < 12 && entry.cFileName[0] != L'.' && entry.cFileName[0] != L'$' &&  // links could lead round in circles
                   !(entry.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)))
            inner.push_back(inside(folder, entry.cFileName));
    } while (FindNextFileW(search, &entry));
    FindClose(search);
    for (const Str& one : inner)
        if (out.size() < 50000 && GetTickCount64() < until) walk_folder(one, out, sheets, true, level + 1, until);
    return true;
}

// Adds what is in the folder, cue tracks in place of the files they are part of. false: see walk_folder.
static bool list_folder(const Str& folder, std::vector<Found>& out, bool deep, ULONGLONG& spent, const std::vector<Track>& known,
                        bool& left) {
    std::vector<Found> files, sheets;
    bool good = walk_folder(folder, files, sheets, deep);
    DWORD why = GetLastError();
    std::vector<std::vector<Found>> parts = claim(files, sheets, &spent, known, left);
    for (size_t i = 0; i < files.size(); i++) {
        if (parts[i].empty()) out.push_back(std::move(files[i]));
        else for (Found& one : parts[i]) out.push_back(std::move(one));
    }
    SetLastError(why);
    return good;
}

static void sort_tracks(std::vector<TrackId>& ids, const std::vector<Track>& all, const Str& how, bool backwards = false) {
    struct Key {
        Str name;
        int64_t modified;  // 0 if the date does not matter
        TrackId id;
    };
    std::vector<Key> keys;
    keys.reserve(ids.size());
    for (TrackId id : ids) {
        const Track& t = all[size_t(id)];
        Str text = casefold(how == L"title" ? t.label() : how == L"path" ? t.path : t.name());
        if (size_t bar = text.rfind(L'|'); how != L"title" && t.piece() && bar + 3 == text.size())
            text.insert(bar + 1, 1, L'0');  // so that track 99 comes before track 100
        if (how == L"album") {  // the folder keeps discs, and albums that share a name, apart
            wchar_t number[16];
            swprintf(number, 16, L"\1%06d\1", std::clamp(t.tags.number, 0, 999999));
            text = (t.tags.album.empty() ? Str(1, wchar_t(0xFFFF)) : casefold(t.tags.album)) + L"\1" + casefold(t.path.substr(0, name_at(t.path))) + number + text;
        }
        if (how == L"path") std::replace(text.begin(), text.end(), L'\\', L'\1');  // a folder's files stay together
        keys.push_back({std::move(text), how == L"date" ? t.modified : 0, id});
    }
    std::vector<const Key*> sorted;
    sorted.reserve(ids.size());
    for (const Key& key : keys) sorted.push_back(&key);
    qsort(sorted.data(), sorted.size(), sizeof(Key*), [](const void* left, const void* right) {  // std::sort is 8 KB more
        const Key &a = **static_cast<const Key* const*>(left), &b = **static_cast<const Key* const*>(right);
        if (a.modified != b.modified) return a.modified > b.modified ? -1 : 1;
        int order = a.name.compare(b.name);
        return order ? order : a.id - b.id;
    });
    for (size_t i = 0; i < ids.size(); i++) ids[i] = sorted[i]->id;
    if (backwards) std::reverse(ids.begin(), ids.end());
}

Track& Playlist::at(TrackId id) {
    static Track none;
    if (id < 0 || size_t(id) >= all.size()) return none = Track();
    return all[size_t(id)];
}

struct Sheet {
    std::vector<CueTrack> tracks;
    std::vector<int> missing;  // numbers of tracks whose sound file is not there
};
using Sheets = std::map<Str, Sheet>;  // each sheet is read once

// Opening a file over a network can take very long, and a server must not be contacted just by loading a list.
static bool on_network(const Str& path) {
    if (!path.compare(0, 2, L"\\\\")) return true;
    Str root = path.substr(0, 3);
    return (sheet_world.drive ? sheet_world.drive(root.c_str()) : GetDriveTypeW(root.c_str())) == DRIVE_REMOTE;
}

// false: the track could not be filled in. spent: a sheet is only read while there is time, else left is set
static bool fill_cue(Track& t, Sheets& sheets, ULONGLONG* spent = nullptr, bool* left = nullptr) {
    Str cue;
    int number;
    if (!split_cue_path(t.path, cue, number)) return false;
    Str key = normcase(cue);
    auto sheet = sheets.find(key);
    if (sheet == sheets.end()) {
        if (spent && *spent >= SHEET_TIME) {
            if (t.file.empty()) *left = true;
            return false;
        }
        sheet = sheets.try_emplace(key).first;
        sheet->second.tracks = timed_cue(cue, &sheet->second.missing, spent);
    }
    const std::vector<CueTrack>& list = sheet->second.tracks;
    auto found = std::lower_bound(list.begin(), list.end(), number, [](const CueTrack& c, int n) { return c.number < n; });
    if (found == list.end() || found->number != number) {
        // The sheet was read and has no such track to play: old times must not be used. Unreadable: kept as it was.
        if (!t.file.empty() && (!list.empty() || !sheet->second.missing.empty()))
            t.file.clear(), t.from = 0, t.to = -1, t.seconds = UNKNOWN, t.scanned = false;
        return false;
    }
    bool folder;
    int64_t modified = 0;
    look(cue, folder, modified);
    take_cue(t, *found, cue_date(modified, found->file));
    return true;
}

bool Playlist::resolve(TrackId id) {
    Track& t = at(id);
    if (t.path.empty()) return false;
    if (!t.piece() || !t.file.empty()) return true;
    Sheets sheets;
    return fill_cue(t, sheets);
}

bool Playlist::load(const Str& path, Str& error) {
    std::vector<Found> found;
    Str opened = full_path(path);
    ULONGLONG spent = 0;
    sheets_left = false;
    bool good = list_folder(opened, found, deep, spent, all, sheets_left);
    error = good ? Str() : L"Cannot open the folder: " + system_text(GetLastError());
    Index index(all, tracks, found.size());
    folder = opened;  // also on failure: the recordings folder appears with the first recording
    file.clear();
    tracks.clear();
    std::vector<char> listed(all.size() + found.size());
    for (const Found& f : found) {
        TrackId id = index.enter(f.path, f.modified);
        if (!f.cue.file.empty()) take_cue(all[size_t(id)], f.cue, f.modified);
        if (!listed[size_t(id)]++) tracks.push_back(id);
    }
    arrange();
    return good;
}

void Playlist::arrange() {
    if (!folder.empty()) sort_tracks(tracks, all, sort, reverse);
    std::vector<char> state(all.size());  // 1: listed, 2: also in the shuffled order
    for (TrackId id : tracks) state[size_t(id)] = 1;
    auto gone = [&](TrackId id) { return !state[size_t(id)]; };
    queue.erase(std::remove_if(queue.begin(), queue.end(), gone), queue.end());
    order.erase(std::remove_if(order.begin(), order.end(), gone), order.end());
    for (TrackId id : order) state[size_t(id)] = 2;
    size_t kept = order.size();
    for (TrackId id : tracks)
        if (state[size_t(id)] == 1) order.push_back(id);
    if (order.size() > kept) mix(order, kept, luck());
}

TrackId Playlist::add(const Str& given, double seconds) {
    Str path = full_path(given);
    bool is_folder;
    int64_t modified;
    if (!look(path, is_folder, modified) || is_folder) return -1;
    if (is_cue(path)) {  // its tracks; the first is the answer
        std::vector<Found> found;
        list_cue(path, modified, found);
        if (found.empty()) return -1;
        Index index(all, tracks, found.size());
        std::vector<char> listed(all.size() + found.size());
        for (TrackId id : tracks) listed[size_t(id)] = 1;
        TrackId first = -1;
        for (const Found& f : found) {
            TrackId id = index.enter(f.path, f.modified);
            take_cue(all[size_t(id)], f.cue, f.modified);
            if (first < 0) first = id;
            if (!listed[size_t(id)]++) tracks.push_back(id);
        }
        arrange();
        return first;
    }
    TrackId id = Index(all, tracks, 1).enter(path, modified);
    if (seconds != UNKNOWN) all[size_t(id)].seconds = seconds;
    if (std::find(tracks.begin(), tracks.end(), id) == tracks.end()) tracks.push_back(id);
    arrange();
    return id;
}

void Playlist::add_all(const std::vector<Str>& paths) {
    std::vector<std::vector<Found>> groups;  // what each path gives
    std::vector<Found> loose, sheets;        // sound files and cue sheets given by name
    std::vector<size_t> loose_at, sheet_at;  // their groups
    ULONGLONG spent = 0;
    sheets_left = false;
    for (const Str& given : paths) {
        Found one{full_path(given), 0};
        bool is_folder;
        if (!look(one.path, is_folder, one.modified)) continue;
        groups.emplace_back();
        if (is_folder) list_folder(one.path, groups.back(), deep, spent, all, sheets_left);
        else if (is_audio(one.path)) {
            groups.back().push_back(one);
            loose.push_back(std::move(one)), loose_at.push_back(groups.size() - 1);
        } else if (is_cue(one.path) && std::none_of(sheets.begin(), sheets.end(), [&](const Found& f) { return same_path(f.path, one.path); }))
            sheets.push_back(std::move(one)), sheet_at.push_back(groups.size() - 1);
    }
    if (!sheets.empty()) {
        // For files given along with their sheet, or listed by a given folder, the folder rule holds: nothing comes
        // twice. The sheet's tracks in other files are added as if it were given alone.
        std::map<Str, bool> sounds;
        for (const std::vector<Found>& group : groups)
            for (const Found& f : group) sounds[normcase(f.cue.file.empty() ? f.path : f.cue.file)] = true;
        std::vector<std::vector<Found>> parts = claim(loose, sheets, nullptr, all, sheets_left);  // asked for by name: not timed
        for (size_t i = 0; i < loose.size(); i++)
            if (!parts[i].empty()) groups[loose_at[i]] = std::move(parts[i]);
        for (size_t i = 0; i < sheets.size(); i++) {
            std::vector<Found> own;
            list_cue(sheets[i].path, sheets[i].modified, own);
            for (Found& f : own)
                if (!sounds.count(normcase(f.cue.file))) groups[sheet_at[i]].push_back(std::move(f));
        }
    }
    std::vector<Found> found;
    std::vector<size_t> ends;  // in found, for each path
    for (std::vector<Found>& group : groups) {
        for (Found& f : group) found.push_back(std::move(f));
        ends.push_back(found.size());
    }
    Index index(all, tracks, found.size());
    std::vector<char> listed(all.size() + found.size());
    for (TrackId id : tracks) listed[size_t(id)] = 1;
    size_t before = tracks.size(), i = 0;
    for (size_t end : ends) {
        std::vector<TrackId> group;
        for (; i < end; i++) {
            TrackId id = index.enter(found[i].path, found[i].modified);
            if (!found[i].cue.file.empty()) take_cue(all[size_t(id)], found[i].cue, found[i].modified);
            if (!listed[size_t(id)]++) group.push_back(id);
        }
        sort_tracks(group, all, deep ? L"path" : L"name");
        tracks.insert(tracks.end(), group.begin(), group.end());
    }
    if (tracks.size() > before) folder.clear();  // now a list of its own, in the order shown
    arrange();
}

void Playlist::sort_once(const Str& how, bool backwards) {
    if (!how.empty()) sort_tracks(tracks, all, how, backwards);
    else if (backwards) std::reverse(tracks.begin(), tracks.end());
}

void Playlist::mix_once() { mix(tracks, 0, luck()); }

int Playlist::drop_missing(std::vector<TrackId>& gone) {
    std::map<Str, bool> drives;  // is it there?
    Sheets sheets;
    for (TrackId id : tracks) {
        Track& t = all[size_t(id)];
        Str path = t.audio();
        if (t.piece() && t.file.empty()) {  // not read: is it the sheet that is gone, or the sound file, or neither?
            path = t.path.substr(0, t.path.find(L'|'));
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) {
                Str cue;
                int number;
                if (fill_cue(t, sheets) || !split_cue_path(t.path, cue, number)) continue;
                const std::vector<int>& absent = sheets[normcase(cue)].missing;
                if (std::find(absent.begin(), absent.end(), number) != absent.end()) gone.push_back(id);
                continue;
            }
        }
        if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) continue;
        DWORD why = GetLastError();
        if (why != ERROR_FILE_NOT_FOUND && why != ERROR_PATH_NOT_FOUND) continue;
        bool server = path.compare(0, 2, L"\\\\") == 0;  // \\server\share\ counts as the drive
        size_t end = path.find(L'\\', 2);
        if (server && end != Str::npos) end = path.find(L'\\', end + 1);
        if (end == Str::npos) continue;
        Str root = path.substr(0, end + 1);
        auto known = drives.find(root);
        if (known == drives.end()) known = drives.emplace(root, GetFileAttributesW(root.c_str()) != INVALID_FILE_ATTRIBUTES).first;
        if (known->second) gone.push_back(id);
    }
    for (TrackId id : gone) tracks.erase(std::find(tracks.begin(), tracks.end(), id));
    arrange();
    return int(gone.size());
}

void Playlist::remove(TrackId id) {
    tracks.erase(std::remove(tracks.begin(), tracks.end(), id), tracks.end());
    arrange();
}

void Playlist::move(TrackId id, int to) {
    auto from = std::find(tracks.begin(), tracks.end(), id);
    if (!folder.empty() || from == tracks.end()) return;
    tracks.erase(from);
    tracks.insert(tracks.begin() + std::clamp(to, 0, int(tracks.size())), id);
}

void Playlist::move_all(const std::vector<TrackId>& ids, int before) {
    std::vector<char> moving(all.size());
    for (TrackId id : ids) moving[size_t(id)] = 1;
    before = std::clamp(before, 0, int(tracks.size()));
    std::vector<TrackId> now;
    for (int i = 0; i <= int(tracks.size()); i++) {
        if (i == before) {
            for (TrackId id : tracks) if (moving[size_t(id)]) now.push_back(id);
        }
        if (i < int(tracks.size()) && !moving[size_t(tracks[size_t(i)])]) now.push_back(tracks[size_t(i)]);
    }
    tracks = std::move(now);
    folder.clear();
}

std::vector<TrackId> Playlist::find(const Str& text) const {
    std::vector<Str> words;
    Str wanted = casefold(text);
    for (size_t at = 0, end; at < wanted.size(); at = end + 1) {
        end = std::min(wanted.find(L' ', at), wanted.size());
        if (end > at) words.push_back(wanted.substr(at, end - at));
    }
    if (words.empty()) return tracks;
    std::vector<TrackId> out;
    for (TrackId id : tracks) {
        const Track& t = all[size_t(id)];
        Str where = casefold(t.name() + L"\n" + t.tags.title + L"\n" + t.tags.artist + L"\n" + t.tags.album);
        if (std::all_of(words.begin(), words.end(), [&](const Str& one) { return where.find(one) != Str::npos; })) out.push_back(id);
    }
    return out;
}

void Playlist::reshuffle(TrackId first) {
    order = tracks;
    mix_after(order, first, luck());
}

TrackId Playlist::step(TrackId current, int delta, bool automatic, bool peek) {
    if (automatic && repeat == L"one" && current >= 0) return current;
    if (delta > 0 && !queue.empty()) {
        TrackId id = queue.front();
        if (peek) return id;
        queue.erase(queue.begin());
        auto from = std::find(order.begin(), order.end(), id);
        if (shuffle && id != current && from != order.end()) {  // put it here in the round, so that no other is left out
            order.erase(from);
            auto here = std::find(order.begin(), order.end(), current);
            order.insert(here == order.end() ? order.begin() : here + 1, id);
        }
        return id;
    }
    const std::vector<TrackId>& list = shuffle ? order : tracks;
    if (list.empty()) return -1;
    auto found = std::find(list.begin(), list.end(), current);
    if (found == list.end()) return list[0];
    int size = int(list.size()), i = int(found - list.begin()) + delta;
    if (i >= 0 && i < size) return list[size_t(i)];
    if (repeat != L"all") return -1;
    if (shuffle && delta > 0) {  // new round; never the same track twice in a row
        if (!next_round) next_round = luck();
        std::vector<TrackId> round = tracks;
        mix_after(round, current, next_round);
        TrackId id = round[size_t(1 % size)];
        if (!peek) order = std::move(round), next_round = 0;
        return id;
    }
    return list[size_t(((i % size) + size) % size)];
}

// ---------------------------------------------------------------- M3U

static Str line_path(const Str& line, const Str& folder) {  // the full path of a line in a list; empty if it is not a file
    Str path = line;
    if (!_wcsnicmp(line.c_str(), L"file:", 5)) {
        DWORD size = DWORD(line.size()) + 16;
        path.assign(size, 0);
        if (FAILED(PathCreateFromUrlW(line.c_str(), path.data(), &size, 0))) return Str();
        path.resize(wcslen(path.c_str()));
    } else if (line.find(L"://") != Str::npos) return Str();
    Str cue, track;  // "x.cue|05" names a cue track: the rules are for the part before the bar
    if (int number; split_cue_path(path, cue, number)) track = path.substr(cue.size()), path = cue;
    if (path.empty()) return Str();
    std::replace(path.begin(), path.end(), L'/', L'\\');
    bool rooted = path[0] == L'\\', drive = path.size() > 1 && path[1] == L':';
    if (rooted && (path.size() < 2 || path[1] != L'\\')) {
        if (folder.size() > 1 && folder[1] == L':') path = folder.substr(0, 2) + path;
    } else if (!rooted && !drive) path = inside(folder, path);
    for (size_t i = 0; i < path.size(); i++)  // no file can be called that
        if (path[i] < 32 || wcschr(L"<>\"|?*", path[i]) || (path[i] == L':' && i != 1)) return Str();
    path = full_path(path);
    if (!(track.empty() ? is_audio(path) : is_cue(path)) || !path.compare(0, 4, L"\\\\.\\")) return Str();  // that is a device
    return path + track;
}

static Str short_path(const Str& path, const Str& folder) {  // relative to the folder if both are on the same drive
    Str base = inside(folder, L"");
    size_t root = 3, same = 0;
    if (base.compare(0, 2, L"\\\\") == 0) {  // \\server\share\ counts as the drive
        root = base.find(L'\\', 2);
        if (root != Str::npos) root = base.find(L'\\', root + 1);
        if (root == Str::npos) return path;
        root++;
    }
    for (size_t from = 0, end; (end = base.find(L'\\', from)) != Str::npos; same = from = end + 1)
        if (end >= path.size() || path[end] != L'\\' || !same_name(&base[from], int(end - from), &path[from], int(end - from))) break;
    if (same < root) return path;
    Str out;
    for (size_t i = same; i < base.size(); i++)
        if (base[i] == L'\\') out += L"..\\";
    out += path.substr(same);
    return out[0] == L'#' || out[0] == L' ' ? L".\\" + out : out;  // else it would read as a comment
}

bool Playlist::load_m3u(const Str& path, Str& error) {
    std::string data;
    Str text, opened = full_path(path);
    error.clear();
    if (!read_file(opened, data)) return error = L"Cannot open the playlist: " + system_text(GetLastError()), false;
    if (data.size() > 1 && data[0] == '\xFF' && data[1] == '\xFE') {  // UTF-16
        text.resize(data.size() / 2 - 1);
        if (!text.empty()) memcpy(text.data(), data.data() + 2, text.size() * 2);
    } else if (!decode(data.data(), data.size(), CP_UTF8, MB_ERR_INVALID_CHARS, text)) decode(data.data(), data.size(), CP_ACP, 0, text);
    if (!text.empty() && text[0] == 0xFEFF) text.erase(0, 1);

    struct Line {
        Str path;
        double seconds;
    };
    std::vector<Line> lines;
    Str parent = opened.substr(0, name_at(opened));
    double seconds = UNKNOWN;
    bool pls = opened.size() > 4 && !_wcsicmp(opened.c_str() + opened.size() - 4, L".pls") &&
               text.compare(0, 7, L"#EXTM3U");  // what was saved under that name is still M3U
    std::map<long, Line> numbered;  // of a PLS, in number order
    for (size_t i = 0, end; i < text.size(); i = end + 1) {
        end = std::min(text.find_first_of(L"\r\n", i), text.size());
        Str line = strip(text.substr(i, end - i), L" \t");
        if (line.empty()) continue;
        if (pls) {  // FileN=path and LengthN=seconds
            bool is_file = !_wcsnicmp(line.c_str(), L"File", 4);
            if (!is_file && _wcsnicmp(line.c_str(), L"Length", 6)) continue;
            wchar_t* rest;
            long number = wcstol(line.c_str() + (is_file ? 4 : 6), &rest, 10);
            while (*rest == L' ' || *rest == L'\t') rest++;
            if (number < 1 || number > 999999 || *rest++ != L'=') continue;
            Str value = strip(rest, L" \t");
            Line& entry = numbered.try_emplace(number, Line{Str(), UNKNOWN}).first->second;
            if (is_file) entry.path = value.empty() ? Str() : line_path(value, parent);
            else {
                double length = _wcstod_l(value.c_str(), nullptr, nullptr);
                entry.seconds = length > 0 && length < 1e9 ? length : UNKNOWN;
            }
            continue;
        }
        if (line[0] == L'#') {
            if (!_wcsnicmp(line.c_str(), L"#EXTINF:", 8)) {
                double value = _wcstod_l(line.c_str() + 8, nullptr, nullptr);
                seconds = value > 0 && value < 1e9 ? value : UNKNOWN;
            }
            continue;
        }
        Str target = line_path(line, parent);
        if (!target.empty()) lines.push_back({std::move(target), seconds});
        seconds = UNKNOWN;
    }
    for (auto& [number, entry] : numbered)
        if (!entry.path.empty()) lines.push_back(std::move(entry));
    // The files are not looked at here: a drive or server that is away would take long. Playing shows what is missing.
    // Cue sheets are read, for their titles; one on the network, or one that there is no time for, waits until a track
    // of it is wanted (resolve).
    Sheets sheets;
    ULONGLONG spent = 0;
    sheets_left = false;
    Index index(all, tracks, lines.size());
    file = opened;
    folder.clear();
    tracks.clear();
    std::vector<char> listed(all.size() + lines.size());
    for (const Line& line : lines) {
        TrackId id = index.enter(line.path, 0);
        Track& t = all[size_t(id)];
        if (t.piece() && !on_network(t.path)) fill_cue(t, sheets, &spent, &sheets_left);
        if (all[size_t(id)].seconds == UNKNOWN) all[size_t(id)].seconds = line.seconds;
        if (!listed[size_t(id)]++) tracks.push_back(id);
    }
    arrange();
    return true;
}

bool Playlist::write_m3u(const Str& path, const std::vector<TrackId>& ids, Str& error) const {
    Str target = full_path(path), parent = target.substr(0, name_at(target)), out = L"#EXTM3U\r\n";
    error.clear();
    for (TrackId id : ids) {
        const Track& t = all[size_t(id)];
        out += L"#EXTINF:" + std::to_wstring(t.seconds > 0 && t.seconds < 1e9 ? int(t.seconds + 0.5) : -1) + L"," + t.label() + L"\r\n";
        out += short_path(t.path, parent) + L"\r\n";
    }
    if (!write_file(target, utf8(out))) return error = L"Cannot save the playlist: " + system_text(GetLastError()), false;
    return true;
}

bool Playlist::save_m3u(const Str& path, Str& error) {
    if (!write_m3u(path, tracks, error)) return false;
    file = full_path(path);
    folder.clear();
    return true;
}
