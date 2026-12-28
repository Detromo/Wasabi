// run.ps1: fast links stations net
// The station directory, against net_server.h on 127.0.0.1. Usage: stations_test.exe <temp folder>
// No request leaves this PC and no name server is asked: only_this_pc is set first, and the lookup is replaced.
#include "net_server.h"
#include "../src/net.h"
#include "../src/stations.h"
#include "check.h"

static bool has(const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; }
static bool has(const Str& text, const Str& part) { return text.find(part) != Str::npos; }

template <class F> static bool until(F&& happened) {  // for what another thread does; long, so no verdict depends on speed
    for (ULONGLONG end = GetTickCount64() + 30000; GetTickCount64() < end;) {
        if (happened()) return true;
        Sleep(5);
    }
    return false;
}

// ---------------------------------------------------------------- the answer as text

static std::string station(const std::string& changed = "") {  // a good one; `changed` overrides, as the last key wins
    return "{\"name\":\"Good\",\"url_resolved\":\"http://a.example/1\",\"countrycode\":\"DE\",\"codec\":\"MP3\",\"bitrate\":128,"
           "\"hls\":0,\"lastcheckok\":1" + (changed.empty() ? "" : "," + changed) + "}";
}

static std::vector<Station> parsed(const std::string& json, bool want = true) {
    std::vector<Station> out(1);
    out[0].name = L"left over";
    Str why = L"left over";
    bool ok = parse_stations(json, out, why);
    CHECK(ok == want && why.empty() == want && (want || out.empty()), want ? "an answer that can be read" : "an answer refused, with nothing kept");
    if (ok != want) printf("  %.120s\n", json.c_str());
    return out;
}

static void fields() {
    std::vector<Station> got = parsed(
        " [ {\"changeuuid\":\"x\",\"extra\":{\"a\":[1,-2.5e+3,true,false,null,{\"b\":\"c\"}]},\"name\":\"  Caf\\u00e9 \\\"Q\\\" \\\\ \\/ \\ud83c\\udfb5  \","
        "\"url\":\"http://no.example/\",\"url_resolved\":\"HTTPS://S.example:8000/a b|c\",\"countrycode\":\"FI\",\"country\":\"Elsewhere\","
        "\"codec\":\"aac+\",\"bitrate\":64,\"hls\":0,\"lastcheckok\":1} , " +
        station("\"name\":\"a\\u202eb\\u0007c\\td\\n\\ne\\u200f\\u2066\\u009b\\ud800f\\udc00\\ufeff\"") + " ] \r\n");
    CHECK(got.size() == 2, "two stations");
    if (got.size() == 2) {
        CHECK(got[0].name == L"Caf\x00e9 \"Q\" \\ / \xd83c\xdfb5", "escapes read, spaces trimmed");
        CHECK(got[0].address == L"https://s.example:8000/a%20b%7Cc", "url_resolved, cleaned");
        CHECK(got[0].country == L"FI" && got[0].format == L"AAC+" && got[0].kbps == 64, "country code, format and bit rate");
        CHECK(got[1].name == L"abc d ef", "no control, direction or half characters in a name");
    }
    got = parsed("[{\"name\":\"Caf\xc3\xa9\",\"url_resolved\":\"\",\"url\":\"http://b.example/\",\"codec\":\"ogg\"}]");
    CHECK(got.size() == 1 && got[0].name == L"Caf\x00e9" && got[0].address == L"http://b.example/" && got[0].country.empty() && !got[0].kbps,
          "url when nothing was resolved; missing fields are not needed");
    CHECK(parsed("[]").empty() && parsed("[{}]").empty() && parsed(" [ ] ").empty(), "an empty result");

    for (const char* bad : {"\"name\":5", "\"name\":null", "\"name\":\"\"", "\"name\":\" \\u202e \"", "\"name\":[\"x\"]",
                            "\"url_resolved\":7", "\"url_resolved\":{}", "\"url_resolved\":null,\"url\":null", "\"url_resolved\":\"\"",
                            "\"url_resolved\":\"a.example/x\"", "\"url_resolved\":\"ftp://a.example/\"", "\"url_resolved\":\"file:///C:/x\"",
                            "\"url_resolved\":\"http://user@a.example/\"", "\"url_resolved\":\"http://a.example/\\u0000x\\u0001y\"",
                            "\"codec\":null", "\"codec\":1", "\"codec\":\"FLAC\"", "\"codec\":\"WMA\"", "\"codec\":\"UNKNOWN\"",
                            "\"codec\":\"AAC,H.264\"", "\"codec\":\"\"", "\"hls\":1", "\"hls\":true", "\"hls\":\"0\"", "\"hls\":0.5",
                            "\"lastcheckok\":0", "\"lastcheckok\":\"1\"", "\"lastcheckok\":false"}) {
        got = parsed("[" + station(bad) + "]");
        CHECK(got.empty(), "a station Wasabi cannot use left out");
        if (!got.empty()) printf("  %s\n", bad);
    }
    for (const char* odd : {"\"bitrate\":\"128\"", "\"bitrate\":-1", "\"bitrate\":1.5", "\"bitrate\":99999999999999999999999", "\"bitrate\":null",
                            "\"countrycode\":\"Germany\"", "\"countrycode\":\"d\\n\"", "\"countrycode\":49", "\"hls\":null"}) {
        got = parsed("[" + station(odd) + "]");
        CHECK(got.size() == 1 && (got[0].kbps == 0 || got[0].kbps == 128) && (got[0].country == L"DE" || got[0].country.empty()),
              "an odd figure or country only left empty");
        if (got.size() == 1 && has(std::string(odd), "bitrate")) CHECK(got[0].kbps == 0, "no bit rate");
        if (got.size() == 1 && has(std::string(odd), "countrycode")) CHECK(got[0].country.empty(), "no country");
    }
}

