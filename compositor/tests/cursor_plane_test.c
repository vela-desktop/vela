// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The cursor plane without a GPU (docs/renderer.md, "Hardware cursor"): the
// real wlroots with its pixman renderer, and allocators that hand out CPU
// buffers in place of GBM. The life of cursor_plane_life.h, then what the
// dedicated swapchain is not used for:
// - a plane with more than one cursor size, no cursor allocator, or render
//   formats without ARGB8888 LINEAR: wlroots' own swapchain ("ordinary");
// - an output with no cursor plane: software cursor, and the log says why;
// - a dedicated allocator that refuses its buffers: software cursor until
//   one is accepted again, with no other swapchain in between.
// The GPU test (cursor_allocator_test.c) runs the same life with the real
// allocators and Vulkan renderer.

#include "cursor_plane_life.h"

#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/pixman.h>

// Buffers the pixman renderer can draw into; `refuse` makes it fail like a
// GBM allocator whose buffers Vulkan can't import, `refuse_up_to` only for
// buffers that small, like NVIDIA's ordinary GBM allocator with a 64x64
// LINEAR cursor (EINVAL).
struct fake_allocator {
    struct wlr_allocator base;
    bool refuse;
    int refuse_up_to;
    int created;
};

static struct wlr_buffer *fake_create_buffer(
    struct wlr_allocator *wlr_alloc, int width, int height, const struct wlr_drm_format *format)
{
    struct fake_allocator *alloc = wl_container_of(wlr_alloc, alloc, base);
    if (alloc->refuse || (width <= alloc->refuse_up_to && height <= alloc->refuse_up_to)) {
        return NULL;
    }
    ++alloc->created;
    struct vela_image image = { .width = width, .height = height };
    return vela_pixel_buffer_create(&image);
}

static void fake_allocator_destroy(struct wlr_allocator *wlr_alloc)
{
    struct fake_allocator *alloc = wl_container_of(wlr_alloc, alloc, base);
    free(alloc);
}

static const struct wlr_allocator_interface fake_allocator_impl = {
    .create_buffer = fake_create_buffer,
    .destroy = fake_allocator_destroy,
};

static struct fake_allocator *fake_allocator_create(void)
{
    struct fake_allocator *alloc = calloc(1, sizeof(*alloc));
    wlr_allocator_init(&alloc->base, &fake_allocator_impl, WLR_BUFFER_CAP_DATA_PTR);
    return alloc;
}

// An output whose backend has no cursor plane (no set_cursor).
static const struct wlr_output_impl no_plane_impl = {
    .commit = fake_commit,
    .destroy = fake_destroy,
};

struct bench {
    struct wl_display *display;
    struct wlr_backend *backend;
    struct wlr_renderer *renderer;
    struct fake_allocator *ordinary;
    struct fake_allocator *dedicated;
    struct wlr_drm_format_set render_formats; // ARGB8888 LINEAR, as from Vulkan
};

// An output turned on, with a cursor and one cursor image set.
struct scene {
    struct fake_output *fake;
    struct wlr_output *wlr;
    struct wlr_output_cursor *cursor;
    struct vela_cursor_plane plane;
};

static void scene_start(struct scene *scene, struct bench *bench, const struct wlr_output_impl *impl,
    size_t cursor_sizes, struct wlr_allocator *dedicated, const struct wlr_drm_format_set *render_formats)
{
    *scene = (struct scene) { 0 };
    struct wl_event_loop *loop = wl_display_get_event_loop(bench->display);
    scene->fake = fake_output_create(bench->backend, loop, impl, "FAKE-2");
    scene->fake->cursor_sizes = cursor_sizes;
    scene->wlr = &scene->fake->base;
    expect(wlr_output_init_render(scene->wlr, &bench->ordinary->base, bench->renderer), "wlr_output_init_render");
    scene->cursor = wlr_output_cursor_create(scene->wlr);
    clear_log();
    expect(commit_enabled(scene->wlr, true), "turning the output on");
    vela_cursor_plane_committed(&scene->plane, scene->wlr, dedicated, render_formats);
    wlr_output_cursor_move(scene->cursor, 10, 10);
    expect(set_cursor_image(scene->cursor), "setting the cursor image");
    vela_cursor_plane_committed(&scene->plane, scene->wlr, dedicated, render_formats);
}

static void scene_finish(struct scene *scene)
{
    wlr_output_cursor_destroy(scene->cursor);
    wlr_output_destroy(scene->wlr);
}

