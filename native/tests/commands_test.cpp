// run.ps1: fast links commands shell
// Command line options, their handoff to the open copy (and that of files), and the data folder. Usage as the other
// tests. Messages go only to a hidden window of a class that this run makes up; no Wasabi is looked for or started.
#include "../src/shell.h"
#include "check.h"
#include <cstring>

using namespace check;

static const ULONG_PTR FILES = 0x31465257, COMMANDS = 0x31435257;  // "WRF1", "WRC1"

static std::string show(const Commands& commands) {
    std::string out;
    for (auto& c : commands) out += std::to_string(int(c.verb)) + "=" + std::to_string(c.value) + " ";
    return out;
}

static bool gives(const std::vector<Str>& words, const Commands& expected) {
    Commands got;
    Str why = L"old";
    return parse_commands(words, got, why) && why.empty() && show(got) == show(expected);
}

static bool refused(const std::vector<Str>& words) {
    Commands got{{Verb::Record}};
    Str why;
    return !parse_commands(words, got, why) && got.empty() && !why.empty();
}

static void options() {
    CHECK(gives({L"--play"}, {{Verb::Play}}), "--play");
    CHECK(gives({L"--pause"}, {{Verb::Pause}}), "--pause");
    CHECK(gives({L"--stop"}, {{Verb::Stop}}), "--stop");
    CHECK(gives({L"--next"}, {{Verb::Next}}), "--next");
    CHECK(gives({L"--previous"}, {{Verb::Previous}}), "--previous");
    CHECK(gives({L"--record"}, {{Verb::Record}}), "--record");
    CHECK(gives({L"--stop-recording"}, {{Verb::StopRecording}}), "--stop-recording");
    CHECK(gives({L"--show"}, {{Verb::Show}}), "--show");
    CHECK(gives({L"--volume=0"}, {{Verb::Volume, 0}}) && gives({L"--volume=100"}, {{Verb::Volume, 100}}), "volume 0 and 100");
    CHECK(gives({L"--volume=007"}, {{Verb::Volume, 7}}), "leading zeros");
    CHECK(gives({L"--sleep=0"}, {{Verb::Sleep, 0}}) && gives({L"--sleep=1440"}, {{Verb::Sleep, 1440}}), "sleep 0 and a day");
    CHECK(gives({}, {}) && gives({L"", L"C:\\a.mp3", L"record", L"50", L"a--record"}, {}), "file names are not options");
    CHECK(gives({L"--add", L"C:\\a.mp3"}, {}), "Explorer's --add to pass");
    CHECK(gives({L"--Play"}, {{Verb::Play}}) && gives({L"--VOLUME=30"}, {{Verb::Volume, 30}}) &&
              gives({L"--Stop-Recording", L"--stop-recording"}, {{Verb::StopRecording}}), "capitals to be taken");
    CHECK(gives({L"--show", L"--sleep=5", L"--record", L"--stop", L"--next", L"C:\\a.mp3", L"--volume=30"},
                {{Verb::Volume, 30}, {Verb::Next}, {Verb::Stop}, {Verb::Record}, {Verb::Sleep, 5}, {Verb::Show}}),
          "one order of carrying out, whatever the order typed");
    CHECK(gives({L"--record", L"--record"}, {{Verb::Record}}), "--record twice to stay --record: nothing toggles");
    CHECK(gives({L"--stop-recording", L"--stop-recording"}, {{Verb::StopRecording}}), "the same for stopping");
    CHECK(gives({L"--volume=5", L"--volume=5"}, {{Verb::Volume, 5}}), "the same value twice");

    for (const wchar_t* bad : {L"--volume=101", L"--volume=-1", L"--volume=+5", L"--volume=", L"--volume= 5", L"--volume=5 ",
                               L"--volume=5x", L"--volume=0x10", L"--volume=5.5", L"--volume=\xFF15", L"--volume=99999999999999999999",
                               L"--sleep=1441", L"--sleep=", L"--sleep=-5", L"--sleep=4294967296",
                               L"--volume", L"--sleep", L"--recrod", L"--record=1", L"--record ", L"--records",
                               L"--recor", L"--", L"-", L"-record", L"-intro.mp3", L"--register", L"--add=1"}) {
        CHECK(refused({bad}), "a bad option or value to be refused");
        CHECK(refused({L"--record", bad}) && refused({bad, L"--record"}), "and nothing else on the line to be done");
    }
    CHECK(refused({Str(L"--volume=5\0x", 12)}), "a value with a zero in it");
    CHECK(refused({L"--play", L"--pause"}) && refused({L"--play", L"--stop"}) && refused({L"--next", L"--previous"}), "contradictions");
    CHECK(refused({L"--record", L"--stop-recording"}) && refused({L"--stop-recording", L"--record"}), "record and stop recording");
    CHECK(refused({L"--volume=1", L"--volume=2"}) && refused({L"--sleep=1", L"--sleep=0"}), "two values");
    Commands got;
    Str why;
    parse_commands({L"--" + Str(100000, L'a')}, got, why);
    CHECK(why.find(Str(58, L'a')) != Str::npos && why.find(Str(59, L'a')) == Str::npos && why.size() < 600,
          "a very long word to be cut short");

    auto reason = [](const std::vector<Str>& words) {
        Commands none;
        Str said;
        parse_commands(words, none, said);
        return said;
    };
    const Str list = reason({L"--help"});
    CHECK(!list.compare(0, 8, L"Options:") && reason({L"--play", L"--HELP"}) == list, "--help to give the list");
    for (const wchar_t* one : {L"--play", L"--pause", L"--stop", L"--next", L"--previous", L"--record", L"--stop-recording",
                               L"--show", L"--volume=", L"--sleep=", L"--help"})
        CHECK(list.find(Str(L"\n") + one) != Str::npos, "every option to be listed");
    CHECK(reason({L"--Pley"}) == L"Wasabi does not know \"--Pley\". Nothing was done.\n\n" + list, "what was mistyped");
    CHECK(reason({L"--volume"}) == L"Add a number: --volume=50" && reason({L"--Sleep"}) == L"Add a number: --sleep=30",
          "a number to be asked for");
    CHECK(list.find(L"\n--play: play\n") != Str::npos && list.find(L"--volume=50: set the volume") != Str::npos, "what each does");
    CHECK(reason({L"--volume=101"}) == L"Volume must be 0 to 100", "the volumes there are");
    CHECK(reason({L"--sleep=1441"}) == L"Sleep must be 0 to 1440 minutes", "the sleep times there are");
    CHECK(reason({L"--play", L"--pause"}) == L"--play and --pause cannot be used together", "which two");
    CHECK(reason({L"--volume=1", L"--next", L"--volume=2"}) == L"--volume=1 and --volume=2 cannot be used together", "two values");
}

