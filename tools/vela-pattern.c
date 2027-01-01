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
// Usage: vela-pattern [--scale1] [--app-id ID] [--title TITLE] [--decorated] [--glass] [--see-through] [--popup X,Y]
//                     [--cursor surface|hidden] [--shadow-margins]
//                     [WIDTH HEIGHT]   (logical; default 401x301)
//
// --scale1: like an old app, always draws at scale 1 (the compositor must
// magnify): one-pixel lines and a checkerboard, to judge the filter.
// --decorated: asks for Vela's title bar (xdg-decoration), like Qt and KDE
// apps.
// --window-icon: magenta before mapping, cyan on left click, cleared on right click.
// --window-icon-name NAME: start with this theme name alone instead of magenta.
// --shadow-margins: like a client-side decoration, extend the surface by
// 8 units around the window geometry only while floating.
// --title TITLE: the window's title instead of "vela-pattern" (title text
// whose ink leaves the line box, for the title bar's tests).
// --app-menu SERVICE PATH: says where on D-Bus its menu bar is
// (org_kde_kwin_appmenu), for the title bar.
// --glass: instead of the pattern, a 50% black fill (ARGB) with the blur
// behind all of it (ext-background-effect-v1), like Vela's apps with a theme's
// see-through background: for the blur tests of windows.
// --see-through: the same fill without the blur, like a transparent terminal.
// --fixed-size: minimum and maximum size are the window's, and it keeps that
// size whatever the compositor asks, like many dialogs.
// --keep-size: it keeps its size too, but doesn't say so in advance.
// --late-size MS: answers a new size with an image of the old one, and draws
// at the new one MS later, like apps that lay out in another thread.
// --popup X,Y: also opens a 200x150 magenta menu (xdg-popup), anchored at
// point (X, Y) of the window; it may slide to stay on screen.
// --popup-on-hover: opens that menu when the pointer first moves over the
// window or its transient instead, on the one it is over, like a tooltip.
// --transient-delay MS: after the parent maps, opens another xdg_toplevel
// with xdg_toplevel.set_parent; used by multi-output functional tests.
// --transient-maximized: initially maximizes that child.
// --foreign PATH: read xdg-foreign commands from this FIFO, one per line.
// --parent HANDLE: import an xdg-foreign parent before the initial commit.
// --transient-sizes PATH: for each line "WIDTH HEIGHT" in this FIFO, that child
// takes the size on its own, as when an app unfolds a dialog. "fullscreen": it
// asks for that. "hide" and "show": without a buffer, the same window. "dialog":
// it becomes the first window's.
// --transient-siblings: create two overlapping siblings to test Z-order.
// --transient-independent: the child has no parent: another window of the app,
// which ends with the last of the two.
// --transient-nested: the second is a dialog of the first instead. Twice: a
// third one, blue, is a dialog of the second.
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
// --log-touch-times adds "vela-pattern: touch-time ID MS" for each event
// with a timestamp, to compare the intervals before and after edge replay.
// --drag-source: a finger touching the window, or a left press, starts a
// drag and drop offering text (wl_data_device.start_drag with that serial),
// and logs "vela-pattern: drag-start", then "drag-target MIME" (or
// "drag-target none"), "drag-dropped", "drag-finished" or "drag-cancelled".
// Implies --log-pointer; with --log-touch a finger starts it on wl_touch.
// --drag-icon: the drag also shows a 16x16 magenta icon under the finger or
// the pointer (wl_data_device.start_drag's icon). Implies --drag-source.
// --internal-drag: ask for an app-local drag with no data offer on touch.
// --lock-with-hint: lock once and put the cursor at (45,67) on unlock.
// --move-on-touch / --resize-on-touch: a finger touching the window asks the
// compositor to move it (xdg_toplevel.move), or to resize it from its
// bottom-right corner (xdg_toplevel.resize), with that touch's serial, as
// apps drawing their own title bar do; logs "vela-pattern: grab-requested".
// Implies --log-touch.
// --menu-on-touch asks for the menu with the touch-down serial,
// --menu-after-touch waits until the finger has lifted to use it.
// --move-child-on-touch moves a 16x16 subsurface from (40,40) to (80,60)
// on touch down. Both options imply --log-touch.
// --drop-target: accepts text dropped on the window, logging
// "vela-pattern: drop-enter X Y", "drop-leave" and "drop X Y" (surface
// coordinates).
// --drag-window: ask the compositor to move on left press or resize the
// right edge on right press, like an app with its own title bar. Logs buttons.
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
#include <fcntl.h>
#include <linux/input-event-codes.h>
#include <math.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <time.h>
#include <wayland-client.h>