// wlroots' own cursor swapchain, with the ordinary allocator: the hardware
// cursor still works, and nothing says "prepared".
static void ordinary_swapchain(struct bench *bench, const char *what, size_t cursor_sizes,
    struct wlr_allocator *dedicated, const struct wlr_drm_format_set *render_formats)
{
    struct scene scene;
    scene_start(&scene, bench, &fake_impl, cursor_sizes, dedicated, render_formats);
    char message[160];
    snprintf(message, sizeof(message), "%s: wlroots' own swapchain, in hardware", what);
    expect(!strstr(log_lines, "prepared") && strstr(log_lines, "FAKE-2: hardware cursor, ordinary cursor buffers")
            && !strcmp(vela_cursor_buffers_name(scene.wlr, dedicated), "ordinary")
            && scene.wlr->cursor_swapchain->allocator == &bench->ordinary->base,
        message);
    scene_finish(&scene);
}

static void no_cursor_plane(struct bench *bench)
{
    struct scene scene;
    scene_start(&scene, bench, &no_plane_impl, 1, &bench->dedicated->base, &bench->render_formats);
    expect(vela_cursor_shown(scene.wlr) == VELA_CURSOR_SHOWN_SOFTWARE
            && strstr(log_lines, "FAKE-2: software cursor (no cursor plane), no cursor buffers")
            && !strstr(log_lines, "prepared"),
        "no cursor plane: software cursor, and the log says why");
    expect(
        !strcmp(vela_cursor_buffers_name(scene.wlr, &bench->dedicated->base), "none"), "no cursor plane: no buffers");
    scene_finish(&scene);
}

static void refused_buffers(struct bench *bench)
{
    bench->dedicated->refuse = true;
    struct scene scene;
    scene_start(&scene, bench, &fake_impl, 1, &bench->dedicated->base, &bench->render_formats);
    expect(vela_cursor_shown(scene.wlr) == VELA_CURSOR_SHOWN_SOFTWARE
            && strstr(log_lines, "FAKE-2: software cursor (no hardware cursor buffer), dedicated cursor buffers"),
        "refused cursor buffers: software cursor, and the log says why");

    // Accepted again: the next cursor image goes on the plane, from the same
    // dedicated swapchain.
    bench->dedicated->refuse = false;
    clear_log();
    expect(set_cursor_image(scene.cursor), "setting the cursor image again");
    vela_cursor_plane_committed(&scene.plane, scene.wlr, &bench->dedicated->base, &bench->render_formats);
    expect(vela_cursor_shown(scene.wlr) == VELA_CURSOR_SHOWN_HARDWARE
            && strstr(log_lines, "FAKE-2: hardware cursor, dedicated cursor buffers"),
        "accepted cursor buffers: back in hardware");
    scene_finish(&scene);
}

int main(void)
{
    wlr_log_init(WLR_INFO, collect_log);
    struct bench bench = { .display = wl_display_create() };
    bench.backend = wlr_headless_backend_create(wl_display_get_event_loop(bench.display));
    bench.renderer = wlr_pixman_renderer_create();
    bench.ordinary = fake_allocator_create();
    bench.dedicated = fake_allocator_create();
    wlr_drm_format_set_add(&bench.render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);

    cursor_plane_life(
        bench.display, bench.renderer, &bench.ordinary->base, &bench.dedicated->base, &bench.render_formats);
    expect(bench.dedicated->created > 0, "the life drew into dedicated buffers");
    // The same life where the ordinary allocator can't make a cursor buffer
    // (the NVIDIA GPU CI): the image set while the output is off leaves the
    // cursor in software until the dedicated swapchain is back.
    bench.ordinary->refuse_up_to = 64;
    cursor_plane_life(
        bench.display, bench.renderer, &bench.ordinary->base, &bench.dedicated->base, &bench.render_formats);
    bench.ordinary->refuse_up_to = 0;

    ordinary_swapchain(&bench, "two cursor sizes", 2, &bench.dedicated->base, &bench.render_formats);
    ordinary_swapchain(&bench, "no cursor allocator", 1, NULL, &bench.render_formats);
    ordinary_swapchain(&bench, "no render formats", 1, &bench.dedicated->base, NULL);
    struct wlr_drm_format_set tiled_only = { 0 };
    wlr_drm_format_set_add(&tiled_only, DRM_FORMAT_ARGB8888, 0x100000000000001ULL);
    ordinary_swapchain(&bench, "no LINEAR render format", 1, &bench.dedicated->base, &tiled_only);
    wlr_drm_format_set_finish(&tiled_only);
    no_cursor_plane(&bench);
    refused_buffers(&bench);

    expect(!strcmp(vela_cursor_shown_name(VELA_CURSOR_SHOWN_NONE), "none"), "the state's name of no cursor");

    wlr_drm_format_set_finish(&bench.render_formats);
    wlr_allocator_destroy(&bench.dedicated->base);
    wlr_allocator_destroy(&bench.ordinary->base);
    wlr_renderer_destroy(bench.renderer);
    wlr_backend_destroy(bench.backend);
    wl_display_destroy(bench.display);
    if (failures == 0) {
        puts("cursor plane: dedicated swapchain, its replacement after a screen-off, and the log, without a GPU");
    }
    return failures ? 1 : 0;
}
