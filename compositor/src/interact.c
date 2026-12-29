// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "interact.h"

#include "alloc/alloc.h"
#include "a11y.h"
#include "bindings.h"
#include "decoration.h"
#include "focus.h"
#include "input.h"
#include "layer.h"
#include "lock.h"
#include "output.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "snap.h"
#include "snapshot.h"
#include "touch.h"
#include "util.h"
#include "view.h"
#include "workspace.h"

#include <linux/input-event-codes.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/config.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_pointer_constraints_v1.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_shell.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif
#include <wlr/util/edges.h>
#include <xkbcommon/xkbcommon.h>

static void finish_keyboard(struct vela_server *server, bool confirm);

#define BORDER_BAND 8.0 // outside the window
#define BORDER_INNER 4.0 // at the top also inside the title bar
#define BORDER_CORNER 16.0 // corners also take a stretch of the sides
// A fingertip covers far more than a cursor's hotspot (docs/touch.md §5.5).
#define TOUCH_BORDER_BAND 16.0
#define TOUCH_BORDER_CORNER 24.0
#define DOUBLE_CLICK_MS 400

struct vela_interaction *vela_interaction_create(void)
{
    return VELA_NEW(struct vela_interaction);
}

void vela_interaction_destroy(struct vela_interaction *interaction)
{
    free(interaction);
}

static struct vela_view *view_of(struct vela_owner *owner)
{
    return owner && owner->kind == VELA_OWNER_VIEW ? (struct vela_view *)owner : NULL;
}

static const char *resize_cursor(uint32_t edges)
{
    bool top = edges & WLR_EDGE_TOP;
    bool bottom = edges & WLR_EDGE_BOTTOM;
    bool left = edges & WLR_EDGE_LEFT;
    bool right = edges & WLR_EDGE_RIGHT;
    if (top) {
        return left ? "nw-resize" : right ? "ne-resize" : "n-resize";
    }
    if (bottom) {
        return left ? "sw-resize" : right ? "se-resize" : "s-resize";
    }
    return left ? "w-resize" : "e-resize";
}

// The windows of `tree` from the topmost: true at the first one covering the
// point or with its border there (*found: that window, NULL if it covers it).
static bool border_in(
    struct vela_tree *tree, double lx, double ly, bool touch, struct vela_view **found, uint32_t *edges)
{
    const double band = touch ? TOUCH_BORDER_BAND : BORDER_BAND;
    const double corner = touch ? TOUCH_BORDER_CORNER : BORDER_CORNER;
    struct vela_node *child;
    wl_list_for_each_reverse (child, &tree->children, link) {
        struct vela_view *view = view_of(child->data);
        if (!view || !child->enabled || !view->mapped || view->minimized) {
            continue;
        }
        struct wlr_box f = vela_view_frame_box(view);
        bool resizable = view->decoration && !view->maximized && !view->fullscreen && vela_view_resizable(view);
        bool inside = lx >= f.x && lx < f.x + f.width && ly >= f.y && ly < f.y + f.height;
        if (inside && !(resizable && ly < f.y + BORDER_INNER)) {
            *found = NULL; // the window covers the point
            return true;
        }
        if (!resizable || lx < f.x - band || lx >= f.x + f.width + band || ly < f.y - band
            || ly >= f.y + f.height + band) {
            continue;
        }
        bool left = lx < f.x;
        bool right = lx >= f.x + f.width;
        bool top = ly < f.y + (inside ? BORDER_INNER : 0.0);
        bool bottom = ly >= f.y + f.height;
        if (top || bottom) {
            left = left || lx < f.x + corner;
            right = right || (!left && lx >= f.x + f.width - corner);
        }
        if (left || right) {
            top = top || ly < f.y + corner;
            bottom = bottom || (!top && ly >= f.y + f.height - corner);
        }
        *edges = (top ? WLR_EDGE_TOP : 0) | (bottom ? WLR_EDGE_BOTTOM : 0) | (left ? WLR_EDGE_LEFT : 0)
            | (right ? WLR_EDGE_RIGHT : 0);
        *found = *edges ? view : NULL;
        return true;
    }
    return false;
}

// The invisible borders to resize windows with Vela's bar: the window and
// the edges (WLR_EDGE_*) under the point, or NULL. Wider for a finger.
static struct vela_view *resize_border_at(struct vela_server *server, double lx, double ly, uint32_t *edges)
{
    *edges = 0;
    const bool touch = server->interaction->touch;
    // From the topmost window: the first covering the point wins. A game in
    // front has its own layer, above the windows: the borders of the ones
    // it covers are not there.
    struct vela_view *view = NULL;
    if (!border_in(server->layers.fullscreen, lx, ly, touch, &view, edges)) {
        border_in(server->layers.windows, lx, ly, touch, &view, edges);
    }
    if (!view) {
        return NULL;
    }
    // What is drawn there decides: the panels, a menu sticking out of a
    // window (its own too), an X11 menu, the window menu... cover the border.
    // The window's title bar doesn't, nor what is below the window.
    struct vela_hit hit = vela_scene_at(server->scene, lx, ly);
    int order = hit.node ? vela_node_order(hit.node, &view->tree->node) : -1;
    if (order > 0 || (order == 0 && hit.surface)) {
        *edges = 0;
        return NULL;
    }
    return view;
}

static void set_cursor(struct vela_server *server, const char *name)
{
    server->interaction->cursor = name;
    vela_input_set_cursor_name(server, name);
}

static void unhover_decoration(struct vela_interaction *interaction)
{
    struct vela_view *hovered = interaction->hovered_decoration;
    if (hovered && hovered->decoration) {
        vela_decoration_set_hover(hovered->decoration, VELA_DECORATION_NONE);
    }
}

// The visible lock scene is the only eligible pointer target during a lock.
// Focus changes (map/hotplug) need no synthetic motion event.
/** Focus only a visible lock surface, optionally delivering real mouse motion. */
static void lock_pointer_focus(struct vela_server *server, uint32_t time_msec, bool notify_motion)
{
    struct wlr_seat *seat = server->seat;
    struct wlr_cursor *cursor = server->cursor;
    struct vela_hit hit = vela_scene_at(server->scene, cursor->x, cursor->y);
    if (hit.surface) {
        server->interaction->cursor = NULL;
        wlr_seat_pointer_notify_enter(seat, hit.surface, hit.sx, hit.sy);
        if (notify_motion) {
            wlr_seat_pointer_notify_motion(seat, time_msec, hit.sx, hit.sy);
        }
    } else {
        wlr_seat_pointer_clear_focus(seat);
        set_cursor(server, "default");
    }
}

