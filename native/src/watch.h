// Tells the window when files come, go or are renamed in the folder shown. Only on the PC's own built-in drives:
// a watched folder is held open, which would get in the way of "safely remove".
#pragma once
#include <memory>
#include "core.h"

constexpr unsigned WM_FOLDER = 0x8000 + 20;  // files came, went or changed their name

struct WatchTiming {      // ms; the tests pass shorter ones
    unsigned quiet = 1000;       // after the last change
    unsigned every = 5000;       // at most one notice in this time
    unsigned most = 30000;       // changes that never pause are told after this
    unsigned unfinished = 10000; // a file still being written is told after this
    unsigned look = 5000;        // and then looked at this often,
    unsigned give_up = 3600000;  // until this long after it came
    unsigned again = 5000;       // later()
    unsigned buffer = 1 << 16;   // bytes, not ms, for Windows' notes of changes; fewer overflow sooner
};

class FolderWatch {  // for one thread, the window's. No call waits for a drive
public:
    explicit FolderWatch(void* window, const WatchTiming& = {});
    ~FolderWatch();
    // Empty: none. Returns at once. The same folder again changes nothing, unless watching it has ended
    void watch(const Str& folder, bool deep);
    void later();  // ask again in a few seconds

private:
    struct Job;
    static void run(Job&);
    void stop();
    void* window;
    WatchTiming timing;
    std::shared_ptr<Job> job;
};
