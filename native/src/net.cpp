// One safe, cancellable way to read from a web address.
// WinHTTP runs in asynchronous mode. cancel() only raises an event: the thread inside open() or read() waits for that
// event beside the answer, and it alone closes handles and sockets, so there is nothing to race for. What a WinHTTP
// callback or a name lookup may still touch afterwards is counted, and freed by whoever lets go of it last.
#include "net.h"
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <winhttp.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include <atomic>

namespace {

constexpr size_t LONGEST = 2000;       // characters of an address
constexpr int HEADERS = 32 * 1024;     // bytes of headers
constexpr int REDIRECTS = 5;
constexpr const wchar_t* AGENT = L"Wasabi/2.0.0";  // the version of app.rc; net_test compares them

// ---------------------------------------------------------------- loaded at first use

#define WEB(F) F(WinHttpOpen) F(WinHttpConnect) F(WinHttpOpenRequest) F(WinHttpSetOption) F(WinHttpQueryOption) \
    F(WinHttpSetStatusCallback) F(WinHttpSetTimeouts) F(WinHttpSendRequest) F(WinHttpReceiveResponse) F(WinHttpQueryHeaders) \
    F(WinHttpQueryDataAvailable) F(WinHttpReadData) F(WinHttpCloseHandle) F(WinHttpGetIEProxyConfigForCurrentUser)
#define SOCKETS(F) F(WSAStartup) F(WSAGetLastError) F(GetAddrInfoExW) F(FreeAddrInfoExW) \
    F(socket) F(connect) F(send) F(recv) F(closesocket) F(WSAEventSelect) F(WSAEnumNetworkEvents) F(InetPtonW) F(WSAIoctl)

#define MEMBER(name) decltype(&::name) name;
struct Web {
    WEB(MEMBER) SOCKETS(MEMBER)
    INT(WSAAPI* GetAddrInfoExCancel)(LPHANDLE);  // missing from the compiler's headers
} web;
#undef MEMBER

std::atomic<bool> leaving{false};  // the process is ending: callbacks do nothing more

BOOL CALLBACK load(PINIT_ONCE, void* ready, void**) {
    HMODULE http = LoadLibraryExW(L"winhttp.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE ws = LoadLibraryExW(L"ws2_32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    bool ok = http && ws;
    auto get = [&ok](HMODULE from, const char* name, auto& to) {
        to = from ? reinterpret_cast<std::remove_reference_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(from, name))) : nullptr;
        ok = ok && to;
    };
#define GET_HTTP(name) get(http, #name, web.name);
#define GET_WS(name) get(ws, #name, web.name);
    WEB(GET_HTTP)
    SOCKETS(GET_WS)
    GET_WS(GetAddrInfoExCancel)
#undef GET_HTTP
#undef GET_WS
    WSADATA data;
    ok = ok && web.WSAStartup(MAKEWORD(2, 2), &data) == 0;  // for as long as the program runs
    atexit([] { leaving = true; });
    *static_cast<bool*>(ready) = ok;
    return TRUE;
}

bool loaded() {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    static bool ready = false;
    InitOnceExecuteOnce(&once, load, &ready, nullptr);
    return ready;
}

// ---------------------------------------------------------------- the tests' gate
// The last stop before a connection, using nothing of the address checks, so that a test with one of those broken
// still cannot reach anything but this PC.

[[noreturn]] void shut() {
    static const char text[] = "only_this_pc: about to connect to something that is not 127.0.0.1; ending the process\n";
    DWORD written;
    WriteFile(GetStdHandle(STD_OUTPUT_HANDLE), text, sizeof text - 1, &written, nullptr);
    TerminateProcess(GetCurrentProcess(), 97);
    abort();
}

// ---------------------------------------------------------------- addresses

struct Url {
    bool secure = false;
    Str host;  // lower case; an IPv6 address without its brackets; a numeric IPv4 address as a.b.c.d
    int port = 80;
    bool explicit_port = false;
    Str path = L"/";  // with the query, encoded
    Str authority() const {
        Str out = host.find(L':') == Str::npos ? host : L"[" + host + L"]";
        return explicit_port ? out + L":" + std::to_wstring(port) : out;
    }
    Str origin() const { return (secure ? L"https://" : L"http://") + authority(); }
    Str shown() const { return host.size() > 80 ? host.substr(0, 80) + L"..." : host; }  // all a message may say
};

Str lower(Str s) {
    for (wchar_t& c : s) if (c >= L'A' && c <= L'Z') c += 32;
    return s;
}
int hex_digit(wchar_t c) {
    return c >= L'0' && c <= L'9' ? c - L'0' : c >= L'a' && c <= L'f' ? c - L'a' + 10 : -1;
}

// The old spellings of an IPv4 address (2130706433, 0x7f.1, 0177.0.0.1, 127.1) as a.b.c.d, so that what is checked and
// what is connected to cannot differ. 0: a name. 1: rewritten. -1: numbers that are no address.
int numeric_host(Str& host) {
    Str h = host;
    if (!h.empty() && h.back() == L'.') h.pop_back();
    unsigned long long part[4];
    int parts = 0;
    bool last_is_number = false, bad = false;
    for (size_t at = 0;;) {
        size_t dot = h.find(L'.', at);
        Str s = h.substr(at, dot == Str::npos ? Str::npos : dot - at);
        unsigned long long value = 0;
        int base = 10;
        size_t i = 0;
        if (s.size() > 1 && s[0] == L'0' && s[1] == L'x') base = 16, i = 2;
        else if (s.size() > 1 && s[0] == L'0') base = 8, i = 1;
        bool number = !s.empty();
        for (; i < s.size() && number; i++) {
            int d = hex_digit(s[i]);
            if (d < 0 || d >= (base == 16 ? 16 : 10)) number = false;
            else {
                if (d >= base) bad = true;  // 09
                value = value * base + d;
                if (value > 0xffffffffull) value = 0xffffffffull, bad = true;
            }
        }
        last_is_number = number;
        if (!number || parts == 4) bad = true;
        else part[parts++] = value;
        if (dot == Str::npos) break;
        at = dot + 1;
    }
    if (!last_is_number) return 0;
    if (bad) return -1;
    unsigned long long address = part[parts - 1];
    if (address >= 1ull << 8 * (5 - parts)) return -1;
    for (int i = 0; i < parts - 1; i++) {
        if (part[i] > 255) return -1;
        address |= part[i] << (24 - 8 * i);
    }
    host.clear();
    for (int i = 24; i >= 0; i -= 8) host += std::to_wstring(address >> i & 255) + (i ? L"." : L"");
    return 1;
}

