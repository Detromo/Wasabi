// AAC and M4A through Windows' Media Foundation, loaded only when such a file is opened.
// Plain AAC goes straight to Windows' decoder, on our own thread. Media Foundation's file reader costs about ten times as
// much while playing, because it passes every frame through several threads; it is used only for the unusual files.
#include "stream.h"
#include <windows.h>
#include <initguid.h>
#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mftransform.h>
#include <mferror.h>
#include <limits.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <atomic>

namespace {

const GUID AAC_DECODER = {0x32d186a7, 0x218f, 0x4c75, {0x88, 0x76, 0xdd, 0x77, 0x27, 0x3a, 0x89, 0x99}};

template <class T> struct Com {
    T* p = nullptr;
    ~Com() { if (p) p->Release(); }
    T** operator&() { return &p; }
    T* operator->() const { return p; }
};

struct Media {  // the few functions needed
    decltype(&MFStartup) startup;
    decltype(&MFShutdown) shutdown;
    decltype(&MFCreateMediaType) media_type;
    decltype(&MFCreateSample) sample;
    decltype(&MFCreateMemoryBuffer) memory;
    HRESULT(WINAPI* stream)(IStream*, IMFByteStream**);
    decltype(&MFCreateSourceReaderFromByteStream) reader;
    bool ready = false;
} media;
bool missing = false;

BOOL CALLBACK load_media(PINIT_ONCE, void*, void**) {
    HMODULE plat = LoadLibraryExW(L"mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    HMODULE rw = LoadLibraryExW(L"mfreadwrite.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    auto get = [](HMODULE from, const char* name, auto& to) {
        to = from ? reinterpret_cast<std::remove_reference_t<decltype(to)>>(reinterpret_cast<void*>(GetProcAddress(from, name))) : nullptr;
        return to != nullptr;
    };
    media.ready = get(plat, "MFStartup", media.startup) && get(plat, "MFShutdown", media.shutdown) &&
                  get(plat, "MFCreateMediaType", media.media_type) && get(plat, "MFCreateSample", media.sample) &&
                  get(plat, "MFCreateMemoryBuffer", media.memory) && get(plat, "MFCreateMFByteStreamOnStream", media.stream) &&
                  get(rw, "MFCreateSourceReaderFromByteStream", media.reader);
    return TRUE;
}

unsigned big(const unsigned char* p) { return unsigned(p[0]) << 24 | p[1] << 16 | p[2] << 8 | p[3]; }

struct Layout {  // what the headers say
    bool mp4 = false, sound = false, damaged = false;
    bool unread = false;               // the file reported an error: the frames found are not all there is
    unsigned scale = 0, rate = 0;      // media time scale; sample rate
    double seconds = -1;               // of the media
    long long skip = 0, total = -1;    // in time scale units: encoder delay and real length; total -1: unknown
    int channels = 0;
    bool plain = false;                // AAC whose frames we can find ourselves
    bool other = false;                // sound, but only for Media Foundation's reader: ALAC, or a file in fragments
    bool alac = false, fragments = false;
    unsigned id = 0;                   // of the sound track
    unsigned usual = 0, step = 0;      // length of a sample in fragments: the track's usual one, and in this piece
    bool ours = false;                 // this piece is of the sound track
    double added = 0;                  // of the sound in all fragments, in time scale units
    std::vector<unsigned char> config; // AudioSpecificConfig
    long long sizes_at = 0, chunks_at = 0, groups_at = 0;  // tables of an MP4 file
    bool wide = false;                 // 64-bit places
    long long index_at = -1;           // of a file in fragments: where the index after its sound starts
    std::vector<unsigned> places;      // of every frame
    std::vector<unsigned short> sizes;
};

// Goes through the boxes of an MP4 file between two positions.
void boxes(FILE* f, long long from, long long to, Layout& all, Layout& track, unsigned& movie_scale, int depth) {
    while (from + 8 <= to && depth < 8) {
        unsigned char head[16];
        if (_fseeki64(f, from, SEEK_SET) || fread(head, 1, 8, f) != 8) return;
        long long size = big(head), body = 8;
        if (size == 1) {
            if (fread(head + 8, 1, 8, f) != 8) return;
            size = static_cast<long long>(big(head + 8)) << 32 | big(head + 12), body = 16;
        }
        if (size == 0) size = to - from;
        if (size < body || size > to - from) return void(all.damaged = true);
        auto is = [&](const char* name) { return !memcmp(head + 4, name, 4); };
        if (!depth && (is("moof") || is("mdat"))) all.index_at = -1;  // sound follows: that index was not at the end
        unsigned char d[512] = {};
        auto load = [&] { return int(fread(d, 1, size_t(std::min<long long>(sizeof d, size - body)), f)); };
        long long inside = from + body, end = from + size;
        if (is("moov") || is("mdia") || is("minf") || is("stbl") || is("edts") || is("udta") || is("ilst") || is("mvex") || is("traf")) {
            boxes(f, inside, end, all, track, movie_scale, depth + 1);
        } else if (is("trak")) {
            Layout one;
            boxes(f, inside, end, all, one, movie_scale, depth + 1);
            if (one.total < -1) one.total = llround(double(-2 - one.total) * one.scale / movie_scale);
            if (one.sound && !all.sound) {
                if (all.total >= 0) one.skip = all.skip, one.total = all.total;  // iTunes' numbers were first
                one.mp4 = true;
                one.damaged |= all.damaged, one.fragments |= all.fragments;
                all = one;
            }
        } else if (is("moof")) {
            all.fragments = true;
            bool damaged = all.damaged;  // what is in here only gives the length, so a bad box here does not spoil the file
            boxes(f, inside, end, all, track, movie_scale, depth + 1);
            all.damaged = damaged;
        } else if (is("mfra") && !depth) {
            all.index_at = from;
        } else if (is("tkhd")) {
            if (load() >= 24) track.id = big(d + (d[0] ? 20 : 12));
        } else if (is("trex")) {
            if (load() >= 16 && big(d + 4) == all.id) all.usual = big(d + 12);
        } else if (is("tfhd")) {
            int got = load(), at = 8 + (d[3] & 1 ? 8 : 0) + (d[3] & 2 ? 4 : 0);  // where this piece's own sample length is
            all.ours = got >= 8 && big(d + 4) == all.id;
            all.step = d[3] & 8 && at + 4 <= got ? big(d + at) : all.usual;
        } else if (is("trun")) {
            if (all.ours && size - body >= 8 && fread(d, 1, 8, f) == 8) {
                unsigned flags = big(d) & 0xffffff, count = big(d + 4);
                long long first = 8 + (flags & 1 ? 4 : 0) + (flags & 4 ? 4 : 0);
                int each = (flags & 0x100 ? 4 : 0) + (flags & 0x200 ? 4 : 0) + (flags & 0x400 ? 4 : 0) + (flags & 0x800 ? 4 : 0);
                if (!(flags & 0x100)) {
                    all.added += double(std::min(count, 1u << 20)) * all.step;  // the count is not trusted
                } else if (!_fseeki64(f, inside + first, SEEK_SET)) {
                    long long fit = std::max(0ll, (size - body - first) / each);
                    for (long long i = 0; i < std::min<long long>(count, fit) && fread(d, 1, size_t(each), f) == size_t(each); i++) all.added += big(d);
                }
            }
        } else if (is("meta")) {
            boxes(f, inside + 4, end, all, track, movie_scale, depth + 1);
        } else if (is("mvhd")) {
            if (load() >= 24) movie_scale = big(d + (d[0] ? 20 : 12));
        } else if (is("mdhd")) {
            if (load() >= 20) {
                track.scale = big(d + (d[0] ? 20 : 12));
                double length = d[0] ? big(d + 24) * 4294967296.0 + big(d + 28) : big(d + 16);
                if (track.scale) track.seconds = length / track.scale;
            }
        } else if (is("elst")) {  // edts comes before mdia, so the times are converted later
            int got = load(), wide = d[0] ? 20 : 12;
            unsigned count = big(d + 4);
            const unsigned char* e = d + 8;
            for (unsigned i = 0; i < count && e + wide <= d + got; i++, e += wide) {
                long long length = d[0] ? static_cast<long long>(big(e)) << 32 | big(e + 4) : big(e);
                long long start = d[0] ? static_cast<long long>(big(e + 8)) << 32 | big(e + 12) : int(big(e + 4));
                if (start < 0) continue;  // an empty stretch before the sound
                track.skip = start;
                if (length && movie_scale) track.total = -2 - length;  // still in the movie's time scale
                break;
            }
        } else if (is("stsd")) {
            if (load() >= 44) {
                track.sound = !memcmp(d + 12, "mp4a", 4) || !memcmp(d + 12, "alac", 4);
                track.alac = d[12] == 'a';
                track.rate = big(d + 40) >> 16, track.channels = d[33];
                for (int i = 44; i + 40 < int(sizeof d) && !memcmp(d + 12, "mp4a", 4); i++) {  // esds: tags 3, 4, 5
                    if (memcmp(d + i, "esds", 4)) continue;
                    const unsigned char *q = d + i + 8, *stop = d + sizeof d - 16;
                    auto open = [&](int tag) {
                        if (q >= stop || *q++ != tag) return 0;
                        int n = 0;
                        for (int k = 0; k < 4; k++) { n = n << 7 | (*q & 127); if (!(*q++ & 128)) break; }
                        return n;
                    };
                    if (!open(3)) break;
                    q += 2;
                    int flags = *q++;
                    if (flags & 128) q += 2;
                    if (flags & 64) q += *q + 1;
                    if (flags & 32) q += 2;
                    if (q >= stop || !open(4) || *q != 0x40) break;
                    q += 13;
                    int n = open(5);
                    if (n >= 2 && n <= 64 && q + n <= d + sizeof d) track.config.assign(q, q + n);
                    break;
                }
            }
        } else if (is("stsz")) {
            track.sizes_at = inside;
        } else if (is("stco") || is("co64")) {
            track.chunks_at = inside, track.wide = is("co64");
        } else if (is("stsc")) {
            track.groups_at = inside;
        } else if (is("----")) {  // iTunes: " 00000000 delay padding length", all hexadecimal
            int got = load();
            for (int i = 0; i + 90 < got; i++) {
                if (memcmp(d + i, "iTunSMPB", 8)) continue;
                unsigned delay = 0, padding = 0;
                unsigned long long length = 0;
                char text[80] = {};
                memcpy(text, d + i + 24, 79);  // after the name comes a data box with a 16-byte header
                if (sscanf(text, " %*8x %8x %8x %16llx", &delay, &padding, &length) == 3 && length && delay < 20000)
                    all.skip = delay, all.total = static_cast<long long>(length);
                break;
            }
        }
        from = end;
    }
}

const int ADTS_RATES[16] = {96000, 88200, 64000, 48000, 44100, 32000, 24000, 22050, 16000, 12000, 11025, 8000, 7350};

// Where every frame of an MP4 file is, from its three tables.
bool find_frames(FILE* f, long long size, Layout& l) {
    auto table = [&](long long at, int skip, int width, std::vector<unsigned>& to) {
        unsigned char h[12];
        if (!at || _fseeki64(f, at, SEEK_SET) || fread(h, 1, size_t(skip + 4), f) != size_t(skip + 4)) return false;
        unsigned count = big(h + skip);
        if (at + skip + 4 + static_cast<long long>(count) * width > size) return false;
        std::vector<unsigned char> raw(size_t(count) * width);
        if (fread(raw.data(), 1, raw.size(), f) != raw.size()) return false;
        to.resize(raw.size() / 4);
        for (size_t i = 0; i < to.size(); i++) to[i] = big(&raw[i * 4]);
        return true;
    };
    std::vector<unsigned> sizes, chunks, groups;
    unsigned char same[8];
    if (!l.sizes_at || _fseeki64(f, l.sizes_at, SEEK_SET) || fread(same, 1, 8, f) != 8 || big(same + 4)) return false;
    if (!table(l.sizes_at, 8, 4, sizes) || !table(l.chunks_at, 4, l.wide ? 8 : 4, chunks) || !table(l.groups_at, 4, 12, groups)) return false;
    size_t frame = 0, step = l.wide ? 2 : 1;
    for (size_t g = 0; g + 2 < groups.size() && frame < sizes.size(); g += 3) {
        size_t last = g + 3 < groups.size() ? groups[g + 3] - 1 : chunks.size() / step;
        for (size_t c = size_t(groups[g]) - 1; c < last && (c + 1) * step <= chunks.size(); c++) {
            unsigned long long at = l.wide ? static_cast<unsigned long long>(chunks[c * 2]) << 32 | chunks[c * 2 + 1] : chunks[c];
            for (unsigned k = 0; k < groups[g + 1] && frame < sizes.size(); k++, frame++) {
                if (at + sizes[frame] > static_cast<unsigned long long>(size)) return !l.places.empty();  // cut off: play what is there
                if (at > UINT_MAX || sizes[frame] > 0xffff) return false;
                l.places.push_back(unsigned(at)), l.sizes.push_back(static_cast<unsigned short>(sizes[frame]));
                at += sizes[frame];
            }
        }
    }
    return !l.places.empty();
}

Layout layout(const Str& path, bool index = false) {
    Layout all;
    FILE* f = open_file(path);
    if (!f) return all;
    unsigned char h[16] = {};
    fread(h, 1, sizeof h, f);
    _fseeki64(f, 0, SEEK_END);
    long long size = _ftelli64(f);
    if (!memcmp(h + 4, "ftyp", 4)) {
        all.mp4 = true;
        unsigned movie_scale = 0;
        Layout none;
        boxes(f, 0, size, all, none, movie_scale, 0);
        all.mp4 = true;
        if (all.added > 0 && all.scale) all.seconds = std::min(1e6, std::max(all.seconds, std::max(0., all.added - double(all.skip)) / all.scale));
        bool found = index && all.sound && find_frames(f, size, all);
        all.plain = found && !all.config.empty();
        all.other = (found && all.alac) || all.fragments;
    } else {  // bare AAC frames: count them
        long long at = 0, frames = 0;
        if (!memcmp(h, "ID3", 3)) at = 10 + (h[6] << 21 | h[7] << 14 | h[8] << 7 | h[9]) + (h[5] & 16 ? 10 : 0);
        _fseeki64(f, at, SEEK_SET);
        while (fread(h, 1, 7, f) == 7 && h[0] == 0xff && (h[1] & 0xf6) == 0xf0) {
            int length = (h[3] & 3) << 11 | h[4] << 3 | h[5] >> 5;
            if (length < 7) break;
            if (!all.rate) {
                int rate = h[2] >> 2 & 15, c = (h[2] & 1) << 2 | h[3] >> 6;
                all.rate = ADTS_RATES[rate], all.channels = c;
                all.config = {static_cast<unsigned char>(((h[2] >> 6) + 1) << 3 | rate >> 1), static_cast<unsigned char>((rate & 1) << 7 | c << 3)};
            }
            int head = h[1] & 1 ? 7 : 9;
            if (at + length > size || at > INT_MAX || h[6] & 3 || length <= head) break;  // cut off, or several blocks in one: very rare
            frames++;
            if (index) all.places.push_back(unsigned(at + head)), all.sizes.push_back(static_cast<unsigned short>(length - head));
            at += length;
            fseek(f, length - 7, SEEK_CUR);
        }
        all.scale = all.rate;
        all.sound = frames && all.rate;
        all.plain = all.sound && index && all.channels;
        if (all.sound) all.seconds = double(frames) * 1024 / all.rate;
    }
    all.unread = ferror(f);
    fclose(f);
    return all;
}

// A file for Media Foundation. Unlike its own stream it leaves the file free to be renamed.
struct Part final : IStream {
    LONG refs = 1;
    FILE* file;
    SRWLOCK lock = SRWLOCK_INIT;  // for closing the file under a call that was given up
    long long size, at = 0;
    std::atomic<unsigned> reads{0};  // finished, and whether one is going on: for the time limit below
    std::atomic<bool> reading{false};
    // end: if not negative, the file is taken to end there. This hides the index of a file in fragments: Media Foundation
    // can wait for ever on a damaged one, and then opens no other file until the program restarts. It plays without it.
    Part(FILE* f, long long end) : file(f) {
        _fseeki64(f, 0, SEEK_END);
        size = _ftelli64(f);
        if (end >= 0) size = std::min(size, end);
    }
    ULONG __stdcall AddRef() override { return ULONG(InterlockedIncrement(&refs)); }
    ULONG __stdcall Release() override {
        LONG left = InterlockedDecrement(&refs);
        if (!left) close(), delete this;
        return ULONG(left);
    }
    void close() {
        AcquireSRWLockExclusive(&lock);
        if (file) fclose(file), file = nullptr;
        ReleaseSRWLockExclusive(&lock);
    }
    HRESULT __stdcall QueryInterface(REFIID id, void** to) override {
        bool ok = id == IID_IUnknown || id == IID_IStream || id == IID_ISequentialStream;
        *to = ok ? this : nullptr;
        if (ok) AddRef();
        return ok ? S_OK : E_NOINTERFACE;
    }
    HRESULT __stdcall Read(void* to, ULONG want, ULONG* got) override {
        size_t n = size_t(std::clamp<long long>(size - at, 0, want));
        reading = true;
        AcquireSRWLockExclusive(&lock);
        n = !file || _fseeki64(file, at, SEEK_SET) ? 0 : fread(to, 1, n, file);
        ReleaseSRWLockExclusive(&lock);
        reading = false, reads++;
        at += n;
        if (got) *got = ULONG(n);
        return n || !want ? S_OK : STG_E_READFAULT;  // with "nothing more", the reader waits for ever in a damaged file
    }
    HRESULT __stdcall Seek(LARGE_INTEGER by, DWORD from, ULARGE_INTEGER* now) override {
        long long to = by.QuadPart + (from == STREAM_SEEK_CUR ? at : from == STREAM_SEEK_END ? size : 0);
        if (to < 0) return STG_E_INVALIDFUNCTION;
        at = to;
        if (now) now->QuadPart = ULONGLONG(at);
        return S_OK;
    }
    HRESULT __stdcall Stat(STATSTG* s, DWORD) override {
        *s = {};
        s->type = STGTY_STREAM, s->cbSize.QuadPart = ULONGLONG(size);
        return S_OK;
    }
    HRESULT __stdcall Write(const void*, ULONG, ULONG*) override { return STG_E_ACCESSDENIED; }
    HRESULT __stdcall SetSize(ULARGE_INTEGER) override { return STG_E_ACCESSDENIED; }
    HRESULT __stdcall CopyTo(IStream*, ULARGE_INTEGER, ULARGE_INTEGER*, ULARGE_INTEGER*) override { return E_NOTIMPL; }
    HRESULT __stdcall Commit(DWORD) override { return S_OK; }
    HRESULT __stdcall Revert() override { return S_OK; }
    HRESULT __stdcall LockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT __stdcall UnlockRegion(ULARGE_INTEGER, ULARGE_INTEGER, DWORD) override { return E_NOTIMPL; }
    HRESULT __stdcall Clone(IStream**) override { return E_NOTIMPL; }
};

struct Base : Raw {  // what both ways share
    Str path;
    Layout plan;
    bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    DWORD thread = GetCurrentThreadId();
    IMFMediaBuffer* buffer = nullptr;
    const float* data = nullptr;  // locked
    int left = 0;                 // frames in it
    long long place = 0, skip = 0, total = -1;  // place: next frame to give, counted from the start of the media

    explicit Base(const Str& p, Layout&& l) : path(p), plan(std::move(l)) {}
    ~Base() override { if (com && thread == GetCurrentThreadId()) CoUninitialize(); }
    virtual bool next(long long* at = nullptr) = 0;  // the next piece of decoded sound; at: its place, if it is known
    bool take(IMFMediaBuffer* b) {
        BYTE* bytes;
        DWORD size;
        buffer = b;
        if (FAILED(b->Lock(&bytes, nullptr, &size))) return b->Release(), buffer = nullptr, false;
        data = reinterpret_cast<const float*>(bytes), left = int(size / 4 / unsigned(channels));
        return true;
    }
    void drop() {
        if (!buffer) return;
        buffer->Unlock();
        buffer->Release();
        buffer = nullptr, left = 0;
    }
    bool measured() {
        double ratio = double(rate) / (plan.scale ? plan.scale : unsigned(rate));
        skip = llround(double(plan.skip) * ratio);
        if (plan.total >= 0) total = llround(double(plan.total) * ratio);
        return true;
    }
    int read(float* out, int frames) override {
        if (total >= 0) frames = int(std::clamp<long long>(skip + total - place, 0, frames));
        if (frames <= 0 || (!left && !next())) return 0;
        int n = std::min(frames, left);
        memcpy(out, data, size_t(n) * channels * 4);
        data += n * channels, left -= n, place += n;
        return n;
    }
    void trim(long long n) {
        n = std::clamp<long long>(n, 0, left);
        data += n * channels, left -= int(n);
    }
    long long length() override { return total; }
};

// Windows' decoder for raw AAC frames: what files and the radio share.
struct Transform {
    Com<IMFTransform> decoder;
    DWORD room = 0;
    int rate = 0, channels = 0;  // of what comes out
    unsigned largest = 0;        // bytes of a frame: a larger one is impossible, and the decoder would hang on it
    bool fixed = false;          // rate and channels are known and must stay

    bool create(const std::vector<unsigned char>& config, unsigned hz, int in_channels) {
        Com<IMFMediaType> in;
        if (FAILED(CoCreateInstance(AAC_DECODER, nullptr, CLSCTX_INPROC_SERVER, IID_IMFTransform, reinterpret_cast<void**>(&decoder))) ||
            FAILED(media.media_type(&in))) return false;
        largest = 768u * unsigned(std::max(2, in_channels)) + 64;
        std::vector<unsigned char> user(12);  // the rest of HEAACWAVEINFO: raw frames, profile unknown
        user[2] = 0xfe;
        user.insert(user.end(), config.begin(), config.end());
        in->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        in->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        in->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, hz);
        in->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, UINT32(in_channels));
        in->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        in->SetUINT32(MF_MT_AAC_PAYLOAD_TYPE, 0);
        in->SetBlob(MF_MT_USER_DATA, user.data(), UINT32(user.size()));
        return SUCCEEDED(decoder->SetInputType(0, in.p, 0)) && output();
    }
    bool output() {  // choose float sound; again when the decoder finds out more about the file
        for (DWORD i = 0;; i++) {
            Com<IMFMediaType> type;
            GUID kind;
            if (FAILED(decoder->GetOutputAvailableType(0, i, &type))) return false;
            if (FAILED(type->GetGUID(MF_MT_SUBTYPE, &kind)) || kind != MFAudioFormat_Float) continue;
            UINT32 r = 0, c = 0;
            MFT_OUTPUT_STREAM_INFO info{};
            type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &r), type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &c);
            if (!r || !c || c > 8 || (fixed && (c != UINT32(channels) || r != UINT32(rate))) || FAILED(decoder->SetOutputType(0, type.p, 0)) ||
                FAILED(decoder->GetOutputStreamInfo(0, &info))) continue;
            rate = int(r), channels = int(c), room = std::max<DWORD>(info.cbSize, 2048 * 4 * c);
            return true;
        }
    }
    // One frame of at most `largest` bytes; fill(to) copies it there and says whether it could
    template <class F> bool input(DWORD size, F fill) {
        Com<IMFSample> sample;
        Com<IMFMediaBuffer> memory;
        BYTE* to;
        if (FAILED(media.sample(&sample)) || FAILED(media.memory(std::max<DWORD>(1, size), &memory)) || FAILED(memory->Lock(&to, nullptr, nullptr))) return false;
        bool ok = fill(to);
        memory->Unlock();
        memory->SetCurrentLength(size);
        sample->AddBuffer(memory.p);
        return ok && SUCCEEDED(decoder->ProcessInput(0, sample.p, 0));
    }
    enum Got { SOUND, CHANGED, HUNGRY, BROKEN };
    Got pull(IMFMediaBuffer*& memory) {  // SOUND: memory is the caller's to release
        Com<IMFSample> sample;
        memory = nullptr;
        if (FAILED(media.sample(&sample)) || FAILED(media.memory(room, &memory))) return BROKEN;
        sample->AddBuffer(memory);
        MFT_OUTPUT_DATA_BUFFER out{0, sample.p, 0, nullptr};
        DWORD status = 0;
        HRESULT r = decoder->ProcessOutput(0, 1, &out, &status);
        if (out.pEvents) out.pEvents->Release();
        if (SUCCEEDED(r)) return SOUND;
        memory->Release(), memory = nullptr;
        if (r != MF_E_TRANSFORM_STREAM_CHANGE) return HUNGRY;
        return output() ? CHANGED : BROKEN;
    }
};

