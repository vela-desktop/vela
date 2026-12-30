// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "output.h"

#include "alloc/alloc.h"
#include "brightness.h"
#include "config.h"
#include "geometry.h"
#include "layer.h"
#include "listen.h"
#include "lock.h"
#include "motion.h"
#include "nested.h"
#include "output_config.h"
#include "output_key.h"
#include "output_manager.h"
#include "recovery_panel.h"
#include "render/renderer.h"
#include "cursor_plane.h"
#include "scene/frame.h"
#include "scene/scene.h"
#include "server.h"
#include "sleep.h"
#include "util.h"
#include "view.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <drm_fourcc.h>
#include <wlr/backend/drm.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/allocator.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/backend/headless.h>
#include <wlr/backend/wayland.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/util/log.h>

// ---------------------------------------------------------------- creation --

// Many high refresh rate monitors declare a 60 Hz mode as "preferred". We take
// the preferred resolution at the highest refresh rate available: 180 Hz on a
// 180 Hz monitor without touching anything.
static struct wlr_output_mode *pick_mode(struct wlr_output *output)
{
    struct wlr_output_mode *preferred = wlr_output_preferred_mode(output);
    if (!preferred) {
        return NULL; // such as the nested backend: no mode list
    }
    struct wlr_output_mode *best = preferred;
    struct wlr_output_mode *mode;
    wl_list_for_each (mode, &output->modes, link) {
        if (mode->width == preferred->width && mode->height == preferred->height && mode->refresh > best->refresh) {
            best = mode;
        }
    }
    return best;
}

// The output mode closest to the saved one, NULL if there is none.
static struct wlr_output_mode *find_mode(struct wlr_output *output, int width, int height, int refresh_mhz)
{
    struct wlr_output_mode *best = NULL;
    struct wlr_output_mode *mode;
    wl_list_for_each (mode, &output->modes, link) {
        if (mode->width != width || mode->height != height) {
            continue;
        }
        if (!best || abs(mode->refresh - refresh_mhz) < abs(best->refresh - refresh_mhz)) {
            best = mode;
        }
    }
    return best;
}

static bool valid_scale(float scale)
{
    return isfinite(scale) && scale >= 0.25f && scale <= 16.0f;
}

void vela_output_key(const struct wlr_output *output, char *out, size_t size)
{
    vela_output_key_format(out, size, output->make, output->model, output->serial, output->name);
}

void vela_output_unique_key(struct vela_server *server, const struct wlr_output *output, char *out, size_t size)
{
    char base[256];
    vela_output_key(output, base, sizeof(base));
    bool duplicate = false;
    struct vela_output *other;
    wl_list_for_each(other, &server->outputs, link)
    {
        if (other->wlr == output) {
            continue;
        }
        char other_key[256];
        vela_output_key(other->wlr, other_key, sizeof(other_key));
        if (strcmp(base, other_key) == 0) {
            duplicate = true;
            break;
        }
    }
    if (duplicate && output->name && output->name[0]) {
        snprintf(out, size, "%s (%s)", base, output->name);
    } else {
        snprintf(out, size, "%s", base);
    }
}

// A modeset may otherwise reuse the previous primary plane. During a lock
// always provide our own opaque buffer, including the first commit after
// hotplug, a compositor restart, a failed render or a DPMS wake.
static bool commit_mode(struct vela_output *output, struct wlr_output_state *state)
{
    struct wlr_output *wlr = output->wlr;
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
    if (!output->server->locked || !output->drm_connector
        || ((state->committed & WLR_OUTPUT_STATE_ENABLED) && !state->enabled)) {
        bool ok = wlr_output_commit_state(wlr, state);
        if (!ok && !output->powered) wlr_log(WLR_ERROR, "%s: wake modeset rejected by wlroots", wlr->name);
        return ok;
    }
    if (!wlr_output_configure_primary_swapchain(wlr, state, &wlr->swapchain)) {
        wlr_log(WLR_ERROR, "%s: protected modeset failed to configure swapchain", wlr->name);
        return false;
    }
    struct wlr_buffer *buffer = wlr_swapchain_acquire(wlr->swapchain);
    if (!buffer) {
        wlr_log(WLR_ERROR, "%s: protected modeset failed to acquire buffer", wlr->name);
        return false;
    }
    if (!output->powered) wlr_log(WLR_INFO, "%s: wake acquired protected buffer", wlr->name);
    struct vela_pass *pass = vela_renderer_begin_pass(output->server->renderer, buffer);
    bool ok = false;
    if (pass) {
        const struct wlr_box whole = { 0, 0, buffer->width, buffer->height };
        const struct wlr_render_color black = { 0.0f, 0.0f, 0.0f, 1.0f };
        vela_pass_add_rect(pass, &whole, &black, NULL, false, NULL, 0.0f);
        struct vela_pass_result result;
        if (vela_pass_submit(pass, &result)) {
            if (!output->powered) wlr_log(WLR_INFO, "%s: wake submitted protected Vulkan pass", wlr->name);
            wlr_output_state_set_buffer(state, buffer);
            state->committed &= ~WLR_OUTPUT_STATE_DAMAGE;
            ok = wlr_output_commit_state(wlr, state);
            if (!ok) wlr_log(WLR_ERROR, "%s: protected DRM commit failed", wlr->name);
        } else {
            wlr_log(WLR_ERROR, "%s: protected modeset failed to submit Vulkan pass", wlr->name);
        }
    } else {
        wlr_log(WLR_ERROR, "%s: protected modeset failed to begin Vulkan pass", wlr->name);
    }
    wlr_buffer_unlock(buffer);
    return ok;
}

static bool commit_fallback_mode(struct vela_output *output, struct wlr_output_mode *skip)
{
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
    struct wlr_output *wlr = output->wlr;
    struct wlr_output_mode *preferred = wlr_output_preferred_mode(wlr);
    if (preferred && preferred != skip) {
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_enabled(&state, true);
        wlr_output_state_set_mode(&state, preferred);
        wlr_output_state_set_scale(&state, 1.0f);
        bool ok = commit_mode(output, &state);
        wlr_output_state_finish(&state);
        if (ok) {
            return true;
        }
    }
    struct wlr_output_mode *mode;
    wl_list_for_each(mode, &wlr->modes, link)
    {
        if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
        if ((skip && mode == skip) || (preferred && mode == preferred)) {
            continue;
        }
        struct wlr_output_state state;
        wlr_output_state_init(&state);
        wlr_output_state_set_enabled(&state, true);
        wlr_output_state_set_mode(&state, mode);
        wlr_output_state_set_scale(&state, 1.0f);
        bool ok = commit_mode(output, &state);
        wlr_output_state_finish(&state);
        if (ok) {
            return true;
        }
    }
    return false;
}

