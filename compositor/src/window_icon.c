// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "window_icon.h"

#include "alloc/alloc.h"
#include "buffer.h"
#include "listen.h"
#include "path_security.h"
#include "security_policy.h"
#include "server.h"
#include "util.h"
#include "view.h"
#include "vela-toplevel-icon-v1-protocol.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/types/wlr_xdg_toplevel_icon_v1.h>

// Including snapshots awaiting a surface commit. A full-size image costs
// 64 KiB. Smaller icons consume only their actual size.
enum { ICON_SIDE = 128, ICON_INPUT_MAX = 512, ICON_BUDGET = 16 * 1024 * 1024 };

static size_t image_bytes(const struct vela_image *image)
{
    return (size_t)image->width * (size_t)image->height * sizeof(uint32_t);
}

static void drop_icon(struct vela_window_icon *icon)
{
    if (icon) {
        icon->server->window_icon_bytes -= sizeof(*icon) + image_bytes(&icon->image);
        vela_image_finish(&icon->image);
        free(icon);
    }
}

// Average premultiplied samples, including partial pixels at non-integer
// scales. Coordinates in units of 1/size of a source pixel keep all channel
// sums below 255 * 512 * 512. Pad rectangular X11 icons instead of stretching.
static struct vela_image resize_icon(const struct vela_image *src, int size)
{
    int side = vela_max(src->width, src->height);
    int left = (side - src->width) / 2, top = (side - src->height) / 2;
    struct vela_image dst = { size, size, VELA_NEW_N(uint32_t, (size_t)size * size) };
    for (int y = 0; y < size; ++y) {
        int y1 = y * side - top * size, y2 = y1 + side;
        for (int x = 0; x < size; ++x) {
            int x1 = x * side - left * size, x2 = x1 + side;
            uint32_t channels[4] = { 0 };
            for (int j = vela_max(0, y1 / size); j < src->height && j * size < y2; ++j) {
                int h = vela_min(y2, (j + 1) * size) - vela_max(y1, j * size);
                for (int i = vela_max(0, x1 / size); i < src->width && i * size < x2; ++i) {
                    int w = vela_min(x2, (i + 1) * size) - vela_max(x1, i * size);
                    uint32_t pixel = src->pixels[j * src->width + i];
                    for (int c = 0; c < 4; ++c) {
                        channels[c] += (pixel & 255) * (unsigned)(w * h);
                        pixel >>= 8;
                    }
                }
            }
            unsigned area = (unsigned)(side * side);
            for (int c = 0; c < 4; ++c) {
                dst.pixels[y * size + x] |= ((channels[c] + area / 2) / area) << (8 * c);
            }
        }
    }
    return dst;
}

struct vela_image vela_window_icon_draw(const struct vela_window_icon *icon, int size)
{
    if (!icon || !icon->image.pixels || size <= 0 || size > ICON_INPUT_MAX) {
        return (struct vela_image) { 0 };
    }
    return resize_icon(&icon->image, size);
}

// Match the wl_shm formats in render/formats.c.
static unsigned pixel_bytes(uint32_t format)
{
    switch (format) {
    case DRM_FORMAT_RGB565: return 2;
    case DRM_FORMAT_ARGB8888:
    case DRM_FORMAT_XRGB8888:
    case DRM_FORMAT_ABGR8888:
    case DRM_FORMAT_XBGR8888:
    case DRM_FORMAT_ARGB2101010:
    case DRM_FORMAT_XRGB2101010:
    case DRM_FORMAT_ABGR2101010:
    case DRM_FORMAT_XBGR2101010: return 4;
    case DRM_FORMAT_ABGR16161616F:
    case DRM_FORMAT_XBGR16161616F: return 8;
    default: return 0;
    }
}

// Binary16 to the nearest byte, without evaluating client-supplied NaNs.
static unsigned half_channel(uint16_t bits)
{
    if (bits > 0x7c00 || bits < 0x0400) {
        return 0; // negative, NaN or subnormal
    }
    if (bits >= 0x3c00) {
        return 255; // at least 1, including positive infinity
    }
    unsigned shift = 15 + 10 - (bits >> 10); // exponent bias and fraction bits
    unsigned significand = 1024 + (bits & 1023);
    return (significand * 255 + (1u << (shift - 1))) >> shift;
}

