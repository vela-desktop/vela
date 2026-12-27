// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Production decision paths and wire format with a deterministic clock.
// No system bus, output, PAM or actual suspension is involved.
#include "../src/power.c"

#undef NDEBUG
#include <assert.h>
#include <stdio.h>

static struct vela_sleep_status status;
static int64_t now;
static int calls;
static struct vela_server server;
static struct vela_lock lock;
static struct vela_power_peer shell, backend, files;

int64_t __wrap_vela_now_ns(void)
{
    return now;
}

struct vela_sleep_status __wrap_vela_sleep_status(struct vela_server *s)
{
    assert(s == &server);
    return status;
}

void __wrap_vela_lock_screen(struct vela_lock *l)
{
    assert(l == &lock);
    server.locked = true;
    ++status.generation;
}

void __wrap_vela_sleep_cover(struct vela_server *s)
{
    status.covered = false;
    vela_power_sleep_changed(s);
}

bool __wrap_vela_sleep_suspend(struct vela_server *s)
{
    assert(server.locked && status.covered && status.guard && status.eligible);
    calls++;
    status.pending = true;
    ++status.transition;
    vela_power_sleep_changed(s);
    return true;
}

static void control(const char *line)
{
    assert(!vela_power_command(&server, &shell, true, line));
}

static void send_ticket(const char *verb, char *line)
{
    struct vela_power *p = server.power;
    snprintf(line, 240, "power-%s %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64 " %" PRIu64, verb, p->instance,
        p->policy, p->generation, status.layout, status.generation);
    control(line);
}

static void request(struct vela_power_peer *peer, const char *line, const char *answer)
{
    assert(!strcmp(vela_power_command(&server, peer, false, line), answer));
}

static void due(void)
{
    now += 900 * VELA_NS_PER_SEC;
    deadline(server.power);
    assert(server.power->phase == DUE);
}

