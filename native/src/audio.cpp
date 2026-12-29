// Order: small helpers, file readers, sound processing, player, recorder, clips, waveform, spectrum.
#include "audio_private.h"
#include "level.h"
#include <windows.h>
#include <emmintrin.h>
#include <fcntl.h>
#include <io.h>
#include <math.h>
#include <string.h>
#include <algorithm>
#include <initguid.h>
#include <audioclient.h>
#include <mmdeviceapi.h>
#include <functiondiscoverykeys_devpkey.h>
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"
#undef L
#undef C
#undef R

#ifndef TRACE  // tests define it
#define TRACE(...) ((void)0)
#endif

namespace {

struct Guard {
    SRWLOCK& lock;
    explicit Guard(SRWLOCK& l) : lock(l) { AcquireSRWLockExclusive(&l); }
    ~Guard() { ReleaseSRWLockExclusive(&lock); }
};

template <class T> struct Com {
    T* p = nullptr;
    Com() = default;
    Com(const Com&) = delete;
    ~Com() { drop(); }
    void drop() { if (p) p->Release(), p = nullptr; }
    T** operator&() { drop(); return &p; }
    T* operator->() const { return p; }
    explicit operator bool() const { return p; }
};

struct ComThread {  // COM for this thread, for as long as this lives
    HRESULT ok = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComThread() { if (SUCCEEDED(ok)) CoUninitialize(); }
};

// Something with its own thread. Both the owner and the thread hold it, so if Windows audio hangs the owner can leave.
struct Shared {
    LONG refs = 1;
    SRWLOCK lock = SRWLOCK_INIT;
    HANDLE wake = CreateEventW(nullptr, FALSE, FALSE, nullptr), thread = nullptr;
    volatile bool quit = false;
    virtual ~Shared() {
        CloseHandle(wake);
        if (thread) CloseHandle(thread);
    }
    virtual void run() = 0;
    void launch() {
        InterlockedIncrement(&refs);
        thread = CreateThread(nullptr, 1 << 19, [](void* me) -> DWORD {
            static_cast<Shared*>(me)->run();
            static_cast<Shared*>(me)->release();
            return 0;
        }, this, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
        if (!thread) InterlockedDecrement(&refs);
    }
    void release() { if (!InterlockedDecrement(&refs)) delete this; }
    bool finish(DWORD ms) {  // false: it hangs
        quit = true;
        SetEvent(wake);
        return !thread || WaitForSingleObject(thread, ms) == WAIT_OBJECT_0;
    }
};

// Frame numbers are limited to this, years of sound, so that sums and products of them cannot overflow
constexpr long long FAR_FRAME = 1ll << 40;

short to_short(float x) { return short(lrintf(std::clamp(x, -1.f, 32767 / 32768.f) * 32768)); }

// A read that failed looks like the end of the file to the decoders. The file remembers that it happened.
void check_read(FILE* file, bool& broken) { if (ferror(file)) broken = true; }

// ---------------------------------------------------------------- file readers

struct Wav : Raw {
    FILE* file;
    int floats = 0;
    long long size = 0;
    void* wav;
    explicit Wav(FILE* f) : file(f) { wav = wav_open(f, &rate, &channels, &floats, &size); }
    ~Wav() override {
        if (wav) wav_close(wav);
        fclose(file);
    }
    int read(float* out, int frames) override {
        int n = wav_read(wav, out, frames);
        check_read(file, broken);
        if (floats)  // a damaged file can hold anything, and one bad number would stay in the equalizer for ever
            for (int i = 0; i < n * channels; i++) out[i] = out[i] == out[i] ? std::clamp(out[i], -8.f, 8.f) : 0;
        return n;
    }
    bool seek(long long frame) override { return wav_seek(wav, std::min(frame, size)); }
    long long length() override { return size; }
};

struct Flac : Raw {
    FILE* file;
    long long size = -1;
    void* flac;
    bool ended = false;
    explicit Flac(FILE* f) : file(f) { flac = flac_open(f, &rate, &channels, &size); }
    ~Flac() override {
        if (flac) flac_close(flac);
        fclose(file);
    }
    int read(float* out, int frames) override {
        int n = ended ? 0 : flac_read(flac, out, frames);
        check_read(file, broken);
        return n;
    }
    bool seek(long long frame) override {
        ended = size >= 0 && frame >= size;
        bool ok = ended || flac_seek(flac, frame);
        check_read(file, broken);
        return ok;
    }
    long long length() override { return size; }
};

// stb_vorbis trusts the lengths in the comment header, and a damaged one makes it write anywhere. So check them first.
bool good_comments(FILE* f) {
    unsigned char lengths[255];
    int count = 0, at = 0, left = 0, packet = 0;  // of the page; the packet's number
    bool ok = true, ended = false;                // ended: at the end of a packet
    auto more = [&] {  // the next piece of the packet
        while (ok && !ended && !left) {
            if (at == count) {
                unsigned char h[27];
                ok = fread(h, 1, 27, f) == 27 && !memcmp(h, "OggS", 4) && fread(lengths, 1, h[26], f) == h[26];
                count = h[26], at = 0;
                if (!count) ok = false;
                continue;
            }
            left = lengths[at++];
            if (left < 255) ended = true;
        }
        return ok && left;
    };
    auto skip = [&](long long n) {
        while (n > 0 && more()) {
            int k = int(std::min<long long>(n, left));
            if (fseek(f, k, SEEK_CUR)) return false;
            left -= k, n -= k;
        }
        return n == 0;
    };
    auto number = [&](unsigned& to) {
        to = 0;
        for (int i = 0; i < 4; i++) {
            if (!more()) return false;
            to |= unsigned(fgetc(f)) << 8 * i, left--;
        }
        return true;
    };
    for (; packet < 1; packet++) {
        while (more()) skip(left);
        ended = false;
    }
    unsigned n, comments;
    ok = ok && skip(7) && number(n) && skip(n) && number(comments) && comments < 100000;
    for (unsigned i = 0; ok && i < comments; i++) ok = number(n) && n < INT_MAX - 16 && skip(n);
    _fseeki64(f, 0, SEEK_SET);
    return ok;
}

struct Ogg : Raw {
    FILE* file;  // closed by ogg
    stb_vorbis* ogg;
    bool ended = false;
    explicit Ogg(FILE* f) : file(f) {
        int error = 0;
        ogg = nullptr;
        if (!good_comments(f)) {
            fclose(f);
            return;
        }
        ogg = stb_vorbis_open_file(f, 1, &error, nullptr);
        if (!ogg) return;  // it has closed the file
        stb_vorbis_info info = stb_vorbis_get_info(ogg);
        rate = int(info.sample_rate), channels = info.channels;
    }
    ~Ogg() override { if (ogg) stb_vorbis_close(ogg); }
    int read(float* out, int frames) override {
        int n = ended ? 0 : stb_vorbis_get_samples_float_interleaved(ogg, channels, out, frames * channels);
        check_read(file, broken);
        return n;
    }
    bool seek(long long frame) override {
        long long all = length();
        ended = all > 0 && frame >= all;
        bool ok = ended || (frame ? stb_vorbis_seek(ogg, unsigned(frame)) : stb_vorbis_seek_start(ogg));
        check_read(file, broken);
        return ok;
    }
    long long length() override { return stb_vorbis_stream_length_in_samples(ogg); }
};

// Uses miniaudio's frame decoder, but finds the frames itself: jumping is then exact and quick in long files without
// decoding everything before, and the encoder's silence at both ends (LAME header) is left out.
struct Mp3 : Raw {
    static constexpr int EVERY = 64, WARM = 24;  // index step; frames decoded before a jump's target so it is exact
    FILE* file;
    void* dec = mp3_new();
    unsigned char bytes[1 << 14];
    long long bytes_at = 0, end = 0;  // where `bytes` is from; end of the sound data
    int have = 0;
    unsigned char kind[2]{};          // what all headers of this file share
    int per_frame = 0;
    std::vector<long long> index;     // place of every 64th frame
    long long known = 0, known_at = 0;     // frames gone through so far, and where the next one is
    bool all_known = false;
    long long frame = 0, frame_at = 0;     // next one to decode
    long long delay = 0, total = -1;       // sample frames
    long long place = 0;                   // next sample frame to give, with the delay
    float pcm[1152 * 2];
    int from = 0, to = 0;                  // what is left in pcm

    explicit Mp3(FILE* f) : file(f) {
        _fseeki64(f, 0, SEEK_END);
        end = _ftelli64(f);
        unsigned char* p = get(end - 128, 3);
        if (p && !memcmp(p, "TAG", 3)) end -= 128;
        long long at = 0;
        while ((p = get(at, 10)) && !memcmp(p, "ID3", 3))
            at += 10 + ((p[6] & 127) << 21 | (p[7] & 127) << 14 | (p[8] & 127) << 7 | (p[9] & 127)) + (p[5] & 16 ? 10 : 0);
        for (long long stop = std::min(end, at + (1 << 18)); at + 4 <= stop; at++) {  // the first frame: three in a row
            p = get(at, 4);
            if (!p) return;
            int size = header(p);
            if (p[0] != 0xff || !size) continue;
            kind[0] = p[1] & 0xfe, kind[1] = p[2] & 0x0c;
            long long next = at + size;
            for (int i = 0; i < 2 && next < end; i++) {
                p = get(next, 4);
                int more = p ? match(p) : 0;
                if (!more) { next = -1; break; }
                next += more;
            }
            if (next < 0) continue;
            begin(at, size);
            return;
        }
    }
    ~Mp3() override { fclose(file), free(dec); }

