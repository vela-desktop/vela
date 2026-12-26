// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "touch_sequence.h"

#include <linux/input-event-codes.h>
#include <string.h>

void vela_touch_core_init(struct vela_touch_core *core, const struct vela_touch_ops *ops)
{
    memset(core, 0, sizeof(*core));
    core->ops = *ops;
    vela_touch_settings_default(&core->settings);
}

// ---------------------------------------------------------------- fingers --

struct vela_touch_finger *vela_touch_sequence_finger(struct vela_touch_sequence *sequence, int32_t id)
{
    for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
        if (sequence->fingers[i].down && sequence->fingers[i].id == id) {
            return &sequence->fingers[i];
        }
    }
    return NULL;
}

static struct vela_touch_finger *finger_add(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id)
{
    if (vela_touch_sequence_finger(sequence, id)) {
        return NULL; // the same id twice: a broken device
    }
    for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
        struct vela_touch_finger *finger = &sequence->fingers[i];
        if (!finger->down) {
            // The next seat id that no finger still down holds: after
            // wrapping, a long-held one may have an old id. Few fingers are
            // down, so few are skipped.
            int32_t seat_id = core->next_seat_id;
            for (int tries = 0; tries < 1024 && core->ops.seat_id_live(core->ops.data, seat_id); ++tries) {
                seat_id = seat_id == INT32_MAX ? 0 : seat_id + 1;
            }
            core->next_seat_id = seat_id == INT32_MAX ? 0 : seat_id + 1;
            memset(finger, 0, sizeof(*finger));
            finger->down = true;
            finger->id = id;
            finger->seat_id = seat_id;
            ++sequence->down;
            return finger;
        }
    }
    return NULL;
}

// ----------------------------------------------------- the emulated pointer --

bool vela_touch_sequence_owns_pointer(const struct vela_touch_core *core, const struct vela_touch_sequence *sequence)
{
    // The source alone is not enough: every touchscreen's fingers share it.
    return core->owner.count == 0
        || (core->owner.source == VELA_POINTER_SOURCE_FINGER && core->pointer_sequence == sequence);
}

// The pointer is free for `pen`, or already its own: another tablet's pen
// counts as something else.
static bool pen_owns_pointer(const struct vela_touch_core *core, const struct vela_touch_pen *pen)
{
    return core->owner.count == 0 || (core->owner.source == VELA_POINTER_SOURCE_PEN && core->pointer_pen == pen);
}

// A two-finger scroll's stop, and it is over.
static void scroll_stop(struct vela_touch_core *core, const struct vela_touch_sequence *sequence, uint32_t time_msec)
{
    // A pair can cross the movement threshold while another device holds
    // the pointer. Only a pair that actually sent deltas owes a stop.
    if (core->scroll_sequence == sequence) {
        core->scroll_sequence = NULL;
        core->ops.scroll(core->ops.data, 0.0, 0.0, time_msec, true);
    }
}

void vela_touch_core_end_scroll(struct vela_touch_core *core, uint32_t time_msec)
{
    struct vela_touch_sequence *sequence = core->scroll_sequence;
    // Done for the rest of the pair: its fingers no longer scroll.
    if (sequence) {
        vela_pair_cancel(&sequence->pair_state);
        scroll_stop(core, sequence, time_msec);
    }
}

// The pen moves the pointer to (lx, ly) if it may move it now.
static void pen_motion(
    struct vela_touch_core *core, const struct vela_touch_pen *pen, double lx, double ly, uint32_t time_msec)
{
    if (pen_owns_pointer(core, pen)) {
        vela_touch_core_end_scroll(core, time_msec);
        core->ops.pointer_motion(core->ops.data, VELA_POINTER_SOURCE_PEN, lx, ly, time_msec);
    }
}

// The sequence's finger moves the pointer to (lx, ly) if the pointer is
// free or already its own (invariant 3).
static void finger_motion(
    struct vela_touch_core *core, const struct vela_touch_sequence *sequence, double lx, double ly, uint32_t time_msec)
{
    if (vela_touch_sequence_owns_pointer(core, sequence)) {
        if (core->scroll_sequence != sequence) {
            vela_touch_core_end_scroll(core, time_msec);
        }
        core->ops.pointer_motion(core->ops.data, VELA_POINTER_SOURCE_FINGER, lx, ly, time_msec);
    }
}

