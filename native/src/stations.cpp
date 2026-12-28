// Searching the radio station directory. A Directory has at most one thread, which nobody waits for: a name lookup
// cannot be stopped, so what the thread still touches is counted and freed by whoever lets go of it last.
// Only https, only servers named under api.radio-browser.info, and no redirect is followed.
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include "stations.h"
#include "net.h"
#include <atomic>
#include <memory>

namespace {

constexpr size_t MOST = 1024 * 1024;  // bytes of an answer
constexpr size_t LONGEST = 4096;      // characters of a text that is used
constexpr size_t RESULTS = 100, TRIES = 3, TYPED = 100;
constexpr int DEPTH = 16;
constexpr const wchar_t* SUFFIX = L".api.radio-browser.info";
constexpr const wchar_t* ALL = L"all.api.radio-browser.info";
constexpr size_t NAMES = 3;          // enough to try: no more are looked up
constexpr ULONGLONG LOOKING = 10000;  // ms; after this no further name is looked up

std::atomic<int> running{0};

// ---------------------------------------------------------------- JSON: one list of objects

struct Value {
    enum { NONE, TEXT, WHOLE, OTHER } kind = NONE;  // NONE: missing or null. OTHER: also a text that is too long
    Str text;
    long long number = 0;  // no larger than a million either way
};

struct Json {
    const char *at, *end;

