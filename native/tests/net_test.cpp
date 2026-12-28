// run.ps1: fast links net
// Going online, against net_server.h on 127.0.0.1. Usage: net_test.exe <temp folder>
// No request leaves this PC: every address is this PC's own, or is refused before a connection is made.
// A certificate that fails cannot be tried here without adding one to this PC: net.cpp sets no option that ignores one.
#include "net_server.h"
#include "../src/net.h"
#include "check.h"

static bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
static bool has(const Str& text, const Str& part) { return text.find(part) != Str::npos; }

template <class F> static bool until(F&& happened) {  // for what another thread does; long, so no verdict depends on speed
    for (int i = 0; i < 2000; i++) {
        if (happened()) return true;
        Sleep(5);
    }
    return false;
}

struct Got {
    bool ok = false;
    Reply reply;
    Str why;
    std::string body;
    int last = 0;  // what the last read gave
};

static Got get(const Str& address, Home home = Home::Allow, bool radio = false) {
    Got got;
    Download download;
    got.ok = download.open(address, home, radio, got.reply, got.why);
    if (!got.ok) return got;
    char some[1000];
    while ((got.last = download.read(some, sizeof some)) > 0 && got.body.size() < 1 << 20) got.body.append(some, got.last);
    return got;
}

// ---------------------------------------------------------------- texts

static void addresses() {
    struct Case { const wchar_t *typed, *want; };
    for (const Case& c : {Case{L"example.com", L"http://example.com"},
                          {L"  HTTP://Example.COM:8000/Live?a=B  ", L"http://example.com:8000/Live?a=B"},
                          {L"https://example.com/a b|c\"d", L"https://example.com/a%20b%7Cc%22d"},
                          {L"example.com:8000/;stream.mp3", L"http://example.com:8000/;stream.mp3"},
                          {L"http://example.com/%20x#part", L"http://example.com/%20x"},
                          {L"http://example.com/\x00e9", L"http://example.com/%C3%A9"},
                          {L"http://example.com/a@b", L"http://example.com/a@b"},
                          {L"nas:8000", L"http://nas:8000"},
                          {L"[::1]:80/x", L"http://[::1]:80/x"},
                          {L"http://2130706433/", L"http://127.0.0.1/"},
                          {L"http://0x7f.1/", L"http://127.0.0.1/"},
                          {L"http://017700000001/", L"http://127.0.0.1/"},
                          {L"http://127.1:81/", L"http://127.0.0.1:81/"},
                          {L"http://127.0.0.1./", L"http://127.0.0.1/"},
                          {L"http://010.0.0.1/", L"http://8.0.0.1/"},
                          {L"http://4.example/", L"http://4.example/"}}) {
        Str address, why, again;
        CHECK(clean_address(c.typed, address, why) && address == c.want && why.empty(), "a typed address cleaned up");
        if (address != c.want) printf("  %ls -> %ls (%ls)\n", c.typed, address.c_str(), why.c_str());
        CHECK(clean_address(address, again, why) && again == address, "cleaning twice to change nothing");
    }
    // Sign-in data in an address is tried with a user name alone
    for (const wchar_t* bad : {L"", L"   ", L"file:///C:/x", L"file:C:\\x", L"ftp://example.com/", L"C:\\Music\\a.mp3", L"\\\\server\\share",
                               L"//server/share", L"mailto:a@b.c", L"javascript:alert(1)", L"http://", L"http:///x", L"http://somebody@example.com/",
                               L"somebody@example.com", L"http://ex ample.com/", L"http://example.com\\x", L"http://a..b/", L"http://.a/",
                               L"http://example.com:0/", L"http://example.com:70000/", L"http://example.com:/", L"http://example.com:8a/",
                               L"http://[::1/", L"http://[zz::1]/", L"http://[fe80::1%25eth0]/", L"http://%31%32%37.0.0.1/", L"http://\xff11.0.0.1/",
                               L"http://256.1.1.1/", L"http://1.2.3.4.5/", L"http://09.1.1.1/", L"http://99999999999/", L"http://a\r\nb/"}) {
        Str address, why;
        CHECK(!clean_address(bad, address, why) && address.empty() && !why.empty(), "a bad address refused with a reason");
        if (!address.empty()) printf("  let through: %ls\n", bad);
    }
    Str address, why;
    CHECK(!clean_address(L"http://example.com/" + Str(2000, L'a'), address, why) && why == L"That address is too long", "a too long address refused");
    CHECK(clean_address(L"http://example.com/" + Str(1981, L'a'), address, why) && address.size() == 2000, "2,000 characters to pass");
    CHECK(!clean_address(L"http://example.com/" + Str(700, L' ') + L"x" + Str(1300, L'a'), address, why), "the length counted after encoding");
    CHECK(!clean_address(L"http://somebody@example.com/private-part", address, why) && !has(why, L"somebody") && !has(why, L"private"),
          "no user name or path in the reason");
    CHECK(why == L"Addresses with a user name or password are not supported", "sign-in data named as the reason");

    std::vector<Str> found = addresses_in("\xef\xbb\xbf[playlist]\r\nNumberOfEntries=3\r\nFile1=http://a.example/1\r\nTitle1=http://no.example/\r\n"
                                          "file2 = x\nFile3=ftp://b.example/\nFile4=C:\\x.mp3\nFILE5= HTTPS://c.example/two words\n");
    CHECK(found.size() == 2 && found[0] == L"http://a.example/1" && found[1] == L"https://c.example/two%20words", "the addresses of a PLS");
    found = addresses_in("#EXTM3U\n#EXTINF:-1,http://no.example/\n  http://a.example/\n\nrelative.mp3\n\\\\server\\x\nfile:///c/x\n"
                         "http://somebody@b.example/\nhttp://c.example/\r\nhttp://d/\nhttp://e/\nhttp://f/\nhttp://g/\nhttp://h/\n");
    CHECK(found.size() == 5 && found[0] == L"http://a.example/" && found[1] == L"http://c.example/" && found[4] == L"http://f/",
          "at most five web lines of an M3U");
    CHECK(addresses_in(std::string(200000, 'x') + "\nhttp://late.example/\n").empty(), "only the first 64 KB of a playlist read");
    CHECK(addresses_in("").empty() && addresses_in(std::string("\0\xff\x80\nFile", 8)).empty(), "no addresses in rubbish");
}

