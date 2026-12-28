// Cue sheets: a small text file that names the tracks inside a sound file. A cue track's path is the sheet's
// full path plus "|05" (two digits, three from 100 on), which no real file can be called.
#pragma once
#include "core.h"

struct CueTrack {
    int number = 0;      // 1..999, rising down the sheet
    Str file;            // full path of the sound file, in the sheet's folder or below it
    int from = 0, to = -1;  // 1/75 s; to -1: end of the file
    Tags tags;
};
bool is_cue(const Str& path);                                        // ends in .cue
bool split_cue_path(const Str& path, Str& cue, int& number);         // "x.cue|05"
// Tracks whose sound file cannot be used are left out; missing gets the numbers of those whose file is not there
// (not of those where that cannot be told: a link, no access, a name that is refused).
// Empty and a plain message if unusable or if none are left.
std::vector<CueTrack> read_cue(const Str& cue, Str& error, std::vector<int>* missing = nullptr);

// For the tests only: stand-ins for Windows, and a look at which paths of sheets and sound files are touched.
struct SheetWorld {
    unsigned long long (*clock)() = nullptr;        // ms, instead of GetTickCount64
    unsigned (*drive)(const wchar_t* root) = nullptr;  // instead of GetDriveTypeW
    void (*touch)(const Str& path) = nullptr;
};
inline SheetWorld sheet_world;
