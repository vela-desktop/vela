// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "config.h"
#include "util.h"
#include "../../common/configlock.h"
#include "alloc/alloc.h"

#include "legacy_names.h"
#include "path_security.h"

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
static char *modernize(char *line)
{
    char *eq = strchr(line, '=');
    if (*line == '#' || !eq) {
        return NULL;
    }
    *eq = '\0';
    const char *key = vela_legacy_key(line);
    const char *value = vela_legacy_value(key ? key : line, eq + 1);
    char *result = key || value ? vela_asprintf("%s=%s", key ? key : line, value ? value : eq + 1) : NULL;
    *eq = '=';
    return result;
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

struct vela_reader vela_reader_open(const char *path)
{
    struct vela_reader reader = { 0 };
    reader.file = vela_config_open(path, &reader.missing);
    return reader;
}

bool vela_reader_next(struct vela_reader *reader)
{
    // getline can replace its buffer even when it fails. Keep the new
    // pointer and capacity together for the next read or for finish.
    char *line = reader->line;
    size_t capacity = reader->capacity;
    reader->status = vela_read_line(reader->file, &line, &capacity, &reader->length);
    reader->line = line;
    reader->capacity = capacity;
    if (reader->status > 0 && reader->length && reader->line[reader->length - 1] == '\n') {
        reader->line[--reader->length] = '\0';
    }
    return reader->status > 0;
}

bool vela_reader_finish(struct vela_reader *reader)
{
    free(reader->line);
    fclose(reader->file);
    return reader->status >= 0;
}

// CRLF files written on Windows or by some theme tools must match
// "[Icon Theme]" even when the line ends in "\r\n".
static bool next_trimmed(struct vela_reader *reader)
{
    if (!vela_reader_next(reader)) {
        return false;
    }
    while (reader->length && (reader->line[reader->length - 1] == '\r' || reader->line[reader->length - 1] == '\n')) {
        reader->line[--reader->length] = '\0';
    }
    return true;
}

bool vela_ini_next(struct vela_reader *ini)
{
    while (next_trimmed(ini)) {
        if (ini->line[0] == '[') {
            ini->value = NULL;
            return true;
        }
        char *eq = strchr(ini->line, '=');
        if (eq) {
            *eq = '\0';
            ini->value = eq + 1;
            return true;
        }
    }
    return false;
}

bool vela_ini_read(const char *path, const char *section, const char *const *keys, char (*values)[256], int count)
{
    for (int i = 0; i < count; ++i) {
        values[i][0] = '\0';
    }
    struct vela_reader ini = vela_reader_open(path);
    if (!ini.file) {
        return false;
    }
    size_t section_length = strlen(section);
    bool inside = false;
    while (vela_ini_next(&ini)) {
        if (!ini.value) {
            inside = (size_t)ini.length == section_length + 2 && strncmp(ini.line + 1, section, section_length) == 0
                && ini.line[ini.length - 1] == ']';
        } else if (inside) {
            for (int i = 0; i < count; ++i) {
                if (strcmp(ini.line, keys[i]) == 0) {
                    snprintf(values[i], sizeof(values[i]), "%s", ini.value);
                }
            }
        }
    }
    if (!vela_reader_finish(&ini)) {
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
static bool read_lines(const char *path, struct vela_strings *lines, bool *changed)
{
    struct vela_reader reader = vela_reader_open(path);
    if (!reader.file) {
        return reader.missing;
    }
    while (next_trimmed(&reader)) {
        char *modern = modernize(reader.line);
        if (modern && changed) {
            *changed = true;
        }
        vela_strings_take(lines, modern ? modern : vela_strdup(reader.line));
    }
    return vela_reader_finish(&reader);
}

// A new file in place of the old one: readers never see half a file.
// If `path` is a symlink (e.g. dotfile managers), replace its resolved target
// so the link is preserved.
static bool write_lines(const char *path, const struct vela_strings *lines)
{
    char resolved[PATH_MAX];
    const char *target = path;
    struct stat link_info;
    if (lstat(path, &link_info) == 0 && S_ISLNK(link_info.st_mode)) {
        if (realpath(path, resolved)) {
            target = resolved;
        }
    }
    // mkstemp uses 0600 regardless of umask, and prevents a predictable
    // .tmp symlink from redirecting configuration writes.
    char temporary[PATH_MAX + 8];
    int n = snprintf(temporary, sizeof(temporary), "%s.XXXXXX", target);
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
    if (!ok || rename(temporary, target) != 0) {
        unlink(temporary);
        return false;
    }
    return true;
}

static int entry_index(const struct vela_config *config, const char *key)
{
    for (int i = 0; i < config->count; ++i) {
        if (strcmp(config->entries[i].key, key) == 0) {
            return i;
        }
    }
    return config->count;
}

void vela_config_read(struct vela_config *config)
{
    memset(config, 0, sizeof(*config));
    char path[PATH_MAX];
    if (!vela_config_path("vela.conf", path, sizeof(path))) {
        return;
    }
    struct vela_strings lines = { 0 };
    // A partial read is no data, never some settings and defaults for the rest.
    if (read_lines(path, &lines, NULL)) {
        for (int i = 0; i < lines.count; ++i) {
            char *line = lines.items[i];
            char *eq = strchr(line, '=');
            if (*line == '#' || !eq) {
                continue;
            }
            *eq = '\0';
            int index = entry_index(config, line);
            if (index == config->count) {
                config->entries = vela_grow(config->entries, &config->capacity, index + 1, sizeof(*config->entries));
                ++config->count;
            } else {
                free(config->entries[index].key);
            }
            config->entries[index] = (struct vela_config_entry) { .key = line, .value = eq + 1 };
            lines.items[i] = NULL; // transferred to config
        }
    }
    vela_strings_free(&lines);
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
    int index = entry_index(config, key);
    return index == config->count ? fallback : config->entries[index].value;
}

bool vela_config_flag(const struct vela_config *config, const char *key, bool fallback)
{
    const char *value = vela_config_get(config, key, NULL);
    if (!value || !*value) {
        return fallback;
    }
    return strcmp(value, "yes") == 0 || strcmp(value, "1") == 0 || strcmp(value, "true") == 0;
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

    int lock = vela_config_lock_directory(dir);
    if (lock < 0) return false;
    struct vela_strings lines = { 0 };
    if (!read_lines(path, &lines, NULL)) {
        vela_strings_free(&lines);
        close(lock);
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
        vela_strings_push(&lines, "# Vela settings (written by the Settings app)");
    }
    if (!found) {
        vela_strings_push(&lines, wanted);
    }
    free(wanted);
    bool ok = write_lines(path, &lines);
    vela_strings_free(&lines);
    close(lock);
    return ok;
}

void vela_config_write(const char *key, const char *value)
{
    (void)vela_config_write_checked(key, value);
}

void vela_config_migrate(void)
{
    char path[PATH_MAX], dir[PATH_MAX];
    if (!vela_config_path("vela.conf", path, sizeof(path)) || !vela_config_path(NULL, dir, sizeof(dir))) {
        return;
    }
    int lock = vela_config_lock_directory(dir);
    if (lock < 0) return;
    struct vela_strings lines = { 0 };
    bool changed = false;
    if (read_lines(path, &lines, &changed) && changed) {
        write_lines(path, &lines);
    }
    vela_strings_free(&lines);
    close(lock);
}
