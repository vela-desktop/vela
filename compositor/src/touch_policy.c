// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch_policy.h"

#include "config.h"
#include "util.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// ------------------------------------------------------------- settings --

void vela_touch_settings_default(struct vela_touch_settings *settings)
{
    memset(settings, 0, sizeof(*settings));
    settings->enabled = true;
    settings->hold = true;
    settings->hold_ms = VELA_TOUCH_HOLD_MS;
    settings->double_tap_ms = VELA_TOUCH_DOUBLE_TAP_MS;
    settings->tolerance = VELA_TOUCH_TOLERANCE;
    settings->edges[VELA_EDGE_RIGHT] = VELA_EDGE_NOTIFICATIONS;
    settings->edges[VELA_EDGE_LEFT] = VELA_EDGE_TASK_VIEW;
    settings->edges[VELA_EDGE_BOTTOM] = VELA_EDGE_START;
    settings->fullscreen = VELA_FULLSCREEN_TAB;
    settings->three_fingers = VELA_SWIPE_APP;
    settings->four_fingers = VELA_SWIPE_DESKTOP;
}

static enum vela_edge_action edge_action(const char *name, enum vela_edge_action fallback)
{
    static const char *const names[] = {
        [VELA_EDGE_OFF] = "no",
        [VELA_EDGE_NOTIFICATIONS] = "notifications",
        [VELA_EDGE_QUICK_SETTINGS] = "quick-settings",
        [VELA_EDGE_TASK_VIEW] = "task-view",
        [VELA_EDGE_START] = "start",
        [VELA_EDGE_DESKTOP] = "desktop",
        [VELA_EDGE_KEYBOARD] = "keyboard",
    };
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); ++i) {
        if (strcmp(name, names[i]) == 0) {
            return (enum vela_edge_action)i;
        }
    }
    return fallback;
}

// A whole number brought into [min, max]; `fallback` if it isn't one.
static int number(const struct vela_config *config, const char *key, int fallback, int min, int max)
{
    const char *text = vela_config_get(config, key, "");
    char *end = NULL;
    // On overflow strtol returns LONG_MIN or LONG_MAX, which clamp to the
    // same endpoints as any other whole number outside the setting's range.
    long value = strtol(text, &end, 10);
    if (text == end || *end) {
        return fallback;
    }
    return value < min ? min : value > max ? max : (int)value;
}

void vela_touch_settings_read(struct vela_touch_settings *settings, const struct vela_config *config)
{
    vela_touch_settings_default(settings);
    settings->enabled = vela_config_flag(config, "touchscreen", true);
    const char *output = vela_config_get(config, "touchscreen-output", "");
    if (strlen(output) < sizeof(settings->output)) {
        strcpy(settings->output, output);
    }
    settings->hold = vela_config_flag(config, "touch-hold", true);
    settings->hold_ms =
        (uint32_t)number(config, "touch-hold-time", VELA_TOUCH_HOLD_MS, VELA_TOUCH_HOLD_MS_MIN, VELA_TOUCH_HOLD_MS_MAX);
    settings->double_tap_ms = (uint32_t)number(config, "touch-double-tap-time", VELA_TOUCH_DOUBLE_TAP_MS,
        VELA_TOUCH_DOUBLE_TAP_MS_MIN, VELA_TOUCH_DOUBLE_TAP_MS_MAX);
    settings->tolerance =
        number(config, "touch-tolerance", VELA_TOUCH_TOLERANCE, VELA_TOUCH_TOLERANCE_MIN, VELA_TOUCH_TOLERANCE_MAX);
    settings->indicator = vela_config_flag(config, "touch-indicator", false);
    static const char *const keys[VELA_EDGE_COUNT] = {
        [VELA_EDGE_RIGHT] = "touchscreen-edge-right",
        [VELA_EDGE_LEFT] = "touchscreen-edge-left",
        [VELA_EDGE_BOTTOM] = "touchscreen-edge-bottom",
        [VELA_EDGE_TOP] = "touchscreen-edge-top",
    };
    for (int i = 0; i < VELA_EDGE_COUNT; ++i) {
        settings->edges[i] = edge_action(vela_config_get(config, keys[i], ""), settings->edges[i]);
    }
    const char *fullscreen = vela_config_get(config, "touchscreen-edge-fullscreen", "");
    if (strcmp(fullscreen, "yes") == 0) {
        settings->fullscreen = VELA_FULLSCREEN_DIRECT;
    } else if (strcmp(fullscreen, "no") == 0) {
        settings->fullscreen = VELA_FULLSCREEN_OFF;
    }
    settings->three_fingers =
        vela_swipe_parse(vela_config_get(config, "touchscreen-three-fingers", ""), settings->three_fingers);
    settings->four_fingers =
        vela_swipe_parse(vela_config_get(config, "touchscreen-four-fingers", ""), settings->four_fingers);
}