/** Recompute lock-surface pointer focus without synthesizing motion. */
void vela_interact_retarget_lock_pointer(struct vela_server *server)
{
    if (server->locked) {
        lock_pointer_focus(server, 0, false);
    }
}

static void begin_at(struct vela_server *server, struct vela_view *view, int mode, uint32_t edges, bool from_modifier,
    double x, double y);

/** Route real pointer movement to the currently interactive scene. */
// wlroots leaves out a motion to where it has the pointer already: it forgets
// the place first, which tells the app nothing.
static void send_same_motion(struct wlr_seat *seat, uint32_t time_msec, double sx, double sy)
{
    if (!wlr_seat_pointer_has_grab(seat)) {
        wlr_seat_pointer_warp(seat, sx + 1.0, sy);
        wlr_seat_pointer_send_motion(seat, time_msec, sx, sy);
    }
}

void vela_interact_motion(struct vela_server *server, uint32_t time_msec)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_cursor *cursor = server->cursor;
    struct wlr_seat *seat = server->seat;
    struct vela_input *input = server->input;

    // The desktop is still represented in memory while ext-session-lock is
    // active, but it is not eligible for interaction. In particular,
    // resize_border_at() walks the windows layer directly, and the disabled
    // parent layer alone does not hide its children from that lookup. Only
    // hit-test the visible lock scene while locked; otherwise an invisible
    // window's resize band steals pointer focus and changes the cursor.
    if (server->locked) {
        struct vela_a11y *a11y = server->a11y;
        if (a11y->magnifier || a11y->zoom_animating || a11y->zoom > 1.0) {
            vela_a11y_update_magnifier(a11y);
        }
        lock_pointer_focus(server, time_msec, true);
        return;
    }

    vela_input_update_drag_icon(input);
    struct vela_a11y *a11y = server->a11y;
    if (a11y->magnifier || a11y->zoom_animating || a11y->zoom > 1.0) {
        vela_a11y_update_magnifier(a11y); // the zoomed area follows the cursor
    }
    struct vela_view *dragged = interaction->pending_title_drag.view;
    if (dragged
        && hypot(cursor->x - interaction->pending_title_drag.x, cursor->y - interaction->pending_title_drag.y)
            > interaction->pending_title_drag.tolerance) {
        interaction->pending_title_drag.view = NULL;
        // A real drag is not the first click of a double-click sequence.
        // Clearing it also allows repeated small title-bar drags without an
        // artificial 400 ms delay (important for precision pixel tests).
        if (interaction->last_title_click.view == dragged) {
            memset(&interaction->last_title_click, 0, sizeof(interaction->last_title_click));
        }
        // A finger can cross the tolerance in one large step. Anchor
        // the grab at touch down, including the fraction used to restore
        // a snapped or maximized window. Apply the current motion once.
        begin_at(server, dragged, VELA_CURSOR_MOVE, 0, true,
            interaction->touch ? interaction->pending_title_drag.x : cursor->x,
            interaction->touch ? interaction->pending_title_drag.y : cursor->y);
    }
    struct vela_view *grabbed = server->grabbed;
    if (server->cursor_mode == VELA_CURSOR_MOVE && grabbed) {
        // Exact position, fractional too: when drawn the window snaps to the
        // nearest physical pixel (§3.4). With integer logical positions, at
        // 125% the window would advance in jumps of 1 and 2 pixels.
        vela_node_set_position(&grabbed->tree->node, cursor->x - interaction->grab_x, cursor->y - interaction->grab_y);
        // A focused window crossing onto a fullscreen output must stay visible
        // without forcing the game out of its protocol fullscreen state.
        vela_fullscreen_restack(server);
        vela_view_update_taskbar_output(grabbed);
        vela_snap_update_zone(server);
        return;
    }
    if (server->cursor_mode == VELA_CURSOR_RESIZE && grabbed) {
        double border_x = cursor->x - interaction->grab_x;
        double border_y = cursor->y - interaction->grab_y;
        const struct wlr_fbox *box = &interaction->grab_box;
        double left = box->x;
        double right = box->x + box->width;
        double top = box->y;
        double bottom = box->y + box->height;
        if (grabbed->xdg) {
            // XDG sizes are whole logical units, even if the frame starts
            // between units. Round the change, not the global coordinates.
            border_x = left + round(border_x - left);
            border_y = top + round(border_y - top);
        }
        uint32_t edges = interaction->resize_edges;
        double min_w = 1.0;
        double min_h = 1.0;
        if (grabbed->xdg) {
            min_w = fmax(min_w, (double)grabbed->xdg->current.min_width);
            min_h = fmax(min_h, (double)grabbed->xdg->current.min_height + vela_view_title_bar_height(grabbed));
        }
#if WLR_HAS_XWAYLAND
        else if (grabbed->x11 && grabbed->x11->size_hints
            && (grabbed->x11->size_hints->flags & XCB_ICCCM_SIZE_HINT_P_MIN_SIZE)) {
            double d = grabbed->x11_density > 0.0 ? grabbed->x11_density : 1.0;
            min_w = fmax(min_w, grabbed->x11->size_hints->min_width / d);
            min_h = fmax(min_h, grabbed->x11->size_hints->min_height / d + vela_view_title_bar_height(grabbed));
        }
#endif
        if (edges & WLR_EDGE_TOP) {
            top = fmin(border_y, bottom - min_h);
        } else if (edges & WLR_EDGE_BOTTOM) {
            bottom = fmax(border_y, top + min_h);
        }
        if (edges & WLR_EDGE_LEFT) {
            left = fmin(border_x, right - min_w);
        } else if (edges & WLR_EDGE_RIGHT) {
            right = fmax(border_x, left + min_w);
        }
        struct wlr_box geometry = vela_view_geometry(grabbed);
        vela_node_set_position(&grabbed->tree->node, left - geometry.x, top - geometry.y);
        vela_view_configure_size(grabbed, right - left, bottom - top);
        return;
    }

    // A button pressed on a surface: motion stays with it until released (a
    // rubber-band selection leaving the output, a scroll bar dragged outside
    // the window).
    if (input->implicit_grab.surface && (!seat->drag || seat->drag->grab_type != WLR_DRAG_GRAB_KEYBOARD_POINTER)) {
        if (seat->pointer_state.button_count > 0 && seat->pointer_state.focused_surface == input->implicit_grab.surface) {
            double density = vela_surface_density(input->implicit_grab.surface);
            wlr_seat_pointer_notify_motion(seat, time_msec, (cursor->x - input->implicit_grab.origin_x) * density,
                (cursor->y - input->implicit_grab.origin_y) * density);
            return;
        }
        memset(&input->implicit_grab, 0, sizeof(input->implicit_grab));
    }

    // On the border of a window with Vela's bar: the resize arrows.
    if (server->cursor_mode == VELA_CURSOR_PASSTHROUGH && seat->pointer_state.button_count == 0 && !seat->drag) {
        uint32_t edges = 0;
        if (resize_border_at(server, cursor->x, cursor->y, &edges)) {
            vela_touch_end_scroll(input->touch, time_msec);
            unhover_decoration(interaction);
            interaction->hovered_decoration = NULL;
            vela_input_constrain(input, NULL);
            wlr_seat_pointer_clear_focus(seat);
            set_cursor(server, resize_cursor(edges));
            return;
        }
    }

    struct vela_hit hit = vela_scene_at(server->scene, cursor->x, cursor->y);
    if (hit.surface != seat->pointer_state.focused_surface) {
        // A scene change can move a different window under stationary
        // fingers. The old surface must see the stop before the leave.
        vela_touch_end_scroll(input->touch, time_msec);
    }
    // Over Vela's title bar: the buttons light up.
    struct vela_view *decorated = hit.surface ? NULL : view_of(hit.owner);
    if (decorated && !decorated->decoration) {
        decorated = NULL;
    }
    if (interaction->hovered_decoration != decorated) {
        unhover_decoration(interaction);
    }
    interaction->hovered_decoration = decorated;
    if (decorated) {
        enum vela_decoration_part part = vela_decoration_part_at(decorated->decoration, cursor->x, cursor->y);
        vela_decoration_set_hover(decorated->decoration, part);
        vela_snap_hover_maximize(server, !input->cursor_hidden && part == VELA_DECORATION_MAXIMIZE ? decorated : NULL);
    } else {
        vela_snap_hover_maximize(server, NULL);
    }
    if (!hit.surface) {
        set_cursor(server, "default");
        vela_input_constrain(input, NULL);
        wlr_seat_pointer_clear_focus(seat);
        return;
    }
    interaction->cursor = NULL;
    interaction->pointer_sx = hit.sx;
    interaction->pointer_sy = hit.sy;
    wlr_seat_pointer_notify_enter(seat, hit.surface, hit.sx, hit.sy);
    wlr_seat_pointer_notify_motion(seat, time_msec, hit.sx, hit.sy);
    if (interaction->pointer_resend == hit.surface && seat->pointer_state.focused_surface == hit.surface) {
        send_same_motion(seat, time_msec, hit.sx, hit.sy);
    }
    interaction->pointer_resend = NULL;
    vela_input_constrain(input, hit.surface);
}

