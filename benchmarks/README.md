# Vela benchmark campaigns

The benchmark runner validates whether a local machine can run isolated Vela
and Plasma Wayland sessions, acquire input and presentation evidence, and
restore the machine after normal exit, a worker crash or a hung benchmark
session (P0). It supports deterministic campaign planning, preflight archives,
checkpoint/resume execution and offline reports (P1), fixed native Wayland
client measurements (P2), coarse native desktop observations (P3), and
fractional scaling and session resource measurements (P4).

## Preview, planning and setup

Run these commands from the checkout. Previews, checks and plans do not change
the host.

```sh
scripts/vela-bench phases
scripts/vela-bench check
scripts/vela-bench plan --fast
scripts/vela-bench run --phase check
scripts/vela-bench setup --dry-run
scripts/vela-bench session-test --dry-run
scripts/vela-bench qualify --dry-run --target vela --target plasma
```

`benchmarks/campaigns/default.toml` provides the default schema-1 campaign
policy (primary output, native resolution, highest common fixed refresh,
scale 1.0, 100% hardware brightness and performance power profile). `plan`
schedules three independent repetitions per selected measurement phase and
target by default, or one with `--fast`, rotating target order from the seed.
Missing explicitly requested targets fail before takeover. `run --phase check`
writes a private, hash-verified preflight archive and self-contained offline
`report.html`; `status ARCHIVE`, `report ARCHIVE` and `compare LEFT RIGHT`
validate archives and report metadata differences without claiming performance
results.

The standalone tool uses Python 3.11 or newer and systemd/logind on seat0.
Setup requires the Arch-style `system-login` PAM stack with `pam_systemd`.
It creates a locked, unprivileged `vela-benchmark` account with an owned,
disposable profile and two supervised systemd units. The installed launcher
and its sources are root-owned and hash-checked. Setup does not install
packages, change password authentication, or grant sudoers or polkit access.

```sh
sudo scripts/vela-bench setup
```

`sudo scripts/vela-bench setup` runs the checkout's Python code as root before
checking or refreshing the installed launcher. Run setup only from a trusted
checkout and native build directory that other users cannot modify.

For presentation, input and controlled display qualification, build and
install the four native tools. The input helper uses libevdev, and the desktop
adapter uses Qt 6 and KF6 Screen. Replace `build` with your configured build
directory.

```sh
cmake --build build --target vela-bench-probe vela-bench-input vela-bench-desktop vela-screen-dump
sudo scripts/vela-bench setup --tools-dir build/tools
```

Controlled runs need an active Plasma Login or SDDM Wayland greeter,
`powerprofilesctl` with a performance profile, and verified hardware brightness
control through an internal backlight or `ddcutil`. The Vela output adapter uses
`wlr-randr`. Input calibration and fault checks require `/dev/uinput`; the
worker requires access to the physical seat's evdev devices for input
isolation. Unavailable instruments and unsupported hardware stop the affected
run. The tool does not silently choose another display mode or capture backend.

Rerun setup after changing the checkout or rebuilding instruments. Setup
refreshes owned code and units while retaining the account, PAM configuration
and evidence. A partially interrupted owned update requires the same source
to resume. The installed recovery command can still run when the checkout
and the installed launcher differ.

## Run a pilot

Log out of personal graphical sessions and log in to a local, active TTY on
seat0. The display manager may remain at the login screen. Read the takeover
notice and type `START` to authorize the session changes.

```sh
sudo scripts/vela-bench session-test --target vela --target plasma
sudo scripts/vela-bench session-test --target vela --target plasma --calibrate
```

The basic pilot validates the full session and detached user manager under
the reserved UID. It checks a synthetic isolation fixture in both process trees
and refreshes the benchmark profile between desktops. `--probe` adds neutral
presentation controls with and without a fixed client CPU delay.
`--conditions` applies and verifies primary-only, native fixed-refresh,
scale-1 output, hardware brightness and performance power conditions.
`--calibrate` enables both flags and checks F24 delivery, capture off and on,
a known 40 ms client delay, and UID-wide CPU accounting during the control.
Capture evidence verifies coarse visible state without estimating frame-level
desktop motion.

