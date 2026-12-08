// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-pattern: sharpness test client (docs/renderer.md §3.10).
//
// Opens an undecorated window and fills it, at the exact fractional scale
// the compositor asks for (fractional-scale-v1 + viewporter), with a buffer
// as large as its physical pixels. Each pixel encodes its own coordinates in
// the buffer:
//
//     R = x % 256,  G = y % 256,  B = (x / 256) * 16 + (y / 256)
//
// On screen, if the compositor copies the buffer 1:1, every pixel of the
// window "tells" the same origin: the test (scripts/test-sharpness.sh)
// finds it and compares everything bit for bit. Alternating rows and columns
// and close values are the worst case for any filter.
//
// Usage: vela-pattern [--scale1] [--app-id ID] [--title TITLE] [--decorated] [--glass] [--popup X,Y]
//                     [--cursor surface|hidden]
//                     [WIDTH HEIGHT]   (logical; default 401x301)
//
// --scale1: like an old app, always draws at scale 1 (the compositor must
// magnify): one-pixel lines and a checkerboard, to judge the filter.
// --decorated: asks for Vela's title bar (xdg-decoration), like Qt and KDE
// apps.
// --title TITLE: the window's title instead of "vela-pattern" (title text
// whose ink leaves the line box, for the title bar's tests).
// --glass: instead of the pattern, a 50% black fill (ARGB) with the blur
// behind all of it (ext-background-effect-v1), like Vela's apps with a theme's
// see-through background: for the blur tests of windows.
// --popup X,Y: also opens a 200x150 magenta menu (xdg-popup), anchored at
// point (X, Y) of the window; it may slide to stay on screen.
// --transient-delay MS: after the parent maps, opens another xdg_toplevel
// with xdg_toplevel.set_parent; used by multi-output functional tests.
// --transient-maximized: initially maximizes that child.
// --transient-siblings: create two overlapping siblings to test Z-order.
// --fullscreen-parent: request fullscreen for the parent before mapping.
// --cursor surface|hidden: on entering the window, the pointer is its own
// 16x16 green surface (wl_pointer.set_cursor), or none at all (hidden), as
// apps that draw their cursor, and games, do.
// --log-pointer: writes "vela-pattern: pointer-button BUTTON STATE SURFACE" to
// stderr for every button event, SURFACE being "window" or "popup" (where
// the clicks go), followed by "vela-pattern: pointer-button-at BUTTON STATE
// X Y" (surface coordinates); "vela-pattern: pointer-axis AXIS VALUE" for
// scrolling and "vela-pattern: pointer-frame" at the end of each group of
// events.
// --log-touch: listens to wl_touch (without it the window takes no touch)
// and writes "vela-pattern: touch-down ID X Y", "touch-motion ID X Y",
// "touch-up ID", "touch-cancel" and "touch-frame" (docs/touch.md §10);
// "vela-pattern: touch-ready" once the compositor has its wl_touch, so
// that a test touches only then.
// --drag-source: a finger touching the window, or a left press, starts a
// drag and drop offering text (wl_data_device.start_drag with that serial),
// and logs "vela-pattern: drag-start", then "drag-target MIME" (or
// "drag-target none"), "drag-dropped", "drag-finished" or "drag-cancelled".
// Implies --log-pointer; with --log-touch a finger starts it on wl_touch.
// --drag-icon: the drag also shows a 16x16 magenta icon under the finger or
// the pointer (wl_data_device.start_drag's icon). Implies --drag-source.
// --move-on-touch / --resize-on-touch: a finger touching the window asks the
// compositor to move it (xdg_toplevel.move), or to resize it from its
// bottom-right corner (xdg_toplevel.resize), with that touch's serial, as
// apps drawing their own title bar do; logs "vela-pattern: grab-requested".
// Implies --log-touch.
// --drop-target: accepts text dropped on the window, logging
// "vela-pattern: drop-enter X Y", "drop-leave" and "drop X Y" (surface
// coordinates).
// --lock-pointer: locks the pointer (pointer-constraints) once it enters the
// window, as games do, and logs "vela-pattern: pointer-locked" and
// "vela-pattern: pointer-unlocked"; a middle click lets the pointer go (the
// lock is destroyed). Implies --log-pointer.
// --cycle-app-ids N: once the window is shown, sets N distinct app ids
// ("vela.pattern.cycle0", ...), each with a commit the compositor has
// handled before the next, then its own again, and logs
// "vela-pattern: app-ids-cycled": a client that keeps changing its app_id
// (the icon cache's budget, docs/memory-allocation-policy.md).
// --log-keys: writes "vela-pattern: keyboard-enter KEY..." with the keys held
// when the window gets the keyboard, and "vela-pattern: key KEY STATE" for
// every key event (evdev codes): what reaches the app of the keys the
// compositor keeps (Super's numbers).

#define _GNU_SOURCE
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ext-background-effect-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"