// Locked by an app (a game): no motion reaches it, and the pointer stays on
// it, as when the mouse moves (input.c, vela_input_constrain_motion()).
static bool pointer_locked(struct vela_server *server)
{
    struct wlr_pointer_constraint_v1 *constraint = server->input->active_constraint;
    return constraint && constraint->type == WLR_POINTER_CONSTRAINT_V1_LOCKED
        && server->seat->pointer_state.focused_surface == constraint->surface;
}

struct vela_carried_pointer vela_interact_lift_pointer(struct vela_view *view)
{
    struct vela_server *server = view->server;
    struct wlr_surface *focused = server->seat->pointer_state.focused_surface;
    struct wlr_pointer_constraint_v1 *constraint = server->input->active_constraint;
    if (!focused || wlr_surface_get_root_surface(focused) != vela_view_surface(view)
        || (!view->fullscreen && !(constraint && constraint->surface == focused))) {
        return (struct vela_carried_pointer) { 0 };
    }
    const double density = vela_surface_density(focused);
    if (server->input->implicit_grab.surface == focused) {
        // Moved again with the button still held: where the app last had the
        // pointer can be off the monitor the cursor had to stay on.
        return (struct vela_carried_pointer) {
            .carried = true,
            .x = server->input->implicit_grab.origin_x - view->tree->node.x,
            .y = server->input->implicit_grab.origin_y - view->tree->node.y,
        };
    }
    return (struct vela_carried_pointer) {
        .carried = true,
        .x = server->cursor->x - server->seat->pointer_state.sx / density - view->tree->node.x,
        .y = server->cursor->y - server->seat->pointer_state.sy / density - view->tree->node.y,
    };
}

void vela_interact_drop_pointer(
    struct vela_view *view, const struct vela_carried_pointer *pointer, const struct wlr_box *to)
{
    if (!pointer->carried || wlr_box_empty(to)) {
        return;
    }
    struct vela_server *server = view->server;
    struct wlr_seat *seat = server->seat;
    struct wlr_cursor *cursor = server->cursor;
    struct wlr_surface *focused = seat->pointer_state.focused_surface;
    if (!focused) {
        return;
    }
    // On the same pixel of the app: until it redraws at its new size, a place
    // further away could be off its surface, which would end its constraint.
    const double density = vela_surface_density(focused);
    const double origin_x = view->tree->node.x + pointer->x;
    const double origin_y = view->tree->node.y + pointer->y;
    wlr_cursor_warp_closest(cursor, NULL,
        vela_clampd(origin_x + seat->pointer_state.sx / density, to->x, to->x + to->width - 1),
        vela_clampd(origin_y + seat->pointer_state.sy / density, to->y, to->y + to->height - 1));
    if (server->input->implicit_grab.surface == focused) {
        // A button held: its motion is relative to where the surface is now.
        server->input->implicit_grab.origin_x = origin_x;
        server->input->implicit_grab.origin_y = origin_y;
    }
    if (pointer_locked(server)) {
        // Nobody retargets a locked pointer, and the app is told of no motion:
        // when it lets go, where it wants the pointer is relative to this.
        wlr_seat_pointer_warp(seat, (cursor->x - origin_x) * density, (cursor->y - origin_y) * density);
    }
}

void vela_interact_resend_pointer(struct vela_view *view)
{
    struct vela_server *server = view->server;
    struct wlr_seat *seat = server->seat;
    struct wlr_surface *focused = seat->pointer_state.focused_surface;
    if (server->locked || !focused || wlr_surface_get_root_surface(focused) != vela_view_surface(view)) {
        return; // it gets its own enter when the pointer comes back
    }
    if (pointer_locked(server)) {
        server->interaction->pointer_resend = focused; // no motion until it lets go
        return;
    }
    double sx = seat->pointer_state.sx;
    double sy = seat->pointer_state.sy;
    if (server->input->implicit_grab.surface == focused) {
        const double density = vela_surface_density(focused);
        sx = (server->cursor->x - server->input->implicit_grab.origin_x) * density;
        sy = (server->cursor->y - server->input->implicit_grab.origin_y) * density;
    }
    send_same_motion(seat, (uint32_t)(vela_now_ns() / 1000000), sx, sy);
    wlr_seat_pointer_notify_frame(seat);
}

