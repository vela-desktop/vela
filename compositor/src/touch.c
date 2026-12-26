// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch.h"

#include "touch_sequence.h"

#include "alloc/alloc.h"
#include "config.h"
#include "focus.h"
#include "geometry.h"
#include "input.h"
#include "interact.h"
#include "layer.h"
#include "listen.h"
#include "lock.h"
#include "output.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "util.h"
#include "view.h"
#include "workspace.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/config.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_tablet_tool.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/util/log.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif

struct vela_touch_device {
    struct wl_list link; // vela_touch.devices
    struct vela_touch *touch;
    struct wlr_input_device *wlr;
    bool builtin;
    bool tablet; // a pen, not a touchscreen
    struct wlr_output *output; // the output it is mapped to; NULL: its input is ignored
    struct wlr_box output_box; // that output's place when mapped, to see it change
    enum wl_output_transform output_transform;
    float output_scale;
    struct wl_listener destroy;

    // Touchscreen: the sequence in progress (§5.3), and its press timer.
    struct vela_touch_sequence sequence;
    struct wl_event_source *press_timer;

    // Pen (§5.4).
    struct vela_touch_pen pen;
    double pen_x, pen_y; // the tool's position, 0-1
};

struct vela_touch {
    struct vela_server *server;
    struct wl_list devices; // vela_touch_device.link
    // The decisions (touch_sequence.c): settings, the pointer's owner,
    // the sequences' shared state.
    struct vela_touch_core core;
    // What the last route_at() found, for native_down().
    struct vela_hit hit;
    // The second half of a tap or a right click (§5.6): the release, after
    // the gap.
    struct wl_event_source *release_timer;
    // The ring under a held finger (§5.6), for one device's press at a time;
    // its nodes are made the first time and kept.
    struct vela_tree *ring; // the track, round, with a shadow
    struct vela_tree *ring_fill; // grows from the center
    struct vela_rect_node *ring_track_rect;
    struct vela_rect_node *ring_fill_rect;
    struct vela_touch_device *ring_device;
    double ring_start_ms; // when the finger went down, on vela_now_ns()'s clock
    uint32_t ring_hold_ms;

    bool listening; // only while there are devices (invariant 6)
    struct wl_listener touch_down;
    struct wl_listener touch_up;
    struct wl_listener touch_motion;
    struct wl_listener touch_cancel;
    struct wl_listener touch_frame;
    struct wl_listener tool_axis;
    struct wl_listener tool_proximity;
    struct wl_listener tool_tip;
    struct wl_listener tool_button;
    struct wl_listener layout_change;
};

static uint32_t now_msec(void)
{
    return (uint32_t)(vela_now_ns() / VELA_NS_PER_MS);
}

// ---------------------------------------------------------------- devices --

static struct vela_touch_device *device_of(struct vela_touch *touch, struct wlr_input_device *wlr)
{
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        if (device->wlr == wlr) {
            return device;
        }
    }
    return NULL;
}

bool vela_touch_has_touchscreen(const struct vela_touch *touch)
{
    const struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        if (!device->tablet) {
            return true;
        }
    }
    return false;
}

// ----------------------------------------------------- the emulated pointer --

// The pointer moves to (lx, ly), as the mouse would move it; the pointer's
// owner allowed it (touch_sequence.c).
static void op_pointer_motion(void *data, enum vela_pointer_source source, double lx, double ly, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    wlr_cursor_warp_closest(server->cursor, NULL, lx, ly);
    server->interaction->touch = source == VELA_POINTER_SOURCE_FINGER;
    vela_interact_motion(server, time_msec);
    server->interaction->touch = false;
    wlr_seat_pointer_notify_frame(server->seat);
}

// A button of the emulated pointer, through the same code as the mouse's.
static void op_pointer_button(
    void *data, enum vela_pointer_source source, uint32_t button, bool pressed, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    struct vela_interaction *interaction = server->interaction;
    struct wlr_pointer_button_event event = {
        .pointer = NULL,
        .time_msec = time_msec,
        .button = button,
        .state = pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED,
    };
    interaction->touch = source == VELA_POINTER_SOURCE_FINGER;
    interaction->touch_double_tap_ms = touch->core.settings.double_tap_ms;
    interaction->touch_tolerance = touch->core.settings.tolerance;
    vela_interact_button(server, &event);
    interaction->touch = false;
    wlr_seat_pointer_notify_frame(server->seat);
}

static void op_abandon_press(void *data, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    vela_interact_abandon_press(touch->server, time_msec);
}

