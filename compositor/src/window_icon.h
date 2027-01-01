// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_WINDOW_ICON_H
#define VELA_WINDOW_ICON_H

#include "image.h"
#include "x11_icon.h"

#include <stdbool.h>

struct vela_server;
struct vela_view;

// A committed snapshot owns all its data, independent of the client.
struct vela_window_icon {
    struct vela_server *server;
    struct vela_image image;
    char name[256];
    bool preferred; // xdg-toplevel-icon overrides the default application icon
    bool retry; // retry a failed fd transfer even if the image is unchanged
};

void vela_window_icons_init(struct vela_server *server);
void vela_window_icon_mapped(struct vela_view *view);
void vela_window_icon_unmapped(struct vela_view *view);
void vela_window_icon_finish(struct vela_view *view);

// XWayland supplies straight ARGB8888. A missing property clears the icon.
void vela_window_icon_complete_x11(struct vela_server *server, struct vela_x11_icon icon);

// A copy at the physical size of the title bar icon.
struct vela_image vela_window_icon_draw(const struct vela_window_icon *icon, int size);

#endif
