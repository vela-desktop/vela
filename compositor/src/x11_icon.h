// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_X11_ICON_H
#define VELA_X11_ICON_H

#include <stddef.h>
#include <stdint.h>

// Two MiB covers a 512px icon and its smaller variants in one GetProperty.
enum { VELA_X11_ICON_MAX_WORDS = 2 * 1024 * 1024 / sizeof(uint32_t) };

struct vela_x11_icon {
    const uint32_t *pixels; // straight ARGB borrowed from the property, NULL if unusable
    int width, height;
};

struct vela_x11_icon vela_x11_icon_choose(const uint32_t *words, size_t count);

#endif
