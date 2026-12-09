// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-layer-remap: a layer surface hidden and shown again, as Qt does,
// while one of its frames is still held by linux-drm-syncobj-v1 (issue #361,
// tests/functional/test_layers.py).
//
// 1. role A is configured and mapped with a dmabuf;
// 2. FRAMES more frames, whose acquire point is not available yet: the
//    compositor holds them (wlr_surface_lock_pending);
// 3. hidden like QWaylandWindow::setVisible(false): role A destroyed, then a
//    NULL buffer committed;
// 4. shown again: a new role B on the same wl_surface, initial commit;
// 5. the acquire point becomes available, and the held commits apply.
//
// Every configure is acked as soon as it arrives, as LayerShellQt does.
// Role B must be configured only after the point is available, at the size
// it asks for. Its next frame must become visible on an output.
//
// With --raise, role B is created in the bottom layer, its initial commit
// moves it to the overlay, and an empty commit follows it: the commit that
// releases role B no longer says which layer it is in. An opaque surface of
// its own in the top layer covers where role B appears: role B's frame is
// visible, and gets its callback, only above it.
//
// With --keyboard, role B's initial commit asks for the keyboard
// (exclusive), and an empty commit follows it: role B must get the keyboard
// once its frame is visible. The seat needs a keyboard.
//
// Every wait for the compositor, roundtrips included, ends after 3 s.
//
// Usage: vela-layer-remap [--frames N] [--raise] [--keyboard]
//        (N = 1..4, 1 by default)
// Exit: 0 passed, 1 protocol error, lost connection, no answer or failed
// check, 2 setup error, 77 the compositor lacks linux-drm-syncobj-v1 (skip).

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <poll.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <drm_fourcc.h>
#include <xf86drm.h>

#include "linux-dmabuf-v1-client-protocol.h"
#include "linux-drm-syncobj-v1-client-protocol.h"
#include "wlr-layer-shell-unstable-v1-client-protocol.h"

#define SIZE 64
#define MAX_FRAMES 4
#define EVENT_TIMEOUT_MS 3000

static struct wl_display *display;
static struct wl_compositor *compositor;
static struct zwlr_layer_shell_v1 *layerShell;
static struct zwp_linux_dmabuf_v1 *dmabufManager;
static struct wp_linux_drm_syncobj_manager_v1 *syncobjManager;
static struct wl_seat *seat;
static struct wl_keyboard *keyboard;
static struct wl_surface *watchedSurface; // whose keyboard focus is tracked
static bool keyboardEntered;
static dev_t mainDevice;
static int haveMainDevice;

struct role {
    const char *name;
    struct zwlr_layer_surface_v1 *layer;
    bool configured;
    uint32_t width, height; // of the last configure
};

static void die(const char *what)
{
    fprintf(stderr, "vela-layer-remap: %s: %s\n", what, strerror(errno));
    exit(2);
}

static void fail(const char *what)
{
    fprintf(stderr, "vela-layer-remap: FAILED: %s\n", what);
    exit(1);
}

static void onGlobal(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
    if (!strcmp(interface, wl_compositor_interface.name)) {
        compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (!strcmp(interface, zwlr_layer_shell_v1_interface.name) && version >= 4) {
        layerShell = wl_registry_bind(registry, name, &zwlr_layer_shell_v1_interface, 4);
    } else if (!strcmp(interface, zwp_linux_dmabuf_v1_interface.name) && version >= 4) {
        dmabufManager = wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 4);
    } else if (!strcmp(interface, wp_linux_drm_syncobj_manager_v1_interface.name)) {
        syncobjManager = wl_registry_bind(registry, name, &wp_linux_drm_syncobj_manager_v1_interface, 1);
    } else if (!strcmp(interface, wl_seat_interface.name) && !seat && version >= 5) {
        seat = wl_registry_bind(registry, name, &wl_seat_interface, 5);
    }
}
static void onGlobalRemove(void *data, struct wl_registry *registry, uint32_t name)
{
}
static const struct wl_registry_listener registryListener = { onGlobal, onGlobalRemove };

