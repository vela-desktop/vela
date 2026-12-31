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
#include <wlr/util/log.h>
#if WLR_HAS_XWAYLAND
#include <wlr/xwayland.h>
#endif

// Registrations waiting for their window, or held by one. Anything in the
// session can register: the oldest without a window goes first.
#define MAX_REGISTRATIONS 256

// An org_kde_kwin_appmenu object: where a surface's menu is.
struct export {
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
    struct vela_view *view; // that shows it, matched by process (Wayland)
};

struct vela_app_menus {
    struct vela_server *server;
    struct wl_global *global;
    struct wl_list managers; // wl_resource links: who speaks the protocol
    struct wl_list exports;
    struct wl_list registrations;
    int registration_count;
    uint32_t revision; // the last one given: every window's differ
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

// Qt 5, and Qt 6 without KDE's platform theme before it learned the protocol,
// hide their menu bar as soon as the registrar exists but on Wayland can only
// register it, with a window number that means nothing here. The process is all
// there is to match it to its window, or the menu bar would be nowhere.
static bool lacks_menu(const struct vela_app_menus *menus, const struct vela_view *view, pid_t pid)
{
    if (!view->xdg || !view->mapped || parent_of(view) || vela_view_pid(view) != pid
        || speaks_protocol(menus, wl_resource_get_client(view->xdg->resource))) {
        return false;
    }
    const struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (registration->view == view) {
            return false;
        }
    }
    return true;
}

// Only when it can't be another window's: as many main windows without a menu as
// menus without a window. Qt counts windows up as it creates them, so both go in
// that order. Choosing Save in the wrong document would be worse than no menu.
static struct registration *match_by_process(const struct vela_app_menus *menus, const struct vela_view *view)
{
    const pid_t pid = vela_view_pid(view);
    if (pid <= 0 || !lacks_menu(menus, view, pid)) {
        return NULL;
    }
    int windows = 0;
    int before = 0;
    const struct vela_view *other;
    wl_list_for_each(other, &view->server->views, link)
    {
        if (lacks_menu(menus, other, pid)) {
            ++windows;
            before += other->map_serial < view->map_serial ? 1 : 0;
        }
    }
    int free_menus = 0;
    struct registration *match = NULL;
    struct registration *registration;
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (registration->view || registration->pid != pid) {
            continue;
        }
        ++free_menus;
        int lower = 0;
        const struct registration *rival;
        wl_list_for_each(rival, &menus->registrations, link)
        {
            lower += !rival->view && rival->pid == pid && rival->window < registration->window ? 1 : 0;
        }
        if (lower == before) {
            match = registration;
        }
    }
    return free_menus == windows ? match : NULL;
}

static struct registration *registration_of(const struct vela_app_menus *menus, struct vela_view *view)
{
    struct registration *registration;
#if WLR_HAS_XWAYLAND
    if (view->x11) {
        // The newest: a window number can be used again.
        wl_list_for_each_reverse(registration, &menus->registrations, link)
        {
            if (registration->window == view->x11->window_id) {
                return registration;
            }
        }
        return NULL;
    }
#endif
    wl_list_for_each(registration, &menus->registrations, link)
    {
        if (registration->view == view) {
            return registration;
        }
    }
    registration = match_by_process(menus, view);
    if (registration) {
        registration->view = view;
    }
    return registration;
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
        menu->open = VELA_APP_MENU_NONE;
        view->app_menu = menu;
    }
    vela_view_refresh_decoration(view);
    vela_commands_notify(view->server, "app-menus");
}

static void update_all(struct vela_server *server)
{
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        update(view);
    }
}

void vela_app_menu_mapped(struct vela_view *view)
{
    if (view->server->app_menus && !wl_list_empty(&view->server->app_menus->registrations)) {
        update_all(view->server); // it may settle which menu is another window's
    } else {
        update(view);
    }
}

void vela_app_menu_unmapped(struct vela_view *view)
{
    if (view->app_menu) {
        clear_menu(view);
        vela_view_refresh_decoration(view);
        vela_commands_notify(view->server, "app-menus");
    }
}

void vela_app_menu_forget(struct vela_view *view)
{
    clear_menu(view);
    if (view->server->app_menus) {
        struct registration *registration;
        wl_list_for_each(registration, &view->server->app_menus->registrations, link)
        {
            if (registration->view == view) {
                registration->view = NULL;
            }
        }
    }
}

void vela_app_menu_activated(struct vela_view *view)
{
    if (view->app_menu) {
        vela_commands_notify(view->server, "app-menus");
    }
}