void vela_interact_rebase(struct vela_server *server)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_cursor *cursor = server->cursor;
    struct wlr_seat *seat = server->seat;
    // Only a pointer at rest: a press, a drag, a Move/Size and a pointer an app
    // locked keep their target; the lock screen retargets its own (lock.c).
    if (server->locked || server->cursor_mode != VELA_CURSOR_PASSTHROUGH || interaction->keyboard.view
        || interaction->grab_button || seat->pointer_state.button_count > 0 || seat->drag
        || wlr_seat_pointer_has_grab(seat) || server->input->implicit_grab.surface || pointer_locked(server)) {
        return;
    }
    // What vela_interact_motion() would choose here, without telling the apps
    // a motion that didn't happen when nothing changed.
    uint32_t edges = 0;
    const char *wanted = NULL;
    struct wlr_surface *surface = NULL;
    bool moved = false;
    struct vela_view *decorated = NULL;
    if (resize_border_at(server, cursor->x, cursor->y, &edges)) {
        wanted = resize_cursor(edges);
    } else {
        struct vela_hit hit = vela_scene_at(server->scene, cursor->x, cursor->y);
        surface = hit.surface;
        // The same window, moved under the pointer: the app must know where
        // in it the pointer is now (X11 apps place their clicks with it).
        moved = surface
            && (interaction->pointer_resend == surface || hit.sx != interaction->pointer_sx
                || hit.sy != interaction->pointer_sy);
        if (!surface) {
            wanted = "default";
            decorated = view_of(hit.owner);
            if (decorated && !decorated->decoration) {
                decorated = NULL;
            }
        }
    }
    if (wanted != interaction->cursor || surface != seat->pointer_state.focused_surface || moved
        || decorated != interaction->hovered_decoration) {
        vela_interact_motion(server, (uint32_t)(vela_now_ns() / 1000000));
        wlr_seat_pointer_notify_frame(seat); // as after a real motion
    }
}

// The second click of a double click on the same part of `view`, or, for a
// finger, the second tap: its own time, and a distance (docs/touch.md §5.5).
static bool second_click(
    struct vela_interaction *interaction, struct vela_view *view, uint32_t time_msec, double x, double y, bool icon)
{
    const struct vela_view *last = icon ? interaction->last_icon_click.view : interaction->last_title_click.view;
    uint32_t last_time = icon ? interaction->last_icon_click.time_msec : interaction->last_title_click.time_msec;
    double last_x = icon ? interaction->last_icon_click.x : interaction->last_title_click.x;
    double last_y = icon ? interaction->last_icon_click.y : interaction->last_title_click.y;
    int32_t last_id = icon ? interaction->last_icon_click.seat_id : interaction->last_title_click.seat_id;
    if (last != view) {
        return false;
    }
    if (!interaction->touch) {
        return last_id < 0 && time_msec - last_time < DOUBLE_CLICK_MS;
    }
    // A tap elsewhere (including in a native client) breaks the pair.
    if (last_id < 0 || interaction->touch_seat_id != (last_id == INT32_MAX ? 0 : last_id + 1)) {
        return false;
    }
    struct vela_touch_settings settings;
    vela_touch_settings_default(&settings);
    settings.double_tap_ms = interaction->touch_double_tap_ms;
    settings.tolerance = interaction->touch_tolerance;
    return vela_touch_double_tap(last_time, last_x, last_y, time_msec, x, y, &settings);
}

static void decoration_press(struct vela_server *server, struct vela_view *view, uint32_t time_msec)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_cursor *cursor = server->cursor;
    vela_focus_view(server, view);
    switch (vela_decoration_part_at(view->decoration, cursor->x, cursor->y)) {
    case VELA_DECORATION_CLOSE:
        vela_view_close(view);
        return;
    case VELA_DECORATION_MAXIMIZE:
        vela_view_set_maximized(view, !view->maximized, true);
        return;
    case VELA_DECORATION_MINIMIZE:
        vela_view_set_minimized(view, true);
        return;
    case VELA_DECORATION_ICON: {
        // Like Windows: a click on the icon opens the window menu, a double
        // click closes the window.
        bool double_click = second_click(interaction, view, time_msec, cursor->x, cursor->y, true);
        interaction->last_icon_click.view = view;
        interaction->last_icon_click.time_msec = time_msec;
        interaction->last_icon_click.seat_id = interaction->touch ? interaction->touch_seat_id : -1;
        interaction->last_icon_click.x = cursor->x;
        interaction->last_icon_click.y = cursor->y;
        if (double_click) {
            memset(&interaction->last_icon_click, 0, sizeof(interaction->last_icon_click));
            vela_view_close(view);
            return;
        }
        struct wlr_box frame = vela_view_frame_box(view);
        vela_window_menu_show(server, view, frame.x + VELA_DECORATION_ICON_X - 4, frame.y + VELA_DECORATION_HEIGHT,
            false);
        return;
    }
    case VELA_DECORATION_TITLE: {
        // Double click: maximize or restore, like Windows.
        bool double_click = second_click(interaction, view, time_msec, cursor->x, cursor->y, false);
        interaction->last_title_click.view = view;
        interaction->last_title_click.time_msec = time_msec;
        interaction->last_title_click.seat_id = interaction->touch ? interaction->touch_seat_id : -1;
        interaction->last_title_click.x = cursor->x;
        interaction->last_title_click.y = cursor->y;
        if (double_click) {
            memset(&interaction->last_title_click, 0, sizeof(interaction->last_title_click));
            vela_view_set_maximized(view, !view->maximized, true);
            return;
        }
        // The drag starts only if the mouse really moves: a click (or the
        // first of a double click) must not restore a maximized window.
        interaction->pending_title_drag.view = view;
        interaction->pending_title_drag.tolerance = interaction->touch ? interaction->touch_tolerance : 4.0;
        interaction->pending_title_drag.x = cursor->x;
        interaction->pending_title_drag.y = cursor->y;
        return;
    }
    case VELA_DECORATION_NONE:
        return;
    }
}

static void notify_button(struct vela_server *server, struct wlr_pointer_button_event *event)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_seat *seat = server->seat;
    size_t before = seat->pointer_state.button_count;
    if (before == 0) {
        interaction->press_count = 0;
    }
    uint32_t serial = wlr_seat_pointer_notify_button(seat, event->time_msec, event->button, event->state);
    if (serial) {
        interaction->last_pointer_serial = serial;
        interaction->last_pointer_client = seat->pointer_state.focused_client;
        if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
            interaction->last_pointer_press_serial = serial;
            interaction->last_pointer_press_client = seat->pointer_state.focused_client;
        }
    }
    // Keep only presses the seat actually delivered to a client.
    if (seat->pointer_state.button_count > before && serial && interaction->press_count < WLR_POINTER_BUTTONS_CAP) {
        size_t i = interaction->press_count++;
        interaction->presses[i].serial = serial;
        interaction->presses[i].button = event->button;
    } else if (seat->pointer_state.button_count < before) {
        for (size_t i = 0; i < interaction->press_count; ++i) {
            if (interaction->presses[i].button == event->button) {
                interaction->presses[i] = interaction->presses[--interaction->press_count];
                break;
            }
        }
    }
}