void vela_touch_core_flush_release(struct vela_touch_core *core, uint32_t time_msec)
{
    if (!core->release_pending) {
        return;
    }
    core->release_pending = false;
    core->ops.disarm_release(core->ops.data);
    if (vela_pointer_owner_release(&core->owner, VELA_POINTER_SOURCE_FINGER, core->release_button)) {
        core->ops.pointer_button(core->ops.data, VELA_POINTER_SOURCE_FINGER, core->release_button, false, time_msec);
    }
    if (core->owner.count == 0) {
        core->pointer_sequence = NULL;
    }
}

// A button pressed now and released after the gap, in another frame, so that
// apps reading the button state at intervals see it (§5.6).
static void click(struct vela_touch_core *core, const struct vela_touch_sequence *sequence, uint32_t button, double lx,
    double ly, uint32_t time_msec)
{
    // A tap on another screen may still own the pointer. Finish it at its
    // own coordinates before moving to this tap.
    vela_touch_core_flush_release(core, time_msec);
    if (!vela_touch_sequence_owns_pointer(core, sequence)
        || !core->ops.same_target(core->ops.data, sequence, lx, ly, false)
        || !vela_pointer_owner_press(&core->owner, VELA_POINTER_SOURCE_FINGER, button)) {
        return;
    }
    core->pointer_sequence = sequence;
    finger_motion(core, sequence, lx, ly, time_msec);
    core->ops.pointer_button(core->ops.data, VELA_POINTER_SOURCE_FINGER, button, true, time_msec);
    core->release_button = button;
    core->release_pending = true;
    if (!core->ops.arm_release(core->ops.data, VELA_TOUCH_TAP_GAP_MS)) {
        vela_touch_core_flush_release(core, time_msec); // no timer: at once rather than never
    }
}

// The finger's button is abandoned without a release (invariant 4).
static void abandon(struct vela_touch_core *core, uint32_t time_msec)
{
    core->pointer_sequence = NULL;
    core->release_pending = false;
    core->ops.disarm_release(core->ops.data);
    if (core->owner.count > 0 && core->owner.source == VELA_POINTER_SOURCE_FINGER) {
        vela_pointer_owner_reset(&core->owner);
        core->ops.abandon_press(core->ops.data, time_msec);
    }
}

// What the emulated press decided, done.
static void apply(struct vela_touch_core *core, struct vela_touch_sequence *sequence,
    enum vela_touch_press_action action, double lx, double ly, uint32_t time_msec)
{
    const struct vela_touch_press *press = &sequence->press;
    switch (action) {
    case VELA_TOUCH_PRESS_ACTION_NONE:
    case VELA_TOUCH_PRESS_ACTION_HELD: break;
    case VELA_TOUCH_PRESS_ACTION_PRESS:
        vela_touch_core_flush_release(core, time_msec);
        if (!vela_touch_sequence_owns_pointer(core, sequence)
            || !core->ops.same_target(core->ops.data, sequence, press->x, press->y, false)
            || !vela_pointer_owner_press(&core->owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT)) {
            // The pointer or the target changed hands during the wait.
            vela_touch_press_take_back(&sequence->press);
            sequence->pointer_refused = true;
            break;
        }
        core->pointer_sequence = sequence;
        // Where the finger went down, then where it is: a drag starts from
        // the point first touched.
        finger_motion(core, sequence, press->x, press->y, time_msec);
        core->ops.pointer_button(core->ops.data, VELA_POINTER_SOURCE_FINGER, BTN_LEFT, true, time_msec);
        if (lx != press->x || ly != press->y) {
            finger_motion(core, sequence, lx, ly, time_msec);
        }
        break;
    case VELA_TOUCH_PRESS_ACTION_RELEASE:
        if (vela_pointer_owner_release(&core->owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT)) {
            core->ops.pointer_button(core->ops.data, VELA_POINTER_SOURCE_FINGER, BTN_LEFT, false, time_msec);
        }
        if (core->owner.count == 0) {
            core->pointer_sequence = NULL;
        }
        break;
    case VELA_TOUCH_PRESS_ACTION_TAP: click(core, sequence, BTN_LEFT, press->x, press->y, time_msec); break;
    case VELA_TOUCH_PRESS_ACTION_RIGHT_CLICK:
        // Where the finger lifted: the menu opens there, after the lift.
        click(core, sequence, BTN_RIGHT, lx, ly, time_msec);
        break;
    case VELA_TOUCH_PRESS_ACTION_LEAVE: abandon(core, time_msec); break;
    }
    core->ops.schedule(core->ops.data, sequence);
}