// The initial state: what the user chose last time for this monitor (only in
// the real session), otherwise the best mode and the scale from DPI. `saved`
// is NULL when nothing was saved.
static void initial_state(
    struct vela_output *output, const struct vela_saved_output *saved, struct wlr_output_state *state)
{
    struct wlr_output *wlr = output->wlr;
    bool enabled = !saved || saved->enabled;
    wlr_output_state_set_enabled(state, enabled);
    struct wlr_output_mode *saved_mode
        = saved && saved->width > 0 ? find_mode(wlr, saved->width, saved->height, saved->refresh_mhz) : NULL;
    struct wlr_output_mode *mode = saved_mode ? saved_mode : pick_mode(wlr);
    const char *size = getenv("VELA_OUTPUT_SIZE");
    if (!enabled) {
        // A newly detected connector may have no current CRTC mode. Keep
        // the mode available to output management without lighting it up.
        output->startup_mode = mode;
        output->startup_transform = (enum wl_output_transform)saved->transform;
    } else if (mode) {
        wlr_output_state_set_mode(state, mode);
    } else if (size) {
        // An output without modes (nested window, headless): we choose the
        // size, such as VELA_OUTPUT_SIZE=1920x1080, with an optional refresh
        // rate for tests: 1920x1080@144.
        int width = 0;
        int height = 0;
        double hz = 0.0;
        int fields = sscanf(size, "%dx%d@%lf", &width, &height, &hz);
        if (fields >= 2 && width > 0 && height > 0) {
            wlr_output_state_set_custom_mode(state, width, height, fields == 3 ? (int32_t)(hz * 1000.0) : 0);
        }
    }
    if (saved && enabled) {
        wlr_output_state_set_transform(state, (enum wl_output_transform)saved->transform);
    }
    float requested = vela_requested_scale(getenv("VELA_SCALE"), wlr->name);
    if (valid_scale(requested)) {
        wlr_output_state_set_scale(state, requested);
    } else if (saved && valid_scale(saved->scale)) {
        wlr_output_state_set_scale(state, saved->scale);
    } else if (state->committed & WLR_OUTPUT_STATE_MODE) {
        bool fixed = state->mode_type == WLR_OUTPUT_STATE_MODE_FIXED;
        int width = fixed ? state->mode->width : state->custom_mode.width;
        int height = fixed ? state->mode->height : state->custom_mode.height;
        double dpi = 0.0;
        float scale = vela_scale_for_dpi(wlr->phys_width, wlr->phys_height, width, height,
            vela_is_internal_panel(wlr->name), &dpi);
        wlr_output_state_set_scale(state, scale);
        if (dpi > 0.0) {
            wlr_log(WLR_INFO, "%s: %.0f DPI (%d×%d mm), default scale %.0f%%", wlr->name, dpi, wlr->phys_width,
                wlr->phys_height, scale * 100.0);
        }
    }
}

static int handle_latch_timer(int fd, uint32_t mask, void *data);
void vela_server_schedule_frames(struct vela_server *server)
{
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        vela_output_schedule_frame(output);
    }
}

void vela_output_load_settings(struct vela_server *server)
{
    struct vela_config settings;
    vela_config_read(&settings);
    const char *vrr = vela_config_get(&settings, "variable-refresh", "games");
    server->vrr_mode = strcmp(vrr, "always") == 0 ? 2 : strcmp(vrr, "no") == 0 ? 0 : 1;
    const char *env = getenv("VELA_VRR");
    if (env && *env) {
        server->vrr_mode = strcmp(env, "0") == 0 ? 0 : strcmp(env, "1") == 0 ? 2 : server->vrr_mode;
    }
    server->scene->allow_tearing = vela_config_flag(&settings, "tearing", true) && !vela_env_off("VELA_TEARING");
    // auto (default) and yes: when possible. no: always composite.
    bool allow_scanout = strcmp(vela_config_get(&settings, "direct-scanout", "auto"), "no") != 0;
    bool scanout_changed = server->scene->allow_scanout != allow_scanout;
    server->scene->allow_scanout = allow_scanout;
    vela_config_finish(&settings);
    if (scanout_changed) {
        // The fullscreen client may be idle: force a commit to enter/leave
        // scanout immediately instead of waiting for its next surface commit.
        struct vela_output *output;
        wl_list_for_each (output, &server->outputs, link) {
            vela_output_frame_scanout_policy_changed(output->frame);
            vela_output_frame_damage_whole(output->frame);
        }
    } else {
        vela_server_schedule_frames(server);
    }
}

static void handle_frame_event(struct wl_listener *listener, void *data);
static void handle_present(struct wl_listener *listener, void *data);
static void handle_request_state(struct wl_listener *listener, void *data);
static void handle_output_commit(struct wl_listener *listener, void *data);
static void handle_destroy(struct wl_listener *listener, void *data);
static bool start_virtual_vblank(struct vela_output *output);

