// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "layer.h"

#include "alloc/alloc.h"
#include "capture_watch.h"
#include "focus.h"
#include "input.h"
#include "listen.h"
#include "output.h"
#include "popup.h"
#include "scene/scene.h"
#include "server.h"
#include "shell.h"
#include "touch.h"
#include "util.h"

#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/version.h>

// The scene layer for a surface: the one it asks for. Whether it takes the
// keyboard says nothing of what it goes over: a tooltip or a preview, which
// never do, would always end up behind the panel it belongs to. Over a
// fullscreen window a panel shows because the window steps back
// (vela_fullscreen_restack).
static struct vela_tree *layer_tree(struct vela_server *server, uint32_t layer)
{
    struct vela_layers *layers = &server->layers;
    switch (layer) {
    case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
        return layers->background;
    case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
        return layers->bottom;
    case ZWLR_LAYER_SHELL_V1_LAYER_TOP: return layers->top;
    case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
        return layers->overlay;
    }
    return layers->top;
}

struct vela_output *vela_layer_surface_output(const struct vela_layer_surface *layer)
{
    return layer->wlr->output ? layer->wlr->output->data : NULL;
}

bool vela_layer_surface_wants_keyboard(const struct vela_layer_surface *layer)
{
    return layer->wlr->current.keyboard_interactive != ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE;
}

// Panels go one over the other in the order they appear, the last in front. A
// client may keep its surface and only unmap and map it: its place is that of
// when it shows, not of when it was created. Wallpapers and the like
// ("background", "bottom") keep the order they were created in.
static void show_in_front(struct vela_layer_surface *layer)
{
    uint32_t which = layer->wlr->current.layer;
    if (which == ZWLR_LAYER_SHELL_V1_LAYER_TOP || which == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY) {
        vela_node_raise_to_top(&layer->tree->node);
    }
}

static void handle_map(struct wl_listener *listener, void *data)
{
    struct vela_layer_surface *layer = wl_container_of(listener, layer, map);
    // Mapped by its initial commit: a held commit of an earlier role (see
    // handle_commit), not the surface the client means to show.
    if (layer->wlr->initial_commit) {
        return;
    }
    show_in_front(layer);
    // Start menu, launcher and the like get the keyboard at once.
    uint32_t which = layer->wlr->current.layer;
    if (vela_layer_surface_wants_keyboard(layer)
        && (which == ZWLR_LAYER_SHELL_V1_LAYER_TOP || which == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY)) {
        vela_focus_layer(layer->server, layer);
    }
}

static void handle_unmap(struct wl_listener *listener, void *data)
{
    struct vela_layer_surface *layer = wl_container_of(listener, layer, unmap);
    vela_focus_layer_unmapped(layer->server, layer);
    vela_fullscreen_restack(layer->server);
}

// Whether commits the client already sent are still held behind this one
// (wlr_surface_lock_pending: linux-drm-syncobj-v1 waiting for an acquire
// point). wlroots applies a held commit while it is still the first of
// surface->cached, and applies a commit directly only when nothing is held.
// That is wlroots' internal order, not its API: check it again (and run
// test_layers.HeldCommits) before moving to another wlroots release.
_Static_assert(WLR_VERSION_MAJOR == 0 && WLR_VERSION_MINOR == 20,
    "commits_held_behind() reads wlr_surface.cached as wlroots 0.20 orders it: check it for this release");
static bool commits_held_behind(const struct wlr_surface *surface)
{
    return !wl_list_empty(&surface->cached) && surface->cached.next->next != &surface->cached;
}

