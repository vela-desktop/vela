# Vela UI Toolkit

> **Status:** Proposed. **Checked:** 22 December 2026, `04114e25`.
>
> **Remaining:** Review the module boundaries and the menu pilot. All
> [migration stages](#migration-stages) and [measurements](#measuring-reuse-and-cost)
> are open.

Open a submenu in Files, move the pointer diagonally into it, then repeat
on the desktop. Both menus should stay open as the pointer crosses other
rows. Fixing that interaction should take one change and one set of tests.
The desktop still needs to choose an output and blur the area behind the
panels. Files still needs to keep the menu inside its window.

**Share the complete interaction**, including keyboard navigation and
accessibility. Give each host a small, explicit way to supply its content,
actions and window policy.

The first decision is whether to try this with [context menus](#context-menu-pilot)
in the existing tree. Keep the public `Vela.Controls` import working.
A second experiment with [preference rows](#preference-row-pilot)
tests how far composition can simplify one application. Both can run
before committing to a package layout or a new visual style.

| Review question | Where to start |
|---|---|
| What belongs in the toolkit? | [Dependencies](#boundaries-and-dependencies) and [component admission](#rules-for-accepting-a-component) |
| Who owns state and native objects? | [Lifetimes](#lifetime-and-ownership) and [application setup](#application-setup-and-packaging) |
| How will the two pilots work? | [Menu transitions](#interaction-transitions), [action scope](#one-action-with-the-right-target) and [settings rows](#preference-row-pilot) |
| How will we know whether to keep the change? | [Verification](#gallery-and-verification), [cost](#measuring-reuse-and-cost) and [stage exits](#migration-stages) |

## Scope and evidence

This proposal describes a possible path from the 0.3.0 development tree
to the [0.4 redesign and 0.5 application work](roadmap.md). Those targets
are provisional. A prototype on a design branch does not schedule changes
for 0.3. The [current control rules](development.md#controls),
[visual design](visual-coherence.md) and [theme contract](theme-system.md)
stay in force. Proposed type names and code fragments below illustrate
interfaces under discussion.

Keep Qt 6, Qt Quick, QML and C++20. Keep the compositor in C17. This work
requires no new runtime, renderer, hardware baseline, theme format, desktop
service or power policy. It leaves the choice of a new default look, font
and icon set to the redesign. It also leaves application features and
service protocols with their owners.

### Where code is repeated today

At the checked commit, 132 of 137 tracked QML files under `shell/qml`,
`settings/qml` and `explorer/qml` already import `Vela.Controls`.
[The shared module](../common/CMakeLists.txt) includes the theme, buttons,
switches, input, list items, dialogs, animation, focus and navigation.
[Its installer](../common/src/controls.cpp) provides appearance, effects,
icons and mouse navigation. Most opportunities now lie in the way programs
combine these pieces.

| Observed in the tree | Proposed owner | What would go away |
|---|---|---|
| [Files builds two shell menu sources](../explorer/CMakeLists.txt). [ContextMenu](../shell/qml/ContextMenu.qml) and [MenuLayer](../explorer/qml/MenuLayer.qml) separately manage submenus. | One menu stack with two hosts | One copy of the interaction logic and both cross-directory QML source references |
| [Files command bar](../explorer/qml/CommandBar.qml) and [tab](../explorer/qml/TabPage.qml) describe the same operations in several places. | Actions owned by the active view or a captured menu context | Repeated labels, availability rules, icons and shortcut descriptions where the targets agree |
| Settings contains 45 `trailing: Switch {` and 43 `trailing: Choice {` sites. [Card](../settings/qml/Card.qml) already handles grouping, layout and focus. | Small row types in Settings first | Repeated control wiring and accessible labels in eligible rows |
| [Settings](../settings/src/main.cpp) and [Files](../explorer/src/main.cpp) connect icon path changes and register a file icon provider. | Optional application helpers | Repeated engine setup when the programs use the same policy |
| [BluetoothQuestion](../common/bluetooth/qml/BluetoothQuestion.qml) already serves two dialogs. | Keep `Vela.Bluetooth.Ui` | No change needed. This is the model for features shared by a few programs. |

These counts identify places to inspect. To reproduce them, run the
following commands at the repository root on the checked revision.

```sh
git ls-files 'shell/qml/*.qml' 'settings/qml/*.qml' 'explorer/qml/*.qml' | wc -l
git grep -l '^import Vela\.Controls' -- 'shell/qml/*.qml' 'settings/qml/*.qml' 'explorer/qml/*.qml' | wc -l
git grep -h 'trailing: Switch {' -- 'settings/qml/*.qml' | wc -l
git grep -h 'trailing: Choice {' -- 'settings/qml/*.qml' | wc -l
```

## Boundaries and dependencies

Give the toolkit six responsibilities. A responsibility can start as a
directory or private type in an existing target. Split out a library when a
consumer can omit a dependency, the code needs separate tests or two clients
need a stable import. Creating six plugins up front would impose build and
startup costs before we know which interfaces work.

| Area | Owns | May use |
|---|---|---|
| **Foundation** | Semantic colors, text roles, spacing, shapes, motion, theme resolution and the data types describing capabilities | Qt value types, shared color math and validated data |
| **Platform** | Native implementations for appearance, icons, navigation buttons, scaling helpers and window effects | Foundation contracts, Qt public APIs and the protocols required by each adapter |
| **Primitives** | Text, SVG icons, fills, state layers, focus rings, outlines, shadows, clipping and motion | Foundation and Qt Quick |
| **Controls** | Buttons, inputs, selection, sliders, list items, dialogs and individual menu panels | Primitives, Foundation and Qt Quick Templates |
| **Patterns** | A stack of menus, command bars, navigation views, groups of rows, loading, empty and error states | Controls and lower visual layers |
| **Application** | Optional engine setup, window defaults, action scope, navigation and translation helpers | Platform, Foundation and the visual layers selected by the application |

The following arrows mean “depends on”. The host installs the concrete
providers. A control sees the resolved values and capabilities through
Foundation. The platform adapter never imports a visual component.

```mermaid
flowchart LR
    Hosts["Shell, Settings, Files"] --> Patterns
    Hosts --> Platform
    Hosts --> Application["Application helpers"]
    Application --> Platform
    Application --> Controls
    Feature["Feature UI, e.g. Bluetooth"] --> Controls
    Patterns --> Controls --> Primitives --> Foundation
    Platform --> Foundation
```

Programs can use lower layers directly. For example, the polkit prompt
can use a dialog without bringing in file models or a navigation stack.
The shell owns layer surfaces, output selection, activation and compositor
requests. The compositor consumes only the small set of values it needs
through a C-compatible boundary.

### Rules for accepting a component

1. Build the first instance next to its caller. Factor out repeated code
   there as soon as the behavior is clear.
2. At the second **program**, write down the common user action, what each
   host supplies and what happens on cancellation. Exercise both callers
   with the same tests. A second page in Settings counts as local reuse.
3. Choose the narrowest owner. A pairing question belongs in Bluetooth UI.
   A dialog that can present any question belongs in Controls. Keep a
   component local if sharing it needs switches such as `isShell` or
   `isFiles` throughout its implementation.
4. Expose typed properties, signals and a few named content slots. Reserve
   a default slot for the main content. Keep internal objects, child order,
   `objectName` conventions and variant-specific geometry private. Prefer
   a custom delegate in a documented slot over another boolean option.
5. Remove the old implementation when both callers have migrated. Record
   the cost of any remaining adapter and who can remove it.

The gallery and examples do not count as second users. Put Qt-independent
data structures in a lower layer only when they have a real consumer there.
A file scan, an audio graph or a Bluetooth request remains outside the
toolkit even if several applications need it.

## Visual and platform contracts

### Theme values and component behavior

Start with [Theme.qml](../common/controls/Theme.qml). Distinguish the raw
palette from roles such as primary text, secondary text, interactive
background and focus outline. A control asks for a role and chooses its
state. Applications supply meaning such as a destructive action or a
selected row. They should rarely have to compute a hover color, choose a
font size or know which corner touches its neighbor.

Keep the [theme precedence](theme-system.md#layer-resolution), typed token
registry, variant allowlist and per-surface scope. Themes contain data only.
Preserve existing key names, inheritance, diagnostics and the difference
between an absent value and an explicit zero. Controls and motion variants
can change independently. A preview may select a local variant without
mutating the running desktop. Apply a live change coherently to open menus,
dialogs and pooled delegates without resetting focus or selection.

Keep the current generated registry in [common](../common/CMakeLists.txt)
and [shared value checks](../scripts/check-shared-values.py) during the
pilots. For a new value shared with compositor decorations, first define
its units, range and fallback. Generate C constants and Qt data from a
single build input if that eliminates a duplicate definition. Compare both
consumers with the old values before removing an equality check. Dynamic
appearance continues through the existing desktop integration. The
compositor need not parse theme packages or load Qt.

### Rendering, input and accessibility

- Use Qt Quick Templates for standard behavior. Keep the same focus order,
  activation keys, accessible role, name, value and available actions in
  every visual variant. A custom delegate must preserve that contract.
  A composite switch row should expose one toggle and one keyboard stop.
- Use logical coordinates for layout. Align thin strokes and icons at the
  final output scale. Recompute on output changes. Preserve SVG sources,
  text metrics during animation and the existing [rendering policy](../common/src/renderingpolicy.cpp).
  Avoid an extra offscreen layer or resampling pass for a common wrapper.
- Use the existing motion tokens, including interruption and reversal in
  [PanelMotion](../common/controls/PanelMotion.qml). With effects disabled,
  remove spatial motion, keep the short fades and deliver each completion
  signal once. Keep feedback visible for keyboard, pointer and touch.
  Offer a direct way to reach actions otherwise revealed only on hover.
- Honor layout direction, font changes, long translations, keyboard
  mnemonics, input methods and text selection. Keep the focused item
  visible when content scrolls. A temporary overlay returns focus to a
  surviving target, subject to the host's activation policy.
- Keep live blur and the chosen visual quality on battery. An unavailable
  effect needs a legible fallback. Selecting that fallback must leave hit
  testing, focus, geometry and action availability intact.

### Lifetime and ownership

| Lifetime | Owner and contract |
|---|---|
| Process | The executable explicitly chooses rendering and appearance mode. Keep the current one mode per process, Shell for the shell and prompt, Apps for Settings and Files. Install the mouse navigation filter once. |
| QML engine | Register image providers per engine. Keep application-owned objects alive while exposed to QML. Drop engine callbacks and subscriptions on teardown. Start with one production engine per process. |
| Window | Track activation, output, scale, focus return and modal action scope per window. Move the current singleton `Theme.windowActive` use behind a window context before supporting independent active and inactive windows in one engine. |
| Window surface | For effects, register the window and role before showing it. Drop the effect on loss of a match. Keep watching while visible. Stop the watch on hide or surface teardown and restart on the next showing. |
| Interaction | An opening owns its child panels, pending hover, focus target and action context. Closing invalidates pending work. A new opening cannot inherit it. |
| Delegate | Bind to the current model identity. Clear transient hover, animation and pending callbacks on pooling or reuse. Persistent selection belongs to the model or view. |

Follow [SurfaceWatch](../common/src/surfacewatch.h) and
[BackgroundEffects](../common/src/backgroundeffects.h). A borrowed surface
is valid only inside the ready callback. Keep the latest desired region,
including an empty region, and reapply it on a fresh match. If discovery
is missing or ambiguous, do not guess a surface. Test loss during an
animation and reopening on a different output. A normal Files menu needs
no separate Wayland role.

## Context menu pilot

Use the [existing behavior](renderer.md#14-context-menus) as the baseline.
Extract [MenuPanel](../shell/qml/MenuPanel.qml) and the
[filter](../shell/qml/menufilter.js) together with the common interaction
code. Moving those two files alone saves no implementation. Leave
[Menus](../shell/qml/Menus.qml) and the Files `open` call sites intact
during the first migration.

### A stack hosted in an item

One `MenuStack` fills an item supplied by its host. It renders levels inside
that item and never creates a top-level window. The adapter converts the
opening point into host-local logical coordinates once. Use the same
coordinate space for bounds, scrolled rows, submenus and reported regions.

| Proposed interface | Contract |
|---|---|
| `open(entries, point, options)` | Replace the previous opening. Take a snapshot of the entry tree and action context, with explicit bindings for values that must stay live. Return whether there is anything to show. |
| `hiddenKeys`, `fill`, available bounds | The host supplies the user's hidden entries, background role and usable rectangle. Above, centered, before, minimum width and keyboard mode are opening options. |
| `isOpen`, `areas` | Read-only state and panel regions, including the travel of the entry animation. The host can clear blur with an empty list. |
| `replaceEntries(entries)` | Rebuild the current root in place, for example after pinning. Invalidate affected descendants and stale hover work. |
| `dismiss()`, `closed(reason)` | Idempotent dismissal. Notify once after releasing the input area. Keep compatibility with each host's close callback through its adapter. |
| `activated(entry)`, `pinRequested(entry)` | The host executes a command after dismissal or handles a pin in place. The stack knows nothing about files, tasks or running processes. |

Keep a compatibility adapter for today's entry records. Support actions,
disabled rows, checks and radio groups, icons, icon rows, shortcuts, live
labels, sections, separators, children and secondary context menus.
`key` is a visibility preference that several rows can share. Give dynamic
siblings a separate stable `rowId`. For existing records keep a selection
only on an unambiguous key and text match. If the match disappears or is
ambiguous, clear it. A translated label or an index alone cannot identify
the target of a destructive action.

### Interaction transitions

| Event | Required outcome |
|---|---|
| Open or replace | Filter recursively without mutating caller data. Remove empty groups and stray separators. If all rows are hidden, release input and notify the incoming caller once. A successful replacement keeps the host open and suppresses the replaced caller's close callback. |
| Point across rows | Keep the 400 ms delay for opening or dropping a submenu. Entering the existing child cancels the pending change. A timer checks the opening, level and row identity before acting. |
| Click, tap or press Right on a parent | Open immediately. Flip the child at the available edge and account for scroll position. A secondary click opens the entry's own menu where present. |
| Navigate by keyboard | Expand icon rows into reachable actions on keyboard opening. Skip disabled rows, keep focus visible, support arrows, Home, End, Enter, Space, mnemonics and escaped ampersands. Left or Esc returns one level. The Menu key dismisses the stack. |
| Filter changes while open | Cancel stale timers, discard descendants of changed rows and restore a surviving selection. Dismiss if the root becomes empty. No invisible overlay may intercept the next click. |
| Pin or unpin | Ask the host to toggle the item and rebuild the root. Keep the root open. A pin is a separate action from opening the file. |
| Activate a leaf | Capture the intended action and target, reject a second activation, dismiss and restore focus, then queue one invocation. A callback may open another menu. Do not clear the new stack on return. |
| Outside press, lost host or teardown | Dismiss without executing an entry. Stop timers, disconnect callbacks and release child objects. A queued command must validate its owner before use. |

The shell adapter owns the transparent window, output moves, outside
clicks, focus loss, `Menus.isOpen`, window actions, jump list rebuilds
and rounded blur. In particular, replacing a menu must not make Start
think it lost the keyboard. The Files adapter supplies `Theme.flyout`,
absorbs outside wheel input inside its window and returns focus to the
current view when appropriate. Keep service menu discovery and execution
with the file integration in each host.

First verify parity with the existing input paths. Then address explicit
menu and item accessibility roles, expanded and checked state, accessible
activation and a keyboard and touch equivalent for the hover pin. These
are proposed improvements. Test them separately from the extraction,
including switching from pointer to keyboard mid-menu.

### One action with the right target

Use Qt's `Action` when label, icon, enabled state and target are the same.
An action belongs to a view or window. A toolbar and menu entry can observe
it without registering two shortcuts. Keep keyboard routing separate when
an editor can take the shortcut while the toolbar command remains available.

```qml
// Inside the Files view, with QtQuick.Templates imported as T.
T.Action {
    id: copyAction
    text: qsTr("Copy")
    icon.name: "edit-copy"
    enabled: folder.selectionCount > 0
    onTriggered: page.copySelection()
}

Shortcut {
    sequence: "Ctrl+C"
    enabled: page.ownsFileShortcuts && copyAction.enabled
    onActivated: copyAction.trigger()
}

ToolButton {
    visible: !page.isTrash
    action: copyAction
    text: ""
    tooltip: qsTr("Copy (Ctrl+C)")
}
```

The example shows the bindings together. In Files, expose the action from
the tab to the [command bar](../explorer/qml/CommandBar.qml). Derive the
proposed `ownsFileShortcuts` from the active tab, view focus and modal
state. Preserve the existing rules for Trash and read-only locations.
Replace the old Ctrl+C handler in the same migration. Test copying text
during rename, Ctrl+Shift+C for paths, toolbar clicks and Enter on the
[tool button](../explorer/qml/ToolButton.qml). Each should trigger only
its intended action.

A menu opened over a selection can outlive that selection. Share command
metadata but capture the intended paths at opening when the existing
command does so. On invocation recheck availability and the owning context.
If the tab disappeared, cancel. Never silently substitute the new active
tab or a new selection. Keep confirmation and error handling in Files.

## Preference row pilot

Compose `SwitchRow` and `ChoiceRow` from the existing card and controls.
The group owns spacing and corners across visible siblings. The row owns
the relationship between label, description and control. Preserve the
ordinary card's `trailing` and full-width content slots for unusual cases.
A custom slider with a reset gesture need not fit a generic row.

```qml
// Proposed Settings-local API. The page supplies the adapter description.
SwitchRow {
    title: qsTr("Bluetooth")
    description: page.adapterDescription
    visible: Bluetooth.available || Bluetooth.platformBlocked
    controlEnabled: Bluetooth.active
    checked: Bluetooth.powered
    onToggleRequested: value => Bluetooth.setPowered(value)
}

SwitchRow {
    title: qsTr("Animation effects")
    checked: Prefs.animationEffects
    onToggleRequested: value => Prefs.animationEffects = value
}
```

Use the same control with a service and a local preference. The row
forwards the user's proposed value once. A binding update must never
emit a second request. Keep the label legible when only the switch is
disabled. Preserve which part of the row is clickable. A `ChoiceRow`
forwards a user choice by stable model identity where available. A list
refresh or disappearing adapter must never commit a different choice.

For [Bluetooth power](../common/bluetooth/bluetooth.cpp), the backend's
[Requested](../shell/src/requested.h) owns the pending value and request
number. Show the requested state immediately. Ignore older refusals, clear
on matching confirmation and fall back to the reported value on refusal or
timeout. Closing a page disconnects its view without cancelling the
client's request. [Settings](../settings/src/main.cpp) and the
[shell](../shell/src/main.cpp) have separate clients and request numbers.
Use a fake service to test on, off, on again with the first refusal arriving
last, service loss, timeout and a simultaneous change in Quick Settings.
Check that both clients converge on the service's reported state.

A feature with shared presentation can follow the existing
[Bluetooth UI module](../common/bluetooth/CMakeLists.txt). The shell
[hosts a question](../shell/qml/BluetoothDialog.qml) in its own window.
[Settings](../settings/qml/AddDeviceDialog.qml) embeds the same component
in a device search. The component receives a question and emits an answer.
The client handles D-Bus, the question identifier and cancellation. Apply
the same test of ownership to future audio, network or file components.

## Application setup and packaging

### A small entry point with explicit choices

Extend the existing [installer](../common/src/controls.h) incrementally.
An application should be able to adopt the visual components without a
new base class or a compulsory service connection. Keep these steps
separable so a minimal program and the shell can take different paths.

1. Before constructing `QGuiApplication`, the executable configures text
   rendering and any required environment defaults. The shell selects
   Vulkan after constructing the application and before creating Quick
   windows. Linking a library must have no startup side effects.
2. Install translations after creating the application. Keep models and
   command-line handling with the executable. Install the selected
   appearance provider, image providers and navigation policy before
   constructing QML objects. A failed root load terminates startup cleanly.
3. Attach window-specific effects before showing a window that needs them.
   Keep the first frame free of avoidable I/O and process launches. Files
   defers its application scan and appearance watch until after the first
   swap. Settings starts its appearance watch earlier and defers additional
   external watchers. Preserve those choices until measured separately.
4. Cancel deferred work when its owner goes away. Destroy views before
   releasing the models they reference. Test closure before the first
   frame as well as a normal exit.

For a new client, make side-button navigation an explicit choice.
The [current event filter](../common/src/navigationbuttons.cpp) consumes
mouse side buttons throughout the application, including windows without
[NavigationShortcuts](../common/controls/NavigationShortcuts.qml).
Keep the legacy installer behavior during migration. For the new helper,
route back and forward to the active registered window and honor the same
modal boundaries as the keyboard. Test two windows, a modal overlay,
an inactive window activated by the press and destruction before delivery.

For example, the common part of the Files and Settings setup could look
like this. The proposed helper accepts ordinary values and exposes a
slot for subsequent changes. The executable supplies the connection to
its catalog, keeping `AppModel` outside the toolkit.

```cpp
// Proposed fragment after creating the application and the catalog.
QQmlApplicationEngine engine;
auto* ui = vela::ui::install(engine, {
    .mode = Appearance::Mode::Apps,
    .fileIconSize = 32,
    .iconPaths = apps.applicationIconPaths(),
});
QObject::connect(&apps, &AppModel::applicationIconPathsChanged,
                 ui, &vela::ui::EngineContext::setIconPaths);
```

The engine owns this context. It borrows the process appearance provider
and registers the optional file icon provider once. The caller still
decides when to start watching and where to obtain thumbnails. Retain the
existing installer if the helper only relocates these lines without
simplifying lifecycle management.

### Source layout and imports

Start inside `common/`. Keep the existing static module and plugin,
`import Vela.Controls`, its 1.0 registration and `vela::controls::install`
throughout the first pilot. Initially the stack may live in the same QML
module as the panel. Keep its panel and filter implementation details
private. Use the following layout as a destination once separate targets
earn their cost.

```text
toolkit/
  foundation/    theme values and provider contracts
  platform/      Qt and Wayland adapters
  primitives/    private visual building blocks
  controls/      Vela.Controls
  patterns/      Vela.Patterns
  application/   optional Vela.Application helpers
  gallery/       development tool
  examples/      minimal consumers
  tests/         component and integration fixtures
common/
  bluetooth/     Bluetooth client and Vela.Bluetooth.Ui
  audio/         shared audio backend
```

A future in-tree consumer could link `Vela::Controls` or `Vela::Patterns`
and import the corresponding QML URI. Each target should propagate the
correct import path, resources and static plugin linkage. Programs should
never have to compile another executable's QML sources to use a shared
control. Use an alias or compatibility component during a move. Keep
one registration per type and one source of theme state. Test old and
migrated consumers together before retiring an alias.

A directory move also has build consequences.

- Add each production QML target to the [root build policy](../CMakeLists.txt).
  Keep embedded sources and bytecode, the Qt 6.12+ validator setting and
  [private import checks](qt-private-api.md). Supply import paths to
  `qmllint` and include the modules in the relevant [CI lanes](ci-lanes.md).
- Update the paths used for theme generation, fuzzing, translation
  extraction, [motion](../scripts/check-qml-motion.py), shared values and
  [menu preferences](../scripts/check-menu-keys.py) in the same change.
  Check that every moved source still participates.
- Keep translation contexts stable or migrate the catalogs with the move.
  Include shared strings in every consuming application's translation
  sources. Preserve English plurals beneath the selected language,
  maintain Italian and retain community translations. Test a live
  [language change](../common/src/language.h) with a menu open.
- Inspect the dependency graph in a minimal consumer build. Reject paths
  from toolkit targets to `shell/src`, `shell/qml`, Settings or Files,
  including transitive includes and context properties. Separate shell
  preferences such as [hidden menu keys](../common/src/appearance.h)
  from the general appearance contract. Keep existing non-UI dependencies
  between applications and services outside this migration.

### Public API and release policy

Keep experimental interfaces internal to the tree. Before publishing a
type, document its properties, defaults, signals, ownership, cancellation,
focus, accessible behavior, translations and capability fallbacks. Include
a runnable example and a test for each supported state. Add compatible
properties with defaults. For a breaking change, introduce a replacement,
publish a migration example and retain the old contract until all supported
consumers have moved or a documented major transition permits removal.

Evaluate a separate package only after a clean example builds and runs
against an install prefix without the Vela source tree, desktop processes
or private Qt headers. Verify missing Wayland capabilities, catalog and
asset lookup, static plugin discovery, the supported Qt versions and
distribution upgrades. Resolve dependencies such as the cursor header
currently taken from `compositor/src` by `vela-kdeconfig`. Identify who
maintains each supported combination before offering an external API.
No independent repository, ABI promise or new package is required for
the pilots.

## Gallery and verification

Build a developer gallery alongside the first shared components. It should
run with deterministic sample models and fake capability providers. Give
each example a direct launch path so Qt Quick tests and screenshots can
exercise the same component. Show the QML that instantiates it, supported
properties, focus order and the expected outcome of each action.

Start with a long menu, duplicate labels, hidden items, nested menus,
a preference row that can refuse a change and a dialog over a scrolling
view. Allow switching theme, language, text size, window size, layout
direction and motion inside the gallery. Use isolated configuration.
Opening an example must never change desktop settings, connect to live
audio, attempt authentication or require a physical output adjustment.

| Check | Evidence to collect before migrating a consumer |
|---|---|
| Component | Extend [panel](../shell/tests/tst_menupanel.qml) and [filter](../shell/tests/tst_menufilter.qml) tests. Use a controllable hover deadline. Cover replacement, empty inputs, disabled items, stale timers, filtering, scrolling, pin rebuild, destroy during dispatch and exactly one action after close. |
| Host | Run the same menu cases against a window and an in-window item. Exercise Start, taskbar jump lists, desktop, window menu and Files with multiple tabs. Check placement, retained activation, wheel shielding, focus return and clear blur on exit. |
| Accessibility | Verify accessible name, role, state and actions. Manually navigate with a screen reader. Test keyboard-only use, mouse, touch, mixed input, long labels, English and Italian, and a right-to-left layout. Record missing hardware. |
| Appearance | Compare light and dark, default and Expressive, mixed motion and controls variants, effects off, and live changes. Check glyphs, SVGs, hairlines, clipping and blur during entry and at rest. |
| Displays | Cover 100%, 125% and 150%, including moving across two outputs. Test 60 Hz and available higher rates through 360 Hz, mixed refresh and VRR where available. Record GPU, driver and gaps. |
| Installation | Rebuild shell, Settings, Files and the polkit prompt. Verify the prompt using the mock harness. Check the independent lock path remains free of new dependencies. Test a minimal consumer without the shell. |

After a full build with tools enabled, start with these existing checks.

```sh
cmake --build build --target all_qmllint
ctest --test-dir build --output-on-failure \
    -R '^(controls|shell-controls|settings-controls|files-views)(-|$)|^(navigation-buttons|shell-themefile|context-menu-keys|qml-motion|shared-values)$|-qt-imports$'
```

Run new component tests alongside these checks. Use the
[headless harness](testing.md#headless-functional-harness) for real host
interaction, including `functional-shell`, `functional-shell-taskbar` and
the affected application suites. Use a private D-Bus session, isolated
XDG directories and verify the test Wayland display on every invocation.
Separate CPU results, GPU results and manual coverage. Report skipped,
unavailable and unrun cases explicitly.

## Measuring reuse and cost

### Count the whole change

For each pilot, record the base and candidate commits and the union of
affected paths, including new files, renames, wrappers and deleted code.
Use the same physical line count on tracked sources at both revisions.
Report QML, JavaScript, C++ and headers separately. Record build glue,
tests, gallery and documentation separately from production code. Count
a shared source once, however many programs link it. Exclude generated
files. For a move between languages, show both deltas and their sum.

```text
net production lines saved =
    (host + shared + adapter lines before)
  - (host + shared + adapter lines after)
```

The menu pilot should end with one implementation of submenu navigation,
one hover timer per open stack, two small hosts and zero shell QML source
paths in the Files build. Report the net delta alongside those outcomes.
A move with a zero delta can remove a dependency. It cannot demonstrate a
line saving. If a local abstraction makes only one caller shorter and
costs more to maintain overall, keep the simpler implementation. Do not
extrapolate a percentage for the desktop from a single component.

### Proposed budget for the menu pilot

Use the [performance methodology](performance.md). These are initial
review thresholds for an extraction that should preserve behavior.
There are no toolkit benchmark results yet.

1. Build base and candidate with identical Release flags, Qt, compiler,
   CPU target and graphics backend. Verify executable paths and display.
   Hold the fixture, machine, GPU driver, power source, theme, scale,
   refresh rate and background load constant within each comparison.
2. Alternate at least five paired runs per host and configuration. Start
   a fresh process for each run. Record first open separately, then 50
   reopen, submenu and close cycles with fixed entries and input timing.
   Measure click or key activation separately from the intentional 400 ms
   hover delay. Repeat under a documented competing workload.
3. Correlate input with the first presented frame containing the menu.
   Instrument that frame if the harness cannot identify it. Keep client
   swap time as a separate diagnostic. Record missed refreshes, failed
   openings and incomplete samples. Retain raw samples, medians, p95 for
   repeated opens and variation across runs.
4. Sample process PSS from `/proc/PID/smaps_rollup` before the first open
   and 15 seconds after the last close. Check live object counts after
   deferred deletion and repeat the batch to detect continued growth.

| Metric per host and configuration | Proposed limit relative to the base |
|---|---|
| Median first-open latency and p95 repeated-open latency | At most one additional refresh period for each metric at the tested fixed rate |
| Missed refreshes and failed interactions | No repeatable increase in misses, zero lost or double actions |
| Median retained PSS after closing | At most 1 MiB additional growth over the base, with no continuing growth across batches |
| Closed stack | Zero live child panels, pending hover callbacks or active input grabs |

Investigate a breach before proceeding. Repeat a noisy comparison and
report inconclusive results as such. For VRR report timings and missed
presentations separately. Recheck application startup and first frame
when moving engine setup. A smaller source tree cannot justify an input,
sharpness or accessibility regression.

## Migration stages

Each stage is a separate reviewable change or series. Keep a working build
at each step. Migrate one caller at a time behind its existing entry point
so a regression can be rolled back by reverting the affected change.

| Stage | Change | Exit condition |
|---|---|---|
| P0 | Record the two hosts' behavior, source counts and baseline timings. Add characterization tests. | The baseline identifies existing gaps separately from expected parity. |
| P1 | Document theme roles, platform lifetimes and fallback fixtures. Start the gallery with existing controls. | Existing consumers and mixed theme combinations pass unchanged. |
| P2 | Move the menu panel and filter into shared ownership. Keep the two hosts' public calls stable. | Files compiles without sourcing menu files from the shell. |
| P3 | Extract the stack and migrate Files and the shell. Exercise one scoped Files action. | Both hosts pass the transition tests and the pilot meets the measured budget. Remove duplicate logic. |
| P4 | Trial preference rows locally in Settings, then evaluate another real caller. | Both local and asynchronous settings work. Publish only the pieces with a second program. |
| P5 | Extract optional setup helpers for Files and Settings. | Startup order, translations, input scope and independent teardown are verified for both. |
| P6 | Apply proven patterns to remaining panels and clients. Keep surface and service adapters local. | All consumers rebuild. Check platform fallbacks, prompt isolation, display quality and input parity. |
| P7 | Document stable imports and CMake targets. Test an installed example and evaluate distribution options. | A separate review determines whether external support and packaging are sustainable. |

### Alternatives and decisions still open

- **Only restyle the existing controls.** This is sufficient for a color
  change. It leaves the two menu stacks and their independent failure
  paths in place. Use it when the only difference is visual.
- **Generate every screen from a schema.** Simple preferences would shrink,
  but custom delegates, focus and asynchronous recovery would require a
  second UI language. Keep QML composition and use data models for genuine
  repetition.
- **Move interaction code wholesale to C++.** Consider a small C++ model
  when several views need the same state or a measured bottleneck warrants
  it. Keep layout and presentation in QML. Translating a duplicate twice
  still leaves two implementations.
- **Extract a standalone SDK first.** That would make internal paths and
  provisional APIs expensive to change. Revisit after the installed example
  and compatibility tests pass.

The first review should decide whether the two menu hosts agree on the
ownership and dismissal contract, and whether the proposed budget detects
a meaningful regression on the available hardware. The pilots should then
answer which patterns deserve a public import, how far the application
helpers should go and whether another repository would help maintainers.
