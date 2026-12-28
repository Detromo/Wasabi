// Decoding, playing, recording, clips, waveform, spectrum. Owns all audio threads; knows nothing of the window's art.
// Results reach the window as PostMessage(window, WM_AUDIO, AudioEvent, value). Nothing here waits long for a device.
#pragma once
#include <memory>
#include <string>
#include <vector>

using Str = std::wstring;
constexpr int RATE = 44100;
constexpr unsigned WM_AUDIO = 0x8001;  // WM_APP + 1
enum AudioEvent {
    AUDIO_END,       // the last track finished; value: its token
    AUDIO_NEXT,      // playback went on into the track given to queue_next(), without a gap; value: its token
    AUDIO_BAD_FILE,  // value: token
    AUDIO_NO_DEVICE, // value: token
    AUDIO_RECORDER,  // a recorder note or error is ready
    AUDIO_WAVE,      // the waveform has news
};

struct Piece {  // a part of a file that is played as if it were a file, such as a cue track
    long long first = 0, last = -1;  // frames at RATE; last -1: to the end
    Str name;                        // stem for clips; empty: the file's own
};

// Any supported file as 16-bit or float frames at RATE. wav/aiff/mp3/flac/ogg: miniaudio; m4a/aac/wma: Media Foundation,
// loaded only when such a file is opened.
class Decoder {
public:
    static std::unique_ptr<Decoder> open(const Str& path, int channels, int rate = RATE);  // null if unreadable
    static std::unique_ptr<Decoder> open_piece(const Str& path, int channels, const Piece&);  // frame 0 is its first
    virtual ~Decoder() = default;                                    // closes the file at once
    virtual int read(float* out, int frames) = 0;                    // fewer than asked: end of file
    virtual bool seek(long long frame) = 0;                          // sample-accurate
    virtual bool broken() const = 0;  // part of the file could not be read, so 0 from read() was not its end
    virtual int source_channels() const = 0;
};
double file_seconds(const Str& path);  // -1 if unreadable

struct Sound {  // everything that can change while playing; copied in, so no locks for the caller
    int volume = 70;             // 0..100, loudness is its square
    double speed = 1;            // same pitch
    int bands[10] = {};          // dB; all 0 when the equalizer is off
    int preamp = 0, balance = 0; // dB; -100..100
    bool fade = false;           // pause and stop fade out over 0.2 s
    bool leveller = false;
};
struct Source {
    int token = 0;               // the caller's name for this playback, comes back in events
    Str path;
    float gain = 0;              // ReplayGain dB for this track, already limited by its peak; 0: none
    Piece piece{};               // the part of the file to play; positions and loops are counted in it
};

class Player {  // one playback thread for the whole program; asleep when nothing plays
public:
    explicit Player(void* window);
    ~Player();
    void play(const Source&, double start, bool paused);  // returns at once; replaces what is playing
    void queue_next(const Source*);  // decoded ahead and joined without a gap; null: nothing. Ignored while looping
    void stop(bool wait = false);    // wait: until the file is closed, at most 5 s
    void pause(bool);
    void seek(double seconds);
    void loop(double start, double end);  // seconds; end < 0: end of file; start < 0: no loop
    void set(const Sound&);          // heard within about 0.15 s, without clicks
    void output(const Str& name);    // empty: Windows default. Goes on playing on the new one
    bool active() const, paused() const, stuck() const;  // stuck: Windows audio has not answered for 8 s
    double seconds() const;          // what is audible now
    int samples(float* mono, int count) const;  // the audible moment, after the equalizer, for the display
private:
    struct Impl;
    std::unique_ptr<Impl> me;
};

struct RecordOptions {                                 // has no effect yet
    bool stereo = false, high_rate = false, playing = false;  // high_rate: 48 kHz; playing: what is heard, not the mic
    Str output;                                        // the speaker to take that from; empty: Windows default
};

class Recorder {  // microphone to a new dated WAV, header always valid, synced every 5 s
public:
    Recorder(void* window, const Str& folder, const Str& mic, const RecordOptions& = {});
    ~Recorder();                     // stops
    Str stop();                      // path, or empty if nothing was recorded
    void pause(bool);
    bool paused() const, stuck() const;
    Str path() const, take_note(), error() const;  // path is empty until sound arrives
    Str mic_id() const;              // Windows' id of the microphone being recorded; empty until it is open
    double seconds() const;          // written, without pauses
    int take_peak();                 // 0..32767 since the last call
    int samples(float* mono, int count) const;
private:
    struct Impl;
    std::unique_ptr<Impl> me;
};
std::vector<Str> microphones();
std::vector<Str> speakers();

// Copy start..end (end < 0: to the end) to a new "<name> clip.wav" beside the source, or with remove everything else
// to "<name> cut.wav". boost: as loud as possible. Returns the path, or empty and an error. Blocking; call on a thread.
// With a piece, start, end and what is left are within it, and its name takes the place of the file's.
Str save_clip(const Str& source, double start, double end, bool remove, bool boost, Str& error, const Piece& = {});

class Wave {  // shape of a file, read in the background
public:
    Wave(void* window, const Str& path, const Piece& = {});  // of a piece: times count from its start
    ~Wave();                         // lets go of the file at once
    bool busy() const, failed() const;
    double seconds() const;          // so far
    int loudest() const;
    void ask(double start, double end);  // load exact samples of this part
    bool has_detail(double start, double end) const;
    void columns(double start, double span, int count, short* low, short* high) const;  // for each screen column
private:
    struct Impl;
    std::unique_ptr<Impl> me;
};

constexpr int FFT_SIZE = 512;
void spectrum(const float* samples, int count, float* heights);  // FFT_SIZE samples to bars 0..1
