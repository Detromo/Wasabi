// Copies for sending (M4A, Windows' AAC encoder) and for keeping (FLAC, flac_write.cpp). Everything is written under a
// name of its own beside the target, checked, and only then given the wanted name, never over another file.
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mferror.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <atomic>
#include "audio_private.h"
#include "copy.h"
#include "flac_write.h"

// Nothing here is heard live, and the encoder does the work: small matters more than fast
#pragma clang attribute push(__attribute__((minsize)), apply_to = function)

namespace {

constexpr int CHUNK = 4096;
int copy_patience = 300;  // waits of 100 ms without any progress before Windows is given up

const wchar_t* const STOPPED = L"The copy was stopped.";
const wchar_t* const NO_ENCODER = L"This Windows cannot make M4A files, because its Media Feature Pack is not installed.";
const wchar_t* const CANNOT_READ = L"The file cannot be read.";
const wchar_t* const PART_UNREADABLE = L"Part of the file cannot be read, so no copy was saved.";

// path: what was to be written there
Str explain(DWORD error, const Str& path = {}) {
    if (!path.empty() && (error == ERROR_PATH_NOT_FOUND || error == ERROR_FILENAME_EXCED_RANGE ||
                          (error == ERROR_INVALID_NAME && path.size() > 255))) {
        Str folder = path.substr(0, path.find_last_of(L"\\/") + 1);
        if (folder.size() > 2 && folder[1] == L':') folder.insert(0, L"\\\\?\\");  // so that a long one is found too
        if (GetFileAttributesW(folder.c_str()) != INVALID_FILE_ATTRIBUTES) return L"The folder or file name is too long.";
    }
    if (error == ERROR_DISK_FULL || error == ERROR_HANDLE_DISK_FULL) return L"There is not enough room on the drive.";
    if (error == ERROR_ACCESS_DENIED || error == ERROR_WRITE_PROTECT) return L"Windows does not allow saving in that folder.";
    if (error == ERROR_PATH_NOT_FOUND) return L"That folder does not exist.";
    return L"The copy could not be saved (Windows error " + std::to_wstring(error) + L").";
}

struct Kind {  // what the first bytes of a WAV or FLAC file say
    bool wav = false;
    int channels = 0, rate = 0, bits = 0, tag = 0;
};

Kind look(HANDLE h) {
    Kind k;
    unsigned char d[40];
    auto read = [&](long long at, DWORD n) {
        DWORD got = 0;
        return SetFilePointerEx(h, {.QuadPart = at}, nullptr, FILE_BEGIN) && ReadFile(h, d, n, &got, nullptr) && got == n;
    };
    auto number = [&](int at, int bytes) {
        unsigned v = 0;
        while (bytes--) v = v << 8 | d[at + bytes];
        return v;
    };
    if (!read(0, 12)) return k;
    if (!memcmp(d, "fLaC", 4)) {
        if (read(8, 16)) k.rate = d[10] << 12 | d[11] << 4 | d[12] >> 4;
        return k;
    }
    if (memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVE", 4)) return k;
    long long at = 12;
    for (int chunk = 0; chunk < 100 && read(at, 8); chunk++) {
        const unsigned size = number(4, 4);
        if (!memcmp(d, "fmt ", 4)) {
            if (size < 16 || !read(at + 8, size < 40 ? 16 : 40)) break;
            k.wav = true;
            k.tag = int(number(0, 2)), k.channels = int(number(2, 2)), k.rate = int(number(4, 4)), k.bits = int(number(14, 2));
            if (k.tag == 0xfffe && size >= 40) k.tag = int(number(24, 2));  // "extensible": the real kind is further on
            break;
        }
        at += 8 + static_cast<long long>(size) + (size & 1);
    }
    return k;
}

bool suits(const Kind& k, CopyKind kind, Str& why) {
    if (kind == CopyKind::M4a) return true;
    if (!k.wav) why = L"A FLAC copy can only be made from a WAV file. From other files it would be larger and sound no better.";
    else if (k.tag != 1 || k.bits != 16) why = L"A FLAC copy can only be made from a 16-bit WAV file.";
    else if (k.channels != 1 && k.channels != 2) why = L"A FLAC copy can only be made from a mono or stereo file.";
    else if (k.rate != 44100 && k.rate != 48000) why = L"A FLAC copy can only be made from a file at 44.1 or 48 kHz.";
    return why.empty();
}

// The original. While this is open, others can read it but not write, rename or delete it.
struct Original {
    HANDLE h = INVALID_HANDLE_VALUE;
    ~Original() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); }
    bool open(const Str& path, Str& why) {
        if (path.find(L"://") != Str::npos) return why = L"A radio station cannot be copied.", false;
        h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) return true;
        const DWORD error = GetLastError();
        why = error == ERROR_SHARING_VIOLATION ? L"Another program is still writing to this file. Try again when it has finished."
              : error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? L"The file is no longer there." : CANNOT_READ;
        return false;
    }
};

