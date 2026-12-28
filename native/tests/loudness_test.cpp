// run.ps1: fast links audio aac level miniaudio opus
// Loudness (loudness.cpp): the EBU Tech 3341 signals and hand calculations, albums, loudness.txt and the background scan.
// Everything is made in the test's own folder and no sound device is opened.
// Usage: loudness_test.exe <temp folder> <samples folder>; with "speed" after them it times measuring instead.
static void test_block();  // after every block the scan reads
static void test_loading(), test_loaded(bool), test_saving();
static bool thread_fails;
#define LOUDNESS_BLOCK() test_block()
#define LOUDNESS_LOADING() test_loading()
#define LOUDNESS_LOADED(ok) test_loaded(ok)
#define LOUDNESS_START_FAILS() thread_fails
#define LOUDNESS_SAVING() test_saving()
#include "../src/loudness.cpp"  // here, to count blocks and to lower the store's limits

#define PSAPI_VERSION 2  // GetProcessMemoryInfo from kernel32
#include <psapi.h>
#include <complex>
#include <functional>
#include "check.h"

using namespace check;

static Str dir, samples;
constexpr double TAU = 6.28318530717958647692;

// ---------------------------------------------------------------- signals: sines by level (peak, dBFS) and length

struct Part { double db, seconds; };

static std::vector<float> sine(const std::vector<Part>& parts, double hz = 1000, int rate = RATE, double left = 1, double right = 1) {
    std::vector<float> out;
    long long n = 0;
    for (const Part& part : parts)
        for (long long i = 0, count = llround(part.seconds * rate); i < count; i++, n++) {
            const double v = pow(10, part.db / 20) * sin(TAU * hz * double(n) / rate);
            out.push_back(float(v * left)), out.push_back(float(v * right));
        }
    return out;
}

static Loudness measure(const std::vector<float>& stereo) {
    Meter meter;
    for (size_t at = 0, n; at < stereo.size(); at += n) {  // in pieces of odd sizes, as from a decoder
        n = std::min<size_t>(stereo.size() - at, 2 * 3001);
        meter.add(stereo.data() + at, int(n / 2));
    }
    return meter.result();
}

static std::string wav16(const std::vector<float>& stereo, int rate, int channels = 2) {
    std::string data;
    for (size_t i = 0; i < stereo.size(); i += channels == 2 ? 1 : 2) data += le(unsigned(int(lrintf(stereo[i] * 32768))), 2);
    return "RIFF" + le(unsigned(36 + data.size()), 4) + "WAVEfmt " + le(16, 4) + le(1, 2) + le(channels, 2) + le(rate, 4) +
           le(rate * channels * 2, 4) + le(channels * 2, 2) + le(16, 2) + "data" + le(unsigned(data.size()), 4) + data;
}

static Str file(const Str& name, const std::string& data) {
    put(dir + L"\\" + name, data);
    return dir + L"\\" + name;
}

static Loudness of_file(const Str& path) {  // the whole way, as the scan reads it
    Meter meter;
    auto in = Decoder::open(path, 2);
    CHECK(in, "the test signal to open");
    if (!in) return {};
    std::vector<float> block(8192);
    for (int n; (n = in->read(block.data(), 4096)) > 0;) meter.add(block.data(), n);
    return meter.result();
}

static bool near_(double got, double want, double within) { return std::abs(got - want) <= within; }

static void expect(const char* what, const Loudness& got, double want, double within = .1) {
    printf("     %-52s expected %7.2f  measured %8.3f LUFS\n", what, want, double(got.lufs));
    CHECK(near_(got.lufs, want, within), what);
}

// ---------------------------------------------------------------- the filters

static const Biquad SHELF48 = {1.53512485958697, -2.69169618940638, 1.19839281085285, -1.69065929318241, .73248077421585};
static const Biquad PASS48 = {1, -2, 1, -1.99004745483398, .99007225036621};

static double response(const Biquad& a, const Biquad& b, double hz, double rate) {  // dB
    const std::complex<double> z = std::polar(1., -TAU * hz / rate);
    auto one = [&](const Biquad& f) { return (f.b0 + f.b1 * z + f.b2 * z * z) / (1. + f.a1 * z + f.a2 * z * z); };
    return 20 * log10(std::abs(one(a) * one(b)));
}

static void filters() {
    Biquad a, b;
    k_weighting(48000, a, b);
    auto same = [](const Biquad& x, const Biquad& y) {
        return near_(x.b0, y.b0, 1e-8) && near_(x.b1, y.b1, 1e-8) && near_(x.b2, y.b2, 1e-8) && near_(x.a1, y.a1, 1e-8) && near_(x.a2, y.a2, 1e-8);
    };
    CHECK(same(a, SHELF48), "the shelf at 48 kHz as printed in BS.1770");
    CHECK(same(b, PASS48), "the high pass at 48 kHz as printed in BS.1770");
    k_weighting(44100, a, b);
    double worst = 0;
    for (double hz : {20., 38., 100., 441.3, 997., 1681., 3000., 6000., 10000.})
        worst = std::max(worst, std::abs(response(a, b, hz, 44100) - response(SHELF48, PASS48, hz, 48000)));
    printf("     44.1 kHz response against the printed 48 kHz one: %.4f dB at most, 20 Hz to 10 kHz\n", worst);
    CHECK(worst < .03, "the 44.1 kHz filters to respond like the printed ones");
    // BS.1770: a 997 Hz sine of 0 dBFS in one front channel reads -3.01 LKFS
    CHECK(near_(response(a, b, 997, 44100), .691, .005), "a gain of 0.691 dB at 997 Hz");
}

// ---------------------------------------------------------------- published and hand-worked values