static void damaged() {
    std::string whole = "[" + station("\"x\":[{\"y\":-1.5E-2,\"z\":[true,false,null]}],\"name\":\"\\u00e9\\n\xc3\xa9\"") + "," + station() + "]";
    CHECK(parsed(whole).size() == 2, "the answer that is about to be cut");
    int taken = 0;
    for (size_t size = 0; size < whole.size(); size++) {
        std::vector<Station> out;
        Str why;
        if (parse_stations(whole.substr(0, size), out, why) || !out.empty() || why.empty()) taken++;
    }
    CHECK(!taken, "cut off at any byte: refused");

    for (const char* bad : {"{}", "null", "\"[]\"", "5", "[1]", "[\"a\"]", "[[]]", "[{},]", "[{}{}]", "[{}],", "[] []", "[]x", "<html>",
                            "[{\"a\":}]", "[{\"a\" 1}]", "[{a:1}]", "[{'a':1}]", "[{\"a\":1,}]", "[{\"a\":01}]", "[{\"a\":1.}]", "[{\"a\":.5}]",
                            "[{\"a\":+1}]", "[{\"a\":1e}]", "[{\"a\":-}]", "[{\"a\":tru}]", "[{\"a\":NaN}]", "[{\"a\":\"\\x\"}]",
                            "[{\"a\":\"\\u12g4\"}]", "[{\"a\":\"\x01\"}]", "[{\"a\":\"b\nc\"}]", "[{\"a\":[1,]}]", "\xef\xbb\xbf[]"})
        parsed(bad, false);
    parsed(std::string("[{}]\0", 5), false);
}

static std::string nested(int levels) {  // lists inside a station's field; the answer's list and object are 2 more
    return "[" + station("\"x\":" + std::string(levels, '[') + std::string(levels, ']')) + "]";
}