bool parse(const Str& typed, Url& url, Str& why) {
    url = {};
    size_t from = typed.find_first_not_of(L" \t\r\n");
    Str s = from == Str::npos ? L"" : typed.substr(from, typed.find_last_not_of(L" \t\r\n") - from + 1);
    auto no = [&why](const wchar_t* text) { why = text; return false; };
    if (s.empty()) return no(L"That is not a web address");
    if (s.size() > LONGEST) return no(L"That address is too long");
    for (wchar_t c : s) if (c < 32 || c == 127) return no(L"That is not a web address");
    Str start = lower(s.substr(0, 8));
    size_t at;
    if (!start.compare(0, 7, L"http://")) at = 7;
    else if (start == L"https://") at = 8, url.secure = true;
    else return no(L"Only http and https addresses work");
    url.port = url.secure ? 443 : 80;

    size_t end = s.find_first_of(L"/?#", at);
    if (end == Str::npos) end = s.size();
    Str authority = lower(s.substr(at, end - at));
    if (authority.find(L'@') != Str::npos) return no(L"Addresses with a user name or password are not supported");
    Str port;
    bool has_port = false;
    if (!authority.empty() && authority[0] == L'[') {
        size_t close = authority.find(L']');
        if (close == Str::npos) return no(L"That is not a web address");
        url.host = authority.substr(1, close - 1);
        if (url.host.find(L':') == Str::npos || url.host.find_first_not_of(L"0123456789abcdef:.") != Str::npos)
            return no(L"That is not a web address");
        Str rest = authority.substr(close + 1);
        if (!rest.empty()) {
            if (rest[0] != L':') return no(L"That is not a web address");
            port = rest.substr(1), has_port = true;
        }
    } else {
        size_t colon = authority.find(L':');
        url.host = authority.substr(0, colon);
        if (colon != Str::npos) port = authority.substr(colon + 1), has_port = true;
        if (url.host.empty() || url.host.size() > 253 || url.host[0] == L'.' || url.host.find(L"..") != Str::npos ||
            url.host.find_first_not_of(L"abcdefghijklmnopqrstuvwxyz0123456789-._") != Str::npos)
            return no(L"That is not a web address");
        if (numeric_host(url.host) < 0) return no(L"That is not a web address");
    }
    if (has_port) {
        if (port.empty() || port.size() > 5 || port.find_first_not_of(L"0123456789") != Str::npos) return no(L"That is not a web address");
        url.port = int(wcstol(port.c_str(), nullptr, 10)), url.explicit_port = true;
        if (url.port < 1 || url.port > 65535) return no(L"That is not a web address");
    }

    Str rest = s.substr(end, s.find(L'#', end) == Str::npos ? Str::npos : s.find(L'#', end) - end);
    url.path.clear();
    for (size_t i = 0; i < rest.size(); i++) {
        unsigned c = rest[i];
        if (c > 32 && c < 127 && !wcschr(L"\"<>\\^`{|}", wchar_t(c))) { url.path += wchar_t(c); continue; }
        int count = c >= 0xd800 && c < 0xdc00 && i + 1 < rest.size() && rest[i + 1] >= 0xdc00 && rest[i + 1] < 0xe000 ? 2 : 1;
        char utf[8];
        int n = WideCharToMultiByte(CP_UTF8, 0, rest.data() + i, count, utf, 8, nullptr, nullptr);
        for (int k = 0; k < n; k++) {
            url.path += L'%';
            url.path += L"0123456789ABCDEF"[static_cast<unsigned char>(utf[k]) >> 4];
            url.path += L"0123456789ABCDEF"[utf[k] & 15];
        }
        i += count - 1;
    }
    if ((url.origin() + url.path).size() > LONGEST) return no(L"That address is too long");
    return true;
}

Str written(const Url& url) { return url.origin() + url.path; }

// Where a redirect leads. Only http and https come out: never a file, a server path or a device.
bool follow(const Url& from, const Str& to, Url& next, Str& why) {
    Str full;
    size_t colon = to.find(L':'), slash = to.find_first_of(L"/?#");
    if (to.empty() || to[0] == L'\\') return false;
    if (colon != Str::npos && (slash == Str::npos || colon < slash)) full = to;  // has a scheme of its own
    else if (to.size() > 1 && to[0] == L'/' && to[1] == L'/') full = (from.secure ? L"https:" : L"http:") + to;
    else if (to[0] == L'/') full = from.origin() + to;
    else {
        Str folder = from.path.substr(0, from.path.find(L'?'));
        if (to[0] != L'?') folder.resize(folder.rfind(L'/') + 1);
        full = from.origin() + (folder.empty() ? L"/" : folder) + to;
    }
    if (!parse(full, next, why)) return false;
    if (next.path.empty() || next.path[0] != L'/') next.path.insert(0, L"/");
    return true;
}

// ---------------------------------------------------------------- texts from the network

// Bytes as text: UTF-8, else the Windows code page
Str text_of(const std::string& bytes) {
    if (bytes.empty()) return L"";
    Str out(bytes.size(), 0);
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, bytes.data(), int(bytes.size()), out.data(), int(out.size()));
    if (!n) n = MultiByteToWideChar(CP_ACP, 0, bytes.data(), int(bytes.size()), out.data(), int(out.size()));
    out.resize(n);
    return out;
}

Str clean_name(const Str& s) {  // without control and text-direction characters
    Str out;
    for (wchar_t c : s) {
        if (c < 32 || (c >= 127 && c < 160) || c == 0x61c || (c >= 0x200b && c <= 0x200f) || (c >= 0x2028 && c <= 0x202e) ||
            (c >= 0x2060 && c <= 0x2069) || c == 0xfeff)
            continue;
        out += c;
        if (out.size() == 200) break;
    }
    if (!out.empty() && out.back() >= 0xd800 && out.back() < 0xdc00) out.pop_back();
    return out;
}