static int handle_release_timer(void *data)
{
    struct vela_touch *touch = data;
    vela_touch_core_flush_release(&touch->core, now_msec());
    return 0;
}

static bool op_arm_release(void *data, uint32_t delay_ms)
{
    struct vela_touch *touch = data;
    if (!touch->release_timer) {
        touch->release_timer = wl_event_loop_add_timer(touch->server->loop, handle_release_timer, touch);
    }
    return touch->release_timer && wl_event_source_timer_update(touch->release_timer, (int)delay_ms) == 0;
}

static void op_disarm_release(void *data)
{
    struct vela_touch *touch = data;
    if (touch->release_timer) {
        wl_event_source_timer_update(touch->release_timer, 0);
    }
}

// Scrolling with two fingers: continuous axis events in the touchscreen's
// natural direction, content following the fingers (§5.6).
static void op_scroll(void *data, double dx, double dy, uint32_t time_msec, bool stop)
{
    struct vela_touch *touch = data;
    struct wlr_seat *seat = touch->server->seat;
    struct wlr_surface *focused = seat->pointer_state.focused_surface;
    double density = focused ? vela_surface_density(focused) : 1.0;
    if (stop || dy != 0.0) {
        wlr_seat_pointer_notify_axis(seat, time_msec, WL_POINTER_AXIS_VERTICAL_SCROLL, stop ? 0.0 : -dy * density, 0,
            WL_POINTER_AXIS_SOURCE_FINGER, WL_POINTER_AXIS_RELATIVE_DIRECTION_INVERTED);
    }
    if (stop || dx != 0.0) {
        wlr_seat_pointer_notify_axis(seat, time_msec, WL_POINTER_AXIS_HORIZONTAL_SCROLL, stop ? 0.0 : -dx * density, 0,
            WL_POINTER_AXIS_SOURCE_FINGER, WL_POINTER_AXIS_RELATIVE_DIRECTION_INVERTED);
    }
    wlr_seat_pointer_notify_frame(seat);
}

static bool op_seat_id_live(void *data, int32_t seat_id)
{
    struct vela_touch *touch = data;
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
            if (device->sequence.fingers[i].down && device->sequence.fingers[i].seat_id == seat_id) {
                return true;
            }
        }
    }
    return false;
}

static bool op_locked(void *data)
{
    struct vela_touch *touch = data;
    return touch->server->locked;
}

static void op_hide_cursor(void *data)
{
    struct vela_touch *touch = data;
    vela_input_hide_cursor(touch->server->input);
}

static void op_show_cursor(void *data)
{
    struct vela_touch *touch = data;
    vela_input_show_cursor(touch->server->input);
}

static int handle_press_timer(void *data)
{
    struct vela_touch_device *device = data;
    vela_touch_sequence_tick(&device->touch->core, &device->sequence, now_msec());
    return 0;
}

// --------------------------------------------------------------- the ring --

static void ring_hide(struct vela_touch *touch)
{
    touch->ring_device = NULL;
    if (touch->ring) {
        vela_node_set_enabled(&touch->ring->node, false);
    }
}

static void ring_create(struct vela_touch *touch)
{
    struct vela_server *server = touch->server;
    const double size = VELA_TOUCH_RING_SIZE;
    touch->ring = vela_tree_create(server->layers.drag);
    touch->ring->node.ignores_input = true;
    vela_tree_set_shape(touch->ring,
        &(struct vela_shape) { .enabled = true, .width = size, .height = size, .radius = size / 2.0, .shadow = true });
    touch->ring_track_rect = vela_rect_node_create(touch->ring, size, size, &(struct wlr_render_color) { 0 });
    touch->ring_fill = vela_tree_create(touch->ring);
    touch->ring_fill_rect = vela_rect_node_create(touch->ring_fill, 0.0, 0.0, &(struct wlr_render_color) { 0 });
    vela_node_set_enabled(&touch->ring->node, false);
}

// `progress` 0 to 1: the fill grows from the center until it covers the
// track.
static void ring_layout(struct vela_touch *touch, double progress)
{
    const double size = VELA_TOUCH_RING_SIZE;
    const double fill = size * progress;
    vela_node_set_enabled(&touch->ring_fill->node, fill >= 1.0);
    if (fill < 1.0) {
        return;
    }
    vela_node_set_position(&touch->ring_fill->node, (size - fill) / 2.0, (size - fill) / 2.0);
    vela_tree_set_shape(touch->ring_fill,
        &(struct vela_shape) { .enabled = true, .width = fill, .height = fill, .radius = fill / 2.0 });
    vela_rect_node_set_size(touch->ring_fill_rect, fill, fill);
}