    void space() { while (at < end && (*at == ' ' || *at == '\t' || *at == '\r' || *at == '\n')) at++; }
    bool take(char c) {
        space();
        if (at >= end || *at != c) return false;
        at++;
        return true;
    }
    // out null: only checked. long_: it was over LONGEST and is not kept
    bool text(Str* out, bool* long_) {
        if (!take('"')) return false;
        auto keep = [&](const Str& some) {
            if (!out || *long_) return;
            if (out->size() + some.size() > LONGEST) *long_ = true, out->clear();
            else *out += some;
        };
        while (at < end) {
            const char* from = at;
            while (at < end && *at != '"' && *at != '\\' && static_cast<unsigned char>(*at) >= 32) at++;
            if (at > from && out && !*long_) {
                Str some(at - from, 0);  // never more characters than bytes
                some.resize(MultiByteToWideChar(CP_UTF8, 0, from, int(at - from), some.data(), int(some.size())));
                keep(some);
            }
            if (at >= end) return false;
            if (*at == '"') return at++, true;
            if (*at != '\\' || ++at >= end) return false;  // a bare control character
            char c = *at++;
            unsigned code = 0;
            if (c == '"' || c == '\\' || c == '/') code = c;
            else if (c == 'b') code = 8;
            else if (c == 'f') code = 12;
            else if (c == 'n') code = 10;
            else if (c == 'r') code = 13;
            else if (c == 't') code = 9;
            else if (c == 'u') {
                for (int i = 0; i < 4; i++) {
                    if (at >= end) return false;
                    char h = *at++;
                    int d = h >= '0' && h <= '9' ? h - '0' : h >= 'a' && h <= 'f' ? h - 'a' + 10 : h >= 'A' && h <= 'F' ? h - 'A' + 10 : -1;
                    if (d < 0) return false;
                    code = code * 16 + d;
                }
            } else
                return false;
            keep(Str(1, wchar_t(code)));
        }
        return false;
    }
    bool digits() {
        const char* from = at;
        while (at < end && *at >= '0' && *at <= '9') at++;
        return at > from;
    }
    bool number(Value& v) {
        const char* from = at;
        if (at < end && *at == '-') at++;
        const char* first = at;
        if (!digits() || (*first == '0' && at - first > 1)) return false;
        v.kind = Value::WHOLE;
        for (const char* p = first; p < at; p++) v.number = v.number < 1000000 ? v.number * 10 + (*p - '0') : 1000000;
        if (*from == '-') v.number = -v.number;
        if (at < end && *at == '.') {
            at++, v.kind = Value::OTHER;
            if (!digits()) return false;
        }
        if (at < end && (*at == 'e' || *at == 'E')) {
            at++, v.kind = Value::OTHER;
            if (at < end && (*at == '+' || *at == '-')) at++;
            if (!digits()) return false;
        }
        return true;
    }
    bool word(const char* w) {
        for (; *w; w++, at++)
            if (at >= end || *at != *w) return false;
        return true;
    }
    // level: how deep a list or object that starts here would be
    bool value(Value& v, int level) {
        space();
        if (at >= end) return false;
        v = {};
        if (*at == '"') {
            bool long_ = false;
            if (!text(&v.text, &long_)) return false;
            v.kind = long_ ? Value::OTHER : Value::TEXT;
            return true;
        }
        if (*at == '{' || *at == '[') {
            v.kind = Value::OTHER;
            return *at == '{' ? object(level, nullptr, nullptr, 0) : list(level, [&] { Value skipped; return value(skipped, level + 1); });
        }
        if (*at == 'n') return word("null");
        v.kind = Value::OTHER;
        if (*at == 't') return word("true");
        if (*at == 'f') return word("false");
        return number(v);
    }
    template <class F> bool list(int level, F&& item) {
        if (level > DEPTH || !take('[')) return false;
        if (take(']')) return true;
        do {
            if (!item()) return false;
        } while (take(','));
        return take(']');
    }
    // The values of the named fields go to fields; all others are checked and dropped
    bool object(int level, const wchar_t* const* names, Value* fields, int count) {
        if (level > DEPTH || !take('{')) return false;
        if (take('}')) return true;
        do {
            Str key;
            bool long_ = false;
            Value v;
            if (!text(&key, &long_) || !take(':') || !value(v, level + 1)) return false;
            for (int i = 0; i < count; i++)
                if (!long_ && key == names[i]) fields[i] = std::move(v);
        } while (take(','));
        return take('}');
    }
};

// Calls item(fields) for every object of the list. false: not such a list
template <int N, class F> bool each(const std::string& json, const wchar_t* const (&names)[N], F&& item) {
    Json j{json.data(), json.data() + json.size()};
    bool ok = j.list(1, [&] {
        Value fields[N];
        if (!j.object(2, names, fields, N)) return false;
        item(fields);
        return true;
    });
    j.space();
    return ok && j.at == j.end;
}

// ---------------------------------------------------------------- texts

// Without control and text-direction characters or halves of a pair, one space between words, at most 200
Str clean(const Str& s) {
    Str out;
    bool gap = false;
    for (size_t i = 0; i < s.size() && out.size() < 200; i++) {
        wchar_t c = s[i];
        if (c == L' ' || (c >= 9 && c <= 13) || c == 0x2028 || c == 0x2029) { gap = true; continue; }
        if (c < 32 || (c >= 127 && c < 160) || c == 0x61c || (c >= 0x200b && c <= 0x200f) || (c >= 0x202a && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x2069) || c == 0xfeff)
            continue;
        bool pair = c >= 0xd800 && c < 0xdc00 && i + 1 < s.size() && s[i + 1] >= 0xdc00 && s[i + 1] < 0xe000;
        if (!pair && c >= 0xd800 && c < 0xe000) continue;
        if (gap && !out.empty()) out += L' ';
        gap = false;
        if (out.size() + pair >= 200) break;
        out += c;
        if (pair) out += s[++i];
    }
    return out;
}

Str lower(Str s) {
    for (wchar_t& c : s) if (c >= L'A' && c <= L'Z') c += 32;
    return s;
}

// For the query part of an address: everything but letters, digits and -._~ as %XX of its UTF-8
Str encoded(const Str& s) {
    std::string utf(s.size() * 3, 0);
    utf.resize(WideCharToMultiByte(CP_UTF8, 0, s.data(), int(s.size()), utf.data(), int(utf.size()), nullptr, nullptr));
    Str out;
    for (unsigned char c : utf)
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == '_' || c == '~')
            out += wchar_t(c);
        else
            out += L'%', out += L"0123456789ABCDEF"[c >> 4], out += L"0123456789ABCDEF"[c & 15];
    return out;
}

// ---------------------------------------------------------------- the servers

