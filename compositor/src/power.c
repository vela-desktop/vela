// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "power.h"
#include "alloc/alloc.h"
#include "brightness.h"
#include "buffer.h"
#include "command.h"
#include "lock.h"
#include "output.h"
#include "server.h"
#include "sleep.h"
#include "util.h"

#include <inttypes.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_output.h>

// Command and timer callbacks run on the Wayland thread. A permission is
// good for exactly one connection, instance, policy, deadline and lock.
enum phase { IDLE, DUE, COVERING, COMMITTED, FAILED };
struct vela_power {
    struct vela_server *server;
    struct wl_event_source *timer;
    struct vela_power_peer *control;
    struct vela_sleep_status sleep;
    int64_t origin;
    uint64_t instance, revision, generation, policy, retry;
    enum phase phase;
    unsigned jobs, portals, idle_holds, suspend_holds;
    int source, suspend_ms;
    bool handed, shell_blocked, held, retry_on_input, known_source;
    bool refused; // FAILED by the Suspend call of this deadline
};

static const char *boolean(bool value)
{
    return value ? "true" : "false";
}

void vela_power_json(struct vela_server *server, struct vela_buffer *line)
{
    struct vela_power *p = server->power;
    if (!p) {
        vela_buffer_append(line, "{}");
        return;
    }
    const struct vela_sleep_status s = p->sleep;
    struct vela_output *out;
    bool external = false;
    wl_list_for_each(out, &server->outputs, link)
    {
        external |= out->drm_connector && !out->internal_panel && out->wlr->enabled;
    }
    const char *phases[] = { "idle", "due", "covering", "committed", "failed" };
    vela_buffer_appendf(line,
        "{\"power\":1,\"instance\":\"%" PRIu64 "\",\"revision\":%" PRIu64 ",\"policy\":%" PRIu64 ",\"idle\":%" PRIu64
        ",\"layout\":%" PRIu64 ",\"lock\":%" PRIu64 ",\"transition\":%" PRIu64
        ",\"phase\":\"%s\",\"source\":%d,\"jobs\":%u,\"portal\":%s,\"portalIdle\":%u,\"portalSuspend\":%u,"
        "\"idleBlocked\":%s,\"screensaver\":%s,\"guard\":%s,\"eligible\":%s,\"blocked\":%s,\"covered\":%s,"
        "\"pending\":%s,\"preparing\":%s,\"shutdown\":%s,\"lid\":%s,\"external\":%s,\"failed\":%s,\"success\":%s,"
        "\"retry\":%" PRIu64 ",\"reason\":",
        p->instance, p->revision, p->policy, p->generation, s.layout, s.generation, s.transition, phases[p->phase],
        p->source, p->jobs, boolean(p->portals), p->idle_holds, p->suspend_holds, boolean(server->lock->was_inhibited),
        boolean(server->lock->screensaver_ready), boolean(s.guard), boolean(s.eligible), boolean(s.blocked),
        boolean(s.covered), boolean(s.pending), boolean(s.preparing), boolean(s.shutdown), boolean(server->lid_closed),
        boolean(external), boolean(s.failed), boolean(s.succeeded), p->retry);
    // An expired deadline has no reply. Never show an earlier refusal for it.
    vela_buffer_append_json(line, p->phase == FAILED && p->refused ? s.reason : "");
    vela_buffer_append(line, "}");
}

static void publish(struct vela_power *p)
{
    ++p->revision;
    vela_commands_notify(p->server, "power");
}

static bool blocked(const struct vela_power *p)
{
    const struct vela_sleep_status *s = &p->sleep;
    return !p->control || !p->handed || !p->portals || !p->server->lock->screensaver_ready || !s->eligible || !s->guard
        || s->blocked || s->pending || s->shutdown || s->preparing || p->shell_blocked || p->jobs || p->suspend_holds
        || p->server->lock->was_inhibited;
}

static void schedule(struct vela_power *p)
{
    if (!p->timer) return;
    int wait = 0;
    if (p->phase == DUE || p->phase == COVERING) {
        wait = 10000; // bounded authorization and presentation
    } else if (p->phase == IDLE && !p->held && !p->sleep.dirty && p->source && p->suspend_ms > 0) {
        const int64_t left = p->suspend_ms - (vela_now_ns() - p->origin) / VELA_NS_PER_MS;
        wait = left > 0 ? (int)left : 1;
    }
    wl_event_source_timer_update(p->timer, wait);
}

static void invalidate(struct vela_power *p, bool restart)
{
    ++p->generation;
    if (restart) p->origin = vela_now_ns();
    if (p->phase != COMMITTED) p->phase = IDLE;
    schedule(p);
}

