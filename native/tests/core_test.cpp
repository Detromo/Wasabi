// run.ps1: fast links core cue tags
// Files, names, settings, bookmarks, playlist, queue and tags (core.cpp, tags.cpp). Usage: core_test.exe <temp folder>
// recycle() is left out on purpose: it would put files in the user's Recycle Bin.
#include <algorithm>
#include <set>
#include <vector>
#include "../src/app.h"  // only its inline decisions: no window, no sound device
#include "../src/core.h"
#include "check.h"

using namespace check;

static Str dir;  // everything is made in here

static Str folder(const Str& name) {
    Str path = dir + L"\\" + name;
    CreateDirectoryW(path.c_str(), nullptr);
    return path;
}

static void age(const Str& path, int seconds) {  // sets the modification time: a fixed day plus this many seconds
    uint64_t ticks = 133000000000000000ull + uint64_t(seconds) * 10000000;
    FILETIME time{DWORD(ticks), DWORD(ticks >> 32)};
    HANDLE h = CreateFileW(path.c_str(), FILE_WRITE_ATTRIBUTES, 7, nullptr, OPEN_EXISTING, 0, nullptr);
    SetFileTime(h, nullptr, nullptr, &time);
    CloseHandle(h);
}

static Str names(Playlist& list, const std::vector<TrackId>& ids) {  // "a b c"
    Str out;
    for (TrackId id : ids) out += (out.empty() ? L"" : L" ") + list.at(id).stem();
    return out;
}

static void texts() {
    CHECK(exact(62.345) == L"1:02.345", "62.345 s to be written 1:02.345");
    CHECK(exact(-1) == L"end", "a negative time to be written as end");
    CHECK(clock_text(62.9) == L"1:02", "the clock to drop the part of a second");
    CHECK(clock_text(UNKNOWN) == L"" && clock_text(UNREADABLE) == L"--:--", "an empty clock before reading, --:-- for unreadable");
    CHECK(long_time(3723) == L"1:02:03" && long_time(123) == L"2:03", "hours shown only when there are some");
    CHECK(parse_time(L"83") == 83 && parse_time(L"1:23.5") == 83.5 && parse_time(L"1:02:03") == 3723, "typed times to be read");
    for (const wchar_t* bad : {L"", L"abc", L":5", L"1:2:3:4", L"1.2.3", L"-5"})
        CHECK(parse_time(bad) == -1, "nonsense typed as a time to be refused");
    for (const wchar_t* yes : {L"a.wav", L"a.MP3", L"x\\b.Flac", L"a.b.ogg", L"a.m4a", L"a.aac", L"a.wma", L"a.aiff", L"a.Opus"})
        CHECK(is_audio(yes), "a known audio ending to count as audio");
    for (const wchar_t* no : {L"a.wa", L".mp3", L"a", L"a.mp3x", L"d.mp3\\a", L"", L"a.", L"a.txt", L"a.cue", L"a.pls"})
        CHECK(!is_audio(no), "anything else not to count as audio");
    Track t;
    t.path = L"C:\\m\\a.b.mp3";
    CHECK(t.name() == L"a.b.mp3" && t.stem() == L"a.b" && t.label() == L"a.b", "name, stem and label from the path");
    t.tags.title = L"T";
    CHECK(t.label() == L"T", "the title as label when there is no artist");
    t.tags.artist = L"A";
    CHECK(t.label() == L"A - T", "Artist - Title as label");
}

