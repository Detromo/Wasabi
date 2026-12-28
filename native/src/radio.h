// An internet station: its stream over net.h becomes sound and song names. One thread of its own talks to the network;
// the playback thread decodes; the window asks for the state. None of the three ever waits for the network but the first.
#pragma once
#include <windows.h>
#include "audio_private.h"

enum class Home;  // net.h

enum class RadioPhase { Connecting, Filling, Playing, Reconnecting, Failed };
struct RadioState {
    RadioPhase phase = RadioPhase::Connecting;
    Str station, song, format, problem;  // problem: why it failed, or why it is connecting again
    int kbps = 0;                        // 0: unknown
    bool home = false;                   // the address given is in the home network and was refused for that
    bool downgraded = false;             // an https address or list led to plain http: not protected on the way
    double heard = 0;                    // seconds of the station's sound handed out, without the silences
};
// state() has news: call state() for each message, from the window thread only (over() is there for the playback thread).
// The next message is posted once state() has been called; if it is not, with the next news a second or more later
constexpr unsigned WM_RADIO = 0x8007;  // WM_APP + 7

class Radio {
public:
    Radio(void* window, const Str& address, Home);  // connects at once, on a thread of its own
    ~Radio();                                       // cancels, never waits; safe on any thread
    Radio(const Radio&) = delete;
    Radio& operator=(const Radio&) = delete;
    // For the playback thread only. null: no sound yet. read() of the result always gives all that is asked for, with
    // silence where there is nothing; 0 means that rate or channels changed (ask for a new part), or that the radio has
    // given up and all its sound has been played
    std::unique_ptr<Raw> part();
    bool over() const;  // given up, and nothing is left to play
    RadioState state() const;

    struct Core;  // shared with its thread
    struct Feed;  // the decoding side

private:
    std::shared_ptr<Core> core;
    std::shared_ptr<Feed> feed;
    friend size_t radio_buffered(const Radio&);
};

// What the tests change. The program never does.
struct RadioRules {
    ULONGLONG (*now)() = nullptr;                // the clock, in ms
    bool (*pause)(HANDLE stop, int ms) = nullptr;  // before connecting again; false: stop
    long long bytes = 0;                         // counters that a new Radio starts with
    double heard = 0;
};
inline RadioRules radio_rules;
int radio_threads();                  // tests: network threads that have not yet ended
int radio_builds();                   // tests: decoders set up or tried since the program began
size_t radio_buffered(const Radio&);  // tests: bytes waiting to be decoded
