// run.ps1: fast links core cue tags
// New files in the folder shown (watch.cpp): the timing by hand-worked values, then real folders under the test's own
// folder, with short waits passed in. Usage: watch_test.exe <temp folder> <samples> [cpu: measures 10 s of watching]
#include <windows.h>
#include <atomic>
#include <string>
static std::atomic<int> armed{0}, refused{0}, woke{0}, ended{0}, hang_timed_out{0};
// 0: the real answer. For the drive letter, asked before anything is opened, and for the volume of the open folder
static std::atomic<unsigned> stand_in_letter{0}, stand_in_volume{0};
static unsigned test_drive_type(const wchar_t* root) {
    const unsigned stand_in = wcslen(root) <= 3 ? stand_in_letter.load() : stand_in_volume.load();
    return stand_in ? stand_in : GetDriveTypeW(root);
}
static std::atomic<int> stand_in_bus{-1};
static HANDLE hanging, let_go;
static void test_opening(const std::wstring& folder) {
    if (folder.size() < 4 || folder.compare(folder.size() - 4, 4, L"hang")) return;
    SetEvent(hanging);
    if (WaitForSingleObject(let_go, 20000) != WAIT_OBJECT_0) hang_timed_out = 1;  // the caller waited for this thread
}
// While a new file is being asked about, another program opens it to write: once, when the test says so
static std::atomic<bool> open_meanwhile{false}, fail_wait{false};
static std::atomic<unsigned> stand_in_oplock{0};
static HANDLE other_program;
static DWORD WINAPI opens_to_write(void* path) {
    HANDLE h = CreateFileW(static_cast<std::wstring*>(path)->c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    const DWORD why = h == INVALID_HANDLE_VALUE ? GetLastError() : 0;
    if (!why) CloseHandle(h);
    return why;
}
static void test_looking(const std::wstring& path) {
    if (!open_meanwhile.exchange(false)) return;
    static std::wstring kept;
    kept = path;
    other_program = CreateThread(nullptr, 0, opens_to_write, &kept, 0, nullptr);
    WaitForSingleObject(other_program, 200);  // Windows may let it wait until the file is closed here
}
#define WATCH_LOOKING(path) test_looking(path)
#define WATCH_OPLOCK(why) (stand_in_oplock ? stand_in_oplock.load() : (why))
#define WATCH_WAIT(count, handles, ms) (fail_wait.exchange(false) ? WAIT_FAILED : WaitForMultipleObjects(count, handles, FALSE, ms))
#define WATCH_OPENING(folder) test_opening(folder)
#define WATCH_ARMED(watching) (watching ? armed : refused)++
#define WATCH_WOKE() woke++
#define WATCH_ENDED() ended++
#define WATCH_DRIVE_TYPE(root) test_drive_type(root)
#define WATCH_BUS(bus) (stand_in_bus >= 0 ? unsigned(stand_in_bus.load()) : (bus))
#include "../src/watch.cpp"
#include "check.h"

using namespace check;

static Str dir;
static HWND window;

// ---------------------------------------------------------------- the timing, with a clock of the test's own

static Look state = Look::free;
static int looks;
static bool step(Notices& n, ULONGLONG now) {
    return n.step(now, [](const Str&) { looks++; return state; });
}

static void timing() {
    const WatchTiming t;
    CHECK(t.quiet == 1000 && t.every == 5000 && t.unfinished == 10000 && t.look == 5000 && t.give_up == 3600000,
          "1 s of quiet, 5 s between notices, 10 s for an unfinished file, then every 5 s for an hour");
    {
        Notices n(t);
        CHECK(n.next() == NEVER, "nothing to do, and so no waking, until something changes");
        state = Look::free;
        n.came(L"a.mp3", 100000);
        CHECK(n.next() == 101000 && !step(n, 100999), "nothing until 1 s after the change");
        CHECK(step(n, 101000), "a new file to be told after 1 s of quiet");
        CHECK(n.next() == NEVER && !step(n, 200000), "told once");
    }
    {
        Notices n(t);
        n.went(L"a.mp3", 100000), n.went(L"b.mp3", 100500), n.other(100900);
        CHECK(n.next() == 101900 && !step(n, 101899) && step(n, 101900), "the 1 s to count from the last change");
        n.went(L"c.mp3", 102000);
        CHECK(!step(n, 103000) && n.next() == 106900 && !step(n, 106899), "no second notice within 5 s");
        CHECK(step(n, 106900), "and it comes when the 5 s are over");
    }
    {
        Notices n(t);
        ULONGLONG now = 100000, told_at = 0;
        for (; now < 140000 && !told_at; now += 900) {
            n.went(L"x.mp3", now);
            if (step(n, now)) told_at = now;
        }
        CHECK(told_at >= 130000 && told_at < 131000, "changes that never pause to be told after 30 s");
    }
    {
        Notices n(t);  // a file that is being written for a long time
        state = Look::busy;
        n.came(L"rec.wav", 0);
        bool early = false;
        for (ULONGLONG now = n.next(); now < 10000; now = n.next()) early = step(n, now) || early;
        CHECK(!early && n.next() == 10000, "a file being written not to be told before 10 s, but looked at until then");
        CHECK(step(n, 10000), "told after 10 s though not finished");
        CHECK(n.next() == 15000 && !step(n, 15000) && n.next() == 20000, "then looked at every 5 s, without a notice");
        state = Look::free;
        CHECK(step(n, 20000), "told once more when it is finished");
        CHECK(n.next() == NEVER, "and then no longer followed");
    }
    {
        Notices n(t);
        state = Look::busy;
        n.came(L"a.flac", 0);
        CHECK(!step(n, 1000) && n.next() == 2000, "looked at again after 1 s");
        state = Look::free;
        CHECK(step(n, 2000) && n.next() == NEVER, "told as soon as it can be opened, when that is before 10 s");
    }
    {
        Notices n(t);
        state = Look::busy, looks = 0;
        n.came(L"rec.wav", 0);
        int notices = 0;
        ULONGLONG last = 0;
        for (int i = 0; i < 100000 && n.next() != NEVER; i++) last = n.next(), notices += step(n, last);
        CHECK(n.next() == NEVER && notices == 1, "a file that is never finished to be told once and then given up");
        CHECK(last >= 3600000 && last <= 3605000, "given up after an hour");
    }
    {
        Notices n(t);
        state = Look::busy;
        n.came(L"song.wav", 0), step(n, 1000);
        n.went(L"song.wav", 1500);
        looks = 0;
        CHECK(step(n, 2500) && !looks && n.next() == NEVER, "a file that went again no longer to be looked at");
        state = Look::gone;
        n.came(L"b.wav", 10000);
        CHECK(!step(n, 11000) && n.next() == NEVER, "a file found to be gone dropped; its going is told by its own note");
    }
    {
        Notices n(t);
        CHECK(n.next() == NEVER, "nothing before later()");
        n.later(100000);
        CHECK(n.next() == 105000 && !step(n, 104999) && step(n, 105000) && n.next() == NEVER, "later(): one notice after 5 s");
        n.untold();
        CHECK(n.next() == 110000 && step(n, 110000), "a notice that could not be sent to be sent again");
    }
    {
        Notices n(t);
        state = Look::busy, looks = 0;
        for (int i = 0; i < 1000; i++) n.came(std::to_wstring(i) + L".mp3", 0);
        CHECK(step(n, 1000), "more new files than can be followed to be told at once");
        CHECK(looks == 256, "no more than 256 followed");
    }
    {
        Notices n(t);  // 300 files in quick succession, then one that takes long
        ULONGLONG now = 0;
        for (int i = 0; i < 300; i++, now += 50) n.came(std::to_wstring(i) + L".mp3", now);
        n.came(L"long.wav", now);
        bool writing = true;
        int looked = 0;
        auto look = [&](const Str& name) {
            if (name != L"long.wav") return Look::free;
            looked++;
            return writing ? Look::busy : Look::free;
        };
        while (n.next() < now + 60000) n.step(n.next(), look);
        CHECK(looked > 1, "a file that came after 300 others to be followed");
        writing = false;
        int after = 0;
        while (n.next() != NEVER) after += n.step(n.next(), look);
        CHECK(after == 1, "and told when it is finished");
    }
    {
        Notices n(t);
        state = Look::unknown;
        n.came(L"a.wav", 0);
        CHECK(!step(n, 1000) && n.next() == 10000, "where the drive cannot say, nothing before 10 s");
        CHECK(step(n, 10000) && n.next() == NEVER, "then told once, and not followed");
    }
}

static void names() {
    for (const wchar_t* yes : {L"a.mp3", L"A.FLAC", L"x\\y\\z.opus", L"album.cue", L"SONG~1.FLA", L"SONG~1.OPU", L".hidden.mp3",
                               L"a.part.mp3"})
        CHECK(listed(yes), "a name Wasabi lists");
    for (const wchar_t* no : {L"a.txt", L"a.wav.part", L"rec.1234.part", L"noext", L"a.m3u", L"cover.jpg", L"song.fla", L"x.tmp",
                              L".git\\a.mp3", L"$RECYCLE.BIN\\a.mp3", L"m\\.cache\\a.wav"})
        CHECK(!listed(no), "a name Wasabi does not list");
    CHECK(passed_over(L".git", true) && passed_over(L"a\\$x", true) && !passed_over(L"a\\b.c", true), "folders the scan passes over");
    for (unsigned bus : {BusTypeUsb, BusType1394, BusTypeSd, BusTypeMmc, BusTypeiScsi, BusTypeFibre, BusTypeUnknown})
        CHECK(!built_in(bus), "USB, FireWire, cards and drives over a network not to be watched");
    for (unsigned bus : {BusTypeSata, BusTypeNvme, BusTypeRAID, BusTypeSas, BusTypeAta})
        CHECK(built_in(bus), "built-in drives to be watched");
}

// ---------------------------------------------------------------- real folders

static int count() {  // the notices that have arrived
    MSG m;
    int n = 0;
    while (PeekMessageW(&m, window, WM_FOLDER, WM_FOLDER, PM_REMOVE)) n++;
    return n;
}
static bool told(DWORD ms = 15000) {  // one or more notices within this time
    const ULONGLONG until = GetTickCount64() + ms;
    for (;;) {
        if (count()) return true;
        const ULONGLONG now = GetTickCount64();
        if (now >= until) return false;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, DWORD(until - now), QS_POSTMESSAGE);
    }
}
// Nothing for a while. Long beside the short waits below; were the machine slow, this could only miss a fault
static bool silent() { return !told(700); }
static void settle() {  // until the notices of what was just done are over
    while (told(700)) {}
}

