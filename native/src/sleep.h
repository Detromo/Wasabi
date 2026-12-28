// Sleep timer: its arithmetic only. Times are milliseconds that only go up, as GetTickCount64 gives. No Windows calls.
#pragma once

struct SleepTimer {
    static constexpr unsigned long long FADE = 30000;  // the sound fades out over the last 30 s
    static constexpr unsigned STEP = 200;              // how often to look while it fades
    static constexpr unsigned NEVER = 0x7FFFFFFF;      // the longest wait given; the longest a Windows timer takes

    unsigned long long end = 0;  // when the time is up; 0: off. Set it at any time, also while fading

    // 1: full loudness, 0: silent
    double level(unsigned long long now) const {
        if (!end || (end > now && end - now >= FADE)) return 1;
        return end > now ? double(end - now) / double(FADE) : 0;
    }
    bool over(unsigned long long now) const { return end && now >= end; }
    // Milliseconds until it is worth looking again; 0: the time is up
    unsigned wait(unsigned long long now) const {
        if (!end) return NEVER;
        if (now >= end) return 0;
        const unsigned long long left = end - now;
        if (left <= FADE) return left < STEP ? unsigned(left) : STEP;
        return left - FADE < NEVER ? unsigned(left - FADE) : NEVER;
    }
};
