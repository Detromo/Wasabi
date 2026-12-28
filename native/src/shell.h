// Everything that talks to Windows around the window: hotkeys, dropped files, single instance, microphone level,
// file associations. No threads that poll; idle cost is zero.
#pragma once
#include "commands.h"
#include <string>
#include <vector>

constexpr unsigned WM_MIC_LEVEL = 0x8002;  // WM_APP + 2: MicLevel has news

// WM_HOTKEY arrives in the window with these ids.
enum HotkeyId { HOTKEY_RECORD = 1, HOTKEY_PLAY, HOTKEY_STOP, HOTKEY_PREV, HOTKEY_NEXT };
bool set_record_hotkey(void* window, const Str& keys);  // "Ctrl+Alt+R" etc., "off"; false if another program has it
int set_media_keys(void* window, bool on);              // how many of the 4 could be had

// Previous, play/pause and next under the taskbar's preview. They arrive as WM_COMMAND: LOWORD a HotkeyId, HIWORD TASKBAR_CLICK
constexpr unsigned TASKBAR_CLICK = 0x1800;
unsigned taskbar_message();                             // Windows sends it when the taskbar button exists: then call this
void taskbar_buttons(void* window, bool playing, bool fresh);  // fresh: the first time for this taskbar button

// The song in Windows' volume flyout and on the lock screen. Its buttons arrive as WM_MEDIA: wparam a HotkeyId,
// lparam 1 for play, 2 for pause, else 0.
constexpr unsigned WM_MEDIA = 0x8005;                   // WM_APP + 5
enum class MediaState { Off, Playing, Paused, Stopped };
void media_state(void* window, MediaState, const Str& title, const Str& artist, const Str& album);

void accept_drops(void* window);                        // then WM_DROPFILES arrives in the window
std::vector<Str> dropped_files(void* drop);             // for WM_DROPFILES; releases it

// One running copy per Windows user. The first gets files of later ones as WM_COPYDATA.
bool first_instance(const wchar_t* name);               // keeps a mutex until the program ends
bool send_to_first(const wchar_t* window_class, const std::vector<Str>& paths, bool add = false);  // absolute; empty: just show it. add: to the list, without playing
bool received_files(long long lparam, std::vector<Str>& paths, bool* add = nullptr);  // for WM_COPYDATA; false if it is not ours or damaged
std::vector<Str> command_line_files();                  // absolute paths
std::vector<Str> command_line_words();                  // all but the program's name, as given: for parse_commands
// The options of commands.h, the same way. false: no answer, or an older copy that does not know them.
// No answer in time is not a refusal: a copy that was busy may still carry the command out later.
bool send_commands(const wchar_t* window_class, const Commands&);
bool received_commands(long long lparam, Commands&);    // for WM_COPYDATA; false if it is not ours or damaged

struct MicTarget {
    Str mic;             // a name, or empty for the Windows default
    bool by_id = false;  // mic is a device id instead: that one or none
};

class MicLevel {  // the microphone's level and mute in Windows; calls are made on its own sleeping thread
public:
    explicit MicLevel(void* window);
    ~MicLevel();
    void ask(const MicTarget&, int level = -1, int muted = -1);  // change what is given, then read both; last one wins
    int level() const;   // 0..100, -1 unknown
    bool muted() const;
private:
    struct Impl;
    Impl* me;
};

// Per user, no administrator: "Open with" and Default apps for wav mp3 flac ogg m4a aac. Never takes over defaults.
bool register_files(const Str& exe, const wchar_t* root = nullptr);  // root: other registry path under HKCU, for tests
bool unregister_files(const wchar_t* root = nullptr);                // removes exactly what the other one wrote