static int deadline(void *data)
{
    struct vela_power *p = data;
    if (p->phase == DUE || p->phase == COVERING) {
        p->phase = FAILED;
        p->refused = false;
        publish(p);
    } else if (p->phase == IDLE && p->source && !blocked(p) && !p->sleep.dirty && p->suspend_ms > 0) {
        if (vela_now_ns() - p->origin >= p->suspend_ms * VELA_NS_PER_MS) {
            ++p->generation;
            p->phase = DUE;
            publish(p);
        }
        schedule(p);
    }
    return 0;
}

struct vela_power *vela_power_create(struct vela_server *server)
{
    struct vela_power *p = VELA_NEW(struct vela_power);
    p->server = server;
    p->instance = (uint64_t)vela_now_ns() ^ ((uint64_t)getpid() << 32);
    p->origin = vela_now_ns();
    p->held = true;
    if (server->session && !server->nested) {
        p->timer = wl_event_loop_add_timer(server->loop, deadline, p);
    }
    return p;
}

void vela_power_destroy(struct vela_power *p)
{
    if (!p) return;
    if (p->timer) wl_event_source_remove(p->timer);
    free(p);
}

bool vela_power_managed(struct vela_server *server)
{
    return server->power && server->power->control && server->power->policy;
}

void vela_power_activity(struct vela_server *server, bool physical)
{
    struct vela_power *p = server->power;
    if (!p || p->phase == COMMITTED || (!physical && p->phase == FAILED)) return;
    const bool retry = physical && p->retry_on_input;
    if (retry) {
        p->retry_on_input = false;
        ++p->retry;
    }
    const bool notify = p->phase != IDLE || retry;
    invalidate(p, true);
    if (notify) publish(p); // never stream ordinary input to the shell
}

void vela_power_sleep_changed(struct vela_server *server)
{
    struct vela_power *p = server->power;
    if (!p) return;
    const struct vela_sleep_status old = p->sleep;
    p->sleep = vela_sleep_status(server);
    const bool held = blocked(p);
    const bool guard_restored = !old.guard && p->sleep.guard;
    const bool recovered = (old.pending && !p->sleep.pending) || (!old.eligible && p->sleep.eligible) || guard_restored;
    if ((!old.pending && p->sleep.pending) || (old.eligible && !p->sleep.eligible)) {
        vela_brightness_cancel_keys(server);
    }
    if (p->sleep.pending) {
        p->phase = COMMITTED;
    } else if (p->phase == COMMITTED && (old.pending || p->sleep.failed || p->sleep.succeeded)) {
        p->phase = p->sleep.failed ? FAILED : IDLE;
        p->refused = p->sleep.failed;
    }
    // A pending refresh revokes authorization. Only a confirmed blocker
    // gives the user a new interval when it clears.
    if (held != p->held || old.dirty != p->sleep.dirty || old.layout != p->sleep.layout || recovered
        || (p->phase == COVERING && old.generation != p->sleep.generation && !server->locked)) {
        const bool restart = (p->held && !held) || recovered;
        p->held = held;
        // FAILED belongs to this deadline. A timeout before commitment
        // has no Suspend result, and the previous result can be stale.
        // An actual guard recovery, input or timer edit permits a retry.
        if (p->phase != FAILED || guard_restored) invalidate(p, restart);
    }
    publish(p);
}

// Exact decimal fields. Reject partial commands, overflow, signs and junk.
static bool fields(const char *text, uint64_t *values, unsigned count)
{
    for (unsigned i = 0; i < count; ++i) {
        if (*text < '0' || *text > '9') return false;
        uint64_t n = 0;
        do {
            const unsigned digit = *text++ - '0';
            if (n > (UINT64_MAX - digit) / 10) return false;
            n = n * 10 + digit;
        } while (*text >= '0' && *text <= '9');
        values[i] = n;
        if (i + 1 < count && *text++ != ' ') return false;
    }
    return !*text;
}

static void hold(unsigned *count, bool *current, bool next)
{
    if (*current == next) return;
    if (next)
        ++*count;
    else
        --*count;
    *current = next;
}

static void portal(struct vela_power *p, struct vela_power_peer *peer, bool active, unsigned flags)
{
    hold(&p->portals, &peer->portal, active);
    hold(&p->idle_holds, &peer->portal_idle, flags & 8);
    hold(&p->suspend_holds, &peer->portal_suspend, flags & 4);
    p->server->lock->portal_idle = p->idle_holds != 0;
    vela_lock_update_idle_inhibit(p->server->lock);
    vela_power_sleep_changed(p->server);
}