static struct wl_compositor* compositor;
static struct wl_shm* shm;
static struct xdg_wm_base* wmBase;
static struct wp_viewporter* viewporter;
static struct wp_fractional_scale_manager_v1* fractionalManager;
static struct zxdg_decoration_manager_v1* decorationManager;
static struct ext_background_effect_manager_v1* effectsManager;
static struct ext_background_effect_surface_v1* effect; // with --glass
static int glass;

static struct wl_surface* surface;
static struct wp_viewport* viewport;
static struct xdg_surface* xdgSurface;
static struct xdg_toplevel* toplevel;

static int logicalWidth = 401;
static int logicalHeight = 301;
static int pendingWidth;
static int pendingHeight;
static uint32_t scale120 = 120;
static int configured;
static int legacy;
static int running = 1;

#define POPUP_WIDTH 200
#define POPUP_HEIGHT 150
static int popupWanted;
static int popupX;
static int popupY;
static struct wl_surface* popupSurface;

static struct wl_display* connection;
struct transient_window {
    struct wl_surface* surface;
    int width, height;
    uint32_t color;
};

static struct transient_window transientWindows[2] = {
    { .width = 320, .height = 240, .color = 0xffaa33ccu },
    { .width = 320, .height = 240, .color = 0xff33cc66u },
};
static int transientDelayMs = -1;
static int transientMaximized;
static int transientSiblings;
static int fullscreenParent;
static int logPointer;
static int logTouch;
static int dragSource;
static int grabOnTouch; // 1 move, 2 resize from the bottom-right corner
static int dropTarget;
static int dragIcon; // --drag-icon
static int dragging; // one drag at a time: until it is finished or cancelled
static struct wl_data_device_manager *dataDeviceManager;
static struct wl_data_device *dataDevice;
static const char dragMime[] = "text/plain;charset=utf-8";
static int logKeys;
static double pointerX, pointerY; // surface coordinates
static int lockPointer;
static struct wl_seat* seat;
static struct zwp_pointer_constraints_v1* pointerConstraints;
static struct zwp_locked_pointer_v1* lockedPointer;
static int lockReleased; // let go: not locked again

static struct wl_surface* pointerSurface; // the one the pointer entered
static int cursorMode; // --cursor: 1 its own surface, 2 hidden
static struct wl_surface *cursorSurface;