// The bytes by hand: a count, then verb and value, 32 bits each, low byte first
static std::string message(const std::vector<std::pair<int, int>>& pairs, unsigned count) {
    std::string out = le(count, 4);
    for (auto& [verb, value] : pairs) out += le(unsigned(verb), 4) + le(unsigned(value), 4);
    return out;
}
static std::string message(const std::vector<std::pair<int, int>>& pairs) { return message(pairs, unsigned(pairs.size())); }

static bool taken(const std::string& bytes) {
    Commands got{{Verb::Record}};
    const bool good = unpack_commands(bytes.data(), bytes.size(), got);
    if (!good) CHECK(got.empty(), "no commands left from a refused message");
    return good;
}

static void bytes() {
    const Commands full{{Verb::Volume, 100}, {Verb::Previous}, {Verb::Pause}, {Verb::StopRecording}, {Verb::Sleep, 1440}, {Verb::Show}};
    const std::string packed = pack_commands(full);
    CHECK(packed == message({{0, 100}, {1, 0}, {4, 0}, {7, 0}, {8, 1440}, {9, 0}}), "the bytes as written by hand");
    Commands back;
    CHECK(unpack_commands(packed.data(), packed.size(), back) && show(back) == show(full), "the same commands back");
    CHECK(pack_commands({{Verb::Volume, 30}, {Verb::Record}}) == message({{0, 30}, {6, 0}}), "volume and record");
    for (int verb = 0; verb <= 9; verb++) CHECK(taken(message({{verb, 0}})), "every verb");

    for (size_t n = 0; n < packed.size(); n++) CHECK(!taken(packed.substr(0, n)), "a truncated message to be refused");
    CHECK(!taken(packed + '\0') && !taken(packed + std::string(8, '\0')), "bytes left over");
    CHECK(!taken(message({})), "no commands");
    CHECK(!taken(message({{0, 1}, {1, 0}, {3, 0}, {6, 0}, {8, 1}, {9, 0}, {9, 0}})), "more commands than there are kinds");
    CHECK(!taken(message({{3, 0}}, 2)) && !taken(message({{3, 0}, {9, 0}}, 1)), "a count that is not the size");
    // 0x20000001 times 8, in 32 bits, is 8
    CHECK(!taken(message({{3, 0}}, 0x20000001u)) && !taken(message({{3, 0}}, 0xFFFFFFFFu)), "a huge count");
    CHECK(!taken(message({{3, 0}}) + std::string(1 << 20, '\0')), "an oversized message");
    CHECK(!unpack_commands(packed.data(), size_t(-1), back) && !unpack_commands(nullptr, packed.size(), back), "a false size, no data");
    CHECK(!taken(message({{-1, 0}})) && !taken(message({{10, 0}})) && !taken(message({{0x7FFFFFFF, 0}})), "no such verb");
    CHECK(!taken(message({{0, 101}})) && !taken(message({{0, -1}})), "volume out of range");
    CHECK(!taken(message({{8, 1441}})) && !taken(message({{8, -1}})), "sleep out of range");
    CHECK(!taken(message({{6, 1}})) && !taken(message({{3, -1}})), "a value where there is none");
    CHECK(!taken(message({{3, 0}, {4, 0}})) && !taken(message({{6, 0}, {7, 0}})) && !taken(message({{6, 0}, {6, 0}})), "one of each kind");
    CHECK(!taken(message({{9, 0}, {6, 0}})), "another order");

    CHECK(pack_commands({}).empty() && pack_commands({{Verb::Volume, 101}}).empty() && pack_commands({{Verb(99)}}).empty() &&
              pack_commands({{Verb::Play}, {Verb::Stop}}).empty(), "nothing packed that would be refused");
}

