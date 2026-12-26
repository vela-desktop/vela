// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "cursor_plane.h"

#include "render/cursor_policy.h"

#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/swapchain.h>
#include <wlr/util/log.h>

// wlroots uses the output allocator for both cursor and primary buffers, and
// doesn't tell the allocator which it is requesting. Supply a *dedicated*
// cursor swapchain only when the DRM backend exposes an unambiguous, fixed
// cursor format/size. This preserves the ordinary allocator for captures and
// primary buffers, even small LINEAR buffers.
static void prepare_swapchain(
    struct wlr_output *wlr, struct wlr_allocator *cursor_allocator, const struct wlr_drm_format_set *render_formats)
{
    if (!cursor_allocator || !wlr->impl->set_cursor || !wlr->impl->get_cursor_sizes || !wlr->impl->get_cursor_formats
        || vela_cursor_swapchain_is_dedicated(wlr->cursor_swapchain, cursor_allocator)) {
        return;
    }

    size_t count = 0;
    const struct wlr_output_cursor_size *sizes = wlr->impl->get_cursor_sizes(wlr, &count);
    const struct wlr_drm_format_set *formats = wlr->impl->get_cursor_formats(wlr, WLR_BUFFER_CAP_DMABUF);
    bool plane_linear = formats && wlr_drm_format_set_has(formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    bool vulkan_linear =
        render_formats && wlr_drm_format_set_has(render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    int width = sizes && count == 1 ? sizes[0].width : 0;
    int height = sizes && count == 1 ? sizes[0].height : 0;
    if (!vela_cursor_swapchain_eligible(true, formats != NULL, count, width, height, plane_linear, vulkan_linear)) {
        return;
    }

    uint64_t linear = DRM_FORMAT_MOD_LINEAR;
    const struct wlr_drm_format format = vela_cursor_swapchain_format(&linear);
    struct wlr_swapchain *swapchain = wlr_swapchain_create(cursor_allocator, width, height, &format);
    if (!swapchain) {
        return; // wlroots keeps its ordinary software cursor fallback
    }

    // Buffers are allocated lazily and individually validated by the cursor
    // allocator's Vulkan import probe. A transient failure causes software
    // fallback for that update, but a later cursor update can try again.
    // wlroots drops the cursor swapchain when the output is turned off, and a
    // cursor update while it is off makes a new one with the ordinary
    // allocator: ours replaces it once the output is on again. The buffer on
    // the cursor plane stays alive, locked by the backend.
    bool replaced = wlr->cursor_swapchain != NULL;
    wlr_swapchain_destroy(wlr->cursor_swapchain);
    wlr->cursor_swapchain = swapchain;
    wlr_log(WLR_INFO, "Output %s: prepared %dx%d ARGB8888 LINEAR hardware cursor buffers%s", wlr->name, width, height,
        replaced ? " (replacing the ordinary ones)" : "");
}

enum vela_cursor_shown vela_cursor_shown(const struct wlr_output *wlr)
{
    // Turning an output off leaves its cursors visible in wlroots: an output
    // that is off shows none.
    if (!wlr->enabled) {
        return VELA_CURSOR_SHOWN_NONE;
    }
    const struct wlr_output_cursor *cursor;
    wl_list_for_each(cursor, &wlr->cursors, link)
    {
        if (cursor->enabled && cursor->visible) {
            return cursor == wlr->hardware_cursor ? VELA_CURSOR_SHOWN_HARDWARE : VELA_CURSOR_SHOWN_SOFTWARE;
        }
    }
    return VELA_CURSOR_SHOWN_NONE;
}

const char *vela_cursor_shown_name(enum vela_cursor_shown mode)
{
    switch (mode) {
    case VELA_CURSOR_SHOWN_HARDWARE: return "hardware";
    case VELA_CURSOR_SHOWN_SOFTWARE: return "software";
    case VELA_CURSOR_SHOWN_NONE: break;
    }
    return "none";
}

const char *vela_cursor_buffers_name(const struct wlr_output *wlr, const struct wlr_allocator *cursor_allocator)
{
    if (!wlr->cursor_swapchain) {
        return "none";
    }
    return vela_cursor_swapchain_is_dedicated(wlr->cursor_swapchain, cursor_allocator) ? "dedicated" : "ordinary";
}

// Only changes between hardware and software are written: a cursor that
// leaves the output or hides doesn't count, so moving between monitors
// stays quiet. The allocator logs why a buffer was refused.
static void note_mode(
    struct vela_cursor_plane *plane, struct wlr_output *wlr, const struct wlr_allocator *cursor_allocator)
{
    enum vela_cursor_shown mode = vela_cursor_shown(wlr);
    if (mode == VELA_CURSOR_SHOWN_NONE || mode == plane->logged) {
        return;
    }
    const char *reason = "";
    if (mode == VELA_CURSOR_SHOWN_SOFTWARE) {
        reason = wlr->software_cursor_locks > 0 ? " (asked by Vela: color filter or capture)"
            : !wlr->impl->set_cursor            ? " (no cursor plane)"
                                                : " (no hardware cursor buffer)";
    }
    const char *buffers = wlr->cursor_swapchain ? vela_cursor_buffers_name(wlr, cursor_allocator) : "no";
    wlr_log(WLR_INFO, "Output %s: %s cursor%s, %s cursor buffers", wlr->name, vela_cursor_shown_name(mode), reason,
        buffers);
    plane->logged = mode;
}

void vela_cursor_plane_committed(struct vela_cursor_plane *plane, struct wlr_output *wlr,
    struct wlr_allocator *cursor_allocator, const struct wlr_drm_format_set *render_formats)
{
    // Query the committed DRM/CRTC cursor plane, not an unconfigured output;
    // after the first commit with the output on, not on every frame.
    if (!wlr->enabled) {
        plane->setup_attempted = false;
        return;
    }
    if (!plane->setup_attempted) {
        plane->setup_attempted = true;
        prepare_swapchain(wlr, cursor_allocator, render_formats);
    }
    note_mode(plane, wlr, cursor_allocator);
}