void vela_touch_sequence_tick(struct vela_touch_core *core, struct vela_touch_sequence *sequence, uint32_t now_msec)
{
    struct vela_touch_finger *first = vela_touch_sequence_finger(sequence, sequence->first_id);
    if (!first || !sequence->first_down) {
        return;
    }
    enum vela_touch_press_action action = vela_touch_press_tick(&sequence->press, now_msec, &sequence->settings);
    apply(core, sequence, action, first->lx, first->ly, now_msec);
}

bool vela_touch_sequence_ring_wanted(const struct vela_touch_sequence *sequence, bool locked)
{
    const enum vela_touch_press_state state = sequence->press.state;
    return sequence->first_down && !sequence->pair && sequence->settings.hold && !locked
        && (sequence->route == VELA_TOUCH_ROUTE_EMULATED || sequence->route == VELA_TOUCH_ROUTE_VELA)
        && (state == VELA_TOUCH_PRESS_PENDING || state == VELA_TOUCH_PRESS_HELD);
}

bool vela_touch_sequence_deadline(const struct vela_touch_sequence *sequence, uint32_t *when)
{
    return sequence->first_down && !sequence->pair
        && vela_touch_press_deadline(&sequence->press, &sequence->settings, when);
}

// ------------------------------------------------------------ sequences --

static void sequence_end(struct vela_touch_core *core, struct vela_touch_sequence *sequence)
{
    if (core->scroll_sequence == sequence) {
        core->scroll_sequence = NULL;
    }
    sequence->active = false;
    sequence->pair = false;
    sequence->pointer_refused = false;
    sequence->first_down = false;
    sequence->route = VELA_TOUCH_ROUTE_NONE;
    core->ops.schedule(core->ops.data, sequence);
}

static void finger_lifted(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, struct vela_touch_finger *finger)
{
    finger->down = false;
    --sequence->down;
    if (sequence->down <= 0) {
        sequence->down = 0;
        sequence_end(core, sequence);
    }
}

void vela_touch_sequence_take_back(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, uint32_t time_msec)
{
    // The tap's delayed release can outlive the last finger and therefore
    // the active sequence. It must not outlive the device or its mapping.
    if (core->pointer_sequence == sequence) {
        abandon(core, time_msec);
    }
    if (!sequence->active) {
        return;
    }
    for (int i = 0; i < VELA_TOUCH_FINGERS; ++i) {
        struct vela_touch_finger *finger = &sequence->fingers[i];
        // Checked one by one: a cancel ends the other fingers of its client.
        if (finger->down && finger->native && !finger->ignored) {
            core->ops.native_cancel(core->ops.data, finger);
        }
        finger->ignored = true;
    }
    if (sequence->route == VELA_TOUCH_ROUTE_EMULATED || sequence->route == VELA_TOUCH_ROUTE_VELA) {
        // A scroll ends with its stop, as on a cancel from the device.
        if (sequence->pair && vela_pair_cancel(&sequence->pair_state)) {
            scroll_stop(core, sequence, time_msec);
        }
        vela_touch_press_take_back(&sequence->press);
    }
    sequence->pointer_refused = true;
    sequence->first_down = false;
    sequence->pair = false;
    core->ops.schedule(core->ops.data, sequence);
}

static void native_down(struct vela_touch_core *core, struct vela_touch_finger *finger, uint32_t time_msec)
{
    finger->native = true;
    core->ops.native_down(core->ops.data, finger, time_msec);
}

