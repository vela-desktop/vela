// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Drive the real sd-bus and Wayland dispatch on a disposable private bus.
// Stub the two scene operations, never the guard or its logind transport.
#include <stdio.h>

#include "../src/sleep.c"

#define OUR_SESSION ROOT "/session/one"
#define OTHER_SESSION ROOT "/session/two"
#define SEAT ROOT "/seat/seat0"
#define SECOND ROOT "/seat/seat1"

static sd_bus *service;
static int calls, inhibitors, revoked, reactivated, screen_rearms, hotplugs;
static bool hold_snapshot;
static sd_bus_message *snapshot;
static bool preparing, remote, second_active, refuse, lose_reply;
static const char *blocks = "";

static void check(bool ok, const char *expr, int line)
{
    if (!ok) {
        fprintf(stderr, "%s:%d: %s\n", __FILE__, line, expr);
        exit(1);
    }
}

#define CHECK(expr) check((expr), #expr, __LINE__)

void vela_power_sleep_changed(struct vela_server *server)
{
}

void vela_lock_screen_timeout(struct vela_lock *lock, int ms, bool restart)
{
    CHECK(restart && !lock->locking && ms == lock->screen_off_ms);
    ++screen_rearms;
}

void vela_output_frame_damage_whole(struct vela_output_frame *frame)
{
}

void vela_output_reactivate_locked(struct vela_output *output)
{
    CHECK(output->server->locked);
    ++reactivated;
}

void vela_output_manager_hotplug(struct vela_server *server)
{
    CHECK(server->locked && server->session->active);
    ++hotplugs;
}

void vela_lock_sleep_barrier(struct vela_lock *lock, bool active, bool message)
{
    ++revoked;
    lock->server->locked = true;
    lock->sleep_barrier = active;
    lock->recovery_message = message;
    lock->hidden = true;
}

static int respond(sd_bus_message *m, void *data, sd_bus_error *error)
{
    if (sd_bus_message_is_method_call(m, MANAGER, "GetSessionByPID")) {
        uint32_t pid;
        CHECK(sd_bus_message_read(m, "u", &pid) > 0 && pid == (uint32_t)getpid());
        return sd_bus_reply_method_return(m, "o", OUR_SESSION);
    }
    if (sd_bus_message_is_method_call(m, MANAGER, "ListSeats")) {
        return sd_bus_reply_method_return(m, "a(so)", 2, "seat0", SEAT, "seat1", SECOND);
    }
    if (sd_bus_message_is_method_call(m, PROPERTIES, "Get")) {
        const char *interface, *name;
        CHECK(sd_bus_message_read(m, "ss", &interface, &name) > 0);
        if (!strcmp(name, "Remote")) {
            CHECK(!strcmp(sd_bus_message_get_path(m), OUR_SESSION));
            return sd_bus_reply_method_return(m, "v", "b", remote);
        }
        CHECK(!strcmp(name, "ActiveSession"));
        if (!strcmp(sd_bus_message_get_path(m), SEAT)) {
            return sd_bus_reply_method_return(m, "v", "(so)", "one", OUR_SESSION);
        }
        return sd_bus_reply_method_return(
            m, "v", "(so)", second_active ? "two" : "", second_active ? OTHER_SESSION : "/");
    }
    if (sd_bus_message_is_method_call(m, PROPERTIES, "GetAll")) {
        if (hold_snapshot) {
            CHECK(!snapshot);
            snapshot = sd_bus_message_ref(m);
            return 1;
        }
        return sd_bus_reply_method_return(m, "a{sv}", 5, "PreparingForSleep", "b", preparing, "PreparingForShutdown",
            "b", 0, "InhibitDelayMaxUSec", "t", UINT64_C(1000000), "BlockInhibited", "s", "", "BlockWeakInhibited", "s",
            blocks);
    }
    if (sd_bus_message_is_method_call(m, MANAGER, "Inhibit")) {
        const char *what, *who, *why, *mode;
        CHECK(sd_bus_message_read(m, "ssss", &what, &who, &why, &mode) > 0);
        CHECK(!strcmp(what, "sleep") && !strcmp(mode, "delay"));
        int pair[2];
        CHECK(pipe2(pair, O_CLOEXEC) == 0);
        ++inhibitors;
        int r = sd_bus_reply_method_return(m, "h", pair[1]);
        close(pair[1]);
        close(pair[0]);
        return r;
    }
    if (sd_bus_message_is_method_call(m, MANAGER, "Suspend")) {
        int interactive;
        CHECK(sd_bus_message_read(m, "b", &interactive) > 0 && !interactive);
        ++calls;
        if (lose_reply) {
            return 1;
        }
        if (refuse) {
            return sd_bus_reply_method_errorf(m, SD_BUS_ERROR_ACCESS_DENIED, "Refused");
        }
        return sd_bus_reply_method_return(m, "");
    }
    return 0;
}

