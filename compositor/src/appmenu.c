// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "appmenu.h"

#include "alloc/alloc.h"
#include "buffer.h"
#include "command.h"
#include "decoration.h"
#include "focus.h"
#include "listen.h"
#include "output.h"
#include "shell.h"
#include "server.h"
#include "shortcuts/shortcuts.h"
#include "util.h"
#include "view.h"

#include "kde-appmenu-protocol.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <wlr/config.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/addon.h>
#include <wlr/util/log.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif

// Registrations waiting for their window, or held by one. Anything in the
// session can register: the oldest without a window goes first.
#define MAX_REGISTRATIONS 256

// Windows of one app matched together by their order: more don't come at once.
#define MAX_AT_ONCE 16

// An app creates a window and registers its menu bar together. On the way here a
// busy start can part them, and the process's number takes a while to come.
#define TOGETHER_MS 10000
#define SLOW_ANSWER_MS 1000

// An org_kde_kwin_appmenu object: where a surface's menu is.
struct export
{
    struct wl_list link; // vela_app_menus.exports, newest first
    struct vela_server *server;
    struct wlr_surface *surface; // NULL once destroyed
    struct wl_listener surface_destroy;
    char *service; // NULL until set_address
    char *path;
};

// What an app told the registrar.
struct registration {
    struct wl_list link; // vela_app_menus.registrations, oldest first
    uint32_t window;
    pid_t pid;
    char *service;
    char *path;
    struct vela_view *view; // whose it is, also while that window is hidden
    bool doubt; // as far as can be known: not shown, but no other window's either
    int64_t came_ms;
    // vela_app_menus.clock's.
    uint64_t came;
    uint64_t released; // when the window that had it was destroyed, 0: never
};

// On every surface: vela_app_menus.clock's when it was created, and when it was
// first a window on screen (0: not yet).
struct surface_order {
    struct wlr_addon addon;
    uint64_t created;
    uint64_t mapped;
    int64_t created_ms;
    int64_t mapped_ms;
};

struct vela_app_menus {
    struct vela_server *server;
    struct wl_global *global;
    struct wl_list managers; // wl_resource links: who speaks the protocol
    struct wl_list exports;
    struct wl_list registrations;
    int registration_count;
    bool registrar; // the shell has had the registrar's name in this session
    uint32_t revision; // the last one given: every window's differ
    struct wl_listener new_surface;
    uint64_t clock; // what came before what, of surfaces and registrations
};

static bool same(const char *a, const char *b)
{
    return strcmp(a ? a : "", b ? b : "") == 0;
}

// -------------------------------------------------- which menu a window has --

static struct wlr_xdg_toplevel *parent_of(const struct vela_view *view)
{
    return view->xdg ? view->xdg->parent : NULL;
}

// Whether the client could say which window a menu belongs to.
static bool speaks_protocol(const struct vela_app_menus *menus, const struct wl_client *client)
{
    struct wl_resource *resource;
    wl_resource_for_each(resource, &menus->managers)
    {
        if (wl_resource_get_client(resource) == client) {
            return true;
        }
    }
    struct export *export;
    wl_list_for_each(export, &menus->exports, link)
    {
        if (export->surface && wl_resource_get_client(export->surface->resource) == client) {
            return true;
        }
    }
    return false;
}

static struct export *export_of(const struct vela_app_menus *menus, const struct vela_view *view)
{
    if (!view->xdg) {
        return NULL;
    }
    struct export *export;
    wl_list_for_each(export, &menus->exports, link)
    {
        if (export->surface == view->xdg->base->surface && export->service) {
            return export;
        }
    }
    return NULL;
}

static void surface_order_destroy(struct wlr_addon *addon)
{
    struct surface_order *order = wl_container_of(addon, order, addon);
    wlr_addon_finish(addon);
    free(order);
}

static const struct wlr_addon_interface surface_order_impl = {
    .name = "vela_app_menu_surface_order",
    .destroy = surface_order_destroy,
};

static int64_t now_ms(void)
{
    return vela_now_ns() / 1000000;
}

static void handle_new_surface(struct wl_listener *listener, void *data)
{
    struct vela_app_menus *menus = wl_container_of(listener, menus, new_surface);
    struct wlr_surface *surface = data;
    struct surface_order *order = VELA_NEW(struct surface_order);
    order->created = ++menus->clock;
    order->created_ms = now_ms();
    wlr_addon_init(&order->addon, &surface->addons, menus->server, &surface_order_impl);
}