#include "pattern-foreign.h"
#include "ext-background-effect-v1-client-protocol.h"
#include "fractional-scale-v1-client-protocol.h"
#include "kde-appmenu-client-protocol.h"
#include "pointer-constraints-unstable-v1-client-protocol.h"
#include "viewporter-client-protocol.h"
#include "xdg-decoration-unstable-v1-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#ifdef HAVE_XDG_TOPLEVEL_ICON
#include "xdg-toplevel-icon-v1-client-protocol.h"
static struct xdg_toplevel_icon_manager_v1 *iconManager;
static int windowIcon;
#endif

static struct wl_compositor* compositor;
static struct wl_shm* shm;
static struct xdg_wm_base* wmBase;
static struct wp_viewporter* viewporter;
static struct wp_fractional_scale_manager_v1* fractionalManager;
static struct zxdg_decoration_manager_v1* decorationManager;
static struct ext_background_effect_manager_v1* effectsManager;
static struct ext_background_effect_surface_v1* effect; // with --glass
static int glass;
static int seeThrough; // glass without the blur
static int fixedSize;
static int keepSize;
static int lateSizeMs;

static struct wl_surface* surface;
static struct wp_viewport* viewport;
static struct xdg_surface* xdgSurface;
static struct xdg_toplevel* toplevel;
static struct zxdg_toplevel_decoration_v1 *toplevelDecoration;

static int logicalWidth = 401;
static int logicalHeight = 301;
static int pendingWidth;
static int pendingHeight;
static int shadowMargins;
static int pendingMargin;
static int margin;
static uint32_t scale120 = 120;
static int configured;
static int legacy;
static int running = 1;
static int benchmark;
static unsigned benchmarkSequence;
static int maximized;

#define POPUP_WIDTH 200
#define POPUP_HEIGHT 150
static int popupWanted;
static int popupGrab;
static int popupOnHover;
static struct xdg_surface *popupParent;
static void openPopup(void);
static int popupX;
static int popupY;
static struct wl_surface* popupSurface;

static struct wl_display* connection;
struct transient_window {
    struct wl_surface* surface;
    struct xdg_surface *xdg;
    struct xdg_toplevel *toplevel;
    int width, height;
    uint32_t color;
};

static struct transient_window transientWindows[3] = {
    { .width = 320, .height = 240, .color = 0xffaa33ccu },
    { .width = 320, .height = 240, .color = 0xff33cc66u },
    { .width = 320, .height = 240, .color = 0xff3366ccu },
};
static int transientDelayMs = -1;
static int transientMaximized;
static int commands = -1; // --transient-sizes or --foreign
static int foreign;
static bool deferBuffer;
static const char *appId = "vela.pattern";
static const char *appMenuService; // --app-menu
static const char *appMenuPath;
static struct org_kde_kwin_appmenu_manager *appMenuManager;
static const char *parentHandle;
static int transientSiblings;
static int transientIndependent;
static int transientNested; // how many, each a dialog of the one before
static int fullscreenParent;
static int maximizedParent;
static int firstCommitDelayMs;
static int logPointer;
static int logTouch;
static int logTouchTimes;
static int dragSource;
static int internalDrag;
static int grabOnTouch; // 1 move, 2 resize from the bottom-right corner
static int menuOnTouch;
static uint32_t menuTouchSerial;
static int moveChildOnTouch;
static struct wl_subcompositor *subcompositor;
static struct wl_surface *childSurface;
static struct wl_subsurface *child;
static int dropTarget;
static int dragIcon; // --drag-icon
static int dragging; // one drag at a time: until it is finished or cancelled
static struct wl_data_device_manager *dataDeviceManager;
static struct wl_data_device *dataDevice;
static const char dragMime[] = "text/plain;charset=utf-8";
static int dragWindow;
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

// A 16x16 buffer of one color (ARGB).
enum { SQUARE_SIDE = 16 };

static struct wl_buffer *squareBuffer(uint32_t color)
{
    const size_t size = (size_t)SQUARE_SIDE * SQUARE_SIDE * 4;
    const int fd = memfd_create("vela-pattern-square", MFD_CLOEXEC);
    if (fd < 0 || ftruncate(fd, (off_t)size) < 0) {
        perror("vela-pattern: memfd");
        exit(1);
    }
    uint32_t *pixels = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (pixels == MAP_FAILED) {
        perror("vela-pattern: mmap");
        exit(1);
    }
    for (int i = 0; i < SQUARE_SIDE * SQUARE_SIDE; ++i) {
        pixels[i] = color;
    }
    munmap(pixels, size);
    struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, (int32_t)size);
    struct wl_buffer *buffer =
        wl_shm_pool_create_buffer(pool, 0, SQUARE_SIDE, SQUARE_SIDE, SQUARE_SIDE * 4, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    return buffer;
}