static void known_values() {
    struct { const char* what; std::vector<Part> parts; double want; } const ebu[] = {
        {"EBU 3341 case 1: -23 dBFS, 20 s", {{-23, 20}}, -23},
        {"EBU 3341 case 2: -33 dBFS, 20 s", {{-33, 20}}, -33},
        {"EBU 3341 case 3: -36, -23, -36", {{-36, 10}, {-23, 60}, {-36, 10}}, -23},
        {"EBU 3341 case 4: -72, -36, -23, -36, -72", {{-72, 10}, {-36, 10}, {-23, 60}, {-36, 10}, {-72, 10}}, -23},
        {"EBU 3341 case 5: -26, -20, -26", {{-26, 20}, {-20, 20.1}, {-26, 20}}, -23},
    };
    for (const auto& one : ebu) {
        expect(one.what, measure(sine(one.parts)), one.want);
        std::string name = std::string(one.what) + ", 48 kHz file";
        expect(name.c_str(), of_file(file(L"ebu.wav", wav16(sine(one.parts, 1000, 48000), 48000))), one.want);
    }
    // By hand: two channels of amplitude A have a mean square of 2 * A*A/2 = A*A, and K adds the 0.691 dB taken off
    expect("997 Hz, both sides at -18 dBFS", measure(sine({{-18, 5}}, 997)), -18, .02);
    expect("997 Hz, left only at 0 dBFS", measure(sine({{0, 5}}, 997, RATE, 1, 0)), -3.01, .02);
    expect("997 Hz mono file at -23 dBFS counts twice", of_file(file(L"mono.wav", wav16(sine({{-23, 5}}, 997), RATE, 1))), -23, .02);
    // 197 blocks: 97 loud (power 1), 3 across the change (.7525, .505, .2575), 97 quiet (.01). The mean of all is
    // -2.97 dB, so the upper gate is at -32.97 and drops the quiet ones: (97 + 1.515) / 100 = -0.065 dB.
    expect("10 s at -20 then 10 s at -40: the quiet part is gated", measure(sine({{-20, 10}, {-40, 10}}, 997)), -20.065, .02);
    // Without the upper gate it would be 10 log10(.505) = -2.97 dB down. With a part 6 dB down, nothing is gated:
    // (97 + .8125 + .625 + .4375 + 97 * .25) / 197 = -2.05 dB
    expect("10 s at -20 then 10 s at -26.02: nothing is gated", measure(sine({{-20, 10}, {-26.0206, 10}}, 997)), -22.05, .02);

    Loudness one = measure(sine({{-12, 2}}, 997));
    CHECK(near_(one.peak, pow(10, -12 / 20.), .0002), "the highest sample as the peak");
    CHECK(near_(one.gain(), -18 - one.lufs, 1e-5) && near_(one.gain(), -6, .05), "a gain of -18 minus the loudness");
    CHECK(measure(sine({{-30, 1}}, 997, RATE, 1, -1)).peak > .031f, "negative samples to count for the peak");

    CHECK(measure(sine({{-10, 17639. / RATE}})).none(), "no loudness for less than 400 ms");
    CHECK(!measure(sine({{-10, 17640. / RATE}})).none(), "a loudness for exactly 400 ms");
    CHECK(measure({}).none() && std::isnan(measure({}).gain()), "no loudness and no gain for no sound at all");
    Loudness silent = measure(std::vector<float>(RATE * 4, 0.f));
    CHECK(silent.none() && silent.peak == 0 && silent.blocks.empty(), "no loudness for digital silence");
    CHECK(measure(sine({{-75, 2}})).none(), "no loudness below the gate at -70");
    std::vector<float> bad = sine({{-20, 2}});
    bad[100] = NAN, bad[201] = INFINITY;
    CHECK(near_(measure(bad).lufs, -20, .1) && measure(bad).peak < .11f, "a sample that is no number to be ignored");
}

