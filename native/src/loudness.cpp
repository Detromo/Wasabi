// Loudness by ITU-R BS.1770-4: K weighting, blocks of 400 ms every 100 ms, gates at -70 LUFS and 10 LU below the mean.
#include "loudness.h"
#include "audio.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <map>

#ifndef LOUDNESS_BLOCK  // the test stands in these places
#define LOUDNESS_BLOCK()    // the scan has read a block
#define LOUDNESS_LOADING()  // the store is about to be read
#define LOUDNESS_LOADED(ok)  // it has been tried once
#define LOUDNESS_SAVING()   // save() is about to wait for the other writers
#define LOUDNESS_START_FAILS() false  // the scan's thread cannot start
#endif

// ---------------------------------------------------------------- measuring

// BS.1770 prints coefficients for 48 kHz only. They are the bilinear transform, with the frequency prewarped, of a high
// shelf and a high pass whose frequency, Q and gain are below; the same formulas give the filters at any rate.
void k_weighting(double rate, Biquad& shelf, Biquad& high_pass) {
    const double pi = 3.14159265358979323846;
    double k = tan(pi * 1681.974450955533 / rate), q = .7071752369554196;
    const double high = pow(10, 3.999843853973347 / 20), band = pow(high, .4996667741545416);
    double a0 = 1 + k / q + k * k;
    shelf = {(high + band * k / q + k * k) / a0, 2 * (k * k - high) / a0, (high - band * k / q + k * k) / a0,
             2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};
    k = tan(pi * 38.13547087602444 / rate), q = .5003270373238773;
    a0 = 1 + k / q + k * k;
    high_pass = {1, -2, 1, 2 * (k * k - 1) / a0, (1 - k / q + k * k) / a0};  // as printed: the top is not divided
}

namespace {

// The histogram of an album: 0.1 LU steps from the absolute gate, -70, to +30. A block counts as the nearest step,
// so the mean is within 0.05 LU, and a block within 0.1 LU of the upper gate can fall on the other side of it.
constexpr int BINS = 1000;

double level(double power) { return -.691 + 10 * log10(power); }
double power_of(double lufs) { return pow(10, (lufs + .691) / 10); }

// The mean over both gates of (power, how many) pairs; 0: nothing is above the first gate
template <class F> double gated(F&& each) {
    const double least = power_of(-70);
    double sum = 0, count = 0, above = least;
    for (int pass = 0; pass < 2; pass++) {
        sum = count = 0;
        each([&](double power, double n) {
            if (power > above) sum += power * n, count += n;
        });
        if (!count) return 0;
        above = std::max(least, sum / count / 10);  // -10 LU
    }
    return sum / count;
}

// Text: the first step, ':', then a count for it and each one after it, 5 bits a character; 'P' and up: more follows
std::string pack(const std::vector<unsigned long long>& bins) {
    int first = 0, last = BINS - 1;
    while (first < BINS && !bins[size_t(first)]) first++;
    if (first == BINS) return "";
    while (!bins[size_t(last)]) last--;
    std::string out = std::to_string(first) + ":";
    for (int i = first; i <= last; i++) {
        unsigned long long n = bins[size_t(i)];
        for (; n >= 32; n >>= 5) out += char('P' + (n & 31));
        out += char('0' + n);
    }
    return out;
}

bool unpack(const std::string& text, std::vector<unsigned long long>& bins) {  // adds; false: not a histogram
    if (text.empty()) return true;
    char* end;
    long at = strtol(text.c_str(), &end, 10);
    if (end == text.c_str() || *end != ':' || at < 0) return false;
    unsigned long long n = 0;
    int shift = 0;
    for (size_t i = size_t(end - text.c_str()) + 1; i < text.size(); i++) {
        const unsigned char c = static_cast<unsigned char>(text[i]);
        if (c < '0' || c >= 'P' + 32 || shift > 25 || at >= BINS) return false;
        n |= static_cast<unsigned long long>((c - '0') & 31) << shift;
        if (c >= 'P') { shift += 5; continue; }
        bins[size_t(at++)] += n;
        n = 0, shift = 0;
    }
    return !shift;
}

}  // namespace

Meter::Meter() { k_weighting(RATE, filter[0], filter[1]); }

