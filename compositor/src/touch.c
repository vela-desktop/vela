// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch.h"

#include "touch_feedback.h"
#include "touch_sequence.h"

#include "activation.h"
#include "alloc/alloc.h"
#include "config.h"
#include "decoration.h"
#include "focus.h"
#include "geometry.h"
#include "input.h"
#include "interact.h"
#include "layer.h"
#include "listen.h"
#include "lock.h"
#include "output.h"
#include "recovery_panel.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "shell.h"
#include "switcher.h"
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
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_tablet_tool.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/util/log.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif

_Static_assert(VELA_POINTER_OWNER_BUTTONS >= WLR_POINTER_BUTTONS_CAP, "track every button the seat can hold");

// Where a deferred press started. A title button or border belongs to
// the decorated window even when another surface is visible below it.
struct touch_destination {
    struct wlr_surface *surface;
    enum vela_decoration_part part;
    int menu_entry; // of the app's menu bar, where part is MENU
    enum vela_recovery_action recovery;
    uint32_t edges;
    bool decoration;
};

struct vela_touch_device {
    struct wl_list link; // vela_touch.devices
    struct vela_touch *touch;
    struct wlr_input_device *wlr;
    bool builtin;
    bool tablet; // a pen, not a touchscreen
    bool mapping_known;
    struct wlr_output *output; // the output it is mapped to; NULL: its input is ignored
    struct wlr_box output_box; // that output's place when mapped, to see it change
    enum wl_output_transform output_transform;
    float output_scale;
    struct wl_listener destroy;

    // Touchscreen: the sequence in progress (§5.3), and its press timer.
    struct vela_touch_sequence sequence;
    struct vela_touch_feedback feedback;
    struct wl_event_source *press_timer;
    struct touch_destination destination;
    struct wl_listener target_unmap;

    // Pen (§5.4).
    struct vela_touch_pen pen;
    double pen_x, pen_y; // the tool's position in this output transform, 0-1
    uint32_t pen_axes;
    bool tip_down; // physical, even for a rejected or interrupted stroke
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
    if (!touch) {
        return false;
    }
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
    if (server->input->active_constraint) {
        if (source == VELA_POINTER_SOURCE_FINGER && !server->seat->pointer_state.button_count && !server->seat->drag) {
            // Touching another window can unbind the old constraint. Apply
            // its cursor hint before computing the new absolute motion.
            struct vela_hit hit = vela_scene_at(server->scene, lx, ly);
            vela_input_release_constraint_if_other(server->input, hit.surface);
        }
        double dx = lx - server->cursor->x;
        double dy = ly - server->cursor->y;
        if (!vela_input_constrain_motion(server->input, &dx, &dy)) {
            return;
        }
        lx = server->cursor->x + dx;
        ly = server->cursor->y + dy;
    }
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
    if (interaction->touch && touch->core.pointer_sequence) {
        const struct vela_touch_settings *settings = &touch->core.pointer_sequence->settings;
        interaction->touch_seat_id = touch->core.pointer_sequence->first_seat_id;
        interaction->touch_double_tap_ms = settings->double_tap_ms;
        interaction->touch_tolerance = settings->tolerance;
    }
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

static void ring_destroy(struct vela_touch *touch)
{
    if (!touch->ring) {
        return;
    }
    // Destroying a scene tree detaches its children. Each node is ours.
    vela_node_destroy(&touch->ring_fill_rect->node);
    vela_node_destroy(&touch->ring_fill->node);
    vela_node_destroy(&touch->ring_track_rect->node);
    vela_node_destroy(&touch->ring->node);
    touch->ring_fill_rect = NULL;
    touch->ring_fill = NULL;
    touch->ring_track_rect = NULL;
    touch->ring = NULL;
    touch->ring_device = NULL;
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
    vela_tree_set_output_box(touch->ring, device->output_box);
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
    if (!sequence->active || sequence->pointer_refused || sequence->press.state == VELA_TOUCH_PRESS_PRESSED) {
        // After a press the pointer's own implicit grab tracks the surface.
        vela_unlisten(&device->target_unmap);
        device->destination = (struct touch_destination) { 0 };
    }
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
            wlr_log_errno(WLR_ERROR, "Touch: no timer, cannot defer this touch");
            if (sequence->edge.count) {
                vela_touch_sequence_tick(&device->touch->core, sequence, when);
            }
            return;
        }
    }
    int32_t wait = (int32_t)(when - now_msec());
    if (wl_event_source_timer_update(device->press_timer, wait > 0 ? wait : 1) < 0 && sequence->edge.count) {
        vela_touch_sequence_tick(&device->touch->core, sequence, when);
    }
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