struct Media {  // the few functions needed, from System32, the first time a copy needs them
    decltype(&MFStartup) startup;
    decltype(&MFShutdown) shutdown;
    decltype(&MFCreateMediaType) media_type;
    decltype(&MFCreateSample) sample;
    decltype(&MFCreateMemoryBuffer) memory;
    decltype(&MFCreateAttributes) attributes;
    HRESULT(WINAPI* stream)(IStream*, IMFByteStream**);
    decltype(&MFCreateSinkWriterFromURL) writer;

    bool load() {
        HMODULE plat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        auto get = [](HMODULE from, const char* name, auto& to) {
            to = from ? reinterpret_cast<std::remove_reference_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(from, name))) : nullptr;
            return to != nullptr;
        };
        return get(plat, "MFStartup", startup) && get(plat, "MFShutdown", shutdown) && get(plat, "MFCreateMediaType", media_type) &&
               get(plat, "MFCreateSample", sample) && get(plat, "MFCreateMemoryBuffer", memory) &&
               get(plat, "MFCreateAttributes", attributes) && get(plat, "MFCreateMFByteStreamOnStream", stream) &&
               get(rw, "MFCreateSinkWriterFromURL", writer);
    }
};

// A new file of our own: the encoder writes to it as a stream, and it is renamed or deleted through its own handle.
struct Output final : IStream {
    LONG refs = 1;
    HANDLE h = INVALID_HANDLE_VALUE;
    Str path;
    long long at = 0;
    std::atomic<DWORD> failed{0};       // the first write that did not work
    std::atomic<unsigned> writes{0};    // for the time limit
    std::atomic<bool> dead{false};      // given up: nothing more is written
    bool keep = false;

    bool create(const Str& name) {
        h = CreateFileW(name.c_str(), GENERIC_READ | GENERIC_WRITE | DELETE, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, CREATE_NEW,
                        FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h != INVALID_HANDLE_VALUE) path = name;
        return h != INVALID_HANDLE_VALUE;
    }
    void close() {
        if (h == INVALID_HANDLE_VALUE) return;
        FILE_DISPOSITION_INFO gone{TRUE};
        if (!keep) SetFileInformationByHandle(h, FileDispositionInfo, &gone, sizeof gone);
        const HANDLE was = h;
        h = INVALID_HANDLE_VALUE;
        CloseHandle(was);
    }
    bool put(const void* data, DWORD n) {
        DWORD wrote = 0;
        SetLastError(0);
        if (!dead && WriteFile(h, data, n, &wrote, nullptr) && wrote == n) return writes++, true;
        note(GetLastError());
        return false;
    }
    void note(DWORD why) {
        DWORD none = 0;
        failed.compare_exchange_strong(none, why ? why : ERROR_DISK_FULL);
    }
    bool go(long long to) { return SetFilePointerEx(h, {.QuadPart = to}, nullptr, FILE_BEGIN); }