static void renaming() {
    Str here = folder(L"rename"), a = here + L"\\a.WAV", b = here + L"\\b.WAV", error;
    put(a, "A");
    put(b, "B");
    CHECK(rename_file(a, L"b", error).empty() && error == L"That name is already taken", "renaming onto another file to be refused");
    CHECK(get(a) == "A" && get(b) == "B", "both files untouched after the refused rename");
    for (const wchar_t* name : {L"", L"   "})
        CHECK(rename_file(a, name, error).empty() && error == L"Type a name", "an empty name to be refused");
    for (const wchar_t* name : {L"a/b", L"a\\b", L"..\\x", L"a:b", L"a*", L"q?", L"a\"", L"<", L">", L"a|b", L"a\tb"})
        CHECK(rename_file(a, name, error).empty() && error.starts_with(L"Not allowed"), "a forbidden character to be refused");
    for (const wchar_t* name : {L"con", L"NUL", L"Prn", L"aux.txt", L"com1", L"LPT9", L"nul .a", L"CONOUT$"})
        CHECK(rename_file(a, name, error).empty() && error == L"Windows reserves that name", "a device name to be refused");
    CHECK(get(a) == "A", "the file untouched after all the refused names");
    CHECK(rename_file(a, L"  new name  ", error) == here + L"\\new name.WAV" && error.empty(), "spaces trimmed, the ending kept");
    CHECK(!exists(a) && get(here + L"\\new name.WAV") == "A", "the renamed file to keep its content");
    CHECK(rename_file(here + L"\\new name.WAV", L"COM10", error) == here + L"\\COM10.WAV", "COM10 to be an ordinary name");
    CHECK(rename_file(here + L"\\none.wav", L"x", error).empty() && error.starts_with(L"Cannot rename: "), "an error for a missing file");
}

static void env_file() {
    Str env = dir + L"\\test.env";
    wchar_t profile[1024] = {};
    GetEnvironmentVariableW(L"USERPROFILE", profile, 1024);
    CHECK(long_path(profile) == dir + L"\\profile", "run.ps1 to give a USERPROFILE inside the data folder");
    Str usual = Str(profile) + L"\\Documents\\Recordings";
    auto from = [&](const std::string& text) {
        put(env, text);
        return recordings_dir(env);
    };
    CHECK(recordings_dir(dir + L"\\no.env") == usual, "Documents\\Recordings when there is no .env");
    CHECK(from("A=1\nRECORDINGS_DIR=\n") == usual, "Documents\\Recordings when the setting is empty");
    CHECK(from("#RECORDINGS_DIR=C:\\a\r\n") == usual, "a commented-out setting to be ignored");
    CHECK(from("\xEF\xBB\xBFRECORDINGS_DIR = \"D:/r r/\" \r\nx") == L"D:\\r r", "quotes, spaces, BOM and slashes to be handled");
    SetEnvironmentVariableW(L"WASABI_TEST_BASE", L"C:\\base");
    CHECK(from("RECORDINGS_DIR=%WASABI_TEST_BASE%\\x") == L"C:\\base\\x", "%NAME% to be replaced");
    CHECK(from("RECORDINGS_DIR=${WASABI_TEST_BASE}/x") == L"C:\\base\\x", "${NAME} to be replaced");
}

