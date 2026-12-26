// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_CONFIG_H
#define VELA_TOUCH_CONFIG_H

#include <stdlib.h>

// vela.conf's tap settings (docs/touch.md §5.10), shared by the compositor,
// Settings and native Qt controls in the shell and Files.
#define VELA_TOUCH_HOLD_MS 500
#define VELA_TOUCH_HOLD_MS_MIN 300
#define VELA_TOUCH_HOLD_MS_MAX 2000
#define VELA_TOUCH_DOUBLE_TAP_MS 500
#define VELA_TOUCH_DOUBLE_TAP_MS_MIN 200
#define VELA_TOUCH_DOUBLE_TAP_MS_MAX 1500
#define VELA_TOUCH_TOLERANCE 8
#define VELA_TOUCH_TOLERANCE_MIN 4
#define VELA_TOUCH_TOLERANCE_MAX 32

// A whole number in range. On overflow strtol returns LONG_MIN or LONG_MAX,
// which clamp to the same endpoints as any other out-of-range value.
static inline int vela_touch_number(const char *text, int fallback, int minimum, int maximum)
{
    char *end = NULL;
    long value = strtol(text, &end, 10);
    if (text == end || *end) {
        return fallback;
    }
    return value < minimum ? minimum : value > maximum ? maximum : (int)value;
}

static inline int vela_touch_hold_time(const char *text)
{
    return vela_touch_number(text, VELA_TOUCH_HOLD_MS, VELA_TOUCH_HOLD_MS_MIN, VELA_TOUCH_HOLD_MS_MAX);
}

static inline int vela_touch_double_tap_time(const char *text)
{
    return vela_touch_number(
        text, VELA_TOUCH_DOUBLE_TAP_MS, VELA_TOUCH_DOUBLE_TAP_MS_MIN, VELA_TOUCH_DOUBLE_TAP_MS_MAX);
}

static inline int vela_touch_tolerance(const char *text)
{
    return vela_touch_number(text, VELA_TOUCH_TOLERANCE, VELA_TOUCH_TOLERANCE_MIN, VELA_TOUCH_TOLERANCE_MAX);
}

#endif
