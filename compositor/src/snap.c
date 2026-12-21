// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "snap.h"

#include "alloc/alloc.h"
#include "buffer.h"
#include "decoration.h"
#include "focus.h"
#include "geometry.h"
#include "output.h"
#include "scene/scene.h"
#include "shell.h"
#include "server.h"
#include "view.h"
#include "workspace.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_foreign_toplevel_management_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_seat.h>
#include <xkbcommon/xkbcommon.h>
#include <wlr/util/edges.h>
#include <wlr/util/log.h>

static int window_gap(const struct vela_output *output, bool maximized)
{
    const struct vela_window_management *settings = &output->server->window_management;
    return settings->smart && (maximized ? settings->gaps_maximized : settings->gaps_tiled) ? settings->gap : 0;
}

static struct vela_area gapped_area(const struct vela_output *output, struct vela_snap snap, int gap)
{
    const struct wlr_box area = vela_output_physical_usable(output);
    struct vela_pixel_box tile = vela_gapped_tile((struct vela_pixel_box) { area.x, area.y, area.width, area.height },
        snap.x0, snap.y0, snap.x1, snap.y1, (int)lround(gap * output->wlr->scale), output->wlr->scale);
    return vela_output_from_physical(output, (struct wlr_box) { tile.x, tile.y, tile.width, tile.height });
}

struct vela_area vela_snap_area(const struct vela_output *output, struct vela_snap snap)
{
    return gapped_area(output, snap, window_gap(output, false));
}

struct vela_area vela_maximized_area(const struct vela_output *output)
{
    int gap = window_gap(output, true);
    return gap ? gapped_area(output, (struct vela_snap) { 0, 0, 12, 12 }, gap) : vela_output_usable_area(output);
}

// "Tiled" tells the app to drop shadows and rounded corners on the sides
// touching the output edges.
static uint32_t tiled_edges(struct vela_snap snap)
{
    uint32_t edges = WLR_EDGE_NONE;
    edges |= snap.x0 == 0 ? WLR_EDGE_LEFT : 0;
    edges |= snap.x1 == 12 ? WLR_EDGE_RIGHT : 0;
    edges |= snap.y0 == 0 ? WLR_EDGE_TOP : 0;
    edges |= snap.y1 == 12 ? WLR_EDGE_BOTTOM : 0;
    return edges;
}

void vela_view_apply_snap(struct vela_view *view, struct vela_output *output)
{
    if (!output || vela_snap_is_none(view->snap)) {
        return;
    }
    struct vela_area area = vela_snap_area(output, view->snap);
    vela_view_send_tiled(view, tiled_edges(view->snap));
    struct vela_placement place = vela_output_place(output, area);
    struct wlr_box geometry = vela_view_geometry(view);
    vela_node_set_position(&view->tree->node, place.x - geometry.x, place.y - geometry.y);
    vela_view_configure_size(view, place.width, place.height);
}

void vela_view_set_snap(struct vela_view *view, struct vela_snap side, struct vela_output *output, bool animate)
{
    if (!view->mapped || view->fullscreen || !vela_view_configurable(view)) {
        return;
    }
    vela_view_finish_open_animation(view);
    if (!vela_snap_equal(side, view->snap)) {
        vela_view_leave_snap_group(view); // moved elsewhere: it's no longer with its group
    }
    if (vela_snap_is_none(side)) {
        if (vela_snap_is_none(view->snap)) {
            return;
        }
        struct wlr_fbox back = vela_view_restore_box(view);
        if (animate && back.width > 0) {
            vela_view_morph(view, vela_round_frame(back), true);
        }
        view->snap = vela_snap_none;
        vela_view_send_tiled(view, WLR_EDGE_NONE);
        vela_view_restore_frame(view, back);
        return;
    }
    if (!vela_snap_valid(side)) {
        return;
    }
    struct vela_output *target = output ? output : vela_view_output(view);
    if (animate && target && !vela_snap_equal(side, view->snap)) {
        struct vela_placement place = vela_output_place(target, vela_snap_area(target, side));
        vela_view_morph(
            view, (struct wlr_box) { (int)lround(place.x), (int)lround(place.y), place.width, place.height }, false);
    }
    vela_view_save_restore(view);
    if (view->maximized) {
        view->maximized = false;
        vela_view_send_maximized(view, false);
        if (view->handle) {
            wlr_foreign_toplevel_handle_v1_set_maximized(view->handle, false);
        }
    }
    view->snap = side;
    vela_view_apply_snap(view, target);
}

