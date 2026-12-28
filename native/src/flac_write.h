// A finished WAV recording into a checked FLAC (flac_write.cpp). No window, no threads of its own.
#pragma once
#include "core.h"

// Takes what Wasabi records: a plain 44-byte header, 16-bit, mono or stereo, 44.1 or 48 kHz. Anything else is refused.
// Writes <same name>.flac beside it (<name> 2.flac ... if taken), reads it back and compares every sample, then deletes
// the WAV. Returns the new path. Empty and an error: the WAV is untouched. A path while the WAV is still there: it could
// not be deleted (in use, read-only). Empty and an error, with the WAV kept and the FLAC left as others made it: the WAV
// was changed or replaced just as it was to be deleted, or another program deleted, replaced or for over 2 s held on to
// the new FLAC before it could be held here.
// While it works, nothing can write, rename or delete the WAV; reading (playing) it goes on.
// quit: give up soon. Before the FLAC has its name that is empty and "stopped"; after, its path, with the WAV kept.
Str flac_from_wav(const Str& wav, Str& error, const volatile bool* quit = nullptr);