static void settings() {
    Str file = dir + L"\\data\\sub\\recorder.json";
    auto load = [&](const std::string& text) {
        Str made = dir + L"\\settings.json";
        put(made, text);
        Settings s;
        s.volume = 5, s.skin = L"left over";  // load() must not keep what was there
        s.load(made);
        return s;
    };
    Settings none;
    none.volume = 5;
    none.load(dir + L"\\no.json");
    CHECK(none.volume == 70 && none.repeat == L"off" && none.speed == 1 && none.list_height == 190, "defaults when the file is missing");
    for (const char* damaged : {"", "nonsense", "{\"volume\": 30", "{\"volume\": 30,}", "[1,2]", "{\"volume\": 30} x", "\xFF\xFE{"})
        CHECK(load(damaged).volume == 70 && load(damaged).skin == L"Glass Classic", "a damaged file to give the defaults, all of them");

    CHECK(load("{\"volume\": 0}").volume == 0 && load("{\"volume\": 100}").volume == 100, "volume 0 and 100 to be accepted");
    CHECK(load("{\"volume\": 101}").volume == 70 && load("{\"volume\": -1}").volume == 70, "volume outside 0..100 to give 70");
    CHECK(load("{\"volume\": \"9\"}").volume == 70 && load("{\"volume\": 9.5}").volume == 70, "a volume of the wrong type to give 70");
    CHECK(load("{\"list_height\": 99}").list_height == 190 && load("{\"list_height\": 3000}").list_height == 190, "list height outside 100..2999 to give 190");
    CHECK(load("{\"list_height\": 100}").list_height == 100, "list height 100 to be accepted");
    CHECK(load("{\"preamp\": 12}").preamp == 12 && load("{\"preamp\": 13}").preamp == 0 && load("{\"preamp\": -13}").preamp == 0, "preamp limited to -12..12");
    CHECK(load("{\"balance\": -100}").balance == -100 && load("{\"balance\": 101}").balance == 0, "balance limited to -100..100");
    CHECK(load("{\"last_at\": -1}").last_at == 0, "a negative position to give 0");
    CHECK(load("{\"speed\": 1.5}").speed == 1.5 && load("{\"speed\": 3.0}").speed == 1, "only the offered speeds");
    CHECK(load("{\"repeat\": \"all\"}").repeat == L"all" && load("{\"repeat\": \"twice\"}").repeat == L"off", "only off, all or one for repeat");
    CHECK(load("{\"sort\": \"name|date\"}").sort == L"name" && load("{\"visual\": \"x\"}").visual == L"spectrum", "unknown choices to give the default");
    CHECK(load("{\"eq_bands\": [12,-12,0,0,0,0,0,0,0,1]}").eq_bands[1] == -12, "ten levels within 12 dB to be accepted");
    for (const char* bad : {"{\"eq_bands\": [13,0,0,0,0,0,0,0,0,0]}", "{\"eq_bands\": [1,1,1,1,1,1,1,1,1]}", "{\"eq_bands\": [1.5,0,0,0,0,0,0,0,0,0]}"}) {
        Settings s = load(bad);
        CHECK(std::all_of(s.eq_bands, s.eq_bands + BANDS, [](int v) { return v == 0; }), "bad equalizer levels to give a flat equalizer");
    }
    Settings mixed = load("{\"volume\": 500, \"unknown\": {\"a\": [1]}, \"shuffle\": true}");
    CHECK(mixed.volume == 70 && mixed.shuffle, "one bad or unknown value not to spoil the others");

    Settings s;
    s.x = -5, s.volume = 33, s.speed = 0.75, s.folder = L"C:\\Música \"a\" \u65E5", s.eq_bands[9] = -7, s.fade = false;
    CHECK(s.save(file), "settings to be saved, making the folders");
    Settings back;
    back.load(file);
    CHECK(back.x == -5 && back.volume == 33 && back.speed == 0.75 && back.folder == s.folder && back.eq_bands[9] == -7 && !back.fade,
          "settings to read back as saved");
    CHECK(!exists(file + L".tmp"), "no temporary file left after saving");
    std::string whole = get(file);
    put(file, whole.substr(0, whole.size() / 2));
    back.load(file);
    CHECK(back.volume == 70 && back.folder.empty(), "half a settings file to give the defaults");
    put(file, whole);
    HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    s.volume = 44;
    CHECK(!s.save(file), "a save that cannot replace the file to be reported as failed");
    CloseHandle(held);
    CHECK(get(file) == whole && !exists(file + L".tmp"), "the old settings intact after a failed save");
}

