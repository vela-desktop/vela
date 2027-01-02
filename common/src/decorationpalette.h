// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

// The title and resting button ink in premultiplied ARGB8. The shell
// checks contrast against the same opaque colors the compositor draws.
#define VELA_TITLE_DARK_ACTIVE 0xffffffffu
#define VELA_TITLE_DARK_INACTIVE 0xff9a9a9au
#define VELA_TITLE_LIGHT_ACTIVE 0xff1a1a1au
#define VELA_TITLE_LIGHT_INACTIVE 0xff8f8f8fu

// Minimize and Maximize hover. White in dark mode, black in light mode.
// scripts/check-shared-values.py also checks Theme.subtleHover in QML.
#define HOVER_DARK_ALPHA 0.061f
#define HOVER_LIGHT_ALPHA 0.037f