static bool reaches(std::atomic<int>& number, int want) {
    for (int i = 0; i < 1500 && number < want; i++) Sleep(10);
    return number >= want;
}

static WatchTiming quick() {
    WatchTiming t;
    t.quiet = 100, t.every = 200, t.unfinished = 600, t.look = 150, t.again = 200;
    return t;
}

static bool start_watching(FolderWatch& w, const Str& folder, bool deep) {
    const int before = armed, no = refused;
    w.watch(folder, deep);
    for (int i = 0; i < 1500 && armed == before && refused == no; i++) Sleep(10);
    return armed > before;
}

static Str make(const Str& name) {
    const Str path = dir + L"\\" + name;
    CreateDirectoryW(path.c_str(), nullptr);
    return path;
}
static bool rename(const Str& from, const Str& to) { return MoveFileExW(from.c_str(), to.c_str(), 0); }
static bool remove_file(const Str& path) { return DeleteFileW(path.c_str()); }

static void files() {
    const Str shown = make(L"shown"), outside = make(L"outside");
    FolderWatch w(window, quick());
    CHECK(start_watching(w, shown, false), "a folder on this PC's own drive to be watched");

    woke = 0;
    CHECK(silent() && woke == 0, "a watch with nothing to tell not to wake at all");

    put(shown + L"\\a.mp3", "x");
    CHECK(told(), "a new file");
    settle();
    CHECK(rename(shown + L"\\a.mp3", shown + L"\\b.mp3") && told(), "a renamed file");
    settle();
    CHECK(remove_file(shown + L"\\b.mp3") && told(), "a deleted file");
    settle();

    put(shown + L"\\notes.txt", "x"), put(shown + L"\\b.wav.part", "x"), put(shown + L"\\c.123.part", "x");
    CreateDirectoryW((shown + L"\\inner").c_str(), nullptr);
    put(shown + L"\\inner\\deeper.mp3", "x");
    CHECK(silent(), "nothing for other files, part files or what is in subfolders that are not shown");
    put(shown + L"\\a.mp3", "x"), settle();
    put(shown + L"\\a.mp3", "new content");
    CHECK(silent(), "nothing for a file that only changes");

    CHECK(rename(shown + L"\\c.123.part", shown + L"\\c.wav") && told(), "a part file that gets its name");
    settle();

    // Held open by a writer
    const ULONGLONG from = GetTickCount64();
    HANDLE writer = CreateFileW((shown + L"\\rec.wav").c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, CREATE_NEW, 0, nullptr);
    CHECK(writer != INVALID_HANDLE_VALUE && told(), "a file being written, after the time for that");
    CHECK(GetTickCount64() - from >= 550, "and not before it");
    CHECK(silent(), "no more while it is written");
    DWORD done = 0;
    CHECK(WriteFile(writer, "data", 4, &done, nullptr), "the writer not to be disturbed");
    CloseHandle(writer);
    CHECK(told(), "told again when it is finished");
    settle();

    w.later();
    CHECK(told(), "later() to ask again");
    CHECK(silent(), "and only once");

    const int was = armed;
    w.watch(shown, false);
    put(shown + L"\\d.mp3", "x");
    CHECK(told() && armed == was, "the same folder again to change nothing");
    settle();

    const Str other = make(L"other");
    CHECK(start_watching(w, other, false), "another folder");
    put(shown + L"\\e.mp3", "x");
    CHECK(silent(), "the folder left behind no longer to be watched");
    put(other + L"\\e.mp3", "x");
    CHECK(told(), "the new one is");
    const int before = ended;
    w.watch(L"", false);
    CHECK(reaches(ended, before + 1), "no folder: the thread ends");
    put(other + L"\\f.mp3", "x");
    CHECK(silent(), "and nothing is told");
    w.later();
}