static void ranges() {
    struct Case { const char* ip; bool home; };
    for (const Case& c : {
             Case{"0.0.0.0", true}, {"0.255.255.255", true}, {"1.0.0.0", false}, {"9.255.255.255", false}, {"10.0.0.0", true},
             {"10.255.255.255", true}, {"11.0.0.0", false}, {"100.63.255.255", false}, {"100.64.0.0", true}, {"100.127.255.255", true},
             {"100.128.0.0", false}, {"126.255.255.255", false}, {"127.0.0.1", true}, {"127.255.255.254", true}, {"128.0.0.1", false},
             {"169.253.0.1", false}, {"169.254.0.1", true}, {"169.255.0.1", false}, {"172.15.255.255", false}, {"172.16.0.0", true},
             {"172.31.255.255", true}, {"172.32.0.0", false}, {"192.167.1.1", false}, {"192.168.0.1", true}, {"192.169.0.1", false},
             {"223.255.255.255", false}, {"224.0.0.1", true}, {"239.255.255.250", true}, {"255.255.255.255", true}, {"8.8.8.8", false},
             {"::", true}, {"::1", true}, {"::7f00:1", true}, {"::ffff:127.0.0.1", true}, {"::ffff:192.168.1.1", true},
             {"::ffff:8.8.8.8", false}, {"::ffff:0:10.0.0.1", true}, {"64:ff9b::127.0.0.1", true}, {"64:ff9b::8.8.8.8", false},
             {"64:ff9b:1::808:808", true}, {"2002:7f00:1::1", true}, {"2002:c0a8:101::", true}, {"2002:808:808::1", false},
             {"2001:0:808:808:0:0:80ff:fffe", true},   // Teredo, client 127.0.0.1
             {"2001:0:a00:1:0:0:f7f7:f7f7", true},     // Teredo, server 10.0.0.1
             {"2001:0:808:808:0:0:f7f7:f7f7", false},  // Teredo, both 8.8.8.8
             {"2001:db8::1", false}, {"2606:4700::1111", false}, {"3fff::1", false}, {"4000::1", true}, {"100::1", true},
             {"fbff::1", true}, {"fc00::1", true}, {"fd12:3456::1", true}, {"fe80::1", true}, {"febf::1", true}, {"fec0::1", true},
             {"ff02::1", true}, {"ff0e::1", true}}) {
        unsigned char ip[16];
        int size = has(std::string(c.ip), ":") ? 16 : 4;
        bool read = inet_pton(size == 4 ? AF_INET : AF_INET6, c.ip, ip) == 1;
        CHECK(read && home_ip(ip, size) == c.home, "each address range judged right");
        if (read && home_ip(ip, size) != c.home) printf("  %s\n", c.ip);
    }
}

// ---------------------------------------------------------------- one answer