static void finish_pointer_grab(struct vela_server *server, bool snap)
{
    if (server->cursor_mode == VELA_CURSOR_MOVE) {
        vela_snap_end_zone(server, snap);
    }
    struct vela_view *grabbed = server->grabbed;
    server->cursor_mode = VELA_CURSOR_PASSTHROUGH;
    server->grabbed = NULL;
    if (grabbed) {
        vela_view_ensure_reachable(grabbed);
    }
}

void vela_interact_button(struct vela_server *server, struct wlr_pointer_button_event *event)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_cursor *cursor = server->cursor;
    struct wlr_seat *seat = server->seat;
    struct vela_input *input = server->input;
    bool pressed = event->state == WL_POINTER_BUTTON_STATE_PRESSED;
    input->super_tap = false;
    vela_input_hide_super_hints(input);
    // Locked: the click gives the keyboard to the lock screen under the mouse
    // (with several outputs) and reaches only it.
    if (server->locked) {
        wlr_seat_pointer_notify_button(seat, event->time_msec, event->button, event->state);
        if (pressed) {
            struct vela_hit hit = vela_scene_at(server->scene, cursor->x, cursor->y);
            if (hit.surface) {
                vela_input_keyboard_enter(input, hit.surface);
            }
        }
        return;
    }

    // For client-initiated moves and resizes, the seat owns the press.
    // Leave grab_button unset so the matching release still goes to
    // the client below.
    uint32_t drag_button = interaction->grab_button;
    if (!drag_button && server->grabbed && !interaction->keyboard.view) {
        drag_button = interaction->client_button;
    }
    // A second button cannot take over a drag or end it on release.
    // Only finish presses the seat already saw. wlroots ignores unmatched
    // releases, including any that arrive after our own button is up.
    if (drag_button && event->button != drag_button) {
        if (!pressed) {
            notify_button(server, event);
        }
        return;
    }

    // Keyboard "Move" or "Size" in progress: a click confirms.
    if (interaction->keyboard.view && pressed) {
        finish_keyboard(server, true);
        interaction->grab_button = event->button;
        return;
    }

    // On the border of a window with Vela's bar: resize.
    if (pressed && event->button == BTN_LEFT && server->cursor_mode == VELA_CURSOR_PASSTHROUGH
        && seat->pointer_state.button_count == 0) {
        uint32_t edges = 0;
        struct vela_view *view = resize_border_at(server, cursor->x, cursor->y, &edges);
        if (view) {
            vela_focus_view(server, view);
            vela_interact_begin(server, view, VELA_CURSOR_RESIZE, edges, true);
            if (server->cursor_mode != VELA_CURSOR_PASSTHROUGH) {
                interaction->grab_button = event->button;
                return;
            }
        }
    }

    struct vela_hit hit = { 0 };
    if (pressed) {
        hit = vela_scene_at(server->scene, cursor->x, cursor->y);
    }
    struct vela_view *view = view_of(hit.owner);
    // Super + drag moves the window, Super + right button resizes it (from the
    // nearest corner), like KDE. X11 windows without a title bar of their own
    // need it too. The click doesn't reach the app.
    struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
    bool super = keyboard && (wlr_keyboard_get_modifiers(keyboard) & WLR_MODIFIER_LOGO);
    if (view && super && server->cursor_mode == VELA_CURSOR_PASSTHROUGH
        && (event->button == BTN_LEFT || event->button == BTN_RIGHT)) {
        vela_focus_view(server, view);
        uint32_t edges = 0;
        if (event->button == BTN_RIGHT) {
            struct wlr_fbox frame = vela_view_exact_frame(view);
            edges |= cursor->x < frame.x + frame.width / 2.0 ? WLR_EDGE_LEFT : WLR_EDGE_RIGHT;
            edges |= cursor->y < frame.y + frame.height / 2.0 ? WLR_EDGE_TOP : WLR_EDGE_BOTTOM;
        }
        vela_interact_begin(
            server, view, event->button == BTN_LEFT ? VELA_CURSOR_MOVE : VELA_CURSOR_RESIZE, edges, true);
        if (server->cursor_mode != VELA_CURSOR_PASSTHROUGH) {
            interaction->grab_button = event->button;
            return;
        }
    }
    // Keep both halves of a title-bar click. Even with no pointer focus,
    // wlroots counts a notified press until it gets the matching release.
    if (view && !hit.surface && view->decoration && event->button == BTN_LEFT && seat->pointer_state.button_count == 0
        && !wlr_seat_pointer_has_grab(seat)) {
        interaction->grab_button = event->button;
        decoration_press(server, view, event->time_msec);
        return;
    }
    if (interaction->grab_button && !pressed) {
        interaction->grab_button = 0;
        memset(&interaction->pending_title_drag, 0, sizeof(interaction->pending_title_drag));
        // The window may have disappeared while this button held off
        // rebasing. A live drag or the app's implicit grab still takes
        // precedence and updates the pointer when it ends below.
        vela_interact_rebase(server);
    } else {
        // The first button pressed on a surface "grabs" it (see
        // vela_input.implicit_grab).
        if (pressed && seat->pointer_state.button_count == 0 && seat->pointer_state.focused_surface
            && (!seat->drag || seat->drag->grab_type != WLR_DRAG_GRAB_KEYBOARD_POINTER)) {
            input->implicit_grab.surface = seat->pointer_state.focused_surface;
            double density = vela_surface_density(input->implicit_grab.surface);
            input->implicit_grab.origin_x = cursor->x - seat->pointer_state.sx / density;
            input->implicit_grab.origin_y = cursor->y - seat->pointer_state.sy / density;
        }
        notify_button(server, event);
    }

    if (!pressed) {
        // All buttons released: the pointer goes back to what's under it.
        if (input->implicit_grab.surface && seat->pointer_state.button_count == 0) {
            memset(&input->implicit_grab, 0, sizeof(input->implicit_grab));
            if (interaction->keyboard.view) {
                wlr_seat_pointer_clear_focus(seat);
            } else if (server->cursor_mode == VELA_CURSOR_PASSTHROUGH && !pointer_locked(server)) {
                vela_interact_motion(server, event->time_msec);
            }
        }
        // A release from before keyboard Move or Size cannot finish it.
        if (!interaction->keyboard.view && server->cursor_mode != VELA_CURSOR_PASSTHROUGH) {
            finish_pointer_grab(server, true);
            vela_interact_motion(server, event->time_msec);
        }
        return;
    }

    if (pointer_locked(server)) {
        return;
    }

    struct vela_owner *owner = hit.owner;
    if (!owner) {
        return;
    }
    // A long touch also reaches the icon menu and the snap layouts.
    if (view && !hit.surface && view->decoration && event->button == BTN_RIGHT) {
        enum vela_decoration_part part = vela_decoration_part_at(view->decoration, cursor->x, cursor->y);
        if (part == VELA_DECORATION_TITLE || (interaction->touch && part == VELA_DECORATION_ICON)) {
            vela_focus_view(server, view);
            vela_window_menu_show(server, view, cursor->x, cursor->y, false);
            return;
        }
        if (interaction->touch && part == VELA_DECORATION_MAXIMIZE) {
            vela_focus_view(server, view);
            vela_snap_show_layouts(server, view, false);
            return;
        }
    }
    if (view) {
        vela_focus_view(server, view);
    } else {
        struct vela_layer_surface *layer = (struct vela_layer_surface *)owner;
        if (vela_layer_surface_wants_keyboard(layer)) {
            vela_focus_layer(server, layer);
        }
    }
}