static void subfolders() {
    const Str shown = make(L"deep"), outside = make(L"elsewhere");
    CreateDirectoryW((shown + L"\\sub").c_str(), nullptr);
    CreateDirectoryW((outside + L"\\album").c_str(), nullptr);
    put(outside + L"\\album\\1.mp3", "x");
    FolderWatch w(window, quick());
    CHECK(start_watching(w, shown, true), "a folder with its subfolders");
    put(shown + L"\\sub\\a.mp3", "x");
    CHECK(told(), "a new file in a subfolder");
    settle();
    CHECK(rename(outside + L"\\album", shown + L"\\album") && told(), "a folder moved in, of whose files no note comes");
    settle();
    CHECK(rename(shown + L"\\album", shown + L"\\album 2") && told(), "a renamed folder");
    settle();
    CHECK(rename(shown + L"\\album 2", outside + L"\\album") && told(), "a folder moved away");
    settle();
    CreateDirectoryW((shown + L"\\.git").c_str(), nullptr);
    put(shown + L"\\.git\\a.mp3", "x"), put(shown + L"\\sub\\x.txt", "x");
    CHECK(silent(), "nothing for folders the scan passes over, or other files");
    CHECK(start_watching(w, shown, false), "the same folder without its subfolders is watched anew");
    put(shown + L"\\sub\\b.mp3", "x");
    CHECK(silent(), "and no longer tells of them");
}