struct Plain final : Base {  // frames found by ourselves, decoded one by one
    FILE* file = nullptr;
    Transform t;
    size_t frame = 0;     // next one to decode
    int block = 1024;     // output frames of each
    bool drained = false;

    using Base::Base;
    ~Plain() override {
        drop();
        if (file) fclose(file);
    }
    bool open() {
        file = open_file(path);
        if (!file || !t.create(plan.config, plan.rate, plan.channels)) return false;
        rate = t.rate, channels = t.channels;
        if (!next()) return false;
        block = left, t.fixed = true;
        broken |= plan.unread;
        return measured() && seek(0);
    }
    bool feed() {
        if (frame >= plan.places.size()) return false;
        DWORD size = plan.sizes[frame];
        if (size > t.largest) return frame++, false;
        const unsigned place_in_file = plan.places[frame++];
        return t.input(size, [&](BYTE* to) {
            bool ok = !_fseeki64(file, place_in_file, SEEK_SET) && fread(to, 1, size, file) == size;
            if (!ok && ferror(file)) broken = true;  // skipped like a damaged frame, but not to pass for whole
            return ok;
        });
    }
    bool next(long long* = nullptr) override {
        drop();
        for (int tries = 0; tries < 50;) {
            IMFMediaBuffer* memory = nullptr;
            const Transform::Got got = t.pull(memory);
            if (got == Transform::SOUND) {
                if (take(memory) && left) return true;
                drop();
                tries++;
                continue;
            }
            if (got == Transform::BROKEN) return false;
            if (got == Transform::CHANGED) {
                rate = t.rate, channels = t.channels;
                tries++;
            } else {
                if (frame >= plan.places.size()) {
                    if (drained) return false;
                    drained = true;  // it still holds the last frame
                    t.decoder->ProcessMessage(MFT_MESSAGE_COMMAND_DRAIN, 0);
                } else if (!feed()) tries++;  // a damaged frame: go on with the following one
            }
        }
        return false;
    }
    // The first frames after a jump are not exact, so it starts a little earlier and drops them.
    bool seek(long long to) override {
        to += skip;
        if (to >= place && to - place < left) return trim(to - place), place = to, true;
        drop();
        t.decoder->ProcessMessage(MFT_MESSAGE_COMMAND_FLUSH, 0);
        drained = false;
        frame = size_t(std::max(0ll, to / block - 4));
        place = to;
        long long at = static_cast<long long>(frame) * block;
        if (frame >= plan.places.size()) return true;
        while (next() && at + left <= to) at += left;
        trim(to - at);
        return true;
    }
};