static void onFeedbackDone(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback)
{
}
static void onFormatTable(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, int32_t fd, uint32_t size)
{
    close(fd);
}
static void onMainDevice(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, struct wl_array *device)
{
    if (device->size == sizeof(dev_t)) {
        memcpy(&mainDevice, device->data, sizeof(dev_t));
        haveMainDevice = 1;
    }
}
static void onTrancheDone(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback)
{
}
static void onTrancheDevice(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, struct wl_array *device)
{
}
static void onTrancheFormats(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, struct wl_array *indices)
{
}
static void onTrancheFlags(void *data, struct zwp_linux_dmabuf_feedback_v1 *feedback, uint32_t flags)
{
}
static const struct zwp_linux_dmabuf_feedback_v1_listener feedbackListener = {
    onFeedbackDone,
    onFormatTable,
    onMainDevice,
    onTrancheDone,
    onTrancheDevice,
    onTrancheFormats,
    onTrancheFlags,
};

// LayerShellQt's QWaylandLayerSurface: ack_configure first thing.
static void onConfigure(
    void *data, struct zwlr_layer_surface_v1 *layer, uint32_t serial, uint32_t width, uint32_t height)
{
    struct role *role = data;
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    role->configured = true;
    role->width = width;
    role->height = height;
    fprintf(stderr, "vela-layer-remap: role %s configure %u (%ux%u), acked\n", role->name, serial, width, height);
}
static void onClosed(void *data, struct zwlr_layer_surface_v1 *layer)
{
}
static const struct zwlr_layer_surface_v1_listener layerListener = { onConfigure, onClosed };

static void onCallbackDone(void *data, struct wl_callback *callback, uint32_t time)
{
    bool *done = data;
    *done = true;
    wl_callback_destroy(callback);
}
static const struct wl_callback_listener callbackListener = { .done = onCallbackDone };

static void onKeymap(void *data, struct wl_keyboard *wlKeyboard, uint32_t format, int32_t fd, uint32_t size)
{
    close(fd);
}
static void onEnter(
    void *data, struct wl_keyboard *wlKeyboard, uint32_t serial, struct wl_surface *surface, struct wl_array *keys)
{
    if (surface && surface == watchedSurface) {
        keyboardEntered = true;
        fprintf(stderr, "vela-layer-remap: keyboard entered the surface\n");
    }
}
static void onLeave(void *data, struct wl_keyboard *wlKeyboard, uint32_t serial, struct wl_surface *surface)
{
    if (surface && surface == watchedSurface) {
        keyboardEntered = false;
    }
}
static void onKey(
    void *data, struct wl_keyboard *wlKeyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
}
static void onModifiers(void *data, struct wl_keyboard *wlKeyboard, uint32_t serial, uint32_t depressed,
    uint32_t latched, uint32_t locked, uint32_t group)
{
}
static void onRepeatInfo(void *data, struct wl_keyboard *wlKeyboard, int32_t rate, int32_t delay)
{
}
static const struct wl_keyboard_listener keyboardListener = {
    onKeymap,
    onEnter,
    onLeave,
    onKey,
    onModifiers,
    onRepeatInfo,
};

