// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_DAEMON_H
#define VELA_DAEMON_H

#include "process.h"
#include "server.h"

#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <wlr/util/log.h>

// An explicit command works even in nested sessions or without a bundled
// program. "0" disables the daemon. Only a real session may use the default.
static inline void vela_daemon_start(struct vela_server *server, struct vela_child *child, const char *label,
    const char *custom, const char *program, const char *build_dir)
{
    char command[PATH_MAX + 2];
    if (custom && *custom) {
        if (strcmp(custom, "0") == 0) return;
        snprintf(command, sizeof(command), "%s", custom);
    } else if (!server->session || !program || !vela_find_program(program, build_dir, command, sizeof(command))) {
        return;
    }
    wlr_log(WLR_INFO, "Starting %s: %s", label, command);
    vela_child_start(child, server->loop, command);
}

#endif
