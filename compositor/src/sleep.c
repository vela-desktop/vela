// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "sleep.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "lock.h"
#include "output.h"
#include "output_manager.h"
#include "power.h"
#include "scene/frame.h"
#include "server.h"
#include "util.h"

#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/backend/session.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/util/log.h>
#ifdef VELA_HAVE_LOGIND
#include <systemd/sd-bus.h>
#endif

struct vela_sleep {
    struct vela_server *server;
    struct vela_sleep_status state;
    struct wl_listener active;
    bool vt_active;
#ifdef VELA_HAVE_LOGIND
    sd_bus *bus;
    sd_bus_slot *manager, *session, *suspend, *delay, *owner_request;
    char *owner, *session_path;
    sd_bus_message *seats;
    struct wl_event_source *io, *dispatch, *retry, *limit, *reconcile;
    int delay_fd, delay_ms;
    unsigned retries, probes;
    bool subscribed, observed, known, own_seat, seat_active, other_seat;
    bool queued, lost, recovery, matching_seat;
    bool restarting;
    int64_t gap_before;
#endif
};

struct vela_sleep_status vela_sleep_status(struct vela_server *server)
{
    struct vela_sleep *sleep = server->sleep;
    struct vela_sleep_status state = sleep ? sleep->state : (struct vela_sleep_status) { 0 };
#ifdef VELA_HAVE_LOGIND
    if (sleep && sleep->dispatch) {
        state.guard = sleep->subscribed && sleep->known && sleep->delay_fd >= 0;
        state.eligible = server->session->active && sleep->seat_active && !sleep->other_seat;
    }
#endif
    state.covered = server->locked && server->lock->hidden && !server->lock->fatal_exit_pending;
    if (state.covered) {
        struct vela_output *output;
        wl_list_for_each(output, &server->outputs, link)
        {
            if (output->drm_connector && output->wlr->enabled && !output->sleep_presented) {
                state.covered = false;
                break;
            }
        }
    }
    return state;
}

#ifdef VELA_HAVE_LOGIND
static void release_delay(struct vela_sleep *sleep)
{
    wl_event_source_timer_update(sleep->limit, 0);
    sleep->delay = sd_bus_slot_unref(sleep->delay);
    if (sleep->delay_fd >= 0) {
        close(sleep->delay_fd);
        sleep->delay_fd = -1;
    }
}
#endif

static void publish(struct vela_server *server)
{
#ifdef VELA_HAVE_LOGIND
    struct vela_sleep *sleep = server->sleep;
    if (sleep && sleep->state.preparing && sleep->delay_fd >= 0
        && (!server->session->active || vela_sleep_status(server).covered)) {
        release_delay(sleep);
    }
#endif
    vela_power_sleep_changed(server);
}

// Evidence is scoped to the output object (never its connector name). Clear
// both the candidate sequence and the proof on every layout/lock generation.
void vela_sleep_cover(struct vela_server *server)
{
    struct vela_output *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        output->sleep_submitted = false;
        output->sleep_presented = false;
        if (server->locked && output->drm_connector && output->wlr->enabled && output->frame) {
            vela_output_frame_damage_whole(output->frame);
        }
    }
    publish(server);
}

void vela_sleep_lock_changed(struct vela_server *server)
{
    if (server->sleep) {
        ++server->sleep->state.generation;
    }
    vela_sleep_cover(server);
}

void vela_sleep_layout_changed(struct vela_server *server)
{
    if (server->sleep) {
        ++server->sleep->state.layout;
        vela_sleep_cover(server);
    }
}

void vela_sleep_rendered(struct vela_output *output)
{
    struct vela_server *server = output->server;
    if (!server->locked || !server->sleep || output->sleep_presented) {
        return;
    }
    if (output->drm_connector && output->wlr->enabled) {
        output->sleep_seq = output->wlr->commit_seq;
        output->sleep_submitted = true;
    } else {
        output->sleep_presented = true;
        publish(server);
    }
}