void vela_output_create(struct vela_server *server, struct wlr_output *wlr)
{
    if (vela_vulkan_terminal_failure(server->vulkan)) return;
    struct vela_output *output = VELA_NEW(struct vela_output);
    output->server = server;
    output->wlr = wlr;
    output->powered = true;
    output->drm_connector = wlr_output_is_drm(wlr);
    output->internal_panel = output->drm_connector && vela_is_internal_panel(wlr->name);
    output->latch_fd = -1;
    output->vblank_fd = -1;
    wl_list_init(&output->link);
    wlr->data = output;
    // Everything drawn on this output goes through Vela's renderer, including
    // what wlroots does (cursor, captures).
    wlr_output_init_render(wlr, server->allocator, server->wlr_renderer);

    char base_key[256];
    char disambiguated_key[320];
    vela_output_key(wlr, base_key, sizeof(base_key));
    snprintf(disambiguated_key, sizeof(disambiguated_key), "%s (%s)", base_key, wlr->name);
    struct vela_saved_output saved_output;
    const struct vela_saved_output *saved = NULL;
    if (server->session) {
        if (vela_output_config_load(disambiguated_key, &saved_output)
            || vela_output_config_load(base_key, &saved_output)) {
            saved = &saved_output;
        }
    }
    bool enabled = !saved || saved->enabled;
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    initial_state(output, saved, &state);
    struct wlr_output_mode *tried_mode =
        (state.committed & WLR_OUTPUT_STATE_MODE) && state.mode_type == WLR_OUTPUT_STATE_MODE_FIXED ? state.mode : NULL;
    // The frame cycle turns VRR on and off (vrr_state).
    if (vela_env_one("VELA_DEBUG_DMABUF")) {
        wlr_log(WLR_INFO, "DMABUF trace: before initial wlr_output_commit_state output=%s committed=0x%x enabled=%d",
            wlr->name, state.committed, state.enabled);
    }
    bool initial_ok = commit_mode(output, &state);
    if (vela_env_one("VELA_DEBUG_DMABUF")) {
        wlr_log(WLR_INFO, "DMABUF trace: after initial wlr_output_commit_state output=%s ok=%d %dx%d",
            wlr->name, initial_ok, wlr->width, wlr->height);
    }
    wlr_output_state_finish(&state);
    if (enabled && !initial_ok && !vela_vulkan_terminal_failure(server->vulkan)) {
        wlr_log(WLR_ERROR, "Output %s: initial modeset failed, trying fallback modes", wlr->name);
        initial_ok = commit_fallback_mode(output, tried_mode);
        if (!initial_ok) {
            output->initial_failed = true;
            enabled = false;
            // Remember a non-overlapping default position so a subsequent
            // enable without explicit coordinates (e.g. wlr-randr --on) lands
            // beside existing outputs instead of overlapping at (0, 0).
            if (!output->has_last_position) {
                int right = 0;
                struct vela_output *existing;
                wl_list_for_each(existing, &server->outputs, link)
                {
                    struct wlr_box ebox = vela_output_box(existing);
                    if (!wlr_box_empty(&ebox) && ebox.x + ebox.width > right) {
                        right = ebox.x + ebox.width;
                    }
                }
                output->has_last_position = true;
                output->last_x = right;
                output->last_y = 0;
            }
            wlr_log(WLR_ERROR, "Output %s: no fallback mode succeeded", wlr->name);
        }
    }
    if (vela_vulkan_terminal_failure(server->vulkan)) {
        wlr->data = NULL;
        free(output);
        return;
    }
    // The commit listener isn't there yet for this first commit.
    if (output->drm_connector) {
        vela_cursor_plane_committed(
            &output->cursor_plane, wlr, server->cursor_allocator, vela_renderer_render_formats(server->renderer));
    }
    if (enabled) {
        wlr_log(WLR_INFO, "Output %s: %dx%d @ %.2f Hz, scale %.2f%s", wlr->name, wlr->width, wlr->height,
            wlr->refresh / 1000.0, wlr->scale, saved ? " (as saved)" : "");
    } else if (!output->initial_failed) {
        wlr_log(WLR_INFO, "Output %s: off, as saved", wlr->name);
    }

    output->frame = vela_output_frame_create(server->scene, server->renderer, wlr, output);
    vela_frame_clock_init(&output->clock);
    output->clock.software = vela_vulkan_is_lavapipe(server->vulkan);
    vela_frame_clock_set_mode_refresh(&output->clock, wlr->refresh);
    // Late latching (§4.3): VELA_LATCH=0 turns it off (drawing starts as soon
    // as the backend says "frame"); VELA_LATCH_MARGIN: minimum margin in ms.
    output->latching = !vela_env_off("VELA_LATCH");
    const char *margin = getenv("VELA_LATCH_MARGIN");
    if (margin && *margin) {
        vela_frame_clock_set_base_margin(&output->clock, (int64_t)(strtod(margin, NULL) * 1e6));
    }
    output->latch_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (output->latch_fd >= 0) {
        output->latch_source = wl_event_loop_add_fd(server->loop, output->latch_fd, WL_EVENT_READABLE,
            handle_latch_timer, output);
    }
    if (!output->latch_source) {
        // Drawing then starts at the backend's frame event.
        if (output->latch_fd >= 0) {
            close(output->latch_fd);
            output->latch_fd = -1;
        }
        output->latching = false;
    }
    wl_list_init(&output->present.link);
    wl_list_init(&output->frame_event.link);
    // Without the virtual vblank, a headless output also follows the
    // backend's frame events.
    if (!wlr_output_is_headless(wlr) || !start_virtual_vblank(output)) {
        vela_listen(&wlr->events.present, &output->present, handle_present);
        vela_listen(&wlr->events.frame, &output->frame_event, handle_frame_event);
    }
    vela_listen(&wlr->events.request_state, &output->request_state, handle_request_state);
    vela_listen(&wlr->events.commit, &output->commit, handle_output_commit);
    vela_listen(&wlr->events.destroy, &output->destroy, handle_destroy);

    // In the list before entering the layout: the layout change notifies the
    // output configuration programs, and this output must already be there.
    wl_list_insert(server->outputs.prev, &output->link);
    vela_sleep_layout_changed(server);
    if (saved && saved->has_position) {
        output->has_preferred_position = true;
        output->preferred_x = saved->x;
        output->preferred_y = saved->y;
        output->has_last_position = true;
        output->last_x = saved->x;
        output->last_y = saved->y;
    }
    vela_output_manager_hotplug(server);
    if (!enabled) {
        // Out of the layout until someone turns it back on.
        vela_output_manager_update(server);
    } else {
        wlr_output_layout_add_auto(server->output_layout, wlr);
    }
    if (wlr_output_is_wl(wlr)) {
        output->nested = vela_nested_create(output);
    }
    output->usable = vela_output_box(output);
    vela_brightness_output_added(output);
    vela_output_schedule_frame(output);
}

// A persisted disabled output is never initialized at creation: its cursor
// swapchain is prepared after its first successful enable.
static void handle_output_commit(struct wl_listener *listener, void *data)
{
    struct vela_output *output = wl_container_of(listener, output, commit);
    const struct wlr_output_event_commit *event = data;
    if (!output->wlr->enabled && (event->state->committed & WLR_OUTPUT_STATE_ENABLED)) {
        // A blanked output counts as black for an in-flight screen lock.
        vela_server_output_rendered(output->server, output);
        // Any non-DPMS disable (commit_head, request_state, backend) drops
        // cached frame elements so disabled outputs never retain stale state.
        if (output->powered && output->frame) {
            vela_output_frame_disable(output->frame);
        }
    }
    if (event->state->committed
        & (WLR_OUTPUT_STATE_ENABLED | WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_SCALE | WLR_OUTPUT_STATE_TRANSFORM)) {
        vela_sleep_layout_changed(output->server);
    }
    if (output->drm_connector) {
        vela_cursor_plane_committed(&output->cursor_plane, output->wlr, output->server->cursor_allocator,
            vela_renderer_render_formats(output->server->renderer));
    }
}

static void update_blanking(struct vela_server *server)
{
    if (!server->lock) return;
    struct vela_output *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        if (!output->powered) {
            server->lock->screens_off = true;
            return;
        }
    }
    server->lock->screens_off = false;
}

static void reset_wake_retries(struct vela_output *output)
{
    if (output->wake_retry) {
        wl_event_source_remove(output->wake_retry);
        output->wake_retry = NULL;
    }
    output->wake_attempts = 0;
    output->wake_after_ns = 0;
}

void vela_output_wake_frame_committed(struct vela_output *output, bool scanout)
{
    reset_wake_retries(output);
    output->wake_frame_pending = false;
    wlr_log(WLR_INFO, "%s: wake %s committed (seq=%u)", output->wlr->name, scanout ? "scanout" : "frame",
        output->wlr->commit_seq);
    if (output->wake_failures) {
        wlr_log(WLR_INFO, "%s: wake frame recovered after %u failure%s", output->wlr->name, output->wake_failures,
            output->wake_failures == 1 ? "" : "s");
    }
}

static void cancel_wake(struct vela_output *output)
{
    reset_wake_retries(output);
    output->wake_present_pending = false;
    output->wake_frame_pending = false;
    output->wake_failures = 0;
    output->wake_reported = 0;
}

void vela_output_clear_blanking(struct vela_output *output)
{
    cancel_wake(output);
    output->powered = true;
    update_blanking(output->server);
}

static void handle_destroy(struct wl_listener *listener, void *data)
{
    struct vela_output *output = wl_container_of(listener, output, destroy);
    struct vela_server *server = output->server;
    // Panels closed, snap preview and magnifier off, the lock no longer waits
    // for black on this output.
    vela_server_output_destroyed(server, output);
    wl_list_remove(&output->link);
    cancel_wake(output);
    if (!output->powered) update_blanking(server);
    vela_sleep_layout_changed(server);
    vela_output_manager_hotplug(server);
    vela_output_manager_update(server);
    output->wlr->data = NULL;
    wl_list_remove(&output->frame_event.link);
    wl_list_remove(&output->present.link);
    wl_list_remove(&output->request_state.link);
    wl_list_remove(&output->commit.link);
    wl_list_remove(&output->destroy.link);
    if (output->vblank_source) {
        wl_event_source_remove(output->vblank_source);
    }
    if (output->vblank_fd >= 0) {
        close(output->vblank_fd);
    }
    if (output->idle_frame) {
        wl_event_source_remove(output->idle_frame);
    }
    if (output->retry_timer) {
        wl_event_source_remove(output->retry_timer);
    }
    if (output->latch_source) {
        wl_event_source_remove(output->latch_source);
    }
    if (output->latch_fd >= 0) {
        close(output->latch_fd);
    }
    vela_nested_destroy(output->nested);
    vela_output_frame_destroy(output->frame);
    free(output);
}