// Digits at the start, at most `most`; -1: none, or more
long long number(const Str& s, long long most) {
    size_t i = s.find_first_not_of(L' ');
    long long value = -1;
    for (; i < s.size() && s[i] >= L'0' && s[i] <= L'9'; i++) {
        value = (value < 0 ? 0 : value * 10) + (s[i] - L'0');
        if (value > most) return -1;
    }
    return value;
}

// ---------------------------------------------------------------- what may outlive a Download

std::atomic<int> requests{0};

struct State {  // one WinHTTP request
    std::atomic<int> refs{1};  // the owner's; one more while WinHTTP can call back
    HANDLE done = CreateEventW(nullptr, FALSE, FALSE, nullptr);  // the one operation that is running has finished
    HANDLE sent = CreateEventW(nullptr, TRUE, FALSE, nullptr);   // connected, and the request is on its way; or failed
    DWORD error = 0, got = 0;
    HINTERNET connect = nullptr, request = nullptr;
    char buffer[16384];  // WinHTTP writes here, never into the caller's memory, which may be gone after a cancel
    State() { requests++; }
    void release() {
        if (--refs) return;
        CloseHandle(done);
        CloseHandle(sent);
        delete this;
        requests--;
    }
};

void CALLBACK told(HINTERNET, DWORD_PTR context, DWORD status, void* info, DWORD size) {
    // WinHTTP says which address it is about to connect to, also when it looked a name up itself
    if (status == WINHTTP_CALLBACK_STATUS_CONNECTING_TO_SERVER) return net_gate(static_cast<const wchar_t*>(info));
    if (!context || leaving) return;
    State* state = reinterpret_cast<State*>(context);
    switch (status) {
    // SENDREQUEST_COMPLETE only comes with the first bytes of the answer, so it cannot tell that the server was reached
    case WINHTTP_CALLBACK_STATUS_REQUEST_SENT: SetEvent(state->sent); return;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: break;
    case WINHTTP_CALLBACK_STATUS_DATA_AVAILABLE: state->got = *static_cast<DWORD*>(info); break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: state->got = size; break;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: state->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError; break;
    case WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING: state->release(); return;
    default: return;
    }
    SetEvent(state->sent);
    SetEvent(state->done);
}

void drop(State*& state) {  // never waits
    if (!state) return;
    if (!leaving) {
        if (state->request) web.WinHttpCloseHandle(state->request);
        if (state->connect) web.WinHttpCloseHandle(state->connect);
    }
    state->release();
    state = nullptr;
}

// One WinHTTP session for each proxy setting (nearly always one), kept until the program ends: a session for every
// request piles up handles, as WinHTTP lets go of each one late. null: could not be opened
HINTERNET session_for(const Str& proxy, const Str& bypass) {
    struct Kept { Str key; HINTERNET session; };
    static std::vector<Kept>* kept = new std::vector<Kept>;  // never destroyed: threads may still be here at exit
    static SRWLOCK lock = SRWLOCK_INIT;
    Str key = proxy + L"\n" + bypass;
    AcquireSRWLockExclusive(&lock);
    HINTERNET session = nullptr;
    for (const Kept& k : *kept)
        if (k.key == key) session = k.session;
    if (!session) {
        session = web.WinHttpOpen(AGENT, proxy.empty() ? WINHTTP_ACCESS_TYPE_NO_PROXY : WINHTTP_ACCESS_TYPE_NAMED_PROXY,
                                  proxy.empty() ? nullptr : proxy.c_str(), bypass.empty() ? nullptr : bypass.c_str(), WINHTTP_FLAG_ASYNC);
        if (session) {
            web.WinHttpSetStatusCallback(session, told, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_HANDLES |
                                         WINHTTP_CALLBACK_FLAG_SEND_REQUEST | WINHTTP_CALLBACK_FLAG_CONNECT_TO_SERVER, 0);
            kept->push_back({key, session});
        }
    }
    ReleaseSRWLockExclusive(&lock);
    return session;
}

struct Lookup {  // one name lookup; freed by the caller and the lookup, whichever is last
    OVERLAPPED overlapped = {};
    ADDRINFOEXW hints = {}, *result = nullptr;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr), handle = nullptr;
    DWORD error = 0;
    Str name;
    std::atomic<int> refs{2};
    void release() {
        if (--refs) return;
        if (result) web.FreeAddrInfoExW(result);
        CloseHandle(done);
        delete this;
    }
};

void CALLBACK found(DWORD error, DWORD, LPWSAOVERLAPPED overlapped) {
    Lookup* lookup = CONTAINING_RECORD(overlapped, Lookup, overlapped);
    lookup->error = error;
    SetEvent(lookup->done);
    lookup->release();
}

