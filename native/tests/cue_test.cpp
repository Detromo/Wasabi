// run.ps1: fast links cue core tags
// Cue sheets, cue tracks in the list, and PLS playlists. Everything is made in the test's own folder.
#include "../src/cue.h"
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

static Str names(Playlist& list, const std::vector<TrackId>& ids) {  // "a,b,c"
    Str out;
    for (TrackId id : ids) out += (out.empty() ? L"" : L",") + list.at(id).stem();
    return out;
}

static std::string track(int number, const char* time, const std::string& more = "") {
    char text[64];
    snprintf(text, 64, "  TRACK %02d AUDIO\r\n", number);
    return text + more + "    INDEX 01 " + time + "\r\n";
}
static std::string file_line(const std::string& name) { return "FILE \"" + name + "\" WAVE\r\n"; }
static const std::string two = track(1, "00:00:00") + track(2, "01:00:00");

static std::vector<CueTrack> read(const std::string& sheet, Str* error = nullptr, const Str& name = L"sheet\\x.cue") {
    Str path = dir + L"\\" + name, why;
    put(path, sheet);
    std::vector<CueTrack> out = read_cue(path, why);
    CHECK(out.empty() == !why.empty(), "a message exactly when a sheet is unusable");
    if (error) *error = why;
    return out;
}

// The stand-ins of cue.h: a clock that moves only when told to, a drive that can be "on the network", and notes
static unsigned long long clock_at = 0, clock_step = 0;
static int clock_calls = 0;
static unsigned long long fake_clock() {
    clock_calls++;
    return clock_at += clock_step;
}
static unsigned network_drive(const wchar_t*) { return DRIVE_REMOTE; }
static std::vector<Str> touched;
static void note(const Str& path) { touched.push_back(path); }
static int touches(const Str& part) {
    int count = 0;
    for (const Str& one : touched) count += one.find(part) != Str::npos;
    return count;
}

static void paths() {
    Str cue;
    int number = 0;
    CHECK(is_cue(L"C:\\a\\b.CUE") && is_cue(L"b.cue"), "a .cue ending in any case");
    for (const wchar_t* no : {L".cue", L"a\\.cue", L"a.cu", L"a.cue2", L"", L"a.flac"})
        CHECK(!is_cue(no), "anything else not to be a cue sheet");
    CHECK(split_cue_path(L"C:\\m\\x.cue|05", cue, number) && cue == L"C:\\m\\x.cue" && number == 5, "a two-digit track");
    CHECK(split_cue_path(L"x.cue|100", cue, number) && number == 100, "a three-digit track from 100 on");
    CHECK(split_cue_path(L"x.cue|999", cue, number) && number == 999, "track 999");
    for (const wchar_t* bad : {L"x.cue", L"x.cue|", L"x.cue|5", L"x.cue|005", L"x.cue|00", L"x.cue|1000", L"x.cue|0a", L"x.cue|05 ",
                               L"x.flac|05", L"x.cue|05|06", L"|05", L"x.cue|-1"})
        CHECK(!split_cue_path(bad, cue, number), "anything else not to be a cue track");
    Track t;
    t.path = L"C:\\m.d\\My.album.cue|05";
    CHECK(t.stem() == L"My.album 05" && t.label() == L"My.album 05", "the stem of a cue track: sheet name and number");
}

static void parsing() {
    folder(L"sheet");
    put(dir + L"\\sheet\\a.flac", "1");
    std::string sheet = "REM GENRE Rock\r\nREM REPLAYGAIN_ALBUM_GAIN -3.5 dB\r\nrem replaygain_album_peak 0.9\r\n"
                        "PERFORMER \"The Band\"\r\nTITLE \"The \"Best\" Of\"\r\nfile a.flac WAVE\r\n"
                        "  TRACK 01 AUDIO\r\n    title One\r\n    REM REPLAYGAIN_TRACK_GAIN -6 dB\r\n    REM REPLAYGAIN_TRACK_PEAK 0.5\r\n"
                        "    INDEX 01 00:00:00\r\n"
                        "  track 02 audio\r\n    Title \"Two words\"\r\n    PERFORMER \"Guest\"\r\n    FLAGS DCP\r\n    ISRC ABC\r\n"
                        "    INDEX 00 01:00:00\r\n    index 01 01:02:03\r\n"
                        "  TRACK 03 MODE1/2352\r\n    TITLE \"Data\"\r\n    INDEX 01 02:00:00\r\n"
                        "  TRACK 04 AUDIO\r\n    INDEX 01 150:59:74\r\n";
    Str file = dir + L"\\sheet\\a.flac";
    for (const std::string& text : {sheet, "\xEF\xBB\xBF" + sheet}) {
        auto t = read(text);
        CHECK(t.size() == 3, "three audio tracks, the data track skipped");
        if (t.size() != 3) return;
        CHECK(t[0].number == 1 && t[1].number == 2 && t[2].number == 4, "the numbers from the sheet");
        CHECK(t[0].file == file && t[2].file == file, "the full path of the sound file");
        CHECK(t[0].from == 0 && t[0].to == 4653 && t[1].from == 4653, "a track from INDEX 01 to the next, the gap before it included");
        CHECK(t[1].to == (150 * 60 + 59) * 75 + 74 && t[2].from == t[1].to && t[2].to == -1, "times past 99 minutes; the last to the end");
        CHECK(t[0].tags.title == L"One" && t[1].tags.title == L"Two words" && t[2].tags.title.empty(), "titles, with and without quotes");
        CHECK(t[0].tags.album == L"The \"Best\" Of" && t[0].tags.artist == L"The Band" && t[1].tags.artist == L"Guest",
              "the album's title and performer, unless the track has its own");
        CHECK(t[1].tags.number == 2, "the track number as a tag");
        CHECK(t[0].tags.gain == -6 && t[0].tags.peak == 0.5f && t[0].tags.album_gain == -3.5f && t[0].tags.album_peak == 0.9f, "ReplayGain lines");
        CHECK(t[1].tags.gain == -3.5f && t[1].tags.album_gain == -3.5f, "the album's gain for a track without its own");
    }

    auto title = [&](const std::string& bytes) {
        auto t = read(file_line("a.flac") + track(1, "00:00:00", "    TITLE \"" + bytes + "\"\r\n"));
        return t.size() == 1 ? t[0].tags.title : Str(L"?");
    };
    CHECK(title("Caf\xC3\xA9") == L"Caf\u00E9", "UTF-8 without a mark");
    wchar_t ansi[8] = {};
    MultiByteToWideChar(CP_ACP, 0, "Caf\xE9", -1, ansi, 8);
    CHECK(title("Caf\xE9") == ansi, "else the Windows code page");
    CHECK(title(std::string("a\0b\tc", 5)) == L"a b c", "control characters not to get into a title");
    CHECK(title(std::string(5000, 'x')).size() == 500, "a title limited to 500 characters");
    for (bool big : {false, true}) {
        Str wide = L"FILE \"a.flac\" WAVE\r\nTRACK 01 AUDIO\r\nTITLE \"\u65E5\"\r\nINDEX 01 00:00:00\r\n";
        std::string bytes = big ? "\xFE\xFF" : "\xFF\xFE";
        for (wchar_t c : wide) {
            bytes += char(big ? c >> 8 : c);
            bytes += char(big ? c : c >> 8);
        }
        auto t = read(bytes);
        CHECK(t.size() == 1 && t[0].tags.title == L"\u65E5", "UTF-16 in both byte orders");
        read(bytes + "x");  // an odd byte at the end
        read(bytes.substr(0, 2));
    }
}