void vela_sleep_presented(struct vela_output *output, uint32_t seq, bool presented)
{
    if (!output->sleep_submitted || seq != output->sleep_seq) {
        return;
    }
    output->sleep_submitted = false;
    output->sleep_presented = presented;
    if (presented) {
        publish(output->server);
    } else if (output->frame) {
        vela_output_frame_damage_whole(output->frame);
    }
}

// The session itself owns the VT edge. A transient eligibility probe,
// another seat switching or an inhibitor refresh is not local activity.
static void restart_screen_timer(struct vela_server *server)
{
    struct vela_lock *lock = server->lock;
    lock->locking = false; // discard an old five-second pre-blank interval
    vela_lock_screen_timeout(lock, lock->screen_off_ms, true);
}

#ifdef VELA_HAVE_LOGIND
#define LOGIN "org.freedesktop.login1"
#define MANAGER LOGIN ".Manager"
#define ROOT "/org/freedesktop/login1"
#define PROPERTIES "org.freedesktop.DBus.Properties"
#define DBUS "org.freedesktop.DBus"

static int dispatch(void *data);
static int retry(void *data);
static void refresh(struct vela_sleep *sleep);
static void reconnect(struct vela_sleep *sleep);
static void refresh_session(struct vela_sleep *sleep);

// Sample an interval containing BOOTTIME - MONOTONIC. Only disjoint
// intervals are evidence of actual sleep. Clock sampling or scheduling
// noise alone cannot unblock authentication.
static int64_t clock_gap(bool upper)
{
    struct timespec boot;
    int64_t before = vela_now_ns();
    if (clock_gettime(CLOCK_BOOTTIME, &boot) < 0) {
        return upper ? INT64_MAX : INT64_MIN;
    }
    // Include a margin for clock resolution and cross-CPU sampling.
    return vela_timespec_ns(&boot) - (upper ? before : vela_now_ns()) + (upper ? VELA_NS_PER_MS : 0);
}

static void schedule_retry(struct vela_sleep *sleep)
{
    if (sleep->retries < 3) {
        wl_event_source_timer_update(sleep->retry, 1000 << sleep->retries++);
    }
}

static void begin(struct vela_sleep *sleep)
{
    struct vela_sleep_status *s = &sleep->state;
    if (s->pending) {
        return;
    }
    ++s->transition;
    sleep->restarting = false;
    sleep->probes = 0;
    s->pending = true;
    s->failed = s->succeeded = false;
    s->reason[0] = '\0';
    sleep->gap_before = clock_gap(true);
    vela_lock_sleep_barrier(sleep->server->lock, true, false);
    vela_sleep_lock_changed(sleep->server);
}

static void finish(struct vela_sleep *sleep, bool success)
{
    struct vela_sleep_status *s = &sleep->state;
    sleep->suspend = sd_bus_slot_unref(sleep->suspend);
    wl_event_source_timer_update(sleep->reconcile, 0);
    sleep->queued = sleep->lost = sleep->recovery = false;
    s->pending = s->preparing = false;
    s->failed = !success;
    s->succeeded = success;
    if (success) {
        restart_screen_timer(sleep->server);
    }
    // The marker, page and desktop isolation stay engaged. Only a new
    // launcher with a new connection can restore focus.
    vela_lock_sleep_barrier(sleep->server->lock, false, false);
    vela_sleep_lock_changed(sleep->server);
}

static int deadline(void *data)
{
    struct vela_sleep *sleep = data;
    if (sleep->state.preparing) {
        wlr_log(WLR_ERROR, "Sleep: presentation incomplete at logind deadline, keeping desktop locked");
        release_delay(sleep);
        publish(sleep->server);
    }
    return 0;
}

static int reconcile(void *data)
{
    struct vela_sleep *sleep = data;
    if (sleep->state.pending) {
        if (!sleep->recovery) {
            sleep->recovery = true;
            vela_lock_sleep_barrier(sleep->server->lock, true, true);
        }
        sleep->queued = false;
        refresh(sleep);
        if (sleep->bus) {
            wl_event_source_timer_update(sleep->dispatch, 1);
        }
    }
    return 0;
}