static struct surface_order *order_of(const struct vela_view *view)
{
    struct wlr_addon *addon =
        view->xdg ? wlr_addon_find(&view->xdg->base->surface->addons, view->server, &surface_order_impl) : NULL;
    struct surface_order *order = NULL;
    return addon ? wl_container_of(addon, order, addon) : NULL;
}

static uint64_t created(const struct vela_view *view)
{
    const struct surface_order *order = order_of(view);
    return order ? order->created : 0;
}

// Qt 5, and Qt 6 without KDE's platform theme before it learned the protocol,
// hide their menu bar as soon as the registrar exists but on Wayland can only
// register it, with a window number that means nothing here. The process is all
// there is to match it to its window, or the menu bar would be nowhere: these
// are the windows it can be of.
static bool matchable(const struct vela_app_menus *menus, const struct vela_view *view, pid_t pid)
{
    return view->xdg && view->mapped && !parent_of(view) && vela_view_pid(view) == pid
        && !speaks_protocol(menus, wl_resource_get_client(view->xdg->resource));
}

// Whether matching can count the registration in: not an X11 window's, nor that of
// one that is hidden, or a dialog now, and still has it.
static bool in_play(const struct registration *registration, pid_t pid)
{
    const struct vela_view *view = registration->view;
    return registration->pid == pid && (!view || (view->xdg && view->mapped && !parent_of(view)));
}

// The window was on screen before the registration came: it may be the menu of
// one that hasn't come yet.
static bool late(const struct registration *registration, const struct vela_view *view)
{
    const struct surface_order *order = order_of(view);
    return !order || order->mapped < registration->came;
}

static bool very_late(const struct registration *registration, const struct vela_view *view)
{
    const struct surface_order *order = order_of(view);
    return late(registration, view) && (!order || registration->came_ms - order->mapped_ms > SLOW_ANSWER_MS);
}

// Whether the registration can be the window's, if another window had it. Qt hides
// a window by destroying it: a newer one is that window again. One that was already
// there has no part in it, unless the two came together and the other window was,
// say, a splash screen.
static bool can_follow(const struct registration *registration, const struct vela_view *view)
{
    const struct surface_order *order = order_of(view);
    return order
        && (order->created > registration->released || llabs(order->created_ms - registration->came_ms) < TOGETHER_MS);
}

static bool has_registration(const struct vela_app_menus *menus, const struct vela_view *view)
{
    const struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (registration->view == view) {
            return true;
        }
    }
    return false;
}

// Qt gives a window its number and its surface together: the registrations
// `picked` go to their windows in that order. Which one's is `registration`?
// `picked`: of those still without a window, or of those with one that never had
// another.
static struct vela_view *in_order(
    const struct vela_app_menus *menus, const struct registration *registration, bool unmatched)
{
    const pid_t pid = registration->pid;
    int lower = 0;
    const struct registration *rival;
    wl_list_for_each(rival, &menus->registrations, link)
    {
        const bool picked = in_play(rival, pid) && (unmatched ? !rival->view : rival->view && !rival->released);
        lower += picked && rival->window < registration->window ? 1 : 0;
    }
    struct vela_view *view;
    wl_list_for_each(view, &menus->server->views, link)
    {
        int before = 0;
        bool picked = false;
        const struct registration *of;
        struct vela_view *other;
        if (unmatched) {
            picked = matchable(menus, view, pid) && !has_registration(menus, view);
            wl_list_for_each(other, &menus->server->views, link)
            {
                before +=
                    matchable(menus, other, pid) && !has_registration(menus, other) && created(other) < created(view)
                    ? 1
                    : 0;
            }
        } else {
            wl_list_for_each(of, &menus->registrations, link)
            {
                if (in_play(of, pid) && of->view && !of->released) {
                    picked = picked || of->view == view;
                    before += created(of->view) < created(view) ? 1 : 0;
                }
            }
        }
        if (picked && before == lower) {
            return view;
        }
    }
    return NULL;
}

