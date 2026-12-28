// Hotkeys, dropped files, single instance, microphone level and file associations. See shell.h.
#include "shell.h"
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <cwchar>
#include <utility>

// ---- taskbar

static HICON symbol(int which) {  // 0 previous, 1 play, 2 pause, 3 next; drawn, so that it is sharp at any size
    int n = GetSystemMetrics(SM_CXSMICON);
    DWORD light = 0, size = sizeof light;  // the preview is dark unless Windows is set to a light taskbar
    RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", L"SystemUsesLightTheme", RRF_RT_REG_DWORD, nullptr, &light, &size);
    BITMAPINFO info{};
    info.bmiHeader = {sizeof info.bmiHeader, n, -n, 1, 32, BI_RGB, 0, 0, 0, 0, 0};
    unsigned* pixels;
    HBITMAP color = CreateDIBSection(nullptr, &info, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0), mask = CreateBitmap(n, n, 1, 1, nullptr);
    if (!color || !mask) return DeleteObject(color), DeleteObject(mask), nullptr;
    auto covers = [&](float x, float y) {  // 0..1
        if (which == 0) x = 1 - x;
        float up = std::abs(y - 0.5f);
        if (up > 0.36f) return false;
        if (which == 2) return (x > 0.2f && x < 0.42f) || (x > 0.58f && x < 0.8f);
        if (which == 1) return x > 0.24f && x < 0.86f - up / 0.36f * 0.62f;
        return (x > 0.16f && x < 0.7f - up / 0.36f * 0.54f) || (x > 0.7f && x < 0.84f);
    };
    for (int i = 0; i < n * n; i++) {
        int hits = 0;
        for (int k = 0; k < 16; k++) hits += covers((i % n + (k % 4 + 0.5f) / 4) / n, (i / n + (k / 4 + 0.5f) / 4) / n);
        unsigned alpha = hits * 255 / 16;
        pixels[i] = alpha << 24 | (light ? 0 : alpha * 0x010101);
    }
    ICONINFO icon{TRUE, 0, 0, mask, color};
    HICON made = CreateIconIndirect(&icon);
    DeleteObject(color), DeleteObject(mask);
    return made;
}

unsigned taskbar_message() {
    static const unsigned number = RegisterWindowMessageW(L"TaskbarButtonCreated");
    return number;
}

void taskbar_buttons(void* window, bool playing, bool fresh) {
    static ITaskbarList3* bar = nullptr;
    if (!bar && (FAILED(CoCreateInstance(CLSID_TaskbarList, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&bar))) || FAILED(bar->HrInit()))) {
        if (bar) bar->Release();
        bar = nullptr;
        return;
    }
    THUMBBUTTON all[3]{};
    static const wchar_t* const names[] = {L"Previous", L"Play", L"Next"};
    static const int ids[] = {HOTKEY_PREV, HOTKEY_PLAY, HOTKEY_NEXT};
    for (int i = 0; i < 3; i++) {
        all[i].dwMask = THUMBBUTTONMASK(THB_ICON | THB_TOOLTIP | THB_FLAGS);
        all[i].iId = UINT(ids[i]);
        all[i].hIcon = symbol(i == 0 ? 0 : i == 2 ? 3 : playing ? 2 : 1);
        lstrcpynW(all[i].szTip, i == 1 && playing ? L"Pause" : names[i], 40);
    }
    HWND to = static_cast<HWND>(window);
    if (fresh) bar->ThumbBarAddButtons(to, 3, all);
    else bar->ThumbBarUpdateButtons(to, 3, all);
    for (auto& one : all) DestroyIcon(one.hIcon);  // the taskbar has its own copies
}

// ---- hotkeys

