// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "discovery.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "vela-surface-discovery-v1-protocol.h"

#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

struct watch {
    struct wl_list link;
    struct wl_list peers; // circular list, one node per watch with this key
    struct vela_discovery *discovery;
    struct wl_resource *resource;
    char *scope;
    char *output;
    struct vela_discovery_role *current;
};

static bool same_key(const struct watch *a, const struct watch *b)
{
    if (wl_resource_get_client(a->resource) != wl_resource_get_client(b->resource)) {
        return false;
    }
    if (!a->scope || !b->scope) {
        return !a->scope && !b->scope;
    }
    return strcmp(a->scope, b->scope) == 0 && strcmp(a->output, b->output) == 0;
}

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
    // A watch can predate the role it is meant to find. With a second
    // owner even the sole matching role cannot be assigned safely.
    if (!wl_list_empty(&watch->peers)) {
        if (force || watch->current) {
            watch->current = NULL;
            vela_surface_watch_v1_send_surface(watch->resource, NULL);
        }
        return;
    }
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
    if (!wl_list_empty(&watch->peers)) {
        struct watch *other = wl_container_of(watch->peers.next, other, peers);
        wl_list_remove(&watch->peers);
        if (wl_list_empty(&other->peers)) {
            publish(other, false);
        }
    }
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
    wl_list_init(&watch->peers);
    struct watch *other;
    wl_list_for_each(other, &watch->discovery->watches, link)
    {
        if (same_key(other, watch)) {
            wl_list_insert(&other->peers, &watch->peers);
            publish(other, false);
            break;
        }
    }
    wl_list_insert(&watch->discovery->watches, &watch->link);
    publish(watch, true);
}

static void watch_toplevel(struct wl_client *client, struct wl_resource *manager, uint32_t id)
{
    watch_role(client, manager, id, NULL, NULL);
}

static void clear_hover(struct wl_listener *listener, void *data)
{
    struct vela_discovery *discovery = wl_container_of(listener, discovery, hover_destroy);
    vela_unlisten(listener);
    discovery->hover_client = NULL;
}

void vela_discovery_hover(struct vela_discovery *discovery, struct wl_client *client)
{
    struct wl_client *previous = discovery->hover_client;
    if (client == previous) {
        return;
    }
    vela_unlisten(&discovery->hover_destroy);
    discovery->hover_client = client;
    if (client) {
        wl_client_add_destroy_listener(client, &discovery->hover_destroy);
    }
    struct wl_resource *manager;
    wl_resource_for_each(manager, &discovery->hover_managers)
    {
        struct wl_client *owner = wl_resource_get_client(manager);
        if (owner == client || owner == previous) {
            vela_surface_discovery_v1_send_pointer_hover(manager, owner == client);
        }
    }
}

static void remove_manager(struct wl_resource *resource)
{
    wl_list_remove(wl_resource_get_link(resource));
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
    if (version >= VELA_SURFACE_DISCOVERY_V1_POINTER_HOVER_SINCE_VERSION) {
        struct vela_discovery *discovery = data;
        wl_resource_set_implementation(resource, &impl, data, remove_manager);
        wl_list_insert(&discovery->hover_managers, wl_resource_get_link(resource));
        vela_surface_discovery_v1_send_pointer_hover(resource, client == discovery->hover_client);
    } else {
        wl_resource_set_implementation(resource, &impl, data, NULL);
    }
}

void vela_discovery_init(struct vela_discovery *discovery, struct wl_display *display)
{
    wl_list_init(&discovery->roles);
    wl_list_init(&discovery->watches);
    wl_list_init(&discovery->hover_managers);
    wl_list_init(&discovery->hover_destroy.link);
    discovery->hover_destroy.notify = clear_hover;
    discovery->hover_client = NULL;
    VELA_MUST(wl_global_create(display, &vela_surface_discovery_v1_interface, 2, discovery, bind_discovery));
}
