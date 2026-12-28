// The stand-in recorder of ui_flac_test.py. Linked in place of the real one by run.ps1, into build\test\fake only: it
// opens no audio device. "Recording" writes a WAV of faint noise at once, FAKE_SECONDS long (with FAKE_BAD, a file that
// is no WAV at all), into the folder Wasabi gives, and only in a test copy (RECORDER_DATA).
#include <windows.h>
#include <algorithm>
#include <cstdio>
#include "../src/audio.h"

struct Recorder::Impl { Str path; double seconds = 0; bool paused = false; };

Recorder::Recorder(void* window, const Str& folder, const Str&, const RecordOptions& options) : me(std::make_unique<Impl>()) {
    if (!GetEnvironmentVariableW(L"RECORDER_DATA", nullptr, 0)) return;
    wchar_t text[16] = L"3";
    GetEnvironmentVariableW(L"FAKE_SECONDS", text, 16);
    const unsigned seconds = unsigned(_wtoi(text)), rate = options.high_rate ? 48000 : 44100;
    const unsigned short channels = options.stereo || options.playing ? 2 : 1;
    for (int n = 1;; n++) {
        const Str name = folder + L"\\fake " + std::to_wstring(n);
        me->path = name + L".wav";
        if (GetFileAttributesW(me->path.c_str()) == INVALID_FILE_ATTRIBUTES && GetFileAttributesW((name + L".flac").c_str()) == INVALID_FILE_ATTRIBUTES) break;
    }
    const unsigned size = seconds * rate * channels * 2;
    struct {
        char riff[4]; unsigned size; char wave[8]; unsigned fmt; unsigned short tag, channels; unsigned rate, bytes;
        unsigned short block, bits; char data[4]; unsigned length;
    } header = {{'R', 'I', 'F', 'F'}, size + 36, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, channels, rate,
                rate * channels * 2, static_cast<unsigned short>(channels * 2), 16, {'d', 'a', 't', 'a'}, size};
    if (GetEnvironmentVariableW(L"FAKE_BAD", nullptr, 0)) header.riff[0] = 'X';
    std::vector<short> noise(65536);
    unsigned next = 1;
    for (short& sample : noise) next = next * 1103515245 + 12345, sample = short(int(next >> 20) - 2048);
    FILE* file = _wfopen(me->path.c_str(), L"wb");
    if (!file) { me->path.clear(); return; }
    fwrite(&header, 1, sizeof header, file);
    for (unsigned left = size, part; left; left -= part) part = std::min(left, 131072u), fwrite(noise.data(), 1, part, file);
    fclose(file);
    me->seconds = seconds;
    PostMessageW(static_cast<HWND>(window), WM_AUDIO, AUDIO_RECORDER, 0);
}
Recorder::~Recorder() {}
Str Recorder::stop() { return me->path; }
void Recorder::pause(bool on) { me->paused = on; }
bool Recorder::paused() const { return me->paused; }
bool Recorder::stuck() const { return false; }
Str Recorder::path() const { return me->path; }
Str Recorder::mic_id() const { return {}; }
Str Recorder::take_note() { return {}; }
Str Recorder::error() const { return {}; }
double Recorder::seconds() const { return me->seconds; }
int Recorder::take_peak() { return 0; }
int Recorder::samples(float*, int) const { return 0; }
