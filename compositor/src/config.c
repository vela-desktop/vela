// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "config.h"
#include "alloc/alloc.h"

#include "legacy_names.h"
#include "path_security.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

bool vela_config_path(const char *name, char *out, size_t size)
{
    const char *config = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    // Callers supply a fixed filename (or NULL for the directory). The
    // filename is never allowed to turn into a second filesystem path.
    if (!out || size == 0 || (name && !vela_path_component_safe(name))) {
        return false;
    }
    const char *file = name ? "/" : "";
    name = name ? name : "";
    int n;
    // XDG requires absolute base directories. Ignore a relative override
    // rather than letting it redirect settings beneath the working directory.
    if (config && *config == '/') {
        n = snprintf(out, size, "%s/vela%s%s", config, file, name);
    } else if (home && *home == '/') {
        n = snprintf(out, size, "%s/.config/vela%s%s", home, file, name);
    } else {
        return false;
    }
    return n > 0 && (size_t)n < size;
}

// The line with the current names (legacy_names.h): a new copy if it changed,
// NULL if it's fine as it is. Comments and empty lines stay.
static char *modernize(const char *line)
{
    const char *eq = strchr(line, '=');
    if (!*line || *line == '#' || !eq) {
        return NULL;
    }
    char *key = vela_strndup(line, (size_t)(eq - line));
    const char *value = eq + 1;
    const char *new_key = vela_legacy_key(key);
    const char *new_value = vela_legacy_value(new_key ? new_key : key, value);
    char *result = NULL;
    if (new_key || new_value) {
        result = vela_asprintf("%s=%s", new_key ? new_key : key, new_value ? new_value : value);
    }
    free(key);
    return result;
}

// The lines of a file, to rewrite it. Each line is allocated.
struct lines {
    char **items;
    int count;
    int capacity;
};

static void lines_push(struct lines *lines, char *line)
{
    lines->items = vela_grow(lines->items, &lines->capacity, lines->count + 1, sizeof(*lines->items));
    lines->items[lines->count++] = line;
}

static void lines_free(struct lines *lines)
{
    for (int i = 0; i < lines->count; ++i) {
        free(lines->items[i]);
    }
    free(lines->items);
}

FILE *vela_config_open(const char *path, bool *missing)
{
    errno = 0;
    int fd = vela_path_open_read(path);
    *missing = fd < 0 && errno == ENOENT;
    if (fd < 0) {
        return NULL;
    }
    FILE *file = fdopen(fd, "r");
    if (!file) {
        int error = errno;
        close(fd);
        errno = error;
    }
    return file;
}

int vela_read_line(FILE *file, char **line, size_t *capacity, ssize_t *length)
{
    // getline returns -1 both at the end and on an error. errno is cleared
    // right before the call (the caller's loop body may have set it), and the
    // stream's error flag is checked too: a failed allocation does not
    // necessarily set it. A failed allocation is fatal, as everywhere else
    // (docs/memory-allocation-policy.md, "getline").
    errno = 0;
    ssize_t n = getline(line, capacity, file);
    if (n >= 0) {
        *length = n;
        return 1;
    }
    if (errno == ENOMEM) {
        vela_oom(*capacity, 1, __FILE__, __LINE__);
    }
    return errno != 0 || ferror(file) ? -1 : 0;
}