static void deleted_and_overflow() {
    const Str shown = make(L"to be deleted");
    FolderWatch w(window, quick());
    CHECK(start_watching(w, shown, true), "a folder that will be deleted");
    CHECK(RemoveDirectoryW(shown.c_str()), "Windows to let the watched folder be deleted");
    CHECK(told(), "a deleted watched folder to be told");
    CHECK(!exists(shown), "and really gone, not held by the watch");
    woke = 0;
    CHECK(silent() && woke == 0, "no waking after that");
    w.later();
    CHECK(told(), "later() still to work");
    make(L"to be deleted");
    CHECK(start_watching(w, shown, true), "the same folder, made again, to be watched anew");
    put(shown + L"\\a.mp3", "x");
    CHECK(told(), "and to tell again");

    WatchTiming small = quick();
    small.buffer = 32;  // no note with a name of this length fits
    FolderWatch o(window, small);
    const Str crowd = make(L"crowd");
    CHECK(start_watching(o, crowd, false), "a folder with no room for notes");
    settle();
    for (int i = 0; i < 100; i++) put(crowd + L"\\a long name that is not listed " + std::to_wstring(i) + L".txt", "x");
    CHECK(told(), "after an overflow one notice, although no name could be read");
    settle();
    put(crowd + L"\\one more long name after the overflow.txt", "x");
    CHECK(told(), "and the watching goes on");
}