Physical keyboard and pointer input is isolated while the pilot owns the
desktop. The worker monitors input hotplug and permits emergency recovery with
**Ctrl+Alt+Esc**. From an independent authorized console the printed
`systemctl stop` command cancels the supervised unit. Systemd invokes
restoration even after worker crash or expiry of its runtime deadline.

The coordinator writes `benchmark-results/pilot-RUN_ID/summary.json` and an
offline HTML report. `--output` chooses the parent directory. To export the
latest pilot again, pass a fresh parent directory with
`sudo scripts/vela-bench pilot-report --output NEW_PARENT` (re-export refuses
to overwrite an existing `pilot-RUN_ID` directory). Original evidence stays
under `/var/lib/vela-benchmark/pilots/`.

## Qualify P0 and exercise P1 campaigns

```sh
sudo scripts/vela-bench qualify --target vela --target plasma
sudo scripts/vela-bench run --phase calibrate --target vela --target plasma
sudo scripts/vela-bench run --exercise --phase motion --phase overhead --fast
```

`qualify` runs four independent blocks per target under the resumable campaign
executor (`--case all|calibration|crash|hang`, `--seed`, `--resume`,
`--output`): two fresh-profile calibrations establish A/A repeatability,
followed by a deliberate worker crash and a hung reserved UID that exercise
PID 1 recovery and uinput cleanup.

`run --exercise` executes scheduled measurement-phase slots (`responsiveness`,
`motion`, `slow-apps`, `scaling`, `overhead`) using the fixed
`p1-instrument-controls-v1` control workload — three complete repetitions per
target by default, or one with `--fast`. Each block runs in a fresh isolated
session after verifying immutable campaign bindings and frozen hardware
conditions (`conditions.json`), and publishes a `block-workload.json` receipt
only after all controls finish. Without `--exercise`, `run` measures the
selected P2 and P4 phases. The default campaign selects all five.
Use `observe` separately for P3.

Completed blocks are hash-verified and retained byte-for-byte by `--resume`;
incomplete or failed attempts restart with fresh sessions and profiles, while
changed installed versions, environment, selection, mode, seed or hardware
conditions refuse resume. A failed block whose restoration, hardware state and
reserved-UID teardown are fully verified is retained while later independent
blocks continue; cancellation, incomplete recovery or integrity errors stop the
campaign immediately. Ctrl+Alt+Esc also stops fault qualification after
supervised restoration. Campaign journals keep boot IDs so a resume can
preserve the order of events across a restart.

Finished campaigns export a hash-verified bundle under
`benchmark-results/campaign-RUN_ID/` with `summary.json`, `manifest.json`,
`report.html`, the campaign journal, attempt records and raw pilot evidence.
A resumed campaign exports to `campaign-RUN_ID-r2/` on the second invocation,
and increments the suffix on later resumes. Earlier exports remain available.
Raw evidence for prior attempts lives under `attempts/` alongside the attempt
records. The export is private to the operator and is published atomically.
`sudo scripts/vela-bench campaign-report --run-id RUN_ID --output NEW_PARENT`
re-exports the current checkpoint of a specific campaign. Omit `--run-id` to
select the latest one. `scripts/vela-bench status` and `report` verify the
exported plan, journal, hashes and raw evidence for completed blocks. Skip-free
fixture tests and private compositor tests complement a physical TTY run.

## Measure native Wayland clients (P2)

Use the same local TTY and instruments as P0. Build the CPU and GPU load
helpers before selecting `slow-apps`. The latter requires a build configured
with `VELA_BUILD_GPU_TEST_TOOLS=ON`, Vulkan, GBM and DRM.

```sh
cmake --build build --target vela-bench-cpuload vela-slowgpu
sudo scripts/vela-bench setup --update --tools-dir build/tools
scripts/vela-bench plan --phase responsiveness --phase motion --phase slow-apps --fast
sudo scripts/vela-bench run --phase responsiveness --phase motion --phase slow-apps --fast
```

Select any subset of the three P2 phases. `--fast` selects one repetition per
target with the full sample budget. Omit it for three repetitions. Use the same
phase, target and profile selections to resume an interrupted campaign.

| Phase | Evidence |
| --- | --- |
| `responsiveness` | 105 native input actions, including five warm-up actions. Reports software injection-to-presentation bounds. |
| `motion` | 630 native animation submissions, including 30 warm-up submissions. Reports presentation intervals, drops and gaps. |
| `slow-apps` | A fresh control for each of four loads. Measures input and motion with an explicit or implicit 150 ms delayed GPU producer, pinned CPU contention or GPU compute contention. |