static bool parse_keys(const wchar_t* text, UINT& held, UINT& key) {
    static constexpr struct { const wchar_t* name; UINT flag; } names[] = {
        {L"Ctrl+", MOD_CONTROL}, {L"Alt+", MOD_ALT}, {L"Shift+", MOD_SHIFT}, {L"Win+", MOD_WIN}};
    held = 0;
    for (bool found = true; found;) {
        found = false;
        for (auto& [name, flag] : names)
            if (size_t n = wcslen(name); !_wcsnicmp(text, name, n)) held |= flag, text += n, found = true;
    }
    wchar_t c = towupper(text[0]);
    if (!text[1]) {
        key = c;
        return held & ~MOD_SHIFT && ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'));  // never plain typing
    }
    wchar_t* end;
    long number = c == 'F' && iswdigit(text[1]) ? wcstol(text + 1, &end, 10) : 0;
    if (number < 1 || number > 24 || *end) return false;
    key = VK_F1 + number - 1;
    return true;
}

bool set_record_hotkey(void* window, const Str& keys) {
    HWND hwnd = static_cast<HWND>(window);
    UnregisterHotKey(hwnd, HOTKEY_RECORD);
    UINT held, key;
    if (keys == L"off") return true;
    return parse_keys(keys.c_str(), held, key) && RegisterHotKey(hwnd, HOTKEY_RECORD, held | MOD_NOREPEAT, key);
}

int set_media_keys(void* window, bool on) {
    static constexpr UINT keys[] = {VK_MEDIA_PLAY_PAUSE, VK_MEDIA_STOP, VK_MEDIA_PREV_TRACK, VK_MEDIA_NEXT_TRACK};
    HWND hwnd = static_cast<HWND>(window);
    int had = 0;
    for (int i = 0; i < 4; i++) {
        UnregisterHotKey(hwnd, HOTKEY_PLAY + i);
        had += on && RegisterHotKey(hwnd, HOTKEY_PLAY + i, MOD_NOREPEAT, keys[i]);
    }
    return had;
}

// ---- dropped files

void accept_drops(void* window) { DragAcceptFiles(static_cast<HWND>(window), TRUE); }

std::vector<Str> dropped_files(void* drop) {
    HDROP files = static_cast<HDROP>(drop);
    std::vector<Str> paths;
    UINT count = DragQueryFileW(files, 0xFFFFFFFF, nullptr, 0);
    paths.reserve(count);
    for (UINT i = 0; i < count; i++) {
        Str path(DragQueryFileW(files, i, nullptr, 0), 0);
        if (path.empty()) continue;
        DragQueryFileW(files, i, path.data(), UINT(path.size() + 1));
        paths.push_back(std::move(path));
    }
    DragFinish(files);
    return paths;
}

// ---- single instance

// The message is the number of paths (32 bits), then each path with a closing zero.
constexpr ULONG_PTR FILES_MAGIC = 0x31465257;  // "WRF1"
constexpr ULONG_PTR COMMANDS_MAGIC = 0x31435257;  // "WRC1"; the message is pack_commands' bytes
constexpr size_t MAX_PATH_CHARS = 32767, MAX_MESSAGE = 4 << 20;

static bool good_path(const wchar_t* path, size_t length) {
    if (length < 3 || length > MAX_PATH_CHARS) return false;
    bool drive = ((path[0] | 32) >= 'a' && (path[0] | 32) <= 'z') && path[1] == ':' && (path[2] == '\\' || path[2] == '/');
    return drive || (path[0] == '\\' && path[1] == '\\');
}

bool first_instance(const wchar_t* name) {
    HANDLE mutex = CreateMutexW(nullptr, FALSE, (Str(L"Local\\") + name).c_str());
    DWORD error = GetLastError();
    if (!mutex) return error != ERROR_ACCESS_DENIED;  // denied: the first copy runs as administrator
    if (error != ERROR_ALREADY_EXISTS) return true;   // left open on purpose; Windows closes it at the end
    CloseHandle(mutex);
    return false;
}

// foreground: let the first copy come to the front
static bool hand_over(const wchar_t* window_class, COPYDATASTRUCT& data, bool foreground) {
    // The first copy may still be starting, or closing.
    for (ULONGLONG end = GetTickCount64() + 3000; GetTickCount64() < end; Sleep(30)) {
        HWND window = FindWindowW(window_class, nullptr);
        if (!window) continue;
        DWORD process = 0;
        GetWindowThreadProcessId(window, &process);
        if (foreground) AllowSetForegroundWindow(process);
        DWORD_PTR answer = 0;
        if (SendMessageTimeoutW(window, WM_COPYDATA, 0, reinterpret_cast<LPARAM>(&data), SMTO_ABORTIFHUNG, 3000, &answer))
            return answer != 0;
        if (IsWindow(window)) return false;  // it hangs; sending again could do it twice
    }
    return false;
}