static void refusals() {
    Str error;
    auto refused = [&](const std::string& sheet, const wchar_t* why) { CHECK(read(sheet, &error).empty() && error == why, "this sheet refused with its reason"); };
    const std::string a = file_line("a.flac");
    refused("", L"The cue sheet has no tracks");
    refused(a, L"The cue sheet has no tracks");
    refused("garbage\r\n\x01\x02", L"The cue sheet has no tracks");
    refused(a + "TRACK 01 MODE1/2352\r\nINDEX 01 00:00:00\r\n", L"The cue sheet has no tracks");
    refused(two, L"The cue sheet names no sound file");
    refused(a + track(1, "00:00:00") + "TRACK 02 AUDIO\r\nINDEX 00 01:00:00\r\n", L"A track in the cue sheet has no start time");
    for (const char* bad : {"", "01", "00:00", "00:60:00", "00:00:75", "00:0:00", "00:00:0", "a0:00:00", "00:00:00:00", "-1:00:00", "100000:00:00"})
        refused(a + track(1, bad), L"The cue sheet has a start time that cannot be read");
    refused(a + track(1, "00:00:00", "INDEX 01 00:00:01\r\n"), L"The cue sheet has a start time that cannot be read");
    for (const char* bad : {"0", "1000", "x", "-1", "99999999999999999999"})
        refused(a + "TRACK " + bad + " AUDIO\r\nINDEX 01 00:00:00\r\n", L"The cue sheet has a track number it should not have");
    refused(a + track(1, "00:00:00") + track(1, "01:00:00"), L"The cue sheet's track numbers repeat or go backwards");
    refused(a + track(2, "00:00:00") + track(1, "01:00:00"), L"The cue sheet's track numbers repeat or go backwards");
    refused(a + track(1, "01:00:00") + track(2, "00:59:74"), L"The cue sheet's times go backwards");
    put(dir + L"\\sheet\\b.flac", "1");
    refused(a + track(1, "00:00:00") + file_line("b.flac") + track(2, "00:00:00") + a + track(3, "01:00:00"),
            L"The cue sheet goes back to an earlier file");

    auto t = read(a + track(1, "00:00:00") + track(2, "01:00:00") + track(3, "01:00:00") + track(4, "02:00:00"));
    CHECK(t.size() == 3 && t[0].to == 4500 && t[1].number == 3 && t[1].from == 4500 && t[1].to == 9000,
          "of two tracks with the same start, the empty one left out");
    t = read(a + track(5, "00:00:00") + track(9, "01:00:00"));
    CHECK(t.size() == 2 && t[1].number == 9, "gaps in the numbers to be fine");
    t = read(a + track(1, "05:00:00") + file_line("b.flac") + track(2, "00:00:00"));
    CHECK(t.size() == 2 && t[0].to == -1 && t[1].from == 0 && t[1].file == dir + L"\\sheet\\b.flac",
          "a track to end with its file when the next is in another");
    // EAC's way: INDEX 00 in the file before, INDEX 01 in the next
    t = read(a + "TRACK 01 AUDIO\r\nINDEX 01 00:00:00\r\nTRACK 02 AUDIO\r\nINDEX 00 03:00:00\r\n" + file_line("b.flac") + "INDEX 01 00:00:00\r\n");
    CHECK(t.size() == 2 && t[1].file == dir + L"\\sheet\\b.flac" && t[0].to == -1, "INDEX 01 to belong to the FILE above it");

    std::string whole = a + "TITLE \"Album\"\r\n" + track(1, "00:00:00", "TITLE \"x\"\r\n") + track(2, "03:20:00");
    size_t most = 0;
    for (size_t n = 0; n <= whole.size(); n++) most = std::max(most, read(whole.substr(0, n)).size());  // cut off
    unsigned seed = 1;
    for (int i = 0; i < 300; i++) {  // damaged
        std::string bad = whole;
        for (int k = 0; k < 4; k++) {
            seed = seed * 1103515245 + 12345;
            bad[(seed >> 8) % bad.size()] = k % 2 ? '"' : char(seed >> 16);
        }
        most = std::max(most, read(bad).size());
    }
    CHECK(most == 2, "cut off and damaged sheets to be read without crashing");

    CHECK(read_cue(dir + L"\\sheet\\none.cue", error).empty() && error == L"Cannot open the cue sheet", "a missing sheet");
    std::string big = a + two;
    big.resize(1 << 20, ' ');
    CHECK(read(big).size() == 2, "a sheet of exactly 1 MB");
    refused(big + " ", L"The cue sheet is too large");
    std::string many = a;
    for (int i = 1; i <= 999; i++) {
        char time[16];
        snprintf(time, 16, "%02d:%02d:00", i / 60, i % 60);
        many += track(i, time);
    }
    t = read(many);
    CHECK(t.size() == 999 && t[998].number == 999, "999 tracks");
    refused(many + track(1000, "99:00:00"), L"The cue sheet has a track number it should not have");
}