void vela_app_menus_json(struct vela_server *server, struct vela_buffer *json)
{
    vela_buffer_append(json, "[");
    bool first = true;
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (!view->mapped || !view->app_menu || !view->ext_handle || !view->ext_handle->identifier) {
            continue;
        }
        vela_buffer_append(json, first ? "{\"window\":" : ",{\"window\":");
        vela_buffer_append_json(json, view->ext_handle->identifier);
        vela_buffer_append(json, ",\"service\":");
        vela_buffer_append_json(json, view->app_menu->service);
        vela_buffer_append(json, ",\"path\":");
        vela_buffer_append_json(json, view->app_menu->path);
        vela_buffer_append(json, view->activated ? ",\"active\":true}" : ",\"active\":false}");
        first = false;
    }
    vela_buffer_append(json, "]");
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
    // Empty: the window no longer has a menu.
    const bool valid = vela_dbus_name_valid(service) && vela_dbus_path_valid(path);
    export->service = valid ? vela_strdup(service) : NULL;
    export->path = valid ? vela_strdup(path) : NULL;
    // The same menu, taken by process before the app said whose it is.
    struct registration *registration;
    struct vela_view *moved = NULL;
    wl_list_for_each(registration, &export->server->app_menus->registrations, link)
    {
        if (valid && registration->view && registration->view->xdg
            && registration->view->xdg->base->surface != export->surface && same(registration->service, service)
            && same(registration->path, path)) {
            moved = registration->view;
            registration->view = NULL;
        }
    }
    if (moved) {
        update(moved);
    }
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
}

// ------------------------------------------------------------ the registrar --

static void registration_free(struct vela_app_menus *menus, struct registration *registration)
{
    wl_list_remove(&registration->link);
    --menus->registration_count;
    free(registration->service);
    free(registration->path);
    free(registration);
}

static struct registration *find_registration(
    const struct vela_app_menus *menus, uint32_t window, const char *service)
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
            registration_free(menus, oldest);
        }
        registration = VELA_NEW(struct registration);
        registration->window = args->window;
        registration->service = vela_strdup(args->service);
        wl_list_insert(menus->registrations.prev, &registration->link);
        ++menus->registration_count;
    }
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
        registration_free(menus, registration);
        update_all(server);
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
    if (!menu) {
        return; // gone while the shell was asking the app
    }
    struct vela_app_menu_item *items = VELA_NEW_N(struct vela_app_menu_item, VELA_APP_MENU_ITEMS);
    int count = 0;
    const char *rest = args->items;
    while (count < VELA_APP_MENU_ITEMS && vela_command_next_app_menu_item(&rest, &items[count])) {
        ++count;
    }
    if (same_items(menu, items, count)) {
        free(items);
        return;
    }
    free(menu->items);
    menu->items = items;
    menu->count = count;
    menu->revision = count > 0 ? ++server->app_menus->revision : 0;
    vela_view_refresh_decoration(view);
}

void vela_app_menu_set_active(struct vela_server *server, const struct vela_app_menu_active_args *args)
{
    struct vela_view *view = view_named(server, args->id, args->id_length);
    if (view && view->app_menu && view->app_menu->open != args->item) {
        view->app_menu->open = args->item;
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
    const struct wlr_box frame = vela_view_frame_box(view);
    struct vela_output *output = vela_output_at(server, frame.x + frame.width / 2.0, frame.y);
    if (!output) {
        output = vela_view_output(view);
    }
    if (!output) {
        return;
    }
    // app-menu-open <window> <output> <id> <from keyboard> <top> <bottom>
    // <id>:<x>:<width>...: the bar's rows and the entries it shows, in output
    // coordinates, for the shell to move from one to the next. Fullscreen, or in
    // a window that draws its own bar, menus open from the top.
    const struct wlr_box box = vela_output_box(output);
    const int top = frame.y - box.y;
    struct vela_buffer line = { 0 };
    vela_buffer_appendf(&line, "app-menu-open %s %s %d %d %d %d", view->ext_handle->identifier, output->wlr->name,
        item, keyboard ? 1 : 0, top, top + vela_view_title_bar_height(view));
    struct vela_decoration_menu_entry entry;
    for (int i = 0; view->decoration && vela_decoration_menu_entry(view->decoration, i, &entry); ++i) {
        vela_buffer_appendf(&line, " %d:%d:%d", entry.id, frame.x - box.x + entry.x, entry.width);
    }
    if (!view->decoration) {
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
        registration_free(menus, registration);
    }
    wl_global_destroy(menus->global);
    free(menus);
    server->app_menus = NULL;
}