static void limits() {
    CHECK(parsed(nested(14)).size() == 1, "16 levels");
    parsed(nested(15), false);
    std::string objects = "1";
    for (int i = 0; i < 15; i++) objects = "{\"a\":" + objects + "}";
    parsed("[" + station("\"x\":" + objects) + "]", false);
    parsed(std::string(500000, '['), false);
    parsed("[{\"a\":" + std::string(500000, '['), false);

    auto named = [](int size) { return parsed("[" + station("\"name\":\"" + std::string(size, 'n') + "\"") + "]"); };
    CHECK(named(4096).size() == 1 && named(4096)[0].name.size() == 200, "4,096 characters taken, 200 kept of a name");
    CHECK(named(4097).empty(), "a longer text not used");
    std::string long_ = std::string(5000, 'a');
    CHECK(parsed("[" + station("\"url_resolved\":\"http://a.example/" + long_ + "\"") + "]").empty(), "nor a longer address");
    CHECK(parsed("[" + station("\"favicon\":\"" + long_ + "\",\"" + long_ + "\":1") + "," + station() + "]").size() == 2,
          "a long text that is not used does not spoil the answer");
    std::vector<Station> pair = parsed("[" + station("\"name\":\"" + std::string(199, 'n') + "\\ud83c\\udfb5\"") + "]");
    CHECK(pair.size() == 1 && pair[0].name == Str(199, L'n'), "no half character at the end of a name");

    std::string many = "[";
    for (int i = 0; i < 150; i++) many += (i ? "," : "") + station("\"name\":\"s" + std::to_string(i) + "\"");
    std::vector<Station> got = parsed(many + "]");
    CHECK(got.size() == 100 && got[99].name == L"s99", "at most 100 results");
    CHECK(parsed("[]" + std::string(1024 * 1024 - 2, ' ')).empty(), "1 MB taken");
    parsed("[]" + std::string(1024 * 1024 - 1, ' '), false);
}

static void names() {
    for (const wchar_t* good : {L"de1.api.radio-browser.info", L"FI1.API.Radio-Browser.Info", L"a.b.api.radio-browser.info"})
        CHECK(directory_name(good), "a server of the directory");
    for (const wchar_t* bad : {L"", L"api.radio-browser.info", L".api.radio-browser.info", L"de1.radio-browser.info", L"evilapi.radio-browser.info",
                               L"de1.api.radio-browser.info.evil.example", L"evil.example/x.api.radio-browser.info", L"a..api.radio-browser.info",
                               L"evil.example:80#.api.radio-browser.info", L"user@de1.api.radio-browser.info", L"a b.api.radio-browser.info",
                               L"de1.api.radio-browser.info:81", L"127.0.0.1"}) {
        CHECK(!directory_name(bad), "not a server of the directory");
        if (directory_name(bad)) printf("  %ls\n", bad);
    }
}

static void https() {
    auto kept = directory_rules.address;
    directory_rules.address = nullptr;  // as the program has it; nothing is contacted here
    CHECK(directory_address(L"a.api.radio-browser.info") == L"https://a.api.radio-browser.info", "a server asked over https, and only so");
    directory_rules.address = kept;
}

// ---------------------------------------------------------------- searching

// What the replaced lookup gives, and where each name leads
static std::vector<Str> looked_up;
static std::vector<std::pair<Str, Str>> places;
static std::vector<Str> asked;  // names whose address was wanted
static std::atomic<int> lookups{0};
static DWORD lookup_thread = 0;
static HANDLE hold_lookup = nullptr;

static std::vector<Str> look_up() {
    lookups++;
    lookup_thread = GetCurrentThreadId();
    if (hold_lookup) WaitForSingleObject(hold_lookup, INFINITE);
    return looked_up;
}
static Str place(const Str& name) {
    asked.push_back(name);
    for (const auto& p : places)
        if (p.first == name) return p.second;
    return L"http://127.0.0.1:9/nowhere";
}
// The test server, which stands for the internet: only one port can, so several "servers" are paths on it
static Str at(const net::Server& server, const Str& path = L"") {
    net_rules.outside = server.port;
    Str url = server.url();
    url.pop_back();
    return url + path;
}
static const Str A = L"a.api.radio-browser.info", B = L"b.api.radio-browser.info", C = L"c.api.radio-browser.info",
                 D = L"d.api.radio-browser.info", ALL = L"all.api.radio-browser.info";

static void servers(std::vector<Str> names, std::vector<std::pair<Str, Str>> where) {
    looked_up = names, places = where, asked.clear(), lookups = 0;
}

static HWND window;
static int messages() {
    MSG m;
    int n = 0;
    while (PeekMessageW(&m, window, WM_STATIONS, WM_STATIONS, PM_REMOVE)) n++;
    return n;
}
struct Result {
    bool came = false;
    std::vector<Station> stations;
    Str why;
};
static Result result(Directory& directory) {
    Result r;
    r.came = until([&] { return directory.take(r.stations, r.why); });
    CHECK(r.came, "the search to finish");
    until([] { return !directory_running(); });
    CHECK(messages() == 1, "one message for it");
    Result again;
    CHECK(!directory.take(again.stations, again.why), "the answer to be given once");
    return r;
}
static Result search(Directory& directory, const Str& text, bool genre = false) {
    directory.search(text, genre);
    return result(directory);
}