int main(void)
{
    unsetenv("VELA_SCREEN_OFF");
    unsetenv("VELA_LOCK_ON_IDLE");
    now = VELA_NS_PER_SEC;
    server.loop = wl_event_loop_create();
    wl_list_init(&server.outputs);
    server.lock = &lock;
    lock.server = &server;
    lock.screensaver_ready = true;
    server.power = vela_power_create(&server);
    struct vela_power *p = server.power;
    status.guard = status.eligible = true;
    // An ordinary socket never gets the shell's control rights.
    vela_power_command(&server, &files, false, "power-control 1");
    assert(!p->control);
    control("power-control 1");
    control("power-policy 1 1 300000 900000 1 0 0 1");
    assert(p->held);
    request(&backend, "power-portal 0", "ok\n");
    assert(!p->held);
    control("power-policy 1 2 0 0 1 0 0 1");
    control("power-policy 2 1 9999999999999999999999999 1 1 0 0 1");
    control("power-policy 2 1 0 0 1 0 0 1 suffix");
    assert(p->source == 1 && p->policy == 1);
    // Source changes carry the elapsed time. Unrelated edits do not restart.
    const int64_t origin = p->origin;
    now += 450 * VELA_NS_PER_SEC;
    status.dirty = true;
    vela_power_sleep_changed(&server);
    status.dirty = false;
    vela_power_sleep_changed(&server);
    assert(p->origin == origin);
    control("power-policy 2 0 0 0 1 0 0 1");
    now += 450 * VELA_NS_PER_SEC;
    deadline(p);
    assert(p->phase == IDLE && p->origin == origin);
    control("power-policy 3 2 600000 900000 1 0 0 1");
    deadline(p);
    assert(p->phase == DUE);
    char stale[240];
    send_ticket("prepare", stale);
    assert(p->phase == COVERING);
    status.covered = true;
    vela_power_sleep_changed(&server);
    vela_power_activity(&server, true);
    control(stale);
    assert(calls == 0 && p->phase == IDLE && server.locked);

    // Neither an unrelated logind refresh nor a layout change retries
    // an expired authorization. No Suspend call has failed in this case.
    for (int covering = 0; covering < 2; ++covering) {
        due();
        if (covering) send_ticket("prepare", stale);
        now += 10 * VELA_NS_PER_SEC;
        deadline(p);
        assert(p->phase == FAILED && !status.failed);
        status.dirty = true;
        vela_power_sleep_changed(&server);
        status.dirty = false;
        ++status.layout;
        vela_power_sleep_changed(&server);
        deadline(p);
        assert(p->phase == FAILED && !calls);
        if (covering) {
            // Guard recovery can happen behind another blocker. The last
            // release must still start a full new interval.
            status.blocked = true;
            status.guard = false;
            vela_power_sleep_changed(&server);
            status.guard = true;
            vela_power_sleep_changed(&server);
            assert(p->held);
            now += VELA_NS_PER_SEC;
            status.blocked = false;
            vela_power_sleep_changed(&server);
        } else {
            vela_power_activity(&server, true);
        }
        assert(p->phase == IDLE && p->origin == now);
    }

    due();
    send_ticket("prepare", stale);
    status.covered = true;
    vela_power_sleep_changed(&server);
    // A logind lock, such as a file transfer's: the screen still turns off,
    // and its end starts a full new interval.
    status.blocked = true;
    vela_power_sleep_changed(&server);
    assert(p->phase == IDLE && p->held && !lock.was_inhibited);
    lock.screens_off = true;
    now += 5 * VELA_NS_PER_SEC;
    status.blocked = false;
    vela_power_sleep_changed(&server);
    assert(p->origin == now && !p->held && lock.screens_off);
    server.locked = false;
    request(&backend, "power-portal 12", "ok\n");
    assert(p->held && lock.was_inhibited);
    server.locked = true;
    vela_lock_update_idle_inhibit(&lock);
    assert(!lock.was_inhibited && p->held);
    request(&backend, "power-portal 8", "ok\n");
    assert(!p->held);
    request(&backend, "power-portal 9", "error\n");
    // A holder that goes away takes only its own requests with it.
    request(&files, "power-portal 4", "ok\n");
    request(&files, "power-portal 4", "ok\n");
    request(&backend, "power-portal 4", "ok\n");
    vela_power_disconnect(&server, &files);
    files = (struct vela_power_peer) { 0 };
    assert(p->held);
    request(&backend, "power-portal 0", "ok\n");
    due();
    send_ticket("prepare", stale);
    send_ticket("authorize", stale); // no coverage
    assert(calls == 0);
    ++status.layout;
    status.covered = true;
    vela_power_sleep_changed(&server);
    control(stale);
    assert(calls == 0);
    deadline(p);
    send_ticket("prepare", stale);
    status.covered = true;
    vela_power_sleep_changed(&server);
    send_ticket("authorize", stale);
    control(stale);
    vela_power_activity(&server, true);
    request(&backend, "power-portal 4", "busy\n");
    assert(calls == 1 && p->phase == COMMITTED);
    status.pending = false;
    status.succeeded = true;
    vela_power_sleep_changed(&server);
    assert(p->phase == IDLE && !p->held);
    control("power-retry");
    vela_power_activity(&server, false);
    assert(!p->retry);
    vela_power_activity(&server, true);
    vela_power_activity(&server, true);
    assert(p->retry == 1);
    // logind's words belong to its refusal, not to a later deadline that
    // expires without asking it.
    status.pending = true;
    vela_power_sleep_changed(&server);
    status.pending = status.succeeded = false;
    status.failed = true;
    snprintf(status.reason, sizeof(status.reason), "Refused");
    vela_power_sleep_changed(&server);
    assert(p->phase == FAILED);
    struct vela_buffer json = { 0 };
    vela_power_json(&server, &json);
    assert(strstr(json.data, "\"reason\":\"Refused\""));
    vela_buffer_finish(&json);
    vela_power_activity(&server, true);
    due();
    now += 10 * VELA_NS_PER_SEC;
    deadline(p);
    assert(p->phase == FAILED && status.failed);
    json = (struct vela_buffer) { 0 };
    vela_power_json(&server, &json);
    assert(strstr(json.data, "\"reason\":\"\""));
    vela_buffer_finish(&json);
    status.failed = false;
    vela_power_activity(&server, true);
    due();
    struct vela_power_peer replacement = { 0 };
    vela_power_command(&server, &replacement, true, "power-control 1");
    control("power-policy 4 2 600000 900000 1 0 0 1");
    assert(!p->policy && p->control == &replacement && p->held);
    vela_power_disconnect(&server, &shell);
    assert(p->control == &replacement);
    vela_power_disconnect(&server, &replacement);
    assert(p->held && !p->policy && p->phase == IDLE);
    control(stale);
    assert(calls == 1);
    // Simulate the shell restarting while one config file is unreadable.
    lock.idle_timer = wl_event_loop_add_timer(server.loop, deadline, p);
    assert(lock.idle_timer);
    control("power-control 1");
    control("power-policy 1 1 60000 900000 1 0 0 0");
    assert(!p->held && lock.screen_off_ms == 60000 && !lock.lock_on_idle);
    vela_power_disconnect(&server, &shell);
    vela_lock_load_settings(&lock);
    assert(lock.screen_off_ms == 60000 && !lock.lock_on_idle);
    control("power-control 1");
    control("power-disarm 1");
    assert(p->policy == 1 && !p->source && p->held && !p->suspend_ms);
    assert(lock.screen_off_ms == 60000 && !lock.lock_on_idle);
    control("power-policy 2 1 300000 900000 1 0 0 1");
    control("power-disarm 1");
    assert(!p->held && lock.screen_off_ms == 300000 && lock.lock_on_idle);
    wl_event_source_remove(lock.idle_timer);
    vela_power_destroy(p);
    wl_event_loop_destroy(server.loop);
    return 0;
}