    unsigned char* get(long long at, int n) {
        if (at < 0 || at + n > end) return nullptr;
        if (at < bytes_at || at + n > bytes_at + have) {
            have = _fseeki64(file, at, SEEK_SET) ? 0 : int(fread(bytes, 1, sizeof bytes, file));
            check_read(file, broken);
            bytes_at = at;
            if (have < n) return nullptr;
        }
        return bytes + (at - bytes_at);
    }
    static int hertz(const unsigned char* p) {
        static const int base[3] = {44100, 48000, 32000};
        return base[p[2] >> 2 & 3] >> (p[1] & 8 ? 0 : p[1] & 16 ? 1 : 2);
    }
    static int header(const unsigned char* p) {  // size of the frame in bytes; 0: not a header
        static const unsigned char rates[5][14] = {  // kbit/s / 8 (layers of MPEG 1, then 1 and 2/3 of MPEG 2)
            {4, 8, 12, 16, 20, 24, 28, 32, 36, 40, 44, 48, 52, 56}, {4, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40, 48},
            {4, 5, 6, 7, 8, 10, 12, 14, 16, 20, 24, 28, 32, 40}, {4, 6, 7, 8, 10, 12, 14, 16, 18, 20, 22, 24, 28, 32},
            {1, 2, 3, 4, 5, 6, 7, 8, 10, 12, 14, 16, 18, 20}};
        int layer = 4 - (p[1] >> 1 & 3), rate = p[2] >> 4, version = p[1] >> 3 & 3;
        if ((p[1] & 0xe0) != 0xe0 || version == 1 || layer == 4 || rate == 0 || rate == 15 || (p[2] & 12) == 12) return 0;
        int bps = rates[version == 3 ? layer - 1 : layer == 1 ? 3 : 4][rate - 1] * 8000, pad = p[2] >> 1 & 1;
        return layer == 1 ? (12 * bps / hertz(p) + pad) * 4 : samples(p) / 8 * bps / hertz(p) + pad;
    }
    static int samples(const unsigned char* p) {
        int layer = 4 - (p[1] >> 1 & 3);
        return layer == 1 ? 384 : layer == 3 && !(p[1] & 8) ? 576 : 1152;
    }
    int match(const unsigned char* p) const {
        return p[0] == 0xff && (p[1] & 0xfe) == kind[0] && (p[2] & 0x0c) == kind[1] ? header(p) : 0;
    }
    void begin(long long at, int size) {
        unsigned char* p = get(at, std::min(size, 200));
        if (!p) return;
        rate = hertz(p), channels = (p[3] & 0xc0) == 0xc0 ? 1 : 2, per_frame = samples(p);
        bool one = p[1] & 8, crc = !(p[1] & 1);
        int tag = 4 + (one ? (channels == 1 ? 17 : 32) : (channels == 1 ? 9 : 17)) + (crc ? 2 : 0);
        auto big = [](const unsigned char* q) { return unsigned(q[0]) << 24 | q[1] << 16 | q[2] << 8 | q[3]; };
        if (per_frame >= 576 && size >= tag + 8 && (!memcmp(p + tag, "Xing", 4) || !memcmp(p + tag, "Info", 4))) {
            unsigned char* q = p + tag + 8;  // this frame is only a header
            unsigned flags = p[tag + 7], count = 0, length = 0;
            if (flags & 1) count = big(q), q += 4;
            if (flags & 2) length = big(q), q += 4;
            q += (flags & 4 ? 100 : 0) + (flags & 8 ? 4 : 0);
            // The numbers are wrong when the file was cut off or joined to another
            bool right = count && (!length || llabs(static_cast<long long>(length) - (end - at)) < 4096 + (end - at) / 50);
            if (right) total = static_cast<long long>(count) * per_frame;
            if (q + 24 <= p + size && q + 24 <= bytes + have && q[0]) {
                delay = (q[21] << 4 | q[22] >> 4) + 529;
                if (right) total = std::max(0ll, total - delay - std::max(0, ((q[22] & 15) << 8 | q[23]) - 529));
            }
            at += size;
        }
        known_at = frame_at = at;
        place = delay;
        mp3_reset(dec);
        drop(delay);
    }
    // Finds the frame at or after a place, over damaged parts. Returns its size, 0 at the end.
    int find(long long& at) {
        for (long long start = at;; at++) {
            unsigned char* p = get(at, 4);
            if (!p) return 0;
            int size = match(p);
            if (!size) continue;
            if (at + size > end) return 0;
            if (at == start) return size;
            unsigned char* next = get(at + size, 4);
            if (!next || match(next)) return size;
        }
    }
    bool walk(long long& number, long long& at) {  // over one frame
        int size = find(at);
        if (!size) return all_known = all_known || number >= known, false;
        if (number == known) {
            if (known % EVERY == 0) index.push_back(at);
            known++, known_at = at + size;
        }
        number++, at += size;
        return true;
    }
    bool decode() {
        int size = find(frame_at);
        long long at = frame_at;
        if (!walk(frame, frame_at)) return false;
        unsigned char* p = get(at, size);
        if (!p) return false;
        int c = channels, n = mp3_decode(dec, p, size, pcm, &c);
        if (n <= 0) memset(pcm, 0, sizeof pcm);  // the first frames of a cut file need data that is gone
        else if (c != channels) {
            if (channels == 1) for (int i = 0; i < n; i++) pcm[i] = (pcm[i * 2] + pcm[i * 2 + 1]) / 2;
            else for (int i = n; i-- > 0;) pcm[i * 2] = pcm[i * 2 + 1] = pcm[i];
        }
        from = 0, to = per_frame;
        return true;
    }
    void drop(long long n) {
        while (n > 0) {
            if (from == to && !decode()) return;
            int k = int(std::min<long long>(n, to - from));
            from += k, n -= k;
        }
    }
    int read(float* out, int frames) override {
        if (total >= 0) frames = int(std::clamp<long long>(delay + total - place, 0, frames));
        int done = 0;
        while (done < frames) {
            if (from == to && !decode()) break;
            int k = std::min(frames - done, to - from);
            memcpy(out + done * channels, pcm + from * channels, size_t(k * channels) * 4);
            from += k, done += k;
        }
        place += done;
        return done;
    }
    bool seek(long long target) override {
        target += delay;
        long long wanted = target / per_frame, now = frame - (to > from || from ? 1 : 0);
        if (to && wanted == now) {
            from = int(target % per_frame), place = target;
            return true;
        }
        long long first = std::max(0ll, wanted - WARM);
        from = to = 0, place = target;
        while (known <= first && walk(known, known_at)) {}
        if (all_known && wanted >= known) return frame = known, frame_at = end, true;
        frame = std::min(first / EVERY * EVERY, static_cast<long long>(index.size() - 1) * EVERY);
        frame_at = index[size_t(frame / EVERY)];
        while (frame < first && walk(frame, frame_at)) {}
        mp3_reset(dec);
        drop(target - first * per_frame);
        return true;
    }
    long long length() override {
        if (total >= 0) return total;
        while (walk(known, known_at)) {}
        return std::max(0ll, known * per_frame - delay);
    }
};

enum Kind { WAV, FLAC, OGG, MP3, AAC, WMA };
Kind sniff(FILE* f, const Str& path) {  // by what is in the file; the name decides only when that says nothing
    unsigned char h[16] = {};
    long long at = 0;
    for (int i = 0; i < 4; i++) {
        _fseeki64(f, at, SEEK_SET);
        if (fread(h, 1, 16, f) < 16 || memcmp(h, "ID3", 3)) break;
        at += 10 + ((h[6] & 127) << 21 | (h[7] & 127) << 14 | (h[8] & 127) << 7 | (h[9] & 127)) + (h[5] & 16 ? 10 : 0);
    }
    _fseeki64(f, 0, SEEK_SET);
    auto is = [&](const char* name) { return !memcmp(h, name, 4); };
    if (is("RIFF") || is("RIFX") || is("RF64") || is("riff") || is("FORM")) return WAV;
    if (is("fLaC")) return FLAC;
    if (is("OggS")) return OGG;
    if (!memcmp(h, "\x30\x26\xb2\x75\x8e\x66\xcf\x11", 8)) return WMA;
    if (!memcmp(h + 4, "ftyp", 4) || (h[0] == 0xff && (h[1] & 0xf6) == 0xf0)) return AAC;
    size_t dot = path.rfind(L'.');
    const wchar_t* end = dot == Str::npos ? L"" : path.c_str() + dot;
    return !_wcsicmp(end, L".m4a") || !_wcsicmp(end, L".aac") ? AAC : MP3;
}

std::unique_ptr<Raw> open_raw(const Str& path) {
    FILE* f = open_file(path);
    if (!f) return nullptr;
    Kind kind = sniff(f, path);
    std::unique_ptr<Raw> raw;
    switch (kind) {
        case WAV: raw = std::make_unique<Wav>(f); break;
        case FLAC: raw = std::make_unique<Flac>(f); break;
        case MP3: raw = std::make_unique<Mp3>(f); break;
        case OGG:
            if (is_opus(f)) {
                raw = open_opus(f);
                break;
            }
            raw = std::make_unique<Ogg>(f);
            if (!raw->rate && (f = open_file(path))) raw = std::make_unique<Flac>(f);  // FLAC can be in OGG too
            break;
        case AAC: fclose(f); raw = open_aac(path); break;
        case WMA: fclose(f); raw = open_wma(path); break;
    }
    if (!raw || raw->rate < 1000 || raw->rate > 1000000 || raw->channels < 1 || raw->channels > 32) return nullptr;
    return raw;
}

double ogg_seconds(FILE* f) {  // from the first and last page, without setting up a decoder
    std::vector<unsigned char> d(70000);
    size_t n = fread(d.data(), 1, 4096, f);
    unsigned hertz = 0;
    for (size_t i = 0; i + 16 < n; i++)
        if (!memcmp(&d[i], "\1vorbis", 7)) { memcpy(&hertz, &d[i + 12], 4); break; }
    _fseeki64(f, 0, SEEK_END);
    _fseeki64(f, std::max(0ll, _ftelli64(f) - 70000), SEEK_SET);
    n = fread(d.data(), 1, d.size(), f);
    for (size_t i = n; hertz && i-- > 0;)
        if (i + 14 <= n && !memcmp(&d[i], "OggS", 4)) {
            long long last;
            memcpy(&last, &d[i + 6], 8);
            return last < 0 ? -1 : double(last) / hertz;
        }
    return -1;
}

// Channels, and sample rate with a windowed sinc filter: clean, and exact to the sample after a jump.
class Reader final : public Decoder {
    std::unique_ptr<Raw> raw;
    int channels, rate, half = 0, taps = 0;
    static constexpr int PHASES = 256, BLOCK = 1024;
    std::vector<float> table, window;     // filter for each fraction; stereo input around the current place
    long long out_at = 0, first = 0;      // next output frame; input frame at the start of window
    int filled = 0;                       // frames in window
    long long input_end = -1;             // where the input ended, once known
    bool starting = false;                // the part of window before the start is still to be made up

public:
    Reader(std::unique_ptr<Raw> r, int c, int hz) : raw(std::move(r)), channels(c), rate(hz ? hz : raw->rate) {
        if (raw->rate == rate) return;
        double cut = std::min(1.0, double(rate) / raw->rate);
        half = int(ceil(24 / cut)), taps = half * 2;
        table.resize(size_t(PHASES + 1) * taps);
        window.resize(size_t(taps + BLOCK) * 2);
        const double pi = 3.14159265358979, beta = 8;
        auto bessel = [](double x) {
            double sum = 1, term = 1;
            for (int i = 1; i < 30; i++) term *= x / 2 / i * (x / 2 / i), sum += term;
            return sum;
        };
        for (int p = 0; p <= PHASES; p++) {
            float* row = &table[size_t(p) * taps];
            double sum = 0;
            for (int i = 0; i < taps; i++) {
                double x = i - half + 1 - double(p) / PHASES, w = x / half, f = cut * .97;
                double v = fabs(w) >= 1 ? 0 : (x ? sin(pi * f * x) / (pi * x) : f) * bessel(beta * sqrt(1 - w * w));
                row[i] = float(v), sum += v;
            }
            for (int i = 0; i < taps; i++) row[i] = float(row[i] / sum);
        }
        restart(0);
    }
    int source_channels() const override { return raw->channels; }
    bool broken() const override { return raw->broken; }

    int read(float* out, int frames) override {
        if (rate != raw->rate) return resample(out, frames);
        int done = 0;
        while (done < frames) {
            int n = fetch(out + done * channels, frames - done, channels);
            if (n <= 0) break;
            done += n;
        }
        return done;
    }
    bool seek(long long frame) override {
        frame = std::clamp(frame, 0ll, FAR_FRAME);
        if (rate == raw->rate) return raw->seek(frame);
        out_at = frame;
        long long from = std::max(0ll, frame * raw->rate / rate - half + 1);
        restart(from);
        return raw->seek(from);
    }

private:
    void restart(long long from) {
        first = from, filled = 0, input_end = -1;
        starting = from == 0;
        if (starting) first = -half, filled = half;
    }
    int fetch(float* out, int frames, int wanted) {  // the file's sound as 1 or 2 channels
        int c = raw->channels;
        if (c == wanted) return raw->read(out, frames);
        float few[2048];
        int n = raw->read(few, std::min(frames, 2048 / c));
        const float* in = few;
        for (int i = 0; i < n; i++, in += c) {
            float l = in[0], r = c > 1 ? in[1] : l;
            if (c > 2) {  // front centre to both sides, then the pairs behind; the bass channel is left out
                float share = 1;
                if (c != 4) l += .7f * in[2], r += .7f * in[2], share += .7f;
                for (int k = c == 4 ? 2 : c == 5 ? 3 : 4; k + 1 < c; k += 2) l += .7f * in[k], r += .7f * in[k + 1], share += .7f;
                l /= share, r /= share;
            }
            if (wanted == 1) out[i] = (l + r) / 2;
            else out[i * 2] = l, out[i * 2 + 1] = r;
        }
        return n;
    }
    int resample(float* out, int frames) {
        for (int done = 0; done < frames; done++, out_at++) {
            long long at = out_at * raw->rate, whole = at / rate;
            if (input_end >= 0 && whole >= input_end) return done;
            while (whole + half >= first + filled) {
                int used = int(std::clamp<long long>(whole - half + 1 - first, 0, filled));
                filled -= used, first += used;
                memmove(window.data(), &window[size_t(used) * 2], size_t(filled) * 8);
                int room = std::min(BLOCK, int(window.size() / 2) - filled), n = 0;
                float* to = &window[size_t(filled) * 2];
                if (input_end < 0) n = fetch(to, room, 2);
                if (n <= 0) {
                    if (input_end < 0) input_end = std::max(0ll, first + filled);
                    if (whole >= input_end) return done;
                    // Beyond both ends the sound goes on as its own reverse, so files join without a tick
                    n = room;
                    for (int i = 0; i < n * 2; i++) to[i] = filled * 2 > i + 4 ? 2 * to[(i & 1) - 2] - to[(i & 1) - 4 - i / 2 * 2] : 0;
                }
                filled += n;
                if (starting && (whole + half < first + filled || input_end >= 0)) {
                    const int lead = int(-first);
                    float* zero = &window[size_t(lead) * 2];
                    for (int i = 0; i < lead * 2; i++) zero[(i & 1) - 2 - i / 2 * 2] = filled > lead + 1 + i / 2 ? 2 * zero[i & 1] - zero[(i & 1) + 2 + i / 2 * 2] : 0;
                    starting = false;
                }
            }
            float phase = float(at % rate) * PHASES / float(rate);
            int p = std::min(int(phase), PHASES - 1);
            const __m128 share = _mm_set1_ps(phase - float(p));
            const float *a = &table[size_t(p) * taps], *b = a + taps, *in = &window[size_t(whole - half + 1 - first) * 2];
            __m128 sum = _mm_setzero_ps();
            int i = 0;
            for (; i + 4 <= taps; i += 4) {
                __m128 k = _mm_loadu_ps(a + i);
                k = _mm_add_ps(k, _mm_mul_ps(share, _mm_sub_ps(_mm_loadu_ps(b + i), k)));
                sum = _mm_add_ps(sum, _mm_mul_ps(_mm_unpacklo_ps(k, k), _mm_loadu_ps(in + i * 2)));
                sum = _mm_add_ps(sum, _mm_mul_ps(_mm_unpackhi_ps(k, k), _mm_loadu_ps(in + i * 2 + 4)));
            }
            float s[4];
            _mm_storeu_ps(s, sum);
            float l = s[0] + s[2], r = s[1] + s[3];
            for (; i < taps; i++) {
                float k = a[i] + (phase - float(p)) * (b[i] - a[i]);
                l += k * in[i * 2], r += k * in[i * 2 + 1];
            }
            if (channels == 1) out[done] = (l + r) / 2;
            else out[done * 2] = l, out[done * 2 + 1] = r;
        }
        return frames;
    }
};

// ---------------------------------------------------------------- sound processing

constexpr double PI = 3.14159265358979323846;
constexpr int BLOCK = 1024, FADE = 220;  // frames; FADE: 5 ms, enough to hide the click of a cut
const int HERTZ[10] = {60, 125, 250, 500, 1000, 2000, 4000, 8000, 12000, 16000};

// Equalizer, preamp, volume and balance. A change fades in over one block, so nothing clicks.
class Chain {
    struct Filter { double b0, b1, b2, a1, a2; };
    struct Setting {
        int bands[10]{}, preamp = 0;
        Filter filters[10]{};
        double level = 1;
        bool flat = true;
    };
    typedef __m128d Memory[10][2];  // left and right side by side
    Setting now;
    Memory memory;
    float left = 1, right = 1;
    alignas(16) double work[BLOCK * 2];