static struct touch_destination destination_at(
    struct vela_server *server, const struct vela_hit *hit, double lx, double ly)
{
    struct touch_destination dest = { .surface = hit->surface };
    if (server->recovery_panel) {
        dest.recovery = vela_recovery_panel_hit(server, hit->node, lx, ly);
    }
    struct vela_view *view = vela_interact_touch_decoration(server, hit, lx, ly, &dest.edges);
    if (view) {
        dest.decoration = true;
        dest.surface = vela_view_surface(view);
        if (!dest.edges) {
            dest.part = vela_decoration_part_at(view->decoration, lx, ly);
            dest.menu_entry = vela_decoration_menu_at(view->decoration, lx, ly);
        }
    }
    return dest;
}

static void handle_target_unmap(struct wl_listener *listener, void *data)
{
    struct vela_touch_device *device = wl_container_of(listener, device, target_unmap);
    vela_touch_sequence_take_back(&device->touch->core, &device->sequence, now_msec());
}

static bool op_same_target(void *data, const struct vela_touch_sequence *sequence, double lx, double ly, bool scroll)
{
    struct vela_touch *touch = data;
    const struct vela_touch_device *device = wl_container_of(sequence, device, sequence);
    const struct touch_destination *down = &device->destination;
    if (scroll && (!down->surface || down->surface != touch->server->seat->pointer_state.focused_surface)) {
        return false;
    }
    struct vela_hit hit = vela_scene_at(touch->server->scene, lx, ly);
    struct touch_destination here = destination_at(touch->server, &hit, lx, ly);
    return down->surface == here.surface && down->decoration == here.decoration && down->part == here.part
        && down->menu_entry == here.menu_entry && down->edges == here.edges && down->recovery == here.recovery;
}

static struct vela_touch_pick op_route_at(void *data, struct vela_touch_sequence *sequence, double lx, double ly)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    struct vela_hit *hit = &touch->hit;
    *hit = vela_scene_at(server->scene, lx, ly);
    struct touch_destination dest = destination_at(server, hit, lx, ly);
    struct vela_touch_target target = {
        .surface = hit->surface != NULL,
        .decoration = dest.decoration,
        .x11 = hit->surface && surface_is_x11(hit->surface),
        .accepts_touch = hit->surface && wlr_surface_accepts_touch(hit->surface, server->seat),
    };
    bool constrained = hit->surface
        && wlr_pointer_constraints_v1_constraint_for_surface(
            server->input->pointer_constraints, hit->surface, server->seat);
    enum vela_touch_route route = vela_touch_route(&target);
    if (sequence->down == 1) {
        struct vela_touch_device *device = wl_container_of(sequence, device, sequence);
        // A held native down needs the same unmap guard as a pending
        // emulated press. At replay wlroots takes over that lifetime.
        vela_unlisten(&device->target_unmap);
        bool deferred = route != VELA_TOUCH_ROUTE_NATIVE || sequence->edge.count;
        device->destination = deferred ? dest : (struct touch_destination) { 0 };
        if (deferred && dest.surface) {
            vela_listen(&dest.surface->events.unmap, &device->target_unmap, handle_target_unmap);
        }
    }
    const struct vela_owner *owner = hit->owner;
    bool shell = owner && owner->kind == VELA_OWNER_LAYER && ((const struct vela_layer_surface *)owner)->shell;
    return (struct vela_touch_pick) { .route = route, .constrained = constrained, .shell = shell };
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

