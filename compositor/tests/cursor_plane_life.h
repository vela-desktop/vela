// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef VELA_TESTS_CURSOR_PLANE_LIFE_H
#define VELA_TESTS_CURSOR_PLANE_LIFE_H

// The cursor plane's life on an output with a cursor plane (a fake DRM
// output on the real wlroots), shared by the test on the real GPU
// (cursor_allocator_test.c) and the one without a GPU (cursor_plane_test.c):
// the dedicated swapchain from the first commit, the hardware cursor, the
// output turned off, a cursor update while it is off (wlroots makes its own
// swapchain with the ordinary allocator), back on (the dedicated one
// replaces it), a software lock; and what the log and the state say about
// each. Whether wlroots' own swapchain could make a buffer while the output
// was off depends on the driver, so the life holds either way.

#include "cursor_plane.h"
#include "image.h"
#include "render/pixel_buffer.h"

#include <drm_fourcc.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/allocator.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>

static int failures;

// The INFO lines since the last clear_log(), to check what Vela writes.
static char log_lines[4096];

static void collect_log(enum wlr_log_importance importance, const char *format, va_list args)
{
    if (importance > WLR_INFO) {
        return;
    }
    size_t used = strlen(log_lines);
    if (used + 2 < sizeof(log_lines)) {
        va_list copy;
        va_copy(copy, args);
        vsnprintf(log_lines + used, sizeof(log_lines) - used - 1, format, copy);
        va_end(copy);
        strcat(log_lines, "\n");
    }
    if (importance == WLR_ERROR) {
        vfprintf(stderr, format, args);
        fputc('\n', stderr);
    }
}

static void clear_log(void)
{
    log_lines[0] = '\0';
}

static void expect(bool ok, const char *what)
{
    if (!ok) {
        fprintf(stderr, "cursor plane: %s\n--- log:\n%s---\n", what, log_lines);
        ++failures;
    }
}

// An output with a cursor plane like the DRM backend's: ARGB8888 LINEAR, one
// 64x64 size (two with cursor_sizes = 2). The plane keeps its buffer locked,
// as the backend does.
struct fake_output {
    struct wlr_output base;
    struct wlr_drm_format_set cursor_formats;
    struct wlr_buffer *on_plane;
    size_t cursor_sizes;
};

static bool fake_set_cursor(struct wlr_output *wlr, struct wlr_buffer *buffer, int hotspot_x, int hotspot_y)
{
    struct fake_output *fake = wl_container_of(wlr, fake, base);
    wlr_buffer_unlock(fake->on_plane);
    fake->on_plane = buffer ? wlr_buffer_lock(buffer) : NULL;
    return true;
}

static bool fake_move_cursor(struct wlr_output *wlr, int x, int y)
{
    return true;
}

static bool fake_commit(struct wlr_output *wlr, const struct wlr_output_state *state)
{
    return true;
}

static const struct wlr_drm_format_set *fake_cursor_formats(struct wlr_output *wlr, uint32_t buffer_caps)
{
    struct fake_output *fake = wl_container_of(wlr, fake, base);
    return &fake->cursor_formats;
}

static const struct wlr_output_cursor_size *fake_cursor_sizes(struct wlr_output *wlr, size_t *len)
{
    struct fake_output *fake = wl_container_of(wlr, fake, base);
    static const struct wlr_output_cursor_size sizes[] = { { 64, 64 }, { 128, 128 } };
    *len = fake->cursor_sizes;
    return sizes;
}

static void fake_destroy(struct wlr_output *wlr)
{
    struct fake_output *fake = wl_container_of(wlr, fake, base);
    wlr_output_finish(wlr); // as a backend does: wlr_output_destroy() leaves it to us
    wlr_buffer_unlock(fake->on_plane);
    wlr_drm_format_set_finish(&fake->cursor_formats);
    free(fake);
}

static const struct wlr_output_impl fake_impl = {
    .set_cursor = fake_set_cursor,
    .move_cursor = fake_move_cursor,
    .commit = fake_commit,
    .get_cursor_formats = fake_cursor_formats,
    .get_cursor_sizes = fake_cursor_sizes,
    .destroy = fake_destroy,
};