static void handle_commit(struct wl_listener *listener, void *data)
{
    struct vela_layer_surface *layer = wl_container_of(listener, layer, commit);
    struct wlr_layer_surface_v1 *wlr = layer->wlr;
    uint32_t committed = wlr->current.committed;

    // Qt hides a panel by destroying its role and committing a NULL buffer,
    // and shows it again with a new role on the same wl_surface. If a frame
    // was still held, wlroots applies it as the new role's initial commit,
    // with a buffer; the NULL commit held behind it then resets the role and
    // forgets every configure sent in between, and the client's ack of the
    // one it received is a protocol error ("wrong configure serial", issue
    // #361). Such a surface is laid out only once none of its commits are
    // held: by then it was reset (configured again on its real initial
    // commit) or it stays as it is. The commits skipped meanwhile may have
    // changed its layer or keyboard interactivity, and the last one need not
    // say so again: its stacking and layout are then taken from the state
    // they left.
    if (wlr->initial_commit && wlr->surface->mapped) {
        layer->held_initial = true;
    }
    bool held_released = false;
    if (layer->held_initial) {
        if (commits_held_behind(wlr->surface)) {
            vela_node_set_enabled(&layer->tree->node, false);
            return;
        }
        layer->held_initial = false;
        held_released = true;
        vela_node_set_enabled(&layer->tree->node, true);
    }

    // The client can change layer (such as from "bottom" to "top"), or ask for
    // the keyboard (and make a fullscreen window step back).
    bool stacking_changed = wlr->initialized
        && (held_released
            || (committed & (WLR_LAYER_SURFACE_V1_STATE_LAYER | WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY)));
    if (stacking_changed) {
        layer->layer = wlr->current.layer;
        struct vela_tree *target = layer_tree(layer->server, layer->layer);
        if (layer->tree->node.parent != target) {
            vela_node_reparent(&layer->tree->node, target); // in front there
        }
        if (held_released && wlr->surface->mapped) {
            show_in_front(layer); // its map was skipped (handle_map)
        }
    }

    // Rearrange only when something that matters changes: every configure
    // forces the client to redraw.
    if (held_released || wlr->initial_commit || committed || wlr->surface->mapped != layer->mapped) {
        layer->mapped = wlr->surface->mapped;
        // A socket or a PID alone doesn't mean the desktop came back. A
        // namespace alone isn't proof of who submitted the buffer, either.
        if (layer->server->shell_recovery.active && layer->mapped
            && (!strcmp(wlr->namespace, "vela-taskbar") || !strcmp(wlr->namespace, "vela-wallpaper"))) {
            pid_t pid;
            wl_client_get_credentials(wl_resource_get_client(wlr->surface->resource), &pid, NULL, NULL);
            if (vela_supervised_shell_peer(layer->server, pid)) {
                vela_shell_recovered(layer->server);
            }
        }
        struct vela_output *output = vela_layer_surface_output(layer);
        if (output) {
            vela_output_arrange_layers(output);
        }
    }
    if (stacking_changed && wlr->surface->mapped) {
        bool can_take_focus = vela_layer_surface_wants_keyboard(layer)
            && (wlr->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_TOP
                || wlr->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY);
        // A mapped layer-shell client may promote/demote itself without an
        // unmap/map pair, and a surface left mapped by held commits had its
        // map skipped (handle_map). Keep both keyboard focus and visual
        // stacking in sync.
        if (layer->server->focused_layer == layer && !can_take_focus) {
            vela_focus_refocus(layer->server);
        } else if (can_take_focus && layer->server->focused_layer != layer) {
            vela_focus_layer(layer->server, layer);
        }
        vela_fullscreen_restack(layer->server);
        // An overlay can relinquish exclusive input without moving.
        vela_shell_recovery_refresh(layer->server, false);
    }
}

static void handle_new_popup(struct wl_listener *listener, void *data)
{
    struct vela_layer_surface *layer = wl_container_of(listener, layer, new_popup);
    vela_popup_create(data, layer->tree, &layer->owner);
}

static void handle_destroy(struct wl_listener *listener, void *data)
{
    struct vela_layer_surface *layer = wl_container_of(listener, layer, destroy);
    vela_discovery_remove(&layer->server->discovery, &layer->discovery);
    wl_list_remove(&layer->link);
    vela_focus_forget_layer(layer->server, layer);
    struct vela_output *output = vela_layer_surface_output(layer);
    if (output) {
        vela_output_arrange_layers(output); // frees the space it took
    }
    wl_list_remove(&layer->map.link);
    wl_list_remove(&layer->unmap.link);
    wl_list_remove(&layer->commit.link);
    wl_list_remove(&layer->destroy.link);
    wl_list_remove(&layer->new_popup.link);
    vela_node_destroy(&layer->surface_node->node);
    vela_node_destroy(&layer->tree->node);
    free(layer);
}

