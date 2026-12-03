// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_ICON_THEME_H
#define VELA_ICON_THEME_H

// Pure C17 icon-theme index.theme parsing, theme inheritance resolution,
// directory scoring, and PNG IHDR dimension validation (compositor/src/icons.c).
// Free of wlroots, Cairo, and librsvg so both icons.c and libFuzzer run the
// exact same parsers.

#include <stdbool.h>
#include <stddef.h>

#define VELA_ICON_PNG_SIDE_MAX 4096u

// One directory listed in an icon theme's index.theme.
struct vela_icon_theme_dir {
    char name[256];
    int size;
    bool scalable;
};

// Parse `index` (an index.theme file) into a heap-allocated array returned via
// `*out` (caller frees with free()). Returns the number of entries, or 0 with
// `*out == NULL` on missing/invalid/empty index.
int vela_icon_theme_dirs_read(const char *index, struct vela_icon_theme_dir **out);

// Score a theme directory against a target pixel size; lower is better.
// Always returns a non-negative score strictly below INT_MAX without overflow.
int vela_icon_dir_score(const struct vela_icon_theme_dir *dir, int target_size, bool svg);

// Build the deduplicated icon theme inheritance chain starting from
// `initial_theme` (falling back to "breeze" if unsafe) and ending with
// "hicolor", consulting `<icon_dirs[i]>/<name>/index.theme`.
void vela_icon_theme_chain_build(
    const char *const *icon_dirs, int icon_dir_count, const char *initial_theme, char ***chain_out, int *count_out);

void vela_icon_theme_chain_free(char **chain, int count);

// Validate a PNG's 8-byte signature and IHDR width/height against
// VELA_ICON_PNG_SIDE_MAX before passing the buffer to Cairo.
bool vela_icon_png_size_acceptable(const unsigned char *data, size_t length);

#endif
