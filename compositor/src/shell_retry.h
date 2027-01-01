// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SHELL_RETRY_H
#define VELA_SHELL_RETRY_H

#include "util.h"

#include <string.h>

// -s can also be an arbitrary shell script. Only the single executable
// launched by vela-session and the nested/headless launchers gets a panel
// and unlimited attempts. Never repeatedly evaluate a compound command.
static inline bool vela_shell_command(const char *command)
{
    const char *slash = strrchr(command, '/');
    return strcmp(slash ? slash + 1 : command, "vela-shell") == 0
        && command[strspn(command, "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_./+-")] == '\0';
}

// Count short-lived *instances*, including the login attempt. A crash of
// a stable shell gets all three immediate attempts again. A slow startup
// that crashes after just over five seconds must not spin indefinitely.
static inline int vela_shell_retry_delay(unsigned *failures, int64_t uptime_ns)
{
    static const int seconds[] = { 0, 0, 0, 10, 30, 120, 300, 900 };
    if (uptime_ns >= 60 * VELA_NS_PER_SEC) {
        *failures = 0;
    } else if (*failures < sizeof(seconds) / sizeof(seconds[0]) - 1) {
        ++*failures;
    }
    return seconds[*failures];
}

#endif
