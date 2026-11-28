// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "cursor_config.h"

#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

bool vela_cursor_config_path(char *out, size_t size, const char *config_home, const char *home)
{
    if (!out || size == 0) {
        return false;
    }
    int n;
    if (config_home && *config_home == '/') {
        n = snprintf(out, size, "%s/kcminputrc", config_home);
    } else if (home && *home == '/') {
        n = snprintf(out, size, "%s/.config/kcminputrc", home);
    } else {
        out[0] = '\0';
        return false;
    }
    if (n <= 0 || (size_t)n >= size) {
        out[0] = '\0';
        return false;
    }
    return true;
}

bool vela_cursor_theme_valid(const char *theme)
{
    if (!theme || !*theme || strcmp(theme, ".") == 0 || strcmp(theme, "..") == 0 || strchr(theme, '/')) {
        return false;
    }
    for (const unsigned char *p = (const unsigned char *)theme; *p; ++p) {
        if (*p < 32 || *p == 127) {
            return false;
        }
    }
    return true;
}

static bool parse_size(const char *text, int *size)
{
    if (!text || !*text) {
        return false;
    }
    // Out of long's range strtol gives LONG_MIN or LONG_MAX: out of this
    // range too.
    char *end = NULL;
    const long value = strtol(text, &end, 10);
    if (*end != '\0' || value < VELA_CURSOR_SIZE_MIN || value > VELA_CURSOR_SIZE_MAX) {
        return false;
    }
    *size = (int)value;
    return true;
}

static bool set_theme(struct vela_cursor_config *out, const char *theme)
{
    if (!vela_cursor_theme_valid(theme) || strlen(theme) >= sizeof(out->theme)) {
        return false;
    }
    memcpy(out->theme, theme, strlen(theme) + 1);
    return true;
}

void vela_cursor_config_resolve(
    struct vela_cursor_config *out, const char *path, const char *env_theme, const char *env_size)
{
    static const char *const keys[] = { "cursorTheme", "cursorSize" };
    char values[2][256] = { "", "" };
    if (path && *path) {
        vela_ini_read(path, "Mouse", keys, values, 2);
    }
    out->theme[0] = '\0';
    if (!set_theme(out, values[0])) {
        set_theme(out, env_theme);
    }
    if (!parse_size(values[1], &out->size) && !parse_size(env_size, &out->size)) {
        out->size = VELA_CURSOR_SIZE_DEFAULT;
    }
}
