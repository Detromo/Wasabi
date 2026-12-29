// run.ps1: fast links
// Remembered places (places.cpp): the limits, places.txt, damaged and huge files and failed writes, all in the test's own
// folder. Usage: places_test.exe <temp folder>
#include <windows.h>
static int disk_full, rename_fails;  // stand in for a full disk and for a file that cannot be replaced
static BOOL test_write(HANDLE h, const void* data, DWORD size, DWORD* done, OVERLAPPED* at) {
    if (!disk_full) return WriteFile(h, data, size, done, at);
    WriteFile(h, data, size / 2, done, at);
    SetLastError(ERROR_DISK_FULL);
    return FALSE;
}
static BOOL test_rename(const wchar_t* from, const wchar_t* to, DWORD how) { return !rename_fails && MoveFileExW(from, to, how); }
#define PLACES_WRITE test_write
#define PLACES_RENAME test_rename
#include "../src/places.cpp"

#define PSAPI_VERSION 2  // GetProcessMemoryInfo from kernel32
#include <psapi.h>
#include "check.h"

using namespace check;

static Str dir;

static Str fresh(const Str& name, const std::string* data = nullptr) {  // a places.txt that does not exist, or holds this
    const Str path = dir + L"\\" + name;
    DeleteFileW(path.c_str());
    if (data) put(path, *data);
    return path;
}

static std::string line(long long date, double at, double length, const std::string& path) {
    char numbers[96];
    snprintf(numbers, sizeof numbers, "%lld\t%.3f\t%.3f\t", date, at, length);
    return numbers + path + "\n";
}

static int lines(const Str& file) {
    int n = 0;
    for (char c : get(file)) n += c == '\n';
    return n;
}

static void rules() {
    Places p(fresh(L"rules.txt"));
    const Str a = L"C:\\M\\Book.mp3";
    CHECK(p.of(a, 3600) == 0, "a file never played to start at 0");
    p.put(a, 100, 599.999);
    CHECK(p.of(a, 599.999) == 0, "nothing for a file under 10 minutes");
    CHECK(p.save() && !exists(dir + L"\\rules.txt"), "and nothing written for it");
    p.put(a, 100, 600);
    CHECK(p.of(a, 600) == 100, "a place in a file of exactly 10 minutes");
    p.put(a, 29.999, 600);
    CHECK(p.of(a, 600) == 0, "under 30 s nothing is kept, and the old place goes");
    p.put(a, 30, 600);
    CHECK(p.of(a, 600) == 30, "30 s is kept");
    p.put(a, 539.999, 600);
    CHECK(p.of(a, 600) == 539.999, "just before the last 60 s is kept");
    p.put(a, 540, 600);
    CHECK(p.of(a, 600) == 0, "in the last 60 s the file counts as finished");
    p.put(a, 1234.5, 3600);
    CHECK(p.of(a, 3602) == 1234.5 && p.of(a, 3598) == 1234.5, "2 s of difference in length to be the same file");
    CHECK(p.of(a, 3602.01) == 0 && p.of(a, 3597.99) == 0, "more than 2 s of difference to be another file");
    CHECK(p.of(a, UNKNOWN) == 0 && p.of(a, NAN) == 0, "0 while the length is not known");
    p.put(a, 2000, UNKNOWN), p.put(a, 2000, UNREADABLE), p.put(a, 2000, NAN), p.put(a, NAN, 3600), p.put(a, 2000, INFINITY);
    CHECK(p.of(a, 3600) == 1234.5, "unknown numbers to change nothing");
    CHECK(p.of(L"c:/m/BOOK.MP3", 3600) == 1234.5, "the same file in other letters and slashes");
    const Str cue = L"C:\\M\\album.cue|05";
    p.put(cue, 700, 900);
    CHECK(p.of(cue, 900) == 700 && p.of(L"C:\\M\\album.cue|06", 900) == 0, "each cue track to have its own place");
    for (const Str& bad : {Str(L"http://radio.example/live"), Str(L"icy://x"), Str(), Str(L"C:\\a\tb.mp3"), Str(L"C:\\a\nb.mp3"),
                           Str(L"C:\\") + wchar_t(0xD800) + L".mp3", Str(40000, L'a')}) {
        p.put(bad, 100, 3600);
        CHECK(p.of(bad, 3600) == 0, "a station, or a name that cannot be written, not to be stored");
    }
}