    static Setting make(const Sound& s) {
        Setting m;
        m.preamp = s.preamp;
        double most = 0;
        for (int i = 0; i < 10; i++) {
            m.bands[i] = s.bands[i];
            if (!s.bands[i]) continue;
            m.flat = false;  // a peaking filter from the Audio EQ Cookbook, Q 1.4
            double angle = 2 * PI * HERTZ[i] / RATE, a = pow(10, s.bands[i] / 40.0);
            double alpha = sin(angle) / 2.8, middle = -2 * cos(angle), whole = 1 + alpha / a;
            m.filters[i] = {(1 + alpha * a) / whole, middle / whole, (1 - alpha * a) / whole, middle / whole, (1 - alpha / a) / whole};
        }
        for (int k = 0; k < 200 && !m.flat; k++) {  // the loudest point of the whole curve, 20 Hz to 20 kHz
            double w = 2 * PI * 20 * pow(1000, k / 199.0) / RATE, c1 = 2 * cos(w), c2 = 2 * cos(2 * w), product = 1;
            for (int i = 0; i < 10; i++) {
                if (!m.bands[i]) continue;
                const Filter& f = m.filters[i];
                product *= (f.b0 * f.b0 + f.b1 * f.b1 + f.b2 * f.b2 + (f.b0 * f.b1 + f.b1 * f.b2) * c1 + f.b0 * f.b2 * c2) /
                           (1 + f.a1 * f.a1 + f.a2 * f.a2 + (f.a1 + f.a1 * f.a2) * c1 + f.a2 * c2);
            }
            most = std::max(most, product);
        }
        double boost = pow(10, s.preamp / 20.0);
        m.level = boost / std::max(1.0, boost * (m.flat ? 1 : sqrt(most)));
        return m;
    }
    // Several bands go over the sound together: the processor then works on them side by side.
    template <int COUNT> static void pass(const Filter* const* f, __m128d (*const* m)[2], double* p, int n) {
        __m128d k[COUNT][5], z1[COUNT], z2[COUNT];
        for (int i = 0; i < COUNT; i++) {
            k[i][0] = _mm_set1_pd(f[i]->b0), k[i][1] = _mm_set1_pd(f[i]->b1), k[i][2] = _mm_set1_pd(f[i]->b2);
            k[i][3] = _mm_set1_pd(f[i]->a1), k[i][4] = _mm_set1_pd(f[i]->a2);
            z1[i] = (*m[i])[0], z2[i] = (*m[i])[1];
        }
        for (double* end = p + n * 2; p < end; p += 2) {
            __m128d x = _mm_load_pd(p);
#pragma clang loop unroll(full)
            for (int i = 0; i < COUNT; i++) {
                __m128d y = _mm_add_pd(_mm_mul_pd(k[i][0], x), z1[i]);
                z1[i] = _mm_add_pd(_mm_mul_pd(k[i][1], _mm_sub_pd(x, y)), z2[i]);  // b1 and a1 are the same here
                z2[i] = _mm_sub_pd(_mm_mul_pd(k[i][2], x), _mm_mul_pd(k[i][4], y));
                x = y;
            }
            _mm_store_pd(p, x);
        }
        for (int i = 0; i < COUNT; i++) (*m[i])[0] = z1[i], (*m[i])[1] = z2[i];
    }
    void run(const Setting& s, Memory& m, float* data, int n) {
        if (!s.flat) {
            const Filter* f[10];
            __m128d (*z[10])[2];
            int count = 0;
            for (int k = 0; k < 10; k++) if (s.bands[k]) f[count] = &s.filters[k], z[count++] = &m[k];
            for (int i = 0; i < n * 2; i += 2) _mm_store_pd(work + i, _mm_cvtps_pd(_mm_loadl_pi(_mm_setzero_ps(), reinterpret_cast<__m64*>(data + i))));
            int k = 0;
            for (; k + 5 <= count; k += 5) pass<5>(f + k, z + k, work, n);
            for (; k + 2 <= count; k += 2) pass<2>(f + k, z + k, work, n);
            if (k < count) pass<1>(f + k, z + k, work, n);
            const __m128d level = _mm_set1_pd(s.level);
            for (int i = 0; i < n * 2; i += 2) _mm_storel_pi(reinterpret_cast<__m64*>(data + i), _mm_cvtpd_ps(_mm_mul_pd(_mm_load_pd(work + i), level)));
        } else if (s.level != 1) {
            for (int i = 0; i < n * 2; i++) data[i] *= float(s.level);
        }
    }

public:
    Sound target;
    Chain() { reset(); }
    void reset() {  // forget the past sound and take over the settings at once
        memset(static_cast<void*>(memory), 0, sizeof memory);
        now = make(target);
        gains(left, right);
    }
    void gains(float& l, float& r) const {
        float volume = float(target.volume * target.volume) / 10000;
        l = volume * float(100 - std::clamp(target.balance, 0, 100)) / 100;
        r = volume * float(100 + std::clamp(target.balance, -100, 0)) / 100;
    }
    // shown: ring for the display, gets the sound before volume and balance; n at most BLOCK
    void process(float* data, int n, float* shown, unsigned at, unsigned mask) {
        if (now.preamp != target.preamp || memcmp(now.bands, target.bands, sizeof now.bands)) {
            float old[BLOCK * 2];
            memcpy(old, data, size_t(n) * 8);
            Memory before;
            memcpy(static_cast<void*>(before), memory, sizeof memory);
            run(now, before, old, n);
            now = make(target);
            for (int k = 0; k < 10; k++) if (!now.bands[k]) memory[k][0] = memory[k][1] = _mm_setzero_pd();
            run(now, memory, data, n);
            for (int i = 0; i < n * 2; i++) data[i] = old[i] + (data[i] - old[i]) * float(i / 2) / float(n);
        } else {
            run(now, memory, data, n);
        }
        for (int i = 0; i < n; i++) shown[(at + unsigned(i)) & mask] = (data[i * 2] + data[i * 2 + 1]) / 2;
        float l, r;
        gains(l, r);
        if (l == left && r == right) {
            if (l != 1 || r != 1) for (int i = 0; i < n; i++) data[i * 2] *= l, data[i * 2 + 1] *= r;
        } else {
            float dl = (l - left) / float(n), dr = (r - right) / float(n);
            for (int i = 0; i < n; i++) data[i * 2] *= left + dl * float(i), data[i * 2 + 1] *= right + dr * float(i);
            left = l, right = r;
        }
    }
};

// Faster or slower at the same pitch: skips or repeats short pieces and joins them where their waves match.
class Stretcher {
    static constexpr int SIZE = 2 * BLOCK, JOIN = 384, SEARCH = 640, STEP = 8;
    double place = 0;                 // where in the file the next piece should begin
    long long first = 0;              // place of data[0]
    std::vector<float> data;          // stereo
    float tail[JOIN * 2];             // what would follow the last piece
    bool has_tail = false;

    int best(int at) const {  // how many frames further on the wave looks most like the tail
        float wanted[JOIN / STEP], mono[SEARCH + JOIN];
        for (int i = 0; i < JOIN / STEP; i++) wanted[i] = tail[i * STEP * 2] + tail[i * STEP * 2 + 1];
        for (int i = 0; i < SEARCH + JOIN; i++) mono[i] = data[size_t(at + i) * 2] + data[size_t(at + i) * 2 + 1];
        auto match = [&](int offset) {
            float same = 0, power = 1e-9f;
            for (int i = 0; i < JOIN / STEP; i++) {
                float v = mono[offset + i * STEP];
                same += wanted[i] * v, power += v * v;
            }
            return same / sqrtf(power);
        };
        auto top = [&](int from, int to, int step) {
            int found = from;
            float most = -1e9f;
            for (int o = from; o < to; o += step)
                if (float m = match(o); m > most) most = m, found = o;
            return found;
        };
        int rough = top(0, SEARCH, STEP);
        return top(std::max(0, rough - STEP + 1), rough + STEP, 1);
    }
    void join(std::vector<float>& to, int at, int n) {
        size_t start = to.size();
        to.insert(to.end(), data.begin() + at * 2, data.begin() + (at + n) * 2);
        if (has_tail)
            for (int i = 0; i < std::min(n, JOIN) * 2; i++) {
                float share = float(i / 2) / JOIN;
                to[start + size_t(i)] = tail[i] * (1 - share) + to[start + size_t(i)] * share;
            }
    }

public:
    double speed = 1;
    bool on = false;
    void start(long long frame) { on = true, place = double(frame), first = frame, has_tail = false, data.clear(); }
    void feed(const float* in, int n) { data.insert(data.end(), in, in + n * 2); }
    // Adds one finished piece to `to`; at: where it is in the file. False: needs more sound.
    bool next(std::vector<float>& to, double& at) {
        int from = int(static_cast<long long>(place) - first), have = int(data.size() / 2);
        if (have < from + SEARCH + SIZE + JOIN) return false;
        at = place;
        if (has_tail) from += best(from);
        join(to, from, SIZE);
        memcpy(tail, &data[size_t(from + SIZE) * 2], sizeof tail);
        has_tail = true;
        place += SIZE * speed;
        int used = std::min(int(static_cast<long long>(place) - first), have);
        data.erase(data.begin(), data.begin() + used * 2);
        first += used;
        return true;
    }
    void flush(std::vector<float>& to, double& at) {  // the rest, at normal speed
        int from = int(static_cast<long long>(place) - first), have = int(data.size() / 2);
        at = place;
        if (have > from) join(to, from, have - from);
        else if (has_tail) to.insert(to.end(), tail, tail + JOIN * 2);
        on = has_tail = false;
        data.clear();
    }
};

struct Track {
    Source source;
    std::unique_ptr<Decoder> file;
};

// Makes the sound to play, without knowing of any device: file, loop, next file, speed, equalizer.
class Engine {
    struct Mark { long long at; double place, rate; int token; };  // from output frame `at` on, `place` in the file plays
    static constexpr unsigned MARKS = 64, SHOWN = 8192;
    Mark marks[MARKS];
    unsigned count = 0;
    std::vector<float> ready, input;  // stretched sound not used yet; sound to be stretched
    size_t ready_at = 0;
    double ready_place = 0, ready_rate = 1;
    float gain = 1, shown[SHOWN]{};
    Leveller leveller;
    bool levelled = false;  // it was on for the last block

    void level(float* data, int n) {  // switched on or off, it fades in or out over one block, so nothing clicks
        const bool on = chain.target.leveller;
        if (on == levelled) {
            if (on) leveller.process(data, n);
            return;
        }
        float other[BLOCK * 2];
        memcpy(other, data, size_t(n) * 8);
        if (on) leveller.reset();
        leveller.process(other, n);
        for (int i = 0; i < n * 2; i++) {
            float share = float(i / 2) / float(n);
            data[i] += (other[i] - data[i]) * (on ? share : 1 - share);
        }
        levelled = on;
    }
    int fade = 0, fade_whole = FADE;

    void mark(long long at, double place, double rate) {
        Guard g(lock);
        if (count) {
            const Mark& m = marks[(count - 1) % MARKS];
            if (m.token == now.source.token && m.rate == rate && fabs(m.place + double(at - m.at) * rate - place) < .5) return;
        }
        marks[count++ % MARKS] = {at, place, rate, now.source.token};
    }
    const Mark& find(long long at) const {
        unsigned i = count - 1;
        while (i > 0 && i + MARKS > count && marks[i % MARKS].at > at) i--;
        return marks[i % MARKS];
    }
    static float gain_of(const Source& s) { return powf(10, s.gain / 20); }
    int load(float* to, int n) {  // from the file, with this track's own gain
        int got = now.file->read(to, n);
        float want = gain_of(now.source);
        if (gain != want) {  // another track: change in 5 ms
            float step = (want - gain) / FADE;
            for (int i = 0; i < got; i++) {
                if (gain != want && fabsf(want - gain) <= fabsf(step) * 1.5f) gain = want;
                else if (gain != want) gain += step;
                to[i * 2] *= gain, to[i * 2 + 1] *= gain;
            }
        } else if (gain != 1) {
            for (int i = 0; i < got * 2; i++) to[i] *= gain;
        }
        return got;
    }
    void flush() {
        ready.clear(), ready_at = 0, ready_rate = 1;
        stretch.flush(ready, ready_place);
    }

