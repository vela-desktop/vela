# Desktop benchmark implementation

See the [P5 operator guide](suite.md) for a complete campaign, private VM
runs, resume, cancellation, offline reporting and release comparisons.
The [suite design](../docs/benchmark-suite.md) records the qualification
history. The physical adapters cover installed Vela and Plasma Wayland.
A single plan includes both neutral client measurements and native desktop
observations, the scaling corpus and five resource workloads.

P0 qualification passed on the initial machine on 2026-10-22, including
the eight real-TTY calibration, crash and hang blocks with verified
restoration. P1 exercises and earlier fast subsets of P2, P3 and P4 also
have physical evidence. That evidence applies only to the versions tested.
An earlier P5 campaign completed 48 blocks with P2 v4, P3 v7 and P4 v10.
The current P2 v5, P3 v9 and P4 v11 combination needs physical qualification.
Private development runs cannot supply it.

## Try the available commands

The coordinator needs Python **3.11 or newer**, with no pip dependencies.
Run from the repository root; it does not need a compositor build, root or a
TTY for host checks and planning:

```sh
scripts/vela-bench phases
scripts/vela-bench check
scripts/vela-bench plan benchmarks/campaigns/default.toml
scripts/vela-bench plan --phase overhead --target vela --fast
scripts/vela-bench run --phase check
```

The last command creates a private, uniquely named directory below
`benchmark-results/` and prints its path. Pass that **directory path** to:

```sh
scripts/vela-bench status benchmark-results/RUN_ID
scripts/vela-bench report benchmark-results/RUN_ID
scripts/vela-bench compare benchmark-results/RUN_A benchmark-results/RUN_B
```

`--output PATH` on `run` changes the parent directory. Each invocation
creates a new archive. `--json` produces machine-readable output for every
archive/planning command. `compare` reports metadata differences for check
archives. For two complete, compatible P5 selections it rechecks the raw
evidence and computes descriptive block-level differences. Use
`--target vela --output releases.html` to compare installed Vela releases.

Normal planning schedules three repetitions per measurement family/target;
`--fast` schedules one with the same block budgets and prerequisites.
Phase flag order does not change execution order. Targets rotate between
repetitions using the persisted seed. This is rotation, not a statistical
guarantee of fully balanced order in every subset.

Planning allowances and the native-resolution/highest-common-fixed-refresh
policy are provisional. Discovery does not resolve the active primary
monitor, scale, refresh or brightness from sysfs, and does not apply them.
The explicit controlled-session adapters below resolve and verify those conditions. The printed duration
range is uncalibrated. The complete matrix uses `desktop-suite-v1`.

Discovery inspects normal `vela.desktop`, `plasma.desktop` and `gnome.desktop`
Wayland session entries, without executing their `Exec` commands. A discovered
entry is not a qualified adapter. Explicit missing targets are errors. Debug
session variants are excluded. Entry/executable hashes, available compositor/shell component hashes and selected package
versions identify installed artifacts; a checkout commit is never attributed
to an installed executable. Unsupported package managers and unverified
battery scopes remain explicit gaps.

## P0 account and session pilot

Preview without changing the host:

```sh
scripts/vela-bench setup --dry-run
scripts/vela-bench session-test --dry-run --target vela --target plasma
scripts/vela-bench uninstall --dry-run
```

Setup runs the checkout's Python code as root. Use a trusted checkout
and build directory that other users cannot modify.

```sh
sudo scripts/vela-bench setup
```

The current prototype requires systemd/logind, `/usr/bin/python3` 3.11+ and
an Arch-style `system-login` PAM stack containing `pam_systemd`. It rejects
other stacks; Debian/Fedora policy support is pending. Setup installs no
packages and grants no sudoers/polkit permissions. Its resources are:

| Resource | Purpose |
|---|---|
| Normal `vela-benchmark` account/primary group | Stable non-root UID, locked password, no supplementary groups, lingering disabled |
| `/var/lib/vela-benchmark/home` | Canonical NSS home, recreated between targets before PAM/user-manager activation |
| `/var/lib/vela-benchmark/tmp`, `var-tmp` | Shared disposable temporary directories for session and user-manager services |
| `/var/lib/vela-benchmark/mail` | Root-owned directory containing any optional mailbox created by `useradd`; removed at uninstall |
| `/var/lib/vela-benchmark/setup.json` | Root-only account identity, installation tag and installed-file hashes |
| `/usr/local/libexec/vela-benchmark/` | Root-owned launcher and a fixed list of Python modules; no imports from the operator's checkout during a pilot |
| `/etc/pam.d/vela-benchmark` | Account/session integration through `system-login`; password authentication is denied |
| `/etc/systemd/system/user@UID.service.d/70-vela-benchmark.conf` | Filesystem isolation for this UID's user manager and indirectly activated services |
| `/etc/systemd/system/vela-benchmark-pilot.service` | Fixed lifecycle/calibration worker, 600 s runtime deadline and 300 s recovery deadline |
| `/etc/systemd/system/vela-benchmark-qualification.service` | Fixed fault worker, 90 s runtime deadline and the same supervised recovery |

The same home/runtime policy applies to both process trees: mask personal
homes and other users' runtime directories, bind the native benchmark runtime,
and share its disposable temporary directories. Nonstandard personal home
paths from normal-user NSS entries are included, or rejected if they conflict
with system paths needed by the runner. Filesystem policy and normal service
activation still require real-session validation. No device-group grants,
autologin configuration or remote-login credentials are installed.

Setup refuses existing unowned accounts, paths and units. A completed recorded
setup is idempotent. A failure before account creation can be retried with
`setup`: it verifies the exact root-owned bootstrap record, absent account
and group, no installed files and no unexpected bootstrap contents before
continuing. This also handles the initial unsupported `CREATE_MAIL_SPOOL`
override error. Other interrupted provisioning remains partial and requires
inspection; uncertain resources are never adopted or deleted automatically.
Optional mailbox creation is redirected into the owned directory with the
supported `MAIL_DIR` override; host defaults are unchanged.
Rerunning `setup` refreshes the owned installed launcher code from this
checkout while retaining the same account, PAM configuration and evidence:

```sh
sudo scripts/vela-bench setup
```

This requires a stopped/restored pilot and no remaining benchmark UID
processes/runtime. It verifies installed hashes before updating, publishes
each file atomically and journals old/new identities. An interrupted update
can resume by repeating the command with the same source. Changed unrecorded
files are refused. Owned worker supervision units are also upgraded in place, including their
recovery deadline and the new fault unit; systemd is reloaded when needed.
Setup also refreshes personal-home isolation in both the session and user-manager
policies, retaining previously protected paths. Newly discovered nonstandard homes
block launches until this refresh completes. Setup, update and uninstall share a
bootstrap lock acquired before reading ownership or NSS state. Unrelated PAM
changes still require uninstall and setup. Successful setup prints `Launcher code: up to date with
this checkout`; `--json` prints the full installation record instead.
`setup --update` remains available as an update-only command requiring an
existing setup; `setup --update --dry-run` previews that operation.
`session-test` refuses to execute installed code that differs from the
checkout and tells the operator to rerun `setup`. Recovery remains available
through the installed launcher even when the checkout differs.

For the actual pilot, **log out of graphical user sessions and log into a
local TTY on seat0**. Merely switching away from an open desktop is insufficient.
The login greeter may remain open: the pilot stops and restores the display
manager itself. Sessions that logind reports as `State=closing` and
`Active=no` have already logged out and do not block the lifecycle pilot,
even if background remnants keep their logind records alive. The pilot does
not terminate these personal background processes or establish a clean
performance baseline. An inactive `online` desktop on another VT still
blocks takeover; errors list the specific blocking session identities.
`sudo` may wrap that console in `/dev/pts/N` through its default `use_pty`
behavior. The launcher resolves its own caller session with logind `self`,
requires that session to be local/active/TTY on seat0, and checks the physical
Linux VT device and active VT with kernel ioctls. Input/output remain on
sudo's PTY. A graphical or remote terminal is still refused; environment
hints such as `SUDO_TTY` cannot authorize takeover. No sudoers change is needed.
From the checkout run:

```sh
sudo scripts/vela-bench session-test --target vela --target plasma --seconds 30
```

It prints the selected targets, estimated duration, effects and cancellation
command, requires typing `START`, then counts down for five seconds. `--yes`
explicitly acknowledges that notice; the TTY and occupancy checks remain.
Default target discovery selects the installed normal Vela/Plasma entries;
`--seconds` controls a 5–120 s observation interval per desktop. GNOME is not
enabled in the pilot. No operator login or target selection is requested
between desktops.

To add automatic **presentation diagnostics** to that same session cycle,
build and install the native probe once, then use `--probe`:

```sh
cmake --build build --target vela-bench-probe
sudo scripts/vela-bench setup --probe build/tools/vela-bench-probe
sudo scripts/vela-bench session-test --target vela --target plasma --seconds 30 --probe
```

Replace `build` with your configured build directory (for this checkout,
`build-native-displays` is available). Setup copies the native ELF into its
root-owned code directory and records its hash; it never executes the binary
as root. Existing owned installations gain the new diagnostic module and
optional binary without recreating the account or changing PAM isolation.
Repeat the same setup command after rebuilding the probe. Code-only setup
without `--probe PATH` preserves an already installed binary.

After each desktop's observation interval, two visible animated-window
workloads run automatically: 120 submissions without injected delay, and
120 with a known 40 ms client CPU sleep per submission. Each runs as the
benchmark UID through its user manager, using that desktop's environment
and filesystem view. A PID 1 deadline and a controller timeout bound it.
Missing protocols, timeouts and malformed/partial feedback produce failed
samples; the remaining scenarios/desktops are attempted while the session
remains healthy. Any failed requested diagnostic prevents overall success,
and cleanup still runs. The explicit target list survives JSON key sorting.