// Which menu is which window's, for one process, again at every change
// (docs/renderer.md §9.7). A match stays for as long as its window: what changes is
// whether it's sure enough to show, as choosing Save in the wrong document would be
// worse than no menu.
static void match_process(struct vela_app_menus *menus, pid_t pid)
{
    int windows_left = 0;
    int menus_left = 0;
    int unsure = 0; // matched, but to a window that had long been there
    bool usual = true; // the menus left never had a window, and came before theirs
    bool numbered = true; // no number twice
    struct vela_view *view;
    struct registration *registration;
    struct registration *menu_left = NULL;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (!in_play(registration, pid)) {
            continue;
        }
        if (registration->view && !matchable(menus, registration->view, pid)) {
            registration->view = NULL; // it can speak for itself
        }
        registration->doubt = false;
        const struct registration *twin;
        wl_list_for_each(twin, &menus->registrations, link)
        {
            numbered =
                numbered && (twin == registration || !in_play(twin, pid) || twin->window != registration->window);
        }
        if (registration->view) {
            unsure += very_late(registration, registration->view) ? 1 : 0;
        } else {
            ++menus_left;
            menu_left = registration;
            usual = usual && !registration->released;
        }
    }
    struct vela_view *window_left = NULL;
    wl_list_for_each(view, &menus->server->views, link)
    {
        if (matchable(menus, view, pid) && !has_registration(menus, view)) {
            ++windows_left;
            window_left = view;
        }
    }

    // One left of each, if nothing says that they are of two others.
    if (numbered && windows_left == 1 && menus_left == 1) {
        if ((unsure == 0 || !late(menu_left, window_left)) && can_follow(menu_left, window_left)) {
            menu_left->view = window_left;
            windows_left = 0;
        }
    } else if (numbered && usual && windows_left == menus_left && windows_left > 1 && windows_left <= MAX_AT_ONCE) {
        // Several, all at once: in order.
        bool in_time = true;
        wl_list_for_each(registration, &menus->registrations, link)
        {
            if (in_play(registration, pid) && !registration->view) {
                const struct vela_view *place = in_order(menus, registration, true);
                in_time = in_time && place && !very_late(registration, place);
            }
        }
        // One at a time: the order of those left stays the same without the first.
        for (int i = 0; in_time && i < menus_left; ++i) {
            struct registration *first = NULL;
            wl_list_for_each(registration, &menus->registrations, link)
            {
                if (in_play(registration, pid) && !registration->view
                    && (!first || registration->window < first->window)) {
                    first = registration;
                }
            }
            if (!first) {
                break;
            }
            first->view = in_order(menus, first, true);
        }
        windows_left = in_time ? 0 : windows_left;
    }

    // What isn't sure. Next to a window without a menu, a menu that came when its
    // window had long been on screen: it may be that other one's. And those in the
    // wrong order.
    bool disorder = false;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (in_play(registration, pid) && registration->view) {
            registration->doubt = windows_left > 0 && late(registration, registration->view);
            disorder =
                disorder || (!registration->released && in_order(menus, registration, false) != registration->view);
        }
    }
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (disorder && in_play(registration, pid) && !registration->released) {
            registration->doubt = true;
        }
    }
}

static void match_processes(struct vela_app_menus *menus)
{
    const struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        bool done = registration->pid <= 0;
        const struct registration *earlier;
        wl_list_for_each(earlier, &menus->registrations, link)
        {
            if (done || earlier == registration) {
                break;
            }
            done = earlier->pid == registration->pid;
        }
        if (!done) {
            match_process(menus, registration->pid);
        }
    }
}

static void registration_remove(struct vela_app_menus *menus, struct registration *registration)
{
    wl_list_remove(&registration->link);
    --menus->registration_count;
}

static void registration_free(struct registration *registration)
{
    if (registration) {
        free(registration->service);
        free(registration->path);
        free(registration);
    }
}

// An X11 window's: the newest with its number, which can be used again.
static void match_x11(struct vela_app_menus *menus)
{
#if WLR_HAS_XWAYLAND
    struct vela_view *view;
    wl_list_for_each(view, &menus->server->views, link)
    {
        struct registration *newest = NULL;
        struct registration *registration;
        wl_list_for_each(registration, &menus->registrations, link)
        {
            if (view->x11 && registration->window == view->x11->window_id) {
                if (newest) {
                    newest->view = NULL;
                }
                newest = registration;
                newest->view = view;
                newest->doubt = false;
            }
        }
    }
#endif
}

static const struct registration *registration_of(const struct vela_app_menus *menus, const struct vela_view *view)
{
    const struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (registration->view == view && !registration->doubt && !parent_of(view)) {
            return registration;
        }
    }
    return NULL;
}

