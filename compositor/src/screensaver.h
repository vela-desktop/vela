// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SCREENSAVER_H
#define VELA_SCREENSAVER_H

struct vela_lock;
struct vela_screensaver;

// The real session's org.freedesktop.ScreenSaver service. Ownership and all
// client lifetimes follow the session bus connection.
struct vela_screensaver *vela_screensaver_create(struct vela_lock *lock);
void vela_screensaver_destroy(struct vela_screensaver *service);

#endif