void vela_interact_begin_xdg(
    struct vela_view *view, int mode, uint32_t edges, struct wlr_seat_client *seat, uint32_t serial)
{
    struct vela_server *server = view->server;
    struct vela_interaction *interaction = server->interaction;
    if (server->seat->pointer_state.button_count == 0) {
        interaction->press_count = 0;
    }
    if (server->grabbed || interaction->keyboard.view || interaction->grab_button) {
        return;
    }
    // A native touch serial belongs to a surface independently of pointer
    // focus. Vela takes the finger's release, just as on its own title bar.
    if (vela_touch_begin_app_grab(server, view, seat, serial, mode, edges)) {
        interaction->grab_button = BTN_LEFT;
        return;
    }
    if (seat != server->seat->pointer_state.focused_client) {
        return;
    }
    for (size_t i = 0; i < interaction->press_count; ++i) {
        if (interaction->presses[i].serial == serial) {
            vela_interact_begin(server, view, mode, edges, false);
            if (server->grabbed == view) {
                interaction->client_button = interaction->presses[i].button;
            }
            return;
        }
    }
}

bool vela_interact_validate_window_menu(struct vela_view *view, struct wlr_seat_client *seat, uint32_t serial)
{
    struct vela_server *server = view->server;
    struct vela_interaction *interaction = server->interaction;
    if (!view->mapped || view->minimized || !vela_view_on_current_workspace(view) || server->locked
        || vela_focus_is_modal(server) || (vela_views_system_prompt(server) && !vela_view_is_system_prompt(view))) {
        return false;
    }
    struct wlr_surface *view_surface = vela_view_surface(view);
    if (!view_surface) {
        return false;
    }
    if (vela_touch_grab_point(view, seat, serial)) {
        return true;
    }
    struct wlr_surface *ptr = server->seat->pointer_state.focused_surface;
    if (server->seat->pointer_state.button_count == 0) {
        interaction->press_count = 0;
    }
    if (seat && seat == server->seat->pointer_state.focused_client && ptr
        && wlr_surface_get_root_surface(ptr) == view_surface) {
        if ((serial == interaction->last_pointer_serial && interaction->last_pointer_client == seat)
            || (serial == interaction->last_pointer_press_serial && interaction->last_pointer_press_client == seat)) {
            return true;
        }
        for (size_t i = 0; i < interaction->press_count; ++i) {
            if (interaction->presses[i].serial == serial) {
                return true;
            }
        }
    }
    struct wlr_surface *kb = server->seat->keyboard_state.focused_surface;
    if (seat && seat == server->seat->keyboard_state.focused_client && kb
        && wlr_surface_get_root_surface(kb) == view_surface && serial == interaction->last_key_serial
        && interaction->last_key_client == seat) {
        return true;
    }
    return false;
}

static void begin_at(struct vela_server *server, struct vela_view *view, int mode, uint32_t edges, bool from_modifier,
    double x, double y)
{
    struct vela_interaction *interaction = server->interaction;
    if (server->locked || !view->mapped) {
        return;
    }
    // An implicit grab can keep the pointer focused on a hidden window.
    // It still gets the release, but cannot start a new move or resize.
    struct wlr_surface *focused = server->seat->pointer_state.focused_surface;
    if (!from_modifier
        && (view->minimized || !vela_view_on_current_workspace(view) || !focused
            || wlr_surface_get_root_surface(focused) != vela_view_surface(view))) {
        return;
    }
    if (view->fullscreen) {
        return;
    }
    if (mode == VELA_CURSOR_RESIZE && (view->maximized || !vela_view_resizable(view))) {
        return;
    }
    if (!from_modifier && view->x11) {
        // Xwayland provides no request serial. The seat's initial grab
        // button can already be up by the time the XWM gets the request.
        // Keep the first press if still held, otherwise use a live one.
        if (server->seat->pointer_state.button_count == 0) {
            interaction->press_count = 0;
        }
        if (server->grabbed || interaction->keyboard.view || interaction->grab_button || !interaction->press_count) {
            return;
        }
        interaction->client_button = interaction->presses[0].button;
    }
    vela_view_finish_open_animation(view);
    vela_snapshot_cancel(server, view); // from now on it follows the user

    // Keep the requested frame even if we drop the tile before a redraw.
    struct wlr_fbox frame = vela_view_exact_frame(view);
    // Dragging a maximized or snapped window restores it under the cursor,
    // keeping the grabbed point at the same proportion and the title bar under
    // the cursor (like Windows).
    if ((view->maximized || !vela_snap_is_none(view->snap)) && mode == VELA_CURSOR_MOVE) {
        double fraction = frame.width > 0 ? (x - frame.x) / frame.width : 0.5;
        double restored_width = vela_view_restore_box(view).width;
        if (view->maximized) {
            vela_view_set_maximized(view, false, false);
        } else {
            vela_view_set_snap(view, vela_snap_none, NULL, false);
        }
        struct wlr_box geometry = vela_view_geometry(view);
        vela_node_set_position(
            &view->tree->node, (int)(x - fraction * restored_width) - geometry.x, frame.y - geometry.y);
    }
    // Resizing a snapped window unsnaps it, leaving it where it is.
    if (!vela_snap_is_none(view->snap) && mode == VELA_CURSOR_RESIZE) {
        view->snap = vela_snap_none;
        vela_view_send_tiled(view, WLR_EDGE_NONE);
    }

    server->grabbed = view;
    server->cursor_mode = mode;
    if (mode == VELA_CURSOR_MOVE) {
        interaction->grab_x = x - view->tree->node.x;
        interaction->grab_y = y - view->tree->node.y;
        return;
    }
    double border_x = frame.x + ((edges & WLR_EDGE_RIGHT) ? frame.width : 0);
    double border_y = frame.y + ((edges & WLR_EDGE_BOTTOM) ? frame.height : 0);
    interaction->grab_x = x - border_x;
    interaction->grab_y = y - border_y;
    interaction->grab_box = frame;
    interaction->resize_edges = edges;
}

