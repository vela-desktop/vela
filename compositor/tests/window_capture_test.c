// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the real window source and wlroots swapchain without a display.
#undef NDEBUG
#include "render/render.h"
#include "scene/capture.h"
#include "view.h"

#include <assert.h>
#include <drm_fourcc.h>
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/types/wlr_ext_image_capture_source_v1.h>
#include <wlr/types/wlr_xdg_shell.h>

static struct wlr_render_pass *unexpected_pass(
    struct wlr_renderer *r, struct wlr_buffer *b, const struct wlr_buffer_pass_options *o)
{
    (void)r;
    (void)b;
    (void)o;
    abort();
}

static int updates, allocations;
static bool refuse, allocated, dma_only;
static int device_fd;

static const struct wlr_drm_format_set *formats(struct wlr_renderer *r)
{
    return &((struct vela_renderer *)r)->vk->render_formats;
}

static const struct wlr_drm_format_set *texture_formats(struct wlr_renderer *r, uint32_t caps)
{
    (void)caps;
    return formats(r);
}

static int render_fd(struct wlr_renderer *r)
{
    (void)r;
    return device_fd;
}

static void destroy_buffer(struct wlr_buffer *buffer)
{
    (void)buffer;
    assert(allocated);
    allocated = false;
}

static bool dmabuf(struct wlr_buffer *buffer, struct wlr_dmabuf_attributes *attributes)
{
    *attributes = (struct wlr_dmabuf_attributes) {
        .width = buffer->width,
        .height = buffer->height,
        .format = DRM_FORMAT_ARGB8888,
        .modifier = DRM_FORMAT_MOD_LINEAR,
        .n_planes = 1,
        .fd = { device_fd },
        .stride = { (uint32_t)buffer->width * 4 },
    };
    return true;
}

static struct wlr_buffer *allocate(
    struct wlr_allocator *allocator, int width, int height, const struct wlr_drm_format *format)
{
    (void)allocator;
    static const struct wlr_buffer_impl impl = { .destroy = destroy_buffer, .get_dmabuf = dmabuf };
    static struct wlr_buffer buffer;
    assert(!allocated && format->format == DRM_FORMAT_ARGB8888);
    ++allocations;
    if (refuse) {
        return NULL;
    }
    wlr_buffer_init(&buffer, &impl, width, height);
    allocated = true;
    return &buffer;
}

static uint32_t read_format(struct wlr_texture *texture)
{
    (void)texture;
    return DRM_FORMAT_ARGB8888;
}

static void destroy_texture(struct wlr_texture *texture)
{
    (void)texture;
}

static struct wlr_texture *import_buffer(struct wlr_renderer *r, struct wlr_buffer *b)
{
    static const struct wlr_texture_impl impl = {
        .destroy = destroy_texture,
        .preferred_read_format = read_format,
    };
    static struct wlr_texture texture;
    if (dma_only) {
        return NULL;
    }
    wlr_texture_init(&texture, r, &impl, b->width, b->height);
    return &texture;
}

static void constraints_changed(struct wl_listener *listener, void *data)
{
    (void)listener;
    (void)data;
    ++updates;
}

static void check_formats(struct wlr_ext_image_capture_source_v1 *source, uint32_t width, uint32_t height)
{
    assert(source && source->width == width && source->height == height);
    assert(source->shm_formats_len == 2);
    assert(source->shm_formats[0] == DRM_FORMAT_ARGB8888);
    assert(source->shm_formats[1] == DRM_FORMAT_XRGB8888);
    assert(!source->dmabuf_formats.len);
}

