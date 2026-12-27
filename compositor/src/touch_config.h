// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_CONFIG_H
#define VELA_TOUCH_CONFIG_H

#include <stdlib.h>
#include <string.h>

#include "swipe.h"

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
#define VELA_TOUCH_OUTPUT_SIZE 64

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

enum vela_touch_edge {
    VELA_EDGE_RIGHT,
    VELA_EDGE_LEFT,
    VELA_EDGE_BOTTOM,
    VELA_EDGE_TOP,
    VELA_EDGE_COUNT,
};

enum vela_edge_action {
    VELA_EDGE_OFF,
    VELA_EDGE_NOTIFICATIONS,
    VELA_EDGE_QUICK_SETTINGS,
    VELA_EDGE_TASK_VIEW,
    VELA_EDGE_START,
    VELA_EDGE_DESKTOP,
    VELA_EDGE_KEYBOARD, // reserved until the on-screen keyboard exists
};

enum vela_edge_fullscreen {
    VELA_FULLSCREEN_TAB,
    VELA_FULLSCREEN_DIRECT,
    VELA_FULLSCREEN_OFF,
};

// In enum order. Settings saves these names, also when the display
// language changes. The "keyboard" choice is reserved for a later step.
struct vela_touch_edge_setting {
    const char *key;
    enum vela_edge_action fallback;
};

static const struct vela_touch_edge_setting vela_touch_edges[VELA_EDGE_COUNT] = {
    { "touchscreen-edge-right", VELA_EDGE_NOTIFICATIONS },
    { "touchscreen-edge-left", VELA_EDGE_TASK_VIEW },
    { "touchscreen-edge-bottom", VELA_EDGE_START },
    { "touchscreen-edge-top", VELA_EDGE_OFF },
};

static const char *const vela_touch_actions[] = {
    "no",
    "notifications",
    "quick-settings",
    "task-view",
    "start",
    "desktop",
    "keyboard",
};

static inline enum vela_edge_action vela_touch_edge_action(const char *name, enum vela_edge_action fallback)
{
    for (size_t i = 0; i < sizeof(vela_touch_actions) / sizeof(vela_touch_actions[0]); ++i) {
        if (strcmp(name, vela_touch_actions[i]) == 0) {
            return (enum vela_edge_action)i;
        }
    }
    return fallback;
}

static inline enum vela_edge_fullscreen vela_touch_fullscreen(const char *name)
{
    if (strcmp(name, "yes") == 0) {
        return VELA_FULLSCREEN_DIRECT;
    }
    return strcmp(name, "no") == 0 ? VELA_FULLSCREEN_OFF : VELA_FULLSCREEN_TAB;
}

#define VELA_TOUCH_THREE_FINGERS VELA_SWIPE_APP
#define VELA_TOUCH_FOUR_FINGERS VELA_SWIPE_DESKTOP

#endif
