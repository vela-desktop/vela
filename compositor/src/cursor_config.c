// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "cursor_config.h"

#include "alloc/alloc.h"
#include "kde_config.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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
    // Digits only (a sign too), as Settings takes them (vela::kde::
    // cursorSizeOf()): no space before them, which strtol() would skip.
    if (!text || !*text || !(isdigit((unsigned char)text[0]) || text[0] == '+' || text[0] == '-')) {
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
    struct vela_cursor_config *out, const char *const *files, int count, const char *env_theme, const char *env_size)
{
    static const char *const keys[] = { "cursorTheme", "cursorSize" };
    char values[2][256] = { "", "" };
    vela_kde_read_files(files, count, "Mouse", keys, values, 2);
    out->theme[0] = '\0';
    if (!set_theme(out, values[0])) {
        set_theme(out, env_theme);
    }
    if (!parse_size(values[1], &out->size) && !parse_size(env_size, &out->size)) {
        out->size = VELA_CURSOR_SIZE_DEFAULT;
    }
}

char **vela_cursor_environment(char *const *environment, const struct vela_cursor_config *cursor, char *owned[2])
{
    owned[0] = cursor->theme[0] ? vela_asprintf("XCURSOR_THEME=%s", cursor->theme) : NULL;
    owned[1] = vela_asprintf("XCURSOR_SIZE=%d", cursor->size);
    size_t count = 0;
    while (environment && environment[count]) {
        ++count;
    }
    char **out = VELA_NEW_N(char *, vela_size_add(count, 3));
    size_t used = 0;
    for (size_t i = 0; i < count; ++i) {
        const char *entry = environment[i];
        if ((owned[0] && strncmp(entry, "XCURSOR_THEME=", 14) == 0) || strncmp(entry, "XCURSOR_SIZE=", 13) == 0) {
            continue;
        }
        out[used++] = environment[i];
    }
    for (int i = 0; i < 2; ++i) {
        if (owned[i]) {
            out[used++] = owned[i];
        }
    }
    out[used] = NULL;
    return out;
}