bool send_to_first(const wchar_t* window_class, const std::vector<Str>& paths, bool add) {
    size_t chars = 2;
    for (auto& path : paths) {
        if (!good_path(path.c_str(), path.size()) || path.find(L'\0') != Str::npos) return false;
        chars += path.size() + 1;
    }
    if (chars * 2 > MAX_MESSAGE) return false;
    Str text(2, 0);
    text.reserve(chars);
    UINT32 count = UINT32(paths.size());
    memcpy(text.data(), &count, 4);
    for (auto& path : paths) text.append(path.c_str(), path.size() + 1);
    COPYDATASTRUCT data{ULONG_PTR(FILES_MAGIC) + add, DWORD(text.size() * 2), text.data()};
    return hand_over(window_class, data, !add);
}

bool send_commands(const wchar_t* window_class, const Commands& commands) {
    std::string bytes = pack_commands(commands);
    if (bytes.empty()) return false;
    bool show = false;
    for (auto& command : commands) show |= command.verb == Verb::Show;
    COPYDATASTRUCT data{COMMANDS_MAGIC, DWORD(bytes.size()), bytes.data()};
    return hand_over(window_class, data, show);
}

bool received_commands(long long lparam, Commands& commands) {
    commands.clear();
    auto data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
    return data && data->dwData == COMMANDS_MAGIC && unpack_commands(data->lpData, data->cbData, commands);
}

bool received_files(long long lparam, std::vector<Str>& paths, bool* add) {
    paths.clear();
    auto data = reinterpret_cast<const COPYDATASTRUCT*>(lparam);
    if (!data || (data->dwData != FILES_MAGIC && data->dwData != FILES_MAGIC + 1) || !data->lpData) return false;
    size_t size = data->cbData;
    if (size < 4 || size % 2 || size > MAX_MESSAGE) return false;
    UINT32 count;
    memcpy(&count, data->lpData, 4);
    Str text(size / 2 - 2, 0);
    memcpy(text.data(), static_cast<const char*>(data->lpData) + 4, size - 4);
    if (count > text.size() || (!text.empty() && text.back())) return false;
    std::vector<Str> found;
    for (size_t at = 0; at < text.size();) {
        size_t length = wcslen(text.c_str() + at);
        if (!good_path(text.c_str() + at, length)) return false;
        found.emplace_back(text, at, length);
        at += length + 1;
    }
    if (found.size() != count) return false;
    paths = std::move(found);
    if (add) *add = data->dwData != FILES_MAGIC;
    return true;
}

// Runs one of the "tell me the size first" path functions.
template <class Call> static Str sized(Call call) {
    Str text(call(nullptr, 0), 0);
    if (!text.empty()) text.resize(call(text.data(), DWORD(text.size())));
    return text;
}

std::vector<Str> command_line_words() {
    int count = 0;
    wchar_t** words = CommandLineToArgvW(GetCommandLineW(), &count);
    std::vector<Str> all;
    if (words && count > 1) all.assign(words + 1, words + count);
    LocalFree(words);
    return all;
}

std::vector<Str> command_line_files() {
    std::vector<Str> paths;
    for (const Str& word : command_line_words()) {
        if (word.empty() || !word.compare(0, 2, L"--")) continue;  // an option
        Str path = sized([&](wchar_t* to, DWORD size) { return GetFullPathNameW(word.c_str(), size, to, nullptr); });
        if (path.find(L'~') != Str::npos) {  // Explorer may shorten very long paths to MUSIC~1.MP3
            Str whole = sized([&](wchar_t* to, DWORD size) { return GetLongPathNameW(path.c_str(), to, size); });
            if (!whole.empty()) path = std::move(whole);
        }
        if (!path.empty()) paths.push_back(std::move(path));
    }
    return paths;
}

// ---- microphone level

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    ~Com() { clear(); }
    void clear() { if (p) p->Release(), p = nullptr; }
    T* operator->() const { return p; }
    T** put() { clear(); return &p; }
};

