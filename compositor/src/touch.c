// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch.h"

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

// Fingers tracked per device: more are ignored.
#define FINGERS 10

struct finger {
    bool down;
    int32_t id; // the device's
    int32_t seat_id; // unique on the seat: two devices may use the same ids
    double lx, ly; // where it is, in the layout
    // On wl_touch (§5.3): its surface's origin in the layout when it went
    // down, and its density, for the coordinates of later motion.
    bool native;
    double origin_x, origin_y, density;
    // Reaches nobody any more: cancelled, or its sequence taken back. It is
    // still tracked until it lifts.
    bool ignored;
};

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

    // Touchscreen: the sequence in progress, from the first finger down to
    // the last finger up (§5.3).
    struct finger fingers[FINGERS];
    int down;
    bool sequence;
    enum vela_touch_route route;
    struct vela_touch_settings settings; // as when the sequence started
    bool pointer_refused; // the pointer was another device's: the sequence reaches nobody
    int32_t first_id; // the finger driving the emulated pointer
    bool first_down;
    struct vela_touch_press press;
    struct wl_event_source *press_timer;
    bool pair; // two fingers before the button went down (§5.6)
    struct vela_pair pair_state;
    int32_t pair_ids[2];

    // Pen (§5.4).
    bool proximity;
    bool tip; // the tip's left button reached the pointer
    uint32_t buttons[2]; // barrel buttons that reached the pointer (their pointer codes)
    double pen_x, pen_y; // the tool's position, 0-1
};

struct vela_touch {
    struct vela_server *server;
    struct wl_list devices; // vela_touch_device.link
    struct vela_touch_settings settings;
    struct vela_pointer_owner owner;
    // The device whose finger holds the emulated pointer now.
    struct vela_touch_device *pointer_device;
    int32_t next_seat_id;
    // The second half of a tap or a right click (§5.6): the release, after
    // the gap.
    struct wl_event_source *release_timer;
    uint32_t release_button;
    bool release_pending;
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

static struct finger *finger_of(struct vela_touch_device *device, int32_t id)
{
    for (int i = 0; i < FINGERS; ++i) {
        if (device->fingers[i].down && device->fingers[i].id == id) {
            return &device->fingers[i];
        }
    }
    return NULL;
}

static struct finger *finger_add(struct vela_touch_device *device, int32_t id)
{
    if (finger_of(device, id)) {
        return NULL; // the same id twice: a broken device
    }
    for (int i = 0; i < FINGERS; ++i) {
        struct finger *finger = &device->fingers[i];
        if (!finger->down) {
            memset(finger, 0, sizeof(*finger));
            finger->down = true;
            finger->id = id;
            finger->seat_id = device->touch->next_seat_id++;
            if (device->touch->next_seat_id < 0) {
                device->touch->next_seat_id = 0;
            }
            ++device->down;
            return finger;
        }
    }
    return NULL;
}

// ----------------------------------------------------- the emulated pointer --

// The pointer moves to (lx, ly), as the mouse would move it, if a finger or
// the pen may move it now (invariant 3).
static void pointer_motion(
    struct vela_touch *touch, enum vela_pointer_source source, double lx, double ly, uint32_t time_msec)
{
    struct vela_server *server = touch->server;
    if (!vela_pointer_owner_motion(&touch->owner, source)) {
        return;
    }
    wlr_cursor_warp_closest(server->cursor, NULL, lx, ly);
    server->interaction->touch = source == VELA_POINTER_SOURCE_FINGER;
    vela_interact_motion(server, time_msec);
    server->interaction->touch = false;
    wlr_seat_pointer_notify_frame(server->seat);
}

// A button of the emulated pointer, through the same code as the mouse's.
static void pointer_button(struct vela_touch *touch, bool finger, uint32_t button, bool pressed, uint32_t time_msec)
{
    struct vela_server *server = touch->server;
    struct vela_interaction *interaction = server->interaction;
    struct wlr_pointer_button_event event = {
        .pointer = NULL,
        .time_msec = time_msec,
        .button = button,
        .state = pressed ? WL_POINTER_BUTTON_STATE_PRESSED : WL_POINTER_BUTTON_STATE_RELEASED,
    };
    interaction->touch = finger;
    interaction->touch_double_tap_ms = touch->settings.double_tap_ms;
    interaction->touch_tolerance = touch->settings.tolerance;
    vela_interact_button(server, &event);
    interaction->touch = false;
    wlr_seat_pointer_notify_frame(server->seat);
}

// The release of a tap or right click waiting for its gap, now.
static void flush_release(struct vela_touch *touch)
{
    if (!touch->release_pending) {
        return;
    }
    touch->release_pending = false;
    wl_event_source_timer_update(touch->release_timer, 0);
    if (vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_FINGER, touch->release_button)) {
        pointer_button(touch, true, touch->release_button, false, now_msec());
    }
    if (touch->owner.count == 0) {
        touch->pointer_device = NULL;
    }
}