void add_name(std::vector<Str>& to, const Str& name) {
    Str n = lower(name);
    if (!n.empty() && n.back() == L'.') n.pop_back();
    if (!directory_name(n)) return;
    for (const Str& have : to)
        if (have == n) return;
    to.push_back(n);
}

// Every address of all.api.radio-browser.info, looked up backwards. Blocks, and cannot be stopped half way through one
std::vector<Str> dns_names(const std::atomic<bool>& stopped) {
    std::vector<Str> out;
    if (net_rules.only_this_pc) return out;  // tests ask no name server
    HMODULE ws = LoadLibraryExW(L"ws2_32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!ws) return out;
    auto get = [ws](const char* name) { return reinterpret_cast<void*>(GetProcAddress(ws, name)); };
    auto start = reinterpret_cast<decltype(&::WSAStartup)>(get("WSAStartup"));
    auto stop = reinterpret_cast<decltype(&::WSACleanup)>(get("WSACleanup"));
    auto find = reinterpret_cast<decltype(&::GetAddrInfoW)>(get("GetAddrInfoW"));
    auto free_ = reinterpret_cast<decltype(&::FreeAddrInfoW)>(get("FreeAddrInfoW"));
    auto name_of = reinterpret_cast<decltype(&::GetNameInfoW)>(get("GetNameInfoW"));
    WSADATA data;
    if (start && stop && find && free_ && name_of && !start(MAKEWORD(2, 2), &data)) {
        ADDRINFOW hints = {}, *found = nullptr;
        hints.ai_socktype = SOCK_STREAM;
        if (!find(ALL, nullptr, &hints, &found)) {
            int asked = 0;
            ULONGLONG until = GetTickCount64() + LOOKING;
            for (ADDRINFOW* a = found; a && asked < 8 && out.size() < NAMES && GetTickCount64() < until && !stopped; a = a->ai_next) {
                const unsigned char* ip;
                if (a->ai_family == AF_INET) ip = reinterpret_cast<const unsigned char*>(&reinterpret_cast<sockaddr_in*>(a->ai_addr)->sin_addr);
                else if (a->ai_family == AF_INET6) ip = reinterpret_cast<const unsigned char*>(&reinterpret_cast<sockaddr_in6*>(a->ai_addr)->sin6_addr);
                else continue;
                if (home_ip(ip, a->ai_family == AF_INET ? 4 : 16)) continue;
                asked++;
                wchar_t name[NI_MAXHOST];
                if (!name_of(a->ai_addr, socklen_t(a->ai_addrlen), name, NI_MAXHOST, nullptr, 0, NI_NAMEREQD)) add_name(out, name);
            }
            free_(found);
        }
        stop();
    }
    FreeLibrary(ws);
    return out;
}

std::vector<Str> find_servers(Download& download, const std::atomic<bool>& stopped, Str& why) {
    std::vector<Str> names;
    if (net_rules.only_this_pc && directory_rules.names)
        for (const Str& n : directory_rules.names()) add_name(names, n);
    else
        names = dns_names(stopped);
    // Where the reverse lookups give nothing, ask the directory itself. Without any DNS that fails too, but for a proxy
    if (names.empty() && !stopped) {
        std::string json;
        if (fetch(download, directory_address(ALL) + L"/json/servers", Home::Refuse, MOST, json, why, false)) {
            static const wchar_t* const FIELDS[] = {L"name"};
            std::vector<Str> listed;
            if (each(json, FIELDS, [&](const Value* f) { if (f[0].kind == Value::TEXT && listed.size() < 32) add_name(listed, f[0].text); }))
                names = listed;
        }
    }
    std::vector<Str> out;
    // Which comes first is left to chance, to share the load
    LARGE_INTEGER now = {};
    if (!net_rules.only_this_pc) QueryPerformanceCounter(&now);
    for (size_t i = 0; i < names.size(); i++) out.push_back(directory_address(names[(i + size_t(now.QuadPart)) % names.size()]));
    return out;
}

struct Lock {
    SRWLOCK& l;
    explicit Lock(SRWLOCK& l) : l(l) { AcquireSRWLockExclusive(&l); }
    ~Lock() { ReleaseSRWLockExclusive(&l); }
};

}  // namespace