static void answers() {
    net::Server server([](net::Conn& c) {
        if (has(c.request, "GET /hello"))
            c.send(net::answer("200 OK", "hello there", "Content-Type: Text/HTML; charset=x\r\nSet-Cookie: a=1\r\n"));
        else if (has(c.request, "GET /station"))
            c.send(net::head("Content-Type: audio/mpeg\r\nicy-name: Caf\xc3\xa9 \xe2\x80\xaeRadio\r\nicy-br: 128,128\r\nicy-metaint: 16000\r\n") + "sound");
        else if (has(c.request, "GET /badmeta"))
            c.send(net::head("icy-metaint: 99999999999\r\n") + "sound");
        else if (has(c.request, "GET /chunks")) {
            c.send(net::head("Transfer-Encoding: chunked\r\n"));
            for (const char* part : {"one ", "two ", "three"}) c.chunk(part);
            c.chunk("");
        } else if (has(c.request, "GET /cutchunk")) {
            c.send(net::head("Transfer-Encoding: chunked\r\n") + "100\r\nonly this");
        } else if (has(c.request, "GET /short"))
            c.send("HTTP/1.1 200 OK\r\nContent-Length: 100\r\n\r\nonly this");
        else if (has(c.request, "GET /long"))
            c.send("HTTP/1.1 200 OK\r\nContent-Length: 4\r\nConnection: close\r\n\r\nfour and much more");
        else if (has(c.request, "GET /status"))
            c.send(net::answer(c.request.substr(c.request.find("/status") + 7, 3) + " No", "", "WWW-Authenticate: NTLM\r\nWWW-Authenticate: Basic realm=x\r\n"));
        else if (has(c.request, "GET /endless")) {
            c.send("HTTP/1.1 200 OK\r\n");
            for (int i = 0; i < 100000; i++)
                if (!c.send("X-More: " + std::string(1000, 'a') + "\r\n")) break;
        } else if (has(c.request, "GET /big")) {
            c.send("HTTP/1.1 200 OK\r\nX-Big: " + std::string(40000, 'a') + "\r\nContent-Length: 2\r\n\r\nok");
        } else if (has(c.request, "GET /fits")) {
            c.send("HTTP/1.1 200 OK\r\nX-Big: " + std::string(30000, 'a') + "\r\nContent-Length: 2\r\n\r\nok");
        } else
            c.send("this is not a web server\r\n\r\n");
    });

    CHECK(!GetModuleHandleW(L"winhttp.dll"), "winhttp.dll not loaded before the first use");
    Got got = get(server.url(L"/hello?q=a%20b"));
    CHECK(got.ok && got.body == "hello there" && got.last == 0 && got.reply.status == 200 && got.reply.type == L"text/html", "a plain answer");
    std::string sent = server.request(0);
    CHECK(has(sent, "GET /hello?q=a%20b HTTP/1.1\r\n"), "the path and query sent as they were");
    CHECK(has(sent, "\r\nUser-Agent: Wasabi/2.0.0\r\n"), "the user agent to be Wasabi and its version");
    CHECK(!has(sent, "Cookie") && !has(sent, "Referer") && !has(sent, "Authorization") && !has(sent, "Icy-MetaData"), "nothing else sent");

    got = get(server.url(L"/station"), Home::Allow, true);
    CHECK(got.ok && got.body == "sound" && got.reply.type == L"audio/mpeg", "a station's answer");
    CHECK(got.reply.name == L"Caf\x00e9 Radio", "its name as UTF-8 without text-direction characters");
    CHECK(got.reply.kbps == 128 && got.reply.meta_every == 16000, "bit rate and song name spacing");
    CHECK(has(server.request(1), "\r\nIcy-MetaData: 1\r\n"), "song names asked for from a station");
    got = get(server.url(L"/badmeta"), Home::Allow, true);
    CHECK(!got.ok && has(got.why, L"cannot use"), "a false song name spacing refused");

    got = get(server.url(L"/chunks"));
    CHECK(got.ok && got.body == "one two three" && got.last == 0, "chunks put together");
    got = get(server.url(L"/cutchunk"));
    CHECK(!got.ok || got.last == -1, "a cut chunk to be a failure");
    got = get(server.url(L"/short"));
    CHECK(!got.ok || got.last == -1, "less than the length said to be a failure");
    got = get(server.url(L"/long"));
    CHECK(got.ok && got.body == "four" && got.last == 0, "no more than the length said");
    CHECK(got.reply.length == 4, "the length of an answer that says it");
    CHECK(get(server.url(L"/hello")).reply.length == 11, "and of another");
    CHECK(get(server.url(L"/station"), Home::Allow, true).reply.length == -1, "-1 where no length is said");
    CHECK(get(server.url(L"/chunks")).reply.length == -1, "-1 for chunks");

    struct Case { const wchar_t* path; int status; const wchar_t* says; };
    for (const Case& c : {Case{L"/status401", 401, L"This station asks for a password"}, {L"/status404", 404, L"error 404"},
                          {L"/status500", 500, L"error 500"}, {L"/status206", 206, nullptr}}) {
        int before = server.count();
        got = get(server.url(c.path));
        CHECK(got.reply.status == c.status && got.ok == !c.says && (!c.says || has(got.why, c.says)), "a status reported");
        CHECK(server.count() == before + 1, "one request only: no sign-in of any kind");
        CHECK(!has(server.request(before), "Authorization"), "no sign-in sent");
    }

    got = get(server.url(L"/endless"), Home::Allow, true);
    CHECK(!got.ok && !got.why.empty(), "endless headers given up");
    got = get(server.url(L"/big"));
    CHECK(!got.ok, "headers over 32 KB refused");
    got = get(server.url(L"/fits"));
    CHECK(got.ok && got.body == "ok", "30 KB of headers taken");
    got = get(server.url(L"/nonsense/private-part?q=hidden"), Home::Allow, true);
    CHECK(!got.ok && has(got.why, L"127.0.0.1") && !has(got.why, L"private") && !has(got.why, L"hidden") && !has(got.why, L"/"),
          "a reason that names the host and no more");

    Download download;
    Reply reply;
    Str why;
    CHECK(download.open(server.url(L"/hello"), Home::Allow, false, reply, why) && download.open(server.url(L"/chunks"), Home::Allow, false, reply, why),
          "one Download opened again");
    char some[100] = {};
    CHECK(download.read(some, 3) == 3 && std::string(some, 3) == "one", "no more than asked for");
    CHECK(download.read(some, 0) == 0, "reading nothing");
    CHECK(!download.open(L"ftp://x/", Home::Allow, false, reply, why) && download.read(some, 3) == -1, "nothing to read after a refusal");

    std::string body;
    CHECK(fetch(download, server.url(L"/hello"), Home::Allow, 11, body, why) && body == "hello there", "a small whole answer");
    CHECK(!fetch(download, server.url(L"/hello"), Home::Allow, 10, body, why) && body.empty() && has(why, L"too large"), "one byte too many");
    CHECK(!fetch(download, server.url(L"/short"), Home::Allow, 1000, body, why) && body.empty(), "half an answer not taken for a whole one");
    CHECK(!fetch(download, server.url(L"/status404"), Home::Allow, 1000, body, why) && has(why, L"404"), "fetch says why");
    CHECK(!fetch(download, server.url(L"/hello"), Home::Refuse, 1000, body, why) && has(why, L"home network"), "fetch keeps out of the home network");
}