// A child can move relative to its window while the finger stays on it.
// The offsets are in surface units, the root node is in layout units.
static void surface_origin(struct vela_touch *touch, struct vela_touch_finger *finger, struct wlr_surface *surface)
{
    double dx = 0.0, dy = 0.0;
    struct wlr_subsurface *sub;
    while (surface && (sub = wlr_subsurface_try_from_wlr_surface(surface))) {
        dx += sub->current.x;
        dy += sub->current.y;
        surface = sub->parent;
    }
    const struct vela_node *node = surface ? vela_scene_surface_node(touch->server->scene, surface) : NULL;
    if (node) {
        finger->density = vela_surface_density(surface);
        vela_node_coords(node, &finger->origin_x, &finger->origin_y);
        finger->origin_x += dx / finger->density;
        finger->origin_y += dy / finger->density;
    }
}

static void op_native_down(void *data, struct vela_touch_finger *finger, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    const struct vela_hit *hit = &touch->hit;
    finger->density = vela_surface_density(hit->surface);
    finger->origin_x = finger->lx - hit->sx / finger->density;
    finger->origin_y = finger->ly - hit->sy / finger->density;
    // A popup grab gets first refusal. Focusing the window underneath it
    // first would dismiss the popup and also deliver the same touch there.
    uint32_t serial =
        wlr_seat_touch_notify_down(server->seat, hit->surface, time_msec, finger->seat_id, hit->sx, hit->sy);
    if (serial) {
        const struct vela_owner *owner = hit->owner;
        if (owner && owner->kind == VELA_OWNER_LAYER) {
            finger->tap_serial = serial;
            finger->tap_start_ns = vela_now_ns();
        }
        focus_touched(touch, hit);
    } else {
        finger->ignored = true;
    }
}