void vela_view_leave_snap_group(struct vela_view *view)
{
    uint32_t group = view->snap_group;
    view->snap_group = 0;
    if (group == 0) {
        return;
    }
    // A group of one window is no longer a group.
    int rest = 0;
    struct vela_view *other;
    wl_list_for_each (other, &view->server->views, link) {
        rest += other->snap_group == group;
    }
    if (rest < 2) {
        wl_list_for_each (other, &view->server->views, link) {
            if (other->snap_group == group) {
                other->snap_group = 0;
            }
        }
    }
    vela_workspaces_announce(view->server);
}

// ------------------------------------------------------------ Win+arrows --

static bool is_half_column(struct vela_snap s)
{
    return vela_snap_equal(s, vela_snap_left) || vela_snap_equal(s, vela_snap_right);
}

static bool is_quarter(struct vela_snap s)
{
    return vela_snap_equal(s, vela_snap_top_left) || vela_snap_equal(s, vela_snap_top_right)
        || vela_snap_equal(s, vela_snap_bottom_left) || vela_snap_equal(s, vela_snap_bottom_right);
}

// Like Windows 11: Win+←/→ to the half (toward the opposite side it unsnaps);
// from a half, Win+↑/↓ to the top or bottom quarter; from the top quarter
// Win+↑ maximizes, from the bottom one Win+↓ minimizes.
void vela_snap_keyboard(struct vela_server *server, struct vela_view *view, uint32_t sym)
{
    struct vela_snap s = view->snap;
    bool left_column = s.x0 == 0 && s.x1 == 6;
    bool right_column = s.x0 == 6 && s.x1 == 12;
    if (sym == XKB_KEY_Left || sym == XKB_KEY_Right) {
        bool to_left = sym == XKB_KEY_Left;
        if ((to_left && right_column) || (!to_left && left_column)) {
            vela_view_set_snap(view, vela_snap_none, NULL, true);
        } else if (!left_column && !right_column) {
            vela_view_set_snap(view, to_left ? vela_snap_left : vela_snap_right, NULL, true);
            vela_snap_offer_assist(server, view);
        }
        return; // it's already on that side
    }
    if (sym == XKB_KEY_Up) {
        if (is_half_column(s)) {
            vela_view_set_snap(view, (struct vela_snap) { s.x0, 0, s.x1, 6 }, NULL, true);
            vela_snap_offer_assist(server, view);
        } else if (is_quarter(s) && s.y0 == 6) {
            vela_view_set_snap(view, (struct vela_snap) { s.x0, 0, s.x1, 12 }, NULL, true);
        } else {
            vela_view_set_maximized(view, true, true);
        }
        return;
    }
    // Down: first restore, then minimize.
    if (view->maximized) {
        vela_view_set_maximized(view, false, true);
    } else if (is_half_column(s)) {
        vela_view_set_snap(view, (struct vela_snap) { s.x0, 6, s.x1, 12 }, NULL, true);
        vela_snap_offer_assist(server, view);
    } else if (is_quarter(s) && s.y0 == 0) {
        vela_view_set_snap(view, (struct vela_snap) { s.x0, 0, s.x1, 12 }, NULL, true);
    } else if (!vela_snap_is_none(s) && !(is_quarter(s) && s.y0 == 6)) {
        vela_view_set_snap(view, vela_snap_none, NULL, true);
    } else {
        vela_view_set_minimized(view, true);
    }
}

// ----------------------------------------------------------------- preview --

// How close to the edge the cursor must get. In the real session the cursor
// stops at the edge; inside KDE it can leave Vela's window before touching it,
// which is why this isn't zero.
#define EDGE_THRESHOLD 6
// Along an edge, this close to a corner it snaps to the quarter.
#define CORNER_SIZE 96
// The mouse resting on the Maximize button: how long before the layouts open.
#define LAYOUTS_DELAY_MS 450
// The shell's accent (Theme.accent, sent with `theme`), translucent.
#define PREVIEW_ALPHA 0.28f
#define PREVIEW_RADIUS 8.0

struct vela_snapping *vela_snapping_create(void)
{
    struct vela_snapping *snapping = VELA_NEW(struct vela_snapping);
    snapping->tween = (struct vela_tween) { -1.0, 1.0, NULL };
    snapping->next_group = 1;
    return snapping;
}

void vela_snapping_destroy(struct vela_snapping *snapping)
{
    if (!snapping) {
        return;
    }
    if (snapping->preview) {
        vela_node_destroy(&snapping->rect->node);
        vela_node_destroy(&snapping->preview->node);
    }
    if (snapping->layouts_timer) {
        wl_event_source_remove(snapping->layouts_timer);
    }
    free(snapping);
}