// ------------------------------------------------------- output mapping --

int vela_touch_map_output(bool builtin, const struct vela_touch_output *outputs, size_t count, const char *configured)
{
    if (builtin) {
        for (size_t i = 0; i < count; ++i) {
            if (outputs[i].enabled && outputs[i].internal) {
                return (int)i;
            }
        }
    }
    int only = -1;
    size_t enabled = 0;
    for (size_t i = 0; i < count; ++i) {
        if (outputs[i].enabled) {
            only = (int)i;
            ++enabled;
        }
    }
    if (enabled == 1) {
        return only;
    }
    if (!builtin && configured && *configured) {
        for (size_t i = 0; i < count; ++i) {
            if (outputs[i].enabled && outputs[i].name && strcmp(outputs[i].name, configured) == 0) {
                return (int)i;
            }
        }
    }
    return -1;
}

// --------------------------------------------------------------- routing --

enum vela_touch_route vela_touch_route(const struct vela_touch_target *target)
{
    if (target->decoration) {
        return VELA_TOUCH_ROUTE_VELA;
    }
    // Nothing of an app (the gap between windows on an output without a
    // desktop): what a click there would do.
    if (!target->surface || target->x11) {
        return VELA_TOUCH_ROUTE_EMULATED;
    }
    return target->accepts_touch ? VELA_TOUCH_ROUTE_NATIVE : VELA_TOUCH_ROUTE_EMULATED;
}

// ---------------------------------------------------- the pointer's owner --

bool vela_pointer_owner_press(struct vela_pointer_owner *owner, enum vela_pointer_source source, uint32_t button)
{
    if (owner->count > 0 && owner->source != source) {
        return false;
    }
    for (int i = 0; i < owner->count; ++i) {
        if (owner->buttons[i] == button) {
            return true; // already down: a repeated press changes nothing
        }
    }
    if (owner->count == VELA_POINTER_OWNER_BUTTONS) {
        return false;
    }
    owner->source = source;
    owner->buttons[owner->count++] = button;
    return true;
}

bool vela_pointer_owner_release(struct vela_pointer_owner *owner, enum vela_pointer_source source, uint32_t button)
{
    if (owner->count == 0 || owner->source != source) {
        return false;
    }
    for (int i = 0; i < owner->count; ++i) {
        if (owner->buttons[i] == button) {
            owner->buttons[i] = owner->buttons[--owner->count];
            return true;
        }
    }
    return false;
}

bool vela_pointer_owner_motion(const struct vela_pointer_owner *owner, enum vela_pointer_source source)
{
    return owner->count == 0 || owner->source == source;
}

void vela_pointer_owner_reset(struct vela_pointer_owner *owner)
{
    memset(owner, 0, sizeof(*owner));
}

// ---------------------------------------------------- the emulated press --

enum vela_touch_press_action vela_touch_press_begin(
    struct vela_touch_press *press, double x, double y, uint32_t time_msec, bool immediate)
{
    press->x = x;
    press->y = y;
    press->time_msec = time_msec;
    press->state = immediate ? VELA_TOUCH_PRESS_PRESSED : VELA_TOUCH_PRESS_PENDING;
    return immediate ? VELA_TOUCH_PRESS_ACTION_PRESS : VELA_TOUCH_PRESS_ACTION_NONE;
}

