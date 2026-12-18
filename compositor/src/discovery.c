// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "discovery.h"

#include "alloc/alloc.h"
#include "vela-surface-discovery-v1-protocol.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

struct watch {
    struct wl_list link;
    struct vela_discovery *discovery;
    struct wl_resource *resource;
    char *scope;
    char *output;
    struct vela_discovery_role *current;
};

static bool matches(const struct watch *watch, const struct vela_discovery_role *role)
{
    if (wl_resource_get_client(watch->resource) != wl_resource_get_client(role->surface)) {
        return false;
    }
    if (!watch->scope || !role->scope) {
        return !watch->scope && !role->scope;
    }
    return strcmp(watch->scope, role->scope) == 0 && strcmp(watch->output, role->output) == 0;
}

static void publish(struct watch *watch, bool force)
{
    struct vela_discovery_role *role, *unique = NULL;
    wl_list_for_each(role, &watch->discovery->roles, link)
    {
        if (matches(watch, role)) {
            if (unique) {
                unique = NULL;
                break;
            }
            unique = role;
        }
    }
    if (force || unique != watch->current) {
        watch->current = unique;
        vela_surface_watch_v1_send_surface(watch->resource, unique ? unique->surface : NULL);
    }
}

static void changed(struct vela_discovery *discovery, struct vela_discovery_role *role)
{
    struct watch *watch;
    wl_list_for_each(watch, &discovery->watches, link)
    {
        if (matches(watch, role)) {
            publish(watch, false);
        }
    }
}

void vela_discovery_add(struct vela_discovery *discovery, struct vela_discovery_role *role, struct wl_resource *surface,
    const char *scope, const char *output)
{
    role->surface = surface;
    role->scope = scope;
    role->output = output ? vela_strdup(output) : NULL;
    wl_list_insert(&discovery->roles, &role->link);
    changed(discovery, role);
}

void vela_discovery_remove(struct vela_discovery *discovery, struct vela_discovery_role *role)
{
    wl_list_remove(&role->link);
    changed(discovery, role);
    free(role->output);
}

static void destroy(struct wl_client *client, struct wl_resource *resource)
{
    wl_resource_destroy(resource);
}

static void destroy_watch(struct wl_resource *resource)
{
    struct watch *watch = wl_resource_get_user_data(resource);
    wl_list_remove(&watch->link);
    free(watch->scope);
    free(watch->output);
    free(watch);
}

static void refresh(struct wl_client *client, struct wl_resource *resource)
{
    publish(wl_resource_get_user_data(resource), true);
}

static void watch_role(
    struct wl_client *client, struct wl_resource *manager, uint32_t id, const char *scope, const char *output)
{
    static const struct vela_surface_watch_v1_interface impl = {
        .refresh = refresh,
        .destroy = destroy,
    };
    struct watch *watch = VELA_NEW(struct watch);
    watch->discovery = wl_resource_get_user_data(manager);
    watch->resource = VELA_MUST(wl_resource_create(client, &vela_surface_watch_v1_interface, 1, id));
    watch->scope = scope ? vela_strdup(scope) : NULL;
    watch->output = output ? vela_strdup(output) : NULL;
    wl_resource_set_implementation(watch->resource, &impl, watch, destroy_watch);
    wl_list_insert(&watch->discovery->watches, &watch->link);
    publish(watch, true);
}

static void watch_toplevel(struct wl_client *client, struct wl_resource *manager, uint32_t id)
{
    watch_role(client, manager, id, NULL, NULL);
}

static void bind_discovery(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    static const struct vela_surface_discovery_v1_interface impl = {
        .watch_layer = watch_role,
        .watch_toplevel = watch_toplevel,
        .destroy = destroy,
    };
    struct wl_resource *resource =
        VELA_MUST(wl_resource_create(client, &vela_surface_discovery_v1_interface, version, id));
    wl_resource_set_implementation(resource, &impl, data, NULL);
}

void vela_discovery_init(struct vela_discovery *discovery, struct wl_display *display)
{
    wl_list_init(&discovery->roles);
    wl_list_init(&discovery->watches);
    VELA_MUST(wl_global_create(display, &vela_surface_discovery_v1_interface, 1, discovery, bind_discovery));
}