void Meter::add(const float* stereo, int frames) {
    for (int i = 0; i < frames; i++) {
        for (int side = 0; side < 2; side++) {
            float sample = stereo[i * 2 + side];
            if (!std::isfinite(sample)) sample = 0;
            peak = std::max(peak, std::abs(sample));
            double x = sample;
            for (int f = 0; f < 2; f++) {
                const Biquad& b = filter[f];
                double* s = state[side] + f * 2;
                const double y = b.b0 * x + s[0];
                s[0] = b.b1 * x - b.a1 * y + s[1];
                s[1] = b.b2 * x - b.a2 * y;
                x = y;
            }
            sum += x * x;
        }
        if (++filled < STEP) continue;
        step[steps++ & 3] = sum;
        if (steps >= 4) blocks.push_back((step[0] + step[1] + step[2] + step[3]) / (4 * STEP));
        sum = 0, filled = 0;
        for (auto& side : state)  // after silence the numbers get so small that the processor crawls
            for (double& s : side)
                if (std::abs(s) < 1e-30) s = 0;
    }
}

Loudness Meter::result() const {
    Loudness out;
    out.peak = peak;
    std::vector<unsigned long long> bins(BINS);
    for (double power : blocks)
        if (power > power_of(-70)) bins[size_t(std::clamp((level(power) + 70) * 10 + .5, 0., BINS - 1.))]++;
    out.blocks = pack(bins);
    const double mean = gated([&](auto&& use) {
        for (double power : blocks) use(power, 1.);
    });
    if (mean > 0) out.lufs = float(level(mean));
    return out;
}

Loudness together(const std::vector<Loudness>& parts) {
    Loudness out;
    std::vector<unsigned long long> bins(BINS);
    for (const Loudness& one : parts) {
        out.peak = std::max(out.peak, one.peak);
        unpack(one.blocks, bins);
    }
    out.blocks = pack(bins);
    const double mean = gated([&](auto&& use) {
        for (int i = 0; i < BINS; i++)
            if (bins[size_t(i)]) use(power_of(-70 + i / 10.), double(bins[size_t(i)]));
    });
    if (mean > 0) out.lufs = float(level(mean));
    return out;
}

static bool same_text(const wchar_t* a, size_t a_size, const wchar_t* b, size_t b_size) {  // ignores case
    return a_size == b_size && CompareStringOrdinal(a, int(a_size), b, int(b_size), TRUE) == CSTR_EQUAL;
}

bool same_album(const Track& a, const Track& b) {
    const Str &x = a.audio(), &y = b.audio();
    const size_t i = x.find_last_of(L"\\/") + 1, j = y.find_last_of(L"\\/") + 1;
    return !a.tags.album.empty() && same_text(a.tags.album.data(), a.tags.album.size(), b.tags.album.data(), b.tags.album.size()) &&
           same_text(x.data(), i, y.data(), j);
}

bool stamp_of(const Str& file, Stamp& out) {
    WIN32_FILE_ATTRIBUTE_DATA about;
    if (!GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &about) || about.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) return false;
    out.size = static_cast<long long>(about.nFileSizeHigh) << 32 | about.nFileSizeLow;
    out.modified = static_cast<long long>(about.ftLastWriteTime.dwHighDateTime) << 32 | about.ftLastWriteTime.dwLowDateTime;
    return true;
}

// ---------------------------------------------------------------- the store

// One line a track, tabs between: path, from, to, size, date, LUFS or -, peak, blocks or -, check of all before it.
// Windows allows no tab or line break in a path.
namespace {

size_t MOST_ENTRIES = 50000, MOST_BYTES = 64 << 20;  // beyond either, the oldest go
DWORD WRITER_WAIT = 3000;                            // ms for another writer to finish
constexpr int READ_TRIES = 15;                       // 100 ms apart
constexpr size_t MOST_LINE = 128 << 10;

struct Entry {
    Stamp stamp;
    Loudness value;
};

struct Lock {
    SRWLOCK& lock;
    explicit Lock(SRWLOCK& l) : lock(l) { AcquireSRWLockExclusive(&l); }
    ~Lock() { ReleaseSRWLockExclusive(&lock); }
};

Str lower(const Str& text) {
    Str out = text;
    const int size = int(text.size());
    if (size && !LCMapStringEx(LOCALE_NAME_INVARIANT, LCMAP_LOWERCASE, text.data(), size, out.data(), size, nullptr, nullptr, 0)) return text;
    return out;
}

unsigned long long hash(const char* data, size_t size) {  // FNV-1a
    unsigned long long h = 14695981039346656037ull;
    for (size_t i = 0; i < size; i++) h = (h ^ static_cast<unsigned char>(data[i])) * 1099511628211ull;
    return h;
}

std::string utf8(const Str& text) {  // empty: not good Unicode, so it could not be read back as the same name
    const int size = int(text.size());
    const int need = size ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, nullptr, 0, nullptr, nullptr) : 0;
    std::string out(size_t(std::max(need, 0)), 0);
    if (need > 0) WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, text.data(), size, out.data(), need, nullptr, nullptr);
    return out;
}

