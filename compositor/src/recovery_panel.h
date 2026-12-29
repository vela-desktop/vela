// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_RECOVERY_PANEL_H
#define VELA_RECOVERY_PANEL_H

struct vela_server;
struct vela_node;
struct vela_elements;
struct vela_recovery_panel;
struct wlr_pointer;

enum vela_recovery_action {
    VELA_RECOVERY_NONE,
    VELA_RECOVERY_PANEL,
    VELA_RECOVERY_MINIMIZE,
    VELA_RECOVERY_RESTORE,
    VELA_RECOVERY_RETRY,
    VELA_RECOVERY_TERMINAL,
    VELA_RECOVERY_ASK_SIGN_OUT,
    VELA_RECOVERY_CANCEL,
    VELA_RECOVERY_SIGN_OUT,
};

// Seconds to the next attempt, zero while starting, or one of these states.
enum { VELA_RECOVERY_HIDDEN = -1, VELA_RECOVERY_MANUAL = -2 };
void vela_recovery_panel_update(struct vela_server *server, int seconds);
// Called only for a successfully composed output frame.
void vela_recovery_panel_rendered(struct vela_recovery_panel *panel, const struct vela_elements *elements);

// Pass the actual scene hit so an overlay covering the panel wins.
enum vela_recovery_action vela_recovery_panel_hit(
    struct vela_server *server, const struct vela_node *node, double lx, double ly);
void vela_recovery_panel_hover(struct vela_server *server, enum vela_recovery_action action);
// The panel handles changes of page. The caller handles Retry and Terminal.
void vela_recovery_panel_activate(struct vela_server *server, enum vela_recovery_action action);
void vela_recovery_panel_sign_out(struct vela_server *server, struct wlr_pointer *pointer);

#endif
