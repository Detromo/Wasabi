// places.txt: where each long file was stopped. One line a file, tabs between: date, place, length, path.
#pragma once
#include <vector>
#include "core.h"

constexpr double LONG_FILE = 600;  // seconds; only files this long have a place

class Places {
public:
    explicit Places(const Str& file);  // reads it; missing or damaged: whatever is good. Never throws
    double of(const Str& path, double length) const;      // seconds; 0: from the start
    void put(const Str& path, double at, double length);  // applies the rules; a length not above 0 changes nothing
    void move(const Str& from, const Str& to);            // the file has a new name
    void drop(const Str& path);
    void clear();
    // Writes what has changed, through a temporary file; with nothing left, the file is removed. false: try again later
    bool save();

private:
    struct Place {
        Str path;  // as compared: lower case, only backslashes
        long long date;
        double at, length;
    };
    Str file;
    std::vector<Place> all;  // in no order
    std::vector<Str> gone;   // dropped while the file could not be read
    bool changed = false, unread = false;  // unread: the file is there but could not be read, so must not be written over

    bool read();
    void add(Place);
    void remove(size_t);
    size_t find(const Str& key) const;  // all.size(): none
};
