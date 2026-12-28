// Searching the radio station directory radio-browser.info. Everything it sends is untrusted. Nothing is contacted
// before search() is called, and it is only told what was searched for: not what is played.
#pragma once
#include "core.h"

// country: two capital letters, or empty. format: MP3, AAC, AAC+, OGG, OPUS or VORBIS. kbps 0: not said
// address: cleaned by clean_address; play it with Home::Refuse
struct Station { Str name, address, country, format; int kbps = 0; };
constexpr unsigned WM_STATIONS = 0x8008;  // WM_APP + 8: results or an error are ready

// The directory's answer. At most 100 stations; those Wasabi cannot use are left out. false: not a list, why says so
bool parse_stations(const std::string& json, std::vector<Station>&, Str& why);

class Directory {
public:
    Directory(void* window, const Str& server = L"");  // server: only for tests; no contact here
    ~Directory();                                       // cancels, never waits
    Directory(const Directory&) = delete;
    Directory& operator=(const Directory&) = delete;
    void search(const Str& text, bool genre);          // a new search cancels the old one
    // After WM_STATIONS: true once for each search that finished. why empty: the list is the answer (it may be empty)
    bool take(std::vector<Station>&, Str& why);
private:
    struct Shared;
    struct Job;
    Shared* me;
};

// Whether a name is one of the directory's own servers, and where such a server is asked
bool directory_name(const Str& name);
Str directory_address(const Str& name);

// What the tests change. The program never does.
struct DirectoryRules {
    std::vector<Str> (*names)() = nullptr;       // only with net_rules.only_this_pc; null: asked of the DNS
    Str (*address)(const Str& name) = nullptr;   // only with net_rules.only_this_pc; null: https://name
};
inline DirectoryRules directory_rules;
int directory_running();  // tests: search threads that have not ended, at most one for each Directory
