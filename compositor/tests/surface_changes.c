// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// An uninstalled compositor for the Qt surface tests. The parent passes
// a private pipe, never a desktop command. Change Wayland capabilities
// while clients stay connected, or make just one layer key ambiguous.
#include "discovery.h"
#include "ext-background-effect-v1-protocol.h"
#include "vela-surface-discovery-v1-protocol.h"

#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wayland-server-protocol.h>
#include <wlr/types/wlr_seat.h>

struct wl_global *__real_wl_global_create(struct wl_display *display, const struct wl_interface *interface, int version,
    void *data, wl_global_bind_func_t bind);

struct factory {
    struct wl_global *global;
    const struct wl_interface *interface;
    int version;
    void *data;
    wl_global_bind_func_t bind;
};

// Removing the seat from the registry retires the client's input
// objects. Keep the compositor's seat alive for its remaining clients.
struct wlr_seat *__real_wlr_seat_create(struct wl_display *display, const char *name);
static struct wlr_seat *seat;
struct wlr_seat *__wrap_wlr_seat_create(struct wl_display *display, const char *name)
{
    seat = __real_wlr_seat_create(display, name);
    return seat;
}

static struct factory effects, discovery;
static struct wl_event_source *commands;
static struct wl_listener destroyed;
static struct vela_discovery_role duplicate;

static void set_visible(struct wl_display *display, struct factory *factory, bool visible)
{
    if (visible && !factory->global) {
        factory->global =
            __real_wl_global_create(display, factory->interface, factory->version, factory->data, factory->bind);
        if (!factory->global) abort();
    } else if (!visible && factory->global) {
        wl_global_destroy(factory->global);
        factory->global = NULL;
    }
}

static enum wl_iterator_result send_capability(struct wl_resource *resource, void *data)
{
    if (strcmp(wl_resource_get_class(resource), ext_background_effect_manager_v1_interface.name) == 0) {
        ext_background_effect_manager_v1_send_capabilities(resource, *(uint32_t *)data);
    }
    return WL_ITERATOR_CONTINUE;
}

// Simulate an unplug at the protocol boundary. Removing the real
// wlroots global would leave wlr_seat_destroy with a retired global.
static enum wl_iterator_result retire_seat(struct wl_resource *resource, void *data)
{
    (void)data;
    if (strcmp(wl_resource_get_class(resource), wl_registry_interface.name) == 0) {
        uint32_t name = wl_global_get_name(seat->global, wl_resource_get_client(resource));
        if (name) {
            wl_registry_send_global_remove(resource, name);
        }
    }
    return WL_ITERATOR_CONTINUE;
}

static void restore(struct wl_listener *listener, void *data)
{
    (void)listener;
    (void)data;
    if (duplicate.surface) {
        wl_list_remove(&destroyed.link);
        vela_discovery_remove(discovery.data, &duplicate);
        duplicate.surface = NULL;
    }
}

static void obscure(const char *scope, const char *output)
{
    struct vela_discovery *manager = discovery.data;
    struct vela_discovery_role *role;
    restore(NULL, NULL);
    wl_list_for_each(role, &manager->roles, link)
    {
        if (role->scope && strcmp(role->scope, scope) == 0
            && (!output || (role->output && strcmp(role->output, output) == 0))) {
            destroyed.notify = restore;
            wl_resource_add_destroy_listener(role->surface, &destroyed);
            vela_discovery_add(manager, &duplicate, role->surface, scope, role->output);
            return;
        }
    }
    fprintf(stderr, "No test layer matched %s\n", scope);
}

static int command(int fd, uint32_t mask, void *data)
{
    struct wl_display *display = data;
    char c;
    if (!(mask & WL_EVENT_READABLE) || read(fd, &c, 1) != 1) {
        wl_event_source_remove(commands);
        close(fd);
        return 0;
    }
    switch (c) {
    case 'b':
    case 'B': {
        uint32_t flags = c == 'B' ? EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR : 0;
        struct wl_client *client;
        wl_client_for_each(client, wl_display_get_client_list(display))
        {
            wl_client_for_each_resource(client, send_capability, &flags);
        }
        break;
    }
    case 'm':
    case 'M': set_visible(display, &effects, c == 'M'); break;
    case 'd':
    case 'D': set_visible(display, &discovery, c == 'D'); break;
    case 's': {
        struct wl_client *client;
        wl_client_for_each(client, wl_display_get_client_list(display))
        {
            wl_client_for_each_resource(client, retire_seat, NULL);
        }
        break;
    }
    case 't': obscure("vela-taskbar", "HEADLESS-1"); break;
    case 'n': obscure("vela-notifications", NULL); break;
    case 'r': restore(NULL, NULL); break;
    default: abort();
    }
    return 0;
}

struct wl_global *__wrap_wl_global_create(struct wl_display *display, const struct wl_interface *interface, int version,
    void *data, wl_global_bind_func_t bind)
{
    struct wl_global *global = __real_wl_global_create(display, interface, version, data, bind);
    if (interface == &ext_background_effect_manager_v1_interface) {
        effects = (struct factory) { global, interface, version, data, bind };
    } else if (interface == &vela_surface_discovery_v1_interface) {
        discovery = (struct factory) { global, interface, version, data, bind };
        const char *text = getenv("VELA_TEST_SURFACE_FD");
        const int fd = text ? atoi(text) : -1;
        if (fd < 3) abort();
        commands = wl_event_loop_add_fd(wl_display_get_event_loop(display), fd, WL_EVENT_READABLE, command, display);
        if (!commands) abort();
    }
    return global;
}
