// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Real proxies on two private sockets. Simulate only the role hooks.
#undef NDEBUG
#include "discovery.h"
#include "vela-surface-discovery-v1-client-protocol.h"

#include <assert.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <wayland-client.h>
#include <wlr/types/wlr_compositor.h>

static struct wl_display *server;
static struct vela_discovery discovery;

struct client {
    struct wl_client *peer;
    struct wl_display *display;
    struct wl_compositor *compositor;
    struct vela_surface_discovery_v1 *manager;
    uint32_t version;
    int hover_events;
    bool hover;
};

struct result {
    int count;
    struct wl_surface *surface;
};

static void found(void *data, struct vela_surface_watch_v1 *watch, struct wl_surface *surface)
{
    struct result *result = data;
    result->surface = surface;
    ++result->count;
}

static const struct vela_surface_watch_v1_listener listener = { found };

static void pointer_hover(void *data, struct vela_surface_discovery_v1 *manager, uint32_t allowed)
{
    struct client *client = data;
    assert(allowed <= 1 && client->version >= 2);
    ++client->hover_events;
    client->hover = allowed;
}

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
    struct client *client = data;
    if (!strcmp(interface, wl_compositor_interface.name)) {
        client->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 1);
    } else if (!strcmp(interface, vela_surface_discovery_v1_interface.name)) {
        static const struct vela_surface_discovery_v1_listener events = { .pointer_hover = pointer_hover };
        assert(version >= client->version);
        client->manager = wl_registry_bind(registry, name, &vela_surface_discovery_v1_interface, client->version);
        vela_surface_discovery_v1_add_listener(client->manager, &events, client);
    }
}

static void pump(struct client *client)
{
    assert(wl_display_flush(client->display) >= 0);
    assert(wl_event_loop_dispatch(wl_display_get_event_loop(server), 0) >= 0);
    wl_display_flush_clients(server);
    struct pollfd fd = { wl_display_get_fd(client->display), POLLIN, 0 };
    if (poll(&fd, 1, 0) > 0) {
        assert(wl_display_dispatch(client->display) >= 0);
    }
}