The terminal prints each target/scenario and final presented/discarded
counts plus submission-to-presentation p95. After restoration, the coordinator
automatically exports a new `benchmark-results/pilot-RUN_ID/` directory, with
offline `report.html` and `summary.json`; `session-test --output PARENT`
chooses another parent. Preflight failures do not export an older run.
`sudo scripts/vela-bench pilot-report --output ANOTHER_PARENT` separately
exports the latest run again if needed. Reusing an export directory is
refused. Exported files belong to
the invoking sudo operator; privileged source evidence remains unchanged.
The JSON retains raw successful feedback, binary identities, clock metadata,
counts, flag values, submission-to-presentation and presentation-interval
distributions, and observed client sleep. Reports revalidate the raw stream
before using saved statistics. Failed and unexecuted scenarios stay visible.
For probes declaring `flush-before-logging-v1`, the commit timestamps must
match when presentation and monotonic time use the same clock. Older
diagnostics sampled the clocks separately and can still be replayed.

These are **unqualified client protocol diagnostics**, not completed B1/B2
benchmarks or a desktop ranking. With `--probe` alone there is no input or
optical measurement, controlled monitor/power state, campaign repetition or
warm-up qualification. Use `qualify` for the full instrument acceptance report.
The CPU sleep is an instrument control rather than the slow-GPU B3 workload.
`session-test` runs only lifecycle checks when you omit `--probe`,
`--conditions` and `--calibrate`. On its own, `--conditions` changes the
physical display, brightness and power profile during the session.
`--calibrate` enables both the probe and controlled conditions.

The root worker lives outside the reserved UID's teardown scope. PID 1 invokes
cleanup through `ExecStopPost`, including after timeout or worker failure.
The pilot stops an initially active display manager, reserves a free VT by
temporarily masking both exact `getty@ttyN.service` and `autovt@ttyN.service`
names, while preserving existing administrator masks, starts complete
installed session entries as the benchmark UID with `PAMName` and a controlling
TTY, then verifies active local Wayland/logind state, native runtime/bus and
the graphical session target. It checks a synthetic world-readable fixture
under `/home` is hidden in both the session leader's and user manager's mount
views. It does not inspect personal documents.

Mask files and inactive/masked unit state are verified before switching VT.
An alias can report its canonical unit's `UnitFileState` without having its
own mask; that property alone does not reserve the VT. Occupied terminals
remain refused (`StandardInput=tty-fail`).

Teardown stops the owned transient session unit, terminates the reserved UID,
stops its user manager/runtime and verifies that no PID/runtime remains before
resetting its canonical home. Changed NSS identity, extra groups, unlocked
password, unowned unit, unsafe symlink or mounted profile prevents destructive
operations. A process outside the original session cgroup cannot count as
cleaned up simply because the launcher exited. The initial display-manager
state, owned getty masks and originating VT are restored and checked. Failures
remain visible and prevent a successful result. After reboot, recovery does
not apply stale VT/display-manager settings to the new login environment.

Return to the originating TTY and press Ctrl+C to cancel, or use the printed
`sudo systemctl stop vela-benchmark-pilot.service` command. To retry restoration
after the unit has stopped:

```sh
sudo scripts/vela-bench recover
```

If the evidence filesystem fills up, the runner still attempts independent
restoration steps and reports incomplete recovery. Free space without
removing the pilot directory and retry `recover` before starting another run.

Root-only pilot state, event journal and per-target verification evidence live
under `/var/lib/vela-benchmark/pilots/RUN_ID/`. `active.json` identifies the latest
pilot. Session output is in the journal for `vela-benchmark-session.service`
and `vela-benchmark-pilot.service`. Failed launches also save
`TARGET-launch-failure.json` with exit properties and a bounded session journal,
including failures before PID 1 opens the session's output file. A failed pilot
keeps its original error rather than requiring a workload completion receipt.
These are lifecycle diagnostics. When requested,
`TARGET-SCENARIO.jsonl`, `.stderr` and `.json` preserve probe evidence here;
each profile reset also creates private sticky `.X11-unix` and `.ICE-unix`
directories so Xwayland/ICE can create their standard sockets.

Passing the lifecycle pilot establishes only its stated lifecycle/namespace
checks. Full P0 acceptance, including the following hardware controls,
input/capture and crash/hang recovery, passed on the initial Vela/Plasma machine
in real-TTY campaign `706ab1a3d71144959665b0b5c89b1397` on 2026-10-22.
Its export is `benchmark-results/campaign-706ab1a3d71144959665b0b5c89b1397/`.
All 197 exported evidence-file hashes and all eight raw acceptance audits were
independently checked. Each block restored hardware with no cleanup errors.
The capture qualification covers coarse state observation, not fine-grained
motion. Additional adapters and platforms require separate acceptance runs.

## Automated P0 qualification and P1 calibration

Build and install the four fixed instruments (replace the build directory
if yours differs):

```sh
cmake --build build-native-displays --target vela-bench-probe vela-bench-input vela-bench-desktop vela-screen-dump
sudo scripts/vela-bench setup --tools-dir build-native-displays/tools
scripts/vela-bench qualify --dry-run --target vela --target plasma
```

The input helper requires libevdev; the Plasma output/capture adapter requires
Qt 6 Core/Gui/DBus and KF6Screen. CMake omits the corresponding optional target
if its development dependency is absent. Runtime requires `/dev/uinput`,
`/usr/bin/wlr-randr` for Vela, `powerprofilesctl` with a real performance
profile, and either `ddcutil` VCP 10 access for the primary external display
or one verified eDP backlight. Setup installs no packages or permission rules.
DDC reads and writes explicitly use `--noconfig`, `--disable-dynamic-sleep`
and `--disable-capabilities-cache`. The root controller intentionally has no
operator `HOME`: it must neither depend on personal ddcutil configuration/
caches nor fail initializing a cache filename in the reduced environment.
The same fixed options apply to snapshot, control, read-back and recovery.
After a VT/link transition, brightness reads allow up to four attempts under
one eight-second deadline for DDC device/communication failures or timeouts.
The backend, bus and VCP code stay fixed; successful snapshots retain every
read attempt. During restoration, a DDC communication failure or timeout on a
brightness write triggers a fresh identity and value check. If the same monitor
still reports a different value, restoration can repeat the absolute write once.
Restoration requires read-back of the saved value. Syntax errors and signaled
processes fail immediately. For a failed host
command in the supervised worker, the pilot retains bounded stdout, stderr, exit code and timeout details
in `failed-operation.json`, including read attempts, and exports that file.
This matters because ddcutil reports some failures on stdout, not stderr.
The root input helper emits only F24 through a temporary kernel uinput device;
no arbitrary-key or command interface is installed.

The neutral probe is native Wayland on both desktops: it creates an
`xdg-shell` toplevel with `wl_shm` buffers and requests `wp_presentation`
feedback. It does not use XWayland. New probe metadata records
`display_protocol=wayland`, `window_protocol=xdg-shell` and
`buffer_backend=wl_shm`; its title also identifies native Wayland.

Log out of graphical user sessions, enter a local TTY on seat0, then run:

```sh
sudo scripts/vela-bench qualify --target vela --target plasma
```

After one `START`, this runs **eight independent blocks**: two fresh
calibrations for each desktop, then a worker crash and a hung-worker/frozen
benchmark-UID recovery for each. Target order rotates between calibration
passes using `--seed` (default 0). Estimated duration is provisionally 8–24
minutes for both targets; actual budgets remain 600 seconds of worker runtime
plus 300 seconds of recovery per ordinary block. Fault workers have a fixed
90-second runtime limit. There are no intermediate logins or prompts.
Use `--case calibration`, `--case crash` or `--case hang` for a focused check;
an explicit subset cannot establish all P0 acceptance evidence.

After the single `START`, controlled runs briefly activate the **declared
Wayland greeter's VT** and snapshot its outputs before stopping it. A DRM
greeter can announce no outputs while the operator's TTY is active; querying
it there is not a usable baseline. The supervised worker journals restoration
intent before switching, verifies the active VT, and waits a bounded interval
for connected-output announcements. Acquisition failure returns to the
operator's TTY through `ExecStopPost`, including after worker interruption.
Pre-Start planning does not switch VTs or probe an inactive greeter's outputs.
Restoration likewise activates the new greeter before querying its outputs.
The initial adapter supports Plasma Login/SDDM on Arch-style
PAM only. Plasma Login runs KWin and the greeter in its own systemd user
manager, outside the greeter's logind session scope. The runner queries that
UID's native user-manager environment after dropping privileges, verifies
runtime/socket ownership and forwards only the required display variables.
When direct `kwin_wayland` has not exported `WAYLAND_DISPLAY`, the native
unprivileged adapter matches a live socket's `SO_PEERCRED` PID/UID to the
`org.kde.KWin` bus owner. It rejects missing/ambiguous matches rather than
assuming `wayland-0`. This lookup does not modify the greeter's environment.
Older SDDM private-session environments remain supported under the exact
greeter session scope. A personal account cannot supply either environment.
Exactly one primary must be resolvable. The runner enables only
that monitor at its native preferred geometry, highest advertised fixed
refresh, scale 1, normal rotation, VRR off, hardware brightness 100% and the
performance power profile. Every target must support that exact frozen mode;
there is no lower-mode or software-dimming fallback. Connected monitor/EDID
identities and power-source state are checked. Recovery remaps mode IDs,
restores output layout/primary, hardware brightness and power profile with
read-back, then returns to the original TTY. It attempts brightness and power
restoration even if restoring outputs fails. A replacement/hotplugged monitor
cannot silently receive the old monitor's layout/brightness writes.

Short cases can exhaust the login manager's configured start budget even
after clean stops. Recovery records the service state before starting it. If
that state is `inactive`/`success` and this start returns `start-limit-hit`,
it journals and performs one targeted `reset-failed display-manager.service`
and one retry. It does not alter rate-limit configuration, reset pre-existing
failures or retry other errors. The decision is exported in
`display-manager-recovery.json`. Repeated recovery cannot keep resetting it.