static void onCapabilities(void *data, struct wl_seat *wlSeat, uint32_t capabilities)
{
    if ((capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
        keyboard = wl_seat_get_keyboard(wlSeat);
        wl_keyboard_add_listener(keyboard, &keyboardListener, NULL);
    }
}
static void onSeatName(void *data, struct wl_seat *wlSeat, const char *name)
{
}
static const struct wl_seat_listener seatListener = { onCapabilities, onSeatName };

static void newRole(struct role *role, struct wl_surface *surface, const char *name, uint32_t layer)
{
    *role = (struct role) { .name = name };
    role->layer = zwlr_layer_shell_v1_get_layer_surface(layerShell, surface, NULL, layer, "vela-layer-remap");
    zwlr_layer_surface_v1_add_listener(role->layer, &layerListener, role);
    zwlr_layer_surface_v1_set_size(role->layer, SIZE, SIZE);
    zwlr_layer_surface_v1_set_anchor(role->layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM);
}

// A gray linear dmabuf on the compositor's render node (opaque: XRGB).
static struct wl_buffer *newBuffer(struct gbm_device *gbm, uint32_t width, uint32_t height)
{
    struct gbm_bo *bo = gbm_bo_create(gbm, width, height, GBM_FORMAT_XRGB8888, GBM_BO_USE_LINEAR);
    if (!bo) die("gbm_bo_create");
    uint32_t stride = 0;
    void *mapping = NULL;
    void *pixels = gbm_bo_map(bo, 0, 0, width, height, GBM_BO_TRANSFER_WRITE, &stride, &mapping);
    if (pixels) {
        memset(pixels, 0x80, (size_t)stride * height);
        gbm_bo_unmap(bo, mapping);
    }
    int fd = gbm_bo_get_fd(bo);
    if (fd < 0) die("gbm_bo_get_fd");
    struct zwp_linux_buffer_params_v1 *params = zwp_linux_dmabuf_v1_create_params(dmabufManager);
    zwp_linux_buffer_params_v1_add(
        params, fd, 0, 0, gbm_bo_get_stride(bo), DRM_FORMAT_MOD_LINEAR >> 32, DRM_FORMAT_MOD_LINEAR & 0xffffffff);
    struct wl_buffer *buffer =
        zwp_linux_buffer_params_v1_create_immed(params, (int32_t)width, (int32_t)height, DRM_FORMAT_XRGB8888, 0);
    zwp_linux_buffer_params_v1_destroy(params);
    close(fd);
    return buffer;
}

static struct wp_linux_drm_syncobj_timeline_v1 *newTimeline(int drmFd, uint32_t *handle)
{
    int fd = -1;
    if (drmSyncobjCreate(drmFd, 0, handle) || drmSyncobjHandleToFD(drmFd, *handle, &fd)) die("timeline syncobj");
    struct wp_linux_drm_syncobj_timeline_v1 *timeline =
        wp_linux_drm_syncobj_manager_v1_import_timeline(syncobjManager, fd);
    close(fd);
    return timeline;
}

static void signalPoint(int drmFd, uint32_t handle, uint64_t point)
{
    if (drmSyncobjTimelineSignal(drmFd, &handle, &point, 1)) die("drmSyncobjTimelineSignal");
}

// The connection failed: a protocol error, or the compositor went away.
static void displayFailed(void)
{
    int error = wl_display_get_error(display);
    if (error != EPROTO) {
        fprintf(stderr, "vela-layer-remap: FAILED: connection to the compositor lost: %s\n", strerror(error));
        exit(1);
    }
    const struct wl_interface *interface = NULL;
    uint32_t id = 0;
    int code = wl_display_get_protocol_error(display, &interface, &id);
    fprintf(
        stderr, "vela-layer-remap: FAILED: protocol error %d on %s#%u\n", code, interface ? interface->name : "?", id);
    exit(1);
}

static int64_t monotonicMs(void)
{
    struct timespec now;
    if (clock_gettime(CLOCK_MONOTONIC, &now) < 0) die("clock_gettime");
    return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

// Dispatches the compositor's events until *received, for EVENT_TIMEOUT_MS
// at most: a compositor that stops answering doesn't hold the wait.
static void waitForEvent(const bool *received, const char *failure)
{
    int64_t deadline = monotonicMs() + EVENT_TIMEOUT_MS;
    struct pollfd fd = { .fd = wl_display_get_fd(display), .events = POLLIN };
    while (!*received) {
        while (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0) displayFailed();
            if (*received) return;
        }
        if (wl_display_flush(display) < 0 && errno != EAGAIN && errno != EPIPE) {
            wl_display_cancel_read(display);
            displayFailed();
        }
        int64_t left = deadline - monotonicMs();
        int ready = left > 0 ? poll(&fd, 1, (int)left) : 0;
        if (ready <= 0) {
            wl_display_cancel_read(display);
            if (ready < 0 && errno == EINTR) continue;
            if (ready < 0) die("poll");
            fail(failure);
        }
        if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0) displayFailed();
    }
}

// wl_display_roundtrip(), bounded like every other wait.
static void roundtrip(void)
{
    bool done = false;
    struct wl_callback *callback = wl_display_sync(display);
    if (!callback) die("wl_display_sync");
    if (wl_callback_add_listener(callback, &callbackListener, &done) < 0) die("wl_callback_add_listener");
    waitForEvent(&done, "the compositor stopped answering");
}

