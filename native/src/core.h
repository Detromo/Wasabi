// Files, settings, playlist, queue, tags. No window, no audio. All paths and texts are UTF-16.
#pragma once
#include <cmath>
#include <cstdint>
#include <map>
#include <string>
#include <vector>

using Str = std::wstring;
constexpr double UNKNOWN = -2, UNREADABLE = -1;  // Track::seconds before it was read, and when it cannot be
constexpr int BANDS = 10, EQ_MOST = 12;          // dB up or down

struct Tags {  // texts are empty, number 0 and gain/peak NaN when missing
    Str title, artist, album;
    int number = 0;
    float gain = NAN, peak = NAN;  // ReplayGain in dB (track, else album), linear peak
    float album_gain = NAN, album_peak = NAN;
};
Tags read_tags(const Str& path);  // never throws; reads little; leaves no file open

struct Track {
    // path stays the identity. For a cue track it is "C:\M\album.cue|05", which no real file can be called
    Str path;
    Str file;               // cue track: the sound file it is part of; empty: path itself
    int from = 0, to = -1;  // cue track: 1/75 s; to -1: end of the file
    int64_t modified = 0;  // FILETIME
    double seconds = UNKNOWN;
    bool scanned = false;  // seconds and tags were read
    Tags tags;
    bool piece() const { return path.find(L'|') != Str::npos; }
    const Str& audio() const { return piece() ? file : path; }  // use this for every file access
    Str name() const;   // file name with extension
    Str stem() const;   // without
    Str label() const;  // "Artist - Title", or the title, or the stem
};

struct Settings {  // never rename the file or a name, existing settings must keep loading; new names at the end
    int x = -99999, y = -99999;
    Str folder, mic;  // empty: recordings folder, default microphone
    int volume = 70;
    bool shuffle = false;
    Str repeat = L"off";  // off all one
    bool on_top = false;
    Str sort = L"name", visual = L"spectrum";  // name date title album path | spectrum scope off
    bool playlist = false;
    int list_height = 190;
    bool cut = false;
    Str skin = L"Glass Classic";
    bool skins = false, boost = false;
    double speed = 1;  // 0.75 1 1.25 1.5 1.75 2
    Str hotkey = L"Ctrl+Alt+R";  // Ctrl+Alt+R, Ctrl+Alt+F9, Ctrl+Shift+F9, off
    bool eq = false, eq_open = false;
    int eq_bands[BANDS] = {};
    // new in the native version
    Str output;                   // speaker name; empty: Windows default
    int preamp = 0, balance = 0;  // dB -12..12; -100 (left) .. 100 (right)
    bool replaygain = false, media_keys = true;
    Str list_file;                // the M3U playlist that is open; empty: a folder
    Str last_file;                // what was open when the program closed, and where in it (ms)
    int last_at = 0;
    bool own_list = false;        // the list was put together or changed here: it is kept in list.m3u8 beside this file
    bool fade = true;             // pause and stop fade out
    bool remaining = false, subfolders = true, reverse = false;  // clock counts down; folders are read with what is inside them; sort order
    Str presets;                  // own equalizer settings: "Name=1,2,...;" with ten bands and the preamp
    bool album_gain = false, leveller = false;  // ReplayGain by album; even out quiet and loud parts
    bool record_flac = false, record_stereo = false, record_48k = false, record_playing = false;

    void load(const Str& file);  // missing, damaged or out of range: default. Never throws
    bool save(const Str& file) const;  // through a temporary file, so it is never half written
};

class Bookmarks {  // {normalised path: [seconds]}; keep the format, existing files must load
public:
    explicit Bookmarks(const Str& file);
    const std::vector<double>& of(const Str& path) const;
    void put(const Str& path, std::vector<double> times);  // empty removes; saves at once
    bool toggle(const Str& path, double seconds, double near_);  // true if one was added
    double beside(const Str& path, double seconds, int delta) const;  // next/previous, or -1
private:
    Str file;
    std::map<Str, std::vector<double>> all;
};
// Where bookmarks end up in a clip. end < 0: end of file
std::vector<double> carry_over(const std::vector<double>& times, double start, double end, bool remove);

using TrackId = int;  // stays the same while the program runs, also through a refresh, sort or rename
class Playlist {
public:
    Str sort = L"name", repeat = L"off";
    bool shuffle = false;
    Str folder, file;                // file: the open M3U, whose order is kept as it is
    bool deep = false, reverse = false;  // read subfolders too; sort the other way round
    std::vector<TrackId> tracks;     // in the order shown
    std::vector<TrackId> queue;      // played before anything else, then dropped
    bool sheets_left = false;        // the last folder or list read has cue sheets there was no time to read
    Track& at(TrackId id);
    bool resolve(TrackId id);   // cue track whose sheet was not read yet: read it. false: cannot
    bool load(const Str& folder, Str& error);       // unchanged files keep id, length and tags
    bool load_m3u(const Str& file, Str& error);     // .m3u/.m3u8: UTF-8 or ANSI, relative paths, #EXTINF, no http
    bool save_m3u(const Str& file, Str& error);     // UTF-8, relative paths where possible; then becomes the open file
    bool write_m3u(const Str& file, const std::vector<TrackId>& ids, Str& error) const;  // only writes
    TrackId add(const Str& path, double seconds = UNKNOWN);  // into the list; the existing id if already there
    void add_all(const std::vector<Str>& paths);    // files and folders (not deeper), at the end; keeps their order
    void remove(TrackId id);                        // from the list only, never from the disk
    void move(TrackId id, int to);                  // only when an M3U is open
    void move_all(const std::vector<TrackId>& ids, int before);  // together, to before this row; a folder becomes a list of its own
    void arrange();
    void sort_once(const Str& how, bool backwards); // a list of its own keeps its order, until asked to sort; "" only turns it round
    void mix_once();
    int drop_missing(std::vector<TrackId>& gone);   // off the list what is no longer on its drive; a drive that is away is left alone
    std::vector<TrackId> find(const Str& text) const;  // every word, in name, title, artist or album; ignores case
    void reshuffle(TrackId first = -1);
    TrackId step(TrackId current, int delta, bool automatic, bool peek = false);  // -1: none. peek: change nothing
private:
    std::vector<Track> all;
    std::vector<TrackId> order;  // shuffled
};

bool is_audio(const Str& path);  // wav mp3 flac ogg m4a aac wma aif aiff
Str rename_file(const Str& path, const Str& stem, Str& error);  // new path; empty and a readable error if it fails
bool recycle(void* window, const Str& path);
Str recordings_dir(const Str& env_file);  // RECORDINGS_DIR in the .env, else Documents\Recordings
Str exact(double seconds);                // 1:02.345; negative: "end"
Str clock_text(double seconds);           // 1:02; UNKNOWN: "", UNREADABLE: "--:--"
Str long_time(double seconds);            // 1:02:03 or 2:03
double parse_time(const Str& text);       // 83, 1:23.5 or 1:02:03; -1 if it is none of these