enum vela_touch_press_action vela_touch_press_move(
    struct vela_touch_press *press, double x, double y, const struct vela_touch_settings *settings)
{
    if (press->state == VELA_TOUCH_PRESS_PENDING && hypot(x - press->x, y - press->y) > settings->tolerance) {
        press->state = VELA_TOUCH_PRESS_PRESSED; // a drag: it starts where the finger went down
        return VELA_TOUCH_PRESS_ACTION_PRESS;
    }
    return VELA_TOUCH_PRESS_ACTION_NONE;
}

// Milliseconds from `from` to `to` on a clock that wraps.
static uint32_t elapsed(uint32_t from, uint32_t to)
{
    return to - from;
}

enum vela_touch_press_action vela_touch_press_tick(
    struct vela_touch_press *press, uint32_t now_msec, const struct vela_touch_settings *settings)
{
    if (press->state != VELA_TOUCH_PRESS_PENDING) {
        return VELA_TOUCH_PRESS_ACTION_NONE;
    }
    uint32_t waited = elapsed(press->time_msec, now_msec);
    if (waited > INT32_MAX) {
        return VELA_TOUCH_PRESS_ACTION_NONE; // a time before the press: nothing yet
    }
    if (settings->hold) {
        if (waited >= settings->hold_ms) {
            press->state = VELA_TOUCH_PRESS_HELD;
            return VELA_TOUCH_PRESS_ACTION_HELD;
        }
        return VELA_TOUCH_PRESS_ACTION_NONE;
    }
    if (waited >= VELA_TOUCH_WAIT_MS) {
        press->state = VELA_TOUCH_PRESS_PRESSED;
        return VELA_TOUCH_PRESS_ACTION_PRESS;
    }
    return VELA_TOUCH_PRESS_ACTION_NONE;
}

bool vela_touch_press_deadline(
    const struct vela_touch_press *press, const struct vela_touch_settings *settings, uint32_t *when)
{
    if (press->state != VELA_TOUCH_PRESS_PENDING) {
        return false;
    }
    *when = press->time_msec + (settings->hold ? settings->hold_ms : VELA_TOUCH_WAIT_MS);
    return true;
}

enum vela_touch_press_action vela_touch_press_end(struct vela_touch_press *press)
{
    switch (press->state) {
    case VELA_TOUCH_PRESS_PENDING: press->state = VELA_TOUCH_PRESS_TAP; return VELA_TOUCH_PRESS_ACTION_TAP;
    case VELA_TOUCH_PRESS_HELD: press->state = VELA_TOUCH_PRESS_RIGHT_CLICK; return VELA_TOUCH_PRESS_ACTION_RIGHT_CLICK;
    case VELA_TOUCH_PRESS_PRESSED: press->state = VELA_TOUCH_PRESS_RELEASED; return VELA_TOUCH_PRESS_ACTION_RELEASE;
    default: return VELA_TOUCH_PRESS_ACTION_NONE;
    }
}

enum vela_touch_press_action vela_touch_press_device_cancel(struct vela_touch_press *press)
{
    switch (press->state) {
    case VELA_TOUCH_PRESS_PENDING:
    case VELA_TOUCH_PRESS_HELD: press->state = VELA_TOUCH_PRESS_CANCELLED; return VELA_TOUCH_PRESS_ACTION_NONE;
    case VELA_TOUCH_PRESS_PRESSED: press->state = VELA_TOUCH_PRESS_RELEASED; return VELA_TOUCH_PRESS_ACTION_RELEASE;
    default: return VELA_TOUCH_PRESS_ACTION_NONE;
    }
}

enum vela_touch_press_action vela_touch_press_take_back(struct vela_touch_press *press)
{
    switch (press->state) {
    case VELA_TOUCH_PRESS_PENDING:
    case VELA_TOUCH_PRESS_HELD: press->state = VELA_TOUCH_PRESS_CANCELLED; return VELA_TOUCH_PRESS_ACTION_NONE;
    case VELA_TOUCH_PRESS_PRESSED: press->state = VELA_TOUCH_PRESS_CANCELLED; return VELA_TOUCH_PRESS_ACTION_LEAVE;
    default: return VELA_TOUCH_PRESS_ACTION_NONE;
    }
}