static void names_and_disk() {
    const Str file = fresh(L"disk.txt");
    const Str a = L"C:\\M\\a.mp3", b = L"C:\\M\\b.mp3", c = L"C:\\M\\\u00C4\u4E2D \U0001F600.mp3";
    {
        Places p(file);
        CHECK(p.save() && !exists(file), "nothing to write, so no file");
        p.put(a, 100, 3600), p.put(b, 200, 3600), p.put(c, 300.25, 3600);
        CHECK(!exists(file), "nothing on the disk before save");
        CHECK(p.save(), "save to work");
        CHECK(!exists(file + L".tmp"), "no temporary file left");
    }
    const std::string text = get(file);
    CHECK(lines(file) == 3 && text.find("\t100.000\t3600.000\tc:\\m\\a.mp3\n") != std::string::npos,
          "one line a file with date, place, length and path");
    Places p(file);
    CHECK(p.of(a, 3600) == 100 && p.of(b, 3600) == 200 && p.of(c, 3600) == 300.25, "the places back after a restart");
    DeleteFileW(file.c_str());
    CHECK(p.save() && !exists(file), "no write when nothing changed");
    p.put(b, 201, 3600);
    p.move(a, b);
    CHECK(p.of(b, 3600) == 100 && p.of(a, 3600) == 0, "a renamed file to take its place with it, over an old one of that name");
    p.move(a, c);
    CHECK(p.of(c, 3600) == 300.25, "moving a file without a place to change nothing");
    p.move(b, L"c:/m/B.MP3");
    CHECK(p.of(b, 3600) == 100, "a new name that differs only in its letters to keep the place");
    p.drop(c);
    CHECK(p.of(c, 3600) == 0 && p.of(b, 3600) == 100, "drop to forget one");
    CHECK(p.save() && lines(file) == 1, "move and drop to be saved");
    p.clear();
    CHECK(p.of(b, 3600) == 0, "clear to forget all");
    CHECK(p.save() && !exists(file), "with nothing left, no file");
}

static void newest() {
    const Str file = fresh(L"newest.txt");
    auto name = [](int i) { return L"C:\\M\\" + std::to_wstring(i) + L".mp3"; };
    {
        Places p(file);
        for (int i = 0; i < 500; i++) p.put(name(i), 100, 3600);
        p.put(name(0), 101, 3600);  // played again, so now the newest
        for (int i = 500; i < 510; i++) p.put(name(i), 100, 3600);
        CHECK(p.save(), "save to work");
    }
    CHECK(lines(file) == 500, "500 lines at most");
    Places p(file);
    CHECK(p.of(name(0), 3600) == 101, "a file played again to count as new");
    CHECK(p.of(name(1), 3600) == 0 && p.of(name(10), 3600) == 0, "the 10 oldest gone");
    CHECK(p.of(name(11), 3600) == 100 && p.of(name(509), 3600) == 100, "the others kept");

    std::string many;  // as another program might leave it: more lines, not in order
    for (int i = 0; i < 2000; i++) many += line((i * 7919) % 2000 + 1, 100, 3600, "C:\\x\\" + std::to_string((i * 7919) % 2000) + ".mp3");
    Places q(fresh(L"many.txt", &many));
    CHECK(q.of(L"C:\\x\\1999.mp3", 3600) == 100 && q.of(L"C:\\x\\1500.mp3", 3600) == 100 && q.of(L"C:\\x\\1499.mp3", 3600) == 0,
          "the 500 with the latest dates to be kept");

    Places r(fresh(L"long.txt"));  // names so long that 500 lines would pass the limit of the file
    const Str long_name = L"C:\\" + Str(30000, L'n');
    for (int i = 0; i < 200; i++) r.put(long_name + std::to_wstring(i), 100, 3600);
    CHECK(r.save(), "save to work");
    const Str written = dir + L"\\long.txt";
    CHECK(get(written).size() <= 4u << 20, "the file never to pass 4 MB");
    Places again(written);
    CHECK(again.of(long_name + L"199", 3600) == 100 && again.of(long_name + L"0", 3600) == 0, "and then the oldest to be left out");
}