static void sound_files() {
    Str here = folder(L"find"), below = folder(L"find\\sub"), out = folder(L"outside");
    for (const Str& one : {here + L"\\x.mp3", here + L"\\y.flac", here + L"\\y.mp3", here + L"\\1. Song.flac", here + L"\\notes.txt",
                           below + L"\\s.wav", out + L"\\secret.wav", dir + L"\\secret.wav"})
        put(one, "1");
    auto found = [&](const std::string& name, const Str& sheet = L"find\\t.cue") {
        auto t = read(file_line(name) + two, nullptr, sheet);
        return t.empty() ? Str() : t[0].file;
    };
    CHECK(found("x.mp3") == here + L"\\x.mp3", "the name as written");
    CHECK(found("y.mp3") == here + L"\\y.mp3", "the written ending before another");
    CHECK(found("y.wav") == here + L"\\y.flac", "another ending when the written one is not there, lossless first");
    CHECK(found("y.ape") == here + L"\\y.flac", "also for a kind that cannot be played");
    CHECK(found("1. Song") == here + L"\\1. Song.flac", "a dot inside a name not taken for an ending");
    CHECK(found("notes.txt").empty(), "only sound files");
    CHECK(found("sub\\s.wav") == below + L"\\s.wav" && found("sub/s.wav") == below + L"\\s.wav" && found(".\\x.mp3") == here + L"\\x.mp3",
          "a file below the sheet's folder");
    CHECK(found("sub").empty(), "a folder not to be a sound file");

    // Files with device names can be made through \\?\, so that only the check of the name keeps them unused.
    const Str devices[] = {L"\\\\?\\" + here + L"\\CON.wav", L"\\\\?\\" + below + L"\\com1.flac"};
    for (const Str& one : devices) put(one, "1");
    // Where a server path would end up if it were taken for a path below the folder
    for (const wchar_t* one : {L"\\localhost", L"\\localhost\\c$", L"\\server", L"\\server\\share"}) folder(Str(L"find") + one);
    put(here + L"\\localhost\\c$\\a.wav", "1");
    put(here + L"\\server\\share\\a.wav", "1");
    sheet_world.touch = note;
    // None of these may be followed, or even asked about.
    std::string absolute;
    for (wchar_t c : out + L"\\secret.wav") absolute += char(c);  // the test folder's path is plain ASCII
    for (const std::string& bad : {std::string("..\\secret.wav"), std::string("..\\outside\\secret.wav"), std::string("sub\\..\\..\\secret.wav"),
                                   std::string("sub/../x.mp3"), std::string(".. \\secret.wav"), std::string("sub\\...\\x.mp3"), absolute,
                                   absolute.substr(2), std::string("\\\\localhost\\c$\\a.wav"), std::string("\\\\?\\") + absolute,
                                   std::string("//server/share/a.wav"), std::string("x.mp3:stream"), std::string("x.mp3::$DATA"),
                                   std::string("sub\\\\s.wav"), std::string("sub.\\s.wav"), std::string("x.mp3."), std::string("NUL"),
                                   std::string("CON.wav"), std::string("sub\\com1.flac"), std::string("x?.mp3")})
    {
        touched.clear();
        CHECK(found(bad).empty(), "a name that leads out of the folder, to a server, a stream or a device to be refused");
        int own = 0;  // the sheet, and its own name with each ending
        for (const Str& one : touched) own += one == here + L"\\t.cue" || one.starts_with(here + L"\\t.");
        CHECK(own == int(touched.size()) && own > 1, "a refused name never to be asked about");
    }
    sheet_world.touch = nullptr;
    for (const Str& one : devices) CHECK(DeleteFileW(one.c_str()), "the device-named test file to be removed again");
    CHECK(found("secret.wav").empty(), "a file above the folder not found by its bare name either");

    // one FILE line: the sheet's own name is the last resort
    CHECK(found("gone.wav", L"find\\y.cue") == here + L"\\y.flac", "the sheet's own name when its one file is not found");
    CHECK(found(absolute, L"find\\y.cue") == here + L"\\y.flac", "then too when the written name is refused");
    auto rest = read(file_line("gone.wav") + track(1, "00:00:00") + file_line("x.mp3") + track(2, "00:00:00"), nullptr, L"find\\y.cue");
    CHECK(rest.size() == 1 && rest[0].number == 2 && rest[0].file == here + L"\\x.mp3",
          "not with more than one FILE line: that track is left out");

    // a junction inside the folder leads out of it
    Str jump = here + L"\\jump", command = L"cmd.exe /c mklink /J \"" + jump + L"\" \"" + out + L"\" >nul";
    STARTUPINFOW start_info = {};
    start_info.cb = sizeof start_info;
    PROCESS_INFORMATION made = {};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start_info, &made)) {
        WaitForSingleObject(made.hProcess, 30000);
        CloseHandle(made.hThread);
        CloseHandle(made.hProcess);
    }
    CHECK(exists(jump + L"\\secret.wav"), "the test's junction to be made");
    CHECK(found("jump\\secret.wav").empty(), "a link not to be followed");
    CHECK(RemoveDirectoryW(jump.c_str()) && exists(out + L"\\secret.wav"), "the junction removed again, not what it leads to");
    Str error;
    CHECK(read(file_line("gone.wav") + two, &error, L"find\\t.cue").empty() && error == L"Cannot find the sound file that the cue sheet names",
          "a plain message for a missing sound file");
}

