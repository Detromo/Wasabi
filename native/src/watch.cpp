// One sleeping thread for each watched folder. It alone touches the drive, so that a drive that hangs holds up nothing;
// a thread that is no longer wanted is told to end and left to do so.
#include "watch.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <vector>

#ifndef WATCH_OPENING  // the test stands in these places
#define WATCH_OPENING(folder)  // the thread is about to touch the drive
#define WATCH_ARMED(watching)  // changes are seen from now on, or this folder is not watched
#define WATCH_WOKE()
#define WATCH_ENDED()
#define WATCH_DRIVE_TYPE(root) GetDriveTypeW(root)
#define WATCH_BUS(bus) (bus)
#define WATCH_LOOKING(path)  // a new file is being asked about, and is still open here
#define WATCH_OPLOCK(why) (why)
#define WATCH_WAIT(count, handles, ms) WaitForMultipleObjects(count, handles, FALSE, ms)
#endif

namespace {

constexpr ULONGLONG NEVER = ~0ull;
constexpr size_t MOST_FRESH = 256;  // new files followed until they are finished

enum class Look { free, busy, gone, unknown };

// When to tell the window. No clock and no drive of its own: both are passed in
class Notices {
public:
    explicit Notices(const WatchTiming& t) : timing(t) {}

    void came(const Str& name, ULONGLONG now) {
        forget(name);
        if (fresh.size() >= MOST_FRESH) {  // no longer followed, so told as it is
            fresh.erase(fresh.begin());
            owed = true;
        }
        fresh.push_back({name, now, now, false});
        stir(now);
    }
    void went(const Str& name, ULONGLONG now) {
        forget(name);
        other(now);
    }
    void other(ULONGLONG now) {  // a change with no file to follow
        owed = true;
        stir(now);
    }
    void later(ULONGLONG now) { again = now + timing.again; }
    void untold() { owed = true; }  // the notice could not be sent

    // When step() next has something to do; NEVER: not until something changes
    ULONGLONG next() const {
        if (moving) return std::min(again, settled());
        ULONGLONG at = again;
        for (const Fresh& one : fresh) at = std::min(at, one.at);
        if (owed) at = std::min(at, told == NEVER ? 0 : told + timing.every);
        return at;
    }

    // true: tell the window now. look(name) says whether the file is still being written
    template <class F> bool step(ULONGLONG now, F&& look) {
        if (now >= again) owed = true, again = NEVER;
        if (moving && now < settled()) return false;
        moving = false;
        for (size_t i = 0; i < fresh.size();) {
            Fresh& one = fresh[i];
            if (now < one.at) { i++; continue; }
            const Look found = look(one.name);
            bool keep = found == Look::busy;
            if (found == Look::free) owed = true;
            else if (found == Look::unknown) {  // the drive cannot say: told once, after the time for an unfinished file
                keep = !one.told && now < one.since + timing.unfinished;
                if (keep) one.at = one.since + timing.unfinished;
                else owed = owed || !one.told;
            } else if (keep && !one.told) {
                if (now >= one.since + timing.unfinished) one.told = owed = true, one.at = now + timing.look;
                else one.at = std::min(now + timing.quiet, one.since + timing.unfinished);
            } else if (keep) {
                keep = now < one.since + timing.give_up;
                one.at = now + timing.look;
            }
            if (keep) i++;
            else fresh.erase(fresh.begin() + i);
        }
        if (!owed || (told != NEVER && now < told + timing.every)) return false;
        owed = false, told = now;
        return true;
    }

private:
    struct Fresh {
        Str name;
        ULONGLONG since, at;  // at: when to look next
        bool told;
    };
    void forget(const Str& name) {
        for (size_t i = 0; i < fresh.size(); i++)
            if (fresh[i].name == name) { fresh.erase(fresh.begin() + i); return; }
    }
    void stir(ULONGLONG now) {
        if (!moving) first = now, moving = true;
        last = now;
    }
    ULONGLONG settled() const { return std::min(last + timing.quiet, first + timing.most); }

