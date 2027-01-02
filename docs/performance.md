# Performance claims and reproduction

This page records Vela's published measurements and explains how to measure memory use, frame timing and visual quality.

The [automated benchmark suite design](benchmark-suite.md) proposes one
unattended campaign for desktop comparisons and Vela-version regressions.
It covers responsiveness, motion, slow applications, fractional scaling and
desktop overhead. P0 instrument and recovery qualification passed on the
initial Vela/Plasma machine on 2026-10-22, including independent calibrations,
coarse capture and crash/hang recovery with verified hardware restoration.
The common campaign executor and checkpoint/resume are implemented, with
an instrument-only `--exercise` mode for phase/repetition acceptance. P1's
campaign-core acceptance also passed on that setup on 2026-10-22: four blocks
across two phases in fast mode and six blocks in normal mode, with verified
restoration. P2 now implements native-client responsiveness, animation and
paired GPU-producer measurements, with warm-up exclusions, raw audits and
independent-block statistics. A six-block real-TTY P2 fast campaign passed
on that machine, including raw-data audits and restoration; normal
three-repetition acceptance was deferred by the operator. P3 adds verified
native launcher/window/desktop actions through coarse output capture, with
isolated Vela/KWin tests and initial-machine real-TTY fast acceptance passed.
P3 responsiveness and motion passed in separate campaigns with different scene
builds; these are functional checks, not repeated comparative measurements.
The GPU producer's achieved median
durations were approximately 77–89 ms rather than the requested 150 ms,
within the current declared tolerance. Full family coverage and comparative claims remain
incomplete. There are no new published comparative results.