static void trouble() {
    net::Server server([](net::Conn& c) {
        if (has(c.request, "GET /silent")) return void(c.gone());
        c.send(net::head() + "start");
        if (has(c.request, "GET /drop")) {
            c.wait();
            return c.drop();
        }
        if (has(c.request, "GET /trickle")) {
            while (c.wait()) c.send("x");
            return;
        }
        c.gone();  // stalls
    });
    NetRules usual = net_rules;

    // Nothing ever comes, so these cannot depend on speed
    net_rules.answer = 300;
    Got got = get(server.url(L"/silent"));
    CHECK(!got.ok && has(got.why, L"did not answer"), "a server that says nothing given up");
    net_rules = usual;
    CHECK(until([&] { return server.left == 1; }), "and disconnected");

    Download download;
    Reply reply;
    Str why;
    char some[100];
    bool opened = download.open(server.url(L"/stall"), Home::Allow, true, reply, why);
    CHECK(opened && download.read(some, sizeof some) == 5, "what has arrived given at once, without waiting for more");
    net_rules.idle = 300;
    CHECK(download.read(some, sizeof some) == -1, "silence reported as a failure");
    CHECK(download.read(some, sizeof some) == -1, "and it stays one");
    CHECK(until([&] { return server.left == 2; }), "and disconnected");
    net_rules = usual;

    opened = download.open(server.url(L"/drop"), Home::Allow, true, reply, why);
    CHECK(opened && download.read(some, sizeof some) == 5, "sound before a drop");
    server.go();
    CHECK(download.read(some, sizeof some) <= 0, "a dropped connection to end");

    net_rules.whole = 0;
    std::string body;
    std::thread feeding([&] { for (int i = 0; i < 200; i++) server.go(), Sleep(5); });
    CHECK(!fetch(download, server.url(L"/trickle"), Home::Allow, 100000, body, why) && has(why, L"too long"), "a trickle cannot go on for ever");
    feeding.join();
    net_rules = usual;

    // A port where nothing listens: one that a server has just given back
    Str closed;
    { net::Server gone([](net::Conn&) {}); closed = gone.url(); }
    got = get(closed);
    CHECK(!got.ok && has(got.why, L"Could not connect to 127.0.0.1"), "nobody there");
    got = get(L"http://" + Str(70, L'a') + L".invalid/");  // no name can have such a part: fails on this PC
    CHECK(!got.ok && has(got.why, L"Could not find the server"), "no such name");
}

// ---------------------------------------------------------------- redirects and the home network

static std::string moved(const std::string& to, const char* status = "302 Found") {
    return net::answer(status, "", "Location: " + to + "\r\nSet-Cookie: seen=1\r\n");
}

// With follow false a redirect goes nowhere
static void not_followed() {
    net::Server other([](net::Conn& c) { c.send(net::answer("200 OK", "elsewhere")); });
    const std::string there = "http://127.0.0.1:" + std::to_string(other.port) + "/";
    net::Server first([&](net::Conn& c) { c.send(moved(there, c.request.find("GET /307 ") != std::string::npos ? "307 Temporary" : "302 Found")); });
    net_rules.outside = other.port;  // where it leads counts as the internet, so only `follow` holds it back
    for (const wchar_t* path : {L"/302", L"/307"}) {
        Download download;
        Reply reply;
        Str why;
        std::string body;
        CHECK(!download.open(first.url(path), Home::Allow, false, reply, why, false) && reply.status / 100 == 3, "a redirect refused");
        CHECK(has(why, L"another address"), "with a plain reason");
        Download another;
        CHECK(!fetch(another, first.url(path), Home::Allow, 100, body, why, false), "and by fetch");
    }
    CHECK(other.count() == 0 && first.count() == 4, "no second connection");
    Download download;
    std::string body;
    Str why;
    CHECK(fetch(download, first.url(L"/302"), Home::Allow, 100, body, why) && body == "elsewhere" && other.count() == 1, "followed by default");
    net_rules.outside = 0;
}