    const WatchTiming timing;
    std::vector<Fresh> fresh;
    ULONGLONG first = 0, last = 0, told = NEVER, again = NEVER;
    bool moving = false, owed = false;
};

// Inside a folder that the scan passes over, as walk_folder in core.cpp does; whole: the name is a folder itself
bool passed_over(const Str& name, bool whole) {
    for (size_t from = 0, end; from < name.size(); from = end + 1) {
        end = name.find(L'\\', from);
        if (end == Str::npos) {
            if (!whole) break;
            end = name.size();
        }
        if (name[from] == L'.' || name[from] == L'$') return true;
    }
    return false;
}

bool listed(const Str& name) {  // a file Wasabi shows in a folder
    if (passed_over(name, false)) return false;
    if (is_audio(name)) return true;
    const size_t dot = name.find_last_of(L'.');
    if (dot == Str::npos) return false;
    const wchar_t* ending = name.c_str() + dot;
    // Windows may give the short name, and that of .flac and .opus ends in three letters
    return !_wcsicmp(ending, L".cue") || (name.find(L'~') != Str::npos && (!_wcsicmp(ending, L".fla") || !_wcsicmp(ending, L".opu")));
}

bool built_in(unsigned bus) {  // not USB, FireWire, memory cards or a server
    for (unsigned one : {BusTypeScsi, BusTypeAtapi, BusTypeAta, BusTypeRAID, BusTypeSas, BusTypeSata, BusTypeVirtual,
                         BusTypeFileBackedVirtual, BusTypeSpaces, BusTypeNvme})
        if (bus == one) return true;
    return false;
}

// Is the open folder on a drive of the PC's own? Asked of the handle, so that links and mounted folders count as what
// they lead to. A share has no volume name and so is refused
bool on_own_drive(HANDLE folder) {
    Str volume(32768, 0);
    const DWORD size = GetFinalPathNameByHandleW(folder, volume.data(), DWORD(volume.size()), VOLUME_NAME_GUID);
    if (!size || size >= volume.size()) return false;
    const size_t brace = volume.find(L'}');
    if (brace == Str::npos) return false;
    volume.resize(brace + 1);
    if (WATCH_DRIVE_TYPE((volume + L"\\").c_str()) != DRIVE_FIXED) return false;
    HANDLE drive = CreateFileW(volume.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (drive == INVALID_HANDLE_VALUE) return false;
    STORAGE_PROPERTY_QUERY query{};  // StorageDeviceProperty, the standard query
    alignas(8) unsigned char answer[1024] = {};
    DWORD got = 0;
    const bool ok = DeviceIoControl(drive, IOCTL_STORAGE_QUERY_PROPERTY, &query, sizeof query, answer, sizeof answer, &got, nullptr);
    CloseHandle(drive);
    const auto* about = reinterpret_cast<const STORAGE_DEVICE_DESCRIPTOR*>(answer);
    return ok && got >= sizeof *about && !about->RemovableMedia && built_in(WATCH_BUS(unsigned(about->BusType)));
}

struct Reader {  // one handle on the folder, with its one request for changes
    HANDLE folder = INVALID_HANDLE_VALUE, done = nullptr;
    OVERLAPPED wait{};
    std::unique_ptr<DWORD[]> buffer;  // Windows wants it aligned for these
    DWORD room = 0;  // bytes
    bool pending = false;

    bool open(const Str& path, unsigned bytes) {
        folder = CreateFileW(path.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                             OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        done = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        room = std::max(bytes, 32u) & ~3u;
        buffer.reset(new DWORD[room / sizeof(DWORD)]);
        return folder != INVALID_HANDLE_VALUE && done;
    }
    bool ask(bool deep, DWORD what) {
        ResetEvent(done);
        wait = OVERLAPPED{};
        wait.hEvent = done;
        pending = ReadDirectoryChangesW(folder, buffer.get(), room, deep, what, nullptr, &wait, nullptr);
        return pending;
    }
    void close() {
        DWORD got = 0;
        if (pending) {  // Windows writes into the buffer until the request has ended
            CancelIoEx(folder, &wait);
            GetOverlappedResult(folder, &wait, &got, TRUE);
            pending = false;
        }
        if (folder != INVALID_HANDLE_VALUE) CloseHandle(folder);
        folder = INVALID_HANDLE_VALUE;
    }
    ~Reader() {
        close();
        if (done) CloseHandle(done);
    }
};

// Does someone else still have the file open? Asked with a filter oplock, which Windows grants only if nobody has, on a
// handle that reads and writes nothing: so no program that wants to write is refused. done: an event for the request
Look ask_about(const Str& path, HANDLE done) {
    HANDLE h = CreateFileW(path.c_str(), FILE_READ_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
    if (h == INVALID_HANDLE_VALUE)
        return GetLastError() == ERROR_FILE_NOT_FOUND || GetLastError() == ERROR_PATH_NOT_FOUND ? Look::gone : Look::unknown;
    OVERLAPPED wait{};
    wait.hEvent = done;
    DWORD got = 0;
    DWORD why = DeviceIoControl(h, FSCTL_REQUEST_FILTER_OPLOCK, nullptr, 0, nullptr, 0, &got, &wait) ? 0 : GetLastError();
    WATCH_LOOKING(path);
    if (why == ERROR_IO_PENDING) {  // granted; given back at once. Windows writes into wait until the request has ended
        CancelIoEx(h, &wait);
        if (GetOverlappedResult(h, &wait, &got, TRUE)) why = ERROR_OPLOCK_NOT_GRANTED;  // someone opened it meanwhile
    }
    CloseHandle(h);
    why = WATCH_OPLOCK(why);
    if (!why || why == ERROR_IO_PENDING) return Look::free;
    return why == ERROR_OPLOCK_NOT_GRANTED ? Look::busy : Look::unknown;
}

bool same_folder(const Str& path, const BY_HANDLE_FILE_INFORMATION& was) {  // is it still what the path leads to?
    HANDLE h = CreateFileW(path.c_str(), 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                           FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    BY_HANDLE_FILE_INFORMATION is{};
    const bool ok = GetFileInformationByHandle(h, &is);
    CloseHandle(h);
    return ok && is.dwVolumeSerialNumber == was.dwVolumeSerialNumber && is.nFileIndexHigh == was.nFileIndexHigh &&
           is.nFileIndexLow == was.nFileIndexLow;
}

}  // namespace

struct FolderWatch::Job {
    const HWND window;
    const Str folder;
    const bool deep;
    const WatchTiming timing;
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE later = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    SRWLOCK lock = SRWLOCK_INIT;  // held only to post, or to say that nothing more is to be posted
    bool stopped = false;
    std::atomic<bool> ended{false};  // nothing is watched any more

    Job(void* w, const Str& f, bool d, const WatchTiming& t) : window(HWND(w)), folder(f), deep(d), timing(t) {}
    ~Job() { CloseHandle(stop), CloseHandle(later); }
};

void FolderWatch::run(Job& job) {
    Reader readers[2];  // files; and, when subfolders are shown, folders, which come with what is in them
    const DWORD what[2] = {FILE_NOTIFY_CHANGE_FILE_NAME, FILE_NOTIFY_CHANGE_DIR_NAME};
    int count = job.deep ? 2 : 1;
    const Str inside = job.folder.empty() || job.folder.back() == L'\\' ? job.folder : job.folder + L"\\";
    WATCH_OPENING(job.folder);
    // Only a drive letter of a fixed drive is even opened: not a share, nor a letter that stands for one
    bool watching = WATCH_DRIVE_TYPE(job.folder.substr(0, 3).c_str()) == DRIVE_FIXED;
    for (int i = 0; watching && i < count; i++)
        watching = WaitForSingleObject(job.stop, 0) != WAIT_OBJECT_0 && readers[i].open(job.folder, job.timing.buffer) &&
                   (i || on_own_drive(readers[i].folder)) && readers[i].ask(job.deep, what[i]);
    // The folder that holds the shown one: only it hears of that one being moved or renamed. A drive's root has none
    Reader above;
    BY_HANDLE_FILE_INFORMATION shown{};
    const size_t slash = job.folder.find_last_of(L"\\/");
    if (watching && job.folder.size() > 3 && slash != Str::npos && slash >= 2 &&
        !(GetFileInformationByHandle(readers[0].folder, &shown) &&
          above.open(job.folder.substr(0, slash == 2 ? 3 : slash), job.timing.buffer) && on_own_drive(above.folder) &&
          above.ask(false, FILE_NOTIFY_CHANGE_DIR_NAME)))
        above.close();  // it may not be listed: then a move goes unnoticed
    auto give_up = [&] {
        for (Reader& one : readers) one.close();  // a deleted folder is only gone once they are closed
        above.close();
        count = 0;
        job.ended = true;
    };
    if (!watching) give_up();
    WATCH_ARMED(watching);

    Notices notices(job.timing);
    HANDLE asked = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    auto look = [&](const Str& name) { return ask_about(inside + name, asked); };
    for (;;) {
        HANDLE waits[5] = {job.stop, job.later};
        DWORD handles = 2;
        for (int i = 0; i < count; i++) waits[handles++] = readers[i].done;
        if (above.pending) waits[handles++] = above.done;
        const ULONGLONG at = notices.next(), from = GetTickCount64();
        const DWORD ms = at == NEVER ? INFINITE : at <= from ? 0 : DWORD(std::min<ULONGLONG>(at - from, 1u << 30));
        const DWORD which = WATCH_WAIT(handles, waits, ms);
        if (which == WAIT_FAILED) job.ended = true;  // so that the same folder is watched anew when asked
        if (which == WAIT_OBJECT_0 || which == WAIT_FAILED || WaitForSingleObject(job.stop, 0) == WAIT_OBJECT_0) break;
        WATCH_WOKE();
        const ULONGLONG now = GetTickCount64();
        if (which == WAIT_OBJECT_0 + 1) notices.later(now);
        for (int i = 0; i < count; i++) {
            Reader& r = readers[i];
            if (WaitForSingleObject(r.done, 0) != WAIT_OBJECT_0) continue;
            DWORD got = 0;
            const bool ok = GetOverlappedResult(r.folder, &r.wait, &got, FALSE);
            const DWORD why = ok ? 0 : GetLastError();
            r.pending = false;
            if (!ok && why != ERROR_NOTIFY_ENUM_DIR) {  // the folder has gone, or its drive
                notices.other(now);
                give_up();
                break;
            }
            if (!ok || !got) notices.other(now);  // more changed than there was room for
            const unsigned char* bytes = reinterpret_cast<const unsigned char*>(r.buffer.get());
            for (size_t place = 0; ok && place + offsetof(FILE_NOTIFY_INFORMATION, FileName) <= got;) {
                const auto* one = reinterpret_cast<const FILE_NOTIFY_INFORMATION*>(bytes + place);
                if (place + offsetof(FILE_NOTIFY_INFORMATION, FileName) + one->FileNameLength > got) break;
                const Str name(one->FileName, one->FileNameLength / sizeof(wchar_t));
                const bool here = one->Action == FILE_ACTION_ADDED || one->Action == FILE_ACTION_RENAMED_NEW_NAME;
                const bool away = one->Action == FILE_ACTION_REMOVED || one->Action == FILE_ACTION_RENAMED_OLD_NAME;
                if (i) {
                    if ((here || away) && !passed_over(name, true)) notices.other(now);
                } else if ((here || away) && listed(name)) {
                    if (here) notices.came(name, now);
                    else notices.went(name, now);
                }
                if (!one->NextEntryOffset) break;
                place += one->NextEntryOffset;
            }
            if (!r.ask(job.deep, what[i])) {
                notices.other(now);
                give_up();
                break;
            }
        }
        if (above.pending && WaitForSingleObject(above.done, 0) == WAIT_OBJECT_0) {
            DWORD got = 0;
            const bool ok = GetOverlappedResult(above.folder, &above.wait, &got, FALSE) || GetLastError() == ERROR_NOTIFY_ENUM_DIR;
            above.pending = false;
            // What it says does not matter: the shown folder is still at its path, or it is not
            if (!same_folder(job.folder, shown)) {
                notices.other(now);
                give_up();
            } else if (!ok || !above.ask(false, FILE_NOTIFY_CHANGE_DIR_NAME)) {
                above.close();
            }
        }
        if (!notices.step(GetTickCount64(), look)) continue;
        AcquireSRWLockExclusive(&job.lock);
        if (!job.stopped && job.window && !PostMessageW(job.window, WM_FOLDER, 0, 0)) notices.untold();
        ReleaseSRWLockExclusive(&job.lock);
    }
    CloseHandle(asked);
}

FolderWatch::FolderWatch(void* w, const WatchTiming& t) : window(w), timing(t) {}
FolderWatch::~FolderWatch() { stop(); }

void FolderWatch::stop() {
    if (!job) return;
    AcquireSRWLockExclusive(&job->lock);
    job->stopped = true;
    ReleaseSRWLockExclusive(&job->lock);
    SetEvent(job->stop);
    job.reset();  // the thread keeps its share until it has ended
}

void FolderWatch::watch(const Str& folder, bool deep) {
    if (job && !job->ended && deep == job->deep &&
        CompareStringOrdinal(folder.c_str(), -1, job->folder.c_str(), -1, TRUE) == CSTR_EQUAL) return;
    stop();
    if (folder.empty()) return;
    job = std::make_shared<Job>(window, folder, deep, timing);
    auto* mine = new std::shared_ptr<Job>(job);
    HANDLE thread = CreateThread(nullptr, 1 << 18, [](void* p) -> DWORD {
        auto* own = static_cast<std::shared_ptr<Job>*>(p);
        run(**own);
        delete own;
        WATCH_ENDED();
        return 0;
    }, mine, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr);
    if (thread) CloseHandle(thread);
    else delete mine, job.reset();
}

void FolderWatch::later() {
    if (job) SetEvent(job->later);
}
