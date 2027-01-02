// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include <assert.h>
#include <drm_fourcc.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/dmabuf.h>

// A render target backed by a memfd. Implicit sync ioctls fail as on a
// buffer without fences. The fixture owns the initial lock.
struct target_buffer {
    struct wlr_buffer base;
    int fd;
};

static void target_destroy(struct wlr_buffer *buffer)
{
    struct target_buffer *target = wl_container_of(buffer, target, base);
    close(target->fd);
    free(target);
}

static bool target_dmabuf(struct wlr_buffer *buffer, struct wlr_dmabuf_attributes *attributes)
{
    struct target_buffer *target = wl_container_of(buffer, target, base);
    *attributes = (struct wlr_dmabuf_attributes) {
        .width = buffer->width,
        .height = buffer->height,
        .format = DRM_FORMAT_ARGB8888,
        .modifier = DRM_FORMAT_MOD_LINEAR,
        .n_planes = 1,
        .fd = { target->fd },
        .stride = { (uint32_t)buffer->width * 4 },
    };
    return true;
}

static const struct wlr_buffer_impl target_impl = {
    .destroy = target_destroy,
    .get_dmabuf = target_dmabuf,
};

static struct wlr_buffer *new_target(int width, int height)
{
    struct target_buffer *target = calloc(1, sizeof(*target));
    assert(target);
    wlr_buffer_init(&target->base, &target_impl, width, height);
    target->fd = memfd_create("vela-test-target", MFD_CLOEXEC);
    assert(target->fd >= 0);
    return wlr_buffer_lock(&target->base);
}