static void op_native_motion(void *data, struct vela_touch_finger *finger, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    struct wlr_seat *seat = server->seat;
    struct wlr_touch_point *point = wlr_seat_touch_get_point(seat, finger->seat_id);
    if (!point) {
        finger->ignored = true; // its surface went away
        return;
    }
    // A drag and drop the finger started: what is under it gets the drop
    // offer, as under the pointer.
    if (seat->drag && seat->drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_TOUCH
        && seat->drag->grab_touch_id == finger->seat_id) {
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
    if (point->surface) {
        surface_origin(touch, finger, point->surface);
    }
    wlr_seat_touch_notify_motion(seat, time_msec, finger->seat_id, (finger->lx - finger->origin_x) * finger->density,
        (finger->ly - finger->origin_y) * finger->density);
}

static void op_native_up(void *data, struct vela_touch_finger *finger, uint32_t time_msec)
{
    struct vela_touch *touch = data;
    struct wlr_seat *seat = touch->server->seat;
    struct wlr_touch_point *point = wlr_seat_touch_get_point(seat, finger->seat_id);
    if (finger->tap_serial && !seat->drag && point && point->surface && point->surface->mapped) {
        vela_activation_grant_touch(touch->server, point->surface, finger->tap_serial, finger->tap_start_ns);
    }
    // An app-local drag can have no data source. Finish its grab here:
    // wlroots' touch drop path expects a transfer to finish.
    if (seat->drag && seat->drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_TOUCH
        && seat->drag->grab_touch_id == finger->seat_id && !seat->drag->source) {
        vela_input_cancel_drag(touch->server->input);
    }
    wlr_seat_touch_notify_up(seat, time_msec, finger->seat_id);
}

// wl_touch.cancel ends every touch of a client at once (invariant 1): the
// client's fingers on every device reach nobody from now on.
static void native_cancel_client(struct vela_touch *touch, struct wlr_seat_client *client)
{
    struct wlr_seat *seat = touch->server->seat;
    // Cancelling the points alone leaves wlroots' drag grab waiting for an
    // up that will never come. Only the driving client's cancel ends it.
    if (seat->drag && seat->drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_TOUCH) {
        struct wlr_touch_point *driver = wlr_seat_touch_get_point(seat, seat->drag->grab_touch_id);
        if (driver && driver->client == client) {
            vela_input_cancel_drag(touch->server->input);
        }
    }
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
    // The popup grab has no wl_cancel handler. Still notify wlroots so it
    // removes the points, after delivering the cancellation ourselves.
    if (!seat->touch_state.grab->interface->wl_cancel) {
        wlr_seat_touch_send_cancel(seat, client);
    }
    wlr_seat_touch_notify_cancel(seat, client);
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

static void op_native_frame(void *data)
{
    struct vela_touch *touch = data;
    wlr_seat_touch_notify_frame(touch->server->seat);
}

// ------------------------------------------------------------- gestures --

bool vela_touch_swiping(const struct vela_touch *touch)
{
    return touch && touch->core.swipe_sequence;
}

void vela_touch_cancel_gestures(struct vela_touch *touch)
{
    if (!touch || wl_list_empty(&touch->devices)) {
        return;
    }
    uint32_t time_msec = now_msec();
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        vela_touch_hide_tab(&device->feedback);
        vela_touch_sequence_interrupt_gesture(&touch->core, &device->sequence, time_msec);
    }
}

static struct vela_output *mapped_output(const struct vela_touch_device *device)
{
    return device->output ? device->output->data : NULL;
}

static uint64_t fullscreen_window(const struct vela_touch_device *device)
{
    struct vela_output *output = mapped_output(device);
    struct vela_view *view = output ? vela_views_front_fullscreen(device->touch->server, output) : NULL;
    return view ? view->map_serial : 0;
}

void vela_touch_check_tabs(struct vela_touch *touch)
{
    if (!touch) {
        return;
    }
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        uint64_t tab = device->feedback.fullscreen;
        if (!tab && device->sequence.edge.count) {
            tab = device->feedback.pressed;
        }
        if (tab && tab != fullscreen_window(device)) {
            vela_touch_hide_tab(&device->feedback);
        }
    }
}

static bool gestures_allowed(struct vela_server *server)
{
    return !server->locked && !server->seat->drag && !server->input->swipe.ours
        && server->cursor_mode == VELA_CURSOR_PASSTHROUGH && !server->interaction->grab_button
        && !wlr_seat_touch_has_grab(server->seat) && !vela_focus_is_modal(server) && !vela_views_system_prompt(server);
}

static enum vela_touch_edge op_edge_at(void *data, struct vela_touch_sequence *sequence, double lx, double ly)
{
    struct vela_touch *touch = data;
    struct vela_touch_device *device = wl_container_of(sequence, device, sequence);
    const struct wlr_box *box = &device->output_box;
    // Most downs are not on an edge. Don't walk the window stack for them.
    enum vela_touch_edge edge =
        vela_touch_edge_at(&sequence->settings, lx - box->x, ly - box->y, box->width, box->height, false);
    if (edge == VELA_EDGE_COUNT || vela_touch_swiping(touch) || vela_switcher_active(touch->server)
        || !gestures_allowed(touch->server)
        || (sequence->settings.fullscreen == VELA_FULLSCREEN_OFF && fullscreen_window(device))) {
        return VELA_EDGE_COUNT;
    }
    vela_touch_press_edge(&device->feedback, edge, lx, ly);
    return edge;
}