static void preparation(struct vela_sleep *sleep, bool starting)
{
    if (starting && !sleep->state.preparing) {
        begin(sleep);
        sleep->state.preparing = true;
        sleep->suspend = sd_bus_slot_unref(sleep->suspend);
        sleep->queued = false;
        sleep->delay = sd_bus_slot_unref(sleep->delay);
        if (wl_event_source_timer_update(sleep->limit, sleep->delay_ms) < 0) {
            deadline(sleep);
        }
        wl_event_source_timer_update(sleep->reconcile, sleep->delay_ms + 1000);
    } else if (!starting && sleep->state.pending && !sleep->queued) {
        if (sleep->state.preparing) {
            release_delay(sleep);
        }
        finish(sleep, sleep->state.preparing || clock_gap(false) > sleep->gap_before);
        refresh_session(sleep);
    } else if (!starting && sleep->restarting) {
        // Never grant the recovery connection the right to unlock.
        sleep->restarting = false;
        vela_lock_sleep_barrier(sleep->server->lock, false, false);
        vela_sleep_lock_changed(sleep->server);
    }
}

static bool failed(sd_bus_message *message)
{
    return sd_bus_message_is_method_error(message, NULL) > 0;
}

static int inhibited(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->delay = sd_bus_slot_unref(sleep->delay);
    int fd;
    if (!failed(message) && sd_bus_message_read(message, "h", &fd) > 0) {
        sleep->delay_fd = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    }
    if (sleep->delay_fd < 0) {
        schedule_retry(sleep);
    }
    publish(sleep->server);
    return 0;
}

static bool blocks_sleep(const char *text)
{
    for (const char *p = text; *p;) {
        size_t n = strcspn(p, ":");
        if ((n == 4 && !strncmp(p, "idle", n)) || (n == 5 && !strncmp(p, "sleep", n))) {
            return true;
        }
        p += n + (p[n] == ':');
    }
    return false;
}

// A coherent manager snapshot, read after installing all signal matches.
// An intervening preparation signal cancels the outstanding snapshot.
static bool manager_state(sd_bus_message *message, struct vela_sleep *sleep)
{
    if (sd_bus_message_enter_container(message, 'a', "{sv}") <= 0) {
        return false;
    }
    int preparing = -1, shutdown = -1;
    bool blocked = false, have_blocks = false;
    uint64_t usec = 0;
    int r;
    while ((r = sd_bus_message_enter_container(message, 'e', "sv")) > 0) {
        const char *name;
        if (sd_bus_message_read(message, "s", &name) <= 0) {
            return false;
        }
        if (!strcmp(name, "PreparingForSleep")) {
            r = sd_bus_message_read(message, "v", "b", &preparing);
        } else if (!strcmp(name, "PreparingForShutdown")) {
            r = sd_bus_message_read(message, "v", "b", &shutdown);
        } else if (!strcmp(name, "InhibitDelayMaxUSec")) {
            r = sd_bus_message_read(message, "v", "t", &usec);
        } else if (!strcmp(name, "BlockInhibited") || !strcmp(name, "BlockWeakInhibited")) {
            const char *text;
            r = sd_bus_message_read(message, "v", "s", &text);
            if (r > 0) {
                blocked |= blocks_sleep(text);
                have_blocks |= !strcmp(name, "BlockInhibited");
            }
        } else {
            r = sd_bus_message_skip(message, "v");
        }
        if (r <= 0 || sd_bus_message_exit_container(message) < 0) {
            return false;
        }
    }
    if (r < 0 || preparing < 0) {
        return false;
    }
    sleep->delay_ms = usec > 250000 ? (int)((usec > 600000000 ? 600000000 : usec) / 1000) - 250 : 1;
    sleep->state.shutdown = shutdown != 0;
    sleep->state.blocked = blocked || !have_blocks || !usec;
    sleep->state.dirty = false;
    sleep->known = true;
    preparation(sleep, preparing);
    if (preparing && sleep->recovery && sleep->probes < 3) {
        wl_event_source_timer_update(sleep->reconcile, 1000 << sleep->probes++);
    }
    return true;
}