static void albums() {
    const Loudness a = measure(sine({{-20, 10}}, 997)), b = measure(sine({{-23, 10}}, 997)), quiet = measure(sine({{-40, 10}}, 997));
    // 10 log10((1 + 10^-.3) / 2) = -1.25 dB
    expect("album of -20 and -23", together({a, b}), -21.25, .06);
    expect("album of -20 and -40: the quiet track is gated", together({a, quiet}), -20, .06);
    expect("album of one track", together({b}), -23, .06);
    CHECK(together({a, b}).peak == a.peak && together({b, a}).peak == a.peak, "the highest peak of an album");
    expect("album with a silent track in it", together({a, measure(std::vector<float>(RATE * 2, 0.f))}), -20, .06);
    CHECK(together({}).none() && together({Loudness()}).none(), "no loudness for an album of nothing");

    // The same as all blocks gated at once, within the 0.05 LU of the steps
    double worst = 0;
    for (double db : {-20.03, -23.07, -26.5, -31.01, -38.4}) {
        const auto x = sine({{-19.96, 6}, {db, 9}}, 997), y = sine({{db - 3.02, 7}}, 997);
        const Loudness one = measure(x), two = measure(y);
        const auto exact = [&](const std::vector<float>& s, std::vector<double>& powers) {  // the test's own blocks
            std::vector<double> f(s.size() / 2);
            double v[2][4] = {};
            Biquad k[2];
            k_weighting(RATE, k[0], k[1]);
            for (size_t i = 0; i < s.size(); i++) {
                double value = s[i];
                for (int j = 0; j < 2; j++) {
                    double* m = v[i & 1] + j * 2;
                    const double out = k[j].b0 * value + m[0];
                    m[0] = k[j].b1 * value - k[j].a1 * out + m[1], m[1] = k[j].b2 * value - k[j].a2 * out;
                    value = out;
                }
                f[i / 2] += value * value;
            }
            for (size_t from = 0; from + 17640 <= f.size(); from += 4410) {
                double sum = 0;
                for (size_t i = from; i < from + 17640; i++) sum += f[i];
                powers.push_back(sum / 17640);
            }
        };
        std::vector<double> powers;
        exact(x, powers), exact(y, powers);
        double first = 0, n = 0, sum = 0, m = 0;
        for (double p : powers)
            if (p > pow(10, (-70 + .691) / 10)) first += p, n++;
        for (double p : powers)
            if (p > first / n / 10) sum += p, m++;
        worst = std::max(worst, std::abs(together({one, two}).lufs - (-.691 + 10 * log10(sum / m))));
    }
    printf("     album from histograms against every block: %.4f LU at most\n", worst);
    CHECK(worst <= .05, "an album within 0.05 LU of gating every block");

    Track one, two;
    one.path = L"C:\\Music\\Set\\a.mp3", two.path = L"c:\\music\\SET\\b.flac";
    one.tags.album = L"Blue", two.tags.album = L"BLUE";
    CHECK(same_album(one, two), "one album: same folder and tag, whatever the case");
    two.tags.album = L"Blues";
    CHECK(!same_album(one, two), "another tag to be another album");
    two.tags.album = L"Blue", two.path = L"C:\\Music\\Other\\b.flac";
    CHECK(!same_album(one, two), "another folder to be another album");
    two.path = L"C:\\Music\\Set\\list.cue|02", two.file = L"C:\\Music\\Set\\all.flac";
    CHECK(same_album(one, two), "a cue track to be in the folder of its sound file");
    two.path = L"C:\\Music\\Set\\Sub\\b.flac", two.file.clear();
    CHECK(!same_album(one, two), "a folder inside to be another album");
    one.tags.album.clear(), two = one;
    CHECK(!same_album(one, two), "no album without a tag");
}

// ---------------------------------------------------------------- loudness.txt

static Track track(const Str& path) {
    Track t;
    t.path = path;
    return t;
}

static std::function<void()> at_load, at_save;
static std::function<void(bool)> at_loaded;
static void test_loaded(bool ok) {
    if (at_loaded) at_loaded(ok);
}
static void test_loading() {
    if (at_load) at_load();
}
static void test_saving() {
    if (at_save) at_save();
}

struct Ready : LoudnessStore {  // one whose file has been read
    explicit Ready(const Str& file) : LoudnessStore(file) { CHECK(wait(20000), "the store to be read"); }
};

static size_t lines_in(const Str& path) {
    const std::string data = get(path);
    return size_t(std::count(data.begin(), data.end(), '\n'));
}

