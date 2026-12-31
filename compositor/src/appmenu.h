// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_APPMENU_H
#define VELA_APPMENU_H

// The apps' menu bars in the title bar (docs/renderer.md §9.7). An app exports
// its menu bar on D-Bus and says where: on Wayland with KDE's appmenu protocol,
// on X11 by registering the window with com.canonical.AppMenu.Registrar, which
// the shell owns and forwards here.
//
// The compositor never talks D-Bus. It knows which window has which menu, tells
// the shell ("watch app-menus"), gets back the entries to draw ("app-menu"), and
// asks it to open one ("app-menu-open"). The associations live here, so a shell
// that restarts finds them all.

#include "command_parse.h"

#include <stdbool.h>
#include <stdint.h>

struct vela_buffer;
struct vela_press;
struct vela_server;
struct vela_view;

// The "…" with the entries that don't fit, as an entry (dbusmenu's root, which
// is never one).
#define VELA_APP_MENU_MORE 0
#define VELA_APP_MENU_NONE (-1)

// A window's menu bar.
struct vela_app_menu {
    char *service; // on the session bus, with the dbusmenu object
    char *path;
    struct vela_app_menu_item *items; // as the shell sent them
    int count;
    bool more; // the app has more than VELA_APP_MENU_ITEMS
    uint32_t serial; // of this association: the same address again is another one
    uint32_t revision; // of the items, unique among all windows'; 0: none
    int open; // the entry whose menu is open, or VELA_APP_MENU_NONE
};

void vela_app_menus_init(struct vela_server *server);
void vela_app_menus_finish(struct vela_server *server);

// The window appears (or gets another parent), disappears, is out of the list of
// windows, where it can come back, and is destroyed.
void vela_app_menu_mapped(struct vela_view *view);
void vela_app_menu_unmapped(struct vela_view *view);
void vela_app_menu_withdrawn(struct vela_view *view);
void vela_app_menu_forget(struct vela_view *view);

// It got or lost the keyboard: the shell runs a chosen entry once the window has
// it back, or Copy would find nothing focused.
void vela_app_menu_activated(struct vela_view *view);

// The "app-menus" topic: "registrar" and "registrations", for a shell that
// restarts, and "menus", [{"window", "serial", "service", "path", "active"}...] of
// the mapped windows. Registrations alone don't send it again.
void vela_app_menus_json(struct vela_server *server, struct vela_buffer *json);

// From the shell.
void vela_app_menu_set(struct vela_server *server, const struct vela_app_menu_args *args);
void vela_app_menu_set_active(struct vela_server *server, const struct vela_app_menu_active_args *args);
// The shell has the registrar's name: from now on this session's apps may have no
// menu bar of their own.
void vela_app_menu_registrar(struct vela_server *server);
void vela_app_menu_register(struct vela_server *server, const struct vela_app_menu_registration_args *args);
void vela_app_menu_unregister(struct vela_server *server, const struct vela_app_menu_registration_args *args);

// Asks the shell to open an entry's menu (VELA_APP_MENU_MORE: the rest of them).
void vela_app_menu_open(struct vela_view *view, int item, bool keyboard);
// Alt and an entry's access key, for the window with the keyboard: true if one
// opens.
bool vela_app_menu_key(struct vela_server *server, const struct vela_press *press);

#endif