static int manager_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->manager = sd_bus_slot_unref(sleep->manager);
    if (failed(message) || !manager_state(message, sleep)) {
        sleep->known = false;
        sleep->state.blocked = true;
        schedule_retry(sleep);
    } else if (!sleep->state.preparing && sleep->delay_fd < 0 && !sleep->delay) {
        if (sd_bus_call_method_async(sleep->bus, &sleep->delay, sleep->owner, ROOT, MANAGER, "Inhibit", inhibited,
                sleep, "ssss", "sleep", "Vela", "Lock the screen before suspending", "delay")
            < 0) {
            schedule_retry(sleep);
        }
    }
    publish(sleep->server);
    return 0;
}

static void refresh(struct vela_sleep *sleep)
{
    sleep->manager = sd_bus_slot_unref(sleep->manager);
    if (!sleep->owner
        || sd_bus_call_method_async(sleep->bus, &sleep->manager, sleep->owner, ROOT, PROPERTIES, "GetAll",
               manager_reply, sleep, "s", MANAGER)
            < 0) {
        sleep->known = false;
        sleep->state.blocked = true;
        schedule_retry(sleep);
    }
}

// Resolve the caller from its PID, never an inherited environment variable.
// Compare the session object with each seat's actual ActiveSession. An
// unanswered query (including a disappearing seat) leaves policy disarmed.
static int seat_reply(sd_bus_message *message, void *data, sd_bus_error *error);

static void next_seat(struct vela_sleep *sleep)
{
    const char *name, *path;
    int r = sd_bus_message_read(sleep->seats, "(so)", &name, &path);
    if (r > 0) {
        sleep->matching_seat = !strcmp(name, sleep->server->session->seat);
        if (sd_bus_call_method_async(sleep->bus, &sleep->session, sleep->owner, path, PROPERTIES, "Get", seat_reply,
                sleep, "ss", LOGIN ".Seat", "ActiveSession")
            < 0) {
            schedule_retry(sleep);
        }
        return;
    }
    sleep->seats = sd_bus_message_unref(sleep->seats);
    if (r < 0) {
        schedule_retry(sleep);
    } else {
        sleep->seat_active = sleep->own_seat;
    }
    publish(sleep->server);
}

static int seat_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->session = sd_bus_slot_unref(sleep->session);
    const char *name, *path;
    if (failed(message) || sd_bus_message_read(message, "v", "(so)", &name, &path) <= 0) {
        schedule_retry(sleep);
        return 0;
    }
    if (*name) {
        if (sleep->matching_seat && !strcmp(path, sleep->session_path)) {
            sleep->own_seat = true;
        } else {
            sleep->other_seat = true;
        }
    }
    next_seat(sleep);
    return 0;
}

static int seats_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->session = sd_bus_slot_unref(sleep->session);
    if (failed(message) || sd_bus_message_enter_container(message, 'a', "(so)") <= 0) {
        schedule_retry(sleep);
        return 0;
    }
    sleep->seats = sd_bus_message_ref(message);
    next_seat(sleep);
    return 0;
}

static int remote_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->session = sd_bus_slot_unref(sleep->session);
    int remote;
    if (failed(message) || sd_bus_message_read(message, "v", "b", &remote) <= 0
        || (!remote
            && sd_bus_call_method_async(
                   sleep->bus, &sleep->session, sleep->owner, ROOT, MANAGER, "ListSeats", seats_reply, sleep, "")
                < 0)) {
        schedule_retry(sleep);
    }
    return 0;
}

static int session_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->session = sd_bus_slot_unref(sleep->session);
    const char *path;
    if (failed(message) || sd_bus_message_read(message, "o", &path) <= 0) {
        schedule_retry(sleep);
        return 0;
    }
    free(sleep->session_path);
    sleep->session_path = vela_strdup(path);
    if (sd_bus_call_method_async(sleep->bus, &sleep->session, sleep->owner, path, PROPERTIES, "Get", remote_reply,
            sleep, "ss", LOGIN ".Session", "Remote")
        < 0) {
        schedule_retry(sleep);
    }
    return 0;
}