For installed Vela and Plasma sessions, the [P4 benchmark guide](../benchmarks/README.md#measure-scaling-and-session-resources-p4)
describes two independent measurements. `scaling` preserves output pixels
and checks client geometry across five scales. `overhead` measures CPU
and proportional set size (PSS) across the reserved user session with
capture disabled. See the [accounting boundaries](../benchmarks/resources.md#accounting-boundaries)
before interpreting totals or attributing changes to the compositor.

The [P5 operator guide](../benchmarks/suite.md) combines the five families
in one campaign. The earlier physical runs described in the
[acceptance record](benchmark-suite.md#p4-implementation-and-acceptance-scope)
cover only the methods tested at the time. The integrated campaign still
needs physical qualification.

The 2026-11-01 benchmark-branch integration includes upstream `efdc9c6`.
Deferred capture and cooperative GPU-producer dispatches require fresh
instrument qualification; the older physical acceptance above does not
qualify this candidate. The [upstream integration review](benchmark-suite.md#upstream-integration-review-2026-11-03)
records what can be reused for observation, fractional scaling and session
accounting, and which timing/provenance gaps remain.

## Existing published observations

The README previously reported, from the primary development machine (Ryzen 9 9950X, Radeon RX 9070 XT, CachyOS with Mesa/RADV):

- Compositor idle: around **17 MiB PSS** and **0.1% of one CPU core**
- Shell idle: around **143 MiB PSS** and **0.1% of one CPU core**
- Files first frame: **104 ms**, median of five launches
- A deliberately slow GPU client: **47 missed vblanks before** ready-commit handling and **0 in one measured run after** it, with a 60 Hz headless output and roughly 150 ms delayed GPU work ([renderer method](renderer.md#73-client-buffers-and-synchronization))

Those are *historical reported measurements*, not new measurements made for this documentation update. The raw measurement JSON, exact original commit, Mesa version and full environment metadata are not currently archived with the observations: do not treat them as independently reproduced benchmarks.

The shell figure has a reproducible successor: [shell memory](shell-memory.md) archives the script, the raw samples and the environment of 13 alternating starts on the headless test desktop, with Qt Quick on Vulkan, where idle PSS was **97.3 MiB** on 24 November 2026. It is not a like-for-like update of the 143 MiB above, which was measured in a different session, before the shell moved from OpenGL to Vulkan.

## Run a comparable idle sample

In a running Vela session:

```sh
sh scripts/measure.sh -s 30 --json
sh scripts/measure.sh -s 30 --files --json
```

The second command also starts Files five times to estimate first-frame time. It is not a neutral idle experiment; record it separately.

Definitions from `scripts/measure.sh`:

| Value | What the script actually reads |
|---|---|
| Memory | Proportional set size (PSS) from `/proc/PID/smaps_rollup`; **not RSS**, and not total desktop/system memory |
| CPU % | Change in user + system CPU ticks, divided by elapsed sampling time and ticks/second; **percent of one logical CPU** |
| Voluntary context switches/s | Difference in `voluntary_ctxt_switches` from `/proc/PID/status` divided by sampling interval; this is a proxy, **not the number of all process wakeups** |
| Battery W | Average available battery discharge power; **whole computer**, not attributable to Vela alone |
| Files first frame | Median of up to five first-frame observations; missing samples should not be represented as successes |

For historical consumers the JSON key `wakeups_per_s` remains available, but its actual meaning is **voluntary context switches per second**. Record the number of valid first-frame samples separately when publishing comparative measurements.

## Archive a reproducible result

When publishing a number, retain the raw `--json` output with at least these metadata fields in a companion text file or manifest:

```text
vela_commit:
date_utc:
distribution_and_version:
kernel:
gpu:
driver_and_version:
mesa_and_vulkan_info:
session: drm | nested | headless
outputs_and_scale:
power_source:
build_type:
test_command:
number_of_repetitions:
warmup_or_cold_start_policy:
raw_result_path:
limitations:
```

Run multiple independent samples. Preserve their individual results as well as a median and dispersion; avoid quoting a single run as a general guarantee. Test machines should not run unrelated heavy workloads during an idle measurement.

## CPU targets: controlled A/B methodology

For x86-64, the project baseline is **x86-64-v3**. A local build may use
`-DVELA_CPU_TARGET=znver5` on Ryzen 9000 / Zen 5, or
`-DVELA_CPU_TARGET=native` on the machine where it will run. These options
change only code compiled from Vela's C/C++ sources; they do not rebuild
the system's Qt, wlroots, glibc, pixman or Mesa libraries, and do not change
the SPIR-V shader compiler settings.

To evaluate the baseline against the old generic architecture, or compare
Zen 5 tuning, use separate build directories from **the exact same commit**:

```sh
cmake -S . -B build-cpu-generic -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DVELA_CPU_TARGET=x86-64
cmake -S . -B build-cpu-v3 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DVELA_CPU_TARGET=x86-64-v3
cmake -S . -B build-cpu-znver5 -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo -DVELA_CPU_TARGET=znver5
cmake --build build-cpu-generic --parallel
cmake --build build-cpu-v3 --parallel
cmake --build build-cpu-znver5 --parallel
```

The generic target is for measurements and for local builds on
[older CPUs](hardware.md#older-cpus), which are not supported.
The `znver5` target requires a supporting compiler (for example GCC 14 or
newer) **and** a Zen 5 CPU; CMake validates compiler acceptance, not whether
the machine running the resulting executable supports its instruction set.
Never distribute a locally specialized binary as a standard v3 package.
On Arch local package builds, set
`VELA_CPU_TARGET=znver5 makepkg -si` (or use `native`), rather than relying
only on `makepkg.conf` CFLAGS: Vela deliberately applies its CPU target last.
`vela-update` passes the same variable to the local Experimental build on
Arch, Fedora and Ubuntu (`VELA_CPU_TARGET=znver5 vela-update`); unset or
empty means `x86-64-v3`, or a lower level on a CPU without it, after a
[confirmation](updates.md#cpus-below-x86-64-v3).

Measure the `vela-scene-diff-bench` executable **from each build directory**
(method in [scene-diff-benchmark.md](scene-diff-benchmark.md)); a microbenchmark
does not require a running Vela session. For compositor/shell measurements,
`scripts/measure.sh` measures an **already running** Vela session, not
binaries in a build directory. For each candidate, first stop the previous
candidate and launch the selected build, for example, in another terminal:

```sh
VELA_STATS=1 scripts/run-nested.sh build-cpu-v3
# Repeat separately for build-cpu-generic and build-cpu-znver5.
```

Before measuring, identify the compositor and shell PIDs of that candidate
and verify both `readlink -f /proc/<pid>/exe` paths against the corresponding
`build-cpu-v3/compositor/vela-compositor` and
`build-cpu-v3/shell/vela-shell` paths (or the selected build directory).
Do not rely on `pgrep` order or measure the previously installed desktop.
Use the candidate's `WAYLAND_DISPLAY` (from its shell process environment)
to disambiguate multiple sessions, then run:

```sh
scripts/measure.sh -d <candidate-WAYLAND_DISPLAY> -s 30 --json
```

Avoid `--files` unless `vela-files` also resolves to the matching build;
that option otherwise uses the executable from `PATH`. Run the compositor
and shell under the same workload for every target, testing unchanged scenes,
heavy window movement/restacking, popup churn, and multi-output loads.
Alternate run order, warm caches and repeat samples. **Archive each result
with its `VELA_CPU_TARGET`, build directory, verified executable paths,
CMake build type, compiler and flags, Git commit, CPU affinity, governor,
GPU driver and power profile**; the current `measure.sh` JSON does not
embed the CPU target automatically. Assess median and tail frame times, missed
vblanks, input latency, CPU, memory and binary size. A faster microbenchmark
does **not** establish a smoother desktop, so do not claim a gain before
results are archived.

## Frame timing and sharpness

- GPU readiness: see the slow-GPU scenario in [testing.md](testing.md#slow-apps) and the setup in [renderer.md](renderer.md#73-client-buffers-and-synchronization). The automated tests tolerate limited missed vblanks; **0 observed** is not a universal guarantee.
- Pixel correctness: `ctest --test-dir build -R '^sharpness' --output-on-failure` and [sharpness methodology](testing.md#sharpness-testing) exercise buffer-to-screen geometry and expected pixels. They do **not** benchmark optical text rasterization quality, icon rendering quality, or comparisons to KDE/GNOME.
- Comparative visual quality is a separate future benchmark. No unrun comparison is claimed here.

For methodology and the already archived CPU scene-diff benchmark see [scene-diff-benchmark.md](scene-diff-benchmark.md).

## Files preview lifecycle

In Vela 0.3.0, the Loader in `explorer/qml/TabPage.qml` creates the preview
or details pane only while it is open in a supported location. Closing the
pane destroys its selection connections. Keeping a hidden pane alive would
require every selection handler to guard against starting filesystem work.
The budget is zero new preview requests while closed. The `files-views`
test `test_closed_preview_pane_does_no_io` checks three selection changes
while closed, then one asynchronous request when the pane opens.

## Shell updates

For 0.3, count work at the object that performs it. A fast delegate can
still be expensive if every window wakes every other delegate. Keep the
work below proportional to the affected rows or to one pass over the
input. Use a bounded reset when a large reorder would cost more signals.

| Operation | Owner and regression budget |
|---|---|
| Open Task View, Alt+Tab, Snap Assist, taskbar previews or the sharing chooser | [WindowPreviews](../shell/qml/WindowPreviews.qml) owns one session per opening, including any show delay. [WindowThumbnail](../shell/qml/WindowThumbnail.qml) reads only its frame. For 100 distinct IDs in 100 live delegates, expect 100 successful provider reads and none after close. |
| Resolve an application | [AppModel](../shell/src/appmodel.cpp) indexes IDs and window aliases. Preserve rule order, including imported launchers, and invalidate on reload or import. Start listens to the window manager once. One window update reads the list once with an active query and zero times with an empty query. |
| Change a list | [ListDiff](../shell/src/listdiff.h) applies structural changes for Start, the app catalog, desktop, taskbar and tray projections. Use stable keys and compare surviving data. A two-row swap takes one move. A count-only badge updates only its row and role. A title-only tray update keeps its delegates. |
| Publish taskbar button geometry | [TaskbarModel](../shell/src/taskbarmodel.cpp) queues one flush per panel for a batch. For 100 buttons with one window each, send 100 rectangles. Identical geometry sends none. Reconcile membership when a window moves or closes. |
| Drag several icons or edit Favorites | [DesktopModel](../shell/src/desktopmodel.cpp) uses one starting layout and one arrangement for a 100-icon drag. Files and the desktop pass the entire selection to [the same Favorites operations](../shell/src/links.h). Read the list once per query or edit and write at most once per edit. |
| Refresh a service | Suppress identical workspace, network and tray snapshots. Keep a newer scan when an older cache query completes. Scope asynchronous processes to their owner and make failure, timeout and retry explicit. |

[PreviewPool](../shell/src/windowpreviews.cpp) shares only in-flight work.
A persistent cache keyed by window or output can display an earlier
opening. A global revision causes unrelated images to reload. A unique
token per capture avoids both. The compositor has
[four readback slots](../compositor/src/render/render.h). Limit the pool
to four full-size thumbnail jobs with a two-second timeout per job. A
larger burst can fail even for small windows.
The chooser drops outstanding output work at its 300 ms deadline before
showing itself. Full-resolution snipping has a separate lifetime.

The [static check](../scripts/ci/static/shell-updates.sh) flags known
bypasses. Use the Qt tests to check behavior, including close, late
completion, retry, model identity and the final state after a burst.

```sh
ctest --test-dir build -R '^(shell-(window-previews|listdiff|taskbarmodel|taskbar|tray|desktop-clipboard|appmodel-watch|searchresults|service-models)|files-(places|foldermodel))$' --output-on-failure
```

For a timing comparison, build both revisions with the same compiler,
options and test tools. Run [shell_scaling.py](../benchmarks/shell_scaling.py)
from the candidate checkout, once for each build on the same idle GPU.

```sh
VELA_BUILD="$PWD/build-before" python3 benchmarks/shell_scaling.py > before.jsonl
VELA_BUILD="$PWD/build-after" python3 benchmarks/shell_scaling.py > after.jsonl
```

Each size starts a private headless session. Compare medians by panel and
window count after excluding round zero. The shell's CPU time and PSS
cover a complete open, hold and close cycle. Frame counters cover the whole
output. Mapping includes input, polling and the intentional Alt+Tab delay.
It does not establish when the last thumbnail became visible.

Run each command again with `--trace-captures` and separate output files.
This enables Wayland protocol logging and reports completed, failed and
missing frames after the hold instead of timing a traced process. Use
`--windows 4` as a control within the readback budget.

In a local comparison against `1f0595ec`, the [12-window regression test](../tests/functional/test_shell.py)
received five ready frames and seven failures on the base, then twelve
ready frames on the candidate. A separate trace at 100 windows recorded
five ready frames per panel on the base and 100 on the candidate. At 200
windows the counts were six and 200. This changes how many images the GPU
and shell process. Compare frame counts alongside CPU and PSS. The run
used RelWithDebInfo, x86-64-v3, Qt 6.12.1 and a headless 1920 × 1080
output at 100 Hz on an AMD Radeon RX 9070 XT with RADV Mesa 26.3.3.