void vela_interact_begin(
    struct vela_server *server, struct vela_view *view, int mode, uint32_t edges, bool from_modifier)
{
    begin_at(server, view, mode, edges, from_modifier, server->cursor->x, server->cursor->y);
}

bool vela_interact_begin_touch(struct vela_view *view, int mode, uint32_t edges, double x, double y)
{
    begin_at(view->server, view, mode, edges, true, x, y);
    return view->server->grabbed == view;
}

// ------------------------------------------------------ from the keyboard --

void vela_interact_begin_keyboard(struct vela_server *server, struct vela_view *view, int mode)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_cursor *cursor = server->cursor;
    if (server->locked || !view->mapped || view->minimized || view->maximized || view->fullscreen
        || (mode == VELA_CURSOR_RESIZE && !vela_view_resizable(view))
        || server->cursor_mode != VELA_CURSOR_PASSTHROUGH) {
        return;
    }
    // Not under the polkit dialog: the keys are the dialog's (the window
    // menu can still ask for it from the shell).
    if (vela_focus_is_modal(server)) {
        return;
    }
    if (!vela_snap_is_none(view->snap)) {
        vela_view_set_snap(view, vela_snap_none, NULL, false);
    }
    vela_focus_view(server, view);
    vela_view_finish_open_animation(view);
    vela_snapshot_cancel(server, view); // from now on it follows the user
    struct wlr_fbox frame = vela_view_exact_frame(view);
    interaction->keyboard.view = view;
    interaction->keyboard.mode = mode;
    interaction->keyboard.edge_chosen = false;
    interaction->keyboard.frame = frame;
    struct vela_output *output = vela_view_output(view);
    if (output) {
        snprintf(interaction->keyboard.output, sizeof(interaction->keyboard.output), "%s", output->wlr->name);
        interaction->keyboard.output_box = vela_output_box(output);
    }
    // Like Windows: the pointer goes to the title bar (move) or the center of
    // the window (size), and follows it from there.
    if (mode == VELA_CURSOR_MOVE) {
        wlr_cursor_warp(cursor, NULL, frame.x + frame.width / 2.0, frame.y + fmin(16, frame.height / 2));
        vela_interact_begin(server, view, VELA_CURSOR_MOVE, 0, true);
    } else {
        wlr_cursor_warp(cursor, NULL, frame.x + frame.width / 2.0, frame.y + frame.height / 2.0);
    }
    // A client still holding the pointer must receive its release. Clear
    // focus when the implicit grab ends if the keyboard still owns Move/Size.
    if (!server->input->implicit_grab.surface) {
        wlr_seat_pointer_clear_focus(server->seat);
    }
    set_cursor(server, mode == VELA_CURSOR_MOVE ? "move" : "all-scroll");
}

static void keyboard_key(struct vela_server *server, xkb_keysym_t sym, uint32_t modifiers)
{
    struct vela_interaction *interaction = server->interaction;
    struct vela_view *view = interaction->keyboard.view;
    double step = (modifiers & WLR_MODIFIER_CTRL) ? 1.0 : 10.0;
    double dx = 0.0;
    double dy = 0.0;
    uint32_t edge = 0;
    switch (sym) {
    case XKB_KEY_Left:
        dx = -step;
        edge = WLR_EDGE_LEFT;
        break;
    case XKB_KEY_Right:
        dx = step;
        edge = WLR_EDGE_RIGHT;
        break;
    case XKB_KEY_Up:
        dy = -step;
        edge = WLR_EDGE_TOP;
        break;
    case XKB_KEY_Down:
        dy = step;
        edge = WLR_EDGE_BOTTOM;
        break;
    case XKB_KEY_Return:
    case XKB_KEY_KP_Enter:
        finish_keyboard(server, true);
        return;
    case XKB_KEY_Escape:
        finish_keyboard(server, false);
        return;
    default:
        return;
    }
    if (interaction->keyboard.mode == VELA_CURSOR_RESIZE && !interaction->keyboard.edge_chosen) {
        // The first arrow key chooses the edge to move.
        struct wlr_fbox frame = vela_view_exact_frame(view);
        double x = edge == WLR_EDGE_LEFT ? frame.x
            : edge == WLR_EDGE_RIGHT     ? frame.x + frame.width
                                         : frame.x + frame.width / 2.0;
        double y = edge == WLR_EDGE_TOP ? frame.y
            : edge == WLR_EDGE_BOTTOM   ? frame.y + frame.height
                                        : frame.y + frame.height / 2.0;
        wlr_cursor_warp(server->cursor, NULL, x, y);
        vela_interact_begin(server, view, VELA_CURSOR_RESIZE, edge, true);
        interaction->keyboard.edge_chosen = true;
        return;
    }
    wlr_cursor_move(server->cursor, NULL, dx, dy);
    vela_interact_motion(server, 0);
}

bool vela_interact_keyboard(struct vela_server *server, const uint32_t *syms, int count, uint32_t modifiers,
    bool pressed)
{
    if (!server->interaction->keyboard.view) {
        return false;
    }
    for (int i = 0; pressed && i < count && server->interaction->keyboard.view; ++i) {
        keyboard_key(server, syms[i], modifiers);
    }
    return true;
}

static void restore_keyboard_frame(struct vela_view *view)
{
    struct vela_server *server = view->server;
    struct vela_interaction *interaction = server->interaction;
    struct wlr_fbox frame = interaction->keyboard.frame;
    bool resize = interaction->keyboard.mode == VELA_CURSOR_RESIZE && interaction->keyboard.edge_chosen;
    // The operation may have crossed outputs. Resolve its starting point
    // only on cancellation so a temporary display preview can roll back.
    struct wlr_box old = interaction->keyboard.output_box;
    struct vela_output *output = vela_output_named(server, interaction->keyboard.output);
    struct wlr_box box = output ? vela_output_box(output) : (struct wlr_box) { 0 };
    bool removed = wlr_box_empty(&box);
    if (removed) {
        output = vela_view_output(view);
        box = output ? vela_output_box(output) : (struct wlr_box) { 0 };
    }
    if (output && !wlr_box_empty(&box) && !wlr_box_empty(&old)) {
        frame.x += box.x - old.x;
        frame.y += box.y - old.y;
        if (removed || box.width != old.width || box.height != old.height) {
            struct wlr_fbox fitted = vela_view_fit_frame(view, output, frame);
            resize |= fitted.width != frame.width || fitted.height != frame.height;
            frame = fitted;
        }
    }
    struct wlr_box geometry = vela_view_geometry(view);
    vela_node_set_position(&view->tree->node, frame.x - geometry.x, frame.y - geometry.y);
    if (resize) {
        vela_view_configure_size(view, frame.width, frame.height);
    }
}

