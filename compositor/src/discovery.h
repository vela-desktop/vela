// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_DISCOVERY_H
#define VELA_DISCOVERY_H

#include <wayland-server-core.h>

struct vela_discovery {
    struct wl_list roles;
    struct wl_list watches;
    struct wl_list hover_managers;
    struct wl_client *hover_client;
    struct wl_listener hover_destroy;
};

// Embedded in the role owner. Unmapped roles count too, including the
// interval between role creation and initial configure.
struct vela_discovery_role {
    struct wl_list link;
    struct wl_resource *surface;
    const char *scope; // borrowed from the layer, NULL for an xdg_toplevel
    char *output;
};

void vela_discovery_init(struct vela_discovery *discovery, struct wl_display *display);
// The pointer focus owner, or NULL if the cursor is hidden or over no client.
void vela_discovery_hover(struct vela_discovery *discovery, struct wl_client *client);
void vela_discovery_add(struct vela_discovery *discovery, struct vela_discovery_role *role, struct wl_resource *surface,
    const char *scope, const char *output);
void vela_discovery_remove(struct vela_discovery *discovery, struct vela_discovery_role *role);

#endif
