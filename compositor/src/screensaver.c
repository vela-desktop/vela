// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "screensaver.h"
#include "alloc/alloc.h"
#include "lock.h"
#include "power.h"
#include "server.h"
#include "util.h"

#include <errno.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <systemd/sd-bus.h>
#include <wlr/util/log.h>

#define SERVICE "org.freedesktop.ScreenSaver"
#define MAX_REQUESTS 256
#define MAX_PER_SENDER 32

struct request {
    char *sender;
    uint32_t cookie;
};

struct vela_screensaver {
    struct vela_lock *lock;
    sd_bus *bus;
    struct wl_event_source *source;
    struct wl_event_source *timer;
    int startup_error;
    uint32_t next_cookie;
    struct request requests[MAX_REQUESTS];
    size_t count;
};

static size_t find_cookie(const struct vela_screensaver *service, uint32_t cookie)
{
    for (size_t i = 0; i < service->count; ++i) {
        if (service->requests[i].cookie == cookie) return i;
    }
    return service->count;
}

static int inhibit(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_screensaver *service = data;
    const char *sender = sd_bus_message_get_sender(message);
    // The bus supplies the unique name. Never retain client-supplied app
    // names or reasons, which can be both large and private.
    if (!sender || sender[0] != ':' || strlen(sender) > 255) return -EINVAL;
    size_t owned = 0;
    for (size_t i = 0; i < service->count; ++i) {
        if (strcmp(sender, service->requests[i].sender) == 0) ++owned;
    }
    if (owned >= MAX_PER_SENDER || service->count >= MAX_REQUESTS) {
        return sd_bus_error_set_const(error, SD_BUS_ERROR_LIMITS_EXCEEDED, "Too many idle inhibitors");
    }
    do {
        ++service->next_cookie;
    } while (!service->next_cookie || find_cookie(service, service->next_cookie) != service->count);

    int r = sd_bus_reply_method_return(message, "u", service->next_cookie);
    if (r < 0) return r;
    service->requests[service->count++] = (struct request) { vela_strdup(sender), service->next_cookie };
    if (service->count == 1) vela_lock_screensaver_update(service->lock, true);
    return r;
}

static void drop_request(struct vela_screensaver *service, size_t i)
{
    free(service->requests[i].sender);
    service->requests[i] = service->requests[--service->count];
    if (!service->count) vela_lock_screensaver_update(service->lock, false);
}

static int uninhibit(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_screensaver *service = data;
    uint32_t cookie;
    const char *sender = sd_bus_message_get_sender(message);
    if (!sender || sd_bus_message_read(message, "u", &cookie) <= 0) return -EINVAL;
    size_t i = find_cookie(service, cookie);
    if (i == service->count || strcmp(sender, service->requests[i].sender) != 0) {
        return sd_bus_error_set_const(error, SD_BUS_ERROR_INVALID_ARGS, "Unknown idle inhibitor");
    }
    drop_request(service, i);
    return sd_bus_reply_method_return(message, "");
}

static int simulate_activity(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_screensaver *service = data;
    vela_lock_screensaver_update(service->lock, service->count != 0);
    return sd_bus_reply_method_return(message, "");
}

