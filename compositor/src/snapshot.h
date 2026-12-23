// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SNAPSHOT_H
#define VELA_SNAPSHOT_H

// A window's look "frozen": copies of its buffers, still valid when the app
// changes them or quits. The close and minimize animations move and scale the
// snapshot, not the real window. Maximize shows both in the same place: the
// real window stretched (scene.h) and, fading over it, its old image.

#include <stdbool.h>
#include <wayland-server-core.h>
#include <wlr/util/box.h>

struct vela_node;
struct vela_server;
struct vela_tree;
struct vela_view;

struct vela_snapshot;


// ------------------------------------------------------------ animations --

enum vela_snapshot_kind {
    VELA_SNAPSHOT_CLOSE, // shrinks and fades
    VELA_SNAPSHOT_MINIMIZE, // flies to its taskbar button
    VELA_SNAPSHOT_RESTORE, // the same flight, reversed
    VELA_SNAPSHOT_MORPH, // morphs into the new frame (vela_snapshot_morph)
};

// Running animations live in vela_server.snapshot_animations.
void vela_snapshots_init(struct vela_server *server);
void vela_snapshots_finish(struct vela_server *server); // ends them all, at shutdown

// Starts an animation of the window (cancelling the previous one). false if it
// doesn't start (window without a size).
bool vela_snapshot_animate(struct vela_server *server, struct vela_view *view, enum vela_snapshot_kind kind);
// Maximize and restore: the window morphs into `to` (global frame), and its
// current content fades into what the app draws for it. Its corners go from the
// window's to `to_radius`, the ones it will have there. During another morph
// it goes on from where that one is.
bool vela_snapshot_morph(struct vela_server *server, struct vela_view *view, struct wlr_box to, double to_radius);
// Ends the window's animation at once: one that is restored or morphs shows
// as it is.
void vela_snapshot_cancel(struct vela_server *server, struct vela_view *view);
// On a desktop switch, retire snapshots of outgoing windows in one pass.
void vela_snapshots_cancel_hidden(struct vela_server *server);
// The animations at `now_ms` (the frame's time), destroyed at `wall_ms`; true
// while some remain.
bool vela_snapshots_tick(struct vela_server *server, double now_ms, double wall_ms);

#endif