// In the nested backend: the host window was resized.
static void handle_request_state(struct wl_listener *listener, void *data)
{
    struct vela_output *output = wl_container_of(listener, output, request_state);
    const struct wlr_output_event_request_state *event = data;
    const struct wlr_output_state *requested = event->state;
    if (output->nested && (requested->committed & WLR_OUTPUT_STATE_MODE)
        && requested->mode_type == WLR_OUTPUT_STATE_MODE_CUSTOM) {
        vela_nested_resize(output->nested, requested->custom_mode.width, requested->custom_mode.height);
        return;
    }
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_copy(&state, requested);
    vela_output_commit_mode(output, &state);
    wlr_output_state_finish(&state);
}

static void arm_virtual_vblank(struct vela_output *output);

static bool render_frame(struct vela_output *output, struct wlr_output_state *state)
{
    struct wlr_box area = vela_output_box(output);
    struct vela_output_frame *frame = output->frame;
    struct vela_recovery_frame *recovery = vela_recovery_panel_begin_frame(output);
    bool rendered = vela_output_frame_render(frame, area.x, area.y, state);
    // The element list also changes on a failed commit. Only a safe
    // composed buffer can carry the warning to the display.
    if (!rendered || !recovery || !output->wlr->enabled || frame->scanout || !vela_output_frame_safe(frame)) {
        return rendered;
    }
    bool awaiting = vela_recovery_panel_submitted(output, recovery);
    if (awaiting && output->vblank_fd >= 0 && !output->drawing) {
        // A modeset bypasses on_frame's normal virtual presentation.
        output->awaiting = (struct vela_delivery) {
            .seq = output->wlr->commit_seq,
            .committed_at = vela_now_ns(),
            .point = frame->delivered.point,
            .timing_slot = frame->delivered.timing_slot,
        };
        output->awaiting_present = true;
        arm_virtual_vblank(output);
    }
    return rendered;
}

bool vela_output_commit_mode(struct vela_output *output, struct wlr_output_state *state)
{
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
    bool ok = !(output->server->locked && output->drm_connector) && render_frame(output, state);
    if (!ok && !vela_vulkan_terminal_failure(output->server->vulkan)) {
        // A failed render commit may have included a newly rejected gamma LUT.
        // The mode fallback must not re-submit that transform by accident.
        bool reset_gamma = output->frame->gamma_refused
            && (state->committed & WLR_OUTPUT_STATE_COLOR_TRANSFORM);
        if (reset_gamma) {
            wlr_output_state_set_color_transform(state, NULL);
        }
        // Fallback (also to turn the output on or off): wlroots puts an empty
        // buffer, which our damage tracking doesn't know about.
        ok = commit_mode(output, state);
        if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
        if (!ok && reset_gamma) {
            // If clearing the LUT is also refused, still try the mode change.
            // Keep the old LUT marked as applied for a later clear retry.
            state->committed &= ~WLR_OUTPUT_STATE_COLOR_TRANSFORM;
            ok = commit_mode(output, state);
        }
        if (ok) {
            if (state->committed & WLR_OUTPUT_STATE_COLOR_TRANSFORM) {
                // The fallback may have committed a color transform even though
                // the renderer failed earlier. Track what the monitor accepted.
                output->frame->night_gamma_committed = state->color_transform != NULL;
                output->frame->night_clear_needed = false;
                output->frame->night_commit_pending = false;
                output->frame->night_in_gamma = state->color_transform != NULL;
            }
            // A mode/power fallback can replace the primary buffer without
            // passing through the renderer. Its previous scanout is now gone.
            vela_output_frame_external_commit(output->frame);
        } else {
            // No commit reached the output. Keep the old delivered state and
            // request another fully composited frame.
            vela_output_frame_damage_whole(output->frame);
        }
    }
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
    vela_frame_clock_set_mode_refresh(&output->clock, output->wlr->refresh);
    vela_output_arrange_layers(output);
    if (ok && (state->committed & (WLR_OUTPUT_STATE_MODE | WLR_OUTPUT_STATE_ENABLED))) {
        // The DRM gamma capabilities may have changed with the mode/power state.
        // Retry after the mode commit, not while testing the old output state.
        vela_output_frame_retry_night_light(output->frame);
    }
    vela_output_schedule_frame(output);
    return ok;
}

bool vela_output_enable_fallback(struct vela_output *output)
{
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return false;
    struct wlr_output *wlr = output->wlr;
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, true);
    struct wlr_output_mode *mode = output->startup_mode ? output->startup_mode : pick_mode(wlr);
    if (mode) {
        wlr_output_state_set_mode(&state, mode);
    } else if (output->custom_before_off[0] > 0) {
        wlr_output_state_set_custom_mode(
            &state, output->custom_before_off[0], output->custom_before_off[1], output->custom_before_off[2]);
    }
    wlr_output_layout_add_auto(output->server->output_layout, wlr);
    bool ok = vela_output_commit_mode(output, &state);
    wlr_output_state_finish(&state);
    if (!ok) {
        ok = commit_fallback_mode(output, mode);
        if (ok) {
            vela_frame_clock_set_mode_refresh(&output->clock, wlr->refresh);
            vela_output_frame_retry_night_light(output->frame);
            vela_output_schedule_frame(output);
        }
    }
    if (!ok) {
        wlr_output_layout_remove(output->server->output_layout, wlr);
        return false;
    }
    vela_output_clear_blanking(output);
    output->initial_failed = false;
    output->lid_saved.enabled = false;
    output->usable = vela_output_box(output);
    vela_output_arrange_layers(output);
    vela_output_manager_update(output->server);
    vela_scene_changed(output->server->scene);
    wlr_log(WLR_INFO, "Output %s: re-enabled as fallback (no other active output)", wlr->name);
    return true;
}

static int retry_wake(void *data)
{
    struct vela_output *output = data;
    wl_event_source_remove(output->wake_retry);
    output->wake_retry = NULL;
    if (!output->powered) {
        vela_output_set_powered(output, true);
    } else if (output->wake_frame_pending && output->wlr->enabled
        && !vela_vulkan_terminal_failure(output->server->vulkan)) {
        vela_output_schedule_frame(output);
    }
    return 0;
}

static void schedule_wake_retry(struct vela_output *output)
{
    if (vela_vulkan_terminal_failure(output->server->vulkan) || output->wake_retry || output->wake_after_ns) return;
    if (output->wake_attempts < 5) {
        const int delay = 100 << output->wake_attempts;
        output->wake_retry = wl_event_loop_add_timer(output->server->loop, retry_wake, output);
        if (output->wake_retry && wl_event_source_timer_update(output->wake_retry, delay) == 0) {
            ++output->wake_attempts;
            return;
        }
        wlr_log_errno(WLR_ERROR, "%s: cannot schedule wake retry", output->wlr->name);
        reset_wake_retries(output);
    }
    // Leave recovery possible on new input, without reverting to one
    // modeset per pointer event once the last retry has failed.
    output->wake_after_ns = vela_now_ns() + 1600 * VELA_NS_PER_MS;
}

