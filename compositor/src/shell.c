// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shell.h"

#include "alloc/alloc.h"
#include "focus.h"
#include "incident.h"
#include "output.h"
#include "process.h"
#include "server.h"
#include "util.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/pidfd.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/util/log.h>
#include <wlr/types/wlr_output.h>

bool vela_shell_send(struct vela_server *server, const char *line)
{
    return vela_shell_send_to(server, NULL, line);
}

bool vela_shell_send_to(struct vela_server *server, const struct vela_output *output, const char *line)
{
    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir || !server->socket_name[0]) {
        return false;
    }
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    if (!vela_format(address.sun_path, sizeof(address.sun_path), "%s/vela-shell-%s.sock", runtime_dir,
            server->socket_name)) {
        return false;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        return false;
    }
    bool sent = false;
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0) {
        // One newline-terminated frame: even if stream reads split or interleave,
        // the shell cannot dispatch the command with another frame's output.
        if (!output) {
            output = vela_active_output(server);
        }
        const char *name = output ? output->wlr->name : "";
        // "active-output <name>\t<line>\n"
        static const char prefix[] = "active-output ";
        const size_t prefix_length = strlen(prefix);
        size_t name_length = strlen(name);
        size_t line_length = strlen(line);
        size_t length = vela_size_add(vela_size_add(prefix_length, name_length), vela_size_add(line_length, 2));
        char *message = VELA_NEW_N(char, length);
        char *at = message;
        memcpy(at, prefix, prefix_length);
        at += prefix_length;
        memcpy(at, name, name_length);
        at += name_length;
        *at++ = '\t';
        memcpy(at, line, line_length);
        at += line_length;
        *at = '\n';
        sent = send(fd, message, length, MSG_NOSIGNAL) == (ssize_t)length;
        free(message);
    } else {
        wlr_log(WLR_DEBUG, "Shell not reachable on %s", address.sun_path);
    }
    close(fd);
    return sent;
}

// -------------------------------------------------------------- supervision --

// The shell failed and is about to start again: the next one offers a report
// (docs/post-crash-notification.md). Never in the way of the restart.
static void shell_restarting(struct vela_child *child, const char *reason)
{
    struct vela_server *server = wl_container_of(child, server, shell);
    // The supervisor is our parent, and vela-session's PID (incident.h).
    const long session = server->supervised ? (long)getppid() : 0;
    bool recorded;
    if (server->runtime_dir_fd >= 0) {
        recorded = vela_incident_record_at(
            server->runtime_dir_fd, server->socket_name, "shell", reason, time(NULL), NULL, session);
    } else {
        recorded = vela_incident_record(server->socket_name, "shell", reason, session);
    }
    if (!recorded) {
        wlr_log(WLR_INFO, "Can't record the shell's failure for a report");
    }
}

void vela_shell_start(struct vela_server *server, const char *command)
{
    server->shell.restarting = shell_restarting;
    vela_child_start(&server->shell, server->loop, command);
}

void vela_shell_stop(struct vela_server *server)
{
    vela_child_stop(&server->shell);
}