bool vela_touch_press_pairable(
    const struct vela_touch_press *press, uint32_t now_msec, const struct vela_touch_settings *settings)
{
    if (press->state != VELA_TOUCH_PRESS_PENDING) {
        return false; // the hold is complete, or the button went down
    }
    uint32_t waited = elapsed(press->time_msec, now_msec);
    if (waited > INT32_MAX) {
        return true; // a time before the press: nothing decided yet
    }
    return waited < (settings->hold ? settings->hold_ms : VELA_TOUCH_WAIT_MS);
}

bool vela_touch_press_finished(const struct vela_touch_press *press)
{
    return press->state != VELA_TOUCH_PRESS_PENDING && press->state != VELA_TOUCH_PRESS_HELD
        && press->state != VELA_TOUCH_PRESS_PRESSED;
}

// ------------------------------------------------- two fingers at once --

void vela_pair_begin(
    struct vela_pair *pair, uint32_t first_msec, double first_x, double first_y, double second_x, double second_y)
{
    memset(pair, 0, sizeof(*pair));
    pair->state = VELA_PAIR_WAITING;
    pair->first_msec = first_msec;
    pair->start_x[0] = first_x;
    pair->start_y[0] = first_y;
    pair->start_x[1] = second_x;
    pair->start_y[1] = second_y;
    pair->last_x = (first_x + second_x) / 2.0;
    pair->last_y = (first_y + second_y) / 2.0;
    pair->down = 2;
}

bool vela_pair_move(struct vela_pair *pair, int index, double x, double y, double other_x, double other_y,
    const struct vela_touch_settings *settings, double *dx, double *dy)
{
    *dx = 0.0;
    *dy = 0.0;
    if (pair->state == VELA_PAIR_DONE || index < 0 || index > 1) {
        return false;
    }
    bool moved = hypot(x - pair->start_x[index], y - pair->start_y[index]) > settings->tolerance;
    if (pair->state == VELA_PAIR_WAITING) {
        if (!moved) {
            return false;
        }
        if (pair->down < 2) {
            pair->state = VELA_PAIR_DONE; // one finger left, and it moved: no tap
            return false;
        }
        pair->state = VELA_PAIR_SCROLLING;
    }
    double mid_x = (x + other_x) / 2.0;
    double mid_y = (y + other_y) / 2.0;
    *dx = mid_x - pair->last_x;
    *dy = mid_y - pair->last_y;
    pair->last_x = mid_x;
    pair->last_y = mid_y;
    return true;
}

bool vela_pair_end(struct vela_pair *pair, uint32_t now_msec, const struct vela_touch_settings *settings)
{
    if (pair->down > 0) {
        --pair->down;
    }
    if (pair->state == VELA_PAIR_SCROLLING) {
        pair->state = VELA_PAIR_DONE; // a finger lifted: the scroll is over
        return false;
    }
    if (pair->state != VELA_PAIR_WAITING || pair->down > 0) {
        return false;
    }
    pair->state = VELA_PAIR_DONE;
    // However far apart the fingers came down: a hand puts two fingers down
    // tens of milliseconds apart, and until the hold time nothing reached
    // the app (§5.6).
    return elapsed(pair->first_msec, now_msec) < settings->hold_ms;
}

bool vela_pair_cancel(struct vela_pair *pair)
{
    bool scrolling = pair->state == VELA_PAIR_SCROLLING;
    pair->state = VELA_PAIR_DONE;
    return scrolling;
}

// ------------------------------------------------------------ double tap --

bool vela_touch_double_tap(uint32_t first_msec, double first_x, double first_y, uint32_t second_msec, double second_x,
    double second_y, const struct vela_touch_settings *settings)
{
    return elapsed(first_msec, second_msec) <= settings->double_tap_ms
        && hypot(second_x - first_x, second_y - first_y) <= 2.0 * settings->tolerance;
}

double vela_touch_ring_progress(double elapsed_ms, uint32_t hold_ms)
{
    // A third of a short hold at most, so that most of it still shows.
    const double delay = hold_ms / 3.0 < VELA_TOUCH_RING_DELAY_MS ? hold_ms / 3.0 : VELA_TOUCH_RING_DELAY_MS;
    if (elapsed_ms < delay) {
        return -1.0;
    }
    if (elapsed_ms >= hold_ms) {
        return 1.0;
    }
    return (elapsed_ms - delay) / (hold_ms - delay);
}
