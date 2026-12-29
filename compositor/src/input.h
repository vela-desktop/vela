// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_INPUT_H
#define VELA_INPUT_H

// The seat and input devices, like Windows 11:
//
// - mouse: speed, "Enhance pointer precision" (acceleration), primary
//   button, lines per wheel notch;
// - touchpad: on or off (also only while a mouse is plugged in), speed, tap
//   to click (two fingers: right button), scroll direction, no accidental
//   touches while typing;
// - three- and four-finger gestures: up for Task View, down for the desktop,
//   sideways to switch app (Alt+Tab, following the fingers) or virtual
//   desktop. Other gestures (pinch, swipes that aren't ours) go to the apps
//   (pointer-gestures);
// - games and apps that want the mouse to themselves: relative motion
//   (relative-pointer) and a pointer locked or confined to the window
//   (pointer-constraints); a focused app can keep the shortcuts to itself
//   (keyboard-shortcuts-inhibit: virtual machines, remote desktop);
// - clipboard, drag between apps (with the icon following the cursor),
//   cursor shape asked by name.
//
// The choices are in vela.conf; VELA_NATURAL_SCROLL=0 wins over the
// direction. Keyboards are in keyboard.h. Creates the server's seat and
// cursor.

#include <stdbool.h>
#include <stdint.h>
#include <wayland-server-core.h>

#include "cursor_config.h"
#include "lock_keys.h"
#include "shortcuts.h"
#include "super_numbers.h"
#include "swipe.h"

struct vela_output;
struct vela_server;
struct vela_touch;
struct vela_tree;
struct vela_surface_node;
struct xkb_keymap;
struct wlr_pointer_constraint_v1;
struct wlr_pointer_constraints_v1;
struct wlr_pointer_gestures_v1;
struct wlr_relative_pointer_manager_v1;
struct wlr_keyboard_shortcuts_inhibit_manager_v1;
struct wlr_input_device;
struct wlr_surface;

// An icon dragged between apps: follows the cursor, offset as the app asks.
struct vela_drag_icon {
    struct vela_input *input;
    struct wlr_surface *surface;
    struct vela_tree *tree;
    struct vela_surface_node *node;
    double dx;
    double dy;
    // A finger drives the drag (wl_touch): the icon follows it, not the
    // cursor, from (x, y) in the layout.
    bool touch;
    double x, y;
    struct wl_listener commit;
    struct wl_listener destroy;
};

// A custom shortcut's combination (common/shortcuts/custom.h).
struct vela_custom_shortcut {
    struct vela_combo combo;
    char text[128];
};

struct vela_input {
    struct vela_server *server;
    struct wl_list pointers; // vela_pointer.link
    struct wl_list lid_switches;
    struct wl_list keyboards; // vela_keyboard.link
    struct wlr_keyboard *focus_keyboard; // no keys, for focus on a touch-only seat
    struct vela_touch *touch; // touchscreens and pens (touch.h)

    // From vela.conf.
    double wheel_factor; // lines per notch / 3
    enum vela_swipe_action three_fingers;
    enum vela_swipe_action four_fingers;

    // The multi-finger swipe in progress: ours (an action) or the app's.
    struct vela_swipe swipe;
    struct wlr_input_device *swipe_device; // only its own update/end events count

    // Super pressed and released alone: opens the Start menu, unless
    // super-opens-start=no (docs/keyboard.md §10). The taskbar numbers
    // while Super is held follow super_tap either way.
    bool super_tap;
    bool super_opens_start;
    enum vela_super_numbers super_numbers;
    struct wl_event_source *super_timer;
    struct vela_keyboard *super_keyboard;
    bool super_hints_visible;
    // The layout written to the log last time (keyboard.c): only changes are
    // logged. Identical keyboards share the same compiled keymap so switching
    // between them does not resend it to every client.
    char keymap_logged[1024];
    char keymap_key[1280];
    struct xkb_keymap *keymap;