// Grows from the center of the area and lights up.
static void apply_preview(const struct vela_server *server, struct vela_snapping *snapping, double p)
{
    double scale = vela_motion_effects() ? 0.9 + 0.1 * p : 1.0;
    double width = snapping->target_width * scale;
    double height = snapping->target_height * scale;
    vela_rect_node_set_size(snapping->rect, width, height);
    vela_node_set_position(&snapping->preview->node, snapping->target_x + (snapping->target_width - width) / 2,
        snapping->target_y + (snapping->target_height - height) / 2);
    const struct vela_shape shape = { .enabled = true, .width = width, .height = height, .radius = PREVIEW_RADIUS };
    vela_tree_set_shape(snapping->preview, &shape);
    float alpha = PREVIEW_ALPHA * (float)p;
    const struct wlr_render_color color = {
        server->accent.r * alpha,
        server->accent.g * alpha,
        server->accent.b * alpha,
        alpha,
    };
    vela_rect_node_set_color(snapping->rect, &color);
    if (vela_motion_logger) {
        wlr_log(WLR_INFO, "animation: snap-preview #%u geometry %.3f %.3f %.4f %.4f opacity %.3f",
            snapping->tween.serial, snapping->target_x + snapping->target_width / 2.0,
            snapping->target_y + snapping->target_height / 2.0, scale, scale, alpha / PREVIEW_ALPHA);
    }
}

bool vela_snap_tick_preview(struct vela_server *server, double now_ms)
{
    struct vela_snapping *snapping = server->snapping;
    if (!snapping->rect) {
        return false;
    }
    apply_preview(server, snapping, vela_tween_progress(&snapping->tween, now_ms));
    return !vela_tween_finished(&snapping->tween, now_ms);
}

static void remove_preview(struct vela_snapping *snapping)
{
    if (snapping->preview) {
        vela_node_destroy(&snapping->rect->node);
        vela_node_destroy(&snapping->preview->node);
        snapping->rect = NULL;
        snapping->preview = NULL;
    }
}

void vela_snap_update_zone(struct vela_server *server)
{
    struct vela_snapping *snapping = server->snapping;
    struct wlr_cursor *cursor = server->cursor;
    struct vela_view *grabbed = server->grabbed;
    struct vela_output *output = vela_output_at(server, cursor->x, cursor->y);
    enum vela_snap_zone zone = VELA_SNAP_ZONE_NONE;
    struct vela_snap tile = vela_snap_none;
    if (output && grabbed && !grabbed->fullscreen) {
        struct wlr_box box = vela_output_box(output);
        bool left = cursor->x <= box.x + EDGE_THRESHOLD;
        bool right = cursor->x >= box.x + box.width - 1 - EDGE_THRESHOLD;
        bool top = cursor->y <= box.y + EDGE_THRESHOLD;
        bool bottom = cursor->y >= box.y + box.height - 1 - EDGE_THRESHOLD;
        bool near_top = cursor->y <= box.y + CORNER_SIZE;
        bool near_bottom = cursor->y >= box.y + box.height - CORNER_SIZE;
        bool near_left = cursor->x <= box.x + CORNER_SIZE;
        bool near_right = cursor->x >= box.x + box.width - CORNER_SIZE;
        // Quarters in the corners, halves on the sides, the top maximizes.
        zone = VELA_SNAP_ZONE_TILE;
        if ((left && near_top) || (top && near_left)) {
            tile = vela_snap_top_left;
        } else if ((right && near_top) || (top && near_right)) {
            tile = vela_snap_top_right;
        } else if ((left && near_bottom) || (bottom && near_left)) {
            tile = vela_snap_bottom_left;
        } else if ((right && near_bottom) || (bottom && near_right)) {
            tile = vela_snap_bottom_right;
        } else if (left || right) {
            tile = left ? vela_snap_left : vela_snap_right;
        } else {
            zone = top ? VELA_SNAP_ZONE_MAXIMIZE : VELA_SNAP_ZONE_NONE;
        }
    }
    int gap = zone == VELA_SNAP_ZONE_NONE ? 0 : window_gap(output, zone == VELA_SNAP_ZONE_MAXIMIZE);
    if (zone == snapping->zone && vela_snap_equal(tile, snapping->tile) && output == snapping->output
        && gap == snapping->gap) {
        return;
    }
    snapping->zone = zone;
    snapping->tile = tile;
    snapping->output = output;
    snapping->gap = gap;
    if (zone == VELA_SNAP_ZONE_NONE) {
        remove_preview(snapping);
        return;
    }
    struct vela_area target =
        zone == VELA_SNAP_ZONE_MAXIMIZE ? vela_maximized_area(output) : vela_snap_area(output, tile);
    snapping->target_x = target.x;
    snapping->target_y = target.y;
    snapping->target_width = target.width;
    snapping->target_height = target.height;
    if (!snapping->preview) {
        const struct wlr_render_color none = { 0 };
        snapping->preview = vela_tree_create(grabbed->tree->node.parent);
        snapping->rect = vela_rect_node_create(snapping->preview, 0, 0, &none);
    }
    // Below the dragged window, like Windows.
    vela_node_place_below(&snapping->preview->node, &grabbed->tree->node);
    vela_tween_start(&snapping->tween, "snap-preview", vela_motion_ms(VELA_SNAP_PREVIEW_MS), &vela_decelerate);
    apply_preview(server, snapping, 0.0);
    vela_server_schedule_frames(server);
}