Session teardown also waits for the fixed owned transient session unit to
unload. A forced stop after freezing the benchmark UID can leave this unit
in `failed/timeout` even after all its processes are gone. After verifying
ownership, stopped state and UID/runtime teardown, the runner clears only
that unit's failed state and waits up to five seconds for collection. It
does not clear or stop a foreign unit. The original stop outcome is saved in
`*-session-stop.json`, captured before reset; inability to unload remains a cleanup
failure. The next desktop cannot start until the name is available again.

Each calibration records:

- 120 baseline and 120 known-40-ms-sleep presentation submissions.
- 20 software-injected F24 actions with capture off, then 20 with capture on;
  injection syscall bounds, client receipts and reported presentation share
  a verified `CLOCK_MONOTONIC` domain. One warm-up submission is excluded.
- Twelve physical-pixel PNG captures with decoded visible frame IDs and
  request/receipt bounds. Vela uses `ext-image-copy-capture-v1`; Plasma uses
  KWin ScreenShot2. No portal prompt or alternate-backend retry is used.
- Five actions with a known 40 ms client delay, which must shift median
  measured response by at least 25 ms. These are sensitivity controls, not
  meaningful p99 samples or a slow-GPU benchmark.
- CPU deltas for the entire reserved-UID cgroup in each condition and separate
  root-coordinator CPU/wall/RSS observations. These scopes remain explicit;
  they are not the B5 steady-state benchmark.

Capture is sampled approximately every 100 ms **plus capture/encoding cost**;
actual intervals are archived. Its accepted capability is coarse output-state
observation only. Fine-grained desktop motion, physical key/USB latency,
optical latency and panel response remain unsupported. A/A compares the two
independent input medians with a versioned tolerance of the greater of 5 ms
and two refresh periods. This is an instrument feasibility gate, not a
statistical desktop improvement/regression detector.
The prototype bounds captures to 16,777,216 pixels, 8192 pixels per dimension
and 12 MiB per compressed PNG; exceeding these budgets is an explicit failure.

Fault cases persist their intent and a live uinput device before killing
only the worker, or freezing exact benchmark-UID processes via pidfds.
PID 1's fixed worker deadline and `ExecStopPost` must restore the machine;
the audit requires its `signal`/`timeout` result, complete hardware restoration
and disappearance of the temporary input device. Root/account/session
mutations are mocked in CPU tests; the actual fault path is not yet qualified
on this hardware.

The coordinator records immutable context, target/helper identities and block
completions under `/var/lib/vela-benchmark/campaigns/CAMPAIGN_ID/`. `plan.json`
freezes the display policy and installation/host context before Start;
`conditions.json` freezes the resolved primary/mode/monitor identities and
power-source conditions from the first supervised active-VT acquisition,
before stopping the greeter or launching a desktop. The write-once resolution
is fingerprint-bound to the plan, checked on resume and checked in each new
worker before any controlled setting changes. Each attempt
has a distinct pilot ID and fresh session/profile/calibration. No failed
block is retried automatically. After a failure, use the printed ID:

```sh
sudo scripts/vela-bench qualify --target vela --target plasma --resume CAMPAIGN_ID
```

Keep the same targets, case, seed, installed versions and host conditions.
Completed blocks are hash-verified and preserved; incomplete blocks start
again with new disposable state. Changing tools/desktops or editing completed
evidence refuses resume. Root pilot evidence and previous attempts remain
local. Campaign journals keep boot IDs to preserve event order across restarts.
`recover` retries restoration of an interrupted pilot before another
campaign can take over.

P1 also executes the standalone calibration phase once per target:

```sh
sudo scripts/vela-bench run --phase calibrate --target vela --target plasma --fast
```

`--fast` is recorded for standalone calibration. Each target still receives
one full calibration. Resume this selection with the same `run` arguments
plus `--resume CAMPAIGN_ID`. Measurement phases have three repetitions by
default and one with `--fast`. Responsiveness, motion and slow applications
each schedule a P2 client block followed by a P3 desktop block. Scaling and
overhead each schedule a P4 block. The [operator guide](suite.md) describes
their combined execution and coverage rules.

## P2 neutral-client measurements

P2 implementation is complete for its declared client-only scope in
`p2-neutral-client-v5`: input, animation, paired delayed producers and separate
CPU/GPU contention. Native shell/window observations belong to P3; complete
five-family comparison belongs to P5. Physical qualification of the current method
is still open, and normal repetitions remain deferred by the operator.

Build the native clients and install the updated launcher/instruments (the
existing build must enable `VELA_BUILD_TOOLS` and
`VELA_BUILD_GPU_TEST_TOOLS`; the latter requires Vulkan/GBM/libdrm and `glslc`):

```sh
cmake -S . -B build-native-displays
cmake --build build-native-displays --target vela-bench-probe vela-bench-input vela-bench-desktop vela-screen-dump vela-slowgpu vela-bench-cpuload vela-bench-scene
sudo scripts/vela-bench setup --tools-dir build-native-displays/tools
scripts/vela-bench plan --phase responsiveness --phase motion --phase slow-apps --target vela --target plasma --fast
```

After logging out of the personal desktop, from a real local TTY:

```sh
sudo scripts/vela-bench run --phase responsiveness --phase motion --phase slow-apps --target vela --target plasma --fast
```

One START executes twelve blocks. Each of these three phases has both a
client and a desktop block per target. Without `--fast`, three fresh
repetitions give 36 blocks. Estimates remain provisional. Each block has
the existing 600 s worker and 300 s recovery deadlines.

Select any one of those phases independently. The run performs fresh P0
instrument controls before each measurement block. `--exercise` is still
available but runs instrument controls only; omit it for actual P2 samples.
Resume with the same run arguments plus `--resume CAMPAIGN_ID`. Setup/tool
updates change fingerprints and require a new campaign.

If a previous run reports `restoration: failed`, update the installed launcher
and tools, then run `sudo scripts/vela-bench recover` from the TTY before starting
a new campaign. Do not start a personal desktop during recovery. If the greeter
already has the saved physical layout, recovery verifies it with a second read
and skips the KScreen write. A native KScreen configuration rejection or an
exhausted active-VT output-announcement deadline can trigger one recorded greeter
restart. The original monitor identities, modes, layout, brightness and power
profile must still pass verification. Both attempts and full bounded operation errors
are exported in `conditions-recovery.json`. This is a recovery measure, not a
fix for the underlying KWin/amdgpu RA24 format incompatibility; another rejection
still stops the campaign.

P2 v5 requires the native probe to flush each commit before logging.
If the Wayland socket fills, the probe waits for space within the original
deadline and retries the pending write without repeating the commit.
Rebuild all benchmark tools and refresh setup together. The current method
checks the fixed refresh of physical input, calibration and animation
feedback and validates each B3 stimulus separately. For delayed producers,
only commits inside the measured interval contribute to the median. For
contention, the first and last samples inside each interval must establish
progress under the specified load. The streams must cover the whole window.
P2 v5 and P3 v9 also check every adjacent pair of samples per CPU worker
or serial GPU queue. Completed chunks or jobs and their time counters must
advance together. Work must fit in the elapsed interval, allowing 1 ms
for clock skew. When only one GPU job completed, the interval starts at
its recorded submission. A final repeated GPU reading may leave both
counters unchanged.

The versioned `p2-neutral-client-v5` workload fixes these samples for both modes:

- Input: five warm-up actions plus 100 measured F24 responses, one outstanding
  action at a time. Save and validate all 105 actions and matching feedback;
  separate injection uncertainty, software presentation bounds, client receipt
  and receipt-to-presentation. Failed/lost/discarded actions invalidate the
  sample and remain visible in raw output and block failures.
