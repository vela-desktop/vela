# Removing private Qt imports from Vela

> **Status:** Accepted. **Checked:** 17 December 2026, `37269e39`.
>
> **Remaining:** Measure the QML compiler change, implement surface discovery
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
| 2. QML compilation | Experiment only | Accept bytecode after measuring the same workloads on both builds, or record the regression and keep native compilation. |
| 3. Window surfaces | Protocol prototype only | Verify discovery on the real shell, Settings and authorization prompt before deleting the bridge. |
| 4. Build and packaging | Import check on the recorder test only | Check all four linked programs, production build dependencies and upgrades before retiring the Arch notice. |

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
the private version. Other AOT helpers have ordinary symbol versions. A
symbol count alone cannot establish compatibility across Qt versions.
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

[Qt's bytecode mode](https://doc.qt.io/qt-6/qt-add-qml-module.html)
keeps the bytecode cache and omits the native code for bindings and
functions. For the candidate set the following target property on
`vela-controls`, `vela-bluetooth-ui`, `vela-shell`, `vela-settings`,
`vela-files` and `vela-polkit-prompt`:

```cmake
set_property(TARGET ${target} PROPERTY QT_QMLCACHEGEN_ARGUMENTS "--only-bytecode")
```

Keep QML and JavaScript sources embedded. Qt can discard compiled units
after an upgrade and recompile from source. Avoid `DISCARD_QML_CONTENTS`.
`NO_CACHEGEN` would also lose the precompiled bytecode.

An exploratory build at `-O1` with bytecode and a different Wayland bridge
removed all observed AOT imports. The shell executable went from 17.11 to
5.18 MiB. Two variables changed. File size measures neither executed code
nor launch time. The production compiler settings remain unchanged.

**Decision experiment.** Follow [Performance](performance.md). Build the
same revision in two worktree-local build directories with identical
release flags, differing only in the property above. Compare the final
combined candidate with current main as well. Verify executable paths,
compiler, Qt, GPU, driver, renderer, refresh, scale, theme and power mode.
Use isolated sessions with the same inputs and separate caches. Record
cold and warm results separately. Alternate build order over at least
30 paired runs per workload and report median, p95 and missed frames.

- Measure launch to first presented frame for shell, Settings and Files.
  Exercise the prompt with the test agent only.
- Open Start by Super and by click. Measure input to first visible change
  and to the settled panel. Repeat with Quick Settings and the notification
  center, both within and beyond the ten-second graphics retention window.
- Measure frame intervals and CPU time over the full entrance and exit,
  including a reversal. Include 60 Hz and high refresh, mixed outputs and
  fractional scale. Check idle CPU after the animation.

Proposed acceptance budgets are at most 5% regression in median launch
time and CPU per sequence, at most 1 ms more p95 input latency, and no
reproducible increase in missed frames or p95 frame interval. Repeat noisy
comparisons. Record raw sample counts, failures and hardware gaps before
deciding. If the cost exceeds budget, retain AOT and the rebuild guidance
while investigating the expensive bindings.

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
   `QNativeInterface::Private`. Today CTest checks the standalone recorder.
   Extend it to the four production targets after migration, including
   release builds with tools off. Exercise both passing and failing binaries.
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