static void store() {
    const Str txt = dir + L"\\loudness.txt";
    const Str a = file(L"M\u00fasica \u65e5.wav", "aaaa"), b = file(L"b.wav", "bbbbbb"), c = file(L"c.wav", "c");
    const Loudness loud = measure(sine({{-20, 3}}, 997)), none = measure({});
    Stamp sa, sb, sc;
    CHECK(stamp_of(a, sa) && sa.size == 4 && stamp_of(b, sb) && stamp_of(c, sc), "the size and date of a file");
    CHECK(!stamp_of(dir + L"\\no.wav", sa) && !stamp_of(dir, sa), "none for a missing file or a folder");
    stamp_of(a, sa);

    Loudness got;
    {
        Ready one(txt);
        CHECK(!one.find(track(a), got), "nothing before it is measured");
        one.put(track(a), sa, loud), one.put(track(b), sb, none);
        CHECK(one.find(track(a), got), "what was put, before saving");
        CHECK(one.save(), "the store to be saved");
    }
    Ready again(txt);
    CHECK(again.find(track(a), got) && near_(got.lufs, loud.lufs, .001) && near_(got.peak, loud.peak, .000001) && got.blocks == loud.blocks,
          "the same values after reading the file again");
    CHECK(again.find(track(b), got) && got.none() && got.peak == 0, "a file without loudness to be kept as such");
    Str upper = a;
    upper.back() = L'V';
    CHECK(again.find(track(upper), got), "the case of a path to make no difference");
    const std::string text = get(txt);
    CHECK(text.find("inf") == std::string::npos && text.find("nan") == std::string::npos && lines_in(txt) == 2, "no infinity in the file, a line a track");
    CHECK(!exists(txt + L".tmp"), "no temporary file left");

    put(a, "aaaaa");
    CHECK(!again.find(track(a), got), "another size to count as not measured");
    put(a, "aaaa");
    HANDLE h = CreateFileW(a.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    FILETIME then{DWORD(sa.modified + 10000000), DWORD(sa.modified >> 32)};
    SetFileTime(h, nullptr, nullptr, &then);
    CloseHandle(h);
    CHECK(!again.find(track(a), got), "another date to count as not measured");

    Track first = track(dir + L"\\all.cue|01"), second = track(dir + L"\\all.cue|02");
    first.file = second.file = c, first.to = 750, second.from = 750;
    again.put(first, sc, loud), again.put(second, sc, none);
    CHECK(again.find(first, got) && !got.none() && again.find(second, got) && got.none(), "cue tracks of one file apart");
    second.from = 751;
    CHECK(!again.find(second, got), "a cue track with other bounds to be measured again");

    // Two copies of Wasabi
    Ready left(txt), right(txt);
    left.put(track(c), sc, loud), stamp_of(a, sa), right.put(track(a), sa, none);
    CHECK(left.save() && right.save(), "both copies to save");
    Ready third(txt);
    CHECK(third.find(track(c), got) && third.find(track(a), got) && got.none() && third.find(track(b), got), "no entry of either copy lost");
    CHECK(lines_in(txt) == 3, "an entry replaced, not repeated");

    // Damage: every other entry stays
    const std::string good = get(txt);
    const size_t end = good.find('\n') + 1;
    const std::string line = good.substr(0, end);
    std::string flipped = line;
    size_t peak_at = 0;
    for (int i = 0; i < 6; i++) peak_at = flipped.find('\t', peak_at) + 1;
    flipped[peak_at] ^= 1;  // the peak: the line still reads as numbers, and only its check can tell
    for (const std::string& bad : {std::string("nonsense\n"), line.substr(0, end / 2) + "\n", flipped, std::string("\t\t\t\t\t\t\t\t\n"),
                                   std::string(200000, 'x') + "\n", std::string("\0\xff\xfe\n", 4)}) {
        put(txt, bad + good);
        Ready store(txt);
        CHECK(store.find(track(a), got) && store.find(track(b), got) && store.find(track(c), got), "the good lines beside a damaged one");
    }
    put(txt, good.substr(0, good.size() - 9));  // cut off
    Ready cut(txt);
    int found = cut.find(track(a), got) + cut.find(track(b), got) + cut.find(track(c), got);
    CHECK(found == 2, "only the cut line lost");
    put(txt, flipped);
    CHECK(!Ready(txt).find(track(a), got) && !Ready(txt).find(track(b), got) && !Ready(txt).find(track(c), got),
          "a changed line to be refused");

    put(txt, good);
    h = CreateFileW(txt.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);  // as if it cannot be read now
    Ready held(txt);
    held.put(track(c), sc, none);
    CHECK(!held.save(), "no saving over a store that cannot be read");
    CloseHandle(h);
    CHECK(get(txt) == good, "it to be left as it was");
    CHECK(held.find(track(c), got) && got.none() && !held.find(track(a), got), "what was put to be known although the file is not");
    CHECK(held.save() && lines_in(txt) == 3, "saving later to work");
    CHECK(held.find(track(c), got) && got.none() && held.find(track(a), got), "both old and new after that");
    h = CreateFileW(txt.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    Ready late(txt);
    CloseHandle(h);
    CHECK(!late.find(track(a), got), "nothing from a file that could not be read");
    late.read();
    CHECK(late.wait(20000) && late.find(track(a), got), "it to be read when asked again");

    const Str odd = file(Str(L"odd ") + wchar_t(0xD800) + L".wav", "odd");
    Stamp so;
    CHECK(stamp_of(odd, so), "the test to make a name that is not good Unicode");
    CHECK(!late.put(track(odd), so, loud) && !late.find(track(odd), got), "such a name to be refused");
    DeleteFileW(odd.c_str());

    // Many writers at once
    DeleteFileW(txt.c_str());
    struct Writer { Str txt; Stamp stamp; int number; } writers[4];
    HANDLE threads[4];
    for (int i = 0; i < 4; i++) {
        writers[i] = {txt, sc, i};
        threads[i] = CreateThread(nullptr, 0, [](void* p) -> DWORD {
            Writer& w = *static_cast<Writer*>(p);
            Ready mine(w.txt);
            for (int k = 0; k < 8; k++) {
                mine.put(track(L"C:\\x\\" + std::to_wstring(w.number * 100 + k)), w.stamp, Loudness());
                while (!mine.save()) Sleep(5);
            }
            return 0;
        }, &writers[i], 0, nullptr);
    }
    WaitForMultipleObjects(4, threads, TRUE, INFINITE);
    for (HANDLE t : threads) CloseHandle(t);
    CHECK(lines_in(txt) == 32, "every entry of writers working at once");

    // Limits: the oldest go
    DeleteFileW(txt.c_str());
    auto numbered = [](int i) { return track(L"C:\\x\\" + std::to_wstring(i)); };
    Ready many(txt);
    for (int i = 0; i < 50010; i++) many.put(numbered(i), sc, Loudness());
    CHECK(many.save() && lines_in(txt) == 50000, "at most 50,000 entries");
    const std::string kept = get(txt);
    CHECK(kept.find("C:\\x\\9\t") == std::string::npos && !kept.compare(0, 9, "C:\\x\\10\t0") && kept.find("C:\\x\\50009\t") != std::string::npos,
          "the oldest ten to be the ones dropped");
    const size_t bytes = MOST_BYTES;
    MOST_BYTES = 1000;
    many.put(numbered(1), sc, Loudness());
    CHECK(many.save() && get(txt).size() <= 1000 && get(txt).size() > 800, "the size limit kept");
    CHECK(get(txt).find("C:\\x\\1\t") != std::string::npos, "the newest entry kept");
    MOST_BYTES = bytes;
    DeleteFileW(txt.c_str());
}

// A save that waits, and a read that waits, hold nobody else up
static void reading() {
    const Str txt = dir + L"\\read.txt";
    const Str a = file(L"ra.wav", "a"), b = file(L"rb.wav", "bb");
    const Loudness quiet = measure(sine({{-30, 1}}, 997)), loud = measure(sine({{-10, 1}}, 997));
    Stamp sa, sb;
    stamp_of(a, sa), stamp_of(b, sb);
    Loudness got;
    {
        Ready first(txt);
        first.put(track(a), sa, quiet);
        CHECK(first.save(), "the store to be saved");
    }
    auto hold = [&] { return CreateFileW(txt.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr); };

    // Held by another program at first: tried again
    static HANDLE held, reached, go, reader;
    static int tries, failures;
    held = hold(), tries = failures = 0;
    at_loaded = [](bool ok) {
        tries++;
        if (!ok && !failures++) CloseHandle(held);  // after the first failed try
    };
    {
        Ready store(txt);
        CHECK(failures == 1 && tries == 2, "one failed try and then one that works");
        CHECK(store.find(track(a), got), "the stored values without read() being called");
    }

    // Held, and the store is closed meanwhile: no more tries
    reached = CreateEventW(nullptr, TRUE, FALSE, nullptr), go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    held = hold(), tries = 0, reader = nullptr;
    at_loaded = [](bool) {
        if (tries++) return;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &reader, 0, FALSE, DUPLICATE_SAME_ACCESS);
        SetEvent(reached), WaitForSingleObject(go, 20000);
    };
    {
        LoudnessStore store(txt);
        const LoudnessStore copy = store;
        CHECK(WaitForSingleObject(reached, 20000) == WAIT_OBJECT_0, "the first try");
    }
    SetEvent(go);
    CHECK(reader && WaitForSingleObject(reader, 20000) == WAIT_OBJECT_0 && tries == 1, "no more tries once the store is gone");
    CloseHandle(reader), CloseHandle(held);

    // A read that ends after a save has read the file anew
    ResetEvent(reached), ResetEvent(go);
    tries = 0, reader = nullptr;
    at_loaded = [](bool) {
        if (tries++) return;  // only the store's own read
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &reader, 0, FALSE, DUPLICATE_SAME_ACCESS);
        SetEvent(reached), WaitForSingleObject(go, 20000);
    };
    {
        LoudnessStore store(txt);
        CHECK(WaitForSingleObject(reached, 20000) == WAIT_OBJECT_0, "the old file to be read");
        store.put(track(a), sa, loud), store.put(track(b), sb, loud);
        CHECK(store.save(), "a save while the read has not ended");
        SetEvent(go);
        CHECK(store.wait(20000), "the read to end");
        CHECK(store.find(track(a), got) && near_(got.lufs, loud.lufs, .001) && store.find(track(b), got),
              "the older read not to replace the newer table");
    }
    WaitForSingleObject(reader, 20000);
    at_loaded = nullptr;
    CloseHandle(reader), CloseHandle(reached), CloseHandle(go);
    DeleteFileW(txt.c_str());
}