static void op_edge_swipe(void *data, struct vela_touch_sequence *sequence)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    struct vela_touch_device *device = wl_container_of(sequence, device, sequence);
    struct vela_output *output = mapped_output(device);
    if (!output || !gestures_allowed(server) || vela_touch_swiping(touch) || vela_switcher_active(server)) {
        return;
    }
    uint64_t fullscreen = fullscreen_window(device);
    if (fullscreen && sequence->settings.fullscreen != VELA_FULLSCREEN_DIRECT) {
        if (sequence->settings.fullscreen == VELA_FULLSCREEN_OFF
            || !vela_touch_confirm_edge(&device->feedback, server, &device->output_box, &sequence->edge, fullscreen)) {
            return;
        }
    }
    vela_touch_hide_tab(&device->feedback);
    static const char *const commands[] = {
        [VELA_EDGE_OFF] = NULL,
        [VELA_EDGE_NOTIFICATIONS] = "notification-center",
        [VELA_EDGE_QUICK_SETTINGS] = "quick-settings",
        [VELA_EDGE_TASK_VIEW] = "task-view",
        [VELA_EDGE_START] = "toggle-start",
        [VELA_EDGE_DESKTOP] = "show-desktop",
        [VELA_EDGE_KEYBOARD] = NULL,
    };
    const char *command = commands[sequence->settings.edges[sequence->edge.edge]];
    if (command) {
        vela_shell_send_to(server, output, command);
    }
}

static bool op_allow_swipe(void *data, const struct vela_touch_sequence *sequence)
{
    struct vela_touch *touch = data;
    struct vela_server *server = touch->server;
    if (!gestures_allowed(server) || vela_input_shortcuts_inhibited(server->input)
        || (vela_switcher_active(server) && server->switcher->generation != sequence->swipe.switcher)) {
        return false;
    }
    if (!sequence->swipe.ours) {
        // A shell restart can remove a point without another motion on it.
        for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
            const struct vela_touch_finger *finger = &sequence->fingers[i];
            if (finger->down && finger->native) {
                struct wlr_touch_point *point = wlr_seat_touch_get_point(server->seat, finger->seat_id);
                if (!point || !point->surface || !point->surface->mapped) {
                    return false;
                }
            }
        }
    }
    return true;
}

static void op_swipe(void *data, struct vela_touch_sequence *sequence, enum vela_touch_swipe_phase phase)
{
    struct vela_touch *touch = data;
    struct vela_input *input = touch->server->input;
    const struct vela_touch_device *device = wl_container_of(sequence, device, sequence);
    if (phase == VELA_TOUCH_SWIPE_UPDATE) {
        vela_input_swipe_update(input, &sequence->swipe, mapped_output(device));
    } else {
        bool cancelled = phase == VELA_TOUCH_SWIPE_CANCEL || !op_allow_swipe(data, sequence);
        vela_input_swipe_finish(input, &sequence->swipe, cancelled ? NULL : mapped_output(device), cancelled);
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
        vela_touch_feedback_clear(&device->feedback);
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
    if (!touch->core.settings.enabled || !device->output) {
        return false;
    }
    wlr_cursor_absolute_to_layout_coords(touch->server->cursor, device->wlr, x, y, lx, ly);
    // Both endpoints are valid device coordinates. Keep the last one
    // inside this output even after converting to Wayland's fixed point.
    const struct wlr_box *box = &device->output_box;
    *lx = fmax(box->x, fmin(*lx, (double)box->x + box->width - 1.0 / 256.0));
    *ly = fmax(box->y, fmin(*ly, (double)box->y + box->height - 1.0 / 256.0));
    return true;
}

static void handle_touch_down(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_down);
    struct wlr_touch_down_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    double lx = 0.0;
    double ly = 0.0;
    if (!device || !layout_point(touch, device, event->x, event->y, &lx, &ly)) {
        return;
    }
    vela_lock_note_activity(touch->server->lock);
    touch->server->input->super_tap = false;
    vela_input_hide_super_hints(touch->server->input);
    vela_touch_sequence_down(&touch->core, &device->sequence, event->touch_id, lx, ly, event->time_msec);
    if (touch->core.settings.indicator && !touch->server->locked && !device->sequence.pointer_refused) {
        struct vela_touch_finger *finger = vela_touch_sequence_finger(&device->sequence, event->touch_id);
        if (finger) {
            vela_touch_mark_down(
                &device->feedback.dots[finger - device->sequence.fingers], touch->server, &device->output_box, lx, ly);
        }
    }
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
    struct vela_touch_finger *finger = vela_touch_sequence_finger(&device->sequence, event->touch_id);
    if (finger) {
        vela_lock_note_activity(touch->server->lock);
        vela_touch_sequence_motion(&touch->core, &device->sequence, event->touch_id, lx, ly, event->time_msec);
        vela_touch_mark_move(&device->feedback.dots[finger - device->sequence.fingers], lx, ly);
    }
}

