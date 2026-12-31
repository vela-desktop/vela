// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_DECORATION_H
#define VELA_DECORATION_H

// The title bar Vela draws for windows without one of their own
// (docs/renderer.md §9): Windows 11 sizes (32 high, 46×32 buttons), app icon
// and title in KDE's font, glyphs drawn at the exact physical size, Mica
// colors with the wallpaper tint.
//
// The bar doesn't know the window: its owner tells it how the window is at
// every update, and it redraws only what changed.

#include <stdbool.h>
#include <stdint.h>
#include <wlr/util/box.h>

struct vela_server;
struct vela_tree;
struct vela_image;
struct vela_buffer_node;
struct vela_text;
struct vela_app_menu;

// Also used for the compositor's shell recovery panel. The font belongs to the
// server (NULL if unavailable). The node takes the pixels even on upload failure
// (NULL). Destroy it with vela_node_destroy.
struct vela_text *vela_decoration_text(struct vela_server *server);
struct vela_buffer_node *vela_decoration_image_create(struct vela_server *server, struct vela_tree *parent,
    struct vela_image *pixels, double logical_width, double logical_height);

#define VELA_DECORATION_HEIGHT 32 // logical
#define VELA_DECORATION_BUTTON_WIDTH 46
#define VELA_DECORATION_ICON_SIZE 16
#define VELA_DECORATION_ICON_X 12

enum vela_decoration_part {
    VELA_DECORATION_NONE,
    VELA_DECORATION_ICON,
    VELA_DECORATION_TITLE,
    VELA_DECORATION_MENU, // an entry of the app's menu bar
    VELA_DECORATION_MINIMIZE,
    VELA_DECORATION_MAXIMIZE,
    VELA_DECORATION_CLOSE,
};

// The window as it is now.
struct vela_decoration_state {
    struct wlr_box geometry; // the frame including the bar, relative to the window's tree
    float scale; // of the output it's on
    const char *title;
    const char *app_id;
    const struct vela_window_icon *window_icon;
    uint64_t icon_revision;
    const struct vela_app_menu *menu; // the app's menu bar (appmenu.h), or NULL
    bool active;
    bool maximized;
    bool fullscreen; // fullscreen hides the bar
};

struct vela_decoration;

// The bar is a tree under `parent` (the window's).
struct vela_decoration *vela_decoration_create(struct vela_server *server, struct vela_tree *parent,
    const struct vela_decoration_state *state);
void vela_decoration_destroy(struct vela_decoration *decoration);

void vela_decoration_update(struct vela_decoration *decoration, const struct vela_decoration_state *state);
// The title again with a new font ("reload-font"), the icon again with a new
// icon theme ("reload-icons"): the bar laid out as for a new title or app.
void vela_decoration_refresh_text(struct vela_decoration *decoration, const struct vela_decoration_state *state);
void vela_decoration_refresh_icon(struct vela_decoration *decoration, const struct vela_decoration_state *state);

// What lies at a global point of the bar.
enum vela_decoration_part vela_decoration_part_at(const struct vela_decoration *decoration, double lx, double ly);
// The button under the mouse lights up (Close in red).
void vela_decoration_set_hover(struct vela_decoration *decoration, enum vela_decoration_part part);
// The buttons' hover fades at the frame's time (docs/visual-coherence.md
// §6.2); whether any is still running.
bool vela_decoration_tick(struct vela_decoration *decoration, double now_ms, double wall_ms);
// The Maximize button in global coordinates (snap layouts open below it).
// The app's menu bar as the bar shows it: the entries that fit, then the "…"
// with the others (VELA_APP_MENU_MORE).
struct vela_decoration_menu_entry {
    int id;
    int x, width; // logical, in the bar
};
// The `index`-th entry shown; false past the last.
bool vela_decoration_menu_entry(
    const struct vela_decoration *decoration, int index, struct vela_decoration_menu_entry *out);
// The entry at a point where vela_decoration_part_at() says MENU, or
// VELA_APP_MENU_NONE.
int vela_decoration_menu_at(const struct vela_decoration *decoration, double lx, double ly);
// Where the entries end and the free part of the bar starts; 0 without a menu.
int vela_decoration_menu_end(const struct vela_decoration *decoration);
// Lights up an entry, as set_hover does a button. Any other part turns it off.
void vela_decoration_set_menu_hover(struct vela_decoration *decoration, int id);

struct wlr_box vela_decoration_maximize_box(const struct vela_decoration *decoration);

#endif