static void clear_menu(struct vela_view *view)
{
    struct vela_app_menu *menu = view->app_menu;
    if (menu) {
        free(menu->service);
        free(menu->path);
        free(menu->items);
        free(menu);
        view->app_menu = NULL;
    }
}

// The window's menu as the apps describe it now.
static void update(struct vela_view *view)
{
    const struct vela_app_menus *menus = view->server->app_menus;
    if (!menus || !view->mapped) {
        return;
    }
    const struct export *export = export_of(menus, view);
    const struct registration *registration = export ? NULL : registration_of(menus, view);
    const char *service = export ? export->service : registration ? registration->service : NULL;
    const char *path = export ? export->path : registration ? registration->path : NULL;
    const struct vela_app_menu *now = view->app_menu;
    if (now ? service && same(now->service, service) && same(now->path, path) : !service) {
        return;
    }
    clear_menu(view);
    if (service) {
        struct vela_app_menu *menu = VELA_NEW(struct vela_app_menu);
        menu->service = vela_strdup(service);
        menu->path = vela_strdup(path);
        menu->serial = ++view->server->app_menus->revision;
        menu->open = VELA_APP_MENU_NONE;
        view->app_menu = menu;
    }
    vela_view_refresh_decoration(view);
    vela_commands_notify(view->server, "app-menus");
}

static void update_all(struct vela_server *server)
{
    match_x11(server->app_menus);
    match_processes(server->app_menus);
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        update(view);
    }
}

// A window more or less, or a registration, can settle which menu is another's.
static void changed(struct vela_server *server)
{
    if (server->app_menus && !wl_list_empty(&server->app_menus->registrations)) {
        update_all(server);
    }
}

void vela_app_menu_mapped(struct vela_view *view)
{
    struct vela_app_menus *menus = view->server->app_menus;
    struct surface_order *order = menus && view->xdg ? order_of(view) : NULL;
    if (order && !order->mapped) {
        order->mapped = ++menus->clock;
        order->mapped_ms = now_ms();
    }
    update(view);
    changed(view->server);
}

void vela_app_menu_unmapped(struct vela_view *view)
{
    if (view->app_menu) {
        clear_menu(view);
        vela_view_refresh_decoration(view);
        vela_commands_notify(view->server, "app-menus");
    }
}

void vela_app_menu_withdrawn(struct vela_view *view)
{
    changed(view->server);
}

void vela_app_menu_forget(struct vela_view *view)
{
    clear_menu(view);
    struct vela_app_menus *menus = view->server->app_menus;
    if (!menus) {
        return;
    }
    struct registration *registration;
    struct registration *next;
    wl_list_for_each_safe(registration, next, &menus->registrations, link)
    {
#if WLR_HAS_XWAYLAND
        if (view->x11 && registration->window == view->x11->window_id) {
            // X11 can give the number to another window.
            registration_remove(menus, registration);
            registration_free(registration);
            continue;
        }
#endif
        if (registration->view == view) {
            registration->released = ++menus->clock;
            registration->view = NULL;
        }
    }
    changed(view->server);
}

void vela_app_menu_activated(struct vela_view *view)
{
    if (view->app_menu) {
        vela_commands_notify(view->server, "app-menus");
    }
}

void vela_app_menus_json(struct vela_server *server, struct vela_buffer *json)
{
    const struct vela_app_menus *menus = server->app_menus;
    vela_buffer_append(json, menus->registrar ? "{\"registrar\":true" : "{\"registrar\":false");
    vela_buffer_append(json, ",\"registrations\":[");
    bool first = true;
    const struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        vela_buffer_appendf(json, "%s{\"window\":%u,\"pid\":%d,\"service\":", first ? "" : ",", registration->window,
            (int)registration->pid);
        vela_buffer_append_json(json, registration->service);
        vela_buffer_append(json, ",\"path\":");
        vela_buffer_append_json(json, registration->path);
        vela_buffer_append(json, "}");
        first = false;
    }
    vela_buffer_append(json, "],\"menus\":[");
    first = true;
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (!view->mapped || !view->app_menu || !view->ext_handle || !view->ext_handle->identifier) {
            continue;
        }
        vela_buffer_append(json, first ? "{\"window\":" : ",{\"window\":");
        vela_buffer_append_json(json, view->ext_handle->identifier);
        vela_buffer_appendf(json, ",\"serial\":%u,\"service\":", view->app_menu->serial);
        vela_buffer_append_json(json, view->app_menu->service);
        vela_buffer_append(json, ",\"path\":");
        vela_buffer_append_json(json, view->app_menu->path);
        vela_buffer_append(json, view->activated ? ",\"active\":true}" : ",\"active\":false}");
        first = false;
    }
    vela_buffer_append(json, "]}");
}