// The ring follows the device's press: shown when it starts waiting for the
// hold, gone when it is decided otherwise or taken back.
static void ring_sync(struct vela_touch_device *device)
{
    struct vela_touch *touch = device->touch;
    const struct vela_touch_sequence *sequence = &device->sequence;
    if (!vela_touch_sequence_ring_wanted(sequence, touch->server->locked)) {
        if (touch->ring_device == device) {
            ring_hide(touch);
        }
        return;
    }
    if (touch->ring_device == device) {
        return; // growing already
    }
    struct vela_server *server = touch->server;
    if (!touch->ring) {
        ring_create(touch);
    }
    touch->ring_device = device;
    // From the finger's touch down, on the frames' clock.
    touch->ring_start_ms = (double)vela_now_ns() / 1e6 - (double)(uint32_t)(now_msec() - sequence->press.time_msec);
    touch->ring_hold_ms = sequence->settings.hold_ms;
    // The accent fills a light track, so that it shows on any window.
    const struct wlr_render_color accent = server->accent;
    const float fill_alpha = 0.85f;
    vela_rect_node_set_color(touch->ring_track_rect, &(struct wlr_render_color) { 0.35f, 0.35f, 0.35f, 0.35f });
    vela_rect_node_set_color(touch->ring_fill_rect,
        &(struct wlr_render_color) { accent.r * fill_alpha, accent.g * fill_alpha, accent.b * fill_alpha, fill_alpha });
    vela_node_set_position(&touch->ring->node, sequence->press.x - VELA_TOUCH_RING_SIZE / 2.0,
        sequence->press.y - VELA_TOUCH_RING_SIZE / 2.0);
    vela_node_raise_to_top(&touch->ring->node);
    vela_node_set_enabled(&touch->ring->node, false); // until its delay is over
    vela_server_schedule_frames(server);
}

bool vela_touch_tick(struct vela_touch *touch, double now_ms)
{
    if (!touch || !touch->ring_device) {
        return false;
    }
    double progress = vela_touch_ring_progress(now_ms - touch->ring_start_ms, touch->ring_hold_ms);
    vela_node_set_enabled(&touch->ring->node, progress >= 0.0);
    if (progress >= 0.0) {
        ring_layout(touch, progress);
    }
    return progress < 1.0;
}

// The ring, and the press's next deadline (the hold, or the wait without
// it) on a timer.
static void op_schedule(void *data, struct vela_touch_sequence *sequence)
{
    struct vela_touch_device *device = wl_container_of(sequence, device, sequence);
    (void)data;
    ring_sync(device);
    uint32_t when = 0;
    if (!vela_touch_sequence_deadline(sequence, &when)) {
        if (device->press_timer) {
            wl_event_source_timer_update(device->press_timer, 0);
        }
        return;
    }
    if (!device->press_timer) {
        device->press_timer = wl_event_loop_add_timer(device->touch->server->loop, handle_press_timer, device);
        if (!device->press_timer) {
            wlr_log_errno(WLR_ERROR, "Touch: no timer, press and hold is off for this touch");
            return;
        }
    }
    int32_t wait = (int32_t)(when - now_msec());
    wl_event_source_timer_update(device->press_timer, wait > 0 ? wait : 1);
}

// --------------------------------------------------------------- routing --

static bool surface_is_x11(struct wlr_surface *surface)
{
#if WLR_HAS_XWAYLAND
    return wlr_xwayland_surface_try_from_wlr_surface(wlr_surface_get_root_surface(surface)) != NULL;
#else
    (void)surface;
    return false;
#endif
}

static enum vela_touch_route op_route_at(void *data, double lx, double ly, bool *constrained)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    struct vela_hit *hit = &touch->hit;
    *hit = vela_scene_at(server->scene, lx, ly);
    struct vela_touch_target target = {
        .surface = hit->surface != NULL,
        .decoration = vela_interact_touch_owned(server, lx, ly),
        .x11 = hit->surface && surface_is_x11(hit->surface),
        .accepts_touch = hit->surface && wlr_surface_accepts_touch(hit->surface, server->seat),
    };
    *constrained = hit->surface
        && wlr_pointer_constraints_v1_constraint_for_surface(
            server->input->pointer_constraints, hit->surface, server->seat);
    return vela_touch_route(&target);
}