static void drawSquare(struct wl_surface *target, uint32_t color)
{
    wl_surface_attach(target, squareBuffer(color), 0, 0);
    wl_surface_damage_buffer(target, 0, 0, SQUARE_SIDE, SQUARE_SIDE);
    wl_surface_commit(target);
}

#ifdef HAVE_XDG_TOPLEVEL_ICON
static void setWindowIcon(uint32_t color, const char *name)
{
    if (!color && !name) {
        xdg_toplevel_icon_manager_v1_set_icon(iconManager, toplevel, NULL);
        return;
    }
    struct xdg_toplevel_icon_v1 *icon = xdg_toplevel_icon_manager_v1_create_icon(iconManager);
    struct wl_buffer *buffer = NULL;
    if (name) {
        xdg_toplevel_icon_v1_set_name(icon, name);
    } else {
        buffer = squareBuffer(color);
        xdg_toplevel_icon_v1_add_buffer(icon, buffer, 1);
    }
    xdg_toplevel_icon_manager_v1_set_icon(iconManager, toplevel, icon);
    // Both may go away before the surface commit that applies the new icon.
    xdg_toplevel_icon_v1_destroy(icon);
    if (buffer) {
        wl_buffer_destroy(buffer);
    }
}
#endif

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

// A round trip lets the test release the initiating button only after
// the compositor handled the request, even when it declined the request.
static void onRequestDone(void *data, struct wl_callback *callback, uint32_t serial)
{
    wl_callback_destroy(callback);
    fprintf(stderr, "vela-pattern: %s requested\n", (const char *)data);
}
static const struct wl_callback_listener requestListener = { .done = onRequestDone };

