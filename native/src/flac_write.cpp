// FLAC writer for Wasabi's own recordings. A recording must never be lost: the WAV is deleted last, and only after the
// finished FLAC gave back every sample. Memory is the same for any length.
#include <windows.h>
#include <wincrypt.h>
#include <fcntl.h>
#include <io.h>
#include <algorithm>
#include <cstring>
#include "audio_private.h"  // miniaudio's FLAC reader, which checks our work
#include "flac_write.h"

namespace {

constexpr int BLOCK = 4096, ORDERS = 8, PRECISION = 12, SPLITS = 6;  // PRECISION 12: decoders can predict in 32 bits
constexpr int HEAD = 42;                                             // "fLaC" and STREAMINFO

struct File {
    HANDLE h;
    File(const Str& path, DWORD access, DWORD share, DWORD how = OPEN_EXISTING)
        : h(CreateFileW(path.c_str(), access, share, nullptr, how, FILE_ATTRIBUTE_NORMAL, nullptr)) {}
    ~File() { close(); }
    explicit operator bool() const { return h != INVALID_HANDLE_VALUE; }
    bool close() {
        HANDLE was = h;
        h = INVALID_HANDLE_VALUE;
        return was == INVALID_HANDLE_VALUE || CloseHandle(was);
    }
    bool read(void* to, DWORD n) {  // all of it
        DWORD got = 0;
        SetLastError(0);
        return ReadFile(h, to, n, &got, nullptr) && got == n;
    }
    bool write(const void* from, DWORD n) {
        DWORD wrote = 0;
        SetLastError(0);
        if (WriteFile(h, from, n, &wrote, nullptr) && wrote == n) return true;
        if (!GetLastError()) SetLastError(ERROR_DISK_FULL);
        return false;
    }
    bool go(long long at) { return SetFilePointerEx(h, {.QuadPart = at}, nullptr, FILE_BEGIN); }
    long long size() {
        LARGE_INTEGER n;
        return GetFileSizeEx(h, &n) ? n.QuadPart : -1;
    }
};

struct Wav {
    int channels = 0, rate = 0;
    long long frames = 0;
    bool read_header(File& f) {  // true only if every field agrees with the file
        unsigned char d[44];
        long long size = f.size();
        if (size < 44 || size - 8 > 0xffffffffll || !f.go(0) || !f.read(d, 44)) return false;
        auto n = [&](int at, int bytes) {
            unsigned v = 0;
            while (bytes--) v = v << 8 | d[at + bytes];
            return v;
        };
        channels = int(n(22, 2)), rate = int(n(24, 4));
        unsigned data = n(40, 4), align = unsigned(channels) * 2;
        if (memcmp(d, "RIFF", 4) || memcmp(d + 8, "WAVEfmt ", 8) || memcmp(d + 36, "data", 4) || n(4, 4) != size - 8 ||
            n(16, 4) != 16 || n(20, 2) != 1 || (channels != 1 && channels != 2) || (rate != 44100 && rate != 48000) ||
            n(28, 4) != unsigned(rate) * align || n(32, 2) != align || n(34, 2) != 16 || data != size - 44 || data % align)
            return false;
        frames = data / align;
        return true;
    }
};

struct Md5 {  // of the samples as they are in the WAV
    HCRYPTPROV provider = 0;
    HCRYPTHASH hash = 0;
    bool ok = CryptAcquireContextW(&provider, nullptr, nullptr, PROV_RSA_FULL, CRYPT_VERIFYCONTEXT) &&
              CryptCreateHash(provider, CALG_MD5, 0, 0, &hash);
    ~Md5() {
        if (hash) CryptDestroyHash(hash);
        if (provider) CryptReleaseContext(provider, 0);
    }
    void add(const void* data, DWORD n) { ok = ok && CryptHashData(hash, static_cast<const BYTE*>(data), n, 0); }
    bool get(unsigned char* out) {
        DWORD n = 16;
        return ok && CryptGetHashParam(hash, HP_HASHVAL, out, &n, 0);
    }
};

struct Bits {  // most significant bit first
    std::vector<unsigned char> out;
    uint64_t held = 0;
    int count = 0;
    void put(uint32_t value, int bits) {  // the low bits of value, at most 32
        held = held << bits | (value & ((1ull << bits) - 1));
        for (count += bits; count >= 8; count -= 8) out.push_back(static_cast<unsigned char>(held >> (count - 8)));
    }
    void flush() { if (count) put(0, 8 - count); }
    unsigned crc(unsigned polynomial, int width) const {
        unsigned c = 0;
        for (unsigned char b : out) {
            c ^= unsigned(b) << (width - 8);
            for (int i = 0; i < 8; i++) c = c << 1 ^ (c >> (width - 1) & 1 ? polynomial : 0);
        }
        return c & ((1u << width) - 1);
    }
};

inline uint32_t folded(int v) { return uint32_t(v) << 1 ^ uint32_t(v >> 31); }  // 0 -1 1 -2 2 -> 0 1 2 3 4

struct Rice {  // how a residual is cut into parts, each with its own parameter
    int split = 0, wide = 0;  // 2^split parts; wide: parameters of 5 bits, not 4
    unsigned char k[1 << SPLITS];
    // residual[order..n). Returns the bits it needs, or a little more, never less
    uint64_t plan(const int* residual, int n, int order) {
        int finest = 0;
        while (finest < SPLITS && !(n % (2 << finest)) && (n >> (finest + 1)) > order) finest++;
        uint64_t sums[1 << SPLITS] = {}, best = ~0ull;
        for (int i = order; i < n; i++) sums[i / (n >> finest)] += folded(residual[i]);
        for (int s = finest; s >= 0; s--) {
            unsigned char ks[1 << SPLITS];
            uint64_t total = 6;
            int most = 0;
            for (int part = 0; part < 1 << s; part++) {
                uint64_t count = uint64_t((n >> s) - (part ? 0 : order)), least = ~0ull;
                for (int p = 0; p <= 30; p++) {
                    uint64_t cost = count * (p + 1) + (sums[part] >> p);
                    if (cost < least) least = cost, ks[part] = static_cast<unsigned char>(p);
                }
                total += least;
                most = std::max(most, int(ks[part]));
            }
            total += uint64_t(1 << s) * (most > 14 ? 5 : 4);
            if (total < best) best = total, split = s, wide = most > 14, memcpy(k, ks, size_t(1) << s);
            for (int part = 0; part < 1 << s >> 1; part++) sums[part] = sums[2 * part] + sums[2 * part + 1];
        }
        return best;
    }
    void write(Bits& b, const int* residual, int n, int order) const {
        b.put(unsigned(wide), 2), b.put(unsigned(split), 4);
        for (int part = 0, i = order; part < 1 << split; part++) {
            int p = k[part], end = (part + 1) * (n >> split);
            b.put(unsigned(p), wide ? 5 : 4);
            for (; i < end; i++) {
                uint32_t u = folded(residual[i]), q = u >> p;
                for (; q >= 32; q -= 32) b.put(0, 32);
                b.put(0, int(q)), b.put(1, 1), b.put(u, p);
            }
        }
    }
};

// One channel of one block: the smallest of constant, verbatim, fixed predictors and LPC.
struct Sub {
    const int* x = nullptr;
    int n = 0, wide = 0;  // bits per sample: 16, or 17 for the side channel
    int type = 1, order = 0, shift = 0, coef[ORDERS] = {};
    uint64_t bits = 0;  // without the 8 of its header
    Rice rice;
    std::vector<int> residual = std::vector<int>(BLOCK), trial = std::vector<int>(BLOCK);

