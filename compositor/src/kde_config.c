// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "kde_config.h"

#include "alloc/alloc.h"
#include "config.h"

#include <stdio.h>
#include <stdlib.h>
#include <limits.h>
#include <string.h>
#include <unistd.h>

static void push(char ***files, int *count, int *capacity, char *path)
{
    // A directory listed twice (kdedefaults already in XDG_CONFIG_DIRS, as
    // Plasma's session sets it) is read once, where it counts most.
    for (int i = 0; i < *count; ++i) {
        if (strcmp((*files)[i], path) == 0) {
            free(path);
            return;
        }
    }
    *files = vela_grow(*files, capacity, *count + 1, sizeof(**files));
    (*files)[(*count)++] = path;
}

int vela_kde_config_files(
    char ***files, const char *name, const char *config_home, const char *home, const char *config_dirs)
{
    *files = NULL;
    int count = 0;
    int capacity = 0;
    char *base = NULL;
    if (config_home && *config_home == '/') {
        base = vela_strdup(config_home);
    } else if (home && *home == '/') {
        base = vela_asprintf("%s/.config", home);
    }
    if (base) {
        push(files, &count, &capacity, vela_asprintf("%s/%s", base, name));
        push(files, &count, &capacity, vela_asprintf("%s/kdedefaults/%s", base, name));
        free(base);
    }
    // As QStandardPaths reads XDG_CONFIG_DIRS: /etc/xdg when it names no
    // absolute directory.
    bool system = false;
    for (const char *dirs = config_dirs ? config_dirs : ""; *dirs;) {
        const char *end = strchr(dirs, ':');
        size_t length = end ? (size_t)(end - dirs) : strlen(dirs);
        if (length > 0 && dirs[0] == '/') {
            push(files, &count, &capacity, vela_asprintf("%.*s/%s", (int)length, dirs, name));
            system = true;
        }
        dirs += length;
        if (*dirs == ':') {
            ++dirs;
        }
    }
    if (!system) {
        push(files, &count, &capacity, vela_asprintf("/etc/xdg/%s", name));
    }
    return count;
}

char *vela_kde_session_config_dirs(const char *config_home, const char *home, const char *current)
{
    char *defaults = NULL;
    if (config_home && *config_home == '/') {
        defaults = vela_asprintf("%s/kdedefaults", config_home);
    } else if (home && *home == '/') {
        defaults = vela_asprintf("%s/.config/kdedefaults", home);
    } else {
        return NULL;
    }
    const char *dirs = current && *current ? current : "/etc/xdg";
    const size_t length = strlen(defaults);
    for (const char *at = dirs; *at;) {
        const char *end = strchr(at, ':');
        const size_t part = end ? (size_t)(end - at) : strlen(at);
        if (part == length && strncmp(at, defaults, length) == 0) {
            free(defaults);
            return NULL;
        }
        at += part;
        if (*at == ':') {
            ++at;
        }
    }
    char *value = vela_asprintf("%s:%s", defaults, dirs);
    free(defaults);
    return value;
}

bool vela_kde_platform_theme_in(const char *plugin_path, const char *const *dirs)
{
    static const char plugin[] = "platformthemes/KDEPlasmaPlatformTheme6.so";
    char path[PATH_MAX];
    // QT_PLUGIN_PATH first, as Qt searches it.
    for (const char *at = plugin_path ? plugin_path : ""; *at;) {
        const char *end = strchr(at, ':');
        const size_t length = end ? (size_t)(end - at) : strlen(at);
        if (length > 0 && snprintf(path, sizeof(path), "%.*s/%s", (int)length, at, plugin) < (int)sizeof(path)
            && access(path, F_OK) == 0) {
            return true;
        }
        at += length;
        if (*at == ':') {
            ++at;
        }
    }
    for (size_t i = 0; dirs && dirs[i]; ++i) {
        if (snprintf(path, sizeof(path), "%s/%s", dirs[i], plugin) < (int)sizeof(path) && access(path, F_OK) == 0) {
            return true;
        }
    }
    return false;
}

bool vela_kde_platform_theme_installed(const char *plugin_path)
{
    // Arch, Fedora, then Debian and Ubuntu (multiarch).
    static const char *const dirs[] = {
        "/usr/lib/qt6/plugins",
        "/usr/lib64/qt6/plugins",
#if defined(__x86_64__)
        "/usr/lib/x86_64-linux-gnu/qt6/plugins",
#elif defined(__aarch64__)
        "/usr/lib/aarch64-linux-gnu/qt6/plugins",
#endif
        NULL,
    };
    return vela_kde_platform_theme_in(plugin_path, dirs);
}

void vela_kde_files_free(char **files, int count)
{
    for (int i = 0; i < count; ++i) {
        free(files[i]);
    }
    free(files);
}

static char *trim(char *text)
{
    while (*text == ' ' || *text == '\t') {
        ++text;
    }
    size_t length = strlen(text);
    while (length > 0 && strchr(" \t\r\n", text[length - 1])) {
        text[--length] = '\0';
    }
    return text;
}

