// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SHELL_H
#define VELA_SHELL_H

// The Qt shell: the startup command (the shell) that the compositor launches
// and relaunches when it fails, and the messages it sends it.

struct vela_server;
struct vela_output;

#include <stdbool.h>
#include <stdint.h>

struct vela_shell_recovery {
    const char *command; // startup argv, valid for the compositor's lifetime
    struct wl_event_source *timer;
    int64_t deadline_ns; // zero while a child owns the slot
    int64_t earliest_ns; // manual attempts are also rate limited
    unsigned failures;
    bool active; // waiting for an attempt or its first desktop surface
    bool minimized; // keep the tab across a temporary lock, prompt or missing output
};

// A plain vela-shell command gets delayed recovery. Other -s commands
// retain the generic bounded child supervision.
void vela_shell_start(struct vela_server *server, const char *command);
// We are shutting down: the shell going away must not be relaunched.
void vela_shell_stop(struct vela_server *server);

// Accelerate a scheduled retry, never start a second copy.
bool vela_shell_retry(struct vela_server *server);
void vela_shell_recovery_refresh(struct vela_server *server, bool layout_changed);
void vela_shell_recovered(struct vela_server *server);

// One line of text on the shell's Unix socket
// ($XDG_RUNTIME_DIR/vela-shell-<WAYLAND_DISPLAY>.sock), such as "toggle-start"
// or "accessibility {...}". Never blocks: without a shell the message is
// simply lost. Returns true only when the message reached the socket.
bool vela_shell_send(struct vela_server *server, const char *line);
// A touchscreen can be on a different output from the keyboard and
// pointer. NULL keeps the usual active-output choice.
bool vela_shell_send_to(struct vela_server *server, const struct vela_output *output, const char *line);

#endif
