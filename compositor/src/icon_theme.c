// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "icon_theme.h"

#include "alloc/alloc.h"
#include "config.h"
#include "path_security.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

// Upper bound for an icon directory Size= entry in index.theme; real themes
// use values up to 512, and capping avoids signed overflow in distance math.
#define ICON_DIR_SIZE_MAX 1000000

static int parse_icon_size(const char *value)
{
    while (*value && isspace((unsigned char)*value)) {
        ++value;
    }
    if (!*value) {
        return 0;
    }
    char *end = NULL;
    errno = 0;
    const long parsed = strtol(value, &end, 10);
    if (end == value || errno == ERANGE || parsed < 0) {
        return 0;
    }
    while (*end && isspace((unsigned char)*end)) {
        ++end;
    }
    if (*end != '\0') {
        return 0;
    }
    return parsed > ICON_DIR_SIZE_MAX ? ICON_DIR_SIZE_MAX : (int)parsed;
}

int vela_icon_theme_dirs_read(const char *index, struct vela_icon_theme_dir **out)
{
    *out = NULL;
    // Like every metadata file: a FIFO or a device is refused without
    // waiting on it (path_security.h).
    int fd = vela_path_open_read(index);
    if (fd < 0) {
        return 0;
    }
    FILE *file = fdopen(fd, "r");
    if (!file) {
        close(fd);
        return 0;
    }
    struct vela_strings listed = { 0 };
    struct vela_icon_theme_dir *dirs = NULL; // all sections, then only the listed ones
    int count = 0;
    int capacity = 0;
    int current = -1; // the current section; -1: [Icon Theme] or none
    bool in_theme = false;
    char *line = NULL;
    size_t line_capacity = 0;
    ssize_t n = 0;
    int status;
    while ((status = vela_read_line(file, &line, &line_capacity, &n)) > 0) {
        while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
            line[--n] = '\0';
        }
        if (line[0] == '[') {
            in_theme = strcmp(line, "[Icon Theme]") == 0;
            current = -1;
            if (!in_theme && n >= 2 && line[n - 1] == ']') {
                line[n - 1] = '\0';
                for (int i = 0; i < count; ++i) {
                    if (strcmp(dirs[i].name, line + 1) == 0) {
                        current = i;
                    }
                }
                if (current < 0) {
                    dirs = vela_grow(dirs, &capacity, count + 1, sizeof(*dirs));
                    current = count++;
                    snprintf(dirs[current].name, sizeof(dirs[current].name), "%s", line + 1);
                    dirs[current].size = 0;
                    dirs[current].scalable = false;
                }
            }
            continue;
        }
        char *eq = strchr(line, '=');
        if (!eq) {
            continue;
        }
        *eq = '\0';
        const char *value = eq + 1;
        if (in_theme && strcmp(line, "Directories") == 0) {
            vela_strings_free(&listed);
            vela_strings_split(&listed, value, ',', false);
        } else if (current >= 0 && strcmp(line, "Size") == 0) {
            dirs[current].size = parse_icon_size(value);
        } else if (current >= 0 && strcmp(line, "Type") == 0) {
            dirs[current].scalable = strcmp(value, "Scalable") == 0;
        }
    }
    free(line);
    fclose(file);
    if (status < 0 || listed.count == 0) {
        // A partial index would list only some directories: treat it as no
        // index, like a missing one.
        vela_strings_free(&listed);
        free(dirs);
        return 0;
    }

    // In the order of Directories; a directory without a section counts as 0,
    // Threshold.
    struct vela_icon_theme_dir *result = VELA_NEW_N(struct vela_icon_theme_dir, (size_t)listed.count);
    for (int i = 0; i < listed.count; ++i) {
        snprintf(result[i].name, sizeof(result[i].name), "%s", listed.items[i]);
        for (int d = 0; d < count; ++d) {
            if (strcmp(dirs[d].name, listed.items[i]) == 0) {
                result[i].size = dirs[d].size;
                result[i].scalable = dirs[d].scalable;
            }
        }
    }
    const int listed_count = listed.count;
    vela_strings_free(&listed);
    free(dirs);
    *out = result;
    return listed_count;
}

int vela_icon_dir_score(const struct vela_icon_theme_dir *dir, int target_size, bool svg)
{
    int64_t diff = (int64_t)dir->size - (int64_t)target_size;
    if (diff < 0) {
        diff = -diff;
    }
    int64_t score = dir->scalable ? 0 : diff * 2;
    if (dir->size < target_size && !dir->scalable) {
        score += 1000; // enlarging a small PNG: last choice
    }
    score = svg ? (score > 0 ? score - 1 : 0) : score + 1;
    return score >= INT_MAX ? INT_MAX - 1 : (int)score;
}

void vela_icon_theme_chain_build(
    const char *const *icon_dirs, int icon_dir_count, const char *initial_theme, char ***chain_out, int *count_out)
{
    struct vela_strings chain = { 0 };
    struct vela_strings pending = { 0 };
    vela_strings_push(&pending, vela_path_component_safe(initial_theme) ? initial_theme : "breeze");
    char path[PATH_MAX];
    for (int next = 0; next < pending.count; ++next) {
        const char *name = pending.items[next];
        // A theme name is exactly one directory component. Inherited
        // names from index.theme must not escape the selected icon roots.
        if (!vela_path_component_safe(name) || vela_strings_contains(&chain, name)) {
            continue;
        }
        vela_strings_push(&chain, name);
        for (int i = 0; i < icon_dir_count; ++i) {
            if (!vela_format(path, sizeof(path), "%s/%s/index.theme", icon_dirs[i], name)) {
                continue;
            }
            if (access(path, F_OK) == 0) {
                static const char *const inherits_key[] = { "Inherits" };
                char inherits[1][256];
                vela_ini_read(path, "Icon Theme", inherits_key, inherits, 1);
                vela_strings_split(&pending, inherits[0], ',', true);
                break;
            }
        }
    }
    vela_strings_free(&pending);
    if (!vela_strings_contains(&chain, "hicolor")) {
        vela_strings_push(&chain, "hicolor");
    }
    *chain_out = chain.items;
    *count_out = chain.count;
}

void vela_icon_theme_chain_free(char **chain, int count)
{
    struct vela_strings list = { .items = chain, .count = count };
    vela_strings_free(&list);
}

bool vela_icon_png_size_acceptable(const unsigned char *data, size_t length)
{
    static const unsigned char signature[8] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n' };
    if (!data || length < 24 || memcmp(data, signature, 8) != 0 || memcmp(data + 12, "IHDR", 4) != 0) {
        return false;
    }
    const uint32_t width = (uint32_t)data[16] << 24 | (uint32_t)data[17] << 16 | (uint32_t)data[18] << 8 | data[19];
    const uint32_t height = (uint32_t)data[20] << 24 | (uint32_t)data[21] << 16 | (uint32_t)data[22] << 8 | data[23];
    return width > 0 && height > 0 && width <= VELA_ICON_PNG_SIDE_MAX && height <= VELA_ICON_PNG_SIDE_MAX;
}
