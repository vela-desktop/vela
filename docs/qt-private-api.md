# Removing private Qt imports from Vela

> **Status:** Accepted. **Checked:** 18 December 2026, draft #395.
>
> **Remaining:** Validate the integrated QML changes, implement surface discovery
> and verify the resulting packages against a Qt upgrade. See [Stages](#stages).

Vela 0.3 on `main` should keep starting after a distribution upgrades Qt
without making users rebuild their desktop for a change to Qt internals.
Keep the existing Wayland protocols, per-surface blur regions, minimize
targets and shortcut semantics. Add no KDE dependencies. The measurable
goal is zero direct private Qt imports in the four shipped Qt Quick
executables. A separate upgrade test must check that the desktop still
works with the distribution's libraries.

## Stages

| Stage | State in this draft | Exit condition |
|---|---|---|
| 1. Shortcut recording | Implemented | The recorder uses keyboard focus and its standalone test links without the private window bridge. |
| 2. QML compilation | Bytecode and shell optimizations in draft | Repeat the 60 Hz notification latency and energy tests and compare the integrated build with main. |
| 3. Window surfaces | Protocol prototype only | Verify discovery on the real shell, Settings and authorization prompt before deleting the bridge. |
| 4. Build and packaging | Full recorder and AOT application checks | Check all four linked programs, production build dependencies and upgrades before retiring the Arch notice. |

Stages 2 and 3 address independent dependencies. Stage 1 alone leaves
Settings linked to the bridge through Vela.Controls.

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
In the integrated Release build on Qt 6.12.1, all four programs have
zero AOT imports and three remaining private imports each, all from
`QWaylandWindow`. A symbol count alone cannot establish compatibility
across Qt versions.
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
  overdraw or clip shadows during expressive overshoot.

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
recur in reverse order. Verify moving edges, expressive overshoot, output
removal and reversal on the integrated build. Repeat with the shadow
layers disabled to separate their cost.

### Before merge

Follow [Performance](performance.md) and rerun against current main with
identical build settings. Include a slower CPU, physical outputs and VRR.
Check idle CPU and device energy with a quiet baseline. Keep the limits of
+5% median launch time and CPU per sequence, +1 ms p95 input latency and
no reproducible increase in missed frames or p95 frame interval. Revisit
the changes if a regression repeats. The draft keeps the rebuild guidance
until both private dependencies and the upgrade checks are resolved.

## 3. Discover each client's own surfaces

The proposed `vela_surface_discovery_v1` global only announces existing
objects on the client's Qt Wayland connection. It takes no requests to
look up arbitrary IDs. Use two events so the event name identifies the role.

| Event | Arguments | Client association |
|---|---|---|
| `layer_surface` | surface, namespace, nullable requested output | Match the configured layer scope and output on this connection. |
| `toplevel_surface` | surface | Match the single eligible Settings main window. |

Send the existing `wl_surface` as an object argument, never a new object
or a numeric ID. Verify ownership of **every** resource against the
subscribing `wl_client` before sending. Apply the [global policy](security-model.md)
and test with two clients using identical namespaces. No PID, title,
app ID or namespace grants authority. Drop listeners on disconnect.
Keep standard protocols available to third-party clients.

### Association and ordering

- Register each window before showing it. In [layer creation](../compositor/src/layer.c)
  preserve the original requested output before Vela chooses one under the
  cursor. Null means the compositor chooses. Use the effective LayerShellQt
  request, including its default to the window's screen. The
  [shell controller](../shell/src/shellcontroller.cpp) can explicitly
  retarget a panel. Never hard-code Start as always requesting null.
- Handle one taskbar and one polkit veil per requested output. The polkit
  dialog requests the active screen. On hotplug invalidate associations
  before reusing a screen. wlroots exposes the resolved output and a client
  may have bound it more than once. Verify the client-side mapping against
  Qt's `QWaylandScreen::output()`. If the original proxy cannot be identified,
  use an unambiguous output identity or decline the match. Never substitute
  an unrelated client's output resource.
- Settings currently needs one main toplevel with full-window glass.
  Exclude popups. If more than one eligible window or surface exists,
  suspend the association until it is unique. Multiple independent toplevel
  regions need a future explicit association. Titles and app IDs can change
  or coincide.
- Bind on Qt's default queue before creating roles. Announce a role before
  its initial configure, on the same connection. For a late bind, replay
  live roles and request an update. Late replay cannot guarantee blur on
  the first buffer. Avoid blocking roundtrips on panel open. A separate
  event queue can dispatch after configure even with correct wire order.

### Lifetime and consumers

Qt owns each surface. Ignore null objects from events queued across
destruction. Use public `QPlatformSurfaceEvent` notifications and guarded
window references to invalidate mappings on platform teardown. A role,
a platform window and a Wayland surface have distinct lifetimes. Track
the current generation, discard stale notifications and clear borrowed
references on hide or teardown before use. Validate delayed events and
rapid remaps before relying on the two-event design. If ordering cannot
disambiguate generations, extend the protocol before shipping.

A quick reopen can give the same surface a new role. Reconcile duplicate
events without creating a second live background effect. Reapply the
latest region on remap even if the rectangle is unchanged. After
[graphics release](shell-graphics-memory.md) or an output move, discard
the old effect and bind the replacement. Numeric IDs can be reused.

- [BackgroundEffects](../common/src/backgroundeffects.cpp) keeps the latest
  requested region, including rounded and empty regions. Wait for discovery
  and blur capability in either order. Keep the existing
  [commit handling](../compositor/src/scene/effects.c). Without discovery,
  use opaque fallbacks, including Settings with Window Glass on another
  compositor. This loses external blur until Qt exposes a public API.
- [ForeignToplevel](../shell/src/foreigntoplevels.cpp) must replay pending
  button rectangles on discovery and invalidate its per-window cache on
  replacement. Preserve empty rectangles and the compositor's fallback
  target. Continue using standard `set_rectangle`.
- Files never requests blur. Avoid eager discovery there, including through
  [controls installation](../common/src/controls.cpp).

**Evidence and remaining tests.** A Qt 6.12.1 raster probe on wlroots 0.20
used Vela's effects code. On both roles the trace showed the blur request
before the first buffer on initial show, quick reopen and explicit
destruction followed by show. No surface destroy occurred between the
first two mappings. The third followed an explicit destroy. Suppressing
the event removed all three applications of blur. This probe exercised
one window at a time and did not verify Vulkan presentation or matching.

Extend `PanelGraphics` and `PanelBlur` in
[the shell tests](../tests/functional/test_shell_look.py). Check first-frame
pixels and protocol order, repeated hide/show, destruction before dispatch,
duplicate roles, late binding, disconnect, output removal and migration.
Exercise keyboard and pointer triggers, minimize on each taskbar, the
prompt and veils, and Settings resize and theme changes. Cover 100%, 125%
and 150% at available rates from 60 to 360 Hz, mixed refresh and VRR.
Report unsupported hardware separately.

## 4. Build, CI and release gates

1. After moving both consumers, delete `vela-wayland-window`, its links
   and obsolete test. Replace its coverage with discovery tests. Remove
   the top-level private lookup and warning suppression. Keep
   `Qt6::GuiPrivate` local to the optional RHI text test. Build all consumers
   with tools off and private development headers absent, then with tools
   on. Review Fedora, Ubuntu and CI build dependencies separately.
2. Run [the import check](../scripts/check-qt-imports.py) on linked ELF
   targets. It rejects private version tags, `QQmlPrivate::AOT` helpers and
   `QNativeInterface::Private`. CTest runs the full check on
   the standalone recorder and `--qml-only` on each built application.
   The latter rejects AOT helpers while the window bridge is still linked.
   Remove that restriction after migration and check release builds with
   tools off too. Exercise both passing and failing binaries.
   The [static image](static-checks.md) has neither build artifacts nor the
   Qt toolchain. Put source checks for forbidden includes and links in
   `scripts/ci/static` and check actual binaries in build and package tests.
3. In disposable systems build against one Qt release, upgrade Qt Base,
   Declarative, Wayland and LayerShellQt together, then launch the unchanged
   packages with cold and warm caches. Test shell login, recovery, Files,
   Settings, blur and a mock authorization prompt. Verify Arch, Fedora
   and Ubuntu packaging and keep older release branches independent.
4. Only after both dependencies and the upgrade checks are resolved,
   retire the Arch hook and helper together with their PKGBUILD entries,
   smoke checks, packaging tests and rebuild instructions. Until then the
   [current guidance](development.md) still applies.
