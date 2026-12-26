// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <stdbool.h>
#include <wayland-client.h>

void foreign_bind(struct wl_registry *registry, uint32_t name, const char *interface);
bool foreign_command(struct wl_display *display, struct wl_surface *surface, const char *command);
bool foreign_parent(struct wl_surface *surface, const char *handle);
