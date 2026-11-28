// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_CURSOR_CONFIG_H
#define VELA_CURSOR_CONFIG_H

#include "cursor_size.h"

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

#endif