    int produce(float* out, int want) {
        int done = 0;
        while (done < want) {
            if (ready_at < ready.size()) {
                int n = std::min(want - done, int((ready.size() - ready_at) / 2));
                mark(made + done, ready_place, ready_rate);
                memcpy(out + done * 2, &ready[ready_at], size_t(n) * 8);
                ready_at += size_t(n) * 2, ready_place += n * ready_rate, done += n;
                continue;
            }
            if (!stretch.on && chain.target.speed != 1 && !ended) stretch.start(frame);
            if (stretch.on) {
                if (chain.target.speed == 1) { flush(); continue; }
                stretch.speed = chain.target.speed;
                ready.clear(), ready_at = 0, ready_rate = stretch.speed;
                if (stretch.next(ready, ready_place)) continue;
            }
            int n = stretch.on ? BLOCK : want - done, got = 0;
            bool inside = last > first && frame < last;
            if (inside) n = int(std::min<long long>(n, last - frame));
            if (!ended) {
                if (stretch.on) {
                    input.resize(BLOCK * 2);
                    got = load(input.data(), n);
                    stretch.feed(input.data(), got);
                } else {
                    got = load(out + done * 2, n);
                    if (got) mark(made + done, double(frame), 1);
                    done += got;
                }
                frame += got;
                if (got) empty = false;
                ended = got < n;
            }
            if (first >= 0 && ((inside && frame == last) || (ended && frame > first))) {
                if (stretch.on) flush();
                ended = !now.file->seek(first);
                frame = first;
                if (ended) return done;
                continue;
            }
            if (!ended) continue;
            if (stretch.on) { flush(); continue; }
            if (!next.file || join_at >= 0 || first >= 0 || now.file->broken()) return done;  // broken: the player says so
            before = std::move(now), now = std::move(next);
            next = {};
            frame = 0, ended = false, join_at = made + done;
        }
        return done;
    }

public:
    mutable SRWLOCK lock = SRWLOCK_INIT;
    Track now, next, before;       // before: until the join with `now` was heard
    Chain chain;
    Stretcher stretch;
    long long frame = 0, made = 0, join_at = -1;  // next frame of the file; output frames made; where `now` begins in them
    long long first = -1, last = -1;              // loop: first < 0 none, last < 0 to the end
    bool ended = false, empty = true;             // empty: this file gave no sound at all

    // Start again from this place, with nothing of the old sound left.
    bool jump(double place) {
        bool ok = now.file->seek(frame = llround(std::clamp(place, 0., double(FAR_FRAME))));
        ready.clear(), ready_at = 0;
        stretch.on = false;
        chain.reset();
        leveller.reset();
        levelled = chain.target.leveller;
        gain = gain_of(now.source);
        fade = frame ? FADE : 0, fade_whole = FADE;
        ended = !ok;
        Guard g(lock);
        made = 0, join_at = -1, count = 0;
        marks[count++] = {0, double(frame), 1, now.source.token};
        return ok;
    }
    void clear() { now = {}, next = {}, before = {}, ready = {}, empty = true, join_at = -1; }
    void heard_join() { before = {}, join_at = -1; }
    void soften() { if (frame) fade = fade_whole = RATE / 5; }  // come back slowly after a pause

    int render(float* out, int want) {
        int done = 0;
        while (done < want) {
            int n = produce(out + done * 2, std::min(want - done, BLOCK));
            if (!n) break;
            float* p = out + done * 2;
            level(p, n);
            for (int i = 0; i < n && fade > 0; i++, fade--)
                p[i * 2] *= 1 - float(fade) / float(fade_whole), p[i * 2 + 1] *= 1 - float(fade) / float(fade_whole);
            chain.process(p, n, shown, unsigned(made), SHOWN - 1);
            Guard g(lock);
            made += n, done += n;
        }
        return done;
    }
    // The next two need the lock. Which part of which file is output frame `at`?
    double place(double at, int* token = nullptr) const {
        if (!count) return 0;
        const Mark& m = find(static_cast<long long>(at));
        if (token) *token = m.token;
        return m.place + std::max(0., at - double(m.at)) * m.rate;
    }
    int display(long long at, float* mono, int n) const {
        at = std::min(at, made - n);
        if (at < 0) return 0;
        for (int i = 0; i < n; i++) mono[i] = shown[(at + i) & (SHOWN - 1)];
        return n;
    }
    // Back to what output frame `at` was, for example after a pause.
    void rewind(double at) {
        int token = now.source.token;
        double to;
        {
            Guard g(lock);
            if (join_at >= 0) at = std::min(at, double(made));
            to = place(at, &token);
        }
        if (join_at >= 0 && token != now.source.token) {
            next = std::move(now), now = std::move(before);
            before = {};
            next.file->seek(0);
        }
        jump(to);
    }
};

// ---------------------------------------------------------------- devices

Str friendly_name(IMMDevice* device) {
    Com<IPropertyStore> store;
    PROPVARIANT v;
    PropVariantInit(&v);
    Str name;
    if (SUCCEEDED(device->OpenPropertyStore(STGM_READ, &store)) && SUCCEEDED(store->GetValue(PKEY_Device_FriendlyName, &v)) &&
        v.vt == VT_LPWSTR && v.pwszVal) name = v.pwszVal;
    PropVariantClear(&v);
    return name;
}

template <class F> void each_device(IMMDeviceEnumerator* all, EDataFlow flow, F&& use) {  // until use() gives true
    Com<IMMDeviceCollection> list;
    UINT count = 0;
    if (!all || FAILED(all->EnumAudioEndpoints(flow, DEVICE_STATE_ACTIVE, &list)) || FAILED(list->GetCount(&count))) return;
    for (UINT i = 0; i < count; i++) {
        Com<IMMDevice> device;
        if (SUCCEEDED(list->Item(i, &device)) && use(device, friendly_name(device.p))) return;
    }
}

HRESULT all_devices(Com<IMMDeviceEnumerator>& to) {
    return CoCreateInstance(CLSID_MMDeviceEnumerator, nullptr, CLSCTX_ALL, IID_IMMDeviceEnumerator, reinterpret_cast<void**>(&to));
}

// The device with this name, or the Windows default. missing: it was named but is not there.
bool pick_device(IMMDeviceEnumerator* all, EDataFlow flow, const Str& name, Com<IMMDevice>& to, bool& missing) {
    missing = false;
    if (!name.empty()) {
        each_device(all, flow, [&](Com<IMMDevice>& d, const Str& n) {
            if (n != name) return false;
            to.drop();
            std::swap(to.p, d.p);
            return true;
        });
        if (to) return true;
        missing = true;
    }
    return SUCCEEDED(all->GetDefaultAudioEndpoint(flow, eConsole, &to));
}

std::vector<Str> names(EDataFlow flow) {
    ComThread com;
    Com<IMMDeviceEnumerator> all;
    std::vector<Str> found;
    if (SUCCEEDED(all_devices(all)))
        each_device(all.p, flow, [&](Com<IMMDevice>&, const Str& n) { return found.push_back(n), false; });
    return found;
}

// Windows' audio service may crash and start again, often because of a sound driver. That takes a few seconds.
volatile ULONGLONG service_down = 0;  // when it last looked like that

bool give_up(ULONGLONG until) {  // the usual patience ends at `until`
    ULONGLONG now = GetTickCount64();
    return now > until && (now > until + 8500 || !service_down || now - service_down > 2000);
}

// Windows converts to the device's own rate. Without event callbacks it need not wake us 100 times a second.
HRESULT open_client(IMMDevice* device, int channels, int bits, int ms, Com<IAudioClient>& to, int rate = RATE, DWORD flags = 0) {
    WAVEFORMATEX f{};
    f.wFormatTag = WORD(bits == 32 ? WAVE_FORMAT_IEEE_FLOAT : WAVE_FORMAT_PCM);
    f.nChannels = WORD(channels), f.nSamplesPerSec = DWORD(rate), f.wBitsPerSample = WORD(bits);
    f.nBlockAlign = WORD(channels * bits / 8), f.nAvgBytesPerSec = f.nSamplesPerSec * f.nBlockAlign;
    HRESULT r = device->Activate(IID_IAudioClient, CLSCTX_ALL, nullptr, reinterpret_cast<void**>(&to));
    if (SUCCEEDED(r)) r = to->Initialize(AUDCLNT_SHAREMODE_SHARED, flags | AUDCLNT_STREAMFLAGS_AUTOCONVERTPCM | AUDCLNT_STREAMFLAGS_SRC_DEFAULT_QUALITY,
                                         ms * 10000ll, 0, &f, nullptr);
    if (r == REGDB_E_CLASSNOTREG || r == AUDCLNT_E_SERVICE_NOT_RUNNING || HRESULT_FACILITY(r) == FACILITY_RPC ||
        r == HRESULT_FROM_WIN32(RPC_S_CALL_FAILED) || r == HRESULT_FROM_WIN32(RPC_S_SERVER_UNAVAILABLE)) service_down = GetTickCount64();
    return r;
}

long long ticks() {  // 100 ns, the same clock as IAudioClock
    static const double scale = [] { LARGE_INTEGER f; QueryPerformanceFrequency(&f); return 1e7 / double(f.QuadPart); }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return static_cast<long long>(double(t.QuadPart) * scale);
}

struct Listener final : IMMNotificationClient {  // tells when a device comes, goes or becomes the default
    HANDLE changed = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    ~Listener() { CloseHandle(changed); }
    HRESULT note(bool ours) { if (ours) SetEvent(changed); return S_OK; }
    ULONG __stdcall AddRef() override { return 1; }
    ULONG __stdcall Release() override { return 1; }
    HRESULT __stdcall QueryInterface(REFIID id, void** to) override {
        *to = id == IID_IUnknown || id == IID_IMMNotificationClient ? this : nullptr;
        return *to ? S_OK : E_NOINTERFACE;
    }
    HRESULT __stdcall OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override { return note(flow == eRender && role == eConsole); }
    HRESULT __stdcall OnDeviceStateChanged(LPCWSTR, DWORD) override { return note(true); }
    HRESULT __stdcall OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT __stdcall OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT __stdcall OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
};

ULONGLONG (*player_ms)() = [] { return ULONGLONG(GetTickCount64()); };  // the playback thread's clock; tests replace it

// The output device. Opening or closing one can hang for many seconds inside Windows, so a thread of its own does only
// that and sleeps in between; the playback thread makes the quick calls.
struct Speaker final : Shared {
    Listener listener;
    Com<IMMDeviceEnumerator> all;
    Com<IAudioClient> client;
    Com<IAudioRenderClient> render;
    Com<IAudioClock> clock;
    Com<IAudioStreamVolume> volume;
    Str name, id;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // opened, or failed
    volatile bool ok = false;
    int room = 0;            // frames of its buffer that we use
    double frequency = 1;
    long long written = 0, lag = 0;
    long long base = 0;           // where in the stream the engine's output frame 0 is
    long long cold = LEAD_IN;     // frames the stream has to run before the speaker is surely awake
    long long awake = 0;          // frames of silence still to send to keep it awake
    int lead = 0;                 // frames of silence still to send before the sound
    // player_ms() when the stream was halted (0: never), last given silence, and when it must be halted again
    ULONGLONG halted = 0, dozed = 0, doze_end = 0;
    bool running = false, sounding = false;  // sounding: the engine's sound is in the stream, else at most silence
    static constexpr int BUFFER = 150, SPARE = 55;  // ms: kept full to; woken when this much is left
    // A speaker that no stream uses goes to sleep, and loses the start of the next sound while it wakes
    static constexpr int LEAD_IN = RATE * 600 / 1000;  // frames of silence before sound, if it may be asleep
    static constexpr int KEEP_AWAKE = RATE * 30;       // frames of silence after sound, before the stream stops
    static constexpr int IDLE = RATE * 100 / 1000;     // of that silence, what is queued; a new sound waits for it
    // ms: a stream halted longer than STOOD, or kept awake but not fed for longer than SLEPT (the PC slept), says
    // nothing about the speaker any more
    static constexpr ULONGLONG STOOD = 500, SLEPT = 3000;

