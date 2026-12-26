// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "supervisor_monitor.h"

#include <stdio.h>
#include <string.h>

static const int64_t steady_intervals_ns[] = {
    VELA_MONITOR_FAST_NS,
    INT64_C(5) * VELA_MONITOR_NS_PER_SEC,
    INT64_C(10) * VELA_MONITOR_NS_PER_SEC,
    VELA_MONITOR_STEADY_MAX_NS,
};
#define STEADY_INTERVAL_COUNT (sizeof(steady_intervals_ns) / sizeof(steady_intervals_ns[0]))

static unsigned diff_u(unsigned a, unsigned b)
{
    return a >= b ? a - b : b - a;
}

static unsigned long long diff_ull(unsigned long long a, unsigned long long b)
{
    return a >= b ? a - b : b - a;
}

static bool under_fd_pressure(const struct vela_process_resources *resources)
{
    return resources->nofile > 0 && (unsigned long long)resources->fds >= resources->nofile / 2;
}

bool vela_process_state_stalled(char state)
{
    return state == 'T' || state == 't' || state == 'D';
}

void vela_supervisor_monitor_init(struct vela_supervisor_monitor *monitor, int64_t started_ns)
{
    memset(monitor, 0, sizeof(*monitor));
    monitor->started_ns = started_ns;
    monitor->next_interval_ns = VELA_MONITOR_FAST_NS;
}

static bool has_significant_drift(
    const struct vela_process_resources *now, const struct vela_process_resources *baseline, bool pressure)
{
    const unsigned fd_threshold = pressure ? VELA_MONITOR_DELTA_FDS_PRESSURE : VELA_MONITOR_DELTA_FDS;
    const unsigned sync_threshold = pressure ? VELA_MONITOR_DELTA_SYNC_FILE_PRESSURE : VELA_MONITOR_DELTA_SYNC_FILE;

    return now->nofile != baseline->nofile || diff_u(now->fds, baseline->fds) >= fd_threshold
        || diff_u(now->sync_file, baseline->sync_file) >= sync_threshold
        || diff_u(now->dmabuf, baseline->dmabuf) >= VELA_MONITOR_DELTA_DMABUF
        || diff_u(now->eventfd, baseline->eventfd) >= VELA_MONITOR_DELTA_EVENTFD
        || diff_u(now->sockets, baseline->sockets) >= VELA_MONITOR_DELTA_SOCKETS
        || diff_ull(now->rss_kib, baseline->rss_kib) >= VELA_MONITOR_DELTA_RSS_KIB;
}

bool vela_supervisor_monitor_record(struct vela_supervisor_monitor *monitor, int64_t now_ns,
    const struct vela_process_resources *resources, struct vela_resource_sample *out)
{
    int64_t elapsed_ns = now_ns > monitor->started_ns ? now_ns - monitor->started_ns : 0;
    bool pressure = under_fd_pressure(resources);
    bool stalled = vela_process_state_stalled(resources->state);
    bool emit = false;
    bool drift = false;
    bool keep_fast = elapsed_ns < VELA_MONITOR_WARMUP_NS || pressure;

    if (!monitor->has_emitted) {
        emit = true;
    } else {
        bool was_pressure = under_fd_pressure(&monitor->last_emitted);
        drift = has_significant_drift(resources, &monitor->last_emitted, pressure);
        if (pressure != was_pressure || drift) {
            emit = true;
            keep_fast = true;
        }
        if (now_ns > monitor->last_emit_ns && (now_ns - monitor->last_emit_ns) >= VELA_MONITOR_HEARTBEAT_NS) {
            emit = true;
        }
    }

    if (stalled) {
        if (!monitor->was_stalled) {
            monitor->stalled_emits = 0;
        }
        if (monitor->stalled_emits < VELA_MONITOR_STALLED_FAST_EMITS) {
            emit = true;
            ++monitor->stalled_emits;
            if (monitor->stalled_emits < VELA_MONITOR_STALLED_FAST_EMITS) {
                keep_fast = true;
            }
        }
    } else if (monitor->was_stalled) {
        monitor->stalled_emits = 0;
        emit = true;
        keep_fast = true;
    }
    monitor->was_stalled = stalled;

    if (keep_fast) {
        monitor->steady_steps = 0;
        monitor->next_interval_ns = VELA_MONITOR_FAST_NS;
    } else {
        if (monitor->steady_steps + 1 < STEADY_INTERVAL_COUNT) {
            ++monitor->steady_steps;
        }
        monitor->next_interval_ns = steady_intervals_ns[monitor->steady_steps];
    }

    struct vela_resource_sample sample = {
        .elapsed_s = (uint64_t)(elapsed_ns / VELA_MONITOR_NS_PER_SEC),
        .resources = *resources,
        .emitted = emit,
    };
    monitor->ring[monitor->ring_head] = sample;
    monitor->ring_head = (monitor->ring_head + 1) % VELA_MONITOR_RING_CAPACITY;
    if (monitor->ring_count < VELA_MONITOR_RING_CAPACITY) {
        ++monitor->ring_count;
    }

    if (emit) {
        monitor->has_emitted = true;
        monitor->last_emit_ns = now_ns;
        monitor->last_emitted = *resources;
    }
    if (out) {
        *out = sample;
    }
    return emit;
}