static void new_settings() {
    const std::pair<const char*, bool Settings::*> added[] = {
        {"album_gain", &Settings::album_gain},       {"leveller", &Settings::leveller},   {"record_flac", &Settings::record_flac},
        {"record_stereo", &Settings::record_stereo}, {"record_48k", &Settings::record_48k}, {"record_playing", &Settings::record_playing}};
    Str file = dir + L"\\new settings.json";
    Settings s;
    put(file, "{\"volume\": 33, \"fade\": false}");  // as an earlier version wrote it
    s.load(file);
    for (const auto& [name, field] : added) CHECK(!(s.*field), "settings from before to load with the new choices off");
    CHECK(s.volume == 33 && !s.fade, "settings from before to keep what they said");
    for (const auto& [name, field] : added) {
        put(file, std::string("{\"") + name + "\": true}");
        s.load(file);
        int on = 0;
        for (const auto& other : added) on += s.*other.second;
        CHECK(s.*field && on == 1, "each new setting to load under its own name");
        s = Settings();
        s.*field = true;
        CHECK(s.save(file), "settings to be saved");
        Settings back;
        back.load(file);
        CHECK(back.*field, "each new setting to read back as saved");
        for (const char* bad : {"1", "\"true\"", "null", "[true]"}) {
            put(file, std::string("{\"volume\": 33, \"") + name + "\": " + bad + "}");
            s.load(file);
            CHECK(!(s.*field) && s.volume == 33, "a damaged new setting to give off, and to spoil nothing else");
        }
    }
}

static void cue_identity() {
    Track plain;
    plain.path = L"C:\\m\\album.flac";
    CHECK(!plain.piece() && plain.audio() == plain.path && plain.from == 0 && plain.to == -1, "an ordinary track to be its own sound file");
    Track cue;
    cue.path = L"C:\\m\\album.cue|05", cue.file = L"C:\\m\\album.flac";
    CHECK(cue.piece() && cue.audio() == cue.file && cue.path == L"C:\\m\\album.cue|05", "a cue track to be a piece of its sound file");

    Str here = folder(L"resolve"), error;
    put(here + L"\\a.mp3", "1");
    Playlist p;
    CHECK(p.load(here, error) && p.tracks.size() == 1, "a track to ask about");
    if (p.tracks.size() != 1) return;
    TrackId id = p.tracks[0];
    CHECK(p.resolve(id), "nothing to read for an ordinary track");
    CHECK(!p.resolve(-1) && !p.resolve(99), "no such track not to resolve");
    p.at(id).path = here + L"\\a.cue|01";
    CHECK(!p.resolve(id), "a cue track whose sheet was not read to stay unresolved");
    p.at(id).file = here + L"\\a.mp3";
    CHECK(p.resolve(id), "a cue track that knows its sound file to be ready");

    Tags none;
    CHECK(std::isnan(none.album_gain) && std::isnan(none.album_peak), "no album gain unless a file has one");
}

static void bookmarks() {
    Str file = dir + L"\\marks\\bookmarks.json";
    {
        Bookmarks marks(file);
        CHECK(marks.of(L"C:\\m\\a.wav").empty(), "no bookmarks without a file");
        CHECK(marks.toggle(L"C:\\M\\A.wav", 30, 0.5) && marks.toggle(L"C:\\M\\A.wav", 10, 0.5), "new bookmarks to be added");
        CHECK(marks.toggle(L"C:\\M\\A.wav", 20, 0.5) && !marks.toggle(L"C:\\M\\A.wav", 20.4, 0.5), "a bookmark close by to be removed");
    }
    Bookmarks marks(file);
    CHECK((marks.of(L"c:/m/a.WAV") == std::vector<double>{10, 30}), "bookmarks kept, sorted, whatever the case and slashes");
    CHECK(marks.beside(L"C:\\m\\a.wav", 10, 1) == 30 && marks.beside(L"C:\\m\\a.wav", 30, -1) == 10, "next and previous bookmark");
    CHECK(marks.beside(L"C:\\m\\a.wav", 30, 1) == -1 && marks.beside(L"C:\\m\\a.wav", 10, -1) == -1, "-1 when there is no further bookmark");
    marks.put(L"C:\\m\\a.wav", {});
    CHECK(Bookmarks(file).of(L"C:\\m\\a.wav").empty(), "removed bookmarks to stay removed");
    put(file, "{\"c:\\\\m\\\\a.wav\": [1, 2");
    CHECK(Bookmarks(file).of(L"C:\\m\\a.wav").empty(), "a damaged bookmark file to give none");

    const std::vector<double> t{1, 2, 3, 4, 5};
    CHECK((carry_over(t, 2, 4, false) == std::vector<double>{0, 1, 2}), "a clip to keep the bookmarks inside, counted from its start");
    CHECK((carry_over(t, 2, -1, false) == std::vector<double>{0, 1, 2, 3}), "a clip to the end to keep the rest");
    CHECK((carry_over(t, 2, 4, true) == std::vector<double>{1, 3}), "cutting out 2..4 to leave 1, and 5 moved two back");
}