    ~Speaker() override { CloseHandle(done); }
    void run() override {
        ComThread com;
        ok = open();
        SetEvent(done);
        while (ok && !quit) WaitForSingleObject(wake, INFINITE);
        volume.drop(), clock.drop(), render.drop(), client.drop();
        if (all) all->UnregisterEndpointNotificationCallback(&listener), all.drop();
    }
    void leave() {  // the owner is finished with it
        if (WaitForSingleObject(done, 0) == WAIT_OBJECT_0 && ok) silence();
        finish(0);
        release();
    }
    bool id_of(const Str& of, Com<IMMDevice>& device, Str& to) {
        bool missing;
        LPWSTR text = nullptr;
        if (!all || !pick_device(all.p, eRender, of, device, missing) || FAILED(device->GetId(&text))) return false;
        to = text;
        CoTaskMemFree(text);
        return true;
    }
    bool open() {
        Com<IMMDevice> device;
        UINT32 size = 0;
        UINT64 f = 0;
        if (FAILED(all_devices(all))) return false;
        if (FAILED(all->RegisterEndpointNotificationCallback(&listener))) return all.drop(), false;
        if (!id_of(name, device, id) || quit || FAILED(open_client(device.p, 2, 32, BUFFER, client)) || FAILED(client->GetBufferSize(&size)) ||
            FAILED(client->GetService(IID_IAudioRenderClient, reinterpret_cast<void**>(&render))) ||
            FAILED(client->GetService(IID_IAudioClock, reinterpret_cast<void**>(&clock))) || FAILED(clock->GetFrequency(&f)) || !f) return false;
        client->GetService(IID_IAudioStreamVolume, reinterpret_cast<void**>(&volume));
        room = std::min(int(size), RATE * BUFFER / 1000), frequency = double(f);
        return true;
    }
    bool elsewhere(const Str& to) {  // the sound should go to another device than it does
        Com<IMMDevice> device;
        Str wanted;
        return id_of(to, device, wanted) && wanted != id;
    }
    void loud(float v) {
        float both[2] = {v, v};
        if (volume) volume->SetAllVolumes(2, both);
    }
    void silence() {  // stop at once, but without a click
        if (!client || !running) return;
        loud(0);
        Sleep(15);
        UINT64 place = 0;
        if (SUCCEEDED(clock->GetPosition(&place, nullptr))) cold = std::max(0ll, cold - static_cast<long long>(double(place) / frequency * RATE));
        halt();
        awake = KEEP_AWAKE;
        doze_end = halted + KEEP_AWAKE * 1000ull / RATE + 2000;
    }
    void halt() {
        client->Stop();
        client->Reset();
        running = sounding = false, written = lag = base = lead = 0;
        halted = player_ms();
    }
    void chill() {  // before silence or sound: may the speaker have gone to sleep meanwhile?
        const ULONGLONG now = player_ms();
        if (running ? now - dozed <= SLEPT : !halted || now - halted <= STOOD) return;
        if (running) halt();
        cold = LEAD_IN;
    }
    void begin() {  // what is written next is the engine's frame 0, after silence while the speaker may be asleep
        if (sounding) return;
        chill();
        double at;
        long long when;
        heard(at, when);  // notes it if the silence ran dry
        lead = int(std::max(0ll, cold - written));
        base = written + lead, sounding = true;
    }
    // Nothing to play: silence keeps the speaker awake for a while, then the stream stops. ms: how long to sleep.
    bool doze(DWORD& ms) {
        UINT32 queued = 0;
        BYTE* to;
        if (awake || running) chill();
        if (FAILED(client->GetCurrentPadding(&queued))) return false;
        if (int n = int(std::min<long long>(IDLE - int(queued), awake)); n > 0) {
            if (FAILED(render->GetBuffer(UINT32(n), &to))) return false;
            memset(to, 0, size_t(n) * 8);
            if (FAILED(render->ReleaseBuffer(UINT32(n), 0))) return false;
            written += n, awake -= n, queued += UINT32(n);
            if (!running && !start()) return false;
        }
        if (!running) return true;
        dozed = player_ms();
        // Kept long enough. A device that stops taking sound never gets there, so there is a last moment too
        if ((!awake && !queued) || dozed > doze_end) return halt(), awake = 0, cold = LEAD_IN, true;
        ms = DWORD(std::max(10., double(queued) * 1000 / RATE - SPARE));
        return true;
    }
    bool start() {
        loud(1);
        return running = SUCCEEDED(client->Start());
    }
    bool heard(double& at, long long& when) {  // output frame now at the loudspeaker
        UINT64 place = 0, time = 0;
        at = 0, when = ticks();
        if (!running) return true;
        if (FAILED(clock->GetPosition(&place, &time))) return false;
        double frame = double(place) / frequency * RATE;
        TRACE("clock %.0f lag %lld written %lld age %lld\n", frame, lag, written, when - static_cast<long long>(time));
        if (time) when = static_cast<long long>(time);
        if (frame - double(lag) > double(written)) lag = static_cast<long long>(frame) - written;  // it ran dry for a moment
        at = std::max(0., frame - double(lag)) - double(base);  // below 0: the sound has not begun
        return true;
    }
};

// A file opened on its own thread, so that a slow disk or codec does not hold up what is playing.
struct Opening final : Shared {
    Str path;
    Piece piece;
    std::unique_ptr<Decoder> file;
    HANDLE done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    ~Opening() override { CloseHandle(done); }
    void run() override {
        file = Decoder::open_piece(path, 2, piece);
        SetEvent(done);
    }
};

struct Wish {  // what the window wants; the thread takes a copy
    unsigned round = 0, seeks = 0, nexts = 0;  // counted, so that each is done once
    bool on = false, paused = false, has_next = false, quick = false;  // quick: the file is wanted back, so do not fade
    Source source, next;
    double target = -1;  // seconds, while a jump has not been made
    long long first = -1, last = -1;
    Sound sound;
    Str output;
};

struct Worker : Shared {  // the tests replace the device
    static constexpr int TRIES = 3;
    HWND window;
    HANDLE closed = CreateEventW(nullptr, TRUE, TRUE, nullptr);
    // under the lock
    Wish wish;
    bool news = false, running = false;
    double still = 0;                            // seconds, while not running
    double heard = 0;                            // output frame, at `when`
    long long when = 0, limit = -1;              // limit: a join that was not announced yet
    ULONGLONG since = 0;                         // waiting for Windows audio since then
    // of the thread
    Engine engine;
    Speaker* speaker = nullptr;
    bool open = false;                           // it can be used; else it is still being opened
    Wish now;
    Opening* opening = nullptr;
    unsigned round = 0, seeks = 0, nexts = 0;
    bool dropped = false;                        // reopening after a dropout, not opening for the first time
    ULONGLONG try_until = 0, try_at = 0, end_by = 0;
    ULONGLONG idle_at = 0;                       // no device is opened ahead of time before this
    int tries = 0;                               // to do that, after one that was held has gone
    bool softly = false;                          // the next pause was faded
    bool ready = true, told = false;             // open a device ahead of time; the window said which

    ~Worker() override {
        CloseHandle(closed);
        if (opening) opening->release();
    }
    void post(AudioEvent what, int token) { if (!quit) PostMessageW(window, WM_AUDIO, what, token); }
    void waiting(bool on) {
        Guard g(lock);
        if (!on) since = 0;
        else if (!since) since = GetTickCount64();
    }
    void drop_opening(bool wait) {
        if (!opening) return;
        if (wait) WaitForSingleObject(opening->done, 4000);
        opening->release();
        opening = nullptr;
    }
    void hush(bool close) {  // stop the sound
        if (!speaker) return;
        if (open && speaker->sounding) speaker->silence();
        if (!close) return;
        speaker->leave();
        speaker = nullptr, open = false;
        waiting(false);
    }
    double audible() {
        double at;
        long long t;
        if (!speaker->heard(at, t)) return -1;
        return std::max(0., at);
    }
    void rest() {  // take back what was not heard yet; the device can then stop
        double at;
        {
            Guard g(lock);
            at = running ? guess() : 0;
        }
        if (open && speaker->sounding) if (double exact = audible(); exact >= 0) at = std::min(exact, double(engine.made));
        engine.rewind(at);
        Guard g(lock);
        running = false, limit = -1, still = double(engine.frame) / RATE;
    }
    virtual bool summon() {  // a speaker, opened on its own thread
        speaker = new Speaker;
        speaker->name = now.output;
        speaker->launch();
        return speaker->thread;
    }
    virtual DWORD wait(DWORD count, const HANDLE* all, DWORD ms) { return WaitForMultipleObjects(count, all, FALSE, ms); }
    double position() {  // seconds in the file, of what is audible now
        Guard g(lock);
        if (wish.target >= 0) return wish.target;
        if (!running) return still;
        Guard e(engine.lock);
        return engine.place(guess()) / RATE;
    }
    int shown(float* mono, int count) {
        Guard g(lock);
        if (!running) return 0;
        Guard e(engine.lock);
        return engine.display(static_cast<long long>(guess()), mono, std::min(count, 2048));
    }
    double guess() const {  // output frame heard now, below 0 before the sound begins; needs the lock
        double at = std::max(heard, heard + double(ticks() - when) * RATE / 1e7);
        at = std::min(at, double(engine.made));
        return limit >= 0 ? std::min(at, double(limit) - 1) : at;
    }
    void report(AudioEvent what) {
        int token = engine.now.source.token;
        if (!engine.now.file) token = now.source.token;
        hush(what == AUDIO_NO_DEVICE);
        engine.clear();
        drop_opening(false);
        {
            Guard g(lock);
            running = false, limit = -1, since = 0;
            if (wish.round != round) return;  // something else was started meanwhile
            wish.on = false, wish.target = -1;
            SetEvent(closed);
        }
        now.on = false;
        post(what, token);
    }

    void change() {  // do what the window asked for
        if (now.round != round) {
            hush(false);
            round = now.round, seeks = now.seeks, dropped = false, try_until = end_by = 0;
            engine.clear();
            drop_opening(!now.on);
            {
                Guard g(lock);
                running = false, limit = -1;
            }
            if (!now.on) {
                Guard g(lock);
                if (wish.round == round) SetEvent(closed);
                return;
            }
            nexts = now.nexts - (now.has_next ? 1 : 0);
            engine.first = now.first, engine.last = now.last, engine.chain.target = now.sound;
            engine.now.source = now.source;
            engine.now.file = Decoder::open_piece(now.source.path, 2, now.source.piece);
            if (!engine.now.file) return report(AUDIO_BAD_FILE);
            jumped(now.target);
        } else if (now.on && now.seeks != seeks) {
            seeks = now.seeks, end_by = 0;
            if (engine.join_at >= 0) rest();  // a join nobody heard: the jump is meant for the track before it
            hush(false);
            jumped(now.target);
        }
        if (!now.on) return;
        if (now.nexts != nexts) {
            nexts = now.nexts;
            drop_opening(false);
            engine.next = {};
            if (now.has_next) {
                opening = new Opening;
                opening->path = now.next.path, opening->piece = now.next.piece;
                opening->launch();
                if (!opening->thread) drop_opening(false);
            }
        }
        engine.first = now.first, engine.last = now.last, engine.chain.target = now.sound;
    }
    virtual void jumped(double seconds) {
        engine.jump(std::max(0., seconds) * RATE);
        Guard g(lock);
        running = false, limit = -1, still = double(engine.frame) / RATE;
        if (wish.round == round && wish.seeks == seeks) wish.target = -1;
    }
    void lost([[maybe_unused]] int why) {  // the device is gone: go on from here as soon as there is one
        TRACE("lost %d\n", why);
        rest();
        hush(true);
        dropped = true, try_until = 0, end_by = 0;
    }

    // Turn down over 200 ms while the sound goes on, unless something else is wanted meanwhile.
    void fade_out() {
        constexpr int STEPS = 20;
        for (int i = 1; i <= STEPS && !quit; i++) {
            {
                Guard g(lock);
                if (news && (wish.quick || (wish.on && !wish.paused))) return;
            }
            float left = 1 - float(i) / STEPS;
            speaker->loud(left * left);
            UINT32 queued = 0;
            BYTE* to;
            if (FAILED(speaker->client->GetCurrentPadding(&queued))) return;
            if (int space = speaker->room - int(queued); space > 0) {
                if (FAILED(speaker->render->GetBuffer(UINT32(space), &to))) return;
                int got = engine.render(reinterpret_cast<float*>(to), space);
                if (FAILED(speaker->render->ReleaseBuffer(UINT32(got), 0))) return;
                speaker->written += got;
            }
            Sleep(10);
        }
    }

    // Keep the device's buffer full. Returns how many ms to sleep.
    DWORD play() {
        if (!open) {
            ULONGLONG time = GetTickCount64();
            if (!try_until) try_until = time + (dropped ? 10000 : 1500);
            waiting(true);
            if (!speaker) {
                if (time < try_at) return DWORD(try_at - time);
                if (!summon()) return hush(true), report(AUDIO_NO_DEVICE), INFINITE;
            }
            if (WaitForSingleObject(speaker->done, 0) != WAIT_OBJECT_0) return INFINITE;
            if (!speaker->ok) {
                speaker->leave();
                speaker = nullptr, ready = false, try_at = time + 300;
                if (give_up(try_until)) return report(AUDIO_NO_DEVICE), INFINITE;
                return 300;
            }
            open = ready = true, try_until = 0, tries = TRIES;
            waiting(false);
            if (speaker->elsewhere(now.output)) return lost(8), 0;  // changed while it was opening
        }
        UINT32 queued = 0;
        BYTE* to;
        speaker->begin();
        if (FAILED(speaker->client->GetCurrentPadding(&queued))) return lost(1), 0;
        int space = speaker->room - int(queued), got = 0;
        if (space > 0) {
            if (FAILED(speaker->render->GetBuffer(UINT32(space), &to))) return lost(2), 0;
            int quiet = std::min(space, speaker->lead);
            memset(to, 0, size_t(quiet) * 8);
            got = quiet + engine.render(reinterpret_cast<float*>(to) + quiet * 2, space - quiet);
            if (FAILED(speaker->render->ReleaseBuffer(UINT32(got), 0))) return lost(3), 0;
            speaker->written += got, speaker->lead -= quiet, queued += UINT32(got);
        }
        if (!speaker->running && !speaker->start()) return lost(4), 0;
        double at;
        long long time;
        if (!speaker->heard(at, time)) return lost(5), 0;
        const double sent = double(speaker->written - speaker->base);  // of the engine's frames
        double here = std::min(at + double(ticks() - time) * RATE / 1e7, sent);
        if (engine.join_at >= 0 && here >= double(engine.join_at)) {
            engine.heard_join();
            nexts = now.nexts;
            post(AUDIO_NEXT, engine.now.source.token);
        }
        {
            Guard g(lock);
            heard = at, when = time, limit = engine.join_at, running = true;
        }
        double sleep = double(queued) * 1000 / RATE - Speaker::SPARE;
        if (engine.join_at >= 0) sleep = std::min(sleep, (double(engine.join_at) - here) * 1000 / RATE);
        if (got < space && !opening) {  // the end of the last file
            double left = (sent - here) * 1000 / RATE;
            if (!end_by) end_by = GetTickCount64() + ULONGLONG(left) + 1000;
            if (left <= 0 || GetTickCount64() > end_by) {
                bool bad = (engine.empty && !now.target) || (engine.now.file && engine.now.file->broken());
                return report(bad ? AUDIO_BAD_FILE : AUDIO_END), INFINITE;
            }
            sleep = std::min(left, 500.);
        } else {
            end_by = 0;
        }
        return DWORD(std::max(1., ceil(sleep)));
    }