The producer calibrates using Vulkan timestamps before exposing its surface.
P2 v4 verifies that the exported acquire sync file is pending after the client
flushes the Wayland commit. The compositor's processing time is outside this
observation. Preflight rejects older helpers that lack the required evidence or
contention deadline. Load evidence verifies measured windows, sustained work,
device and UID identity, and cleanup. Offline reports retain independent block
statistics and audit historical P2 evidence against its recorded revision. Its measurements cover native clients and software
timestamps. Desktop interactions, optical latency and performance comparisons
between archives are outside P2.

Use `--vela-sync-test` to run a distinct Vela diagnostic profile with
`VELA_SCANOUT=0` and `VELA_READY_WAIT=0`. The plan, resume and export checks
bind results to the selected profile. Plasma uses its normal profile.

## Observe native desktop interactions (P3)

P3 (`p3-desktop-observation-v7`) runs fixed launcher, window and workspace actions inside isolated Vela and
Plasma Wayland sessions, using full-output PNGs, native configure/focus streams
and kernel input receipts to bound coarse visible response and stability.
Frame-level motion cadence and optical latency are outside this method.

Build `vela-bench-scene` alongside the P0/P2 instruments and refresh setup
before running `observe`:

```sh
cmake --build build --target vela-bench-probe vela-bench-input vela-bench-desktop vela-screen-dump vela-bench-scene vela-bench-cpuload vela-slowgpu
sudo scripts/vela-bench setup --update --tools-dir build/tools
scripts/vela-bench observe --dry-run --target vela --target plasma --fast
sudo scripts/vela-bench observe --target vela --target plasma --fast
```

The controller bounds visible response between the last capture before
the change and the first capture that shows it. It checks launcher and menu
tiles together with native focus events. For drag and resize it tracks the
identified window's position or size from the button press. For restore it
verifies the maximized window first and measures from the restore shortcut.
The panel test reports missing observations when there are too few samples
to determine a pause or repeat count. Each loaded sequence uses one scene
across launcher open, close and drag. Paired effects subtract the control
interval from the loaded interval (`loaded_minus_control_bounds`).

P3 observes at scale 1 only. Its markers and resize grips are physical-pixel
patterns, and the audit refuses a scene that reports another device pixel
ratio; fractional scaling is outside this method.

Select any subset of `responsiveness`, `motion` and `slow-apps` with `--phase`
(defaults to all three; `--fast` runs one repetition per target, omitting it
runs three). `--resume RUN_ID` and `--vela-sync-test` work as in P2.

| Phase | Evidence |
| --- | --- |
| `responsiveness` | Six launcher open/close cycles (`launcher-0` warm-up), launcher search and verified app launch receipt, show-desktop hide/restore, held Alt+Tab focus exchange and native window menu open/close. |
| `motion` | Identified window drag and resize along fixed physical paths, panel open and close, snap left and right, maximize and restore, and a round trip between two workspaces. |
| `slow-apps` | Four fresh control/loaded pairs (explicit and implicit 150 ms delayed GPU producers with `--desktop-load`, pinned CPU contention and GPU compute contention), each exercising launcher open/close and window drag (24 sequences per desktop and repetition). |

For Vela motion tests, the controller prepares both workspaces in the
disposable profile before login. The adapter only queries them. It records
whether the compositor exposes stable IDs or positional indices. On Plasma
the adapter checks the D-Bus owner and the ID returned by KWin before removing
an extra workspace it created. Cleanup verifies the initial topology.

Use the same tool build for every repetition. Earlier development archives
with different P3 workload identities cannot resume as v7. P0–P2 workflows
remain available independently.

## Measure scaling and session resources (P4)