static void damaged() {
    const std::string good1 = line(5, 100, 3600, "C:\\g\\1.mp3"), good2 = line(6, 200, 3600, "C:\\g\\2.mp3");
    std::string text = "\xEF\xBB\xBF" + good1.substr(0, good1.size() - 1) + "\r\n";
    for (const char* bad : {"", "nonsense", "1\t2\t3", "x\t100.000\t3600.000\tC:\\b.mp3", "-1\t100\t3600\tC:\\b.mp3",
                            "99999999999999999999\t100\t3600\tC:\\b.mp3", "1\tnan\t3600\tC:\\b.mp3", "1\t100\tinf\tC:\\b.mp3",
                            "1\t1e999\t3600\tC:\\b.mp3", "1\t-5\t3600\tC:\\b.mp3", "1\t100\t-3600\tC:\\b.mp3",
                            "1\t5000\t3600\tC:\\b.mp3", "1\t100\t599\tC:\\b.mp3", "1\t100\t3600\t", "1\t100\t3600",
                            "1\t100\t3600\tC:\\b\xFF.mp3", "1\t100\t3600\tC:\\b\t.mp3", "1\t100\t3600\thttp://x/b.mp3"})
        text += std::string(bad) + "\n";
    text += std::string(1000, '\0') + "\n" + std::string(300000, 'z') + "\n";
    text += line(1, 100, 3600, std::string(200000, 'p'));
    text += good2;
    text += "7\t300.000\t3600.000\tC:\\g\\3.mp";  // cut short while it was written
    const Str file = fresh(L"damaged.txt", &text);
    Places p(file);
    CHECK(p.of(L"C:\\g\\1.mp3", 3600) == 100 && p.of(L"C:\\g\\2.mp3", 3600) == 200, "the good lines around the bad ones");
    CHECK(p.of(L"C:\\b.mp3", 3600) == 0 && p.of(L"C:\\b.mp3", 599) == 0, "the bad lines left out");
    CHECK(p.of(L"C:\\g\\3.mp", 3600) == 0, "a last line cut short left out");
    p.put(L"C:\\g\\4.mp3", 400, 3600);
    CHECK(p.save() && lines(file) == 3, "a save to write only good lines");

    const std::string twice = line(9, 900, 3600, "C:\\t.mp3") + line(3, 100, 3600, "c:\\T.mp3");
    Places q(fresh(L"twice.txt", &twice));
    CHECK(q.of(L"C:\\t.mp3", 3600) == 900, "of two lines for one file, the later date");

    const std::string whole = good1 + good2;  // cut off after every byte, and every byte changed
    bool kept = true;
    for (size_t n = 0; n <= whole.size(); n++) {
        const std::string part = whole.substr(0, n);
        Places cut(fresh(L"cut.txt", &part));
        kept = kept && cut.of(L"C:\\g\\1.mp3", 3600) == (n >= good1.size() ? 100 : 0) &&
               cut.of(L"C:\\g\\2.mp3", 3600) == (n == whole.size() ? 200 : 0);
    }
    CHECK(kept, "a file cut off anywhere to give the whole lines and no others");
    for (size_t n = 0; n < whole.size(); n++)
        for (char value : {'\0', '\t', '\n', '\x80', '\xFF', '9'}) {
            std::string changed = whole;
            changed[n] = value;
            Places any(fresh(L"changed.txt", &changed));
            const double one = any.of(L"C:\\g\\1.mp3", 3600), two = any.of(L"C:\\g\\2.mp3", 3600);
            if ((n >= good1.size() && one != 100) || (n < good1.size() - 1 && two != 200))
                kept = false;
        }
    CHECK(kept, "one changed byte to lose no other line");
}

static size_t peak_memory() {
    PROCESS_MEMORY_COUNTERS m{};
    GetProcessMemoryInfo(GetCurrentProcess(), &m, sizeof m);
    return m.PeakPagefileUsage;
}