// A 16x16 surface of one color (ARGB), committed.
static void drawSquare(struct wl_surface *target, uint32_t color)
{
    enum { SIDE = 16 };
    const size_t size = (size_t)SIDE * SIDE * 4;
    const int fd = memfd_create("vela-pattern-cursor", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
        perror("vela-pattern: memfd");
        exit(1);
    }
    uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        perror("vela-pattern: mmap");
        exit(1);
    }
    for (int i = 0; i < SIDE * SIDE; ++i) {
        pixels[i] = color;
    }
    munmap(pixels, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(pool, 0, SIDE, SIDE, SIDE * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(target, buffer, 0, 0);
    wl_surface_damage_buffer(target, 0, 0, SIDE, SIDE);
    wl_surface_commit(target);
}

static void drawCursor(void)
{
    cursorSurface = wl_compositor_create_surface(compositor);
    drawSquare(cursorSurface, 0xff00ff00u);
}

static void onLocked(void* data, struct zwp_locked_pointer_v1* locked)
{
    fprintf(stderr, "vela-pattern: pointer-locked\n");
}
static void onUnlocked(void* data, struct zwp_locked_pointer_v1* locked)
{
    fprintf(stderr, "vela-pattern: pointer-unlocked\n");
}
static const struct zwp_locked_pointer_v1_listener lockedListener = { onLocked, onUnlocked };

static void onPointerEnter(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* entered,
    wl_fixed_t x, wl_fixed_t y)
{
    pointerSurface = entered;
    pointerX = wl_fixed_to_double(x);
    pointerY = wl_fixed_to_double(y);
    if (cursorMode && entered == surface) {
        if (cursorMode == 1 && !cursorSurface) {
            drawCursor();
        }
        wl_pointer_set_cursor(pointer, serial, cursorMode == 1 ? cursorSurface : NULL, 0, 0);
    }
    // Like a game: once the pointer is on the window, it stays there.
    if (lockPointer && pointerConstraints && !lockedPointer && !lockReleased && entered == surface) {
        lockedPointer = zwp_pointer_constraints_v1_lock_pointer(pointerConstraints, surface, pointer, NULL,
            ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT);
        zwp_locked_pointer_v1_add_listener(lockedPointer, &lockedListener, NULL);
    }
}
static void onPointerLeave(void* data, struct wl_pointer* pointer, uint32_t serial, struct wl_surface* surface)
{
    pointerSurface = NULL;
}
static void onPointerMotion(void *data, struct wl_pointer *pointer, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    pointerX = wl_fixed_to_double(x);
    pointerY = wl_fixed_to_double(y);
}
static void onSourceTarget(void *data, struct wl_data_source *source, const char *mime)
{
    fprintf(stderr, "vela-pattern: drag-target %s\n", mime ? mime : "none");
}
static void onSourceSend(void *data, struct wl_data_source *source, const char *mime, int32_t fd)
{
    if (write(fd, "vela", 4) != 4) {
        fprintf(stderr, "vela-pattern: drag-send failed\n");
    }
    close(fd);
}
static void onSourceCancelled(void *data, struct wl_data_source *source)
{
    fprintf(stderr, "vela-pattern: drag-cancelled\n");
    dragging = 0;
    wl_data_source_destroy(source);
}
static void onSourceDropPerformed(void *data, struct wl_data_source *source)
{
    fprintf(stderr, "vela-pattern: drag-dropped\n");
}
static void onSourceFinished(void *data, struct wl_data_source *source)
{
    fprintf(stderr, "vela-pattern: drag-finished\n");
    dragging = 0;
    wl_data_source_destroy(source);
}
static void onSourceAction(void *data, struct wl_data_source *source, uint32_t action)
{
}

static const struct wl_data_source_listener sourceListener = {
    .target = onSourceTarget,
    .send = onSourceSend,
    .cancelled = onSourceCancelled,
    .dnd_drop_performed = onSourceDropPerformed,
    .dnd_finished = onSourceFinished,
    .action = onSourceAction,
};

// --drag-source: one drag at a time, from the window.
static void startDrag(struct wl_surface *origin, uint32_t serial)
{
    if (!dragSource || !dataDevice || dragging || origin != surface) {
        return;
    }
    dragging = 1;
    struct wl_data_source *source = wl_data_device_manager_create_data_source(dataDeviceManager);
    wl_data_source_add_listener(source, &sourceListener, NULL);
    wl_data_source_offer(source, dragMime);
    wl_data_source_set_actions(source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    struct wl_surface *icon = dragIcon ? wl_compositor_create_surface(compositor) : NULL;
    wl_data_device_start_drag(dataDevice, source, origin, icon, serial);
    if (icon) {
        drawSquare(icon, 0xffff00ffu); // its role first, then its buffer
    }
    fprintf(stderr, "vela-pattern: drag-start\n");
}

static double dropX, dropY;
static struct wl_data_offer *dropOffer;

static void onDataOffer(void *data, struct wl_data_device *device, struct wl_data_offer *offer)
{
}
static void onDataEnter(void *data, struct wl_data_device *device, uint32_t serial, struct wl_surface *entered,
    wl_fixed_t x, wl_fixed_t y, struct wl_data_offer *offer)
{
    if (dropOffer && dropOffer != offer) {
        wl_data_offer_destroy(dropOffer);
    }
    dropOffer = offer;
    if (!offer) {
        return;
    }
    dropX = wl_fixed_to_double(x);
    dropY = wl_fixed_to_double(y);
    if (dropTarget && entered == surface) {
        fprintf(stderr, "vela-pattern: drop-enter %.1f %.1f\n", dropX, dropY);
        wl_data_offer_accept(offer, serial, dragMime);
        wl_data_offer_set_actions(
            offer, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
    } else {
        wl_data_offer_accept(offer, serial, NULL);
    }
}
static void onDataLeave(void *data, struct wl_data_device *device)
{
    if (dropTarget && dropOffer) {
        fprintf(stderr, "vela-pattern: drop-leave\n");
    }
}
static void onDataMotion(void *data, struct wl_data_device *device, uint32_t time, wl_fixed_t x, wl_fixed_t y)
{
    dropX = wl_fixed_to_double(x);
    dropY = wl_fixed_to_double(y);
}
static void onDataDrop(void *data, struct wl_data_device *device)
{
    if (!dropOffer) {
        return;
    }
    if (dropTarget) {
        fprintf(stderr, "vela-pattern: drop %.1f %.1f\n", dropX, dropY);
        wl_data_offer_finish(dropOffer);
    }
    wl_data_offer_destroy(dropOffer);
    dropOffer = NULL;
}
static void onDataSelection(void *data, struct wl_data_device *device, struct wl_data_offer *offer)
{
    if (offer && offer != dropOffer) {
        wl_data_offer_destroy(offer);
    }
}

static const struct wl_data_device_listener dataDeviceListener = {
    .data_offer = onDataOffer,
    .enter = onDataEnter,
    .leave = onDataLeave,
    .motion = onDataMotion,
    .drop = onDataDrop,
    .selection = onDataSelection,
};

static void onPointerButton(void* data, struct wl_pointer* pointer, uint32_t serial, uint32_t time, uint32_t button,
    uint32_t state)
{
    if (button == 0x110 && state == WL_POINTER_BUTTON_STATE_PRESSED) { // BTN_LEFT
        startDrag(pointerSurface, serial);
    }
    const char* where = !pointerSurface ? "none" : pointerSurface == popupSurface ? "popup" : "window";
    fprintf(stderr, "vela-pattern: pointer-button %u %u %s\n", button, state, where);
    fprintf(stderr, "vela-pattern: pointer-button-at %u %u %.1f %.1f\n", button, state, pointerX, pointerY);
    if (lockedPointer && button == 0x112 && state == WL_POINTER_BUTTON_STATE_RELEASED) { // BTN_MIDDLE
        zwp_locked_pointer_v1_destroy(lockedPointer);
        lockedPointer = NULL;
        lockReleased = 1;
        fprintf(stderr, "vela-pattern: pointer-released\n");
    }
}
static void onPointerAxis(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis, wl_fixed_t value)
{
    fprintf(stderr, "vela-pattern: pointer-axis %u %.2f\n", axis, wl_fixed_to_double(value));
}
static void onPointerFrame(void *data, struct wl_pointer *pointer)
{
    fprintf(stderr, "vela-pattern: pointer-frame\n");
}
static void onPointerAxisSource(void *data, struct wl_pointer *pointer, uint32_t source)
{
}
static void onPointerAxisStop(void *data, struct wl_pointer *pointer, uint32_t time, uint32_t axis)
{
    fprintf(stderr, "vela-pattern: pointer-axis-stop %u\n", axis);
}
static void onPointerAxisDiscrete(void *data, struct wl_pointer *pointer, uint32_t axis, int32_t discrete)
{
}

static const struct wl_pointer_listener pointerListener = {
    .enter = onPointerEnter,
    .leave = onPointerLeave,
    .motion = onPointerMotion,
    .button = onPointerButton,
    .axis = onPointerAxis,
    .frame = onPointerFrame,
    .axis_source = onPointerAxisSource,
    .axis_stop = onPointerAxisStop,
    .axis_discrete = onPointerAxisDiscrete,
};

static void onTouchDown(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, struct wl_surface *touched,
    int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    fprintf(stderr, "vela-pattern: touch-down %d %.1f %.1f\n", id, wl_fixed_to_double(x), wl_fixed_to_double(y));
    startDrag(touched, serial);
    if (grabOnTouch && touched == surface) {
        if (grabOnTouch == 1) {
            xdg_toplevel_move(toplevel, seat, serial);
        } else {
            xdg_toplevel_resize(toplevel, seat, serial, XDG_TOPLEVEL_RESIZE_EDGE_BOTTOM_RIGHT);
        }
        fprintf(stderr, "vela-pattern: grab-requested\n");
    }
}
static void onTouchUp(void *data, struct wl_touch *touch, uint32_t serial, uint32_t time, int32_t id)
{
    fprintf(stderr, "vela-pattern: touch-up %d\n", id);
}
static void onTouchMotion(void *data, struct wl_touch *touch, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    fprintf(stderr, "vela-pattern: touch-motion %d %.1f %.1f\n", id, wl_fixed_to_double(x), wl_fixed_to_double(y));
}
static void onTouchFrame(void *data, struct wl_touch *touch)
{
    fprintf(stderr, "vela-pattern: touch-frame\n");
}
static void onTouchCancel(void *data, struct wl_touch *touch)
{
    fprintf(stderr, "vela-pattern: touch-cancel\n");
}

static const struct wl_touch_listener touchListener = {
    .down = onTouchDown,
    .up = onTouchUp,
    .motion = onTouchMotion,
    .frame = onTouchFrame,
    .cancel = onTouchCancel,
};

static void onKeymap(void *data, struct wl_keyboard *keyboard, uint32_t format, int32_t fd, uint32_t size)
{
    close(fd);
}
static void onKeyboardEnter(
    void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *entered, struct wl_array *keys)
{
    char line[256] = "vela-pattern: keyboard-enter";
    const uint32_t *pressed = keys->data;
    for (size_t i = 0; i < keys->size / sizeof(*pressed); i++) {
        const size_t used = strlen(line);
        snprintf(line + used, sizeof(line) - used, " %u", pressed[i]);
    }
    fprintf(stderr, "%s\n", line);
}
static void onKeyboardLeave(void *data, struct wl_keyboard *keyboard, uint32_t serial, struct wl_surface *left)
{
}
static void onKey(
    void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t time, uint32_t key, uint32_t state)
{
    fprintf(stderr, "vela-pattern: key %u %u\n", key, state);
}
static void onModifiers(void *data, struct wl_keyboard *keyboard, uint32_t serial, uint32_t depressed, uint32_t latched,
    uint32_t locked, uint32_t group)
{
}
static void onRepeatInfo(void *data, struct wl_keyboard *keyboard, int32_t rate, int32_t delay)
{
}

static const struct wl_keyboard_listener keyboardListener = {
    .keymap = onKeymap,
    .enter = onKeyboardEnter,
    .leave = onKeyboardLeave,
    .key = onKey,
    .modifiers = onModifiers,
    .repeat_info = onRepeatInfo,
};

static void onTouchReady(void *data, struct wl_callback *callback, uint32_t serial)
{
    wl_callback_destroy(callback);
    fprintf(stderr, "vela-pattern: touch-ready\n");
}

static const struct wl_callback_listener touchReadyListener = { .done = onTouchReady };

static void onSeatCapabilities(void* data, struct wl_seat* seat, uint32_t capabilities)
{
    static struct wl_pointer* pointer;
    static struct wl_keyboard *keyboard;
    static struct wl_touch *touch;
    // A capability that goes away takes its object with it: a new one when
    // it comes back (the release requests are wl_seat version 3's).
    const int release = wl_seat_get_version(seat) >= 3;
    if (touch && !(capabilities & WL_SEAT_CAPABILITY_TOUCH)) {
        release ? wl_touch_release(touch) : wl_touch_destroy(touch);
        touch = NULL;
    }
    if (pointer && !(capabilities & WL_SEAT_CAPABILITY_POINTER)) {
        release ? wl_pointer_release(pointer) : wl_pointer_destroy(pointer);
        pointer = NULL;
        pointerSurface = NULL;
        if (lockedPointer) {
            zwp_locked_pointer_v1_destroy(lockedPointer);
            lockedPointer = NULL;
        }
    }
    if (keyboard && !(capabilities & WL_SEAT_CAPABILITY_KEYBOARD)) {
        release ? wl_keyboard_release(keyboard) : wl_keyboard_destroy(keyboard);
        keyboard = NULL;
    }
    if (logTouch && (capabilities & WL_SEAT_CAPABILITY_TOUCH) && !touch) {
        touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(touch, &touchListener, NULL);
        // Answered once the compositor has handled get_touch.
        wl_callback_add_listener(wl_display_sync(connection), &touchReadyListener, NULL);
    }
    if (logPointer && (capabilities & WL_SEAT_CAPABILITY_POINTER) && !pointer) {
        pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(pointer, &pointerListener, NULL);
    }
    if (logKeys && (capabilities & WL_SEAT_CAPABILITY_KEYBOARD) && !keyboard) {
        keyboard = wl_seat_get_keyboard(seat);
        wl_keyboard_add_listener(keyboard, &keyboardListener, NULL);
    }
}

static void onSeatName(void *data, struct wl_seat *seat, const char *name)
{
}

static const struct wl_seat_listener seatListener = { .capabilities = onSeatCapabilities, .name = onSeatName };

static void onGlobal(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
    if ((logPointer || logKeys || logTouch || dropTarget) && !seat && !strcmp(interface, wl_seat_interface.name)) {
        // Version 5: pointer frames (to tell a press and a release apart in
        // time) and axis stops; key repeat info to answer.
        seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(seat, &seatListener, NULL);
    } else if ((dragSource || dropTarget) && !strcmp(interface, wl_data_device_manager_interface.name)) {
        dataDeviceManager =
            wl_registry_bind(registry, name, &wl_data_device_manager_interface, version < 3 ? version : 3);
    } else if (lockPointer && !strcmp(interface, zwp_pointer_constraints_v1_interface.name)) {
        pointerConstraints = wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1);
    } else if (!strcmp(interface, wl_compositor_interface.name)) {
        compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (glass && !strcmp(interface, ext_background_effect_manager_v1_interface.name)) {
        effectsManager = wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1);
    } else if (!strcmp(interface, zxdg_decoration_manager_v1_interface.name)) {
        decorationManager = wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
    } else if (!strcmp(interface, xdg_wm_base_interface.name)) {
        wmBase = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    } else if (!strcmp(interface, wp_viewporter_interface.name)) {
        viewporter = wl_registry_bind(registry, name, &wp_viewporter_interface, 1);
    } else if (!strcmp(interface, wp_fractional_scale_manager_v1_interface.name)) {
        fractionalManager = wl_registry_bind(registry, name, &wp_fractional_scale_manager_v1_interface, 1);
    }
}

static void onGlobalRemove(void* data, struct wl_registry* registry, uint32_t name) { }

static const struct wl_registry_listener registryListener = { onGlobal, onGlobalRemove };

static void onBufferRelease(void* data, struct wl_buffer* buffer)
{
    wl_buffer_destroy(buffer);
}

static const struct wl_buffer_listener bufferListener = { onBufferRelease };

// Buffer size as fractional-scale-v1 wants it: the logical size times the
// scale, rounded.
static int physical(int logical)
{
    return (int)((logical * (int64_t)scale120 + 60) / 120);
}

static void draw(void)
{
    const int width = physical(logicalWidth);
    const int height = physical(logicalHeight);
    const int stride = width * 4;
    const size_t size = (size_t)stride * height;

    const int fd = memfd_create("vela-pattern", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
        perror("vela-pattern: memfd");
        exit(1);
    }
    uint32_t* pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) {
            uint32_t color;
            if (glass) {
                color = 0x80000000u; // black at 50%, premultiplied
            } else if (legacy) {
                // Four quadrants: one-pixel horizontal and vertical lines, a
                // checkerboard, and a black border on white.
                const int left = x < width / 2;
                const int top = y < height / 2;
                const int on = top ? (left ? y & 1 : x & 1) : (left ? (x ^ y) & 1 : (x % 16 == 0 || y % 16 == 0));
                color = on ? 0xff000000u : 0xffffffffu;
            } else {
                const uint32_t r = (uint32_t)x & 255;
                const uint32_t g = (uint32_t)y & 255;
                const uint32_t b = ((uint32_t)(x >> 8) & 15) << 4 | ((uint32_t)(y >> 8) & 15);
                color = 0xff000000u | r << 16 | g << 8 | b;
            }
            pixels[y * width + x] = color;
        }
    }
    munmap(pixels, size);

    struct wl_shm_pool* pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(
        pool, 0, width, height, stride, glass ? WL_SHM_FORMAT_ARGB8888 : WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(buffer, &bufferListener, NULL);
    wl_shm_pool_destroy(pool);
    close(fd);

    if (effect) {
        // "Everything", the way toolkits ask for the whole surface.
        struct wl_region* region = wl_compositor_create_region(compositor);
        wl_region_add(region, 0, 0, INT32_MAX, INT32_MAX);
        ext_background_effect_surface_v1_set_blur_region(effect, region);
        wl_region_destroy(region);
    }
    wp_viewport_set_destination(viewport, logicalWidth, logicalHeight);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, width, height);
    wl_surface_commit(surface);
    fprintf(stderr, "vela-pattern: %dx%d logical, scale %u/120, buffer %dx%d\n", logicalWidth, logicalHeight,
        scale120, width, height);
}

