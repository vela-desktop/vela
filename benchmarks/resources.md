# Session resource measurement (P4)

The [`overhead` phase](README.md#measure-scaling-and-session-resources-p4)
of `p4-pattern-resources-v10` records five separate conditions.
Every repetition starts a fresh session. The controller inventories shared
services, then allows ten seconds for startup to settle. Screen capture and
presentation calibration stay off throughout this phase. The regular and
`--fast` plans use the same workload in each block.

After each of the first four conditions the controller closes any client,
checks that the measurement service has stopped, then waits two seconds
before starting the next condition. This pause gives the desktop time to
finish window transitions. The audit checks all four pauses against the
monotonic timestamps of the last energy reading, cleanup and the next
controller and sample start. The pauses are outside the measurement windows.

| Condition | Fixed work | Evidence required |
| --- | --- | --- |
| `idle` | At least 30 seconds | A continuous sample window with no client workload |
| `active-animation` | 1,800 native Wayland submissions | Every frame has presentation or discard feedback |
| `window-interaction` | 12 maximize/restore cycles with at least 750 ms between actions | Each action has an input receipt and matching native configuration and buffer |
| `local-hash` | 16,384 SHA-256 operations on the same 1 MiB dataset | Work count, byte count, digest and execution interval |
| `local-application` | 48 table sorts, selections and scrolls in Qt Widgets | Ordered contents, visible selection, viewport paints and matching sampled workload PID |

## Local application

Build `vela-bench-corpus-qt` as part of the existing `vela-bench-corpus`
target. The installed runner checks the Qt descriptor and fixed DejaVu Sans
font before takeover. The campaign freezes the Qt version and font file
hash, rechecks them before every block and compares them with the client
records during live and offline review. The same binary provides a dedicated
`--local-workload` mode on native Wayland at scale 1. It uses no files from the
operator's home and makes no network requests.

The table contains 512 records. For record number `i` from 0 to 511 the group
is `i % 8` and the score is `(73*i + 19) % 512`. The client inserts records in
the order `(37*n + 13) % 512`. It sorts by number ascending and descending,
then by score ascending and descending. This cycle repeats twelve times.
Step `n`, starting at zero, selects row `(37*n + 7) % 472` and scrolls that
row to the top. A 250 ms timer gives Qt time to paint. The client must observe
an exposed window, another viewport paint and the selected cell inside the
viewport before reporting progress.

The auditor reconstructs each ordering, verifies the full tab-separated
table digest and selected record, and checks all 48 timestamps. It requires
at least 200 ms per step, a single PID and UID, a stable Qt version and font
hash, and a final completion record. These checks cover application work.
Presentation time and input latency are outside their scope.

## Accounting boundaries

The installed runner samples the reserved UID's cgroup v2 `cpu.stat` and
the live processes' `smaps_rollup` at roughly one-second intervals. It takes
samples before and after each workload, verifies that their times cover the
completed work, and rejects counter resets, sampling gaps over five seconds
between inventory starts or CPU readings, and unexplained UID process
placement. A PID may appear only once in each inventory. Missing PSS
requires evidence of process exit. CPU seconds include exited processes.
CPU percentage is normalized to one logical CPU and can exceed 100%.
PSS is in MiB and represents a non-atomic inventory of live processes. Every
sample records the collection interval and processes lost during enumeration.

### Window boundaries

The idle window starts after the initial CPU, memory and energy readings.
The controller waits one second after each energy reading before taking
another inventory. The first inventory that starts at least 30 seconds into
the window is the final one. If an inventory straddles the boundary, the
controller waits for the next regular sample. An ideal clock with zero-cost
inventories produces 31 paired resource and energy samples, including both
endpoints. The audit checks the spacing and the full window duration.

For active workloads the initial CPU, memory and energy readings finish
before client startup. The controller waits for a one-second sampling
deadline or worker completion, whichever comes first. Deadlines are
relative to the start of sampling after launch. Inventories do not shift the
next deadline and the controller skips missed ticks. It never waits out a
partial second after the worker finishes.

At least one inventory must fall entirely within the active work interval.
These inventories must share a process in the measurement service with
the same PID and start time. The window interaction client must remain
present through the final sample. Losing the active VT or input isolation
cancels further actions.

The worker timestamps the return of client communication or the last
interaction. If that happens during an inventory, one further inventory
starts after completion. If completion occurred before the inventory started,
that inventory is already the final reading. Client logs are written outside
the measurement. The raw audit checks the native work interval, the worker
timestamp and the last two inventories in order. The report exposes three
diagnostics for active conditions.

| Metric | Meaning |
| --- | --- |
| `work_end_to_cpu_sample_ms` | Time from the end of work, or the final feedback receipt for animation, to the end of the last CPU counter read |
| `worker_end_to_inventory_ms` | Time between the worker returning and the start of the final process inventory |
| `workload_samples_during_run` | Interior snapshots with a live workload process, excluding the initial and final samples |

CPU percentages still use the full interval between CPU counter readings.
It includes client launch, input setup where applicable and the cost of
observing the end. PSS is the unweighted median of snapshot totals. The
interaction scene remains alive at the final reading. Other measured clients
can have exited by then. Already exited clients contribute CPU through the
cgroup counter. A short power measurement can remain unsupported.

Version 7 polled once a second after each inventory. A fast inventory could
finish just before the workload and add another second of idle time to the
denominator. Version 8 changes the active sampling method and preserves
version 7's scaling procedure. Version 9 removes the extra idle inventory
that used to follow the last periodic reading immediately. Active workloads
and scaling retain their version 8 procedures. Version 10 binds Qt and font
identity to the plan and requires process evidence during active work.
The reader checks older records against the saved specification and
rejects evidence that fails current consistency or rollover checks.
Start fresh campaigns when changing tools or versions.

### Process attribution

Separate process classifications identify workloads and desktop services.
The installed controller also verifies its waiting `systemd-run` transport
by PID, start time, parent, command and cgroup. It reports controller cost
and observed transport CPU ticks separately. Exit CPU may be missing from
the tick observations. The runner subtracts no estimated collector cost.
The root input helper runs outside the reserved UID and its CPU cost is
unmeasured. Use `pss_mib_median` for the live session and workload together
and `session_pss_mib_median` for the session alone.

Before settling, the controller records populated service units under
`system.slice`, including nested slices. Instance identifiers are collapsed
to template names with counts. This point-in-time inventory provides context
for shared services without charging their resource use to the desktop.

Energy readings follow each resource sample. Each usable Linux powercap
zone retains its own joules and mean watts. Domains may overlap and are
never summed. Whole-system estimates require a single discharging system
battery, stable power and backlight conditions, and at least 30 seconds of
coverage. Device batteries are excluded. Short windows, ambiguous wraps,
changing sources and missing or inaccessible counters produce explicit
unsupported entries. GPU utilization and GPU memory remain unsupported.
See the [energy collection method](energy.md) for the source checks and units.
