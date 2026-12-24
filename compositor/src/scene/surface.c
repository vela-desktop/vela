// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "scene/surface.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "render/renderer.h"
#include "scene/frame.h"
#include "scene/scene.h"
#include "util.h"

#include <math.h>
#include <stdlib.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>

static const struct wlr_addon_interface state_addon;

struct vela_surface_state *vela_surface_state_get(struct wlr_surface *surface)
{
    struct wlr_addon *addon = wlr_addon_find(&surface->addons, NULL, &state_addon);
    if (!addon) {
        return NULL;
    }
    struct vela_surface_state *state = wl_container_of(addon, state, addon);
    return state;
}

// A client told once that the device can't show a buffer that large.
static void extent_logged_destroy(struct wl_listener *listener, void *data)
{
    wl_list_remove(&listener->link);
    free(listener);
}

// The renderer refused the committed buffer for its size (render/texture.c,
// docs/memory-allocation-policy.md point 6): the surface keeps its previous
// content, and the log says so once per client.
static void log_extent_rejection(struct wlr_surface *surface)
{
    struct vela_extent_rejection rejection;
    if (!surface->current.buffer
        || !vela_renderer_take_extent_rejection(surface->compositor->renderer, surface->current.buffer, &rejection)) {
        return;
    }
    struct wl_client *client = wl_resource_get_client(surface->resource);
    if (wl_client_get_destroy_listener(client, extent_logged_destroy)) {
        return;
    }
    pid_t pid = 0;
    wl_client_get_credentials(client, &pid, NULL, NULL);
    wlr_log(WLR_ERROR, "Client %d: %s of %dx%d refused, the GPU takes at most %ux%u (said once per client)", (int)pid,
        rejection.dmabuf ? "dmabuf" : "buffer", rejection.width, rejection.height, rejection.max_width,
        rejection.max_height);
    struct wl_listener *listener = VELA_NEW(struct wl_listener);
    listener->notify = extent_logged_destroy;
    wl_client_add_destroy_listener(client, listener);
}

// No output paces it, and it waits for a frame callback: its owner may want
// to send one (scene.h, unpaced).
static void report_unpaced(struct vela_surface_state *state)
{
    struct vela_scene *scene = state->scene;
    if (scene->unpaced && !state->pacing && !wl_list_empty(&state->surface->current.frame_callback_list)) {
        scene->unpaced(state->surface, scene->unpaced_data);
    }
}

// From the commit to the damage of the outputs showing it.
static void handle_commit(struct wl_listener *listener, void *data)
{
    struct vela_surface_state *state = wl_container_of(listener, state, commit);
    log_extent_rejection(state->surface);
    bool shown = false;
    struct vela_output_frame *frame;
    wl_list_for_each (frame, &state->scene->frames, link) {
        if (vela_output_frame_shows(frame, state->surface)) {
            vela_output_frame_surface_committed(frame, state->surface);
            shown = true;
        }
    }
    const bool resized = state->surface->current.width != state->last_width
        || state->surface->current.height != state->last_height;
    state->last_width = state->surface->current.width;
    state->last_height = state->surface->current.height;
    // A new, hidden, or resized surface may now cover another output.
    if (!shown || resized) {
        vela_scene_changed(state->scene);
    }
    if (state->scene->surface_committed) {
        state->scene->surface_committed(state->surface, state->scene->surface_committed_data);
    }
    report_unpaced(state);
}

static void handle_surface_destroy(struct wlr_addon *addon)
{
    struct vela_surface_state *state = wl_container_of(addon, state, addon);
    struct vela_output_frame *frame;
    wl_list_for_each (frame, &state->scene->frames, link) {
        vela_output_frame_surface_destroyed(frame, state->surface);
    }
    wl_list_remove(&state->commit.link);
    wlr_addon_finish(addon);
    free(state->outputs);
    free(state);
}

static const struct wlr_addon_interface state_addon = {
    .name = "vela-surface-state",
    .destroy = handle_surface_destroy,
};

void vela_surface_state_create(struct vela_scene *scene, struct wlr_surface *surface)
{
    struct vela_surface_state *state = VELA_NEW(struct vela_surface_state);
    state->surface = surface;
    state->scene = scene;
    state->density = 1.0;
    vela_listen(&surface->events.commit, &state->commit, handle_commit);
    wlr_addon_init(&state->addon, &surface->addons, NULL, &state_addon);
}