static bool received(ULONG_PTR marker, const std::string& data, Commands& got) {
    COPYDATASTRUCT copy{marker, DWORD(data.size()), const_cast<char*>(data.data())};
    got = {{Verb::Record}};
    return received_commands(reinterpret_cast<long long>(&copy), got);
}

static void markers() {
    const std::string packed = pack_commands({{Verb::Play}});
    Commands got;
    CHECK(received(COMMANDS, packed, got) && show(got) == show({{Verb::Play}}), "commands with their marker");
    for (ULONG_PTR marker : {ULONG_PTR(0), FILES, FILES + 1, COMMANDS + 1, COMMANDS - 1})
        CHECK(!received(marker, packed, got) && got.empty(), "another marker to be refused");
    CHECK(!received(COMMANDS, packed.substr(0, 11), got) && got.empty(), "a truncated message");
    CHECK(!received(COMMANDS, "", got), "an empty message");
    COPYDATASTRUCT none{COMMANDS, 12, nullptr};
    CHECK(!received_commands(reinterpret_cast<long long>(&none), got) && !received_commands(0, got), "no data");
    // What would be a good list of files, with the marker of commands, and the other way round
    COPYDATASTRUCT crossed{COMMANDS, 4, const_cast<char*>("\0\0\0\0")};
    CHECK(!received_commands(reinterpret_cast<long long>(&crossed), got), "a list of files is not commands");
    // A list of one good path: files with their marker, never with that of commands
    std::string list = le(1, 4);
    for (const char c : std::string("C:\\a.mp3") + '\0') list += le(static_cast<unsigned char>(c), 2);
    std::vector<Str> paths;
    COPYDATASTRUCT good{FILES, DWORD(list.size()), list.data()};
    CHECK(received_files(reinterpret_cast<long long>(&good), paths) && paths == std::vector<Str>{L"C:\\a.mp3"}, "a good list of files");
    COPYDATASTRUCT other{COMMANDS, DWORD(list.size()), list.data()};
    CHECK(!received_files(reinterpret_cast<long long>(&other), paths) && paths.empty(), "no files with the marker of commands");
}