// The flags of a suffix made only of "[$x]" parts (written to `flags`, ""
// when there is none); false when another bracket is in it: a locale
// ("key[it]") or a subgroup ("[group][sub]").
static bool flags_of(const char *rest, char *flags, size_t size)
{
    size_t used = 0;
    flags[0] = '\0';
    while (*rest) {
        const char *close = strchr(rest, ']');
        if (rest[0] != '[' || rest[1] != '$' || !close) {
            return false;
        }
        for (const char *p = rest + 2; p < close && used + 1 < size; ++p) {
            flags[used++] = *p;
        }
        flags[used] = '\0';
        rest = close + 1;
    }
    return true;
}

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

void vela_kde_unescape(char *value)
{
    char *out = value;
    for (const char *in = value; *in; ++in) {
        if (in[0] != '\\' || !in[1]) {
            *out++ = *in;
            continue;
        }
        const char next = *++in;
        if (next == 's') {
            *out++ = ' ';
        } else if (next == 't') {
            *out++ = '\t';
        } else if (next == 'n') {
            *out++ = '\n';
        } else if (next == 'r') {
            *out++ = '\r';
        } else if (next == '\\' || next == ';' || next == ',') {
            *out++ = next;
        } else if (next == 'x' && hex_digit(in[1]) >= 0 && hex_digit(in[2]) >= 0) {
            // A byte: a character of more than one is several \xNN, as
            // KConfig writes them, and reads back as UTF-8.
            *out++ = (char)(hex_digit(in[1]) * 16 + hex_digit(in[2]));
            in += 2;
        } else {
            *out++ = '\\'; // unknown: kept, as KConfig keeps it
            *out++ = next;
        }
    }
    *out = '\0';
}

// One file over the values of the files below it. *file_locked, and
// locked[k] for the keys whose group or line is immutable here. false on a
// read error.
static bool read_one(FILE *file, const char *group, const char *const *keys, char (*values)[256], bool *locked,
    bool *marked, int key_count, bool *file_locked)
{
    bool in_group = false;
    bool group_locked = false;
    bool seen_group = false;
    for (int k = 0; k < key_count; ++k) {
        marked[k] = false;
    }
    char *raw = NULL;
    size_t capacity = 0;
    ssize_t n = 0;
    int status;
    char flags[16];
    while ((status = vela_read_line(file, &raw, &capacity, &n)) > 0) {
        char *line = trim(raw);
        if (!*line || *line == '#') {
            continue;
        }
        if (*line == '[') {
            // "[$i]" alone at the top: the whole file.
            if (!seen_group && strcmp(line, "[$i]") == 0) {
                *file_locked = true;
                continue;
            }
            seen_group = true;
            char *close = strchr(line, ']');
            in_group = false;
            if (close && flags_of(close + 1, flags, sizeof(flags))) {
                *close = '\0';
                in_group = strcmp(line + 1, group) == 0;
                if (in_group && strchr(flags, 'i')) {
                    group_locked = true;
                }
            }
            continue;
        }
        char *eq = in_group ? strchr(line, '=') : NULL;
        if (!eq || eq == line) {
            continue;
        }
        *eq = '\0';
        char *key = trim(line);
        char *value = trim(eq + 1);
        char *bracket = strchr(key, '[');
        flags[0] = '\0';
        if (bracket) {
            if (!flags_of(bracket, flags, sizeof(flags))) {
                continue; // a locale
            }
            *bracket = '\0';
        }
        for (int k = 0; k < key_count; ++k) {
            if (locked[k] || strcmp(key, keys[k]) != 0) {
                continue;
            }
            if (strchr(flags, 'd')) {
                values[k][0] = '\0';
            } else {
                snprintf(values[k], sizeof(values[k]), "%s", value);
                vela_kde_unescape(values[k]);
            }
            if (strchr(flags, 'i')) {
                marked[k] = true;
            }
        }
    }
    free(raw);
    if (status < 0) {
        return false;
    }
    for (int k = 0; k < key_count; ++k) {
        if (group_locked || marked[k] || *file_locked) {
            locked[k] = true;
        }
    }
    return true;
}

bool vela_kde_read_files(
    const char *const *files, int count, const char *group, const char *const *keys, char (*values)[256], int key_count)
{
    for (int k = 0; k < key_count; ++k) {
        values[k][0] = '\0';
    }
    if (key_count <= 0) {
        return true;
    }
    bool *locked = VELA_NEW_N(bool, key_count);
    bool *marked = VELA_NEW_N(bool, key_count);
    bool ok = true;
    bool file_locked = false;
    // From the least important up: each overrides what is below, but what
    // below is immutable.
    for (int i = count - 1; i >= 0 && ok && !file_locked; --i) {
        bool missing = false;
        FILE *file = vela_config_open(files[i], &missing);
        if (!file) {
            continue;
        }
        ok = read_one(file, group, keys, values, locked, marked, key_count, &file_locked);
        fclose(file);
    }
    free(marked);
    free(locked);
    if (!ok) {
        for (int k = 0; k < key_count; ++k) {
            values[k][0] = '\0';
        }
    }
    return ok;
}

bool vela_kde_read(const char *name, const char *group, const char *const *keys, char (*values)[256], int key_count)
{
    char **files = NULL;
    const int count =
        vela_kde_config_files(&files, name, getenv("XDG_CONFIG_HOME"), getenv("HOME"), getenv("XDG_CONFIG_DIRS"));
    const bool ok = vela_kde_read_files((const char *const *)files, count, group, keys, values, key_count);
    vela_kde_files_free(files, count);
    return ok;
}