    // Caps Lock and Num Lock, the seat's (keyboard.c, docs/keyboard.md §8.1):
    // every physical keyboard follows them. Known once the first physical
    // keyboard has appeared and taken Num Lock's startup state (§7).
    bool locks_known;
    bool caps_locked;
    bool num_locked;
    enum vela_numlock numlock; // numlock= in vela.conf
    bool caps_lock_osd; // caps-lock-osd= in vela.conf (§8.3)
    // The user's custom shortcuts (shortcuts.conf, docs/keyboard.md §9.5):
    // their combinations only, and each one's normalized text for the shell.
    struct vela_custom_shortcut *custom;
    size_t custom_count;
    size_t custom_capacity;
    // Num Lock's state to keep for numlock=last, written a second after the
    // last change and at exit.
    struct wl_event_source *numlock_timer;
    bool numlock_unsaved;

    // Implicit grab, as Wayland wants: while a button is held, the pointer
    // stays with the surface it was pressed on (even outside it, even on
    // another output), which so gets the release too.
    struct {
        struct wlr_surface *surface;
        double origin_x; // where its origin is in the layout
        double origin_y;
    } implicit_grab;

    struct vela_drag_icon *drag_icon;
    struct wl_listener drag_destroy;
    struct wl_listener drag_point_destroy;
    bool drag_refocus;
    struct wl_listener drag_drop;
    // The window that took the drop gets the keyboard once the drag is over.
    // Only compared, as the window can close first.
    const struct wlr_surface *drop_surface;
    struct wl_event_source *cancel_grab_idle;

    struct wlr_pointer_gestures_v1 *gestures;
    struct wlr_relative_pointer_manager_v1 *relative_pointers;
    struct wlr_pointer_constraints_v1 *pointer_constraints;
    struct wlr_pointer_constraint_v1 *active_constraint;
    struct wlr_keyboard_shortcuts_inhibit_manager_v1 *shortcuts_inhibit;
    struct wl_event_source *paste_timer;
    const char *cursor_name; // the theme cursor shown (a static name); NULL: an app's surface, or none
    // Hidden since the screen or the pen tip was touched (docs/touch.md
    // §5.7): the image chosen meanwhile waits for the cursor to show again.
    bool cursor_hidden;
    // The focused app's own image (wl_pointer.set_cursor; NULL: it hides the
    // pointer), kept so that it shows again with a button held, when no new
    // enter makes the app set it again.
    struct wlr_surface *app_cursor;
    int32_t app_cursor_x, app_cursor_y;
    struct wl_listener app_cursor_destroy;
    struct vela_cursor_config cursor; // the theme and size loaded (cursor_config.h)

    struct wl_listener new_input;
    struct wl_listener new_virtual_pointer;
    struct wl_listener new_virtual_keyboard;
    struct wl_listener new_constraint;
    struct wl_listener new_inhibitor;
    struct wl_listener request_set_shape;
    struct wl_listener request_set_cursor;
    struct wl_listener request_set_selection;
    struct wl_listener request_set_primary_selection;
    struct wl_listener request_start_drag;
    struct wl_listener start_drag;
    struct wl_listener pointer_grab_begin;
    struct wl_listener keyboard_grab_begin;
    struct wl_listener touch_grab_begin;
    struct wl_listener motion;
    struct wl_listener motion_absolute;
    struct wl_listener button;
    struct wl_listener axis;
    struct wl_listener frame;
    struct wl_listener swipe_begin;
    struct wl_listener swipe_update;
    struct wl_listener swipe_end;
    struct wl_listener pinch_begin;
    struct wl_listener pinch_update;
    struct wl_listener pinch_end;
    struct wl_listener hold_begin;
    struct wl_listener hold_end;
};

// Creates the seat, cursor and input protocols. VELA_DEBUG_INPUT=1 enables
// virtual mice and keyboards (for tests: they let any program fake input).
struct vela_input *vela_input_create(struct vela_server *server);
// A device that appeared outside the backend (a test touchscreen or pen,
// test_input.c). `builtin`: it stands for a built-in device.
void vela_input_add_test_device(struct vela_input *input, struct wlr_input_device *device, bool builtin);
// Before destroying cursor, backend and display.
void vela_input_destroy(struct vela_input *input);