// Media Foundation's objects. A call to them runs on a thread of its own, because on some damaged files it never
// returns, although it was given all it asked for. Then they are left to that thread, which keeps this alive.
struct Source {
    Part* part = nullptr;
    IMFSourceReader* reader = nullptr;
    IMFSample* sample = nullptr;  // what the last ReadSample gave, with flags and time
    DWORD flags = 0;
    LONGLONG time = 0;
    HRESULT result = E_FAIL;  // of the last call
    bool started = false, missing = false;
    int rate = 0, channels = 0;

    void close() {
        if (sample) sample->Release(), sample = nullptr;
        if (reader) reader->Release(), reader = nullptr;
        if (started) media.shutdown(), started = false;
    }
    ~Source() {
        close();
        if (part) part->Release();
    }
    bool open(bool mp4) {
        if (FAILED(media.startup(MF_VERSION, MFSTARTUP_LITE))) return missing = true, false;
        started = true;
        Com<IMFByteStream> file;
        Com<IMFAttributes> about;
        Com<IMFMediaType> want, got;
        const DWORD audio = DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM);
        if (FAILED(media.stream(part, &file)) || FAILED(file->QueryInterface(IID_IMFAttributes, reinterpret_cast<void**>(&about)))) return false;
        about->SetString(MF_BYTESTREAM_CONTENT_TYPE, mp4 ? L"audio/mp4" : L"audio/x-ms-wma");
        if (FAILED(media.reader(file.p, nullptr, &reader)) || FAILED(media.media_type(&want))) return false;
        reader->SetStreamSelection(DWORD(MF_SOURCE_READER_ALL_STREAMS), FALSE);
        want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        want->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_Float);
        UINT32 r = 0, c = 0;
        if (FAILED(reader->SetStreamSelection(audio, TRUE)) || FAILED(reader->SetCurrentMediaType(audio, nullptr, want.p)) ||
            FAILED(reader->GetCurrentMediaType(audio, &got)) || FAILED(got->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &r)) ||
            FAILED(got->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &c)) || !r || !c || c > 8) return false;
        rate = int(r), channels = int(c);
        return true;
    }
};