static void not_watched() {
    const Str shown = make(L"refused");
    FolderWatch w(window, quick());
    stand_in_bus = BusTypeUsb;
    CHECK(!start_watching(w, shown, false), "a USB drive that calls itself fixed not to be watched");
    stand_in_bus = -1;
    for (unsigned type : {DRIVE_REMOVABLE, DRIVE_REMOTE, DRIVE_CDROM}) {
        stand_in_letter = type;
        CHECK(!start_watching(w, shown, false), "removable, network and CD drive letters not to be opened");
        stand_in_letter = 0, stand_in_volume = type;
        CHECK(!start_watching(w, shown, false), "nor a folder that turns out to lie on such a drive");
        stand_in_volume = 0;
    }
    CHECK(!start_watching(w, L"\\\\localhost\\no such share\\music", true), "a share not to be watched");
    CHECK(!start_watching(w, dir + L"\\does not exist", true), "a missing folder not to be watched");
    put(shown + L"\\a.mp3", "x");
    CHECK(silent(), "and nothing is told of any of these");
    CHECK(start_watching(w, shown, false), "after a refusal the same folder is tried again");
}

static void hanging_drive() {
    const Str hang = make(L"hang"), other = make(L"beside");
    hanging = CreateEventW(nullptr, TRUE, FALSE, nullptr), let_go = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const int before = ended;
    {
        FolderWatch w(window, quick());
        w.watch(hang, false);
        CHECK(WaitForSingleObject(hanging, 15000) == WAIT_OBJECT_0, "the thread to be stuck at the drive");
        w.later();
        CHECK(start_watching(w, other, false), "another folder watched while the first still hangs");
        put(other + L"\\a.mp3", "x");
        CHECK(told(), "and it tells");
        w.watch(hang, false);
    }  // destroyed while a thread hangs
    SetEvent(let_go);
    CHECK(reaches(ended, before + 3), "all threads to end once the drive answers");
    CHECK(!hang_timed_out, "watch() and the destructor to have returned without waiting for the drive");
}

