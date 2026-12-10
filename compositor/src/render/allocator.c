// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Allocator of output buffers (docs/renderer.md §7.2): GBM on the render node
// of Vela's GPU, buffers exported as dmabufs with an explicit modifier, fit
// for both Vulkan drawing and scanout.

#include "render/renderer.h"
#include "render/cursor_policy.h"

#include "alloc/alloc.h"
#include "util.h"

#include <drm_fourcc.h>
#include <errno.h>
#include <gbm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/allocator.h>
#include <wlr/render/dmabuf.h>
#include <wlr/render/drm_format_set.h>
#include <wlr/util/log.h>

// wlr_allocator as the first member: wlr_allocator* <-> gbm_allocator*.
struct gbm_allocator {
    struct wlr_allocator base;
    struct gbm_device *gbm;
    struct vela_renderer *renderer; // only for the cursor buffer's Vulkan import probe
    bool cursor;
    bool cursor_failing; // the last cursor buffer was refused: logs only the changes
};

// wlr_buffer as the first member: wlr_buffer* <-> gbm_buffer*.
struct gbm_buffer {
    struct wlr_buffer base;
    struct gbm_bo *bo;
    struct wlr_dmabuf_attributes dmabuf;
};

static void buffer_destroy(struct wlr_buffer *wlr_buffer)
{
    struct gbm_buffer *buffer = (struct gbm_buffer *)wlr_buffer;
    // Whoever is attached to the buffer (damage rings, the renderer's
    // caches) lets go before it disappears.
    wlr_buffer_finish(wlr_buffer);
    for (int i = 0; i < buffer->dmabuf.n_planes; ++i) {
        close(buffer->dmabuf.fd[i]);
    }
    gbm_bo_destroy(buffer->bo);
    free(buffer);
}

static bool buffer_get_dmabuf(struct wlr_buffer *wlr_buffer, struct wlr_dmabuf_attributes *attribs)
{
    *attribs = ((struct gbm_buffer *)wlr_buffer)->dmabuf;
    return true;
}

static const struct wlr_buffer_impl buffer_impl = {
    .destroy = buffer_destroy,
    .get_dmabuf = buffer_get_dmabuf,
};

// Wraps a GBM buffer object as a dmabuf wlr_buffer; destroys bo on failure.
static struct gbm_buffer *wrap_bo(struct gbm_bo *bo, int width, int height, uint32_t format)
{
    struct gbm_buffer *buffer = VELA_NEW(struct gbm_buffer);
    buffer->bo = bo;
    struct wlr_dmabuf_attributes *d = &buffer->dmabuf;
    d->width = width;
    d->height = height;
    d->format = format;
    d->modifier = gbm_bo_get_modifier(bo);
    d->n_planes = gbm_bo_get_plane_count(bo);
    if (d->n_planes < 1 || d->n_planes > WLR_DMABUF_MAX_PLANES) {
        wlr_log(WLR_ERROR, "Allocator: invalid GBM plane count %d", d->n_planes);
        gbm_bo_destroy(bo);
        free(buffer);
        return NULL;
    }
    for (int i = 0; i < d->n_planes; ++i) {
        d->fd[i] = gbm_bo_get_fd_for_plane(bo, i);
        d->offset[i] = gbm_bo_get_offset(bo, i);
        d->stride[i] = gbm_bo_get_stride_for_plane(bo, i);
        if (d->fd[i] < 0) {
            wlr_log_errno(WLR_ERROR, "Allocator: exporting plane %d", i);
            for (int j = 0; j < i; ++j) {
                close(d->fd[j]);
            }
            gbm_bo_destroy(bo);
            free(buffer);
            return NULL;
        }
    }
    if (vela_env_one("VELA_DEBUG_DMABUF")) {
        wlr_log(WLR_INFO, "DMABUF trace: GBM allocated %dx%d drm=0x%08x modifier=0x%llx planes=%d",
            width, height, d->format, (unsigned long long)d->modifier, d->n_planes);
        for (int i = 0; i < d->n_planes; ++i) {
            struct stat info;
            if (fstat(d->fd[i], &info) == 0) {
                wlr_log(WLR_INFO, "DMABUF trace: GBM plane=%d fd=%d dev=%llu ino=%llu offset=%u stride=%u",
                    i, d->fd[i], (unsigned long long)info.st_dev, (unsigned long long)info.st_ino,
                    d->offset[i], d->stride[i]);
            }
        }
    }
    wlr_buffer_init(&buffer->base, &buffer_impl, width, height);
    return buffer;
}

static const char *cursor_flags_name(uint32_t flags)
{
    return flags & GBM_BO_USE_WRITE ? "CURSOR|WRITE" : "CURSOR";
}

static struct wlr_buffer *create_buffer(
    struct wlr_allocator *wlr_alloc, int width, int height, const struct wlr_drm_format *format)
{
    struct gbm_allocator *alloc = (struct gbm_allocator *)wlr_alloc;

