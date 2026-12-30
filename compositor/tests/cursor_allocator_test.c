// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The dedicated hardware cursor allocator on the real GPU (docs/renderer.md,
// "Hardware cursor"): on the render node Vela opens, it must hand out
// ARGB8888 LINEAR buffers that Vulkan accepts as render targets, for every
// cursor size a DRM plane may advertise, and wlroots must be able to draw the
// cursor into them. With GBM_BO_USE_WRITE asked first, Mesa refused every
// buffer (EACCES: no dumb buffers on a render node), and the cursor stayed in
// software until the first time the screens were turned off.
// Then the cursor plane's life (cursor_plane_life.h) with these buffers,
// drawn by the real renderer.
// A driver whose Vulkan can't draw into ARGB8888 LINEAR (the NVIDIA
// proprietary one on the GPU CI) gets no dedicated swapchain by design: there
// the test checks that fallback instead, with the same real allocator and
// renderer: every cursor buffer refused before a render pass sees it, and the
// cursor plane left to wlroots' own swapchain.
// Without a usable Vulkan 1.4 GPU the test is skipped (77).

#include "cursor_plane_life.h"
#include "render/cursor_policy.h"
#include "render/renderer.h"

#include <wlr/render/pass.h>

#define SKIP 77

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

// Without Vulkan ARGB8888 LINEAR rendering: the allocator must refuse each
// cursor buffer, and nothing may reach a render pass.
static void refuse_cursor(struct wlr_allocator *allocator, int size)
{
    uint64_t linear = DRM_FORMAT_MOD_LINEAR;
    const struct wlr_drm_format format = vela_cursor_swapchain_format(&linear);
    struct wlr_swapchain *swapchain = wlr_swapchain_create(allocator, size, size, &format);
    check(swapchain != NULL, "wlr_swapchain_create", size);
    if (!swapchain) {
        return;
    }
    struct wlr_buffer *buffer = wlr_swapchain_acquire(swapchain);
    check(buffer == NULL, "refusing a buffer Vulkan can't draw into", size);
    wlr_buffer_unlock(buffer);
    wlr_swapchain_destroy(swapchain);
}

// The cursor plane on the same driver: no dedicated swapchain is prepared,
// and a cursor image still shows (wlroots' own swapchain, or software).
static void cursor_plane_fallback(struct wl_display *display, struct wlr_renderer *renderer,
    struct wlr_allocator *ordinary, struct wlr_allocator *dedicated, const struct wlr_drm_format_set *render_formats)
{
    struct wl_event_loop *loop = wl_display_get_event_loop(display);
    struct wlr_backend *backend = wlr_headless_backend_create(loop);
    struct fake_output *fake = fake_output_create(backend, loop, &fake_impl, "FAKE-1");
    struct wlr_output *wlr = &fake->base;
    expect(wlr_output_init_render(wlr, ordinary, renderer), "wlr_output_init_render");
    struct vela_cursor_plane plane = { 0 };
    struct wlr_output_cursor *cursor = wlr_output_cursor_create(wlr);

    clear_log();
    expect(commit_enabled(wlr, true), "turning the output on");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(strcmp(vela_cursor_buffers_name(wlr, dedicated), "dedicated") != 0 && !strstr(log_lines, "prepared"),
        "no dedicated swapchain without Vulkan ARGB8888 LINEAR rendering");

    wlr_output_cursor_move(cursor, 10, 10);
    expect(set_cursor_image(cursor), "setting the cursor image");
    vela_cursor_plane_committed(&plane, wlr, dedicated, render_formats);
    expect(vela_cursor_shown(wlr) != VELA_CURSOR_SHOWN_NONE, "the cursor still shows");
    expect(strcmp(vela_cursor_buffers_name(wlr, dedicated), "dedicated") != 0, "still no dedicated swapchain");

    wlr_output_cursor_destroy(cursor);
    wlr_output_destroy(wlr);
    wlr_backend_destroy(backend);
}

int main(void)
{
    wlr_log_init(WLR_INFO, collect_log);
    struct wl_display *display = wl_display_create();
    struct vela_vulkan *vk = vela_vulkan_create(-1, NULL);
    if (!vk || vela_vulkan_is_lavapipe(vk)) {
        vela_vulkan_destroy(vk);
        fprintf(stderr, "cursor allocator: no Vulkan 1.4 GPU with a render node, skipped\n");
        wl_display_destroy(display);
        return SKIP;
    }
    vela_vulkan_set_display(vk, display);
    if (vela_vulkan_exports_buffers(vk)) {
        // Venus / AMD DRM native context: no GBM cursor allocator (server.c).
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
    const struct wlr_drm_format_set *render_formats = vela_renderer_render_formats(renderer);
    const bool render_linear = wlr_drm_format_set_has(render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    if (!render_linear) {
        fprintf(stderr, "cursor allocator: Vulkan can't draw into ARGB8888 LINEAR here, checking the fallback\n");
    }
    struct wlr_allocator *allocator = vela_gbm_cursor_allocator_create(vela_vulkan_render_fd(vk), renderer);
    check(allocator != NULL, "vela_gbm_cursor_allocator_create", 0);
    if (allocator) {
        // The cursor sizes DRM drivers advertise (amdgpu, i915: 64 or 128;
        // NVIDIA up to 256).
        const int sizes[] = { 64, 128, 256 };
        clear_log();
        for (size_t i = 0; i < sizeof(sizes) / sizeof(sizes[0]); ++i) {
            if (render_linear) {
                draw_cursor(allocator, wlr_renderer, sizes[i]);
            } else {
                refuse_cursor(allocator, sizes[i]);
            }
        }
        // Said when the buffers stop being available, not for each one.
        if (!render_linear) {
            check(strstr(log_lines, "not a Vulkan render target") != NULL, "the log saying why buffers are refused",
                sizes[0]);
        }
        struct wlr_allocator *ordinary = vela_gbm_allocator_create(vela_vulkan_render_fd(vk));
        check(ordinary != NULL, "vela_gbm_allocator_create", 0);
        if (ordinary) {
            if (render_linear) {
                cursor_plane_life(display, wlr_renderer, ordinary, allocator, render_formats);
            } else {
                cursor_plane_fallback(display, wlr_renderer, ordinary, allocator, render_formats);
            }
            wlr_allocator_destroy(ordinary);
        }
        wlr_allocator_destroy(allocator);
    }
    wlr_renderer_destroy(wlr_renderer);
    vela_vulkan_destroy(vk);
    wl_display_destroy(display);
    if (failures == 0) {
        puts(render_linear
                ? "cursor allocator: Vulkan-drawable cursor buffers at 64, 128 and 256 px, and the cursor plane's life"
                : "cursor allocator: no Vulkan ARGB8888 LINEAR rendering, cursor buffers refused, cursor kept");
    }
    return failures ? 1 : 0;
}