static void start_sequence(struct vela_touch_core *core, struct vela_touch_sequence *sequence,
    struct vela_touch_finger *finger, uint32_t time_msec)
{
    sequence->active = true;
    sequence->settings = core->settings;
    sequence->pair = false;
    sequence->pointer_refused = false;
    bool constrained = false;
    sequence->route = core->ops.route_at(core->ops.data, sequence, finger->lx, finger->ly, &constrained);
    if (sequence->route == VELA_TOUCH_ROUTE_NATIVE) {
        core->ops.hide_cursor(core->ops.data);
        native_down(core, finger, time_msec);
        return;
    }
    // The emulated pointer: only if nothing else holds it (invariant 3). A
    // tap's release still waiting holds it no longer.
    vela_touch_core_flush_release(core, time_msec);
    if (!vela_touch_sequence_owns_pointer(core, sequence)) {
        sequence->pointer_refused = true;
        finger->ignored = true;
        return;
    }
    core->ops.hide_cursor(core->ops.data);
    sequence->first_id = finger->id;
    sequence->first_down = true;
    // A game holding the pointer gets the press at once; the lock has no
    // press and hold (§5.6).
    bool immediate = constrained || core->ops.locked(core->ops.data);
    if (!immediate) {
        finger_motion(core, sequence, finger->lx, finger->ly, time_msec);
    }
    enum vela_touch_press_action action =
        vela_touch_press_begin(&sequence->press, finger->lx, finger->ly, time_msec, immediate);
    apply(core, sequence, action, finger->lx, finger->ly, time_msec);
}

void vela_touch_sequence_down(struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id, double lx,
    double ly, uint32_t time_msec)
{
    struct vela_touch_finger *finger = finger_add(core, sequence, id);
    if (!finger) {
        return;
    }
    finger->lx = lx;
    finger->ly = ly;
    if (!sequence->active) {
        start_sequence(core, sequence, finger, time_msec);
        return;
    }
    if (sequence->pointer_refused) {
        finger->ignored = true;
        return;
    }
    if (sequence->route == VELA_TOUCH_ROUTE_NATIVE) {
        // Every finger is its own point, on what is under it if that takes
        // touch; otherwise it reaches nobody.
        bool constrained = false;
        if (core->ops.route_at(core->ops.data, sequence, lx, ly, &constrained) == VELA_TOUCH_ROUTE_NATIVE) {
            native_down(core, finger, time_msec);
        } else {
            finger->ignored = true;
        }
        return;
    }
    // The emulated pointer: a second finger before anything was decided makes
    // a two-finger tap or scroll (§5.6); any other finger is only tracked.
    const struct vela_touch_finger *first = vela_touch_sequence_finger(sequence, sequence->first_id);
    if (first && sequence->first_down && !sequence->pair && sequence->down == 2
        && vela_touch_press_pairable(&sequence->press, time_msec, &sequence->settings)
        && !core->ops.locked(core->ops.data)) {
        vela_touch_press_take_back(&sequence->press);
        sequence->pair = true;
        sequence->pair_ids[0] = first->id;
        sequence->pair_ids[1] = finger->id;
        vela_pair_begin(&sequence->pair_state, sequence->press.time_msec, sequence->press.x, sequence->press.y, lx, ly);
        core->ops.schedule(core->ops.data, sequence);
        return;
    }
    finger->ignored = true;
}

void vela_touch_sequence_motion(struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id,
    double lx, double ly, uint32_t time_msec)
{
    struct vela_touch_finger *finger = vela_touch_sequence_finger(sequence, id);
    if (!finger) {
        return;
    }
    finger->lx = lx;
    finger->ly = ly;
    if (finger->ignored) {
        return;
    }
    if (finger->native) {
        core->ops.native_motion(core->ops.data, finger, time_msec);
        return;
    }
    if (sequence->pair) {
        int index = finger->id == sequence->pair_ids[0] ? 0 : 1;
        const struct vela_touch_finger *other = vela_touch_sequence_finger(sequence, sequence->pair_ids[1 - index]);
        double dx = 0.0;
        double dy = 0.0;
        // Scrolling goes where the pointer is: not while something else
        // holds it.
        if (vela_pair_move(&sequence->pair_state, index, lx, ly, other ? other->lx : lx, other ? other->ly : ly,
                &sequence->settings, &dx, &dy)
            && vela_touch_sequence_owns_pointer(core, sequence)) {
            // Both pairs may already have been waiting when the first
            // scroll started. Finish it even if no pointer motion intervened.
            if (core->scroll_sequence != sequence) {
                if (!core->ops.same_target(core->ops.data, sequence, sequence->press.x, sequence->press.y, true)) {
                    vela_pair_cancel(&sequence->pair_state);
                    return;
                }
                vela_touch_core_end_scroll(core, time_msec);
            }
            core->scroll_sequence = sequence;
            core->ops.scroll(core->ops.data, dx, dy, time_msec, false);
        }
        return;
    }
    if (finger->id != sequence->first_id || !sequence->first_down) {
        return;
    }
    enum vela_touch_press_state before = sequence->press.state;
    // The event and the timer can be ready on the same event-loop turn.
    // Use the event's timestamp regardless of which callback ran first.
    enum vela_touch_press_action action = vela_touch_press_tick(&sequence->press, time_msec, &sequence->settings);
    if (action == VELA_TOUCH_PRESS_ACTION_NONE) {
        action = vela_touch_press_move(&sequence->press, lx, ly, &sequence->settings);
    }
    apply(core, sequence, action, lx, ly, time_msec);
    if (before == VELA_TOUCH_PRESS_PRESSED && sequence->press.state == VELA_TOUCH_PRESS_PRESSED) {
        finger_motion(core, sequence, lx, ly, time_msec);
    }
}