// The open copy, as far as it matters here
static bool old_copy = false, add_only = false;
static int messages = 0;
static Commands arrived;
static std::vector<Str> files;

static LRESULT CALLBACK proc(HWND window, UINT m, WPARAM w, LPARAM l) {
    if (m != WM_COPYDATA) return DefWindowProcW(window, m, w, l);
    messages++;
    if (received_files(l, files, &add_only)) return TRUE;
    return !old_copy && received_commands(l, arrived);
}

static void handoff() {
    const Str name = L"WasabiTestCommands-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    WNDCLASSW c{};
    c.lpfnWndProc = proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = name.c_str();
    RegisterClassW(&c);
    HWND window = CreateWindowExW(0, name.c_str(), L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, c.hInstance, nullptr);  // never shown
    CHECK(window && FindWindowW(name.c_str(), nullptr) == window, "the test's own window");
    if (!window) return;

    CHECK(send_commands(name.c_str(), {{Verb::Volume, 40}, {Verb::Pause}}), "commands to be accepted");
    CHECK(show(arrived) == show({{Verb::Volume, 40}, {Verb::Pause}}), "and to arrive as sent");
    messages = 0;
    CHECK(!send_commands(name.c_str(), {}) && !send_commands(name.c_str(), {{Verb::Volume, 101}}) && !messages, "nothing bad is sent");

    const std::vector<Str> paths{L"C:\\Music\\a b.mp3", L"\\\\server\\share\\c.flac"};
    CHECK(send_to_first(name.c_str(), paths) && files == paths && !add_only, "files handed over to play");
    CHECK(send_to_first(name.c_str(), paths, true) && files == paths && add_only, "files handed over to add");
    CHECK(send_to_first(name.c_str(), {}) && files.empty() && !add_only, "no files: just show");

    old_copy = true;
    CHECK(!send_commands(name.c_str(), {{Verb::Play}}), "an older open copy to refuse commands");
    CHECK(send_to_first(name.c_str(), paths) && files == paths, "and still to take files");
    DestroyWindow(window);
}

// An open copy that hangs: its window has a thread of its own, which does not answer until it is let go
struct Hung {
    Str name;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr), release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HWND window = nullptr;
    int copies = 0;
};
static Hung* hung = nullptr;

static LRESULT CALLBACK hung_proc(HWND window, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_COPYDATA) {
        hung->copies++;
        WaitForSingleObject(hung->release, 60000);
        return TRUE;
    }
    if (m == WM_DESTROY) PostQuitMessage(0);
    return DefWindowProcW(window, m, w, l);
}