constexpr PROPERTYKEY FRIENDLY_NAME = {{0xA45C254E, 0xDF1C, 0x4EFD, {0x80, 0x20, 0x67, 0xD1, 0x46, 0xA8, 0x50, 0xE0}}, 14};

// The microphone with this id, or with this name, or the Windows default.
static bool find_mic(const MicTarget& target, Com<IMMDevice>& mic) {
    const Str& name = target.mic;
    Com<IMMDeviceEnumerator> devices;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, __uuidof(IMMDeviceEnumerator),
                                reinterpret_cast<void**>(devices.put())))) return false;
    if (target.by_id) return SUCCEEDED(devices->GetDevice(name.c_str(), mic.put()));
    Com<IMMDeviceCollection> active;
    UINT count = 0;
    if (!name.empty() && SUCCEEDED(devices->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, active.put())))
        active->GetCount(&count);
    for (UINT i = 0; i < count; i++) {
        Com<IPropertyStore> store;
        if (FAILED(active->Item(i, mic.put())) || FAILED(mic->OpenPropertyStore(STGM_READ, store.put()))) continue;
        PROPVARIANT value;
        PropVariantInit(&value);
        bool same = SUCCEEDED(store->GetValue(FRIENDLY_NAME, &value)) && value.vt == VT_LPWSTR && name == value.pwszVal;
        PropVariantClear(&value);
        if (same) return true;
    }
    return SUCCEEDED(devices->GetDefaultAudioEndpoint(eCapture, eConsole, mic.put()));
}

struct Request {  // -1: leave as it is
    MicTarget mic;
    int level = -1, muted = -1;
};

struct MicLevel::Impl {
    HWND window = nullptr;
    HANDLE thread = nullptr;
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE news = CONDITION_VARIABLE_INIT;
    Request next{};
    bool waiting = false, quit = false;
    std::atomic<int> level{-1};
    std::atomic<bool> muted{false};

    bool update(const Request& request) {
        Com<IMMDevice> mic;
        Com<IAudioEndpointVolume> volume;
        if (!find_mic(request.mic, mic) || FAILED(mic->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr,
                                                                reinterpret_cast<void**>(volume.put())))) return false;
        if (request.level >= 0 &&
            FAILED(volume->SetMasterVolumeLevelScalar(std::min(request.level, 100) / 100.0f, nullptr))) return false;
        if (request.muted >= 0 && FAILED(volume->SetMute(request.muted != 0, nullptr))) return false;
        float share;
        BOOL mute;
        if (FAILED(volume->GetMasterVolumeLevelScalar(&share)) || FAILED(volume->GetMute(&mute))) return false;
        level = int(share * 100 + 0.5f);
        muted = mute != 0;
        return true;
    }

    void run() {
        bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        AcquireSRWLockExclusive(&lock);
        for (;;) {
            while (!waiting && !quit) SleepConditionVariableSRW(&news, &lock, INFINITE, 0);
            if (!waiting) break;  // a change made just before closing is still carried out
            Request request = std::exchange(next, {});
            waiting = false;
            ReleaseSRWLockExclusive(&lock);
            if (!update(request)) level = -1;
            AcquireSRWLockExclusive(&lock);
            if (!quit) PostMessageW(window, WM_MIC_LEVEL, 0, 0);
        }
        ReleaseSRWLockExclusive(&lock);
        if (com) CoUninitialize();
    }
};

MicLevel::MicLevel(void* window) : me(new Impl) {
    me->window = static_cast<HWND>(window);
    me->thread = CreateThread(nullptr, 0, [](void* it) -> DWORD {
        static_cast<Impl*>(it)->run();
        return 0;
    }, me, 0, nullptr);
}

MicLevel::~MicLevel() {
    AcquireSRWLockExclusive(&me->lock);
    me->quit = true;
    ReleaseSRWLockExclusive(&me->lock);
    WakeConditionVariable(&me->news);
    // If the audio service hangs, leave the thread its memory instead of hanging too.
    bool ended = !me->thread || WaitForSingleObject(me->thread, 2000) == WAIT_OBJECT_0;
    if (me->thread) CloseHandle(me->thread);
    if (ended) delete me;
}