// Runs a call and waits for it. The limit is for time in which nothing is read from the file, so a slow disk or network
// drive is not cut off; counted in waits, so that the computer sleeping does not use it up. False: it was given up.
// The call runs at least at the caller's priority: on a busy computer it would else fall behind the one waiting for it.
// The player waits above normal and gets 3 s, within the 5 s that the window waits for it; other callers 10 s.
template <class F> bool answered(const std::shared_ptr<Source>& source, F call) {
    struct Job {
        std::shared_ptr<Source> source;
        F call;
        int priority;
        HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // closed by whoever leaves last
        ~Job() { CloseHandle(done); }
    };
    const int priority = GetThreadPriority(GetCurrentThread());
    std::shared_ptr<Job> job(new Job{source, call, priority});
    auto run = [](void* p) -> DWORD {
        std::unique_ptr<std::shared_ptr<Job>> handed(static_cast<std::shared_ptr<Job>*>(p));
        Job& job = **handed;
        bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        const int was = GetThreadPriority(GetCurrentThread());  // the thread is Windows': give it back as it was
        if (job.priority > was) SetThreadPriority(GetCurrentThread(), job.priority);
        job.call(*job.source);
        SetThreadPriority(GetCurrentThread(), was);
        job.source.reset();  // if the call was given up, this is the last owner: it must let go while there is COM
        SetEvent(job.done);
        handed.reset();
        if (com) CoUninitialize();
        return 0;
    };
    auto handed = new std::shared_ptr<Job>(job);
    if (!QueueUserWorkItem(run, handed, WT_EXECUTELONGFUNCTION)) return delete handed, false;
    unsigned reads = source->part->reads;
    for (int quiet = 0, limit = priority > THREAD_PRIORITY_NORMAL ? 30 : 100; quiet < limit;) {  // in 100 ms
        if (WaitForSingleObject(job->done, 100) == WAIT_OBJECT_0) return true;
        unsigned now = source->part->reads;
        quiet = now != reads || source->part->reading ? 0 : quiet + 1;
        reads = now;
    }
    return false;
}

