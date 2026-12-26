# Vela UI Toolkit for 0.3

> **Status:** Proposed. **Checked:** 26 December 2026, `669e380f`.
>
> **Remaining:** Build the [application toolkit](#building-a-vela-application),
> [migrate the desktop](#migration-across-vela) and verify the
> [0.3 acceptance criteria](#what-completes-03) on the supported hardware.

Consider the next application Vela ships. Give it a model, a few actions
and some content. It should already know how to lay out a sidebar and a
page, open a menu, move keyboard focus into a dialog and return it to
the right row. Moving the window to a 125% display should keep its icons
sharp. Changing the system font should rearrange the content without
losing the selection. These are responsibilities of the toolkit.

The [0.3 proposal](roadmap.md#03--input-ui-toolkit-and-experimental-hdr-indicative)
brings the **full internal Qt Quick toolkit** forward from the redesign.
It covers the visual language, interaction, application structure and
platform integration used by Vela's own programs. Deliver it with both
current looks. The [0.4 redesign and 0.5 application work](#later-decisions)
can then build on a common interface.

## What completes 0.3

The menu move, developer gallery and Settings rows exercise parts of the
design. This plan supersedes the earlier proposal to stop there.
Review the work in three stages, keeping the desktop usable throughout.

| Stage | What a contributor can do by the end | Evidence required |
|---|---|---|
| 1. Shared visual and input rules | Change a text role, icon metric or motion policy in one place. Inspect every standard control with the same inputs. | [Role definitions](#visual-language) with fallbacks, a [gallery](#build-a-developer-gallery) of real components and interaction tests for both looks. Verify shared values on the C and Qt sides. |
| 2. A complete application | Build a window, navigation, commands, editable content, menus and modal dialogs from the toolkit. | A [reference application](#the-reference-application) builds independently of the desktop and runs with two windows, including without compositor effects. It needs no shell sources or shell globals. |
| 3. Adoption across Vela | Fix a shared interaction once and see the result in the shell and real applications. | The [migration table](#migration-across-vela) has working consumers and tests for each row. Audit remaining local implementations and show the [measured cost](#measuring-the-change) against the current desktop. |

Record each stage against the commits that implement it. A component in
the gallery alone leaves its migration open. If a hardware path or a
consumer remains unverified, record the gap alongside that stage.

## What changed since the first proposal

The original plan called for extracting one menu implementation from two.
[PR #465](https://github.com/vela-desktop/vela/pull/465) already did that.
Use the current development branch as the baseline for the toolkit.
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

## Architecture and ownership

Follow the [control rules](development.md#controls). Keep Qt 6, Qt Quick,
QML, C++20 and the static [Vela.Controls module](../common/CMakeLists.txt).
Keep its import, 1.0 registration and [installer](../common/src/controls.h).
Use Qt Quick Templates for standard behavior and keep existing Qt Quick
Controls uses where they supply editing, scrolling or popup behavior.
Keep the C17 compositor independent of Qt. Build on the
[existing division of responsibilities](visual-coherence.md#3-responsibilities).

| Area | Owns | Dependency boundary |
|---|---|---|
| Foundation | Typed design tokens, theme resolution, text roles, motion values and capability descriptions | Value types and color math. No windows or application models. |
| Platform | Appearance and icon providers, output scale, native input and window effects | Foundation and the required Qt or Wayland APIs. No QML controls. |
| Visual primitives | Text, icons, fills, outlines, focus rings, corners, clips, shadows and transitions | Qt Quick and resolved roles. No service connections. |
| Controls | Buttons, editable fields, toggles, selection, sliders, list items, menu panels and dialogs | Primitives and Qt control behavior. Own their focus and accessible actions. |
| Layouts and interactions | Navigation, command bars, groups, menu stacks and overlays | Compose controls. Accept content, state and actions from the caller. |
| Application support | Engine setup, window context, action routing, translation and navigation helpers | Install the selected providers. A client can take a dialog without a navigation stack. |

These are responsibilities inside the tree. Start with the existing
targets. Split a target when a client can drop a dependency or when it
needs a separate lifetime or test environment. Keep the import and
source compatibility of existing consumers through each move.

- **Share an interaction when two programs use it.** Put focus, keyboard
  behavior, accessible actions and cancellation alongside the visuals.
  Keep a component local when a second page in one application uses it.
  The gallery, sample application and test runners do not count as
  additional programs.
- **Let each host supply meaning.** A menu can lay out an entry and activate
  it. Files knows which paths it refers to. A pairing question shared
  by Settings and the shell stays in [Bluetooth UI](../common/bluetooth/CMakeLists.txt).
  Keep file models, D-Bus requests, window policy and service errors with
  their owners. Avoid flags such as `isShell` inside a shared component.
- **Keep both looks usable.** Follow the existing [theme contract](theme-system.md)
  for colors, shapes, text and motion. Preserve focus and selection through
  live changes. With animation effects off, keep the short fades and
  suppress spatial motion. Keep blur and visual quality on battery.

## Visual language

### Tokens and theme resolution

Make the roles in [Theme.qml](../common/controls/Theme.qml) the vocabulary
of application code. A page chooses the purpose of an element, such as a
heading or a destructive action. Its component chooses how that purpose
looks when the element is disabled, focused, selected or pressed.

Publish a reference for each role with its type, unit, range, default,
fallback, permitted overrides and real examples. Distinguish toolkit
metrics from keys a theme author can set. Preserve the existing
[theme precedence](theme-system.md#layer-resolution), schema, inheritance,
variant allowlist and diagnostics. Where a role permits zero or a
transparent color, distinguish that value from an absent key.
Keep packages declarative and let accessibility policy take precedence.

| Family | What to provide in 0.3 | A test that must pass |
|---|---|---|
| Color and material | Text, secondary text, focus, selection, accent, warning, destructive action, surface, overlay and inactive window roles. Resolve content and background together. | Check contrast in each state and change the accent under an open dialog. Keep shell and app light modes independent. |
| Spacing and shape | Named insets, gaps, hit areas, row heights, strokes, nested radii, elevation and space for shadows. Use logical units for layout. | Resize a grouped list while hiding the middle or end row. Keep the exposed corners, focus outline and pointer targets correct. |
| Typography | Caption, body, large body, subtitle, title and label weights. Define line height, wrapping, elision and growth for each use. | Change the font family and text size with a text field focused. Keep its selection and preedit, and keep the dialog buttons reachable. |
| Iconography | Sizes and alignment for inline, command, navigation and status icons. Define symbolic, on-accent, full-color and missing-icon treatment. | Switch icon themes while scrolling and move the window across scale factors. Keep the label, optical alignment and accessible name. |
| Motion and effects | State changes, spatial transitions, durations, curves, reduced motion, shadow, opacity and blur fallback. | Reverse a panel mid-entry, toggle effects and remove blur support. Check completion count, focus, hit regions and final pixels. |

Expand the [generated token registry](../common/CMakeLists.txt) only for
new theme inputs. Check the [surface keys](../common/controls/surface-tokens.txt)
against [Styles.qml](../shell/qml/Styles.qml) in both directions. Keep
control, motion and shell variants independently selectable. A live
change must reach open menus and recycled delegates, including a delegate
first shown after the change. A preview must leave the session untouched.

### Text, icons and final pixels

Start with the headings and descriptive text in [shell dialogs](../shell/qml/FileDialogs.qml),
[Settings](../settings/qml/Main.qml) and [Files details](../explorer/qml/DetailsView.qml).
Replace repeated size and weight choices with roles. Distinguish an
avatar initial or a sort indicator from body text. Preserve the [text rendering
policy](../common/src/renderingpolicy.cpp), font fallback and stable glyph
metrics during motion. Exercise long Italian labels, fallback scripts,
right-to-left layout and narrow windows.

Use [Icon](../common/controls/Icon.qml) and the [icon provider](../common/src/iconprovider.h)
for theme lookup and live revision changes. Keep scalable artwork in SVG.
Retain explicit sources for files, thumbnails and tray images. An icon-only
command needs a translated name even when its icon is missing.
Keep layout in logical coordinates. Align the image once at its final
position using [PixelAlignedItem](../common/src/pixelaligneditem.cpp).
Inspect hairlines, text and icons after scrolling and changing outputs.
Avoid an extra layer that rescales the finished control.

### Motion, materials and compositor decorations

Use the existing [motion scale](visual-coherence.md#64-one-duration-scale-written-twice-and-checked-d10)
for state changes and entrances. A slider follows the hand directly.
A [panel](../common/controls/PanelMotion.qml) can reverse an interrupted
transition. Report the region swept during entry, including overshoot,
then the resting region. Avoid a new blur request every animation frame.
Test reduced motion, an interrupted exit and a close during teardown.
Deliver each accepted command and completion once.

The [shell](../shell/src/main.cpp) currently resolves the title bar's
background alongside the QML window rules. Give both paths the same
tested resolution of app mode, theme overrides, tonal surface and active
and inactive Mica. Preserve the intended difference between a translucent
window and its opaque title bar. The shell still sends resolved `theme`,
`mica` and scoped `blur-look` values. Keep title text, hit testing, window
animation and presentation in the compositor.

Keep [shared-value checks](../scripts/check-shared-values.py) for the
duration scale, curve, title button hover and prompt fade. For each new
value shared with C, specify units and fallback. Generate C constants
and Qt data from a common input where that removes duplication. Compare
both consumers before retiring an equality check. The compositor must
never load QML or parse theme packages.

## Build a developer gallery

Give contributors a way to reproduce a control state without starting
a desktop session. Build a development tool with a directly selectable
example per case. Instantiate the production components with deterministic
models. A Qt Quick test and a person inspecting the example should start
from the same data and be able to reset it. Catalogue all shared controls
and patterns. For each, include the supported states, a keyboard path
and an accessible action. Start with the following examples.

| Example | What to try | Expected result |
|---|---|---|
| Text, icons and focus | Change font size, accent, direction and scale while navigating. | Text wraps or elides as specified. Icons stay aligned. Focus remains visible. |
| Control states | Exercise buttons, fields, switches, sliders and list items by pointer and keyboard. | Show rest, hover, pressed, disabled, checked and focused states where applicable. Activate discrete commands once. Preserve continuous slider updates and a single final commit for callers that save on release. |
| Navigation and commands | Narrow a page until its commands overflow, then go Back. | The focused command stays reachable. Selection and history survive the layout change. |
| Long, nested menu | Cross rows diagonally, switch to the keyboard, hide a parent, unpin the last visible item. | The child stays reachable. Invalid levels close. The next click after dismissal reaches the underlying view. |
| Dialog over a scrolling view | Increase text size, switch language and tab through the controls. | Focus stays visible and returns to a surviving opener on dismissal. |
| Settings row with a fake service | Toggle twice, refuse a request, then remove the service. | Only the relevant request affects feedback. The view reflects the client state after cancellation. |

Reuse the [Qt Quick test setup](../common/tests/quicktest.h) for isolated
configuration and theme fixtures. Show the QML example, focus order and
last action. Support light and dark colors, default and Expressive controls,
independent motion variants, effects off, narrow windows and right-to-left
layout. Run Shell and Apps appearance fixtures in separate processes.
Keep Settings examples in a Settings-owned fixture so the common module
never imports Settings.

**Done when** each example can run on its own and in the test runner.
Use a private D-Bus session, isolated XDG directories and fake providers.
No example may write desktop settings, use real audio or authentication,
or adjust a physical display. Keep the gallery out of application startup
and the installed desktop session.

## Building a Vela application

### Build and dependency boundary

Today the [root build](../CMakeLists.txt) puts `common/` behind
`VELA_BUILD_SHELL`, together with the desktop executables. The
[common build](../common/CMakeLists.txt) also configures audio, Bluetooth
and updates. Even a small application needs to know the static plugin,
the QML import path and how to initialize the providers.

Provide a documented CMake entry point that configures the toolkit and
its dependencies on their own. Keep the normal desktop build and
packaging defaults. Offer a target such as `Vela::Controls` that carries
the module, resources and static plugin linkage. Document the import
path, any required plugin registration and translation steps in the
working example. Include every new module in the [Qt build and private
import checks](qt-private-api.md#4-build-ci-and-release-gates).

Check the compiled dependency graph, generated resources, QML imports
and runtime context properties in a clean build. Require zero edges
from the toolkit into `shell/src`, `shell/qml`, Settings or Files. Check
that a missing application context object cannot prevent a standard
control from loading. Supply application-specific policy such as menu
visibility as data, with a default for a fresh consumer.

The [Bluetooth](../common/bluetooth/CMakeLists.txt) and
[updates](../common/updates/CMakeLists.txt) clients export `shell/src`
for [Requested](../shell/src/requested.h). Move this helper into
`common/` with only Qt Core as a dependency and update all its users
in the same change. Keep the clients independent of Qt Quick.
Track app catalogues, file operations and other
[domain libraries](../shell/CMakeLists.txt) separately. Existing applications
can still use them without making them toolkit dependencies.

### Application, engine and window lifetimes

Provide optional setup helpers for [Settings](../settings/src/main.cpp)
and [Files](../explorer/src/main.cpp). Share the lifecycle of the icon
providers and appearance updates. A caller supplies icon paths and
subsequent changes without exposing its application catalogue to controls.
Keep thumbnail generation, the launch policy and model ownership local.

| Lifetime | Contract |
|---|---|
| Process | The executable explicitly configures rendering before creating Quick windows. Set text defaults before constructing the application. Keep one appearance mode per process, Shell for the shell and prompt, Apps for Settings and Files. |
| QML engine | Install translations and providers before loading content. Register each provider once per engine. Disconnect callbacks on teardown. Fail cleanly if the root cannot load. Keep the process-owned appearance provider alive. |
| Window | Track activation, output scale, native role, modal scope and focus return independently. Replace writes to the singleton `Theme.windowActive` in migrated windows with a context per window. Test two windows in one engine. |
| View and delegate | Keep selection in the model or view. Clear hover, transient animation and pending work on reuse. A queued action must validate the surviving owner and target. |

Preserve startup order. Files starts its application scan and calls
`watchAndReload()` after the first swap. Settings starts the appearance
watch early and defers separate external watchers to the first swap or
the 100 ms fallback. Change the theme and hidden entries during startup.
Verify that each program observes the change once settled. Test closure
before the first frame and a normal exit. Keep synchronous I/O and process
launches out of input and animation paths.

### Effects belong to the window

[BackgroundEffects](../common/src/backgroundeffects.h) reports a process
capability. A particular window can still lose its surface match.
Expose readiness for the current showing of each window. Keep
[Files opaque](../explorer/qml/Main.qml) and let [Settings](../settings/qml/Main.qml)
request glass when its theme calls for it.

1. Register the role before showing. Start opaque. Compute the desired
   region from the requested material and geometry independently of the
   fallback color, so recovery can still request blur.
2. With a unique match, apply the latest region, including an explicit
   clear. Respect the [borrowed surface lifetime](../common/src/surfacewatch.h).
   Enable translucency when the effect is ready for that commit.
3. On loss, ambiguity, capability removal or hide, clear readiness.
   Keep transparent space outside the panels. Watch a visible window for
   recovery, discard callbacks from older showings and replay the latest
   request on a new match.

For a unique match, verify that [blur precedes the first buffer](../tests/functional/test_shell.py).
Then create a second `xdg_toplevel` on the same connection during an
animation. [Discovery](../protocols/vela-surface-discovery-v1.xml) now
has two candidates. Verify opaque fallback in both windows while a
uniquely matched layer retains blur. An [unmapped but live role](qt-private-api.md#association-and-ordering)
still counts. Destroy the second role and check recovery without reopening
the first window. Repeat after clearing the region while unmatched and
after showing the window on another output.

### Layout, actions and input

Compose a window from a navigation pane, page header, command area,
scrollable body and overlay host. Let an app omit any optional slot.
At narrow widths collapse secondary commands into an accessible overflow
menu. Use the same command identity and enabled state in both placements.
Restore focus to a surviving control when resizing changes its placement.
Keep loading, empty and error states inside the page, with an explicit
retry action when the model offers one.

Expose typed properties, signals and named content slots. A page may
provide a custom delegate with the same keyboard and accessibility
contract. Callers must never have to reach into child objects to find
the current row, activate a command or style a control. Document defaults,
ownership, cancellation and focus behavior with each component.

| Shared behavior | Host supplies | Check |
|---|---|---|
| Navigation rows and breadcrumbs | Stable destination keys, history and optional trailing content | Preserve the selected destination through filtering. Test keyboard traversal, elision, Back and Forward. |
| Command bars and shortcuts | Label, icon, enabled state, target and action lifetime | One shortcut registration per scope. The editor keeps text commands while it owns focus. A hidden tab cannot claim them. |
| Dialogs and flyouts | Content, available bounds, default action, cancel and opener | Keep Tab inside a modal dialog. Keep actions reachable with a scrolling body. Restore focus after Escape, completion or loss of the opener. |
| Lists and fields | Model identity, selection, validation and edit policy | A reused row drops old work. Preserve keyboard selection, clipboard behavior, preedit and the caret when the input area shrinks. |

Use the existing [navigation shortcuts](../common/controls/NavigationShortcuts.qml).
The [mouse filter](../common/src/navigationbuttons.cpp) currently consumes
side buttons across the process. Let new windows opt in. Apply the same
modal and activation rules to keys and mouse buttons. Test activation
by the press, destruction before queued delivery and an unregistered
window. Keep legacy behavior for existing callers until each migrates.

Build screen-reader name, role, value, state and actions into every
control. A pointer-only affordance needs a keyboard and touch path. For
example, a jump list pin must be reachable without hovering. Test visible
focus, press cancellation, drag versus scroll and a switch between touch
and keyboard. Coordinate with [touch and pen](https://github.com/vela-desktop/vela/pull/94)
and the [on-screen keyboard](https://github.com/vela-desktop/vela/pull/95).
Keep device and input-method protocols in their respective projects.

### The reference application

Ship a buildable example in the source tree, separate from the gallery.
Use a small in-memory collection with a list, detail page and editable
title. The example supplies data, translated labels and application
actions. The toolkit supplies the window, layout, controls, navigation,
menu, confirmation and feedback. Document its complete CMake, C++ startup
and QML sources alongside the internal API. The example is a test
consumer and adds no installed desktop application.

Build it in a clean directory without configuring the shell, Settings,
Files, compositor executable or audio backend. In a private test session,
open two windows. Edit an item in the first and cancel a discard
confirmation. The edit and focus must survive. Confirm on the next try
and observe exactly one discard. The selection and Back history in the
second window must be unchanged. Repeat with a translated interface,
an unavailable blur protocol and a theme change while the dialog is open.

## Migration across Vela

Start with the [menus](#move-the-shared-menus) and
[preference rows](#try-preference-rows-in-settings). Then exercise the same
building blocks in these production paths. For each migration list the
old implementation removed, the common source that replaces it, any
local exception and the test that would catch a regression. Rebuild all
consumers at every change to `Vela.Controls`.

| Consumers | Work for 0.3 | What must remain local |
|---|---|---|
| [Settings navigation](../settings/qml/NavigationEntry.qml) and [Files places](../explorer/qml/NavPane.qml) | Adopt a shared navigation row with an icon, selected state, focus ring and trailing slot. Verify focus and selection through a model reorder. | Settings page routing, Files volumes, middle click, context actions and drop targets. |
| [Page header](../settings/qml/PageHeader.qml) and [address bar](../explorer/qml/AddressBar.qml) | Share breadcrumb layout, accessible activation and overflow. Test a deep path in a narrow window. | Page ancestry, editable paths, tab history and subfolder menus. |
| [Files command bar](../explorer/qml/CommandBar.qml) and [Start shortcuts](../shell/qml/StartMenu.qml) | Share command sizing, overflow and keyboard traversal. Reduce the available space with a command focused. Reach the same command in the overflow menu and activate it once. | Files selection and Recycle Bin actions, Start shortcut order, launch policy and the Power button. |
| [Quick Settings](../shell/qml/QuickSettings.qml) and [Accessibility](../settings/qml/pages/AccessibilityPage.qml) | Share one accessible toggle interaction for Magnifier, Color filters and Sticky keys. Exercise compact and card layouts with one activation per gesture. | Which area is clickable, secondary descriptions and the clients that apply each change. |
| [Start](../shell/qml/StartMenu.qml), [notification center](../shell/qml/NotificationCenter.qml) and [taskbar](../shell/qml/Taskbar.qml) | Apply the shared text, icon, focus, motion and overlay rules. Change a style while a panel is open and verify keyboard ownership and placement. | Layer windows, output selection, search, task grouping, notification policy and compositor requests. |
| [Files](../explorer/qml/Main.qml) and [Settings](../settings/qml/Main.qml) | Migrate both to the window context and shared setup. Exercise Back, command routing, a scrolling dialog and live appearance changes. | Files tabs and operations, Settings catalogue, persistence and watcher timing. |
| [Bluetooth UI](../common/bluetooth/qml/BluetoothQuestion.qml) and [polkit prompt](../polkit/prompt/qml/Dialog.qml) | Apply shared field, button, typography and accessibility contracts. Test cancellation, long labels and missing effects with fakes. | Service questions, prompt lifetime, authentication and exclusive input. The [lock screen](../lock/CMakeLists.txt) keeps its independent rendering path. |

Apply the same rules to the remaining Qt surfaces. Inventory the controls
and patterns each still implements locally. Remove redundant implementations
as their callers move. If two hosts need different behavior, share only
the part with the same contract. Check that the old and new consumers
can run together before removing compatibility code.

### Move the shared menus

Move [MenuStack.qml](../shell/qml/MenuStack.qml),
[MenuPanel.qml](../shell/qml/MenuPanel.qml) and
[menufilter.js](../shell/qml/menufilter.js) to `common/controls/` together.
The shell and Files already import `Vela.Controls`. Expose the stack to
them and keep the panel and filter internal. Preserve the existing
`open(entries, x, y, options)` call, opening and closing signals, fill and
panel areas. The coordinates and blur regions are local to the host item.

| Owner | Responsibility |
|---|---|
| Shared stack | Filter entries, lay out the levels, scroll, handle pointer and keyboard navigation, dismiss and queue the accepted action once. Keep the 400 ms hover delay so the pointer can cross other rows diagonally. Open immediately on click or Right. |
| [Shell](../shell/qml/ContextMenu.qml) | Choose the output, manage the transparent layer surface, activation, `Menus.isOpen` and blur. Keep jump list rebuilding and `Menus.windowChosen` in the shell so Task View and Snap Assist release the keyboard. |
| [Files](../explorer/qml/Main.qml) | Embed the stack in the window, supply `Theme.flyout` and return focus to the current view. An outside wheel event over the open overlay must never scroll the view behind it. |
| Command owner | Capture paths, task keys or the tray item when opening. Resolve the intended target before dispatch and cancel if it is gone. A visibility key, label or row number alone cannot identify it. |

During the source move, preserve the live `Style.hiddenMenuEntries`
binding from the [appearance provider](../common/src/appearance.h).
Then expose the filter as an input to the stack. Bind it once per host
and default to an empty exclusion list in the reference application.
A filter change must discard stale hover work and invalid descendants.
Replacing a menu with another nonempty menu skips the outgoing owner's
close callback. The shell can recreate its surface on a different output.
An empty root releases input and clears the blur regions.
An action may open another menu after dismissal.

#### One buildable change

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

#### Keep behavior changes separate

A path captured at opening survives a change of selection. It cannot
prove that the file at that path is still the same file.
[Files currently passes paths through confirmation](../explorer/qml/TabPage.qml).
Test replacement of the original file before confirmation with fake
operations. Put any stronger identity check in Files, where the model
can reject an uncertain target. Track this separately from moving QML.

Use Copy in Files to verify the command model. The toolbar follows the
active selection while the menu keeps its opening target. Share metadata
where it agrees and route shortcuts once per active view. Extend the
[button test](../explorer/tests/tst_toolbutton.qml) to count model calls.
Require one for click, Space, Return, keypad Enter and Ctrl+C in the
file view. Require zero file copies on Home, This PC and during text
editing with a retained folder selection. The button currently calls
`clicked()` directly for both Enter keys. When using a Qt action, check
that these keys reach it and a click cannot dispatch twice.

### Try preference rows in Settings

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
For Quick Settings, share the toggle's interaction and accessible
semantics with Settings. Keep the card layout and choice wrapper local
until another program uses them.

## Verification

Rebuild all consumers of `Vela.Controls`, including the polkit prompt.
Run `all_qmllint` and the [Qt checks](ci-lanes.md) from a clean build.
Run the [static checks](static-checks.md). Add the reference application,
gallery and dependency checks to CI. Start with these existing suites.

```sh
cmake --build build --target all_qmllint
ctest --test-dir build --output-on-failure \
    -R '^(controls|shell-controls|shell-taskbar|settings-controls|files-views)(-|$)|^(shell-taskbarmodel|shell-tray|shell-appearance-effects|context-menu-keys|qml-motion|shared-values)$|-qt-imports$'
ctest --test-dir build --output-on-failure \
    -R '^(bluetooth-client|updates-client|shell-requested-switches|settings-preferences|navigation-buttons|shell-themefile|shell-icon-provider|text-rendering-rhi)$'
```

Use the [headless harness](testing.md#headless-functional-harness) with
a private bus and isolated configuration, cache, data and state. Verify
the test Wayland display on each invocation. Use the mock polkit harness.
Extend `functional-apps` for real menus and navigation. Exercise
`functional-shell` and `functional-shell-taskbar` for input ownership.
Check the [shell look](../tests/functional/test_shell_look.py),
[decoration](../tests/functional/test_decorations.py), [layer](../tests/functional/test_layers.py)
and [animation](../tests/functional/test_animation.py) suites for the
final result. The [RHI text test](testing.md#qt-quick-text-rendering)
cannot establish Vulkan display behavior.

- Open from Start, the taskbar, the desktop, a window and two Files tabs.
  Try mouse, keyboard, touch and mixed input. Check edge placement, scroll,
  a pending hover during replacement, last-pin removal and dismissal while
  the owner goes away. Verify one action after close or none on cancellation.
- Test English plurals, Italian, long labels and a right-to-left layout.
  Preserve community translations. Change language with a menu open.
  Keep the selected item or clear selection if its identity is ambiguous.
  Inspect roles, names, states and actions with a screen reader. Record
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
even if it saves zero lines. Report how many production consumers use
each pattern, which dependencies disappeared and which local exceptions
remain. A new import alone says little about reuse.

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

- For application setup, measure process start to first presented frame
  in Settings and Files before and after migration. Keep the median
  within one refresh period of baseline. Inspect the first frame for
  unstyled content, missing icons and incorrect opacity.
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

The 0.4 redesign chooses a coordinated default look using the 0.3
components. Review typography, icons and materials across app windows,
shell panels and compositor decorations before rolling out the design.
The toolkit can support a new font or icon family without committing to
one now.

For 0.5, extend the application patterns with new first-party users and
define versioning and migration policy for QML and CMake consumers.
Evaluate a public SDK and a separate repository at that point or later.
Before offering an external package, build and run a minimal consumer
against an install prefix without the Vela tree, desktop processes or
private Qt headers. Verify translation and asset lookup,
plugin discovery and capability fallbacks, and identify who will maintain
the supported combinations.