    ULONG __stdcall AddRef() override { return ULONG(InterlockedIncrement(&refs)); }
    ULONG __stdcall Release() override {
        LONG left = InterlockedDecrement(&refs);
        if (!left) close(), delete this;
        return ULONG(left);
    }
    HRESULT __stdcall QueryInterface(REFIID id, void** to) override {
        bool ok = id == IID_IUnknown || id == IID_IStream || id == IID_ISequentialStream;
        *to = ok ? this : nullptr;
        if (ok) AddRef();
        return ok ? S_OK : E_NOINTERFACE;
    }
    HRESULT __stdcall Read(void* to, ULONG want, ULONG* got) override {
        DWORD n = 0;
        const bool ok = go(at) && ReadFile(h, to, want, &n, nullptr);
        at += n;
        if (got) *got = n;
        return ok ? S_OK : STG_E_READFAULT;
    }
    HRESULT __stdcall Write(const void* from, ULONG n, ULONG* wrote) override {
        // A failure is kept to ourselves (failed): told of it, Windows' MP4 writer sometimes never returns
        if (go(at)) put(from, n);
        else note(GetLastError());
        at += n;
        if (wrote) *wrote = n;
        return S_OK;
    }
    HRESULT __stdcall Seek(LARGE_INTEGER by, DWORD from, ULARGE_INTEGER* now) override {
        LARGE_INTEGER size{};
        if (from == STREAM_SEEK_END && !GetFileSizeEx(h, &size)) return STG_E_SEEKERROR;
        long long to = by.QuadPart + (from == STREAM_SEEK_CUR ? at : size.QuadPart);
        if (to < 0) return STG_E_INVALIDFUNCTION;
        at = to;
        if (now) now->QuadPart = ULONGLONG(at);
        return S_OK;
    }
    HRESULT __stdcall Stat(STATSTG* s, DWORD) override {
        LARGE_INTEGER size{};
        *s = {};
        s->type = STGTY_STREAM, s->grfMode = STGM_READWRITE;
        if (!GetFileSizeEx(h, &size)) return STG_E_ACCESSDENIED;
        s->cbSize.QuadPart = ULONGLONG(size.QuadPart);
        return S_OK;
    }
    HRESULT __stdcall SetSize(ULARGE_INTEGER n) override {
        if (!go(static_cast<long long>(n.QuadPart)) || !SetEndOfFile(h)) note(GetLastError());
        return S_OK;
    }
    HRESULT __stdcall Commit(DWORD) override { return S_OK; }
    HRESULT __stdcall Revert() override { return S_OK; }
    HRESULT __stdcall CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT __stdcall LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT __stdcall UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT __stdcall Clone(IStream**) override { return E_NOTIMPL; }
};

struct Held {  // lets go of an Output
    Output* file = new Output;
    ~Held() { file->Release(); }
    Output* operator->() const { return file; }
};

// Gives the file behind a handle the wanted name, or the same with " 2", " 3" ... Never takes another file's place.
Str give_name(HANDLE h, const Str& target, Str& error) {
    size_t name = target.find_last_of(L"\\/"), dot = target.rfind(L'.');
    if (dot == Str::npos || (name != Str::npos && dot <= name + 1)) dot = target.size();
    for (int number = 1; number < 1000; number++) {
        const Str next = target.substr(0, dot) + (number > 1 ? L" " + std::to_wstring(number) : L"") + target.substr(dot);
        Str room(sizeof(FILE_RENAME_INFO) / 2 + next.size(), 0);
        auto info = reinterpret_cast<FILE_RENAME_INFO*>(room.data());
        info->ReplaceIfExists = FALSE;
        info->FileNameLength = DWORD(next.size() * 2);
        memcpy(info->FileName, next.c_str(), next.size() * 2);
        if (SetFileInformationByHandle(h, FileRenameInfo, info, DWORD(room.size() * 2))) return next;
        const DWORD why = GetLastError();
        if (why != ERROR_ALREADY_EXISTS && why != ERROR_FILE_EXISTS && GetFileAttributesW(next.c_str()) == INVALID_FILE_ATTRIBUTES)
            return error = explain(why, next), Str();
    }
    return error = L"There are too many files with this name already.", Str();
}

// What is to be copied, in frames at the rate of the copy
struct Part {
    Str source;
    int rate = RATE;
    long long from = 0, to = LLONG_MAX;
};