static void moved_away() {
    for (bool deep : {false, true}) {
        const Str holder = make(deep ? L"holder deep" : L"holder"), shown = holder + L"\\shown", bin = make(deep ? L"bin deep" : L"bin");
        CreateDirectoryW(shown.c_str(), nullptr);
        FolderWatch w(window, quick());
        CHECK(start_watching(w, shown, deep), "a folder that will be moved");
        CreateDirectoryW((holder + L"\\beside").c_str(), nullptr);
        CHECK(rename(holder + L"\\beside", holder + L"\\beside 2"), "a folder beside it can be renamed");
        CHECK(RemoveDirectoryW((holder + L"\\beside 2").c_str()) && silent(), "and nothing is told of those");
        CHECK(rename(shown, holder + L"\\SHOWN") && silent(), "nor of a new way of writing its name");
        put(shown + L"\\a.mp3", "x");
        CHECK(told(), "it is still watched");
        settle();
        CHECK(rename(shown, bin + L"\\shown") && told(), "moved away, as to the Recycle Bin: told");
        CHECK(!start_watching(w, shown, deep), "nothing at that path to watch");
        CreateDirectoryW(shown.c_str(), nullptr);
        CHECK(start_watching(w, shown, deep), "a new folder at the same path to be watched");
        put(shown + L"\\b.mp3", "x");
        CHECK(told(), "and it tells");
        settle();
        CHECK(rename(shown, holder + L"\\renamed") && told(), "a renamed watched folder to be told");
        CreateDirectoryW(shown.c_str(), nullptr);
        CHECK(start_watching(w, shown, deep), "and its old name to be watched anew");
        CHECK(rename(shown, bin + L"\\again") && told(), "moved away once more");
        CHECK(remove_file(holder + L"\\renamed\\b.mp3"), "tidy");
        CHECK(RemoveDirectoryW((holder + L"\\renamed").c_str()) && RemoveDirectoryW(holder.c_str()) && !exists(holder),
              "the folder that held it can be deleted, and is not held");
    }
}

static void other_programs() {
    const Str shown = make(L"others");
    FolderWatch w(window, quick());
    CHECK(start_watching(w, shown, false), "watching");
    open_meanwhile = true;
    put(shown + L"\\a.wav", "x");
    CHECK(told(), "the new file to be told");
    settle();
    DWORD code = 1;
    CHECK(other_program && WaitForSingleObject(other_program, 15000) == WAIT_OBJECT_0 && GetExitCodeThread(other_program, &code) && !code,
          "another program that opens it to write while it is asked about not to be refused");

    // A drive that cannot answer
    stand_in_oplock = ERROR_INVALID_FUNCTION;
    const ULONGLONG from = GetTickCount64();
    put(shown + L"\\b.wav", "x");
    CHECK(told() && GetTickCount64() - from >= 550, "there a new file is told after the time for an unfinished one");
    CHECK(silent(), "and once");
    stand_in_oplock = 0;

    const int before = ended;
    fail_wait = true;
    w.later();
    CHECK(reaches(ended, before + 1), "a failed wait to end the thread");
    CHECK(start_watching(w, shown, false), "and the same folder to be watched anew when asked");
}

static void nothing_left() {
    const Str shown = make(L"many");
    DWORD before = 0, after = 0;
    int from = ended;
    { FolderWatch w(window, quick()); start_watching(w, shown, true); }
    reaches(ended, from + 1), Sleep(100);
    GetProcessHandleCount(GetCurrentProcess(), &before);
    from = ended;
    {
        FolderWatch w(window, quick());
        for (int i = 0; i < 50; i++) start_watching(w, shown, i & 1);
    }
    CHECK(reaches(ended, from + 50), "every thread to end");
    Sleep(100);
    GetProcessHandleCount(GetCurrentProcess(), &after);
    printf("     handles before and after 50 watches: %lu, %lu\n", before, after);
    CHECK(after < before + 20, "no handles left behind");
}

// What Windows does with the folders above and below a watched one; printed, as other versions may differ
static void renaming() {
    const Str top = make(L"top"), mid = top + L"\\mid", shown = mid + L"\\shown";
    CreateDirectoryW(mid.c_str(), nullptr), CreateDirectoryW(shown.c_str(), nullptr), CreateDirectoryW((shown + L"\\sub").c_str(), nullptr);
    FolderWatch w(window, quick());
    CHECK(start_watching(w, shown, true), "watching for the renaming test");
    const bool below = rename(shown + L"\\sub", shown + L"\\sub 2");
    const bool above = rename(mid, top + L"\\mid 2");
    if (above) rename(top + L"\\mid 2", mid);
    const bool self = rename(shown, mid + L"\\shown 2");
    if (self) rename(mid + L"\\shown 2", shown);
    printf("     while watched, renaming works: a subfolder %d, the folder above %d, the folder itself %d\n", below, above, self);
    CHECK(below, "a subfolder of the watched one can be renamed");
    const int before = ended;
    w.watch(L"", false);
    CHECK(reaches(ended, before + 1), "the thread to end");
    CHECK(rename(mid, top + L"\\mid 2"), "the folder above can be renamed once the watch has ended");
}