static void folders() {
    Str here = folder(L"music"), error;
    for (const wchar_t* name : {L"album.flac", L"b.mp3", L"z1.wav", L"z2.wav"}) put(here + L"\\" + name, "1"), age(here + L"\\" + name, 10);

    Playlist plain;
    CHECK(plain.load(here, error) && names(plain, plain.tracks) == L"album,b,z1,z2", "without a sheet the files as they are");
    put(here + L"\\bad.cue", file_line("album.flac") + track(1, "09:00:00") + track(2, "01:00:00"));
    put(here + L"\\singles.cue", file_line("z1.wav") + track(1, "00:00:00") + file_line("z2.wav") + track(2, "00:00:00"));
    CHECK(plain.load(here, error) && names(plain, plain.tracks) == L"album,b,z1,z2",
          "a damaged sheet, and one with a file per track, to leave the files alone");

    Str cue = here + L"\\album.cue";
    put(cue, file_line("ALBUM.wav") + track(1, "00:00:00", "TITLE \"Zed\"\r\n") + track(2, "01:00:00", "TITLE \"Alpha\"\r\n"));
    age(cue, 20);
    put(here + L"\\second.cue", file_line("album.flac") + two);
    Playlist p;
    CHECK(p.load(here, error) && names(p, p.tracks) == L"album 01,album 02,b,z1,z2", "the tracks in place of the file; the first sheet by name wins");
    if (p.tracks.size() != 5) return;
    TrackId one = p.tracks[0], second = p.tracks[1];
    Track& t = p.at(second);
    CHECK(t.path == cue + L"|02" && t.piece() && t.file == here + L"\\album.flac" && t.from == 4500 && t.to == -1, "where the piece is");
    CHECK(t.tags.title == L"Alpha" && t.seconds == UNKNOWN && !t.scanned && p.resolve(second), "its title from the start; its length not yet read");
    CHECK(names(p, p.find(L"alpha")) == L"album 02", "found by its title");

    // the same ids after reading again; an edited sheet is read again, an unchanged one keeps what was measured
    t.seconds = 7, t.scanned = true;
    CHECK(p.load(here, error) && p.tracks.size() == 5 && p.tracks[1] == second && p.at(second).seconds == 7 && p.at(second).scanned,
          "ids, lengths and tags kept over a refresh");
    put(cue, file_line("album.flac") + track(1, "00:00:00", "TITLE \"Zed\"\r\n") + track(2, "02:00:00", "TITLE \"New\"\r\n"));
    age(cue, 30);
    CHECK(p.load(here, error) && p.tracks.size() == 5 && p.tracks[1] == second, "the id kept after an edit");
    Track& again = p.at(second);
    CHECK(again.tags.title == L"New" && again.from == 9000 && again.file == here + L"\\album.flac" && again.seconds == UNKNOWN && !again.scanned,
          "an edited sheet read again, with the file and times set");
    again.seconds = 7, again.scanned = true;
    age(here + L"\\album.flac", 40);
    CHECK(p.load(here, error) && p.at(second).seconds == UNKNOWN && p.at(second).file == here + L"\\album.flac",
          "a changed sound file measured again");
    again = p.at(second);

    p.sort = L"date", p.arrange();
    CHECK(names(p, p.tracks) == L"album 01,album 02,b,z1,z2", "dated by the later of sheet and sound file");
    p.sort = L"title", p.arrange();
    CHECK(names(p, p.tracks) == L"b,album 02,z1,z2,album 01", "sorted by title: New before Zed, after b");
    p.sort = L"name", p.arrange();

    CHECK(rename_file(p.at(one).path, L"x", error).empty() && error == L"That is part of a file and cannot be renamed", "no renaming of a piece");
    CHECK(!recycle(nullptr, p.at(one).path) && exists(here + L"\\album.flac") && exists(cue), "no deleting of a piece");

    std::vector<TrackId> gone;
    CHECK(p.drop_missing(gone) == 0, "tracks whose sound file is there stay");
    DeleteFileW(cue.c_str());
    CHECK(p.drop_missing(gone) == 0, "a track that was read needs only its sound file");
    DeleteFileW((here + L"\\album.flac").c_str());
    CHECK(p.drop_missing(gone) == 2 && names(p, p.tracks) == L"b,z1,z2", "taken off when the sound file is gone");

    // subfolders
    Str top = folder(L"deep"), sub = folder(L"deep\\sub");
    put(sub + L"\\r.flac", "1");
    put(top + L"\\all.cue", file_line("sub\\r.flac") + two);
    Playlist d;
    CHECK(d.load(top, error) && d.tracks.empty(), "a sheet to claim only a file that is listed");
    d.deep = true;
    CHECK(d.load(top, error) && names(d, d.tracks) == L"all 01,all 02", "a file below, when subfolders are read");
    d.deep = false;
    CHECK(d.load(sub, error) && names(d, d.tracks) == L"r", "the folder of the file alone lists the file");
    d.add_all({top});
    CHECK(names(d, d.tracks) == L"r", "an added folder without subfolders");
    d.deep = true;
    d.add_all({top});
    CHECK(names(d, d.tracks) == L"r,all 01,all 02", "an added folder lists by its sheet too");
}

