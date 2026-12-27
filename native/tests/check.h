// Tiny check helper for the Wasabi tests: CHECK(condition, "what was expected"), and a few file helpers.
// A failed check prints where and what, the run carries on, and finish() gives exit code 1.
#pragma once
#include <windows.h>
#include <cstdio>
#include <string>

namespace check {

inline int done = 0, failed = 0;

inline void that(bool ok, const char* expected, const char* file, int line) {
    done++;
    if (ok) return;
    failed++;
    printf("FAIL %s:%d: expected %s\n", file, line, expected);
}

#define CHECK(condition, expected) check::that(bool(condition), expected, __FILE__, __LINE__)

inline std::wstring long_path(const std::wstring& path) {
    wchar_t full[1024] = {}, out[1024] = {};
    if (!GetFullPathNameW(path.c_str(), 1024, full, nullptr) || !GetLongPathNameW(full, out, 1024)) return L"";
    return out;
}

inline bool under_temp(const std::wstring& path) {
    wchar_t temp[1024] = {};
    GetTempPathW(1024, temp);
    std::wstring base = long_path(temp), full = long_path(path);
    if (!base.empty() && base.back() != L'\\') base += L'\\';
    return !base.empty() && full.size() > base.size() && !_wcsnicmp(full.c_str(), base.c_str(), base.size());
}

// The test programs write files, so they only run in a data folder under temp (run.ps1 makes one).
// USERPROFILE and APPDATA must point there too, so that no default path can reach the user's own files.
inline std::wstring start(int argc, wchar_t** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX);
    bool safe = argc > 1 && under_temp(argv[1]);
    for (const wchar_t* name : {L"RECORDER_DATA", L"USERPROFILE", L"APPDATA"}) {
        wchar_t value[1024] = {};
        DWORD size = GetEnvironmentVariableW(name, value, 1024);
        safe = safe && size && size < 1024 && under_temp(value);
    }
    if (!safe) {
        printf("Refusing to run: the data folder, RECORDER_DATA, USERPROFILE and APPDATA must be under temp. Use run.ps1.\n");
        ExitProcess(2);
    }
    return long_path(argv[1]);
}

inline int finish(const char* name) {
    printf("%s: %d checks, %d failed\n", name, done, failed);
    if (!done) printf("FAIL %s: no checks ran\n", name);
    return failed || !done ? 1 : 0;
}

inline void put(const std::wstring& path, const std::string& data) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    DWORD written = 0;
    bool ok = h != INVALID_HANDLE_VALUE && WriteFile(h, data.data(), DWORD(data.size()), &written, nullptr) && written == data.size();
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    if (!ok) that(false, "the test to be able to write its own file", __FILE__, __LINE__);
}

// Reads also a file that is still open for writing, as another program would after a crash.
inline std::string get(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "<no file>";
    std::string data(GetFileSize(h, nullptr), 0);
    DWORD got = 0;
    ReadFile(h, data.data(), DWORD(data.size()), &got, nullptr);
    CloseHandle(h);
    data.resize(got);
    return data;
}

inline bool exists(const std::wstring& path) { return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES; }

// Little- and big-endian numbers, for building files by hand
inline std::string le(unsigned value, int bytes) {
    std::string out;
    for (int i = 0; i < bytes; i++) out += char(value >> 8 * i & 255);
    return out;
}
inline std::string be(unsigned value, int bytes) {
    std::string out;
    for (int i = bytes; i-- > 0;) out += char(value >> 8 * i & 255);
    return out;
}

}  // namespace check