// The menu: a magenta rectangle at scale 1.
static void drawPopup(void)
{
    const int stride = POPUP_WIDTH * 4;
    const size_t size = (size_t)stride * POPUP_HEIGHT;
    const int fd = memfd_create("vela-pattern-popup", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
        perror("vela-pattern: memfd");
        exit(1);
    }
    uint32_t* pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    for (int i = 0; i < POPUP_WIDTH * POPUP_HEIGHT; ++i) {
        pixels[i] = 0xffff00ffu;
    }
    munmap(pixels, size);
    struct wl_shm_pool* pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer* buffer
        = wl_shm_pool_create_buffer(pool, 0, POPUP_WIDTH, POPUP_HEIGHT, stride, WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(buffer, &bufferListener, NULL);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(popupSurface, buffer, 0, 0);
    wl_surface_damage_buffer(popupSurface, 0, 0, POPUP_WIDTH, POPUP_HEIGHT);
    wl_surface_commit(popupSurface);
}

static void onPopupSurfaceConfigure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    xdg_surface_ack_configure(xdg, serial);
    drawPopup();
}

static const struct xdg_surface_listener popupSurfaceListener = { onPopupSurfaceConfigure };

static void onPopupConfigure(void* data, struct xdg_popup* popup, int32_t x, int32_t y, int32_t width, int32_t height)
{
    fprintf(stderr, "vela-pattern: popup at %d,%d (%dx%d)\n", x, y, width, height);
}