static bool policy(struct vela_power *p, const char *line)
{
    uint64_t v[8];
    if (!fields(line, v, 8) || v[0] <= p->policy || v[1] > 3 || v[2] > INT_MAX || v[3] > INT_MAX || v[4] > 1 || v[5] > 1
        || v[6] > 7 || v[7] > 1)
        return false;
    p->policy = v[0];
    p->source = (int)v[1];
    struct vela_lock *lock = p->server->lock;
    lock->screen_policy_received = true;
    // Bit 2 permits the single legacy screen control on a machine without
    // inventory. A known laptop between sources retains its last timeout.
    const bool legacy = (v[6] & 4) && (!p->known_source || (v[6] & 1));
    if (p->source) p->known_source = true;
    if ((p->source || legacy) && !getenv("VELA_SCREEN_OFF")) {
        vela_lock_screen_timeout(lock, (int)v[2], v[6] & 1);
    }
    if (!getenv("VELA_LOCK_ON_IDLE")) lock->lock_on_idle = v[7];
    p->suspend_ms = (int)v[3];
    p->handed = v[4];
    p->shell_blocked = v[5];
    if (p->phase != FAILED || v[6] & 2) invalidate(p, v[6] & 2);
    vela_power_sleep_changed(p->server);
    return true;
}

static void authorize(struct vela_power *p, const char *line, bool commit)
{
    uint64_t v[5];
    if (!fields(line, v, 5) || v[0] != p->instance || v[1] != p->policy || v[2] != p->generation
        || v[3] != p->sleep.layout || v[4] != p->sleep.generation || blocked(p) || p->sleep.dirty || !p->source)
        return;
    if (!commit && p->phase == DUE) {
        p->phase = COVERING;
        schedule(p);
        vela_lock_screen(p->server->lock);
        vela_sleep_cover(p->server);
        vela_power_sleep_changed(p->server);
    } else if (commit && p->phase == COVERING && p->server->locked && p->sleep.covered) {
        // No event-loop boundary between consuming this permission and enqueueing.
        p->phase = COMMITTED;
        ++p->generation;
        schedule(p);
        if (!vela_sleep_suspend(p->server) && !p->sleep.pending) {
            p->phase = FAILED;
            p->refused = false;
        }
        publish(p);
    }
}

const char *vela_power_command(struct vela_server *server, struct vela_power_peer *peer, bool shell, const char *line)
{
    struct vela_power *p = server->power;
    if (!p) return "error\n";
    if (!strcmp(line, "power-job 1") || !strcmp(line, "power-job 0")) {
        if (line[10] == '1' && (p->phase == COMMITTED || p->sleep.pending)) return "busy\n";
        hold(&p->jobs, &peer->job, line[10] == '1');
        vela_power_sleep_changed(server);
        return "ok\n";
    }
    if (!strncmp(line, "power-portal ", 13)) {
        uint64_t flags;
        if (!fields(line + 13, &flags, 1) || (flags & ~UINT64_C(12))) return "error\n";
        if (flags && p->sleep.pending) return "busy\n";
        portal(p, peer, true, (unsigned)flags);
        return "ok\n";
    }
    if (shell && !strcmp(line, "power-control 1")) {
        // A supervised shell may reconnect before the old socket's
        // hangup is dispatched. Revoke its rights in the same turn.
        if (p->control && p->control != peer) {
            p->control->control = false;
            p->handed = false;
            p->policy = 0;
            invalidate(p, true);
        }
        peer->control = true;
        p->control = peer;
        p->retry_on_input = false;
        vela_power_sleep_changed(server);
    } else if (shell && p->control == peer) {
        if (!strncmp(line, "power-disarm ", 13)) {
            uint64_t id;
            if (fields(line + 13, &id, 1) && id > p->policy) {
                // There may be no valid snapshot in a replacement shell.
                // Leave the local screen deadline and lock choice intact.
                p->policy = id;
                p->source = p->suspend_ms = 0;
                p->shell_blocked = true;
                if (p->phase != FAILED) invalidate(p, false);
                vela_power_sleep_changed(server);
            }
        } else if (!strncmp(line, "power-policy ", 13))
            policy(p, line + 13);
        else if (!strcmp(line, "power-retry"))
            p->retry_on_input = true;
        else if (!strncmp(line, "power-prepare ", 14))
            authorize(p, line + 14, false);
        else if (!strncmp(line, "power-authorize ", 16))
            authorize(p, line + 16, true);
    }
    return NULL; // control receives versioned snapshots on the same connection
}

void vela_power_disconnect(struct vela_server *server, struct vela_power_peer *peer)
{
    struct vela_power *p = server->power;
    if (!p) return;
    if (p->control == peer) {
        p->control = NULL;
        p->handed = false;
        p->policy = 0;
        invalidate(p, true);
    }
    if (peer->job) --p->jobs;
    if (peer->portal)
        portal(p, peer, false, 0);
    else if (peer->control || peer->job)
        vela_power_sleep_changed(server);
}