static void refresh_session(struct vela_sleep *sleep)
{
    sleep->session = sd_bus_slot_unref(sleep->session);
    sleep->seats = sd_bus_message_unref(sleep->seats);
    sleep->seat_active = sleep->own_seat = sleep->other_seat = false;
    if (sleep->owner && sleep->server->session->active
        && sd_bus_call_method_async(sleep->bus, &sleep->session, sleep->owner, ROOT, MANAGER, "GetSessionByPID",
               session_reply, sleep, "u", (uint32_t)getpid())
            < 0) {
        schedule_retry(sleep);
    }
}

// Ignore unrelated properties (including our own LockedHint and delay).
static bool relevant(const char *name)
{
    return !strcmp(name, "ActiveSession") || !strcmp(name, "Active") || !strcmp(name, "Remote")
        || !strcmp(name, "PreparingForSleep") || !strcmp(name, "PreparingForShutdown")
        || !strcmp(name, "BlockInhibited") || !strcmp(name, "BlockWeakInhibited")
        || !strcmp(name, "InhibitDelayMaxUSec");
}

static bool changed(sd_bus_message *message, const char *interface)
{
    const char *name;
    if (sd_bus_message_read(message, "s", &name) <= 0 || strcmp(name, interface)) {
        return false;
    }
    if (sd_bus_message_enter_container(message, 'a', "{sv}") <= 0) {
        return true;
    }
    while (sd_bus_message_enter_container(message, 'e', "sv") > 0) {
        if (sd_bus_message_read(message, "s", &name) <= 0 || relevant(name)) {
            return true;
        }
        if (sd_bus_message_skip(message, "v") <= 0 || sd_bus_message_exit_container(message) < 0) {
            return true;
        }
    }
    if (sd_bus_message_exit_container(message) < 0 || sd_bus_message_enter_container(message, 'a', "s") <= 0) {
        return true;
    }
    int r;
    while ((r = sd_bus_message_read(message, "s", &name)) > 0) {
        if (relevant(name)) return true;
    }
    return r < 0;
}

static int login_signal(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    if (!sleep->owner || !sd_bus_message_get_sender(message)
        || strcmp(sd_bus_message_get_sender(message), sleep->owner)) {
        return 0;
    }
    const char *path = sd_bus_message_get_path(message);
    bool properties = sd_bus_message_is_signal(message, PROPERTIES, "PropertiesChanged");
    int start;
    const char *removed, *id;
    if (!strcmp(path, ROOT) && sd_bus_message_is_signal(message, MANAGER, "PrepareForSleep")
        && sd_bus_message_read(message, "b", &start) > 0) {
        if (!start && !sleep->state.pending) {
            // We missed the start. Invalidate pre-sleep authentication
            // before a queued Wayland result has a chance to unlock.
            begin(sleep);
            sleep->state.preparing = true;
        }
        sleep->queued = false;
        preparation(sleep, start);
        refresh(sleep);
    } else if (!strcmp(path, ROOT) && sd_bus_message_is_signal(message, MANAGER, "PrepareForShutdown")
        && sd_bus_message_read(message, "b", &start) > 0) {
        sleep->state.shutdown = start;
    } else if (properties && !strcmp(path, ROOT) && changed(message, MANAGER)) {
        sleep->state.dirty = true;
        refresh(sleep);
    } else if (sd_bus_message_is_signal(message, MANAGER, "SeatNew")
        || sd_bus_message_is_signal(message, MANAGER, "SeatRemoved")
        || (sd_bus_message_is_signal(message, MANAGER, "SessionRemoved") && sleep->session_path
            && sd_bus_message_read(message, "so", &id, &removed) > 0 && !strcmp(removed, sleep->session_path))
        || (properties && strcmp(path, ROOT)
            && changed(message,
                sleep->session_path && !strcmp(path, sleep->session_path) ? LOGIN ".Session" : LOGIN ".Seat"))) {
        refresh_session(sleep);
    } else {
        return 0;
    }
    sleep->retries = 0;
    publish(sleep->server);
    return 0;
}

