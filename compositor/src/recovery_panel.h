// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_RECOVERY_PANEL_H
#define VELA_RECOVERY_PANEL_H

#include <stdbool.h>
#include <stdint.h>

struct vela_server;
struct vela_node;
struct vela_output;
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

// Keep only serials. The page and its scene nodes can disappear while a
// commit is waiting for presentation.
struct vela_recovery_labels {
    uint64_t warning, caption;
};

struct vela_recovery_frame {
    uint32_t seq;
    bool notified, presented;
    bool held_for_test;
    struct vela_recovery_labels labels;
};

struct vela_recovery_frame *vela_recovery_panel_begin_frame(struct vela_output *output);
// True if this commit carries labels that still need presentation feedback.
bool vela_recovery_panel_submitted(struct vela_output *output, struct vela_recovery_frame *frame);
void vela_recovery_panel_presented(struct vela_output *output, uint32_t seq, bool presented);

// Pass the actual scene hit so an overlay covering the panel wins.
enum vela_recovery_action vela_recovery_panel_hit(
    struct vela_server *server, const struct vela_node *node, double lx, double ly);
void vela_recovery_panel_hover(struct vela_server *server, enum vela_recovery_action action);
void vela_recovery_panel_release(
    struct vela_server *server, enum vela_recovery_action action, struct wlr_pointer *pointer);

#endif
