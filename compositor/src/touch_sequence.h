// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_TOUCH_SEQUENCE_H
#define VELA_TOUCH_SEQUENCE_H

// A touchscreen's sequences and the pen as a mouse (docs/touch.md §5.3–§5.7),
// without wlroots: which finger drives the emulated pointer, when two
// fingers make a tap or a scroll, which fingers reach nobody, the tap's
// release after its gap, and what Vela takes back (invariant 4). What
// reaches the seat, the cursor and the timers goes through
// vela_touch_ops, which touch.c implements with wlroots and the unit tests
// with a recorder; every call happens at the point of the decision, in
// order.

#include "touch_gesture.h"

#include <stdbool.h>
#include <stdint.h>

// Fingers tracked per device: more are ignored.
#define VELA_TOUCH_FINGERS 10

struct vela_touch_finger {
    bool down;
    int32_t id; // the device's
    int32_t seat_id; // unique on the seat: two devices may use the same ids
    double lx, ly; // where it is, in the layout
    double swipe_x, swipe_y; // position when all fingers were down
    // On wl_touch (§5.3). touch.c keeps there its surface's origin in the
    // layout and its density, updated for later motion.
    bool native;
    uint32_t tap_serial; // native panel down, until the finger leaves the tap tolerance
    int64_t tap_start_ns; // for overlapping panel taps
    double down_x, down_y;
    double origin_x, origin_y, density;
    // Reaches nobody any more: cancelled, or its sequence taken back. It is
    // still tracked until it lifts.
    bool ignored;
};

// One touchscreen's sequence in progress, from the first finger down to the
// last finger up (§5.3).
struct vela_touch_sequence {
    struct vela_touch_finger fingers[VELA_TOUCH_FINGERS];
    int down; // fingers down
    bool active;
    enum vela_touch_route route;
    struct vela_touch_settings settings; // as when the sequence started
    bool pointer_refused; // the pointer was another device's: the sequence reaches nobody
    int32_t first_id; // the finger driving the emulated pointer
    int32_t first_seat_id; // its place among contacts across all devices
    bool first_down;
    struct vela_touch_press press;
    bool pair; // two fingers before the button went down (§5.6)
    struct vela_pair pair_state;
    int32_t pair_ids[2];
    struct vela_held_edge edge;
    bool swipe_eligible; // every point is on Vela or an emulated client
    bool pair_moved; // no tap if a waiting pair moved while trying a swipe
    struct vela_swipe swipe;
};

// The pen as a mouse (§5.4): the buttons of it that reached the pointer.
struct vela_touch_pen {
    bool tip; // the tip's left button
    uint32_t buttons[2]; // barrel buttons, as pointer codes (0: up)
};

struct vela_touch_pick {
    enum vela_touch_route route;
    bool constrained;
    bool shell; // the native client is Vela's shell
};

enum vela_touch_swipe_phase {
    VELA_TOUCH_SWIPE_UPDATE,
    VELA_TOUCH_SWIPE_FINISH,
    VELA_TOUCH_SWIPE_CANCEL,
};

// What the decisions do to the world. `data` is vela_touch_ops.data.
struct vela_touch_ops {
    void *data;
    // What is under a finger at touch down (§5.3). `constrained`: the surface
    // there holds a pointer constraint (a game, §5.6).
    struct vela_touch_pick (*route_at)(void *data, struct vela_touch_sequence *sequence, double lx, double ly);
    // The target may have disappeared or been covered since touch down.
    // Scrolling also requires the pointer to still focus that target.
    bool (*same_target)(void *data, const struct vela_touch_sequence *sequence, double lx, double ly, bool scroll);
    bool (*locked)(void *data);
    // A finger of any device that is down has this seat id.
    bool (*seat_id_live)(void *data, int32_t seat_id);
    void (*hide_cursor)(void *data);
    void (*show_cursor)(void *data);
    // On wl_touch, for the surface the last route_at() found.
    void (*native_down)(void *data, struct vela_touch_finger *finger, uint32_t time_msec);
    void (*native_motion)(void *data, struct vela_touch_finger *finger, uint32_t time_msec);
    void (*native_up)(void *data, struct vela_touch_finger *finger, uint32_t time_msec);
    // wl_touch.cancel for the finger's client: every finger of that client,
    // on any device, is ignored from now on.
    void (*native_cancel)(void *data, struct vela_touch_finger *finger);
    void (*native_frame)(void *data);
    // The device's displayed edges and the current focus policy (§5.7).
    enum vela_touch_edge (*edge_at)(void *data, struct vela_touch_sequence *sequence, double lx, double ly);
    void (*edge_swipe)(void *data, struct vela_touch_sequence *sequence);
    bool (*allow_swipe)(void *data, const struct vela_touch_sequence *sequence);
    void (*swipe)(void *data, struct vela_touch_sequence *sequence, enum vela_touch_swipe_phase phase);
    // The emulated pointer, through the mouse's code; the owner allowed it.
    void (*pointer_motion)(void *data, enum vela_pointer_source source, double lx, double ly, uint32_t time_msec);
    void (*pointer_button)(
        void *data, enum vela_pointer_source source, uint32_t button, bool pressed, uint32_t time_msec);
    // The finger's press leaves the app without a release (invariant 4).
    void (*abandon_press)(void *data, uint32_t time_msec);
    // Two-finger scrolling (§5.6); `stop` ends it.
    void (*scroll)(void *data, double dx, double dy, uint32_t time_msec, bool stop);
    // A tap's release waits for its gap: false if there is no timer.
    bool (*arm_release)(void *data, uint32_t delay_ms);
    void (*disarm_release)(void *data);
    // The sequence's ring and press timer follow its state
    // (vela_touch_sequence_ring_wanted, vela_touch_sequence_deadline).
    void (*schedule)(void *data, struct vela_touch_sequence *sequence);
};