static void opened_and_saved() {
    Str here = folder(L"open"), lists = folder(L"open\\lists"), error;
    put(here + L"\\a.flac", "1");
    put(here + L"\\b.flac", "1");
    put(here + L"\\c.mp3", "1");
    Str cue = here + L"\\set.cue";
    std::string sheet = file_line("a.flac") + track(99, "00:00:00", "TITLE \"last but one\"\r\n") + file_line("b.flac") + track(100, "00:00:00");
    put(cue, sheet);

    Playlist folder_list;
    CHECK(folder_list.load(here, error) && names(folder_list, folder_list.tracks) == L"a,b,c", "a file per track: normal files in a folder");

    Playlist p;
    p.add(here + L"\\c.mp3");
    TrackId first = p.add(cue);
    CHECK(first >= 0 && names(p, p.tracks) == L"c,set 99,set 100" && p.at(first).path == cue + L"|99", "opened by itself it lists its tracks");
    CHECK(p.add(cue) == first && p.tracks.size() == 3, "each track listed once");
    p.add_all({cue});
    CHECK(p.tracks.size() == 3, "also when added again");
    Playlist q;
    q.add_all({cue, here + L"\\c.mp3"});
    CHECK(names(q, q.tracks) == L"set 99,set 100,c", "added tracks in the sheet's order, at the place of the sheet");
    for (const wchar_t* how : {L"name", L"path", L"album"}) {
        q.sort_once(how, true);
        q.sort_once(how, false);
        auto at = [&](const Str& stem) {
            for (size_t i = 0; i < q.tracks.size(); i++)
                if (q.at(q.tracks[i]).stem() == stem) return i;
            return size_t(99);
        };
        CHECK(at(L"set 99") < at(L"set 100"), "track 99 before track 100");
    }
    put(here + L"\\broken.cue", "nothing");
    CHECK(p.add(here + L"\\broken.cue") == -1 && p.tracks.size() == 3, "a damaged sheet not to be added");

    // saved and read back
    Str saved = lists + L"\\s.m3u8";
    CHECK(p.save_m3u(saved, error), "the list saved");
    CHECK(get(saved).find("\r\n..\\set.cue|99\r\n") != std::string::npos && get(saved).find("\r\n..\\set.cue|100\r\n") != std::string::npos,
          "cue tracks written as sheet and number");
    Playlist back;
    CHECK(back.load_m3u(saved, error) && names(back, back.tracks) == L"c,set 99,set 100", "and read back");
    if (back.tracks.size() != 3) return;
    Track& t = back.at(back.tracks[1]);
    CHECK(t.path == cue + L"|99" && t.file == here + L"\\a.flac" && t.tags.title == L"last but one" && !t.scanned, "with the sheet read");

    Str list = lists + L"\\hand.m3u8";
    put(list, "..\\set.cue|99\r\n..\\set.cue|07\r\n..\\gone.cue|01\r\n..\\set.cue|5\r\n..\\set.cue|099\r\n..\\a.flac|01\r\n"
              "..\\set.cue|01|02\r\nx|y\\set.cue|01\r\n..\\set.cue\r\nhttp://x/set.cue|01\r\n\\\\.\\x.cue|01\r\n|01\r\n");
    Playlist h;
    CHECK(h.load_m3u(list, error) && names(h, h.tracks) == L"set 99,set 07,gone 01", "only <path>.cue|NN is accepted; unreadable rows kept");
    if (h.tracks.size() != 3) return;
    CHECK(h.at(h.tracks[0]).file == here + L"\\a.flac" && h.at(h.tracks[1]).file.empty() && h.at(h.tracks[2]).file.empty(),
          "a row without its sheet or track stays unread");
    CHECK(!h.resolve(h.tracks[2]), "and cannot be read while the sheet is missing");
    std::vector<TrackId> gone;
    CHECK(h.drop_missing(gone) == 1 && names(h, h.tracks) == L"set 99,set 07", "an unread row is missing when its sheet is");

    // the sheet comes back before the track is played
    h.load_m3u(list, error);
    TrackId late = h.tracks[2];
    h.at(late).seconds = UNREADABLE, h.at(late).scanned = true;
    put(here + L"\\gone.cue", file_line("b.flac") + two);
    CHECK(h.resolve(late) && h.at(late).file == here + L"\\b.flac" && h.at(late).to == 4500 && h.at(late).seconds == UNKNOWN && !h.at(late).scanned,
          "resolve to read the sheet at play time");

    // a sheet on a server is not touched while a list loads
    put(list, "\\\\localhost\\nowhere\\x.cue|01\r\n");
    sheet_world.touch = note, touched.clear();
    CHECK(h.load_m3u(list, error) && h.tracks.size() == 1 && h.at(h.tracks[0]).file.empty(), "a server row kept, unread");
    CHECK(touches(L"nowhere") == 0, "the server not asked about while the list loads");
    CHECK(!h.resolve(h.tracks[0]) && touches(L"nowhere") > 0, "asked when the track is wanted");
    sheet_world.touch = nullptr;
}

