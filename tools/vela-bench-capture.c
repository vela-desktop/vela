// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "vela-bench-capture.h"
#include "alloc/alloc.h"
#include "vela/capture.h"
#include <stdlib.h>
#include <string.h>
#include <wayland-client.h>
#include "ext-image-capture-source-v1-client-protocol.h"
#include "ext-image-copy-capture-v1-client-protocol.h"

struct bench_capture {
    struct wl_display *display;
    struct wl_registry *registry;
    struct wl_shm *shm;
    struct ext_output_image_capture_source_manager_v1 *sources;
    struct ext_image_copy_capture_manager_v1 *manager;
    struct wl_output *output;
    uint32_t output_id;
    const char *connector;
    struct vela_capture_job *job;
    bool matched, failed, ready;
};

static void geometry(void *data, struct wl_output *output, int32_t x, int32_t y, int32_t width, int32_t height,
    int32_t subpixel, const char *make, const char *model, int32_t transform)
{
    (void)data;
    (void)output;
    (void)x;
    (void)y;
    (void)width;
    (void)height;
    (void)subpixel;
    (void)make;
    (void)model;
    (void)transform;
}
static void mode(void *data, struct wl_output *output, uint32_t flags, int32_t width, int32_t height, int32_t refresh)
{
    (void)data;
    (void)output;
    (void)flags;
    (void)width;
    (void)height;
    (void)refresh;
}
static void done(void *data, struct wl_output *output)
{
    (void)data;
    (void)output;
}
static void scale(void *data, struct wl_output *output, int32_t factor)
{
    (void)data;
    (void)output;
    (void)factor;
}
static void description(void *data, struct wl_output *output, const char *text)
{
    (void)data;
    (void)output;
    (void)text;
}
static void output_name(void *data, struct wl_output *output, const char *name)
{
    struct bench_capture *capture = data;
    capture->matched = output == capture->output && strcmp(capture->connector, name) == 0;
    if (!capture->matched) capture->failed = true;
}

static const struct wl_output_listener output_listener = { geometry, mode, done, scale, output_name, description };

static void global(void *data, struct wl_registry *registry, uint32_t id, const char *interface, uint32_t version)
{
    struct bench_capture *capture = data;
    if (!strcmp(interface, wl_output_interface.name)) {
        // P3 fixes exactly one enabled output. Never substitute a registry index for its connector.
        if (capture->output || version < 4) {
            capture->failed = true;
            return;
        }
        capture->output_id = id;
        capture->output = wl_registry_bind(registry, id, &wl_output_interface, 4);
        if (!capture->output || wl_output_add_listener(capture->output, &output_listener, capture) < 0)
            capture->failed = true;
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        capture->shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
    } else if (!strcmp(interface, ext_output_image_capture_source_manager_v1_interface.name)) {
        capture->sources = wl_registry_bind(registry, id, &ext_output_image_capture_source_manager_v1_interface, 1);
    } else if (!strcmp(interface, ext_image_copy_capture_manager_v1_interface.name)) {
        capture->manager = wl_registry_bind(registry, id, &ext_image_copy_capture_manager_v1_interface, 1);
    }
}

static void removed(void *data, struct wl_registry *registry, uint32_t id)
{
    (void)registry;
    struct bench_capture *capture = data;
    if (capture->output_id == id) capture->failed = true;
}
static const struct wl_registry_listener registry_listener = { global, removed };

struct bench_capture *bench_capture_open(const char *connector)
{
    struct bench_capture *capture = VELA_NEW(struct bench_capture);
    capture->connector = connector;
    capture->display = wl_display_connect(NULL);
    if (capture->display) capture->registry = wl_display_get_registry(capture->display);
    // Receive the registry globals and then the output name from the newly bound proxy.
    if (!capture->registry || wl_registry_add_listener(capture->registry, &registry_listener, capture) < 0
        || wl_display_roundtrip(capture->display) < 0 || wl_display_roundtrip(capture->display) < 0 || capture->failed
        || !capture->matched || !capture->shm || !capture->manager || !capture->sources) {
        bench_capture_close(capture);
        return NULL;
    }
    return capture;
}

static void captured(struct vela_capture_job *job, bool ok, void *data)
{
    (void)job;
    struct bench_capture *capture = data;
    capture->ready = ok;
    if (!ok) capture->failed = true;
}

bool bench_capture_next(struct bench_capture *capture, uint32_t *width, uint32_t *height)
{
    if (capture->job || capture->failed) return false;
    struct ext_image_capture_source_v1 *source =
        ext_output_image_capture_source_manager_v1_create_source(capture->sources, capture->output);
    if (!source) return false;
    capture->ready = false;
    capture->job = vela_capture_begin_with_options(capture->shm, capture->manager, source, 0, captured, capture);
    if (!capture->job) {
        ext_image_capture_source_v1_destroy(source);
        return false;
    }
    while (!capture->ready && !capture->failed)
        if (wl_display_dispatch(capture->display) < 0) return false;
    return !capture->failed && vela_capture_frame_dimensions(vela_capture_pixels(capture->job), width, height);
}

bool bench_capture_rgb(struct bench_capture *capture, uint8_t *pixels, size_t stride, size_t length)
{
    const struct vela_capture_frame *frame = vela_capture_pixels(capture->job);
    uint32_t width, height;
    if (!pixels || !vela_capture_frame_dimensions(frame, &width, &height) || stride < (size_t)width * 3
        || height > length / stride)
        return false;
    const bool bgr = frame->format == WL_SHM_FORMAT_XRGB8888 || frame->format == WL_SHM_FORMAT_ARGB8888;
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t *dst = pixels + y * stride;
        // The common case can traverse validated contiguous rows. Other transforms
        // use exactly the upright coordinates of vela-screen-dump.
        const uint8_t *row =
            frame->transform == WL_OUTPUT_TRANSFORM_NORMAL ? frame->pixels + (size_t)y * frame->stride : NULL;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t *src = row ? row + 4 * x : vela_capture_frame_pixel(frame, x, y);
            *dst++ = bgr ? src[2] : src[0];
            *dst++ = src[1];
            *dst++ = bgr ? src[0] : src[2];
        }
    }
    vela_capture_end(capture->job);
    capture->job = NULL;
    return true;
}

void bench_capture_close(struct bench_capture *capture)
{
    if (!capture) return;
    if (capture->job) vela_capture_end(capture->job);
    if (capture->manager) ext_image_copy_capture_manager_v1_destroy(capture->manager);
    if (capture->sources) ext_output_image_capture_source_manager_v1_destroy(capture->sources);
    if (capture->shm) wl_shm_destroy(capture->shm);
    if (capture->output) wl_output_release(capture->output);
    if (capture->registry) wl_registry_destroy(capture->registry);
    if (capture->display) wl_display_disconnect(capture->display);
    free(capture);
}