int port_of(const sockaddr_storage& a) {
    unsigned short p = a.ss_family == AF_INET ? reinterpret_cast<const sockaddr_in&>(a).sin_port
                                              : reinterpret_cast<const sockaddr_in6&>(a).sin6_port;
    return static_cast<unsigned short>(p << 8 | p >> 8);
}
const unsigned char* bytes_of(const sockaddr_storage& a) {
    return a.ss_family == AF_INET ? reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in&>(a).sin_addr)
                                  : reinterpret_cast<const unsigned char*>(&reinterpret_cast<const sockaddr_in6&>(a).sin6_addr);
}
// An address as WinHTTP takes it
Str numeric(const sockaddr_storage& a) {
    const unsigned char* ip = bytes_of(a);
    wchar_t text[48];
    if (a.ss_family == AF_INET) swprintf(text, 48, L"%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
    else
        swprintf(text, 48, L"[%x:%x:%x:%x:%x:%x:%x:%x]", ip[0] << 8 | ip[1], ip[2] << 8 | ip[3], ip[4] << 8 | ip[5], ip[6] << 8 | ip[7],
                 ip[8] << 8 | ip[9], ip[10] << 8 | ip[11], ip[12] << 8 | ip[13], ip[14] << 8 | ip[15]);
    return text;
}

// Devices at home often have public IPv6 addresses. They share their first 64 bits with one of this PC's own.
bool own_prefix(const unsigned char* ip) {
    if (net_rules.only_this_pc && net_rules.own_ip && !memcmp(ip, net_rules.own_ip, 8)) return true;
    if (!loaded()) return true;
    SOCKET s = web.socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    // Without IPv6 on this PC there is nothing to be at home with. Any other failure: cannot tell, so refuse
    if (s == INVALID_SOCKET) return web.WSAGetLastError() != WSAEAFNOSUPPORT;
    std::vector<ULONGLONG> room(2048);
    DWORD size = 0;
    int failed = web.WSAIoctl(s, SIO_ADDRESS_LIST_QUERY, nullptr, 0, room.data(), DWORD(room.size() * 8), &size, nullptr, nullptr);
    web.closesocket(s);
    if (failed) return true;  // cannot tell: refuse
    const SOCKET_ADDRESS_LIST* list = reinterpret_cast<const SOCKET_ADDRESS_LIST*>(room.data());
    for (int i = 0; i < list->iAddressCount; i++) {
        const sockaddr* own = list->Address[i].lpSockaddr;
        if (own->sa_family == AF_INET6 && !memcmp(&reinterpret_cast<const sockaddr_in6*>(own)->sin6_addr, ip, 8)) return true;
    }
    return false;
}

bool in_home(const sockaddr_storage& a, int port) {
    if (a.ss_family != AF_INET && a.ss_family != AF_INET6) return true;  // unknown: refuse
    const unsigned char* ip = bytes_of(a);
    if (a.ss_family == AF_INET && net_rules.only_this_pc && net_rules.outside && port == net_rules.outside && !memcmp(ip, "\x7f\0\0\1", 4)) return false;
    return home_ip(ip, a.ss_family == AF_INET ? 4 : 16);
}
bool localhost(Str host) {
    if (!host.empty() && host.back() == L'.') host.pop_back();
    return host == L"localhost" || (host.size() > 10 && !host.compare(host.size() - 10, 10, L".localhost"));
}

// Only the proxy typed into Windows' settings by hand. Automatic setup (a PAC script, "detect automatically") is not
// used: it would make Wasabi contact more than the station. Where only that leads out, stations cannot be reached.
void system_proxy(Str& proxy, Str& bypass) {
    if (net_rules.only_this_pc) {  // tests do not depend on this PC's settings
        proxy = net_rules.proxy;
        return;
    }
    WINHTTP_CURRENT_USER_IE_PROXY_CONFIG config = {};
    if (!web.WinHttpGetIEProxyConfigForCurrentUser(&config)) return;
    if (config.lpszProxy) proxy = config.lpszProxy;
    if (config.lpszProxyBypass) bypass = config.lpszProxyBypass;
    for (wchar_t* text : {config.lpszAutoConfigUrl, config.lpszProxy, config.lpszProxyBypass})
        if (text) GlobalFree(text);
}

}  // namespace

// ---------------------------------------------------------------- one request

struct Download::Impl {
    Download* self;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // cancel(): stays set
    State* state = nullptr;                   // the WinHTTP way
    SOCKET sock = INVALID_SOCKET;             // the old-server way
    HANDLE sock_event = nullptr;
    std::string early;                        // sound that arrived with its headers
    long long length = -1, had = 0;           // of the content; length -1: not said
    bool ended = false;
    ULONGLONG limit = ~0ull;                  // while in open(): when all of it must be over
    bool late = false, overdue = false;       // a wait ran out of time; it was open()'s
    std::vector<sockaddr_storage> found_at;   // what the lookup of the station gave

    enum { FAILED, DONE, ELSEWHERE };

    explicit Impl(Download* d) : self(d) {}
    ~Impl() {
        close();
        CloseHandle(stop);
    }
    void close() {
        drop(state);
        if (sock != INVALID_SOCKET) web.closesocket(sock), sock = INVALID_SOCKET;
        if (sock_event) CloseHandle(sock_event), sock_event = nullptr;
        early.clear();
        length = -1, had = 0, ended = false;
    }
    bool cancelled() const { return WaitForSingleObject(stop, 0) == WAIT_OBJECT_0; }
    void step(NetStep s) { if (net_rules.step) net_rules.step(*self, s); }
    // 1: it happened. 0: cancelled. -1: too late
    int await(HANDLE what, ULONGLONG until) {
        HANDLE both[2] = {stop, what};  // cancel wins
        bool all = limit < until;
        if (all) until = limit;
        ULONGLONG now = GetTickCount64();
        DWORD r = WaitForMultipleObjects(2, both, FALSE, until > now ? DWORD(until - now) : 0);
        if (r == WAIT_OBJECT_0 + 1) return 1;
        if (r == WAIT_OBJECT_0) return 0;
        late = true;
        overdue = overdue || all;
        return -1;
    }

    bool find(const Str& host, int port, std::vector<sockaddr_storage>& out, Str& why) {
        Lookup* lookup = new Lookup;
        lookup->name = net_rules.only_this_pc && !net_rules.alias.empty() && host == net_rules.alias ? Str(L"127.0.0.1") : host;
        lookup->hints.ai_family = AF_UNSPEC;
        lookup->hints.ai_socktype = SOCK_STREAM;
        if (net_rules.only_this_pc) lookup->hints.ai_flags = AI_NUMERICHOST;  // tests ask no name server
        int r = web.GetAddrInfoExW(lookup->name.c_str(), std::to_wstring(port).c_str(), NS_ALL, nullptr, &lookup->hints,
                                   &lookup->result, nullptr, &lookup->overlapped, found, &lookup->handle);
        if (r != WSA_IO_PENDING) {  // finished at once: found() is not called
            lookup->error = r;
            SetEvent(lookup->done);
            lookup->release();
        }
        step(NetStep::Finding);
        int waited = await(lookup->done, GetTickCount64() + net_rules.find);
        if (waited != 1 && r == WSA_IO_PENDING) web.GetAddrInfoExCancel(&lookup->handle);
        out.clear();
        if (waited == 1 && !lookup->error)
            for (ADDRINFOEXW* a = lookup->result; a && out.size() < 32; a = a->ai_next) {
                if (a->ai_addrlen > sizeof(sockaddr_storage)) continue;
                sockaddr_storage s = {};
                memcpy(&s, a->ai_addr, a->ai_addrlen);
                out.push_back(s);
            }
        lookup->release();
        if (out.empty()) why = waited ? L"Could not find the server " + Url{false, host}.shown() : Str(L"Stopped");
        return !out.empty();
    }

