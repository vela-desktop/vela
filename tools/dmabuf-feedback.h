// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#pragma once

#include "linux-dmabuf-v1-client-protocol.h"
#include <stdbool.h>
#include <string.h>
#include <unistd.h>
#include <xf86drm.h>

// Only the compositor's main device matters for these clients. The caller
// owns the feedback object and chooses how to wait for the roundtrip.
struct dmabuf_device {
    dev_t id;
    bool found;
};

static void onFeedbackDone(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback)
{
}
static void onFormatTable(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, int32_t fd, uint32_t size)
{
    close(fd);
}
static void onMainDevice(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, struct wl_array *device)
{
    struct dmabuf_device *main = data;
    if (device->size == sizeof(main->id)) {
        memcpy(&main->id, device->data, sizeof(main->id));
        main->found = true;
    }
}
static void ignoreArray(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, struct wl_array *values)
{
}
static void onTrancheFlags(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, uint32_t flags)
{
}
static const struct zwp_linux_dmabuf_feedback_v1_listener feedbackListener = {
    .done = onFeedbackDone,
    .format_table = onFormatTable,
    .main_device = onMainDevice,
    .tranche_done = onFeedbackDone,
    .tranche_target_device = ignoreArray,
    .tranche_formats = ignoreArray,
    .tranche_flags = onTrancheFlags,
};

static drmDevice *renderDevice(struct dmabuf_device main)
{
    drmDevice *device = NULL;
    if (!main.found || drmGetDeviceFromDevId(main.id, 0, &device)) return NULL;
    if (!(device->available_nodes & (1 << DRM_NODE_RENDER))) {
        drmFreeDevice(&device);
        return NULL;
    }
    return device;
}