static void waiting() {
    const Str txt = dir + L"\\wait.txt";
    const Str a = file(L"wa.wav", "a"), b = file(L"wb.wav", "bb");
    const Loudness quiet = measure(sine({{-30, 1}}, 997)), loud = measure(sine({{-10, 1}}, 997));
    Stamp sa, sb;
    stamp_of(a, sa), stamp_of(b, sb);
    Loudness got;
    {
        Ready first(txt);
        first.put(track(a), sa, quiet);
        CHECK(first.save(), "the store to be saved");
    }

    // The read, held on its thread
    static HANDLE reached, go;
    reached = CreateEventW(nullptr, TRUE, FALSE, nullptr), go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    at_load = [] { SetEvent(reached), WaitForSingleObject(go, 20000); };
    LoudnessStore store(txt, window);
    CHECK(WaitForSingleObject(reached, 20000) == WAIT_OBJECT_0, "the read to be on a thread of its own");
    CHECK(!store.wait(0) && !store.find(track(a), got), "nothing found before the file is read, without waiting");
    store.put(track(b), sb, loud);
    CHECK(store.find(track(b), got) && !store.wait(0), "what is put meanwhile to be found");
    MSG m;
    CHECK(!PeekMessageW(&m, window, WM_APP + 6, WM_APP + 6, PM_REMOVE), "no message before the read has ended");
    SetEvent(go);
    CHECK(store.wait(20000) && store.find(track(a), got) && store.find(track(b), got), "both once it is read");
    int reads = 0;
    for (int i = 0; i < 4000 && !reads; i++, Sleep(5))
        while (PeekMessageW(&m, window, WM_APP + 6, WM_APP + 6, PM_REMOVE)) reads += m.wParam == LOUDNESS_READ;
    CHECK(reads == 1, "the window to be told that it is read");
    at_load = nullptr;
    DestroyWindow(window);

    // A save, while another writer has the lock that copies of Wasabi share
    const Str name = lower(txt);
    wchar_t mutex_name[64];
    swprintf(mutex_name, 64, L"Local\\WasabiLoudness-%016llx", Table::number(name));
    static HANDLE mutex, held, release;
    static volatile bool let_go;  // the other writer no longer has the lock
    let_go = false;
    mutex = CreateMutexW(nullptr, FALSE, mutex_name);
    held = CreateEventW(nullptr, TRUE, FALSE, nullptr), release = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    auto other_writer = [] {
        return CreateThread(nullptr, 0, [](void*) -> DWORD {
            WaitForSingleObject(mutex, INFINITE);
            SetEvent(held);
            WaitForSingleObject(release, 20000);
            let_go = true;
            ReleaseMutex(mutex);
            return 0;
        }, nullptr, 0, nullptr);
    };
    HANDLE writer = other_writer();
    WaitForSingleObject(held, 20000);
    static LoudnessStore* saved_store;
    static bool saved;
    saved_store = &store;
    const DWORD patience = WRITER_WAIT;
    WRITER_WAIT = 60000;  // well past the 20 s after which the other writer lets go by itself
    ResetEvent(reached);
    at_save = [] { SetEvent(reached); };
    auto save = [] {
        return CreateThread(nullptr, 0, [](void*) -> DWORD {
            saved = saved_store->save();
            return 0;
        }, nullptr, 0, nullptr);
    };
    saved = false;
    HANDLE saver = save();
    CHECK(WaitForSingleObject(reached, 20000) == WAIT_OBJECT_0, "the save to be waiting");
    const bool found = store.find(track(a), got) && store.find(track(b), got);
    store.put(track(a), sa, loud);
    CHECK(found && !let_go, "find and put to return while save waits for another writer");
    SetEvent(release);
    WaitForSingleObject(saver, 20000);
    CHECK(saved && store.find(track(a), got) && near_(got.lufs, loud.lufs, .001), "what was put during the save to stay");
    at_save = nullptr;
    CHECK(store.save() && Ready(txt).find(track(a), got) && near_(got.lufs, loud.lufs, .001), "and to be saved by the next one");
    CloseHandle(writer), CloseHandle(saver);

    // A save that gives up: all of it is kept for the next, under what was put meanwhile
    DeleteFileW(txt.c_str());
    ResetEvent(held), ResetEvent(release);
    writer = other_writer();
    WaitForSingleObject(held, 20000);
    WRITER_WAIT = 0;
    store.put(track(a), sa, quiet), store.put(track(b), sb, quiet);
    static Stamp stamp;
    static Loudness value;
    static Str path;
    stamp = sa, value = loud, path = a;
    at_save = [] { saved_store->put(track(path), stamp, value); };
    CHECK(!store.save() && !exists(txt), "a save that cannot get its turn to fail");
    at_save = nullptr;
    SetEvent(release);
    WaitForSingleObject(writer, 20000);
    WRITER_WAIT = patience;
    CHECK(store.save(), "the next save to work");
    Ready back(txt);
    CHECK(back.find(track(a), got) && near_(got.lufs, loud.lufs, .001) && back.find(track(b), got) && near_(got.lufs, quiet.lufs, .001),
          "nothing lost, and the newer value kept");
    CloseHandle(writer), CloseHandle(mutex), CloseHandle(held), CloseHandle(release), CloseHandle(reached), CloseHandle(go);
    DeleteFileW(txt.c_str());
}

