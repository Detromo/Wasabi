// Where long files were stopped. The file is read once, within limits, and written whole.
#include "places.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>

#ifndef PLACES_WRITE  // the test stands in these places
#define PLACES_WRITE WriteFile
#define PLACES_RENAME MoveFileExW
#endif

namespace {

constexpr size_t MOST_PLACES = 500;
constexpr size_t MOST_BYTES = 4 << 20;  // of the file, read or written
constexpr size_t MOST_LINE = 128 << 10, MOST_PATH = 32767;
constexpr long long FAR_DATE = 1ll << 60;  // beyond any clock; a damaged date there or later is a bad line
constexpr double EARLY = 30, END = 60, SAME = 2;  // seconds: too early to keep, counts as finished, same length

// The path as it is compared and kept. Empty: not one that is kept, such as a station's address
Str key_of(const Str& path) {
    if (path.empty() || path.size() > MOST_PATH || path.find(L"://") != Str::npos) return Str();
    for (wchar_t c : path)
        if (c < 32) return Str();  // Windows allows none, and tabs and line breaks separate here
    Str name = path, out = path;
    std::replace(name.begin(), name.end(), L'/', L'\\');
    const int size = int(name.size());
    if (!LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, name.data(), size, out.data(), size, nullptr, nullptr, 0)) return name;
    return out;
}

std::string utf8(const Str& text) {  // empty: not good Unicode
    const int size = int(text.size());
    const int need = size ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr) : 0;
    std::string out(size_t(std::max(need, 0)), 0);
    if (need > 0) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, out.data(), need, nullptr, nullptr);
    return out;
}

bool number(const char*& at, double& out) {  // up to a tab, which is passed
    char* end;
    out = strtod(at, &end);
    if (end == at || *end != '\t' || !std::isfinite(out)) return false;
    at = end + 1;
    return true;
}

}  // namespace

Places::Places(const Str& f) : file(f) { unread = !read(); }

size_t Places::find(const Str& key) const {
    size_t i = 0;
    while (i < all.size() && all[i].path != key) i++;
    return i;
}

void Places::remove(size_t i) {  // their order in memory does not matter: the dates say which is newer
    if (i + 1 < all.size()) all[i] = std::move(all.back());
    all.pop_back();
}

// In place of an older one of the same file; beyond the limit the oldest goes
void Places::add(Place one) {
    const size_t old = find(one.path);
    if (old < all.size()) {
        if (all[old].date <= one.date) all[old] = std::move(one);
        return;
    }
    all.push_back(std::move(one));
    if (all.size() <= MOST_PLACES) return;
    size_t oldest = 0;
    for (size_t i = 1; i < all.size(); i++)
        if (all[i].date < all[oldest].date) oldest = i;
    remove(oldest);
}

bool Places::read() {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    std::string data;
    char block[1 << 14];
    DWORD got = 0;
    bool ok = true;
    while ((ok = ReadFile(h, block, DWORD(std::min(sizeof block, MOST_BYTES - data.size())), &got, nullptr)) && got)
        data.append(block, got);
    CloseHandle(h);
    if (!ok) return false;
    size_t from = data.compare(0, 3, "\xEF\xBB\xBF") ? 0 : 3;  // an editor's mark
    for (size_t end; (end = data.find('\n', from)) != std::string::npos; from = end + 1) {  // a last line cut short is left
        size_t size = end - from;
        if (size && data[end - 1] == '\r') size--;
        if (size > MOST_LINE) continue;
        const std::string line = data.substr(from, size);
        const char* at = line.c_str();
        char* after;
        Place one;
        one.date = strtoll(at, &after, 10);
        if (after == at || *after != '\t' || one.date < 0 || one.date >= FAR_DATE) continue;
        at = after + 1;
        if (!number(at, one.at) || !number(at, one.length)) continue;
        if (!(one.length >= LONG_FILE && one.length < 1e9 && one.at >= EARLY && one.at < one.length)) continue;
        const int bytes = int(line.c_str() + line.size() - at);
        const int need = bytes ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, at, bytes, nullptr, 0) : 0;
        if (need <= 0) continue;
        Str path(size_t(need), 0);
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, at, bytes, path.data(), need);
        one.path = key_of(path);
        if (!one.path.empty() && std::find(gone.begin(), gone.end(), one.path) == gone.end()) add(std::move(one));
    }
    return true;
}

double Places::of(const Str& path, double length) const {
    const size_t i = find(key_of(path));
    if (i == all.size() || !(length >= LONG_FILE) || !(std::abs(length - all[i].length) <= SAME)) return 0;
    return all[i].at;
}

void Places::put(const Str& path, double at, double length) {
    if (!(length > 0 && length < 1e9) || !std::isfinite(at)) return;  // not known yet
    const Str key = key_of(path);
    if (key.empty() || utf8(key).empty()) return;
    if (length < LONG_FILE || at < EARLY || at >= length - END) return drop(path);
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    long long date = static_cast<long long>(now.dwHighDateTime) << 32 | now.dwLowDateTime;
    for (const Place& one : all) date = std::max(date, std::min(one.date + 1, FAR_DATE - 1));  // newest also if the clock was set back
    add({key, date, at, length});
    changed = true;
}

void Places::move(const Str& from, const Str& to) {
    const Str old = key_of(from), name = key_of(to);
    const size_t i = find(old);
    if (i == all.size() || old == name) return;
    Place one = std::move(all[i]);
    remove(i);
    drop(to);
    changed = true;
    if (name.empty() || utf8(name).empty()) return;
    one.path = name;
    add(std::move(one));
}

void Places::drop(const Str& path) {
    const Str key = key_of(path);
    if (unread && !key.empty()) gone.push_back(key), changed = true;  // what the file has of it must not come back
    const size_t i = find(key);
    if (i == all.size()) return;
    remove(i);
    changed = true;
}

void Places::clear() {
    all.clear(), gone.clear();
    changed = true, unread = false;  // whatever the file holds is to go
}

bool Places::save() {
    if (!changed) return true;
    if (unread) {
        if (!read()) return false;
        unread = false;
        gone.clear();
    }
    const Str temp = file + L".tmp";
    if (all.empty()) {
        DeleteFileW(temp.c_str());
        if (!DeleteFileW(file.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND && GetLastError() != ERROR_PATH_NOT_FOUND)
            return false;
        changed = false;
        return true;
    }
    std::vector<const Place*> sorted;
    sorted.reserve(all.size());
    for (const Place& one : all) sorted.push_back(&one);
    qsort(sorted.data(), sorted.size(), sizeof(Place*), [](const void* a, const void* b) {  // the newest first
        const long long x = (*static_cast<const Place* const*>(a))->date, y = (*static_cast<const Place* const*>(b))->date;
        return x > y ? -1 : x < y;
    });
    std::string out;  // what does not fit is the oldest, and reading would stop before it
    for (const Place* one : sorted) {
        char numbers[96];
        snprintf(numbers, sizeof numbers, "%lld\t%.3f\t%.3f\t", one->date, one->at, one->length);
        const std::string line = numbers + utf8(one->path) + "\n";
        if (out.size() + line.size() > MOST_BYTES) break;
        out += line;
    }
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    const bool good = PLACES_WRITE(h, out.data(), DWORD(out.size()), &done, nullptr) && done == out.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (good) {
        for (int tries = 0; tries < 10; tries++, Sleep(20))  // a virus scanner can hold the old one for a moment
            if (PLACES_RENAME(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return changed = false, true;
    }
    DeleteFileW(temp.c_str());
    return false;
}