void vela_snap_end_zone(struct vela_server *server, bool apply)
{
    struct vela_snapping *snapping = server->snapping;
    enum vela_snap_zone zone = snapping->zone;
    struct vela_snap tile = snapping->tile;
    struct vela_output *output = snapping->output;
    remove_preview(snapping);
    snapping->zone = VELA_SNAP_ZONE_NONE;
    snapping->tile = vela_snap_none;
    snapping->output = NULL;
    snapping->gap = 0;
    struct vela_view *grabbed = server->grabbed;
    if (!apply || !grabbed || zone == VELA_SNAP_ZONE_NONE) {
        return;
    }
    if (zone == VELA_SNAP_ZONE_MAXIMIZE) {
        vela_view_set_maximized(grabbed, true, true);
    } else {
        vela_view_set_snap(grabbed, tile, output, true);
        vela_snap_offer_assist(server, grabbed);
    }
}

// ------------------------------------------------------- shell: assist --

static const char *view_id(const struct vela_view *view)
{
    return view->ext_handle ? view->ext_handle->identifier : NULL;
}

// Send the same physical dividers the compositor uses for every possible
// layout. The shell can then update the gap without approximating the grid
// from its rounded logical window size.
static void append_snap_grid(struct vela_buffer *line, const struct vela_output *output)
{
    const struct wlr_box area = vela_output_physical_usable(output);
    const double scale = output->wlr->scale;
    vela_buffer_appendf(line, ",\"grid\":{\"scale\":%.9g,\"x\":[", scale);
    for (int i = 0; i <= 12; ++i) {
        vela_buffer_appendf(line, "%s%d", i ? "," : "", vela_snap_edge(area.width, i, scale));
    }
    vela_buffer_append(line, "],\"y\":[");
    for (int i = 0; i <= 12; ++i) {
        vela_buffer_appendf(line, "%s%d", i ? "," : "", vela_snap_edge(area.height, i, scale));
    }
    vela_buffer_append(line, "]}");
}

void vela_snap_offer_assist(struct vela_server *server, struct vela_view *view)
{
    struct vela_output *output = view ? vela_view_output(view) : NULL;
    if (!output || vela_snap_is_none(view->snap) || !view_id(view)) {
        return;
    }
    // The offer includes tile coordinates in twelfths and their physical grid.
    struct vela_buffer occupied = { 0 };
    struct vela_buffer candidates = { 0 };
    struct vela_view *other;
    wl_list_for_each (other, &server->views, link) {
        if (other == view || !other->mapped || other->minimized || !vela_view_on_current_workspace(other)
            || !view_id(other)) {
            continue;
        }
        if (!vela_snap_is_none(other->snap) && vela_view_output(other) == output) {
            vela_buffer_appendf(&occupied, "%s[%d,%d,%d,%d]", occupied.length ? "," : "", other->snap.x0,
                other->snap.y0, other->snap.x1, other->snap.y1);
        } else if (vela_snap_is_none(other->snap) && !other->fullscreen && vela_view_configurable(other)) {
            vela_buffer_appendf(&candidates, "%s\"%s\"", candidates.length ? "," : "", view_id(other));
        }
    }
    if (candidates.length) { // otherwise no window to offer
        struct vela_buffer line = { 0 };
        struct vela_snap s = view->snap;
        vela_buffer_appendf(&line,
            "snap-assist {\"window\":\"%s\",\"output\":\"%s\",\"gap\":%d,\"tile\":[%d,%d,%d,%d],\"occupied\":[%s],"
            "\"candidates\":[%s]",
            view_id(view), output->wlr->name, window_gap(output, false), s.x0, s.y0, s.x1, s.y1,
            vela_buffer_text(&occupied), vela_buffer_text(&candidates));
        append_snap_grid(&line, output);
        vela_buffer_append(&line, "}");
        vela_shell_send(server, vela_buffer_text(&line));
        vela_buffer_finish(&line);
    }
    vela_buffer_finish(&occupied);
    vela_buffer_finish(&candidates);
}

