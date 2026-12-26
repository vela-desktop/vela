// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch_gesture.h"

#include <math.h>

_Static_assert(VELA_EDGE_WAIT_MS < VELA_TOUCH_HOLD_MS_MIN, "an edge cannot consume a hold");

enum vela_touch_edge vela_touch_edge_at(
    const struct vela_touch_settings *settings, double x, double y, double width, double height, bool fullscreen)
{
    if (!settings->enabled || (fullscreen && settings->fullscreen == VELA_FULLSCREEN_OFF) || x < 0 || y < 0
        || x >= width || y >= height) {
        return VELA_EDGE_COUNT;
    }
    const double distances[VELA_EDGE_COUNT] = {
        [VELA_EDGE_RIGHT] = width - x,
        [VELA_EDGE_LEFT] = x,
        [VELA_EDGE_BOTTOM] = height - y,
        [VELA_EDGE_TOP] = y,
    };
    double nearest = VELA_EDGE_ZONE;
    enum vela_touch_edge edge = VELA_EDGE_COUNT;
    for (int i = 0; i < VELA_EDGE_COUNT; ++i) {
        if (distances[i] < nearest && settings->edges[i] != VELA_EDGE_OFF && settings->edges[i] != VELA_EDGE_KEYBOARD) {
            nearest = distances[i];
            edge = (enum vela_touch_edge)i;
        }
    }
    return edge;
}

enum vela_edge_result vela_touch_edge_move(struct vela_held_edge *held, struct vela_touch_sample sample)
{
    const struct vela_touch_sample start = held->samples[0];
    if (sample.time_msec - start.time_msec >= VELA_EDGE_WAIT_MS || held->count >= VELA_EDGE_SAMPLES) {
        return VELA_EDGE_REPLAY;
    }
    const double dx = sample.x - start.x, dy = sample.y - start.y;
    const bool horizontal = held->edge == VELA_EDGE_LEFT || held->edge == VELA_EDGE_RIGHT;
    const double across = horizontal ? fabs(dy) : fabs(dx);
    double inward = horizontal ? dx : dy;
    if (held->edge == VELA_EDGE_RIGHT || held->edge == VELA_EDGE_BOTTOM) {
        inward = -inward;
    }
    if (across >= VELA_EDGE_ZONE && across >= inward) {
        return VELA_EDGE_REPLAY;
    }
    if (inward >= VELA_EDGE_THRESHOLD) {
        return VELA_EDGE_CLAIM;
    }
    held->samples[held->count++] = sample;
    return VELA_EDGE_WAIT;
}

bool vela_touch_swipe_motion(const struct vela_swipe_contact *contacts, int count, double *dx, double *dy)
{
    if (count != 3 && count != 4) {
        return false;
    }
    double x = 0.0, y = 0.0;
    for (int i = 0; i < count; ++i) {
        x += contacts[i].dx;
        y += contacts[i].dy;
    }
    *dx = x / count;
    *dy = y / count;
    const bool horizontal = fabs(x) > fabs(y);
    const double along = horizontal ? *dx : *dy;
    if (fabs(along) < 32.0) {
        return false;
    }
    for (int i = 0; i < count; ++i) {
        const double delta = horizontal ? contacts[i].dx : contacts[i].dy;
        if ((along > 0.0 ? delta : -delta) < 8.0) {
            return false;
        }
    }
    return true;
}