static void unpack_row(uint32_t *dst, const uint8_t *row, int width, uint32_t format)
{
    if (format == DRM_FORMAT_RGB565) {
        for (int x = 0; x < width; ++x) {
            uint16_t p;
            memcpy(&p, row + x * sizeof(p), sizeof(p));
            unsigned r = ((p >> 11) * 255 + 15) / 31;
            unsigned g = (((p >> 5) & 63) * 255 + 31) / 63;
            unsigned b = ((p & 31) * 255 + 15) / 31;
            dst[x] = 0xff000000u | (r << 16) | (g << 8) | b;
        }
    } else if (format == DRM_FORMAT_ABGR16161616F || format == DRM_FORMAT_XBGR16161616F) {
        for (int x = 0; x < width; ++x) {
            uint16_t rgba[4];
            memcpy(rgba, row + x * sizeof(rgba), sizeof(rgba));
            unsigned a = format == DRM_FORMAT_XBGR16161616F ? 255 : half_channel(rgba[3]);
            dst[x] = (a << 24) | (half_channel(rgba[0]) << 16) | (half_channel(rgba[1]) << 8) | half_channel(rgba[2]);
        }
    } else {
        memcpy(dst, row, (size_t)width * sizeof(*dst));
    }
}

static uint32_t normalize_channels(uint32_t pixel, uint32_t format)
{
    if (format == DRM_FORMAT_ARGB2101010 || format == DRM_FORMAT_XRGB2101010 || format == DRM_FORMAT_ABGR2101010
        || format == DRM_FORMAT_XBGR2101010) {
        uint32_t packed = ((pixel >> 30) * 85) << 24;
        for (int i = 0; i < 3; ++i) {
            unsigned c = (pixel >> (i * 10)) & 1023;
            packed |= ((c * 255 + 511) / 1023) << (i * 8);
        }
        pixel = packed;
    }
    if (format == DRM_FORMAT_XRGB8888 || format == DRM_FORMAT_XBGR8888 || format == DRM_FORMAT_XRGB2101010
        || format == DRM_FORMAT_XBGR2101010) {
        pixel |= 0xff000000u;
    }
    if (format == DRM_FORMAT_ABGR8888 || format == DRM_FORMAT_XBGR8888 || format == DRM_FORMAT_ABGR2101010
        || format == DRM_FORMAT_XBGR2101010) {
        pixel = (pixel & 0xff00ff00u) | ((pixel & 255) << 16) | ((pixel >> 16) & 255);
    }
    return pixel;
}

static struct vela_image copy_pixels(
    const void *data, int width, int height, size_t stride, uint32_t format, bool straight)
{
    struct vela_image image = { width, height, VELA_NEW_N(uint32_t, (size_t)width * height) };
    for (int y = 0; y < height; ++y) {
        // Both the offset and stride of wl_shm data can be unaligned.
        const uint8_t *row = (const uint8_t *)data + (size_t)y * stride;
        uint32_t *dst = image.pixels + y * width;
        unpack_row(dst, row, width, format);
        for (int x = 0; x < width; ++x) {
            uint32_t pixel = normalize_channels(dst[x], format);
            // EWMH has straight alpha. Wayland should already be
            // premultiplied, but a client can still send invalid samples.
            unsigned alpha = pixel >> 24;
            if (alpha != 255) {
                uint32_t valid = alpha << 24;
                for (int shift = 0; shift < 24; shift += 8) {
                    unsigned c = (pixel >> shift) & 255;
                    valid |= (straight ? (c * alpha + 127) / 255 : (c > alpha ? alpha : c)) << shift;
                }
                pixel = valid;
            }
            dst[x] = pixel;
        }
    }
    if (width != height || width > ICON_SIDE) {
        struct vela_image scaled = resize_icon(&image, vela_min(ICON_SIDE, vela_max(width, height)));
        vela_image_finish(&image);
        return scaled;
    }
    return image;
}

static bool valid_name(const char *name)
{
    if (strnlen(name, 256) > 255 || !vela_path_component_safe(name) || strpbrk(name, "|:\\")) {
        return false;
    }
    for (size_t left = strlen(name); left;) {
        size_t length = vela_utf8_char_length((const unsigned char *)name, left);
        if (!length) {
            return false;
        }
        name += length;
        left -= length;
    }
    return true;
}

struct icon_update {
    struct vela_server *server;
    struct wlr_xdg_toplevel_icon_v1 *source; // pending only
    struct vela_window_icon *icon;
    bool changed;
};

static struct icon_update snapshot(struct vela_server *server, const char *name, const void *data, int width,
    int height, size_t stride, uint32_t format, bool straight)
{
    // Names go to both the theme loader and Qt. Never interpret a client's
    // path, URL, or list of fallbacks as an icon name.
    if (!name || !valid_name(name)) {
        name = "";
    }
    // wl_shm supplies a signed 32-bit stride. X11 rows are tightly packed.
    if (width > ICON_INPUT_MAX || height > ICON_INPUT_MAX || stride > INT32_MAX
        || !vela_shm_layout_valid(width, height, stride, pixel_bytes(format))) {
        data = NULL;
    }
    if (!data && !name[0]) {
        return (struct icon_update) { .changed = true }; // reset, even at the limit
    }
    size_t side = data ? (size_t)vela_min(ICON_SIDE, vela_max(width, height)) : 0;
    size_t bytes = sizeof(struct vela_window_icon) + side * side * sizeof(uint32_t);
    if (bytes > ICON_BUDGET - server->window_icon_bytes) {
        return (struct icon_update) { 0 }; // keep the previous icon
    }
    struct vela_window_icon *icon = VELA_NEW(struct vela_window_icon);
    icon->server = server;
    icon->preferred = !straight;
    server->window_icon_bytes += bytes;
    memcpy(icon->name, name, strlen(name) + 1);
    if (data) {
        icon->image = copy_pixels(data, width, height, stride, format, straight);
    }
    return (struct icon_update) { .icon = icon, .changed = true };
}