struct Other final : Base {  // Media Foundation's own reader
    bool ended = false;  // jumped past the end: the reader stays where it was, and must not be asked
    long long reached = -1;  // end of the last sound since a jump; -1: none came
    std::shared_ptr<Source> source = std::make_shared<Source>();  // empty once a call was given up

    using Base::Base;
    ~Other() override {
        drop();
        if (source && source->part) ask([](Source& s) { s.close(), s.part->close(); });
    }
    template <class F> bool ask(F call) {
        if (source && answered(source, call)) return true;
        if (source) source->part->close();  // the file must not stay open until the program ends
        source.reset();
        broken = true;
        return false;
    }
    bool open() {
        FILE* f = open_file(path);
        if (!f) return false;
        source->part = new Part(f, plan.index_at);
        bool mp4 = plan.mp4;
        if (!ask([mp4](Source& s) { s.result = s.open(mp4) ? S_OK : E_FAIL; })) return false;
        if (source->missing) missing = true;
        if (FAILED(source->result)) return false;
        rate = source->rate, channels = source->channels;
        broken |= plan.unread;
        return measured() && (!skip || seek(0));
    }
    long long stated() const { return total >= 0 ? skip + total : llround(plan.seconds * rate); }  // the end; < 0: unknown
    bool next(long long* at = nullptr) override {
        drop();
        while (!ended) {
            if (!ask([](Source& s) {
                    s.result = s.reader->ReadSample(DWORD(MF_SOURCE_READER_FIRST_AUDIO_STREAM), 0, nullptr, &s.flags, &s.time, &s.sample);
                })) return false;
            Com<IMFSample> sample;
            std::swap(sample.p, source->sample);
            DWORD flags = source->flags;
            LONGLONG time = source->time;
            if (FAILED(source->result)) return broken = true, false;
            if (flags & MF_SOURCE_READERF_ERROR) broken = true;
            if (sample.p) {
                IMFMediaBuffer* all;
                if (FAILED(sample->ConvertToContiguousBuffer(&all)) || !take(all)) return false;
                if (at) *at = llround(double(time) * rate / 1e7);
                reached = llround(double(time) * rate / 1e7) + left;
                if (left) return true;
                drop();
            }
            if (flags & (MF_SOURCE_READERF_ENDOFSTREAM | MF_SOURCE_READERF_ERROR)) {
                // A cut file just ends. More than half a second before the stated length (WMA's is not exact) is damage
                if ((reached < 0 ? place : reached) < stated() - rate / 2) broken = true;
                return false;
            }
        }
        return false;
    }
    bool seek(long long to) override {
        to += skip;
        if (to >= place && to - place < left) return trim(to - place), place = to, true;
        if (!source) return drop(), place = to, true;  // given up: no more sound
        long long at = 0, early = plan.mp4 ? 4 * 2048 : rate * 3 / 2;
        for (int tries = 0; tries < 4; tries++, early *= 3) {  // WMA can land behind the place asked for
            PROPVARIANT time{};
            time.vt = VT_I8, time.hVal.QuadPart = LONGLONG(double(std::max(0ll, to - early)) * 1e7 / rate);
            drop();
            place = to;
            if (!ask([time](Source& s) { s.result = s.reader->SetCurrentPosition(GUID_NULL, time); })) return true;
            ended = FAILED(source->result);  // past the end
            // Refused before the end that the headers give: what follows cannot be read
            if (ended && to < stated()) broken = true;
            reached = -1;
            if (!next(&at)) return true;
            if (!plan.mp4) at = (at + 255) / 256 * 256;  // its times are cut to whole ms; its blocks are 256 frames or a multiple
            // The index at the end of a file in fragments, as Windows writes it, can be a frame early
            else if (plan.fragments && (at + 2) / 256 * 256 >= at) at = (at + 2) / 256 * 256;
            if (at <= to || to <= early) break;
        }
        while (at + left <= to) {
            at += left;
            if (!next()) return true;
        }
        trim(to - at);
        return true;
    }
};