static void answer_snapshot(void)
{
    hold_snapshot = false;
    CHECK(respond(snapshot, NULL, NULL) > 0);
    snapshot = sd_bus_message_unref(snapshot);
}

static void pump(struct vela_server *server)
{
    CHECK(wl_event_loop_dispatch(server->loop, 2) >= 0);
    int r;
    do {
        r = sd_bus_process(service, NULL);
    } while (r > 0);
    CHECK(r == 0);
}

#define WAIT(condition)                                                                                                \
    do {                                                                                                               \
        int spins = 0;                                                                                                 \
        while (!(condition)) {                                                                                         \
            CHECK(++spins < 1000 && #condition);                                                                       \
            pump(&server);                                                                                             \
        }                                                                                                              \
    } while (0)

static void prepare(bool value)
{
    preparing = value;
    CHECK(sd_bus_emit_signal(service, ROOT, MANAGER, "PrepareForSleep", "b", value) >= 0);
}

static void seat_change(void)
{
    CHECK(sd_bus_emit_signal(
              service, SEAT, PROPERTIES, "PropertiesChanged", "sa{sv}as", LOGIN ".Seat", 0, 1, "ActiveSession")
        >= 0);
}

int main(int argc, char **argv)
{
    CHECK(argc == 2 && *argv[1]);
    CHECK(setenv("DBUS_SYSTEM_BUS_ADDRESS", argv[1], 1) == 0);
    CHECK(sd_bus_open_system(&service) >= 0);
    CHECK(sd_bus_request_name(service, LOGIN, 0) >= 0);
    CHECK(sd_bus_add_fallback(service, NULL, ROOT, respond, NULL) >= 0);
    struct wlr_session seat = { .active = true, .seat = "seat0" };
    struct wlr_output_layout layout = { 0 };
    wl_list_init(&layout.outputs);
    wl_signal_init(&seat.events.active);
    struct vela_server server = { .loop = wl_event_loop_create(), .output_layout = &layout };
    struct vela_lock lock = { .server = &server };
    server.lock = &lock;
    wl_list_init(&server.outputs);
    CHECK(server.loop);
    server.sleep = vela_sleep_create(&server);
    CHECK(!server.sleep->bus && !vela_sleep_suspend(&server));
    vela_sleep_destroy(server.sleep);
    server.session = &seat;
    server.nested = true;
    server.sleep = vela_sleep_create(&server);
    CHECK(!server.sleep->bus && !vela_sleep_suspend(&server));
    vela_sleep_destroy(server.sleep);
    server.nested = false;
    server.sleep = vela_sleep_create(&server);
    struct vela_sleep *sleep = server.sleep;
#define STATUS vela_sleep_status(&server)
    WAIT(STATUS.guard && STATUS.eligible);
    CHECK(!STATUS.blocked && inhibitors == 1 && (fcntl(sleep->delay_fd, F_GETFD) & FD_CLOEXEC));
    CHECK(!STATUS.covered && !vela_sleep_suspend(&server));

    second_active = true;
    seat_change();
    WAIT(sleep->other_seat);
    CHECK(!STATUS.eligible);
    second_active = false;
    seat_change();
    WAIT(STATUS.eligible);
    remote = true;
    seat_change();
    WAIT(!STATUS.eligible && !sleep->session);
    remote = false;
    seat_change();
    WAIT(STATUS.eligible);
    blocks = "idle:sleep";
    CHECK(sd_bus_emit_signal(service, ROOT, PROPERTIES, "PropertiesChanged", "sa{sv}as", MANAGER, 1,
              "BlockWeakInhibited", "s", blocks, 0)
        >= 0);
    WAIT(STATUS.blocked && !sleep->manager);
    blocks = "shutdown";
    CHECK(sd_bus_emit_signal(service, ROOT, PROPERTIES, "PropertiesChanged", "sa{sv}as", MANAGER, 1,
              "BlockWeakInhibited", "s", blocks, 0)
        >= 0);
    WAIT(!STATUS.blocked);
    wl_signal_emit_mutable(&seat.events.active, NULL);
    CHECK(!screen_rearms); // seat queries and repeated active edges do not restart the screen timer

    struct wlr_output drm = { .enabled = true, .commit_seq = 7 };
    struct vela_output output = { .server = &server, .wlr = &drm, .drm_connector = true };
    wl_list_insert(&server.outputs, &output.link);
    prepare(true);
    WAIT(STATUS.preparing);
    CHECK(STATUS.pending && lock.sleep_barrier && server.locked);
    CHECK(!STATUS.covered && STATUS.guard);
    vela_sleep_rendered(&output);
    vela_sleep_presented(&output, 6, true);
    CHECK(!STATUS.covered && STATUS.guard);
    vela_sleep_presented(&output, 7, false);
    vela_sleep_presented(&output, 7, true);
    CHECK(!STATUS.covered && STATUS.guard);
    drm.commit_seq = 8;
    vela_sleep_rendered(&output);
    vela_sleep_layout_changed(&server);
    vela_sleep_presented(&output, 8, true);
    CHECK(!STATUS.covered && STATUS.guard);
    drm.commit_seq = 9;
    vela_sleep_rendered(&output);
    vela_sleep_lock_changed(&server);
    vela_sleep_presented(&output, 9, true);
    CHECK(!STATUS.covered && STATUS.guard);
    drm.commit_seq = 10;
    vela_sleep_rendered(&output);
    vela_sleep_presented(&output, 10, true);
    CHECK(STATUS.covered && !STATUS.guard && lock.sleep_barrier);
    uint64_t id = STATUS.transition;
    prepare(true);
    prepare(false);
    WAIT(!STATUS.pending && STATUS.guard && STATUS.eligible);
    CHECK(screen_rearms == 1);
    CHECK(STATUS.transition == id && STATUS.succeeded && !lock.sleep_barrier && server.locked);
    CHECK(inhibitors == 2 && !STATUS.covered && !vela_sleep_suspend(&server));

    // An output that is actually off needs no wake-up.
    drm.enabled = false;
    vela_sleep_layout_changed(&server);
    CHECK(STATUS.covered);
    hold_snapshot = true;
    CHECK(sd_bus_emit_signal(
              service, ROOT, PROPERTIES, "PropertiesChanged", "sa{sv}as", MANAGER, 0, 1, "BlockWeakInhibited")
        >= 0);
    WAIT(snapshot);
    CHECK(STATUS.dirty && !STATUS.blocked && !vela_sleep_suspend(&server));
    answer_snapshot();
    WAIT(!STATUS.dirty);
    CHECK(!STATUS.blocked && screen_rearms == 1);
    refuse = true;
    CHECK(vela_sleep_suspend(&server));
    CHECK(STATUS.pending && !vela_sleep_suspend(&server));
    WAIT(STATUS.failed && !STATUS.pending);
    CHECK(!strcmp(STATUS.reason, "Refused"));
    CHECK(screen_rearms == 1);
    CHECK(STATUS.guard && !lock.sleep_barrier && calls == 1 && STATUS.transition == id + 1);
    refuse = false;

    // Corresponding signal and late method reply are one transition.
    lose_reply = true;
    CHECK(vela_sleep_suspend(&server));
    WAIT(calls == 2);
    prepare(true);
    WAIT(STATUS.preparing && !STATUS.guard);
    CHECK(lock.sleep_barrier && STATUS.transition == id + 2);
    prepare(false);
    WAIT(STATUS.guard && !STATUS.pending && STATUS.eligible);
    CHECK(STATUS.succeeded && calls == 2 && STATUS.transition == id + 2);

    // A positive method reply without the signal is inconclusive. The
    // watchdog reads the property; it never sends a second request.
    lose_reply = false;
    CHECK(vela_sleep_suspend(&server));
    WAIT(calls == 3 && !sleep->suspend);
    CHECK(STATUS.pending && lock.sleep_barrier);
    reconcile(sleep);
    WAIT(!STATUS.pending && STATUS.eligible && STATUS.guard);
    CHECK(STATUS.failed && calls == 3 && !lock.sleep_barrier && !STATUS.reason[0]);

    // A resume with no corresponding start still invalidates old results.
    uint64_t missed = STATUS.transition;
    prepare(false);
    WAIT(STATUS.transition > missed && !STATUS.pending && STATUS.eligible && STATUS.guard);
    CHECK(STATUS.succeeded && server.locked);

    // Loss of the owner while preparing keeps the barrier. A timer or
    // input alone cannot manufacture evidence of a sleep cycle.
    drm.enabled = true;
    prepare(true);
    WAIT(STATUS.preparing);
    deadline(sleep);
    CHECK(lock.sleep_barrier && !STATUS.guard);
    CHECK(sd_bus_release_name(service, LOGIN) >= 0);
    WAIT(sleep->owner == NULL);
    CHECK(!STATUS.eligible && lock.sleep_barrier && lock.recovery_message);
    sleep->gap_before = INT64_MAX;
    vela_sleep_input(&server);
    CHECK(lock.sleep_barrier);
    preparing = false;
    CHECK(sd_bus_request_name(service, LOGIN, 0) >= 0);
    WAIT(STATUS.guard && !STATUS.pending && STATUS.eligible);
    CHECK(!lock.sleep_barrier && server.locked);

    // Owner loss outside a transition rotates the trusted locker too.
    int before = revoked;
    CHECK(sd_bus_release_name(service, LOGIN) >= 0);
    WAIT(!STATUS.guard);
    CHECK(revoked > before && !lock.sleep_barrier);
    CHECK(sd_bus_request_name(service, LOGIN, 0) >= 0);
    WAIT(STATUS.guard && STATUS.eligible);
    seat.active = false;
    wl_signal_emit_mutable(&seat.events.active, NULL);
    CHECK(!STATUS.eligible);
    prepare(true);
    WAIT(STATUS.preparing && !STATUS.guard);
    CHECK(lock.sleep_barrier);
    prepare(false);
    WAIT(STATUS.guard && !STATUS.pending);
    CHECK(!STATUS.eligible && !STATUS.covered && server.locked);
    CHECK(calls == 3);

    // A known interruption without a live owner needs both independent
    // clock evidence and fresh input on an active physical session.
    prepare(true);
    WAIT(STATUS.preparing);
    CHECK(sd_bus_release_name(service, LOGIN) >= 0);
    WAIT(sleep->owner == NULL);
    sleep->gap_before = INT64_MIN;
    vela_sleep_input(&server);
    CHECK(lock.sleep_barrier);
    int before_activation = screen_rearms;
    lock.locking = true;
    seat.active = true;
    wl_signal_emit_mutable(&seat.events.active, NULL);
    wl_signal_emit_mutable(&seat.events.active, NULL);
    CHECK(screen_rearms == before_activation + 1);
    CHECK(lock.sleep_barrier && reactivated == 1 && hotplugs == 1);
    vela_sleep_input(&server);
    CHECK(!lock.sleep_barrier && server.locked && !STATUS.guard && !STATUS.eligible);
    vela_sleep_destroy(sleep);

    // A restart gap cannot accept authentication with no service, a
    // pending snapshot or a positive PreparingForSleep snapshot.
    server.sleep = sleep = vela_sleep_create(&server);
    vela_sleep_restart(&server);
    CHECK(lock.sleep_barrier && lock.recovery_message);
    WAIT(sleep->retries > 0);
    vela_sleep_input(&server);
    CHECK(!STATUS.guard && lock.sleep_barrier && lock.recovery_message);
    hold_snapshot = true;
    CHECK(sd_bus_request_name(service, LOGIN, 0) >= 0);
    WAIT(snapshot);
    CHECK(lock.sleep_barrier && lock.recovery_message && !STATUS.pending);
    preparing = true;
    answer_snapshot();
    WAIT(STATUS.preparing);
    CHECK(lock.sleep_barrier && STATUS.pending);
    prepare(false);
    WAIT(STATUS.guard && !STATUS.pending);
    CHECK(server.locked && !lock.sleep_barrier && !lock.recovery_message);
    vela_sleep_destroy(sleep);

    // An idle answer from a previous owner cannot resolve a startup gap.
    hold_snapshot = true;
    server.sleep = sleep = vela_sleep_create(&server);
    vela_sleep_restart(&server);
    WAIT(snapshot);
    CHECK(sd_bus_release_name(service, LOGIN) >= 0);
    WAIT(!sleep->owner);
    answer_snapshot();
    hold_snapshot = true;
    CHECK(sd_bus_request_name(service, LOGIN, 0) >= 0);
    WAIT(snapshot);
    CHECK(lock.sleep_barrier && lock.recovery_message);
    answer_snapshot();
    WAIT(STATUS.guard && STATUS.eligible);
    CHECK(!lock.sleep_barrier && !lock.recovery_message && server.locked);
    vela_sleep_destroy(sleep);
    wl_event_loop_destroy(server.loop);
    sd_bus_close_unref(service);
    return 0;
}