static int handle_release_timer(void *data)
{
    flush_release(data);
    return 0;
}

// A button pressed now and released after the gap, in another frame, so that
// apps reading the button state at intervals see it (§5.6).
static void click(struct vela_touch *touch, struct vela_touch_device *device, uint32_t button, uint32_t time_msec)
{
    flush_release(touch);
    if (!vela_pointer_owner_press(&touch->owner, VELA_POINTER_SOURCE_FINGER, button)) {
        return;
    }
    touch->pointer_device = device;
    pointer_button(touch, true, button, true, time_msec);
    if (!touch->release_timer) {
        touch->release_timer = wl_event_loop_add_timer(touch->server->loop, handle_release_timer, touch);
    }
    touch->release_button = button;
    touch->release_pending = true;
    if (!touch->release_timer || wl_event_source_timer_update(touch->release_timer, VELA_TOUCH_TAP_GAP_MS) != 0) {
        flush_release(touch); // no timer: at once rather than never
    }
}

// The finger's button is abandoned without a release (invariant 4).
static void abandon(struct vela_touch *touch, uint32_t time_msec)
{
    touch->pointer_device = NULL;
    touch->release_pending = false;
    if (touch->release_timer) {
        wl_event_source_timer_update(touch->release_timer, 0);
    }
    if (touch->owner.count > 0 && touch->owner.source == VELA_POINTER_SOURCE_FINGER) {
        vela_pointer_owner_reset(&touch->owner);
        vela_interact_abandon_press(touch->server, time_msec);
    }
}

static void schedule_press(struct vela_touch_device *device);

// What the emulated press decided, done.
static void apply(
    struct vela_touch_device *device, enum vela_touch_press_action action, double lx, double ly, uint32_t time_msec)
{
    struct vela_touch *touch = device->touch;
    switch (action) {
    case VELA_TOUCH_PRESS_ACTION_NONE:
    case VELA_TOUCH_PRESS_ACTION_HELD: break;
    case VELA_TOUCH_PRESS_ACTION_PRESS:
        flush_release(touch);
        if (!vela_pointer_owner_press(&touch->owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT)) {
            // Something else pressed the pointer meanwhile: this sequence
            // reaches nobody.
            vela_touch_press_take_back(&device->press);
            device->pointer_refused = true;
            break;
        }
        touch->pointer_device = device;
        // Where the finger went down, then where it is: a drag starts from
        // the point first touched.
        pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, device->press.x, device->press.y, time_msec);
        pointer_button(touch, true, BTN_LEFT, true, time_msec);
        if (lx != device->press.x || ly != device->press.y) {
            pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, lx, ly, time_msec);
        }
        break;
    case VELA_TOUCH_PRESS_ACTION_RELEASE:
        if (vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT)) {
            pointer_button(touch, true, BTN_LEFT, false, time_msec);
        }
        if (touch->owner.count == 0) {
            touch->pointer_device = NULL;
        }
        break;
    case VELA_TOUCH_PRESS_ACTION_TAP:
        pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, device->press.x, device->press.y, time_msec);
        click(touch, device, BTN_LEFT, time_msec);
        break;
    case VELA_TOUCH_PRESS_ACTION_RIGHT_CLICK:
        // Where the finger lifted: the menu opens there, after the lift.
        pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, lx, ly, time_msec);
        click(touch, device, BTN_RIGHT, time_msec);
        break;
    case VELA_TOUCH_PRESS_ACTION_LEAVE: abandon(touch, time_msec); break;
    }
    schedule_press(device);
}