static DWORD WINAPI hung_thread(void*) {
    WNDCLASSW c{};
    c.lpfnWndProc = hung_proc;
    c.hInstance = GetModuleHandleW(nullptr);
    c.lpszClassName = hung->name.c_str();
    RegisterClassW(&c);
    hung->window = CreateWindowExW(0, c.lpszClassName, L"", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, c.hInstance, nullptr);  // never shown
    SetEvent(hung->ready);
    MSG m;
    while (hung->window && GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
    return 0;
}

static void hanging() {
    Hung it;
    it.name = L"WasabiTestHung-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    hung = &it;
    HANDLE thread = CreateThread(nullptr, 0, hung_thread, nullptr, 0, nullptr);
    const bool there = thread && WaitForSingleObject(it.ready, 60000) == WAIT_OBJECT_0 && it.window &&
                       FindWindowW(it.name.c_str(), nullptr) == it.window;
    CHECK(there, "the test's own window on a second thread");
    if (!there) return;
    CHECK(!send_commands(it.name.c_str(), {{Verb::Play}}), "no success from a copy that does not answer");
    SetEvent(it.release);
    SendMessageW(it.window, WM_NULL, 0, 0);  // returns after everything sent before it has been handled
    CHECK(it.copies <= 1, "the message not to be sent again");
    PostMessageW(it.window, WM_CLOSE, 0, 0);
    CHECK(WaitForSingleObject(thread, 60000) == WAIT_OBJECT_0, "the second thread to end");
    CloseHandle(thread), CloseHandle(it.ready), CloseHandle(it.release);
}

static std::string lines(const std::vector<Str>& all) {
    std::string out;
    for (auto& one : all) out.append(reinterpret_cast<const char*>(one.data()), one.size() * 2), out.append("\n\0", 2);
    return out;
}

// This program again, with a command line of our choosing; it writes what it reads from it
static void command_line(const Str& folder) {
    wchar_t exe[1024] = {};
    GetModuleFileNameW(nullptr, exe, 1024);
    const Str out = folder + L"\\words.bin";
    SetEnvironmentVariableW(L"WASABI_TEST_WORDS", out.c_str());
    Str line = L"\"" + Str(exe) + L"\" --add \"C:\\Music\\a b.mp3\" --volume=5 \"\" C:\\c.wav";
    STARTUPINFOW how{};
    how.cb = sizeof how;
    PROCESS_INFORMATION child{};
    const bool started = CreateProcessW(exe, line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &how, &child);
    CHECK(started, "the test to be able to start itself");
    SetEnvironmentVariableW(L"WASABI_TEST_WORDS", nullptr);
    if (!started) return;
    CHECK(WaitForSingleObject(child.hProcess, 60000) == WAIT_OBJECT_0, "the second program to end");
    CloseHandle(child.hThread), CloseHandle(child.hProcess);
    CHECK(get(out) == lines({L"--add", L"C:\\Music\\a b.mp3", L"--volume=5", L"", L"C:\\c.wav"}) + "|" +
                          lines({L"C:\\Music\\a b.mp3", L"C:\\c.wav"}),
          "all words for the options, and only the files as files");
}

static void folders(const Str& folder) {
    const Str app = folder + L"\\app", exe = app + L"\\Wasabi.exe", beside = app + L"\\Wasabi data";
    const Str appdata = folder + L"\\roaming", usual = appdata + L"\\Workstation", own = folder + L"\\own";
    CreateDirectoryW(app.c_str(), nullptr);
    CHECK(data_folder(exe, L"", appdata, false) == usual && !exists(beside) && !exists(usual), "APPDATA, and nothing created");
    put(beside, "a file, not a folder");
    CHECK(data_folder(exe, L"", appdata, false) == usual, "a file of that name not to count");
    DeleteFileW(beside.c_str());
    CHECK(CreateDirectoryW(beside.c_str(), nullptr), "the test to be able to make its folder");
    CHECK(data_folder(exe, L"", appdata, false) == beside, "the folder beside the program before APPDATA");
    CHECK(data_folder(exe, own, appdata, true) == own, "RECORDER_DATA before the folder beside the program");
    CHECK(data_folder(exe, own, appdata, false) == own, "a given RECORDER_DATA never passed over");
    CHECK(data_folder(exe, L"", appdata, true).empty(), "testing never to reach the user's folders");
    CHECK(data_folder(L"Wasabi.exe", L"", appdata, false) == usual, "no folder in the program's path: not portable");
}

int wmain(int argc, wchar_t** argv) {
    wchar_t words[1024] = {};
    if (GetEnvironmentVariableW(L"WASABI_TEST_WORDS", words, 1024)) {  // the second program of command_line
        if (under_temp(words) || under_temp(Str(words).substr(0, Str(words).find_last_of(L'\\'))))
            put(words, lines(command_line_words()) + "|" + lines(command_line_files()));
        return 0;
    }
    const Str folder = start(argc, argv);
    options();
    bytes();
    markers();
    handoff();
    hanging();
    command_line(folder);
    folders(folder);
    return finish("commands_test");
}