static void playlist() {
    Str music = folder(L"music"), deep = folder(L"music\\deep"), error;
    int at = 0;
    for (const wchar_t* name : {L"b.mp3", L"A.wav", L"c.flac", L"notes.txt"}) {
        put(music + L"\\" + name, "1");
        age(music + L"\\" + name, at++);
    }
    put(deep + L"\\d.mp3", "1");

    Playlist p;
    CHECK(p.load(music, error) && error.empty() && names(p, p.tracks) == L"A b c", "the audio files by name, ignoring case");
    p.sort = L"date", p.arrange();
    CHECK(names(p, p.tracks) == L"c A b", "newest first when sorted by date");
    p.sort = L"name", p.reverse = true, p.arrange();
    CHECK(names(p, p.tracks) == L"c b A", "the order turned round");
    p.reverse = false, p.deep = true;
    CHECK(p.load(music, error) && names(p, p.tracks) == L"A b c d", "subfolders included when asked");
    p.deep = false;
    CHECK(p.load(music, error) && names(p, p.tracks) == L"A b c", "subfolders left out otherwise");

    TrackId a = p.tracks[0], b = p.tracks[1], c = p.tracks[2];
    p.at(b).tags.title = L"Night Drive", p.at(b).tags.artist = L"Some Band";
    CHECK(names(p, p.find(L"BAND night")) == L"b" && p.find(L"band zzz").empty() && p.find(L"").size() == 3,
          "find to want every word, in names and tags, ignoring case");
    p.move(c, 0);
    CHECK(names(p, p.tracks) == L"A b c", "a folder's order not to be changed by moving");

    p.queue = {c};
    p.remove(c);
    CHECK(names(p, p.tracks) == L"A b" && p.queue.empty() && exists(music + L"\\c.flac"), "removing takes off the list and queue, not off the disk");
    CHECK(p.add(music + L"\\C.FLAC") == c && p.add(music + L"\\c.flac") == c && p.tracks.size() == 3, "a file to be listed once");
    CHECK(p.add(music + L"\\nope.wav") == -1 && p.add(music) == -1, "a missing file or a folder not to be added");

    p.add_all({deep + L"\\d.mp3", music + L"\\notes.txt", music + L"\\missing.mp3"});
    CHECK(names(p, p.tracks) == L"A b c d" && p.folder.empty(), "added files to make a list of its own, audio only");
    p.move(p.tracks[3], 0);
    CHECK(names(p, p.tracks) == L"d A b c", "a track moved in a list of its own");
    p.move_all({a, c}, 4);
    CHECK(names(p, p.tracks) == L"d b A c", "several tracks moved together");

    DeleteFileW((music + L"\\b.mp3").c_str());
    std::vector<TrackId> gone;
    CHECK(p.drop_missing(gone) == 1 && gone == std::vector<TrackId>{b} && names(p, p.tracks) == L"d A c", "only the missing file taken off");
    CHECK(!p.load(dir + L"\\nowhere", error) && error.starts_with(L"Cannot open the folder: ") && p.tracks.empty(), "an error for a missing folder");
    CHECK(p.step(-1, 1, false) == -1, "nothing to play from an empty list");
}

