# Vela 0.3 toolkit measurements

The [toolkit](ui-toolkit.md) made the first text in Files and shell menus
visible sooner on one Radeon system. A warm Files menu took 14.95 ms
at the 95th percentile, down from 48.29 ms. The largest uncertainty is
[process memory](#memory). Several runs exceeded the proposed 1 MiB
limit. These measurements cover development builds on virtual outputs.

## What changed

Compare each snapshot with `669e380f`, the pinned main revision.
[The migration table](ui-toolkit.md#migration-across-vela) describes the
remaining local responsibilities.

| Stage | Changes in the measured series | Checks |
|---|---|---|
| Shared rules | `6796302d` put the shared menus in Vela.Controls. `9d259431` made window ownership explicit. `4ec2a813` added input routing. `e14d702c` and `16555418` covered appearance snapshots and window materials. | Both styles, keyboard and pointer transitions, focus return, assistive actions, live language, text and contrast. The gallery at `259b0e28` runs each case without a desktop session. |
| Independent app | `23dd5bf7` added the standalone build and `f233ca52` the notebook. | Standalone GCC Release and Clang Debug each passed nine tests. Two simultaneous windows retain independent drafts, reject stale replies and survive a compositor restart with `297b85ed`. |
| Desktop use | Files and Settings adopted commands, navigation and feedback. The shell shares command placement and preference controls. The prompt shares answer and input handling. | Files menus at `29240add`, shell menus and Settings at `0d6f2dc7`, and the listing worker through `1679e800`. The latter includes the selection and watch fixes. |

### Code and consumers

The diff through `1679e800` counts renames once with
`git diff --numstat -M -z 669e380f 1679e800`. Production includes
adapters and wrappers. The C count includes shared C headers. The
gallery count includes its Settings fixtures. Each file has one category.

| Group | Changed files | Added | Removed | Net |
|---|---:|---:|---:|---:|
| Build, checks, packaging | 25 | 439 | 126 | 313 |
| Docs | 18 | 1476 | 73 | 1403 |
| Gallery and fixtures | 15 | 1550 | 0 | 1550 |
| Notebook | 7 | 1047 | 0 | 1047 |
| Production C | 11 | 144 | 27 | 117 |
| Production C++ | 54 | 5017 | 1258 | 3759 |
| Production JavaScript | 1 | 25 | 2 | 23 |
| Production QML | 111 | 4184 | 1830 | 2354 |
| Protocol | 1 | 5 | 1 | 4 |
| Tests | 100 | 9494 | 512 | 8982 |
| Translations | 7 | 1014 | 0 | 1014 |
| Total | 350 | 24,395 | 3,829 | 20,566 |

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

On 26 December 2026 both builds used Clang 23.1.7 Release, x86-64-v3,
Qt 6.12.1, wlroots 0.20.3 and Vulkan on a Ryzen 9 9950X and Radeon RX
9070 XT with Mesa RADV 26.3.3. The host ran CachyOS, kernel
7.4.0-4-cachyos, on AC with the performance governor. The virtual
output was 1920 × 1080 at 60 Hz and 100% in the default style with
English strings. The processes shared the same set of eight cores and
their SMT siblings. Separate validation jobs ran on other cores during
some trials. They could affect file sharing and memory bandwidth.

Each of five pairs used a fresh compositor, bus, XDG directories and
application. Order alternated between pairs. For Files and Settings,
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
affect subsequent work and was identical for both builds.

For menus, send a right click, then Home and Right for the first
submenu, and Escape to close. For Start, use Super. For Settings,
send the page command over the same local socket as a second instance
and return to System between visits. Check both the heading change and
the first visible body text. The body probe needs an absolute contrast
threshold because its previous text can have similar contrast.

## Opening latency

All values are milliseconds. A pair of numbers reads **baseline → candidate**.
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
increases fit within one 16.67 ms refresh.

The [individual trials](benchmarks/toolkit-0.3.csv) retain the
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

## Memory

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

Each workload exceeds the proposed 1 MiB allowance in at least one
column. File-backed sharing varied across runs. For example, warm
desktop PSS increased by 6,027 KiB, while its anonymous part fell from
62,916 to 61,576 KiB. Anonymous memory alone cannot establish that the
PSS budget passed.

The shell's release and rebuild events occurred on every delayed
reopen and on the extra untimed opening. No warm opening released
graphics. After the delayed close the shell held 274,968 KiB of
resident VRAM plus GTT in both builds. Files and Settings kept their
windows and held 132,640 and 131,600 KiB respectively, unchanged.
These values come from the client's DRM file descriptors with each
client ID counted once.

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
4,096 entries. The measurements do not establish network filesystem
cost.

## Remaining checks

The [acceptance plan](ui-toolkit.md#measuring-the-change) also calls for
the other five Settings pages, repeated batches in a quiet process,
motion trials and 180 Hz search. The comparisons above sample specific
changes against the pinned revision. They do not measure each
intermediate revision against its immediate parent. Physical outputs,
VRR and other GPU vendors need separate runs.
