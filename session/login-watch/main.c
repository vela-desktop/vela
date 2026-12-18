// SPDX-FileCopyrightText: 2026 Vela contributors
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-login-watch SESSION_ID: waits until the user has another graphical
// login besides SESSION_ID (exit 0), or until SESSION_ID ends (exit 1).
// Exit 2: usage, or logins cannot be watched.
//
// The credential compatibility shim gives the other password manager's
// units back when another desktop logs in (session/credential-compat). The
// monitor is armed before the first check, so a login that arrives while
// this starts is never missed, and nothing polls: the process sleeps until
// logind changes a session.

#include "login_watch.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <systemd/sd-login.h>

static int sessions(void *data, char ***ids)
{
    (void)data;
    return sd_uid_get_sessions(getuid(), 0, ids);
}

static int type(void *data, const char *id, char **value)
{
    (void)data;
    return sd_session_get_type(id, value);
}

static int state(void *data, const char *id, char **value)
{
    (void)data;
    return sd_session_get_state(id, value);
}

// The monitor's timeout in poll(2) milliseconds, -1 for none.
static int poll_timeout(sd_login_monitor *monitor)
{
    uint64_t until = UINT64_MAX;
    if (sd_login_monitor_get_timeout(monitor, &until) < 0 || until == UINT64_MAX) {
        return -1;
    }
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    uint64_t now_usec = (uint64_t)now.tv_sec * 1000000u + (uint64_t)now.tv_nsec / 1000u;
    if (until <= now_usec) {
        return 0;
    }
    uint64_t ms = (until - now_usec + 999u) / 1000u;
    return ms > INT_MAX ? INT_MAX : (int)ms;
}

int main(int argc, char **argv)
{
    if (argc != 2 || argv[1][0] == '\0') {
        fprintf(stderr, "Usage: vela-login-watch SESSION_ID\n");
        return 2;
    }
    // Every category: logind can write a new session's record before the
    // user's session list, and only a change of the list may follow.
    sd_login_monitor *monitor = NULL;
    int r = sd_login_monitor_new(NULL, &monitor);
    if (r < 0) {
        fprintf(stderr, "vela-login-watch: cannot watch logins: %s\n", strerror(-r));
        return 2;
    }
    const struct vela_login_source source = { sessions, type, state, NULL };
    int status = 2;
    for (;;) {
        enum vela_login_verdict verdict = vela_login_check(&source, argv[1]);
        if (verdict != VELA_LOGIN_ALONE) {
            status = verdict == VELA_LOGIN_OTHER ? 0 : 1;
            break;
        }
        int fd = sd_login_monitor_get_fd(monitor);
        int events = sd_login_monitor_get_events(monitor);
        if (fd < 0 || events < 0) {
            fprintf(stderr, "vela-login-watch: cannot watch logins\n");
            break;
        }
        struct pollfd watched = { .fd = fd, .events = (short)events };
        if (poll(&watched, 1, poll_timeout(monitor)) < 0 && errno != EINTR) {
            fprintf(stderr, "vela-login-watch: %s\n", strerror(errno));
            break;
        }
        sd_login_monitor_flush(monitor);
    }
    sd_login_monitor_unref(monitor);
    return status;
}