static std::string good() { return net::answer("200 OK", "[" + station() + "]", "Content-Type: application/json\r\n"); }

static void requests() {
    net::Server server([](net::Conn& c) { c.send(good()); });
    servers({A}, {{A, at(server)}});
    Directory directory(window);
    CHECK(!lookups && !server.count() && !directory_running(), "nothing looked up or sent before a search");
    Result r = search(directory, L"  Jazz & co=1 #?%+/ \x00e9\x4e2d\xd83c\xdfb5\r\n ~-._ ");
    CHECK(r.why.empty() && r.stations.size() == 1 && r.stations[0].name == L"Good", "the answer");
    CHECK(lookups == 1 && lookup_thread != GetCurrentThreadId(), "the lookup not on the window's thread");
    std::string sent = server.request(0);
    CHECK(has(sent, "GET /json/stations/search?name=Jazz%20%26%20co%3D1%20%23%3F%25%2B%2F%20%C3%A9%E4%B8%AD%F0%9F%8E%B5%20~-._"
                    "&limit=100&hidebroken=true&order=clickcount&reverse=true HTTP/1.1\r\n"), "a name search, every special character encoded");
    CHECK(has(sent, "\r\nUser-Agent: Wasabi/2.0.0\r\n") && !has(sent, "Cookie") && !has(sent, "Referer") && !has(sent, "Authorization") &&
              !has(sent, "@"), "nothing about the user sent");

    r = search(directory, L"Rock \x00c9T\x00c9", true);
    CHECK(has(server.request(1), "GET /json/stations/search?tag=rock%20%C3%A9t%C3%A9&limit=100&"), "a genre search, sent in lower case");
    CHECK(lookups == 1 && server.count() == 2, "the servers looked up once");

    search(directory, Str(99, L'a') + L"\xd83c\xdfb5" + Str(500, L'b'));
    CHECK(has(server.request(2), "name=" + std::string(99, 'a') + "&limit"), "a very long text cut, not through a character");

    for (const wchar_t* nothing : {L"", L"   ", L"\x202e\r\n"}) {
        r = search(directory, nothing);
        CHECK(!r.why.empty() && r.stations.empty(), "an empty search answered without asking");
    }
    CHECK(server.count() == 3, "and nothing sent for it");

    Directory fixed(window, at(server));
    r = search(fixed, L"x");
    CHECK(r.why.empty() && server.count() == 4 && lookups == 1, "a given test server asked without a lookup");
}