int main(void)
{
    struct wlr_xdg_surface surface = { .geometry = { .width = 320, .height = 201 } };
    struct wlr_xdg_toplevel top = { .base = &surface };
    struct vela_view view = { .xdg = &top };
    struct vela_vulkan vk = { .lavapipe = true };
    struct vela_renderer renderer = { .vk = &vk, .base.render_buffer_caps = WLR_BUFFER_CAP_DATA_PTR };
    struct wlr_allocator allocator = { .buffer_caps = WLR_BUFFER_CAP_DATA_PTR };
    wl_signal_init(&allocator.events.destroy);
    struct vela_window_capture *capture = vela_window_capture_create(NULL, NULL, &view, &renderer, &allocator);

    // A new session must never see a source with empty or outdated constraints.
    assert(!vela_window_capture_source(capture));
    assert(wlr_drm_format_set_add(&vk.render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    assert(wlr_drm_format_set_add(&renderer.shm_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    struct wlr_ext_image_capture_source_v1 *source = vela_window_capture_source(capture);
    check_formats(source, 320, 201);
    struct wl_listener observer = { .notify = constraints_changed };
    wl_signal_add(&source->events.constraints_update, &observer);

    // No readable modifier at the new size. Restore it and retry.
    surface.geometry.width = 511;
    wlr_drm_format_set_finish(&renderer.shm_formats);
    assert(!vela_window_capture_source(capture));
    assert(!updates);
    assert(wlr_drm_format_set_add(&renderer.shm_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    assert(vela_window_capture_source(capture) == source);
    check_formats(source, 511, 201);
    assert(vela_window_capture_source(capture) == source);
    assert(updates == 1);
    wl_list_remove(&observer.link);
    vela_window_capture_destroy(capture);
    assert(wl_list_empty(&allocator.events.destroy.listener_list));

    // Exercise wlroots' real constraint negotiation with a fake render
    // node and buffers. Only the device number of this fd is inspected.
    device_fd = open("/dev/null", O_RDONLY | O_CLOEXEC);
    assert(device_fd >= 0);
    const struct wlr_allocator_interface impl = { .create_buffer = allocate };
    allocator.impl = &impl;
    allocator.buffer_caps = WLR_BUFFER_CAP_DMABUF;
    const struct wlr_renderer_impl stubs = {
        .begin_buffer_pass = unexpected_pass,
        .get_render_formats = formats,
        .get_texture_formats = texture_formats,
        .get_drm_fd = render_fd,
        .texture_from_buffer = import_buffer,
    };
    wlr_renderer_init(&renderer.base, &stubs, WLR_BUFFER_CAP_DMABUF);
    vk.lavapipe = false;
    assert(wlr_drm_format_set_add(&vk.texture_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    capture = vela_window_capture_create(NULL, NULL, &view, &renderer, &allocator);
    refuse = true;
    assert(!vela_window_capture_source(capture));
    assert(allocations == 1);
    refuse = false;
    source = vela_window_capture_source(capture);
    assert(source && allocations == 2 && source->width == 511);
    assert(source->shm_formats_len == 1 && source->shm_formats[0] == DRM_FORMAT_ARGB8888);
    assert(wlr_drm_format_set_has(&source->dmabuf_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));

    updates = 0;
    wl_signal_add(&source->events.constraints_update, &observer);
    surface.geometry.width = 700;
    refuse = true;
    assert(!vela_window_capture_source(capture));
    assert(allocations == 3 && !updates && source->width == 511);
    refuse = false;
    assert(vela_window_capture_source(capture) == source);
    assert(allocations == 4 && updates == 1 && source->width == 700);
    assert(vela_window_capture_source(capture) == source);
    assert(allocations == 4 && updates == 1);
    // A valid DMA-BUF-only offer must not retain an old SHM format.
    dma_only = true;
    surface.geometry.height = 320;
    assert(vela_window_capture_source(capture) == source);
    assert(allocations == 5 && updates == 2 && source->height == 320);
    assert(!source->shm_formats_len);
    assert(wlr_drm_format_set_has(&source->dmabuf_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    wl_list_remove(&observer.link);
    vela_window_capture_destroy(capture);
    assert(!allocated && wl_list_empty(&allocator.events.destroy.listener_list));
    close(device_fd);
    wlr_drm_format_set_finish(&vk.texture_formats);
    wlr_drm_format_set_finish(&vk.render_formats);
    wlr_drm_format_set_finish(&renderer.shm_formats);
    return 0;
}