    // The text of one header; empty: missing, or longer than an address may be
    Str header(DWORD which, const wchar_t* name, bool* too_long = nullptr) {
        wchar_t text[LONGEST + 1];
        DWORD size = sizeof text;
        if (web.WinHttpQueryHeaders(state->request, which, name, text, &size, WINHTTP_NO_HEADER_INDEX))
            return Str(text, size / sizeof(wchar_t));
        if (too_long) *too_long = GetLastError() == ERROR_INSUFFICIENT_BUFFER;
        return L"";
    }
    // WinHTTP reads a header's bytes in the Windows code page; back to bytes, to read them as UTF-8
    static Str name_of(const Str& wide) {
        std::string bytes(wide.size() * 4, 0);
        bytes.resize(WideCharToMultiByte(CP_ACP, 0, wide.data(), int(wide.size()), bytes.data(), int(bytes.size()), nullptr, nullptr));
        return clean_name(text_of(bytes));
    }
    static Str type_of(const Str& value) {
        Str type = value.substr(0, value.find(L';'));
        while (!type.empty() && type.back() == L' ') type.pop_back();
        return lower(clean_name(type));
    }
    static bool refused(int status, const Url& url, Str& why) {
        if (status >= 200 && status < 300) return false;
        if (status == 401) why = L"This station asks for a password";
        else if (status == 407) why = L"The proxy server asks for a password";
        else if (status == 404) why = url.shown() + L" has nothing at that address (error 404)";
        else why = url.shown() + L" refused the request (error " + std::to_wstring(status) + L")";
        return true;
    }
    static bool meta(const Str& value, bool radio, Reply& reply) {
        if (!radio || value.empty()) return true;
        long long every = number(value, 1000000);
        reply.meta_every = every > 0 ? int(every) : 0;
        return every >= 0;
    }