// Gives the samples of the part to use(16-bit samples, frames). false: it said so, or the sound could not be read
template <class F> bool samples(Decoder& file, const Part& part, int channels, const volatile bool* quit, Str& error, F&& use) {
    float in[CHUNK * 2];
    short out[CHUNK * 2];
    long long done = part.from;
    if (!file.seek(part.from)) return error = PART_UNREADABLE, false;
    while (done < part.to) {
        if (quit && *quit) return error = STOPPED, false;
        const int n = file.read(in, int(std::min<long long>(CHUNK, part.to - done)));
        if (n <= 0) break;
        for (int i = 0; i < n * channels; i++) out[i] = short(lrintf(std::clamp(in[i], -1.f, 32767 / 32768.f) * 32768));
        if (!use(out, n)) return false;
        done += n;
    }
    if (file.broken()) return error = PART_UNREADABLE, false;
    if (done == part.from) return error = L"There is nothing to save in this part.", false;
    return true;
}

// ---------------------------------------------------------------- is the M4A the same sound?

// The loudness of each second, of each channel. An AAC encoder starts its sound late by its delay: at most 2112 frames,
// the largest in use (Apple's); the frames of 1024 around it smear sound by as much again as one of them. So a second of
// the copy holds at least the source's second without its first 1024 and last 3136 frames, and at most that second with
// the 3136 frames before it and the 1024 after it.
constexpr int EARLY = 1024, LATE = 2112 + 1024;

struct Loudness {
    // Sums of squares; head, tail: of the edges; step: of the change from sample to sample, which is large for high sound
    struct Second { double all = 0, head = 0, tail = 0, step = 0; };
    std::vector<Second> seconds[2];
    long long frames = 0;
    double before[2] = {};

    void add(const short* s, int n, int channels, int rate) {
        for (int i = 0; i < n; i++, frames++) {
            const size_t second = size_t(frames / rate);
            const int in = int(frames % rate);
            for (int c = 0; c < channels; c++) {
                if (second >= seconds[c].size()) seconds[c].push_back({});
                Second& now = seconds[c][second];
                const double value = s[i * channels + c], square = value * value, step = value - before[c];
                before[c] = value;
                now.all += square, now.step += step * step;
                if (in < EARLY) now.head += square;
                if (in >= rate - LATE) now.tail += square;
            }
        }
    }
};

// Within 3 dB either way. Nothing below -60 dBFS counts as too loud; silence
// passes for sound below about -72 dBFS
enum class Match { same, different, high };  // high: what is missing is nearly all above 16 kHz

Match alike(const Loudness& source, const Loudness& copy, int channels, int rate) {
    if (llabs(copy.frames - source.frames) > rate / 10) return Match::different;  // the length, to 0.1 s
    const double loud = rate * 33. * 33., quiet = rate * 5.8 * 5.8;
    const double edge = sin(3.14159265358979 * 16000 / rate), high = 4 * edge * edge;  // step / all of a 16 kHz tone
    for (int c = 0; c < channels; c++) {
        const auto& s = source.seconds[c];
        for (size_t k = 0; k < s.size(); k++) {
            const double got = k < copy.seconds[c].size() ? copy.seconds[c][k].all : 0;
            const double least = std::max(0., s[k].all - s[k].head - s[k].tail);
            const double most = s[k].all + (k ? s[k - 1].tail : 0) + (k + 1 < s.size() ? s[k + 1].head : 0);
            if (got < least / 2 - quiet) return s[k].step > high * s[k].all ? Match::high : Match::different;
            if (got > most * 2 + loud) return Match::different;
        }
    }
    return Match::same;
}

// Reads the finished M4A back. quit and ticks: between pieces
Match same_loudness(const Str& path, const Loudness& source, int channels, int rate, const volatile bool* quit,
                   std::atomic<unsigned>& ticks, std::atomic<int>& percent) {
    auto file = Decoder::open(path, channels, rate);
    if (!file) return Match::different;
    Loudness copy;
    float in[CHUNK * 2];
    short out[CHUNK * 2];
    for (int n; (n = file->read(in, CHUNK)) > 0; ticks++) {
        if ((quit && *quit) || copy.frames > source.frames + rate) return Match::different;
        for (int i = 0; i < n * channels; i++) out[i] = short(std::clamp(lrintf(in[i] * 32768), -32768l, 32767l));
        copy.add(out, n, channels, rate);
        percent = 80 + int(std::min<long long>(19, copy.frames * 19 / std::max(1ll, source.frames)));
    }
    return file->broken() ? Match::different : alike(source, copy, channels, rate);
}