static void identify_shell(struct vela_layer_surface *layer)
{
    struct wl_client *client = wl_resource_get_client(layer->wlr->surface->resource);
    layer->shell = vela_capture_watch_is_shell(layer->server->capture_watch, client);
}

void vela_layers_identify_shell(struct vela_server *server)
{
    struct vela_layer_surface *layer;
    wl_list_for_each(layer, &server->layer_surfaces, link)
    {
        identify_shell(layer);
    }
}

static void handle_new_surface(struct wl_listener *listener, void *data)
{
    struct vela_server *server = wl_container_of(listener, server, new_layer_surface);
    struct wlr_layer_surface_v1 *wlr = data;
    const char *requested = wlr->output ? wlr->output->name : "";
    // If the client didn't choose an output, the one under the cursor.
    if (!wlr->output) {
        struct vela_output *output = vela_output_under_cursor(server);
        if (!output) {
            wlr_layer_surface_v1_destroy(wlr);
            return;
        }
        wlr->output = output->wlr;
    }
    struct vela_layer_surface *layer = VELA_NEW(struct vela_layer_surface);
    layer->owner.kind = VELA_OWNER_LAYER;
    layer->server = server;
    layer->wlr = wlr;
    if (server->input && vela_touch_has_touchscreen(server->input->touch)) {
        identify_shell(layer);
    }
    vela_discovery_add(&server->discovery, &layer->discovery, wlr->surface->resource, wlr->namespace, requested);
    layer->layer = wlr->pending.layer;
    layer->tree = vela_tree_create(layer_tree(server, wlr->pending.layer));
    layer->surface_node = vela_surface_node_create(layer->tree, wlr->surface);
    layer->tree->node.data = &layer->owner;

    vela_listen(&wlr->surface->events.map, &layer->map, handle_map);
    vela_listen(&wlr->surface->events.unmap, &layer->unmap, handle_unmap);
    vela_listen(&wlr->surface->events.commit, &layer->commit, handle_commit);
    vela_listen(&wlr->events.destroy, &layer->destroy, handle_destroy);
    vela_listen(&wlr->events.new_popup, &layer->new_popup, handle_new_popup);
    wl_list_insert(server->layer_surfaces.prev, &layer->link);
}

void vela_layers_init(struct vela_server *server)
{
    wl_list_init(&server->layer_surfaces);
    server->layer_shell = VELA_MUST(wlr_layer_shell_v1_create(server->display, 4));
    vela_listen(&server->layer_shell->events.new_surface, &server->new_layer_surface, handle_new_surface);
}

// ------------------------------------------------------------------ layout --

static int clamp_i32(int64_t value)
{
    if (value < INT_MIN) {
        return INT_MIN;
    }
    if (value > INT_MAX) {
        return INT_MAX;
    }
    return (int)value;
}

// The space an "exclusive" surface (the taskbar) takes from the usable area.
static void apply_exclusive_zone(const struct wlr_layer_surface_v1_state *state, enum wlr_edges edge,
    struct wlr_box *usable)
{
    int64_t x = usable->x;
    int64_t y = usable->y;
    int64_t w = usable->width;
    int64_t h = usable->height;
    int64_t zone = state->exclusive_zone;
    switch (edge) {
    case WLR_EDGE_NONE:
        return;
    case WLR_EDGE_TOP: {
        int64_t take = zone + (int64_t)state->margin.top;
        y += take;
        h -= take;
        break;
    }
    case WLR_EDGE_BOTTOM: h -= zone + (int64_t)state->margin.bottom; break;
    case WLR_EDGE_LEFT: {
        int64_t take = zone + (int64_t)state->margin.left;
        x += take;
        w -= take;
        break;
    }
    case WLR_EDGE_RIGHT: w -= zone + (int64_t)state->margin.right; break;
    }
    usable->x = clamp_i32(x);
    usable->y = clamp_i32(y);
    usable->width = clamp_i32(w < 0 ? 0 : w);
    usable->height = clamp_i32(h < 0 ? 0 : h);
}