// A touch down on a window activates it, like a click (§5.3); on a panel
// that takes the keyboard, the panel gets it; on the lock, the lock.
static void focus_touched(struct vela_touch *touch, const struct vela_hit *hit)
{
    struct vela_server *server = touch->server;
    if (server->locked) {
        if (hit->surface) {
            vela_input_keyboard_enter(server->input, hit->surface);
        }
        return;
    }
    struct vela_owner *owner = hit->owner;
    if (!owner) {
        return;
    }
    if (owner->kind == VELA_OWNER_VIEW) {
        vela_focus_view(server, (struct vela_view *)owner);
    } else if (owner->kind == VELA_OWNER_LAYER) {
        struct vela_layer_surface *layer = (struct vela_layer_surface *)owner;
        if (vela_layer_surface_wants_keyboard(layer)) {
            vela_focus_layer(server, layer);
        }
    }
}

// ----------------------------------------------------------- native touch --

// Where the window of `surface` (its root's node) is in the layout now.
static bool root_coords(struct vela_touch *touch, struct wlr_surface *surface, double *lx, double *ly)
{
    const struct vela_node *node = vela_scene_surface_node(touch->server->scene, wlr_surface_get_root_surface(surface));
    if (!node) {
        return false;
    }
    vela_node_coords(node, lx, ly);
    return true;
}

static void op_native_down(void *data, struct vela_touch_finger *finger, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    const struct vela_hit *hit = &touch->hit;
    finger->density = vela_surface_density(hit->surface);
    finger->origin_x = finger->lx - hit->sx / finger->density;
    finger->origin_y = finger->ly - hit->sy / finger->density;
    // The surface's place in its window, to follow the window if it moves
    // while the finger is down.
    double root_x = 0.0;
    double root_y = 0.0;
    finger->root_known = root_coords(touch, hit->surface, &root_x, &root_y);
    finger->root_dx = finger->origin_x - root_x;
    finger->root_dy = finger->origin_y - root_y;
    focus_touched(touch, hit);
    wlr_seat_touch_notify_down(server->seat, hit->surface, time_msec, finger->seat_id, hit->sx, hit->sy);
}

static void op_native_motion(void *data, struct vela_touch_finger *finger, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    struct wlr_seat *seat = server->seat;
    if (!wlr_seat_touch_get_point(seat, finger->seat_id)) {
        finger->ignored = true; // its surface went away
        return;
    }
    // A drag and drop the finger started: what is under it gets the drop
    // offer, as under the pointer.
    if (wlr_seat_touch_has_grab(seat) && seat->drag) {
        struct vela_hit hit = vela_scene_at(server->scene, finger->lx, finger->ly);
        if (hit.surface) {
            wlr_seat_touch_point_focus(seat, hit.surface, time_msec, finger->seat_id, hit.sx, hit.sy);
        } else {
            wlr_seat_touch_point_clear_focus(seat, time_msec, finger->seat_id);
        }
        wlr_seat_touch_notify_motion(seat, time_msec, finger->seat_id, hit.sx, hit.sy);
        vela_input_update_drag_icon_at(server->input, finger->lx, finger->ly);
        return;
    }
    // In the touched surface's coordinates as it is now: the mouse, or a
    // snap, may have moved its window meanwhile (the finger is not moved to
    // what is under it now).
    struct wlr_touch_point *point = wlr_seat_touch_get_point(seat, finger->seat_id);
    double root_x = 0.0;
    double root_y = 0.0;
    if (finger->root_known && point->surface && root_coords(touch, point->surface, &root_x, &root_y)) {
        finger->origin_x = root_x + finger->root_dx;
        finger->origin_y = root_y + finger->root_dy;
    }
    wlr_seat_touch_notify_motion(seat, time_msec, finger->seat_id, (finger->lx - finger->origin_x) * finger->density,
        (finger->ly - finger->origin_y) * finger->density);
}

static void op_native_up(void *data, struct vela_touch_finger *finger, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    wlr_seat_touch_notify_up(touch->server->seat, time_msec, finger->seat_id);
}

// wl_touch.cancel ends every touch of a client at once (invariant 1): the
// client's fingers on every device reach nobody from now on.
static void native_cancel_client(struct vela_touch *touch, struct wlr_seat_client *client)
{
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
            struct vela_touch_finger *finger = &device->sequence.fingers[i];
            if (!finger->down || !finger->native || finger->ignored) {
                continue;
            }
            struct wlr_touch_point *point = wlr_seat_touch_get_point(touch->server->seat, finger->seat_id);
            if (!point || point->client == client) {
                finger->ignored = true;
            }
        }
    }
    wlr_seat_touch_notify_cancel(touch->server->seat, client);
}