static void pls() {
    Str here = folder(L"pls"), error;
    Str cue = here + L"\\s.cue";
    put(here + L"\\s.flac", "1");
    put(cue, file_line("s.flac") + two);
    Str list = here + L"\\l.PLS";
    put(list, "[playlist]\r\nFile10=ten.mp3\r\nLength10=10\r\nfile2 = sub/two.mp3\r\nLength2=-1\r\nTitle2=Two\r\n"
              "Length1=125\r\nFile1=C:\\q\\one.wav\r\nFile3=s.cue|02\r\nFile4=http://x/a.mp3\r\nFile5=\\\\.\\pipe\\a.mp3\r\n"
              "File6=a.txt\r\nFile7=\r\nFile0=zero.mp3\r\nFile=none.mp3\r\nFile8x=no.mp3\r\nplain.mp3\r\nNumberOfEntries=2\r\nVersion=2\r\n"
              "File9999999999999=far.mp3\r\n");
    Playlist p;
    CHECK(p.load_m3u(list, error) && p.file == list && names(p, p.tracks) == L"one,two,s 02,ten",
          "the File lines in number order, under the rules of M3U");
    if (p.tracks.size() != 4) return;
    CHECK(p.at(p.tracks[0]).path == L"C:\\q\\one.wav" && p.at(p.tracks[1]).path == here + L"\\sub\\two.mp3", "full paths");
    CHECK(p.at(p.tracks[0]).seconds == 125 && p.at(p.tracks[1]).seconds == UNKNOWN && p.at(p.tracks[3]).seconds == 10, "lengths");
    CHECK(p.at(p.tracks[2]).file == here + L"\\s.flac", "a cue track in a PLS");
    Str saved = here + L"\\out.m3u8";
    CHECK(p.save_m3u(saved, error) && get(saved).starts_with("#EXTM3U"), "saved as M3U8");
    CHECK(p.save_m3u(list, error) && p.load_m3u(list, error) && p.tracks.size() == 4, "M3U8 saved under a .pls name still reads back");
    put(list, std::string("\0\x01File1\r\nFile2=<>\r\n=\r\nFile", 27));
    CHECK(p.load_m3u(list, error) && p.tracks.empty(), "garbage to give an empty list");
}

// Many sheets and a big one. What is done is counted, not timed.
static void many() {
    Str here = folder(L"many"), error;
    for (int i = 0; i < 1000; i++) {
        Str stem = here + L"\\a" + std::to_wstring(1000 + i);
        put(stem + L".flac", "1");
        put(stem + L".cue", file_line("x.wav") + two);
    }
    std::string big = file_line("a1000.flac");
    for (int i = 1; i <= 999; i++) big += track(i, "00:00:00");
    big.resize(1 << 20, '\n');
    put(here + L"\\a1000.cue", big);
    Playlist p;
    sheet_world.touch = note, touched.clear(), clock_calls = 0;
    CHECK(p.load(here, error) && p.tracks.size() == 1999, "a thousand sheets, each with its two tracks but the big one");
    CHECK(touches(L".cue") == 1000 && clock_calls == 2000 && !p.sheets_left, "each sheet opened once, and timed: only reading counts");
    CHECK(touches(L".flac") <= 3000, "no more than a few looks for each sound file, not one for each track");
    sheet_world.touch = nullptr;
}

static void missing_files() {
    Str here = folder(L"partly"), error;
    put(here + L"\\a.flac", "1");
    Str cue = here + L"\\two.cue";
    put(cue, file_line("a.flac") + track(1, "00:00:00") + track(2, "01:00:00") + file_line("b.flac") + track(3, "00:00:00"));
    std::vector<int> gone_numbers;
    auto t = read_cue(cue, error, &gone_numbers);
    CHECK(t.size() == 2 && error.empty() && t[1].to == -1 && gone_numbers == std::vector<int>{3},
          "only the track whose sound file is missing left out, and named");
    Playlist p;
    CHECK(p.load(here, error) && names(p, p.tracks) == L"two 01,two 02", "the other tracks stay in the folder");
    const std::vector<TrackId> before = p.tracks;
    CHECK(p.load(here, error) && p.tracks == before && !before.empty(), "their ids kept over a refresh");
    Str list = here + L"\\l.m3u8";
    put(list, "two.cue|02\r\ntwo.cue|03\r\n");
    Playlist s;
    CHECK(s.load_m3u(list, error) && s.tracks.size() == 2 && s.at(s.tracks[0]).file == here + L"\\a.flac" && s.at(s.tracks[1]).file.empty(),
          "a saved list resolves the ones that are there");

    put(cue, file_line("b.flac") + two);
    gone_numbers.clear();
    CHECK(read_cue(cue, error, &gone_numbers).empty() && error == L"Cannot find the sound file that the cue sheet names" &&
              gone_numbers == std::vector<int>({1, 2}),
          "the message only when none remain");
}

static void removing_missing() {
    Str here = folder(L"dead"), error;
    put(here + L"\\kept.flac", "1");
    put(here + L"\\album.cue", file_line("album.flac") + two);  // album.flac is gone
    put(here + L"\\damaged.cue", "nothing");
    put(here + L"\\short.cue", file_line("kept.flac") + track(1, "00:00:00"));
    Str list = here + L"\\l.m3u8";
    put(list, "album.cue|01\r\nalbum.cue|02\r\ndamaged.cue|01\r\nshort.cue|07\r\nshort.cue|01\r\n");
    Playlist p;
    CHECK(p.load_m3u(list, error) && p.tracks.size() == 5, "a list as it is after a restart");
    std::vector<TrackId> gone;
    CHECK(p.drop_missing(gone) == 2 && names(p, p.tracks) == L"damaged 01,short 07,short 01",
          "rows whose sound file is absent taken off; an unreadable sheet and a lost number are not that");

    // a track taken out of an edited sheet loses its old place in the file
    put(here + L"\\short.cue", file_line("kept.flac") + track(1, "00:00:00") + track(7, "01:00:00"));
    CHECK(p.load_m3u(list, error), "read with both tracks");
    TrackId seven = -1;
    for (TrackId id : p.tracks)
        if (p.at(id).stem() == L"short 07") seven = id;
    CHECK(seven >= 0 && p.at(seven).from == 4500, "the track with its times");
    put(here + L"\\short.cue", file_line("kept.flac") + track(1, "00:00:00"));
    CHECK(p.load_m3u(list, error) && p.at(seven).file.empty() && p.at(seven).from == 0 && p.at(seven).to == -1 && !p.resolve(seven),
          "no old times for a track that is no longer in the sheet");
}