void vela_touch_sequence_up(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id, uint32_t time_msec)
{
    struct vela_touch_finger *finger = vela_touch_sequence_finger(sequence, id);
    if (!finger) {
        return;
    }
    if (!finger->ignored && finger->native) {
        core->ops.native_up(core->ops.data, finger, time_msec);
    } else if (!finger->ignored && sequence->pair) {
        bool scrolling = sequence->pair_state.state == VELA_PAIR_SCROLLING;
        if (vela_pair_end(&sequence->pair_state, time_msec, &sequence->settings)) {
            // A two-finger tap: a right click where the first finger went down.
            click(core, sequence, BTN_RIGHT, sequence->press.x, sequence->press.y, time_msec);
        } else if (scrolling) {
            scroll_stop(core, sequence, time_msec);
        }
    } else if (!finger->ignored && finger->id == sequence->first_id && sequence->first_down) {
        if (sequence->press.state == VELA_TOUCH_PRESS_PENDING) {
            vela_touch_sequence_tick(core, sequence, time_msec);
        }
        sequence->first_down = false;
        apply(core, sequence, vela_touch_press_end(&sequence->press), finger->lx, finger->ly, time_msec);
    }
    if (finger->id == sequence->first_id) {
        sequence->first_down = false;
        core->ops.schedule(core->ops.data, sequence);
    }
    finger_lifted(core, sequence, finger);
}

void vela_touch_sequence_cancel(
    struct vela_touch_core *core, struct vela_touch_sequence *sequence, int32_t id, uint32_t time_msec)
{
    struct vela_touch_finger *finger = vela_touch_sequence_finger(sequence, id);
    if (!finger) {
        return;
    }
    if (!finger->ignored && finger->native) {
        finger->ignored = true;
        core->ops.native_cancel(core->ops.data, finger);
    } else if (!finger->ignored && sequence->pair) {
        if (vela_pair_cancel(&sequence->pair_state)) {
            scroll_stop(core, sequence, time_msec);
        }
    } else if (!finger->ignored && finger->id == sequence->first_id && sequence->first_down) {
        sequence->first_down = false;
        apply(core, sequence, vela_touch_press_device_cancel(&sequence->press), finger->lx, finger->ly, time_msec);
    }
    if (finger->id == sequence->first_id) {
        sequence->first_down = false;
        core->ops.schedule(core->ops.data, sequence);
    }
    finger_lifted(core, sequence, finger);
}

void vela_touch_sequence_adopt(struct vela_touch_core *core, struct vela_touch_sequence *sequence,
    struct vela_touch_finger *finger, uint32_t time_msec)
{
    // The press is the finger's own. Vela takes the matching release
    // without sending either half to the seat.
    vela_pointer_owner_press(&core->owner, VELA_POINTER_SOURCE_FINGER, BTN_LEFT);
    core->pointer_sequence = sequence;
    finger->ignored = false;
    finger->native = false;
    sequence->route = VELA_TOUCH_ROUTE_VELA; // more fingers reach nobody
    sequence->pair = false;
    sequence->first_id = finger->id;
    sequence->first_down = true;
    vela_touch_press_begin(&sequence->press, finger->lx, finger->ly, time_msec, true);
    core->ops.schedule(core->ops.data, sequence);
}