static void forget_owner(struct vela_sleep *sleep)
{
    sleep->owner_request = sd_bus_slot_unref(sleep->owner_request);
    sleep->manager = sd_bus_slot_unref(sleep->manager);
    sleep->suspend = sd_bus_slot_unref(sleep->suspend);
    sleep->session = sd_bus_slot_unref(sleep->session);
    sleep->seats = sd_bus_message_unref(sleep->seats);
    free(sleep->owner);
    sleep->owner = NULL;
    sleep->known = sleep->seat_active = sleep->queued = false;
    sleep->state.blocked = true;
    release_delay(sleep);
}

static void interruption(struct vela_sleep *sleep)
{
    forget_owner(sleep);
    if (sleep->observed && !sleep->lost && !sleep->restarting) {
        sleep->lost = true;
        if (sleep->state.pending) {
            reconcile(sleep);
        } else {
            // We cannot exclude an entire sleep cycle in the gap. Revoke
            // pre-gap authentication even if the desktop was already locked.
            vela_lock_sleep_barrier(sleep->server->lock, true, false);
            vela_lock_sleep_barrier(sleep->server->lock, false, false);
            sleep->gap_before = clock_gap(true);
            vela_sleep_lock_changed(sleep->server);
        }
    }
    publish(sleep->server);
}

static void set_owner(struct vela_sleep *sleep, const char *owner)
{
    if (sleep->lost && !sleep->state.pending && clock_gap(false) > sleep->gap_before) {
        // The user may have reauthenticated locally during a bus outage
        // which also hid a complete cycle from us.
        vela_lock_sleep_barrier(sleep->server->lock, false, false);
        vela_sleep_lock_changed(sleep->server);
    }
    sleep->owner = vela_strdup(owner);
    sleep->observed = true;
    sleep->lost = false;
    sleep->retries = 0;
    refresh(sleep);
    refresh_session(sleep);
}

static int owner_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->owner_request = sd_bus_slot_unref(sleep->owner_request);
    const char *owner;
    if (!failed(message) && sd_bus_message_read(message, "s", &owner) > 0) {
        set_owner(sleep, owner);
    } else {
        schedule_retry(sleep);
    }
    return 0;
}

static int name_changed(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    const char *name, *old, *owner;
    if (sd_bus_message_read(message, "sss", &name, &old, &owner) > 0 && !strcmp(name, LOGIN)) {
        if (sleep->owner) {
            interruption(sleep);
        }
        if (*owner && sleep->subscribed) {
            sleep->owner_request = sd_bus_slot_unref(sleep->owner_request);
            set_owner(sleep, owner);
        }
    }
    return 0;
}

static int subscribed(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    if (failed(message)) {
        schedule_retry(sleep);
    } else {
        sleep->subscribed = true;
        retry(sleep);
    }
    return 0;
}

static int retry(void *data)
{
    struct vela_sleep *sleep = data;
    if (!sleep->bus || !sleep->subscribed) {
        reconnect(sleep);
    } else if (!sleep->owner) {
        if (!sleep->owner_request
            && sd_bus_call_method_async(sleep->bus, &sleep->owner_request, DBUS, "/org/freedesktop/DBus", DBUS,
                   "GetNameOwner", owner_reply, sleep, "s", LOGIN)
                < 0) {
            schedule_retry(sleep);
        }
    } else {
        refresh(sleep);
        refresh_session(sleep);
        publish(sleep->server);
    }
    if (sleep->bus) {
        wl_event_source_timer_update(sleep->dispatch, 1);
    }
    return 0;
}

static void disconnect_bus(struct vela_sleep *sleep)
{
    if (sleep->io) {
        wl_event_source_remove(sleep->io);
        sleep->io = NULL;
    }
    sleep->subscribed = false;
    forget_owner(sleep);
    sleep->bus = sd_bus_close_unref(sleep->bus);
}

static int ready(int fd, uint32_t mask, void *data)
{
    return dispatch(data);
}