// Sheets a.cue .. f.cue, each with its own sound file
static Str six_sheets(const wchar_t* name, const char* letters) {
    Str here = folder(name);
    for (const char* c = letters; *c; c++) {
        put(here + L"\\" + wchar_t(*c) + L".flac", "1");
        put(here + L"\\" + wchar_t(*c) + L".cue", file_line(std::string(1, *c) + ".flac") + two);
    }
    return here;
}

static void limits() {
    Str here = six_sheets(L"slow", "abcdef"), error;
    Str list = here + L"\\l.m3u8";
    put(list, "a.cue|01\r\nb.cue|01\r\nc.cue|01\r\nd.cue|01\r\ne.cue|01\r\nf.cue|01\r\na.cue|02\r\n");
    auto unread = [&](Playlist& p) {
        Str out;
        for (TrackId id : p.tracks)
            if (p.at(id).file.empty()) out += p.at(id).stem() + L";";
        return out;
    };
    sheet_world.touch = note;

    // a drive letter that is on the network
    sheet_world.drive = network_drive, touched.clear();
    Playlist net;
    CHECK(net.load_m3u(list, error) && net.tracks.size() == 7 && touches(L".cue") == 0, "no sheet on a network drive opened by loading a list");
    CHECK(net.tracks.size() == 7 && net.resolve(net.tracks[0]) && touches(L"a.cue") == 1, "read when the track is wanted");
    sheet_world.drive = nullptr;

    // one second goes by for each look at the clock: three sheets fit in the time allowed
    clock_step = 1000, touched.clear();
    Playlist p;
    CHECK(p.load_m3u(list, error) && unread(p) == L"d 01;e 01;f 01;", "a list stops reading sheets after its time, but uses what it has read");
    CHECK(p.tracks.size() == 7 && p.resolve(p.tracks[3]), "resolve picks up the rest");

    Playlist f;
    CHECK(f.load(here, error) && names(f, f.tracks) == L"a 01,a 02,b 01,b 02,c 01,c 02,d,e,f",
          "a folder's sheets share one time limit; the rest leave their files as they were");
    Str one = six_sheets(L"slow1", "gh"), two_ = six_sheets(L"slow2", "ij");
    Playlist a;
    a.add_all({one, two_});
    CHECK(names(a, a.tracks) == L"g 01,g 02,h 01,h 02,i 01,i 02,j", "also across the folders added together");
    clock_step = 0;
    sheet_world.touch = nullptr;
}

static void out_of_time() {
    Str here = six_sheets(L"refresh", "abcdef"), error;
    for (const char* c = "abcdef"; *c; c++) age(here + L"\\" + wchar_t(*c) + L".flac", 10), age(here + L"\\" + wchar_t(*c) + L".cue", 10);
    const Str all = L"a 01,a 02,b 01,b 02,c 01,c 02,d 01,d 02,e 01,e 02,f 01,f 02";
    Playlist p;
    CHECK(p.load(here, error) && names(p, p.tracks) == all && !p.sheets_left, "all sheets read when there is time");
    if (p.tracks.size() != 12) return;
    const std::vector<TrackId> before = p.tracks;
    p.queue = {before[10]};
    p.at(before[10]).seconds = 7, p.at(before[10]).scanned = true;

    clock_step = 1000;  // time for three sheets
    CHECK(p.load(here, error) && p.tracks == before && !p.sheets_left, "a refresh keeps the tracks it knows of an unchanged sheet");
    CHECK(p.queue == std::vector<TrackId>{before[10]} && p.at(before[10]).seconds == 7 && p.at(before[10]).file == here + L"\\f.flac",
          "with the queue and what was measured");
    age(here + L"\\e.flac", 20), age(here + L"\\f.cue", 20);
    CHECK(p.load(here, error) && names(p, p.tracks) == L"a 01,a 02,b 01,b 02,c 01,c 02,d 01,d 02,e,f" && p.sheets_left,
          "not of a changed sheet or sound file, and that is told");
    Playlist fresh;
    CHECK(fresh.load(here, error) && fresh.sheets_left, "told at the start too");
    Str list = here + L"\\l.m3u8";
    put(list, "a.cue|01\r\nb.cue|01\r\nc.cue|01\r\nd.cue|01\r\n");
    CHECK(fresh.load_m3u(list, error) && fresh.sheets_left, "and for a saved list");
    clock_step = 0;
    CHECK(fresh.load_m3u(list, error) && !fresh.sheets_left && fresh.load(here, error) && !fresh.sheets_left, "not once all are read");
    clock_step = 1000;
    Playlist added;
    added.add_all({here});
    CHECK(added.sheets_left, "and for added folders");
    clock_step = 0;
}

