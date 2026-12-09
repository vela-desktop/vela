// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The dedicated hardware cursor allocator on the real GPU (docs/renderer.md,
// "Hardware cursor"): on the render node Vela opens, it must hand out
// ARGB8888 LINEAR buffers that Vulkan accepts as render targets, for every
// cursor size a DRM plane may advertise, and wlroots must be able to draw the
// cursor into them. With GBM_BO_USE_WRITE asked first, Mesa refused every
// buffer (EACCES: no dumb buffers on a render node), and the cursor stayed in
// software until the first time the screens were turned off.
// Then the cursor plane's life on an output with a cursor plane (a fake DRM
// output on the real wlroots and GPU): the dedicated swapchain from the first
// commit, the hardware cursor, the output turned off, a cursor update while
// it is off (wlroots makes its own swapchain with the ordinary allocator),
// back on (the dedicated one replaces it), a software lock; and what the log
// and the state socket say about each.
// Without a usable Vulkan 1.4 GPU the test is skipped (77).

#include "cursor_plane.h"
#include "image.h"
#include "render/cursor_policy.h"
#include "render/pixel_buffer.h"
#include "render/renderer.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_output.h>
#include <wlr/render/allocator.h>
#include <wlr/render/pass.h>
#include <wlr/render/swapchain.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>

#define SKIP 77

static int failures;

static void check(bool ok, const char *what, int size)
{
    if (!ok) {
        fprintf(stderr, "cursor allocator: %s failed at %dx%d\n", what, size, size);
        ++failures;
    }
}

// What wlroots does for a hardware cursor (types/output/cursor.c): acquire a
// buffer from the output's cursor swapchain and draw the image into it.
static void draw_cursor(struct wlr_allocator *allocator, struct wlr_renderer *renderer, int size)
{
    uint64_t linear = DRM_FORMAT_MOD_LINEAR;
    const struct wlr_drm_format format = vela_cursor_swapchain_format(&linear);
    struct wlr_swapchain *swapchain = wlr_swapchain_create(allocator, size, size, &format);
    check(swapchain != NULL, "wlr_swapchain_create", size);
    if (!swapchain) {
        return;
    }
    // Two in a row, as when the cursor image changes while the previous
    // buffer is still on the plane.
    struct wlr_buffer *first = wlr_swapchain_acquire(swapchain);
    struct wlr_buffer *second = wlr_swapchain_acquire(swapchain);
    check(first != NULL && second != NULL, "wlr_swapchain_acquire", size);
    if (first) {
        struct wlr_render_pass *pass = wlr_renderer_begin_buffer_pass(renderer, first, NULL);
        check(pass != NULL, "wlr_renderer_begin_buffer_pass", size);
        if (pass) {
            wlr_render_pass_add_rect(pass,
                &(struct wlr_render_rect_options) {
                    .box = { .width = size / 2, .height = size / 2 },
                    .color = { .r = 1, .g = 1, .b = 1, .a = 1 },
                });
            check(wlr_render_pass_submit(pass), "wlr_render_pass_submit", size);
        }
    }
    wlr_buffer_unlock(first);
    wlr_buffer_unlock(second);
    wlr_swapchain_destroy(swapchain);
}

// The INFO lines since the last clear_log(), to check what Vela writes.
static char log_lines[4096];