static const sd_bus_vtable methods[] = {
    SD_BUS_VTABLE_START(0),
    SD_BUS_METHOD("Inhibit", "ss", "u", inhibit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("UnInhibit", "u", "", uninhibit, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_METHOD("SimulateUserActivity", "", "", simulate_activity, SD_BUS_VTABLE_UNPRIVILEGED),
    SD_BUS_VTABLE_END,
};

static int owner_lost(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_screensaver *service = data;
    const char *name, *old_owner, *new_owner;
    const char *sender = sd_bus_message_get_sender(message);
    if (!sender || strcmp(sender, "org.freedesktop.DBus") != 0
        || sd_bus_message_read(message, "sss", &name, &old_owner, &new_owner) <= 0 || name[0] != ':' || *new_owner
        || strcmp(name, old_owner) != 0) {
        return 0;
    }
    for (size_t i = service->count; i > 0; --i) {
        if (strcmp(service->requests[i - 1].sender, name) == 0) drop_request(service, i - 1);
    }
    return 0;
}

static int name_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_screensaver *service = data;
    uint32_t result;
    // Only the primary owner can serve calls, including ones sent directly
    // to the unique name. Never replace or queue behind another desktop.
    int r = -sd_bus_message_get_errno(message);
    if (r < 0 || sd_bus_message_read(message, "u", &result) <= 0 || result != 1) {
        service->startup_error = r < 0 ? r : -EADDRINUSE;
        return 1;
    }
    r = sd_bus_add_object_vtable(service->bus, NULL, "/org/freedesktop/ScreenSaver", SERVICE, methods, service);
    if (r >= 0) r = sd_bus_add_object_vtable(service->bus, NULL, "/ScreenSaver", SERVICE, methods, service);
    if (r < 0) {
        service->startup_error = r;
    } else {
        service->lock->screensaver_ready = true;
        vela_power_sleep_changed(service->lock->server);
    }
    return 1;
}

static int match_installed(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_screensaver *service = data;
    // Subscribe before advertising the name, even for a client that sends
    // Inhibit and exits without waiting for its reply.
    int r = -sd_bus_message_get_errno(message);
    if (r >= 0) r = sd_bus_request_name_async(service->bus, NULL, SERVICE, 0, name_reply, service);
    if (r < 0) service->startup_error = r;
    return 1;
}

static void disconnect_bus(struct vela_screensaver *service)
{
    service->lock->screensaver_ready = false;
    vela_power_sleep_changed(service->lock->server);
    if (service->source) wl_event_source_remove(service->source);
    if (service->timer) wl_event_source_remove(service->timer);
    service->source = service->timer = NULL;
    service->bus = sd_bus_close_unref(service->bus);
    while (service->count) drop_request(service, service->count - 1);
}

static int watch_bus(struct vela_screensaver *service, bool more)
{
    int events = sd_bus_get_events(service->bus);
    if (events < 0) return events;
    uint32_t mask = (events & POLLIN ? WL_EVENT_READABLE : 0) | (events & POLLOUT ? WL_EVENT_WRITABLE : 0);
    if (wl_event_source_fd_update(service->source, mask) < 0) return -errno;

    uint64_t deadline;
    int r = sd_bus_get_timeout(service->bus, &deadline);
    if (r < 0) return r;
    int delay = more ? 1 : 0; // zero disarms the timer
    if (!more && deadline != UINT64_MAX) {
        uint64_t now = vela_now_ns() / 1000;
        uint64_t ms = deadline > now ? (deadline - now) / 1000 + 1 : 1;
        delay = ms > INT_MAX ? INT_MAX : (int)ms;
    }
    return wl_event_source_timer_update(service->timer, delay) < 0 ? -errno : 0;
}

// Bound work on the compositor thread. Yield to input and rendering before
// the next batch, even when sd-bus has more messages in its own buffer.
static int dispatch(void *data)
{
    struct vela_screensaver *service = data;
    int r;
    for (int i = 0; i < 16; ++i) {
        r = sd_bus_process(service->bus, NULL);
        if (service->startup_error) r = service->startup_error;
        if (r <= 0) break;
    }
    if (r >= 0) r = watch_bus(service, r > 0);
    if (r < 0) {
        wlr_log(WLR_ERROR, "ScreenSaver service unavailable: %s", strerror(-r));
        disconnect_bus(service);
    }
    return 0;
}

static int bus_ready(int fd, uint32_t mask, void *data)
{
    return dispatch(data);
}

struct vela_screensaver *vela_screensaver_create(struct vela_lock *lock)
{
    struct vela_screensaver *service = VELA_NEW(struct vela_screensaver);
    service->lock = lock;
    struct wl_event_loop *loop = lock->server->loop;
    int r = sd_bus_open_user(&service->bus);
    if (r >= 0) {
        r = sd_bus_add_match_async(service->bus, NULL,
            "type='signal',sender='org.freedesktop.DBus',path='/org/freedesktop/DBus',"
            "interface='org.freedesktop.DBus',member='NameOwnerChanged',arg2=''",
            owner_lost, match_installed, service);
    }
    if (r >= 0) r = sd_bus_get_fd(service->bus);
    if (r >= 0) {
        service->source = wl_event_loop_add_fd(loop, r, WL_EVENT_READABLE, bus_ready, service);
        if (!service->source) r = -errno;
    }
    if (r >= 0) {
        service->timer = wl_event_loop_add_timer(loop, dispatch, service);
        if (!service->timer) r = -errno;
    }
    if (r < 0) {
        wlr_log(WLR_ERROR, "Cannot start ScreenSaver service: %s", strerror(-r));
        vela_screensaver_destroy(service);
        return NULL;
    }
    dispatch(service);
    return service;
}

void vela_screensaver_destroy(struct vela_screensaver *service)
{
    if (!service) return;
    disconnect_bus(service);
    free(service);
}