// Rereads vela.conf ("reload-config"): keyboard layouts and repeat, mice and
// touchpads.
void vela_input_reload(struct vela_input *input);
// "reload-cursor" (Settings): kcminputrc read again, the pointer in its
// theme and size at once, the cursor shown included.
void vela_input_reload_cursor(struct vela_input *input);
// The pointer's image: a cursor of the theme by name, or an app's surface
// (NULL hides the pointer). Every change goes through these two, so that a
// new theme knows what wlr_cursor still holds.
void vela_input_set_cursor_name(struct vela_server *server, const char *name);
// The pointer's theme and size, as last loaded (for X11 apps and the
// session's environment).
const struct vela_cursor_config *vela_input_cursor(const struct vela_input *input);
void vela_input_set_cursor_surface(struct vela_server *server, struct wlr_surface *surface, int32_t x, int32_t y);

// The pointer always, touch while a touchscreen is present, and keyboard
// focus from the first keyboard or touchscreen onwards.
void vela_input_update_capabilities(struct vela_input *input);
// Hides the cursor (a touch, the pen tip) until vela_input_show_cursor() (a
// real mouse moved, the pen hovers).
void vela_input_hide_cursor(struct vela_input *input);
void vela_input_show_cursor(struct vela_input *input);

void vela_input_hide_super_hints(struct vela_input *input);
bool vela_input_has_touchpad(const struct vela_input *input);
// The focused app keeps the shortcuts to itself.
bool vela_input_shortcuts_inhibited(const struct vela_input *input);

// The pointer is on `surface` (NULL: none): its constraint, if any, becomes
// active.
void vela_input_constrain(struct vela_input *input, struct wlr_surface *surface);
// Clamp a motion to an active confinement. A lock blocks motion entirely.
bool vela_input_constrain_motion(struct vela_input *input, double *dx, double *dy);
// Lets go of the active lock or confinement if it belongs to `surface` (a
// root surface, or NULL: nothing), as when its window is minimized.
void vela_input_release_constraint(struct vela_input *input, struct wlr_surface *surface);
// Lets go of the active lock or confinement if it belongs to a different
// client than `target` (e.g. explicit Alt+Tab, Start menu, polkit, prompt).
void vela_input_release_constraint_if_other(struct vela_input *input, struct wlr_surface *target);
// The keyboard to this surface (also to an X11 menu that asks), with the keys
// and modifiers held now.
void vela_input_keyboard_enter(struct vela_input *input, struct wlr_surface *surface);
// Cancel a drag and its outstanding offer, keeping normal refocus.
void vela_input_cancel_drag(struct vela_input *input);
// Cancel active seat grabs (popup grabs, and optionally drag grabs).
void vela_input_end_grabs(struct vela_input *input, bool include_drag);
// The same actions on a touchpad (active output) or a touchscreen
// (mapped output). Displacements are relative to the start.
void vela_input_swipe_update(struct vela_input *input, struct vela_swipe *swipe, struct vela_output *output);
void vela_input_swipe_finish(
    struct vela_input *input, const struct vela_swipe *swipe, struct vela_output *output, bool cancelled);
// The lock or a modal prompt interrupts gestures on all devices.
void vela_input_cancel_swipe(struct vela_input *input);

// The drag icon where the cursor is.
void vela_input_update_drag_icon(struct vela_input *input);
// The drag icon where a finger is (a drag started by touch).
void vela_input_update_drag_icon_at(struct vela_input *input, double lx, double ly);

// Win+V: pastes into the focused app what the shell has just put on the
// clipboard (Ctrl+V, Ctrl+Shift+V in terminals), a moment after the panel
// closed.
void vela_input_paste(struct vela_input *input);

#endif