static void op_native_cancel(void *data, struct vela_touch_finger *finger)
{
    struct vela_touch *touch = data;
    struct wlr_touch_point *point = wlr_seat_touch_get_point(touch->server->seat, finger->seat_id);
    finger->ignored = true;
    if (point && point->client) {
        native_cancel_client(touch, point->client);
    }
}

// ------------------------------------------------------------ sequences --

void vela_touch_cancel_all(struct vela_touch *touch)
{
    if (!touch) {
        return;
    }
    uint32_t time_msec = now_msec();
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        vela_touch_sequence_take_back(&touch->core, &device->sequence, time_msec);
        if (device->tablet) {
            vela_touch_pen_forget(&device->pen);
        }
    }
    vela_touch_core_cancel_finish(&touch->core, time_msec);
}

// ---------------------------------------------------------- touch events --

static bool layout_point(
    struct vela_touch *touch, struct vela_touch_device *device, double x, double y, double *lx, double *ly)
{
    if (!device->output) {
        return false;
    }
    wlr_cursor_absolute_to_layout_coords(touch->server->cursor, device->wlr, x, y, lx, ly);
    return true;
}

static void handle_touch_down(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_down);
    struct wlr_touch_down_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    vela_lock_note_activity(touch->server->lock);
    double lx = 0.0;
    double ly = 0.0;
    if (!device || !touch->core.settings.enabled || !layout_point(touch, device, event->x, event->y, &lx, &ly)) {
        return;
    }
    vela_touch_sequence_down(&touch->core, &device->sequence, event->touch_id, lx, ly, event->time_msec);
}

static void handle_touch_motion(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_motion);
    struct wlr_touch_motion_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    double lx = 0.0;
    double ly = 0.0;
    if (!device || !layout_point(touch, device, event->x, event->y, &lx, &ly)) {
        return;
    }
    vela_touch_sequence_motion(&touch->core, &device->sequence, event->touch_id, lx, ly, event->time_msec);
}

static void handle_touch_up(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_up);
    struct wlr_touch_up_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    if (device) {
        vela_touch_sequence_up(&touch->core, &device->sequence, event->touch_id, event->time_msec);
    }
}

static void handle_touch_cancel(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_cancel);
    struct wlr_touch_cancel_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    if (device) {
        vela_touch_sequence_cancel(&touch->core, &device->sequence, event->touch_id, event->time_msec);
    }
}

static void handle_touch_frame(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_frame);
    // Only to the clients that were sent touch events since the last frame
    // (wlroots keeps track), the last finger's up included.
    wlr_seat_touch_notify_frame(touch->server->seat);
}

// ------------------------------------------------------------ the pen --

static void pen_move(struct vela_touch *touch, struct vela_touch_device *device, uint32_t time_msec)
{
    double lx = 0.0;
    double ly = 0.0;
    if (layout_point(touch, device, device->pen_x, device->pen_y, &lx, &ly)) {
        vela_touch_pen_move(&touch->core, &device->pen, lx, ly, time_msec);
    }
}

static void handle_tool_proximity(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_proximity);
    struct wlr_tablet_tool_proximity_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    if (!device) {
        return;
    }
    vela_lock_note_activity(touch->server->lock);
    if (event->state == WLR_TABLET_TOOL_PROXIMITY_OUT) {
        vela_touch_pen_release_all(&touch->core, &device->pen, event->time_msec);
        return;
    }
    device->pen_x = event->x;
    device->pen_y = event->y;
    pen_move(touch, device, event->time_msec);
}

static void handle_tool_axis(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_axis);
    struct wlr_tablet_tool_axis_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    if (!device || !(event->updated_axes & (WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y))) {
        return; // pressure, tilt and distance are step 3's
    }
    vela_lock_note_activity(touch->server->lock);
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_X) {
        device->pen_x = event->x;
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_Y) {
        device->pen_y = event->y;
    }
    pen_move(touch, device, event->time_msec);
}

static void handle_tool_tip(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_tip);
    struct wlr_tablet_tool_tip_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    if (!device || !device->output) {
        return;
    }
    vela_lock_note_activity(touch->server->lock);
    // The eraser end behaves like the tip (§5.4).
    vela_touch_pen_tip(&touch->core, &device->pen, event->state == WLR_TABLET_TOOL_TIP_DOWN, event->time_msec);
}

