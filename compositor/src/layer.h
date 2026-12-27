// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_LAYER_H
#define VELA_LAYER_H

// Shell pieces (wlr-layer-shell): taskbar, Start menu, wallpaper,
// notifications. Each sits in the scene layer it asks for, the last shown in
// front (docs/visual-coherence.md §6.14). A fullscreen window covers the "top" layer
// until one of its panels takes the keyboard, such as the Start menu, which
// opens above a game too, like on Windows (vela_fullscreen_restack).

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>

#include "view.h"

struct vela_output;
struct vela_server;
struct vela_surface_node;
struct vela_tree;
struct wlr_layer_surface_v1;

struct vela_layer_surface {
    struct vela_owner owner; // first field: the tree's vela_node.data
    struct vela_discovery_role discovery;
    struct wl_list link; // vela_server.layer_surfaces
    struct vela_server *server;
    struct wlr_layer_surface_v1 *wlr;
    struct vela_tree *tree;
    struct vela_surface_node *surface_node;
    uint32_t layer; // zwlr_layer_shell_v1_layer: the layer the tree is in
    bool mapped;
    bool shell; // process identity for native gestures, independent of namespace
    // Mapped by its initial commit: a commit the client made for an earlier
    // role, held back and applied after this one was created. Not configured
    // until the client's queued commits are applied (layer.c).
    bool held_initial;

    struct wl_listener map;
    struct wl_listener unmap;
    struct wl_listener commit;
    struct wl_listener destroy;
    struct wl_listener new_popup;
};

// The protocol and the server's list of surfaces.
void vela_layers_init(struct vela_server *server);
// A touchscreen or the test shell appeared after these layers.
void vela_layers_identify_shell(struct vela_server *server);

struct vela_output *vela_layer_surface_output(const struct vela_layer_surface *layer);
bool vela_layer_surface_wants_keyboard(const struct vela_layer_surface *layer);

// Lays out an output's surfaces by anchors and margins (first those reserving
// space, then the others, top to bottom: sway's order) and takes the reserved
// space out of `usable`.
void vela_layers_configure(struct vela_server *server, struct vela_output *output, const struct wlr_box *full,
    struct wlr_box *usable);

// The output goes away: its surfaces are closed.
void vela_layers_close_output(struct vela_server *server, struct vela_output *output);

#endif