// What a track is called here: its path without case, and the piece
Str key_of(const Str& path, long long from, long long to) { return lower(path) + L"\t" + std::to_wstring(from) + L"\t" + std::to_wstring(to); }

// Entries in the order in which they were measured. Of the name only a number is kept, to save memory; find() compares
// the name in the line itself.
struct Table {
    std::vector<std::pair<unsigned long long, std::string>> lines;  // number of the name, whole line; empty: replaced
    std::map<unsigned long long, size_t> at;

    static unsigned long long number(const Str& key) { return hash(reinterpret_cast<const char*>(key.data()), key.size() * 2); }
    void put(unsigned long long name, std::string line) {
        auto found = at.find(name);
        if (found != at.end()) std::string().swap(lines[found->second].second);
        at[name] = lines.size();
        lines.push_back({name, std::move(line)});
    }
    void add(const Table& newer) {
        for (const auto& one : newer.lines)
            if (!one.second.empty()) put(one.first, one.second);
    }
};

// The fields of a good line; false: damaged
bool parse(const std::string& line, Str& key, Entry& out) {
    std::string field[9];
    size_t from = 0;
    for (int i = 0; i < 9; i++) {
        const size_t tab = line.find('\t', from);
        if ((tab == std::string::npos) != (i == 8)) return false;
        field[i] = line.substr(from, tab - from);
        from = tab + 1;
    }
    char sum[20];
    snprintf(sum, sizeof sum, "%016llx", hash(line.data(), line.size() - field[8].size()));
    if (field[8] != sum) return false;
    double number[6];
    for (int i = 0; i < 6; i++) {
        const std::string& f = field[i + 1];
        char* end;
        if (i == 4 && f == "-") { number[i] = NAN; continue; }
        if (i == 2) out.stamp.size = strtoll(f.c_str(), &end, 10);
        else if (i == 3) out.stamp.modified = strtoll(f.c_str(), &end, 10);
        else number[i] = strtod(f.c_str(), &end);
        if (end == f.c_str() || *end || (i != 2 && i != 3 && !std::isfinite(number[i]))) return false;
    }
    if (!(number[0] >= 0 && number[0] < 1e9 && number[1] >= -1 && number[1] < 1e9)) return false;
    if (!(std::isnan(number[4]) || (number[4] >= -71 && number[4] <= 100)) || !(number[5] >= 0 && number[5] <= 1e6)) return false;
    out.value.lufs = float(number[4]), out.value.peak = float(number[5]);
    out.value.blocks = field[7] == "-" ? "" : field[7];
    std::vector<unsigned long long> bins(BINS);
    if (!unpack(out.value.blocks, bins)) return false;
    const int size = int(field[0].size());
    const int need = size ? MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, field[0].data(), size, nullptr, 0) : 0;
    if (need <= 0) return false;
    Str path(size_t(need), 0);
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, field[0].data(), size, path.data(), need);
    key = key_of(path, static_cast<long long>(number[0]), static_cast<long long>(number[1]));
    return true;
}

// false: it is there but cannot be read now, so it must not be written over
bool read_table(const Str& file, Table& table) {
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND;
    std::string data;
    char block[1 << 16];
    DWORD got = 0;
    bool ok = true;
    LARGE_INTEGER size;
    if (GetFileSizeEx(h, &size)) data.reserve(size_t(std::min<long long>(size.QuadPart, MOST_BYTES)));  // one piece, given back
    while (data.size() < MOST_BYTES && (ok = ReadFile(h, block, sizeof block, &got, nullptr)) && got) data.append(block, got);
    CloseHandle(h);
    if (!ok) return false;
    for (size_t from = 0, end; (end = data.find('\n', from)) != std::string::npos; from = end + 1) {
        if (end - from > MOST_LINE) continue;
        std::string line = data.substr(from, end - from);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        Str key;
        Entry entry;
        if (parse(line, key, entry)) line.shrink_to_fit(), table.put(Table::number(key), std::move(line));
    }
    return true;
}