static int handle_press_timer(void *data)
{
    struct vela_touch_device *device = data;
    struct finger *first = finger_of(device, device->first_id);
    if (!first || !device->first_down) {
        return 0;
    }
    enum vela_touch_press_action action = vela_touch_press_tick(&device->press, now_msec(), &device->settings);
    apply(device, action, first->lx, first->ly, now_msec());
    return 0;
}

// --------------------------------------------------------------- the ring --

// While the press waits for its hold: on Vela's surfaces and apps on the
// emulated pointer, with press and hold on, not on the lock (§5.6).
static bool ring_wanted(const struct vela_touch_device *device)
{
    const enum vela_touch_press_state state = device->press.state;
    return device->first_down && !device->pair && device->settings.hold && !device->touch->server->locked
        && (device->route == VELA_TOUCH_ROUTE_EMULATED || device->route == VELA_TOUCH_ROUTE_VELA)
        && (state == VELA_TOUCH_PRESS_PENDING || state == VELA_TOUCH_PRESS_HELD);
}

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
    if (!ring_wanted(device)) {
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
    touch->ring_start_ms = (double)vela_now_ns() / 1e6 - (double)(uint32_t)(now_msec() - device->press.time_msec);
    touch->ring_hold_ms = device->settings.hold_ms;
    // The accent fills a light track, so that it shows on any window.
    const struct wlr_render_color accent = server->accent;
    const float fill_alpha = 0.85f;
    vela_rect_node_set_color(touch->ring_track_rect, &(struct wlr_render_color) { 0.35f, 0.35f, 0.35f, 0.35f });
    vela_rect_node_set_color(touch->ring_fill_rect,
        &(struct wlr_render_color) { accent.r * fill_alpha, accent.g * fill_alpha, accent.b * fill_alpha, fill_alpha });
    vela_node_set_position(
        &touch->ring->node, device->press.x - VELA_TOUCH_RING_SIZE / 2.0, device->press.y - VELA_TOUCH_RING_SIZE / 2.0);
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

// The press's next deadline (the hold, or the wait without it) on a timer.
static void schedule_press(struct vela_touch_device *device)
{
    ring_sync(device);
    uint32_t when = 0;
    bool pending =
        device->first_down && !device->pair && vela_touch_press_deadline(&device->press, &device->settings, &when);
    if (!pending) {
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

static enum vela_touch_route route_at(struct vela_touch *touch, double lx, double ly, struct vela_hit *hit)
{
    struct vela_server *server = touch->server;
    *hit = vela_scene_at(server->scene, lx, ly);
    struct vela_touch_target target = {
        .surface = hit->surface != NULL,
        .decoration = vela_interact_touch_owned(server, lx, ly),
        .x11 = hit->surface && surface_is_x11(hit->surface),
        .accepts_touch = hit->surface && wlr_surface_accepts_touch(hit->surface, server->seat),
    };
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

static void native_down(struct vela_touch *touch, struct finger *finger, const struct vela_hit *hit, uint32_t time_msec)
{
    struct vela_server *server = touch->server;
    finger->native = true;
    finger->density = vela_surface_density(hit->surface);
    finger->origin_x = finger->lx - hit->sx / finger->density;
    finger->origin_y = finger->ly - hit->sy / finger->density;
    focus_touched(touch, hit);
    wlr_seat_touch_notify_down(server->seat, hit->surface, time_msec, finger->seat_id, hit->sx, hit->sy);
}

static void native_motion(struct vela_touch *touch, struct finger *finger, uint32_t time_msec)
{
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
    wlr_seat_touch_notify_motion(seat, time_msec, finger->seat_id, (finger->lx - finger->origin_x) * finger->density,
        (finger->ly - finger->origin_y) * finger->density);
}

// wl_touch.cancel ends every touch of a client at once (invariant 1): the
// client's fingers on every device reach nobody from now on.
static void native_cancel_client(struct vela_touch *touch, struct wlr_seat_client *client)
{
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        for (int i = 0; i < FINGERS; ++i) {
            struct finger *finger = &device->fingers[i];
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

static void native_cancel(struct vela_touch *touch, struct finger *finger)
{
    struct wlr_touch_point *point = wlr_seat_touch_get_point(touch->server->seat, finger->seat_id);
    finger->ignored = true;
    if (point && point->client) {
        native_cancel_client(touch, point->client);
    }
}

// ------------------------------------------------------------ sequences --

static void sequence_end(struct vela_touch_device *device)
{
    device->sequence = false;
    device->pair = false;
    device->pointer_refused = false;
    device->first_down = false;
    device->route = VELA_TOUCH_ROUTE_NONE;
    ring_sync(device);
    if (device->press_timer) {
        wl_event_source_timer_update(device->press_timer, 0);
    }
}

// Vela ends the device's sequence early: the lock, its output changing, the
// device going away (invariant 4). Nothing more of it reaches anybody, not
// even the lock; the fingers are still tracked until they lift.
static void sequence_take_back(struct vela_touch_device *device)
{
    struct vela_touch *touch = device->touch;
    if (!device->sequence) {
        return;
    }
    for (int i = 0; i < FINGERS; ++i) {
        struct finger *finger = &device->fingers[i];
        if (finger->down && finger->native && !finger->ignored) {
            native_cancel(touch, finger);
        }
        finger->ignored = true;
    }
    if (device->route == VELA_TOUCH_ROUTE_EMULATED || device->route == VELA_TOUCH_ROUTE_VELA) {
        if (device->pair) {
            vela_pair_cancel(&device->pair_state);
        }
        vela_touch_press_take_back(&device->press);
    }
    // Its finger holds the pointer, or a tap's release is waiting: the button
    // is let go without a release.
    if (touch->pointer_device == device) {
        abandon(touch, now_msec());
    }
    device->pointer_refused = true;
    device->first_down = false;
    device->pair = false;
    ring_sync(device);
    if (device->press_timer) {
        wl_event_source_timer_update(device->press_timer, 0);
    }
}

void vela_touch_cancel_all(struct vela_touch *touch)
{
    if (!touch) {
        return;
    }
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        sequence_take_back(device);
        // The pen: its buttons are let go without a release, like the mouse's.
        if (device->tablet && (device->tip || device->buttons[0] || device->buttons[1])) {
            device->tip = false;
            device->buttons[0] = device->buttons[1] = 0;
        }
    }
    if (touch->owner.count > 0 && touch->owner.source != VELA_POINTER_SOURCE_MOUSE) {
        vela_pointer_owner_reset(&touch->owner);
        vela_interact_abandon_press(touch->server, now_msec());
    }
    touch->pointer_device = NULL;
    touch->release_pending = false;
    if (touch->release_timer) {
        wl_event_source_timer_update(touch->release_timer, 0);
    }
}

// Scrolling with two fingers: continuous axis events in the touchscreen's
// natural direction, content following the fingers (§5.6).
static void scroll(struct vela_touch *touch, double dx, double dy, uint32_t time_msec, bool stop)
{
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

static void start_sequence(
    struct vela_touch *touch, struct vela_touch_device *device, struct finger *finger, uint32_t time_msec)
{
    struct vela_server *server = touch->server;
    device->sequence = true;
    device->settings = touch->settings;
    device->pair = false;
    device->pointer_refused = false;
    struct vela_hit hit;
    device->route = route_at(touch, finger->lx, finger->ly, &hit);
    if (device->route == VELA_TOUCH_ROUTE_NATIVE) {
        vela_input_hide_cursor(server->input);
        native_down(touch, finger, &hit, time_msec);
        return;
    }
    // The emulated pointer: only if nothing else holds it (invariant 3).
    if (!vela_pointer_owner_motion(&touch->owner, VELA_POINTER_SOURCE_FINGER)) {
        device->pointer_refused = true;
        finger->ignored = true;
        return;
    }
    flush_release(touch);
    vela_input_hide_cursor(server->input);
    device->first_id = finger->id;
    device->first_down = true;
    // A game holding the pointer gets the press at once; the lock has no
    // press and hold (§5.6).
    struct vela_input *input = server->input;
    bool constrained = hit.surface
        && wlr_pointer_constraints_v1_constraint_for_surface(input->pointer_constraints, hit.surface, server->seat);
    bool immediate = constrained || server->locked;
    if (!immediate) {
        pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, finger->lx, finger->ly, time_msec);
    }
    enum vela_touch_press_action action =
        vela_touch_press_begin(&device->press, finger->lx, finger->ly, time_msec, immediate);
    apply(device, action, finger->lx, finger->ly, time_msec);
}

static void handle_touch_down(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_down);
    struct wlr_touch_down_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    vela_lock_note_activity(touch->server->lock);
    double lx = 0.0;
    double ly = 0.0;
    if (!device || !touch->settings.enabled || !layout_point(touch, device, event->x, event->y, &lx, &ly)) {
        return;
    }
    struct finger *finger = finger_add(device, event->touch_id);
    if (!finger) {
        return;
    }
    finger->lx = lx;
    finger->ly = ly;
    if (!device->sequence) {
        start_sequence(touch, device, finger, event->time_msec);
        return;
    }
    if (device->pointer_refused) {
        finger->ignored = true;
        return;
    }
    if (device->route == VELA_TOUCH_ROUTE_NATIVE) {
        // Every finger is its own point, on what is under it if that takes
        // touch; otherwise it reaches nobody.
        struct vela_hit hit;
        if (route_at(touch, lx, ly, &hit) == VELA_TOUCH_ROUTE_NATIVE) {
            native_down(touch, finger, &hit, event->time_msec);
        } else {
            finger->ignored = true;
        }
        return;
    }
    // The emulated pointer: a second finger before the button went down makes
    // a two-finger tap or scroll (§5.6); any other finger is only tracked.
    struct finger *first = finger_of(device, device->first_id);
    bool before_press = device->press.state == VELA_TOUCH_PRESS_PENDING || device->press.state == VELA_TOUCH_PRESS_HELD;
    if (first && device->first_down && !device->pair && device->down == 2 && before_press && !touch->server->locked) {
        vela_touch_press_take_back(&device->press);
        device->pair = true;
        device->pair_ids[0] = first->id;
        device->pair_ids[1] = finger->id;
        vela_pair_begin(
            &device->pair_state, device->press.time_msec, device->press.x, device->press.y, event->time_msec, lx, ly);
        schedule_press(device);
        return;
    }
    finger->ignored = true;
}

static void handle_touch_motion(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_motion);
    struct wlr_touch_motion_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    struct finger *finger = device ? finger_of(device, event->touch_id) : NULL;
    double lx = 0.0;
    double ly = 0.0;
    if (!finger || !layout_point(touch, device, event->x, event->y, &lx, &ly)) {
        return;
    }
    finger->lx = lx;
    finger->ly = ly;
    if (finger->ignored) {
        return;
    }
    if (finger->native) {
        native_motion(touch, finger, event->time_msec);
        return;
    }
    if (device->pair) {
        int index = finger->id == device->pair_ids[0] ? 0 : 1;
        struct finger *other = finger_of(device, device->pair_ids[1 - index]);
        double dx = 0.0;
        double dy = 0.0;
        if (vela_pair_move(&device->pair_state, index, lx, ly, other ? other->lx : lx, other ? other->ly : ly,
                &device->settings, &dx, &dy)) {
            scroll(touch, dx, dy, event->time_msec, false);
        }
        return;
    }
    if (finger->id != device->first_id || !device->first_down) {
        return;
    }
    enum vela_touch_press_state before = device->press.state;
    apply(device, vela_touch_press_move(&device->press, lx, ly, &device->settings), lx, ly, event->time_msec);
    if (before == VELA_TOUCH_PRESS_PRESSED && device->press.state == VELA_TOUCH_PRESS_PRESSED) {
        pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, lx, ly, event->time_msec);
    }
}

static void finger_lifted(struct vela_touch_device *device, struct finger *finger)
{
    finger->down = false;
    --device->down;
    if (device->down <= 0) {
        device->down = 0;
        sequence_end(device);
    }
}

static void handle_touch_up(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_up);
    struct wlr_touch_up_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    struct finger *finger = device ? finger_of(device, event->touch_id) : NULL;
    if (!finger) {
        return;
    }
    if (!finger->ignored && finger->native) {
        wlr_seat_touch_notify_up(touch->server->seat, event->time_msec, finger->seat_id);
    } else if (!finger->ignored && device->pair) {
        bool scrolling = device->pair_state.state == VELA_PAIR_SCROLLING;
        if (vela_pair_end(&device->pair_state, event->time_msec, &device->settings)) {
            // A two-finger tap: a right click where the first finger went down.
            pointer_motion(touch, VELA_POINTER_SOURCE_FINGER, device->press.x, device->press.y, event->time_msec);
            click(touch, device, BTN_RIGHT, event->time_msec);
        } else if (scrolling) {
            scroll(touch, 0.0, 0.0, event->time_msec, true);
        }
    } else if (!finger->ignored && finger->id == device->first_id && device->first_down) {
        device->first_down = false;
        apply(device, vela_touch_press_end(&device->press), finger->lx, finger->ly, event->time_msec);
    }
    if (finger->id == device->first_id) {
        device->first_down = false;
        schedule_press(device);
    }
    finger_lifted(device, finger);
}

static void handle_touch_cancel(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_cancel);
    struct wlr_touch_cancel_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    struct finger *finger = device ? finger_of(device, event->touch_id) : NULL;
    if (!finger) {
        return;
    }
    // From the device itself (palm rejection, §5.4).
    if (!finger->ignored && finger->native) {
        native_cancel(touch, finger);
    } else if (!finger->ignored && device->pair) {
        if (vela_pair_cancel(&device->pair_state)) {
            scroll(touch, 0.0, 0.0, event->time_msec, true);
        }
    } else if (!finger->ignored && finger->id == device->first_id && device->first_down) {
        device->first_down = false;
        apply(device, vela_touch_press_device_cancel(&device->press), finger->lx, finger->ly, event->time_msec);
    }
    if (finger->id == device->first_id) {
        device->first_down = false;
        schedule_press(device);
    }
    finger_lifted(device, finger);
}