// ---------------------------------------------------------------- M4A

template <class T> struct Ref {
    T* p = nullptr;
    ~Ref() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
};

// Everything that calls Windows' encoder. It runs on a thread of its own, which keeps this alive if it is given up.
struct Job {
    LONG owners = 2;  // the thread and the caller
    Part part;
    Media media;
    Output* out;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    volatile bool stop = false;
    std::atomic<unsigned> ticks{0};  // not of samples handed in: a stuck MP4 writer still takes one a second
    std::atomic<int> percent{0};
    std::atomic<bool> reading{true};  // the original is being opened, searched or read: a slow drive may take long
    bool ok = false;
    Str error;

    Job(const Part& p, const Media& m, Output* o) : part(p), media(m), out(o) { out->AddRef(); }
    void release() {
        if (InterlockedDecrement(&owners)) return;
        out->Release();
        CloseHandle(done);
        delete this;
    }

    bool encode(Loudness& loud, int& channels) {
        auto file = Decoder::open(part.source, 2, part.rate);
        if (file && file->source_channels() == 1) file = Decoder::open(part.source, 1, part.rate);
        if (!file) return error = aac_missing() ? NO_ENCODER : CANNOT_READ, false;
        channels = std::min(2, file->source_channels());
        const double seconds = file_seconds(part.source);
        const long long end = std::min(part.to, seconds > 0 ? llround(seconds * part.rate) : LLONG_MAX);
        const long long total = end < LLONG_MAX ? std::max(1ll, end - part.from) : 0;
        reading = false, ticks++;

        Ref<IMFByteStream> bytes;
        Ref<IMFAttributes> about;
        Ref<IMFSinkWriter> writer;
        Ref<IMFMediaType> aac, pcm;
        DWORD stream = 0;
        const UINT32 rate = UINT32(part.rate), c = UINT32(channels);
        auto describe = [&](IMFMediaType* type, const GUID& format, UINT32 per_second) {
            type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
            type->SetGUID(MF_MT_SUBTYPE, format);
            type->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
            type->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, rate);
            type->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, c);
            type->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, per_second);
        };
        const Str failed = L"Windows could not make the M4A file.";
        if (FAILED(media.stream(out, &bytes)) || FAILED(media.attributes(&about, 1)) ||
            FAILED(about->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4)) ||
            FAILED(media.media_type(&aac)) || FAILED(media.media_type(&pcm))) return error = failed, false;
        describe(aac.p, MFAudioFormat_AAC, channels == 1 ? 12000 : 20000);  // 96 and 160 kbit/s
        describe(pcm.p, MFAudioFormat_PCM, rate * c * 2);
        pcm->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, c * 2);
        if (FAILED(media.writer(nullptr, bytes.p, about.p, &writer)) || FAILED(writer->AddStream(aac.p, &stream)) ||
            FAILED(writer->SetInputMediaType(stream, pcm.p, nullptr)) || FAILED(writer->BeginWriting())) return error = failed, false;

        long long frames = 0;
        reading = true;
        const bool read = samples(*file, part, channels, &stop, error, [&](const short* s, int n) {
            reading = false;
            Ref<IMFSample> sample;
            Ref<IMFMediaBuffer> memory;
            BYTE* to;
            const DWORD size = DWORD(n * channels * 2);
            if (FAILED(media.sample(&sample)) || FAILED(media.memory(size, &memory)) || FAILED(memory->Lock(&to, nullptr, nullptr)))
                return error = failed, false;
            memcpy(to, s, size);
            memory->Unlock();
            memory->SetCurrentLength(size);
            sample->AddBuffer(memory.p);
            const long long start = frames * 10000000 / rate;
            loud.add(s, n, channels, part.rate);
            frames += n;
            sample->SetSampleTime(start);
            sample->SetSampleDuration(frames * 10000000 / rate - start);
            if (FAILED(writer->WriteSample(stream, sample.p)) || out->failed) return error = failed, false;
            if (total) percent = int(std::min<long long>(79, frames * 79 / total));
            reading = true;  // the next piece
            return true;
        });
        reading = false;
        if (!read) return false;
        if (FAILED(writer->Finalize())) return error = failed, false;
        percent = 80;
        return true;
    }

    void run() {
        const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        if (FAILED(media.startup(MF_VERSION, MFSTARTUP_LITE))) error = NO_ENCODER;
        else {
            Loudness loud;
            int channels = 0;
            ok = encode(loud, channels);
            if (out->failed) ok = false, error = explain(out->failed);
            const Match match = ok ? same_loudness(out->path, loud, channels, part.rate, &stop, ticks, percent) : Match::same;
            if (match != Match::same) {
                ok = false, error = L"The M4A file did not come out right, so it was not kept.";
                if (match == Match::high) error += L" Part of the sound is nearly all above 16 kHz, which M4A leaves out.";
            }
            if (stop) ok = false, error = STOPPED;
            media.shutdown();
        }
        if (com) CoUninitialize();
    }
};

