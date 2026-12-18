// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_DISCOVERY_H
#define VELA_DISCOVERY_H

#include <wayland-server-core.h>

struct vela_discovery {
    struct wl_list roles;
    struct wl_list watches;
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
void vela_discovery_add(struct vela_discovery *discovery, struct vela_discovery_role *role, struct wl_resource *surface,
    const char *scope, const char *output);
void vela_discovery_remove(struct vela_discovery *discovery, struct vela_discovery_role *role);

#endif