static void handle_touch_frame(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_frame);
    // Only to the clients that were sent touch events since the last frame
    // (wlroots keeps track), the last finger's up included.
    wlr_seat_touch_notify_frame(touch->server->seat);
}

// ------------------------------------------------------------ the pen --

static uint32_t pen_button(uint32_t button)
{
    switch (button) {
    case BTN_STYLUS: return BTN_RIGHT;
    case BTN_STYLUS2: return BTN_MIDDLE;
    default: return 0;
    }
}

static void pen_release_all(struct vela_touch *touch, struct vela_touch_device *device, uint32_t time_msec)
{
    if (device->tip && vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT)) {
        pointer_button(touch, false, BTN_LEFT, false, time_msec);
    }
    device->tip = false;
    for (int i = 0; i < 2; ++i) {
        if (device->buttons[i]
            && vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_PEN, device->buttons[i])) {
            pointer_button(touch, false, device->buttons[i], false, time_msec);
        }
        device->buttons[i] = 0;
    }
}

static void pen_move(struct vela_touch *touch, struct vela_touch_device *device, uint32_t time_msec)
{
    double lx = 0.0;
    double ly = 0.0;
    if (!layout_point(touch, device, device->pen_x, device->pen_y, &lx, &ly)) {
        return;
    }
    // Hovering shows the cursor; with the tip down it stays hidden (§5.7).
    if (!device->tip && vela_pointer_owner_motion(&touch->owner, VELA_POINTER_SOURCE_PEN)) {
        vela_input_show_cursor(touch->server->input);
    }
    pointer_motion(touch, VELA_POINTER_SOURCE_PEN, lx, ly, time_msec);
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
        device->proximity = false;
        pen_release_all(touch, device, event->time_msec);
        return;
    }
    device->proximity = true;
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
    if (!device || !device->output || !touch->settings.enabled) {
        return;
    }
    vela_lock_note_activity(touch->server->lock);
    if (event->state == WLR_TABLET_TOOL_TIP_DOWN) {
        // The eraser end behaves like the tip (§5.4).
        if (!device->tip && vela_pointer_owner_press(&touch->owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT)) {
            device->tip = true;
            vela_input_hide_cursor(touch->server->input);
            pointer_button(touch, false, BTN_LEFT, true, event->time_msec);
        }
    } else if (device->tip) {
        device->tip = false;
        if (vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_PEN, BTN_LEFT)) {
            pointer_button(touch, false, BTN_LEFT, false, event->time_msec);
        }
    }
}