// Like wlroots' wlr_scene_layer_surface_v1_configure: size and position from
// anchors and margins, inside the usable area (or the whole output if the
// surface asks for it with exclusive_zone = -1).
static void configure(struct vela_layer_surface *layer, const struct wlr_box *full, struct wlr_box *usable)
{
    struct wlr_layer_surface_v1 *wlr = layer->wlr;
    const struct wlr_layer_surface_v1_state *state = &wlr->current;
    const struct wlr_box bounds = state->exclusive_zone == -1 ? *full : *usable;
    uint32_t anchor = state->anchor;
    bool left = anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT;
    bool right = anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT;
    bool top = anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP;
    bool bottom = anchor & ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM;

    int64_t bx = 0;
    int64_t by = 0;
    int64_t bw = state->desired_width > (uint32_t)INT_MAX ? INT_MAX : (int64_t)state->desired_width;
    int64_t bh = state->desired_height > (uint32_t)INT_MAX ? INT_MAX : (int64_t)state->desired_height;
    int64_t ml = state->margin.left;
    int64_t mr = state->margin.right;
    int64_t mt = state->margin.top;
    int64_t mb = state->margin.bottom;

    if (bw == 0) {
        bx = (int64_t)bounds.x + ml;
        bw = (int64_t)bounds.width - (ml + mr);
    } else if (left && right) {
        bx = (int64_t)bounds.x + bounds.width / 2 - bw / 2;
    } else if (left) {
        bx = (int64_t)bounds.x + ml;
    } else if (right) {
        bx = (int64_t)bounds.x + bounds.width - bw - mr;
    } else {
        bx = (int64_t)bounds.x + bounds.width / 2 - bw / 2;
    }
    if (bh == 0) {
        by = (int64_t)bounds.y + mt;
        bh = (int64_t)bounds.height - (mt + mb);
    } else if (top && bottom) {
        by = (int64_t)bounds.y + bounds.height / 2 - bh / 2;
    } else if (top) {
        by = (int64_t)bounds.y + mt;
    } else if (bottom) {
        by = (int64_t)bounds.y + bounds.height - bh - mb;
    } else {
        by = (int64_t)bounds.y + bounds.height / 2 - bh / 2;
    }

    int64_t cfg_w = bw < 0 ? 0 : (bw > INT_MAX ? INT_MAX : bw);
    int64_t cfg_h = bh < 0 ? 0 : (bh > INT_MAX ? INT_MAX : bh);
    vela_node_set_position(&layer->tree->node, clamp_i32(bx), clamp_i32(by));
    wlr_layer_surface_v1_configure(wlr, (uint32_t)cfg_w, (uint32_t)cfg_h);
    if (wlr->surface->mapped && state->exclusive_zone > 0) {
        apply_exclusive_zone(state, wlr_layer_surface_v1_get_exclusive_edge(wlr), usable);
    }
}

void vela_layers_configure(struct vela_server *server, struct vela_output *output, const struct wlr_box *full,
    struct wlr_box *usable)
{
    const uint32_t order[] = {
        ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
        ZWLR_LAYER_SHELL_V1_LAYER_TOP,
        ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM,
        ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND,
    };
    for (int exclusive = 1; exclusive >= 0; --exclusive) {
        for (size_t i = 0; i < sizeof(order) / sizeof(order[0]); ++i) {
            struct vela_layer_surface *layer;
            wl_list_for_each (layer, &server->layer_surfaces, link) {
                if (layer->wlr->output != output->wlr || layer->layer != order[i] || !layer->wlr->initialized
                    || layer->held_initial) {
                    continue;
                }
                if ((layer->wlr->current.exclusive_zone > 0) != (bool)exclusive) {
                    continue;
                }
                configure(layer, full, usable);
            }
        }
    }
}

void vela_layers_close_output(struct vela_server *server, struct vela_output *output)
{
    struct vela_layer_surface *layer, *next;
    wl_list_for_each_safe (layer, next, &server->layer_surfaces, link) {
        if (layer->wlr->output == output->wlr) {
            vela_focus_modal_hold(server, layer);
            layer->wlr->output = NULL;
            wlr_layer_surface_v1_destroy(layer->wlr);
        }
    }
}