static void redirects() {
    net::Server inside([](net::Conn& c) { c.send(net::answer("200 OK", "inside")); });
    std::string there = "http://127.0.0.1:" + std::to_string(inside.port) + "/";
    net::Server outside([&](net::Conn& c) {
        const std::string& r = c.request;
        if (has(r, "GET /a/first ")) c.send(moved("second", "301 Moved"));
        else if (has(r, "GET /a/second ")) c.send(moved("/third?x=1", "303 See Other"));
        else if (has(r, "GET /third?x=1 ")) c.send(moved("//127.0.0.1:x", "307 Temporary Redirect"));
        else if (has(r, "GET /full ")) {
            size_t from = r.find("Host: ") + 6;
            c.send(moved("HTTP://" + r.substr(from, r.find("\r\n", from) - from) + "/end", "308 Permanent"));
        } else if (has(r, "GET /end ")) c.send(net::answer("200 OK", "the end"));
        else if (has(r, "GET /loop ")) c.send(moved("/loop"));
        else if (has(r, "GET /home ")) c.send(moved(there));
        else if (has(r, "GET /file ")) c.send(moved("file:///C:/Windows/win.ini"));
        else if (has(r, "GET /ftp ")) c.send(moved("ftp://127.0.0.1/x"));
        else if (has(r, "GET /share ")) c.send(moved("\\\\127.0.0.1\\share"));
        else if (has(r, "GET /nowhere ")) c.send(net::answer("302 Found", ""));
        else if (has(r, "GET /huge ")) c.send(moved("/" + std::string(3000, 'a')));
    });
    net_rules.outside = outside.port;  // this one stands for the internet, the other for the home network

    Got got = get(outside.url(L"/a/first"), Home::Refuse);
    CHECK(!got.ok && outside.count() == 3 && has(got.why, L"will not open"), "relative redirects followed, up to a broken one");
    CHECK(has(outside.request(1), "GET /a/second ") && has(outside.request(2), "GET /third?x=1 "), "each to the right path");
    CHECK(!has(outside.request(1), "Cookie:") && !has(outside.request(2), "Referer"), "no cookie kept and no referrer sent");
    got = get(outside.url(L"/full"), Home::Refuse);
    CHECK(got.ok && got.body == "the end", "a full address followed");

    int before = outside.count();
    got = get(outside.url(L"/loop"), Home::Refuse);
    CHECK(!got.ok && has(got.why, L"too many times") && outside.count() == before + 6, "five redirects and no more");

    for (Home home : {Home::Refuse, Home::Allow}) {
        got = get(outside.url(L"/home"), home);
        CHECK(!got.ok && has(got.why, L"home network"), "a redirect into the home network refused, also with Allow");
        CHECK(!got.reply.home, "home to speak of the address asked for only");
    }
    for (const wchar_t* path : {L"/file", L"/ftp", L"/share", L"/nowhere", L"/huge"}) {
        got = get(outside.url(path), Home::Allow);
        CHECK(!got.ok && !got.reply.home && has(got.why, L"will not open") && !has(got.why, L"win.ini"), "a redirect elsewhere refused");
    }
    CHECK(inside.count() == 0, "nothing in the home network contacted");

    // Allow covers the address that was asked for
    got = get(inside.url(), Home::Allow);
    CHECK(got.ok && got.body == "inside", "an allowed home address");

    const std::wstring port = std::to_wstring(inside.port);
    for (const wchar_t* host : {L"127.0.0.1", L"127.0.0.2", L"2130706433", L"0x7f.1", L"017700000001", L"127.1", L"127.0.0.1.", L"localhost",
                                L"localhost.", L"LocalHost", L"music.localhost", L"0.0.0.0", L"[::1]", L"[::]", L"[::ffff:127.0.0.1]",
                                L"[2002:7f00:1::]", L"[64:ff9b::7f00:1]", L"[fe80::1]", L"[fd00::1]", L"10.0.0.1", L"192.168.1.1",
                                L"169.254.1.1", L"100.64.0.1", L"224.0.0.1", L"255.255.255.255"}) {
        got = get(L"http://" + Str(host) + L":" + port + L"/", Home::Refuse, true);
        CHECK(!got.ok && got.reply.home && has(got.why, L"home network"), "a home address refused however it is spelled");
        if (!got.reply.home) printf("  %ls: %ls\n", host, got.why.c_str());
    }
    CHECK(inside.count() == 1, "none of them contacted");
    net_rules.outside = 0;
}

static void proxy() {
    net::Server station([](net::Conn& c) { c.send(net::answer("200 OK", "direct")); });
    net::Server between([](net::Conn& c) { c.send(net::answer("200 OK", "by proxy")); });
    // Windows never sends what is for this PC to a proxy, so the station here is an address kept for examples
    // (203.0.113.0/24). The request goes to the proxy, on this PC, and no further.
    net_rules.proxy = L"127.0.0.1:" + std::to_wstring(between.port);
    Got got = get(L"http://203.0.113.5:8000/x", Home::Refuse);
    CHECK(got.ok && got.body == "by proxy", "a station reached through a proxy that is in the home network");
    CHECK(has(between.request(0), "GET http://203.0.113.5:8000/x "), "asked for by its full address");
    got = get(station.url(L"/x"), Home::Allow);
    CHECK(got.ok && got.body == "direct" && between.count() == 1, "the home network reached without the proxy");
    net_rules.proxy.clear();
}

// ---------------------------------------------------------------- this program as a child

// This program again, as `--gate <address>` or `--open <web address>`: its exit code
static int child(const Str& arguments) {
    wchar_t exe[1024];
    GetModuleFileNameW(nullptr, exe, 1024);
    Str line = L"\"" + Str(exe) + L"\" " + arguments;
    STARTUPINFOW start = {};
    start.cb = sizeof start;
    PROCESS_INFORMATION made = {};
    if (!CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start, &made)) return -1;
    DWORD code = DWORD(-1);
    if (WaitForSingleObject(made.hProcess, 60000) != WAIT_OBJECT_0) TerminateProcess(made.hProcess, 98);
    GetExitCodeProcess(made.hProcess, &code);
    CloseHandle(made.hThread);
    CloseHandle(made.hProcess);
    return int(code);
}

// ---------------------------------------------------------------- the second lookup, own IPv6, downgrades, deadlines

// Run in a child process (`--pinned <port>`): should the name be given to WinHTTP, the gate ends that process
static int pinned(const wchar_t* port) {
    net_rules.alias = L"station.test";
    net_rules.outside = int(wcstol(port, nullptr, 10));
    Got got = get(L"http://station.test:" + Str(port) + L"/x", Home::Refuse, true);
    return got.ok && got.body == "pinned" ? 0 : 1;
}