static bool on_output(const struct vela_surface_state *state, struct wlr_output *output)
{
    for (int i = 0; i < state->output_count; ++i) {
        if (state->outputs[i].output == output && state->outputs[i].overlap > 0) {
            return true;
        }
    }
    return false;
}

static void refresh(struct vela_surface_state *state)
{
    struct wlr_output *primary = NULL;
    struct wlr_output *pacing = NULL;
    int64_t best_overlap = 0;
    int64_t best_visible = 0;
    for (int i = 0; i < state->output_count; ++i) {
        const struct vela_surface_on_output *on = &state->outputs[i];
        if (on->overlap > best_overlap) {
            best_overlap = on->overlap;
            primary = on->output;
        }
        if (on->visible > best_visible
            || (on->visible > 0 && on->visible == best_visible && pacing && on->output->refresh > pacing->refresh)) {
            best_visible = on->visible;
            pacing = on->output;
        }
    }
    const bool was_paced = state->pacing != NULL;
    const bool lost_pacing = state->pacing && !pacing;
    state->pacing = pacing;
    if (lost_pacing) {
        report_unpaced(state);
    }
    if (was_paced != (pacing != NULL) && state->scene->pacing_changed) {
        state->scene->pacing_changed(state->scene->pacing_changed_data);
    }
    if (!primary) {
        // It isn't visible anywhere (minimized, off screen): no leave, so that
        // showing up on the same output again changes nothing for the app.
        return;
    }

    struct wlr_surface *surface = state->surface;
    struct wlr_surface_output *entered, *tmp;
    wl_list_for_each_safe (entered, tmp, &surface->current_outputs, link) {
        if (!on_output(state, entered->output)) {
            wlr_surface_send_leave(surface, entered->output);
        }
    }
    for (int i = 0; i < state->output_count; ++i) {
        if (state->outputs[i].overlap > 0) {
            wlr_surface_send_enter(surface, state->outputs[i].output);
        }
    }
    // The scale of the output showing the largest part (§3.6).
    double scale = primary->scale;
    wlr_fractional_scale_v1_notify_scale(surface, scale);
    wlr_surface_set_preferred_buffer_scale(surface, (int32_t)ceil(scale));
}

void vela_surface_report(struct wlr_surface *surface, struct wlr_output *output, int64_t overlap, int64_t visible)
{
    struct vela_surface_state *state = vela_surface_state_get(surface);
    if (!state) {
        return;
    }
    for (int i = 0; i < state->output_count; ++i) {
        struct vela_surface_on_output *on = &state->outputs[i];
        if (on->output != output) {
            continue;
        }
        // A mode change builds the frame at the pending scale before
        // wlroots commits it. The next frame can have identical coverage
        // but must notify even stationary clients of the committed scale.
        if (on->overlap == overlap && on->visible == visible && on->scale == output->scale) {
            return;
        }
        on->overlap = overlap;
        on->visible = visible;
        on->scale = output->scale;
        refresh(state);
        return;
    }
    state->outputs = vela_grow(state->outputs, &state->output_capacity, state->output_count + 1,
        sizeof(*state->outputs));
    state->outputs[state->output_count++] = (struct vela_surface_on_output) { output, overlap, visible, output->scale };
    refresh(state);
}

void vela_surface_forget(struct wlr_surface *surface, struct wlr_output *output)
{
    struct vela_surface_state *state = vela_surface_state_get(surface);
    if (!state) {
        return;
    }
    int kept = 0;
    for (int i = 0; i < state->output_count; ++i) {
        if (state->outputs[i].output != output) {
            state->outputs[kept++] = state->outputs[i];
        }
    }
    if (kept != state->output_count) {
        state->output_count = kept;
        refresh(state);
    }
}

double vela_surface_density(struct wlr_surface *surface)
{
    struct vela_surface_state *state = vela_surface_state_get(wlr_surface_get_root_surface(surface));
    return state ? state->density : 1.0;
}

bool vela_surface_set_density(struct wlr_surface *surface, double density)
{
    struct vela_surface_state *state = vela_surface_state_get(surface);
    if (!state || !(density > 0.0) || state->density == density) {
        return false;
    }
    state->density = density;
    vela_scene_changed(state->scene);
    return true;
}
