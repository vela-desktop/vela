// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sync.h"

#include <errno.h>
#include <poll.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define SYNC_WAIT_TIMEOUT_MS 10000

static int64_t monotonic_ms(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

bool vela_sync_file_enabled(bool supported, bool nvidia, unsigned driver_major, const char *override)
{
    if (!supported || (override && strcmp(override, "0") == 0)) {
        return false;
    }
    return (override && strcmp(override, "1") == 0) || !nvidia || driver_major != 580;
}

bool vela_sync_ready(int fd)
{
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    // A fence with an error is also finished; POLLNVAL is not a fence.
    return poll(&pfd, 1, 0) > 0 && (pfd.revents & (POLLIN | POLLERR));
}

bool vela_sync_wait_close(int fd)
{
    if (fd < 0) {
        return false;
    }
    struct pollfd pfd = { .fd = fd, .events = POLLIN };
    const int64_t deadline = monotonic_ms() + SYNC_WAIT_TIMEOUT_MS;
    int result;
    for (;;) {
        int64_t remaining = deadline - monotonic_ms();
        int timeout = remaining > 0 ? (int)remaining : 0;
        result = poll(&pfd, 1, timeout);
        if (result < 0 && errno == EINTR) {
            if (monotonic_ms() >= deadline) {
                result = 0;
                break;
            }
            continue;
        }
        break;
    }
    bool ready = result > 0 && (pfd.revents & (POLLIN | POLLERR));
    close(fd);
    return ready;
}