    void run() override {
        ComThread com;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        _mm_setcsr(_mm_getcsr() | 0x8040);  // numbers next to zero are zero: they would be very slow
        Str output;
        while (!quit) {
            bool changed, sounding = now.on && !now.paused;
            {
                Guard g(lock);
                changed = news, news = false;
                if (changed) now = wish, told = true;
            }
            if (changed) {
                bool pauses = now.on && now.paused && now.round == round && now.seeks == seeks;
                if (sounding && now.sound.fade && !now.quick && (pauses || !now.on) && open && speaker->sounding && audible() > 0)
                    fade_out(), softly = pauses;
                change();
                if (output != now.output) {
                    output = now.output, ready = true;
                    if (speaker && (!open || speaker->elsewhere(output))) now.on && !now.paused ? lost(6) : hush(true);
                }
            }
            if (opening && WaitForSingleObject(opening->done, 0) == WAIT_OBJECT_0) {
                if (opening->file) engine.next.source = now.next, engine.next.file = std::move(opening->file);
                drop_opening(false);
            }
            DWORD ms = INFINITE;
            if (now.on && !now.paused) {
                ms = play();
            }
            if (!now.on || now.paused) {
                if (open && speaker->sounding) {
                    rest(), hush(false);
                    if (softly && now.on) engine.soften();
                }
                softly = false;
                waiting(false);
                try_until = 0;
                // The device is opened ahead of time and kept: some drivers take 8 s or more to open or close it. It is
                // stopped, except for a while after sound, so that the next sound finds the speaker awake.
                // After one has gone, as when Windows audio restarts, a few more tries a while apart
                if (!speaker && ready && told) {
                    if (const ULONGLONG time = player_ms(); time < idle_at) ms = DWORD(idle_at - time);
                    else if (!summon()) hush(true), ready = false;
                }
                if (speaker && !open && WaitForSingleObject(speaker->done, 0) == WAIT_OBJECT_0) {
                    if (speaker->ok) open = true, tries = TRIES;
                    else if (hush(true), tries > 0) {
                        tries--, idle_at = player_ms() + 3000;
                        ms = 3000;
                    } else ready = false;  // there is none: look again when something is played
                    if (open && speaker->elsewhere(output)) {  // changed while it was opening
                        hush(true);
                        continue;
                    }
                }
                if (open) {  // Windows audio may restart (here it does after recording): have a new one ready before it is needed
                    ms = 3000;
                    if (!speaker->doze(ms)) {
                        TRACE("lost while idle\n");
                        hush(true);
                        continue;
                    }
                }
            }
            HANDLE all[4] = {wake};
            int count = 1;
            if (speaker) all[count++] = open ? speaker->listener.changed : speaker->done;
            if (opening) all[count++] = opening->done;
            DWORD what = wait(DWORD(count), all, ms);
            if (what == WAIT_OBJECT_0 + 1 && open && speaker->elsewhere(output)) now.on && !now.paused ? lost(7) : hush(true);
        }
        hush(true);
        engine.clear();
        SetEvent(closed);
    }
};

}  // namespace

FILE* open_file(const Str& path) {  // others may write, rename and delete it meanwhile
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    int number = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY);
    if (number < 0) return CloseHandle(h), nullptr;
    FILE* f = _fdopen(number, "rb");
    if (!f) return _close(number), nullptr;
    setvbuf(f, nullptr, _IOFBF, 1 << 14);
    return f;
}

std::unique_ptr<Decoder> Decoder::open(const Str& path, int channels, int rate) {
    auto raw = open_raw(path);
    if (!raw) return nullptr;
    return std::make_unique<Reader>(std::move(raw), channels == 1 ? 1 : 2, rate);
}

namespace {

// A decoder that shows only a part of another. It counts the frames that come out, so that a file at another rate is
// resampled across the edges as if it were not cut.
class Slice final : public Decoder {
    std::unique_ptr<Decoder> file;
    long long first, length, at = 0;  // length -1: to the end of the file; at: next frame of the piece

public:
    Slice(std::unique_ptr<Decoder> f, long long from, long long to)
        : file(std::move(f)), first(std::min(from, FAR_FRAME)), length(to < 0 ? -1 : std::max(0ll, std::min(to, FAR_FRAME) - first)) {}
    int read(float* out, int frames) override {
        if (length >= 0) frames = int(std::clamp<long long>(length - at, 0, frames));
        int n = frames > 0 ? file->read(out, frames) : 0;
        at += n;
        return n;
    }
    bool seek(long long frame) override {
        at = std::clamp(frame, 0ll, FAR_FRAME);
        return file->seek(first + (length >= 0 ? std::min(at, length) : at));
    }
    bool broken() const override { return file->broken(); }
    int source_channels() const override { return file->source_channels(); }
};

}  // namespace

std::unique_ptr<Decoder> Decoder::open_piece(const Str& path, int channels, const Piece& piece) {
    auto file = open(path, channels);
    const long long first = std::max(0ll, piece.first);
    if (!file || (!first && piece.last < 0)) return file;  // the whole file
    auto slice = std::make_unique<Slice>(std::move(file), first, piece.last);
    if (!slice->seek(0)) return nullptr;
    return slice;
}

double file_seconds(const Str& path) {
    FILE* f = open_file(path);
    if (!f) return -1;
    Kind kind = sniff(f, path);
    double seconds = kind == OGG ? (is_opus(f) ? opus_seconds(f) : ogg_seconds(f)) : -1;
    fclose(f);
    if (kind == AAC) return aac_seconds(path);
    if (kind == WMA) return wma_seconds(path);
    if (seconds >= 0) return seconds;
    auto raw = open_raw(path);
    long long frames = raw ? raw->length() : -1;
    return frames < 0 ? -1 : double(frames) / raw->rate;
}

// ---------------------------------------------------------------- Player: only passes wishes to the thread

struct Player::Impl {
    Worker* w = nullptr;
    template <class F> void ask(F&& change) {
        {
            Guard g(w->lock);
            change(w->wish);
            w->news = true;
        }
        SetEvent(w->wake);
    }
};

Player::Player(void* window) : me(std::make_unique<Impl>()) {
    me->w = new Worker;
    me->w->window = static_cast<HWND>(window);
    me->w->launch();
}

Player::~Player() {
    me->w->finish(5000);
    me->w->release();
}

void Player::play(const Source& source, double start, bool paused) {
    ResetEvent(me->w->closed);
    me->ask([&](Wish& w) {
        w.round++, w.seeks++, w.nexts++;
        w.on = true, w.quick = false, w.paused = paused, w.has_next = false;
        w.source = source, w.target = std::max(0., start);
    });
}

void Player::queue_next(const Source* next) {
    me->ask([&](Wish& w) {
        w.nexts++, w.has_next = next;
        if (next) w.next = *next;
    });
}

void Player::stop(bool wait) {
    ResetEvent(me->w->closed);
    me->ask([&](Wish& w) { w.quick = wait, w.round++, w.nexts++, w.on = w.paused = w.has_next = false, w.target = -1; });
    if (wait) WaitForSingleObject(me->w->closed, 5000);
}

void Player::pause(bool on) { me->ask([&](Wish& w) { w.paused = on; }); }

void Player::seek(double seconds) {
    me->ask([&](Wish& w) { if (w.on) w.seeks++, w.target = std::max(0., seconds); });
}

void Player::loop(double start, double end) {
    me->ask([&](Wish& w) { w.first = start < 0 ? -1 : llround(start * RATE), w.last = start < 0 || end < 0 ? -1 : llround(end * RATE); });
}

void Player::set(const Sound& s) { me->ask([&](Wish& w) { w.sound = s; }); }
void Player::output(const Str& name) { me->ask([&](Wish& w) { w.output = name; }); }

bool Player::active() const {
    Guard g(me->w->lock);
    return me->w->wish.on;
}

bool Player::paused() const {
    Guard g(me->w->lock);
    return me->w->wish.on && me->w->wish.paused;
}

bool Player::stuck() const {
    Guard g(me->w->lock);
    return me->w->since && GetTickCount64() - me->w->since > 8000;
}

double Player::seconds() const { return me->w->position(); }
int Player::samples(float* mono, int count) const { return me->w->shown(mono, count); }

// ---------------------------------------------------------------- Recorder

namespace {

Str system_text(DWORD error) {
    wchar_t text[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, 256, nullptr);
    while (n && wcschr(L"\r\n. ", text[n - 1])) n--;
    return n ? Str(text, n) : L"error " + std::to_wstring(error);
}

struct WaveFile {  // 16-bit WAV whose header is right after every write
    HANDLE file = INVALID_HANDLE_VALUE;
    int channels = 1, rate = RATE;
    unsigned bytes = 0;
    ~WaveFile() { close(); }
    void close() { if (file != INVALID_HANDLE_VALUE) CloseHandle(file), file = INVALID_HANDLE_VALUE; }
    bool create(const Str& path, int c, int hz = RATE) {
        channels = c, rate = hz, bytes = 0;
        file = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        return file != INVALID_HANDLE_VALUE;
    }
    bool put(unsigned at, const void* data, unsigned n) {
        OVERLAPPED where{};
        where.Offset = at;
        DWORD wrote = 0;
        if (WriteFile(file, data, n, &wrote, &where) && wrote == n) return true;
        if (!GetLastError()) SetLastError(ERROR_DISK_FULL);
        return false;
    }
    bool header() {
        struct { char riff[4]; unsigned size; char type[8]; unsigned length; WORD tag, channels; unsigned rate, speed; WORD align, bits; char data[4]; unsigned bytes; } h =
            {{'R', 'I', 'F', 'F'}, 36 + bytes, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, WORD(channels), unsigned(rate),
             unsigned(rate * channels * 2), WORD(channels * 2), 16, {'d', 'a', 't', 'a'}, bytes};
        static_assert(sizeof h == 44);
        return put(0, &h, 44);
    }
    bool write(const short* data, int samples) {
        unsigned n = unsigned(samples) * 2;
        if (bytes + n > 0xffffff00u - 44 || bytes + n < bytes) return SetLastError(ERROR_FILE_TOO_LARGE), false;
        if (!put(44 + bytes, data, n)) return false;
        bytes += n;
        return true;
    }
    void cut(unsigned to) {  // back to what it was after an earlier write, as far as the disk allows
        FILE_END_OF_FILE_INFO end{};
        end.EndOfFile.QuadPart = 44ll + (bytes = to);
        SetFileInformationByHandle(file, FileEndOfFileInfo, &end, sizeof end);
        header();
    }
};

// "What is playing" gives no packets while nothing plays. The silence is counted here, from the time stamps of the
// packets (100 ns, the clock of ticks()). Each gap is measured from the sound before it, so no error adds up.
struct Quiet {
    static constexpr long long SECOND = 10000000;
    int rate = RATE;
    long long from = 0, filled = 0;  // the recording is complete up to `from`, and `filled` frames of silence after it
    long long part = 0;              // of a frame, in SECOND-ths: what whole frames left over of the last gaps
    void start(long long at) { from = at, filled = 0; }
    long long end() const { return from + filled * SECOND / rate; }
    void heard(long long at, int frames) {  // a packet that began at `at`
        if (filled) {
            const long long over = (at - from) * rate + part - filled * SECOND;
            if (over >= 0 && over < SECOND) part = over;
        }
        start(at + frames * SECOND / rate);
    }
    int missing(long long until) {  // frames of silence to add so that the recording reaches `until`
        long long n = ((until - from) * rate + part) / SECOND - filled;
        // Stamps of packets that follow each other can be a little apart: under 10 ms that is not a gap
        if (n <= (filled ? 0 : rate / 100)) return 0;
        if (n > 10ll * rate) return start(until), 0;  // the computer slept: hours of silence help nobody
        filled += n;
        return int(n);
    }
};

struct Tape : Shared {  // the tests replace the device and the clock
    HWND window;
    Str folder, mic;  // mic: the chosen device's name; a speaker when playing
    int channels = 1, rate = RATE;
    bool playing = false;  // record what is heard from a speaker, not a microphone
    // under the lock
    Str path, note, error, id;  // id: of the microphone as opened
    bool paused = false;
    long long frames = 0;
    int peak = 0;
    short recent[2048]{};
    ULONGLONG since = 0;  // waiting for Windows audio since then; the file is then not in use
    HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // all is saved
    WaveFile file;
    // of the thread
    std::vector<short> waiting;  // not written yet, at most a quarter of a second
    Str opened;                  // Windows' id of the speaker being recorded
    bool follows = false;        // it was taken because it is Windows' default

    static constexpr long long PATIENCE = Quiet::SECOND * 3 / 2;  // for a disk that fails
    long long failing = 0;  // saving has not worked since then; 0: it works
    DWORD why = 0;          // Windows' reason for that
    bool unsaved = false;   // under the lock: the last save left sound waiting

