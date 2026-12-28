// Standard MIDI files played with the instrument sounds that come with Windows (gm.dls). 44100 Hz stereo.
#pragma once
#include "audio_private.h"

bool is_midi(FILE*);  // "MThd", or RIFF with "RMID"
// Takes the file over. sounds: a DLS file for tests, else Windows' own gm.dls. Null: damaged or too large, or no sounds.
std::unique_ptr<Raw> open_midi(FILE*, const Str& sounds = L"");
double midi_seconds(FILE*);  // -1 if it would be refused; needs no sound set; leaves the file at its start
bool midi_sounds_missing();  // the last open_midi failure was for that reason