static void onPopupDone(void* data, struct xdg_popup* popup) { }
static void onPopupRepositioned(void* data, struct xdg_popup* popup, uint32_t token) { }

static const struct xdg_popup_listener popupListener = { onPopupConfigure, onPopupDone, onPopupRepositioned };

static void openPopup(void)
{
    struct xdg_positioner* positioner = xdg_wm_base_create_positioner(wmBase);
    xdg_positioner_set_size(positioner, POPUP_WIDTH, POPUP_HEIGHT);
    xdg_positioner_set_anchor_rect(positioner, popupX, popupY, 1, 1);
    xdg_positioner_set_anchor(positioner, XDG_POSITIONER_ANCHOR_TOP_LEFT);
    xdg_positioner_set_gravity(positioner, XDG_POSITIONER_GRAVITY_BOTTOM_RIGHT);
    xdg_positioner_set_constraint_adjustment(positioner,
        XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_X | XDG_POSITIONER_CONSTRAINT_ADJUSTMENT_SLIDE_Y);
    popupSurface = wl_compositor_create_surface(compositor);
    struct xdg_surface* xdg = xdg_wm_base_get_xdg_surface(wmBase, popupSurface);
    xdg_surface_add_listener(xdg, &popupSurfaceListener, NULL);
    struct xdg_popup* popup = xdg_surface_get_popup(xdg, xdgSurface, positioner);
    xdg_popup_add_listener(popup, &popupListener, NULL);
    xdg_positioner_destroy(positioner);
    wl_surface_commit(popupSurface);
}

