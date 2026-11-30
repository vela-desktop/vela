// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_INCIDENT_H
#define VELA_INCIDENT_H

#include <stdbool.h>
#include <stddef.h>
#include <time.h>

// The handoff of an unexpected failure to the next shell
// (docs/post-crash-notification.md): the supervisor records a compositor
// crash, the compositor a shell crash, both just before restarting it; the
// shell that starts next offers to create a report.
//
// One small record per session, directly in the private XDG_RUNTIME_DIR:
// "vela-incident-<display>", where <display> is the session's Wayland socket
// (nested and concurrent sessions never share it). It is written to a
// temporary and renamed, user-only (0600), never through a symlink, and holds
// no log, command line or path:
//
//   vela-incident 1
//   id=<32 hex digits>
//   component=compositor | shell
//   reason=signal Segmentation fault | code 1 | GPU device lost
//   time=2026-11-29T14:03:12+01:00     (the latest failure, with its offset)
//   first=2026-11-29T14:02:40+01:00    (the first one not yet told)
//   count=2
//   boot=<the boot ID, 32 hex digits>
//   session=<the PID of vela-session, 0 without one>
//
// vela-session execs the supervisor, so its PID is the supervisor's, and its
// log's first line names it: the shell attaches that log only when the two
// match (shell/src/crashnotices.cpp). A nested or direct launch has none.
//
// A failure while a record is still pending updates it instead (same id, one
// more in count, the latest component, reason and time), so repeated crashes
// make one notification. Recording never blocks recovery: every error is
// only a false return.

#define VELA_INCIDENT_MAX 1024 // a record never exceeds this many bytes
#define VELA_INCIDENT_MAX_COUNT 999

// "vela-incident-<display>"; false if `display` isn't one safe path component
// or doesn't fit.
bool vela_incident_name(const char *display, char *out, size_t size);

// Records a failure of `component` ("compositor" or "shell") for `reason` at
// `now`, relative to the opened runtime directory. `boot` is the boot ID
// (dashes allowed) or NULL to read /proc's; `session` the supervisor's PID,
// 0 if there is none. Fixed buffers only.
bool vela_incident_record_at(int runtime_fd, const char *display, const char *component, const char *reason, time_t now,
    const char *boot, long session);

// As above, opening $XDG_RUNTIME_DIR (private and owned) for the call.
bool vela_incident_record(const char *display, const char *component, const char *reason, long session);

// The session is over, or a new one starts on the socket (a session that
// ended without cleaning up left it): its record (and a shell's claimed copy)
// go.
void vela_incident_remove_at(int runtime_fd, const char *display);

#endif
