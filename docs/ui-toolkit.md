# Vela UI Toolkit for 0.3

> **Status:** Proposed. **Checked:** 26 December 2026, `669e380f`.
>
> **Remaining:** [Move the shared menus](#move-the-shared-menus),
> [build a developer gallery](#build-a-developer-gallery) and
> [try preference rows in Settings](#try-preference-rows-in-settings).
> The [measurements](#measuring-the-change) are still open.

Move the pointer diagonally into a submenu. A 400 ms delay keeps it open
as you cross other rows. Files and the desktop already share the code
that handles this gesture. Building Files still takes three source files
from the shell.

For [0.3](roadmap.md#03--input-ui-toolkit-and-experimental-hdr-indicative),
move the menu into `Vela.Controls` and build an interactive gallery where
contributors can try it. In Settings, measure how much repetition two
new row types remove. Keep the current appearance and motion. The
coordinated visual redesign belongs to 0.4.

## What changed since the first proposal

The original plan called for extracting one menu implementation from two.
[PR #465](https://github.com/vela-desktop/vela/pull/465) already did that.
Use the current development branch as the baseline for all three changes.
The following work is in `main` for 0.3, ahead of the published 0.2 series.

| Already in use | What the next change must preserve |
|---|---|
| [One menu stack](renderer.md#14-context-menus) in two hosts | Shared navigation, hover and dismissal. Removing the last pin closes the menu and releases input if no visible entries remain. |
| [Files actions](../explorer/tests/tst_tabmenus.qml), [taskbar keys](../shell/qml/Taskbar.qml) and [tray requests](../shell/tests/tray_test.cpp) | Opening a file or choosing a tray action still reaches its original target after a selection change or row reorder. Stale replies cannot replace a newer tray menu. |
| [Files startup](../explorer/src/main.cpp) | After the first swap, [watchAndReload()](../common/src/appearance.cpp) installs watches and reads the configuration again. A change to the theme or hidden menu entries during startup takes effect without a second edit. |
| [Named card controls](../settings/tests/tst_card.qml) and [service requests](../shell/tests/requested_switches.cpp) | Nested controls can inherit a card title. A newer switch request supersedes the older one. Losing the service cancels the request. |
| [Tooltip and popup placement](visual-coherence.md#614-what-shows-in-front-and-where-it-fits) | Apps share `HoverTip`. Settings keeps its own `Flyout`. Both respect the window edges. |

[PR #484](https://github.com/vela-desktop/vela/pull/484) covers further
menu, switch and accessibility cases. [PR #488](https://github.com/vela-desktop/vela/pull/488)
sets the placement and focus rules. Keep the regression tests from these
changes and count only the additional benefit of the work below.

## What belongs in the toolkit

Follow the [control rules](development.md#controls). Start with Qt 6,
Qt Quick and the existing static [Vela.Controls module](../common/CMakeLists.txt).
Keep its import, 1.0 registration and [installer](../common/src/controls.h).
Use Qt Quick Templates for standard behavior and keep existing Qt Quick
Controls uses where they supply editing, scrolling or popup behavior.
Keep the C17 compositor independent of Qt.

- **Share an interaction when two programs use it.** Put focus, keyboard
  behavior, accessible actions and cancellation alongside the visuals.
  Keep a component local when a second page in one application uses it.
  The gallery and test runners do not count as additional programs.
- **Let each host supply meaning.** A menu can lay out an entry and activate
  it. Only Files knows which paths it refers to. A pairing question shared
  by Settings and the shell stays in [Bluetooth UI](../common/bluetooth/CMakeLists.txt).
  Keep file models, D-Bus requests, window policy and service errors with
  their owners. Avoid flags such as `isShell` inside a shared component.
- **Keep both looks usable.** Follow the existing [theme contract](theme-system.md)
  for colors, shapes, text and motion. Preserve focus and selection through
  live changes. With animation effects off, keep the short fades and
  suppress spatial motion. Keep blur and visual quality on battery.

## Move the shared menus

Move [MenuStack.qml](../shell/qml/MenuStack.qml),
[MenuPanel.qml](../shell/qml/MenuPanel.qml) and
[menufilter.js](../shell/qml/menufilter.js) to `common/controls/` together.
The shell and Files already import `Vela.Controls`. Expose the stack to
them and keep the panel and filter internal. Preserve the existing
`open(entries, x, y, options)` call, opening and closing signals, fill and
panel areas. The coordinates and blur regions are local to the host item.

| Owner | Responsibility |
|---|---|
| Shared stack | Filter entries, lay out the levels, scroll, handle pointer and keyboard navigation, dismiss and queue the accepted action once. Keep the delay for hover and open immediately on click or Right. |
| [Shell](../shell/qml/ContextMenu.qml) | Choose the output, manage the transparent layer surface, activation, `Menus.isOpen` and blur. Keep jump list rebuilding and `Menus.windowChosen` in the shell so Task View and Snap Assist release the keyboard. |
| [Files](../explorer/qml/Main.qml) | Embed the stack in the window, supply `Theme.flyout` and return focus to the current view. An outside wheel event over the open overlay must never scroll the view behind it. |
| Command owner | Capture paths, task keys or the tray item when opening. Resolve the intended target before dispatch and cancel if it is gone. A visibility key, label or row number alone cannot identify it. |

Keep the stack and panel reading `Style.hiddenMenuEntries` from the
[appearance provider](../common/src/appearance.h).
A filter change must discard stale hover work and invalid descendants.
Replacing a menu with another nonempty menu skips the outgoing owner's
close callback. The shell can recreate its surface on a different output.
An empty root releases input and clears the blur regions.
An action may open another menu after dismissal.

### One buildable change

1. Register all three files in `CONTROLS_QML_FILES`. Keep their resource
   aliases together so both relative JavaScript imports resolve. Remove
   the three entries from [Files](../explorer/CMakeLists.txt) and the
   [shell](../shell/CMakeLists.txt) in the same commit. Build both hosts
   against the compiled module without local copies.
2. Move the [stack](../shell/tests/tst_menustack.qml),
   [panel](../shell/tests/tst_menupanel.qml) and
   [filter](../shell/tests/tst_menufilter.qml) tests and the menu cases
   from the [Expressive suite](../shell/tests/expressive/tst_controls.qml)
   into the shared tests. Replace imports of the shell source directory.
   Keep tests for each host's windows, targeting and focus in that host.
3. Check motion, scrolling, menu keys, private imports and translation
   extraction. Keep the action strings with their owners. If any strings
   move, preserve their translation contexts and verify every consuming
   catalog. Update [the renderer guide](renderer.md#14-context-menus)
   and the source links here with the move.

**Done when** Files has zero `shell/qml` source paths, both hosts use one
stack, the shared tests run without the shell process and the real hosts
pass the [interaction and cost checks](#verification). Revert the move
as a unit if either host breaks.

### Keep behavior changes separate

A path captured at opening survives a change of selection. It cannot
prove that the file at that path is still the same file.
[Files currently passes paths through confirmation](../explorer/qml/TabPage.qml).
Test replacement of the original file before confirmation with fake
operations. Put any stronger identity check in Files, where the model
can reject an uncertain target. Track this separately from moving QML.

Likewise, a toolbar's Copy action follows the active selection while a
menu's Copy action keeps its opening target. If the toolbar later adopts
a Qt action, extend the [button test](../explorer/tests/tst_toolbutton.qml)
to count model calls. Require one for click, Space, Return, keypad Enter
and Ctrl+C in the file view. Check Home, This PC and text editing with
a retained folder selection. The button currently calls `clicked()`
directly for both Enter keys.

## Build a developer gallery

Give contributors a way to reproduce a control state without starting
a desktop session. Build a development tool with a directly selectable
example per case. Instantiate the production components with deterministic
models. A Qt Quick test and a person inspecting the example should start
from the same data and be able to reset it.

| Example | What to try | Expected result |
|---|---|---|
| Long, nested menu | Cross rows diagonally, switch to the keyboard, hide a parent, unpin the last visible item. | The child stays reachable. Invalid levels close. The next click after dismissal reaches the underlying view. |
| Dialog over a scrolling view | Increase text size, switch language and tab through the controls. | Focus stays visible and returns to a surviving opener on dismissal. |
| Settings row with a fake service | Toggle twice, refuse a request, then remove the service. | Only the relevant request affects feedback. The view reflects the client state after cancellation. |

Reuse the [Qt Quick test setup](../common/tests/quicktest.h) for isolated
configuration and theme fixtures. Show the QML example, focus order and
last action. Support light and dark colors, default and Expressive controls,
independent motion variants, effects off, narrow windows and right-to-left
layout. Keep Settings examples in a Settings-owned fixture so the common
module never imports Settings.

**Done when** each example can run on its own and in the test runner.
Use a private D-Bus session, isolated XDG directories and fake providers.
No example may write desktop settings, use real audio or authentication,
or adjust a physical display. Keep the gallery out of application startup
and the installed desktop session.

## Try preference rows in Settings

At the checked commit, 133 of 138 tracked QML files under `shell/qml`,
`settings/qml` and `explorer/qml` import `Vela.Controls`. Settings has 45
`trailing: Switch {` sites and 44 `trailing: Choice {` sites. These counts
identify candidates. A mass conversion would make it hard to see which
rows actually benefit.

```sh
git ls-files 'shell/qml/*.qml' 'settings/qml/*.qml' 'explorer/qml/*.qml' | wc -l
git grep -l '^import Vela\.Controls' -- 'shell/qml/*.qml' 'settings/qml/*.qml' 'explorer/qml/*.qml' | wc -l
git grep -h 'trailing: Switch {' -- 'settings/qml/*.qml' | wc -l
git grep -h 'trailing: Choice {' -- 'settings/qml/*.qml' | wc -l
```

Compose local `SwitchRow` and `ChoiceRow` types from [Card](../settings/qml/Card.qml)
and the existing controls. Preserve the group's spacing and corners,
the original click area and one keyboard stop per toggle. Keep an
explicit accessible name when supplied. Disabling only the control
must leave the label legible. Keep ordinary cards for custom content.

1. Try [Animation effects](../settings/qml/pages/AccessibilityPage.qml)
   and [Bluetooth power](../settings/qml/pages/BluetoothPage.qml) with
   the same switch row. Bind the displayed value to the preference or
   client. Emit one request per user action and none on a binding update.
   Closing the page disconnects the view while the client owns the request.
2. Try `ChoiceRow` with the fixed [taskbar positions](../settings/qml/pages/TaskbarPage.qml)
   and the changing Bluetooth adapter list. Both use [Choice](../settings/qml/Choice.qml).
   The picker uses an index into the live list. Capture the adapter address
   on press or keyboard selection and validate it on activation.
   Reorder and remove adapters between those events. Select the original
   address once or cancel. For an index-only model, cancel on a revision change.

Preserve [Bluetooth's refusal handling](../common/bluetooth/bluetooth.cpp).
[Requested](../shell/src/requested.h) distinguishes a pending request from
a refusal that can still explain what happened. After timeout the switch
shows the actual value. A late refusal of that last request can still
explain why it went back. Suppress errors from superseded requests,
requests confirmed while pending and previous service owners. This
supersedes the original proposal to ignore every reply after timeout.

**Done when** the [card](../settings/tests/tst_card.qml) and
[choice](../settings/tests/tst_choice.qml) tests cover focus, names,
visibility, disabled controls and changing models. Extend the
[Bluetooth client tests](../tests/bluetooth/client.cpp) with a fake
service to cover timeout alongside refusal, rapid reversals and restart.
Keep a row type if it passes the behavior and performance checks and
reduces repeated wiring after counting the code for the row itself.
Move it to `Vela.Controls` only when a second program needs it.

## Verification

Rebuild all consumers of `Vela.Controls`, including the polkit prompt.
Run `all_qmllint` and the [Qt checks](ci-lanes.md) from a clean build.
Run the [static checks](static-checks.md). Start with these tests and
add the new gallery cases.

```sh
cmake --build build --target all_qmllint
ctest --test-dir build --output-on-failure \
    -R '^(controls|shell-controls|shell-taskbar|settings-controls|files-views)(-|$)|^(shell-taskbarmodel|shell-tray|shell-appearance-effects|context-menu-keys|qml-motion|shared-values)$|-qt-imports$'
ctest --test-dir build --output-on-failure \
    -R '^(bluetooth-client|shell-requested-switches|settings-preferences)$'
```

Use the [headless harness](testing.md#headless-functional-harness) with
a private bus and isolated configuration, cache, data and state. Verify
the test Wayland display on each invocation. Use the mock polkit harness.
Extend `functional-apps` for the real Files menu and exercise
`functional-shell` and `functional-shell-taskbar`. A saved callback
alone cannot verify which window has the keyboard.

- Open from Start, the taskbar, the desktop, a window and two Files tabs.
  Try mouse, keyboard, touch and mixed input. Check edge placement, scroll,
  a pending hover during replacement, last-pin removal and dismissal while
  the owner goes away. Verify one action after close or none on cancellation.
- Test English, Italian, long labels and a right-to-left layout. Inspect
  roles, names, states and actions with a screen reader. Record any
  gaps already present before the move separately from regressions.
- Compare icons, text, edges and blur at 100%, 125% and 150%, including
  moves between outputs. Cover 60 Hz and available rates through 360 Hz,
  mixed refresh and VRR. Report CPU, GPU and manual results separately,
  including skipped checks and unavailable hardware.

## Measuring the change

Compare each change with the preceding `main` baseline that already includes
the shared stack. Record both commits and follow the [performance
methodology](performance.md). Count production lines across the union of
old and new paths, including wrappers and adapters, once per source file.
Show QML, JavaScript and C++ separately. Report build files, tests, gallery
and documentation separately. Moving the menu can remove a dependency
even if it saves zero lines.

Use identical Release flags, Qt, hardware, driver, backend, theme, scale,
refresh rate and power source. For each host and configuration, alternate
at least five paired runs with a fresh process per run. Repeat under the
same competing load. Keep entries and input timing fixed. Measure input
to the first presented frame separately for root and submenu. Exclude
the intentional hover delay by measuring click or key activation. Keep
client swaps separate.

| Per run, in order | Compare across runs |
|---|---|
| First opening in each host | Median latency |
| 50 reopens, 1 s after each close | Median of the per-run p95 latencies |
| Five reopens, 15 s after each close | Median of the per-run medians |

The [shell keeps graphics for 10 s](../shell/src/main.cpp). Verify
retention on warm opens and `sceneGraphInvalidated` followed by a new
surface on delayed opens. A missed release fails the check. Files keeps
its window open for all three cases. For Settings, use the same schedule
for visits to each trial page. Return to the same neutral page between
visits and keep the models and inputs fixed.

Use these proposed limits per host and configuration.

- Allow at most one extra refresh period per latency metric at a fixed
  rate. Report VRR separately. Require zero lost or double actions and
  no repeatable increase in missed refreshes.
- Sample process PSS at settled idle, 1 s after the last warm close and
  15 s after the last close. Compare both median absolute values and
  changes from idle. Allow at most 1 MiB above the corresponding baseline
  and no continued growth when repeating the batches in one process.
  After the 15 s sample, open and close once outside the timed series
  to prepare the next warm batch.
- Check [resident VRAM and GTT](shell-graphics-memory.md) where available.
  Require no repeatable increase after graphics release. After deferred
  deletion, a closed stack has no child panels, pending hover work or
  active input grabs.

Record failed openings, valid samples and variation between runs. Repeat
noisy comparisons and report inconclusive results. No toolkit performance
results are claimed here.

## Later decisions

Use the gallery to evaluate the 0.4 redesign. Leave wider application
helpers, public API stability, a standalone SDK and a separate repository
for 0.5 or later. Before offering an external package, build and run a
minimal consumer against an install prefix without the Vela tree, desktop
processes or private Qt headers. Verify translation and asset lookup,
plugin discovery and capability fallbacks, and identify who will maintain
the supported combinations.