void vela_snap_join_group(struct vela_server *server, struct vela_view *view, struct vela_view *origin)
{
    if (!view || !origin || origin == view || !origin->mapped || vela_snap_is_none(origin->snap)
        || vela_snap_is_none(view->snap) || vela_view_output(origin) != vela_view_output(view)) {
        return;
    }
    if (origin->snap_group == 0) {
        origin->snap_group = server->snapping->next_group++;
    }
    view->snap_group = origin->snap_group;
    vela_workspaces_announce(server);
}

void vela_snap_activate_group(struct vela_server *server, struct vela_view *view)
{
    // The others first, then the chosen one: it stays on top and focused. The
    // list changes while they're brought forward: collect them first.
    uint32_t group = view->snap_group;
    int count = wl_list_length(&server->views);
    struct vela_view **members = VELA_NEW_N(struct vela_view *, (size_t)count + 1);
    int n = 0;
    struct vela_view *other;
    wl_list_for_each (other, &server->views, link) {
        if (group != 0 && other->snap_group == group && other != view) {
            members[n++] = other;
        }
    }
    members[n++] = view;
    for (int i = 0; i < n; ++i) {
        if (members[i]->minimized) {
            vela_view_set_minimized(members[i], false);
        }
        vela_focus_view(server, members[i]);
    }
    free(members);
}

// ------------------------------------------------------ shell: layouts --

void vela_snap_show_layouts(struct vela_server *server, struct vela_view *view, bool keyboard)
{
    struct vela_output *output = view ? vela_view_output(view) : NULL;
    if (!output || !view_id(view) || view->fullscreen || server->locked) {
        return;
    }
    // Below the Maximize button; without Vela's bar, at the top center of the
    // window.
    struct wlr_box frame = vela_view_frame_box(view);
    struct wlr_box anchor = { frame.x + frame.width / 2, frame.y, 0, 0 };
    if (view->decoration) {
        anchor = vela_decoration_maximize_box(view->decoration);
    }
    struct wlr_box screen = vela_output_box(output);
    char line[512];
    snprintf(line, sizeof(line), "snap-layouts %s %s %d %d %s", view_id(view), output->wlr->name,
        anchor.x + anchor.width / 2 - screen.x, anchor.y + anchor.height - screen.y, keyboard ? "1" : "0");
    vela_shell_send(server, line);
}

static int handle_layouts_timer(void *data)
{
    struct vela_server *server = data;
    // Only once: the panel covers the button, and hovering it again starts
    // over.
    struct vela_view *hovered = server->snapping->layouts_hover;
    server->snapping->layouts_hover = NULL;
    if (hovered && hovered->decoration && server->cursor_mode == VELA_CURSOR_PASSTHROUGH
        && server->seat->pointer_state.button_count == 0
        && vela_decoration_part_at(hovered->decoration, server->cursor->x, server->cursor->y)
            == VELA_DECORATION_MAXIMIZE) {
        vela_snap_show_layouts(server, hovered, false);
    }
    return 0;
}

void vela_snap_hover_maximize(struct vela_server *server, struct vela_view *view)
{
    struct vela_snapping *snapping = server->snapping;
    if (view == snapping->layouts_hover) {
        return;
    }
    snapping->layouts_hover = view;
    if (!snapping->layouts_timer) {
        snapping->layouts_timer = wl_event_loop_add_timer(server->loop, handle_layouts_timer, server);
        if (!snapping->layouts_timer) {
            wlr_log_errno(WLR_ERROR, "Snap: no timer, the layouts are not shown");
            return;
        }
    }
    wl_event_source_timer_update(snapping->layouts_timer, view ? LAYOUTS_DELAY_MS : 0);
}

void vela_snap_forget(struct vela_server *server, struct vela_view *view)
{
    if (server->snapping->layouts_hover == view) {
        vela_snap_hover_maximize(server, NULL);
    }
}
