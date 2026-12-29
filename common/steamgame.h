// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_STEAMGAME_H
#define VELA_STEAMGAME_H

// The windows of a game started from Steam. Proton names them
// "steam_app_<id>", and the shortcut Steam creates for the game says neither
// that nor StartupWMClass: only its Exec=, "steam steam://rungameid/<id>",
// tells which game it starts. The title bar (compositor/src/icons.c) and the
// shell (shell/src/appmodel.cpp) match the two with this one rule.

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// "steam_app_", at most ten digits and the terminator, rounded up.
#define VELA_STEAM_APP_ID_SIZE 24

// Steam may have installed the game's icon without a menu shortcut.
// Only the canonical decimal app id identifies it. Do not synthesize a
// desktop entry: this is an icon lookup, not a way to launch the game.
static inline bool vela_steam_icon_name(const char* app_id, char out[VELA_STEAM_APP_ID_SIZE])
{
    static const char prefix[] = "steam_app_";
    if (strncmp(app_id, prefix, sizeof(prefix) - 1) != 0) {
        return false;
    }
    const char* digits = app_id + sizeof(prefix) - 1;
    size_t length = strspn(digits, "0123456789");
    if (!length || length > 10 || digits[0] == '0' || digits[length] || strtoull(digits, NULL, 10) > UINT32_MAX) {
        return false;
    }
    snprintf(out, VELA_STEAM_APP_ID_SIZE, "steam_icon_%.10s", digits);
    return true;
}

// The app_id of the windows of the game that `exec` (an Exec= value) starts,
// in `out`; false, and `out` empty, when it starts none.
//
// The address must be an argument of its own, whole or in double quotes, and
// the id all digits. A game added to Steam by hand has a 64-bit id there:
// Steam's own 32-bit id for it, the one its windows have, in the upper half,
// and 0x02000000 in the lower one.
static inline bool vela_steam_app_id(const char* exec, char out[VELA_STEAM_APP_ID_SIZE])
{
    static const char address[] = "steam://rungameid/";
    const size_t address_length = sizeof(address) - 1;
    out[0] = '\0';
    for (const char* at = strstr(exec, address); at; at = strstr(at + 1, address)) {
        const char* digits = at + address_length;
        const size_t length = strspn(digits, "0123456789");
        if ((at != exec && !strchr(" \t\"", at[-1])) || length == 0 || !strchr(" \t\"", digits[length])) {
            continue; // strchr also finds the terminator: the end of `exec`
        }
        errno = 0;
        unsigned long long id = strtoull(digits, NULL, 10);
        if (errno != 0) {
            continue;
        }
        if (id > UINT32_MAX) {
            if ((id & UINT32_MAX) != 0x02000000u) {
                continue; // a mod or another kind of id: no window has it
            }
            id >>= 32;
        }
        if (id == 0) {
            continue;
        }
        snprintf(out, VELA_STEAM_APP_ID_SIZE, "steam_app_%llu", id);
        return true;
    }
    return false;
}

#endif