static struct fake_output *fake_output_create(
    struct wlr_backend *backend, struct wl_event_loop *loop, const struct wlr_output_impl *impl, const char *name)
{
    struct fake_output *fake = calloc(1, sizeof(*fake));
    fake->cursor_sizes = 1;
    wlr_drm_format_set_add(&fake->cursor_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    struct wlr_output_state initial;
    wlr_output_state_init(&initial);
    wlr_output_init(&fake->base, backend, impl, loop, &initial);
    wlr_output_state_finish(&initial);
    wlr_output_set_name(&fake->base, name);
    return fake;
}

static bool commit_enabled(struct wlr_output *wlr, bool enabled)
{
    struct wlr_output_state state;
    wlr_output_state_init(&state);
    wlr_output_state_set_enabled(&state, enabled);
    if (enabled) {
        wlr_output_state_set_custom_mode(&state, 256, 256, 60000);
    }
    bool ok = wlr_output_commit_state(wlr, &state);
    wlr_output_state_finish(&state);
    return ok;
}

static bool set_cursor_image(struct wlr_output_cursor *cursor)
{
    struct vela_image image = { .width = 32, .height = 32 };
    struct wlr_buffer *buffer = vela_pixel_buffer_create(&image);
    bool ok = wlr_output_cursor_set_buffer(cursor, buffer, 1, 1);
    wlr_buffer_drop(buffer);
    return ok;
}

static void cursor_plane_life(struct wl_display *display, struct wlr_renderer *renderer, struct wlr_allocator *ordinary,
    struct wlr_allocator *dedicated, const struct wlr_drm_format_set *render_formats)
{
    struct wl_event_loop *loop = wl_display_get_event_loop(display);
    struct wlr_backend *backend = wlr_headless_backend_create(loop);
    struct fake_output *fake = fake_output_create(backend, loop, &fake_impl, "FAKE-1");
    struct wlr_output *wlr = &fake->base;
    expect(wlr_output_init_render(wlr, ordinary, renderer), "wlr_output_init_render");
    struct vela_cursor_plane plane = { 0 };
    struct wlr_output_cursor *cursor = wlr_output_cursor_create(wlr);

    // On: the first commit installs the dedicated swapchain.
    clear_log();
    expect(commit_enabled(wlr, true), "turning the output on");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(!strcmp(vela_cursor_buffers_name(wlr, dedicated), "dedicated"), "dedicated swapchain at the first commit");
    expect(strstr(log_lines, "FAKE-1: prepared 64x64") && !strstr(log_lines, "replacing"),
        "the log names the prepared cursor buffers");

    // A cursor image: on the plane, drawn into a dedicated buffer.
    clear_log();
    wlr_output_cursor_move(cursor, 10, 10);
    expect(set_cursor_image(cursor), "setting the cursor image");
    expect(wlr->hardware_cursor == cursor && fake->on_plane, "the cursor is on the plane");
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_HARDWARE, "state: hardware cursor");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(strstr(log_lines, "FAKE-1: hardware cursor, dedicated cursor buffers") != NULL,
        "the log says the cursor is in hardware");
    // Said once, not at every commit.
    clear_log();
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(log_lines[0] == '\0', "no new line while nothing changes");

    // Off: wlroots drops the cursor swapchain.
    expect(commit_enabled(wlr, false), "turning the output off");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(wlr->cursor_swapchain == NULL, "wlroots drops the cursor swapchain when the output is off");
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_NONE, "state: no cursor on an output that is off");

    // The cursor changes while the output is off (the lock screen): wlroots
    // makes its own swapchain with the ordinary allocator.
    expect(set_cursor_image(cursor), "setting the cursor image while off");
    expect(!strcmp(vela_cursor_buffers_name(wlr, dedicated), "ordinary"),
        "wlroots made an ordinary swapchain while the output was off");
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_NONE, "state: still no cursor after an image while off");

    // Back on: the dedicated swapchain replaces it, and the next image uses it.
    clear_log();
    expect(commit_enabled(wlr, true), "turning the output back on");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(!strcmp(vela_cursor_buffers_name(wlr, dedicated), "dedicated"),
        "dedicated swapchain after the output is back on");
    expect(strstr(log_lines, "(replacing the ordinary ones)") != NULL, "the log says the ordinary ones were replaced");
    expect(set_cursor_image(cursor) && wlr->hardware_cursor == cursor, "the cursor is on the plane again");
    expect(wlr->cursor_swapchain && wlr->cursor_swapchain->allocator == dedicated, "drawn into a dedicated buffer");
    // The next frame's commit notes it. Where the ordinary allocator refused
    // the image set while off, the commit above found the cursor in software,
    // and without this one the software lock below would be no change.
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_HARDWARE, "state: hardware cursor again");

    // A software lock (the color filter in drawing, a capture with cursors).
    clear_log();
    wlr_output_lock_software_cursors(wlr, true);
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_SOFTWARE, "state: software cursor while locked");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(strstr(log_lines, "FAKE-1: software cursor (asked by Vela") != NULL,
        "the log says why the cursor is in software");
    // wlroots goes back to the plane at the next cursor image, not at once
    // (a recorder may lock again for its next frame).
    clear_log();
    wlr_output_lock_software_cursors(wlr, false);
    expect(set_cursor_image(cursor), "setting the cursor image after the lock");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_HARDWARE && strstr(log_lines, "FAKE-1: hardware cursor"),
        "back in hardware after the lock");

    // Hidden: neither, and no line.
    clear_log();
    wlr_output_cursor_set_buffer(cursor, NULL, 0, 0);
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(vela_cursor_shown(wlr) == VELA_CURSOR_SHOWN_NONE && log_lines[0] == '\0', "a hidden cursor is not a change");

    wlr_output_cursor_destroy(cursor);
    wlr_output_destroy(wlr);
    wlr_backend_destroy(backend);
}

#endif