    ~Tape() override { CloseHandle(closed); }
    void choose(const Str& microphone, const RecordOptions& options) {  // before launch()
        playing = options.playing;
        mic = playing ? options.output : microphone;
        channels = options.stereo || playing ? 2 : 1;
        rate = options.high_rate ? 48000 : RATE;
    }
    void post() { if (!quit) PostMessageW(window, WM_AUDIO, AUDIO_RECORDER, 0); }
    void say(Str& where, const Str& text) {
        {
            Guard g(lock);
            where = text;
        }
        post();
    }
    bool create() {  // named after now, never over an existing file
        for (size_t i = folder.find_first_of(L"\\/", 3); i != Str::npos; i = folder.find_first_of(L"\\/", i + 1))
            CreateDirectoryW(folder.substr(0, i).c_str(), nullptr);
        CreateDirectoryW(folder.c_str(), nullptr);
        FILETIME now;
        SYSTEMTIME utc, t;
        GetSystemTimeAsFileTime(&now);
        for (;;) {
            wchar_t name[40];
            FileTimeToSystemTime(&now, &utc);
            SystemTimeToTzSpecificLocalTime(nullptr, &utc, &t);
            swprintf(name, 40, L"\\%04d-%02d-%02d_%02d-%02d-%02d.wav", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
            if (file.create(folder + name, channels, rate)) {
                file.header();  // a whole file from the start, also if the first save fails
                Guard g(lock);
                path = folder + name;
                return true;
            }
            if (GetLastError() != ERROR_FILE_EXISTS) return false;
            ULARGE_INTEGER next{{now.dwLowDateTime, now.dwHighDateTime}};
            next.QuadPart += 10000000;
            now = {next.LowPart, next.HighPart};
        }
    }
    virtual bool write_header() { return file.header(); }
    virtual bool flush() { return FlushFileBuffers(file.file); }
    // A disk can fail for a moment: the sound then waits and goes with a later call. False: it has failed for PATIENCE,
    // or the file is full, with Windows' reason in GetLastError. The file is a whole one either way.
    bool save() {
        if (waiting.empty()) return true;
        const unsigned before = file.bytes;
        // A header that failed after its samples were written is tried once more before they are taken off again
        if (file.write(waiting.data(), int(waiting.size())) && (write_header() || write_header())) {
            waiting.clear();
            failing = 0;
            keeping(false);
            return true;
        }
        why = GetLastError();
        file.cut(before);
        if (!failing) failing = now();
        const bool again = why != ERROR_FILE_TOO_LARGE && now() - failing < PATIENCE;
        keeping(again);
        if (again) return true;
        waiting.clear();
        failing = 0;
        SetLastError(why);
        return false;
    }
    void keeping(bool on) {
        Guard g(lock);
        unsaved = on;
    }
    bool save_all() {  // at the end, when no later call will come
        for (int tries = 0;; tries++) {
            if (!save()) return false;
            if (!failing) return true;
            if (tries == 15) return SetLastError(why), false;
            nap(100);
        }
    }
    bool take(const short* data, int n) {  // n frames; null: silence
        if (file.file == INVALID_HANDLE_VALUE && !create()) return false;
        const size_t start = waiting.size(), more = size_t(n) * size_t(channels);
        waiting.resize(start + more);
        if (data) memcpy(&waiting[start], data, more * 2);
        int most = 0;
        for (size_t i = start; i < waiting.size(); i++) most = std::max(most, abs(int(waiting[i])));
        {
            Guard g(lock);
            for (int i = std::max(0, n - 2048); i < n; i++) {  // for the display, as mono
                const short* at = &waiting[start + size_t(i) * size_t(channels)];
                recent[(frames + i) & 2047] = short((at[0] + at[channels - 1]) / 2);
            }
            frames += n, peak = std::max(peak, std::min(most, 32767));
        }
        return waiting.size() < size_t(rate / 4 * channels) || save();
    }
    bool silence(Quiet& quiet, long long until) {
        for (int n = quiet.missing(until); n > 0; n -= rate / 4)
            if (!take(nullptr, std::min(n, rate / 4))) return false;
        return true;
    }
    virtual long long now() { return ticks(); }
    virtual void nap(DWORD ms) { WaitForSingleObject(wake, ms); }  // until woken
    virtual bool out_of_patience(ULONGLONG until) { return give_up(until); }
    virtual bool remove_file(const Str& name) { return DeleteFileW(name.c_str()); }
    virtual bool done_within(DWORD ms) { return WaitForSingleObject(closed, ms) == WAIT_OBJECT_0; }
    void shut() {  // for the owner: stop, and wait at most 5 s for the file
        finish(0);
        for (int i = 0; i < 20 && thread && !done_within(250); i++) {
            Guard g(lock);
            if ((!since || unsaved) && i < 19) continue;
            file.close();  // Windows audio hangs, but what was recorded is safe
            if (error.empty()) error = L"Windows audio is not responding";
            break;
        }
    }
    // After a failure before anything was saved: the file, made by this recording, is removed if it holds no sound.
    void discard_empty() {
        LARGE_INTEGER size{};
        Str name;
        bool bare;
        {
            Guard g(lock);
            if (path.empty() || file.file == INVALID_HANDLE_VALUE || file.bytes) return;
            bare = GetFileSizeEx(file.file, &size) && size.QuadPart <= 44;
            file.close();
            name = path;
            if (bare) path.clear();  // not to be given out while it is being deleted
        }
        const bool removed = bare && remove_file(name);  // outside the lock: a drive that is away answers slowly
        Guard g(lock);
        if (removed) return;
        path = name;
        error += L". The unfinished file is left: " + name.substr(name.find_last_of(L'\\') + 1);
    }
    virtual ULONGLONG uptime() { return GetTickCount64(); }  // ms, for how long a device has been silent or gone
    // May the default speaker take the place of a named one that is missing? Not once the named one was being recorded.
    bool stand_in() const { return opened.empty() || follows; }
    const wchar_t* gone() const {  // why there is no device
        if (playing) return path.empty() ? L"no speaker to record from" : L"the speaker stopped responding";
        return path.empty() ? L"no microphone. See Settings > Privacy" : L"the microphone stopped responding";
    }
    void run() override {
        ComThread com;
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
        Com<IAudioClient> client;
        Com<IAudioCaptureClient> capture;
        ULONGLONG until = uptime() + 1500, last = 0, began = 0;  // began: the device was opened
        bool heard = false;                                      // a packet came from it
        bool first = true;                                       // no device was opened yet
        long long synced = now(), looked = synced, arrived = synced, flushing = 0;  // arrived: the last packet
        Quiet quiet{rate};
        bool lost = false, resting = false;
        waiting.reserve(size_t(rate / 2 * channels));
        for (bool ending = false; !ending;) {
            if (failing) {  // try again, also while the device is being opened again
                ULONGLONG held;
                bool usable;
                {
                    Guard g(lock);
                    held = std::exchange(since, 0);  // the file is in use: stop() must not close it now
                    usable = file.file != INVALID_HANDLE_VALUE;
                }
                const bool gone = usable && !save();
                const DWORD reason = GetLastError();
                {
                    Guard g(lock);
                    since = held;
                }
                if (gone) {
                    say(error, system_text(reason));
                    break;
                }
            }
            if (!client) {
                {
                    Guard g(lock);
                    if (!since) since = GetTickCount64();
                }
                bool ok = open(client, capture);
                if (quit) break;  // the owner may have closed the file
                if (!ok) {
                    capture.drop(), client.drop();
                    if (out_of_patience(until)) {
                        say(error, gone());
                        break;
                    }
                    nap(300);
                    continue;
                }
                {
                    Guard g(lock);
                    since = 0;
                }
                last = began = uptime(), heard = false;
                // It is there. Some, as Bluetooth headsets, take longer than the start allows to give their first sound
                if (first) first = false, until = began + 10000;
                quiet.start(arrived = now());
                if (lost && frames && note.empty())
                    say(note, playing ? L"The speaker changed or dropped out; still recording" : L"The microphone dropped out for a moment; still recording");
            }
            nap(50);
            ending = quit;  // what was heard until now still belongs to the recording
            UINT32 n = 0;
            HRESULT r;
            bool full = false;
            while (SUCCEEDED(r = capture->GetNextPacketSize(&n)) && n) {
                BYTE* data;
                DWORD flags;
                UINT64 stamp = 0;
                if (FAILED(r = capture->GetBuffer(&data, &n, &flags, nullptr, &stamp))) break;
                last = uptime(), heard = true;
                arrived = now();
                if (!resting && !full) {
                    long long at = static_cast<long long>(stamp);
                    // A stamp marked as wrong, or one from the future, which would hide the quiet until then
                    if (flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR || at > arrived + Quiet::SECOND / 10) at = quiet.end();
                    full = (playing && !silence(quiet, at)) ||
                           !take(flags & AUDCLNT_BUFFERFLAGS_SILENT ? nullptr : reinterpret_cast<short*>(data), int(n));
                    quiet.heard(at, int(n));
                }
                if (full) flags = GetLastError();
                capture->ReleaseBuffer(n);
                if (full) SetLastError(flags);
            }
            if (playing && resting) quiet.start(now());  // a pause is not filled
            // The clock fills in only when nothing has arrived for a while: packets can come late, with old stamps
            else if (playing && !full && SUCCEEDED(r) && now() - arrived >= Quiet::SECOND / 5)
                full = !silence(quiet, now() - (ending || paused ? 0 : Quiet::SECOND / 5));
            if (!full && paused != resting) resting = paused, full = !save();
            if (full) {
                say(error, system_text(GetLastError()));
                break;
            }
            if (playing && SUCCEEDED(r) && now() - looked > Quiet::SECOND) {
                looked = now();
                if (moved()) r = AUDCLNT_E_DEVICE_INVALIDATED;
            }
            // A microphone gives sound even in a pause, so if none comes it is gone. A speaker gives none when quiet.
            if (FAILED(r) || (!playing && uptime() - last > 1000)) {
                if (!save()) {
                    say(error, system_text(GetLastError()));
                    break;
                }
                // Only a device that worked gets the 10 s anew: one that fails as soon as it is opened would otherwise
                // be opened for ever. A speaker may rightly give nothing, a microphone may not.
                const bool worked = heard || (playing && uptime() - began >= 1000);
                if (worked) until = uptime() + 10000;
                else if (out_of_patience(until)) {
                    say(error, gone());
                    break;
                }
                {
                    Guard g(lock);
                    since = GetTickCount64();  // letting go of it can hang too
                }
                capture.drop(), client.drop();
                lost = true;
                if (!worked && !ending) nap(300);
                continue;
            }
            if (now() - synced > 5 * Quiet::SECOND && file.file != INVALID_HANDLE_VALUE) {
                if (!save()) {
                    say(error, system_text(GetLastError()));
                    break;
                }
                if (failing) continue;
                // Some network and virtual drives cannot be told to write through: that is no failure
                const DWORD reason = flush() ? 0 : GetLastError();
                if (!reason || reason == ERROR_INVALID_FUNCTION || reason == ERROR_NOT_SUPPORTED) synced = now(), flushing = 0;
                else if (!flushing) flushing = now();
                else if (now() - flushing >= PATIENCE) {
                    say(error, system_text(reason));
                    break;
                }
            }
        }
        if (client) client->Stop();
        bool usable;
        {
            Guard g(lock);
            since = 0;
            usable = file.file != INVALID_HANDLE_VALUE;
        }
        if (usable && !save_all() && error.empty()) say(error, system_text(GetLastError()));
        if (!error.empty()) discard_empty();
        {
            Guard g(lock);
            file.close();
            since = 0;
        }
        SetEvent(closed);  // letting go of the microphone can take long
    }
    virtual bool open(Com<IAudioClient>& client, Com<IAudioCaptureClient>& capture) {
        Com<IMMDeviceEnumerator> all;
        Com<IMMDevice> device;
        bool missing;
        if (FAILED(all_devices(all)) || !pick_device(all.p, playing ? eRender : eCapture, mic, device, missing) || (missing && !stand_in())) return false;
        if (FAILED(open_client(device.p, channels, 16, 1000, client, rate, playing ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0)) ||
            FAILED(client->GetService(IID_IAudioCaptureClient, reinterpret_cast<void**>(&capture))) || FAILED(client->Start())) return false;
        wchar_t* text = nullptr;
        if (SUCCEEDED(device->GetId(&text))) {
            Guard g(lock);
            (playing ? opened : id) = text;
        }
        CoTaskMemFree(text);
        follows = mic.empty() || missing;
        if (missing) say(note, (playing ? L"Using the default speaker; not found: " : L"Using the default microphone; not found: ") + mic);
        return true;
    }
    virtual bool moved() {  // Windows' default speaker is now another than the one being recorded
        Com<IMMDeviceEnumerator> all;
        Com<IMMDevice> device;
        wchar_t* text = nullptr;
        if (!follows || FAILED(all_devices(all)) || FAILED(all->GetDefaultAudioEndpoint(eRender, eConsole, &device)) ||
            FAILED(device->GetId(&text))) return false;
        bool other = opened != text;
        CoTaskMemFree(text);
        return other;
    }
};

}  // namespace

struct Recorder::Impl {
    Tape* t;
    bool stopped = false;
};

Recorder::Recorder(void* window, const Str& folder, const Str& mic, const RecordOptions& options) : me(std::make_unique<Impl>()) {
    me->t = new Tape;
    me->t->window = static_cast<HWND>(window), me->t->folder = folder;
    me->t->choose(mic, options);
    me->t->launch();
}

Recorder::~Recorder() {
    stop();
    me->t->release();
}

Str Recorder::stop() {
    Tape& t = *me->t;
    if (!me->stopped) {
        me->stopped = true;
        t.shut();
    }
    return path();
}

void Recorder::pause(bool on) {
    {
        Guard g(me->t->lock);
        me->t->paused = on;
    }
    SetEvent(me->t->wake);
}

bool Recorder::paused() const { return me->t->paused; }

bool Recorder::stuck() const {
    Guard g(me->t->lock);
    return me->t->since && GetTickCount64() - me->t->since > 8000;
}

Str Recorder::path() const {
    Guard g(me->t->lock);
    return me->t->path;
}

Str Recorder::mic_id() const {
    Guard g(me->t->lock);
    return me->t->id;
}

Str Recorder::take_note() {
    Guard g(me->t->lock);
    return std::exchange(me->t->note, Str());
}

Str Recorder::error() const {
    Guard g(me->t->lock);
    return me->t->error;
}

double Recorder::seconds() const {
    Guard g(me->t->lock);
    return double(me->t->frames) / me->t->rate;
}

int Recorder::take_peak() {
    Guard g(me->t->lock);
    return std::exchange(me->t->peak, 0);
}

int Recorder::samples(float* mono, int count) const {
    Guard g(me->t->lock);
    count = std::min(count, 2048);
    if (me->t->frames < count) return 0;
    for (int i = 0; i < count; i++) mono[i] = float(me->t->recent[(me->t->frames - count + i) & 2047]) / 32768;
    return count;
}

std::vector<Str> microphones() { return names(eCapture); }
std::vector<Str> speakers() { return names(eRender); }

// ---------------------------------------------------------------- clips

namespace {

// Gives the samples of start..end (end < 0: to the end) to use(), in pieces. soft: fades where it was cut.
template <class F> bool read_part(Decoder& file, int channels, int rate, double start, double end, bool soft, F&& use) {
    const int fade = rate / 200;  // 5 ms
    long long first = llround(start * rate), total = end < 0 ? LLONG_MAX : llround(end * rate) - first, done = 0;
    float in[BLOCK * 2];
    short out[BLOCK * 2];
    if (!file.seek(first)) return true;
    while (done < total) {
        int n = file.read(in, int(std::min<long long>(BLOCK, total - done)));
        for (int i = 0; i < n * channels; i++) out[i] = to_short(in[i]);
        if (soft && ((first && done < fade) || done + n > total - fade))
            for (int i = 0; i < n * channels; i++) {
                double at = double(done + i / channels);
                out[i] = short(out[i] * std::min({1., first ? at / fade : 1, (double(total) - 1 - at) / fade}));
            }
        done += n;
        if (n && !use(out, n * channels)) return false;
        if (n < BLOCK) break;
    }
    return true;
}

// Is the file's sound at 48 kHz? Opus always says so, whatever it was made from, so it does not count.
bool at_48k(const Str& path) {
    FILE* f = open_file(path);
    if (!f) return false;
    const bool opus = sniff(f, path) == OGG && is_opus(f);
    fclose(f);
    auto raw = opus ? nullptr : open_raw(path);
    return raw && raw->rate == 48000;
}

}  // namespace

Str save_clip(const Str& source, double start, double end, bool remove, bool boost, Str& error, const Piece& piece) {
    const int rate = piece.first <= 0 && piece.last < 0 && at_48k(source) ? 48000 : RATE;  // a whole file keeps it
    auto open = [&](int channels) { return rate == RATE ? Decoder::open_piece(source, channels, piece) : Decoder::open(source, channels, rate); };
    auto file = open(2);
    if (file && file->source_channels() == 1) file = open(1);
    if (!file) return error = aac_missing() ? L"Windows' Media Feature Pack is not installed" : L"the file cannot be read", Str();
    int channels = std::min(2, file->source_channels());
    start = std::clamp(start, 0., 1e9);  // seconds; far past any file, and still safe to count in frames
    end = std::min(end, 1e9);
    auto samples = [&](auto&& use) {
        bool soft = remove || boost;
        if (!remove) return read_part(*file, channels, rate, start, end, soft, use);
        return (start <= 0 || read_part(*file, channels, rate, 0, start, soft, use)) &&
               (end < 0 || read_part(*file, channels, rate, end, -1, soft, use));
    };
    double gain = 1;
    if (boost) {
        int peak = 1;
        samples([&](const short* s, int n) {
            for (int i = 0; i < n; i++) peak = std::max(peak, abs(int(s[i])));
            return true;
        });
        gain = std::clamp(32000. / peak, 1., 20.);  // at most 26 dB, so that silence stays silent
    }
    size_t name = source.find_last_of(L"\\/"), dot = source.rfind(L'.');
    if (dot == Str::npos || (name != Str::npos && dot <= name + 1)) dot = source.size();
    Str base = source.substr(0, dot);
    if (!piece.name.empty()) {  // it can come from a cue sheet: nothing in it may lead to another folder
        Str own;
        for (wchar_t c : piece.name)
            if (c >= 32 && !wcschr(L"<>:\"/\\|?*", c) && own.size() < 150) own += c;
        if (!own.empty()) base = source.substr(0, name == Str::npos ? 0 : name + 1) + own;
    }
    Str stem = base + (remove ? L" cut" : L" clip"), part = stem + L"." + std::to_wstring(GetCurrentThreadId()) + L".part";
    WaveFile out;
    if (!out.create(part, channels, rate)) return error = system_text(GetLastError()), Str();
    bool ok = samples([&](short* s, int n) {
        if (gain != 1) for (int i = 0; i < n; i++) s[i] = short(std::clamp(lrint(s[i] * gain), -32768l, 32767l));
        return out.write(s, n);
    }) && out.header();
    if (!ok) error = system_text(GetLastError());
    else if (file->broken()) error = L"part of the file cannot be read", ok = false;  // the end would be missing
    else if (!out.bytes) error = L"nothing would be left";
    ok = ok && out.bytes;
    out.close();
    for (int number = 1; ok && number < 1000; number++) {
        Str target = stem + (number > 1 ? L" " + std::to_wstring(number) : L"") + L".wav";
        if (MoveFileExW(part.c_str(), target.c_str(), 0)) return target;  // never overwrites
        DWORD why = GetLastError();
        if (why != ERROR_ALREADY_EXISTS && why != ERROR_FILE_EXISTS) ok = false, error = system_text(why);
    }
    if (ok) error = L"too many clips of this file";
    DeleteFileW(part.c_str());
    return Str();
}

// ---------------------------------------------------------------- waveform

namespace {

struct Shape final : Shared {
    static constexpr int STEP = 64, SLOW = 11025;  // one low and high for each 64/11025 s, about 6 ms
    HWND window;
    Str path;
    Piece piece;
    // under the lock
    std::vector<short> lows, highs, detail;
    double from = 0, to = 0, want_from = 0, want_to = 0;  // seconds of detail; asked for
    unsigned asked = 0, answered = 0;
    int loudest = 700;
    bool outlined = false, failed = false;
    ULONGLONG told = 0;