template <class T> std::unique_ptr<Raw> try_open(const Str& path, Layout&& plan) {
    auto one = std::make_unique<T>(path, std::move(plan));
    if (!one->open()) return nullptr;
    return one;
}

}  // namespace

struct AacFrames::Impl {
    bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    DWORD thread = GetCurrentThreadId();
    Transform t;
    ~Impl() {
        if (t.decoder.p) t.decoder.p->Release(), t.decoder.p = nullptr;  // before there is no more COM
        if (com && thread == GetCurrentThreadId()) CoUninitialize();
    }
};

AacFrames::AacFrames(Impl* impl) : me(impl) {}
AacFrames::~AacFrames() { delete me; }

std::unique_ptr<AacFrames> AacFrames::create(const std::vector<unsigned char>& config, unsigned rate, int channels) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, load_media, nullptr, nullptr);
    if (!media.ready) return nullptr;
    auto impl = std::make_unique<Impl>();
    if (!impl->t.create(config, rate, channels)) return nullptr;
    return std::unique_ptr<AacFrames>(new AacFrames(impl.release()));
}

bool AacFrames::decode(const unsigned char* frame, unsigned size, std::vector<float>& out, int& rate, int& channels) {
    out.clear();
    Transform& t = me->t;
    if (!size || size > t.largest ||
        !t.input(size, [&](BYTE* to) { return memcpy(to, frame, size), true; })) return false;
    for (int tries = 0; tries < 8 && out.size() < 1 << 16; tries++) {
        IMFMediaBuffer* memory = nullptr;
        const Transform::Got got = t.pull(memory);
        if (got == Transform::CHANGED && out.empty()) continue;
        if (got != Transform::SOUND) break;
        BYTE* bytes;
        DWORD length;
        if (SUCCEEDED(memory->Lock(&bytes, nullptr, &length))) {
            const float* sound = reinterpret_cast<const float*>(bytes);
            out.insert(out.end(), sound, sound + length / 4);
            memory->Unlock();
        }
        memory->Release();
    }
    rate = t.rate, channels = t.channels;
    return !out.empty();
}

