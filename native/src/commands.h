// The options of Wasabi's command line, the bytes they travel in to the open copy, and where Wasabi keeps its data.
//   --play --pause --stop --next --previous --record --stop-recording --show --volume=0..100 --sleep=0..1440 (0: off)
// Each states a result and none toggles. Anything doubtful refuses the whole line, so that nothing is done by mistake.
#pragma once
#include <string>
#include <vector>

using Str = std::wstring;

// In the order they are to be carried out: recording after the player, so that it wins
enum class Verb : int { Volume, Previous, Next, Play, Pause, Stop, Record, StopRecording, Sleep, Show };
struct Command {
    Verb verb;
    int value = 0;  // Volume: 0..100; Sleep: minutes; else 0
};
using Commands = std::vector<Command>;  // in the order of Verb, and at most one of each kind that could contradict

// words: the command line without the program's name. A word that starts with "-" is an option, never a file name;
// "--add" is let through for Explorer's "Add to Wasabi". false: an unknown option, a bad value or two that contradict.
// Then there are no commands, why says which word, and the caller must do nothing with the line, its files included.
bool parse_commands(const std::vector<Str>& words, Commands&, Str& why);
std::string pack_commands(const Commands&);                        // empty: nothing to send, or not as parse_commands gives
bool unpack_commands(const void* data, size_t size, Commands&);    // untrusted bytes; false and no commands if anything is off

// Wasabi's data folder: recorder_data if testing (RECORDER_DATA is set), else "Wasabi data" beside the program if that
// folder exists, else Workstation in appdata. Creates nothing. Recordings are not kept here.
Str data_folder(const Str& exe, const Str& recorder_data, const Str& appdata, bool testing);