static void handle_touch_up(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_up);
    struct wlr_touch_up_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    if (device) {
        struct vela_touch_finger *finger = vela_touch_sequence_finger(&device->sequence, event->touch_id);
        if (finger) {
            vela_touch_mark_hide(&device->feedback.dots[finger - device->sequence.fingers]);
        }
        if (device->output && touch->core.settings.enabled && finger) {
            vela_lock_note_activity(touch->server->lock);
        }
        vela_touch_sequence_up(&touch->core, &device->sequence, event->touch_id, event->time_msec);
    }
}

static void handle_touch_cancel(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_cancel);
    struct wlr_touch_cancel_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->touch->base);
    if (device) {
        struct vela_touch_finger *finger = vela_touch_sequence_finger(&device->sequence, event->touch_id);
        if (finger) {
            vela_touch_mark_hide(&device->feedback.dots[finger - device->sequence.fingers]);
        }
        // A synthetic release must not commit a drop or a recovery action
        // (including confirming logout). Ordinary clients still get one.
        struct wlr_drag *drag = touch->server->seat->drag;
        if (((drag && drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER)
                || touch->server->interaction->recovery_press != VELA_RECOVERY_NONE)
            && touch->core.pointer_sequence == &device->sequence && event->touch_id == device->sequence.first_id) {
            vela_touch_sequence_take_back(&touch->core, &device->sequence, event->time_msec);
        }
        vela_touch_sequence_cancel(&touch->core, &device->sequence, event->touch_id, event->time_msec);
    }
}

static void handle_touch_frame(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, touch_frame);
    // Only to the clients that were sent touch events since the last frame
    // (wlroots keeps track), the last finger's up included.
    op_native_frame(touch);
}

// ------------------------------------------------------------ the pen --

// Keep tracking the physical tool while disabled. A barrel event carries
// no position, and cancelling a stroke must not turn its tail into hover.
#define PEN_XY (WLR_TABLET_TOOL_AXIS_X | WLR_TABLET_TOOL_AXIS_Y)

static bool pen_enabled(const struct vela_touch_device *device)
{
    return device->output && device->touch->core.settings.enabled && (!device->tip_down || device->pen.tip);
}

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
    if (event->state == WLR_TABLET_TOOL_PROXIMITY_OUT) {
        device->tip_down = false;
        device->pen_axes = 0;
        if (touch->core.pointer_pen == &device->pen) {
            touch->server->interaction->recovery_press = VELA_RECOVERY_NONE;
        }
        vela_touch_pen_release_all(&touch->core, &device->pen, event->time_msec);
        return;
    }
    device->pen_x = event->x;
    device->pen_y = event->y;
    device->pen_axes = PEN_XY;
    if (pen_enabled(device)) {
        vela_lock_note_activity(touch->server->lock);
        pen_move(touch, device, event->time_msec);
    }
}

static void handle_tool_axis(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_axis);
    struct wlr_tablet_tool_axis_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    if (!device || !(event->updated_axes & PEN_XY)) {
        return; // pressure, tilt and distance are step 3's
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_X) {
        device->pen_x = event->x;
    }
    if (event->updated_axes & WLR_TABLET_TOOL_AXIS_Y) {
        device->pen_y = event->y;
    }
    device->pen_axes |= event->updated_axes & PEN_XY;
    if (device->pen_axes == PEN_XY && pen_enabled(device)) {
        vela_lock_note_activity(touch->server->lock);
        pen_move(touch, device, event->time_msec);
    }
}

