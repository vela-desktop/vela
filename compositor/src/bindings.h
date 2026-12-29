// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_BINDINGS_H
#define VELA_BINDINGS_H

// Vela's shortcuts (like Windows: Win+L, Alt+Tab, Win+arrows, Win+D,
// Win+Ctrl+←/→...; inside another session, where the host keeps Super, the Alt
// variants), the window menu and its actions.

#include <stdbool.h>
#include <stdint.h>

#include "shortcuts.h"

struct vela_keyboard;
struct vela_server;
struct vela_view;

// A pressed key (common/shortcuts/shortcuts.h), matched against Vela's
// shortcut table: true if it was a shortcut (and must not reach the app).
// *repeats: it repeats while held (volume and brightness).
bool vela_bindings_handle(struct vela_keyboard *keyboard, const struct vela_press *press, bool *repeats);
// High-priority shortcuts (VT switch, media keys, Win+L) that remain active
// even during keyboard Move/Size.
bool vela_bindings_handle_priority(struct vela_keyboard *keyboard, const struct vela_press *press, bool *repeats);

// Also available from the compositor's shell recovery panel.
void vela_bindings_terminal(void);

// The window menu (docs/renderer.md §14.8), drawn by the shell at (lx, ly) in
// the layout. keyboard: opened from the keyboard (Alt+Space).
void vela_window_menu_show(struct vela_server *server, struct vela_view *view, double lx, double ly, bool keyboard);
// An action from the window menu, Task View, snap layouts or the taskbar:
// restore, move, resize, minimize, maximize, close, activate, snap-left,
// snap-right, "snap x0 y0 x1 y1 [quiet [window]]", activate-group, "move-to
// N", move-to-new, sticky, unsticky, app-sticky, app-unsticky; parsed by
// vela_command_parse_window_action (command_parse.h).
struct vela_window_action_args;
void vela_window_action(
    struct vela_server *server, struct vela_view *view, const struct vela_window_action_args *action);

#endif
