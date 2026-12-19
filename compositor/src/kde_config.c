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

// An absolute path cleaned as QDir::cleanPath() cleans it, in place: no
// repeated '/', no "." parts, ".." taking back the part before it, no '/'
// at the end. Two spellings of one directory then compare equal.
static void clean_path(char *path)
{
    char *out = path;
    const char *in = path;
    while (*in) {
        while (*in == '/') {
            ++in;
        }
        const char *end = strchr(in, '/');
        const size_t length = end ? (size_t)(end - in) : strlen(in);
        if (length == 0 || (length == 1 && in[0] == '.')) {
            // nothing, or "."
        } else if (length == 2 && in[0] == '.' && in[1] == '.') {
            while (out > path && *--out != '/') { }
        } else {
            *out++ = '/';
            memmove(out, in, length);
            out += length;
        }
        in += length;
    }
    if (out == path) {
        *out++ = '/';
    }
    *out = '\0';
}

static void push(char ***files, int *count, int *capacity, char *path)
{
    clean_path(path);
    // A directory listed twice (kdedefaults already in XDG_CONFIG_DIRS, as
    // Plasma's session sets it), however it is spelled, is read once, where
    // it counts most.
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
    char *dirs = vela_strdup(config_dirs ? config_dirs : "");
    char *rest = dirs;
    for (const char *dir; (dir = strsep(&rest, ":"));) {
        if (dir[0] == '/') {
            push(files, &count, &capacity, vela_asprintf("%s/%s", dir, name));
            system = true;
        }
    }
    free(dirs);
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
    clean_path(defaults);
    // The absolute directories of `current` (the others count for nothing,
    // as in the readers), kdedefaults moved first; /etc/xdg when there is
    // no other, as the readers' fallback.
    char *copy = vela_strdup(current ? current : "");
    char *rest = copy;
    char *value = vela_strdup(defaults);
    bool first = true;
    bool already_first = false;
    bool others = false;
    for (char *dir; (dir = strsep(&rest, ":"));) {
        if (dir[0] != '/') {
            continue;
        }
        char *clean = vela_strdup(dir);
        clean_path(clean);
        const bool same = strcmp(clean, defaults) == 0;
        free(clean);
        if (same) {
            already_first = already_first || first;
        } else {
            char *longer = vela_asprintf("%s:%s", value, dir);
            free(value);
            value = longer;
            others = true;
        }
        first = false;
    }
    free(copy);
    if (!others) {
        char *longer = vela_asprintf("%s:/etc/xdg", value);
        free(value);
        value = longer;
    }
    free(defaults);
    // Already first, before a directory of the system: as it is.
    if (already_first && others) {
        free(value);
        return NULL;
    }
    return value;
}

bool vela_kde_platform_theme_in(const char *plugin_path, const char *const *dirs)
{
    static const char plugin[] = "platformthemes/KDEPlasmaPlatformTheme6.so";
    char path[PATH_MAX];
    // QT_PLUGIN_PATH first, as Qt searches it.
    char *paths = vela_strdup(plugin_path ? plugin_path : "");
    char *rest = paths;
    bool found = false;
    for (const char *dir; !found && (dir = strsep(&rest, ":"));) {
        found =
            dir[0] && snprintf(path, sizeof(path), "%s/%s", dir, plugin) < (int)sizeof(path) && access(path, F_OK) == 0;
    }
    free(paths);
    if (found) {
        return true;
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
        // Keep validating later suffixes even when the flag buffer is full.
        const size_t count = (size_t)(close - (rest + 2));
        const size_t available = size - 1 - used;
        const size_t length = count < available ? count : available;
        memcpy(flags + used, rest + 2, length);
        used += length;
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
// locked[k] for the keys whose group or line is immutable here: an
// immutable entry also keeps its value over the same key later in the file
// (marked[k]), as in KConfig. false on a read error.
static bool read_one(FILE *file, const char *group, const char *const *keys, char (*values)[256], bool *locked,
    bool *marked, int key_count, bool *file_locked)
{
    bool in_group = false;
    bool section_locked = false; // this "[group][$i]" section
    bool group_locked = false; // any of them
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
            section_locked = false;
            if (close && flags_of(close + 1, flags, sizeof(flags))) {
                *close = '\0';
                in_group = strcmp(line + 1, group) == 0;
                section_locked = in_group && strchr(flags, 'i');
                group_locked = group_locked || section_locked;
            }
            continue;
        }
        if (!in_group) {
            continue;
        }
        char *eq = strchr(line, '=');
        char *value = (char *)"";
        if (eq) {
            if (eq == line) {
                continue;
            }
            *eq = '\0';
            value = trim(eq + 1);
        }
        char *key = trim(line);
        char *bracket = strchr(key, '[');
        flags[0] = '\0';
        if (bracket) {
            if (!flags_of(bracket, flags, sizeof(flags))) {
                continue; // a locale
            }
            *bracket = '\0';
        }
        // KConfig writes a deleted key as "key[$d]", with no '='; any other
        // line without one is no entry.
        const bool deleted = strchr(flags, 'd') != NULL;
        if (!eq && !deleted) {
            continue;
        }
        for (int k = 0; k < key_count; ++k) {
            if (locked[k] || marked[k] || strcmp(key, keys[k]) != 0) {
                continue;
            }
            values[k][0] = '\0';
            if (!deleted) {
                // Decoded whole before it is measured: a value that doesn't
                // fit counts as none, never as a part of itself.
                char *decoded = vela_strdup(value);
                vela_kde_unescape(decoded);
                if (strlen(decoded) < sizeof(values[k])) {
                    memcpy(values[k], decoded, strlen(decoded) + 1);
                }
                free(decoded);
            }
            if (strchr(flags, 'i') || section_locked || *file_locked) {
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