int64_t vela_supervisor_monitor_next_delay_ns(const struct vela_supervisor_monitor *monitor)
{
    return monitor->next_interval_ns;
}

size_t vela_supervisor_monitor_take_unemitted(
    struct vela_supervisor_monitor *monitor, struct vela_resource_sample *out, size_t capacity)
{
    if (!monitor->ring_count || !out || !capacity) {
        return 0;
    }
    // Count only the trailing unemitted suffix strictly after the last emitted
    // sample so flushed lines remain chronologically ordered in vela.log.
    size_t trailing = 0;
    while (trailing < monitor->ring_count) {
        size_t idx = (monitor->ring_head + VELA_MONITOR_RING_CAPACITY - 1 - trailing) % VELA_MONITOR_RING_CAPACITY;
        if (monitor->ring[idx].emitted) {
            break;
        }
        ++trailing;
    }
    if (!trailing) {
        return 0;
    }
    // If the caller's buffer is smaller than the suffix, keep the newest entries.
    size_t take = trailing < capacity ? trailing : capacity;
    size_t first = (monitor->ring_head + VELA_MONITOR_RING_CAPACITY - take) % VELA_MONITOR_RING_CAPACITY;
    for (size_t i = 0; i < take; ++i) {
        size_t idx = (first + i) % VELA_MONITOR_RING_CAPACITY;
        out[i] = monitor->ring[idx];
        out[i].emitted = true;
        monitor->ring[idx].emitted = true;
    }
    return take;
}

size_t vela_resource_sample_format(char *out, size_t size, long pid, const struct vela_resource_sample *sample)
{
    if (!out || !size) {
        return 0;
    }
    const struct vela_process_resources *r = &sample->resources;
    // Only a letter: anything else from /proc would break the key=value record.
    char state[sizeof(" state=X")] = "";
    if ((r->state >= 'A' && r->state <= 'Z') || (r->state >= 'a' && r->state <= 'z')) {
        snprintf(state, sizeof(state), " state=%c", r->state);
    }
    int length = snprintf(out, size,
        "vela-supervise: resources pid=%ld elapsed_s=%llu fds=%u sync_file=%u dmabuf=%u eventfd=%u "
        "sockets=%u nofile=%llu rss_kib=%llu%s\n",
        pid, (unsigned long long)sample->elapsed_s, r->fds, r->sync_file, r->dmabuf, r->eventfd, r->sockets, r->nofile,
        r->rss_kib, state);
    if (length <= 0) {
        out[0] = '\0';
        return 0;
    }
    return (size_t)length < size ? (size_t)length : size - 1;
}