void MicLevel::ask(const MicTarget& mic, int level, int muted) {
    AcquireSRWLockExclusive(&me->lock);
    // A slider sends many; only the last level and the last mute count. Reading again does not drop a waiting change.
    if (!me->waiting || me->next.mic.mic != mic.mic || me->next.mic.by_id != mic.by_id) me->next = {mic, -1, -1};
    if (level >= 0) me->next.level = level;
    if (muted >= 0) me->next.muted = muted;
    me->waiting = true;
    ReleaseSRWLockExclusive(&me->lock);
    WakeConditionVariable(&me->news);
}

int MicLevel::level() const { return me->level; }
bool MicLevel::muted() const { return me->muted; }

// ---- file associations

#define PROG_ID L"Workstation.Wasabi.Audio"
constexpr const wchar_t* TYPES[] = {L".wav", L".mp3", L".flac", L".ogg", L".m4a", L".aac", L".wma", L".aif", L".aiff", L".opus", L".cue"};

struct Entry {
    Str key;
    const wchar_t* name;
    Str text;
    DWORD type = REG_SZ;
    DWORD size() const { return type == REG_NONE ? 0 : DWORD(text.size() + 1) * 2; }
};

struct Registration {
    Str base, home, by_name;  // by_name: a key that another program called Wasabi.exe would use too
    std::vector<Entry> entries;

    Registration(const Str& root, const Str& exe)
        : base(root), home(root + L"\\Workstation\\Wasabi"), by_name(root + L"\\Classes\\Applications\\Wasabi.exe") {
        Str classes = root + L"\\Classes\\", able = home + L"\\Capabilities", icon = exe + L",0";
        entries.push_back({classes + PROG_ID, L"", L"Audio file"});
        entries.push_back({by_name, L"FriendlyAppName", L"Wasabi"});
        for (const Str& key : {classes + PROG_ID, by_name}) {
            entries.push_back({key + L"\\DefaultIcon", L"", icon});
            entries.push_back({key + L"\\shell\\open", L"MultiSelectModel", L"Player"});  // more than 15 files at once
            entries.push_back({key + L"\\shell\\open\\command", L"", L"\"" + exe + L"\" \"%1\""});
        }
        entries.push_back({able, L"ApplicationName", L"Wasabi"});
        entries.push_back({able, L"ApplicationDescription", L"Voice recorder and music player"});
        entries.push_back({able, L"ApplicationIcon", icon});
        entries.push_back({classes + L"AppUserModelId\\Workstation.Wasabi", L"DisplayName", L"Wasabi"});  // the name in Windows' media controls
        for (auto type : TYPES) {
            Str verb = classes + L"SystemFileAssociations\\" + type + L"\\shell\\Wasabi.Add";
            entries.push_back({verb, L"", L"Add to Wasabi"});
            entries.push_back({verb, L"Icon", icon});
            entries.push_back({verb, L"MultiSelectModel", L"Player"});
            entries.push_back({verb + L"\\command", L"", L"\"" + exe + L"\" --add \"%1\""});
            entries.push_back({by_name + L"\\SupportedTypes", type, L""});
            entries.push_back({classes + type + L"\\OpenWithProgids", PROG_ID, L"", REG_NONE});
            entries.push_back({able + L"\\FileAssociations", type, PROG_ID});
        }
        entries.push_back({root + L"\\RegisteredApplications", L"Workstation.Wasabi", able});
    }

    bool shared(const Str& key) const { return !key.compare(0, by_name.size(), by_name); }

    // Every key that is needed, parents before children.
    std::vector<Str> keys() const {
        std::vector<Str> all;
        auto add = [&](const Str& key) {
            for (size_t end = base.size(); end != Str::npos; end = end < key.size() ? key.find(L'\\', end + 1) : Str::npos) {
                Str part = key.substr(0, end);
                bool known = false;
                for (auto& one : all) known |= one == part;
                if (!known) all.push_back(std::move(part));
            }
            for (auto& one : all) if (one == key) return;
            all.push_back(key);
        };
        add(home);
        for (auto& entry : entries) add(entry.key);
        return all;
    }
};

