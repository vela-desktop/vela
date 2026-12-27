// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_GESTURE_H
#define VELA_TOUCH_GESTURE_H

#include "touch_policy.h"

// Edge recognition is in displayed logical pixels, after output transform.
// Give a stationary app contact back before even the shortest long press.
#define VELA_EDGE_ZONE 16
#define VELA_EDGE_THRESHOLD 32
#define VELA_EDGE_WAIT_MS 200
#define VELA_EDGE_SAMPLES 64
#define VELA_TAB_LIFETIME_MS 2000

struct vela_touch_sample {
    double x, y;
    uint32_t time_msec;
};

struct vela_held_edge {
    enum vela_touch_edge edge;
    int count; // 0 when not holding, otherwise down and subsequent motions
    struct vela_touch_sample samples[VELA_EDGE_SAMPLES];
};

enum vela_edge_result {
    VELA_EDGE_WAIT,
    VELA_EDGE_REPLAY,
    VELA_EDGE_CLAIM,
};

// The nearest active edge, or VELA_EDGE_COUNT. Coordinates relative to
// this display alone, including edges shared with another display.
enum vela_touch_edge vela_touch_edge_at(
    const struct vela_touch_settings *settings, double x, double y, double width, double height, bool fullscreen);
enum vela_edge_result vela_touch_edge_move(struct vela_held_edge *held, struct vela_touch_sample sample);

// A single finger moving away from a stationary hand is not a swipe.
// Use the centroid after each finger has started in the same direction.
struct vela_swipe_contact {
    double dx, dy;
};

bool vela_touch_swipe_motion(const struct vela_swipe_contact *contacts, int count, double *dx, double *dy);

#endif