static void queue_and_shuffle() {
    Str here = folder(L"round"), error;
    for (wchar_t c = L'a'; c <= L'f'; c++) put(here + L"\\" + c + L".mp3", "1");
    Playlist p;
    p.load(here, error);
    const std::vector<TrackId> t = p.tracks;
    CHECK(t.size() == 6, "six tracks to work with");
    if (t.size() != 6) return;

    CHECK(p.step(-1, 1, false) == t[0] && p.step(t[0], 1, true) == t[1], "playing to go down the list");
    CHECK(p.step(t[5], 1, true) == -1 && p.step(t[0], -1, false) == -1, "playing to stop at the ends");
    p.repeat = L"all";
    CHECK(p.step(t[5], 1, true) == t[0] && p.step(t[0], -1, false) == t[5], "repeat all to go round");
    p.repeat = L"one";
    CHECK(p.step(t[1], 1, true) == t[1] && p.step(t[1], 1, false) == t[2], "repeat one to repeat by itself, but not on Next");
    p.repeat = L"off", p.queue = {t[4], t[3]};
    CHECK(p.step(t[0], 1, true, true) == t[4] && p.queue.size() == 2, "looking ahead not to use up the queue");
    CHECK(p.step(t[0], 1, true) == t[4] && p.step(t[4], 1, true) == t[3] && p.queue.empty(), "the queue played first, in order");
    CHECK(p.step(t[3], 1, true) == t[4], "then on down the list");

    p.shuffle = true, p.repeat = L"all";
    p.reshuffle(t[2]);
    TrackId current = p.step(-1, 1, false);
    CHECK(current == t[2], "a shuffle round to begin with the chosen track");
    std::set<std::vector<TrackId>> orders;
    bool complete = true, no_double = true, peek_agrees = true;
    for (int round = 0; round < 40; round++) {
        std::vector<TrackId> played{current};
        for (int i = 0; i < 6; i++) {  // the sixth step begins the next round
            TrackId peeked = p.step(current, 1, true, true), next = p.step(current, 1, true);
            peek_agrees &= peeked == next;
            no_double &= next != current;
            current = next;
            if (i < 5) played.push_back(next);
        }
        complete &= std::set<TrackId>(played.begin(), played.end()).size() == 6;
        orders.insert(played);
        p.reshuffle(current);
    }
    CHECK(complete, "every track once in each shuffle round");
    CHECK(no_double, "no track twice in a row");
    CHECK(peek_agrees, "looking ahead to name the track that then plays");
    CHECK(orders.size() > 10, "the rounds to differ from each other");
}