// ------------------------------------------------------------- the protocol --

static struct vela_view *view_of_surface(struct vela_server *server, const struct wlr_surface *surface)
{
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->xdg && view->xdg->base->surface == surface) {
            return view;
        }
    }
    return NULL;
}

static void export_changed(struct export *export)
{
    struct vela_view *view = export->surface ? view_of_surface(export->server, export->surface) : NULL;
    if (view) {
        update(view);
    }
}

static void export_release(struct wl_client *client, struct wl_resource *resource)
{
    wl_resource_destroy(resource);
}

static void export_set_address(
    struct wl_client *client, struct wl_resource *resource, const char *service, const char *path)
{
    struct export *export = wl_resource_get_user_data(resource);
    if (!export) {
        return; // the server is ending
    }
    free(export->service);
    free(export->path);
    // Empty: the window no longer has a menu. Only a connection's own name, as Qt
    // gives it: another could pass to a program that would hear the clicks.
    const bool valid = service[0] == ':' && vela_dbus_name_valid(service) && vela_dbus_path_valid(path);
    export->service = valid ? vela_strdup(service) : NULL;
    export->path = valid ? vela_strdup(path) : NULL;
    export_changed(export);
}

static const struct org_kde_kwin_appmenu_interface export_impl = {
    .set_address = export_set_address,
    .release = export_release,
};

static void export_free(struct export *export)
{
    wl_list_remove(&export->link);
    wl_list_remove(&export->surface_destroy.link);
    free(export->service);
    free(export->path);
    free(export);
}

static void export_destroyed(struct wl_resource *resource)
{
    struct export *export = wl_resource_get_user_data(resource);
    if (!export) {
        return;
    }
    struct vela_server *server = export->server;
    struct vela_view *view = export->surface ? view_of_surface(server, export->surface) : NULL;
    export_free(export);
    if (view) {
        update(view);
    }
}

static void export_surface_destroyed(struct wl_listener *listener, void *data)
{
    struct export *export = wl_container_of(listener, export, surface_destroy);
    vela_unlisten(&export->surface_destroy);
    export->surface = NULL;
}

