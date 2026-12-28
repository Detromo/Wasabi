// Reading from a web address, for internet radio: the one place where Wasabi goes online. Everything that arrives is
// untrusted. winhttp.dll and ws2_32.dll are loaded at first use.
#pragma once
#include "core.h"

bool clean_address(const Str& typed, Str& address, Str& why);  // http or https only
std::vector<Str> addresses_in(const std::string& playlist);     // PLS or M3U from the network; http(s) lines only, at most 5

enum class Home { Refuse, Allow };                              // addresses inside the home network
// type: Content-Type in lower case, without parameters. name: cleaned, at most 200 characters.
// home: the address asked for was refused for being in the home network (never set for where it redirects to)
// downgraded: an https station redirected to plain http
struct Reply { int status = 0; Str type, name; int meta_every = 0, kbps = 0; bool home = false, downgraded = false;
    long long length = -1; };  // bytes of the whole answer, if it said so; -1: not said

class Download {  // one request
public:
    struct Impl;
    Download();
    ~Download();  // closes, never waits. Not while another thread is inside open or read
    Download(const Download&) = delete;
    Download& operator=(const Download&) = delete;
    // Blocks the calling thread. True: status 2xx, and read() gives the content
    bool open(const Str& address, Home, bool radio, Reply&, Str& why, bool follow = true);
    int read(void* to, int size);  // what has arrived, at most size; 0: end; -1: failed, stalled or cancelled
    // From any thread, any number of times. open and read, running or later, return at once and close the connection
    void cancel();
private:
    Impl* me;
};
bool fetch(Download&, const Str& address, Home, size_t most, std::string& to, Str& why, bool follow = true);  // a small whole answer

// Whether these 4 (IPv4) or 16 (IPv6) bytes are an address in the home network, or one that is no station
bool home_ip(const unsigned char* ip, int size);

// Limits, and what the tests change. The program never does.
enum class NetStep { Finding, Connecting, Answer, Reading };  // about to wait for this
struct NetRules {
    int find = 10000, connect = 10000, answer = 10000, idle = 15000, whole = 60000;  // ms; whole: all of fetch
    int open = 30000;     // all of open(), whatever it takes: lookups, redirects, the second try
    int old_try = 3000;   // connecting to one address of an old server; its headers then have `answer`
    int outside = 0;  // tests, with only_this_pc: 127.0.0.1 on this port counts as the internet
    Str proxy;        // tests, with only_this_pc: "host:port" instead of the system's proxy. Never used for 127.0.0.1
    void (*step)(Download&, NetStep) = nullptr;
    bool only_this_pc = false;  // tests: the first thing every network test sets
    // The next three work only with only_this_pc
    Str alias;                              // this name looks up as 127.0.0.1
    int as_https = 0;                       // a port whose addresses count as https when redirected (no TLS is involved)
    const unsigned char* own_ip = nullptr;  // 16 bytes: counts as one of this PC's IPv6 addresses
};
inline NetRules net_rules;
int net_open_requests();  // tests: WinHTTP requests whose memory is not yet freed
// Called before every connection with the numeric address about to be used. With only_this_pc it ends the process
// (exit code 97) for anything but 127.0.0.1. Nothing is looked up
void net_gate(const wchar_t* address);