    // Explicit modifiers only: Vulkan must know how the buffer is laid out.
    uint64_t *modifiers = VELA_NEW_N(uint64_t, format->len);
    unsigned count = 0;
    bool has_linear = false;
    for (size_t i = 0; i < format->len; ++i) {
        if (format->modifiers[i] != DRM_FORMAT_MOD_INVALID) {
            modifiers[count++] = format->modifiers[i];
            has_linear = has_linear || format->modifiers[i] == DRM_FORMAT_MOD_LINEAR;
        }
    }
    if (count == 0) {
        wlr_log(WLR_ERROR, "Allocator: no explicit modifier for format 0x%08x", format->format);
        free(modifiers);
        return NULL;
    }
    // Diagnostics apply only to ordinary allocations. Cursor allocations
    // must already be a single LINEAR ARGB8888 format.
    if (!alloc->cursor && has_linear && vela_env_one("VELA_DEBUG_LINEAR")) {
        modifiers[0] = DRM_FORMAT_MOD_LINEAR;
        count = 1;
    }

    if (alloc->cursor && !vela_cursor_buffer_format(format->format, modifiers, count, width, height)) {
        free(modifiers);
        return NULL;
    }

    // Cursor use is selected by the dedicated cursor allocator, never inferred
    // from the dimensions of a window, screenshot, or output buffer. Each set
    // of flags is tried in turn: some drivers refuse SCANOUT on certain
    // modifiers (such as headless), and some may want WRITE on cursor buffers.
    // A cursor buffer must also be a Vulkan render target: GBM accepting it
    // doesn't prove Vulkan can draw into the dmabuf, and a refused import
    // moves on to the next flags too, before wlroots' render pass sees it.
    char reasons[2][64] = { "", "" };
    struct wlr_buffer *result = NULL;
    for (int attempt = 0; attempt < 2 && !result; ++attempt) {
        uint32_t flags = vela_gbm_buffer_flags(alloc->cursor, attempt == 1);
        struct gbm_bo *bo = gbm_bo_create_with_modifiers2(
            alloc->gbm, (uint32_t)width, (uint32_t)height, format->format, modifiers, count, flags);
        if (!bo) {
            int error = errno;
            if (!alloc->cursor) {
                wlr_log(attempt == 1 ? WLR_ERROR : WLR_DEBUG, "Allocator: gbm_bo_create_with_modifiers2 %dx%d: %s",
                    width, height, strerror(error));
            }
            snprintf(reasons[attempt], sizeof(reasons[attempt]), "%s: %s", cursor_flags_name(flags), strerror(error));
            continue;
        }
        struct gbm_buffer *buffer = wrap_bo(bo, width, height, format->format);
        if (!buffer) {
            snprintf(reasons[attempt], sizeof(reasons[attempt]), "%s: export failed", cursor_flags_name(flags));
            continue;
        }
        if (alloc->cursor && !vela_renderer_validate_target(alloc->renderer, &buffer->base)) {
            snprintf(
                reasons[attempt], sizeof(reasons[attempt]), "%s: not a Vulkan render target", cursor_flags_name(flags));
            wlr_buffer_drop(&buffer->base);
            continue;
        }
        result = &buffer->base;
    }
    free(modifiers);

    if (alloc->cursor) {
        // Logged when cursor buffers stop or start being available, not on
        // every cursor image: wlroots asks again at each change. Never a
        // permanent ban: a later cursor update can succeed.
        if (!result && !alloc->cursor_failing) {
            wlr_log(WLR_INFO, "Allocator: no %dx%d hardware cursor buffer (%s; %s); the cursor is drawn in software",
                width, height, reasons[0], reasons[1]);
        } else if (result && alloc->cursor_failing) {
            wlr_log(WLR_INFO, "Allocator: hardware cursor buffers available again");
        }
        alloc->cursor_failing = !result;
    }
    return result;
}

static void allocator_destroy(struct wlr_allocator *wlr_alloc)
{
    struct gbm_allocator *alloc = (struct gbm_allocator *)wlr_alloc;
    gbm_device_destroy(alloc->gbm);
    free(alloc);
}

static const struct wlr_allocator_interface allocator_impl = {
    .create_buffer = create_buffer,
    .destroy = allocator_destroy,
};

static struct wlr_allocator *allocator_create(int render_fd, bool cursor, struct vela_renderer *renderer)
{
    struct gbm_device *gbm = gbm_create_device(render_fd);
    if (!gbm) {
        wlr_log(WLR_ERROR, "Allocator: can't create the GBM device");
        return NULL;
    }
    struct gbm_allocator *alloc = VELA_NEW(struct gbm_allocator);
    alloc->gbm = gbm;
    alloc->cursor = cursor;
    alloc->renderer = renderer;
    wlr_allocator_init(&alloc->base, &allocator_impl, WLR_BUFFER_CAP_DMABUF);
    return &alloc->base;
}

struct wlr_allocator *vela_gbm_allocator_create(int render_fd)
{
    return allocator_create(render_fd, false, NULL);
}

struct wlr_allocator *vela_gbm_cursor_allocator_create(int render_fd, struct vela_renderer *renderer)
{
    return renderer ? allocator_create(render_fd, true, renderer) : NULL;
}
