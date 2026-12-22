# Vela UI Toolkit

> **Status:** Proposed. **Checked:** 22 December 2026, `04114e25`.
>
> **Remaining:** Review the module boundaries and the menu pilot. All
> [migration stages](#migration-stages) and [performance measurements](#measuring-reuse-and-cost)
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
| **Controls** | Buttons, inputs, selection, sliders, list items, dialogs and individual menu panels | Primitives, Foundation, Qt Quick Templates and the Qt Quick Controls exceptions below |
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

Prefer `QtQuick.Templates` for standard behavior. Preserve the existing
[Basic controls](visual-coherence.md#68-controls-qt-behaves-vela-looks-d12)
where Vela reuses their editing or popup behavior. [TextBox](../common/controls/TextBox.qml)
uses `QtQuick.Controls.Basic` for its text field and the Settings-local
[Choice](../settings/qml/Choice.qml) uses it for the combo box.
[Dialog](../common/controls/Dialog.qml) uses `QtQuick.Controls` for its
scrollbar. Keep the existing `Qt6::QuickControls2` dependency. Document
any new exception with the behavior it preserves and test the control
in both looks. No custom global Qt style plugin is needed.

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

- Follow the [control base rules](#boundaries-and-dependencies). Keep the
  same focus order, activation keys, accessible role, name, value and
  actions in every visual variant. A custom delegate must preserve that contract.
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
| Window surface | Register the window and role before showing it. Drop the effect on loss of a match. Watch while visible. Stop on hide or surface teardown and restart on show or surface recreation while visible. |
| Interaction | An opening owns its child panels, pending hover and focus target. Dismissal cancels that work. Only an explicitly accepted command may pass to the host for deferred execution. A new opening cannot inherit it. |
| Delegate | Bind to the current model identity. Clear transient hover, animation and pending callbacks on pooling or reuse. Persistent selection belongs to the model or view. |

### Blur readiness belongs to the window

Today [BackgroundEffects](../common/src/backgroundeffects.cpp) exposes
`Effects.blurAvailable` for the process. Losing a surface match drops
that window's effect while this flag can stay true. Both
[Settings](../settings/qml/Main.qml) and [Theme](../common/controls/Theme.qml)
use the flag for transparency. A second live top-level on the same connection
makes [top-level discovery](../protocols/vela-surface-discovery-v1.xml)
ambiguous even when the compositor supports blur.

Keep the global flag for capability discovery. The proposed window context
exposes a separate observable `blurReady` for the current showing.

1. Start opaque. Track the desired region from the component's geometry
   and requested material independently of the fallback color. Otherwise
   an opaque fallback can suppress the very request needed for recovery.
2. With the capability present and a unique match, bind the effect and
   submit the latest region, including an explicit clear for an empty
   region. Use the borrowed surface only inside the
   [ready callback](../common/src/surfacewatch.h). Enable the requested
   translucent material only when its effect is ready for that commit.
3. On loss, ambiguity, capability removal or hide, clear readiness and
   use the opaque fallback for the affected content. Preserve transparent
   space outside panels. Keep watching a visible window, ignore callbacks
   from older showings and replay the latest request on recovery.

Create and destroy a second `xdg_toplevel` role on the same connection
mid-animation. Both top-levels must fall back while a uniquely matched layer
keeps its blur. Check recovery without reopening, a cleared region while
unmatched and a hide followed by a show on another output. A normal Files
menu needs no separate Wayland role.

## Context menu pilot

Use the [existing behavior](renderer.md#14-context-menus) as the baseline.
Extract [MenuPanel](../shell/qml/MenuPanel.qml) and the
[filter](../shell/qml/menufilter.js) together with the common interaction
code. Moving those two files alone saves no implementation. Preserve the
opening signatures of [Menus](../shell/qml/Menus.qml) and the Files host.
Audit the callbacks passed through them before switching each host.

### A stack hosted in an item

One `MenuStack` fills an item supplied by its host. It renders levels inside
that item and never creates a top-level window. The adapter converts the
opening point into host-local logical coordinates once. Use the same
coordinate space for bounds, scrolled rows, submenus and reported regions.

| Proposed interface | Contract |
|---|---|
| `open(entries, point, options)` | Replace the previous opening. Accept entries with host-bound command targets. Keep explicit bindings for live values such as transfer progress. Return whether there is anything to show. |
| `hiddenKeys`, `fill`, available bounds | The host supplies the user's hidden entries, background role and usable rectangle. Above, centered, before, minimum width and keyboard mode are opening options. |
| `isOpen`, `areas` | Read-only state and panel regions, including the travel of the entry animation. The host can clear blur with an empty list. |
| `replaceEntries(entries)` | Rebuild the current root, refilter and dismiss if empty. Invalidate affected descendants and stale hover work. |
| `dismiss()`, `closed(reason)` | Idempotent dismissal. Notify once after releasing the input area. Keep compatibility with each host's close callback through its adapter. |
| `activated(command)`, `pinRequested(command)` | Transfer one accepted command to the host for execution after dismissal, or request a pin change in place. The stack knows nothing about files, tasks or running processes. |

Keep a compatibility adapter for today's entry records. Support actions,
disabled rows, checks and radio groups, icons, icon rows, shortcuts, live
labels, sections, separators, children and secondary context menus.
`key` is a visibility preference that several rows can share. Give dynamic
siblings a separate stable `rowId`. For existing records keep a selection
only on an unambiguous key and text match. If the match disappears or is
ambiguous, clear it. A translated label or an index alone cannot identify
the target of a destructive action.

### Command targets belong to the host

Copying a JavaScript record preserves its function closures. In
[TabPage](../explorer/qml/TabPage.qml), Copy uses the paths passed to
`itemEntries`, while **Open** and **Delete permanently** read the selection
again when invoked. Creating a file can change the selection in the meantime.
Record this difference in P0. Before a host migrates, require the following
contract for every command tied to an object, including legacy callbacks.

1. At opening, the host binds a command to its owner, original target
   identities and any model revision needed to detect replacement.
   A menu `rowId` preserves focus only. A model index, mutable delegate or
   function reading the current selection cannot serve as the target.
2. Before releasing the panel, detach an accepted leaf command from the
   view. After dismissal, the host checks owner, target and current
   eligibility before dispatch. Recheck after any confirmation. Cancel on
   removal, identity reuse, loss of eligibility or inability to prove the
   match. Never redirect a command to the current selection or another tab.
3. Keep the checks in the host or model. The stack only routes the command.
   Give each opening a distinct identity so a late reply or rebuild cannot
   update a replacement menu.

| Host | Target and regression test |
|---|---|
| Files | Capture the originating tab, folder and selected paths. Invalidate on a location or model change that makes those targets uncertain. Open the menu on A and select B before activation. In a separate run, change selection during deferred dispatch. Open, Copy and the permanent-delete confirmation must refer to A or cancel. Repeat with the tab closed and with A replaced before confirming. Use fake operations. |
| [Taskbar](../shell/qml/Taskbar.qml) | Bind the application and intended window identities. Reorder groups, remove the original group and reuse its row. Close and End task must never reach the replacement. Test with a fake task model. |
| [System tray](../shell/src/tray.cpp) | Bind the item and service owner when requesting the menu. Validate them when the layout arrives and again on activation. Remove an item or restart its service between steps. Discard stale replies and never send the event to the new occupant of a row. |

### Interaction transitions

| Event | Required outcome |
|---|---|
| Open or replace | Filter recursively without mutating caller data. Remove empty groups and stray separators. If all rows are hidden, release input and notify the incoming caller once. A successful replacement keeps the host open and suppresses the replaced caller's close callback. |
| Point across rows | Keep the 400 ms delay for opening or dropping a submenu. Entering the existing child cancels the pending change. A timer checks the opening, level and row identity before acting. |
| Click, tap or press Right on a parent | Open immediately. Flip the child at the available edge and account for scroll position. A secondary click opens the entry's own menu where present. |
| Navigate by keyboard | Expand icon rows into reachable actions on keyboard opening. Skip disabled rows, keep focus visible, support arrows, Home, End, Enter, Space, mnemonics and escaped ampersands. Left or Esc returns one level. The Menu key dismisses the stack. |
| Filter changes while open | Cancel stale timers, discard descendants of changed rows and restore a surviving selection. Dismiss if the root becomes empty. No invisible overlay may intercept the next click. |
| Press the inline pin | The host validates the application and file, toggles the pin and rebuilds the root in place. Keep it open only if visible content remains. |
| Activate a leaf | Accept its bound command once, dismiss and restore focus, then queue one invocation subject to host validation. A callback may open another menu. Do not clear the new stack on return. |
| Outside press, lost host or teardown | Dismiss without executing an entry. Stop timers, disconnect callbacks and release child objects. A queued command must validate its owner before use. |

Apply the empty-root rule after **every** rebuild, even if `hiddenKeys`
has not changed. Test a taskbar app with no windows and only pinned files
visible in [menu preferences](../settings/qml/pages/ContextMenuPage.qml).
Use the inline pin to unpin the last file. The stack must stop hover
work, release input, clear blur, return focus and notify the host exactly
once. The next click must reach the underlying view. Repeat with a second
pinned file and verify that the menu stays open without a close
notification. The pin command in a file's secondary menu follows the
ordinary leaf path and dismisses the stack.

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
    enabled: page.visible && page.model !== null && page.model.selectionCount > 0
    onTriggered: page.copySelection()
}

Shortcut {
    sequence: "Ctrl+C"
    enabled: page.ownsFileShortcuts && copyAction.enabled
    onActivated: copyAction.trigger()
}

ToolButton {
    visible: !page.isTrash
    icon.name: copyAction.icon.name
    enabled: copyAction.enabled
    tooltip: qsTr("Copy (Ctrl+C)")
    onClicked: copyAction.trigger()
}
```

The example shows the bindings together. In Files, expose the action from
the tab to the [command bar](../explorer/qml/CommandBar.qml). Derive the
proposed `ownsFileShortcuts` from the active tab, view focus and modal
state. Replace the old Ctrl+C handler in the same migration. Keep the
existing Trash and read-only rules. Use the tab's exposed `model` because
the underlying folder can retain a selection on Home or This PC. Navigate
there after selecting a file and verify that neither the shortcut nor the
toolbar copies that file. Check Ctrl+Shift+C for paths and copying text
during rename separately.

The explicit `onClicked` bridge preserves both Enter keys. The Files
[tool button](../explorer/qml/ToolButton.qml) and the shared
[button](../common/controls/Button.qml) call `clicked()` directly for
Return and keypad Enter. With only `action: copyAction`, those handlers
bypass the action. Use one activation path per button. Never combine this
bridge with automatic dispatch through the button's `action` property.
The toolbar uses the current selection. A menu can share the metadata but
uses the [bound target](#command-targets-belong-to-the-host) from opening.

Extend the [tool button test](../explorer/tests/tst_toolbutton.qml) to
count both `triggered` and the model call. Require exactly one of each for
a click, Space, Return, keypad Enter and Ctrl+C in the file view, and zero
for an unavailable command. Counting `clicked` alone misses the regression.

An offscreen Qt 6.12.1 check used the Files button and a fake model.
The original example missed both Enter activations and left Copy enabled
when simulating Home and This PC with a retained folder selection. The
revised example passed those cases, mouse, Space, Ctrl+C, empty selection
and shortcut suppression. Repeat in Files with real tab changes, focus
and rename before accepting the migration.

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
disabled. Preserve which part of the row is clickable.

The [adapter choice](../settings/qml/pages/BluetoothPage.qml) currently
looks up an index in the live adapter list. Give `ChoiceRow` a stable key
such as the adapter address. Capture it when the user presses or selects
the option and validate it on activation. For an index-only model, cancel
if the list revision changes. Test removal and reordering between press
and release and while navigating with the keyboard.

### Bluetooth power and late replies

The [Bluetooth client](../common/bluetooth/bluetooth.cpp) owns the
[Requested](../shell/src/requested.h) value and request number. The
current owner-generation check discards replies from a previous daemon.
Within one generation, `Bluetooth::call` can publish an error before
the `setPowered` callback checks the request number. The D-Bus timeout is 40 s and
the switch timeout is 12 s. On service loss, `reported(false)` clears
a pending off request but leaves a pending on request alive.

Resolve these cases in the client before migrating the row. Keep the
following rules independent of the lifetime of the page.

| Event | Required client behavior |
|---|---|
| User requests a value | Show it immediately. Replace the old pending request and restart its deadline. Closing the page only disconnects the view. |
| Property report | Remember the actual value. End the pending state on a matching report. A successful method reply alone cannot confirm the property. |
| Method error | Check both the owner generation and `pending(id)` **before** publishing a power error or reverting the switch. Ignore superseded, already confirmed and expired calls. For a current refusal, restore the latest actual value and report the error. Keep `Cancelled` silent. Preserve unrelated operations' error handling. |
| Timeout | Drop the pending request, show the latest actual value and ignore late method replies. Continue to accept authoritative property changes. |
| Owner loss or replacement | Invalidate the generation, cancel the pending request in either direction, stop its timer and clear stale errors and adapter state. Add explicit cancellation to the client or its request helper. Initialize from the new owner's properties even when the value is still off. |

Use a private fake service. Request on, off, on again and return a visible
`Failed` error for the first request while the last is pending. Assert
both the switch value and the absence of an error. Repeat after timeout
and after confirmation. Refuse the current request as a positive control.
Restart the service during a pending on request and return off in
`GetAll`. Check immediately, then deliver the old reply and advance past
the old deadline. Repeat in the other direction. Run concurrent changes
from [Settings](../settings/src/main.cpp) and Quick Settings in the
[shell](../shell/src/main.cpp). They have independent request numbers
and must converge on the reported state without a spurious error when
[a reversal cancels the other call](../bluetooth/src/power.c).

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

Close the gap between the initial read and deferred watching. In
[Files](../explorer/src/main.cpp), the [appearance provider](../common/src/appearance.cpp)
reads configuration at construction. Its current `watch()` attaches
watches without rereading. After the first swap, attach watches and
reconcile with one fresh read in the provider. Keep ordinary watch repair
separate from this one-time step because `reload()` can itself update
the watched paths. Coalesce queued events without losing a later edit.
Keep [Settings](../settings/src/main.cpp) on its early appearance watch.
Its separate [external watchers](../settings/src/preferences.cpp) start
once on the first swap or the 100 ms fallback, whichever comes first.

In isolated configuration, change the theme and `menus/hidden` between
the initial read and watch installation. Without a second write, verify
the visible theme and filtered entries, including the independent
`hiddenMenuEntriesChanged` signal. Also test an edit during watch repair,
an unchanged file, both Settings startup orders and teardown before
deferred work runs. Keep the catch-up read off the first-frame path.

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
    -R '^(controls|shell-controls|shell-taskbar|settings-controls|files-views)(-|$)|^(navigation-buttons|shell-themefile|context-menu-keys|qml-motion|shared-values)$|-qt-imports$'
ctest --test-dir build --output-on-failure \
    -R '^(compositor[.]discovery|bluetooth-client|shell-requested-switches|settings-preferences)$'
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
   a fresh process for each run. Use the three cases below in order,
   with fixed entries and input timing. Open a submenu and close the
   stack each time. Measure click or key activation separately from the
   intentional 400 ms hover delay. Repeat under a documented competing
   workload.
3. Correlate input with the first presented frame containing the menu.
   Instrument that frame if the harness cannot identify it. Keep client
   swap time as a separate diagnostic. Record missed refreshes, failed
   openings and incomplete samples. Retain raw samples, valid counts and
   variation across runs. Keep root and submenu timings separate.

The [shell](../shell/src/main.cpp) keeps a hidden panel's graphics for
10 seconds. Mixing the expensive rebuilds with quick reopens can hide a
regression in either case. Compare each row independently.

| Case per run | Shell context menu | Files in-window menu | Statistic across runs |
|---|---|---|---|
| First open | First use in the process | First use in the process | Median |
| 50 warm reopens | Reopen 1 s after each hide on the same output. Verify the surface was retained. | Same delay with the window open | Median of per-run p95 values |
| Five delayed reopens | Wait 15 s after each hide. Require `sceneGraphInvalidated` for the context menu and a new surface on reopening. | Same delay with the window open. The menu has no surface to release. | Median of per-run medians |

Record a missing or late release as a failure. Never reclassify it as a
warm sample. On remap, verify the first frame's blur, glyphs and curved
shapes, including after the last release and rebuild.

Sample process PSS from `/proc/PID/smaps_rollup` at settled idle before
first use, 1 s after the last warm close and 15 s after the final close.
Record absolute values and each change from initial idle. A new baseline
allocation can disappear from a difference alone. At the same points,
collect resident VRAM and GTT per DRM client from `/proc/PID/fdinfo`
where supported, following [shell graphics memory](shell-graphics-memory.md).
Mark unavailable counters explicitly. Check live objects after deferred
deletion and repeat the warm and delayed batches in the same process to
detect continued growth. After the 15 s sample, open and close once
outside the timing series to prepare the next warm batch.

| Metric per host and configuration | Proposed limit relative to the base |
|---|---|
| First, warm and delayed latency as defined above | At most one additional refresh period for each metric at the tested fixed rate |
| Missed refreshes and failed interactions | No repeatable increase in misses, zero lost or double actions |
| Median PSS at each sample point and median change from initial idle | At most 1 MiB above the corresponding base metric, with no continuing growth across batches |
| Shell graphics release and resident memory | No missed release or repeatable increase in retained VRAM or GTT after release. Report warm residency separately. |
| Closed stack | Zero live child panels, pending hover callbacks or active input grabs |

Investigate a breach before proceeding. Repeat a noisy comparison and
report inconclusive results as such. For VRR report timings and missed
presentations separately. Recheck application startup and first frame
when moving engine setup. A smaller source tree cannot justify an input,
sharpness or accessibility regression.

## Migration stages

Each stage is a separate reviewable change or series. Keep a working build
at each step. Migrate callers independently behind existing entry points
where possible. The two menu hosts currently compile the same panel and
filter. Move those private files together with their callers in P3 so
neither program needs a temporary public import for the internals.

| Stage | Change | Exit condition |
|---|---|---|
| P0 | Record the two hosts' behavior, source counts and baseline timings. Add characterization tests. | The baseline identifies existing gaps separately from expected parity. |
| P1 | Document theme roles and platform lifetimes. Start the gallery with existing controls and per-window blur fixtures. | Verify mixed theme combinations, independent fallback and recovery after a lost match. |
| P2 | Prepare both hosts in place. Bind and validate command targets, handle empty rebuilds and run shared fixtures through both entry points. Keep the current source paths. | Both programs build and pass the target, dismissal and empty-root tests. The shell also passes the last-pin test. |
| P3 | Move the stack, panel, filter and both hosts' bindings together. Verify the scoped Files action in a separate change. | Both hosts pass the transition tests and meet the budget. One stack implementation remains. Files has no shell QML source dependency. |
| P4 | Resolve stale Bluetooth replies and owner loss in the client. Trial preference rows in Settings, then evaluate another real caller. | Local and asynchronous settings pass the identity, timeout and restart cases. Share only the pieces with a second program. |
| P5 | Extract optional setup helpers for Files and Settings. | Both verify deferred changes, startup order, translations, input scope and independent teardown. |
| P6 | Apply proven patterns to remaining panels and clients. Keep surface and service adapters local. | All consumers rebuild. Check platform fallbacks, prompt isolation, display quality and input parity. |
| P7 | Document stable imports and CMake targets. Test an installed example and evaluate distribution options. | A separate review determines whether external support and packaging are sustainable. |

Treat the P3 menu move as one buildable, revertible change. Register
`MenuStack` in [common](../common/CMakeLists.txt), keep its panel and
filter private there and switch both hosts to the stack. Remove the old
interaction logic and both source entries from each of the
[shell](../shell/CMakeLists.txt) and [Files](../explorer/CMakeLists.txt)
builds. Move the [relative filter import](../shell/tests/tst_menufilter.qml),
[direct panel tests](../shell/tests/tst_menupanel.qml) and the menu cases
from the [Expressive suite](../shell/tests/expressive/tst_controls.qml)
to shared tests with access to the private sources. Keep host-specific
tests in each application. Run a clean build, `all_qmllint` and both sets
of tests. Revert the whole move if either host fails. The Files action
can be reverted independently.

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
