// SPDX-License-Identifier: GPL-3.0-or-later
// Granite uses absolute CLOCK_MONOTONIC sleeps. Darwin provides relative nanosleep.
#include <time.h>
#include <errno.h>
#ifndef TIMER_ABSTIME
#define TIMER_ABSTIME 1
static inline int clock_nanosleep(clockid_t clock, int mode, const struct timespec *when, struct timespec *left)
{
    struct timespec delay = *when;
    if (mode == TIMER_ABSTIME) {
        struct timespec now;
        if (clock_gettime(clock, &now)) return errno;
        delay.tv_sec -= now.tv_sec;
        delay.tv_nsec -= now.tv_nsec;
        if (delay.tv_nsec < 0) { --delay.tv_sec; delay.tv_nsec += 1000000000; }
        if (delay.tv_sec < 0) return 0;
    }
    return nanosleep(&delay, left) ? errno : 0;
}
#endif