// The original descriptor may back other client data. Send only Vela's
// bounded copy. On descriptor exhaustion the theme name or a reset is enough.
static void send_icon(struct wl_resource *resource, const char *id, struct vela_window_icon *icon)
{
    const char *name = icon ? icon->name : "";
    if (icon && icon->image.pixels) {
        const struct vela_image *image = &icon->image;
        size_t bytes = image_bytes(image);
        int fd = memfd_create("vela-window-icon", MFD_CLOEXEC | MFD_ALLOW_SEALING);
        if (fd >= 0) {
            bool ready = pwrite(fd, image->pixels, bytes, 0) == (ssize_t)bytes
                && fcntl(fd, F_ADD_SEALS, F_SEAL_WRITE | F_SEAL_GROW | F_SEAL_SHRINK | F_SEAL_SEAL) == 0;
            if (ready) {
                vela_toplevel_icon_v1_send_image(resource, id, name, image->width, image->height, fd, icon->preferred);
            }
            close(fd);
            if (ready) {
                return;
            }
        }
        icon->retry = true;
    }
    vela_toplevel_icon_v1_send_named(resource, id, name, icon && icon->preferred);
}

static void publish(struct vela_view *view)
{
    if (!view->ext_handle) {
        return;
    }
    struct wl_resource *resource;
    wl_resource_for_each(resource, &view->server->icon_clients)
    {
        send_icon(resource, view->ext_handle->identifier, view->window_icon);
    }
}

static void destroy_binding(struct wl_client *client, struct wl_resource *resource)
{
    wl_resource_destroy(resource);
}

static void unbind(struct wl_resource *resource)
{
    wl_list_remove(wl_resource_get_link(resource));
}

static void bind_icons(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct vela_server *server = data;
    static const struct vela_toplevel_icon_v1_interface impl = { .destroy = destroy_binding };
    struct wl_resource *resource = VELA_MUST(wl_resource_create(client, &vela_toplevel_icon_v1_interface, version, id));
    wl_resource_set_implementation(resource, &impl, server, unbind);
    wl_list_insert(&server->icon_clients, wl_resource_get_link(resource));
    struct vela_view *view;
    wl_list_for_each(view, &server->views, link)
    {
        if (view->ext_handle && view->window_icon) {
            send_icon(resource, view->ext_handle->identifier, view->window_icon);
        }
    }
}

static void replace_icon(struct vela_view *view, struct vela_window_icon *next)
{
    struct vela_window_icon *old = view->window_icon;
    if (!old && !next) {
        return;
    }
    if (old && next && strcmp(old->name, next->name) == 0 && old->image.width == next->image.width
        && (!old->image.pixels || memcmp(old->image.pixels, next->image.pixels, image_bytes(&old->image)) == 0)) {
        drop_icon(next);
        if (old->retry) {
            old->retry = false;
            publish(view);
        }
        return;
    }
    drop_icon(old);
    view->window_icon = next;
    ++view->icon_revision;
    publish(view);
    if (view->mapped && view->decoration) {
        vela_view_refresh_decoration(view);
    }
}

void vela_window_icon_complete_x11(struct vela_server *server, struct vela_x11_icon icon)
{
    struct vela_view *view = server->xwayland_icon_view;
    server->xwayland_icon_pending = false;
    server->xwayland_icon_view = NULL;
    if (!view) {
        return; // cancelled, even if the same window has since remapped
    }
    // Keep the queued refresh, but make progress even when notifications
    // arrive faster than X11 replies.
    struct icon_update update = snapshot(
        server, NULL, icon.pixels, icon.width, icon.height, icon.width * sizeof(uint32_t), DRM_FORMAT_ARGB8888, true);
    if (update.changed) {
        replace_icon(view, update.icon);
    }
}

void vela_window_icon_mapped(struct vela_view *view)
{
    if (view->window_icon) {
        publish(view);
    }
}

void vela_window_icon_unmapped(struct vela_view *view)
{
    if (view->window_icon) {
        drop_icon(view->window_icon);
        view->window_icon = NULL;
        ++view->icon_revision;
        publish(view);
    }
}