void vela_output_reactivate_locked(struct vela_output *output)
{
    if (!output->server->locked || !output->drm_connector || !output->powered || !output->wlr->enabled) {
        return;
    }
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    bool ok = commit_mode(output, &state);
    wlr_output_state_finish(&state);
    if (ok) {
        vela_output_frame_external_commit(output->frame);
    } else if (!vela_vulkan_terminal_failure(output->server->vulkan)) {
        // Never allow an unprotected fallback modeset to repair a failed
        // wake. Retry using the protected DPMS path even without new input.
        vela_output_set_powered(output, false);
        if (!output->powered) {
            schedule_wake_retry(output);
        }
    }
}

void vela_output_set_powered(struct vela_output *output, bool on)
{
    if (!on && !output->powered) {
        cancel_wake(output);
        return;
    }
    if ((on && output->wake_retry) || vela_vulkan_terminal_failure(output->server->vulkan)) return;
    if (!wlr_output_layout_get(output->server->output_layout, output->wlr)) return;
    if (on && output->wake_after_ns) {
        if (vela_now_ns() < output->wake_after_ns) return;
        reset_wake_retries(output);
        // The modeset succeeded. Fresh input needs only a scene redraw.
        if (output->powered && output->wake_frame_pending && output->wlr->enabled) {
            vela_output_schedule_frame(output);
        }
    }
    if (on == output->powered) return;
    struct wlr_output *wlr = output->wlr;
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    bool ok = false;
    if (!on) {
        output->mode_before_off = wlr->current_mode;
        output->custom_before_off[0] = wlr->width;
        output->custom_before_off[1] = wlr->height;
        output->custom_before_off[2] = wlr->refresh;
        // Mark powered=false before committing so handle_output_commit
        // recognizes this as a DPMS power-off instead of an external disable.
        output->powered = false;
        wlr_output_state_set_enabled(&state, false);
        ok = wlr_output_commit_state(wlr, &state);
        if (ok) {
            // A refused blank still needs the outstanding first scene.
            cancel_wake(output);
            vela_output_frame_external_commit(output->frame);
        } else {
            output->powered = true;
        }
        update_blanking(output->server);
    } else {
        wlr_log(
            WLR_INFO, "%s: wake attempt %d (locked=%d)", wlr->name, output->wake_attempts + 1, output->server->locked);
        wlr_output_state_set_enabled(&state, true);
        if (output->mode_before_off) {
            wlr_output_state_set_mode(&state, output->mode_before_off);
        } else if (output->custom_before_off[0] > 0) {
            wlr_output_state_set_custom_mode(&state, output->custom_before_off[0], output->custom_before_off[1],
                output->custom_before_off[2]);
        }
        ok = vela_output_commit_mode(output, &state);
        if (!ok && !vela_vulkan_terminal_failure(output->server->vulkan)) {
            // Fall back to pick_mode / preferred mode if mode_before_off fails.
            struct wlr_output_mode *fallback = pick_mode(wlr);
            if (fallback && fallback != output->mode_before_off) {
                wlr_log(WLR_INFO, "%s: wake trying fallback mode %dx%d at %d mHz", wlr->name, fallback->width,
                    fallback->height, fallback->refresh);
                struct wlr_output_state retry;
                wlr_output_state_init(&retry);
                wlr_output_state_set_enabled(&retry, true);
                wlr_output_state_set_mode(&retry, fallback);
                ok = vela_output_commit_mode(output, &retry);
                wlr_output_state_finish(&retry);
            }
        }
    }
    wlr_output_state_finish(&state);
    if (!ok) {
        wlr_log(WLR_ERROR, "%s: failed to %s screen", wlr->name, on ? "power on" : "power off");
        if (on) schedule_wake_retry(output);
        return;
    }
    if (on) {
        vela_output_clear_blanking(output);
        output->commit_retries = 0;
        if (output->retry_timer) wl_event_source_timer_update(output->retry_timer, 0);
        output->wake_seq = wlr->commit_seq;
        output->wake_present_pending = true;
        output->wake_frame_pending = true;
        wlr_log(WLR_INFO, "%s: wake modeset committed (seq=%u)", wlr->name, output->wake_seq);
    }
    wlr_log(WLR_INFO, "%s: screen %s", wlr->name, on ? "back on" : "off because idle");
}

// --------------------------------------------------------- the frame cycle --
// The backend says "frame" (at the vblank after a delivery, or at once if the
// output was idle), drawing is planned as late as possible before the vblank,
// and at the right moment it draws (docs/renderer.md §4.3).

static void on_frame_event(struct vela_output *output);
static void on_frame(struct vela_output *output);
struct presentation {
    uint32_t seq;
    int64_t when;
    int64_t refresh;
};

static void collect_costs(struct vela_output *output, const struct presentation *present);

static void handle_idle_frame(void *data)
{
    struct vela_output *output = data;
    output->idle_frame = NULL;
    on_frame_event(output);
}

static void request_frame(struct vela_output *output);

void vela_output_schedule_frame(struct vela_output *output)
{
    if (output->server->ticking) {
        output->animation_requested = true;
    } else {
        output->frame_requested = true;
    }
    request_frame(output);
}

static void request_frame(struct vela_output *output)
{
    // Like wlroots with DRM: if no delivered frame is still waiting for the
    // vblank, "frame" comes at once; otherwise with the page flip.
    // wlr_output_schedule_frame isn't used: it would mark the output as
    // needing a commit even when nothing on it changes (an empty commit, which
    // with DRM blocks until the vblank).
    bool waiting = output->vblank_fd >= 0 ? output->awaiting_present : output->wlr->frame_pending;
    if (!waiting && !output->drawing && !output->latch_armed && !output->idle_frame) {
        output->idle_frame = VELA_MUST(wl_event_loop_add_idle(output->server->loop, handle_idle_frame, output));
    }
}

static void handle_frame_event(struct wl_listener *listener, void *data)
{
    struct vela_output *output = wl_container_of(listener, output, frame_event);
    on_frame_event(output);
}

// A late flip from before the blank must not count. The modeset itself
// may be superseded, so allow a later commit, including across wrap.
static void note_wake_present(struct vela_output *output, uint32_t seq, bool presented)
{
    if (!output->wake_present_pending || seq - output->wake_seq > INT32_MAX) return;
    if (presented) {
        output->wake_present_pending = false;
        wlr_log(WLR_INFO, "%s: first presentation after wake (seq=%u, modeset=%u)", output->wlr->name, seq,
            output->wake_seq);
    } else if (seq == output->wake_seq) {
        wlr_log(WLR_INFO, "%s: wake modeset not presented (seq=%u)", output->wlr->name, seq);
    }
}

static void handle_present(struct wl_listener *listener, void *data)
{
    struct vela_output *output = wl_container_of(listener, output, present);
    const struct wlr_output_event_present *event = data;
    note_wake_present(output, event->commit_seq, event->presented);
    vela_sleep_presented(output, event->commit_seq, event->presented);
    vela_recovery_panel_presented(output, event->commit_seq, event->presented);
    if (event->presented) {
        const struct presentation present = { event->commit_seq, vela_timespec_ns(&event->when), event->refresh };
        collect_costs(output, &present);
    } else {
        vela_frame_clock_reset_reduction(&output->clock);
        collect_costs(output, NULL);
    }
}