static void handle_tool_button(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_button);
    struct wlr_tablet_tool_button_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    uint32_t button = pen_button(event->button);
    if (!device || !device->output || !button) {
        return;
    }
    int slot = button == BTN_RIGHT ? 0 : 1;
    if (event->state == WLR_BUTTON_PRESSED) {
        if (!device->buttons[slot] && touch->settings.enabled
            && vela_pointer_owner_press(&touch->owner, VELA_POINTER_SOURCE_PEN, button)) {
            device->buttons[slot] = button;
            pointer_button(touch, false, button, true, event->time_msec);
        }
    } else if (device->buttons[slot]) {
        device->buttons[slot] = 0;
        if (vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_PEN, button)) {
            pointer_button(touch, false, button, false, event->time_msec);
        }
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
        int index = vela_touch_map_output(device->builtin, outputs, count, touch->settings.output);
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
        sequence_take_back(device);
        if (device->tablet) {
            pen_release_all(touch, device, now_msec());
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
    bool enabled = touch->settings.enabled;
    // Sequences in progress keep the settings they started with
    // (vela_touch_device.settings).
    vela_touch_settings_read(&touch->settings, &config);
    vela_config_finish(&config);
    if (enabled && !touch->settings.enabled) {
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
        flush_release(touch);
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
        sequence_take_back(device);
        if (device->tablet) {
            pen_release_all(touch, device, now_msec());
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
static struct finger *native_finger(struct vela_touch *touch, int32_t seat_id, struct vela_touch_device **device_out)
{
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        for (int i = 0; i < FINGERS; ++i) {
            struct finger *finger = &device->fingers[i];
            if (finger->down && finger->native && !finger->ignored && finger->seat_id == seat_id) {
                *device_out = device;
                return finger;
            }
        }
    }
    return NULL;
}

bool vela_touch_begin_app_grab(struct vela_server *server, struct vela_view *view, struct wlr_seat_client *client,
    uint32_t serial, int mode, uint32_t edges)
{
    struct vela_touch *touch = server->input->touch;
    struct wlr_surface *surface = vela_view_surface(view);
    struct wlr_touch_point *point = NULL;
    if (!touch || server->locked || server->cursor_mode != VELA_CURSOR_PASSTHROUGH || !surface
        || !wlr_seat_validate_touch_grab_serial(server->seat, NULL, serial, &point)) {
        return false;
    }
    // Only the window's own client, for the finger it holds on that window.
    if (point->client != client || !point->surface || wlr_surface_get_root_surface(point->surface) != surface) {
        return false;
    }
    struct vela_touch_device *device = NULL;
    struct finger *finger = native_finger(touch, point->touch_id, &device);
    if (!finger || !vela_pointer_owner_motion(&touch->owner, VELA_POINTER_SOURCE_FINGER)) {
        return false;
    }
    uint32_t time_msec = now_msec();
    flush_release(touch);
    wlr_cursor_warp_closest(server->cursor, NULL, finger->lx, finger->ly);
    vela_interact_begin(server, view, mode, edges, true);
    if (server->cursor_mode == VELA_CURSOR_PASSTHROUGH) {
        return false; // a full-screen window: not moved
    }
    // The press is the finger's own and never reaches the app; the seat
    // drops the release of a button it never saw pressed.
    vela_pointer_owner_press(&touch->owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT);
    touch->pointer_device = device;

    // The app stops seeing the finger (the point goes away); from now on it
    // drives the emulated pointer, already pressed, and lifting it ends the
    // grab (§5.3).
    native_cancel_client(touch, client);
    finger->ignored = false;
    finger->native = false;
    device->route = VELA_TOUCH_ROUTE_VELA; // more fingers reach nobody
    device->pair = false;
    device->first_id = finger->id;
    device->first_down = true;
    vela_touch_press_begin(&device->press, finger->lx, finger->ly, time_msec, true);
    schedule_press(device);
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
    return pressed ? vela_pointer_owner_press(&touch->owner, VELA_POINTER_SOURCE_MOUSE, button)
                   : vela_pointer_owner_release(&touch->owner, VELA_POINTER_SOURCE_MOUSE, button);
}

bool vela_touch_admit_mouse_motion(struct vela_touch *touch)
{
    return !touch || vela_pointer_owner_motion(&touch->owner, VELA_POINTER_SOURCE_MOUSE);
}

// ------------------------------------------------------------ creation --

struct vela_touch *vela_touch_create(struct vela_server *server)
{
    struct vela_touch *touch = VELA_NEW(struct vela_touch);
    touch->server = server;
    wl_list_init(&touch->devices);
    vela_touch_settings_default(&touch->settings);
    return touch;
}

void vela_touch_destroy(struct vela_touch *touch)
{
    if (!touch) {
        return;
    }
    // Shutting down: the interaction is already gone, so a tap's release
    // still waiting for its gap is dropped, not delivered.
    touch->release_pending = false;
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