static void pinning() {
    net::Server server([](net::Conn& c) { c.send(net::answer("200 OK", "pinned")); });
    CHECK(child(L"--pinned " + std::to_wstring(server.port)) == 0, "plain http to connect to the address that was checked");
    std::string sent = server.request(0), host = "\r\nHost: station.test:" + std::to_string(server.port) + "\r\n";
    CHECK(has(sent, host) && sent.find("Host:") == sent.rfind("Host:"), "and still to name the server, once");
}

static void own_ipv6(const std::wstring& dir) {
    unsigned char own[16], near_[16], far_[16];
    CHECK(inet_pton(AF_INET6, "2001:db8:1:2::1", own) == 1 && inet_pton(AF_INET6, "2001:db8:1:2:ffff::9", near_) == 1 &&
              inet_pton(AF_INET6, "2001:db8:1:3::1", far_) == 1, "example addresses");
    CHECK(!home_ip(near_, 16), "a public IPv6 address");
    net_rules.own_ip = own;
    CHECK(home_ip(near_, 16), "one that shares this PC's first 64 bits to be at home");
    CHECK(!home_ip(far_, 16), "the next network not");
    net_rules.own_ip = nullptr;

    // This PC's real ones, asked of Windows here as well. Nothing is sent
    int global = 0;
    SOCKET s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    static ULONGLONG room[2048];
    DWORD size = 0;
    if (s != INVALID_SOCKET && !WSAIoctl(s, SIO_ADDRESS_LIST_QUERY, nullptr, 0, room, sizeof room, &size, nullptr, nullptr)) {
        const SOCKET_ADDRESS_LIST* list = reinterpret_cast<const SOCKET_ADDRESS_LIST*>(room);
        for (int i = 0; i < list->iAddressCount; i++) {
            unsigned char ip[16];
            memcpy(ip, &reinterpret_cast<const sockaddr_in6*>(list->Address[i].lpSockaddr)->sin6_addr, 16);
            if ((ip[0] & 0xe0) != 0x20) continue;
            ip[15] ^= 1;
            global++;
            CHECK(home_ip(ip, 16), "a neighbour of this PC's own public IPv6 address to be at home");
        }
    }
    if (s != INVALID_SOCKET) closesocket(s);
    if (!global) check::put(dir + L"\\..\\not-checked.txt", "this PC's own IPv6 prefix (it has no public IPv6 address)");
}

static void downgrades() {
    net::Server plain([](net::Conn& c) { c.send(net::answer("200 OK", "plain")); });
    std::string there = "http://127.0.0.1:" + std::to_string(plain.port) + "/";
    net::Server secure([&](net::Conn& c) { c.send(moved(there)); });
    net_rules.as_https = secure.port;  // only counted as https; it is spoken as plain http
    net_rules.outside = plain.port;
    Got got = get(secure.url(), Home::Allow, true);
    CHECK(got.ok && got.body == "plain" && got.reply.downgraded, "an https station's redirect to http followed and told");
    int before = plain.count();
    got = get(secure.url(), Home::Allow, false);
    CHECK(!got.ok && has(got.why, L"not secure") && plain.count() == before, "but not followed for anything else");
    got = get(plain.url(), Home::Refuse, true);
    CHECK(got.ok && !got.reply.downgraded, "nothing to tell without a redirect");
    net_rules.as_https = net_rules.outside = 0;
}

static void deadlines() {
    net::Server server([](net::Conn& c) {
        bool modern = has(c.request, "HTTP/1.1");
        if (has(c.request, "GET /old") && modern) c.send("ICY 200 OK\r\n\r\n");
        if (has(c.request, "GET /slow")) {
            if (!modern) Sleep(2000);  // longer than the try below, far shorter than the limit for headers
            c.send("ICY 200 OK\r\n\r\nslow");
        }
        c.gone();
    });
    NetRules usual = net_rules;
    // Nothing ever comes. The longer limit is there to be the one that must not be what ends it
    net_rules.open = 300, net_rules.answer = 20000;
    Got got = get(server.url(L"/silent"), Home::Allow, true);
    CHECK(!got.ok && has(got.why, L"took too long"), "one limit for all of open");
    net_rules = usual;
    net_rules.answer = 1000;
    got = get(server.url(L"/old"), Home::Allow, true);
    CHECK(!got.ok && has(got.why, L"did not answer"), "an old server's headers to have the limit for headers");
    net_rules = usual;
    net_rules.old_try = 500;
    Download download;
    Reply reply;
    Str why;
    char some[10];
    CHECK(download.open(server.url(L"/slow"), Home::Allow, true, reply, why) && download.read(some, 4) == 4,
          "the short try to be for connecting only: a slow old station still plays");
    net_rules = usual;
}

// ---------------------------------------------------------------- when Windows or the rules are not as expected

// Run in a child process (`--no-winsock`): Windows' sockets are shut down under the address check, so that it cannot
// ask for this PC's own addresses. Nothing is connected to
static int no_winsock() {
    unsigned char ip[16] = {0x26, 0x06, 0x47, 0x00, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x11, 0x11};
    if (home_ip(ip, 16)) return 2;
    while (!WSACleanup()) {}
    return home_ip(ip, 16) ? 0 : 1;
}

// Run in a child process (`--not-a-test <port>`): the one place without only_this_pc, to see that the test rules then
// do nothing. So that even a broken rule cannot reach beyond this PC, the only address here is 127.0.0.1
static int not_a_test(const wchar_t* port) {
    net_rules.only_this_pc = false;
    net_rules.outside = int(wcstol(port, nullptr, 10));
    Got got = get(L"http://127.0.0.1:" + Str(port) + L"/", Home::Refuse);
    return !got.ok && got.reply.home ? 0 : 1;
}