static void cpu() {
    const Str shown = make(L"cpu");
    FolderWatch w(window);
    CHECK(start_watching(w, shown, true), "watching for the measurement");
    auto used = [] {
        FILETIME a, b, k, u;
        GetProcessTimes(GetCurrentProcess(), &a, &b, &k, &u);
        return (ULONGLONG(k.dwLowDateTime) + u.dwLowDateTime) / 10000.0;
    };
    Sleep(500);
    ULONG64 cycles = 0, after = 0;
    QueryProcessCycleTime(GetCurrentProcess(), &cycles);
    const double from = used();
    woke = 0;
    Sleep(10000);
    QueryProcessCycleTime(GetCurrentProcess(), &after);
    printf("     10 s of watching: %.3f ms CPU, %llu cycles in the whole process, %d wakes\n", used() - from, after - cycles, woke.load());
}

struct Case { const wchar_t* name; void (*run)(); };
static const Case CASES[] = {{L"files", files}, {L"subfolders", subfolders}, {L"deleted", deleted_and_overflow},
                             {L"refused", not_watched}, {L"hanging", hanging_drive}, {L"moved", moved_away},
                             {L"others", other_programs}, {L"left", nothing_left}, {L"renaming", renaming}};

static void side_by_side() {
    wchar_t self[1024] = {};
    GetModuleFileNameW(nullptr, self, 1024);
    struct Child { HANDLE process; Str log; } children[std::size(CASES)] = {};
    for (size_t i = 0; i < std::size(CASES); i++) {
        const Str folder = make(CASES[i].name), log = folder + L".log";
        SECURITY_ATTRIBUTES inherited{sizeof inherited, nullptr, TRUE};
        HANDLE out = CreateFileW(log.c_str(), GENERIC_WRITE, FILE_SHARE_READ, &inherited, CREATE_ALWAYS, 0, nullptr);
        STARTUPINFOW how{};
        how.cb = sizeof how, how.dwFlags = STARTF_USESTDHANDLES, how.hStdOutput = how.hStdError = out;
        PROCESS_INFORMATION made{};
        Str command = L"\"" + Str(self) + L"\" \"" + folder + L"\" x " + CASES[i].name;
        CHECK(CreateProcessW(self, command.data(), nullptr, nullptr, TRUE, 0, nullptr, nullptr, &how, &made), "a case to start");
        CloseHandle(out), CloseHandle(made.hThread);
        children[i] = {made.hProcess, log};
    }
    for (size_t i = 0; i < std::size(CASES); i++) {
        DWORD code = 1;
        if (WaitForSingleObject(children[i].process, 90000) != WAIT_OBJECT_0) TerminateProcess(children[i].process, 1);
        else GetExitCodeProcess(children[i].process, &code);
        CloseHandle(children[i].process);
        printf("%s", get(children[i].log).c_str());
        CHECK(!code, "every case to pass");
    }
}

int wmain(int argc, wchar_t** argv) {
    dir = start(argc, argv);
    window = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, nullptr, nullptr);
    if (argc > 3 && !wcscmp(argv[3], L"cpu")) {
        cpu();
        return finish("watch_test");
    }
    if (argc > 3)
        for (const Case& one : CASES)
            if (!wcscmp(argv[3], one.name)) {
                one.run();
                char name[64];
                snprintf(name, sizeof name, "watch_test %ls", one.name);
                return finish(name);
            }
    timing();
    names();
    side_by_side();
    return finish("watch_test");
}
