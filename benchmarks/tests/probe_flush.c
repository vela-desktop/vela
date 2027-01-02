// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Queue a real Wayland request on a full socket. Release space only when
// the probe waits for POLLOUT so this test has no scheduling dependency.
#define _GNU_SOURCE
#include "vela-bench-flush.h"
#include <sys/socket.h>
#include <unistd.h>

static int peer, polls;
static volatile sig_atomic_t running = 1;
static bool interruptWait;
static time_t seconds;

int __wrap_clock_gettime(clockid_t clock, struct timespec* now)
{
    if (clock != CLOCK_MONOTONIC) return -1;
    *now = (struct timespec) { .tv_sec = seconds };
    return 0;
}

int __real_poll(struct pollfd* fds, nfds_t count, int timeout);
int __wrap_poll(struct pollfd* fds, nfds_t count, int timeout)
{
    if (count != 1 || fds->events != POLLOUT || timeout <= 0 || timeout > 100) return -1;
    ++polls;
    if (interruptWait || polls == 1) {
        if (interruptWait) running = 0;
        errno = EINTR;
        return -1;
    }
    char padding[4096];
    while (recv(peer, padding, sizeof(padding), MSG_DONTWAIT) > 0) { }
    ++seconds;
    return __real_poll(fds, count, timeout);
}

int main(void)
{
    int sockets[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sockets) < 0) return 1;
    peer = sockets[1];
    struct wl_display* display = wl_display_connect_to_fd(sockets[0]);
    if (!display) return 1;
    char padding[4096] = { 0 };
    while (send(sockets[0], padding, sizeof(padding), MSG_DONTWAIT | MSG_NOSIGNAL) > 0) { }
    if (errno != EAGAIN) return 1;
    struct wl_callback* callback = wl_display_sync(display);
    if (!callback || wl_display_flush(display) >= 0 || errno != EAGAIN) return 1;

    if (flushTimedCommit(display, 0, &running) || polls) return 1;
    interruptWait = true;
    if (flushTimedCommit(display, UINT64_MAX, &running) || polls != 1) return 1;
    interruptWait = false;
    running = 1;
    polls = 0;
    // The second poll frees space exactly at the deadline. The request
    // must still be queued when the caller regains control.
    if (flushTimedCommit(display, 1000000000ull, &running) || polls != 2) return 1;
    if (recv(peer, padding, sizeof(padding), MSG_DONTWAIT) != -1 || errno != EAGAIN) return 1;
    while (send(sockets[0], padding, sizeof(padding), MSG_DONTWAIT | MSG_NOSIGNAL) > 0) { }
    polls = 0;
    if (!flushTimedCommit(display, UINT64_MAX, &running) || polls != 2) return 1;
    // wl_display.sync carries a single new object ID after the message header.
    if (recv(peer, padding, sizeof(padding), MSG_DONTWAIT) != 12) return 1;
    wl_callback_destroy(callback);
    close(peer);
    callback = wl_display_sync(display);
    if (!callback || flushTimedCommit(display, UINT64_MAX, &running)) return 1;
    wl_callback_destroy(callback);
    wl_display_disconnect(display);
    return 0;
}
