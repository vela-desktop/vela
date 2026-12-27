// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SWIPE_H
#define VELA_SWIPE_H

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

// The touchpad and each touchscreen own separate gesture state. The
// switcher and the actions they drive are shared.
enum vela_swipe_action {
    VELA_SWIPE_NONE,
    VELA_SWIPE_APP,
    VELA_SWIPE_DESKTOP,
    VELA_SWIPE_OTHER, // touchpad compatibility for unknown values: vertical gestures only
};

static inline enum vela_swipe_action vela_swipe_parse(const char *name, enum vela_swipe_action fallback)
{
    if (strcmp(name, "app") == 0) {
        return VELA_SWIPE_APP;
    }
    if (strcmp(name, "desktop") == 0) {
        return VELA_SWIPE_DESKTOP;
    }
    return strcmp(name, "no") == 0 ? VELA_SWIPE_NONE : fallback;
}

struct vela_swipe {
    bool ours;
    enum vela_swipe_action action;
    double dx, dy;
    int steps;
    uint64_t switcher; // which switcher this swipe opened, if any
};

#endif