    int one(const Url& url, Home home, bool radio, Reply& reply, Url& next, Str& why) {
        close();
        reply = {};
        auto at_home = [&] {
            reply.home = true;
            why = url.shown() + L" is in your home network, so Wasabi did not connect";
            return int(FAILED);
        };
        if (home == Home::Refuse && localhost(url.host)) return at_home();
        if (!find(url.host, url.port, found_at, why)) return FAILED;
        bool inside = localhost(url.host);
        for (const sockaddr_storage& a : found_at) inside = inside || in_home(a, url.port);
        if (inside && home == Home::Refuse) return at_home();

        Str proxy, bypass;
        if (!inside) system_proxy(proxy, bypass);  // the home network is always reached directly
        // Plain http goes to the address that was just checked, so that no second lookup can lead elsewhere. https needs the
        // name, for the certificate; a proxy looks names up itself
        std::vector<Str> targets;
        bool pinned = !url.secure && !inside && proxy.empty();
        if (pinned)
            for (const sockaddr_storage& a : found_at) targets.push_back(numeric(a));
        else
            targets.push_back(url.host.find(L':') == Str::npos ? url.host : L"[" + url.host + L"]");

        DWORD error = 0;
        for (size_t i = 0; i < targets.size(); i++) {
            drop(state);
            state = new State;
            error = send(url, targets[i], pinned, radio, proxy, bypass);
            if (error) break;
            step(NetStep::Connecting);
            int waited = await(state->sent, GetTickCount64() + net_rules.connect);
            if (waited == 0) return why = L"Stopped", FAILED;
            if (waited == 1 && state->error != ERROR_WINHTTP_CANNOT_CONNECT && state->error != ERROR_WINHTTP_TIMEOUT) break;
            if (i + 1 < targets.size() && !overdue) continue;  // the server has another address
            if (waited != 1) return why = L"Could not connect to " + url.shown(), FAILED;
        }
        if (!error) {
            ULONGLONG until = GetTickCount64() + net_rules.answer;
            step(NetStep::Answer);
            auto finished = [&] {  // the running operation; false: why is set
                int result = await(state->done, until);
                if (result != 1) why = result ? url.shown() + L" did not answer" : Str(L"Stopped");
                error = state->error;
                return result == 1;
            };
            if (!finished()) return FAILED;
            if (!error) {
                error = web.WinHttpReceiveResponse(state->request, nullptr) ? 0 : GetLastError();
                if (!error && !finished()) return FAILED;
            }
        }
        if (error) {
            if (error == ERROR_WINHTTP_INVALID_SERVER_RESPONSE && radio && !url.secure && proxy.empty())
                return old_server(url, reply, why);
            if (error == ERROR_WINHTTP_SECURE_FAILURE || error == ERROR_WINHTTP_CLIENT_AUTH_CERT_NEEDED) why = L"The secure connection to " + url.shown() + L" could not be checked, so Wasabi did not use it";
            else if (error == ERROR_WINHTTP_CANNOT_CONNECT || error == ERROR_WINHTTP_TIMEOUT || error == ERROR_WINHTTP_NAME_NOT_RESOLVED)
                why = L"Could not connect to " + url.shown();
            else why = url.shown() + L" sent an answer Wasabi cannot use";
            return FAILED;
        }

        // The name could lead somewhere else the second time it is looked up, so what was connected to is checked too
        if (home == Home::Refuse) {
            WINHTTP_CONNECTION_INFO info = {};
            info.cbSize = sizeof info;
            DWORD size = sizeof info;
            if (!web.WinHttpQueryOption(state->request, WINHTTP_OPTION_CONNECTION_INFO, &info, &size))
                return why = L"Could not check where " + url.shown() + L" is", FAILED;
            if (in_home(info.RemoteAddress, port_of(info.RemoteAddress)) && !is_proxy(info.RemoteAddress, proxy)) return at_home();
            if (cancelled()) return why = L"Stopped", FAILED;
        }

        DWORD status = 0, size = sizeof status;
        web.WinHttpQueryHeaders(state->request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &size, nullptr);
        reply.status = int(status);
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            bool too_long = false;
            Str to = header(WINHTTP_QUERY_LOCATION, nullptr, &too_long);
            Str unused;
            if (!too_long && follow(url, to, next, unused)) return ELSEWHERE;
            return why = url.shown() + L" redirects to an address Wasabi will not open", FAILED;
        }
        if (refused(int(status), url, why)) return FAILED;
        reply.type = type_of(header(WINHTTP_QUERY_CONTENT_TYPE, nullptr));
        if (header(WINHTTP_QUERY_TRANSFER_ENCODING, nullptr).empty())
            reply.length = length = number(header(WINHTTP_QUERY_CONTENT_LENGTH, nullptr), 1ll << 50);
        reply.name = name_of(header(WINHTTP_QUERY_CUSTOM, L"icy-name"));
        long long kbps = number(header(WINHTTP_QUERY_CUSTOM, L"icy-br"), 10000);
        reply.kbps = kbps > 0 ? int(kbps) : 0;
        if (!meta(header(WINHTTP_QUERY_CUSTOM, L"icy-metaint"), radio, reply))
            return why = url.shown() + L" sent an answer Wasabi cannot use", FAILED;
        return DONE;
    }

    // Opens the handles and starts sending. 0, or the Windows error
    DWORD send(const Url& url, const Str& host, bool pinned, bool radio, const Str& proxy, const Str& bypass) {
        State& s = *state;
        HINTERNET session = session_for(proxy, bypass);
        if (!session) return GetLastError();
        s.connect = web.WinHttpConnect(session, host.c_str(), INTERNET_PORT(url.port), 0);
        if (!s.connect) return GetLastError();
        s.request = web.WinHttpOpenRequest(s.connect, L"GET", url.path.empty() ? L"/" : url.path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           (url.secure ? WINHTTP_FLAG_SECURE : 0) | WINHTTP_FLAG_ESCAPE_DISABLE | WINHTTP_FLAG_ESCAPE_DISABLE_QUERY);
        if (!s.request) return GetLastError();
        // Our own waits are the limits; WinHTTP's are only there behind them
        web.WinHttpSetTimeouts(s.request, net_rules.find + 1000, net_rules.connect + 1000, net_rules.connect + 1000,
                               (net_rules.answer > net_rules.idle ? net_rules.answer : net_rules.idle) + 1000);
        DWORD_PTR context = reinterpret_cast<DWORD_PTR>(state);
        s.refs++;  // given back when WinHTTP says the handle is closing
        if (!web.WinHttpSetOption(s.request, WINHTTP_OPTION_CONTEXT_VALUE, &context, sizeof context)) {
            s.refs--;
            return GetLastError();
        }
        // No redirects of its own, no cookies, no sign-in of any kind, and a connection of its own for every request. Certificate checks are left as they are: all on.
        DWORD off = WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_KEEP_ALIVE;
        DWORD logon = WINHTTP_AUTOLOGON_SECURITY_LEVEL_HIGH, most = HEADERS;
        if (!web.WinHttpSetOption(s.request, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) ||
            !web.WinHttpSetOption(s.request, WINHTTP_OPTION_AUTOLOGON_POLICY, &logon, sizeof logon) ||
            !web.WinHttpSetOption(s.request, WINHTTP_OPTION_MAX_RESPONSE_HEADER_SIZE, &most, sizeof most))
            return GetLastError();
        // What WinHTTP is about to connect to: the proxy, or else the host
        net_gate((proxy.empty() ? host : proxy.substr(0, proxy.rfind(L':'))).c_str());
        // Connecting to an address, the server still has to be told the name
        Str headers = pinned ? L"Host: " + url.authority() : Str();
        if (radio) headers += pinned ? L"\r\nIcy-MetaData: 1" : L"Icy-MetaData: 1";
        if (!web.WinHttpSendRequest(s.request, headers.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : headers.c_str(), DWORD(headers.size()),
                                    WINHTTP_NO_REQUEST_DATA, 0, 0, context))
            return GetLastError();
        return 0;
    }

    // Behind a proxy the connection goes to the proxy, which may well be in the home network
    bool is_proxy(const sockaddr_storage& remote, const Str& proxy) {
        for (size_t at = 0; at < proxy.size();) {
            size_t end = proxy.find_first_of(L"; ", at);
            if (end == Str::npos) end = proxy.size();
            Str entry = proxy.substr(at, end - at);
            at = end + 1;
            if (entry.find(L'=') != Str::npos) entry.erase(0, entry.find(L'=') + 1);
            if (entry.find(L"://") != Str::npos) entry.erase(0, entry.find(L"://") + 3);
            Url url;
            Str why;
            std::vector<sockaddr_storage> at_addresses;
            if (entry.empty() || !parse(L"http://" + entry, url, why) || !find(url.host, url.port, at_addresses, why)) continue;
            for (const sockaddr_storage& a : at_addresses)
                if (a.ss_family == remote.ss_family && port_of(a) == port_of(remote) &&
                    !memcmp(bytes_of(a), bytes_of(remote), a.ss_family == AF_INET ? 4 : 16))
                    return true;
        }
        return false;
    }

    // ---- old servers answer "ICY 200 OK", which is not HTTP. Plain http only: no redirects, no chunks, bytes as they come

    // Bytes into to; 0: the server closed; -1: failed, too late or cancelled
    int receive(void* to, int size, ULONGLONG until) {
        for (;;) {
            if (cancelled()) return -1;
            int n = web.recv(sock, static_cast<char*>(to), size, 0);
            if (n >= 0) return n;
            if (web.WSAGetLastError() != WSAEWOULDBLOCK || await(sock_event, until) != 1) return -1;
            WSANETWORKEVENTS events;
            web.WSAEnumNetworkEvents(sock, sock_event, &events);
        }
    }

    bool dial(const sockaddr_storage& a, ULONGLONG until) {  // only to an address that was looked up and checked
        if (sock != INVALID_SOCKET) web.closesocket(sock), sock = INVALID_SOCKET;
        if (!sock_event) sock_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        sock = web.socket(a.ss_family, SOCK_STREAM, IPPROTO_TCP);
        if (sock == INVALID_SOCKET) return false;
        web.WSAEventSelect(sock, sock_event, FD_CONNECT | FD_READ | FD_WRITE | FD_CLOSE);
        int size = a.ss_family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
        if (net_rules.only_this_pc &&
            (a.ss_family != AF_INET || memcmp(&reinterpret_cast<const sockaddr_in&>(a).sin_addr, "\x7f\0\0\1", 4)))
            shut();
        if (!web.connect(sock, reinterpret_cast<const sockaddr*>(&a), size)) return true;
        if (web.WSAGetLastError() != WSAEWOULDBLOCK) return false;
        step(NetStep::Connecting);
        WSANETWORKEVENTS events = {};
        while (await(sock_event, until) == 1) {
            if (web.WSAEnumNetworkEvents(sock, sock_event, &events)) break;
            if (events.lNetworkEvents & FD_CONNECT) return !events.iErrorCode[FD_CONNECT_BIT];
        }
        return false;
    }

    int old_server(const Url& url, Reply& reply, Str& why) {
        drop(state);
        auto no = [&](const Str& text) { return why = cancelled() ? Str(L"Stopped") : text, int(FAILED); };
        Str unusable = url.shown() + L" sent an answer Wasabi cannot use";
        bool connected = false;
        for (size_t i = 0; i < found_at.size() && !connected && !cancelled() && !overdue; i++) {
            connected = dial(found_at[i], GetTickCount64() + net_rules.old_try);
        }
        if (!connected) return no(L"Could not connect to " + url.shown());
        late = false;
        ULONGLONG until = GetTickCount64() + net_rules.answer;  // asking and the headers, as on the modern way

        std::string request = "GET ";
        for (wchar_t c : url.path.empty() ? Str(L"/") : url.path) request += char(c);  // encoded: ASCII, no line ends
        request += " HTTP/1.0\r\nHost: ";
        for (wchar_t c : url.authority()) request += char(c);
        request += "\r\nUser-Agent: ";
        for (const wchar_t* c = AGENT; *c; c++) request += char(*c);
        request += "\r\nIcy-MetaData: 1\r\nConnection: close\r\n\r\n";
        for (size_t sent = 0; sent < request.size();) {
            int n = web.send(sock, request.data() + sent, int(request.size() - sent), 0);
            if (n > 0) sent += n;
            else if (web.WSAGetLastError() != WSAEWOULDBLOCK || await(sock_event, until) != 1) return no(unusable);
        }

        step(NetStep::Answer);
        std::string head;
        size_t end;
        while ((end = head.find("\r\n\r\n")) == std::string::npos) {
            if (head.size() >= 4 && head.compare(0, 4, "ICY ")) return no(unusable);  // only these old servers
            if (head.size() > HEADERS) return no(unusable);
            char some[2048];
            int n = receive(some, sizeof some, until);
            if (n <= 0) return no(late ? url.shown() + L" did not answer" : unusable);
            head.append(some, n);
        }
        if (end + 4 > HEADERS || head.compare(0, 4, "ICY ")) return no(unusable);
        early = head.substr(end + 4);
        head.resize(end + 2);
        reply.status = atoi(head.c_str() + 4);
        if (refused(reply.status, url, why)) return FAILED;
        for (size_t at = head.find("\r\n") + 2; at < head.size();) {
            size_t stop_at = head.find("\r\n", at), colon = head.find(':', at);
            if (colon < stop_at) {
                Str name, value;
                for (size_t i = at; i < colon; i++) name += wchar_t(static_cast<unsigned char>(head[i]));
                size_t from = head.find_first_not_of(" \t", colon + 1);
                if (from < stop_at) value = text_of(head.substr(from, stop_at - from));
                name = lower(name);
                if (name == L"content-type") reply.type = type_of(value);
                else if (name == L"icy-name") reply.name = clean_name(value);
                else if (name == L"icy-br") reply.kbps = number(value, 10000) > 0 ? int(number(value, 10000)) : 0;
                else if (name == L"icy-metaint" && !meta(value, true, reply)) return no(unusable);
            }
            at = stop_at + 2;
        }
        return DONE;
    }

    int read(void* to, int size) {
        if (cancelled()) return -1;
        if (size <= 0 || ended) return 0;
        ULONGLONG until = GetTickCount64() + net_rules.idle;
        if (sock != INVALID_SOCKET) {
            if (!early.empty()) {
                int n = int(early.size() < size_t(size) ? early.size() : size_t(size));
                memcpy(to, early.data(), n);
                early.erase(0, n);
                return n;
            }
            step(NetStep::Reading);
            int n = receive(to, size, until);
            ended = n == 0;
            return n;
        }
        if (!state) return -1;
        // Asking first what has arrived: a plain read can wait until the whole of `size` is there
        state->got = 0;
        if (!web.WinHttpQueryDataAvailable(state->request, nullptr)) return -1;
        step(NetStep::Reading);
        if (await(state->done, until) != 1 || state->error) return -1;
        if (state->got) {
            DWORD want = state->got < sizeof state->buffer ? state->got : sizeof state->buffer;
            if (want > DWORD(size)) want = size;
            state->got = 0;
            if (!web.WinHttpReadData(state->request, state->buffer, want, nullptr)) return -1;
            if (await(state->done, until) != 1 || state->error) return -1;
        }
        if (!state->got) {
            ended = true;
            return length >= 0 && had < length ? -1 : 0;  // broken off before what it said it would send
        }
        memcpy(to, state->buffer, state->got);
        had += state->got;
        return int(state->got);
    }
};