bool vela_ini_read(const char *path, const char *section, const char *const *keys, char (*values)[256], int count)
{
    for (int i = 0; i < count; ++i) {
        values[i][0] = '\0';
    }
    bool missing = false;
    FILE *file = vela_config_open(path, &missing);
    if (!file) {
        return false;
    }
    size_t section_length = strlen(section);
    bool inside = false;
    char *line = NULL;
    size_t capacity = 0;
    ssize_t n = 0;
    int status;
    while ((status = vela_read_line(file, &line, &capacity, &n)) > 0) {
        // CRLF files (written on Windows or by some theme tools) end each
        // line with "\r\n": drop both, or "[Icon Theme]\r" is no section.
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = '\0';
        }
        if (line[0] == '[') {
            inside = (size_t)n == section_length + 2 && strncmp(line + 1, section, section_length) == 0
                && line[n - 1] == ']';
            continue;
        }
        char *eq = inside ? strchr(line, '=') : NULL;
        if (!eq) {
            continue;
        }
        *eq = '\0';
        for (int i = 0; i < count; ++i) {
            if (strcmp(line, keys[i]) == 0) {
                snprintf(values[i], sizeof(values[i]), "%s", eq + 1);
            }
        }
    }
    free(line);
    fclose(file);
    if (status < 0) {
        // A partial read is not a file without those keys that happens to be
        // short: report nothing rather than a mix.
        for (int i = 0; i < count; ++i) {
            values[i][0] = '\0';
        }
        return false;
    }
    return true;
}


// The file line by line, already with the current names; *changed if some
// still had the old ones. false when the file exists but could not be read
// whole: nothing derived from it may be written back.
static bool read_lines(const char *path, struct lines *lines, bool *changed)
{
    bool missing = false;
    FILE *file = vela_config_open(path, &missing);
    if (!file) {
        return missing;
    }
    char *line = NULL;
    size_t capacity = 0;
    ssize_t n = 0;
    int status;
    while ((status = vela_read_line(file, &line, &capacity, &n)) > 0) {
        if (n > 0 && line[n - 1] == '\n') {
            line[n - 1] = '\0';
        }
        char *modern = modernize(line);
        if (modern && changed) {
            *changed = true;
        }
        lines_push(lines, modern ? modern : vela_strdup(line));
    }
    free(line);
    fclose(file);
    return status == 0;
}

// A new file in place of the old one: readers never see half a file.
static bool write_lines(const char *path, const struct lines *lines)
{
    // mkstemp uses 0600 regardless of umask, and prevents a predictable
    // .tmp symlink from redirecting configuration writes.
    char temporary[PATH_MAX + 8];
    int n = snprintf(temporary, sizeof(temporary), "%s.XXXXXX", path);
    if (n < 0 || (size_t)n >= sizeof(temporary)) {
        return false;
    }
    int fd = mkstemp(temporary);
    if (fd < 0) {
        return false;
    }
    FILE *file = fdopen(fd, "w");
    if (!file) {
        close(fd);
        unlink(temporary);
        return false;
    }
    bool ok = true;
    for (int i = 0; i < lines->count; ++i) {
        ok = fprintf(file, "%s\n", lines->items[i]) >= 0 && ok;
    }
    ok = fclose(file) == 0 && ok;
    if (!ok || rename(temporary, path) != 0) {
        unlink(temporary);
        return false;
    }
    return true;
}

static void set_entry(struct vela_config *config, const char *line, size_t key_length)
{
    char *entry = vela_strdup(line);
    entry[key_length] = '\0';
    for (int i = 0; i < config->count; ++i) {
        if (strcmp(config->entries[i].key, entry) == 0) {
            free(config->entries[i].key);
            config->entries[i].key = entry;
            config->entries[i].value = entry + key_length + 1;
            return;
        }
    }
    config->entries = vela_grow(config->entries, &config->capacity, config->count + 1, sizeof(*config->entries));
    config->entries[config->count].key = entry;
    config->entries[config->count].value = entry + key_length + 1;
    ++config->count;
}

void vela_config_read(struct vela_config *config)
{
    memset(config, 0, sizeof(*config));
    char path[PATH_MAX];
    if (!vela_config_path("vela.conf", path, sizeof(path))) {
        return;
    }
    struct lines lines = { 0 };
    if (!read_lines(path, &lines, NULL)) {
        // A partial read is no data: never some settings and defaults for the rest.
        lines_free(&lines);
        return;
    }
    for (int i = 0; i < lines.count; ++i) {
        const char *line = lines.items[i];
        const char *eq = strchr(line, '=');
        if (*line && *line != '#' && eq) {
            set_entry(config, line, (size_t)(eq - line));
        }
    }
    lines_free(&lines);
}