static void unexpected() {
    CHECK(child(L"--no-winsock") == 0, "an address to be refused when this PC's own cannot be asked for");
    net::Server server([](net::Conn& c) { c.send(net::answer("200 OK", "x")); });
    CHECK(child(L"--not-a-test " + std::to_wstring(server.port)) == 0 && server.count() == 0,
          "the test rules to do nothing outside a test");
}

// ---------------------------------------------------------------- old servers

static void old_servers() {
    net::Server server([](net::Conn& c) {
        if (has(c.request, "GET /icy ")) {
            c.send("ICY 200 OK\r\nicy-name:Old \xc3\xa9 \x01" "F\x7f" "M\r\nContent-Type: audio/mpeg\r\nicy-br:96\r\nicy-metaint:8192\r\n\r\nfirst ");
            c.wait();
            c.send("then more");
        } else if (has(c.request, "GET /full ")) c.send("ICY 401 Service Unavailable\r\n\r\n");
        else if (has(c.request, "GET /moved ")) c.send("ICY 302 Found\r\nLocation: http://127.0.0.1/\r\n\r\n");
        else if (has(c.request, "GET /endless ")) {
            c.send("ICY 200 OK\r\n");
            for (int i = 0; i < 100000; i++)
                if (!c.send("x: " + std::string(1000, 'a') + "\r\n")) break;
        }
    });
    Download download;
    Reply reply;
    Str why;
    char some[100];
    bool opened = download.open(server.url(L"/icy"), Home::Allow, true, reply, why);
    CHECK(opened && reply.status == 200 && reply.type == L"audio/mpeg" && reply.kbps == 96 && reply.meta_every == 8192, "an ICY answer");
    CHECK(reply.name == L"Old \x00e9 FM", "its name without control characters");
    CHECK(server.count() == 2 && has(server.request(1), "GET /icy HTTP/1.0\r\n") && has(server.request(1), "\r\nUser-Agent: Wasabi/2.0.0\r\n") &&
              has(server.request(1), "\r\nIcy-MetaData: 1\r\n") && !has(server.request(1), "Cookie"),
          "tried once more, the old way");
    std::string body;
    int n = download.read(some, sizeof some);
    body.append(some, n > 0 ? n : 0);
    server.go(2);  // both connections' scripts wait
    while ((n = download.read(some, sizeof some)) > 0) body.append(some, n);
    CHECK(body == "first then more" && n == 0, "all of its bytes, and the end");

    Got got = get(server.url(L"/full"), Home::Allow, true);
    CHECK(!got.ok && got.reply.status == 401, "an ICY refusal");
    int before = server.count();
    got = get(server.url(L"/moved"), Home::Allow, true);
    CHECK(!got.ok && got.reply.status == 302 && server.count() == before + 2, "no redirect from an old server");
    got = get(server.url(L"/endless"), Home::Allow, true);
    CHECK(!got.ok, "endless ICY headers given up");
    before = server.count();
    got = get(server.url(L"/icy"), Home::Allow, false);
    CHECK(!got.ok && server.count() == before + 1, "the old way is for stations only");
    got = get(server.url(L"/icy"), Home::Refuse, true);
    CHECK(!got.ok && got.reply.home && server.count() == before + 1, "and keeps the same home network rule");

    net_rules.outside = server.port;
    server.go(10);
    got = get(server.url(L"/icy"), Home::Refuse, true);
    CHECK(got.ok && got.body == "first then more", "an old server on the internet");
    net_rules.outside = 0;
}

// ---------------------------------------------------------------- stopping

static NetStep at_step;
static int nth, reached;  // act the nth time the step is reached
static HANDLE arrived;

static void cancel_at(Download& download, NetStep step) {
    if (step != at_step || ++reached != nth) return;
    download.cancel();
    download.cancel();
}
static void say_arrived(Download&, NetStep step) {
    if (step == at_step && ++reached == nth) SetEvent(arrived);
}

