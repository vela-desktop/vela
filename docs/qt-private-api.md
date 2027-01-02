# Removing private Qt imports from Vela

> **Status:** Accepted on main for 0.3. **Checked:** 29 December 2026.
>
> **Remaining:** Repeat performance measurements and verify unchanged
> packages across a coordinated Qt upgrade. See [Stages](#stages).

Vela 0.3 on `main` should keep starting after a distribution upgrades Qt
without making users rebuild their desktop for a change to Qt internals.
Keep the existing Wayland protocols, per-surface blur regions, minimize
targets and shortcut semantics. Add no KDE dependencies. The measurable
goal is zero direct private Qt imports in the four shipped Qt Quick
executables. A separate upgrade test must check that the desktop still
works with the distribution's libraries.

## Runtime checks on main

The original [#395](https://github.com/vela-desktop/vela/pull/395) checks
covered links to Qt. A string passed to `QObject::inherits()` can still
depend on the C++ name behind a QML type without leaving an ELF import.
Seven such checks were present at `94c3a439`. Vela now uses these interfaces:

- [Audio](audio.md) checks which GLib context dispatches the first Qt
  timer and subsequent retries. The connection starts only when the default
  context is running.
- [Wheel scrolling](../common/src/wheelscroller.cpp) and
  [icon alignment](../common/src/pixelaligneditem.cpp) use the
  [public properties and methods](../common/src/quickitems.h) of Flickable.
  The enum keys of `orientation` and `flow` distinguish list and grid axes
  from ordinary numeric properties with the same names.
- The [shell](../shell/src/main.cpp) checks the renderer properties of
  Shape before refreshing curve paths. The [corner diagnostic](../common/src/controls.cpp)
  checks the image's painted dimensions and the `Ready` value of `status`.

The [source check](static-checks.md) rejects the seven original uses.
The [ELF check](../scripts/check-qt-imports.py) also covers the installed
inhibit portal. On Qt 6.12.1 the isolated audio tests cover both GLib modes,
and the headless Vulkan test checks Start's two curve shapes after graphics
release. These checks cover one Qt version. Keep the package upgrade test
and Arch advisory below.

## Stages

| Stage | State in this draft | Exit condition |
|---|---|---|
| 1. Shortcut recording | Implemented | The recorder uses keyboard focus and its standalone test links without the private window bridge. |
| 2. QML compilation | Bytecode and shell optimizations in draft | Repeat the 60 Hz notification latency and energy tests and compare the integrated build with main. |
| 3. Window surfaces | Implemented | The compositor identifies the client's own roles. The shell, Settings and prompt use the standard protocols without the private bridge. |
| 4. Build and packaging | Source and ELF checks implemented | Verify distro builds and upgrades before retiring the Arch notice. |

Stages 2 and 3 address independent dependencies. The last three private
imports came through Vela.Controls, including in Files.

## Baseline and scope

[#363](https://github.com/vela-desktop/vela/pull/363) isolated the private
`QWaylandWindow` API in `common/src/waylandwindow.cpp`. Qt 6.12.1 still
exposes only the Wayland [application and screen interfaces](https://doc.qt.io/qt-6/qnativeinterface.html)
publicly. Even those native interfaces have limited compatibility guarantees.
A second dependency comes from C++ generated for QML bindings and functions.

Direct undefined dynamic symbols on the baseline, Qt 6.12.1, Linux x86-64,
counted with `nm -D -C -u`:

| Program | `QQmlPrivate::AOT*` | `QNativeInterface::Private::*` | `@Qt_6_PRIVATE_API` |
|---|---:|---:|---:|
| vela-shell | 36 | 3 | 6 |
| vela-settings | 37 | 3 | 6 |
| vela-files | 36 | 3 | 6 |
| vela-polkit-prompt | 35 | 3 | 6 |

The columns overlap. Three AOT imports and all three window imports carry
the private version. Other AOT helpers have ordinary symbol versions.
With bytecode alone (commit `2a7aeb02`), each application still imported
three private `QWaylandWindow` symbols. With discovery, **all three columns
are zero for every application** in Qt 6.12.1 Release builds with tools
both enabled and disabled. A symbol count alone cannot establish
compatibility across Qt versions.
On Arch the prompt is installed under `/usr/lib/vela`. In builds use target
paths so a different libexec directory works too.

LayerShellQt 6.8.4 itself imports 24 private Qt symbols on this system.
The distribution maintains that library. Keep it in the runtime tests.
KWayland would move another such dependency into the distribution and add
a runtime requirement. A versioned plugin would still require Vela to
build against private headers. Manual vtable access would leave an
unchecked ABI assumption. Reimplementing all three protocols would
duplicate surface state and change focus semantics.

## 1. Shortcut recording

[CustomShortcuts](../settings/src/customshortcuts.cpp) already requests a
dedicated keyboard from Qt's seat for the keymap and active group. Use the
surface supplied by [keyboard enter](https://wayland.app/protocols/wayland#wl_keyboard:event:enter)
immediately to request the standard inhibitor. Never retain the borrowed
surface or replace Qt's listener. Check the requested window against Qt's
focus before and after registry dispatch and on enter. Ignore null surfaces
and duplicate enters. Keep the existing keymap roundtrip. Do not rely on
it as a guarantee of focus.

Leave ends that recording's keyboard subscription and releases the
inhibitor, even when the next window belongs to the same connection.
Stopping twice is safe. Without the manager, ordinary keys can still
be recorded and compositor shortcuts may act. The `recording` property
tracks an inhibitor request, not compositor confirmation. Preserve the
reserved combinations in [Keyboard](keyboard.md#9-custom-shortcuts).

The two-window Qt test passed against an isolated wlroots seat and the
Vela headless compositor. Against the baseline recorder the isolated test
still saw an inhibitor after focus moved. Run the same case in a full build
with `VELA_TEST_FILTER=ShortcutRecording ctest --test-dir build -R '^functional-apps$' -V`.
Also exercise Record, Win combinations, Esc, layout changes, window closure
and a missing manager. Keep the same virtual keyboard for each sequence.

## 2. QML compilation and performance

This draft builds the six production QML modules in
[bytecode mode](https://doc.qt.io/qt-6/qt-add-qml-module.html).
[The build](../CMakeLists.txt) sets `QT_QMLCACHEGEN_ARGUMENTS` to
`--only-bytecode` on the four applications above, `vela-controls` and
`vela-bluetooth-ui`. Keep QML and JavaScript sources embedded so Qt can
recompile if it discards a cached unit after an upgrade. Avoid
`DISCARD_QML_CONTENTS`. `NO_CACHEGEN` would lose precompiled bytecode too.

On Qt 6.12 and later, also pass `--no-aot-validation` in bytecode mode.
Qt 6.12.1 generates a validator even when the list of native bindings is
empty. Release builds optimize it away. In Debug builds with coverage
or sanitizers, all four applications still imported the private
`AOTLookupValidation::validateLookupSignature` helper. Disabling the
unused validator removed that import in both builds. Keep the ELF checks
enabled in each configuration.

### What the draft changes in the shell

The combined candidate (M) addresses work done on every animation frame.

- [PanelMotion](../common/controls/PanelMotion.qml) reads the animated
  progress only on axes with a nonzero offset or a nonidentity scale.
- Only the taskbar on the display showing Start highlights its button.
  This saves updates on other displays. The integrated version binds the
  output to the window's screen so it can also follow output changes.
  The measured prototype sampled it on open.
- [Shadow](../common/controls/Shadow.qml) caches the strips of Quick
  Settings and both notification center panels in Vulkan layers aligned
  to the window at rest. Filtering is smooth only in motion. Contents and
  compositor blur remain live. Start keeps direct drawing after a cached
  variant showed a seam at 125%. The layers cost memory and may increase
  overdraw. The original window-sized cache clipped the trailing edge
  during expressive overshoot. Each layer now extends only on the entry
  side by the maximum overshoot rounded up to a multiple of four logical
  units. This keeps the cache aligned at 25% scale steps without resizing
  it during the animation. Default motion and disabled effects add no margin.

### Local measurements, 17–18 December 2026

A is the AOT build at `45da6590` in this draft. B changes only the
compiler property. M adds the three shell changes above to B. The results
below describe the prototypes before integration. Keep the two comparisons
separate. They do not isolate the cost of each optimization.

Release builds with GCC 16.2.1, x86-64-v3, Qt 6.12.1, Ryzen 9 9950X in
performance mode, Radeon RX 9070 XT and Mesa RADV 26.3.2 on CachyOS.
One instrumented compositor build, Vulkan, threaded Qt Quick, headless
outputs and virtual vblank with `VELA_SYNC_FILE=0`. Each row uses 30
matched pairs in alternating order. Times in ms, arrows from A to the
candidate. The first presented frame containing a layer can still be
transparent. This approximates response time and excludes physical scanout.

**Compiler alone, A → B.** 480 launches at 1080p, 180 Hz, 100%. Cold
means a fresh process with an empty XDG cache. Warm reuses the cache on
restart. The OS page cache is shared. Shell launch ends when both wallpaper
and taskbar have appeared. The prompt uses synthetic input.

| Application | Cold median | Warm median | Warm p95 |
|---|---:|---:|---:|
| Shell | 374.92 → 369.30 | 139.47 → 134.11 | 148.61 → 140.20 |
| Settings | 555.63 → 553.64 | 111.89 → 111.11 | 116.80 → 116.59 |
| Files | 338.89 → 334.39 | 111.12 → 111.24 | 112.44 → 116.34 |
| Prompt | 288.80 → 289.28 | 74.20 → 74.40 | 74.94 → 75.33 |

Across 960 panel sequences, median shell CPU for an eight-action block
changed by −0.53% at 60 Hz and +1.82% at 180 Hz. CPU p95 rose by 11.8%
and 9.2% with substantial drift. Frame interval p95 stayed at one refresh.
In 600 follow-up sequences with matched input phase the three initial
budget overruns did not recur.

**Combined shell, A → M.** Single uses 1080p at 60 Hz and 100%. Mixed
uses 1440p at 180 Hz and 125% plus 1080p at 60 Hz and 100%. Use isolated
sessions, 180 synthetic desktop entries, fixed wallpaper, left-aligned
taskbar and empty notification history. Sum shell process CPU across all
actions in a cycle before taking medians. Misses count primary output
vblanks across all cycles per build.

| Profile and graphics state | CPU median | Change | CPU p95 | Misses |
|---|---:|---:|---:|---:|
| Single, retained | 62.40 → 62.27 | −0.20% | 71.35 → 70.93 | 0 → 0 |
| Mixed, retained | 128.86 → 117.07 | −9.15% | 143.70 → 135.77 | 0 → 1 |
| Single, first | 73.65 → 73.89 | +0.34% | 81.09 → 80.67 | 8 → 13 |
| Single, released | 60.28 → 60.72 | +0.73% | 65.51 → 67.93 | 0 → 0 |
| Mixed, first | 106.73 → 100.45 | −5.88% | 120.58 → 121.79 | 0 → 0 |
| Mixed, released | 90.21 → 85.74 | −4.96% | 102.65 → 93.11 | 1 → 1 |

- Retained uses 480 sequences with graphics resident. Each cycle includes
  a Start click, a Start reversal, Quick Settings and Notifications.
- First and released use 120 fresh shells and 720 sequences. Rotate panel
  order, match input phase and use Super, Super+A and Super+N. Close after
  420 ms and allow 290 ms for exit. Confirm release and rebuild in the
  logs after the ten-second retention window. Reopen Start by taskbar
  click and the other panels by keyboard. Cold shell launch medians were
  422.33 → 422.22 single and 420.28 → 422.35 mixed.

The mixed profile saved CPU in all three cycles. For the first cycle
the paired 95% bootstrap interval for the median difference was −7.54 to
−3.27 ms. Single was inconclusive at −1.19 to +2.28 ms. At 60 Hz the
notification center exceeded the +1 ms input p95 budget on first open
(34.90 → 39.76) and after release (24.81 → 26.33). Both intervals for
the difference include zero. First-open misses for this panel rose from
1 to 7. Repeat under quiet conditions before deciding.

**GPU and visual checks.** Shell graphics engine time from DRM fdinfo for
the first three-action cycle was 3.309 → 3.064 ms single and 7.447 → 7.488 ms
mixed. The four intervals for first and released cycles include zero.
Median resident shell VRAM after the third close rose by 2.66 MiB single
and 4.35–4.44 MiB mixed. An unrelated GPU workload remained active during
the cold series. All 120 idle samples showed flat shell and compositor
graphics counters, yet median device utilization was 87.7%. The separate
power check saw 299 W at 94% utilization after the sessions exited.
Energy per cycle remains unknown.

Settled screenshots at 100% and 125% differed by at most two channel
levels. At 150% and 360 Hz a larger difference in the Start icon did not
recur in reverse order. Verify output removal and reversal on the
integrated build. Repeat with the shadow layers disabled to separate their cost.

The [shadow test](../common/tests/expressive/tst_shadow.qml) freezes the
entrance at peak overshoot. All four directions failed before padding
and passed afterwards. In a separate headless Vulkan comparison at 100%,
125% and 150%, Quick Settings retained its bottom shadow over a white
wallpaper. At 150% the notification center also retained its right shadow
with default controls and expressive motion. The sampled edges of both
panels at rest were unchanged at all three scales.

### Before merge

Follow [Performance](performance.md) and rerun against current main with
identical build settings. Include a slower CPU, physical outputs and VRR.
Check idle CPU and device energy with a quiet baseline. Keep the limits of
+5% median launch time and CPU per sequence, +1 ms p95 input latency and
no reproducible increase in missed frames or p95 frame interval. Revisit
the changes if a regression repeats. The draft keeps the rebuild guidance
until both private dependencies and the upgrade checks are resolved.

## 3. Discover each client's own surfaces

The [discovery protocol](../protocols/vela-surface-discovery-v1.xml)
returns an existing `wl_surface` on Qt's own connection. It carries no blur
or animation state. The [server](../compositor/src/discovery.c) checks
the surface's owning `wl_client` against the subscriber for every match.
The [global policy](security-model.md) hides discovery from sandboxed
clients and Xwayland. Standard protocols remain available independently.

### Pointer hover in 0.3

Version 2 of the discovery manager also tells a client whether the seat
pointer is over one of its surfaces and available for hover. A hidden
cursor suppresses hover. The manager sends one bit on binding and when
that client's value changes. The event is independent of blur, watches
and the number of windows on the connection. There is no message per
motion or for a change between two other clients.

A single Wayland pointer enter can mean that the mouse reached a button
or that the bar moved under a hidden pointer. Qt can also coalesce a
motion ending at the same coordinates as the last one before a touch.
In the real taskbar test the first case lost the preview, and treating
every enter as motion showed a tip while the pointer was hidden.
The compositor knows both focus and cursor state. The toolkit follows
its hint until the manager goes away. Version 1 clients still work, and
without the hint the toolkit uses Qt mouse, pen and touch events.
In that fallback an enter can still come from a moving window.
Files recovered across compositor restarts in both directions between
versions 1 and 2 on Qt 6.7.2, 6.8.2, 6.11.2 and 6.12.1.

### Association and ordering

| Request | Unique match among the client's live roles |
|---|---|
| `watch_layer(scope, output)` | Layer namespace and requested output name, empty for compositor choice |
| `watch_toplevel()` | One xdg_toplevel, excluding popups |

The [layer hook](../compositor/src/layer.c) records the request before
choosing the output under the cursor. An output name works across multiple
bindings of the same output. The shell reads the effective LayerShellQt
screen on every show, including its fallback to the window's screen.
Taskbars and prompt veils specify an output. The prompt dialog leaves
the choice to the compositor. In 0.3 a key needs both one live role and
one owner. Showing another window with the same key revokes the first
local watch immediately, even before the second role exists. Closing
either window renews the surviving watch after Qt finishes hiding it.
The server also answers null to duplicate subscriptions on a connection.
A live unmapped role still counts. Multiple independently blurred toplevels
would need a stronger association.

The original two broadcast events could leave a stale role announcement
in the queue at a rapid reopen. Instead, [SurfaceWatch](../common/src/surfacewatch.cpp)
creates a watch per showing on Qt's default queue. It destroys the watch
on hide or public `QPlatformSurfaceEvent` teardown. Queued events for the
old proxy cannot reach its replacement. A role can disappear while Qt
keeps its surface, and a destroyed surface's numeric ID can be reused.

Each watch gets a nullable `surface` event on creation, change and
`refresh`. The server includes unmapped roles, so a late subscription can
recover. For an existing watch, role creation triggers the event before
initial configure. Late registration cannot guarantee first-buffer blur.
Zero or multiple matches revoke the association. A proxy destroyed before
dispatch can also arrive as null. The GUI thread creates effects only during
ready dispatch. A notification click can still refer to the current
match synchronously. Hide or role loss invalidates it for all clients. Qt retains ownership. No synchronous round
trip is needed.

### Consumers and evidence

- [BackgroundEffects](../common/src/backgroundeffects.cpp) keeps the latest
  rounded or empty region across role changes. It keeps at most one
  live standard effect per window and drops it on invalidation. An entering
  panel can start with an empty region, so bind the effect on discovery
  before the first visible region needs it. The compositor's existing
  [commit handling](../compositor/src/scene/effects.c) still applies.
  Without discovery, panels and Settings use opaque backgrounds. Window
  Glass loses blur on other compositors. Files uses the same window
  registration and always keeps its background opaque. Losing the blur
  capability only drops the effect. Activation and minimize targets still
  use the shared watch. The [window test](../common/tests/windows_test.cpp)
  checks recovery on both windows, including an explicit clear during
  ambiguity. [Wayland traces](../tests/functional/test_apps.py) check for
  duplicate effects.
- [ForeignToplevel](../shell/src/foreigntoplevels.cpp) keeps dirty button
  rectangles per panel and sends standard `set_rectangle` requests on
  discovery. Later changes share an asynchronous refresh per taskbar.
  Losing the role marks all its rectangles dirty for replay. Without a
  match the compositor retains its fallback target.
- The [socket test](../compositor/tests/discovery_test.c) uses two clients
  with identical namespaces, different requested outputs, a role change on
  a retained surface, a stale queued event, late binding, ambiguity,
  destroyed proxies and disconnect. It simulates the role hooks.
- On Qt 6.12.1 and wlroots 0.20, [real shell traces](../tests/functional/test_shell.py)
  check discovery before configure and blur before the first buffer on
  repeated panel openings. They check destruction explicitly across output
  moves. [Pixel tests](../tests/functional/test_shell_look.py) cover moving
  panels and reopening after graphics release. The headless Vulkan tests
  also cover Window Glass in Settings, minimize on both taskbars and a
  [mock prompt](../tests/functional/test_polkit.py) with a veil on the
  other output. The integrated build passed 49 targeted CPU tests
  and 16 headless functional tests. These replace the raster prototype
  as evidence for discovery.

Remaining coverage includes external compositors, Settings live theme
changes and the physical display matrix at 100%, 125% and 150%, 60–360 Hz,
mixed refresh and VRR. Headless checks do not establish presentation
timing or energy use.

## 4. Build, CI and release gates

1. Production builds omit the private bridge and the explicit GuiPrivate lookup.
   Only the [RHI glyph test](../common/tests/text_rendering.cmake) uses
   `Qt6::GuiPrivate` with tools enabled. Fedora still needs the
   [WaylandClient metatypes](updates.md) from its private development
   package. The updater keeps the private header package for old
   Ubuntu revisions without a dependency list. A clean tools-off build
   passed with Qt6GuiPrivate lookup disabled on a host with headers
   installed. Verify on distro images without the headers too.
2. The [static lane](../scripts/ci/static/qt-private.sh) checks sources
   and CMake. For the recorder and all four applications, [CTest](../cmake/CheckQtImports.cmake.in)
   runs the toolchain's `nm` on an absolute target path and pipes its output
   to the [ELF check](../scripts/check-qt-imports.py). Either command failing
   or an empty symbol list fails the test. The lock screen and the problem
   reporter and the inhibit portal are checked too. None may need an OpenGL library
   directly. The check rejects private version
   tags, `QQmlPrivate::AOT` and `QNativeInterface::Private`. GNU nm and
   llvm-nm passed on both builds. The previous four binaries fail the
   stricter check. For a packaged binary, use
   `cmake -P build/CheckQtImports.cmake -- /absolute/path/to/binary`
   after configuring with tools enabled.
3. In disposable systems build against one Qt release, upgrade Qt Base,
   Declarative, Wayland and LayerShellQt together, then launch the unchanged
   packages with cold and warm caches. Test shell login, recovery, Files,
   Settings, blur and a mock authorization prompt. Verify Arch, Fedora
   and Ubuntu packaging and keep older release branches independent.
4. Only after both dependencies and the upgrade checks are resolved,
   retire the Arch hook and helper together with their PKGBUILD entries,
   smoke checks, packaging tests and rebuild instructions. Until then the
   [current guidance](development.md) still applies.
