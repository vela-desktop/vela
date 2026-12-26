// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch_feedback.h"

#include "scene/scene.h"
#include "server.h"

#include <math.h>
#include <wayland-server-core.h>
#include <wlr/util/log.h>

#define DOT_SIZE 32
#define TAB_LENGTH 104
#define TAB_WIDTH 10

// All nodes are lazy, reusable and transparent to hit testing. Clip the
// shadow and the finger at an internal edge to the touched display.
static void show(struct vela_touch_mark *mark, struct vela_server *server, const struct wlr_box *output, int width,
    int height, const struct wlr_render_color *color)
{
    if (!mark->tree) {
        mark->tree = vela_tree_create(server->layers.drag);
        mark->tree->node.ignores_input = true;
        mark->rect = vela_rect_node_create(mark->tree, width, height, color);
    } else {
        vela_rect_node_set_size(mark->rect, width, height);
        vela_rect_node_set_color(mark->rect, color);
    }
    vela_tree_set_output_box(mark->tree, *output);
    vela_tree_set_shape(mark->tree,
        &(struct vela_shape) {
            .enabled = true, .width = width, .height = height, .radius = fmin(width, height) / 2.0, .shadow = true });
    vela_node_raise_to_top(&mark->tree->node);
    vela_node_set_enabled(&mark->tree->node, true);
}

void vela_touch_mark_down(
    struct vela_touch_mark *mark, struct vela_server *server, const struct wlr_box *output, double lx, double ly)
{
    const struct wlr_render_color accent = server->accent;
    const float alpha = 0.65f;
    show(mark, server, output, DOT_SIZE, DOT_SIZE,
        &(struct wlr_render_color) { accent.r * alpha, accent.g * alpha, accent.b * alpha, alpha });
    vela_touch_mark_move(mark, lx, ly);
}

void vela_touch_mark_move(struct vela_touch_mark *mark, double lx, double ly)
{
    // A held finger cannot light back up after unlock or a remap.
    if (mark->tree && mark->tree->node.enabled) {
        vela_node_set_position(&mark->tree->node, lx - DOT_SIZE / 2, ly - DOT_SIZE / 2);
    }
}

void vela_touch_mark_hide(struct vela_touch_mark *mark)
{
    if (mark->tree) {
        vela_node_set_enabled(&mark->tree->node, false);
    }
}

static void destroy_mark(struct vela_touch_mark *mark)
{
    if (mark->tree) {
        vela_node_destroy(&mark->rect->node);
        vela_node_destroy(&mark->tree->node);
    }
}

void vela_touch_hide_tab(struct vela_touch_feedback *feedback)
{
    feedback->pressed = 0;
    if (feedback->fullscreen) {
        feedback->fullscreen = 0;
        vela_touch_mark_hide(&feedback->tab);
        wl_event_source_timer_update(feedback->timer, 0);
    }
}

static int expire_tab(void *data)
{
    // The tab disappears on time, but the swipe that started on it
    // still has its ordinary edge wait to travel the required distance.
    struct vela_touch_feedback *feedback = data;
    feedback->fullscreen = 0;
    vela_touch_mark_hide(&feedback->tab);
    return 0;
}

void vela_touch_press_edge(struct vela_touch_feedback *feedback, enum vela_touch_edge edge, double lx, double ly)
{
    bool hit = feedback->fullscreen && feedback->edge == edge && wlr_box_contains_point(&feedback->target, lx, ly);
    feedback->pressed = hit ? feedback->fullscreen : 0;
}

bool vela_touch_confirm_edge(struct vela_touch_feedback *feedback, struct vela_server *server,
    const struct wlr_box *output, const struct vela_held_edge *held, uint64_t fullscreen)
{
    if (feedback->pressed == fullscreen) {
        vela_touch_hide_tab(feedback);
        return true;
    }
    const struct vela_touch_sample down = held->samples[0];
    if (!feedback->timer) {
        feedback->timer = wl_event_loop_add_timer(server->loop, expire_tab, feedback);
    }
    if (!feedback->timer || wl_event_source_timer_update(feedback->timer, VELA_TAB_LIFETIME_MS) < 0) {
        wlr_log_errno(WLR_ERROR, "Touch: cannot time the fullscreen tab");
        vela_touch_hide_tab(feedback);
        return false;
    }
    feedback->fullscreen = fullscreen;
    feedback->edge = held->edge;
    // The full edge zone counts across the narrow side of the tab.
    bool vertical = held->edge == VELA_EDGE_LEFT || held->edge == VELA_EDGE_RIGHT;
    int width = fmin(output->width, vertical ? VELA_EDGE_ZONE : TAB_LENGTH);
    int height = fmin(output->height, vertical ? TAB_LENGTH : VELA_EDGE_ZONE);
    int x = fmax(0, fmin(output->width - width, down.x - output->x - width / 2));
    int y = fmax(0, fmin(output->height - height, down.y - output->y - height / 2));
    if (vertical) {
        x = held->edge == VELA_EDGE_LEFT ? 0 : output->width - width;
    } else {
        y = held->edge == VELA_EDGE_TOP ? 0 : output->height - height;
    }
    feedback->target = (struct wlr_box) { output->x + x, output->y + y, width, height };
    int w = vertical ? fmin(TAB_WIDTH, width) : width;
    int h = vertical ? height : fmin(TAB_WIDTH, height);
    show(&feedback->tab, server, output, w, h, &(struct wlr_render_color) { 0.9f, 0.9f, 0.9f, 0.9f });
    vela_node_set_position(
        &feedback->tab.tree->node, feedback->target.x + (width - w) / 2, feedback->target.y + (height - h) / 2);
    return false;
}

void vela_touch_feedback_clear(struct vela_touch_feedback *feedback)
{
    vela_touch_hide_tab(feedback);
    for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
        vela_touch_mark_hide(&feedback->dots[i]);
    }
}

void vela_touch_feedback_finish(struct vela_touch_feedback *feedback)
{
    if (feedback->timer) {
        wl_event_source_remove(feedback->timer);
    }
    destroy_mark(&feedback->tab);
    for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
        destroy_mark(&feedback->dots[i]);
    }
}