// A second xdg_toplevel, not an xdg_popup: exercises initial placement
// against the mapped parent's monitor, and the XDG configure handshake.
static void drawTransient(struct transient_window* window)
{
    const int width = window->width, height = window->height;
    const int stride = width * 4;
    const size_t size = (size_t)stride * height;
    const int fd = memfd_create("vela-pattern-transient", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
        perror("vela-pattern: transient memfd");
        exit(1);
    }
    uint32_t* pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        perror("vela-pattern: transient mmap");
        exit(1);
    }
    for (int i = 0; i < width * height; ++i) {
        pixels[i] = window->color;
    }
    munmap(pixels, size);
    struct wl_shm_pool* pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer* buffer = wl_shm_pool_create_buffer(pool, 0, width, height, stride, WL_SHM_FORMAT_XRGB8888);
    wl_buffer_add_listener(buffer, &bufferListener, NULL);
    wl_shm_pool_destroy(pool);
    close(fd);
    wl_surface_attach(window->surface, buffer, 0, 0);
    wl_surface_damage_buffer(window->surface, 0, 0, width, height);
    wl_surface_commit(window->surface);
}

static void onTransientSurfaceConfigure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    xdg_surface_ack_configure(xdg, serial);
    drawTransient(data);
}
static const struct xdg_surface_listener transientSurfaceListener = { onTransientSurfaceConfigure };

