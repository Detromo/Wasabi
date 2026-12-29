// A checked copy of a file, or of a part of it, as M4A or FLAC (copy.cpp). The original is only read. No window.
#pragma once
#include "audio.h"

enum class CopyKind { M4a, Flac };

// Can this file be copied as that? Quick: it looks at the name and the first bytes only. why: a sentence for the user.
bool can_copy(const Str& source, CopyKind, Str& why);

// start, end in seconds within the piece; end < 0: to its end. target: the wanted full path; a taken one gets " 2", " 3".
// Returns the new file, or empty and an error. The file has that name only after it was read back and compared.
// Blocking: call on a thread. quit: give up soon. percent: 0..100, 100 only with a path. Nothing is ever overwritten.
Str save_copy(const Str& source, const Piece&, double start, double end, const Str& target, CopyKind,
              Str& error, const volatile bool* quit = nullptr, volatile int* percent = nullptr);