// wlroots emits set_icon at request time. Synchronize with the exact surface
// commit, including commits held behind an acquire fence. An explicit reset
// is different from a commit with no icon request.
static struct icon_update xdg_icon(struct vela_server *server, struct wlr_xdg_toplevel_icon_v1 *icon);

struct vela_icon_sync {
    struct wlr_surface_synced synced;
    struct vela_view *view;
    struct icon_update pending, current;
};

static void finish_update(void *state)
{
    struct icon_update *update = state;
    wlr_xdg_toplevel_icon_v1_unref(update->source);
    drop_icon(update->icon);
}

static void move_update(void *dst_ptr, void *src_ptr)
{
    struct icon_update *dst = dst_ptr, *src = src_ptr;
    // Copy only the last request per commit. Release client buffers even
    // when the commit is cached or its snapshot exceeds the budget.
    if (src->source) {
        struct icon_update next = xdg_icon(src->server, src->source);
        wlr_xdg_toplevel_icon_v1_unref(src->source);
        *src = next;
    }
    if (src->changed) {
        finish_update(dst);
        *dst = *src;
        *src = (struct icon_update) { 0 };
    }
}

static void commit_icon(struct wlr_surface_synced *synced)
{
    struct vela_icon_sync *sync = wl_container_of(synced, sync, synced);
    if (sync->current.changed) {
        replace_icon(sync->view, sync->current.icon);
        sync->current = (struct icon_update) { 0 };
    }
}

static const struct wlr_surface_synced_impl icon_impl = {
    .state_size = sizeof(struct icon_update),
    .finish_state = finish_update,
    .move_state = move_update,
    .commit = commit_icon,
};

void vela_window_icon_finish(struct vela_view *view)
{
    if (view->icon_sync) {
        wlr_surface_synced_finish(&view->icon_sync->synced);
        free(view->icon_sync);
        view->icon_sync = NULL;
    }
}

static struct icon_update xdg_icon(struct vela_server *server, struct wlr_xdg_toplevel_icon_v1 *icon)
{
    struct wlr_buffer *best = NULL;
    struct wlr_xdg_toplevel_icon_v1_buffer *item;
    wl_list_for_each(item, &icon->buffers, link)
    {
        struct wlr_buffer *buffer = item->buffer;
        struct wlr_shm_attributes attr;
        int side = buffer->width;
        if (side <= 0 || side > ICON_INPUT_MAX || side != buffer->height || item->scale <= 0
            || !wlr_buffer_get_shm(buffer, &attr) || !pixel_bytes(attr.format)) {
            continue;
        }
        if (!best || (best->width < ICON_SIDE ? side > best->width : side >= ICON_SIDE && side < best->width)) {
            best = buffer;
        }
    }
    void *data;
    size_t stride;
    uint32_t format;
    if (best && wlr_buffer_begin_data_ptr_access(best, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &format, &stride)) {
        struct icon_update result =
            snapshot(server, icon->name, data, best->width, best->height, stride, format, false);
        wlr_buffer_end_data_ptr_access(best);
        return result;
    }
    return snapshot(server, icon->name, NULL, 0, 0, 0, 0, false);
}

static void handle_icon(struct wl_listener *listener, void *data)
{
    struct wlr_xdg_toplevel_icon_manager_v1_set_icon_event *event = data;
    struct vela_view *view = event->toplevel ? event->toplevel->base->data : NULL;
    if (!view) {
        return;
    }
    if (!view->icon_sync) {
        struct vela_icon_sync *sync = VELA_NEW(struct vela_icon_sync);
        if (!wlr_surface_synced_init(
                &sync->synced, event->toplevel->base->surface, &icon_impl, &sync->pending, &sync->current)) {
            free(sync);
            wl_resource_post_no_memory(event->toplevel->resource);
            return;
        }
        sync->view = view;
        view->icon_sync = sync;
    }
    struct icon_update *pending = &view->icon_sync->pending;
    wlr_xdg_toplevel_icon_v1_unref(pending->source);
    pending->source = event->icon ? wlr_xdg_toplevel_icon_v1_ref(event->icon) : NULL;
    pending->server = view->server;
    pending->changed = true;
}

void vela_window_icons_init(struct vela_server *server)
{
    wl_list_init(&server->icon_clients);
    VELA_MUST(wl_global_create(server->display, &vela_toplevel_icon_v1_interface, 1, server, bind_icons));
    struct wlr_xdg_toplevel_icon_manager_v1 *manager =
        VELA_MUST(wlr_xdg_toplevel_icon_manager_v1_create(server->display, 1));
    int sizes[] = { 16, 32, 64, ICON_SIDE };
    wlr_xdg_toplevel_icon_manager_v1_set_sizes(manager, sizes, sizeof(sizes) / sizeof(sizes[0]));
    vela_listen(&manager->events.set_icon, &server->set_window_icon, handle_icon);
}
