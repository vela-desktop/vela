// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_INTERACT_H
#define VELA_INTERACT_H

// The pointer on windows, like Windows 11: pointer focus and the implicit
// grab, moving and resizing (from Vela's bar, from the invisible borders
// around windows, with Super + drag, or when the app asks), the title bar
// buttons and double click; and keyboard "Move"/"Size" (arrows, by one unit
// with Ctrl; Enter confirms, Esc cancels; the mouse moves too).
//
// The grabbed window and the mode live in vela_server (grabbed, cursor_mode);
// the rest here.

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/util/box.h>

struct vela_hit;
struct vela_server;
struct vela_view;
struct wlr_seat_client;

struct vela_interaction {
    // The grabbed point, relative to the window origin (move) or to the moving
    // edge (resize).
    double grab_x;
    double grab_y;
    struct wlr_fbox grab_box; // the frame when resizing started
    uint32_t resize_edges;
    uint32_t grab_button; // Vela took this press and will take its release
    // An XDG move or resize names a press by serial, even if another
    // button started the seat's implicit grab.
    struct {
        uint32_t serial;
        uint32_t button;
    } presses[WLR_POINTER_BUTTONS_CAP];
    size_t press_count;
    uint32_t client_button;
    uint32_t last_pointer_serial;
    struct wlr_seat_client *last_pointer_client;
    uint32_t last_pointer_press_serial;
    struct wlr_seat_client *last_pointer_press_client;
    uint32_t last_key_serial;
    struct wlr_seat_client *last_key_client;
    // Vela's title bar under the mouse, and the last clicks on title and icon
    // (for double clicks).
    struct vela_view *hovered_decoration;
    // The cursor Vela set itself (the resize arrows, the default one); NULL
    // while an app has the pointer and chooses it.
    const char *cursor;
    // Where in the surface under it the pointer was last sent to be.
    double pointer_sx, pointer_sy;
    // The surface that must hear again where the pointer is once it lets go of
    // it (vela_interact_resend_pointer). Only compared: it may be gone.
    const struct wlr_surface *pointer_resend;
    struct {
        struct vela_view *view;
        uint32_t time_msec;
        double x, y; // where, for a double tap (docs/touch.md §5.5)
        int32_t seat_id; // -1 for mouse or pen
    } last_title_click, last_icon_click;
    // The press or release being handled comes from a finger (touch.c): the
    // wider resize band, and double taps with their own time and distance
    // (docs/touch.md §5.5).
    bool touch;
    int32_t touch_seat_id;
    uint32_t touch_double_tap_ms;
    double touch_tolerance;
    // The title pressed: the drag starts only if the mouse really moves.
    struct {
        struct vela_view *view;
        double x;
        double y;
        double tolerance;
    } pending_title_drag;
    // Keyboard "Move"/"Size".
    struct {
        struct vela_view *view;
        int mode; // enum vela_cursor_mode
        bool edge_chosen; // resizing: the first arrow key chooses the edge
        struct wlr_fbox frame; // visible frame before the operation, for Esc
        char output[64]; // the starting output, even after crossing to another
        struct wlr_box output_box;
    } keyboard;
};

struct vela_interaction *vela_interaction_create(void);
void vela_interaction_destroy(struct vela_interaction *interaction);

// The cursor moved (or what's under it changed).
void vela_interact_motion(struct vela_server *server, uint32_t time_msec);
// The scene changed under a pointer at rest: if what is under it is now
// something else, as if it had moved.
void vela_interact_rebase(struct vela_server *server);
// A fullscreen window, or one holding the pointer (a game), takes the pointer
// along to another monitor: left behind, its clicks would go to what is there.
// Lift before moving the window, drop after.
struct vela_carried_pointer {
    bool carried;
    double x; // where the surface under the pointer is in the window
    double y;
};
struct vela_carried_pointer vela_interact_lift_pointer(struct vela_view *view);
void vela_interact_drop_pointer(
    struct vela_view *view, const struct vela_carried_pointer *pointer, const struct wlr_box *to);
// Tells the window under the pointer where the pointer is, even if that is where
// it was: Xwayland knows it by its place on the screen, and the window moved.
void vela_interact_resend_pointer(struct vela_view *view);
void vela_interact_button(struct vela_server *server, struct wlr_pointer_button_event *event);
// Starts moving or resizing (`edges`: WLR_EDGE_*). Requests from apps count
// only from the window under the pointer (from_modifier: false).
void vela_interact_begin(struct vela_server *server, struct vela_view *view, int mode, uint32_t edges,
    bool from_modifier);
// Use the finger as the anchor without moving the pointer if the request fails.
bool vela_interact_begin_touch(struct vela_view *view, int mode, uint32_t edges, double x, double y);
void vela_interact_begin_xdg(
    struct vela_view *view, int mode, uint32_t edges, struct wlr_seat_client *seat, uint32_t serial);
bool vela_interact_validate_window_menu(struct vela_view *view, struct wlr_seat_client *seat, uint32_t serial);

// Keyboard "Move"/"Size" (mode: enum vela_cursor_mode).
void vela_interact_begin_keyboard(struct vela_server *server, struct vela_view *view, int mode);
// While it runs, keys are its own (true) and presses move the window.
bool vela_interact_keyboard(struct vela_server *server, const uint32_t *syms, int count, uint32_t modifiers,
    bool pressed);
// Ends a keyboard Move/Size as Esc would (the window goes back): the polkit
// dialog takes the keyboard, and its keys must reach it.
void vela_interact_cancel_keyboard(struct vela_server *server);
// Discard any desktop interaction before handing input to a session locker.
void vela_interact_cancel_for_lock(struct vela_server *server);
// Refresh the lock-surface pointer focus without synthesizing mouse movement.
void vela_interact_retarget_lock_pointer(struct vela_server *server);

// The window whose title bar or wider touch resize band the finger hit
// (docs/touch.md §5.3, §5.5). The title bar has no resize edges.
struct vela_view *vela_interact_touch_decoration(
    struct vela_server *server, const struct vela_hit *hit, double lx, double ly, uint32_t *edges);
// A press is abandoned without a release (docs/touch.md, invariant 4): the
// app's surface is left, its buttons are released for nobody, and a move or
// resize in progress stops where it is.
void vela_interact_abandon_press(struct vela_server *server, uint32_t time_msec);

// Drop a pending or active pointer drag without losing its button release.
void vela_interact_cancel_drag(struct vela_view *view);
// A minimized window or one leaving the current desktop gives up its
// keyboard operation, pointer constraint and pending or active drag.
void vela_interact_hide_view(struct vela_view *view);
// The window goes away: forget it.
void vela_interact_forget(struct vela_server *server, struct vela_view *view);

#endif
