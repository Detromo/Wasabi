// Command line options and the portable folder. See commands.h.
#include "commands.h"
#include <windows.h>
#include <cstdint>
#include <cstring>

constexpr int MAX_SLEEP = 1440, KINDS = 6;  // a day; how many commands there can be at once

static int kind(Verb verb) {  // two of one kind contradict each other
    static constexpr int kinds[] = {0, 1, 1, 2, 2, 2, 3, 3, 4, 5};
    return kinds[int(verb)];
}

static int most(Verb verb) { return verb == Verb::Volume ? 100 : verb == Verb::Sleep ? MAX_SLEEP : 0; }

// Digits only: no sign, space or other base
static bool number(const wchar_t* text, int limit, int& value) {
    value = 0;
    if (!*text) return false;
    for (; *text; text++) {
        if (*text < '0' || *text > '9') return false;
        value = value * 10 + (*text - '0');
        if (value > limit) return false;  // also stops long numbers before they overflow
    }
    return true;
}

bool parse_commands(const std::vector<Str>& words, Commands& commands, Str& why) {
    static constexpr struct { const wchar_t* name; Verb verb; } options[] = {
        {L"--volume=", Verb::Volume}, {L"--previous", Verb::Previous}, {L"--next", Verb::Next}, {L"--play", Verb::Play},
        {L"--pause", Verb::Pause}, {L"--stop", Verb::Stop}, {L"--record", Verb::Record},
        {L"--stop-recording", Verb::StopRecording}, {L"--sleep=", Verb::Sleep}, {L"--show", Verb::Show}};
    static constexpr wchar_t list[] =
        L"Options:\n--play: play\n--pause: pause\n--stop: stop the music\n--next: next song\n--previous: song before\n"
        L"--record: start recording\n--stop-recording: end the recording\n--show: bring the window up\n"
        L"--volume=50: set the volume, 0 to 100\n--sleep=30: stop the music in 30 minutes (0: off)\n--help: this list";
    commands.clear();
    why.clear();
    auto refuse = [&](const Str& reason) {
        commands.clear();
        why = reason;
        return false;
    };
    std::vector<Str> said;  // the word of each command
    for (const Str& word : words) {
        if (word.empty() || word[0] != '-') continue;
        Str low = word;
        for (wchar_t& c : low)
            if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
        if (low == L"--add") continue;
        if (low == L"--help") return refuse(list);
        const Command* found = nullptr;
        Command command{};
        for (auto& [name, verb] : options) {
            const size_t length = wcslen(name);
            const bool valued = name[length - 1] == '=';
            if (valued ? low.compare(0, length, name) != 0 : low != name) continue;
            command = {verb, 0};
            if (valued && (low.find(L'\0') != Str::npos || !number(low.c_str() + length, most(verb), command.value)))
                return refuse(verb == Verb::Volume ? L"Volume must be 0 to 100" : L"Sleep must be 0 to 1440 minutes");
            found = &command;
            break;
        }
        if (!found && (low == L"--volume" || low == L"--sleep"))
            return refuse(low == L"--volume" ? L"Add a number: --volume=50" : L"Add a number: --sleep=30");
        if (!found) return refuse(L"Wasabi does not know \"" + word.substr(0, 60) + L"\". Nothing was done.\n\n" + list);
        size_t at = 0;
        while (at < commands.size() && kind(commands[at].verb) < kind(command.verb)) at++;
        if (at == commands.size() || kind(commands[at].verb) != kind(command.verb))
            commands.insert(commands.begin() + at, command), said.insert(said.begin() + at, word.substr(0, 60));
        else if (commands[at].verb != command.verb || commands[at].value != command.value)
            return refuse(said[at] + L" and " + word.substr(0, 60) + L" cannot be used together");
    }
    return true;
}

// The message is the number of commands, then for each its verb and its value, all 32 bits.
std::string pack_commands(const Commands& commands) {
    std::string bytes;
    auto put = [&](int32_t n) { bytes.append(reinterpret_cast<const char*>(&n), 4); };
    put(int32_t(commands.size()));
    for (auto& [verb, value] : commands) put(int32_t(verb)), put(value);
    Commands back;
    return unpack_commands(bytes.data(), bytes.size(), back) ? bytes : std::string();
}

bool unpack_commands(const void* data, size_t size, Commands& commands) {
    commands.clear();
    int32_t count = 0;
    if (!data || size < 4) return false;
    memcpy(&count, data, 4);
    if (count < 1 || count > KINDS || size != 4 + 8 * size_t(count)) return false;
    Commands found;
    for (int i = 0, last = -1; i < count; i++) {
        int32_t pair[2];
        memcpy(pair, static_cast<const char*>(data) + 4 + 8 * i, 8);
        if (pair[0] < 0 || pair[0] > int(Verb::Show)) return false;
        const Verb verb = Verb(pair[0]);
        if (kind(verb) <= last || pair[1] < 0 || pair[1] > most(verb)) return false;
        last = kind(verb);
        found.push_back({verb, pair[1]});
    }
    commands = std::move(found);
    return true;
}

Str data_folder(const Str& exe, const Str& recorder_data, const Str& appdata, bool testing) {
    if (testing || !recorder_data.empty()) return recorder_data;  // never fall back from a test folder to the user's
    const size_t slash = exe.find_last_of(L"\\/");
    if (slash != Str::npos) {
        Str beside = exe.substr(0, slash + 1) + L"Wasabi data";
        const DWORD found = GetFileAttributesW(beside.c_str());
        if (found != INVALID_FILE_ATTRIBUTES && found & FILE_ATTRIBUTE_DIRECTORY) return beside;
    }
    return appdata + L"\\Workstation";
}