static void collect_log(enum wlr_log_importance importance, const char *format, va_list args)
{
    if (importance > WLR_INFO) {
        return;
    }
    size_t used = strlen(log_lines);
    if (used + 2 < sizeof(log_lines)) {
        vsnprintf(log_lines + used, sizeof(log_lines) - used - 1, format, args);
        strcat(log_lines, "\n");
    }
    if (importance == WLR_ERROR) {
        va_list again;
        va_copy(again, args);
        vfprintf(stderr, format, again);
        va_end(again);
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

// An output with a cursor plane like the DRM backend's: one 64x64 size,
// ARGB8888 LINEAR. The plane keeps its buffer locked, as the backend does.
struct fake_output {
    struct wlr_output base;
    struct wlr_drm_format_set cursor_formats;
    struct wlr_buffer *on_plane;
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
    static const struct wlr_output_cursor_size size = { 64, 64 };
    *len = 1;
    return &size;
}

static void fake_destroy(struct wlr_output *wlr)
{
    struct fake_output *fake = wl_container_of(wlr, fake, base);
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
    struct fake_output *fake = calloc(1, sizeof(*fake));
    wlr_drm_format_set_add(&fake->cursor_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    struct wlr_output_state initial;
    wlr_output_state_init(&initial);
    wlr_output_init(&fake->base, backend, &fake_impl, loop, &initial);
    wlr_output_state_finish(&initial);
    wlr_output_set_name(&fake->base, "FAKE-1");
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

    // The cursor changes while the output is off (the lock screen): wlroots
    // makes its own swapchain with the ordinary allocator.
    expect(set_cursor_image(cursor), "setting the cursor image while off");
    expect(!strcmp(vela_cursor_buffers_name(wlr, dedicated), "ordinary"),
        "wlroots made an ordinary swapchain while the output was off");

    // Back on: the dedicated swapchain replaces it, and the next image uses it.
    clear_log();
    expect(commit_enabled(wlr, true), "turning the output back on");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(!strcmp(vela_cursor_buffers_name(wlr, dedicated), "dedicated"),
        "dedicated swapchain after the output is back on");
    expect(strstr(log_lines, "(replacing the ordinary ones)") != NULL, "the log says the ordinary ones were replaced");
    expect(set_cursor_image(cursor) && wlr->hardware_cursor == cursor, "the cursor is on the plane again");
    expect(wlr->cursor_swapchain && wlr->cursor_swapchain->allocator == dedicated, "drawn into a dedicated buffer");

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

int main(void)
{
    wlr_log_init(WLR_INFO, collect_log);
    struct wl_display *display = wl_display_create();
    struct vela_vulkan *vk = vela_vulkan_create(-1, NULL);
    if (!vk) {
        fprintf(stderr, "cursor allocator: no Vulkan 1.4 GPU with a render node, skipped\n");
        wl_display_destroy(display);
        return SKIP;
    }
    vela_vulkan_set_display(vk, display);
    if (vela_vulkan_exports_buffers(vk)) {
        // Venus: the compositor creates no cursor allocator there (server.c).
        fprintf(stderr, "cursor allocator: Vulkan exports the buffers, no GBM cursor allocator, skipped\n");
        vela_vulkan_destroy(vk);
        wl_display_destroy(display);
        return SKIP;
    }
    struct vela_renderer *renderer = vela_renderer_create(vk);
    if (!renderer) {
        fprintf(stderr, "cursor allocator: no renderer\n");
        vela_vulkan_destroy(vk);
        wl_display_destroy(display);
        return 1;
    }
    struct wlr_renderer *wlr_renderer = vela_renderer_wlr(renderer);
    struct wlr_allocator *allocator = vela_gbm_cursor_allocator_create(vela_vulkan_render_fd(vk), renderer);
    check(allocator != NULL, "vela_gbm_cursor_allocator_create", 0);
    if (allocator) {
        // The cursor sizes DRM drivers advertise (amdgpu, i915: 64 or 128;
        // NVIDIA up to 256).
        const int sizes[] = { 64, 128, 256 };
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
            draw_cursor(allocator, wlr_renderer, sizes[i]);
        }
        struct wlr_allocator *ordinary = vela_gbm_allocator_create(vela_vulkan_render_fd(vk));
        check(ordinary != NULL, "vela_gbm_allocator_create", 0);
        if (ordinary) {
            cursor_plane_life(display, wlr_renderer, ordinary, allocator, vela_renderer_render_formats(renderer));
            wlr_allocator_destroy(ordinary);
        }
        wlr_allocator_destroy(allocator);
    }
    wlr_renderer_destroy(wlr_renderer);
    vela_vulkan_destroy(vk);
    wl_display_destroy(display);
    if (failures == 0) {
        puts("cursor allocator: Vulkan-drawable cursor buffers at 64, 128 and 256 px, and the cursor plane's life");
    }
    return failures ? 1 : 0;
}
