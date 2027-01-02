// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <time.h>
#include <wayland-client.h>

// Limit the wait so a stop just before poll cannot strand the probe.
static inline int probePollTimeout(uint64_t deadline)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) return 0;
    const uint64_t current = (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
    if (current >= deadline) return 0;
    const uint64_t remainingMs = (deadline - current) / 1000000ull;
    return remainingMs < 100 ? (int)remainingMs + 1 : 100;
}

// The commit is already queued. Retry only the flush, without dispatching
// callbacks or writing a JSONL record while the socket is blocked.
static inline bool flushTimedCommit(struct wl_display *display, uint64_t deadline, const volatile sig_atomic_t *running)
{
    while (*running) {
        if (wl_display_flush(display) >= 0) return true;
        if (errno == EAGAIN) {
            const int timeout = probePollTimeout(deadline);
            if (!timeout) return false;
            struct pollfd fd = { .fd = wl_display_get_fd(display), .events = POLLOUT };
            if (poll(&fd, 1, timeout) < 0 && errno != EINTR) return false;
            if (fd.revents & (POLLERR | POLLHUP | POLLNVAL)) return false;
        } else if (errno != EINTR) {
            return false;
        }
        if (!probePollTimeout(deadline)) return false;
    }
    return false;
}
