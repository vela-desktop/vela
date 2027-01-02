// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_CURSOR_CONFIG_H
#define VELA_CURSOR_CONFIG_H

#include "../../common/src/cursor_size.h"

#include <stdbool.h>

// The pointer as chosen in Settings (or in KDE).
struct vela_cursor_config {
    char theme[256]; // empty: wlroots' "default"
    int size; // in logical pixels: wlroots loads the theme again for each output's scale
};

// A theme name that can only name a theme: not empty, not "." or "..", no
// '/' and no control characters.
bool vela_cursor_theme_valid(const char *theme);

// [Mouse] cursorTheme and cursorSize in kcminputrc, its cascade in `files`
// (kde_config.h: most important first, none when count is 0), each else
// from XCURSOR_THEME and XCURSOR_SIZE (given here, NULL when unset), else the
// "default" theme at 24. A size counts only as a whole number from
// VELA_CURSOR_SIZE_MIN to VELA_CURSOR_SIZE_MAX.
void vela_cursor_config_resolve(
    struct vela_cursor_config *out, const char *const *files, int count, const char *env_theme, const char *env_size);

// The environment for the session hook (vela-session-env), which exports
// the pointer to systemd and D-Bus for the apps they start: `environment`
// (NULL-terminated, as environ) with XCURSOR_THEME (when a theme is chosen)
// and XCURSOR_SIZE from `cursor`. The array is allocated, and so are the
// strings it adds, in owned[] (NULL when unused): free those and the array,
// never the inherited strings.
char **vela_cursor_environment(char *const *environment, const struct vela_cursor_config *cursor, char *owned[2]);

#endif