// At most sixteen messages per turn, with a timer only for outstanding
// bus work. No polling of idle sessions.
static int dispatch(void *data)
{
    struct vela_sleep *sleep = data;
    if (!sleep->bus) {
        return 0;
    }
    int r = 0;
    for (int i = 0; i < 16; ++i) {
        r = sd_bus_process(sleep->bus, NULL);
        if (r <= 0) {
            break;
        }
    }
    uint64_t timeout;
    int events = sd_bus_get_events(sleep->bus);
    uint32_t mask = (events & POLLIN ? WL_EVENT_READABLE : 0) | (events & POLLOUT ? WL_EVENT_WRITABLE : 0);
    if (r >= 0 && events >= 0 && sd_bus_get_timeout(sleep->bus, &timeout) >= 0
        && wl_event_source_fd_update(sleep->io, mask) >= 0) {
        uint64_t now = vela_now_ns() / 1000;
        uint64_t ms = r > 0 || timeout <= now ? 1 : timeout == UINT64_MAX ? 0 : (timeout - now) / 1000 + 1;
        if (wl_event_source_timer_update(sleep->dispatch, ms > INT_MAX ? INT_MAX : (int)ms) >= 0) {
            return 0;
        }
    }
    interruption(sleep);
    disconnect_bus(sleep);
    sleep->retries = 0;
    schedule_retry(sleep);
    return 0;
}

static void reconnect(struct vela_sleep *sleep)
{
    disconnect_bus(sleep);
    if (sd_bus_open_system(&sleep->bus) >= 0 && sd_bus_set_method_call_timeout(sleep->bus, 3000000) >= 0
        && sd_bus_add_match_async(sleep->bus, NULL,
               "type='signal',sender='" DBUS "',interface='" DBUS "',member='NameOwnerChanged',arg0='" LOGIN "'",
               name_changed, NULL, sleep)
            >= 0
        && sd_bus_add_match_async(
               sleep->bus, NULL, "type='signal',path_namespace='" ROOT "'", login_signal, subscribed, sleep)
            >= 0) {
        int fd = sd_bus_get_fd(sleep->bus);
        if (fd >= 0) {
            sleep->io = wl_event_loop_add_fd(sleep->server->loop, fd, WL_EVENT_READABLE, ready, sleep);
        }
        if (sleep->io && wl_event_source_timer_update(sleep->dispatch, 1) == 0) {
            return;
        }
    }
    disconnect_bus(sleep);
    schedule_retry(sleep);
}

#endif

static void active_changed(struct wl_listener *listener, void *data)
{
    struct vela_sleep *sleep = wl_container_of(listener, sleep, active);
    bool active = sleep->server->session->active;
    if (active == sleep->vt_active) {
        return;
    }
    sleep->vt_active = active;
    if (active) {
        restart_screen_timer(sleep->server);
    }
    if (active && sleep->server->locked) {
        struct vela_output *output;
        wl_list_for_each(output, &sleep->server->outputs, link)
        {
            vela_output_reactivate_locked(output);
        }
        // An inactive VT may have exhausted all initial modeset retries
        // without DRM ownership. DPMS cannot recover an empty layout.
        if (wl_list_empty(&sleep->server->output_layout->outputs) && !wl_list_empty(&sleep->server->outputs)) {
            vela_output_manager_hotplug(sleep->server);
        }
    }
#ifdef VELA_HAVE_LOGIND
    sleep->retries = 0;
    refresh_session(sleep);
    if (!sleep->bus) {
        reconnect(sleep);
    } else {
        if (sleep->owner) refresh(sleep);
        wl_event_source_timer_update(sleep->dispatch, 1);
    }
#endif
    vela_sleep_layout_changed(sleep->server);
}

#ifdef VELA_HAVE_LOGIND
static int suspend_reply(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct vela_sleep *sleep = data;
    sleep->suspend = sd_bus_slot_unref(sleep->suspend);
    if (!failed(message)) {
        // Some logind versions acknowledge the request before emitting
        // PrepareForSleep. Keep the barrier until the signal or watchdog.
        return 0;
    }
    sleep->queued = false;
    if (!sd_bus_message_is_method_error(message, SD_BUS_ERROR_NO_REPLY)
        && !sd_bus_message_is_method_error(message, SD_BUS_ERROR_DISCONNECTED)
        && !sd_bus_message_is_method_error(message, SD_BUS_ERROR_TIMEOUT)) {
        const sd_bus_error *refusal = sd_bus_message_get_error(message);
        if (refusal && refusal->message) {
            snprintf(sleep->state.reason, sizeof(sleep->state.reason), "%s", refusal->message);
        }
        wlr_log(WLR_ERROR, "Sleep: logind refused to suspend: %s", sleep->state.reason);
        finish(sleep, false);
    } else {
        // Reconcile rather than issuing another call after a lost reply.
        refresh(sleep);
    }
    publish(sleep->server);
    return 0;
}
#endif

