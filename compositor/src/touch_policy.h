// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_POLICY_H
#define VELA_TOUCH_POLICY_H

// The decisions behind touch and the pen (docs/touch.md), without wlroots:
// which output a device belongs to (§5.2), where a touch sequence goes
// (§5.3), who owns the pointer (§5.3, invariant 3), the emulated press's
// states (§5.6), the two-finger tap and scrolling (§5.6) and the settings
// (§5.10). touch.c applies them.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "swipe.h"

struct vela_config;

// ------------------------------------------------------------- settings --

// Defaults and ranges of §5.10. The wait and the gap are starting points to
// be measured on real apps (§5.6), not settings.
#define VELA_TOUCH_HOLD_MS 500
#define VELA_TOUCH_HOLD_MS_MIN 300
#define VELA_TOUCH_HOLD_MS_MAX 2000
#define VELA_TOUCH_DOUBLE_TAP_MS 500
#define VELA_TOUCH_DOUBLE_TAP_MS_MIN 200
#define VELA_TOUCH_DOUBLE_TAP_MS_MAX 1500
#define VELA_TOUCH_TOLERANCE 8
#define VELA_TOUCH_TOLERANCE_MIN 4
#define VELA_TOUCH_TOLERANCE_MAX 32
#define VELA_TOUCH_WAIT_MS 40 // fingers put down within it are put down together
#define VELA_TOUCH_TAP_GAP_MS 16 // between a decided tap's press and release
#define VELA_TOUCH_RING_DELAY_MS 150 // a tap is over before the ring shows
#define VELA_TOUCH_RING_SIZE 56 // logical pixels across, larger than a fingertip

enum vela_touch_edge {
    VELA_EDGE_RIGHT,
    VELA_EDGE_LEFT,
    VELA_EDGE_BOTTOM,
    VELA_EDGE_TOP,
    VELA_EDGE_COUNT,
};

enum vela_edge_action {
    VELA_EDGE_OFF,
    VELA_EDGE_NOTIFICATIONS,
    VELA_EDGE_QUICK_SETTINGS,
    VELA_EDGE_TASK_VIEW,
    VELA_EDGE_START,
    VELA_EDGE_DESKTOP,
    VELA_EDGE_KEYBOARD, // reserved until the on-screen keyboard exists
};

enum vela_edge_fullscreen {
    VELA_FULLSCREEN_TAB,
    VELA_FULLSCREEN_DIRECT,
    VELA_FULLSCREEN_OFF,
};

struct vela_touch_settings {
    bool enabled; // touchscreen=
    char output[64]; // touchscreen-output=: a connector name, or empty
    bool hold; // touch-hold=
    uint32_t hold_ms; // touch-hold-time=
    uint32_t double_tap_ms; // touch-double-tap-time=
    double tolerance; // touch-tolerance=, logical pixels
    bool indicator;
    enum vela_edge_action edges[VELA_EDGE_COUNT];
    enum vela_edge_fullscreen fullscreen;
    enum vela_swipe_action three_fingers, four_fingers;
};

// The defaults.
void vela_touch_settings_default(struct vela_touch_settings *settings);
// From vela.conf: a number out of its range is brought into it; a value that
// is not a number, or a missing key, is the default.
void vela_touch_settings_read(struct vela_touch_settings *settings, const struct vela_config *config);

// ------------------------------------------------------- output mapping --

// An output as the mapping sees it (§5.2).
struct vela_touch_output {
    const char *name; // the connector, such as eDP-1 or HDMI-A-1
    bool enabled;
    bool internal; // the built-in panel (vela_is_internal_panel)
};

// The output a touchscreen or pen belongs to, as an index in `outputs`, or -1
// if it belongs to none and its input is ignored. The first rule that
// applies wins: a built-in device maps to the built-in panel; with exactly
// one output enabled any device maps to it; a device that is not built in
// maps to the output named `configured`, if enabled.
int vela_touch_map_output(bool builtin, const struct vela_touch_output *outputs, size_t count, const char *configured);

// --------------------------------------------------------------- routing --