Download::Download() : me(new Impl(this)) {}
Download::~Download() { delete me; }
void Download::cancel() { SetEvent(me->stop); }

bool Download::open(const Str& address, Home home, bool radio, Reply& reply, Str& why, bool follow) {
    reply = {};
    why.clear();
    me->close();
    Url url, next;
    if (!parse(address, url, why)) return false;
    if (!loaded()) return why = L"Windows' internet parts could not be loaded", false;
    me->limit = GetTickCount64() + net_rules.open;
    me->overdue = false;
    auto secure = [](const Url& u) { return u.secure || (net_rules.only_this_pc && u.port == net_rules.as_https); };
    bool downgraded = false;
    for (int hop = 0; hop <= REDIRECTS; hop++) {
        if (me->cancelled()) {
            why = L"Stopped";
            break;
        }
        // Allow is for the address that was asked for, never for where it redirects to
        int result = me->one(url, hop ? Home::Refuse : home, radio, reply, next, why);
        if (hop) reply.home = false;  // asking again with Allow would not help
        if (result == Impl::DONE && !me->cancelled()) {
            me->limit = ~0ull;
            reply.downgraded = downgraded;
            return true;
        }
        if (result != Impl::ELSEWHERE) {
            if (me->cancelled()) why = L"Stopped";
            else if (me->overdue) why = url.shown() + L" took too long to answer";
            break;
        }
        if (secure(url) && !secure(next)) {
            if (!radio) {
                why = url.shown() + L" redirects to an address that is not secure";
                break;
            }
            downgraded = true;
        }
        if (!follow) {
            why = url.shown() + L" sent Wasabi on to another address, which was not followed";
            break;
        }
        if (hop == REDIRECTS) why = url.shown() + L" redirects too many times";
        url = next;
    }
    me->limit = ~0ull;
    me->close();
    return false;
}

