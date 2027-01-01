// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#undef NDEBUG
#include "x11_icon.h"

#include <assert.h>

static void choose_size(void)
{
    // The chosen pixels must belong to the right record, even when the
    // smaller variants follow the larger ones.
    static uint32_t words[VELA_X11_ICON_MAX_WORDS + 1];
    const int sides[] = { 16, 64, 32, 512, 256, 128, 48, 192 };
    const int expected[] = { 16, 64, 64, 512, 256, 128, 128, 128 };
    size_t count = 0;
    for (size_t i = 0; i < sizeof(sides) / sizeof(sides[0]); i++) {
        int side = sides[i];
        words[count++] = side;
        words[count++] = side;
        words[count] = 0x80ff0000u | (uint32_t)side;
        count += (size_t)side * side;
        struct vela_x11_icon icon = vela_x11_icon_choose(words, count);
        assert(icon.width == expected[i] && icon.height == expected[i]);
        assert(icon.pixels && icon.pixels[0] == (0x80ff0000u | (uint32_t)expected[i]));
    }
    assert(!vela_x11_icon_choose(words, count - 1).pixels);
    assert(!vela_x11_icon_choose(words, count + 1).pixels);

    // A skippable large record, then a valid one, one word over budget.
    words[0] = VELA_X11_ICON_MAX_WORDS - 4;
    words[1] = 1;
    words[VELA_X11_ICON_MAX_WORDS - 2] = 1;
    words[VELA_X11_ICON_MAX_WORDS - 1] = 1;
    assert(!vela_x11_icon_choose(words, VELA_X11_ICON_MAX_WORDS + 1).pixels);
    // Shorten the first record by one word to fit the budget exactly.
    words[0]--;
    words[VELA_X11_ICON_MAX_WORDS - 3] = 1;
    struct vela_x11_icon last = vela_x11_icon_choose(words, VELA_X11_ICON_MAX_WORDS);
    assert(last.pixels == &words[VELA_X11_ICON_MAX_WORDS - 1]);
    assert(!vela_x11_icon_choose(words, VELA_X11_ICON_MAX_WORDS - 1).pixels);
}

int main(void)
{
    choose_size();
    assert(!vela_x11_icon_choose(NULL, 0).pixels);
    // Each malformed final record invalidates the whole property, even if
    // a 32-bit multiplication would wrap to the remaining pixel count.
    const uint32_t short_header[] = { 1, 1, 0xffffffff, 1 };
    const uint32_t zero_width[] = { 1, 1, 0xffffffff, 0, 1 };
    const uint32_t zero_height[] = { 1, 1, 0xffffffff, 1, 0 };
    const uint32_t overflow[] = { 1, 1, 0xffffffff, UINT32_MAX, UINT32_MAX, 0 };
    assert(!vela_x11_icon_choose(short_header, 4).pixels);
    assert(!vela_x11_icon_choose(zero_width, 5).pixels);
    assert(!vela_x11_icon_choose(zero_height, 5).pixels);
    assert(!vela_x11_icon_choose(overflow, 6).pixels);

    // A complete but unsupported size can be skipped safely.
    const uint32_t words[520] = { 513, 1, [515] = 1, 3, 0, 0xffffffff, 0 };
    assert(!vela_x11_icon_choose(words, 515).pixels);
    struct vela_x11_icon icon = vela_x11_icon_choose(words, 520);
    assert(icon.width == 1 && icon.height == 3 && icon.pixels == &words[517]);
    return 0;
}
