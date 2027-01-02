# Running the five-family suite

`desktop-suite-v1` runs the neutral client, native desktop actions, scaling
and resource workloads in one campaign. The public phases are
`responsiveness`, `motion`, `slow-apps`, `scaling` and `overhead`.
The physical adapters are Vela and Plasma Wayland. GNOME session discovery
alone does not qualify an adapter. Read the
[design and acceptance record](../docs/benchmark-suite.md) for the distinction
between implementation, virtual tests and physical qualification.

## Choose a run

| Purpose | Command | Environment |
| --- | --- | --- |
| Check installed sessions and inspect the schedule | `scripts/vela-bench check` and `scripts/vela-bench run-all --dry-run` | Python 3.11 or newer, ordinary shell |
| Test controllers, instruments, timeouts and cleanup | `scripts/vela-bench-selftest --suite full --build build` | Unprivileged development guest with a running systemd user manager |
| Repeat workloads on isolated virtual outputs | `scripts/vela-bench-lab --build build --output benchmark-results/virtual-01` | Same guest after a successful build, known limitations below |
| Collect an installed-desktop campaign | `sudo scripts/vela-bench run-all` | Provisioned dedicated machine, logged out, local text console |
| Rebuild the report and explorer | `scripts/vela-bench report FIRST` | An exported P5 campaign directory, offline |
| Compare installed releases after an external update | `scripts/vela-bench compare FIRST SECOND --target vela --output releases.html` | Two exported campaign directories, offline |

Do not run the physical procedure from a graphical terminal, SSH or an
unattended general-purpose workstation. It requires exclusive access to the
seat and can stop the display manager. Use the private lab for development
where the hardware prerequisites or administrator approval are absent.

## Prepare a physical machine

