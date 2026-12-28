// Writes the tags of MP3 (ID3v2.3, ID3v2.4, ID3v1) and FLAC files. Anything it does not fully understand is refused, and
// a refused or failed file stays byte for byte as it was. No window, no shared state: safe on a thread of its own.
#pragma once
#include "core.h"

struct TagFields { Str title, artist, album, track, year, genre; };  // empty: the file has none

bool read_tag_fields(const Str& path, TagFields&, Str& why);  // false: refused, with a plain reason
// Changes only the fields that differ between `was` (as read) and `now`; an empty new value removes the field.
// false: the file was not saved; `error` says why, and where something was left if anything was.
// true with `error` not empty: saved, and `error` says what the user should know (an old version that was left).
bool write_tags(const Str& path, const TagFields& was, const TagFields& now, Str& error);