static void trouble() {
    std::atomic<int> mode{0};
    std::atomic<int> down{0}, failing{0}, rubbish{0}, large{0}, moved{0}, target{0}, working{0};  // requests to each
    net::Server server([&](net::Conn& c) {
        const std::string& r = c.request;
        if (has(r, "GET /moved/")) {
            moved++;  // to a path on this same server, which counts as the internet: only not following keeps it away
            c.send(net::answer("302 Found", "", "Location: /target/x\r\n"));
        } else if (has(r, "GET /target/")) {
            target++;
            c.send(net::answer("200 OK", "[]"));
        } else if (has(r, "GET /down/")) {
            down++;
            c.drop();
        } else if (has(r, "GET /failing/")) {
            failing++;
            c.send(net::answer("500 No", ""));
        } else if (has(r, "GET /rubbish/")) {
            rubbish++;
            c.send(net::answer("200 OK", "<html>"));
        } else if (has(r, "GET /large/")) {
            large++;
            c.send(net::answer("200 OK", "[]" + std::string(1024 * 1024, ' ')));
        } else {
            working++;
            c.send(mode ? net::answer("500 No", "") : net::answer("200 OK", "[]"));
        }
    });
    const Str DOWN = at(server, L"/down"), FAILING = at(server, L"/failing"), RUBBISH = at(server, L"/rubbish"),
              LARGE = at(server, L"/large"), MOVED = at(server, L"/moved"), WORKING = at(server, L"/working");

    struct Case { Str address; std::atomic<int>* count; };
    for (const Case& c : {Case{DOWN, &down}, {FAILING, &failing}, {RUBBISH, &rubbish}, {LARGE, &large}, {MOVED, &moved}}) {
        int before = working, tried = *c.count;
        servers({A, B}, {{A, c.address}, {B, WORKING}});
        Directory directory(window);
        Result r = search(directory, L"x");
        CHECK(r.why.empty() && r.stations.empty(), "the next server's empty result, without an error");
        CHECK(*c.count == tried + 1 && working == before + 1, "a server that fails: the next one tried");
        search(directory, L"y");
        CHECK(*c.count == tried + 1 && working == before + 2 && lookups == 1, "the one that answered asked first after that");
    }

    CHECK(moved == 1 && !target, "a redirect not followed: nothing sent to where it leads");

    servers({A}, {{A, LARGE}});
    Directory alone(window);
    Result r = search(alone, L"x");
    CHECK(has(r.why, L"too large") && r.stations.empty(), "an answer over 1 MB refused");

    servers({A, B, C, D}, {{A, DOWN}, {B, FAILING}, {C, RUBBISH}, {D, WORKING}});
    int before = working, all = server.count();
    Directory directory(window);
    r = search(directory, L"x");
    CHECK(!r.why.empty() && r.stations.empty() && working == before && server.count() == all + 3, "three servers tried and no more");
    search(directory, L"x");
    CHECK(lookups == 2, "none answered: looked up again");

    // A server that stops answering later
    servers({A}, {{A, WORKING}});
    Directory later(window);
    search(later, L"x");
    mode = 1;
    r = search(later, L"x");
    CHECK(has(r.why, L"500"), "the reason given");
    mode = 0;
    search(later, L"x");
    CHECK(lookups == 2, "and the servers looked up again after that");

    servers({L"evil.example", L"a.api.radio-browser.info.evil.example"}, {});
    Directory none(window);
    r = search(none, L"x");
    CHECK(!r.why.empty(), "no usable name: an error");
    CHECK(asked.size() == 1 && asked[0] == ALL, "other names never turned into an address; only the directory's list asked for");

    // A server's name that leads into the home network: this one does not count as the internet
    net::Server home([](net::Conn& c) { c.send(net::answer("200 OK", "[]")); });
    Str inside = home.url();
    inside.pop_back();
    servers({A}, {{A, inside}});
    Directory refusing(window);
    r = search(refusing, L"x");
    CHECK(has(r.why, L"home network") && !home.count(), "a server in the home network not contacted");

    servers({}, {{ALL, inside}});
    Directory asking(window);
    r = search(asking, L"x");
    CHECK(has(r.why, L"home network") && !home.count(), "nor a list of servers there");
}

static void listed() {
    net::Server server([](net::Conn& c) {
        if (has(c.request, "GET /list/json/servers "))
            c.send(net::answer("200 OK", "[{\"ip\":\"1\",\"name\":\"evil.example\"},{\"ip\":\"2\",\"name\":7},{\"ip\":\"3\",\"name\":\"B.api.radio-browser.info.\"},"
                                         "{\"ip\":\"4\",\"name\":\"b.api.radio-browser.info\"}]"));
        else
            c.send(good());
    });
    for (bool replaced : {true, false}) {  // false: the program's own lookup, which asks nothing under only_this_pc
        servers({}, {{ALL, at(server, L"/list")}, {B, at(server)}});
        directory_rules.names = replaced ? look_up : nullptr;
        int before = server.count();
        Directory directory(window);
        Result r = search(directory, L"x");
        CHECK(r.why.empty() && r.stations.size() == 1, "the servers taken from the directory's list");
        CHECK(server.count() == before + 2 && has(server.request(before), "GET /list/json/servers ") &&
                  has(server.request(before + 1), "GET /json/stations/search?"), "the list asked once, then a server on it");
        CHECK(asked.size() == 2 && asked[0] == ALL && asked[1] == B, "only its own names, each once");
    }
    directory_rules.names = look_up;

    std::atomic<int> target{0};
    net::Server moving([&](net::Conn& c) {
        if (has(c.request, "GET /list/json/servers ")) c.send(net::answer("302 Found", "", "Location: /target\r\n"));
        else target++, c.send(net::answer("200 OK", "[{\"name\":\"b.api.radio-browser.info\"}]"));
    });
    servers({}, {{ALL, at(moving, L"/list")}, {B, at(moving)}});
    Directory directory(window);
    Result r = search(directory, L"x");
    CHECK(!r.why.empty() && moving.count() == 1 && !target, "a redirect of the list of servers not followed either");
}

