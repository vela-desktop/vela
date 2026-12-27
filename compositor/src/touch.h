// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_H
#define VELA_TOUCH_H

// Touchscreens and pens (docs/touch.md): each device mapped to one
// output (§5.2); a touch sequence going to an app over wl_touch, to an app
// over an emulated pointer, or to Vela's title bar (§5.3); the pen as a mouse
// (§5.4); press and hold, the two-finger tap and two-finger scrolling (§5.6);
// gestures (§5.7) and the pointer's one owner shared with the mouse (invariant 3). The
// decisions are touch_policy.c's and touch_sequence.c's; this applies them
// with wlroots.
//
// Without touch or tablet devices nothing here listens or runs (invariant 6).

#include <stdbool.h>
#include <stdint.h>

#include "touch_policy.h"

struct vela_server;
struct vela_view;
struct wlr_input_device;
struct wlr_seat;
struct wlr_seat_client;

struct vela_touch;

struct vela_touch *vela_touch_create(struct vela_server *server);
// Before the backend and the seat go.
void vela_touch_destroy(struct vela_touch *touch);

// A touch (WLR_INPUT_DEVICE_TOUCH) or tablet (WLR_INPUT_DEVICE_TABLET)
// device appeared. `builtin`: udev marks it as built in, or a test device
// says so.
void vela_touch_add_device(struct vela_touch *touch, struct wlr_input_device *device, bool builtin);
// At least one touchscreen: the seat advertises touch.
bool vela_touch_has_touchscreen(const struct vela_touch *touch);

// vela.conf was read again: the settings and the mapping.
void vela_touch_reload(struct vela_touch *touch, const struct vela_config *config);

// The screen locks: every sequence in progress ends without reaching
// anybody (invariant 4).
void vela_touch_cancel_all(struct vela_touch *touch);
// End the current two-finger scroll before changing pointer focus.
void vela_touch_end_scroll(struct vela_touch *touch, uint32_t time_msec);
bool vela_touch_swiping(const struct vela_touch *touch);
void vela_touch_cancel_gestures(struct vela_touch *touch);
// After restacking, a fullscreen edge tab may no longer be relevant.
void vela_touch_check_tabs(struct vela_touch *touch);

// The pointer's owner (invariant 3), for the mouse and the touchpad: false
// if their button or motion must be ignored because a finger or the pen
// holds the pointer.
bool vela_touch_admit_mouse_button(struct vela_touch *touch, uint32_t button, bool pressed);
bool vela_touch_admit_mouse_motion(struct vela_touch *touch);

// The live point that started the seat's current implicit touch grab.
struct wlr_touch_point *vela_touch_serial_point(struct wlr_seat *seat, struct wlr_seat_client *client, uint32_t serial);
// The active touch behind an app's window-menu, move or resize request.
struct wlr_touch_point *vela_touch_grab_point(struct vela_view *view, struct wlr_seat_client *client, uint32_t serial);

// An app with its own title bar asks to move or resize its window (`mode`:
// enum vela_cursor_mode) with `serial` from a touch down: if it is the only
// finger on wl_touch and it is on that window, the app gets wl_touch.cancel
// and the finger drives the grab until it lifts (§5.3). False: not a touch
// grab (the pointer's rules apply).
bool vela_touch_begin_app_grab(struct vela_server *server, struct vela_view *view, struct wlr_seat_client *client,
    uint32_t serial, int mode, uint32_t edges);

// Where the finger on wl_touch whose seat point is `seat_id` is, in the
// layout: false if no such finger is down.
bool vela_touch_point_at(struct vela_touch *touch, int32_t seat_id, double *lx, double *ly);

// The hold ring's frame at `now_ms` (presentation time, ms; §5.6): true
// while it still grows.
bool vela_touch_tick(struct vela_touch *touch, double now_ms);

#endif