// Where a touch sequence goes, decided once at touch down (§5.3).
enum vela_touch_route {
    VELA_TOUCH_ROUTE_NONE, // inactive or unrouted sequence
    VELA_TOUCH_ROUTE_VELA, // Vela's title bar or a resize border
    VELA_TOUCH_ROUTE_EMULATED, // an emulated pointer
    VELA_TOUCH_ROUTE_NATIVE, // wl_touch
};

// What is under the finger at touch down.
struct vela_touch_target {
    bool surface; // an app's (or the shell's) surface
    bool decoration; // Vela's title bar, or a resize border with the touch band
    bool x11; // the surface is an X11 window's
    bool accepts_touch; // its client listens to wl_touch
};

enum vela_touch_route vela_touch_route(const struct vela_touch_target *target);

// ---------------------------------------------------- the pointer's owner --

// What can press the one pointer (invariant 3).
#define VELA_POINTER_OWNER_BUTTONS 16
enum vela_pointer_source {
    VELA_POINTER_SOURCE_MOUSE, // a mouse or touchpad
    VELA_POINTER_SOURCE_FINGER, // a finger on the emulated pointer
    VELA_POINTER_SOURCE_PEN, // the pen as a mouse
};

// Whatever presses first owns the pointer until all its buttons are
// released; the others are ignored meanwhile, in both directions.
struct vela_pointer_owner {
    enum vela_pointer_source source;
    int count; // the owner's buttons down (0: nobody owns the pointer)
    uint32_t buttons[VELA_POINTER_OWNER_BUTTONS]; // their codes
};

// `button` of `source` going down: true if it reaches the pointer (and
// `source` owns it, or keeps owning it).
bool vela_pointer_owner_press(struct vela_pointer_owner *owner, enum vela_pointer_source source, uint32_t button);
// `button` of `source` going up: true if it reaches the pointer. A release
// whose press was ignored is ignored too.
bool vela_pointer_owner_release(struct vela_pointer_owner *owner, enum vela_pointer_source source, uint32_t button);
// Motion of `source`: true if it moves the pointer. While a button is held,
// only its owner moves the pointer.
bool vela_pointer_owner_motion(const struct vela_pointer_owner *owner, enum vela_pointer_source source);
// The owner's buttons forgotten without a release (the lock, an unplugged
// device: invariant 4).
void vela_pointer_owner_reset(struct vela_pointer_owner *owner);

// ---------------------------------------------------- the emulated press --

// The emulated press of a sequence's first finger, and only these states
// (§5.6).
enum vela_touch_press_state {
    VELA_TOUCH_PRESS_PENDING, // the app has seen nothing
    VELA_TOUCH_PRESS_HELD, // the hold is complete; the app has seen nothing
    VELA_TOUCH_PRESS_PRESSED, // the left button is down
    VELA_TOUCH_PRESS_TAP, // press, then release in another frame
    VELA_TOUCH_PRESS_RIGHT_CLICK, // a right click where the finger lifted
    VELA_TOUCH_PRESS_RELEASED, // the left button is up again
    VELA_TOUCH_PRESS_CANCELLED, // taken back before the app saw anything
};

// What touch.c must do after a step.
enum vela_touch_press_action {
    VELA_TOUCH_PRESS_ACTION_NONE,
    VELA_TOUCH_PRESS_ACTION_PRESS, // the left button down where the finger went down
    VELA_TOUCH_PRESS_ACTION_RELEASE, // the left button up
    VELA_TOUCH_PRESS_ACTION_TAP, // the left button down and, after the gap, up
    VELA_TOUCH_PRESS_ACTION_HELD, // the ring is complete
    VELA_TOUCH_PRESS_ACTION_RIGHT_CLICK, // the right button down and, after the gap, up
    VELA_TOUCH_PRESS_ACTION_LEAVE, // the app's surface left without a release
};

struct vela_touch_press {
    enum vela_touch_press_state state;
    double x, y; // where the finger went down, logical pixels
    uint32_t time_msec; // when
};

// The finger goes down. `immediate`: a pointer constraint holds (a game), or
// the lock: no hold, no wait (§5.6).
enum vela_touch_press_action vela_touch_press_begin(
    struct vela_touch_press *press, double x, double y, uint32_t time_msec, bool immediate);
