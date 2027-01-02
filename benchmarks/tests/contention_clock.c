// SPDX-FileCopyrightText: 2027 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#define _GNU_SOURCE
#include <time.h>

int __real_clock_gettime(clockid_t clock, struct timespec* now);
int __wrap_clock_gettime(clockid_t clock, struct timespec* now)
{
    if (clock != CLOCK_PROCESS_CPUTIME_ID) return __real_clock_gettime(clock, now);

    // The CLI test closes stdin after the initial sample and two more reads.
    // Model an EOF sample in the same scheduler tick as the preceding read.
    static unsigned reads;
    static struct timespec previous;
    if (++reads == 4) {
        *now = previous;
        return 0;
    }
    int result = __real_clock_gettime(clock, now);
    if (!result) previous = *now;
    return result;
}