// ---------------------------------------------------------------- the scan

static int blocks_read;
static std::function<void()> at_block;
static void test_block() {
    blocks_read++;
    if (at_block) at_block();
}

static bool nobody_has(const Str& path) {  // opening it for itself alone fails while anyone has it open
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    CloseHandle(h);
    return true;
}

static bool finished(const LoudnessScan& scan) {  // the guard is only against a hang
    for (int i = 0; i < 12000 && scan.progress().running; i++) Sleep(5);
    return !scan.progress().running;
}

static void scanning() {
    const Str txt = dir + L"\\scan.txt";
    const Str twenty = file(L"twenty.wav", wav16(sine({{-20, 10}, {-30, 10}}, 997), RATE));
    const Str mono = file(L"mono23.wav", wav16(sine({{-23, 3}}, 997), RATE, 1));
    const Str brief = file(L"brief.wav", wav16(sine({{-20, .3}}), RATE));
    const Str silent = file(L"silent.wav", wav16(std::vector<float>(RATE * 2, 0.f), RATE));
    const Str junk = file(L"junk.flac", std::string(5000, 'j'));
    const Str half = file(L"half.wav", wav16(sine({{-20, 10}}), RATE));
    const Str opus = file(L"tone.opus", get(samples + L"\\sine_a.opus"));
    const Str flac = file(L"tone.flac", get(samples + L"\\sine_a.flac")), mp3 = file(L"tone.mp3", get(samples + L"\\sine_a.mp3"));
    const Str m4a = file(L"tone.m4a", get(samples + L"\\sine_a.m4a"));

    std::vector<Track> tracks = {track(twenty), track(dir + L"\\s.cue|01"), track(dir + L"\\s.cue|02"), track(mono), track(brief),
                                 track(silent), track(opus), track(junk), track(dir + L"\\gone.wav"), track(half), track(dir + L"\\s.cue|03"),
                                 track(flac), track(mp3), track(m4a)};
    tracks[1].file = tracks[2].file = twenty, tracks[1].to = 750, tracks[2].from = 750;  // 10 s is 750 of 1/75 s

    const Str music[] = {twenty, mono, brief, silent, junk, half, opus, flac, mp3, m4a};
    std::string before[10];
    Stamp stamps[10];
    for (int i = 0; i < 10; i++) {
        before[i] = get(music[i]), stamp_of(music[i], stamps[i]);
        SetFileAttributesW(music[i].c_str(), FILE_ATTRIBUTE_READONLY);  // so it can only be read
    }
    HANDLE lock = CreateFileW(half.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(LockFile(lock, 1 << 20, 0, 1 << 20, 0), "the test to lock part of its file");

    HWND window = CreateWindowExW(0, L"STATIC", nullptr, 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    static HANDLE worker;
    static int priority;
    worker = nullptr;
    at_block = [] {
        if (worker) return;
        DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &worker, 0, FALSE, DUPLICATE_SAME_ACCESS);
        priority = GetThreadPriority(GetCurrentThread());
    };
    Ready store(txt);
    {
        LoudnessScan scan(window, store);
        scan.start(tracks);
        CHECK(finished(scan), "the scan to end");
        const ScanProgress p = scan.progress();
        CHECK(p.done == 14 && p.total == 14 && !p.not_saved, "all of them done and saved");
        CHECK(p.unreadable == 4, "junk, a missing file, a damaged one and an unread cue track counted as unreadable");
        CHECK(worker && WaitForSingleObject(worker, 5000) == WAIT_OBJECT_0, "no thread left when there is nothing to do");
        CHECK(priority == THREAD_PRIORITY_LOWEST, "a thread of low priority");
        int news = 0, ends = 0;
        MSG m;
        while (PeekMessageW(&m, window, WM_APP + 6, WM_APP + 6, PM_REMOVE)) (m.wParam ? ends : news)++;
        CHECK(news >= 1 && ends == 1, "news of the files and one message at the end");

        // Many files that take no time: the messages are held to one in 250 ms
        const std::vector<Track> many(400, tracks[0]);
        const ULONGLONG began = GetTickCount64();
        scan.start(many);
        finished(scan);
        CHECK(WaitForSingleObject(worker, 0) == WAIT_OBJECT_0, "the first thread to be gone");
        int later = 0, last = 0;
        for (int i = 0; i < 4000 && !last; i++, Sleep(5))
            while (PeekMessageW(&m, window, WM_APP + 6, WM_APP + 6, PM_REMOVE)) (m.wParam == LOUDNESS_ENDED ? last : later)++;
        const int most = 1 + int((GetTickCount64() - began) / 250);
        printf("     400 files: %d messages of progress, at most %d allowed, and %d at the end\n", later, most, last);
        CHECK(later <= most && last == 1 && scan.progress().done == 400, "at most one message every 250 ms, and one end");

        thread_fails = true;
        scan.start(tracks);
        thread_fails = false;
        CHECK(!scan.progress().running && !scan.progress().total && PeekMessageW(&m, window, WM_APP + 6, WM_APP + 6, PM_REMOVE) &&
                  m.wParam == LOUDNESS_ENDED, "an end also when the thread cannot start");

        blocks_read = 0;
        scan.start({tracks[9]});  // the damaged one, which was not kept
        finished(scan);
        const int damaged_alone = blocks_read;
        blocks_read = 0;
        scan.start(tracks);
        finished(scan);
        CHECK(damaged_alone > 0 && blocks_read == damaged_alone, "only the damaged file read again");
    }
    at_block = nullptr;
    CloseHandle(worker);
    CloseHandle(lock);
    DestroyWindow(window);

    Loudness got;
    Ready saved(txt);
    CHECK(saved.find(tracks[0], got) && !got.none(), "a result in the file");
    CHECK(saved.find(tracks[1], got), "the first cue track");
    expect("cue track 1 of a file", got, -20, .1);
    CHECK(saved.find(tracks[2], got), "the second cue track");
    expect("cue track 2 of a file", got, -30, .1);
    CHECK(saved.find(tracks[3], got), "a mono file");
    expect("mono file through the scan", got, -23, .05);
    CHECK(saved.find(tracks[4], got) && got.none() && got.peak > .09f, "a short file kept without loudness, with its peak");
    CHECK(saved.find(tracks[5], got) && got.none() && got.peak == 0, "silence kept without loudness");
    CHECK(saved.find(tracks[6], got), "an Opus file");
    // The sample tone: 441.3 Hz at 12000 of 32768; K there by the printed 48 kHz filters
    expect("Opus sample, the known tone", got, -.691 + 20 * log10(12000 / 32768.) + response(SHELF48, PASS48, 441.3, 48000), .15);
    const double tone = -.691 + 20 * log10(12000 / 32768.) + response(SHELF48, PASS48, 441.3, 48000);
    const char* const kinds[] = {"FLAC sample, the known tone", "MP3 sample, the known tone", "M4A sample, the known tone"};
    for (int i = 0; i < 3; i++) {
        CHECK(saved.find(tracks[size_t(11 + i)], got), kinds[i]);
        expect(kinds[i], got, tone, i ? .25 : .05);
    }
    for (int i : {7, 8, 9, 10}) CHECK(!saved.find(tracks[size_t(i)], got), "nothing kept of what could not be read");
    Loudness album;
    CHECK(saved.album({tracks[0], tracks[3], tracks[7]}, album) == 1 && !album.none(), "an album and how many of it are missing");

    for (int i = 0; i < 10; i++) {
        Stamp now;
        stamp_of(music[i], now);
        CHECK(get(music[i]) == before[i] && now.modified == stamps[i].modified && now.size == stamps[i].size,
              "the music file byte for byte and date as before");
        SetFileAttributesW(music[i].c_str(), FILE_ATTRIBUTE_NORMAL);
    }
    DeleteFileW(txt.c_str());
}

static void save_again() {
    const Str txt = dir + L"\\again.txt";
    const Str sound = file(L"again.wav", wav16(sine({{-20, 1}}), RATE));
    put(txt, "");
    HANDLE h = CreateFileW(txt.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    Ready store(txt);
    LoudnessScan scan(nullptr, store);
    scan.start({track(sound)});
    CHECK(finished(scan) && scan.progress().not_saved, "a save that fails to be reported");
    CloseHandle(h);
    blocks_read = 0;
    scan.start({track(sound)});
    CHECK(finished(scan) && !blocks_read && !scan.progress().not_saved, "the next scan to read nothing and report it saved");
    Loudness got;
    CHECK(Ready(txt).find(track(sound), got), "and to have saved it");
    DeleteFileW(txt.c_str());
}

static void cancelling() {
    const Str txt = dir + L"\\cancel.txt";
    const std::string sound = wav16(sine({{-20, 8}}), RATE);  // 87 blocks of 4096 frames
    std::vector<Track> tracks = {track(file(L"one.wav", sound)), track(file(L"two.wav", sound)), track(file(L"three.wav", sound))};
    Ready store(txt);
    LoudnessScan scan(nullptr, store);
    static LoudnessScan* it;
    it = &scan;
    static int after;
    blocks_read = 0, after = -1;
    at_block = [] {
        if (after >= 0) after++;
        if (blocks_read == 100) it->cancel(), after = 0;  // in the second file
    };
    scan.start(tracks);
    CHECK(finished(scan), "a cancelled scan to end");
    at_block = nullptr;
    CHECK(after == 0, "no block read after the request");
    CHECK(scan.progress().done == 1 && scan.progress().total == 1, "only the first file done");
    Loudness got;
    CHECK(Ready(txt).find(tracks[0], got), "what was measured before to be saved");
    CHECK(!store.find(tracks[1], got) && !store.find(tracks[2], got), "nothing of a half read file");
    CHECK(nobody_has(tracks[1].path), "the file to be closed");

    // Release: the scan is stopped inside the second file
    DeleteFileW(txt.c_str());
    static HANDLE reached, go;
    reached = CreateEventW(nullptr, TRUE, FALSE, nullptr), go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    Ready fresh(txt);
    LoudnessScan other(nullptr, fresh);
    blocks_read = 0;
    at_block = [] {
        if (blocks_read == 3) SetEvent(reached), WaitForSingleObject(go, 20000);
    };
    Track again = track(dir + L"\\t.cue|01");
    again.file = tracks[0].path;
    other.start({tracks[0], tracks[1], again, tracks[2]});
    CHECK(WaitForSingleObject(reached, 20000) == WAIT_OBJECT_0, "the scan to be reading");
    const Str renamed = dir + L"\\renamed.wav";
    CHECK(!nobody_has(tracks[0].path), "the file being read to be open");
    CHECK(MoveFileW(tracks[0].path.c_str(), renamed.c_str()) && MoveFileW(renamed.c_str(), tracks[0].path.c_str()),
          "rename to work also while it is read");
    CHECK(other.release(dir + L"\\elsewhere.wav"), "another file to be free at once");
    static LoudnessScan* second;
    static Str path;
    static bool released;
    second = &other, path = tracks[0].path, released = false;
    for (wchar_t& c : path) c = wchar_t(towupper(c));
    HANDLE asker = CreateThread(nullptr, 0, [](void*) -> DWORD {
        released = second->release(path);
        return 0;
    }, nullptr, 0, nullptr);
    for (int i = 0; i < 4000 && other.progress().total != 2; i++) Sleep(5);  // until release has made its request
    CHECK(!other.release(path, 0), "release that does not wait to say that it is still open");
    CHECK(WaitForSingleObject(asker, 100) == WAIT_TIMEOUT, "release to wait until the file is closed");
    const int read = blocks_read;
    SetEvent(go);
    WaitForSingleObject(asker, 20000);
    CHECK(released && nobody_has(tracks[0].path), "the file to be free after release");
    CHECK(MoveFileW(tracks[0].path.c_str(), renamed.c_str()), "the test to rename its file");
    CHECK(finished(other), "the scan to go on");
    at_block = nullptr;
    CHECK(blocks_read > read, "the other files still read");
    CHECK(other.progress().done == 2 && other.progress().total == 2 && !other.progress().unreadable,
          "the released file and its cue track left out, not counted as unreadable");
    CHECK(fresh.find(tracks[1], got) && fresh.find(tracks[2], got), "the others measured");
    CloseHandle(asker), CloseHandle(reached), CloseHandle(go);

    // Closing the program half way: the scan is held at its third block until it has been told to stop
    DeleteFileW(txt.c_str());
    Ready closing(txt);
    reached = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    blocks_read = 0;
    at_block = [] {
        if (blocks_read != 3) return;
        SetEvent(reached);
        for (int i = 0; i < 4000 && it->progress().total; i++) Sleep(5);
    };
    {
        LoudnessScan last(nullptr, closing);
        it = &last;
        last.start({track(renamed), tracks[1]});
        CHECK(WaitForSingleObject(reached, 20000) == WAIT_OBJECT_0, "the last scan to be reading");
    }
    at_block = nullptr;
    CloseHandle(reached);
    CHECK(blocks_read == 3 && nobody_has(renamed) && nobody_has(tracks[1].path), "no file held or read on after the scan is gone");
}

// Private memory for a store of 10,000 tracks, with lines as long as those of real music
static void memory(const Str& txt) {
    const auto used = [] {
        PROCESS_MEMORY_COUNTERS_EX m{};
        K32GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&m), sizeof m);
        return double(m.PrivateUsage) / (1 << 20);
    };
    Loudness value;
    value.lufs = -14, value.peak = .9f, value.blocks = "350:" + std::string(250, '7');
    {
        Ready store(txt);
        for (int i = 0; i < 10000; i++)
            store.put(track(L"C:\\Users\\Somebody\\Music\\Some Artist\\An Album Title\\" + std::to_wstring(i) + L" A Song Name.mp3"),
                      {5000000, 133000000000000000}, value);
        store.save();
    }
    Sleep(200);
    const double before = used();
    Ready store(txt);
    const double held = used() - before;  // before the file is read again here
    printf("10,000 tracks: file %.1f MB, private memory %.1f MB\n", double(get(txt).size()) / (1 << 20), held);
    DeleteFileW(txt.c_str());
}

static void speed() {
    const auto sound = sine({{-20, 600}});
    LARGE_INTEGER rate, a, b;
    QueryPerformanceFrequency(&rate);
    QueryPerformanceCounter(&a);
    measure(sound);
    QueryPerformanceCounter(&b);
    printf("meter alone: %.0f seconds of sound per second\n", 600 * double(rate.QuadPart) / double(b.QuadPart - a.QuadPart));
    for (int hz : {44100, 48000}) {
        const Str path = file(L"speed.wav", wav16(sine({{-20, 600}}, 1000, hz), hz));
        QueryPerformanceCounter(&a);
        of_file(path);
        QueryPerformanceCounter(&b);
        printf("%d Hz WAV, decoded and measured: %.0f\n", hz, 600 * double(rate.QuadPart) / double(b.QuadPart - a.QuadPart));
    }
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    samples = argc > 2 ? argv[2] : L"";
    if (argc > 3) return speed(), memory(dir + L"\\memory.txt"), 0;
    filters();
    known_values();
    albums();
    store();
    reading();
    waiting();
    scanning();
    save_again();
    cancelling();
    return finish("loudness_test");
}