void vela_touch_core_cancel_finish(struct vela_touch_core *core, uint32_t time_msec)
{
    if (core->owner.count > 0 && core->owner.source != VELA_POINTER_SOURCE_MOUSE) {
        vela_pointer_owner_reset(&core->owner);
        core->ops.abandon_press(core->ops.data, time_msec);
    }
    core->pointer_sequence = NULL;
    core->pointer_pen = NULL;
    core->release_pending = false;
    core->ops.disarm_release(core->ops.data);
}

// ------------------------------------------------------------------ the pen --

static uint32_t pen_button(uint32_t button)
{
    switch (button) {
    case BTN_STYLUS: return BTN_RIGHT;
    case BTN_STYLUS2: return BTN_MIDDLE;
    default: return 0;
    }
}

void vela_touch_pen_move(
    struct vela_touch_core *core, struct vela_touch_pen *pen, double lx, double ly, uint32_t time_msec)
{
    if (!core->settings.enabled) {
        return; // touchscreen=no: the pen neither shows nor moves the cursor
    }
    // Hovering shows the cursor; with the tip down it stays hidden (§5.7).
    if (!pen->tip && pen_owns_pointer(core, pen)) {
        core->ops.show_cursor(core->ops.data);
    }
    pen_motion(core, pen, lx, ly, time_msec);
}

// A pen's button reaching the pointer: `button` down if the pointer is free
// or already the pen's.
static bool pen_press(struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t button, uint32_t time_msec)
{
    if (!pen_owns_pointer(core, pen) || !vela_pointer_owner_press(&core->owner, VELA_POINTER_SOURCE_PEN, button)) {
        return false;
    }
    core->pointer_pen = pen;
    vela_touch_core_end_scroll(core, time_msec);
    core->ops.pointer_button(core->ops.data, VELA_POINTER_SOURCE_PEN, button, true, time_msec);
    return true;
}

static void pen_release(struct vela_touch_core *core, uint32_t button, uint32_t time_msec)
{
    if (vela_pointer_owner_release(&core->owner, VELA_POINTER_SOURCE_PEN, button)) {
        core->ops.pointer_button(core->ops.data, VELA_POINTER_SOURCE_PEN, button, false, time_msec);
    }
    if (core->owner.count == 0) {
        core->pointer_pen = NULL;
    }
}

void vela_touch_pen_tip(struct vela_touch_core *core, struct vela_touch_pen *pen, bool down, uint32_t time_msec)
{
    if (!core->settings.enabled) {
        return;
    }
    if (down) {
        if (!pen->tip && pen_owns_pointer(core, pen)) {
            core->ops.hide_cursor(core->ops.data);
            pen->tip = pen_press(core, pen, BTN_LEFT, time_msec);
        }
    } else if (pen->tip) {
        pen->tip = false;
        pen_release(core, BTN_LEFT, time_msec);
    }
}

void vela_touch_pen_button(
    struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t button, bool pressed, uint32_t time_msec)
{
    uint32_t code = pen_button(button);
    if (!code) {
        return;
    }
    int slot = code == BTN_RIGHT ? 0 : 1;
    if (pressed) {
        if (!pen->buttons[slot] && core->settings.enabled && pen_press(core, pen, code, time_msec)) {
            pen->buttons[slot] = code;
        }
    } else if (pen->buttons[slot]) {
        pen->buttons[slot] = 0;
        pen_release(core, code, time_msec);
    }
}

void vela_touch_pen_release_all(struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t time_msec)
{
    if (pen->tip) {
        pen_release(core, BTN_LEFT, time_msec);
    }
    pen->tip = false;
    for (int i = 0; i < 2; ++i) {
        if (pen->buttons[i]) {
            pen_release(core, pen->buttons[i], time_msec);
        }
        pen->buttons[i] = 0;
    }
}

void vela_touch_pen_cancel(struct vela_touch_core *core, struct vela_touch_pen *pen, uint32_t time_msec)
{
    if (core->owner.count > 0 && core->owner.source == VELA_POINTER_SOURCE_PEN && core->pointer_pen == pen) {
        vela_pointer_owner_reset(&core->owner);
        core->pointer_pen = NULL;
        core->ops.abandon_press(core->ops.data, time_msec);
    }
    vela_touch_pen_forget(pen);
}

void vela_touch_pen_forget(struct vela_touch_pen *pen)
{
    pen->tip = false;
    pen->buttons[0] = 0;
    pen->buttons[1] = 0;
}
