// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Icon theme metadata, PNG IHDR validation, directory scoring, and app_id path
// safety (compositor/src/icon_theme.c, compositor/src/icons.c).

#include "fuzz.h"
#include "icon_theme.h"
#include "path_security.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size)
{
    // 1. PNG signature + IHDR dimension validation on raw bytes.
    if (vela_icon_png_size_acceptable(data, size)) {
        if (size < 24 || memcmp(data + 12, "IHDR", 4) != 0) {
            __builtin_trap();
        }
        const uint32_t width = (uint32_t)data[16] << 24 | (uint32_t)data[17] << 16 | (uint32_t)data[18] << 8 | data[19];
        const uint32_t height =
            (uint32_t)data[20] << 24 | (uint32_t)data[21] << 16 | (uint32_t)data[22] << 8 | data[23];
        if (width == 0 || height == 0 || width > VELA_ICON_PNG_SIDE_MAX || height > VELA_ICON_PNG_SIDE_MAX) {
            __builtin_trap();
        }
    }

    // 2. index.theme directory parsing + scoring.
    const char *index = vela_fuzz_config_file("index.theme", data, size);
    struct vela_icon_theme_dir *dirs = NULL;
    const int count = vela_icon_theme_dirs_read(index, &dirs);
    if (count < 0 || (count == 0 && dirs != NULL) || (count > 0 && dirs == NULL)) {
        __builtin_trap();
    }
    static const int target_sizes[] = { 16, 24, 32, 48, 256 };
    for (int i = 0; i < count; ++i) {
        if (strnlen(dirs[i].name, sizeof(dirs[i].name)) >= sizeof(dirs[i].name) || dirs[i].size < 0) {
            __builtin_trap();
        }
        (void)vela_relative_path_safe(dirs[i].name);
        for (size_t s = 0; s < sizeof(target_sizes) / sizeof(target_sizes[0]); ++s) {
            const int svg_score = vela_icon_dir_score(&dirs[i], target_sizes[s], true);
            const int png_score = vela_icon_dir_score(&dirs[i], target_sizes[s], false);
            if (svg_score < 0 || svg_score >= INT_MAX || png_score < 0 || png_score >= INT_MAX) {
                __builtin_trap();
            }
        }
    }
    free(dirs);

    // 3. Theme Inherits= chain resolution against <home>/vela/index.theme.
    const char *icon_roots[1] = { vela_fuzz_config_home() };
    char **chain = NULL;
    int chain_count = 0;
    vela_icon_theme_chain_build(icon_roots, 1, "vela", &chain, &chain_count);
    bool has_hicolor = false;
    for (int i = 0; i < chain_count; ++i) {
        if (!vela_path_component_safe(chain[i])) {
            __builtin_trap();
        }
        if (strcmp(chain[i], "hicolor") == 0) {
            has_hicolor = true;
        }
        for (int j = i + 1; j < chain_count; ++j) {
            if (strcmp(chain[i], chain[j]) == 0) {
                __builtin_trap();
            }
        }
    }
    if (!has_hicolor) {
        __builtin_trap();
    }
    vela_icon_theme_chain_free(chain, chain_count);

    // 4. Untrusted client app_id / relative path validation.
    char app_id[512];
    const size_t copy = size < sizeof(app_id) - 1 ? size : sizeof(app_id) - 1;
    memcpy(app_id, data, copy);
    app_id[copy] = '\0';
    if (vela_path_component_safe(app_id)) {
        if (!app_id[0] || strchr(app_id, '/') != NULL || strcmp(app_id, ".") == 0 || strcmp(app_id, "..") == 0) {
            __builtin_trap();
        }
    }
    (void)vela_relative_path_safe(app_id);
    return 0;
}