static void frame(struct wl_surface *surface, struct wp_linux_drm_syncobj_surface_v1 *sync,
    struct wp_linux_drm_syncobj_timeline_v1 *acquire, struct wp_linux_drm_syncobj_timeline_v1 *release,
    struct wl_buffer *buffer, uint64_t point)
{
    wp_linux_drm_syncobj_surface_v1_set_acquire_point(sync, acquire, (uint32_t)(point >> 32), (uint32_t)point);
    wp_linux_drm_syncobj_surface_v1_set_release_point(sync, release, (uint32_t)(point >> 32), (uint32_t)point);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, SIZE, SIZE);
    wl_surface_commit(surface);
}

int main(int argc, char *argv[])
{
    int frames = 1;
    bool raiseRole = false;
    bool keyboardRole = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--frames") && i + 1 < argc && atoi(argv[i + 1]) >= 1 && atoi(argv[i + 1]) <= MAX_FRAMES) {
            frames = atoi(argv[++i]);
        } else if (!strcmp(argv[i], "--raise")) {
            raiseRole = true;
        } else if (!strcmp(argv[i], "--keyboard")) {
            keyboardRole = true;
        } else {
            fprintf(stderr, "usage: vela-layer-remap [--frames 1..%d] [--raise] [--keyboard]\n", MAX_FRAMES);
            return 2;
        }
    }

    display = wl_display_connect(NULL);
    if (!display) die("no Wayland compositor");
    wl_registry_add_listener(wl_display_get_registry(display), &registryListener, NULL);
    roundtrip();
    if (!compositor || !layerShell || !dmabufManager) {
        errno = ENOENT;
        die("missing wl_compositor, wlr-layer-shell v4 or linux-dmabuf v4");
    }
    if (!syncobjManager) {
        fprintf(stderr, "vela-layer-remap: the compositor doesn't offer linux-drm-syncobj-v1\n");
        return 77;
    }
    if (keyboardRole) {
        if (seat) wl_seat_add_listener(seat, &seatListener, NULL);
        roundtrip();
        if (!keyboard) {
            errno = ENODEV;
            die("--keyboard: the seat has no keyboard");
        }
    }
    struct zwp_linux_dmabuf_feedback_v1 *feedback = zwp_linux_dmabuf_v1_get_default_feedback(dmabufManager);
    zwp_linux_dmabuf_feedback_v1_add_listener(feedback, &feedbackListener, NULL);
    roundtrip();
    zwp_linux_dmabuf_feedback_v1_destroy(feedback);
    drmDevice *device = NULL;
    if (!haveMainDevice || drmGetDeviceFromDevId(mainDevice, 0, &device)
        || !(device->available_nodes & (1 << DRM_NODE_RENDER))) {
        errno = ENODEV;
        die("the compositor's render node wasn't found");
    }
    int drmFd = open(device->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC);
    drmFreeDevice(&device);
    if (drmFd < 0) die("opening the render node");
    struct gbm_device *gbm = gbm_create_device(drmFd);
    if (!gbm) die("gbm_create_device");

    uint32_t acquireHandle, releaseHandle;
    struct wp_linux_drm_syncobj_timeline_v1 *acquire = newTimeline(drmFd, &acquireHandle);
    struct wp_linux_drm_syncobj_timeline_v1 *release = newTimeline(drmFd, &releaseHandle);
    struct wl_surface *surface = wl_compositor_create_surface(compositor);
    watchedSurface = surface;
    struct wp_linux_drm_syncobj_surface_v1 *sync = wp_linux_drm_syncobj_manager_v1_get_surface(syncobjManager, surface);

    // With --raise: the opaque cover, in the top layer and on screen first.
    // Kept in main's scope because cover.layer stays alive for the whole run
    // and receives configure events on later output rearranges.
    struct role cover = { 0 };
    if (raiseRole) {
        struct wl_surface *coverSurface = wl_compositor_create_surface(compositor);
        newRole(&cover, coverSurface, "cover", ZWLR_LAYER_SHELL_V1_LAYER_TOP);
        zwlr_layer_surface_v1_set_size(cover.layer, 4 * SIZE, 2 * SIZE);
        wl_surface_commit(coverSurface);
        waitForEvent(&cover.configured, "the cover was never configured");
        bool coverShown = false;
        struct wl_callback *coverCallback = wl_surface_frame(coverSurface);
        if (!coverCallback) die("wl_surface_frame");
        if (wl_callback_add_listener(coverCallback, &callbackListener, &coverShown) < 0)
            die("wl_callback_add_listener");
        wl_surface_attach(coverSurface, newBuffer(gbm, 4 * SIZE, 2 * SIZE), 0, 0);
        wl_surface_damage_buffer(coverSurface, 0, 0, 4 * SIZE, 2 * SIZE);
        wl_surface_commit(coverSurface);
        waitForEvent(&coverShown, "the cover never became visible");
    }

    // 1. Role A, mapped with an acquire point already signaled.
    struct role a, b;
    newRole(&a, surface, "A", ZWLR_LAYER_SHELL_V1_LAYER_TOP);
    wl_surface_commit(surface);
    waitForEvent(&a.configured, "role A was never configured");
    signalPoint(drmFd, acquireHandle, 1);
    frame(surface, sync, acquire, release, newBuffer(gbm, SIZE, SIZE), 1);
    roundtrip();

    // 2. Frames whose acquire points are not available yet.
    for (int i = 1; i <= frames; ++i) {
        frame(surface, sync, acquire, release, newBuffer(gbm, SIZE, SIZE), 1 + (uint64_t)i);
    }
    // 3. Hidden: the role first, then a NULL buffer.
    zwlr_layer_surface_v1_destroy(a.layer);
    wl_surface_attach(surface, NULL, 0, 0);
    wl_surface_commit(surface);
    // 4. Shown again on the same wl_surface (with --raise: moved from the
    // bottom layer to the overlay by its initial commit; with --keyboard:
    // asking for the keyboard there; with either, an empty commit follows).
    newRole(&b, surface, "B", raiseRole ? ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM : ZWLR_LAYER_SHELL_V1_LAYER_TOP);
    if (raiseRole) zwlr_layer_surface_v1_set_layer(b.layer, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY);
    if (keyboardRole) {
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            b.layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE);
    }
    wl_surface_commit(surface);
    if (raiseRole || keyboardRole) wl_surface_commit(surface);
    roundtrip();
    if (b.configured) {
        fail("role B was configured while the frames were held: nothing to test (were they held?)");
    }

    // 5. The GPU work is submitted: the held commits apply one frame at a
    // time. While a later frame is still held, role B must stay unconfigured
    // even when another surface triggers an output rearrange.
    for (int i = 1; i < frames; ++i) {
        signalPoint(drmFd, acquireHandle, 1 + (uint64_t)i);
        roundtrip();
        struct role probe;
        struct wl_surface *probeSurface = wl_compositor_create_surface(compositor);
        newRole(&probe, probeSurface, "probe", ZWLR_LAYER_SHELL_V1_LAYER_TOP);
        wl_surface_commit(probeSurface);
        waitForEvent(&probe.configured, "the probe surface was never configured");
        zwlr_layer_surface_v1_destroy(probe.layer);
        wl_surface_destroy(probeSurface);
        roundtrip();
        if (b.configured) {
            fail("role B was configured while a later frame was still held");
        }
    }
    signalPoint(drmFd, acquireHandle, 1 + (uint64_t)frames);
    waitForEvent(&b.configured, "role B was never configured");
    if (b.width != SIZE || b.height != SIZE) fail("role B's configure isn't the size it asked for");

    // 6. The configure was acked by onConfigure. Submit a fresh frame for B
    // and wait for Vela's callback, which it sends for visible surfaces.
    bool frameDone = false;
    struct wl_callback *callback = wl_surface_frame(surface);
    if (!callback) die("wl_surface_frame");
    if (wl_callback_add_listener(callback, &callbackListener, &frameDone) < 0) die("wl_callback_add_listener");
    uint64_t remapPoint = 2 + (uint64_t)frames;
    signalPoint(drmFd, acquireHandle, remapPoint);
    frame(surface, sync, acquire, release, newBuffer(gbm, SIZE, SIZE), remapPoint);
    waitForEvent(&frameDone, "role B's frame never became visible");
    if (keyboardRole) waitForEvent(&keyboardEntered, "role B never got the keyboard");
    roundtrip(); // Flush any later configure ack and check for protocol errors.
    fprintf(stderr, "vela-layer-remap: passed (%d held frames%s%s, role B visible)\n", frames,
        raiseRole ? ", raised to the overlay" : "", keyboardRole ? ", with the keyboard" : "");
    return 0;
}