static void m3u() {
    Str here = folder(L"m3u"), songs = folder(L"m3u\\songs"), out = folder(L"m3u\\lists"), error;
    Str file = here + L"\\in.m3u8";
    put(file, "\xEF\xBB\xBF#EXTM3U\r\n#EXTINF:123,Some - One\r\nsongs\\c.flac\n\n#a comment\nsongs/\xC3\xA9.m4a\r\n"
              "http://example.com/a.mp3\r\nsongs\\x.txt\r\nsongs\\c.flac\r\n\\\\.\\pipe\\a.mp3\r\n" +
                  std::string("songs\\gone.mp3\r\n"));
    Playlist p;
    CHECK(p.load_m3u(file, error) && p.file == file && p.folder.empty(), "the playlist to open");
    CHECK(names(p, p.tracks) == L"c \u00E9 gone", "relative paths read; web addresses, other files, devices and doubles left out");
    CHECK(p.tracks.size() == 3 && p.at(p.tracks[0]).path == songs + L"\\c.flac" && p.at(p.tracks[0]).seconds == 123 &&
              p.at(p.tracks[1]).seconds == UNKNOWN,
          "full paths, and the length from #EXTINF");
    if (p.tracks.size() != 3) return;
    p.at(p.tracks[0]).tags.title = L"T\u00EFtle", p.at(p.tracks[0]).tags.artist = L"Art";
    Str saved = out + L"\\saved.m3u8";
    CHECK(p.save_m3u(saved, error) && p.file == saved, "the playlist to be saved and become the open one");
    CHECK(get(saved) == "#EXTM3U\r\n#EXTINF:123,Art - T\xC3\xAFtle\r\n..\\songs\\c.flac\r\n"
                        "#EXTINF:-1,\xC3\xA9\r\n..\\songs\\\xC3\xA9.m4a\r\n#EXTINF:-1,gone\r\n..\\songs\\gone.mp3\r\n",
          "UTF-8 with relative paths in the saved playlist");
    Playlist again;
    CHECK(again.load_m3u(saved, error) && names(again, again.tracks) == L"c \u00E9 gone", "the saved playlist to read back the same");

    put(file, "C:\\q\\w.mp3\r\n\\\\srv\\share\\k\\a.mp3\r\n");
    CHECK(again.load_m3u(file, error) && again.tracks.size() == 2 && again.at(again.tracks[0]).path == L"C:\\q\\w.mp3" &&
              again.at(again.tracks[1]).path == L"\\\\srv\\share\\k\\a.mp3",
          "drive and server paths kept");
    const std::vector<TrackId> before = again.tracks;
    CHECK(!again.load_m3u(here + L"\\no.m3u", error) && error.starts_with(L"Cannot open the playlist: ") && again.tracks == before,
          "the list unchanged when a playlist cannot be opened");
    CHECK(!again.save_m3u(here + L"\\no\\x.m3u", error) && error.starts_with(L"Cannot save"), "a failed save to be reported");
    put(file, std::string("\0\x01\x02<>|?*\r\n:::\r\n#EXTINF:1e99,x\r\nfile:%%%\r\n", 38));
    CHECK(again.load_m3u(file, error) && again.tracks.empty(), "garbage to give an empty list");
}

static std::string frame(const char* id, const std::string& data) {  // of an ID3v2.3 tag
    return id + be(unsigned(data.size()), 4) + be(0, 2) + data;
}

static std::string id3(const std::string& frames) {
    unsigned n = unsigned(frames.size());
    std::string size;
    for (int shift = 21; shift >= 0; shift -= 7) size += char(n >> shift & 127);
    return std::string("ID3\3\0\0", 6) + size + frames;
}

static std::string comments(std::initializer_list<const char*> list) {  // Vorbis comments, as in FLAC and OGG
    std::string out = le(4, 4) + "test" + le(unsigned(list.size()), 4);
    for (const char* one : list) out += le(unsigned(strlen(one)), 4) + one;
    return out;
}

static std::string chunk(const char* id, const std::string& data) {  // of a WAV file
    return id + le(unsigned(data.size()), 4) + data + std::string(data.size() & 1, 0);
}