static void onTransientConfigure(void* data, struct xdg_toplevel* t, int32_t width, int32_t height,
    struct wl_array* states)
{
    struct transient_window* window = data;
    if (width > 0 && height > 0) {
        window->width = width;
        window->height = height;
    }
}
static void onTransientClose(void* data, struct xdg_toplevel* t) { running = 0; }
static const struct xdg_toplevel_listener transientToplevelListener = {
    .configure = onTransientConfigure,
    .close = onTransientClose,
};

static void openTransient(int index)
{
    struct transient_window* window = &transientWindows[index];
    window->surface = wl_compositor_create_surface(compositor);
    struct xdg_surface* xdg = xdg_wm_base_get_xdg_surface(wmBase, window->surface);
    xdg_surface_add_listener(xdg, &transientSurfaceListener, window);
    struct xdg_toplevel* child = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(child, &transientToplevelListener, window);
    xdg_toplevel_set_parent(child, toplevel);
    xdg_toplevel_set_title(child, index ? "vela-pattern-transient-2" : "vela-pattern-transient");
    xdg_toplevel_set_app_id(child, index ? "vela.pattern.transient.2" : "vela.pattern.transient");
    if (transientMaximized) {
        xdg_toplevel_set_maximized(child);
    }
    wl_surface_commit(window->surface);
}

static void onPreferredScale(void* data, struct wp_fractional_scale_v1* fractional, uint32_t scale)
{
    if (legacy || scale == scale120) {
        return;
    }
    scale120 = scale;
    if (configured) {
        draw();
    }
}

static const struct wp_fractional_scale_v1_listener fractionalListener = { onPreferredScale };

static void onPing(void* data, struct xdg_wm_base* base, uint32_t serial)
{
    xdg_wm_base_pong(base, serial);
}

static const struct xdg_wm_base_listener wmBaseListener = { onPing };

static void onSurfaceConfigure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    xdg_surface_ack_configure(xdg, serial);
    if (pendingWidth > 0 && pendingHeight > 0) {
        logicalWidth = pendingWidth;
        logicalHeight = pendingHeight;
    }
    configured = 1;
    draw();
    if (popupWanted && !popupSurface) {
        openPopup();
    }
    if (transientDelayMs >= 0 && !transientWindows[0].surface) {
        // Let the parent map so the harness can move it to another output.
        wl_display_flush(connection);
        if (transientDelayMs > 0) {
            usleep((useconds_t)transientDelayMs * 1000);
        }
        openTransient(0);
        if (transientSiblings) {
            openTransient(1);
        }
    }
}

static const struct xdg_surface_listener surfaceListener = { onSurfaceConfigure };

static void onToplevelConfigure(void* data, struct xdg_toplevel* t, int32_t width, int32_t height, struct wl_array* states)
{
    pendingWidth = width;
    pendingHeight = height;
}

static void onToplevelClose(void* data, struct xdg_toplevel* t)
{
    running = 0;
}

static void onConfigureBounds(void* data, struct xdg_toplevel* t, int32_t width, int32_t height) { }
static void onWmCapabilities(void* data, struct xdg_toplevel* t, struct wl_array* capabilities) { }

static const struct xdg_toplevel_listener toplevelListener = {
    onToplevelConfigure, onToplevelClose, onConfigureBounds, onWmCapabilities,
};