1. Read the [account and recovery contract](README.md#p0-account-and-session-pilot).
   The setup currently checks an Arch-style `system-login` PAM stack with
   systemd/logind. Confirm that the primary connector, fixed native display
   mode, brightness control, performance power profile and input devices
   meet the [controlled-session requirements](README.md).
2. Install the desired release of each desktop separately. Review session,
   package and executable identities using `check`. The suite never builds,
   upgrades or switches an installed target.
3. Build the instruments as an ordinary user in an already configured native
   build with `VELA_BUILD_TOOLS` and `VELA_BUILD_GPU_TEST_TOOLS` enabled.
   Include the Qt Widgets, GTK4, Qt WebEngine, Fontconfig, XCB and Xwayland
   fixtures and the fixed DejaVu Sans font for full coverage. The GPU producer
   needs Vulkan, libdrm, GBM and glslc.

```sh
cmake --build build --target vela-bench-probe vela-bench-input vela-bench-desktop \
    vela-screen-dump vela-pattern vela-slowgpu vela-bench-cpuload \
    vela-bench-scene vela-bench-corpus
scripts/vela-bench setup --dry-run --tools-dir build/tools
sudo scripts/vela-bench setup --tools-dir build/tools
scripts/vela-bench plan --target vela --target plasma --fast
scripts/vela-bench run-all --dry-run
```

For an existing managed installation use `setup --update --tools-dir build/tools`
when native instruments change. Review the generated account and service
changes before setup. Reserve disk space for original captures, evidence and
exports. Use a fresh output parent on a filesystem with enough free space.
A setup or instrument mismatch must be resolved before measuring.
For slow applications the preflight checks the GPU producer's timestamp
calibration support before taking the seat. A fresh calibration must still
succeed in the actual session. A tool accepting the command line alone does
not establish usable hardware or a valid workload.

## Start, monitor and recover

Sign out of graphical sessions. From a local TTY run one of these commands.

```sh
sudo scripts/vela-bench run-all --output benchmark-results
sudo scripts/vela-bench run --target vela --phase slow-apps --fast
```

The first command checks the managed installation, refreshes the owned
launcher, finishes pending recovery and runs all phases on the supported
installed targets. The second selects only B3 on Vela with the installed
launcher. Both use a single start acknowledgement. Read the displayed plan,
estimated duration and restoration notice before typing `START`. The
five-second countdown can be interrupted with Ctrl+C before the first block.
If `run-all` is recovering an earlier pilot, Ctrl+C lets recovery finish
and cancels the new run. Successful recovery then returns status 130.
Check any reported restoration errors before starting again.
Use `--yes` only for a previously approved dedicated machine. Neither command provisions
the account or installs packages during measurement.

| Phase | Independent sessions per desktop and repetition | Mandatory evidence |
| --- | ---: | --- |
| B1 responsiveness | 2 | Neutral input feedback and native launcher, switcher, menu, launch, hide and restore actions |
| B2 motion | 2 | Neutral animation feedback, dragging, launcher panel opening and closing, resize, snap, maximize, restore and workspace transitions |
| B3 slow-apps | 2 | Four control/load pairs for client input and motion, then controls and loaded launcher, close and drag actions |
| B4 scaling | 1 | Five scales × five states × pattern and four application backends, 125 conditions |
| B5 overhead | 1 | Idle, animation, interaction, local hash work and a local Qt application with progress checks |

Each block gets a fresh session. Capture-free overhead omits presentation
calibration. Targets rotate by seed and repetition. For two desktops the
default runs 48 blocks, with three independent repetitions per selection.
`--fast` runs 16 with the same per-block work. Resource and capture limits
are fixed. Separate `observe`, `qualify` and `run --exercise` invocations
remain available for diagnostics. They cannot complete the five-family matrix.

The local TTY launcher coordinates supervised workers outside each disposable
login. Each block restores the original greeter, VT and controlled settings
before the next one starts. This allows independent recovery and fresh
condition checks. The worker verifies fixed refresh during the P0 probes.
A mismatched frame fails that block. The next independent block can start
only after successful restoration checks. Archive verification repeats
the refresh check on the raw feedback.

Stay signed out until the campaign ends. The supervised
worker acquires a temporary idle inhibitor in the reserved user's session.
Vela confirms its runtime caffeine state and Plasma uses the session
ScreenSaver API. The helper records acquisition and release, and a missing
or changed owner invalidates the block. The operator's lock settings stay
unchanged. Private lab measurements omit this physical-session control.
The full selftest separately checks both real inhibitor protocols on private
outputs, including service identity and release. Run those checks alone
with `scripts/vela-bench-selftest --suite full --build build --case idle-vela --case idle-plasma`.
The tests use disposable user services and substitute the account envelope.
They do not qualify physical idle behavior.

Keep the run ID printed at startup. From another authorized console use
`status` for progress or `cancel` to request supervised cleanup. Wait for
restoration before resuming. The dedicated physical abort shortcut is
Ctrl+Alt+Esc. Inspect cleanup errors and use the recovery procedure before
returning the seat to service.

While the coordinator is running, `status RUN_ID` checks the execution
lock, plan and latest manifest. An `orphaned` result means the coordinator
exited without a final status. A worker can still own the seat. Cancellation
requires a live coordinator. Wait for worker shutdown, follow the recovery
instructions from status and verify restoration before resuming. Its provisional checkpoint count can lag a publication.
The JSON response has kind `campaign-progress` and omits performance data.
Both views show mode and repetition count. The current block, version,
attempt and time estimate refer to the start of that block.
This keeps repeated status checks from rereading every capture during a
measurement. Resume, final acceptance and export still verify the evidence.

```sh
sudo scripts/vela-bench status RUN_ID
sudo scripts/vela-bench cancel RUN_ID
sudo scripts/vela-bench resume RUN_ID --output benchmark-results
sudo scripts/vela-bench report RUN_ID --output recovered-results
```

Cancellation is tied to one execution. Previously accepted blocks survive.
Resume checks the original plan, instruments, identities, immutable conditions
and evidence hashes. Incomplete blocks get new attempts. A failed block may
yield to the next only after verified restoration. Changed tools or releases
require a new campaign. A completed block with an unavailable mandatory client
also requires a new campaign after resolving the missing capability.
An interrupted run returns 130, incomplete acceptance returns nonzero and
configuration or audit errors are reported separately. Use the privileged
`report RUN_ID` path to retry export after a storage or transfer error.
The coordinator verifies each completed block against its checkpoint.
An attempt log alone cannot certify completion. Rechecking all original
captures may take several minutes on slower storage. This check runs after
seat recovery, outside the per-block time budget.

## Read and compare archives

Keep each complete export, including `manifest.json`, `summary.json`, the
campaign plan, event journal, receipts, logs, original streams and captures.
The two HTML files are derived, offline views. Checkpoint hashes identify local
evidence changes. Keep an independently trusted copy when moving an archive.
Reports can contain account names, executable paths and captured windows.
Review before sharing them.

```sh
scripts/vela-bench status FIRST --json
scripts/vela-bench report FIRST
scripts/vela-bench compare FIRST SECOND --target vela --json --output releases.html
```

Replace `FIRST` and `SECOND` with the directory paths. With the standalone
package, use `vela-bench` in place of `scripts/vela-bench`.
Use `status FIRST --json` to verify an archive without writing to it.
The export writes both files automatically. Running `report` on an existing
directory checks the evidence again and replaces the two views there.
It needs no session, root privileges or new measurements. Each replacement
is atomic. If a write fails, retry the same command to refresh both views.
Keep personal annotations under a different filename.

- **report.html** opens without JavaScript. Start with the block count,
  environment and key findings, then follow B1–B5 to the charts and tables.
  Expand the coverage, measurement and audit sections for individual
  results, missing readings and links to original captures. Keep the
  archive together for these links. Print with large tables collapsed
  to keep the overview short.
- **explorer.html** runs locally in a browser with JavaScript enabled.
  Select a recording, move the percentile slider or jump to the longest
  presentation interval. Search by scenario, metric or unit and select
  a measurement to see the individual blocks. Plots of one scenario share
  a vertical scale. For an eligible pair, both desktops appear together and
  a checkbox hides the second one. A thin line identifies the second
  recording when visible. Frame traces align by interval number. **All**
  covers the longer recording, and the shorter trace ends at its last
  measured interval. The repetition selector
  affects the table and CSV. CSV includes every matching row across pages
  and preserves both endpoints of bounded measurements. Scalars occupy
  both columns. Empty cells indicate missing or withheld values.
  Every row has the campaign ID, also used in the file name.
  The exporter prefixes formula-like text with an apostrophe.

The [statistics guide](statistics.md#reading-the-visual-reports) explains
how findings are selected. An incomplete campaign still has tables and
coverage diagnostics. Ineligible pairs have no difference values or
joint plot. Fast mode labels its single pass. Preflight, calibration,
exercise and historical single-track reports retain their separate scope.

For release comparisons, collect FIRST, update the installed target outside
the suite and collect SECOND with the same phase selection, repetitions, seed,
hardware, profile, instruments and remaining targets. Preserve the earlier
export. `compare` reopens both archives and prints identity differences.
An unverified or changed environment, an unrelated target update, missing
coverage, a diagnostic profile or a different method prevents an unqualified
comparison. The inventory must identify versions for Qt, Wayland and
the graphics stack. A partial runtime inventory, even one shared by both
archives, cannot qualify a comparison. The report lists accepted blocks in
journal order, excluding earlier failed attempts. It warns if retries moved
a block. Different actual orders prevent release comparisons. For B3, keep the same pinned CPU set and Vulkan
queue families per method. Producer and contention queues may differ.
For B5, the observed local workload method, Qt version and font digest
must agree across repetitions and desktops, with the B4 application
inventory when present, and across the archives being compared.
KScreen can renumber modes between queries. The comparison uses the active
resolution and refresh, the physical mode inventory and output settings.
Raw IDs remain available in the evidence. A missing or ambiguous active mode
prevents comparison.
The terminal groups missing cases and statistics by reason with an
example. Use `--json` or `--output` to see individual gaps and inspect
the other target’s coverage. Preflight archives support inventory differences only.
When both individual campaigns are eligible but conditions differ,
`compare` can display independent observations side by side. The report
labels the mismatch, names the changed conditions and withholds changes.
In JSON, the conditions are under `condition_changes` and these separate
snapshots are under `observations`. Only `metrics` contains matched pairs.
Eligible comparisons start with the findings and a **What changed** table.
Read its note about chance before treating a single case as a regression.

### System activity

The audit trail records block order and system conditions. The TTY worker
samples before launching the desktop, before the observation period, just
before the workload and immediately after it. This separates startup and
calibration from measurement. In the private lab, two samples bracket each
entire session including startup and teardown. No extra sampling loop runs
inside a timed workload. A guest reports its own counters only.

The `linux-block-activity-v1` record contains the following context.

- The one-minute load average and the ten-second CPU
  [pressure average](https://docs.kernel.org/accounting/psi.html) can
  include preceding work. The latter is the percentage of time at least
  one task was waiting for CPU time.
- Differences of the first eight aggregate CPU counters in
  [proc/stat](https://docs.kernel.org/filesystems/proc.html) give fractions
  across all logical CPUs. Execution includes user, nice, system and interrupt
  time. Stolen time is separate. If any counter decreases or the denominator
  vanishes, both derived values are unavailable. These system-wide values
  include the workload and background tasks. They cannot isolate the cost of
  a desktop or replace B5's per-account and per-slice accounting.
- Up to 16 [kernel thermal zones](https://github.com/torvalds/linux/blob/master/Documentation/ABI/testing/sysfs-class-thermal)
  are read in name order. Each zone retains its kernel label and reading in
  millidegrees Celsius. The report shows degrees Celsius and the number of
  omitted zones. Missing sensors stay unavailable. A zone is not necessarily
  a CPU sensor. The readings alone cannot establish throttling.

The record includes the monotonic boundaries of each read. A busy machine
remains visible in the report. The runner does not stop background services,
wait for a preferred reading or discard a block because of these observations.
Older exports without this method have no system activity table.

### Coverage and statistics

Read execution and scientific coverage independently.

- `execution_complete` tracks whether every block reached a terminal
  measurement outcome. It can be true with a failed block.
- `selection_complete` requires every primary scenario in the selection.
  `full_suite_complete` also requires all five families. Inspect
  `case_status` and `valid_repetitions` for each target, phase and condition.
- `replicated_selection` distinguishes a normal repeated matrix from a single
  fast repetition. Optional unsupported sources stay visible. Missing GPU
  counters or energy values must never be treated as zero.
- `performance_comparison_available` requires compatible measured rows.
  A descriptive difference does not establish a regression. The sign is
  Vela minus Plasma within one campaign and SECOND minus FIRST across archives.

Each [statistical series](statistics.md) preserves independent block values,
their median and range. Reporting a p95 requires at least 100 observations
in every distribution used for that value.
Five interactions within a block do not provide five independent runs.
A range with one observation has no between-run uncertainty estimate.
Interval differences use opposing endpoints. Relative changes are suppressed
for signed effects, counts, interval observations and near-zero baselines.
Use the paired B3 differences to separate achieved load from foreground
response. Check the [desktop observation bounds](desktop-observation.md),
[resource accounting boundary](resources.md) and [energy source scope](energy.md)
before interpreting results. There is no combined score.

## Private Wayland lab

Use a dedicated Linux guest with a running user manager, KWin, Plasma,
`kactivitymanagerd`, `dbus-run-session`, `setpriv`, a native Vela build and the
graphics dependencies above. The selftest builds the native targets. For
Venus, verify the guest Vulkan device and DMA-BUF support before starting.
A private lab run uses only existing binaries. It creates a new output directory.

```sh
scripts/vela-bench-selftest --build build --suite full
scripts/vela-bench-lab --plan --fast
scripts/vela-bench-lab --build build --output benchmark-results/virtual-01 --seed 0
scripts/vela-bench-lab --audit benchmark-results/virtual-01
scripts/vela-bench-lab --build build --resume benchmark-results/virtual-01
```

The lab and graphical self-tests start each controller's private session
bus with a disposable home and XDG directories. The controller inherits
neither the operator's display nor the user manager's bus address. Scope
management and cleanup still use the real user manager in the guest.

Use `--target vela --phase slow-apps` for a focused run. One separate control
session precedes the first selected workload of each desktop and repetition.
The full two-desktop lab has 54 sessions, or 18 with `--fast`. These counts
include six or two independent control sessions. Only run one lab at a time
in a guest. Reopening checks plan identity, per-attempt digests and raw
evidence, then recomputes the statistics. Within each desktop it also checks
the B3 CPU and Vulkan queue selection per track, B4 toolkit inventory and
the B5 local application method, Qt version and font identity across
repetitions and resumed blocks. Unsuccessful attempts retain their
logs. Resume uses the original identity and selection. There is no automatic
retry of a passed workload. Press Ctrl+C during a workload to stop the
private session. The lab records an `interrupted` event, writes the partial
report and exits with status 130. Use `--resume` to retry the interrupted
block and any remaining work while preserving verified checkpoints.
If all checkpoints exist and a required capability was unsupported,
`--resume` rebuilds the limited report without launching another desktop
and returns a nonzero status.

Inspect `report.html`, `summary.json`, `plan.json` and
`BLOCK/attempt-N/evidence/`. In each evidence directory, `renderer.json`
identifies the compositor through the Vela startup log or KWin's private
support information when available. Read this separately from the workload's
Vulkan device. A guest may expose one GPU through both VirGL and Venus.
The lab uses headless Vela and virtual KWin with
different fixture input protocols, private buses, transient user services
and virtual presentation clocks. CPU contention uses at most two workers.
B5 covers a private user slice with the controller and clients. Both resource
runs use `NoNewPrivileges` which can affect scheduling. Guest counters omit
host GPU work and shared services. A virtual result can show a reproducible
within-guest symptom. It cannot certify physical input, scanout, power,
PAM/VT or desktop restoration, or rank the installed desktops.
`virtual_matrix_complete` records this separate success criterion.
`physical_acceptance`, `full_suite_complete` and
`performance_comparison_available` always remain false in lab reports.

Read motion gaps as intervals between the client's `wp_presentation`
timestamps. A virtual backend can timestamp an update near output commit
while Vela separately simulates delivery on its own vblank grid. The two
intervals differ whenever the distance between those events changes.
For example, at 144 Hz a 10.5 ms interval crosses the 1.5-period threshold.
At 120 Hz the same interval falls below it. Check the actual distribution,
refresh rate, discards and workload duration before drawing conclusions
from the gap count. The private lab does not observe scanout.

### Isolated sensitivity check

Run the same neutral workloads in two distinct private profiles to check
whether the instrument can see an induced wait. Keep their results separate.

```sh
scripts/vela-bench-lab --target vela --client-only --phase slow-apps --build build --output benchmark-results/control
scripts/vela-bench-lab --target vela --client-only --phase slow-apps --build build --output benchmark-results/sensitivity --vela-sync-test
```

The second command checks the compositor settings and startup log before
sampling. It applies both `VELA_SCANOUT=0` and `VELA_READY_WAIT=0`.
This deliberately different profile cannot isolate the effect of either
switch on its own. It is excluded from the standard matrix.
