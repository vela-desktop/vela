// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "buswatch.h"

#include "util.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>

#define MESSAGES_PER_TURN 16

static int ready(int fd, uint32_t mask, void *data)
{
    struct vela_bus_watch *watch = data;
    return watch->dispatch(watch->data);
}

int vela_bus_process(sd_bus *bus)
{
    for (int i = 0; i < MESSAGES_PER_TURN; ++i) {
        int r = sd_bus_process(bus, NULL);
        if (r <= 0) {
            return r;
        }
    }
    return 1;
}

int vela_bus_watch_update(struct vela_bus_watch *watch, sd_bus *bus, bool more)
{
    int events = sd_bus_get_events(bus);
    if (events < 0) {
        return events;
    }
    uint64_t deadline;
    int r = sd_bus_get_timeout(bus, &deadline);
    if (r < 0) {
        return r;
    }
    uint32_t mask = (events & POLLIN ? WL_EVENT_READABLE : 0) | (events & POLLOUT ? WL_EVENT_WRITABLE : 0);
    if (!watch->io) {
        int fd = sd_bus_get_fd(bus);
        if (fd < 0) {
            return fd;
        }
        watch->io = wl_event_loop_add_fd(watch->loop, fd, mask, ready, watch);
        if (!watch->io) {
            return -errno;
        }
    } else if (wl_event_source_fd_update(watch->io, mask) < 0) {
        return -errno;
    }
    if (!watch->timer) {
        watch->timer = wl_event_loop_add_timer(watch->loop, watch->dispatch, watch->data);
        if (!watch->timer) {
            return -errno;
        }
    }
    int delay = 0; // zero disarms a Wayland timer
    if (more) {
        delay = 1;
    } else if (deadline != UINT64_MAX) {
        uint64_t now = vela_now_ns() / 1000;
        uint64_t ms = deadline > now ? (deadline - now) / 1000 + 1 : 1;
        delay = ms > INT_MAX ? INT_MAX : (int)ms;
    }
    return wl_event_source_timer_update(watch->timer, delay) < 0 ? -errno : 0;
}

void vela_bus_watch_wake(struct vela_bus_watch *watch)
{
    if (watch->timer) {
        wl_event_source_timer_update(watch->timer, 1);
    }
}

void vela_bus_watch_stop(struct vela_bus_watch *watch)
{
    if (watch->io) {
        wl_event_source_remove(watch->io);
        watch->io = NULL;
    }
    if (watch->timer) {
        wl_event_source_remove(watch->timer);
        watch->timer = NULL;
    }
}