static void handle_tool_button(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_button);
    struct wlr_tablet_tool_button_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    if (device && device->output) {
        vela_touch_pen_button(
            &touch->core, &device->pen, event->button, event->state == WLR_BUTTON_PRESSED, event->time_msec);
    }
}

// ----------------------------------------------------------- the mapping --

// Each device to its output (§5.2). A device whose output changes, moves,
// rotates or changes scale ends its sequence first (§5.2, invariant 2).
static void remap(struct vela_touch *touch)
{
    struct vela_server *server = touch->server;
    struct vela_touch_output outputs[32];
    struct wlr_output *wlrs[32];
    size_t count = 0;
    struct vela_output *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        if (count == sizeof(outputs) / sizeof(outputs[0])) {
            break;
        }
        struct wlr_output *wlr = output->wlr;
        wlrs[count] = wlr;
        outputs[count] = (struct vela_touch_output) {
            .name = wlr->name,
            .enabled = wlr->enabled && wlr_output_layout_get(server->output_layout, wlr) != NULL,
            .internal = vela_is_internal_panel(wlr->name),
        };
        ++count;
    }
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        int index = vela_touch_map_output(device->builtin, outputs, count, touch->core.settings.output);
        struct wlr_output *mapped = index >= 0 ? wlrs[index] : NULL;
        struct wlr_box box = { 0 };
        if (mapped) {
            wlr_output_layout_get_box(server->output_layout, mapped, &box);
        }
        bool changed = mapped != device->output || !wlr_box_equal(&box, &device->output_box)
            || (mapped && (mapped->transform != device->output_transform || mapped->scale != device->output_scale));
        if (!changed) {
            continue;
        }
        vela_touch_sequence_take_back(&touch->core, &device->sequence, now_msec());
        if (device->tablet) {
            vela_touch_pen_cancel(&touch->core, &device->pen, now_msec());
        }
        if (mapped != device->output) {
            if (mapped) {
                wlr_log(WLR_INFO, "Touch: %s mapped to %s", device->wlr->name, mapped->name);
            } else {
                wlr_log(WLR_INFO,
                    "Touch: %s is on no output, its input is ignored (touchscreen-output= in vela.conf names "
                    "one for a device that is not built in)",
                    device->wlr->name);
            }
        }
        device->output = mapped;
        device->output_box = box;
        device->output_transform = mapped ? mapped->transform : WL_OUTPUT_TRANSFORM_NORMAL;
        device->output_scale = mapped ? mapped->scale : 1.0f;
        wlr_cursor_map_input_to_output(server->cursor, device->wlr, mapped);
    }
}

static void handle_layout_change(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, layout_change);
    remap(touch);
}

void vela_touch_reload(struct vela_touch *touch)
{
    if (!touch) {
        return;
    }
    struct vela_config config;
    vela_config_read(&config);
    bool enabled = touch->core.settings.enabled;
    // Sequences in progress keep the settings they started with
    // (vela_touch_sequence.settings).
    vela_touch_settings_read(&touch->core.settings, &config);
    vela_config_finish(&config);
    if (enabled && !touch->core.settings.enabled) {
        vela_touch_cancel_all(touch);
    }
    remap(touch);
}

// --------------------------------------------------------- listening --

static void start_listening(struct vela_touch *touch)
{
    if (touch->listening) {
        return;
    }
    touch->listening = true;
    struct wlr_cursor *cursor = touch->server->cursor;
    vela_listen(&cursor->events.touch_down, &touch->touch_down, handle_touch_down);
    vela_listen(&cursor->events.touch_up, &touch->touch_up, handle_touch_up);
    vela_listen(&cursor->events.touch_motion, &touch->touch_motion, handle_touch_motion);
    vela_listen(&cursor->events.touch_cancel, &touch->touch_cancel, handle_touch_cancel);
    vela_listen(&cursor->events.touch_frame, &touch->touch_frame, handle_touch_frame);
    vela_listen(&cursor->events.tablet_tool_axis, &touch->tool_axis, handle_tool_axis);
    vela_listen(&cursor->events.tablet_tool_proximity, &touch->tool_proximity, handle_tool_proximity);
    vela_listen(&cursor->events.tablet_tool_tip, &touch->tool_tip, handle_tool_tip);
    vela_listen(&cursor->events.tablet_tool_button, &touch->tool_button, handle_tool_button);
    vela_listen(&touch->server->output_layout->events.change, &touch->layout_change, handle_layout_change);
}