// Shared by every touchscreen and pen of the seat.
struct vela_touch_core {
    struct vela_touch_ops ops;
    struct vela_touch_settings settings; // the current ones
    struct vela_pointer_owner owner; // invariant 3, with the mouse
    // The sequence whose finger holds the emulated pointer, or whose tap's
    // release is waiting.
    const struct vela_touch_sequence *pointer_sequence;
    // The pen whose buttons hold the pointer: two tablets' pens share the
    // owner's source.
    const struct vela_touch_pen *pointer_pen;
    // The sequence whose two fingers are scrolling where the pointer is.
    struct vela_touch_sequence *scroll_sequence;
    struct vela_touch_sequence *swipe_sequence; // only one app switcher on the seat
    int32_t next_seat_id;
    bool release_pending;
    uint32_t release_button;
};

void vela_touch_core_init(struct vela_touch_core *core, const struct vela_touch_ops *ops);

// ------------------------------------------------------------- touchscreen --

// The events of one touchscreen, in layout coordinates.
void vela_touch_sequence_down(struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id, double lx,
    double ly, uint32_t time_msec);
void vela_touch_sequence_motion(struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id,
    double lx, double ly, uint32_t time_msec);
void vela_touch_sequence_up(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id, uint32_t time_msec);
// From the device itself (palm rejection, §5.4).
void vela_touch_sequence_cancel(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id, uint32_t time_msec);
// The press timer fired: `now_msec` on the events' clock.
void vela_touch_sequence_tick(struct vela_touch_core *core, struct vela_touch_sequence *sequence, uint32_t now_msec);
// Vela ends the sequence early: the lock, its output changing, the device
// going away (invariant 4). Nothing more of it reaches anybody; the fingers
// are still tracked until they lift.
void vela_touch_sequence_take_back(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, uint32_t time_msec);
// A modal prompt interrupts pending and active system gestures. Native
// contacts which Vela has not claimed keep their original delivery.
void vela_touch_sequence_interrupt_gesture(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, uint32_t time_msec);
// An app moves or resizes its window with `finger`'s touch serial (§5.3):
// once its client's touches are cancelled, the finger becomes the emulated
// pointer's, already pressed, for the rest of the sequence.
void vela_touch_sequence_adopt(struct vela_touch_core *core, struct vela_touch_sequence *sequence,
    struct vela_touch_finger *finger, uint32_t time_msec);

// The emulated pointer is free for `sequence`'s fingers: nothing holds it, or
// this sequence's finger does. Another touchscreen's finger counts as
// something else (invariant 3).
bool vela_touch_sequence_owns_pointer(const struct vela_touch_core *core, const struct vela_touch_sequence *sequence);
// The finger `id` that is down, or NULL.
struct vela_touch_finger *vela_touch_sequence_finger(struct vela_touch_sequence *sequence, int32_t id);
// The ring shows while the press waits for its hold: on Vela's surfaces and
// apps on the emulated pointer, with press and hold on, not on the lock.
bool vela_touch_sequence_ring_wanted(const struct vela_touch_sequence *sequence, bool locked);
// When vela_touch_sequence_tick() has something to do; false: nothing to
// wait for.
bool vela_touch_sequence_deadline(const struct vela_touch_sequence *sequence, uint32_t *when);

// ------------------------------------------------------------------ the pen --

// Pen motion to (lx, ly): hovering shows the cursor (§5.7).
void vela_touch_pen_move(
    struct vela_touch_core *core, struct vela_touch_pen *pen, double lx, double ly, uint32_t time_msec);
// The tip (or the eraser) touching or leaving the screen.
void vela_touch_pen_tip(struct vela_touch_core *core, struct vela_touch_pen *pen, bool down, uint32_t time_msec);
// A pen button (evdev code: BTN_STYLUS, BTN_STYLUS2); others are ignored.
void vela_touch_pen_button(
    struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t button, bool pressed, uint32_t time_msec);
// Out of proximity: what it holds is released.
void vela_touch_pen_release_all(struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t time_msec);
// The lock: its buttons are forgotten without a release, like the mouse's.
void vela_touch_pen_forget(struct vela_touch_pen *pen);
// Its output changing, or unplugged: Vela ends what it holds early, as for
// a finger (invariant 4): a pressed button leaves the app's surface without
// a release, so nothing is clicked or dropped.
void vela_touch_pen_cancel(struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t time_msec);

// ----------------------------------------------------------- the pointer --

// Something else moves the pointer (the mouse, the pen, another
// touchscreen) or presses it: a two-finger scroll ends, its stop sent to
// where it scrolled before the pointer leaves it.
void vela_touch_core_end_scroll(struct vela_touch_core *core, uint32_t time_msec);
// A tap's release waiting for its gap, now.
void vela_touch_core_flush_release(struct vela_touch_core *core, uint32_t time_msec);
// After every sequence was taken back for the lock: what a finger or the pen
// still holds is let go without a release.
void vela_touch_core_cancel_finish(struct vela_touch_core *core, uint32_t time_msec);

#endif