int Download::read(void* to, int size) {
    int n = me->read(to, size);
    if (n < 0) me->close();
    return n;
}

int net_open_requests() { return requests; }

void net_gate(const wchar_t* address) {
    if (!net_rules.only_this_pc) return;
    unsigned char ip[4] = {};
    if (!loaded() || web.InetPtonW(AF_INET, address, ip) != 1 || memcmp(ip, "\x7f\0\0\1", 4)) shut();
}

bool fetch(Download& download, const Str& address, Home home, size_t most, std::string& to, Str& why, bool follow) {
    to.clear();
    ULONGLONG until = GetTickCount64() + net_rules.whole;
    Reply reply;
    if (!download.open(address, home, false, reply, why, follow)) return false;
    Url url;
    Str unused;
    parse(address, url, unused);
    char some[4096];
    for (;;) {
        int n = download.read(some, sizeof some);
        if (n == 0) return true;
        if (n < 0) why = url.shown() + L" broke off the answer";
        else if (size_t(n) > most - to.size()) why = L"The answer from " + url.shown() + L" is too large";
        else if (GetTickCount64() > until) why = url.shown() + L" took too long to answer";
        else {
            to.append(some, n);
            continue;
        }
        to.clear();
        return false;
    }
}

// ---------------------------------------------------------------- the two checks of plain text

bool clean_address(const Str& typed, Str& address, Str& why) {
    address.clear();
    why.clear();
    size_t from = typed.find_first_not_of(L" \t\r\n");
    Str s = from == Str::npos ? L"" : typed.substr(from, typed.find_last_not_of(L" \t\r\n") - from + 1);
    if (s.size() > LONGEST) return why = L"That address is too long", false;
    Str start = lower(s.substr(0, 8));
    if (!s.empty() && start.compare(0, 7, L"http://") && start != L"https://") {
        size_t end = s.find_first_of(L"/?#"), colon = s.find(L':');
        // Another scheme ("file:", "mailto:") or a drive, not a port
        bool scheme = s[0] != L'[' && colon != Str::npos && (end == Str::npos || colon < end) &&
                      (colon + 1 >= s.size() || s[colon + 1] < L'0' || s[colon + 1] > L'9' || s.find(L"://") == colon);
        if (scheme) return why = L"Only http and https addresses work", false;
        if (s[0] == L'/' || s[0] == L'\\') return why = L"That is not a web address", false;
        s.insert(0, L"http://");
    }
    Url url;
    if (!parse(s, url, why)) return false;
    address = written(url);
    return true;
}

std::vector<Str> addresses_in(const std::string& playlist) {
    std::vector<Str> out;
    size_t size = playlist.size() < 64 * 1024 ? playlist.size() : 64 * 1024;
    for (size_t at = playlist.compare(0, 3, "\xef\xbb\xbf") ? 0 : 3; at < size && out.size() < 5;) {
        size_t end = at;
        while (end < size && playlist[end] != '\n' && playlist[end] != '\r') end++;
        Str line = text_of(playlist.substr(at, end - at));
        at = end + 1;
        line.erase(0, line.find_first_not_of(L" \t"));
        Str start = lower(line.substr(0, 16));
        if (!start.compare(0, 4, L"file")) {  // PLS: File1=...
            size_t equals = start.find_first_not_of(L"0123456789", 4);
            if (equals == Str::npos || start[equals] != L'=') continue;
            line.erase(0, equals + 1);
            line.erase(0, line.find_first_not_of(L" \t"));
            start = lower(line.substr(0, 16));
        }
        Str address, why;
        if ((!start.compare(0, 7, L"http://") || !start.compare(0, 8, L"https://")) && clean_address(line, address, why))
            out.push_back(address);
    }
    return out;
}

// ---------------------------------------------------------------- the home network

bool home_ip(const unsigned char* ip, int size) {
    if (size == 4)
        return ip[0] == 0 || ip[0] == 10 || ip[0] == 127 || ip[0] >= 224 ||  // this network, private, this PC, multicast, broadcast
               (ip[0] == 100 && (ip[1] & 0xc0) == 64) || (ip[0] == 169 && ip[1] == 254) || (ip[0] == 172 && (ip[1] & 0xf0) == 16) ||
               (ip[0] == 192 && ip[1] == 168);
    if (size != 16) return true;
    // IPv4 inside IPv6 is judged as the IPv4 address it stands for
    static const unsigned char mapped[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff};
    static const unsigned char translated[12] = {0, 0, 0, 0, 0, 0, 0, 0, 0xff, 0xff, 0, 0};
    static const unsigned char nat64[12] = {0, 0x64, 0xff, 0x9b, 0, 0, 0, 0, 0, 0, 0, 0};
    if (!memcmp(ip, mapped, 12) || !memcmp(ip, translated, 12) || !memcmp(ip, nat64, 12)) return home_ip(ip + 12, 4);
    // Of the rest only global unicast, 2000::/3, is outside: not ::, ::1, fc00::/7, fe80::/10, ff00::/8 and the like
    if ((ip[0] & 0xe0) != 0x20) return true;
    if (own_prefix(ip)) return true;
    if (ip[0] == 0x20 && ip[1] == 0x02) return home_ip(ip + 2, 4);  // 6to4
    if (ip[0] == 0x20 && ip[1] == 0x01 && !ip[2] && !ip[3]) {       // Teredo: its server, and the hidden client
        unsigned char client[4];
        for (int i = 0; i < 4; i++) client[i] = static_cast<unsigned char>(~ip[12 + i]);
        return home_ip(ip + 4, 4) || home_ip(client, 4);
    }
    return false;
}