static void stop_listening(struct vela_touch *touch)
{
    if (!touch->listening) {
        return;
    }
    touch->listening = false;
    struct wl_listener *listeners[] = {
        &touch->touch_down,
        &touch->touch_up,
        &touch->touch_motion,
        &touch->touch_cancel,
        &touch->touch_frame,
        &touch->tool_axis,
        &touch->tool_proximity,
        &touch->tool_tip,
        &touch->tool_button,
        &touch->layout_change,
    };
    for (size_t i = 0; i < sizeof(listeners) / sizeof(listeners[0]); ++i) {
        wl_list_remove(&listeners[i]->link);
    }
    if (touch->release_timer) {
        vela_touch_core_flush_release(&touch->core, now_msec());
        wl_event_source_remove(touch->release_timer);
        touch->release_timer = NULL;
    }
}

static void device_destroy(struct vela_touch_device *device, bool notify)
{
    struct vela_touch *touch = device->touch;
    if (notify) {
        // Unplugged with fingers down or the pen's buttons held: nothing
        // stays stuck (§10).
        vela_touch_sequence_take_back(&touch->core, &device->sequence, now_msec());
        if (device->tablet) {
            vela_touch_pen_cancel(&touch->core, &device->pen, now_msec());
        }
    }
    if (device->press_timer) {
        wl_event_source_remove(device->press_timer);
    }
    if (touch->ring_device == device) {
        ring_hide(touch);
    }
    wl_list_remove(&device->destroy.link);
    wl_list_remove(&device->link);
    free(device);
    if (wl_list_empty(&touch->devices)) {
        stop_listening(touch);
    }
}

static void handle_device_destroy(struct wl_listener *listener, void *data)
{
    struct vela_touch_device *device = wl_container_of(listener, device, destroy);
    struct vela_touch *touch = device->touch;
    wlr_log(WLR_INFO, "Touch: %s removed", device->wlr->name);
    device_destroy(device, true);
    vela_input_update_capabilities(touch->server->input);
}

void vela_touch_add_device(struct vela_touch *touch, struct wlr_input_device *wlr, bool builtin)
{
    if (wlr->type != WLR_INPUT_DEVICE_TOUCH && wlr->type != WLR_INPUT_DEVICE_TABLET) {
        return;
    }
    struct vela_touch_device *device = VELA_NEW(struct vela_touch_device);
    device->touch = touch;
    device->wlr = wlr;
    device->builtin = builtin;
    device->tablet = wlr->type == WLR_INPUT_DEVICE_TABLET;
    vela_listen(&wlr->events.destroy, &device->destroy, handle_device_destroy);
    // Attached before any remap: wlr_cursor refuses to map a device it does
    // not know, and remap() would then believe the mapping done.
    wlr_cursor_attach_input_device(touch->server->cursor, wlr);
    wl_list_insert(touch->devices.prev, &device->link);
    if (wl_list_length(&touch->devices) == 1) {
        // The first device: the settings now, then listening (invariant 6).
        vela_touch_reload(touch);
    }
    start_listening(touch);
    wlr_log(
        WLR_INFO, "Touch: %s %s%s", device->tablet ? "pen" : "touchscreen", wlr->name, builtin ? " (built in)" : "");
    remap(touch);
}

// ------------------------------------------- moving a window by its app --

// The finger on wl_touch whose seat point is `seat_id`, on any device.
static struct vela_touch_finger *native_finger(
    struct vela_touch *touch, int32_t seat_id, struct vela_touch_device **device_out)
{
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
            struct vela_touch_finger *finger = &device->sequence.fingers[i];
            if (finger->down && finger->native && !finger->ignored && finger->seat_id == seat_id) {
                *device_out = device;
                return finger;
            }
        }
    }
    return NULL;
}

bool vela_touch_point_at(struct vela_touch *touch, int32_t seat_id, double *lx, double *ly)
{
    struct vela_touch_device *device = NULL;
    const struct vela_touch_finger *finger = touch ? native_finger(touch, seat_id, &device) : NULL;
    if (!finger) {
        return false;
    }
    *lx = finger->lx;
    *ly = finger->ly;
    return true;
}