static void not_to_be_told() {  // only a file that is not there is missing; anything else keeps the row
    Str here = folder(L"doubt"), out = folder(L"doubt-outside"), error;
    put(out + L"\\x.wav", "1");
    put(here + L"\\y.ape", "1");
    folder(L"doubt\\d.flac");
    Str jump = here + L"\\jump", command = L"cmd.exe /c mklink /J \"" + jump + L"\" \"" + out + L"\" >nul";
    STARTUPINFOW start_info = {};
    start_info.cb = sizeof start_info;
    PROCESS_INFORMATION made = {};
    if (CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &start_info, &made)) {
        WaitForSingleObject(made.hProcess, 30000);
        CloseHandle(made.hThread);
        CloseHandle(made.hProcess);
    }
    CHECK(exists(jump + L"\\x.wav"), "the test's junction to be made");
    const std::pair<const wchar_t*, std::string> sheets[] = {
        {L"linked", "jump\\x.wav"}, {L"refused", "..\\doubt-outside\\x.wav"}, {L"long", std::string(300, 'n') + ".wav"},
        {L"other", "y.ape"}, {L"folder", "d.flac"}, {L"gone", "gone.wav"}, {L"deeper", "no\\gone.wav"}};
    std::string rows;
    for (const auto& [name, file] : sheets) {
        put(here + L"\\" + name + L".cue", file_line(file) + two);
        for (const wchar_t* c = name; *c; c++) rows += char(*c);
        rows += ".cue|01\r\n";
        std::vector<int> absent;
        bool really = Str(name) == L"gone" || Str(name) == L"deeper";
        CHECK(read_cue(here + L"\\" + name + L".cue", error, &absent).empty() && absent.size() == (really ? 2u : 0u),
              "missing only when the file or its folder is not found");
    }
    put(here + L"\\l.m3u8", rows);
    Playlist p;
    std::vector<TrackId> gone;
    CHECK(p.load_m3u(here + L"\\l.m3u8", error) && p.drop_missing(gone) == 2 &&
              names(p, p.tracks) == L"linked 01,refused 01,long 01,other 01,folder 01",
          "only rows whose file is not there taken off");
    CHECK(RemoveDirectoryW(jump.c_str()) && exists(out + L"\\x.wav"), "the junction removed again");
}

static void lead_in() {
    Str here = folder(L"hidden"), error;
    put(here + L"\\a.flac", "1");
    Str cue = here + L"\\h.cue";
    auto listed = [&](const char* first) {
        put(cue, file_line("a.flac") + track(1, first) + track(2, "09:00:00"));
        Playlist p;
        p.load(here, error);
        return names(p, p.tracks);
    };
    CHECK(listed("00:03:00") == L"h 01,h 02", "a first track within 3 s takes the file's place");
    CHECK(listed("00:03:01") == L"a,h 01,h 02", "a later one keeps the file's row, so that the start can be heard");
    Playlist alone;
    alone.add(cue);
    CHECK(names(alone, alone.tracks) == L"h 01,h 02", "a sheet opened by itself lists only its tracks");
}

static void dropped_together() {
    Str here = folder(L"both"), error;
    for (const wchar_t* name : {L"a.flac", L"s1.wav", L"s2.wav", L"other.mp3"}) put(here + L"\\" + name, "1");
    Str album = here + L"\\a.cue", singles = here + L"\\s.cue";
    put(album, file_line("a.flac") + two);
    put(singles, file_line("s1.wav") + track(1, "00:00:00") + file_line("s2.wav") + track(2, "00:00:00"));
    auto added = [&](const std::vector<Str>& paths) {
        Playlist p;
        p.add_all(paths);
        return names(p, p.tracks);
    };
    CHECK(added({here + L"\\a.flac", album}) == L"a 01,a 02", "a sheet and its file together: the tracks once");
    CHECK(added({album, here + L"\\other.mp3", here + L"\\a.flac"}) == L"other,a 01,a 02", "in either order, at the file's place");
    CHECK(added({here + L"\\s1.wav", singles, here + L"\\s2.wav"}) == L"s1,s2", "one file per track: every song once");
    CHECK(added({album, here + L"\\other.mp3"}) == L"a 01,a 02,other", "a sheet without its file lists its tracks");
    CHECK(added({singles}) == L"s 01,s 02", "a sheet given alone lists its tracks");
    Str discs = here + L"\\d.cue";
    put(here + L"\\b.flac", "1");
    put(discs, file_line("a.flac") + two + file_line("b.flac") + track(3, "00:00:00") + track(4, "01:00:00"));
    CHECK(added({here + L"\\a.flac", discs}) == L"d 01,d 02,d 03,d 04", "the tracks of files that were not given come too");
    CHECK(added({here + L"\\s1.wav", singles}) == L"s1,s 02", "also from a sheet with one file per track");
    Str sub = folder(L"both\\in");
    put(sub + L"\\t1.wav", "1");
    put(sub + L"\\t.cue", file_line("t1.wav") + track(1, "00:00:00"));
    CHECK(added({sub, sub + L"\\t.cue"}) == L"t1", "also for a sheet given with its folder");
}

static void like_names() {  // two names that are the same when sorting ignores the sharp s
    Str here = folder(L"sharp"), error;
    put(here + L"\\x.flac", "1");
    put(here + L"\\y.flac", "1");
    put(here + L"\\Ma\u00DFe.cue", file_line("x.flac") + two);
    put(here + L"\\Masse.cue", file_line("y.flac") + two);
    Playlist p;
    CHECK(p.load(here, error) && p.tracks.size() == 4, "both sheets used");
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    sheet_world.clock = fake_clock;  // no verdict depends on how fast the PC is
    paths();
    parsing();
    refusals();
    sound_files();
    folders();
    opened_and_saved();
    pls();
    many();
    missing_files();
    removing_missing();
    limits();
    lead_in();
    dropped_together();
    like_names();
    out_of_time();
    not_to_be_told();
    return finish("cue");
}