static void syncRequest(const char *request)
{
    struct wl_callback *sync = wl_display_sync(connection);
    if (!sync || wl_callback_add_listener(sync, &requestListener, (void *)request) < 0) {
        fprintf(stderr, "vela-pattern: cannot synchronize the %s request\n", request);
        exit(1);
    }
}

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
        const uint32_t lifetime = lockPointer == 2 ? ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_ONESHOT
                                                   : ZWP_POINTER_CONSTRAINTS_V1_LIFETIME_PERSISTENT;
        lockedPointer = zwp_pointer_constraints_v1_lock_pointer(pointerConstraints, surface, pointer, NULL, lifetime);
        zwp_locked_pointer_v1_add_listener(lockedPointer, &lockedListener, NULL);
        if (lockPointer == 2) {
            zwp_locked_pointer_v1_set_cursor_position_hint(lockedPointer, wl_fixed_from_int(45), wl_fixed_from_int(67));
            wl_surface_commit(surface);
        }
        syncRequest("lock");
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
    if (!popupOnHover || !popupWanted || popupSurface || !pointerSurface) {
        return;
    }
    popupParent = xdgSurface;
    for (int i = 0; i < 3; ++i) {
        if (pointerSurface == transientWindows[i].surface) {
            popupParent = transientWindows[i].xdg;
        }
    }
    openPopup();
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
static void endDrag(struct wl_data_source *source, struct wl_surface *icon)
{
    dragging = 0;
    wl_data_source_destroy(source);
    if (icon) {
        wl_surface_destroy(icon);
    }
}
static void onSourceCancelled(void *data, struct wl_data_source *source)
{
    fprintf(stderr, "vela-pattern: drag-cancelled\n");
    endDrag(source, data);
}
static void onSourceDropPerformed(void *data, struct wl_data_source *source)
{
    fprintf(stderr, "vela-pattern: drag-dropped\n");
}
static void onSourceFinished(void *data, struct wl_data_source *source)
{
    fprintf(stderr, "vela-pattern: drag-finished\n");
    endDrag(source, data);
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
    struct wl_surface *icon = dragIcon ? wl_compositor_create_surface(compositor) : NULL;
    wl_data_source_add_listener(source, &sourceListener, icon);
    wl_data_source_offer(source, dragMime);
    wl_data_source_set_actions(source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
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
    if (internalDrag) {
        fprintf(stderr, "vela-pattern: internal drag ended\n");
    }
    if (dropTarget && dropOffer) {
        fprintf(stderr, "vela-pattern: drop-leave\n");
    }
    if (dropOffer) {
        wl_data_offer_destroy(dropOffer);
        dropOffer = NULL;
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
#ifdef HAVE_XDG_TOPLEVEL_ICON
    if (iconManager && state == WL_POINTER_BUTTON_STATE_PRESSED && (button == BTN_LEFT || button == BTN_RIGHT)) {
        setWindowIcon(button == BTN_LEFT ? 0xff00ffffu : 0, NULL);
        wl_surface_commit(surface);
    }
#endif
    if (button == 0x110 && state == WL_POINTER_BUTTON_STATE_PRESSED) { // BTN_LEFT
        startDrag(pointerSurface, serial);
    }
    const char* where = !pointerSurface ? "none" : pointerSurface == popupSurface ? "popup" : "window";
    fprintf(stderr, "vela-pattern: pointer-button %u %u %s\n", button, state, where);
    fprintf(stderr, "vela-pattern: pointer-button-at %u %u %.1f %.1f\n", button, state, pointerX, pointerY);
    if (dragWindow && pointerSurface == surface && state == WL_POINTER_BUTTON_STATE_PRESSED
        && (button == BTN_LEFT || button == BTN_RIGHT)) {
        if (button == BTN_LEFT) {
            xdg_toplevel_move(toplevel, seat, serial);
        } else {
            xdg_toplevel_resize(toplevel, seat, serial, XDG_TOPLEVEL_RESIZE_EDGE_RIGHT);
        }
        syncRequest("drag");
    }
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
    if (logTouchTimes) {
        fprintf(stderr, "vela-pattern: touch-time %d %u\n", id, time);
    }
    if (touched == childSurface) {
        wl_subsurface_set_position(child, 80, 60);
        wl_surface_commit(surface);
        syncRequest("child move");
    }
    if (menuOnTouch && touched == surface) {
        if (menuOnTouch == 1) {
            xdg_toplevel_show_window_menu(toplevel, seat, serial, wl_fixed_to_int(x), wl_fixed_to_int(y));
            syncRequest("menu");
        } else if (!menuTouchSerial) {
            menuTouchSerial = serial;
        }
    }
    if (internalDrag && dataDevice && touched == surface) {
        wl_data_device_start_drag(dataDevice, NULL, surface, NULL, serial);
        syncRequest("internal drag");
    } else {
        startDrag(touched, serial);
    }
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
    if (logTouchTimes) {
        fprintf(stderr, "vela-pattern: touch-time %d %u\n", id, time);
    }
    if (menuTouchSerial) {
        xdg_toplevel_show_window_menu(toplevel, seat, menuTouchSerial, 10, 10);
        menuTouchSerial = 0;
        syncRequest("menu");
    }
}
static void onTouchMotion(void *data, struct wl_touch *touch, uint32_t time, int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    fprintf(stderr, "vela-pattern: touch-motion %d %.1f %.1f\n", id, wl_fixed_to_double(x), wl_fixed_to_double(y));
    if (logTouchTimes) {
        fprintf(stderr, "vela-pattern: touch-time %d %u\n", id, time);
    }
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
    if (foreign || parentHandle) {
        foreign_bind(registry, name, interface);
    }
    if ((logPointer || logKeys || logTouch || dropTarget) && !seat && !strcmp(interface, wl_seat_interface.name)) {
        // Version 5: pointer frames (to tell a press and a release apart in
        // time) and axis stops; key repeat info to answer.
        seat = wl_registry_bind(registry, name, &wl_seat_interface, version < 5 ? version : 5);
        wl_seat_add_listener(seat, &seatListener, NULL);
    } else if ((dragSource || internalDrag || dropTarget)
        && !strcmp(interface, wl_data_device_manager_interface.name)) {
        dataDeviceManager =
            wl_registry_bind(registry, name, &wl_data_device_manager_interface, version < 3 ? version : 3);
    } else if (lockPointer && !strcmp(interface, zwp_pointer_constraints_v1_interface.name)) {
        pointerConstraints = wl_registry_bind(registry, name, &zwp_pointer_constraints_v1_interface, 1);
    } else if (!strcmp(interface, wl_compositor_interface.name)) {
        compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (appMenuService && !strcmp(interface, org_kde_kwin_appmenu_manager_interface.name)) {
        appMenuManager = wl_registry_bind(registry, name, &org_kde_kwin_appmenu_manager_interface, 1);
    } else if (moveChildOnTouch && !strcmp(interface, wl_subcompositor_interface.name)) {
        subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
    } else if (glass && !strcmp(interface, ext_background_effect_manager_v1_interface.name)) {
        effectsManager = wl_registry_bind(registry, name, &ext_background_effect_manager_v1_interface, 1);
    } else if (!strcmp(interface, zxdg_decoration_manager_v1_interface.name)) {
        decorationManager = wl_registry_bind(registry, name, &zxdg_decoration_manager_v1_interface, 1);
    } else if (!strcmp(interface, wl_shm_interface.name)) {
        shm = wl_registry_bind(registry, name, &wl_shm_interface, 1);
#ifdef HAVE_XDG_TOPLEVEL_ICON
    } else if (windowIcon && !strcmp(interface, xdg_toplevel_icon_manager_v1_interface.name)) {
        iconManager = wl_registry_bind(registry, name, &xdg_toplevel_icon_manager_v1_interface, 1);
#endif
    } else if (!strcmp(interface, xdg_wm_base_interface.name)) {
        // The tiled states needed to hide client shadows arrived in version 2.
        uint32_t required = shadowMargins ? 2 : 1;
        if (version >= required) {
            wmBase = wl_registry_bind(registry, name, &xdg_wm_base_interface, required);
        }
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
    if (deferBuffer) {
        return;
    }
    const int surfaceWidth = logicalWidth + 2 * margin;
    const int surfaceHeight = logicalHeight + 2 * margin;
    const int width = physical(surfaceWidth);
    const int height = physical(surfaceHeight);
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
    wp_viewport_set_destination(viewport, surfaceWidth, surfaceHeight);
    wl_surface_attach(surface, buffer, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, width, height);
    wl_surface_commit(surface);
    fprintf(stderr, "vela-pattern: %dx%d logical, scale %u/120, buffer %dx%d\n", surfaceWidth, surfaceHeight, scale120,
        width, height);
    if (benchmark) {
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        printf("{\"event\":\"pattern\",\"method\":\"coordinate-pattern-v1\",\"protocol\":\"wayland\","
               "\"viewport\":true,\"sequence\":%u,\"logical_width\":%d,\"logical_height\":%d,"
               "\"scale120\":%u,\"buffer_width\":%d,\"buffer_height\":%d,\"maximized\":%s,"
               "\"monotonic_ns\":%llu}\n",
            ++benchmarkSequence, surfaceWidth, surfaceHeight, scale120, width, height, maximized ? "true" : "false",
            (unsigned long long)now.tv_sec * 1000000000ull + (unsigned long long)now.tv_nsec);
        fflush(stdout);
    }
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

static void onPopupDone(void *data, struct xdg_popup *popup)
{
    fprintf(stderr, "vela-pattern: popup dismissed\n");
}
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
    struct xdg_popup *popup = xdg_surface_get_popup(xdg, popupParent ? popupParent : xdgSurface, positioner);
    xdg_popup_add_listener(popup, &popupListener, NULL);
    if (popupGrab && seat) {
        xdg_popup_grab(popup, seat, 0);
    }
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

static void openTransient(int index);

static void onTransientSurfaceConfigure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    xdg_surface_ack_configure(xdg, serial);
    drawTransient(data);
    // Only a mapped window can be a parent.
    const int next = (int)((struct transient_window *)data - transientWindows) + 1;
    if (next <= transientNested && !transientWindows[next].surface) {
        openTransient(next);
    }
}
static const struct xdg_surface_listener transientSurfaceListener = { onTransientSurfaceConfigure };

static void onTransientConfigure(void* data, struct xdg_toplevel* t, int32_t width, int32_t height,
    struct wl_array* states)
{
    struct transient_window* window = data;
    fprintf(stderr, "vela-pattern: transient configure %dx%d\n", width, height);
    if (width > 0 && height > 0) {
        window->width = width;
        window->height = height;
    }
}
static void onTransientClose(void *data, struct xdg_toplevel *t)
{
    struct transient_window *window = data;
    if (!transientIndependent || !toplevel) {
        running = 0;
        return;
    }
    // Another window of the app: the app goes on without it, and the next
    // configure of the first one does not open it again.
    transientDelayMs = -1;
    xdg_toplevel_destroy(window->toplevel);
    xdg_surface_destroy(window->xdg);
    wl_surface_destroy(window->surface);
    window->toplevel = NULL;
    window->xdg = NULL;
    window->surface = NULL;
}
static const struct xdg_toplevel_listener transientToplevelListener = {
    .configure = onTransientConfigure,
    .close = onTransientClose,
};

// Exercise configure changes before the first buffer, without using a
// sleep to guess when the parent has moved to its new output.
static bool runForeignCommand(struct wl_display *display, const char *line)
{
    if (!strcmp(line, "remap") || !strcmp(line, "prepare-maximized")) {
        // Unmapping clears the app ID, even when reusing the same toplevel.
        xdg_toplevel_set_app_id(toplevel, appId);
        deferBuffer = !strcmp(line, "prepare-maximized");
        if (deferBuffer) {
            xdg_toplevel_set_maximized(toplevel);
        }
        wl_surface_commit(surface);
    } else if (!strcmp(line, "restore")) {
        xdg_toplevel_unset_maximized(toplevel);
    } else if (!strcmp(line, "present")) {
        deferBuffer = false;
        draw();
    } else if (!foreign_command(surface, line)) {
        fprintf(stderr, "vela-pattern: rejected xdg-foreign command\n");
        return false;
    }
    if (wl_display_roundtrip(display) < 0) {
        return false;
    }
    fprintf(stderr, "done %.6s\n", line);
    return true;
}

// Wait for the compositor or a command from the test driver.
static int dispatchOrResize(struct wl_display *display)
{
    while (wl_display_prepare_read(display) != 0) {
        if (wl_display_dispatch_pending(display) == -1) {
            return -1;
        }
    }
    wl_display_flush(display);
    struct pollfd ready[] = { { wl_display_get_fd(display), POLLIN, 0 }, { commands, POLLIN, 0 } };
    if (poll(ready, 2, -1) < 0 || !ready[0].revents) {
        wl_display_cancel_read(display);
    } else if (wl_display_read_events(display) == -1) {
        return -1;
    }
    static char line[512];
    static size_t length;
    struct transient_window *window = &transientWindows[0];
    char c;
    if (ready[1].revents && read(commands, &c, 1) == 1) {
        if (c != '\n') {
            line[length] = c;
            length += length < sizeof(line) - 1;
        } else {
            line[length] = '\0';
            length = 0;
            if (foreign) {
                if (!runForeignCommand(display, line)) {
                    return -1;
                }
            } else if (window->toplevel && !strcmp(line, "fullscreen")) {
                xdg_toplevel_set_fullscreen(window->toplevel, NULL);
            } else if (window->toplevel && !strcmp(line, "dialog")) {
                xdg_toplevel_set_parent(window->toplevel, toplevel);
            } else if (window->surface && !strcmp(line, "hide")) {
                wl_surface_attach(window->surface, NULL, 0, 0);
                wl_surface_commit(window->surface);
            } else if (window->surface && !strcmp(line, "show")) {
                // Unmapping cleared them. The configure draws it.
                xdg_toplevel_set_title(window->toplevel, "vela-pattern-transient");
                xdg_toplevel_set_app_id(window->toplevel, "vela.pattern.transient");
                wl_surface_commit(window->surface);
            } else if (window->surface && sscanf(line, "%d %d", &window->width, &window->height) == 2) {
                drawTransient(window);
            }
        }
    }
    return wl_display_dispatch_pending(display);
}

static void openTransient(int index)
{
    struct transient_window* window = &transientWindows[index];
    window->surface = wl_compositor_create_surface(compositor);
    struct xdg_surface* xdg = xdg_wm_base_get_xdg_surface(wmBase, window->surface);
    window->xdg = xdg;
    xdg_surface_add_listener(xdg, &transientSurfaceListener, window);
    struct xdg_toplevel* child = xdg_surface_get_toplevel(xdg);
    xdg_toplevel_add_listener(child, &transientToplevelListener, window);
    window->toplevel = child;
    if (!transientIndependent) {
        xdg_toplevel_set_parent(child, index && transientNested ? transientWindows[index - 1].toplevel : toplevel);
    }
    static const char *const titles[] = { "vela-pattern-transient", "vela-pattern-transient-2",
        "vela-pattern-transient-3" };
    xdg_toplevel_set_title(child, titles[index]);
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
    if (deferBuffer) {
        fprintf(stderr, "deferred %s configure\n", maximized ? "maximized" : "restored");
    }
    if (pendingWidth > 0 && pendingHeight > 0 && !fixedSize && !keepSize) {
        if (lateSizeMs > 0 && configured && (pendingWidth != logicalWidth || pendingHeight != logicalHeight)) {
            wl_surface_commit(surface);
            wl_display_flush(connection);
            fprintf(stderr, "vela-pattern: answered %dx%d with the old size\n", pendingWidth, pendingHeight);
            usleep((useconds_t)lateSizeMs * 1000);
        }
        logicalWidth = pendingWidth;
        logicalHeight = pendingHeight;
    }
    if (shadowMargins) {
        margin = pendingMargin;
        xdg_surface_set_window_geometry(xdg, margin, margin, logicalWidth, logicalHeight);
    }
    if (!configured) {
        fprintf(stderr, "vela-pattern: initial configure %dx%d\n", pendingWidth, pendingHeight);
        if (subcompositor) {
            childSurface = wl_compositor_create_surface(compositor);
            child = wl_subcompositor_get_subsurface(subcompositor, childSurface, surface);
            wl_subsurface_set_position(child, 40, 40);
            drawSquare(childSurface, 0xffff00ffu);
        }
        if (firstCommitDelayMs > 0) {
            wl_display_flush(connection);
            usleep((useconds_t)firstCommitDelayMs * 1000);
        }
    }
    configured = 1;
    draw();
    if (popupWanted && !popupOnHover && !popupSurface) {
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
    maximized = 0;
    pendingMargin = shadowMargins ? 8 : 0;
    uint32_t *state;
    wl_array_for_each(state, states)
    {
        if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED) maximized = 1;
        if (*state == XDG_TOPLEVEL_STATE_MAXIMIZED || *state == XDG_TOPLEVEL_STATE_FULLSCREEN
            || (*state >= XDG_TOPLEVEL_STATE_TILED_LEFT && *state <= XDG_TOPLEVEL_STATE_TILED_BOTTOM)) {
            pendingMargin = 0;
        }
    }
}

static void onToplevelClose(void* data, struct xdg_toplevel* t)
{
    // Another window of the app is still there (--transient-independent).
    if (!transientIndependent || !transientWindows[0].toplevel) {
        running = 0;
        return;
    }
    if (toplevelDecoration) {
        zxdg_toplevel_decoration_v1_destroy(toplevelDecoration);
    }
    xdg_toplevel_destroy(toplevel);
    xdg_surface_destroy(xdgSurface);
    wl_surface_destroy(surface);
    toplevel = NULL;
}

static void onConfigureBounds(void* data, struct xdg_toplevel* t, int32_t width, int32_t height) { }
static void onWmCapabilities(void* data, struct xdg_toplevel* t, struct wl_array* capabilities) { }

static const struct xdg_toplevel_listener toplevelListener = {
    onToplevelConfigure, onToplevelClose, onConfigureBounds, onWmCapabilities,
};

int main(int argc, char** argv)
{
    if (argc == 2 && !strcmp(argv[1], "--describe")) {
        puts("coordinate-pattern-v1");
        return 0;
    }
    int arg = 1;
    const char *title = "vela-pattern";
    int decorated = 0;
    int cycleAppIds = 0;
#ifdef HAVE_XDG_TOPLEVEL_ICON
    const char *windowIconName = NULL;
#endif
    for (; arg < argc && !strncmp(argv[arg], "--", 2); ++arg) {
        if (!strcmp(argv[arg], "--scale1")) {
            legacy = 1;
        } else if (!strcmp(argv[arg], "--benchmark")) {
            benchmark = 1;
        } else if (!strcmp(argv[arg], "--decorated")) {
            decorated = 1;
#ifdef HAVE_XDG_TOPLEVEL_ICON
        } else if (!strcmp(argv[arg], "--window-icon")) {
            windowIcon = logPointer = 1;
        } else if (!strcmp(argv[arg], "--window-icon-name") && arg + 1 < argc) {
            windowIcon = logPointer = 1;
            windowIconName = argv[++arg];
#endif
        } else if (!strcmp(argv[arg], "--shadow-margins")) {
            shadowMargins = 1;
        } else if (!strcmp(argv[arg], "--glass")) {
            glass = 1;
        } else if (!strcmp(argv[arg], "--see-through")) {
            glass = seeThrough = 1;
        } else if (!strcmp(argv[arg], "--fixed-size")) {
            fixedSize = 1;
        } else if (!strcmp(argv[arg], "--keep-size")) {
            keepSize = 1;
        } else if (!strcmp(argv[arg], "--late-size") && arg + 1 < argc) {
            lateSizeMs = atoi(argv[++arg]);
        } else if (!strcmp(argv[arg], "--popup") && arg + 1 < argc
            && sscanf(argv[arg + 1], "%d,%d", &popupX, &popupY) == 2) {
            popupWanted = 1;
            ++arg;
        } else if (!strcmp(argv[arg], "--app-menu") && arg + 2 < argc) {
            appMenuService = argv[++arg];
            appMenuPath = argv[++arg];
        } else if (!strcmp(argv[arg], "--popup-on-hover")) {
            logPointer = popupOnHover = 1;
        } else if (!strcmp(argv[arg], "--popup-grab")) {
            popupGrab = 1;
        } else if (!strcmp(argv[arg], "--transient-delay") && arg + 1 < argc) {
            transientDelayMs = atoi(argv[++arg]);
            if (transientDelayMs < 0 || transientDelayMs > 15000) {
                fprintf(stderr, "vela-pattern: transient delay must be 0..15000 ms\n");
                return 1;
            }
        } else if (!strcmp(argv[arg], "--transient-maximized")) {
            transientMaximized = 1;
        } else if (!strcmp(argv[arg], "--parent") && arg + 1 < argc) {
            parentHandle = argv[++arg];
        } else if ((!strcmp(argv[arg], "--transient-sizes") || !strcmp(argv[arg], "--foreign")) && arg + 1 < argc) {
            foreign = !strcmp(argv[arg], "--foreign");
            // For writing too: no end of file when a writer closes it.
            commands = open(argv[++arg], O_RDWR | O_CLOEXEC);
            if (commands < 0) {
                perror("vela-pattern: command FIFO");
                return 1;
            }
        } else if (!strcmp(argv[arg], "--transient-siblings")) {
            transientSiblings = 1;
        } else if (!strcmp(argv[arg], "--transient-independent")) {
            transientIndependent = 1;
        } else if (!strcmp(argv[arg], "--transient-nested")) {
            transientNested += transientNested < 2;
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
        } else if (!strcmp(argv[arg], "--log-touch-times")) {
            logTouch = logTouchTimes = 1;
        } else if (!strcmp(argv[arg], "--move-on-touch")) {
            grabOnTouch = logTouch = 1;
        } else if (!strcmp(argv[arg], "--move-child-on-touch")) {
            moveChildOnTouch = logTouch = 1;
        } else if (!strcmp(argv[arg], "--menu-on-touch")) {
            menuOnTouch = logTouch = 1;
        } else if (!strcmp(argv[arg], "--menu-after-touch")) {
            menuOnTouch = 2;
            logTouch = 1;
        } else if (!strcmp(argv[arg], "--resize-on-touch")) {
            grabOnTouch = 2;
            logTouch = 1;
        } else if (!strcmp(argv[arg], "--drag-source")) {
            dragSource = logPointer = 1;
        } else if (!strcmp(argv[arg], "--drag-icon")) {
            dragIcon = dragSource = logPointer = 1;
        } else if (!strcmp(argv[arg], "--internal-drag")) {
            internalDrag = logTouch = 1;
        } else if (!strcmp(argv[arg], "--drop-target")) {
            dropTarget = 1;
        } else if (!strcmp(argv[arg], "--drag-window")) {
            logPointer = dragWindow = 1;
        } else if (!strcmp(argv[arg], "--log-keys")) {
            logKeys = 1;
        } else if (!strcmp(argv[arg], "--lock-pointer")) {
            logPointer = lockPointer = 1;
        } else if (!strcmp(argv[arg], "--lock-with-hint")) {
            logPointer = 1;
            lockPointer = 2;
        } else if (!strcmp(argv[arg], "--fullscreen-parent")) {
            fullscreenParent = 1;
        } else if (!strcmp(argv[arg], "--maximized")) {
            maximizedParent = 1;
        } else if (!strcmp(argv[arg], "--first-commit-delay") && arg + 1 < argc) {
            firstCommitDelayMs = atoi(argv[++arg]);
            if (firstCommitDelayMs < 0 || firstCommitDelayMs > 15000) {
                fprintf(stderr, "vela-pattern: first commit delay must be 0..15000 ms\n");
                return 1;
            }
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
    if (glass && !seeThrough && !effectsManager) {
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
    if (glass && !seeThrough) {
        effect = ext_background_effect_manager_v1_get_background_effect(effectsManager, surface);
    }
    toplevel = xdg_surface_get_toplevel(xdgSurface);
    xdg_toplevel_add_listener(toplevel, &toplevelListener, NULL);
    if (parentHandle && !foreign_parent(surface, parentHandle)) {
        fprintf(stderr, "vela-pattern: missing xdg-foreign importer\n");
        return 1;
    }
    xdg_toplevel_set_title(toplevel, title);
    xdg_toplevel_set_app_id(toplevel, appId);
    if (appMenuManager) {
        struct org_kde_kwin_appmenu *menu = org_kde_kwin_appmenu_manager_create(appMenuManager, surface);
        org_kde_kwin_appmenu_set_address(menu, appMenuService, appMenuPath);
    }
#ifdef HAVE_XDG_TOPLEVEL_ICON
    if (iconManager) {
        setWindowIcon(0xffff00ffu, windowIconName);
    } else if (windowIcon) {
        fprintf(stderr, "vela-pattern: no xdg-toplevel-icon-v1\n");
    }
#endif
    if (fixedSize) {
        xdg_toplevel_set_min_size(toplevel, logicalWidth, logicalHeight);
        xdg_toplevel_set_max_size(toplevel, logicalWidth, logicalHeight);
    }
    if (fullscreenParent) {
        xdg_toplevel_set_fullscreen(toplevel, NULL);
    } else if (maximizedParent) {
        xdg_toplevel_set_maximized(toplevel);
    }
    if (decorated) {
        if (!decorationManager) {
            fprintf(stderr, "vela-pattern: no xdg-decoration\n");
            return 1;
        }
        toplevelDecoration = zxdg_decoration_manager_v1_get_toplevel_decoration(decorationManager, toplevel);
        zxdg_toplevel_decoration_v1_set_mode(toplevelDecoration, ZXDG_TOPLEVEL_DECORATION_V1_MODE_SERVER_SIDE);
    }
    wl_surface_commit(surface);

    while (running) {
        const int dispatched = commands >= 0 ? dispatchOrResize(display) : wl_display_dispatch(display);
        if (dispatched < 0) {
            return 1;
        }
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
