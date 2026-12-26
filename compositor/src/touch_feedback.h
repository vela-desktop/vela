// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_FEEDBACK_H
#define VELA_TOUCH_FEEDBACK_H

// Optional markers for physical contacts and a two-swipe guard for a
// fullscreen application. One set per touchscreen, on its own output.

#include "touch_sequence.h"

#include <wlr/util/box.h>

struct vela_server;

struct vela_touch_mark {
    struct vela_tree *tree;
    struct vela_rect_node *rect;
};

struct vela_touch_feedback {
    struct vela_touch_mark dots[VELA_TOUCH_FINGERS];
    struct vela_touch_mark tab;
    struct wl_event_source *timer;
    uint64_t fullscreen; // the map serial, never a borrowed window
    uint64_t pressed; // the tab under this gesture's first contact
    enum vela_touch_edge edge;
    struct wlr_box target;
};

void vela_touch_mark_down(
    struct vela_touch_mark *mark, struct vela_server *server, const struct wlr_box *output, double lx, double ly);
void vela_touch_mark_move(struct vela_touch_mark *mark, double lx, double ly);
void vela_touch_mark_hide(struct vela_touch_mark *mark);

void vela_touch_press_edge(struct vela_touch_feedback *feedback, enum vela_touch_edge edge, double lx, double ly);
// True when the same app's tab was hit. Otherwise only reveal the tab.
bool vela_touch_confirm_edge(struct vela_touch_feedback *feedback, struct vela_server *server,
    const struct wlr_box *output, const struct vela_held_edge *held, uint64_t fullscreen);
void vela_touch_hide_tab(struct vela_touch_feedback *feedback);
void vela_touch_feedback_clear(struct vela_touch_feedback *feedback);
void vela_touch_feedback_finish(struct vela_touch_feedback *feedback);

#endif