static void manager_create(
    struct wl_client *client, struct wl_resource *manager, uint32_t id, struct wl_resource *surface)
{
    struct vela_app_menus *menus = wl_resource_get_user_data(manager);
    struct wl_resource *resource =
        wl_resource_create(client, &org_kde_kwin_appmenu_interface, wl_resource_get_version(manager), id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    struct export *export = NULL;
    if (menus) {
        export = VELA_NEW(struct export);
        export->server = menus->server;
        export->surface = wlr_surface_from_resource(surface);
        vela_listen(&export->surface->events.destroy, &export->surface_destroy, export_surface_destroyed);
        wl_list_insert(&menus->exports, &export->link);
    }
    wl_resource_set_implementation(resource, &export_impl, export, export_destroyed);
}

static void manager_release(struct wl_client *client, struct wl_resource *resource)
{
    wl_resource_destroy(resource);
}

static const struct org_kde_kwin_appmenu_manager_interface manager_impl = {
    .create = manager_create,
    .release = manager_release,
};

static void manager_destroyed(struct wl_resource *resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static void bind_manager(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct vela_app_menus *menus = data;
    struct wl_resource *resource =
        wl_resource_create(client, &org_kde_kwin_appmenu_manager_interface, (int)version, id);
    if (!resource) {
        wl_client_post_no_memory(client);
        return;
    }
    wl_resource_set_implementation(resource, &manager_impl, menus, manager_destroyed);
    wl_list_insert(&menus->managers, wl_resource_get_link(resource));
    if (!wl_list_empty(&menus->registrations)) {
        update_all(menus->server); // it isn't guessed any more
    }
}

// ------------------------------------------------------------ the registrar --

void vela_app_menu_registrar(struct vela_server *server)
{
    if (!server->app_menus->registrar) {
        server->app_menus->registrar = true;
        vela_commands_notify(server, "app-menus");
    }
}

static struct registration *find_registration(const struct vela_app_menus *menus, uint32_t window, const char *service)
{
    struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (registration->window == window && same(registration->service, service)) {
            return registration;
        }
    }
    return NULL;
}

void vela_app_menu_register(struct vela_server *server, const struct vela_app_menu_registration_args *args)
{
    struct vela_app_menus *menus = server->app_menus;
    struct registration *registration = find_registration(menus, args->window, args->service);
    if (!registration) {
        if (menus->registration_count >= MAX_REGISTRATIONS) {
            struct registration *oldest = wl_container_of(menus->registrations.next, oldest, link);
            struct registration *candidate;
            wl_list_for_each(candidate, &menus->registrations, link)
            {
                if (!candidate->view) {
                    oldest = candidate;
                    break;
                }
            }
            registration_remove(menus, oldest);
            registration_free(oldest);
        }
        registration = VELA_NEW(struct registration);
        registration->window = args->window;
        registration->service = vela_strdup(args->service);
        registration->came = ++menus->clock;
        registration->came_ms = now_ms();
        ++menus->registration_count;
    } else {
        wl_list_remove(&registration->link);
    }
    wl_list_insert(menus->registrations.prev, &registration->link); // the newest
    free(registration->path);
    registration->path = vela_strdup(args->path);
    registration->pid = args->pid;
    update_all(server);
}

void vela_app_menu_unregister(struct vela_server *server, const struct vela_app_menu_registration_args *args)
{
    struct vela_app_menus *menus = server->app_menus;
    struct registration *registration = find_registration(menus, args->window, args->service);
    if (registration) {
        registration_remove(menus, registration);
        update_all(server);
        registration_free(registration);
    }
}

// ---------------------------------------------------------------- the shell --

static struct vela_view *view_named(struct vela_server *server, const char *id, size_t length)
{
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        const char *identifier = view->ext_handle ? view->ext_handle->identifier : NULL;
        if (identifier && strlen(identifier) == length && strncmp(identifier, id, length) == 0) {
            return view;
        }
    }
    return NULL;
}

static bool same_items(const struct vela_app_menu *menu, const struct vela_app_menu_item *items, int count)
{
    bool equal = count == menu->count;
    for (int i = 0; equal && i < count; ++i) {
        const struct vela_app_menu_item *was = &menu->items[i];
        equal = was->id == items[i].id && was->enabled == items[i].enabled && was->access_key == items[i].access_key
            && strcmp(was->label, items[i].label) == 0;
    }
    return equal;
}

void vela_app_menu_set(struct vela_server *server, const struct vela_app_menu_args *args)
{
    struct vela_view *view = view_named(server, args->id, args->id_length);
    struct vela_app_menu *menu = view ? view->app_menu : NULL;
    if (!menu || menu->serial != args->serial) {
        return; // gone, or another one, while the shell was asking the app
    }
    struct vela_app_menu_item *items = VELA_NEW_N(struct vela_app_menu_item, VELA_APP_MENU_ITEMS);
    int count = 0;
    const char *rest = args->items;
    while (count < VELA_APP_MENU_ITEMS && vela_command_next_app_menu_item(&rest, &items[count])) {
        ++count;
    }
    struct vela_app_menu_item extra;
    const bool more = vela_command_next_app_menu_item(&rest, &extra);
    if (more == menu->more && same_items(menu, items, count)) {
        free(items);
        return;
    }
    free(menu->items);
    menu->items = items;
    menu->count = count;
    menu->more = more;
    menu->revision = count > 0 ? ++server->app_menus->revision : 0;
    vela_view_refresh_decoration(view);
    vela_view_ensure_reachable(view); // the title on screen may be under the entries now
}

void vela_app_menu_set_active(struct vela_server *server, const struct vela_app_menu_active_args *args)
{
    struct vela_view *view = view_named(server, args->id, args->id_length);
    struct vela_app_menu *menu = view ? view->app_menu : NULL;
    if (menu && menu->serial == args->serial && menu->open != args->item) {
        menu->open = args->item;
        vela_view_refresh_decoration(view);
    }
}

