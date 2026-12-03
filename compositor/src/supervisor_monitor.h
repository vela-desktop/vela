// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_SUPERVISOR_MONITOR_H
#define VELA_SUPERVISOR_MONITOR_H

// Adaptive resource sampling and log gating for the supervisor (supervisor.c).
// Pure logic in vela-pure: no syscalls, no heap allocations.
//
// Keeps a fixed-size ring buffer of recent /proc snapshots so an abnormal exit
// flushes the trailing pre-crash trajectory to vela.log, while a healthy idle
// session backs off its /proc cadence (2 s -> 30 s) and writes only on
// startup, significant drift, FD limit pressure, process stalls (T/t/D), or a
// 5-minute heartbeat.

#include "diagnostics.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define VELA_MONITOR_NS_PER_SEC INT64_C(1000000000)
#define VELA_MONITOR_FAST_NS (INT64_C(2) * VELA_MONITOR_NS_PER_SEC)
#define VELA_MONITOR_WARMUP_NS (INT64_C(15) * VELA_MONITOR_NS_PER_SEC)
#define VELA_MONITOR_STEADY_MAX_NS (INT64_C(30) * VELA_MONITOR_NS_PER_SEC)
#define VELA_MONITOR_HEARTBEAT_NS (INT64_C(300) * VELA_MONITOR_NS_PER_SEC)

enum {
    VELA_MONITOR_RING_CAPACITY = 32,
    // Fast samples emitted right after entering a stopped/uninterruptible
    // state before backing off to normal drift/heartbeat gating.
    VELA_MONITOR_STALLED_FAST_EMITS = 3,

    // Cumulative drift thresholds relative to the last emitted sample.
    VELA_MONITOR_DELTA_FDS = 32,
    VELA_MONITOR_DELTA_FDS_PRESSURE = 8,
    VELA_MONITOR_DELTA_SYNC_FILE = 16,
    VELA_MONITOR_DELTA_SYNC_FILE_PRESSURE = 4,
    VELA_MONITOR_DELTA_DMABUF = 16,
    VELA_MONITOR_DELTA_EVENTFD = 16,
    VELA_MONITOR_DELTA_SOCKETS = 32,
    VELA_MONITOR_DELTA_RSS_KIB = 65536, // 64 MiB
};

struct vela_resource_sample {
    uint64_t elapsed_s;
    struct vela_process_resources resources;
    bool emitted;
};

struct vela_supervisor_monitor {
    int64_t started_ns;
    int64_t last_emit_ns;
    int64_t next_interval_ns;
    struct vela_process_resources last_emitted;
    bool has_emitted;
    bool was_stalled;
    int stalled_emits;
    size_t steady_steps;

    struct vela_resource_sample ring[VELA_MONITOR_RING_CAPACITY];
    size_t ring_head; // index of the next slot to write
    size_t ring_count; // valid entries in ring (<= VELA_MONITOR_RING_CAPACITY)
};

// Initializes a monitor for a compositor started at `started_ns` (monotonic ns).
void vela_supervisor_monitor_init(struct vela_supervisor_monitor *monitor, int64_t started_ns);

// Whether `state` (from /proc/<pid>/status) represents a stopped or
// uninterruptible-sleep process ('T', 't', or 'D').
bool vela_process_state_stalled(char state);

// Records `resources` sampled at `now_ns` (monotonic ns) into the ring buffer,
// updates the adaptive sampling cadence, and returns true when the sample
// should be emitted to vela.log immediately. If `out` is non-NULL, it receives
// the recorded sample.
bool vela_supervisor_monitor_record(struct vela_supervisor_monitor *monitor, int64_t now_ns,
    const struct vela_process_resources *resources, struct vela_resource_sample *out);

// Delay in nanoseconds until the next /proc sample should be taken.
int64_t vela_supervisor_monitor_next_delay_ns(const struct vela_supervisor_monitor *monitor);

// Formats one `vela-supervise: resources ...` record (newline included) as
// vela-report parses it (report/vela_report/collectors.py). The process state
// is appended as `state=<letter>` when /proc reported one, so stall records
// say why they were written. Returns the length written, truncated to
// `size - 1`, or 0 when nothing could be written.
size_t vela_resource_sample_format(char *out, size_t size, long pid, const struct vela_resource_sample *sample);

// Copies up to `capacity` trailing unemitted samples strictly after the last
// emitted sample into `out`, in chronological order, and marks them emitted.
size_t vela_supervisor_monitor_take_unemitted(
    struct vela_supervisor_monitor *monitor, struct vela_resource_sample *out, size_t capacity);

#endif
