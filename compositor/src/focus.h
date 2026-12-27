// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_FOCUS_H
#define VELA_FOCUS_H

// The keyboard: which window or shell piece gets it. Like Windows, the focused
// window rises to the top (of the scene and of the Alt+Tab list), lights up
// for the app and for the taskbar, and gives the keyboard away only to a panel
// that asks for it (Start menu, quick settings). System dialogs waiting for an
// answer stay above normal windows.
//
// The state is in vela_server: focused_layer, previous_layer and
// deferred_layer.

#include <stdbool.h>

struct vela_layer_surface;
struct vela_output;
struct vela_server;
struct vela_view;

// The display the user is working on: the focused window's, else the focused
// panel's, else the one under the pointer.
struct vela_output *vela_active_output(struct vela_server *server);

void vela_focus_view(struct vela_server *server, struct vela_view *view);
// Reconcile each monitor's foreground fullscreen with windows and shell panels.
void vela_fullscreen_restack(struct vela_server *server);
// The same, only if a dialog of a fullscreen window reached another output, or
// left it, since the last time.
void vela_fullscreen_restack_if_stale(struct vela_server *server);
// Reveal the taskbar immediately after a valid Super tap, before Start maps.
void vela_fullscreen_preview_start(struct vela_server *server);
// A window that appears or whose activation request was approved:
// if a system dialog is waiting, it stays below it and doesn't take its
// keyboard.
void vela_focus_new_view(struct vela_server *server, struct vela_view *view);
void vela_focus_layer(struct vela_server *server, struct vela_layer_surface *layer);
// The keyboard goes back to whoever should have it: the modal system dialog,
// the previous panel, or the most recent window on the current desktop (after
// unlocking, a close...).
void vela_focus_refocus(struct vela_server *server);
// The modal system dialog (polkit, docs/polkit-agent.md §7): a mapped
// "overlay" surface with exclusive keyboard interactivity, the one in front.
// While it is there, keyboard and shortcuts are its own. NULL: none.
struct vela_layer_surface *vela_focus_modal_layer(struct vela_server *server);
// The output of the dialog in front is going, and its surface with it: the
// client shows it again on another one. Until then the keyboard goes to nobody,
// or what the user is typing (a password) would end up in the window
// underneath. It ends when the dialog is back, when its client goes, or if the
// client had an output and didn't use it in time.
void vela_focus_modal_hold(struct vela_server *server, struct vela_layer_surface *layer);
bool vela_focus_modal_held(const struct vela_server *server);
void vela_focus_modal_outputs_changed(struct vela_server *server);
void vela_focus_modal_init(struct vela_server *server);
void vela_focus_modal_finish(struct vela_server *server);
// Whether keyboard and shortcuts are kept from the windows: the modal dialog
// is there, or expected back.
bool vela_focus_is_modal(struct vela_server *server);

// The window is gone (already out of the list): whoever remembered it (drag,
// Alt+Tab, clicks, snap layouts) forgets it; if it had the keyboard, the
// keyboard moves on.
void vela_focus_forget_view(struct vela_server *server, struct vela_view *view, bool was_focused);
void vela_focus_layer_unmapped(struct vela_server *server, struct vela_layer_surface *layer);
void vela_focus_forget_layer(struct vela_server *server, struct vela_layer_surface *layer);

#endif