    void tell(bool now) {
        if (quit || (!now && GetTickCount64() - told < 100)) return;
        told = GetTickCount64();
        PostMessageW(window, WM_AUDIO, AUDIO_WAVE, 0);
    }
    void run() override {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
        auto raw = open_raw(path);
        if (!raw) {
            {
                Guard g(lock);
                failed = outlined = true, answered = asked;
            }
            return tell(true);
        }
        long long rate = raw->rate, at = 0, bucket = 0, edge = STEP * rate / SLOW;
        auto outline = std::make_unique<Reader>(std::move(raw), 1, 0);
        // The outline is made at the file's own rate, so the edges of the piece are converted to it
        const long long skip = std::clamp(piece.first, 0ll, FAR_FRAME) * rate / RATE;
        long long rest = piece.last < 0 ? LLONG_MAX : std::max(0ll, std::clamp(piece.last, 0ll, FAR_FRAME) * rate / RATE - skip);
        if (skip && !outline->seek(skip)) rest = 0;
        std::vector<float> block(8192);
        float low = 1e9, high = -1e9;
        while (!quit) {
            unsigned number;
            double a, b;
            {
                Guard g(lock);
                number = asked, a = want_from, b = want_to;
            }
            if (number != answered) {
                read_detail(number, a, b);
                tell(true);
            } else if (outline) {
                int n = outline->read(block.data(), int(std::min<long long>(block.size(), rest))), most = 0;
                rest -= n;
                short l[128], h[128];
                int count = 0;
                auto keep = [&] {
                    l[count] = to_short(low), h[count] = to_short(high);
                    most = std::max({most, -int(l[count]), int(h[count])});
                    count++, low = 1e9, high = -1e9;
                };
                auto store = [&] {
                    Guard g(lock);
                    lows.insert(lows.end(), l, l + count), highs.insert(highs.end(), h, h + count);
                    loudest = std::max(loudest, most), count = 0;
                };
                for (int i = 0; i < n;) {
                    int stop = int(std::min<long long>(n, i + edge - at));
                    at += stop - i;
                    for (; i < stop; i++) low = std::min(low, block[size_t(i)]), high = std::max(high, block[size_t(i)]);
                    if (at < edge) continue;
                    keep();
                    edge = (++bucket + 1) * STEP * rate / SLOW;
                    if (count == 128) store();
                }
                if (n < int(block.size())) {
                    if (high >= low) keep();
                    outline.reset();
                }
                store();
                if (!outline) {
                    Guard g(lock);
                    outlined = true;
                }
                tell(!outline);
            } else {
                WaitForSingleObject(wake, INFINITE);
            }
        }
    }
    void read_detail(unsigned number, double a, double b) {
        long long first = llround(a * RATE);
        double left = b * RATE - double(first);
        std::vector<short> found;
        auto file = Decoder::open_piece(path, 1, piece);
        if (file && file->seek(first)) {
            float in[4096];
            while (double(found.size()) < left && !quit) {
                int n = file->read(in, 4096);
                for (int i = 0; i < n; i++) found.push_back(to_short(in[i]));
                if (n < 4096) break;
            }
        }
        Guard g(lock);
        detail.swap(found);
        from = double(first) / RATE, to = b, answered = number;
    }
    bool has(double a, double b) const { return from <= a && b <= to; }
};

}  // namespace

struct Wave::Impl { Shape* s; };

Wave::Wave(void* window, const Str& path, const Piece& piece) : me(std::make_unique<Impl>()) {
    me->s = new Shape;
    me->s->window = static_cast<HWND>(window), me->s->path = path, me->s->piece = piece;
    me->s->launch();
}

Wave::~Wave() {
    me->s->finish(5000);
    me->s->release();
}

bool Wave::busy() const {
    Guard g(me->s->lock);
    return !me->s->outlined || me->s->asked != me->s->answered;
}

bool Wave::failed() const {
    Guard g(me->s->lock);
    return me->s->failed;
}

double Wave::seconds() const {
    Guard g(me->s->lock);
    return double(me->s->highs.size()) * Shape::STEP / Shape::SLOW;
}

int Wave::loudest() const {
    Guard g(me->s->lock);
    return me->s->loudest;
}

void Wave::ask(double start, double end) {
    {
        Guard g(me->s->lock);
        if (me->s->failed) return;
        me->s->asked++, me->s->want_from = std::clamp(start, 0., 1e9), me->s->want_to = std::min(end, 1e9);
    }
    SetEvent(me->s->wake);
}

bool Wave::has_detail(double start, double end) const {
    Guard g(me->s->lock);
    return me->s->has(start, end);
}

void Wave::columns(double start, double span, int count, short* low, short* high) const {
    const Shape& s = *me->s;
    Guard g(me->s->lock);
    bool exact = s.has(start, start + span);
    const std::vector<short>&lows = exact ? s.detail : s.lows, &highs = exact ? s.detail : s.highs;
    double rate = exact ? RATE : double(Shape::SLOW) / Shape::STEP, offset = exact ? s.from : 0;
    auto edge = [&](int i) { return static_cast<long long>(std::max(0., (start - offset + span * i / count) * rate)); };
    long long a = edge(0), size = static_cast<long long>(highs.size());
    for (int i = 0; i < count; i++) {
        long long b = edge(i + 1), stop = std::min(size, std::max(b, a + 1));
        low[i] = high[i] = 0;
        if (a < stop) {
            low[i] = *std::min_element(lows.begin() + a, lows.begin() + stop);
            high[i] = *std::max_element(highs.begin() + a, highs.begin() + stop);
        }
        a = b;
    }
}

// ---------------------------------------------------------------- spectrum

void spectrum(const float* samples, int count, float* heights) {
    static float wave[FFT_SIZE];  // one turn of a cosine
    static int edges[FFT_SIZE], edges_for = 0;
    if (!wave[0]) for (int i = 0; i < FFT_SIZE; i++) wave[i] = float(cos(2 * PI * i / FFT_SIZE));
    count = std::min(count, FFT_SIZE / 2 - 1);
    if (edges_for != count) {  // evenly spaced to the ear, each bar at least one bin wide
        edges_for = count, edges[0] = 1;
        for (int i = 1; i <= count; i++) edges[i] = std::max(edges[i - 1] + 1, int(lrint(pow(190, double(i) / count))));
    }
    float re[FFT_SIZE], im[FFT_SIZE] = {};
    for (int i = 0, j = 0; i < FFT_SIZE; i++) {
        re[j] = samples[i] * (.5f - .5f * wave[i]);
        int bit = FFT_SIZE / 2;
        for (; j & bit; bit >>= 1) j ^= bit;
        j |= bit;
    }
    for (int size = 2; size <= FFT_SIZE; size *= 2)
        for (int k = 0, step = FFT_SIZE / size; k < size / 2; k++) {
            float c = wave[k * step], s = -wave[(k * step + FFT_SIZE * 3 / 4) % FFT_SIZE];  // cos and -sin
            for (int i = k; i < FFT_SIZE; i += size) {
                int j = i + size / 2;
                float x = re[j] * c - im[j] * s, y = re[j] * s + im[j] * c;
                re[j] = re[i] - x, im[j] = im[i] - y, re[i] += x, im[i] += y;
            }
        }
    for (int i = 0; i < count; i++) {
        float most = 0;
        for (int k = edges[i]; k < std::min(edges[i + 1], FFT_SIZE / 2); k++) most = std::max(most, re[k] * re[k] + im[k] * im[k]);
        float loud = 20 * log10f(sqrtf(most) / (FFT_SIZE / 4) + 1e-9f);
        heights[i] = std::clamp((loud + 62 + float(i) * 19 / float(count)) / 62, 0.f, 1.f);  // music has less energy up high
    }
}