// percent only ever rises
void show(volatile int* percent, int value) { if (percent && value > *percent) *percent = value; }

Str to_m4a(const Part& part, const Str& temp, const Str& target, Str& error, const volatile bool* quit,
           volatile int* percent) {
    Media media;
    if (!media.load()) return error = NO_ENCODER, Str();
    Held out;
    if (!out->create(temp + L".part")) return error = explain(GetLastError(), target), Str();
    struct Mine {
        Job* job;
        ~Mine() { job->release(); }
    } mine{new Job(part, media, out.file)};
    Job* const job = mine.job;
    HANDLE thread = CreateThread(nullptr, 0, [](void* p) -> DWORD {
        Job* job = static_cast<Job*>(p);
        job->run();
        SetEvent(job->done);
        job->release();
        return 0;
    }, job, 0, nullptr);
    if (!thread) return job->release(), error = explain(GetLastError()), Str();
    CloseHandle(thread);

    unsigned seen = 0;
    // Waits without progress, counted apart: reading the original (slow) may take ten times as long as Windows (quiet)
    for (int quiet = 0, slow = 0, stopping = 0; WaitForSingleObject(job->done, 100) != WAIT_OBJECT_0;) {
        show(percent, job->percent);
        if (quit && *quit) job->stop = true;
        const unsigned now = job->ticks + out->writes;
        if (now != seen) quiet = slow = 0;
        else job->reading ? slow++ : quiet++;
        seen = now;
        if (quiet < copy_patience && slow < copy_patience * 10 && (!job->stop || ++stopping < 30)) continue;
        error = job->stop ? Str(STOPPED) : L"Windows stopped answering while making the M4A file.";
        job->stop = true;
        out->dead = true;
        DeleteFileW(out->path.c_str());  // the name goes now; the thread may hold the file a little longer
        return Str();
    }
    Str saved;
    if (!job->ok) error = job->error;
    else if (quit && *quit) error = STOPPED;
    else if (!FlushFileBuffers(out->h)) error = explain(GetLastError());
    else saved = give_name(out->h, target, error);
    out->keep = !saved.empty();
    out->dead = true;
    out->close();  // now, not when the thread lets go of its share: nothing is to be left behind on return
    return saved;
}

// ---------------------------------------------------------------- FLAC

// flac_from_wav says nothing while it works. So another thread watches the file it writes grow, and, while it then reads
// that back, moves on at a pace taken from how long the writing took.
struct Watch {
    Str path;
    long long whole;
    volatile int* percent;
    HANDLE end = CreateEventW(nullptr, TRUE, FALSE, nullptr), thread = nullptr;