static void arm_latch(struct vela_output *output, int64_t when)
{
    const struct itimerspec spec = { .it_value = vela_ns_timespec(when) };
    timerfd_settime(output->latch_fd, TFD_TIMER_ABSTIME, &spec, NULL);
    output->latch_armed = true;
}

static int handle_latch_timer(int fd, uint32_t mask, void *data)
{
    struct vela_output *output = data;
    uint64_t expirations = 0;
    if (read(fd, &expirations, sizeof(expirations)) < 0) {
        return 0;
    }
    output->latch_armed = false;
    on_frame(output);
    return 0;
}

static void on_frame_event(struct vela_output *output)
{
    if (output->latch_armed
        || (!output->frame_requested && !output->animation_requested && !output->wlr->needs_frame)) {
        return; // already planned, or nothing to do
    }
    collect_costs(output, NULL);
    // Tearing (a fullscreen game asking for it), or VRR with a game in direct
    // scanout: its frame goes on screen as soon as it arrives, not at the best
    // moment before a vblank that with VRR isn't fixed.
    const struct vela_frame_delivered *last = &output->frame->delivered;
    if (last->tearing || (last->scanout && output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED)) {
        output->planned = false;
        on_frame(output);
        return;
    }
    int64_t now = vela_now_ns();
    // For the animations alone, after an empty frame, from its vblank: planned
    // from now, an output with nothing to draw while an animation runs
    // elsewhere would draw the same moment again and again until that vblank.
    // A change is planned from now: it may still make that vblank.
    bool animations_only = !output->frame_requested && !output->wlr->needs_frame;
    int64_t from = animations_only && output->empty_until > now ? output->empty_until : now;
    output->plan = vela_frame_clock_plan(&output->clock, from, output->latching);
    output->planned = true;
    if (output->latch_fd >= 0 && output->plan.start - now > 50000) {
        arm_latch(output, output->plan.start);
        return;
    }
    on_frame(output);
}

// VRR according to the user's choice (vela_server.vrr_mode): if it must be
// turned on or off it goes into `state` and true is returned. "games": only
// with a fullscreen app on this output (like KWin's "Automatic": the desktop
// doesn't flicker on monitors that do); "always"; "no".
static bool vrr_state(struct vela_output *output, struct wlr_output_state *state)
{
    if (!output->wlr->enabled) {
        return false;
    }
    struct vela_server *server = output->server;
    bool wanted = server->vrr_mode == 2 || (server->vrr_mode == 1 && vela_views_fullscreen_on(server, output));
    bool enabled = output->wlr->adaptive_sync_status == WLR_OUTPUT_ADAPTIVE_SYNC_ENABLED;
    if (wanted == enabled || (wanted && output->vrr_unsupported)) {
        return false;
    }
    wlr_output_state_set_adaptive_sync_enabled(state, wanted);
    if (!wlr_output_test_state(output->wlr, state)) {
        if (wanted) {
            wlr_log(WLR_INFO, "%s: VRR not supported", output->wlr->name);
            output->vrr_unsupported = true;
        }
        state->committed &= ~WLR_OUTPUT_STATE_ADAPTIVE_SYNC_ENABLED;
        return false;
    }
    wlr_log(WLR_INFO, "%s: VRR %s", output->wlr->name, wanted ? "on" : "off");
    return true;
}

static void log_stats(struct vela_output *output, int64_t now, int64_t margin)
{
    // VELA_STATS=1: statistics even without the verbose log.
    bool requested = vela_env_flag("VELA_STATS");
    struct vela_frame_stats stats;
    if (!vela_frame_clock_take_stats(&output->clock, now, &stats) || stats.fps <= 0.0) {
        return;
    }
    wlr_log(requested ? WLR_INFO : WLR_DEBUG,
        "%s: %.2f fps (period %.3f ms, latency %d vblank); cost %.3f ms + margin %.3f ms; "
        "draw to light %.3f ms; prediction error mean %.3f ms, max %.3f ms; missed vblanks %d",
        output->wlr->name, stats.fps, vela_frame_clock_period(&output->clock) / 1e6, output->clock.latency_frames,
        stats.cost_ms, margin / 1e6, stats.latency_ms, stats.error_mean_ms, stats.error_max_ms, stats.missed);
    if (requested && output->breakdown_count > 0) {
        const double n = output->breakdown_count;
        const double *sum = output->breakdown_sum;
        const double *max = output->breakdown_max;
        wlr_log(WLR_INFO,
            "%s: mean (max) late wakeup %.3f (%.3f) ms, CPU %.3f (%.3f) ms, "
            "GPU wait %.3f (%.3f) ms, GPU work %.3f (%.3f) ms",
            output->wlr->name, sum[0] / n, max[0], sum[1] / n, max[1], sum[2] / n, max[2], sum[3] / n, max[3]);
    }
    memset(output->breakdown_sum, 0, sizeof(output->breakdown_sum));
    memset(output->breakdown_max, 0, sizeof(output->breakdown_max));
    output->breakdown_count = 0;
}

static int handle_commit_retry(void *data)
{
    struct vela_output *output = data;
    if (output->wlr->enabled && output->powered) {
        vela_output_schedule_frame(output);
    }
    return 0;
}

static void on_frame(struct vela_output *output)
{
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return;
    // A page flip still in progress (such as after a mode change): its "frame"
    // event will call us back.
    if (output->vblank_fd < 0 && output->wlr->frame_pending) {
        output->planned = false;
        return;
    }
    int64_t now = vela_now_ns();
    struct vela_frame_plan plan = output->planned ? output->plan : vela_frame_clock_plan(&output->clock, now, false);
    output->planned = false;
    output->frame_requested = false;
    output->animation_requested = false;

    // First every animation advances to the moment this frame will become
    // light (docs/renderer.md §4.2), then it draws.
    if (vela_motion_logger) {
        wlr_log(WLR_INFO, "animation: frame %s present %.6f wall %.6f", output->wlr->name, plan.present / 1e6,
            now / 1e6);
    }
    output->drawing = true;
    vela_server_animate(output->server, plan.present);

    // VRR to turn on or off goes into this frame's commit.
    struct wlr_output_state vrr;
    wlr_output_state_init(&vrr);
    bool vrr_change = vrr_state(output, &vrr);
    bool rendered = render_frame(output, vrr_change ? &vrr : NULL);
    wlr_output_state_finish(&vrr);
    output->drawing = false;
    if (vela_vulkan_terminal_failure(output->server->vulkan)) return;
    if (!rendered && output->frame->commit_failed) {
        vela_frame_clock_reset_reduction(&output->clock);
    }
    output->empty_until = rendered ? 0 : plan.deadline;
    // A redraw driven by damage can recover early, but a failed redraw
    // must not use up or postpone the first frame's retry budget.
    bool failed = !rendered && output->frame->commit_failed && output->wlr->enabled && output->powered;
    if (failed && output->wake_frame_pending) schedule_wake_retry(output);
    if (!rendered && (output->frame_requested || output->animation_requested)) {
        request_frame(output); // nothing delivered: no vblank will ask
    } else if (failed && !output->wake_frame_pending && output->commit_retries < 5) {
        if (!output->retry_timer) {
            output->retry_timer = wl_event_loop_add_timer(output->server->loop, handle_commit_retry, output);
        }
        if (output->retry_timer) {
            ++output->commit_retries;
            wl_event_source_timer_update(output->retry_timer, 100);
        }
    }
    if (rendered) {
        output->commit_retries = 0;
        if (output->retry_timer) {
            wl_event_source_timer_update(output->retry_timer, 0);
        }
        // A frame that hit a failed region operation may show stale pixels:
        // the lock waits for the whole redraw that follows it.
        if (vela_output_frame_safe(output->frame)) {
            vela_server_output_rendered(output->server, output);
            vela_sleep_rendered(output);
        }
        const struct vela_frame_delivered *delivered = &output->frame->delivered;
        struct vela_delivery delivery = {
            output->wlr->commit_seq,
            plan.start,
            now,
            vela_now_ns(),
            delivered->point,
            delivered->timing_slot,
            plan.reference_budget,
        };
        vela_frame_clock_committed(&output->clock, output->wlr->commit_seq, plan.start, plan.present);
        if (output->delivery_count == VELA_OUTPUT_DELIVERIES) {
            memmove(&output->deliveries[0], &output->deliveries[1],
                (VELA_OUTPUT_DELIVERIES - 1) * sizeof(output->deliveries[0]));
            --output->delivery_count;
        }
        output->deliveries[output->delivery_count++] = delivery;
        // With the virtual vblank the frame shows at the first beat when it's
        // ready.
        if (output->vblank_fd >= 0) {
            output->awaiting = delivery;
            output->awaiting_present = true;
            arm_virtual_vblank(output);
        }
    }

    if (output->wlr->enabled) {
        struct timespec when;
        clock_gettime(CLOCK_MONOTONIC, &when);
        vela_output_frame_send_frame_done(output->frame, &when);
    }
    log_stats(output, now, plan.margin);
}