void vela_app_menu_open(struct vela_view *view, int item, bool keyboard)
{
    struct vela_server *server = view->server;
    const struct vela_app_menu *menu = view->app_menu;
    if (!menu || !view->ext_handle || server->locked || vela_focus_is_modal(server)
        || (vela_views_system_prompt(server) && !vela_view_is_system_prompt(view))) {
        return;
    }
    for (int i = 0; i < menu->count; ++i) {
        if (menu->items[i].id == item && !menu->items[i].enabled) {
            return;
        }
    }
    // The output with the entry, or with the "…" that holds it: a window can be
    // across two.
    const struct wlr_box frame = vela_view_frame_box(view);
    struct vela_decoration_menu_entry entry;
    int middle = frame.width / 2;
    for (int i = 0; view->decoration && vela_decoration_menu_entry(view->decoration, i, &entry); ++i) {
        if (entry.id == item || entry.id == VELA_APP_MENU_MORE) {
            middle = entry.x + entry.width / 2;
            if (entry.id == item) {
                break;
            }
        }
    }
    struct vela_output *output = vela_output_at(server, frame.x + middle, frame.y);
    if (!output) {
        output = vela_view_output(view);
    }
    if (!output) {
        return;
    }
    // app-menu-open <window> <serial> <output> <id> <from keyboard> <top> <bottom>
    // <id>:<x>:<width>...: which menu, the bar's rows and the entries it shows, in output
    // coordinates, for the shell to move from one to the next. Fullscreen, or in
    // a window that draws its own bar, menus open from the top.
    const struct wlr_box box = vela_output_box(output);
    const int top = frame.y - box.y;
    struct vela_buffer line = { 0 };
    vela_buffer_appendf(&line, "app-menu-open %s %u %s %d %d %d %d", view->ext_handle->identifier, menu->serial,
        output->wlr->name, item, keyboard ? 1 : 0, top, top + vela_view_title_bar_height(view));
    int shown = 0;
    while (view->decoration && vela_decoration_menu_entry(view->decoration, shown, &entry)) {
        vela_buffer_appendf(&line, " %d:%d:%d", entry.id, frame.x - box.x + entry.x, entry.width);
        ++shown;
    }
    if (shown == 0) {
        vela_buffer_appendf(&line, " %d:%d:0", VELA_APP_MENU_MORE, frame.x - box.x);
    }
    vela_shell_send_to(server, output, vela_buffer_text(&line));
    vela_buffer_finish(&line);
}

bool vela_app_menu_key(struct vela_server *server, const struct vela_press *press)
{
    if (press->mods != VELA_MOD_ALT) {
        return false;
    }
    struct vela_view *view = vela_views_focused(server);
    const struct vela_app_menu *menu = view ? view->app_menu : NULL;
    if (!menu || !view->ext_handle) {
        return false;
    }
    // The letter the layout types, or the Latin one on its key.
    const uint32_t typed = xkb_keysym_to_utf32(xkb_keysym_to_lower(press->typed));
    const uint32_t latin = xkb_keysym_to_utf32(press->sym);
    for (int pass = 0; pass < 2; ++pass) {
        const uint32_t key = pass == 0 ? typed : latin;
        for (int i = 0; key && i < menu->count; ++i) {
            if (menu->items[i].enabled && menu->items[i].access_key == key) {
                vela_app_menu_open(view, menu->items[i].id, true);
                return true;
            }
        }
    }
    return false;
}

// ------------------------------------------------------------------- set up --

void vela_app_menus_init(struct vela_server *server)
{
    struct vela_app_menus *menus = VELA_NEW(struct vela_app_menus);
    menus->server = server;
    wl_list_init(&menus->managers);
    wl_list_init(&menus->exports);
    wl_list_init(&menus->registrations);
    menus->global =
        VELA_MUST(wl_global_create(server->display, &org_kde_kwin_appmenu_manager_interface, 2, menus, bind_manager));
    vela_listen(&server->compositor->events.new_surface, &menus->new_surface, handle_new_surface);
    server->app_menus = menus;
}

// After the clients are gone: no resource points here any more.
void vela_app_menus_finish(struct vela_server *server)
{
    struct vela_app_menus *menus = server->app_menus;
    if (!menus) {
        return;
    }
    struct registration *registration;
    struct registration *next;
    wl_list_for_each_safe(registration, next, &menus->registrations, link)
    {
        registration_remove(menus, registration);
        registration_free(registration);
    }
    vela_unlisten(&menus->new_surface);
    wl_global_destroy(menus->global);
    free(menus);
    server->app_menus = NULL;
}