static void connect_client(struct client *client)
{
    int fds[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
    client->peer = wl_client_create(server, fds[0]);
    client->display = wl_display_connect_to_fd(fds[1]);
    assert(client->peer && client->display);
    struct wl_registry *registry = wl_display_get_registry(client->display);
    static const struct wl_registry_listener globals = { .global = global };
    wl_registry_add_listener(registry, &globals, client);
    pump(client);
    assert(client->manager && client->compositor);
    wl_registry_destroy(registry);
}

static struct wl_resource *resource(struct client *client, struct wl_surface *surface)
{
    return wl_client_get_object(client->peer, wl_proxy_get_id((struct wl_proxy *)surface));
}

static void disconnect_client(struct client *client)
{
    if (client->manager) vela_surface_discovery_v1_destroy(client->manager);
    wl_compositor_destroy(client->compositor);
    wl_display_disconnect(client->display);
}

int main(void)
{
    server = wl_display_create();
    assert(wlr_compositor_create(server, 6, NULL));
    vela_discovery_init(&discovery, server);
    struct client a = { .version = 2 }, b = { .version = 2 }, legacy = { .version = 1 };
    connect_client(&a);
    // Focus can precede the bind. Each client learns only its own state.
    vela_discovery_hover(&discovery, a.peer);
    connect_client(&b);
    connect_client(&legacy);
    pump(&a);
    pump(&b);
    pump(&legacy);
    assert(a.hover && a.hover_events == 1 && !b.hover && b.hover_events == 1);
    vela_discovery_hover(&discovery, a.peer);
    vela_discovery_hover(&discovery, b.peer);
    pump(&a);
    pump(&b);
    assert(!a.hover && a.hover_events == 2 && b.hover && b.hover_events == 2);
    vela_discovery_hover(&discovery, NULL);
    vela_discovery_hover(&discovery, legacy.peer);
    pump(&a);
    pump(&b);
    pump(&legacy);
    assert(a.hover_events == 2 && !b.hover && b.hover_events == 3 && !legacy.hover_events);
    disconnect_client(&legacy);
    assert(wl_event_loop_dispatch(wl_display_get_event_loop(server), 0) >= 0);
    assert(!discovery.hover_client);
    struct wl_surface *first = wl_compositor_create_surface(a.compositor);
    struct wl_surface *second = wl_compositor_create_surface(a.compositor);
    struct wl_surface *foreign = wl_compositor_create_surface(b.compositor);
    struct result result = { 0 };
    struct vela_surface_watch_v1 *watch = vela_surface_discovery_v1_watch_layer(a.manager, "panel", "A");
    vela_surface_watch_v1_add_listener(watch, &listener, &result);
    pump(&a);
    pump(&b);
    assert(result.count == 1 && !result.surface);

    struct vela_discovery_role one, two, other;
    vela_discovery_add(&discovery, &other, resource(&b, foreign), "panel", "A");
    vela_discovery_add(&discovery, &two, resource(&a, second), "panel", "");
    pump(&a);
    assert(result.count == 1);
    vela_discovery_add(&discovery, &one, resource(&a, first), "panel", "A");
    pump(&a);
    assert(result.count == 2 && result.surface == first);
    vela_surface_watch_v1_refresh(watch);
    pump(&a);
    assert(result.count == 3 && result.surface == first);

    // Revoke and reassign a role on the same live surface.
    vela_discovery_remove(&discovery, &one);
    pump(&a);
    assert(result.count == 4 && !result.surface);
    vela_discovery_add(&discovery, &one, resource(&a, first), "panel", "A");
    pump(&a);
    assert(result.count == 5 && result.surface == first);

    // An event for the old watch is already in transit at hide time.
    vela_discovery_remove(&discovery, &one);
    wl_display_flush_clients(server);
    vela_surface_watch_v1_destroy(watch);
    watch = vela_surface_discovery_v1_watch_layer(a.manager, "panel", "");
    vela_surface_watch_v1_add_listener(watch, &listener, &result);
    pump(&a);
    assert(result.count == 6 && result.surface == second);
    vela_surface_watch_v1_destroy(watch);
    vela_discovery_remove(&discovery, &two);
    vela_discovery_remove(&discovery, &other);

    // A second watch can arrive before its window has a role. Never
    // grant both watches the one surface, even on a forced refresh.
    struct result early = { 0 }, later = { 0 }, layer = { 0 };
    vela_discovery_add(&discovery, &one, resource(&a, first), NULL, NULL);
    struct vela_surface_watch_v1 *wa = vela_surface_discovery_v1_watch_toplevel(a.manager);
    vela_surface_watch_v1_add_listener(wa, &listener, &early);
    pump(&a);
    assert(early.count == 1 && early.surface == first);
    struct vela_surface_watch_v1 *wb = vela_surface_discovery_v1_watch_toplevel(a.manager);
    vela_surface_watch_v1_add_listener(wb, &listener, &later);
    pump(&a);
    assert(early.count == 2 && !early.surface && later.count == 1 && !later.surface);
    vela_surface_watch_v1_refresh(wb);
    pump(&a);
    assert(later.count == 2 && !later.surface);
    vela_discovery_add(&discovery, &two, resource(&a, second), "panel", "");
    struct vela_surface_watch_v1 *wl = vela_surface_discovery_v1_watch_layer(a.manager, "panel", "");
    vela_surface_watch_v1_add_listener(wl, &listener, &layer);
    pump(&a);
    assert(layer.surface == second);
    vela_surface_watch_v1_destroy(wb);
    pump(&a);
    assert(early.count == 3 && early.surface == first && layer.count == 1);
    vela_surface_watch_v1_destroy(wl);
    vela_discovery_remove(&discovery, &two);
    vela_discovery_add(&discovery, &two, resource(&a, second), NULL, NULL);
    pump(&a);
    assert(early.count == 4 && !early.surface);
    wb = vela_surface_discovery_v1_watch_toplevel(a.manager);
    vela_surface_watch_v1_add_listener(wb, &listener, &later);
    pump(&a);
    assert(later.count == 3 && !later.surface);
    vela_discovery_remove(&discovery, &one);
    pump(&a);
    assert(!early.surface && !later.surface);
    vela_surface_watch_v1_destroy(wa);
    pump(&a);
    assert(later.count == 4 && later.surface == second);
    vela_surface_watch_v1_destroy(wb);
    vela_discovery_remove(&discovery, &two);
    pump(&a);

    // Late subscription, ambiguity, recovery and a deleted proxy.
    vela_discovery_add(&discovery, &one, resource(&a, first), NULL, NULL);
    watch = vela_surface_discovery_v1_watch_toplevel(a.manager);
    vela_surface_watch_v1_add_listener(watch, &listener, &result);
    pump(&a);
    assert(result.count == 7 && result.surface == first);
    vela_discovery_add(&discovery, &two, resource(&a, second), NULL, NULL);
    pump(&a);
    assert(result.count == 8 && !result.surface);
    vela_discovery_remove(&discovery, &two);
    pump(&a);
    assert(result.count == 9 && result.surface == first);
    vela_surface_watch_v1_refresh(watch);
    assert(wl_display_flush(a.display) >= 0);
    assert(wl_event_loop_dispatch(wl_display_get_event_loop(server), 0) >= 0);
    wl_display_flush_clients(server);
    vela_discovery_remove(&discovery, &one);
    wl_surface_destroy(first);
    pump(&a);
    assert(result.count == 11 && !result.surface);

    wl_surface_destroy(second);
    wl_surface_destroy(foreign);
    // Disconnect without a destructor request for the watch.
    wl_proxy_destroy((struct wl_proxy *)watch);
    vela_discovery_hover(&discovery, a.peer);
    pump(&a);
    assert(a.hover && a.hover_events == 3);
    vela_surface_discovery_v1_destroy(b.manager);
    b.manager = NULL;
    pump(&b);
    assert(wl_list_length(&discovery.hover_managers) == 1);
    disconnect_client(&a);
    disconnect_client(&b);
    wl_display_destroy_clients(server);
    assert(wl_list_empty(&discovery.watches) && wl_list_empty(&discovery.roles));
    assert(wl_list_empty(&discovery.hover_managers) && !discovery.hover_client);
    wl_display_destroy(server);
    return 0;
}