bool write_table(const Str& file, const Table& table) {  // all or nothing
    size_t count = 0, bytes = 0, first = table.lines.size();
    while (first) {
        const std::string& line = table.lines[first - 1].second;
        if (!line.empty() && (++count > MOST_ENTRIES || (bytes += line.size() + 1) > MOST_BYTES)) break;
        first--;
    }
    std::string out;
    for (size_t i = first; i < table.lines.size(); i++)
        if (!table.lines[i].second.empty()) out += table.lines[i].second, out += '\n';
    const Str temp = file + L".tmp";
    HANDLE h = CreateFileW(temp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    bool good = WriteFile(h, out.data(), DWORD(out.size()), &done, nullptr) && done == out.size() && FlushFileBuffers(h);
    CloseHandle(h);
    if (good) {
        for (int tries = 0; tries < 20; tries++, Sleep(25))  // a virus scanner can hold the old one for a moment
            if (MoveFileExW(temp.c_str(), file.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    }
    DeleteFileW(temp.c_str());
    return false;
}

}  // namespace

struct LoudnessStore::Impl {
    const Str file;
    const HWND window;
    SRWLOCK lock = SRWLOCK_INIT;    // what follows; never held while a file is read or written
    SRWLOCK saving = SRWLOCK_INIT;  // one save() at a time
    Table table;                    // all that is known
    Table sending, added;           // put and not on the disk: being saved now; put since
    bool loaded = false, loading = false;
    HANDLE idle = CreateEventW(nullptr, TRUE, TRUE, nullptr);   // set while no read is under way
    HANDLE gone = CreateEventW(nullptr, TRUE, FALSE, nullptr);  // set when the last store is destroyed

    Impl(const Str& f, void* w) : file(f), window(HWND(w)) {}
    ~Impl() { CloseHandle(idle), CloseHandle(gone); }

    void load() {  // on a thread of its own
        LOUDNESS_LOADING();
        Table disk;
        bool ok = false;
        for (int tries = 1;; tries++) {  // another program, such as a virus scanner, can hold the file for a moment
            ok = read_table(file, disk);
            LOUDNESS_LOADED(ok);
            if (ok || tries == READ_TRIES || WaitForSingleObject(gone, 100) == WAIT_OBJECT_0) break;
        }
        {
            Lock guard(lock);
            if (ok && !loaded) {  // else a save has read it meanwhile
                disk.add(sending), disk.add(added);
                std::swap(table, disk);
                loaded = true;
            }
            loading = false;
            SetEvent(idle);
        }
        if (window) PostMessageW(window, WM_LOUDNESS, LOUDNESS_READ, 0);
    }
};

// Runs what() on a new thread that keeps a share of its object, so that the owner never has to wait for it
template <class T, void (T::*what)()> static HANDLE launch(const std::shared_ptr<T>& object) {
    auto* mine = new std::shared_ptr<T>(object);
    HANDLE thread = CreateThread(nullptr, 1 << 19, [](void* p) -> DWORD {
        auto* own = static_cast<std::shared_ptr<T>*>(p);
        ((**own).*what)();
        delete own;
        return 0;
    }, mine, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (!thread) delete mine;
    return thread;
}

LoudnessStore::LoudnessStore(const Str& file, void* window) : me(std::make_shared<Impl>(file, window)) {
    alive = std::shared_ptr<void>(nullptr, [impl = me](void*) { SetEvent(impl->gone); });
    read();
}

void LoudnessStore::read() {
    {
        Lock guard(me->lock);
        if (me->loaded || me->loading) return;
        me->loading = true;
        ResetEvent(me->idle);
    }
    HANDLE thread = launch<Impl, &Impl::load>(me);
    if (thread) CloseHandle(thread);
    else {
        Lock guard(me->lock);
        me->loading = false;
        SetEvent(me->idle);
    }
}

bool LoudnessStore::wait(unsigned ms) const { return WaitForSingleObject(me->idle, ms) == WAIT_OBJECT_0; }

bool LoudnessStore::find(const Track& track, Loudness& out) const {
    Stamp now;
    if (!stamp_of(track.audio(), now)) return false;
    const Str wanted = key_of(track.path, track.from, track.to);
    std::string line;
    {
        Lock lock(me->lock);
        auto found = me->table.at.find(Table::number(wanted));
        if (found == me->table.at.end()) return false;
        line = me->table.lines[found->second].second;
    }
    Str key;
    Entry entry;
    if (!parse(line, key, entry) || key != wanted) return false;
    if (entry.stamp.size != now.size || entry.stamp.modified != now.modified) return false;
    out = std::move(entry.value);
    return true;
}

bool LoudnessStore::put(const Track& track, const Stamp& stamp, const Loudness& value) {
    char numbers[160], sum[20];
    char lufs[32] = "-";
    if (!value.none()) snprintf(lufs, sizeof lufs, "%.3f", double(value.lufs));
    snprintf(numbers, sizeof numbers, "\t%d\t%d\t%lld\t%lld\t%s\t%.6f\t", track.from, track.to, stamp.size, stamp.modified, lufs,
             double(value.peak));
    std::string line = utf8(track.path) + numbers + (value.blocks.empty() ? "-" : value.blocks) + "\t";
    snprintf(sum, sizeof sum, "%016llx", hash(line.data(), line.size()));
    line += sum;
    Str key;
    Entry entry;
    if (line.size() > MOST_LINE || !parse(line, key, entry)) return false;  // never write what would not be read
    line.shrink_to_fit();
    Lock lock(me->lock);
    me->table.put(Table::number(key), line);
    me->added.put(Table::number(key), std::move(line));
    return true;
}

bool LoudnessStore::save() {
    const Str name = lower(me->file);
    wchar_t mutex_name[64];
    swprintf(mutex_name, 64, L"Local\\WasabiLoudness-%016llx", Table::number(name));
    Lock one_at_a_time(me->saving);
    {
        Lock lock(me->lock);
        if (me->added.at.empty()) return true;
        std::swap(me->sending, me->added);  // added was left empty by the last save
    }
    Table disk;
    bool ok = false;
    HANDLE mutex = CreateMutexW(nullptr, FALSE, mutex_name);  // one writer at a time, also of another copy of Wasabi
    if (mutex) {
        LOUDNESS_SAVING();
        const DWORD got = WaitForSingleObject(mutex, WRITER_WAIT);
        if (got == WAIT_OBJECT_0 || got == WAIT_ABANDONED) {
            if (read_table(me->file, disk)) {
                disk.add(me->sending);  // only save() changes it, and only one runs
                ok = write_table(me->file, disk);
            }
            ReleaseMutex(mutex);
        }
        CloseHandle(mutex);
    }
    Table old, sent;  // freed after the lock
    Lock lock(me->lock);
    std::swap(sent, me->sending);
    if (ok) {
        disk.add(me->added);
        std::swap(old, me->table), std::swap(me->table, disk);
        me->loaded = true;
    } else {  // back for the next try, under what was put meanwhile
        sent.add(me->added);
        std::swap(me->added, sent);
    }
    return ok;
}

int LoudnessStore::album(const std::vector<Track>& members, Loudness& out) const {
    std::vector<Loudness> found;
    int missing = 0;
    for (const Track& track : members) {
        Loudness one;
        if (find(track, one)) found.push_back(std::move(one));
        else missing++;
    }
    out = together(found);
    return missing;
}

// ---------------------------------------------------------------- the scan

struct LoudnessScan::Impl {
    HWND window;
    LoudnessStore store;
    SRWLOCK lock = SRWLOCK_INIT;
    CONDITION_VARIABLE closed = CONDITION_VARIABLE_INIT;
    std::vector<Track> queue;
    size_t next = 0;
    Str open;           // the sound file being read; empty: none
    bool drop = false;  // stop reading it
    ScanProgress state;
    ULONGLONG told = 0;  // when the last news of a file was sent
    HANDLE thread = nullptr;

    Impl(void* w, const LoudnessStore& s) : window(HWND(w)), store(s) {}
    ~Impl() {
        if (thread) CloseHandle(thread);
    }

    void tell(WPARAM what) {
        if (window) PostMessageW(window, WM_LOUDNESS, what, 0);
    }
    bool dropped() {
        Lock guard(lock);
        return drop;
    }

    // false: unreadable, damaged or changed while it was read; nothing is kept then
    bool measure(const Track& track) {
        const Str& path = track.audio();
        Stamp before, after;
        Meter meter;
        bool whole = false;
        {
            if (path.empty() || utf8(track.path).empty() || !stamp_of(path, before)) return false;  // or it could not be kept
            Piece piece;
            if (track.piece()) piece.first = track.from * 588ll, piece.last = track.to < 0 ? -1 : track.to * 588ll;  // 1/75 s
            auto file = Decoder::open_piece(path, 2, piece);
            if (!file) return false;
            std::vector<float> block(4096 * 2);
            for (;;) {
                if (dropped()) return true;
                const int n = file->read(block.data(), 4096);
                LOUDNESS_BLOCK();
                if (n <= 0) break;
                meter.add(block.data(), n);
            }
            whole = !file->broken();
        }  // the file is closed here
        if (!whole || !stamp_of(path, after) || after.size != before.size || after.modified != before.modified) return false;
        return store.put(track, before, meter.result());
    }

    void run() {
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_LOWEST);
        bool unsaved = true;  // an earlier save may have failed
        ULONGLONG saved_at = GetTickCount64();
        auto save = [&] {
            const bool ok = store.save();
            Lock guard(lock);
            state.not_saved = !ok;
            unsaved = false, saved_at = GetTickCount64();
        };
        for (;;) {
            Track track;
            bool more = false;
            {
                Lock guard(lock);
                if (next < queue.size()) track = std::move(queue[next++]), open = track.audio(), drop = false, more = true;
                else if (!unsaved) {
                    queue.clear(), next = 0;
                    state.running = false;
                    break;
                }
            }
            if (!more) {
                save();
                continue;
            }
            while (!store.wait(50) && !dropped()) {}  // until the store has been read
            Loudness known;
            const bool measured = !dropped() && !store.find(track, known);
            const bool ok = !measured || measure(track);
            {
                Lock guard(lock);
                if (!drop) state.done++, state.unreadable += !ok;
                unsaved |= measured && ok;
                open.clear();
            }
            WakeAllConditionVariable(&closed);
            if (unsaved && GetTickCount64() - saved_at > 30000) save();  // not after each: the file can be large
            const ULONGLONG now = GetTickCount64();
            if (now - told >= 250) told = now, tell(LOUDNESS_PROGRESS);
        }
        tell(LOUDNESS_ENDED);
    }
};

LoudnessScan::LoudnessScan(void* window, const LoudnessStore& store) : me(std::make_shared<Impl>(window, store)) {}

LoudnessScan::~LoudnessScan() {
    cancel();
    if (me->thread) WaitForSingleObject(me->thread, 5000);  // if it hangs, it keeps what it uses
}

void LoudnessScan::start(const std::vector<Track>& tracks) {
    if (tracks.empty()) return;
    me->store.read();  // again if it could not be read before
    {
        Lock guard(me->lock);
        if (!me->state.running) me->state = ScanProgress();
        me->queue.insert(me->queue.end(), tracks.begin(), tracks.end());
        me->state.total += int(tracks.size());
        if (me->state.running) return;
        if (me->thread) CloseHandle(me->thread);
        me->thread = LOUDNESS_START_FAILS() ? nullptr : launch<Impl, &Impl::run>(me);
        me->state.running = me->thread != nullptr;
        if (me->thread) return;
        me->queue.clear(), me->next = 0;
        me->state.total = me->state.done;
    }
    me->tell(LOUDNESS_ENDED);
}

void LoudnessScan::cancel() {
    Lock guard(me->lock);
    me->queue.clear(), me->next = 0;
    me->drop = true;
    me->state.total = me->state.done;
}

bool LoudnessScan::release(const Str& file, unsigned wait_ms) {
    auto is_it = [&](const Str& other) { return same_text(other.data(), other.size(), file.data(), file.size()); };
    Lock guard(me->lock);
    for (size_t i = me->next; i < me->queue.size();) {
        if (!is_it(me->queue[i].audio())) i++;
        else me->queue.erase(me->queue.begin() + ptrdiff_t(i)), me->state.total--;
    }
    if (me->open.empty() || !is_it(me->open)) return true;
    if (!me->drop) me->state.total--;
    me->drop = true;
    const ULONGLONG until = GetTickCount64() + wait_ms;
    while (!me->open.empty() && is_it(me->open)) {
        const ULONGLONG now = GetTickCount64();
        if (now >= until || !SleepConditionVariableSRW(&me->closed, &me->lock, DWORD(until - now), 0)) break;
    }
    return me->open.empty() || !is_it(me->open);
}

ScanProgress LoudnessScan::progress() const {
    Lock guard(me->lock);
    return me->state;
}