void vela_config_finish(struct vela_config *config)
{
    for (int i = 0; i < config->count; ++i) {
        free(config->entries[i].key);
    }
    free(config->entries);
    memset(config, 0, sizeof(*config));
}

const char *vela_config_get(const struct vela_config *config, const char *key, const char *fallback)
{
    for (int i = 0; i < config->count; ++i) {
        if (strcmp(config->entries[i].key, key) == 0) {
            return config->entries[i].value;
        }
    }
    return fallback;
}

bool vela_config_flag(const struct vela_config *config, const char *key, bool fallback)
{
    const char *value = vela_config_get(config, key, NULL);
    if (!value || !*value) {
        return fallback;
    }
    return strcmp(value, "yes") == 0 || strcmp(value, "1") == 0 || strcmp(value, "true") == 0;
}

static int window_setting_number(const struct vela_config *config, const char *key, int fallback, int maximum)
{
    const char *text = vela_config_get(config, key, NULL);
    if (!text || !*text || isspace((unsigned char)*text)) {
        return fallback;
    }
    char *end;
    errno = 0;
    long number = strtol(text, &end, 10);
    if (errno || end == text || *end || number < INT_MIN || number > INT_MAX) {
        return fallback;
    }
    return number < 0 ? 0 : number > maximum ? maximum : (int)number;
}

struct vela_window_management vela_config_window_management(const struct vela_config *config)
{
    return (struct vela_window_management) {
        .smart = strcmp(vela_config_get(config, "window-placement", "simple"), "smart") == 0,
        .gap = window_setting_number(config, "window-gap", 16, 32),
        .center_threshold = window_setting_number(config, "window-center-threshold", 50, 100),
        .place_on_workspace = vela_config_flag(config, "window-place-on-workspace", true),
        .gaps_tiled = vela_config_flag(config, "window-gaps-tiled", false),
        .gaps_maximized = vela_config_flag(config, "window-gaps-maximized", false),
        .shortcuts = vela_config_flag(config, "window-placement-shortcuts", false),
    };
}

bool vela_config_write_checked(const char *key, const char *value)
{
    char dir[PATH_MAX];
    char path[PATH_MAX];
    if (!vela_config_path(NULL, dir, sizeof(dir)) || !vela_config_path("vela.conf", path, sizeof(path))) {
        return false;
    }
    if (mkdir(dir, 0700) < 0 && errno != EEXIST) {
        return false;
    }

    struct lines lines = { 0 };
    if (!read_lines(path, &lines, NULL)) {
        lines_free(&lines);
        return false; // never replace a file we could not read
    }
    char *wanted = vela_asprintf("%s=%s", key, value);
    size_t key_length = strlen(key);
    bool found = false;
    int kept = 0;
    for (int i = 0; i < lines.count; ++i) {
        char *line = lines.items[i];
        bool same_key = strncmp(line, key, key_length) == 0 && line[key_length] == '=';
        if (same_key && found) {
            free(line); // duplicates: one is left
            continue;
        }
        if (same_key) {
            free(line);
            line = vela_strdup(wanted);
            found = true;
        }
        lines.items[kept++] = line;
    }
    lines.count = kept;
    if (lines.count == 0) {
        lines_push(&lines, vela_strdup("# Vela settings (written by the Settings app)"));
    }
    if (!found) {
        lines_push(&lines, vela_strdup(wanted));
    }
    free(wanted);
    bool ok = write_lines(path, &lines);
    lines_free(&lines);
    return ok;
}

void vela_config_write(const char *key, const char *value)
{
    (void)vela_config_write_checked(key, value);
}

void vela_config_migrate(void)
{
    char path[PATH_MAX];
    if (!vela_config_path("vela.conf", path, sizeof(path))) {
        return;
    }
    struct lines lines = { 0 };
    bool changed = false;
    if (read_lines(path, &lines, &changed) && changed) {
        write_lines(path, &lines);
    }
    lines_free(&lines);
}