- Animation: 30 warm-up submissions plus 600 measured frames; report discarded
  frames, interval/latency p50 and p95, maximum gap and gaps over 1.5 refresh
  periods. The measured interval is active client animation, not idle time or
  native desktop/window motion. The gap count is not a kernel vblank counter.
  The coverage window ends at the latest measured feedback receipt, including
  trailing discards. V4 computes intervals in frame order and audits older
  evidence against its recorded revision.
  Same-clock presentation feedback is bounded in every version. DRM may report
  the upcoming start of scanout during vblank, so vsynced feedback may lead its
  receipt by up to the reported refresh interval. Larger leads and future
  non-vsynced feedback are rejected. See the kernel's
  [KMS timestamp contract](https://docs.kernel.org/gpu/drm-kms.html#c.drm_crtc_funcs.get_vblank_timestamp).
- Slow producer: explicit and implicit GPU acquire-fence cases, each with its
  own new no-load input/animation control in the same block. Report absolute
  results and paired differences. The producer exposes device/queue identity,
  per-job GPU timestamps, completed job counts and continued presentation while
  the foreground client runs. V4 verifies that the exported acquire sync file
  is pending after the client flushes the Wayland commit. The compositor’s
  processing time is outside this observation. Its larger window
  keeps a visible region around the foreground probe. GPU duration must have
  a median of 75–225 ms for the fixed 150 ms request; gaps in production or
  visible updates over two seconds invalidate coverage. The absence of
  contention is never inferred merely from use of a compute-only queue.
  JSON-mode calibration uses the same GPU timestamps as the audit, excluding
  host submission and fence-wakeup time. Before exposing the producer surface,
  it warms the GPU and requires three consecutive jobs within 10% of the
  requested duration, with a bounded 64-sample/iteration search. The selected
  iteration count is then fixed throughout measurement. Calibration records
  retain GPU and wall durations, sample count and the clock domain. The v4
  client and desktop auditors require a 135–165 ms timestamp calibration
  before the first commit and 50 cooperative dispatches per job. Failed
  convergence stops the producer. The 150 ms stimulus, 75–225 ms audit tolerance,
  measured samples and historical archive formulas are unchanged. Rebuild
  `vela-slowgpu` and refresh the installed tools before a new campaign; changed
  executable hashes prevent resuming an old campaign with the new instrument.
- **CPU contention:** a fresh input/animation control, then the same tests while
  one integer worker runs on each allowed CPU, capped at 32 workers. Each worker
  records its pinned CPU, PID, work counters and kernel CPU time every 500 ms.
  P2 v5 and P3 v9 require `cpu-clock-bracket-v2` before takeover. Each
  single-threaded worker reads `CLOCK_THREAD_CPUTIME_ID`. With a finite CPU
  time limit the process clock can advance in scheduler ticks, making a
  short final interval look idle or overloaded. The helper records
  `monotonic_ns` before the thread clock read and `observed_monotonic_ns`
  after it. Both timestamps must fit inside the stimulus for a sample to
  count toward its load. The elapsed time runs from the first sample's
  earliest timestamp to the last sample's latest timestamp. Rebuild
  `vela-bench-cpuload` and refresh setup before collecting new data.
  The audit requires all workers to cover the measured window and achieve at
  least 25% CPU time per sampled wall interval. The V4 audit also checks for
  sustained work within the measured window. EOF must stop and reap them all.
- **GPU contention:** another fresh control, then offscreen compute on a
  graphics-capable queue of the compositor’s DRM/Vulkan device. Uses 256 × 64
  invocations, separate result elements, approximately 5 ms calibrated jobs,
  and no Wayland frame pacing or delayed acquire-fence surface. Record real
  completed jobs, timestamp spans, calibration and queue/device identity.
  Timestamp-span/elapsed must be at least 0.35 over the enclosing sampled
  window. The V4 audit also checks for sustained work and new submission
  timestamps as completed job counts increase. This is not global GPU
  utilization or proof of full saturation.

Missing GPU timestamps, permissions or synchronization support fail that
workload explicitly. The suite adds no permission rule, sync-mode fallback or
special desktop configuration. Snapshot/restore and instrument requirements
remain those already documented above; `slow-apps` additionally requires the
installed `vela-slowgpu` with `--contention` support and `vela-bench-cpuload`
before any block takes over the machine. Reconfigure, build and refresh setup
with the commands above after updating the checkout.

CPU and GPU contention retain their own achieved-load records and each use a
fresh no-load control. No capture runs in these P2 measurements. Invalid load,
missing workers/jobs or incomplete coverage fails the block, preserves raw
evidence and never becomes a successful zero-degradation result. Both modes
use the same complete work/sample policy with normal or `--fast` repetitions.
Historical v1 exports keep their original four slow-apps conditions and remain
readable; they cannot satisfy a v2 block or resume across a source change.

Development checks use private compositors and explicit input/CPU-affinity
fixtures; they do not qualify kernel uinput or physical timings:

```sh
VELA_BUILD="$PWD/build-native-displays" python3 benchmarks/tests/contention_integration.py
python3 benchmarks/tests/plasma_scaling_integration.py build-native-displays/tools/vela-bench-desktop --contention
```

P5 reports keep the two tracks separate. They include raw-derived
per-scenario results and independent block statistics. Actions and frames
do not count as extra repetitions. Offline `status` and `report` recheck
measurements and aggregates. Historical `execution_mode=measure` archives
have client-only coverage of these phases.

CPU and isolated native Wayland/GPU tests cover this implementation. A
headless backend cannot qualify physical presentation timing; its test-only
parser option is not available to privileged campaigns. The six-block real-TTY
fast campaign `20722bd65af2469ea242b323bcade07c` passed on the initial
Vela/Plasma machine on 2026-10-22. All 355 exported evidence files and the
raw-derived metrics, instrument controls and restoration checks were verified.
Achieved producer GPU-duration medians were about 77–89 ms, within the declared
75–225 ms gate; they must not be presented as achieved 150 ms loads.
The operator deferred the normal three-repetition acceptance run and chose to
continue with P3. The archived fast acceptance remains the available physical
evidence for the historical client-only selection.

## P3 native desktop observation

Use the [P5 procedure](suite.md) for all measurements in one campaign.
From a provisioned, signed-out local TTY run `sudo scripts/vela-bench run-all`.
One START launches 48 blocks on Vela and Plasma with three complete
repetitions. Each B1–B3 client block is followed by a fresh native desktop
block. A single immutable plan, event journal and report cover both tracks.
The command checks all instruments before measuring. Failed blocks can
yield to later blocks after verified restoration. Any unresolved failure
produces a nonzero exit. Cancellation or incomplete cleanup stops execution.
Use `run-all --dry-run` for a preview, `--fast` for 16 blocks,
`--target` to select desktops, and `sudo scripts/vela-bench resume RUN_ID`
to continue an interrupted campaign.

For a separate diagnostic run with both Vela comparison switches enabled:

```sh
sudo scripts/vela-bench run-all --vela-sync-test
```

This still refreshes the launcher and runs all 48 normal blocks, including P3,
with one START. Only Vela receives `VELA_SCANOUT=0 VELA_READY_WAIT=0`; Plasma
keeps its normal environment. The first switch disables direct scanout for
eligible fullscreen clients. The second applies commits before their GPU work
is ready, so the compositor frame can wait for a slow client. This measures the
effect of those Vela optimizations; it does not reproduce all KWin policies.
Windowed workloads may not exercise direct scanout at all.

The fixed profile appears in previews, immutable plans, live session receipts
and HTML exports. A normal campaign cannot satisfy a sync-test request, and
resume requires the same profile. Keep the two profiles separate when comparing
results. `run-all` without this option selects normal Vela. Prefixing the
command with environment variables does not select this mode: the supervised
launcher deliberately sanitizes its environment. `--vela-sync-test` is also
available for `session-test`, `qualify`, `plan`, `run` and `observe`.

P3 has its own fixed observation workload, [`p3-desktop-observation-v9`](desktop-observation.md), and
keeps its results separate from P2 client timings. It reuses the same
supervised campaign, account isolation, calibration, condition verification,
checkpoint/resume, restoration and offline export. It does not change the
desktops' effects, shortcuts or animation settings.

V9 schedules pointer steps independently of capture and verifies each load
during the individual action. When capture misses the trajectory,
[verified endpoints can establish displacement without timing](desktop-observation.md#when-capture-misses-the-trajectory).
V7 follows native Qt events and waits for the first client flush. V6 added
launcher focus checks and scene continuity during observed loads.
V5 validates scene corners with a per-channel tolerance and restricts
workspace cleanup to identified additions. Vela uses a pair in its disposable
profile with read-only workspace discovery. Plasma reports a creation ID.
V4 introduced interval and action checks. V3 enabled the capture flag in
observed CPU/GPU contention metrics. The v2 reader retains its historical
metadata. Original PNGs are decoded for legacy and
current P3 audits. The identified scene marker also fits a 512-pixel snapped
window on a 1024-pixel output, without dropping identity bits.

Before taking over the session, the controller checks the installed scene
for `native-desktop-scene-v3` and the input helper for all 23 desktop
commands. Observed slow-apps also requires `pending-after-client-flush-v1`
from the GPU producer. Refresh the installed tools together. The Benchmark
lifecycle workflow verifies command receipts and the resulting kernel
events through uinput and evdev on a disposable runner.

Build/install the scene alongside the existing instruments. Inspect the plan
from the ordinary desktop without changing the host:

```sh
cmake --build build-native-displays --target vela-bench-scene vela-bench-input vela-bench-desktop vela-bench-probe vela-screen-dump vela-slowgpu vela-bench-cpuload
sudo scripts/vela-bench setup --tools-dir build-native-displays/tools
scripts/vela-bench observe --dry-run --target vela --target plasma --fast
```

After logout, run from the local TTY:

```sh
sudo scripts/vela-bench observe --target vela --target plasma --fast
```

One START runs six blocks: responsiveness, motion and slow-apps on each desktop.
Normal mode runs 18 blocks with three independent repetitions. Select phases
with `--phase responsiveness`, `--phase motion` or `--phase slow-apps`; resume with the identical
arguments plus `--resume CAMPAIGN_ID`. Code/tool changes require a new campaign.

The responsiveness block installs one fixed `velabenchscene` application entry
in the disposable profile before starting the desktop. It opens/closes the
native launcher once for warm-up and five times for measured observations.
Each action has two baseline captures followed by ten captures through the
declared backend, with a nominal 100 ms sleep between capture operations.
A changed and settled 32×18 pixel fingerprint establishes a coarse response;
the report bounds the response using the last unchanged capture and the
first visible change. The lower bound is zero if the very first sample
already shows a response. Capture delay is included. Closing must return
to the baseline and the known scene must remain visible. The script then
searches the unique fixture name through the launcher, presses Enter and
requires both a launch receipt and its distinct visible marker. It closes
that window and verifies show-desktop and restore-desktop through marker
disappearance/reappearance. A different effective keyboard layout or shortcut
that prevents these fixed actions fails verification; no alternative action
backend is silently selected.

The motion block uses a native Wayland 640×360 frameless scene with a fixed
drag strip below its identity marker. A persistent kernel uinput keyboard/absolute pointer presses the
strip, requests the standard system move, traverses a bounded path and
releases. The same marker must move at least 80 physical pixels and settle
at the requested destination. Timing requires three or more distinct
positions. If the captures leave the trajectory unresolved, v9 can accept
the verified endpoints alone. It then omits response and stability times,
pauses and repeat counts. A missing or rejected move fails the scenario.

The only capture routes are Vela's calibrated ext-image-copy-capture path and
Plasma's calibrated KWin ScreenShot2 path. PNGs, request/receipt timestamps,
pixel fingerprints, marker positions, injection intervals and action results
are archived and re-audited offline. The report links before/after PNGs. No
portal, permission dialog or automatic backend substitution is used.

CPU tests cover action detection, missing/static responses, wrong window IDs,
geometry/route/hash rejection, schedules, receipts, export and raw-data audit.
The isolated Vela test captures actual standard window movement while the
button is held, with the cursor included: the grip must keep it away from the
encoded identity. The isolated KWin test identifies the scene through ScreenShot2.
These tests do not qualify physical kernel input or native shell actions.
The first real-TTY campaign, `36c9f47c6ba841ff844ec5ddca803db8`, passed both
responsiveness blocks. Its Vela motion block was rejected when the cursor
covered one marker bit; the original failed result is retained. The corrected
grip passed both real-TTY motion blocks in fast campaign
`dc4fe800fca6426db3c08caabc698afb` on 2026-10-22: 12 captures, ten identified
positions and 162 physical pixels of displacement per desktop. All 123 exported
evidence-file hashes, raw metrics, controls, receipts and restoration checks were
verified; there were no cleanup errors or greeter recovery restarts.
These separate campaigns establish initial-machine fast acceptance of the
implemented P3 actions. Their scene builds differ, and they provide no repeated
performance-comparison evidence; normal P3 repetition acceptance remains unrun.
Failed analyses keep their captures and input intervals alongside the error.
The historical physical campaigns cover P3 v1 only. P3 v2 additionally implements
held Alt+Tab with two identified focus sources, native window menus, resize,
snap/maximize/restore, workspace out/back with owned workspace cleanup, and
24 launcher/drag action sequences paired without/with explicit/implicit delayed
producers and CPU/GPU contention. Build and refresh all instruments before
starting the new workload. Old v1 completions cannot satisfy v2 plans; v1
archives keep their original reader.

P3 is implementation-complete within its coarse observation scope. Offline
audit recomputes source identities, marker/footer geometry and fingerprints
from original PNGs. Paired loaded-minus-control bounds and sampled stable states
include capture delay; they do not measure frame cadence, animation completion
or optical latency. The P3-only producer flag `--desktop-load` keeps exposed
pixels fixed while still submitting/presenting buffers and running GPU jobs,
so changing load pixels cannot satisfy the native UI detector. Two-workspace
setup is an explicit disposable fixture; default effects remain enabled.
The separate `observe` command leaves full-suite and comparison flags false.
Use `run` or `run-all` to include both methods in a single plan.
All three production-controller phases pass on private Vela and virtual KWin.
Physical acceptance of the current method is outstanding. Private
compositor checks use fixture input and cannot qualify kernel uinput or
physical timing.

Run the private production-controller regression (no root, physical VT or
personal desktop changes):

```sh
VELA_BUILD="$PWD/build-native-displays" python3 benchmarks/tests/desktop_integration.py motion
# Replace motion with responsiveness or slow-apps. GPU load tools are needed for slow-apps.
VELA_BUILD="$PWD/build-native-displays" python3 benchmarks/tests/desktop_integration.py --plasma motion
```

Each command owns a private D-Bus/process group and also reopens the PNG evidence for raw audit. That offline step
can take several minutes and runs after the scene is stopped. Test fixtures
are development evidence only; the installed runner always uses kernel uinput
and the P0-qualified backend with no fallback.

### Integration with current upstream tools

The 2026-11-03 integration includes upstream `cd7ea37`. The shared
`vela-input` retains the interactive/checkpoint modes and the benchmark's
fixed evdev-keycode action. The shared `vela-slowgpu` retains portable linear
DMA-BUF allocation, cooperative dispatches, developer `--monolithic` and
benchmark JSON/deadline controls. JSON calibration now records `dispatches`:
the fixed 150 ms campaign request uses 50 dispatches, while GPU timestamps
still span the whole job. This changes the stimulus from historical
single-dispatch runs; equal requested delay is not comparison compatibility.
Changed instrument hashes require a new campaign, not resume of an old one.

The new recorder/capture probe are available for development but are not
installed benchmark instruments or replacements for the declared capture
routes. See the [upstream integration review](../docs/benchmark-suite.md#upstream-integration-review-2026-11-03)
for reuse decisions, timing limitations and the P4 implementation order.

## Measure scaling and session resources (P4)

The fixed `p4-pattern-resources-v11` workloads run through `run` with
independent `scaling` and `overhead` selections. They use the same isolated
sessions, immutable block receipts, three repetitions/default or one/`--fast`,
checkpoint/resume, hardware restoration and raw-data re-audit. Initial fast
physical acceptance passed for the version 2 native scaling pattern and version 3
session-resource workloads on Vela/Plasma in separate campaigns. Version 4 adds
window interactions, checked on private Vela/KWin sessions; physical acceptance
of this extension remains open. Version 5 adds the controlled toolkit scaling
corpus described below. Version 6 fixes pointer parking. Version 7 adds
[a native application and accounting checks](resources.md) and
[optional energy evidence](energy.md). Version 8 closes active CPU windows
at worker completion and records the delay to the final sample.
Version 9 ends idle sampling on the first regular inventory that starts
after the full 30-second window, avoiding a second reading at the boundary.
Version 10 binds the Qt version and font hash to the installed campaign
plan and checks window transitions and process lifetimes. Integrated
physical qualification is pending.

Build and refresh the installed instruments from the same checkout:

```sh
cmake --build build-native-displays --target vela-pattern vela-bench-input vela-bench-probe vela-bench-desktop vela-screen-dump vela-bench-corpus
sudo scripts/vela-bench setup --tools-dir build-native-displays/tools
scripts/vela-bench plan --phase scaling --phase overhead --target vela --target plasma --fast
```

From a real TTY after signing out of the personal desktop:

```sh
sudo scripts/vela-bench run --phase scaling --phase overhead --target vela --target plasma --fast
```

This schedules four independent blocks. Omit `--fast` for twelve blocks
with the same work per block. Drop a phase to run the other alone. Resume
with the original selection and `--resume RUN_ID`. Changing tools or the
workload version requires a fresh campaign. The runner measures the installed
desktop. Building these tools leaves that installation unchanged.
The reader still recognizes v3 through v10 archives. It rechecks the original
evidence and rejects summaries that rely on ambiguous energy readings,
incomplete window transitions or inconsistent process records. Run a fresh
campaign for the v11 checks that require new evidence.

### Scaling

In P4 v11 the native client reports `coordinate-pattern-v2`. When either
axis exceeds 4,096 pixels, the RGB channels encode the low, middle and
high bytes of the row-major pixel index. This prevents a repeated strip
4,096 pixels away from passing equality. The smaller pattern and historical
v1 checks retain their original per-axis encoding.

`scaling` runs the native Wayland coordinate pattern at 100/125/150/175/200%,
each opened, snapped left/right, maximized and restored: 25 captures per
desktop/repetition. It uses the desktop's default shortcuts: Vela maximizes
with Meta+Up and restores with Meta+Down; Plasma toggles maximization/restoration
with Meta+PageUp. Meta+Up in Plasma tiles to the top, and Meta+PageDown minimizes;
neither substitutes for those actions. The exact per-target mapping is part of
the versioned specification and receipts. The workload validates native
configure/preferred-scale/buffer/viewport evidence, applies and reads back each
output scale, and retains the original physical-output PNG. The controller
checks monitor identities and mode availability before each display change,
including the return to scale 1. It checks the active VT and input isolation
before every shortcut and pointer movement. The pointer is
parked halfway down the output's left edge before rendering, with its injection
receipt retained. The previous bottom-right parking point hovered the show-desktop
button: at 200% its tooltip shadow contaminated a corpus corner marker and correctly
invalidated the block. The v6 policy avoids taskbars and hot corners; original v3–v5
archives retain their original parking/specification checks.

A restored window must first acknowledge maximization between the two
shortcuts. For toolkit clients the runner waits for the requested state
and at least 500 ms after the last configuration before capturing the frame
or sending another shortcut. A snapped window must span the work area on
the requested side.
The geometry check allows up to 72 logical pixels horizontally and 128
vertically for panels and decorations, plus two physical pixels for rounding.
The allowances never exceed 10% of output width or 40% of output height.

A bounded PNG decoder with no external dependencies rechecks pixels offline.
It records the eight-logical-pixel corner exclusion and pixel-grid allowance,
then counts up to two pixels of edge overhang as offscreen pixels. The client
establishes the expected buffer size. The audit rejects a larger pattern
continuing beyond that buffer, which can indicate a capture from a previous
window state. Different pixels and offscreen pixels are measured outcomes.
An unexpected scale, backend, identity or state, a truncated PNG or failed
restoration invalidates the run. Scale 1 is restored before normal teardown,
including after a failed case; PID 1 retains the overall recovery responsibility.
Version 2 corrected the former shared Vela shortcut mapping; version 3 separates
the root controller's launch client from session resources; version 4 adds the
fixed resource interaction sequence. Changed source,
instrument and specification identities require a new campaign; older failed
campaigns remain failed and are not resumed with the new workload.

Allow space for 12 calibration PNGs, up to 125 scaling PNGs and 100 crops per
block. Each original has a 12 MiB limit. The runner checks for 24 MiB free
before takeover and checks the actual image size before each write, leaving
12 MiB for logs and recovery. Other processes can still consume that space.

### Session resources

`overhead` does not run input, presentation or capture calibration. It waits
ten seconds after session readiness, then records a 30-second idle window,
1,800 native client animation submissions, 12 maximize/restore cycles (24
verified window actions), and a fixed local SHA-256 workload
(16,384 hashes of the same 1 MiB corpus). The fifth condition verifies 48
table sorts, selections and scrolls in a local Qt application.
Completion evidence is checked against sampling intervals. Sampling is once per second without catch-up bursts. CPU comes
from the entire reserved UID's cgroup, including exited processes, expressed
as seconds and percent of one logical CPU. Per-process PSS includes services
outside the compositor child tree; process identity is PID plus start time.
Workload/service membership is retained separately, as are vanished processes
and non-atomic inventory intervals. Root-controller CPU is reported without
subtracting estimated collector costs; user-unit helpers remain in UID totals.
The waiting `systemd-run` client inherits the controller's cgroup even after
`setpriv` changes its UID. Register that exact direct child before sampling;
verify PID/start time, parent PID, cgroup and complete command line. Its PSS and
observed CPU ticks are retained separately as collector transport evidence,
with an explicit flag indicating whether its CPU lies inside the UID counter.
Tick observations can miss exit CPU and are not a complete transport CPU total.
No cost is subtracted. An unrelated process with the same name or cgroup is
still refused; PID reuse, migration or command changes also invalidate data.
Boundary errors now include the offending PID, start time, name and cgroup.
Missing PSS/cgroup access fails explicitly. The report marks unavailable
GPU and energy counters as `unsupported` and inventories shared services
separately. Missing energy readings leave CPU and memory results usable.

The new `window-interaction` condition uses the target's default shortcuts on
one native 401×301 pattern window, with a minimum 750 ms command interval.
Every action must produce a new configure/buffer record with the expected
maximized state or restored size. Retain the complete source stream, injection
receipts, native/root timestamps and exact action order. Missing/incorrect
state, lost actions, changed backend/scale or sampling outside the workload
invalidates the block. Partial failures retain `TARGET-window-interaction-failure.json`.
Capture remains off. These records prove native state and buffer submission,
not presentation/optical latency. The scene remains mapped through the final
resource sample and is closed during cleanup; exit CPU is outside this condition.
The root uinput emitter's own cost is explicitly unmeasured/outside UID totals.
Its device must disappear before the condition is accepted. `--fast` keeps all
24 actions and changes only the number of independent blocks.

Resource-only runs require installed `vela-pattern`, `vela-bench-input`,
`vela-bench-probe` and `vela-bench-corpus-qt`. Missing tools, DejaVu Sans
or the kernel `/dev/uinput` device stop the run before takeover. Refresh
the instruments with `setup --tools-dir BUILD/tools`. The
[resource guide](resources.md) describes the work, timing and accounting
boundaries. Version 3 archives retain their original three conditions.
They cannot satisfy later versions or resume under a different specification.

### Earlier physical checks

On 2026-11-02, physical fast campaign `8f918718608a4d20a4fa061b0bad99b1`
passed both version 3 overhead blocks: idle, 1,800-frame animation and the
fixed hash corpus, with capture disabled, verified lifecycle/isolation,
hardware conditions, completion receipts and restoration. Export hashes,
raw resource records, completion timestamps and stored aggregates were
independently rechecked. The launch clients were verified in the root pilot
cgroup, outside the UID CPU total, and their observed PSS/ticks remained
separate. There were no cleanup errors. This is one complete block per
desktop, not three independent repetitions or a completed B5 family.

| Initial-machine fast sample | Vela | Plasma |
|---|---:|---:|
| Idle median session PSS (MiB) | 359.59 | 668.90 |
| Animation median UID PSS (MiB) | 368.06 | 683.68 |
| Animation CPU (% of one logical CPU) | 8.95 | 9.61 |

These describe this execution, without a repeatability estimate or a general
desktop ranking. Native scaling's 25 cases per desktop passed separately in
version 2 campaign `09b2776c59c24c2f8bd2108dff5be738`; its original version 2
auditor rechecked all 50 captures and restoration without rewriting evidence.
Normal three-repetition acceptance remains tracked separately from development.
Source identities remain separate; the old and current campaigns are not pooled.

The HTML links original scaling captures and reports independent-block CPU/PSS
and pixel-error statistics without pooling repetitions. Exports recompute
pixel and resource metrics, workload completion and session UID binding.
The complete selection requires every declared application backend and all
five resource conditions. A missing mandatory backend prevents complete
coverage. See [the acceptance fields](suite.md#read-and-compare-archives).

### Controlled Qt/GTK/browser/Xwayland scaling clients

Version 5 extends `run --phase scaling` with four local reference applications:
Qt Widgets Wayland, GTK4 Wayland, an inline HTML page in Qt WebEngine and Qt
Widgets Xwayland. Each available case runs all 25 scale/state conditions in
addition to the native pattern. Build `vela-bench-corpus`, refresh setup with
`--tools-dir`, then use the same `run --phase scaling ... --fast` command above.

| Case | Build requirements in addition to the P0 tools |
| --- | --- |
| Qt Widgets on Wayland and Xwayland | Qt Widgets, Fontconfig and XCB |
| GTK on Wayland | GTK 4.12 or newer and Fontconfig |
| Inline HTML on Wayland | Qt WebEngineWidgets and the Qt Widgets case dependencies |

All cases use DejaVu Sans. The runner installs no packages.
It reports missing clients as unsupported. The HTML report links the
original output PNGs and unscaled physical-pixel crops.
Since v7 the controller waits 600 ms after the opening state and 700 ms
after each action, followed each time by 200 ms without a new client
state. Version 10 also requires the requested state and at least 500 ms
since the last configuration before each shortcut or capture.
The raw clock audit checks these intervals on both desktops. This separates
opening from snap or maximize transitions. Every condition has a single
final capture. A missing marker fails the condition and preserves the image.
The raw audit binds tool/content/font hashes, toolkit/engine versions, source
backend/UID/state and input receipts, and recomputes marker geometry and crop
pixels. Text quality is visual evidence only. The browser uses a fresh
memory-only profile, inline-only content and a required sandbox; it does not
use Firefox or personal browser files. Xwayland keeps default desktop policy,
with its actual client/root coordinate mapping recorded separately.

Private compositor development checks (fixture input, not real-TTY acceptance):

```sh
VELA_BUILD="$PWD/build-native-displays" VELA_TEST_CORPUS=full python3 benchmarks/tests/p4_integration.py
python3 benchmarks/tests/plasma_scaling_integration.py build-native-displays/tools/vela-bench-desktop --corpus
```

Both checks audit original pixels and source metadata. They do not qualify
kernel uinput, PAM, logind or physical monitor restoration. See the
[private lab](suite.md#private-wayland-lab) to repeat the complete matrix.

### P1 scheduled block exercise

The common executor can run the planned phase/target/repetition slots before
the corresponding measurement scenarios are implemented. `--exercise` puts
**the same fixed instrument-control workload** in each selected phase slot:
fresh profile/session, presentation/input/capture calibration, verified
conditions and full teardown/restoration. Phase names identify schedule slots;
this mode does not run responsiveness, motion or other family measurements.
It does not inject the qualification suite's crash/hang faults.

Preview without leaving the desktop:

```sh
scripts/vela-bench plan --exercise --phase motion --phase overhead --target vela --target plasma --fast
```

Refresh the installed Python launcher with `sudo scripts/vela-bench setup --update`
(the existing native tools are retained). Log out of the personal
desktop, log into a real local TTY and start the short multi-phase exercise:

```sh
sudo scripts/vela-bench run --exercise --phase motion --phase overhead --target vela --target plasma --fast
```

One START authorizes all four blocks. Omitting `--fast` performs three complete
repetitions per phase and target, without changing per-block controls or
sample counts. For a focused normal-mode acceptance run:

```sh
sudo scripts/vela-bench run --exercise --phase motion --target vela --target plasma
```

That schedules six fresh sessions. Omitting `--phase` selects all five phase
slots (30 blocks for two targets in normal mode). The printed estimate is
provisional; each block retains the 600 s worker and 300 s recovery deadlines.
Phase changes, block IDs, target and repetition are recorded in the plan and
journal. The root launcher rebuilds this fixed schedule, validates the
worker's block binding and requires its instrument-control receipt before
publishing a durable completion marker. No custom command interface is added.

Resume with the **same arguments**, adding `--resume CAMPAIGN_ID`. Completed
blocks are hash-verified and retained; incomplete blocks get a new attempt,
profile, session and calibration. Changed phase selection, mode, seed,
installation or environment is refused. Ctrl+C during a block stops the
supervised worker and journals interruption; export that interrupted campaign
with `sudo scripts/vela-bench campaign-report` if needed before resuming.

A failed workload now ends only its phase/desktop/repetition block. After the
pilot verifies hardware restoration, worker exit, physical-input release and
the absence of reserved-UID processes/runtime, the campaign attempts the next
independent block, including the other desktop and later phases. Original failed
captures, errors and attempts remain in the export. Successful blocks retain
their own statistics; failed blocks never count as valid measurements. Finishing
the schedule with failures reports `completed-with-failures`,
`execution_complete=true`, `selection_complete=false`, a failed-block count and
exit status 1. Resume retries only the unsuccessful blocks. Cancellation
(including Ctrl+Alt+Esc), incomplete cleanup, a reboot, changed hardware/context,
or inconsistent accepted evidence stops the campaign for inspection.

`run --json` sends live progress and authorization prompts to stderr and emits
one JSON result with the exported archive/report paths on stdout. EOF at START
rejects authorization and never exports a previous run. Campaign exports re-audit
completed pilot lifecycles and P0 qualification from raw evidence; updated hashes
alone cannot make contradictory acceptance records valid. Evidence verification
has no fixed 30-second deadline. The desktop session's runtime limit matches the
600-second supervised pilot budget. Resource animation retains all 1,800 frames;
at 30 Hz its probe allows 80 seconds inside the 120-second instrument budget.

Before stopping the display manager, the worker temporarily disables its
automatic restart and adds a required missing-path condition to inhibit fresh
start jobs. It verifies the typed D-Bus `Conditions` property: `systemctl show`
can print `Conditions=[unprintable]` even when the condition is loaded. It then
freezes authentication and checks logind again, including sessions still opening.
If the session list changes while the worker reads it, the worker discards
the partial inventory and tries again. After three inconsistent inventories
it releases the guard and refuses to stop the login manager.
It queues SIGSTOP before thawing systemd, kills only that verified greeter cgroup
and stops its unit. The owned runtime mask is loaded after the unit is stopped,
keeping the active unit resolvable throughout thaw and teardown.
The snapshotted Plasma Login/SDDM account is checked before stopping the login
manager. Its `systemd-user` sessions of class `manager` or `manager-early` are
service sessions, and are accepted only with the expected noninteractive
logind metadata. Other sessions of that UID block takeover. After the manager
stops, the runner also stops that account's verified greeter session scopes,
then its user manager/runtime, and checks for surviving processes. Both PAM
helpers in logind scopes and KWin services can outlive the display-manager cgroup.
The account identity and released session scopes are recorded in
`greeter-user-release.json`.
Recovery removes the owned mask/restart override and resumes authentication if
takeover was interrupted. A physical-input monitor failure persists its error
and immediately terminates the worker through PID 1 recovery, even if a client
subprocess is blocked. Successful block receipts are published after teardown
and input-guard release.
During the single output recovery restart, a greeter may exit after automatic
restart is disabled but before the freeze succeeds. Recovery requires systemd
to confirm an inactive or failed unit before it releases the greeter scopes.
If systemd reports a stop in progress, the pilot checks again up to five
times at 100 ms intervals. It never treats a transitional state as stopped.
It removes the owned inhibitor and checks for new graphical sessions and
reserved-user processes or runtime state before attempting to restore login.
This exception applies only to recovery. Takeover still requires a verified freeze.

If the manager exits during setup of the inhibitor, recovery rechecks its
state after releasing the override. A fallback can restore login only after
the owned guard has been released. An opening graphical session or a live
benchmark account blocks the start. If logind itself becomes unreadable,
only an explicit stop by the pilot permits a last-resort login start.
The pilot keeps the original failure and any errors releasing the guard.
Hardware recovery remains failed and the campaign stops even if login returns.

Input acquisition is journaled before any evdev node can be opened. Recovery
writes an explicit no-acquisition receipt when takeover fails before that point,
so an early setup failure can yield to the next independent block after verified
restoration. Missing release evidence after possible acquisition still blocks
continuation. A no-acquisition receipt never qualifies a measured or fault block.

New disposable Vela profiles explicitly select KWallet before login, so the
first-login password manager chooser does not appear during a benchmark.
Disposable profiles select Do Not Disturb for both Vela and Plasma and use
per-user XDG `Hidden=true` overrides for system autostart applications outside
a fixed core-session allowlist. This excludes updater trays, distro reminders,
indexers and companion apps while retaining the shell, accessibility, power,
keyring and authentication services. The allowlist and all discovered system
autostart file hashes are recorded in the immutable context and profile evidence.
System files and personal profiles are untouched. This addresses the observed
Cachy-Update popup covering a browser corpus corner marker; captures still use
the same strict pixel oracle. Unexpected overlays continue to invalidate their
block. Vela's normal DND policy still permits critical notifications. These
profile conditions require a new campaign after refreshing setup.

Exercise exports record `execution_mode=exercise`,
`measurement_blocks_executed=0`, P0 qualification `not-requested` and explicit
`exercised-not-measured` family coverage. This path passes CPU coordinator/
worker contract tests and passed real-TTY P1 campaign-core acceptance on the
initial Vela/Plasma machine on 2026-10-22:

- `42889274d6e149358f189b23b884dd80`: motion/overhead with `--fast`, four blocks.
- `fb409488498f48be8c3939df8af154e0`: motion in normal mode, six blocks.

All 443 exported file hashes and all ten raw audits, block receipts,
completion-marker hashes, phase journals and hardware restorations were
independently verified; there were no cleanup errors. Both runs used the
same installation and resolved hardware conditions, with identical per-block
controls. Their successful first attempts establish live scheduling and
repetition behavior; interrupted-block checkpoint/resume remains covered by
CPU tests rather than a new real-TTY resume exercise. The P0 archive above
separately establishes its physical crash/hang recovery evidence. These passes
do not establish family measurements or support for additional platforms.

Finished campaigns publish a private export under
`benchmark-results/campaign-RUN_ID/` with `summary.json`, `manifest.json`,
`report.html`, the campaign journal, attempt records and raw pilot evidence.
A resumed campaign publishes to `campaign-RUN_ID-r2/` on the second invocation,
then increments the suffix on later resumes. Earlier exports remain available.
Raw evidence from prior attempts is kept under `attempts/` alongside its records.
`sudo scripts/vela-bench campaign-report --run-id RUN_ID --output NEW_PARENT`
re-exports the current checkpoint of a specific campaign. Omit `--run-id` to
select the latest one. Use `status PATH` without root for a read-only check of
the plan, journal, hashes and raw evidence for completed blocks. Use
`report PATH` to repeat the checks and replace the generated HTML views. Reports
distinguish selection completion, instrument qualification and suite coverage.

To remove a completed setup:

```sh
sudo scripts/vela-bench uninstall
```

Uninstall requires a stopped/restored pilot, verifies ownership and removes
the account/group, disposable state and installed launcher/PAM/unit files.
It keeps pilot evidence and the ownership record under `/var/lib/vela-benchmark`,
other benchmark result archives and normal system logs. It never promises
zero traces. A later setup can reuse that explicitly uninstalled evidence
directory while provisioning a new account and installation identity.

The mechanisms follow the systemd documentation for
[PAM and filesystem namespaces](https://www.freedesktop.org/software/systemd/man/latest/systemd.exec.html),
[per-user managers/runtime](https://www.freedesktop.org/software/systemd/man/latest/pam_systemd.html)
and [display-manager seat integration](https://github.com/systemd/systemd/blob/main/docs/WRITING_DISPLAY_MANAGERS.md).
These references do not replace real-TTY validation of this implementation.

## Archives

`manifest.json`, `plan.json`, `check.json` and `events.jsonl` are canonical
preflight evidence. The immutable plan includes environment and suite-source
fingerprints. `blocks/check.json` is published atomically after evidence is
closed and synced, and records its hashes. A missing completion record means
interrupted work. Truncated journals, changed evidence and inconsistent
identities are rejected when opening an archive. These checks detect accidental
changes; they are not signatures or authenticity guarantees.

`summary.json` and `report.html` are derived offline. The main HTML report
uses inline styles, escaped observed text and no scripts, network assets
or server. P5 also generates an [interactive companion](suite.md#read-and-compare-archives)
with an embedded script for exploring individual blocks and exporting CSV.
Preflight success is separate from full-suite completion. Every preflight report states
that it contains no performance measurements. Calibration and exercise campaigns use their separate checkpoint/export
schemas. Historical P2 client-only exports preserve their original independent
block statistics. [Comparisons across releases](suite.md#read-and-compare-archives)
require compatible P5 execution campaigns and rechecked evidence.

## Presentation diagnostic

Build the optional helper with `VELA_BUILD_TOOLS=ON`:

```sh
cmake --build build --target vela-bench-probe
build/tools/vela-bench-probe --frames 120 --timeout 10 > probe.jsonl
build/tools/vela-bench-probe --frames 12 --delay-ms 150 --timeout 10 > delayed.jsonl
```

These commands open an animated window in the selected Wayland session.
The client uses standard xdg-shell, SHM and `presentation-time` v1, records
the advertised presentation clock, each submission, presented/discarded
feedback, refresh/sequence/flags, receipt times and completion counts.
Buffers are reused only after release. Missing protocols, incomplete
feedback and timeouts produce a nonzero exit status; a stalled startup is
bounded too. A deadline can leave a partial JSONL stream without a summary.

`--delay-ms` inserts a known **client CPU sleep** and records its actual
duration. It is an instrument control, not the B3 slow-GPU workload.
Submission-to-presentation evidence is not input-to-presentation or optical
latency. Frame callbacks pace submissions; they are not used as presentation
timestamps. This diagnostic does not qualify capture, native shell motion,
physical-display timing or any of the five benchmark families. Headless
tests verify protocol handling only.

## Tests

Static-analysis checks retain the full benchmark sources. Narrow `NOSONAR`
annotations identify false positives from the agentic-workflow rules S8705 and
S8707: this is an operator-invoked local CLI, with deliberately chosen input and
output paths, not an LLM tool or server endpoint. The five reviewed S8707 sinks
use line-local annotations; the security analyzer does not honor the Python
rule-specific form for these findings. The namespace-isolation check reconstructs
the synthetic fixture from the bounded run ID and requires it to match saved
state before any namespace query. It neither tests personal files nor exposes
a file-existence API, and needs no S6549 suppression. Other annotations identify
the password-lock status label and temporary-directory constants used only for
namespace containment comparisons. The S6350 annotation on the fixed-operation
executor documents its root-owned state and freshly verified NSS identity
boundary; it is not a command RPC. A real harmless child-process fixture verifies
that metacharacters remain literal arguments without a shell. Privileged state is still validated: owned
installation files come from a fixed allowlist, fixture paths are reconstructed
from bounded run IDs, VT numbers and dwell times are bounded, and corpus images
use reconstructed filenames with symlinks refused. CPU regressions exercise
those boundaries without accounts, host services, devices or TTY takeover.

### Autonomous development checks

Run development checks directly from the ordinary desktop, unprivileged:

```sh
scripts/vela-bench-selftest --build build-native-displays
scripts/vela-bench-selftest --build build-native-displays --suite full
scripts/vela-bench-selftest --case controls-vela
```

The default `quick` selection builds the native instruments, runs CPU tests,
then exercises actual systemd transient completion/cleanup, authentication
quiescence, interrupted recovery and timeout cleanup using unique disposable user services.
It also verifies `manager`/`manager-early` handling, refusal of interactive
sessions before takeover, and release of both a PAM session and a compositor
service outside the display-manager cgroup. Logind identity is an explicit
fixture; service liveness and stop results come from actual systemd units.
It runs both fixed presentation probes and all three input/capture controls
on private Vela and KWin, followed by P3 motion on both. P0 and P3 use the
production controllers, native capture workers and real user-manager services;
their unit-stop and state replies are not simulated. Input uses explicit
virtual-protocol fixtures. Unit environments are set per service; the operator's
manager environment and personal display/session are untouched.
The additional `controls-vela-sync-test` case repeats the five Vela controls
using the production environment constructor with both fixed switches. It
checks the actual compositor environment, its native scanout-policy reply and
the GPU-wait startup log. Run it alone with
`scripts/vela-bench-selftest --case controls-vela-sync-test`.

The full selection also runs the complete P2 slow-apps controller in that
diagnostic profile, including both delayed-producer synchronization modes and
CPU/GPU contention. Run just that regression with:

```sh
scripts/vela-bench-selftest --suite full --case p2-slow-apps-vela-sync-test
```

Loaded explicit/implicit motion keeps all 30 warm-up and 600 measured frames
but allows 170 seconds, equally for both desktops and runtime profiles. At
150 ms per GPU job, a compositor waiting on the producer can legitimately
exceed the old 55-second limit; its slow frames remain in the results.
The producer has a 230-second native watchdog and a 240-second service limit
covering startup, input, motion and shutdown. Other motion retains its
55-second deadline, and the overall pilot/campaign watchdogs remain bounded.
Incomplete feedback or expiry still fails the block; verified restoration
allows later blocks to continue. The sample specification and metric formulas
are unchanged, so historical archives remain readable.

This requires the updated native `vela-slowgpu` as well as the Python launcher.
Build it unprivileged, then refresh the installed instruments before the next
physical run (substitute your build directory):

```sh
cmake --build build-native-displays --target vela-slowgpu
sudo scripts/vela-bench setup --update --tools-dir build-native-displays/tools
```

The slow-apps preflight rejects an older producer before taking over the
desktop. `run-all` refreshes launcher code; it does not build native tools.

`full` adds neutral P2 probes, the P2 slow-apps controller and the remaining
P3 phases on both desktops, full toolkit scaling, native window interactions
and all five private-slice B5 workloads. These fixtures have different
accounting and input boundaries from the physical path. For repeated runs,
see [the private Wayland lab](suite.md#private-wayland-lab).

The first quick pass before the incremental-build step took about
110 seconds on the development machine. Timings are development turnaround,
not benchmark results. `--suite systemd` runs CPU and actual user-manager
regressions without a build or GPU. `--list` previews the selected cases;
repeat `--case NAME` to rerun only affected cases. Native cases retain the
incremental-build step. Full-only cases require `--suite full`.

Each run creates a new `benchmark-results/selftest-*` directory with a
checkpointed `summary.json`, per-case logs, available original captures and
source/binary hashes. Independent cases continue after failures. A failure,
timeout, source change during the run or capability skip makes the final result unsuccessful; no absent
dependency silently counts as a pass. Deadlines terminate the owned process
groups and private slices. Each graphical controller runs in its own scope in
that slice, so descendants using a new process group remain contained along
with the separate instrument services. Scope stop has a three-second deadline.
Each graphical case also has a private bus and short runtime path in `/tmp`,
independent of the operator's bus and the checkout path length.
No setup refresh, root password or TTY
switch is required. KWin, a running user manager, a configured native build
and its normal development dependencies must be available for `quick`/`full`.
The `Benchmark lifecycle` CI workflow independently repeats the real systemd
instrument and quiescence regressions on an ephemeral Ubuntu runner.

These checks do not qualify physical evdev grabs/uinput, PAM/logind UID
isolation, DRM/VT switching, monitor/brightness/power restoration or comparative
performance. Current physical-candidate acceptance still requires the TTY
runner. Run `quick` before requesting another physical acceptance run; use
`full` after changing a workload controller. Evidence from this development
workflow is never accepted as a successful physical campaign block.

The individual coordinator tests use temporary directories and mocked host inventory:

```sh
PYTHONPATH=benchmarks python3 -m unittest discover -s benchmarks/tests -v
ctest --test-dir build -R '^(benchmark-core|benchmark-probe-cli|benchmark-probe-flush)$' --output-on-failure
ctest --test-dir build -R '^functional-benchmark-probe$' --output-on-failure
ctest --test-dir build -R '^benchmark-plasma-integration$' --output-on-failure
```

The CTest core entry is registered when building with `VELA_BUILD_TOOLS=ON`,
which requires Python 3.13+. The native CLI suite needs
the compiled helper but no GPU; it includes a connected, silent socket to
test startup deadlines without a desktop. The functional suite starts an
isolated headless Vela with a real Vulkan GPU and checks feedback identity,
clock ordering, a known 150 ms client delay, raw F24 input mapping through
the isolated test transport, output apply/read-back and captured frame IDs.
The test transport does not qualify kernel uinput injection. An isolated
KWin virtual session also passed native output query/apply and ScreenShot2
capture/marker decoding during development. GPU unavailability is a skip,
not a pass. None of these tests switches the operator's desktop session.

The optional Plasma integration entry starts a real KWin virtual compositor
on a private bus with a disposable HOME/runtime and a custom socket name.
It checks missing `WAYLAND_DISPLAY`, peer identity, rejection of foreign and
ambiguous listeners, Python preflight and native KScreen output queries.
Only NSS and the user-manager query/privilege-drop boundary are fixtures;
KWin, DBus and socket operations are real. It proves neither the physical
greeter's logind/PAM state nor hardware takeover/restoration. To keep its
JSON evidence locally, run unprivileged:

```sh
python3 benchmarks/tests/plasma_integration.py build-native-displays/tools/vela-bench-desktop benchmark-results/plasma-preflight-selftest/real-kwin.json
```

`benchmark-plasma-scaling-integration` runs the production 25-case P4 controller
on a private KWin with disposable HOME/runtime/bus. It reads effective/default
KWin shortcuts, reproduces the wrong top-tiling stimulus, and verifies corrected
maximize/restore, original captures, offline pixel audits and scale restoration.
Input is an explicit D-Bus action fixture; pointer parking is a no-op because
KWin captures exclude the pointer. The virtual output's uncontrollable VRR policy
is retained. This does not qualify kernel uinput or physical hardware controls.
It requires PyGObject in addition to KWin and the native tools:

```sh
ctest --test-dir build-native-displays -R '^benchmark-plasma-scaling-integration$' --output-on-failure
```

The window-resource integration tests run the production asynchronous
`window-interaction` condition, its 24-action native transcript, raw audit and
owned-process/device cleanup on both private compositors. Vela uses virtual
keyboard input; KWin uses its verified default D-Bus action. Root transport and
CPU/PSS counters are explicit fixtures: these tests provide functional evidence,
not physical resource values or kernel uinput qualification. No capture is used:

```sh
ctest --test-dir build-native-displays -R '^benchmark-(plasma-)?resource-interaction-integration$' --output-on-failure
```

`benchmark-input-cli` links the production C parser to an event sink, replacing
only the UID checks and uinput boundary in a test executable. It verifies the
actual Meta/PageUp versus Meta/Up/Down event sequences, release order, timestamps
and rejection outside desktop mode. It runs unprivileged without a kernel
input device; the fixture executable is not installed as an instrument.

Account/session tests simulate NSS, system commands and process inventories;
they exercise real profile files only inside temporary test directories.
They cover ownership/TTY guards, fresh profiles, state transitions, concurrent
operation rejection, restoration failures, reboot handling, uninstall, hardware read-back and
monitor replacement, input/capture rejection, sensitivity/A-A acceptance,
fault signal ownership and campaign checkpoint/resume/export integrity.
Optional `systemd-analyze verify` checks the generated unit syntax. If missing
or denied socket options by a sandbox, that check is explicitly skipped and
must be rerun outside that restriction. A passing static check does not open
PAM sessions or qualify a real seat.

All new supervised desktop sessions exclusively grab physical evdev keyboard,
mouse, touchpad and touchscreen devices before launching either desktop. Other
pre-existing virtual input devices are grabbed too. The suite's subsequently
created BUS_VIRTUAL instruments remain available for automated actions. Input
descriptors belong to the root worker, are not inherited by commands, and the
kernel releases their grabs when they close, including after a worker crash.
`Ctrl+Alt+Esc` on a grabbed keyboard terminates that worker and starts PID 1's
normal recovery. Input hotplug is scanned every half second; newly discovered
devices are grabbed where possible and the entire block is invalidated, since
events before acquisition can race. No input contents are archived; evidence
contains device identities and a discarded-event count.

Before each desktop starts, its disposable profile receives the same transparent
Xcursor theme for standard pointer, text, move, resize and busy shapes. Both the
session and user-manager environments select it; KDE's cursor configuration
selects it as well. The pointer still participates in the intended synthetic
interactions, so invisibility alone does not prevent tooltips: scaling also uses
the safe parking point above. Personal cursor settings, udev rules and device
permissions are untouched. Profile cleanup removes the theme. The archive records
the input policy, profile setup and descriptor release. CPU tests cover partial
grab failure, topology changes, emergency abort and descriptor cleanup; real
libXcursor decodes the generated transparent pixel at every tested scale. Actual
kernel grabs and physical restoration still require real-TTY acceptance.

An explicit user-manager integration test reproduces start limiting across
clean stops with harmless `true` units and verifies recovery. A separate
failed `false` unit verifies that an existing failure is not reset. It uses
fresh transient unit names and retains a D-Bus reference across stops; every
unit is stopped and released afterwards. Only the unit name and system/user
manager boundary are substituted. It does not touch the display manager,
PAM, TTYs or hardware. The same test freezes a TERM-ignoring temporary process,
forces its stop deadline, reproduces the occupied session-name error and
verifies that release permits a new service with that same name. It requires
PyGObject and a running user manager:

```sh
python3 benchmarks/tests/manager_integration.py benchmark-results/manager-recovery-selftest/evidence.json
```

The quiescence regression runs the production control path against disposable
user-manager `sleep` services. It verifies actual D-Bus condition data, failed
activation before masking, thaw/stop ordering, and recovery both for an opening
login and an interruption after SIGSTOP. Only unit identity, unit-file publication
and the system/user bus boundary are substituted. It needs a running user manager
and runs unprivileged, without accessing the real display manager, PAM, a TTY or
physical input:

```sh
python3 benchmarks/tests/quiescence_integration.py
```

The alias reservation regression uses private randomized user templates running
only `/usr/bin/true`. It reproduces misleading canonical mask state through an
alias, applies the production reservation logic and verifies both names reject
activation. It cleans up its own units afterwards and requires PyGObject and a
running user manager. Run unprivileged; it does not address physical TTYs,
gettys, desktop sessions or system services:

```sh
python3 benchmarks/tests/vt_integration.py
```

The resource transport integration starts a randomized user service that only
reports its PID and sleeps for three seconds. It verifies the live waiting
client, separate workload cgroup, exact transport identity, PSS separation and
raw metric recomputation. Only those two owned PIDs are inventoried. The
root-controller cgroup case is covered by CPU fixtures; this unprivileged test
uses the caller's user manager and does not qualify physical session resources:

```sh
python3 benchmarks/tests/resource_integration.py
```