    Watch(const Str& p, long long w, volatile int* to) : path(p), whole(std::max(1ll, w)), percent(to) {
        if (to) thread = CreateThread(nullptr, 0, [](void* me) -> DWORD { return static_cast<Watch*>(me)->run(), 0; }, this, 0, nullptr);
    }
    ~Watch() {
        SetEvent(end);
        if (thread) WaitForSingleObject(thread, INFINITE), CloseHandle(thread);  // it only waits on `end`, 0.1 s at most
        CloseHandle(end);
    }
    void run() {
        long long size = 0;
        int written = 0, still = 0;
        while (WaitForSingleObject(end, 100) == WAIT_TIMEOUT) {
            HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
            LARGE_INTEGER now{};
            if (h != INVALID_HANDLE_VALUE) {
                GetFileSizeEx(h, &now);
                CloseHandle(h);
            }
            if (now.QuadPart > size) {
                size = now.QuadPart, written++, still = 0;
                show(percent, 30 + int(std::min(40ll, size * 40 / whole)));
            } else if (written && ++still > written / 60 && *percent < 89) {
                still = 0;
                show(percent, *percent + 1);
            }
        }
    }
};

// A running mark of 16-bit samples: any one that differs changes it (FNV-1a)
void mix(unsigned long long& mark, const short* s, int n) {
    for (int i = 0; i < n; i++) mark = (mark ^ static_cast<unsigned short>(s[i])) * 1099511628211ull;
}

bool disk_full(const Str& why) {  // flac_from_wav gives Windows' own words
    wchar_t text[256];
    for (const DWORD error : {DWORD(ERROR_DISK_FULL), DWORD(ERROR_HANDLE_DISK_FULL)}) {
        const DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, 256, nullptr);
        if (!why.empty() && Str(text, n).find(why) == 0) return true;
    }
    return false;
}

struct Scrap {  // a file made here, deleted on leaving
    Str path;
    ~Scrap() { if (!path.empty()) DeleteFileW(path.c_str()); }
};

struct WavHeader {  // 16-bit, 44 bytes, as flac_from_wav takes it
    char riff[4];
    unsigned size;
    char wave[8];
    unsigned format_size;
    unsigned short tag, channels;
    unsigned rate, per_second;
    unsigned short frame, bits;
    char data[4];
    unsigned data_size;
};
static_assert(sizeof(WavHeader) == 44);

