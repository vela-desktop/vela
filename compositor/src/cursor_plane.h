// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef VELA_CURSOR_PLANE_H
#define VELA_CURSOR_PLANE_H

// The hardware cursor of a DRM output (docs/renderer.md, "Hardware cursor"):
// the dedicated cursor swapchain, and which cursor the output shows.

#include <stdbool.h>
#include <wlr/render/allocator.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/types/wlr_output.h>

enum vela_cursor_shown {
    VELA_CURSOR_SHOWN_NONE, // no visible cursor on this output, or the output is off
    VELA_CURSOR_SHOWN_HARDWARE, // on the cursor plane
    VELA_CURSOR_SHOWN_SOFTWARE, // drawn into the frame
};

struct vela_cursor_plane {
    bool setup_attempted; // since the output was last turned on
    enum vela_cursor_shown logged; // the last hardware/software mode written to the log
};

// After each successful commit of a DRM output, and once after its first
// commit: the first commit with the output on installs the dedicated cursor
// swapchain (replacing the one wlroots makes with the ordinary allocator
// while the output is off), and a change between hardware and software
// cursor is written to the log. cursor_allocator may be NULL (none).
void vela_cursor_plane_committed(struct vela_cursor_plane *plane, struct wlr_output *wlr,
    struct wlr_allocator *cursor_allocator, const struct wlr_drm_format_set *render_formats);

enum vela_cursor_shown vela_cursor_shown(const struct wlr_output *wlr);
// "none", "hardware" or "software".
const char *vela_cursor_shown_name(enum vela_cursor_shown mode);
// Where the output's cursor buffers come from: "dedicated" (the cursor
// allocator), "ordinary" (wlroots' own swapchain) or "none".
const char *vela_cursor_buffers_name(const struct wlr_output *wlr, const struct wlr_allocator *cursor_allocator);

#endif