    void keep(int new_type, int new_order, uint64_t cost, const Rice& r) {
        bits = cost, type = new_type, order = new_order, rice = r;
        residual.swap(trial);
    }
    void choose(const int* samples, int count, int width) {
        x = samples, n = count, wide = width;
        int i = 1;
        while (i < n && x[i] == x[0]) i++;
        if (i == n) { type = 0, bits = uint64_t(wide); return; }
        type = 1, bits = uint64_t(n) * wide;
        for (int o = 0; o <= 4 && o < n; o++) {
            for (i = o; i < n; i++)
                trial[i] = o == 0 ? x[i] : o == 1 ? x[i] - x[i - 1] : o == 2 ? x[i] - 2 * x[i - 1] + x[i - 2] :
                           o == 3 ? x[i] - 3 * x[i - 1] + 3 * x[i - 2] - x[i - 3] :
                                    x[i] - 4 * x[i - 1] + 6 * x[i - 2] - 4 * x[i - 3] + x[i - 4];
            Rice r;
            uint64_t cost = uint64_t(o) * wide + r.plan(trial.data(), n, o);
            if (cost < bits) keep(8 + o, o, cost, r);
        }
        if (n > 32) predict();
    }
    void predict() {
        double w[BLOCK], sums[ORDERS + 1] = {}, a[ORDERS] = {}, chosen[ORDERS] = {};
        for (int i = 0; i < n; i++) {
            double t = (2. * i - (n - 1)) / (n + 1);
            w[i] = x[i] * (1 - t * t);  // a Welch window
        }
        for (int lag = 0; lag <= ORDERS; lag++)
            for (int i = lag; i < n; i++) sums[lag] += w[i] * w[i - lag];
        double error = sums[0], least = 0;
        int best = 0;
        for (int i = 0; i < ORDERS && error > 0; i++) {  // Levinson-Durbin
            double r = sums[i + 1];
            for (int j = 0; j < i; j++) r -= a[j] * sums[i - j];
            r /= error;
            double before[ORDERS];
            memcpy(before, a, sizeof a);
            for (int j = 0; j < i; j++) a[j] = before[j] - r * before[i - 1 - j];
            a[i] = r;
            error *= 1 - r * r;
            double guess = (i + 1) * (wide + PRECISION) + (error > n ? 0.5 * log2(error / n) * (n - i - 1) : 0);
            if (!best || guess < least) least = guess, best = i + 1, memcpy(chosen, a, sizeof a);
        }
        double most = 0;
        for (int i = 0; i < best; i++) most = std::max(most, fabs(chosen[i]));
        if (!(most > 0)) return;
        int exponent;
        frexp(most, &exponent);
        int s = std::min(15, PRECISION - 1 - exponent), q[ORDERS];
        if (s < 0) return;
        double carry = 0;
        for (int i = 0; i < best; i++) {
            carry += chosen[i] * (1 << s);
            q[i] = int(std::clamp(lrint(carry), -(1l << (PRECISION - 1)), (1l << (PRECISION - 1)) - 1));
            carry -= q[i];
        }
        for (int i = best; i < n; i++) {
            int64_t guess = 0;
            for (int j = 0; j < best; j++) guess += int64_t(q[j]) * x[i - 1 - j];
            int64_t left = x[i] - (guess >> s);
            if (left < -(1 << 29) || left >= 1 << 29) return;
            trial[i] = int(left);
        }
        Rice r;
        uint64_t cost = uint64_t(best) * (wide + PRECISION) + 9 + r.plan(trial.data(), n, best);
        if (cost < bits) keep(31 + best, best, cost, r), shift = s, memcpy(coef, q, sizeof q);
    }
    void write(Bits& b) const {
        b.put(unsigned(type) << 1, 8);
        if (type == 0) return b.put(uint32_t(x[0]), wide);
        for (int i = 0; i < (type == 1 ? n : order); i++) b.put(uint32_t(x[i]), wide);
        if (type == 1) return;
        if (type >= 32) {
            b.put(PRECISION - 1, 4), b.put(unsigned(shift), 5);
            for (int i = 0; i < order; i++) b.put(uint32_t(coef[i]), PRECISION);
        }
        rice.write(b, residual.data(), n, order);
    }
};

struct Encoder {
    int raw[4][BLOCK];  // left, right, mid, side
    Sub sub[4];
    Bits b;