bool vela_touch_begin_app_grab(struct vela_server *server, struct vela_view *view, struct wlr_seat_client *client,
    uint32_t serial, int mode, uint32_t edges)
{
    struct vela_touch *touch = server->input->touch;
    struct wlr_surface *surface = vela_view_surface(view);
    struct wlr_touch_point *point = NULL;
    if (!touch || server->locked || server->cursor_mode != VELA_CURSOR_PASSTHROUGH || !surface || !view->mapped
        || view->minimized || !vela_view_on_current_workspace(view) || server->seat->drag
        || !wlr_seat_validate_touch_grab_serial(server->seat, NULL, serial, &point)) {
        return false;
    }
    // Only the window's own client, for the finger it holds on that window.
    if (point->client != client || !point->surface || wlr_surface_get_root_surface(point->surface) != surface) {
        return false;
    }
    struct vela_touch_device *device = NULL;
    struct vela_touch_finger *finger = native_finger(touch, point->touch_id, &device);
    if (!finger) {
        return false;
    }
    uint32_t time_msec = now_msec();
    // A tap's release still waiting holds the pointer no longer; anything
    // else holding it (the mouse, the pen, another touchscreen's finger)
    // keeps the finger the app's.
    vela_touch_core_flush_release(&touch->core, time_msec);
    if (!vela_touch_sequence_owns_pointer(&touch->core, &device->sequence)) {
        return false;
    }
    wlr_cursor_warp_closest(server->cursor, NULL, finger->lx, finger->ly);
    vela_interact_begin(server, view, mode, edges, true);
    if (server->cursor_mode == VELA_CURSOR_PASSTHROUGH) {
        return false; // a full-screen window: not moved
    }
    // The app stops seeing the finger (the point goes away); from now on it
    // drives the emulated pointer, already pressed, and lifting it ends the
    // grab (§5.3).
    native_cancel_client(touch, client);
    vela_touch_sequence_adopt(&touch->core, &device->sequence, finger, time_msec);
    return true;
}

// ------------------------------------------------------ the mouse's side --

bool vela_touch_admit_mouse_button(struct vela_touch *touch, uint32_t button, bool pressed)
{
    // The mouse's buttons are tracked even without a touchscreen: one that
    // appears while a button is held must not swallow its release.
    if (!touch) {
        return true;
    }
    if (!pressed) {
        return vela_pointer_owner_release(&touch->core.owner, VELA_POINTER_SOURCE_MOUSE, button);
    }
    if (!vela_pointer_owner_press(&touch->core.owner, VELA_POINTER_SOURCE_MOUSE, button)) {
        return false;
    }
    vela_touch_core_end_scroll(&touch->core, now_msec());
    return true;
}

bool vela_touch_admit_mouse_motion(struct vela_touch *touch)
{
    if (!touch) {
        return true;
    }
    if (!vela_pointer_owner_motion(&touch->core.owner, VELA_POINTER_SOURCE_MOUSE)) {
        return false;
    }
    // Before the pointer moves: the stop reaches what the fingers scrolled.
    vela_touch_core_end_scroll(&touch->core, now_msec());
    return true;
}

// ------------------------------------------------------------ creation --

struct vela_touch *vela_touch_create(struct vela_server *server)
{
    struct vela_touch *touch = VELA_NEW(struct vela_touch);
    touch->server = server;
    wl_list_init(&touch->devices);
    const struct vela_touch_ops ops = {
        .data = touch,
        .route_at = op_route_at,
        .locked = op_locked,
        .seat_id_live = op_seat_id_live,
        .hide_cursor = op_hide_cursor,
        .show_cursor = op_show_cursor,
        .native_down = op_native_down,
        .native_motion = op_native_motion,
        .native_up = op_native_up,
        .native_cancel = op_native_cancel,
        .pointer_motion = op_pointer_motion,
        .pointer_button = op_pointer_button,
        .abandon_press = op_abandon_press,
        .scroll = op_scroll,
        .arm_release = op_arm_release,
        .disarm_release = op_disarm_release,
        .schedule = op_schedule,
    };
    vela_touch_core_init(&touch->core, &ops);
    return touch;
}

void vela_touch_destroy(struct vela_touch *touch)
{
    if (!touch) {
        return;
    }
    // Shutting down: the interaction is already gone, so a tap's release
    // still waiting for its gap is dropped, not delivered.
    touch->core.release_pending = false;
    if (touch->ring) {
        vela_node_destroy(&touch->ring->node);
        touch->ring = NULL;
    }
    struct vela_touch_device *device, *next;
    wl_list_for_each_safe(device, next, &touch->devices, link)
    {
        device_destroy(device, false);
    }
    stop_listening(touch);
    if (touch->release_timer) {
        wl_event_source_remove(touch->release_timer);
    }
    free(touch);
}