static void tags() {
    Str here = folder(L"tags");
    std::string mp3 = id3(frame("TIT2", std::string("\0Title", 6)) + frame("TPE1", std::string("\1\xFF\xFE" "A\0r\0t\0", 9)) +
                          frame("TALB", std::string("\3Alb\xC3\xBCm", 7)) + frame("TRCK", std::string("\0" "3/12", 5)) +
                          frame("TXXX", std::string("\0replaygain_track_gain\0-6.50 dB", 31)) +
                          frame("TXXX", std::string("\0replaygain_track_peak\0" "0.5", 26)));
    std::string v1 = "TAG" + std::string("Old title") + std::string(21, 0) + "Old artist" + std::string(20, 0) + std::string(30, 0) +
                     "1999" + std::string(28, 0) + std::string("\0\x07\x0C", 3);
    std::string block = comments({"TITLE=Fl title", "artist=One", "ARTIST=Two", "album=Fl album", "tracknumber=4", "REPLAYGAIN_ALBUM_GAIN=+2 dB"});
    std::string flac = "fLaC" + std::string("\x84") + be(unsigned(block.size()), 3) + block;
    std::string info = "WAVE" + chunk("LIST", "INFO" + chunk("INAM", std::string("Wav title\0", 10)) + chunk("IART", "Wav artist") + chunk("ITRK", "9"));
    std::string wav = chunk("RIFF", info);

    Str file = here + L"\\a.bin";
    auto read = [&](const std::string& data) {
        put(file, data);
        return read_tags(file);
    };
    Tags t = read(mp3 + std::string(100, 0));
    CHECK(t.title == L"Title" && t.artist == L"Art" && t.album == L"Alb\u00FCm" && t.number == 3, "title, artist, album and number from ID3v2");
    CHECK(t.gain == -6.5f && t.peak == 0.5f, "ReplayGain from ID3v2");
    t = read(std::string(100, 'x') + v1);
    CHECK(t.title == L"Old title" && t.artist == L"Old artist" && t.album.empty() && t.number == 7, "title, artist and number from ID3v1");
    t = read(flac);
    CHECK(t.title == L"Fl title" && t.artist == L"One, Two" && t.album == L"Fl album" && t.number == 4 && t.gain == 2, "FLAC comments");
    t = read(wav);
    CHECK(t.title == L"Wav title" && t.artist == L"Wav artist" && t.number == 9, "WAV INFO texts");
    t = read("no tags at all");
    CHECK(t.title.empty() && t.number == 0 && std::isnan(t.gain) && std::isnan(t.peak), "empty tags for a file without any");
    CHECK(read_tags(here + L"\\missing.mp3").title.empty(), "empty tags for a missing file");
    CHECK(DeleteFileW(file.c_str()), "the file to be left closed");

    unsigned seed = 1;
    auto luck = [&] { return seed = seed * 1103515245 + 12345, seed >> 8; };
    size_t longest = 0;
    for (const std::string& whole : {mp3, v1, flac, wav}) {
        for (size_t n = 0; n <= whole.size(); n += 3) longest = std::max(longest, read(whole.substr(0, n)).title.size());  // cut off
        for (int i = 0; i < 60; i++) {  // damaged
            std::string bad = whole;
            for (int k = 0; k < 4; k++) bad[luck() % bad.size()] = char(k % 2 ? 0xFF : luck());
            longest = std::max(longest, read(bad).title.size());
        }
    }
    CHECK(longest <= 8192, "cut off and damaged tags to be read without crashing, texts limited");
}

static void recording_decisions() {
    CHECK(hotkey_may_record(L""), "the record hotkey to work when there is no failure to see");
    CHECK(!hotkey_may_record(L"Recording stopped"), "the record hotkey to leave a failed recording on screen");
    CHECK(!hotkey_may_record(L"Cannot record"), "the record hotkey to leave a failed start on screen");

    MicTarget idle = watched_mic(L"", L"Headset");
    CHECK(idle.mic == L"Headset" && !idle.by_id, "the chosen microphone when nothing is recorded");
    MicTarget standard = watched_mic(L"", L"");
    CHECK(standard.mic.empty() && !standard.by_id, "the Windows default when none is chosen");
    MicTarget busy = watched_mic(L"{opened}", L"Headset");
    CHECK(busy.mic == L"{opened}" && busy.by_id, "the microphone being recorded, though another is chosen now");
    MicTarget was_default = watched_mic(L"{opened}", L"");
    CHECK(was_default.mic == L"{opened}" && was_default.by_id, "the device opened as default, though the default may have changed");
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    folder(L"profile");
    texts();
    renaming();
    env_file();
    settings();
    new_settings();
    cue_identity();
    bookmarks();
    playlist();
    queue_and_shuffle();
    m3u();
    tags();
    recording_decisions();
    return finish("core");
}