std::unique_ptr<Raw> open_aac(const Str& path) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, load_media, nullptr, nullptr);
    missing = !media.ready;
    if (missing) return nullptr;
    Layout plan = layout(path, true);
    if (plan.plain) if (auto one = try_open<Plain>(path, Layout(plan))) return one;
    if (!plan.mp4 || plan.damaged || !plan.other) return nullptr;  // the reader can wait for ever for the missing part of a file
    plan.sizes = {}, plan.places = {};
    return try_open<Other>(path, std::move(plan));
}

std::unique_ptr<Raw> open_wma(const Str& path) {
    static INIT_ONCE once = INIT_ONCE_STATIC_INIT;
    InitOnceExecuteOnce(&once, load_media, nullptr, nullptr);
    double seconds = wma_seconds(path);
    if (!media.ready || seconds <= 0) return nullptr;
    Layout plan;
    plan.scale = 1000, plan.total = llround(seconds * 1000);
    return try_open<Other>(path, std::move(plan));
}

double wma_seconds(const Str& path) {  // the file properties object says it: play time less what is only for buffering
    static const unsigned char PROPERTIES[] = {0xA1, 0xDC, 0xAB, 0x8C, 0x47, 0xA9, 0xCF, 0x11, 0x8E, 0xE4, 0, 0xC0, 0x0C, 0x20, 0x53, 0x65};
    FILE* f = open_file(path);
    if (!f) return -1;
    unsigned char h[80];
    double seconds = -1;
    long long at = 30;
    for (int i = 0; i < 100 && seconds < 0 && !_fseeki64(f, at, SEEK_SET) && fread(h, 1, sizeof h, f) == sizeof h; i++) {
        unsigned long long size, time, early = 0;
        memcpy(&size, h + 16, 8), memcpy(&time, h + 64, 8);
        if (!memcmp(h, PROPERTIES, 16)) {
            unsigned char more[8];
            if (_fseeki64(f, at + 80, SEEK_SET) || fread(more, 1, 8, f) != 8) break;
            memcpy(&early, more, 8);
            seconds = std::max(0., double(time) / 1e7 - double(early) / 1e3);
        }
        if (size < 24 || size > 1 << 28) break;
        at += static_cast<long long>(size);
    }
    fclose(f);
    return seconds > 1e6 ? -1 : seconds;
}

double aac_seconds(const Str& path) {
    Layout l = layout(path);
    return !l.sound ? -1 : l.total >= 0 && l.scale ? double(l.total) / l.scale : l.seconds;
}

bool aac_missing() { return missing; }