    void frame(const short* pcm, int n, int channels, int rate, uint32_t number) {
        for (int i = 0; i < n; i++) {
            raw[0][i] = pcm[i * channels];
            if (channels == 1) continue;
            raw[1][i] = pcm[i * 2 + 1];
            raw[2][i] = (raw[0][i] + raw[1][i]) >> 1;
            raw[3][i] = raw[0][i] - raw[1][i];
        }
        int how = 0, first = 0, second = 1;  // mono
        sub[0].choose(raw[0], n, 16);
        if (channels == 2) {
            for (int c = 1; c < 4; c++) sub[c].choose(raw[c], n, c == 3 ? 17 : 16);
            const int pairs[4][3] = {{1, 0, 1}, {8, 0, 3}, {9, 3, 1}, {10, 2, 3}};  // independent, left/side, side/right, mid/side
            uint64_t least = ~0ull;
            for (auto& p : pairs) {
                uint64_t cost = sub[p[1]].bits + sub[p[2]].bits;
                if (cost < least) least = cost, how = p[0], first = p[1], second = p[2];
            }
        }
        b.out.clear();
        b.put(0xfff8, 16);
        b.put(n == BLOCK ? 12 : 7, 4), b.put(rate == 44100 ? 9 : 10, 4);
        b.put(unsigned(how), 4), b.put(4 << 1, 4);  // 16 bits
        if (number < 0x80) b.put(number, 8);  // the frame number, written as UTF-8 is
        else {
            int more = 1;
            while (number >> (5 * more + 6)) more++;
            b.put((0xff00u >> (more + 1)) | number >> (6 * more), 8);
            while (more--) b.put(0x80 | (number >> (6 * more) & 0x3f), 8);
        }
        if (n != BLOCK) b.put(unsigned(n - 1), 16);
        b.put(b.crc(0x07, 8), 8);
        sub[first].write(b);
        if (channels == 2) sub[second].write(b);
        b.flush();
        b.put(b.crc(0x8005, 16), 16);
    }
};

void head(unsigned char* to, const Wav& wav, unsigned smallest, unsigned largest, const unsigned char* md5) {
    Bits b;
    b.put(0x664c6143, 32);  // fLaC
    b.put(0x80, 8), b.put(34, 24);  // STREAMINFO, the only block
    b.put(BLOCK, 16), b.put(BLOCK, 16), b.put(smallest, 24), b.put(largest, 24);
    b.put(unsigned(wav.rate), 20), b.put(unsigned(wav.channels - 1), 3), b.put(15, 5);
    b.put(uint32_t(wav.frames >> 32), 4), b.put(uint32_t(wav.frames), 32);
    for (int i = 0; i < 16; i++) b.put(md5[i], 8);
    memcpy(to, b.out.data(), HEAD);
}

// Writes the FLAC and returns its size and header; -1 on failure, with GetLastError set
long long encode(File& in, const Wav& wav, File& out, unsigned char* top, unsigned char* md5, const volatile bool* quit) {
    auto e = std::make_unique<Encoder>();
    std::vector<short> pcm(size_t(BLOCK) * wav.channels);
    Md5 sum;
    memset(top, 0, HEAD);
    if (!in.go(44) || !out.write(top, HEAD)) return -1;
    unsigned smallest = 0xffffff, largest = 0;
    long long size = HEAD;
    uint32_t number = 0;
    for (long long left = wav.frames; left > 0; left -= BLOCK, number++) {
        if (quit && *quit) return SetLastError(ERROR_CANCELLED), -1;
        int n = int(std::min<long long>(BLOCK, left));
        DWORD bytes = DWORD(n * wav.channels * 2);
        if (!in.read(pcm.data(), bytes)) return -1;
        sum.add(pcm.data(), bytes);
        e->frame(pcm.data(), n, wav.channels, wav.rate, number);
        unsigned made = unsigned(e->b.out.size());
        if (!out.write(e->b.out.data(), made)) return -1;
        smallest = std::min(smallest, made), largest = std::max(largest, made);
        size += made;
    }
    if (!sum.get(md5)) return -1;
    head(top, wav, wav.frames ? smallest : 0, largest, md5);
    if (!out.go(0) || !out.write(top, HEAD) || !FlushFileBuffers(out.h)) return -1;
    return size;
}

// Opened so that nobody can write to it, though it can still be read and renamed
FILE* open_unwritable(const Str& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    int number = _open_osfhandle(reinterpret_cast<intptr_t>(h), _O_RDONLY | _O_BINARY);
    if (number < 0) return CloseHandle(h), nullptr;
    FILE* f = _fdopen(number, "rb");
    if (!f) _close(number);
    return f;
}

// The finished file, read back from the start: its header, then every sample and the length against the WAV
bool same_sound(FILE* f, File& in, const Wav& wav, const unsigned char* top, const volatile bool* quit) {
    unsigned char written[HEAD];
    int rate = 0, channels = 0;
    long long length = 0;
    bool ok = fread(written, 1, HEAD, f) == HEAD && !memcmp(written, top, HEAD) && !fseek(f, 0, SEEK_SET);
    void* flac = ok ? flac_open(f, &rate, &channels, &length) : nullptr;
    ok = flac && rate == wav.rate && channels == wav.channels && length == (wav.frames ? wav.frames : -1) && in.go(44);
    std::vector<short> pcm(size_t(BLOCK) * wav.channels);
    std::vector<float> got(pcm.size());
    for (long long left = wav.frames; ok && left > 0; left -= BLOCK) {
        int n = int(std::min<long long>(BLOCK, left)), values = n * wav.channels;
        ok = !(quit && *quit) && in.read(pcm.data(), DWORD(values) * 2) && flac_read(flac, got.data(), n) == n;
        for (int i = 0; ok && i < values; i++) ok = got[i] * 32768 == pcm[i];
    }
    ok = ok && !flac_read(flac, got.data(), 1);
    if (flac) flac_close(flac);
    return ok;
}

// Is this still the sound that was put into the FLAC?
bool unchanged(File& in, const Wav& was, const unsigned char* md5, const volatile bool* quit) {
    Wav now;
    if (!now.read_header(in) || now.channels != was.channels || now.rate != was.rate || now.frames != was.frames) return false;
    Md5 sum;
    std::vector<char> data(size_t(1) << 16);
    for (long long left = now.frames * now.channels * 2; left > 0; left -= static_cast<long long>(data.size())) {
        DWORD n = DWORD(std::min<long long>(left, static_cast<long long>(data.size())));
        if ((quit && *quit) || !in.read(data.data(), n)) return false;
        sum.add(data.data(), n);
    }
    unsigned char got[16];
    return sum.get(got) && !memcmp(got, md5, 16);
}

// Which file a handle is open on, whatever it is called by now
bool which(HANDLE h, BY_HANDLE_FILE_INFORMATION& out) { return GetFileInformationByHandle(h, &out); }
bool same_file(const BY_HANDLE_FILE_INFORMATION& a, const BY_HANDLE_FILE_INFORMATION& b) {
    return a.dwVolumeSerialNumber == b.dwVolumeSerialNumber && a.nFileIndexHigh == b.nFileIndexHigh && a.nFileIndexLow == b.nFileIndexLow;
}

Str system_text(DWORD error) {
    wchar_t text[256];
    DWORD n = FormatMessageW(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, error, 0, text, 256, nullptr);
    while (n && wcschr(L"\r\n. ", text[n - 1])) n--;
    return n ? Str(text, n) : L"error " + std::to_wstring(error);
}

}  // namespace

