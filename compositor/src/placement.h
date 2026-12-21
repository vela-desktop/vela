// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef VELA_PLACEMENT_H
#define VELA_PLACEMENT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Pure Window Tricks placement policy. Coordinates are logical pixels.
struct vela_place_rect {
    int64_t x, y, width, height;
};

struct vela_place_obstacle {
    struct vela_place_rect rect;
    double weight;
};

// Obstacles are in visual stacking order, topmost first. The caller supplies
// MRU weights independently. Returns false for invalid input or if the
// exact search would exceed its work limit.
bool vela_smart_place(struct vela_place_rect area, const struct vela_place_obstacle *obstacles, size_t count,
    int64_t width, int64_t height, int gap, bool ltr, int outer_margin, struct vela_place_rect *result);

// Explicit smart placement bypasses automatic large-window centering.
enum vela_place_mode {
    VELA_PLACE_AUTO,
    VELA_PLACE_SMART,
    VELA_PLACE_CENTER,
};

// Placement policy for a floating frame: fit to the inset work area, then
// choose smart (or explicit center) coordinates. Very crowded scenes fall
// back to centering the fitted frame. A too-tall smart frame is anchored
// at the upper-left; a too-wide frame fills the inset width.
bool vela_place_floating(struct vela_place_rect area, const struct vela_place_obstacle *obstacles, size_t count,
    int64_t width, int64_t height, int gap, int center_threshold, enum vela_place_mode mode,
    struct vela_place_rect *result);

#endif