Str to_flac(const Part& part, int channels, const Str& temp, const Str& target, Str& error,
            const volatile bool* quit, volatile int* percent) {
    auto file = Decoder::open(part.source, channels, part.rate);
    if (!file) return error = CANNOT_READ, Str();
    const double seconds = file_seconds(part.source);
    const long long end = std::min(part.to, seconds > 0 ? llround(seconds * part.rate) : part.from);
    const long long total = std::max(1ll, end - part.from);

    // The part as a WAV of its own: flac_from_wav deletes what it is given, so never the original. Named .part, so that
    // one left by a killed program is not taken for a recording.
    Scrap scrap;
    long long data = 0;
    unsigned long long source = 0, copy = 0;  // marks of what was read, and of what the FLAC holds
    {
        Held wav;
        if (!wav->create(temp + L".part")) return error = explain(GetLastError(), target), Str();
        WavHeader head{};
        bool ok = wav->put(&head, 44) && samples(*file, part, channels, quit, error, [&](const short* s, int n) {
            data += static_cast<long long>(n) * channels * 2;
            mix(source, s, n * channels);
            show(percent, int(std::min<long long>(30, data / (channels * 2) * 30 / total)));
            return data <= 0xffffffffll - 44 && wav->put(s, DWORD(n * channels * 2));
        });
        const unsigned bytes = unsigned(data), c = unsigned(channels), rate = unsigned(part.rate);
        head = {{'R', 'I', 'F', 'F'}, bytes + 36, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, static_cast<unsigned short>(c), rate,
                rate * c * 2, static_cast<unsigned short>(c * 2), 16, {'d', 'a', 't', 'a'}, bytes};
        ok = ok && wav->go(0) && wav->put(&head, 44);
        if (!ok) {
            if (wav->failed) error = explain(wav->failed);
            else if (error.empty()) error = L"This part is too long for a FLAC copy.";
            return Str();
        }
        wav->keep = true;
        scrap.path = wav->path;
    }
    file.reset();

    Scrap made;
    Str why;
    const bool taken = GetFileAttributesW((temp + L".flac").c_str()) != INVALID_FILE_ATTRIBUTES;
    {
        Watch watch(temp + L"." + std::to_wstring(GetCurrentThreadId()) + L".part", data, percent);
        made.path = flac_from_wav(scrap.path, why, quit);
    }
    if (made.path.empty() && !taken) DeleteFileW((temp + L".flac").c_str());  // it can leave its FLAC when it fails
    if (quit && *quit) return error = STOPPED, Str();
    if (made.path.empty()) {
        if (disk_full(why)) return error = explain(ERROR_DISK_FULL), Str();
        return error = L"The FLAC copy could not be made (" + why + L").", Str();
    }
    HANDLE h = CreateFileW(made.path.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    for (int tries = 0; h == INVALID_HANDLE_VALUE && GetLastError() == ERROR_SHARING_VIOLATION && tries < 20; tries++) {  // a virus scanner
        Sleep(100);
        h = CreateFileW(made.path.c_str(), GENERIC_READ | DELETE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) return error = explain(GetLastError()), Str();
    // Under a .part name while it is compared with the original: flac_from_wav compared it only with the WAV
    Str saved;
    const Str checked = give_name(h, temp + L"f.part", error);
    if (!checked.empty()) {
        made.path = checked;
        auto back = Decoder::open(checked, channels, part.rate);
        long long frames = 0;
        const bool read = back && samples(*back, Part{checked, part.rate}, channels, quit, error, [&](const short* s, int n) {
            mix(copy, s, n * channels);
            frames += n;
            show(percent, 90 + int(std::min<long long>(9, frames * 9 / total)));
            return true;
        });
        if (quit && *quit) error = STOPPED;
        else if (!read || copy != source || frames * channels * 2 != data)
            error = L"The FLAC copy did not come out the same as the original, so it was not kept.";
        else saved = give_name(h, target, error);
    }
    CloseHandle(h);
    if (!saved.empty()) made.path.clear();
    return saved;
}

}  // namespace

bool can_copy(const Str& source, CopyKind kind, Str& why) {
    why.clear();
    Original original;
    if (!original.open(source, why) || !suits(look(original.h), kind, why)) return false;
    Media media;
    if (kind == CopyKind::M4a && !media.load()) return why = NO_ENCODER, false;
    return true;
}

Str save_copy(const Str& source, const Piece& piece, double start, double end, const Str& wanted, CopyKind kind, Str& error,
              const volatile bool* quit, volatile int* percent) {
    error.clear();
    if (percent) *percent = 0;
    Original original;
    if (!original.open(source, error)) return Str();
    const Kind found = look(original.h);
    if (!suits(found, kind, error)) return Str();
    if (quit && *quit) return error = STOPPED, Str();

    // WAV and FLAC at 48 kHz stay so; everything else is played, and so copied, at 44.1 kHz
    Part part{source, found.rate == 48000 ? 48000 : RATE};
    auto frames = [&](long long at_44100) { return llround(double(std::clamp(at_44100, 0ll, 1ll << 40)) * part.rate / RATE); };
    const long long first = frames(piece.first), last = piece.last < 0 ? LLONG_MAX : frames(piece.last);
    part.from = first + llround(std::clamp(start, 0., 1e9) * part.rate);
    part.to = end < 0 ? last : std::min(last, first + llround(std::min(end, 1e9) * part.rate));
    if (part.to <= part.from) return error = L"There is nothing to save in this part.", Str();

    Str target = wanted;  // Windows drops dots and spaces at the end of a name; this way of renaming would keep them
    while (!target.empty() && (target.back() == L'.' || target.back() == L' ')) target.pop_back();
    const size_t slash = target.find_last_of(L"\\/");
    const Str folder = slash == Str::npos ? L".\\" : target.substr(0, slash + 1);
    static std::atomic<unsigned> count;
    // Short: a path that is only just allowed must still have room beside it
    const Str temp = folder + L"wc" + std::to_wstring((GetTickCount64() ^ static_cast<unsigned long long>(GetCurrentProcessId()) << 12) % 100000000) +
                   L"-" + std::to_wstring(++count);
    const Str saved = kind == CopyKind::M4a ? to_m4a(part, temp, target, error, quit, percent)
                                            : to_flac(part, found.channels, temp, target, error, quit, percent);
    if (!saved.empty() && percent) *percent = 100;
    return saved;
}

#pragma clang attribute pop