int main(int argc, char** argv)
{
    int arg = 1;
    const char* appId = "vela.pattern";
    const char *title = "vela-pattern";
    int decorated = 0;
    int cycleAppIds = 0;
    for (; arg < argc && !strncmp(argv[arg], "--", 2); ++arg) {
        if (!strcmp(argv[arg], "--scale1")) {
            legacy = 1;
        } else if (!strcmp(argv[arg], "--decorated")) {
            decorated = 1;
        } else if (!strcmp(argv[arg], "--glass")) {
            glass = 1;
        } else if (!strcmp(argv[arg], "--popup") && arg + 1 < argc
            && sscanf(argv[arg + 1], "%d,%d", &popupX, &popupY) == 2) {
            popupWanted = 1;
            ++arg;
        } else if (!strcmp(argv[arg], "--transient-delay") && arg + 1 < argc) {
            transientDelayMs = atoi(argv[++arg]);
            if (transientDelayMs < 0 || transientDelayMs > 15000) {
                fprintf(stderr, "vela-pattern: transient delay must be 0..15000 ms\n");
                return 1;
            }
        } else if (!strcmp(argv[arg], "--transient-maximized")) {
            transientMaximized = 1;
        } else if (!strcmp(argv[arg], "--transient-siblings")) {
            transientSiblings = 1;
        } else if (!strcmp(argv[arg], "--cursor")) {
            // A missing value is an error too, never an option skipped.
            ++arg;
            cursorMode = arg >= argc ? 0 : !strcmp(argv[arg], "surface") ? 1 : !strcmp(argv[arg], "hidden") ? 2 : 0;
            if (!cursorMode) {
                fprintf(stderr, "vela-pattern: --cursor surface or hidden\n");
                return 1;
            }
            logPointer = 1;
        } else if (!strcmp(argv[arg], "--log-pointer")) {
            logPointer = 1;
        } else if (!strcmp(argv[arg], "--log-touch")) {
            logTouch = 1;
        } else if (!strcmp(argv[arg], "--move-on-touch")) {
            grabOnTouch = logTouch = 1;
        } else if (!strcmp(argv[arg], "--resize-on-touch")) {
            grabOnTouch = 2;
            logTouch = 1;
        } else if (!strcmp(argv[arg], "--drag-source")) {
            dragSource = logPointer = 1;
        } else if (!strcmp(argv[arg], "--drag-icon")) {
            dragIcon = dragSource = logPointer = 1;
        } else if (!strcmp(argv[arg], "--drop-target")) {
            dropTarget = 1;
        } else if (!strcmp(argv[arg], "--log-keys")) {
            logKeys = 1;
        } else if (!strcmp(argv[arg], "--lock-pointer")) {
            logPointer = lockPointer = 1;
        } else if (!strcmp(argv[arg], "--fullscreen-parent")) {
            fullscreenParent = 1;
        } else if (!strcmp(argv[arg], "--cycle-app-ids") && arg + 1 < argc) {
            cycleAppIds = atoi(argv[++arg]);
        } else if (!strcmp(argv[arg], "--app-id") && arg + 1 < argc) {
            // For tests that depend on the app (system dialogs).
            appId = argv[++arg];
        } else if (!strcmp(argv[arg], "--title") && arg + 1 < argc) {
            title = argv[++arg];
        }
    }
    if (arg + 1 < argc) {
        logicalWidth = atoi(argv[arg]);
        logicalHeight = atoi(argv[arg + 1]);
    }
    struct wl_display* display = wl_display_connect(NULL);
    connection = display;
    if (!display) {
        fprintf(stderr, "vela-pattern: no Wayland session (WAYLAND_DISPLAY)\n");
        return 1;
    }
    wl_registry_add_listener(wl_display_get_registry(display), &registryListener, NULL);
    wl_display_roundtrip(display);
    if (dataDeviceManager && seat) {
        dataDevice = wl_data_device_manager_get_data_device(dataDeviceManager, seat);
        wl_data_device_add_listener(dataDevice, &dataDeviceListener, NULL);
    }
    if (!compositor || !shm || !wmBase || !viewporter || !fractionalManager) {
        fprintf(stderr, "vela-pattern: missing protocols (viewporter, fractional-scale-v1)\n");
        return 1;
    }
    xdg_wm_base_add_listener(wmBase, &wmBaseListener, NULL);
    if (glass && !effectsManager) {
        fprintf(stderr, "vela-pattern: no ext-background-effect-v1\n");
        return 1;
    }

    surface = wl_compositor_create_surface(compositor);
    viewport = wp_viewporter_get_viewport(viewporter, surface);
    struct wp_fractional_scale_v1* fractional
        = wp_fractional_scale_manager_v1_get_fractional_scale(fractionalManager, surface);
    wp_fractional_scale_v1_add_listener(fractional, &fractionalListener, NULL);
    xdgSurface = xdg_wm_base_get_xdg_surface(wmBase, surface);
    xdg_surface_add_listener(xdgSurface, &surfaceListener, NULL);
    if (glass) {
        effect = ext_background_effect_manager_v1_get_background_effect(effectsManager, surface);
    }
    toplevel = xdg_surface_get_toplevel(xdgSurface);
    xdg_toplevel_add_listener(toplevel, &toplevelListener, NULL);
    xdg_toplevel_set_title(toplevel, title);
    xdg_toplevel_set_app_id(toplevel, appId);
    if (fullscreenParent) {
        xdg_toplevel_set_fullscreen(toplevel, NULL);
    }
    if (decorated) {
        if (!decorationManager) {
            fprintf(stderr, "vela-pattern: no xdg-decoration\n");
            return 1;
        }
        struct zxdg_toplevel_decoration_v1* decoration
            = zxdg_decoration_manager_v1_get_toplevel_decoration(decorationManager, toplevel);
        zxdg_toplevel_decoration_v1_set_mode(decoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    wl_surface_commit(surface);

    while (running && wl_display_dispatch(display) != -1) {
        if (cycleAppIds > 0 && configured) {
            for (int i = 0; i < cycleAppIds; ++i) {
                char cycled[64];
                snprintf(cycled, sizeof(cycled), "vela.pattern.cycle%d", i);
                xdg_toplevel_set_app_id(toplevel, cycled);
                wl_surface_commit(surface);
                wl_display_roundtrip(display);
            }
            xdg_toplevel_set_app_id(toplevel, appId);
            wl_surface_commit(surface);
            wl_display_roundtrip(display);
            cycleAppIds = 0;
            fprintf(stderr, "vela-pattern: app-ids-cycled\n");
        }
    }
    return 0;
}