// The finger moves to (x, y).
enum vela_touch_press_action vela_touch_press_move(
    struct vela_touch_press *press, double x, double y, const struct vela_touch_settings *settings);
// Time passes: `now_msec` is the clock of the events. With press and hold
// on, the hold completes; with it off, the wait ends and the button goes
// down.
enum vela_touch_press_action vela_touch_press_tick(
    struct vela_touch_press *press, uint32_t now_msec, const struct vela_touch_settings *settings);
// When vela_touch_press_tick() has something to do next, on the clock of the
// events; false if there is nothing to wait for.
bool vela_touch_press_deadline(
    const struct vela_touch_press *press, const struct vela_touch_settings *settings, uint32_t *when);
// The finger lifts.
enum vela_touch_press_action vela_touch_press_end(struct vela_touch_press *press);
// A cancel from the device (palm rejection): only a release is possible
// once the button is down.
enum vela_touch_press_action vela_touch_press_device_cancel(struct vela_touch_press *press);
// Vela takes the sequence back: a second finger becoming a two-finger tap or
// scroll, the lock, the output changing. A pressed button leaves the app's
// surface without a release (invariant 4).
enum vela_touch_press_action vela_touch_press_take_back(struct vela_touch_press *press);
// A second finger going down at `now_msec` makes a pair with the press
// (§5.6): only while nothing was decided, by its time rather than by the
// timer, which may run late: before the hold time with press and hold on,
// within the short wait with it off.
bool vela_touch_press_pairable(
    const struct vela_touch_press *press, uint32_t now_msec, const struct vela_touch_settings *settings);
// The sequence is over: nothing more will happen to it.
bool vela_touch_press_finished(const struct vela_touch_press *press);

// ------------------------------------------------- two fingers at once --

// Two fingers on the emulated pointer before its button went down (§5.6):
// lifted together, still and soon, a right click; moving together,
// scrolling.
enum vela_pair_state {
    VELA_PAIR_WAITING, // nothing decided
    VELA_PAIR_SCROLLING,
    VELA_PAIR_DONE, // nothing more: a tap sent, a scroll ended, or neither
};

struct vela_pair {
    enum vela_pair_state state;
    uint32_t first_msec; // when the first finger went down
    double start_x[2], start_y[2];
    double last_x, last_y; // the two fingers' midpoint last time
    int down; // fingers still down
};

// The second finger goes down at (second_x, second_y), at any time before
// the first finger's press was decided; `first_*` are the first finger's
// down time and position.
void vela_pair_begin(
    struct vela_pair *pair, uint32_t first_msec, double first_x, double first_y, double second_x, double second_y);
// Finger `index` (0 or 1) moved to (x, y), the other is at (other_x, other_y).
// True while scrolling: *dx, *dy is the scroll since last time, in logical
// pixels.
bool vela_pair_move(struct vela_pair *pair, int index, double x, double y, double other_x, double other_y,
    const struct vela_touch_settings *settings, double *dx, double *dy);
// A finger lifts at `now_msec`. True when that makes a two-finger tap: a
// right click, both fingers up still and before the hold time.
bool vela_pair_end(struct vela_pair *pair, uint32_t now_msec, const struct vela_touch_settings *settings);
// True if the pair was scrolling: the scroll stops.
bool vela_pair_cancel(struct vela_pair *pair);

// ------------------------------------------------------------ double tap --

// Two taps close in time and place (§5.5): the double tap's distance is
// twice the tolerance, since a finger doesn't come down on the same pixel
// twice.
bool vela_touch_double_tap(uint32_t first_msec, double first_x, double first_y, uint32_t second_msec, double second_x,
    double second_y, const struct vela_touch_settings *settings);

// The ring under a held finger (§5.6), `elapsed_ms` after it went down: below
// 0 while hidden (the first part of the hold, so that a tap shows nothing),
// then 0 to 1, complete when the hold is.
double vela_touch_ring_progress(double elapsed_ms, uint32_t hold_ms);

#endif
