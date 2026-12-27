# Vela 0.3 toolkit measurements

On a Radeon RX 9070 XT the [toolkit](ui-toolkit.md) cut the 95th
percentile for a [warm Files menu](#openings) from 48.08 to 14.96 ms.
Several Settings pages exceeded the [memory target](#memory).
One of 610 Start searches missed the [next frame](#start-search)
in the first comparison. All 732 reached it in the
[later toolkit run](#check-after-touch-integration).
These results cover virtual outputs. The [Settings follow-up](#settings-on-first-use)
compares the cost of creating the prompt and Undo bar on demand.

## What changed

The pinned main revision is `669e380f`. The three-way comparison
also includes `016ab161`, the main revision merged into the toolkit
before the Files selection change at `f0ffac77`. The candidate
is `9697a05e`, including font measurement and wheel fixes.
This separates the effect of changes on main, including shared Vulkan
startup and power requests, from those of the toolkit.
[The migration table](ui-toolkit.md#migration-across-vela) describes the
remaining local responsibilities. The [memory investigation](#which-allocations-survive-closing-a-menu)
and [search check](#check-after-touch-integration) include later builds
up to `5d3b1b06`, after the merge of touch and pen support.

| Stage | Changes in the measured series | Checks |
|---|---|---|
| Shared rules | `6796302d` put the shared menus in Vela.Controls. `9d259431` made window ownership explicit. `4ec2a813` added input routing. `e14d702c` and `16555418` covered appearance snapshots and window materials. | Both styles, keyboard and pointer transitions, focus return, assistive actions, live language, text and contrast. The gallery at `259b0e28` runs each case without a desktop session. |
| Independent app | `23dd5bf7` added the standalone build and `f233ca52` the notebook. | Standalone GCC Release and Clang Debug each passed nine tests. Two simultaneous windows retain independent drafts, reject stale replies and survive a compositor restart with `297b85ed`. |
| Desktop use | Files and Settings adopted commands, navigation and feedback. The shell shares command placement and preference controls. The prompt shares answer and input handling. | Files menus at `29240add`, shell menus and Settings at `0d6f2dc7`, and the listing worker through `1679e800`. The latter includes the selection and watch fixes. |
| Integration | `7d3010fe` shares Vulkan startup with main and extends recovery to several windows. | `3bd7a935` checks the restored focus and new buffers after input on the replacement display. `470059ee` and `f0ffac77` cover sorted insertions and pending selections across listing batches. The default Files view suites run separately under Memcheck. |
| Interaction checks | `54c7db79` measures text with the current font at first use. `7b22c3b1` and `9697a05e` keep wheel distances across late changes to row sizes and pass wheel events to the outer view at a limit. | The System heading matched before and after navigation at three scales on four Qt versions. A sweep of 2,664 list configurations missed a limit 26 times before the fix and zero afterwards. |

### Code and consumers

The table counts changes from `016ab161` to `9697a05e` with
`git diff --numstat -M -z`. Each file appears once, including renames.
Production includes adapters and wrappers. The C count includes shared
C headers. Gallery includes its Settings fixtures.

| Group | Changed files | Added | Removed | Net |
|---|---:|---:|---:|---:|
| Build, checks, packaging | 23 | 416 | 113 | 303 |
| Docs | 21 | 1954 | 106 | 1848 |
| Gallery and fixtures | 15 | 1555 | 0 | 1555 |
| Notebook | 7 | 1047 | 0 | 1047 |
| Production C | 11 | 144 | 27 | 117 |
| Production C++ | 56 | 5230 | 1417 | 3813 |
| Production JavaScript | 1 | 25 | 2 | 23 |
| Production QML | 115 | 4438 | 1965 | 2473 |
| Protocol | 1 | 5 | 1 | 4 |
| Tests | 112 | 10733 | 560 | 10173 |
| Translations | 7 | 1014 | 0 | 1014 |
| Total | 369 | 26,561 | 4,191 | 22,370 |

The following counts are direct QML declarations. A control inside a
delegate counts once. Shared definitions and their callers appear in
different columns. Tests, the gallery and the notebook are excluded.

| Component | Shared | Shell | Files | Settings | Prompt |
|---|---:|---:|---:|---:|---:|
| AppWindow | 0 | 0 | 1 | 1 | 0 |
| MenuStack | 0 | 1 | 1 | 1 | 0 |
| MenuPanel | 1 | 0 | 0 | 0 | 0 |
| Command | 0 | 0 | 1 | 0 | 0 |
| CommandLayout | 1 | 1 | 1 | 0 | 0 |
| CommandStrip | 0 | 0 | 0 | 0 | 0 |
| ToolButton | 3 | 0 | 7 | 0 | 0 |
| NavigationPane | 0 | 0 | 1 | 1 | 0 |
| NavigationRow | 0 | 0 | 1 | 1 | 0 |
| NavigationShortcuts | 0 | 1 | 1 | 1 | 0 |
| Breadcrumbs | 0 | 0 | 1 | 1 | 0 |
| LocationHistory | 0 | 0 | 1 | 1 | 0 |
| PageLayout | 0 | 0 | 1 | 1 | 0 |
| PageMessage | 0 | 0 | 1 | 0 | 0 |
| PreferenceSwitch | 0 | 2 | 0 | 1 | 0 |
| ChoiceRow | 0 | 0 | 0 | 6 | 0 |
| SwitchRow | 0 | 0 | 0 | 6 | 0 |
| ReplyField | 1 | 0 | 0 | 1 | 1 |
| AnswerButton | 2 | 1 | 0 | 0 | 1 |
| OverlayScope | 2 | 0 | 0 | 1 | 0 |
| RoleText | 1 | 1 | 2 | 1 | 0 |
| Slider | 1 | 1 | 1 | 10 | 0 |
| Switch | 2 | 0 | 0 | 14 | 0 |

Files no longer compiles the shell's menu sources. Start and Files use
`CommandLayout` with their own footer and toolbar. The notebook and
gallery exercise the complete `CommandStrip`. Settings keeps its page
wrappers. Replacing the 23 switches and 14 choices saved 74 lines
across six trial pages. The two wrappers added 56 lines and the shared
`PreferenceSwitch` added 18. The benefit there is that the binding and
requested state rules can be tested once.

## Test conditions

The December 2026 builds used Clang 23.1.7 Release, x86-64-v3,
Qt 6.12.1, wlroots 0.20.3 and Vulkan on a Ryzen 9 9950X and Radeon RX
9070 XT with Mesa RADV 26.3.3. The host ran CachyOS, kernel
7.4.0-4-cachyos. The initial and three-way runs used AC power and
the `performance` governor. The virtual
output was 1920 × 1080 at 100%, with 60 Hz for motion and openings
and 180 Hz for Start search. The trials used the default style with
English strings. The processes shared the same set of eight cores and
their SMT siblings. Separate validation jobs ran on other cores during
some trials. They could affect file sharing and memory bandwidth.

Every Qt Quick client ran on Vulkan. The harness selected it explicitly
for the older builds. At `669e380f` the shell set a swap interval of
zero while Files and Settings used the Qt default. Both newer revisions
use the shell policy in all three clients. The comparison with
`016ab161` keeps this choice fixed.

Each opening series used five runs per revision with a fresh compositor,
bus, XDG directories and application. The order alternated between runs.
For the repeat series, each run reversed the order of the three
revisions. I ran no other builds or test suites during those
measurements. The earlier series used two revisions at a
time. A separate Taskbar page run overlapped another test. Its pair
was set aside and repeated in the same order. For Files and Settings,
one launch used an empty private cache, the second reused it, and a
third process served the full series. The shell started with the same
synthetic wallpaper. Each trial used one first activation, 50 reopens
one second after closing, and five reopens 15 seconds after closing.
Another untimed opening followed the last memory sample.

The compositor probe held the committed buffer through the virtual
presentation callback. It sampled small regions around text and icons
after recording the presentation timestamp. The first visible frame
had at least 3.5% of the final change in local edge contrast, with a
minimum change to exclude noise. This includes input delivery and the
wait for a virtual refresh. It excludes physical scanout. Readback can
affect subsequent work and used the same regions for each build.

In the repeat series, a second probe recorded `QQuickWindow::frameSwapped`
for the target window. A direct callback wrote a monotonic timestamp
to a private trace. Files and Settings used their main window. The
shell used the context menu or Start layer. The swap figures refer to
the first signal after the input. That signal alone cannot identify
the frame showing the requested content. The presentation figures below
use the compositor probe. Both probes were confined to the test builds.

For menus, send a right click, then Home and Right for the first
submenu, and Escape to close. For Start, use Super. For Settings,
send the page command over the same local socket as a second instance
and return to System between visits. Check both the heading change and
the first visible body text. The body probe needs an absolute contrast
threshold because its previous text can have similar contrast.

### First visible frame

A [visual pass](benchmarks/toolkit-first-frame-0.3.csv) captured the
first and settled frames at 60 Hz
for Files, the six Settings pages and the System page used between
visits. It covered both styles, empty and primed caches and three
builds, for 96 launches. These captures used `669e380f`, `016ab161` and
`9697a05e`. The cost of the larger readback is excluded from timings.

The opening animation started 27 pixels lower than the settled frame.
After accounting for that offset, the pixel correlation between frames
exceeded 0.99 in the app icon, title, navigation, Files toolbar,
Settings search field and page heading regions. Contrast in those
regions started at 62–67% of its final value. Visual inspection
confirmed the intended style in the first Files and System frames.
Settings page contents fade in separately. The heading can be visible
before the body, so both are timed below.

## Initial paired runs

The first comparison used `29240add` for Files and `0d6f2dc7` for the
shell and Settings. The tables here show selected surfaces. The
[individual trials](benchmarks/toolkit-0.3.csv) include all six Settings
pages. These measurements preceded the integration with the power
controls and shared Vulkan startup on main.

### Opening latency

All values are milliseconds. Pairs show **pinned baseline → candidate**.
First is the median of five first openings. Warm is the median of the
five nearest-rank p95 values. Delayed is the median of the five
per-run medians. Each row has 280 valid observations per build.

| Surface | First | Warm | Delayed |
|---|---:|---:|---:|
| Files menu | 52.52 → 20.50 | 48.29 → 14.95 | 48.10 → 14.84 |
| Files submenu | 25.76 → 18.97 | 38.03 → 21.51 | 37.39 → 21.07 |
| Desktop menu | 46.92 → 31.26 | 47.77 → 14.47 | 46.87 → 13.66 |
| Desktop submenu | 36.77 → 20.85 | 37.55 → 20.93 | 36.76 → 20.21 |
| Taskbar menu | 47.33 → 31.72 | 47.80 → 14.43 | 46.99 → 13.83 |
| Start | 46.59 → 43.49 | 47.68 → 14.37 | 46.88 → 13.56 |
| Accessibility heading | 26.19 → 21.64 | 15.17 → 15.20 | 14.20 → 14.25 |
| Accessibility content | 59.52 → 54.98 | 48.50 → 48.53 | 47.53 → 47.59 |

The menu measurements caught an earlier one-frame delay in Files.
The first visible submenu frame at `fc666cd7` took about 49 ms against
26 ms on main. Starting motion with a visible first sample and deferring
unused parts removed the delay. Start used the same first-sample rule
in `babdac30`.

Files launch to visible content took 152.04 → 135.15 ms with an empty
cache and 112.03 → 97.38 ms with a primed cache. Settings opening
Accessibility took 142.24 → 151.50 and 103.63 → 113.94 ms. Both
increases fit within one 16.67 ms refresh. With an empty cache, Mouse
rose from 135.06 to 151.84 ms and Power from 135.89 to 152.74 ms. These
two increases exceeded one period by 0.11 and 0.18 ms respectively.

The trial records retain the
dispersion, pair order and exact snapshot. Primary and secondary are
the root and submenu, or the Settings heading and body. Blank cells
mean the action or interval was unavailable. The two frame columns
sample the opening and subsequent action separately. Process CPU time
comes from user and system ticks over the 50 warm operations. GPU time
sums the compositor's timestamps during the measured opening and
secondary intervals. It excludes the client's own GPU commands.

| Surface | Warm CPU (ms) | Composition GPU (ms) | Opening interval p95 (ms) |
|---|---:|---:|---:|
| Files | 710 → 750 | 25.59 → 25.99 | 16.67 → 16.67 |
| Desktop | 830 → 840 | 119.29 → 116.63 | 16.67 → 16.67 |
| Taskbar | 320 → 370 | 54.31 → 54.52 | 16.67 → 16.67 |
| Start | 820 → 770 | 53.44 → 53.44 | 16.67 → 16.67 |
| Accessibility | 880 → 900 | 39.58 → 39.52 | 16.67 → 16.67 |

### Initial memory samples

The table shows median process PSS in KiB at rest, one second after
the last warm close and 15 seconds after the last delayed close. The
last two columns use the median change from each run's own idle value.

| Surface | Rest | Warm | Delayed | Change to warm | Change to delayed |
|---|---:|---:|---:|---:|---:|
| Files | 54,770 → 45,482 | 65,189 → 65,429 | 66,856 → 57,807 | 10,398 → 12,421 | 11,458 → 12,325 |
| Desktop | 73,762 → 69,261 | 81,083 → 87,110 | 90,721 → 86,983 | 7,321 → 17,560 | 14,284 → 17,286 |
| Taskbar | 77,076 → 71,885 | 83,407 → 75,455 | 86,032 → 75,985 | 6,326 → 8,996 | 8,265 → 3,431 |
| Start | 73,389 → 78,092 | 88,358 → 89,530 | 92,475 → 95,922 | 13,911 → 12,581 | 16,338 → 19,628 |
| Accessibility | 39,793 → 45,116 | 62,600 → 65,331 | 71,254 → 66,144 | 23,710 → 23,453 | 31,159 → 25,514 |

Each of these workloads exceeds the proposed 1 MiB allowance in at
least one column. File-backed sharing varied across runs. For example, warm
desktop PSS increased by 6,027 KiB, while its anonymous part fell from
62,916 to 61,576 KiB. Anonymous memory alone cannot establish that the
PSS budget passed.

The shell's release and rebuild events occurred on every delayed
reopen and on the extra untimed opening. No warm opening released
graphics. After the delayed close the shell held 274,968 KiB of
resident VRAM plus GTT in both builds. Files and Settings kept their
windows. Files held 132,640 KiB in both builds. Settings on Accessibility
held 131,600 KiB in both builds. On the Taskbar page the final value
rose from 132,568 to 132,608 KiB.
These values come from the client's DRM file descriptors with each
client ID counted once.

## Repeat runs

Each three-way table lists `669e380f`, `016ab161` and `9697a05e` in
that order. The first is the pinned baseline and the second includes
the changes that landed on main during the migration. The last is the
toolkit. Times are milliseconds and memory is KiB. Medians use five
fresh runs per build. For a p95, take the nearest rank within a run
and then the median across runs. The load columns
show aggregate CPU use and the median of ten GPU readings in
the second before the process or group of gestures. For
search, these readings precede the visual trial. I ran the CPU search
benchmark separately. A short sample can miss other activity during
the run.

### Openings

[The opening and memory samples](benchmarks/toolkit-repeat-0.3.csv)
include the first activation and all 55 timed reopens. Delayed values
are medians within each run. Each row for Settings separates the page
heading from its body. Each submenu has its own key press and timer.

There were 150 fresh runs and 60 additional batches. Across 11,700
timed activations the probes identified every target frame, including
9,360 separate timings for submenus and page bodies. One interrupted
Touchpad run on the pinned build was repeated from the start. Only
complete runs enter these figures. All 378 expected releases and
rebuilds were observed, including untimed checks.

| Surface | First | Warm p95 | Delayed |
| --- | ---: | ---: | ---: |
| Files menu | 46.46 / 30.86 / 18.35 | 48.28 / 48.08 / 14.96 | 48.10 / 31.41 / 14.75 |
| Files submenu | 36.33 / 37.42 / 24.88 | 38.12 / 38.04 / 21.51 | 37.76 / 37.85 / 21.26 |
| Desktop menu | 41.76 / 41.37 / 24.94 | 47.65 / 47.68 / 14.38 | 46.85 / 46.88 / 13.56 |
| Desktop submenu | 31.17 / 31.23 / 14.84 | 37.55 / 37.56 / 20.89 | 36.69 / 36.71 / 20.05 |
| Taskbar menu | 40.94 / 41.57 / 24.99 | 47.70 / 47.71 / 14.39 | 47.02 / 47.06 / 13.67 |
| Start | 41.61 / 41.14 / 41.81 | 47.68 / 47.69 / 14.34 | 46.93 / 46.86 / 13.58 |
| Settings, Accessibility heading | 19.71 / 19.78 / 16.16 | 15.08 / 15.10 / 15.12 | 14.22 / 14.27 / 14.23 |
| Settings, Accessibility body | 53.04 / 36.45 / 32.83 | 48.41 / 48.43 / 48.33 | 47.56 / 47.50 / 31.18 |
| Settings, Bluetooth heading | 33.47 / 31.91 / 25.45 | 15.08 / 15.11 / 15.04 | 14.32 / 14.29 / 14.25 |
| Settings, Bluetooth body | 66.80 / 48.57 / 42.11 | 48.41 / 48.42 / 48.30 | 47.66 / 47.56 / 47.55 |
| Settings, Mouse heading | 19.90 / 20.06 / 14.96 | 15.09 / 15.15 / 15.17 | 14.34 / 14.30 / 14.22 |
| Settings, Mouse body | 53.24 / 36.72 / 31.62 | 48.43 / 48.41 / 48.48 | 47.67 / 47.48 / 31.18 |
| Settings, Power heading | 19.41 / 20.55 / 26.84 | 15.11 / 15.12 / 15.18 | 14.31 / 14.21 / 14.23 |
| Settings, Power body | 52.74 / 37.22 / 43.51 | 48.46 / 48.42 / 48.51 | 47.64 / 47.07 / 31.02 |
| Settings, Taskbar heading | 21.38 / 24.57 / 33.29 | 14.91 / 14.81 / 14.82 | 14.01 / 13.99 / 14.01 |
| Settings, Taskbar body | 88.05 / 86.36 / 85.01 | 81.58 / 81.48 / 81.48 | 80.74 / 80.66 / 80.67 |
| Settings, Touchpad heading | 20.51 / 20.10 / 26.21 | 15.11 / 15.11 / 15.06 | 14.25 / 14.27 / 14.29 |
| Settings, Touchpad body | 53.84 / 36.77 / 42.88 | 48.45 / 48.43 / 48.37 | 47.59 / 31.08 / 30.99 |

Files gained 33.12 ms on the p95 for a warm menu relative to main.
The Desktop and Taskbar menus also gained about two refresh periods.
The first Start opening was 0.67 ms slower than main and 0.20 ms
slower than the pinned baseline. Both differences miss Start's
stricter target. Each Settings page kept its first and repeat visit
times within one 60 Hz refresh of both references.

Launching a new process measures a different delay. The body columns
below give elapsed time from process start, including the heading.

| Launch | Empty cache | Primed cache | Empty, body | Primed, body |
| --- | ---: | ---: | ---: | ---: |
| Files | 152.04 / 152.24 / 135.55 | 110.47 / 111.96 / 98.82 | – | – |
| Settings, Accessibility | 135.48 / 135.55 / 152.06 | 99.25 / 99.20 / 112.49 | 168.81 / 152.22 / 168.30 | 132.58 / 115.86 / 129.15 |
| Settings, Bluetooth | 152.28 / 152.41 / 152.54 | 113.44 / 111.64 / 122.69 | 185.62 / 169.07 / 168.60 | 146.78 / 128.31 / 133.10 |
| Settings, Mouse | 135.62 / 135.50 / 152.10 | 99.39 / 99.70 / 110.89 | 168.95 / 152.17 / 168.76 | 132.72 / 116.37 / 127.56 |
| Settings, Power | 152.12 / 154.82 / 152.44 | 106.63 / 103.00 / 122.20 | 185.46 / 171.49 / 169.11 | 139.96 / 119.67 / 138.86 |
| Settings, Taskbar | 152.49 / 151.96 / 169.16 | 116.52 / 121.68 / 130.31 | 219.16 / 185.30 / 202.49 | 183.19 / 166.48 / 180.31 |
| Settings, Touchpad | 135.84 / 135.99 / 151.73 | 99.93 / 102.64 / 107.55 | 169.17 / 152.65 / 168.40 | 133.26 / 119.31 / 124.21 |

Power with a primed cache and Taskbar with an empty cache took
19.20 and 17.20 ms longer than main to show their headings. The body
differences were similar. Both exceed the 16.67 ms allowance. Each
case included a run that began while the host was busy.

I repeated these two launches and the first Start opening in
[24 fresh runs per build](benchmarks/toolkit-first-open-0.3.csv).
The one-second sample before each test had to show at most 5% CPU
use and a median GPU reading of at most 12%. The order reversed
between runs. These are medians, in milliseconds.

| Measurement | Pinned | Main | Toolkit |
|---|---:|---:|---:|
| Start, first visible | 41.031 | 41.175 | 40.931 |
| Start, first swap | 10.503 | 10.479 | 17.425 |
| Power, empty | 135.262 | 144.023 | 152.024 |
| Power body, empty | 168.594 | 160.690 | 168.691 |
| Power, primed | 99.392 | 115.635 | 119.572 |
| Power body, primed | 132.726 | 132.302 | 136.239 |
| Taskbar, empty | 152.156 | 152.169 | 168.654 |
| Taskbar body, empty | 218.822 | 185.368 | 201.987 |
| Taskbar, primed | 121.840 | 116.268 | 130.619 |
| Taskbar body, primed | 188.507 | 166.268 | 180.619 |

In this larger sample Start text appeared 0.24 ms earlier than on
main and 0.10 ms earlier than on the pinned build. The first swap
still arrived later in all 24 comparisons with each reference.
A small change in visible latency can go either way across samples.

With a primed cache, Power took 3.94 ms longer than main to display
its heading. Against the pinned build, the difference was 20.18 ms.
The empty-cache difference against the pinned build was 16.76 ms.
Both exceed one refresh. The stricter comparison covers all three
revisions, even when the most recent pair is within the limit.

On Taskbar the empty-cache difference from main was 16.49 ms for the
heading and 16.62 ms for the body. The latter is close to one refresh.
In all 24 pairs the main build was faster from an empty cache.

The [separate swap measurements](benchmarks/toolkit-repeat-0.3.csv)
show why counting the first swap can give a different result. In
Files, the first swap took 3.72 ms longer than on main, yet menu
text appeared 12.51 ms earlier. Start took 6.92 ms longer to swap
on the first opening. The p95 interval between presented frames
during warm openings stayed at 16.67 ms across all ten workloads.
The CSV also gives client CPU time across the warm group and GPU
composition time for the sampled frames.

### Memory

Each measurement includes idle, one second after the last warm close
and 15 seconds after the last delayed close. Changes are computed from
the same process at idle before taking the median. In the first run,
two more batches followed in that process. Between batches an untimed
reopen rebuilt the released surface. At each delayed opening the shell
log had to show a release and a rebuild. A release during a warm group
also failed the run.

The warm samples fell between 1,000.99 and 1,003.89 ms after close.
The delayed samples fell between 15,001.01 and 15,003.09 ms.
Here are the PSS readings in KiB for the first batch. Growth is the
median of the individual differences from idle.

| Workload | Rest | Warm | Delayed | Growth to warm | Growth to delayed |
| --- | ---: | ---: | ---: | ---: | ---: |
| Files | 49,141 / 49,228 / 48,235 | 61,449 / 61,681 / 61,212 | 61,813 / 61,981 / 61,356 | 12,224 / 12,329 / 12,996 | 12,580 / 12,721 / 13,144 |
| Desktop | 79,962 / 80,448 / 79,318 | 91,239 / 93,261 / 91,059 | 94,823 / 96,124 / 94,615 | 11,367 / 13,079 / 12,123 | 14,941 / 15,676 / 15,218 |
| Taskbar | 79,910 / 80,397 / 78,928 | 86,062 / 86,543 / 85,454 | 89,697 / 90,074 / 87,152 | 6,241 / 6,143 / 6,498 | 9,730 / 9,202 / 8,200 |
| Start | 79,883 / 80,209 / 78,844 | 92,778 / 93,181 / 92,512 | 99,753 / 100,266 / 99,444 | 12,912 / 12,944 / 13,635 | 19,887 / 19,810 / 20,635 |
| Settings, Accessibility | 47,187 / 47,519 / 49,049 | 71,408 / 72,070 / 73,980 | 73,892 / 74,833 / 76,820 | 24,243 / 24,579 / 24,931 | 26,725 / 27,331 / 27,730 |
| Settings, Bluetooth | 48,748 / 48,141 / 48,279 | 72,326 / 71,874 / 72,224 | 74,906 / 72,852 / 74,753 | 23,613 / 23,623 / 24,176 | 26,193 / 26,239 / 26,621 |
| Settings, Mouse | 43,872 / 44,254 / 46,957 | 63,476 / 64,241 / 65,894 | 65,760 / 66,413 / 68,602 | 19,553 / 20,071 / 18,864 | 22,019 / 22,159 / 21,290 |
| Settings, Power | 43,063 / 43,284 / 46,505 | 59,751 / 62,212 / 64,493 | 61,337 / 64,388 / 66,473 | 16,493 / 17,703 / 18,134 | 18,261 / 19,991 / 20,114 |
| Settings, Taskbar | 43,503 / 43,785 / 44,659 | 91,686 / 91,202 / 89,667 | 94,039 / 90,234 / 92,182 | 48,183 / 48,252 / 45,008 | 50,489 / 48,755 / 50,903 |
| Settings, Touchpad | 39,721 / 39,535 / 41,204 | 62,479 / 63,149 / 65,542 | 63,025 / 64,817 / 67,524 | 22,758 / 23,455 / 24,251 | 23,304 / 25,615 / 26,320 |

Files and the three shell workloads stayed within the 1 MiB allowance
for absolute PSS and growth against either reference. Every Settings
page exceeded the absolute allowance relative to main at least once.
The largest difference was 3,221 KiB at rest on Power. Growth from
idle also exceeded the allowance for Taskbar after the delayed close
by adding 2,148 KiB over main. Against the pinned build, Power and
Touchpad exceeded it for both warm and delayed growth.

The next table separates anonymous PSS and pages mapped from the
executable. GPU residency is the sum of VRAM and GTT attributed to
the client. The three shell workloads returned to the same delayed
GPU reading on every revision. In Settings the largest delayed
difference relative to main was 40 KiB on Taskbar.

| Workload | Anon, delayed | Program, delayed | GPU, warm | GPU, delayed |
| --- | ---: | ---: | ---: | ---: |
| Files | 37,844 / 37,852 / 37,112 | 2,408 / 2,404 / 2,976 | 132,640 / 132,640 / 132,640 | 132,640 / 132,640 / 132,640 |
| Desktop | 66,276 / 67,548 / 65,744 | 4,652 / 4,724 / 5,196 | 430,992 / 430,992 / 430,992 | 274,968 / 274,968 / 274,968 |
| Taskbar | 61,368 / 61,704 / 58,468 | 4,652 / 4,716 / 5,196 | 430,952 / 430,952 / 430,952 | 274,968 / 274,968 / 274,968 |
| Start | 71,188 / 71,580 / 70,520 | 4,580 / 4,724 / 5,204 | 397,320 / 397,320 / 397,360 | 274,968 / 274,968 / 274,968 |
| Settings, Accessibility | 48,764 / 49,472 / 51,180 | 3,220 / 3,360 / 3,696 | 131,520 / 131,520 / 131,520 | 131,600 / 131,600 / 131,600 |
| Settings, Bluetooth | 49,844 / 50,148 / 51,624 | 3,280 / 3,416 / 3,844 | 131,240 / 131,240 / 131,280 | 131,320 / 131,320 / 131,320 |
| Settings, Mouse | 44,176 / 44,940 / 46,448 | 3,204 / 3,516 / 3,664 | 131,320 / 131,320 / 131,320 | 131,400 / 131,400 / 131,400 |
| Settings, Power | 40,520 / 43,644 / 45,156 | 3,136 / 3,224 / 3,648 | 131,120 / 131,200 / 131,200 | 131,200 / 131,280 / 131,280 |
| Settings, Taskbar | 63,556 / 63,616 / 65,812 | 3,328 / 3,360 / 3,840 | 132,248 / 132,344 / 132,344 | 132,568 / 132,664 / 132,704 |
| Settings, Touchpad | 48,024 / 48,400 / 50,756 | 3,072 / 3,104 / 3,712 | 131,520 / 131,520 / 131,520 | 131,600 / 131,600 / 131,600 |

To check whether memory stabilized, the first process for each
workload repeated the two groups of reopens twice. In this table
**each cell follows one process** from its first delayed sample to
its second and third. The last column isolates anonymous PSS on the
toolkit build.

| Workload | Baseline | Main | Candidate | Candidate anon |
| --- | ---: | ---: | ---: | ---: |
| Files | 61,805 / 66,705 / 70,813 | 61,724 / 66,908 / 71,160 | 61,356 / 65,953 / 70,553 | 37,132 / 41,720 / 46,320 |
| Desktop | 94,823 / 100,915 / 106,379 | 96,124 / 101,617 / 107,021 | 94,553 / 101,337 / 107,561 | 65,764 / 72,548 / 78,772 |
| Taskbar | 89,702 / 92,843 / 96,970 | 90,207 / 93,451 / 97,067 | 87,128 / 91,568 / 96,236 | 58,556 / 62,996 / 67,664 |
| Start | 99,481 / 103,537 / 104,717 | 100,878 / 105,046 / 106,210 | 99,479 / 104,090 / 105,499 | 70,528 / 75,140 / 76,548 |
| Settings, Accessibility | 73,892 / 78,885 / 81,485 | 74,833 / 79,913 / 82,380 | 76,831 / 81,823 / 84,527 | 51,236 / 56,228 / 58,932 |
| Settings, Bluetooth | 75,149 / 89,017 / 95,185 | 76,013 / 89,125 / 95,385 | 77,286 / 91,038 / 98,190 | 51,456 / 65,208 / 72,360 |
| Settings, Mouse | 66,488 / 74,744 / 78,075 | 67,557 / 75,268 / 78,376 | 69,416 / 78,091 / 80,870 | 46,736 / 55,408 / 58,216 |
| Settings, Power | 58,429 / 70,620 / 72,870 | 64,388 / 73,739 / 77,276 | 66,687 / 77,547 / 80,285 | 45,156 / 56,016 / 58,756 |
| Settings, Taskbar | 88,245 / 91,328 / 93,990 | 88,514 / 91,488 / 94,262 | 91,807 / 99,307 / 102,346 | 65,636 / 68,680 / 71,720 |
| Settings, Touchpad | 63,025 / 71,197 / 74,782 | 62,312 / 68,455 / 68,424 | 69,312 / 73,727 / 77,788 | 50,392 / 56,084 / 58,868 |

Final PSS exceeded the first delayed reading in every process.
For example, Files added 9,008 KiB on the pinned revision, 9,436 KiB
on main and 9,197 KiB with the toolkit. The proposed stability check
therefore fails on all three. These figures alone cannot distinguish
objects still in use from allocations retained by a cache or allocator.

#### Which allocations survive closing a menu?

The repeat series exposed two different sources of retained memory
in Files. I tracked Qt objects in a separate build, opening a menu
and a submenu together, closing both and waiting for their exit
animations. This run used Qt 6.12.1 on RADV. I excluded it from
the latency tables.

At `f4629633` each cycle created eight default shadow materials.
After 20 cycles and two QML garbage collections, all 160 still had
no owner. The [ownership fix](ui-toolkit.md#build-and-dependency-boundary)
in `537374ad` keeps the shader until its shadow goes away. With that
revision, 192 materials were created and all 192 destroyed in 24
cycles. The [regression test](../common/tests/tst_shadow.qml) also
covers shadows discarded before their first frame.

With the ownership change in a diagnostic build, a separate heap
profile found 100 additional live allocations from
`QRhi::newShaderResourceBindings` over 50 cycles after warm-up.
Those allocations accounted for 1,948,800 bytes. Qt Quick
[stores reusable bindings in a pool](https://github.com/qt/qtdeclarative/blob/v6.12.1/src/quick/scenegraph/coreapi/qsgbatchrenderer.cpp#L3665-L3671).
A live binding count alone cannot show whether the application
still owns a panel.

#### Files after 658 menu cycles

I compared [two fresh Files processes](benchmarks/toolkit-menu-memory-0.3.csv)
at `5d3b1b06`. I used the same menu, followed the first submenu by
keyboard, dismissed both and verified a visible change in each menu
on every opening. The first process used Qt's default pool limit of
[1,024 unused bindings](https://github.com/qt/qtdeclarative/blob/v6.12.1/src/quick/scenegraph/coreapi/qsgbatchrenderer.cpp#L915).
For the second I set `QSG_RENDERER_SRB_POOL_THRESHOLD=64` only in
the client. This is an internal Qt setting. It caps the pool of
unused bindings and leaves the active scene intact.

Both processes destroyed all 5,264 tracked materials. Each window
had 760 objects below it at the warm sample and after cycle 658.
The memory columns below give KiB. GPU memory is resident VRAM
plus GTT.

| Cycles | Anonymous PSS, default | Anonymous PSS, 64 | GPU, default | GPU, 64 |
| ---: | ---: | ---: | ---: | ---: |
| 8 | 34,060 | 33,964 | 132,520 | 132,520 |
| 48 | 35,472 | 35,392 | 132,640 | 133,120 |
| 208 | 41,768 | 36,000 | 133,040 | 133,240 |
| 508 | 52,260 | 35,584 | 133,960 | 133,240 |
| 558 | 53,556 | 36,184 | 134,480 | 133,240 |
| 658 | 53,244 | 35,832 | 134,480 | 133,240 |

With the default limit, anonymous PSS rose by 1,296 KiB from cycle
508 to 558 and fell by 312 KiB over the next 100 cycles. The smaller pool held 17,412 KiB less anonymous PSS
at the end. GPU residency was 480 KiB higher after 48 cycles and
1,240 KiB lower after 658. After the last sample I forced two QML
garbage collections and called `malloc_trim(0)` in both probes.
Twelve seconds later, anonymous PSS was 51,348 and 34,284 KiB.
The two long runs show how much memory the pool can retain. They
are single observations of each configuration.

I then ran [six pairs of shorter Files trials](benchmarks/toolkit-bindings-0.3.csv)
on the same revision, alternating the launch order. These used the
`powersave` governor. Each menu trial had a first opening, 50 warm
reopens, one delayed reopen and an untimed check. I repeated the
scroll and resize workloads with 24 gestures per run. In each cell the
first value uses the default and the second uses the smaller pool.
Times are milliseconds, memory is KiB, and the values are medians
across runs. For latency I took the p95 within each run first.

| Workload | Visible p95 | Swap p95 | Interval p95 | CPU time |
| --- | ---: | ---: | ---: | ---: |
| Warm menu | 14.63 / 14.63 | 5.74 / 5.74 | — | 1,065 / 1,070 |
| Scroll | 34.98 / 35.38 | 1.08 / 1.08 | 16.67 / 16.67 | 250 / 255 |
| Resize | 18.97 / 18.10 | 1.81 / 1.81 | 16.67 / 16.67 | 795 / 780 |

The warm submenu p95 was 21.14 / 21.12 ms. Menu CPU time includes
submenu work and closing both menus. Scrolling missed one refresh
at the default limit. Resizing missed none at either limit. Neither
workload kept drawing at rest.

| After closing | PSS | Anonymous PSS | GPU |
| --- | ---: | ---: | ---: |
| Warm, 1 s | 58,780.5 / 58,603.5 | 35,218 / 35,002 | 132,640 / 133,160 |
| Delayed, 15 s | 58,822.5 / 58,671.5 | 35,258 / 35,052 | 132,640 / 133,200 |

Vela leaves the Qt limit unchanged. In all six pairs the smaller
pool used 520 KiB more GPU memory at the warm sample and 520 to
560 KiB more at the delayed sample. The median saving across the
six warm pairs was 216 KiB of anonymous PSS. The warm menu p95
was the same to two decimal places. The larger saving after hundreds of cycles
comes from one run per configuration on one driver and depends on
a private Qt setting. The material ownership fix applies with
either limit.

#### Settings on first use

I repeated the [Settings memory check](benchmarks/toolkit-settings-memory-0.3.csv)
after integrating touch and pen support. The columns in each cell now
compare main `649c6258`, the immediate parent `b4cd13ee` and
`5d3b1b06`. The last build creates the password manager prompt and
Undo bar on first use and retains them until the window closes.
The [interaction tests](../settings/tests/tst_startupoverlays.qml)
check both login and later requests, cancellation, focus and a
replacement Undo action.

The six runs per page and build used each possible launch order once.
All three clients used the same compositor from `5d3b1b06`. The CPU
governor was `powersave` throughout this comparison. Each sample
started with a fresh session and a cold launch of the target page.
For memory measurements a second process started on System. It
visited the target page five times, returning to System after each
visit. I sampled PSS after a second at idle on System before and
after the visits. This shorter check isolates the change to startup.
The longer repeat series above tests delayed release.

Each cell gives medians in KiB. The last column uses the change within
each run before taking its median.

| Settings page | Idle | After five visits | Increase from idle |
| --- | ---: | ---: | ---: |
| Accessibility | 39,346.5 / 41,080 / 40,153.5 | 48,858.5 / 50,839.5 / 49,683 | 9,516.5 / 9,688.5 / 9,544 |
| Bluetooth | 39,589.5 / 40,863 / 39,452.5 | 45,454.5 / 50,427.5 / 47,179.5 | 8,387 / 8,924 / 8,626.5 |
| Mouse | 39,188 / 42,557.5 / 41,437.5 | 46,081.5 / 48,196 / 46,956 | 6,809.5 / 5,649 / 5,497.5 |
| Power | 41,731 / 43,484 / 42,323.5 | 48,010 / 50,189 / 49,109 | 6,293.5 / 6,678 / 6,653.5 |
| Taskbar | 39,352 / 40,890.5 / 40,156.5 | 62,650.5 / 65,473 / 63,995.5 | 23,581 / 24,413.5 / 24,001 |
| Touchpad | 40,707 / 43,543.5 / 42,435 | 48,393.5 / 50,377 / 49,189.5 | 7,686.5 / 6,826 / 6,724.5 |

After five visits the change reduced PSS relative to its immediate
parent in 35 of 36 pairs and anonymous PSS in all 36. Median savings
in anonymous PSS ranged from 890 KiB on Bluetooth to 1,574 KiB on
Taskbar. The median resident VRAM plus GTT after the visits was the
same on all three builds for each page.

On Bluetooth, the share of the Qt library mappings varied by as
much as 3,708 KiB within a single build. That variation makes the
3,248 KiB difference in total PSS between the two toolkit builds a
poor estimate of the memory saved by the code change.

Compared with main, total PSS still exceeded the 1 MiB allowance
at idle in the Mouse and Touchpad runs and after the visits in the
Bluetooth, Power and Taskbar runs. The largest extra increase from
idle was 420 KiB on Taskbar. Absolute PSS and the increase from idle
are separate checks.

On a cold start the first visible frame appeared 9.90 ms earlier
on Bluetooth and 9.56 ms earlier on Mouse than on the immediate
parent. For each of the other four pages the difference was less
than 0.5 ms in either direction. All six pages still took longer
than on main. The largest difference was 16.46 ms on Taskbar,
close to one 60 Hz refresh. These six runs per build did not
include launches with a primed cache.

### Motion

For [each motion run](benchmarks/toolkit-motion-repeat-0.3.csv), repeat
the same input 24 times. Scroll a 10,000-entry directory in Details
by four notches, reversing on the next action. Resize Files between
1,180 and 640 px over 300 ms with 30 pointer moves. Drag the Settings
pointer speed slider by 160 px with 16 moves over 300 ms. The synthetic
provider recorded each request and left the host settings
alone. Press Super twice, 83.3 ms apart, to reverse Start during entry.

The frame interval covers the first through the last visible change.
A long interval can occur when a control paints discrete steps. The
compositor's missed-refresh counter measures a different event. Each
idle check counted presentations for 2.1 s after a settling period.
CPU time is for the client process across the 24 actions. GPU time
covers composition of the sampled frames.

| Input | Client swap p95 | First change p95 | Frame interval p95 | CPU | GPU composition |
|---|---:|---:|---:|---:|---:|
| Scroll | 0.82 / 0.82 / 0.81 | 34.61 / 34.78 / 34.82 | 16.667 / 16.667 / 16.667 | 150 / 180 / 190 | 5.52 / 5.68 / 5.74 |
| Slider | 14.19 / 7.55 / 6.78 | 41.80 / 25.48 / 24.46 | 33.333 / 33.333 / 33.333 | 170 / 250 / 250 | 12.88 / 12.22 / 12.39 |
| Resize | 1.45 / 1.56 / 1.31 | 18.31 / 18.73 / 18.38 | 16.667 / 16.667 / 16.667 | 220 / 490 / 580 | 12.71 / 12.85 / 12.84 |
| Start | 1.25 / 1.21 / 1.38 | 50.06 / 50.48 / 19.02 | 16.667 / 16.667 / 16.667 | 220 / 220 / 230 | 22.35 / 22.30 / 26.38 |

All 120 actions of each kind per build reached their expected end
state. Start changed direction after 46.55 / 46.28 / 46.11 ms at p95
from the second press. No trial presented frames during the idle check.

The slider recorded 160 / 249 / 256 frame intervals above 25 ms out
of 2,774 / 2,686 / 2,682. The requested speed alternated between 3 and
18 on each drag. No refresh was missed during the slider or resize
trials. The scroll trials missed 1 / 0 / 1 refreshes and Start missed
1 / 2 / 0. All three builds had the same p95 frame interval for each
gesture. These counts describe the virtual output.

The CPU cost of resizing Files increased by 90 ms for 24 actions
compared with the newer main revision. It had already risen by 270 ms
between the two references. Even the lowest toolkit run took 580 ms,
against 470–510 ms on the newer reference. The CPU load samples ranged
from 0.1% to 12.7%. The Start trials also
used about 4 ms more GPU composition time across 24 reversals.

### Start search

The [search results](benchmarks/toolkit-search-repeat-0.3.csv) use
catalogues of 1,000 and 5,000 synthetic applications. The CPU test runs
eleven queries ten times with settings and window groups enabled. It
measures the first load and four reloads separately. One initial run
stopped at a result count check. Main added the “Suspend after” setting
to results for `ter`. I compared the actual rows, allowing for renumbered
Settings entries. The remaining rows kept their order. The toolkit
and the current main build returned identical rows. I restarted the
comparison with that one expected count difference.

For the 180 Hz check, four application names made the leading result
change at each keystroke. Type `v`, then repeat `ela` and three backspaces
ten times, 120 ms apart. Classify the first matching label by its text
contrast in the same region of the first row. Count the next presented
frame separately from the first frame whose composition started after
the input. A frame already in progress can affect the first count.
A third measure counts results visible within 5.56 ms.

| Apps | First load | Reload | Search CPU p95 | Client swap p95 | Visible result p95 |
|---|---:|---:|---:|---:|---:|
| 1,000 | 11.209 / 11.332 / 11.393 | 8.650 / 8.755 / 8.609 | 0.189 / 0.190 / 0.194 | 3.608 / 3.491 / 3.888 | 9.961 / 9.887 / 10.580 |
| 5,000 | 87.419 / 88.966 / 88.610 | 50.350 / 49.993 / 51.196 | 0.947 / 0.962 / 0.945 | 5.069 / 4.767 / 4.796 | 11.208 / 11.136 / 11.150 |

The [CPU and loading budgets](start-menu.md#91-budgets) held. Even the
highest per-run search p95 was 0.207 ms at 1,000 apps and 1.581 ms at
5,000 apps, within the respective 1 and 4 ms limits.

| Apps | Keys per build | Next presentation | First composition after input | Within 5.56 ms | Missed refreshes |
|---|---:|---:|---:|---:|---:|
| 1,000 | 305 | 304 / 305 / 304 | 304 / 305 / 304 | 69 / 85 / 70 | 0 / 0 / 0 |
| 5,000 | 305 | 305 / 305 / 305 | 305 / 305 / 305 | 16 / 22 / 22 | 0 / 0 / 0 |

All queries produced the intended first row. The strict next-frame
target failed once for the toolkit and once for the pinned baseline.
In the fourth toolkit run at 1,000 apps, typing `e` after `v` produced
a client swap at 1.78 ms. The frame at 3.50 ms still showed the old
label. The new one appeared at 9.05 ms. On the baseline the equivalent
delay occurred on `vela`, with the old result at 5.65 ms and the new
one at 11.21 ms. A virtual output can wait for work between frames,
so a result on the next presentation can take longer than one period.

#### Check after touch integration

I repeated the [visual search test](benchmarks/toolkit-search-check-0.3.csv)
on main `649c6258` and the toolkit at `5d3b1b06`. I used the same
synthetic applications, input timing and 180 Hz virtual output. For
each catalogue I alternated the launch order over six runs. The CPU
governor was `powersave` and each run started after a one-second
sample at or below 5% CPU use and 12% median GPU use.

| Apps | Build | Next presentation | Within 5.56 ms | Visible result p95 (ms) |
| --- | --- | ---: | ---: | ---: |
| 1,000 | Main | 366/366 | 70/366 | 10.376 |
| 1,000 | Toolkit | 366/366 | 75/366 | 10.414 |
| 5,000 | Main | 366/366 | 8/366 | 11.966 |
| 5,000 | Toolkit | 366/366 | 4/366 | 12.524 |

No result missed the next presentation in this series. The last
column is the median of the six per-run p95 values. At 5,000 apps
the median increased by 0.56 ms. The virtual display often went
longer than one refresh period between input and presentation.
These figures cannot establish a 5.56 ms input-to-display bound.

## Large folders

The [listing runs](benchmarks/toolkit-listing-0.3.csv) used the Release
folder model and a local directory with one entry per file. One warm-up
pair preceded seven alternating pairs with a fresh process for each
observation. Measure from setting the path until the first nonempty
batch and until loading finishes. Check the exact row count before
exit. Peak RSS includes Qt initialization. These are CPU measurements
and exclude thumbnail rendering and scrolling.

| Candidate | Files | First batch (ms) | All rows (ms) | Peak RSS (KiB) |
|---|---:|---:|---:|---:|
| `292ee667` | 10,000 | 72.72 → 24.00 | 72.75 → 52.70 | 41,196 → 40,876 |
| `292ee667` | 100,000 | 79.88 → 23.72 | 573.16 → 465.68 | 107,692 → 107,512 |
| `1679e800` | 10,000 | 75.69 → 25.23 | 75.74 → 54.86 | 41,192 → 40,768 |
| `1679e800` | 100,000 | 94.42 → 35.06 | 609.04 → 506.32 | 103,460 → 103,228 |

The two experiments used their own baseline runs. The second shared
the host with other verification. The worker now reuses the listing
metadata and MIME results, and publishes the first batch after at most
4,096 entries. Both experiments used local storage.

### Three-way comparison

The [additional listing runs](benchmarks/toolkit-listing-comparison-0.3.csv)
used one warm-up and seven measured runs per build and directory size.
Each row shows the median for the pinned baseline, main at the time and
the toolkit, in that order. The local run used `669e380f`, `016ab161` and
`9697a05e`. The earlier read-only SSHFS run used `669e380f`, `ac865515`
and `1465ea56`. That mount served a memory-backed directory on a local
virtual machine. Network results only cover those earlier revisions.

| Storage | Files | First batch (ms) | All rows (ms) | Peak RSS (KiB) |
|---|---:|---:|---:|---:|
| Local | 10,000 | 73.30 / 73.21 / 30.72 | 73.33 / 73.23 / 56.02 | 41,120 / 36,352 / 35,572 |
| Local | 100,000 | 107.48 / 107.41 / 36.95 | 685.25 / 685.29 / 559.30 | 103,492 / 98,620 / 91,692 |
| SSHFS | 10,000 | 70.54 / 71.07 / 64.38 | 133.02 / 129.59 / 117.01 | 42,144 / 36,832 / 37,132 |
| SSHFS | 100,000 | 271.39 / 236.50 / 240.87 | 1,405.97 / 1,367.43 / 1,238.82 | 100,284 / 99,084 / 80,612 |

On local storage the first batch in a 100,000-entry directory arrived 70 ms
earlier than on either reference. Over SSHFS that first batch took
4.37 ms longer than on the main revision used in that test. Loading all rows
finished sooner on both mounts.

## Limits of this comparison

The [acceptance plan](ui-toolkit.md#measuring-the-change) calls for
a comparison against each immediate parent as well. These runs
sample selected revisions. The three-way comparison predates the
integration of main at `eee45b5a`. Its figures describe the commits in
the tables. Later checks identify their own revisions and sample
sizes. A virtual display cannot measure physical scanout or
VRR. Other drivers, refresh rates and background workloads can
change the result.