bool directory_name(const Str& name) {
    size_t suffix = wcslen(SUFFIX);
    Str n = lower(name), address, why;
    return n.size() > suffix && n.size() <= 253 && !n.compare(n.size() - suffix, suffix, SUFFIX) && n[0] != L'.' && n.find(L"..") == Str::npos &&
           n.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-.") == Str::npos && clean_address(L"https://" + n, address, why);
}

Str directory_address(const Str& name) {
    if (net_rules.only_this_pc && directory_rules.address) return directory_rules.address(name);
    return L"https://" + name;
}

bool parse_stations(const std::string& json, std::vector<Station>& out, Str& why) {
    out.clear();
    why.clear();
    enum { NAME, RESOLVED, URL, COUNTRY, CODEC, BITRATE, HLS, OK };
    static const wchar_t* const FIELDS[] = {L"name", L"url_resolved", L"url", L"countrycode", L"codec", L"bitrate", L"hls", L"lastcheckok"};
    std::vector<Station> found;
    bool ok = json.size() <= MOST && each(json, FIELDS, [&](const Value* f) {
        if (found.size() >= RESULTS) return;
        // broken, or HLS
        if (f[HLS].kind != Value::NONE && !(f[HLS].kind == Value::WHOLE && !f[HLS].number)) return;
        if (f[OK].kind != Value::NONE && !(f[OK].kind == Value::WHOLE && f[OK].number == 1)) return;
        Station s;
        if (f[NAME].kind == Value::TEXT) s.name = clean(f[NAME].text);
        if (s.name.empty()) return;
        Str codec = f[CODEC].kind == Value::TEXT ? lower(f[CODEC].text) : Str();
        for (const wchar_t* known : {L"MP3", L"AAC", L"AAC+", L"OGG", L"OPUS", L"VORBIS"})
            if (codec == lower(known)) s.format = known;
        if (s.format.empty()) return;
        const Value& address = f[RESOLVED].kind == Value::NONE || (f[RESOLVED].kind == Value::TEXT && f[RESOLVED].text.empty()) ? f[URL] : f[RESOLVED];
        Str start = lower(address.text.substr(0, 8)), unused;
        // clean_address would add http:// to anything without one
        if (address.kind != Value::TEXT || (start.compare(0, 7, L"http://") && start != L"https://") ||
            !clean_address(address.text, s.address, unused))
            return;
        const Str& country = f[COUNTRY].text;
        if (country.size() == 2 && country[0] >= L'A' && country[0] <= L'Z' && country[1] >= L'A' && country[1] <= L'Z') s.country = country;
        if (f[BITRATE].kind == Value::WHOLE && f[BITRATE].number > 0 && f[BITRATE].number <= 10000) s.kbps = int(f[BITRATE].number);
        found.push_back(std::move(s));
    });
    if (!ok) why = L"The station directory sent an answer Wasabi cannot read";
    else out = std::move(found);
    return ok;
}

// ---------------------------------------------------------------- the searches

struct Directory::Job {
    Download download;
    std::atomic<bool> stopped{false};
    bool taken = false;  // the thread has it, or needs not: under the lock
    Str query;
    void stop() {
        stopped = true;
        download.cancel();
    }
};