// When the frame was ready: commit done and GPU finished. false if not known
// yet.
static bool ready_time(
    struct vela_output *output, const struct vela_delivery *delivery, int64_t *when, struct vela_gpu_timing *timing)
{
    timing->absolute = false;
    if (delivery->point == 0) {
        *when = delivery->committed_at;
        return true;
    }
    struct vela_renderer *renderer = output->server->renderer;
    if (vela_renderer_read_timing(renderer, delivery->timing_slot, delivery->point, timing)) {
        // Without calibrated timestamps only how long the GPU worked is known:
        // it's assumed to have started at the commit.
        *when = timing->absolute ? (delivery->committed_at > timing->end_ns ? delivery->committed_at : timing->end_ns)
                                 : delivery->committed_at + timing->end_ns;
        return true;
    }
    if (delivery->point <= vela_renderer_completed(renderer)) {
        *when = delivery->committed_at; // finished, but not measured
        return true;
    }
    return false;
}

static void breakdown_add(struct vela_output *output, int i, double ms)
{
    output->breakdown_sum[i] += ms;
    if (ms > output->breakdown_max[i]) {
        output->breakdown_max[i] = ms;
    }
}

// The cost of frames already delivered, as soon as the GPU has finished them.
static void collect_costs(struct vela_output *output, const struct presentation *present)
{
    int64_t costs[VELA_OUTPUT_DELIVERIES];
    int count = 0;
    int64_t now = vela_now_ns();
    int64_t slack = 0;
    int kept = 0;
    for (int i = 0; i < output->delivery_count; ++i) {
        const struct vela_delivery *delivery = &output->deliveries[i];
        int64_t ready = 0;
        struct vela_gpu_timing timing;
        if (ready_time(output, delivery, &ready, &timing)) {
            int64_t cost = ready - delivery->start;
            costs[count++] = cost;
            // Compare with this delivery's unreduced budget so the clock
            // doesn't chase its own adjustments. Estimates only inform cost.
            if (present && delivery->seq == present->seq && delivery->reference_budget > 0 && timing.absolute
                && timing.start_ns >= delivery->start && timing.end_ns >= timing.start_ns) {
                slack = delivery->reference_budget - cost;
            }
            breakdown_add(output, 0, (double)(delivery->woke_at - delivery->start) / 1e6);
            breakdown_add(output, 1, (double)(delivery->committed_at - delivery->woke_at) / 1e6);
            if (timing.absolute) {
                breakdown_add(output, 2, (double)(timing.start_ns - delivery->committed_at) / 1e6);
                breakdown_add(output, 3, (double)(timing.end_ns - timing.start_ns) / 1e6);
            }
            ++output->breakdown_count;
            continue;
        }
        if (now - delivery->committed_at > VELA_NS_PER_SEC) {
            continue; // measurement lost
        }
        output->deliveries[kept++] = *delivery;
    }
    output->delivery_count = kept;
    // Classify a miss with the previous cost history. Including the
    // overrun itself can make a slow frame look like backend latency.
    if (present) {
        vela_frame_clock_presented(&output->clock, present->seq, present->when, present->refresh, slack);
    }
    for (int i = 0; i < count; ++i) {
        vela_frame_clock_add_cost(&output->clock, now, costs[i]);
    }
}

// ------------------------------------------------------------ virtual vblank --
// Headless output: a virtual vblank exact to the nanosecond, to test any
// refresh rate (the wlroots headless backend timer works in milliseconds and
// has no vblank). It beats only when a delivered frame is waiting to show; a
// frame shows at the first vblank when it's ready (the GPU must have finished
// too), as on a real output.

static int handle_virtual_vblank(int fd, uint32_t mask, void *data);

static bool start_virtual_vblank(struct vela_output *output)
{
    output->vblank_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    if (output->vblank_fd >= 0) {
        output->vblank_source = wl_event_loop_add_fd(output->server->loop, output->vblank_fd, WL_EVENT_READABLE,
            handle_virtual_vblank, output);
    }
    if (!output->vblank_source) {
        wlr_log_errno(WLR_ERROR, "%s: no virtual vblank, frames follow the backend", output->wlr->name);
        if (output->vblank_fd >= 0) {
            close(output->vblank_fd);
            output->vblank_fd = -1;
        }
        return false;
    }
    output->last_vblank = vela_now_ns();
    wlr_log(WLR_INFO, "%s: virtual vblank every %.3f ms", output->wlr->name,
        vela_frame_clock_period(&output->clock) / 1e6);
    return true;
}

// The next vblank on the exact grid (last vblank + multiples of the period),
// even if the timer stayed idle for long.
static void arm_virtual_vblank(struct vela_output *output)
{
    if (output->vblank_armed || output->vblank_fd < 0) {
        return;
    }
    int64_t period = vela_frame_clock_period(&output->clock);
    int64_t now = vela_now_ns();
    int64_t next = output->last_vblank + period;
    if (next <= now) {
        next = output->last_vblank + ((now - output->last_vblank) / period + 1) * period;
    }
    const struct itimerspec when = { .it_value = vela_ns_timespec(next) };
    timerfd_settime(output->vblank_fd, TFD_TIMER_ABSTIME, &when, NULL);
    output->vblank_armed = true;
}

// Let a headless test deliver input between the warning commit and its
// presentation. Keep dispatching events while the private marker exists.
static bool hold_recovery_for_test(struct vela_output *output, uint32_t seq)
{
    struct vela_recovery_frame *frame = &output->recovery[seq % VELA_FRAME_PENDING_SLOTS];
    if (frame->seq != seq || !frame->labels.warning || !frame->labels.caption || !vela_env_one("VELA_TEST_FAULTS")) {
        return false;
    }
    const char *path = getenv("VELA_TEST_HOLD_RECOVERY_PRESENT_FILE");
    if (!path || !*path || access(path, F_OK) != 0) {
        return false;
    }
    if (!frame->held_for_test) {
        frame->held_for_test = true;
        wlr_log(WLR_INFO, "%s: holding recovery warning before presentation", output->wlr->name);
    }
    return true;
}