static void handle_tool_tip(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_tip);
    struct wlr_tablet_tool_tip_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    // The eraser end behaves like the tip (§5.4).
    bool down = event->state == WLR_TABLET_TOOL_TIP_DOWN;
    if (!device || device->tip_down == down) {
        return;
    }
    bool enabled = pen_enabled(device);
    device->tip_down = down;
    device->pen_x = event->x;
    device->pen_y = event->y;
    device->pen_axes = PEN_XY;
    if (!enabled) {
        return;
    }
    vela_lock_note_activity(touch->server->lock);
    if (down) {
        // A mouse may have moved during a stationary hover. A tip event
        // can arrive without a preceding X/Y update.
        pen_move(touch, device, event->time_msec);
    }
    vela_touch_pen_tip(&touch->core, &device->pen, down, event->time_msec);
}

static void handle_tool_button(struct wl_listener *listener, void *data)
{
    struct vela_touch *touch = wl_container_of(listener, touch, tool_button);
    struct wlr_tablet_tool_button_event *event = data;
    struct vela_touch_device *device = device_of(touch, &event->tablet->base);
    if (device && device->pen_axes == PEN_XY && pen_enabled(device)) {
        vela_lock_note_activity(touch->server->lock);
        if (event->state == WLR_BUTTON_PRESSED && (event->button == BTN_STYLUS || event->button == BTN_STYLUS2)) {
            pen_move(touch, device, event->time_msec);
        }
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
            // An idle screen stays in the layout. Its digitizer must
            // still be able to wake it, even after a config reload.
            .enabled = (wlr->enabled || !output->powered) && wlr_output_layout_get(server->output_layout, wlr) != NULL,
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
        bool changed = !device->mapping_known || mapped != device->output || !wlr_box_equal(&box, &device->output_box)
            || (mapped && (mapped->transform != device->output_transform || mapped->scale != device->output_scale));
        if (!changed) {
            continue;
        }
        vela_touch_sequence_take_back(&touch->core, &device->sequence, now_msec());
        vela_touch_feedback_clear(&device->feedback);
        if (device->tablet) {
            vela_touch_pen_cancel(&touch->core, &device->pen, now_msec());
            if (mapped != device->output || (mapped && mapped->transform != device->output_transform)) {
                device->pen_axes = 0;
            }
        }
        if (!device->mapping_known || mapped != device->output) {
            if (mapped) {
                wlr_log(WLR_INFO, "Touch: %s mapped to %s", device->wlr->name, mapped->name);
            } else {
                wlr_log(WLR_INFO,
                    "Touch: %s is on no output, its input is ignored (touchscreen-output= in vela.conf names "
                    "one for a device that is not built in)",
                    device->wlr->name);
            }
        }
        device->mapping_known = true;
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

void vela_touch_reload(struct vela_touch *touch, const struct vela_config *config)
{
    if (!touch || wl_list_empty(&touch->devices)) {
        return;
    }
    bool enabled = touch->core.settings.enabled;
    // Sequences in progress keep the settings they started with
    // (vela_touch_sequence.settings).
    vela_touch_settings_read(&touch->core.settings, config);
    if (enabled && !touch->core.settings.enabled) {
        vela_touch_cancel_all(touch);
    }
    struct vela_touch_device *device;
    wl_list_for_each(device, &touch->devices, link)
    {
        if (!touch->core.settings.indicator) {
            vela_touch_feedback_clear(&device->feedback);
        } else {
            vela_touch_hide_tab(&device->feedback);
        }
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
    vela_touch_feedback_finish(&device->feedback);
    if (touch->ring_device == device) {
        ring_hide(touch);
    }
    vela_unlisten(&device->target_unmap);
    wl_list_remove(&device->destroy.link);
    wl_list_remove(&device->link);
    free(device);
    if (wl_list_empty(&touch->devices)) {
        stop_listening(touch);
        ring_destroy(touch);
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
    wl_list_init(&device->target_unmap.link);
    device->touch = touch;
    device->wlr = wlr;
    device->builtin = builtin;
    device->tablet = wlr->type == WLR_INPUT_DEVICE_TABLET;
    if (!device->tablet && !vela_touch_has_touchscreen(touch)) {
        vela_layers_identify_shell(touch->server);
    }
    vela_listen(&wlr->events.destroy, &device->destroy, handle_device_destroy);
    // Attached before any remap: wlr_cursor refuses to map a device it does
    // not know, and remap() would then believe the mapping done.
    wlr_cursor_attach_input_device(touch->server->cursor, wlr);
    wl_list_insert(touch->devices.prev, &device->link);
    if (wl_list_length(&touch->devices) == 1) {
        // The first device: the settings now, then listening (invariant 6).
        struct vela_config config;
        vela_config_read(&config);
        vela_touch_settings_read(&touch->core.settings, &config);
        vela_config_finish(&config);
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

struct wlr_touch_point *vela_touch_serial_point(struct wlr_seat *seat, struct wlr_seat_client *client, uint32_t serial)
{
    struct wlr_touch_point *point = NULL;
    // After two fingers lift in turn, the sole remaining point between
    // the two lifts need not be the one that received the grab serial.
    if (!client || seat->drag || !wlr_seat_validate_touch_grab_serial(seat, NULL, serial, &point)
        || point->client != client || !point->surface || (uint32_t)point->touch_id != seat->touch_state.grab_id) {
        return NULL;
    }
    return point;
}

struct wlr_touch_point *vela_touch_grab_point(struct vela_view *view, struct wlr_seat_client *client, uint32_t serial)
{
    struct wlr_surface *surface = vela_view_surface(view);
    struct wlr_touch_point *point = vela_touch_serial_point(view->server->seat, client, serial);
    // Only the window's own client, for the finger it holds on that window.
    if (!point || !surface || wlr_surface_get_root_surface(point->surface) != surface) {
        return NULL;
    }
    return point;
}

bool vela_touch_begin_app_grab(struct vela_server *server, struct vela_view *view, struct wlr_seat_client *client,
    uint32_t serial, int mode, uint32_t edges)
{
    struct vela_touch *touch = server->input->touch;
    struct wlr_touch_point *point = vela_touch_grab_point(view, client, serial);
    if (!point || !touch || server->locked || server->cursor_mode != VELA_CURSOR_PASSTHROUGH || !view->mapped
        || view->minimized || !vela_view_on_current_workspace(view) || vela_focus_is_modal(server)
        || (vela_views_system_prompt(server) && !vela_view_is_system_prompt(view))) {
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
    if (!vela_interact_begin_touch(view, mode, edges, finger->lx, finger->ly)) {
        return false; // a full-screen window: not moved
    }
    vela_touch_core_end_scroll(&touch->core, time_msec);
    wlr_cursor_warp_closest(server->cursor, NULL, finger->lx, finger->ly);
    // The app stops seeing the finger (the point goes away); from now on it
    // drives the emulated pointer, already pressed, and lifting it ends the
    // grab (§5.3).
    native_cancel_client(touch, client);
    vela_touch_sequence_adopt(&touch->core, &device->sequence, finger, time_msec);
    return true;
}

// ------------------------------------------------------ the mouse's side --

void vela_touch_end_scroll(struct vela_touch *touch, uint32_t time_msec)
{
    if (touch) {
        vela_touch_core_end_scroll(&touch->core, time_msec);
    }
}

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
        .same_target = op_same_target,
        .locked = op_locked,
        .seat_id_live = op_seat_id_live,
        .hide_cursor = op_hide_cursor,
        .show_cursor = op_show_cursor,
        .native_down = op_native_down,
        .native_motion = op_native_motion,
        .native_up = op_native_up,
        .native_cancel = op_native_cancel,
        .native_frame = op_native_frame,
        .edge_at = op_edge_at,
        .edge_swipe = op_edge_swipe,
        .allow_swipe = op_allow_swipe,
        .swipe = op_swipe,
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
    ring_destroy(touch);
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
