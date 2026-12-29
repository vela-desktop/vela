// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_BUSWATCH_H
#define VELA_BUSWATCH_H

#include <stdbool.h>
#include <systemd/sd-bus.h>
#include <wayland-server-core.h>

// Drives an sd-bus connection from the Wayland event loop, without polling.
// Set the first three fields and call vela_bus_watch_update() once: from then
// on `dispatch` runs whenever the bus has something to do. A dispatch calls
// vela_bus_process(), then vela_bus_watch_update() with its result:
//
//     int more = vela_bus_process(bus);
//     int r = more < 0 ? more : vela_bus_watch_update(&watch, bus, more);
//     if (r < 0) { vela_bus_watch_stop(&watch); ... }
struct vela_bus_watch {
    struct wl_event_loop *loop;
    int (*dispatch)(void *data); // a wl_event_loop_timer_func_t
    void *data;
    // Its own.
    struct wl_event_source *io, *timer;
};

// Handles a bounded number of messages, so that input and rendering never
// wait for a busy bus. 1 if there may be more, 0 if not, negative on failure.
int vela_bus_process(sd_bus *bus);
// Waits for the bus's next read, write or timeout, or just for the next turn
// of the event loop if there is `more`. Negative on failure.
int vela_bus_watch_update(struct vela_bus_watch *watch, sd_bus *bus, bool more);
// Dispatches at the next turn: after sending from outside a dispatch.
void vela_bus_watch_wake(struct vela_bus_watch *watch);
// Before closing the bus. Can be updated again, with another one.
void vela_bus_watch_stop(struct vela_bus_watch *watch);

#endif
