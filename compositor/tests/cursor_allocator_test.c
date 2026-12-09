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