Use the [P0 setup](#preview-planning-and-setup) and build the P4 instruments
from the same checkout. The runner measures the installed desktop. Refresh
the instruments before starting a new campaign.

```sh
cmake --build build --target vela-bench-probe vela-bench-input vela-bench-desktop vela-screen-dump vela-pattern vela-bench-corpus
sudo scripts/vela-bench setup --tools-dir build/tools
scripts/vela-bench plan --phase scaling --phase overhead --target vela --target plasma --fast
```

From an active local TTY after signing out of personal graphical sessions,
run the same selection.

```sh
sudo scripts/vela-bench run --phase scaling --phase overhead --target vela --target plasma --fast
```

This schedules four independent blocks with `p4-pattern-resources-v10`.
Omit `--fast` for twelve blocks with the same work per block. Select a
single phase by dropping the other `--phase` argument, or add P2 phases to
the same campaign. Changing tools or the workload version requires a fresh
campaign. Use `--resume RUN_ID` with the original selection to resume.
The reader still recognizes v3 through v9 archives. It rechecks the original
evidence and rejects summaries that rely on ambiguous energy readings,
incomplete window transitions or inconsistent process records. Run a fresh
campaign for the v10 checks that require new evidence, including the planned
Qt version and font hash.

### Scaling

The `scaling` phase captures a Wayland coordinate pattern at 100%, 125%,
150%, 175% and 200%. Each scale has five window states (opened, snapped
left, snapped right, maximized and restored), for 25 captures per block.
The controller checks monitor identities and mode availability before each
display change, including the return to scale 1. It checks the active VT
and input isolation before every shortcut and pointer movement. The pointer
parks halfway down the left edge even after repeated scale changes.

A restored window must first acknowledge maximization between the two
shortcuts. For toolkit clients the runner waits for the requested state
and at least 500 ms after the last configuration before capturing the frame
or sending another shortcut. A snapped window must span the work area on
the requested side.
The geometry check allows up to 72 logical pixels horizontally and 128
vertically for panels and decorations, plus two physical pixels for rounding.
The allowances never exceed 10% of output width or 40% of output height.

The offline audit checks pixels across the expected client buffer, excluding
rounded corners with a recorded allowance for the pixel grid. It counts
offscreen pixels separately, allowing up to two pixels of edge overhang.
It rejects a larger pattern continuing beyond the expected buffer, which
can indicate a capture from a previous window state.
Pixel differences are measured outcomes. Missing evidence, an unexpected
scale or capture backend, or failed restoration invalidates the block.

The `vela-bench-corpus` target builds the available applications below.
Each supported case adds another 25 captures, for up to 125 per block.

| Case | Build requirements in addition to the P0 tools |
| --- | --- |
| Qt Widgets on Wayland and Xwayland | Qt Widgets, Fontconfig and XCB |
| GTK on Wayland | GTK 4.12 or newer and Fontconfig |
| Inline HTML on Wayland | Qt WebEngineWidgets and the Qt Widgets case dependencies |

All cases use DejaVu Sans. The browser uses a sandbox and a fresh
memory-only profile. The Xwayland case records the desktop's default
coordinate mapping. Check the report for unsupported cases and their
reasons. The audit verifies the application, content and font identities,
checks marker geometry and regenerates each crop from the original output
PNG. The HTML report links the captures and unscaled crops for visual
inspection. It assigns no text quality score.

Allow space for 12 calibration PNGs, up to 125 scaling PNGs and 100 crops per block. Each
original has a 12 MiB limit. The runner checks for 24 MiB free before
takeover and checks the actual image size before each write, leaving
12 MiB for logs and recovery. Other processes can still consume that space.

### Session resources

The `overhead` phase requires the Qt Widgets client and DejaVu Sans even
when scaling is omitted. It also needs `/dev/uinput` for window actions.
It skips capture and instrument calibration, then measures idle, animation,
maximize/restore cycles, a fixed local hash workload and Qt table operations.
The [resource guide](resources.md) describes the work, timing and accounting
boundaries. Missing [energy readings](energy.md) leave CPU and memory
results usable.

## Recovery and removal

After an interrupted or failed restoration, run
`sudo scripts/vela-bench recover` from the local TTY before starting another
pilot. Recovery verifies configuration and monitor identities, including when
the greeter already has its original settings. An eligible native KScreen
rejection can trigger one recorded greeter restart. Recovery preserves
evidence of any unsuccessful attempt. If the evidence filesystem fills up,
the runner still attempts independent restoration steps and reports
incomplete recovery. Free space without removing the pilot directory and
retry `recover` before starting another run.

```sh
sudo scripts/vela-bench uninstall
```

Uninstall removes the owned setup resources after verifying that the account
is idle and restoration has completed. It retains pilot and qualification
evidence and exported reports.