static int handle_virtual_vblank(int fd, uint32_t mask, void *data)
{
    struct vela_output *output = data;
    uint64_t expirations = 0;
    if (read(fd, &expirations, sizeof(expirations)) < 0) {
        return 0;
    }
    output->vblank_armed = false;
    int64_t period = vela_frame_clock_period(&output->clock);
    int64_t now = vela_now_ns();
    // The last vblank of the grid that has passed (the timer can wake us
    // late).
    int64_t anchor = output->last_vblank;
    int64_t steps = (now - anchor) / period;
    int64_t vblank = anchor + (steps > 1 ? steps : 1) * period;
    output->last_vblank = vblank;

    if (output->awaiting_present) {
        // The frame shows at the first vblank when it was ready: commit done
        // and GPU finished. If it isn't yet, the previous one stays on screen
        // and we try again at the next beat (missed vblank).
        int64_t ready = 0;
        struct vela_gpu_timing timing;
        if (!ready_time(output, &output->awaiting, &ready, &timing)) {
            arm_virtual_vblank(output);
            return 0;
        }
        int64_t late = ready - anchor > 0 ? ready - anchor : 0;
        int64_t periods = (late + period - 1) / period;
        int64_t shown_at = anchor + (periods > 1 ? periods : 1) * period;
        if (shown_at > vblank) {
            arm_virtual_vblank(output);
            return 0;
        }
        const struct presentation present = { output->awaiting.seq, shown_at, period };
        // A modeset or power change may have replaced the waiting buffer.
        bool shown = output->powered && output->wlr->enabled && output->wlr->commit_seq == present.seq;
        if (shown && hold_recovery_for_test(output, present.seq)) {
            arm_virtual_vblank(output);
            return 0;
        }
        note_wake_present(output, present.seq, shown);
        vela_recovery_panel_presented(output, present.seq, shown);
        collect_costs(output, &present);
        output->awaiting_present = false;
    }
    // Like DRM's "frame" event at the vblank after a delivery.
    on_frame_event(output);
    return 0;
}

// ------------------------------------------------ areas in physical pixels --

struct wlr_box vela_output_box(const struct vela_output *output)
{
    struct wlr_box box = { 0 };
    wlr_output_layout_get_box(output->server->output_layout, output->wlr, &box);
    return box;
}

struct vela_area vela_output_from_physical(const struct vela_output *output, struct wlr_box physical)
{
    struct wlr_box full = vela_output_box(output);
    double scale = output->wlr->scale;
    return (struct vela_area) { full.x + physical.x / scale, full.y + physical.y / scale, physical.width / scale,
        physical.height / scale };
}

struct vela_area vela_output_full_area(const struct vela_output *output)
{
    int width = 0;
    int height = 0;
    wlr_output_transformed_resolution(output->wlr, &width, &height);
    return vela_output_from_physical(output, (struct wlr_box) { 0, 0, width, height });
}

// The area free of panels in output pixels: edges touching the output's stay
// exactly on its pixels.
struct wlr_box vela_output_physical_usable(const struct vela_output *output)
{
    struct wlr_box full = vela_output_box(output);
    const struct wlr_box *usable = &output->usable;
    int width = 0;
    int height = 0;
    wlr_output_transformed_resolution(output->wlr, &width, &height);
    double scale = output->wlr->scale;
    int x1 = vela_physical_edge(usable->x, full.x, full.x + full.width, width, scale);
    int x2 = vela_physical_edge(usable->x + usable->width, full.x, full.x + full.width, width, scale);
    int y1 = vela_physical_edge(usable->y, full.y, full.y + full.height, height, scale);
    int y2 = vela_physical_edge(usable->y + usable->height, full.y, full.y + full.height, height, scale);
    return (struct wlr_box) { x1, y1, x2 > x1 ? x2 - x1 : 0, y2 > y1 ? y2 - y1 : 0 };
}

struct vela_area vela_output_usable_area(const struct vela_output *output)
{
    return vela_output_from_physical(output, vela_output_physical_usable(output));
}

// An output edge without another output next to it: what spills over there
// isn't seen.
static bool open_at(const struct vela_output *output, double lx, double ly)
{
    return !wlr_output_layout_output_at(output->server->output_layout, lx, ly);
}

// The client draws a buffer of round(size × scale) pixels
// (fractional-scale-v1, scale in 120ths): for each axis we look for the
// logical size that gives exactly the area's pixels.
struct vela_placement vela_output_place(const struct vela_output *output, struct vela_area area)
{
    struct wlr_box full = vela_output_box(output);
    int screen_width = 0;
    int screen_height = 0;
    wlr_output_transformed_resolution(output->wlr, &screen_width, &screen_height);
    double scale = output->wlr->scale;
    double mid_x = full.x + full.width / 2.0;
    double mid_y = full.y + full.height / 2.0;

    int px = (int)lround((area.x - full.x) * scale);
    int py = (int)lround((area.y - full.y) * scale);
    int pw = (int)lround(area.width * scale);
    int ph = (int)lround(area.height * scale);
    struct vela_axis x = vela_place_axis(px, pw, screen_width, scale, open_at(output, full.x - 0.5, mid_y),
        open_at(output, full.x + full.width + 0.5, mid_y));
    struct vela_axis y = vela_place_axis(py, ph, screen_height, scale, open_at(output, mid_x, full.y - 0.5),
        open_at(output, mid_x, full.y + full.height + 0.5));
    return (struct vela_placement) { full.x + x.offset, full.y + y.offset, x.size, y.size };
}

void vela_output_arrange_layers(struct vela_output *output)
{
    struct wlr_box full = vela_output_box(output);
    struct wlr_box area = full;
    vela_layers_configure(output->server, output, &full, &area);
    bool changed = area.x != output->usable.x || area.y != output->usable.y || area.width != output->usable.width
        || area.height != output->usable.height;
    output->usable = area;
    if (changed) {
        vela_views_usable_changed(output->server, output);
    }
}

struct vela_output *vela_output_at(const struct vela_server *server, double lx, double ly)
{
    struct wlr_output *wlr = wlr_output_layout_output_at(server->output_layout, lx, ly);
    return wlr ? wlr->data : NULL;
}

struct vela_output *vela_output_named(const struct vela_server *server, const char *name)
{
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        if (name && strcmp(output->wlr->name, name) == 0) {
            return output;
        }
    }
    return NULL;
}

struct wlr_box vela_output_fit(const struct vela_output *output, struct wlr_box frame)
{
    const struct wlr_box *area = &output->usable;
    frame.width = vela_min(frame.width, area->width);
    frame.height = vela_min(frame.height, area->height);
    frame.x = vela_clamp(frame.x, area->x, area->x + area->width - frame.width);
    frame.y = vela_clamp(frame.y, area->y, area->y + area->height - frame.height);
    return frame;
}

struct vela_output *vela_output_under_cursor(const struct vela_server *server)
{
    struct vela_output *output = vela_output_at(server, server->cursor->x, server->cursor->y);
    if (output || wl_list_empty(&server->outputs)) {
        return output;
    }
    return wl_container_of(server->outputs.next, output, link);
}
