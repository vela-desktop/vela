// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_CURSOR_SIZE_H
#define VELA_CURSOR_SIZE_H

// The cursor sizes, in logical pixels, that [Mouse] cursorSize in kcminputrc
// may have: the compositor loads it (cursor_config.c), Settings writes it.
#define VELA_CURSOR_SIZE_MIN 8
#define VELA_CURSOR_SIZE_MAX 256
// The size when nothing chooses one.
#define VELA_CURSOR_SIZE_DEFAULT 24

#endif
