// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_ACTIVATION_H
#define VELA_ACTIVATION_H

#include <stdint.h>
#include <sys/types.h>

struct vela_server;
struct vela_view;
struct wlr_surface;

// App-initiated activation is separate from explicit taskbar/click/Alt+Tab
// focus. Wayland needs a token issued to the foreground surface, or to the
// panel just clicked; legacy X11 requests cannot move a background app into
// the foreground, unless the user just chose that app (a grant).
void vela_activation_init(struct vela_server *server);
void vela_activation_finish(struct vela_server *server);
void vela_activation_request_x11(struct vela_view *view);
// The user clicked something of process `pid` outside its windows (a
// notification): X11 has no token to hand it, so its next request to raise a
// window is approved, once and within VELA_ACTIVATION_GRANT_MS. A later grant
// replaces an unused one: the last click counts.
#define VELA_ACTIVATION_GRANT_MS 2000
void vela_activation_grant_x11(struct vela_server *server, pid_t pid);
// A native touch can activate from a panel without moving the pointer or
// giving the panel the keyboard. Its client can use the down serial once.
// Only overlapping taps can be redeemable at the same time.
void vela_activation_grant_touch(
    struct vela_server *server, struct wlr_surface *surface, uint32_t serial, int64_t down_ns);
void vela_activation_revoke_touch(struct vela_server *server);

#endif