bool vela_sleep_suspend(struct vela_server *server)
{
#ifdef VELA_HAVE_LOGIND
    struct vela_sleep *sleep = server->sleep;
    struct vela_sleep_status s = vela_sleep_status(server);
    if (!s.guard || !s.eligible || !s.covered || s.pending || s.shutdown || s.blocked || s.dirty) {
        return false;
    }
    begin(sleep);
    sleep->queued = true;
    if (wl_event_source_timer_update(sleep->dispatch, 1) < 0 || wl_event_source_timer_update(sleep->reconcile, 4000) < 0
        || sd_bus_call_method_async(
               sleep->bus, &sleep->suspend, sleep->owner, ROOT, MANAGER, "Suspend", suspend_reply, sleep, "b", 0)
            < 0) {
        finish(sleep, false);
        return false;
    }
    return true;
#else
    return false;
#endif
}

void vela_sleep_input(struct vela_server *server)
{
#ifdef VELA_HAVE_LOGIND
    struct vela_sleep *sleep = server->sleep;
    if (!sleep || !server->session || !server->session->active) {
        return;
    }
    if (sleep->recovery) {
        if (!sleep->known && clock_gap(false) > sleep->gap_before) {
            finish(sleep, true);
        } else if (sleep->known && !sleep->manager && sleep->probes >= 3) {
            sleep->probes = 0;
            reconcile(sleep);
        }
    }
    if (sleep->retries >= 3) {
        sleep->retries = 0;
        retry(sleep);
    }
#endif
}

void vela_sleep_restart(struct vela_server *server)
{
#ifdef VELA_HAVE_LOGIND
    struct vela_sleep *sleep = server->sleep;
    if (sleep->dispatch) {
        // The old compositor may have died before or during preparation.
        // Even a live owner isn't evidence of an idle system. Keep a
        // non-authenticating recovery screen until we have that evidence.
        sleep->restarting = true;
        vela_lock_sleep_barrier(server->lock, true, true);
    }
#endif
}

struct vela_sleep *vela_sleep_create(struct vela_server *server)
{
    struct vela_sleep *sleep = VELA_NEW(struct vela_sleep);
    sleep->server = server;
    sleep->state.blocked = true;
    wl_list_init(&sleep->active.link);
    if (server->session && !server->nested) {
        sleep->vt_active = server->session->active;
        vela_listen(&server->session->events.active, &sleep->active, active_changed);
#ifdef VELA_HAVE_LOGIND
        sleep->delay_fd = -1;
        sleep->delay_ms = 1;
        sleep->dispatch = VELA_MUST(wl_event_loop_add_timer(server->loop, dispatch, sleep));
        sleep->retry = VELA_MUST(wl_event_loop_add_timer(server->loop, retry, sleep));
        sleep->reconcile = VELA_MUST(wl_event_loop_add_timer(server->loop, reconcile, sleep));
        sleep->limit = VELA_MUST(wl_event_loop_add_timer(server->loop, deadline, sleep));
        reconnect(sleep);
#endif
    }
    return sleep;
}

void vela_sleep_destroy(struct vela_sleep *sleep)
{
    if (!sleep) {
        return;
    }
    vela_unlisten(&sleep->active);
#ifdef VELA_HAVE_LOGIND
    if (sleep->dispatch) {
        disconnect_bus(sleep);
        free(sleep->session_path);
        wl_event_source_remove(sleep->dispatch);
        wl_event_source_remove(sleep->retry);
        wl_event_source_remove(sleep->limit);
        wl_event_source_remove(sleep->reconcile);
    }
#endif
    free(sleep);
}