static void huge() {
    const std::string good = line(5, 100, 3600, "C:\\g\\1.mp3");
    const Str file = fresh(L"huge.txt", &good);
    HANDLE h = CreateFileW(file.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    LARGE_INTEGER size;
    size.QuadPart = 256 << 20;  // the rest is zeros
    CHECK(SetFilePointerEx(h, size, nullptr, FILE_BEGIN) && SetEndOfFile(h), "a 256 MB file for the test");
    CloseHandle(h);
    const size_t before = peak_memory();
    Places p(file);
    const size_t used = peak_memory() - before;
    printf("     a places.txt of 256 MB: %zu KB more memory at most\n", used >> 10);
    CHECK(used < 32 << 20, "bounded memory for a huge file");
    CHECK(p.of(L"C:\\g\\1.mp3", 3600) == 100, "the good line at its start");
    DeleteFileW(file.c_str());

    std::string noise(3 << 20, 0);
    unsigned seed = 1;
    for (char& c : noise) c = char((seed = seed * 1103515245 + 12345) >> 16);
    Places q(fresh(L"noise.txt", &noise));
    CHECK(q.of(L"C:\\g\\1.mp3", 3600) == 0, "a foreign file to be taken without a fault");
}

static void failures() {
    const std::string old = line(5, 100, 3600, "C:\\g\\1.mp3");
    const Str file = fresh(L"fail.txt", &old);
    const Str one = L"C:\\g\\1.mp3", two = L"C:\\g\\2.mp3";
    {
        Places p(file);
        p.put(two, 200, 3600);
        disk_full = 1;
        CHECK(!p.save(), "save to say that the disk is full");
        disk_full = 0;
        CHECK(get(file) == old && !exists(file + L".tmp"), "a full disk to keep the old file, and no half one");
        rename_fails = 1;
        CHECK(!p.save() && get(file) == old && !exists(file + L".tmp"), "the old file kept when it cannot be replaced");
        rename_fails = 0;
        CHECK(p.save() && lines(file) == 2, "the next save to write what was not written");
    }
    put(file + L".tmp", "5\t9");  // left by a crash
    Places after(file);
    CHECK(after.of(one, 3600) == 100 && after.of(two, 3600) == 200, "a half written temporary file to be ignored");
    after.put(two, 201, 3600);
    CHECK(after.save() && !exists(file + L".tmp"), "and written over");

    // Held by another program: nothing is known, and it must not be written over
    put(file, old);
    HANDLE held = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    Places p(file);
    CHECK(p.of(one, 3600) == 0, "a file that cannot be read to give nothing");
    p.put(two, 200, 3600);
    CHECK(!p.save(), "no save over a file that could not be read");
    CloseHandle(held);
    CHECK(get(file) == old, "the file as it was");
    CHECK(p.save() && lines(file) == 2 && p.of(one, 3600) == 100 && p.of(two, 3600) == 200,
          "once it can be read, both in it");

    // Dropped while the file could not be read: it must not come back with the next save
    put(file, old + line(6, 200, 3600, "C:\\g\\2.mp3"));
    for (int how = 0; how < 2; how++) {  // by drop(), and by put() of a finished file
        HANDLE busy = CreateFileW(file.c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
        Places late(file);
        if (how) late.put(two, 3590, 3600);
        else late.drop(one);
        CHECK(!late.save(), "nothing written while the file is held");
        CloseHandle(busy);
        CHECK(late.save() && late.of(how ? two : one, 3600) == 0, "a place dropped meanwhile to stay dropped");
        Places then(file);
        CHECK(then.of(how ? two : one, 3600) == 0 && (how || then.of(two, 3600) == 200), "also after a restart, and no other");
    }
    CHECK(!exists(file), "with both dropped, no file");

    // A damaged date far ahead must not make later places unreadable
    for (long long date : {(1ll << 62) - 1, (1ll << 60) - 1}) {
        put(file, line(date, 100, 3600, "C:\\g\\1.mp3"));
        Places far_ahead(file);
        far_ahead.put(two, 200, 3600);
        CHECK(far_ahead.save(), "save to work");
        Places then(file);
        CHECK(then.of(two, 3600) == 200, "a new place to be read again beside a date far ahead");
    }

    CreateDirectoryW((dir + L"\\a folder.txt").c_str(), nullptr);
    Places folder(dir + L"\\a folder.txt");
    folder.put(one, 100, 3600);
    CHECK(!folder.save(), "a folder in its place to be a failed save, no more");
    Places nowhere(dir + L"\\missing\\places.txt");
    nowhere.put(one, 100, 3600);
    CHECK(!nowhere.save(), "a missing data folder to be a failed save, no more");
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    huge();  // first, while the peak of memory is still low
    rules();
    names_and_disk();
    newest();
    damaged();
    failures();
    return finish("places_test");
}