Str flac_from_wav(const Str& path, Str& error, const volatile bool* quit) {
    error.clear();
    auto failed = [&](const Str& why) { return error = why, Str(); };
    auto stopped = [&] { return quit && *quit; };
    File in(path, GENERIC_READ, FILE_SHARE_READ);  // nobody writes, renames or deletes it while it is being read
    if (!in) return failed(system_text(GetLastError()));
    Wav wav;
    if (!wav.read_header(in)) return failed(L"not a whole WAV recording");

    size_t name = path.find_last_of(L"\\/"), dot = path.rfind(L'.');
    if (dot == Str::npos || (name != Str::npos && dot <= name + 1)) dot = path.size();
    Str stem = path.substr(0, dot);

    struct Part {  // removed again unless it got its final name; only ever one made here
        Str path;
        ~Part() { if (!path.empty()) DeleteFileW(path.c_str()); }
    } part;
    Str wanted = stem + L"." + std::to_wstring(GetCurrentThreadId()) + L".part";
    File out(wanted, GENERIC_WRITE, 0, CREATE_NEW);
    if (!out) return failed(system_text(GetLastError()));
    part.path = wanted;
    unsigned char top[HEAD], md5[16];
    long long size = encode(in, wav, out, top, md5, quit);
    DWORD why = GetLastError();
    bool closed = out.close();
    if (stopped()) return failed(L"stopped");
    if (size < 0) return failed(system_text(why));
    if (!closed) return failed(system_text(GetLastError()));
    // Nobody can write to it from the comparison on: what was compared is what stays
    std::unique_ptr<FILE, int (*)(FILE*)> proven(open_unwritable(part.path), fclose);
    if (!proven || !same_sound(proven.get(), in, wav, top, quit))
        return failed(stopped() ? L"stopped" : L"the FLAC did not come out the same");

    Str target;
    for (int number = 1; target.empty(); number++) {
        Str next = stem + (number > 1 ? L" " + std::to_wstring(number) : L"") + L".flac";
        if (MoveFileExW(part.path.c_str(), next.c_str(), MOVEFILE_WRITE_THROUGH)) target = next;  // never overwrites
        else if (why = GetLastError(); number > 999 || (why != ERROR_ALREADY_EXISTS && why != ERROR_FILE_EXISTS))
            return failed(system_text(why));
    }
    part.path.clear();

    // The comparing handle lets the file be renamed, so also deleted. This one does not, and holds it until the WAV is gone.
    File kept(target, GENERIC_READ, FILE_SHARE_READ);
    for (int tries = 0; !kept && GetLastError() == ERROR_SHARING_VIOLATION && tries < 20; tries++) {  // a virus scanner looks
        Sleep(100);
        kept.h = CreateFileW(target.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    }
    BY_HANDLE_FILE_INFORMATION compared, named, source, now;
    if (!kept || !which(reinterpret_cast<HANDLE>(_get_osfhandle(_fileno(proven.get()))), compared) || !which(kept.h, named) ||
        !same_file(compared, named))
        return failed(L"another program got at the new FLAC, so the WAV was kept");

    if (!which(in.h, source)) return target;
    in.close();
    // Deleted through the handle that has just read it again, so it is this very content that goes
    File old(path, GENERIC_READ | DELETE, FILE_SHARE_READ);
    if (!old) return target;  // in use: the WAV stays
    if (!which(old.h, now) || !same_file(source, now) || !unchanged(old, wav, md5, quit))
        return stopped() ? target : failed(L"the WAV changed meanwhile, so it was kept beside the FLAC");
    FILE_DISPOSITION_INFO gone{TRUE};
    SetFileInformationByHandle(old.h, FileDispositionInfo, &gone, sizeof gone);  // read-only: it stays
    return target;
}