static void cancelling() {
    net::Server server([](net::Conn& c) {
        if (has(c.request, "GET /silent")) return void(c.gone());
        // "ICY" to the first, modern try; the second try of /old gets no answer
        if (has(c.request, "GET /old")) {
            if (has(c.request, "HTTP/1.1")) c.send("ICY 200 OK\r\n\r\n");
        } else if (has(c.request, "GET /icysound"))
            c.send("ICY 200 OK\r\n\r\n");
        else
            c.send(net::head() + "start");
        c.gone();
    });
    char some[100];
    Reply reply;
    Str why;

    // In each step, from the thread that is in it, and twice. The second time a step comes is the old-server way
    struct Here { const wchar_t* path; NetStep step; int nth; };
    for (const Here& h : {Here{L"/silent", NetStep::Finding, 1}, {L"/silent", NetStep::Connecting, 1}, {L"/silent", NetStep::Answer, 1},
                          {L"/old", NetStep::Connecting, 2}, {L"/old", NetStep::Answer, 2}}) {
        Download download;
        at_step = h.step, nth = h.nth, reached = 0;
        net_rules.step = cancel_at;
        CHECK(!download.open(server.url(h.path), Home::Allow, true, reply, why) && why == L"Stopped", "open stopped in each step");
        CHECK(reached == h.nth, "that step reached, and nothing after it");
        net_rules.step = nullptr;
        CHECK(!download.open(server.url(L"/stall"), Home::Allow, false, reply, why) && why == L"Stopped", "a cancelled Download stays so");
        CHECK(download.read(some, sizeof some) == -1, "and gives nothing");
    }
    {
        Download download;
        download.cancel();
        int before = server.count();
        CHECK(!download.open(server.url(L"/stall"), Home::Allow, false, reply, why) && server.count() == before, "cancelled before open: no contact");
    }

    // From a second thread, while the first one waits
    arrived = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    for (const Here& h : {Here{L"/silent", NetStep::Answer, 1}, {L"/old", NetStep::Answer, 2}, {L"/stall", NetStep::Reading, 2},
                          {L"/icysound", NetStep::Reading, 1}}) {
        Download download;
        at_step = h.step, nth = h.nth, reached = 0;
        ResetEvent(arrived);
        net_rules.step = say_arrived;
        std::thread other([&] {
            WaitForSingleObject(arrived, 30000);
            download.cancel();
            download.cancel();
        });
        int before = server.left;
        bool opened = download.open(server.url(h.path), Home::Allow, true, reply, why);
        CHECK(opened == (h.step == NetStep::Reading), "open to wait where it is told to");
        if (opened) {
            int n;
            while ((n = download.read(some, sizeof some)) > 0) {}
            CHECK(n == -1, "read stopped by another thread");
        } else
            CHECK(why == L"Stopped", "open stopped by another thread");
        SetEvent(arrived);
        other.join();
        net_rules.step = nullptr;
        download.cancel();
        CHECK(until([&] { return server.left > before; }), "the connection closed at once, the Download still there");
    }
    CloseHandle(arrived);

    // At moments nobody chose, many times, to shake out races
    DWORD handles_before = 0, handles_after = 0;
    int stopped = 0;
    for (int i = 0; i < 320; i++) {
        if (i == 20) GetProcessHandleCount(GetCurrentProcess(), &handles_before);
        Download* download = new Download;
        HANDLE go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        std::thread other([&] {
            WaitForSingleObject(go, INFINITE);
            for (int spin = i * 37 % 97; spin > 0; spin--)
                if (i % 3) SwitchToThread();
                else Sleep(spin % 7 == 0);
            download->cancel();
            if (i % 2) download->cancel();
        });
        SetEvent(go);
        if (download->open(server.url(i % 5 == 4 ? L"/icysound" : L"/stall"), Home::Allow, true, reply, why)) {
            while (download->read(some, sizeof some) > 0) {}
            stopped++;
        } else
            stopped += why == L"Stopped";
        other.join();
        CloseHandle(go);
        delete download;
    }
    CHECK(stopped == 320, "every one of them ended by the cancel");
    CHECK(until([] { return net_open_requests() == 0; }), "every request freed once WinHTTP let go of it");
    CHECK(until([&] {
              GetProcessHandleCount(GetCurrentProcess(), &handles_after);
              return handles_after < handles_before + 150;
          }),
          "no handles piling up");
    printf("  handles %lu -> %lu\n", handles_before, handles_after);

    // Destroyed while WinHTTP still has something to say
    for (int i = 0; i < 100; i++) {
        Download download;
        download.open(server.url(L"/stall"), Home::Allow, false, reply, why);
    }
    CHECK(until([] { return net_open_requests() == 0; }), "destroyed and then freed");
}

// ---------------------------------------------------------------- the gate

static bool gate() {
    int before = check::failed;
    CHECK(child(L"--gate 127.0.0.1") == 0, "the gate to let 127.0.0.1 through");
    // Only the gate is called: nothing connects and nothing is looked up
    for (const wchar_t* other : {L"10.0.0.1", L"192.168.1.1", L"8.8.8.8", L"127.0.0.2", L"[::1]", L"::1", L"localhost", L"example.com", L"x"})
        CHECK(child(L"--gate " + Str(other)) == 97, "the gate to end the process for anything else");
    // And it stands before the connection itself. 127.0.0.2 is this PC too, so nothing leaves it even without the gate
    CHECK(child(L"--open http://127.0.0.2:9/") == 97, "the gate to be in the way of a connection");
    return check::failed == before;
}

int wmain(int argc, wchar_t** argv) {
    net_rules.only_this_pc = true;
    if (argc == 3 && !wcscmp(argv[1], L"--gate")) return net_gate(argv[2]), 0;
    if (argc == 3 && !wcscmp(argv[1], L"--open")) return get(argv[2]), 0;
    if (argc == 3 && !wcscmp(argv[1], L"--pinned")) return pinned(argv[2]);
    if (argc == 3 && !wcscmp(argv[1], L"--not-a-test")) return not_a_test(argv[2]);
    if (argc == 2 && !wcscmp(argv[1], L"--no-winsock")) return no_winsock();
    std::wstring dir = check::start(argc, argv);
    if (!gate()) return check::finish("net_test");  // without it, nothing else is tried
    const Str samples = argc > 2 ? argv[2] : L"";
    CHECK(check::get(samples + L"\\..\\..\\src\\app.rc").find("\"FileVersion\", \"2.0.0\"") != std::string::npos,
          "the user agent's version to be the program's (net.cpp: AGENT)");
    addresses();
    answers();
    ranges();
    trouble();
    redirects();
    not_followed();
    proxy();
    old_servers();
    pinning();
    own_ipv6(dir);
    downgrades();
    deadlines();
    unexpected();
    cancelling();
    return check::finish("net_test");
}
