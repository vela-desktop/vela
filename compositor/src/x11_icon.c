// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "x11_icon.h"

// _NET_WM_ICON is a sequence of width, height and width*height CARDINALs.
// Prefer the smallest image that fills the 128px cache, else the largest
// available. Check the entire property, including any trailing records.
struct vela_x11_icon vela_x11_icon_choose(const uint32_t *words, size_t count)
{
    struct vela_x11_icon best = { 0 };
    if (!words || count > VELA_X11_ICON_MAX_WORDS) {
        return best;
    }
    uint32_t size = 0;
    while (count) {
        if (count < 2) {
            return (struct vela_x11_icon) { 0 };
        }
        uint32_t width = words[0], height = words[1];
        words += 2;
        count -= 2;
        if (!width || !height || width > count / height) {
            return (struct vela_x11_icon) { 0 };
        }
        uint32_t side = width > height ? width : height;
        if (side <= 512 && (size < 128 ? side > size : side >= 128 && side < size)) {
            best = (struct vela_x11_icon) { words, (int)width, (int)height };
            size = side;
        }
        size_t pixels = (size_t)width * height;
        words += pixels;
        count -= pixels;
    }
    return best;
}