static void many() {
    net::Server server([](net::Conn& c) {
        if (has(c.request, "GET /list/json/servers ")) {
            if (c.wait()) c.send(net::answer("200 OK", "[{\"name\":\"b.api.radio-browser.info\"}]"));
        } else
            c.send(good());
    });
    for (bool list : {false, true}) {  // held: the lookup, then the directory's list of servers
        hold_lookup = list ? nullptr : CreateEventW(nullptr, TRUE, FALSE, nullptr);
        servers(list ? std::vector<Str>{} : std::vector<Str>{A}, {{A, at(server)}, {ALL, at(server, L"/list")}, {B, at(server)}});
        int before = server.count();
        Directory directory(window);
        directory.search(L"s0", false);
        CHECK(until([&] { return list ? server.count() == before + 1 && !server.request(before).empty() : lookups == 1; }), "looking for servers");
        for (int i = 1; i < 20; i++) directory.search(L"s" + std::to_wstring(i), false);
        CHECK(directory_running() == 1, "one thread for twenty searches");
        if (list) server.go();
        else SetEvent(hold_lookup);
        Result r = result(directory);
        CHECK(r.why.empty() && r.stations.size() == 1, "an answer");
        int sent = list ? before + 1 : before;
        CHECK(lookups == 1 && server.count() == sent + 1, "one lookup, one list and one search");
        CHECK(has(server.request(sent), "name=s19&"), "for the last text only");
        if (hold_lookup) CloseHandle(hold_lookup);
        hold_lookup = nullptr;
    }
}

static void cancelling() {
    NetRules usual = net_rules;
    net_rules.answer = net_rules.open = 600000;  // so that only cancelling can close a connection that gets no answer
    net::Server server([](net::Conn& c) {
        if (has(c.request, "name=old")) c.gone();  // never answers
        else c.send(good());
    });
    servers({A}, {{A, at(server)}});
    {
        Directory directory(window);
        directory.search(L"old", false);
        CHECK(until([&] { return !server.request(0).empty(); }), "the first search under way");
        Result r = search(directory, L"new");
        CHECK(r.why.empty() && r.stations.size() == 1, "the new search's answer only");
        CHECK(lookups == 1, "the servers kept although their search was dropped");
        CHECK(until([&] { return server.left >= 2; }) && server.count() == 2, "the old connection closed, and nothing more tried for it");
    }
    {
        int before = server.count(), left = server.left;
        Directory* directory = new Directory(window);
        directory->search(L"old", false);
        CHECK(until([&] { return !server.request(before).empty(); }), "a search under way");
        delete directory;
        CHECK(until([] { return !directory_running(); }), "its thread to end");
        CHECK(until([&] { return server.left > left; }) && server.count() == before + 1, "its connection closed");
        CHECK(!messages(), "no message after it is gone");
    }
    {  // during the lookup, which cannot be stopped: nobody waits for it
        hold_lookup = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        servers({A}, {{A, at(server)}});
        int before = server.count();
        Directory* directory = new Directory(window);
        directory->search(L"x", false);
        CHECK(until([] { return lookups == 1; }), "the lookup under way");
        delete directory;  // would hang here if it waited
        CHECK(directory_running() == 1, "the thread still in the lookup");
        SetEvent(hold_lookup);
        CHECK(until([] { return !directory_running(); }), "it ends afterwards");
        CHECK(server.count() == before && !messages(), "and sends and says nothing");
        CloseHandle(hold_lookup);
        hold_lookup = nullptr;
    }
    net_rules = usual;
}

int wmain(int argc, wchar_t** argv) {
    net_rules.only_this_pc = true;  // first: nothing but 127.0.0.1 from here on
    check::start(argc, argv);
    directory_rules.names = look_up;
    directory_rules.address = place;
    window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    fields();
    damaged();
    limits();
    names();
    https();
    requests();
    trouble();
    listed();
    many();
    cancelling();
    DestroyWindow(window);
    return check::finish("stations_test");
}