static bool read_text(const Str& key, const wchar_t* name, Str& text) {
    text.clear();
    DWORD size = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, nullptr, &size)) return false;
    text.resize(size / 2 + 1);
    size = DWORD(text.size() * 2);
    bool good = !RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_SZ, nullptr, text.data(), &size);
    text.resize(good ? wcslen(text.c_str()) : 0);
    return good;
}

static bool write_text(const Str& key, const wchar_t* name, const Str& text) {
    return !RegSetKeyValueW(HKEY_CURRENT_USER, key.c_str(), name, REG_SZ, text.c_str(), DWORD(text.size() + 1) * 2);
}

static bool key_exists(const Str& key) {
    HKEY open;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &open)) return false;
    RegCloseKey(open);
    return true;
}

static bool same_value(const Entry& entry) {
    if (entry.type == REG_SZ) {
        Str text;
        return read_text(entry.key, entry.name, text) && text == entry.text;
    }
    DWORD type, size = 0;
    return !RegGetValueW(HKEY_CURRENT_USER, entry.key.c_str(), entry.name, RRF_RT_ANY, &type, nullptr, &size) &&
           type == entry.type && !size;
}

static void delete_if_empty(const Str& key) {
    HKEY open;
    DWORD keys = 1, values = 1;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &open)) return;
    RegQueryInfoKeyW(open, nullptr, nullptr, nullptr, &keys, nullptr, nullptr, &values, nullptr, nullptr, nullptr, nullptr);
    RegCloseKey(open);
    if (!keys && !values) RegDeleteKeyW(HKEY_CURRENT_USER, key.c_str());
}

// "Exe" and "Created" in our own key remember what was written: the program, and the keys that did not exist before.
static bool in_list(const Str& list, const Str& key) { return list.find(L"|" + key + L"|") != Str::npos; }

bool register_files(const Str& exe, const wchar_t* root) {
    if (exe.empty() || (root && !*root)) return false;
    Registration now(root ? root : L"Software", exe);
    Str before, created;
    read_text(now.home, L"Exe", before);
    read_text(now.home, L"Created", created);
    if (created.empty()) created = L"|";
    // Leave Applications\Wasabi.exe alone if somebody else made it or took it over.
    bool shared_is_ours = !key_exists(now.by_name);
    if (!shared_is_ours && in_list(created, now.by_name)) {
        Str command;
        shared_is_ours = !read_text(now.by_name + L"\\shell\\open\\command", L"", command) ||
                         command == L"\"" + before + L"\" \"%1\"";
    }
    for (auto& key : now.keys())
        if ((shared_is_ours || !now.shared(key)) && !in_list(created, key) && !key_exists(key)) created += key + L"|";
    bool good = write_text(now.home, L"Created", created) && write_text(now.home, L"Exe", exe);
    for (auto& entry : now.entries)
        if (good && (shared_is_ours || !now.shared(entry.key)))
            good = !RegSetKeyValueW(HKEY_CURRENT_USER, entry.key.c_str(), entry.name, entry.type,
                                    entry.size() ? entry.text.c_str() : nullptr, entry.size());
    if (!root) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return good;
}

bool unregister_files(const wchar_t* root) {
    if (root && !*root) return false;
    Str base = root ? root : L"Software", home = base + L"\\Workstation\\Wasabi", exe, created;
    if (!read_text(home, L"Created", created)) return true;  // not registered
    read_text(home, L"Exe", exe);
    Registration old(base, exe);
    bool good = true;
    for (auto& entry : old.entries)
        if ((!old.shared(entry.key) || in_list(created, old.by_name)) && same_value(entry))
            good &= !RegDeleteKeyValueW(HKEY_CURRENT_USER, entry.key.c_str(), entry.name);
    if (good) {
        good = !RegDeleteKeyValueW(HKEY_CURRENT_USER, home.c_str(), L"Exe");
        good &= !RegDeleteKeyValueW(HKEY_CURRENT_USER, home.c_str(), L"Created");
        auto keys = old.keys();
        for (size_t i = keys.size(); i--;)
            if (in_list(created, keys[i])) delete_if_empty(keys[i]);
    }
    if (!root) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return good;
}