struct Directory::Shared {
    SRWLOCK lock = SRWLOCK_INIT;
    std::atomic<int> refs{1};          // the owner's, and one for the thread
    HWND window;
    Str server;                        // tests: the only server
    std::shared_ptr<Job> job;          // the newest search; the only one that is wanted
    bool working = false;              // there is a thread
    // A new search does not stop the finding of servers, only the end does
    Download finder;
    std::atomic<bool> gone{false};
    std::vector<Str> servers;          // found by an earlier search
    std::vector<Station> stations;     // the answer, until take()
    Str why;
    bool ready = false;
    void release() {
        if (!--refs) delete this;
    }
    // Keeps the answer of a search, unless it is no longer wanted
    void finish(const std::shared_ptr<Job>& done, std::vector<Station>& list, const Str& problem) {
        Lock hold(lock);
        if (job != done) return;
        stations = std::move(list);
        why = problem;
        ready = true;
        PostMessageW(window, WM_STATIONS, 0, 0);
    }
    // The newest search that waits; null: none, and the thread is to end. Under the lock
    std::shared_ptr<Job> waiting() {
        if (job && !job->taken) return job;
        working = false;
        return nullptr;
    }
    void run() {
        for (;;) {
            std::vector<Str> ask;
            Str problem;
            {
                Lock hold(lock);
                if (!waiting()) return;
                ask = servers;
            }
            if (ask.empty())
                ask = server.empty() ? find_servers(finder, gone, problem) : std::vector<Str>{server};
            std::shared_ptr<Job> mine;  // the newest by now
            {
                Lock hold(lock);
                servers = ask;
                mine = waiting();
                if (!mine) return;
                mine->taken = true;
            }
            if (ask.empty() && problem.empty()) problem = L"Could not find the station directory";
            std::vector<Station> list;
            bool answered = false;
            for (size_t i = 0; i < ask.size() && i < TRIES && !answered && !mine->stopped; i++) {
                std::string json;
                answered = fetch(mine->download, ask[i] + mine->query, Home::Refuse, MOST, json, problem, false) &&
                           parse_stations(json, list, problem);
                if (answered) {  // that one first next time
                    problem.clear();
                    Str good = ask[i];
                    ask.erase(ask.begin() + i);
                    ask.insert(ask.begin(), good);
                }
            }
            {
                Lock hold(lock);
                if (answered) servers = ask;
                else if (!mine->stopped) servers.clear();  // none answered: look them up again
            }
            finish(mine, list, problem);
        }
    }
    static DWORD WINAPI thread(void* given) {
        Shared* shared = static_cast<Shared*>(given);
        shared->run();
        shared->release();
        running--;
        return 0;
    }
};

Directory::Directory(void* window, const Str& server) : me(new Shared) {
    me->window = static_cast<HWND>(window);
    if (net_rules.only_this_pc) me->server = server;
}

Directory::~Directory() {
    {
        Lock hold(me->lock);
        me->gone = true;
        me->finder.cancel();
        if (me->job) me->job->stop();
        me->job.reset();
    }
    me->release();
}

void Directory::search(const Str& text, bool genre) {
    auto job = std::make_shared<Job>();
    size_t size = text.size() < TYPED * 2 ? text.size() : TYPED * 2;
    Str typed = clean(text.substr(0, size));
    if (typed.size() > TYPED) typed.resize(TYPED - (typed[TYPED - 1] >= 0xd800 && typed[TYPED - 1] < 0xdc00));
    // The directory keeps its tags in lower case, and may tell the cases apart
    if (genre) CharLowerBuffW(typed.data(), DWORD(typed.size()));
    job->query = Str(L"/json/stations/search?") + (genre ? L"tag=" : L"name=") + encoded(typed) +
                 L"&limit=100&hidebroken=true&order=clickcount&reverse=true";
    std::vector<Station> none;
    Str problem;
    {
        Lock hold(me->lock);
        if (me->job) me->job->stop();
        me->job = job;
        me->ready = false;
        if (typed.empty()) {
            job->taken = true;
            problem = L"Type a name or a genre to search for";
        } else if (!me->working) {
            me->working = true;
            me->refs++;
            running++;
            HANDLE thread = CreateThread(nullptr, 0, Shared::thread, me, 0, nullptr);
            if (thread)
                CloseHandle(thread);
            else {
                me->working = false;
                me->refs--;
                running--;
                job->taken = true;
                problem = L"Windows could not start the search";
            }
        }
    }
    if (!problem.empty()) me->finish(job, none, problem);
}

bool Directory::take(std::vector<Station>& out, Str& why) {
    Lock hold(me->lock);
    if (!me->ready) return false;
    me->ready = false;
    out = std::move(me->stations);
    me->stations.clear();
    why = me->why;
    return true;
}

int directory_running() { return running; }