static void finish_keyboard(struct vela_server *server, bool confirm)
{
    struct vela_interaction *interaction = server->interaction;
    struct vela_view *view = interaction->keyboard.view;
    if (!view) {
        return;
    }
    if (!confirm) {
        restore_keyboard_frame(view);
    }
    vela_snap_end_zone(server, false);
    memset(&interaction->keyboard, 0, sizeof(interaction->keyboard));
    server->cursor_mode = VELA_CURSOR_PASSTHROUGH;
    server->grabbed = NULL;
    vela_view_ensure_reachable(view);
    vela_view_update_taskbar_output(view);
    set_cursor(server, "default");
    vela_interact_motion(server, 0);
}

void vela_interact_cancel_keyboard(struct vela_server *server)
{
    finish_keyboard(server, false);
}

static void forget_pointer_presses(struct vela_interaction *interaction)
{
    memset(&interaction->pending_title_drag, 0, sizeof(interaction->pending_title_drag));
    memset(&interaction->last_title_click, 0, sizeof(interaction->last_title_click));
    memset(&interaction->last_icon_click, 0, sizeof(interaction->last_icon_click));
    interaction->grab_button = 0;
    interaction->client_button = 0;
    interaction->press_count = 0;
    interaction->last_pointer_serial = 0;
    interaction->last_pointer_client = NULL;
    interaction->last_pointer_press_serial = 0;
    interaction->last_pointer_press_client = NULL;
}

/** Cancel every compositor interaction that must not outlive a screen lock. */
void vela_interact_cancel_for_lock(struct vela_server *server)
{
    struct vela_interaction *interaction = server->interaction;
    // Move/Size from the keyboard otherwise consumes the locker's keystrokes.
    // Cancel it as Escape would, restoring the original window geometry.
    finish_keyboard(server, false);
    unhover_decoration(interaction);
    interaction->hovered_decoration = NULL;
    forget_pointer_presses(interaction);
    interaction->last_key_serial = 0;
    interaction->last_key_client = NULL;
    if (server->grabbed) {
        struct vela_view *view = server->grabbed;
        vela_interact_cancel_drag(view);
        vela_view_ensure_reachable(view);
    }
    server->input->super_tap = false;
    memset(&server->input->implicit_grab, 0, sizeof(server->input->implicit_grab));
}

struct vela_view *vela_interact_touch_decoration(
    struct vela_server *server, const struct vela_hit *hit, double lx, double ly, uint32_t *edges)
{
    *edges = 0;
    if (server->locked) {
        return NULL; // only the lock's surfaces take input
    }
    struct vela_interaction *interaction = server->interaction;
    bool touch = interaction->touch;
    interaction->touch = true;
    struct vela_view *border = resize_border_at(server, lx, ly, edges);
    interaction->touch = touch;
    if (border) {
        return border;
    }
    struct vela_view *view = hit->surface ? NULL : view_of(hit->owner);
    return view && view->decoration ? view : NULL;
}

void vela_interact_abandon_press(struct vela_server *server, uint32_t time_msec)
{
    struct vela_interaction *interaction = server->interaction;
    struct wlr_seat *seat = server->seat;
    // A drag the press started ends first, through its cancellation (as on
    // the lock): the releases below would reach its grab and drop. The drag
    // may be destroyed by that call: don't access it afterwards.
    if (seat->drag && seat->drag->grab_type == WLR_DRAG_GRAB_KEYBOARD_POINTER) {
        vela_input_cancel_drag(server->input);
    }
    // Leave first: the releases below then reach no client, and only the
    // seat forgets the buttons.
    vela_input_constrain(server->input, NULL);
    wlr_seat_pointer_clear_focus(seat);
    for (size_t i = 0; i < WLR_POINTER_BUTTONS_CAP && seat->pointer_state.button_count > 0; ++i) {
        wlr_seat_pointer_notify_button(
            seat, time_msec, seat->pointer_state.buttons[0].button, WL_POINTER_BUTTON_STATE_RELEASED);
    }
    memset(&server->input->implicit_grab, 0, sizeof(server->input->implicit_grab));
    if (!interaction->keyboard.view) {
        finish_pointer_grab(server, false);
    }
    forget_pointer_presses(interaction);
}

void vela_interact_cancel_drag(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (server->interaction->pending_title_drag.view == view) {
        server->interaction->pending_title_drag.view = NULL;
    }
    if (server->grabbed == view) {
        vela_snap_end_zone(server, false);
        server->grabbed = NULL;
        server->cursor_mode = VELA_CURSOR_PASSTHROUGH;
    }
}

void vela_interact_hide_view(struct vela_view *view)
{
    struct vela_server *server = view->server;
    if (server->interaction->keyboard.view == view) {
        vela_interact_cancel_keyboard(server);
    }
    bool grabbed = server->grabbed == view;
    vela_interact_cancel_drag(view);
    if (grabbed && !view->minimized) {
        vela_view_ensure_reachable(view);
    }
    // A locked pointer skips the usual hit test, even when its window is
    // sliding out in the input-transparent layer. Release only this window's
    // constraint, leaving games pinned to all desktops alone.
    vela_input_release_constraint(server->input, vela_view_surface(view));
}

void vela_interact_forget(struct vela_server *server, struct vela_view *view)
{
    struct vela_interaction *interaction = server->interaction;
    if (interaction->hovered_decoration == view) {
        interaction->hovered_decoration = NULL;
    }
    if (interaction->last_title_click.view == view) {
        memset(&interaction->last_title_click, 0, sizeof(interaction->last_title_click));
    }
    if (interaction->last_icon_click.view == view) {
        memset(&interaction->last_icon_click, 0, sizeof(interaction->last_icon_click));
    }
    if (interaction->pending_title_drag.view == view) {
        memset(&interaction->pending_title_drag, 0, sizeof(interaction->pending_title_drag));
    }
    if (interaction->keyboard.view == view) {
        memset(&interaction->keyboard, 0, sizeof(interaction->keyboard));
    }
}
