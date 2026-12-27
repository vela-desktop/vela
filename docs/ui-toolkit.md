# Vela UI Toolkit for 0.3

The [0.3 toolkit](roadmap.md#03--input-ui-toolkit-and-experimental-hdr-indicative)
is an internal library for Vela's Qt Quick programs. The
[standalone build](#build-and-dependency-boundary) produces the
[gallery](#build-a-developer-gallery) and a [travel journal](#the-reference-application)
without compiling the desktop. Use the gallery to inspect one behavior,
then open two journal windows to try a complete workflow.

[Files](../explorer/qml/TabPage.qml) and [Settings](../settings/qml/Main.qml)
use the same window setup, page layout, navigation and input routing.
The shell and prompt use the shared controls inside their own layer
windows. Both existing looks, default and Expressive, ship in 0.3.
The [redesign stays in 0.4](#later-decisions).

This guide records the implementation and the acceptance checks. The
comparison starts at `669e380f` on 26 December 2026. A check described
here still needs evidence for the tested build and hardware.

## What completes 0.3

The menu move, developer gallery and Settings rows exercise parts of the
design. The 0.3 scope supersedes the earlier proposal to stop there.
Review the work in three stages, keeping the desktop usable throughout.

| Stage | What a contributor can do by the end | Evidence required |
|---|---|---|
| 1. Shared visual and input rules | Change a text role, icon metric or motion policy in one place. Inspect the standard controls in the [inventory](#component-inventory) with the same inputs. | [Role definitions](#visual-language) with fallbacks, a [gallery](#build-a-developer-gallery) of real components and interaction tests for both looks. Verify shared values on the C and Qt sides. |
| 2. A complete application | Build a window, navigation, commands, editable content, menus and modal dialogs from the toolkit. | A [reference application](#the-reference-application) builds independently of the desktop and runs with two windows, including without compositor effects. It needs no shell sources or shell globals. |
| 3. Adoption across Vela | Fix a shared interaction once and see the result in the shell and real applications. | The [migration table](#migration-across-vela) has working consumers and tests for each row. Account for every component and show the [measured cost](#measuring-the-change) of each step and the complete migration. |

Record each stage against the commits that implement it. A component in
the gallery alone leaves its migration open. Keep missing evidence visible
against the affected stage, including untested consumers and unavailable
hardware. Distinguish a deferred requirement from a successful check.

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
| [Tooltip and popup placement](visual-coherence.md#614-what-shows-in-front-and-where-it-fits) | Apps share `HoverTip`. Settings and Files share `Flyout`. Both respect the window edges. |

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

## Component inventory

The [shared module](../common/controls/) supplies reusable behavior.
[Local controls](development.md#controls) keep domain models and
platform policy in their programs. The last column names workflows
that should catch a regression in the shared part.

| Family | What a developer uses | Where to prove it |
|---|---|---|
| Text, icons and surfaces | Shared roles, `Icon`, `Fill`, corners, shadows, focus rings and motion | Shell panels and Settings cards. Check accent contrast, clipping, focus and interrupted motion. |
| Buttons, toolbars and shortcuts | Shared `Button` and command layout. The [tool button](../common/controls/ToolButton.qml) in Files and the journal uses Qt Templates. | Files and Start. Move a command into overflow and activate it once. |
| Switches, sliders and choices | Shared `Switch`, `Slider` and `Choice`. The shell owns `CheckBox` and Settings owns `RadioButton`. | Quick Settings, Settings and the Files picker. Check disabled states, radio exclusivity, refusal, continuous drag and release. |
| Editing, search and validation | Shared `TextBox` and Qt text editing. Hosts supply validation, search results and protected prompts. | Start, Settings, Files rename and the mock polkit prompt. Try composition, invalid input and cancellation. |
| Lists, grids and multiple selection | Qt views, shared `ListItem` and `WheelScroll`. Hosts own selection models and custom delegates. | Shell lists and Files [icons](../explorer/qml/IconView.qml) and [details](../explorer/qml/DetailsView.qml). Recycle rows, reorder and switch views with several items selected. |
| Tables and trees | Use Qt's `TableView` and `TreeView` with the same delegate rules and [shared scrolling](#scrolling-in-tables-and-trees). Keep Files' column and sort behavior local. | Use synthetic models to sort a column and collapse a branch containing the current row. Verify selection by key and a visible focus destination. |
| Tabs, sidebars and breadcrumbs | Files owns tabs. Share navigation rows, history controls, page slots and adaptive layout. | Files and Settings. Resize across the collapse point, go Back and close a tab without changing another tab's history. |
| Menus, flyouts, tooltips and dialogs | Shared menu stack, `HoverTip` and `Dialog`. The Files picker and Settings share `Flyout`. The shell owns layer positioning. | Files, Settings and shell. Check edge placement, mixed input, focus return and dismissal. |
| Progress, transient messages and page states | Reuse feedback and loading, empty, error and retry layouts. Keep job lifetimes, undo and notification policy with their owners. | Files [transfers](../explorer/qml/ProgressPanel.qml), Settings [undo](../settings/qml/UndoBar.qml) and shell [notifications](../shell/qml/NotificationToast.qml). Cancel a job and expire a message while another is active. |
| Windows, overlays and focus | Shared per-window context, overlay host, effects fallback and input routing | Files, Settings and the reference application. Open a modal in one window and continue working in another. |

Start a [gallery case](#build-a-developer-gallery) with the matching
name, then run its regression test or the corresponding host fixture.

| Gallery case | Implementation and checks in this tree |
|---|---|
| `text` | [RoleText](../common/controls/RoleText.qml), [live font and theme changes](../common/tests/tst_livelook.qml), [state contrast](../common/tests/tst_statecolors.qml) and [input methods](../common/tests/tst_inputmethod.qml) |
| `controls` | [Slider](../common/tests/tst_slider.qml), [command overflow](../common/tests/tst_commandstrip.qml), [Start focus](../shell/tests/tst_startfooter.qml) and [Files copy](../explorer/tests/tst_toolbutton.qml) |
| `menus` | [Shared stack](../common/tests/tst_menustack.qml), [localized Files menus](../explorer/tests/tst_tabmenus.qml), [tray and taskbar](../tests/taskbar/tst_taskbar.qml) |
| `navigation` | [Pane](../common/tests/tst_navigationpane.qml), [breadcrumbs](../common/tests/tst_breadcrumbs.qml), [page slots](../common/tests/tst_pagelayout.qml), [Files tabs](../explorer/tests/tst_tabs.qml) |
| `sheets` | [Qt TableView and TreeView](../common/tests/tst_sheets.qml). Defer additional wrappers until production uses establish common requirements. |
| `dialog` | [Constrained layout and focus](../common/tests/tst_dialog.qml), [Files conflicts](../explorer/tests/tst_conflicts.qml) and [mock policy questions](../polkit/tests/prompt/tst_prompt.qml) |
| `service` | [Request tracking](../common/src/requested.h), [card composition](../settings/tests/tst_card.qml) and [changing choices](../settings/tests/tst_choice.qml) |
| `feedback` | [Loading, empty, retry and error states](../common/controls/PageMessage.qml), [Files folder recovery](../explorer/tests/tst_folderstatus.qml) and [journal retries](../toolkit/example/tests/tst_notebook.qml) |

## Visual language

### Tokens and theme resolution

Make the roles in [Theme.qml](../common/controls/Theme.qml) the vocabulary
of application code. A page chooses the purpose of an element, such as a
heading or a destructive action. Its component chooses how that purpose
looks when the element is disabled, focused, selected or pressed.

The [role reference](../toolkit/gallery/roles.py) reads every property
from the actual QML singleton. Run it at the repository root with a
[standalone build](#build-and-dependency-boundary). It prints Markdown.
The four columns show the defaults for both looks in dark and light mode,
without compositor effects. Select the other process palette with
`--shell`. No display or running shell is required for this query.

```sh
python3 toolkit/gallery/roles.py build-toolkit/gallery/vela-gallery
python3 toolkit/gallery/roles.py build-toolkit/gallery/vela-gallery --shell
QT_QPA_PLATFORM=offscreen build-toolkit/gallery/vela-gallery --tokens --light
```

Each row names the QML type and unit or range, the package key where
available, a link to the fallback expression and the first direct reader
found in the applications or examples. A role without a direct reader
can feed another binding or be available for new controls. The
`toolkit-gallery-roles` test compares the inventory to the four snapshots.
Use `--tokens` for JSON values at the normal duration scale. Colors are
rounded to eight bits per channel and written as `#AARRGGBB`.

- **Packages.** The [registry](../common/CMakeLists.txt) admits only
  declared inputs. A package can set `#RRGGBB` or `#AARRGGBB`, finite
  numbers and [allowed variants](theme-system.md). The mode-specific
  key wins over an unqualified key in the resolved map. A missing key
  falls through to the binding. Zero radii and transparent colors are
  intentional values. Keep the existing [layer order](theme-system.md#layer-resolution).
- **Metrics.** Use logical pixels for spacing, stroke widths, layout,
  type and icon boxes. The caller supplies density where needed. For
  example, [ListItem](../common/controls/ListItem.qml) leaves the height of
  a standard row to the host. [Button](../common/controls/Button.qml)
  and [TextBox](../common/controls/TextBox.qml) use the same height for
  the chosen preview variant. A theme cannot redefine hit testing.
- **Motion.** The [policy](../common/src/velaconf.h) clamps the duration
  multiplier to 0.5–3. With effects off, the durations resolve to 100 ms
  and `motion` becomes zero. Use `Spatial` for position and scale and
  `Eased` for opacity. Spatial curve coordinates can overshoot.
  The attention interval is independent of the duration multiplier.
- **Materials.** Shadow offsets and blur radii use logical pixels.
  Opacity and the interaction layers are fractions from zero to one.
  `acrylic` reports process capability. Use `Theme.panel(window, tint)`
  to apply that window's readiness and choose an opaque fallback.

| Family | Roles in 0.3 | Regression check |
|---|---|---|
| Color and material | Text, secondary text, focus, selection, accent, warning, destructive action, surface, overlay and inactive window roles. Resolve content and background together. | Check contrast in each state and change the accent under an open dialog. Keep shell and app light modes independent. |
| Spacing and shape | Named insets, gaps, hit areas, row heights, strokes, nested radii, elevation and space for shadows. Use logical units for layout. | Resize a grouped list while hiding the middle or end row. Keep the exposed corners, focus outline and pointer targets correct. |
| Typography | Caption, body, large body, subtitle, title and label weights. Define line height, wrapping, elision and growth for each use. | Change the font family and text size with a text field focused. Keep its selection and preedit, and keep the dialog buttons reachable. |
| Iconography | Sizes and alignment for inline, command, navigation and status icons. Define symbolic, on-accent, full-color and missing-icon treatment. | Switch icon themes while scrolling and move the window across scale factors. Keep the label, optical alignment and accessible name. |
| Motion and effects | State changes, spatial transitions, durations, curves, reduced motion, shadow, opacity and blur fallback. | Reverse a panel mid-entry, toggle effects and remove blur support. Check completion count, focus, hit regions and final pixels. |

Record the foreground, resolved background and required contrast for
each tested state. Keep at least 3:1 for [accent text on its fill](../common/tests/tst_readable.qml)
and 4.5:1 for [content on its tonal role](../common/tests/tst_expressive.qml),
including theme overrides. Test translucent surfaces over light and
dark content and repeat with the opaque fallback.

Expand the [generated token registry](../common/CMakeLists.txt) only for
new theme inputs. Check the [surface keys](../common/controls/surface-tokens.txt)
against [Styles.qml](../shell/qml/Styles.qml) in both directions. Keep
control, motion and shell variants independently selectable. A live
change must reach open menus and recycled delegates, including a delegate
first shown after the change. Gallery previews leave the session untouched.

### Live theme changes in 0.3

Give each process a consistent set of resolved roles. Have
[Appearance](../common/src/appearance.cpp) validate a candidate using
the current inheritance, diagnostics and per-key fallback rules. Publish
the complete set as one immutable generation to its QML engines. On a
failed load keep the last usable generation, or use built-in defaults
on first launch. A delayed icon or preview update from an older
generation must never replace a newer result.

With a menu and dialog open, switch themes twice, edit the inherited
style and use Undo in Settings. Delay the first icon refresh and inject
a rejected candidate. Verify that each process shows coherent values,
that the shell, decorations and apps converge on the latest valid look
in their respective modes and that focus and edits survive. Retry after
correcting the file without restarting the session.

Vela 0.3 keeps one-click selection and Undo. The
[longer-term plan](theme-system.md#runtime-architecture-planned-final-form)
covers a common generation across processes, coordinated rollback and
a timed desktop preview that can revert even if Settings stops responding.
Track their integration and failure tests separately from the toolkit.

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

The shell and the QML window use [one material resolver](../common/src/windowmaterial.h)
for app mode, theme overrides, tonal surface and active and inactive Mica.
The shell sends resolved `theme`, `mica` and scoped `blur-look` values.
The compositor owns title text, hit testing, window animation and presentation.

The [compositor](../compositor/src/decoration.c) selects title and button
glyph colors by app mode and activation. For each state, the shell checks
the background against those [foregrounds](../common/src/decorationpalette.h).
The [minimum measured contrast](visual-coherence.md) is the lower of the
two built-in looks at rest and over the hover fill. A dark mode override
such as `dark.background=#ffffff` falls back to
[standard Mica](../common/src/mica.h) on the bar.
Leave the app's background override intact. Test both activation states
with that theme and with `light.background=#000000`. Repeat with
`surfaceBase` overrides in Expressive. Check the title and
button glyphs at rest and over their hover fills, including Close.
Verify that a readable override survives and keep the
[test that changing Mica alone leaves glyphs unchanged](../tests/functional/test_decorations.py).

Keep [shared-value checks](../scripts/check-shared-values.py) for the
duration scale, curve, title button hover and prompt fade. For each new
value shared with C, specify units and fallback. Generate C constants
and Qt data from a common input where that removes duplication. Compare
both consumers before retiring an equality check. The compositor must
never load QML or parse theme packages.

## Build a developer gallery

The [gallery](../toolkit/gallery/CMakeLists.txt) and its
[interactive tests](../toolkit/gallery/tests/tst_gallery.qml) share one
static module. From the standalone build below, try these commands in
a private graphical session with Vulkan and `dbus-daemon` available.

```sh
build-toolkit/gallery/vela-gallery --case controls
build-toolkit/gallery/vela-gallery --shell --compact --case menus
ctest --test-dir build-toolkit -R toolkit-gallery --output-on-failure
```

The [launcher](../toolkit/gallery/src/main.cpp) creates its own bus,
home and XDG directories. `--shell` selects the system UI appearance in
a separate process. The default uses Apps. The two settings have opposite
colors to catch a read from the wrong one. The guide, focus order and
last action belong to the selected case. **Source** shows its embedded
QML. **Reset** or Ctrl+R recreates that case, keeping the chosen look.
F6 focuses the first control, F7 changes text size and F8 switches
between English and Italian, including under a dialog. Use the sidebar
for colors, control and motion variants, effects and direction. In compact
windows, open the sidebar with the menu button. None of these targets is
installed.

| `--case` | Implementation and checks |
|---|---|
| `text` | [Text roles, icon metrics and focus](../toolkit/gallery/qml/TextExample.qml) |
| `controls` | [Button, switch, editing, continuous slider previews and discrete commits](../toolkit/gallery/qml/ControlExample.qml) |
| `navigation` | [Commands, overflow, history and breadcrumbs](../toolkit/gallery/qml/NavigationExample.qml) |
| `sheets` | [Table and tree](../toolkit/gallery/qml/SheetExample.qml) with a [virtual model](../common/tests/sheet.h) shared with the wheel tests |
| `menus` | [Duplicate reports, pins and nested menus](../toolkit/gallery/qml/MenuExample.qml) with F3 and F4 for live visibility |
| `dialog` | [Long form](../toolkit/gallery/qml/DialogExample.qml) with focus recovery during retranslation and relayout |
| `service` | Settings owns the [row](../settings/tests/gallery/ServiceExample.qml) and [fake service](../settings/tests/gallery/fakeservice.h) using the production request state machine |
| `feedback` | [Loading, empty, error and retry](../toolkit/gallery/qml/FeedbackExample.qml) |

The Qt Quick runner and gallery use the same fixtures, including
the private service model. Use these paths for manual verification.

| Example | What to try | Expected result |
|---|---|---|
| Text, icons and focus | Change font size, accent, direction and scale while navigating. | Text wraps or elides as specified. Icons stay aligned. Focus remains visible. |
| Control states | Exercise buttons, fields, switches, sliders and list items by pointer and keyboard. | Show rest, hover, pressed, disabled, checked and focused states where applicable. Activate discrete commands once. Preserve continuous slider updates and a single final commit for callers that save on release. |
| Navigation and commands | Narrow a page until its commands overflow, then go Back. | The focused command stays reachable. Selection and history survive the layout change. |
| Table and tree | [Scroll on both axes](#scrolling-in-tables-and-trees), sort and collapse a branch. | Wheel travel is consistent. The view preserves selection by key and keeps focus visible. |
| Long, nested menu | Cross rows diagonally, switch to the keyboard, filter a list with duplicate labels, hide a parent, unpin the last visible item. | The child stays reachable. Selection follows the target. Invalid levels close. The next click after dismissal reaches the underlying view. |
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

[VelaToolkit.cmake](../cmake/VelaToolkit.cmake) and the
[standalone project](../toolkit/CMakeLists.txt) use the same static
module as the desktop. To build just the toolkit from the checkout:

```sh
cmake -S toolkit -B build-toolkit -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-toolkit
ctest --test-dir build-toolkit --output-on-failure
```

Use CMake 3.22, a C compiler and C++20, Qt 6.7 or later (Core, DBus, Gui,
Qml, Quick, QuickControls2, QuickTest, Svg, WaylandClient and LinguistTools), pkg-config, Wayland
client headers, wayland-scanner and the wayland-protocols package with
`staging/ext-background-effect/ext-background-effect-v1.xml`. Keep the
[discovery protocol](../protocols/vela-surface-discovery-v1.xml) in the
tree. The import tests use Python 3 and the toolchain's nm and readelf. The gallery starts a private session bus using `dbus-daemon`.

On Qt 6.7 and 6.8, the toolkit uses a
[blurred mask](../common/controls/compat/RectangularShadow.qml) for
rounded shadows. It reduces the mask resolution for large blur radii
and keeps offsets in window coordinates. Qt 6.9 and newer use the
built-in `RectangularShadow`. Both paths use Vulkan. Check the
[Wayland surface lifetime](vulkan-device-loss.md#qt-quick-windows-across-a-restart)
on the older versions too. Standalone applications do not need the
desktop's LayerShellQt dependency.

In [Files](../explorer/qml/IconView.qml), the grid must show each
file's selection before the first frame after a jump. On Qt 6.7.2
and 6.8.2, selected cells briefly looked unselected. A Qt 6.7.2
trace showed a cell changing from file 137 to 250 without the
usual `pooled` and `reused` signals. A fade from the previous file
left the new selection invisible. Keep the pool handlers and suspend
fades on an index change outside the pool until the new roles have
arrived. The [view test](../explorer/tests/tst_views.qml) checks
colors immediately after layout, including jumps beyond both caches,
then verifies that animations resume.

For the built-in shadow, both [the strips](../common/controls/Shadow.qml)
and the [authorization prompt](../polkit/prompt/qml/Dialog.qml) call
`Effects.ownShadowMaterial` as soon as the loader finishes. Only call
this on a new shadow with its default
[material](https://doc.qt.io/qt-6/qml-qtquick-effects-rectangularshadow.html#material-prop).
On Qt 6.12.1 the effect can have a visual parent and no QObject owner.
The helper supplies the missing owner and leaves the visual tree, a
previous owner and the older mask implementation alone. Deferring the
check until the first frame misses shadows discarded before mapping.

On RADV, opening and closing the Files menu and a submenu 20 times
left all 160 default materials alive after two collections. With the
ownership change, a lifetime probe counted 544 destructions for 544
materials in 68 cycles. [The regression test](../common/tests/tst_shadow.qml)
also unloads a strip three times before it has a window. This keeps the
analytic shader and the existing clipping.

Include the module and call `vela_add_toolkit()` once in a standalone
project. Link `Vela::Controls`, import `Vela.Controls` from QML and use
`Q_IMPORT_QML_PLUGIN(Vela_ControlsPlugin)` in C++. For tooling, pass
`${PROJECT_BINARY_DIR}/common` as the QML import path. Call
`vela_configure_qml(target)` for each application. It keeps sources
and bytecode embedded without private native bindings. Register the
application's catalogs with [vela_add_translations](../cmake/VelaTranslations.cmake),
then call `vela_write_languages()`. The normal build generates its
picker before adding any developer tools. No audio, Bluetooth, updates,
shell, compositor or desktop application target enters the standalone
build. This is an in-tree interface for 0.3.

Keep [translations](development.md#translations) in each application's
catalogs. Include `vela-controls` in `SOURCE_TARGETS` as Settings,
Files, the shell and the prompt do. Check extraction on copies of each affected catalog and verify
the embedded translations with Italian and a partially translated
locale. Provide English plural forms in every consumer that needs them.

Check the compiled dependency graph, generated resources, QML imports
and runtime context properties in a clean build. Require zero edges
from the toolkit into `shell/src`, `shell/qml`, Settings or Files. Check
that a missing application context object cannot prevent a standard
control from loading. Supply application-specific policy such as menu
visibility as data, with a default for a fresh consumer.

The [Bluetooth](../common/bluetooth/CMakeLists.txt) and
[updates](../common/updates/CMakeLists.txt) clients use
[Requested](../common/src/requested.h) from common. The helper needs
only Qt Core. The clients remain independent of Qt Quick.
Track app catalogues, file operations and other
[domain libraries](../shell/CMakeLists.txt) separately. Existing applications
can still use them without making them toolkit dependencies.

### Application, engine and window lifetimes

[Application](../common/src/controls.h) provides setup shared by
[Settings](../settings/src/main.cpp) and [Files](../explorer/src/main.cpp).
Call `Application::start(catalog)` after creating the GUI application.
Call `attach(engine, iconPaths)` before loading QML and connect icon path
changes to the returned appearance provider. The catalogue, thumbnail
generation, launch policy and model ownership stay with the program.
`loadWindow(engine, uri, type)` expects a hidden
[AppWindow](../common/controls/AppWindow.qml) and returns null on failure.
It installs the Vulkan check and registers discovery before the host
calls `show()`. [Engine and window tests](../common/tests/windows_test.cpp)
exercise repeated installation, language changes and independent lifetimes.

| Lifetime | Contract |
|---|---|
| Process | Call [configureApplication()](../common/src/renderingpolicy.h) before constructing `QGuiApplication`. Then install the application's translators and language watcher once. Keep one default locale and one appearance provider per process. Use Shell mode for the shell and prompt, Apps for Settings and Files. |
| QML engine | Before loading content, register each image provider once and subscribe to language changes. Retranslate each live engine once per change. Disconnect callbacks on teardown. Fail cleanly if the root cannot load. |
| Window | Track activation, output scale, native role, modal scope and focus return independently. Each AppWindow selects its own active or inactive background, even in a shared engine. |
| View and delegate | Keep selection in the model or view. Clear hover, transient animation and pending work on reuse. A queued action must validate the surviving owner and target. |

Change language with two windows open. Destroy the engine, change
language again and recreate both windows in a new engine. Verify they
start in the new language and follow the next change. The old engine
must receive no callback and the process must keep one language watcher.

Preserve startup order. Files starts its application scan and calls
`watchAndReload()` after the first swap. Settings starts the appearance
watch early and defers separate external watchers to the first swap or
the 100 ms fallback. Change the theme and hidden entries during startup.
Verify that each program observes the change once settled. Test closure
before the first frame and a normal exit. Keep synchronous I/O and process
launches out of input and animation paths.

A temporary hide can be part of [Wayland recovery](vulkan-device-loss.md#qt-quick-windows-across-a-restart).
Keep documents alive across a hide. Release borrowed protocol objects on
`displayLost` and reacquire them on `displayRestored`. Use `loadWindow`
for each independent document root so that the application can retire
its Vulkan swapchain before Qt resets the connection.

### Effects belong to the window

[BackgroundEffects](../common/src/backgroundeffects.h) reports a process
capability. A particular window can still lose its surface match.
`Effects.forWindow(window).ready` reports readiness for the current showing. Keep
[Files opaque](../explorer/qml/Main.qml) and let [Settings](../settings/qml/Main.qml)
request glass when its theme calls for it.

1. Register the window before showing it. Start opaque inside the panels
   and keep the space outside transparent. Compute the desired region
   from the requested material and geometry independently of the fallback
   color, so recovery can still request blur.
2. Track windows sharing a [discovery key](../protocols/vela-surface-discovery-v1.xml)
   on each connection. All `xdg_toplevel` roles share one key. Layers use their
   scope and requested output. A watch for B can arrive before B's role
   and [return A's surface](../compositor/src/discovery.c). Require one
   local owner and a fresh, unique match for its current showing. If
   ownership is uncertain, stay opaque. Keep at most one
   [effect per surface](../compositor/src/scene/effects.c).
   Bind the effect to the [borrowed surface](../common/src/surfacewatch.h)
   only during `ready` dispatch. Apply the latest region, including an
   explicit clear. Enable translucency when the effect is ready for that
   commit.
3. On ambiguity, loss, hide or removal of blur support, revoke effect
   readiness and release the effect. A change in blur support alone leaves
   the shared surface watch active. On loss of the association, invalidate
   the match for every consumer and discard stale replies even if the
   window stayed visible. Renew the surviving owner's watch after loss.
   Replay the latest region once the match and blur support are available.

Exercise the other consumers with blur disabled. When a match is valid,
[notification activation](../shell/src/notificationactivation.cpp) must
still request a token synchronously during the click. Dismiss the popup
immediately and verify that the application comes forward. With discovery
pending, retain the original click's seat and serial. Deliver a late
match, then repeat with the popup hidden or the seat changed before
delivery. Never use a later click or a replacement surface for that request.

Lose the match for one of two taskbars, move a button and restore the
match. Verify that [minimize targets](../shell/src/foreigntoplevels.cpp) use the latest
rectangle on that output and remain correct on the other.

With an early watch and a unique match, verify that
[blur precedes the first buffer](../tests/functional/test_shell.py).
Delay discovery until after the first frame and check that the window
starts opaque and recovers. While A animates, start B's watch before
creating its `xdg_toplevel`. Exercise two watches with only A's role
live, then close B before its first frame. Repeat with both roles live
and in reverse order, creating B's role before its watch. Extend the
[discovery tests](../compositor/tests/discovery_test.c) and check a real
client trace for duplicate effects and regions sent to the wrong
surface. Both windows must fall back while ambiguous and a uniquely
matched layer must retain blur. An [unmapped but live role](qt-private-api.md#association-and-ordering)
still counts. Destroy B's role and verify recovery without reopening A.
Repeat after clearing A's region while unmatched and after showing A
on another output. The cleared region must stay empty.

### Layout, actions and input

Compose a window from a navigation pane, page header, command area,
scrollable body and overlay host. Let an app omit any optional slot.
At narrow widths collapse secondary commands into an accessible overflow
menu. Use the same command identity and enabled state in both placements.
Restore focus to a surviving control when resizing changes its placement.
Keep loading, empty and error states inside the page, with an explicit
retry action when the model offers one.

For 0.3, a width binding that calls `FontMetrics.advanceWidth()` reads
the metrics object's `font` explicitly. The method alone leaves the
binding unaware of a change in size or weight. This also matters at
startup, when the first layout can run before the title font is ready.
The [header test](../settings/tests/tst_pageheader.qml) checks the first
title at a fixed width. The [live theme test](../common/tests/tst_livelook.qml)
keeps a menu open while its labels grow and shrink.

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

[NavigationShortcuts](../common/controls/NavigationShortcuts.qml) registers
one handler for a window. Bind `scope` to the active tab when a window
contains more than one view. Applications using `Application::start` opt
in per window. Other hosts retain the old process-wide mouse filter until
they migrate. The [dispatcher](../common/src/navigationbuttons.cpp)
records the window and the generation of its input route on press.
Activation may follow the press. Changing tabs, disabling navigation,
opening an overlay, hiding or losing focus invalidates queued commands.

Bind window shortcuts to `!inputBlocked`. [Dialog](../common/controls/Dialog.qml)
and [MenuStack](../common/controls/MenuStack.qml) hold the route through
dismissal, including a reversed exit. A dialog emits `chosen(value)` on
acceptance, and `dismissed()` only once it has actually closed. Set
`fallbackFocus` to a stable item for hosts with recyclable openers.
The [conflict test](../explorer/tests/tst_conflicts.qml) uses the real
Files window, a fake service and both keyboard and accessibility actions.

#### Scrolling in tables and trees

The [scroll check](../scripts/check-qml-scroll.py) requires a
[`WheelScroll`](../common/controls/WheelScroll.qml) in each `TableView`
and `TreeView`, including the gallery and reference application. Both use
the existing Flickable handler on both axes. The [large model
tests](../common/tests/tst_sheets.qml) compare bursts and spaced notches
over 10,000 rows and 100 columns, reversal, synthetic touchpad events
and handoff to an enclosing view at the boundary. The [static regression
test](../scripts/tests/test_check_qml_scroll.py) rejects either view
without its own handler in either tool.

#### Who receives an input event

Track the window that received the press and its topmost input scope.
If the press activates that window, wait for activation before dispatch.
Within that scope, let a composing input method handle its keys first,
then the focused editor's text commands. Route remaining commands once
to the active view and then, if unhandled, to the window. An open menu
or modal blocks shortcuts and navigation behind it. Escape dismisses
one level. A press that dismisses an overlay ends there.

Recheck the window, scope, command owner, enabled state and target on
queued delivery. Cancel pending navigation if its tab or scope has
changed. A menu action accepted before dismissal keeps its captured
target under the [command rules](#commands-whose-targets-can-change).
With [Files shortcuts](../explorer/qml/Main.qml), try mouse Back,
Alt+Left, Ctrl+Tab and Ctrl+W during a modal and its exit animation.
The [dialog](../common/controls/Dialog.qml) can emit `chosen` before
it finishes closing. Block input to the underlying view until the last
modal finishes closing. If the opener disappeared, return focus to the
nearest surviving owner unless a newer overlay already holds it.

[OverlayScope](../common/controls/OverlayScope.qml) records the return
path when one dialog opens over another. Give menus and dialogs in the
same layer a common parent and leave their stacking order to the scope.
The [window route](../common/src/navigationbuttons.cpp) rejects external
drops through a modal, including a drag that began before it opened.
Only a focused shortcut recorder inside the top dialog can take Tab
instead of moving focus. An [AnswerButton](../common/controls/AnswerButton.qml)
pairs its press with a request identity, so a mouse release after an
answer from the keyboard cannot confirm the next question. The
[Rename tests](../explorer/tests/tst_rename.qml) also cover a failed
rename, a competing error and the return to text editing.

Queue two [Files transfers](../explorer/src/fileops.cpp) with one file
conflict each, using fake operations. Have `resolveConflict` emit the
second conflict synchronously inside [`chosen`](../explorer/qml/Main.qml).
Reopening the same dialog makes [PanelMotion](../common/controls/PanelMotion.qml)
reverse the exit without emitting `closed`. Hold Enter on **Replace**. Verify
one replacement. The second prompt must show the next file's name and
hold focus. Key repeats and release must leave it unanswered. Cancel with
a fresh press of Escape and verify that focus and navigation return once
the dialog closes. Repeat with an assistive action. Each activation
must answer only the prompt that received it.

Share overflow layout and command identity across two focus models.
In Files, [tool buttons](../common/controls/ToolButton.qml) take Tab focus.
In [Start](start-menu.md#8-keyboard-and-accessibility), the search field
keeps focus and the footer tracks and announces a logical selection.
Move the selected shortcut into overflow and back. Check its announced
name and position, keep typing directed to search and let the input
method consume arrows and Enter while composing. Verify that neither
the shortcut nor Power activates during composition.

#### Accessible controls and protected fields

Expose the name, role, state, actions and applicable value to screen
readers. Verify that a menu reports its selected entry and expanded
submenus and that a jump list pin is reachable without hovering. Test
both the accessible action and the keyboard path for a single activation.

[Settings](../settings/qml/Main.qml) creates its password manager
prompt and its Undo bar on first use and keeps them for the life of
that window. A pointer shield alone lets a screen reader activate
controls behind it. While the prompt is visible, disable the navigation
and content panes, including a pending Undo action. Re-enable them
before restoring focus. The [startup tests](../settings/tests/tst_startupoverlays.qml)
exercise login and forwarded requests with fake providers. Dismissing
the prompt must leave the provisional choice unconfirmed.

For a protected [text field](../common/controls/TextBox.qml), expose
the prompt and protected state. Keep the secret out of accessible
values, copy and cut operations, predictions, logs and gallery feedback.
In the [mock polkit dialog](polkit-agent.md#62-the-dialog), use synthetic
input, render external messages as plain text and deliver one response
per accepted prompt. Clear both the text and any uncommitted composition
on retry, identity or echo-mode change, cancellation and completion.
Verify that a new plain-text prompt cannot reveal the previous answer.

[TextBox](../common/controls/TextBox.qml) and the Wi-Fi editor use
[InputPrivacy](../common/src/inputprivacy.cpp) on concealed fields.
For a batched input-method event, keep the geometry and editor state,
report a hidden, sensitive, non-predictive purpose and give positions
relative to an empty editing context. The input method still delivers
composition and commits. Never rely on the QML hints property alone.
[Qt Quick 6.12.1](https://github.com/qt/qtdeclarative/blob/v6.12.1/src/quick/items/qquicktextinput.cpp#L1118-L1127)
adjusts the hints it supplies for the password echo mode.

Use [ReplyField](../common/controls/ReplyField.qml) for successive
questions. Call `reset(concealed)` even when the previous input looks
empty. The [prompt tests](../polkit/tests/prompt/tst_prompt.qml)
check the accessible interface, an echo change and the edit history.
The [Bluetooth tests](../settings/tests/tst_bluetoothquestion.qml)
keep a pairing code visible with prediction disabled. Quick Settings
has a [single Wi-Fi draft](../shell/qml/WifiDraft.qml) for the open
network. Rows recreated during a scan can reclaim it only for the same
network. Submitting, switching or closing clears it. A queued
[text menu](../shell/qml/TextMenu.qml) command expires when its field,
selection, composition or echo mode changes.

#### Touch, pen and the on-screen keyboard

Use the [touch and pen guide](touch.md)
for device handling and gestures. In the native Qt path, a long press
opens the same menu as a right click. Try Files, Start, the taskbar
and a desktop icon. Lifting the finger must leave the menu open without
activating a row. A flick scrolls and cancels the press. Suppress hover
tips on touch, allow a tap to reveal grouped taskbar previews and test
switching from pen or touch to keyboard. In tablet mode, verify larger
panel and taskbar targets and spacing through rotation. Cancelling an
active sequence must leave no pressed control or pending command.

Follow the [on-screen keyboard plan](https://github.com/vela-desktop/vela/pull/95).
Report the field purpose, input hints and updated caret rectangle after
scrolling, scaling or changing focus. The keyboard overlays the window.
The compositor moves the window to expose the caret. Avoid compensating
twice. Test docked and floating layouts. A physical key hides a keyboard
opened automatically after a touch or pen press. A keyboard opened by
hand stays open. Check a protected prompt with no key previews or history.
The [input-method tests](../common/tests/tst_inputmethod.qml) use
a mock docked and floating keyboard and real Qt queries. They move
the offscreen window, scroll, transfer focus, scale the form to 125%
and 150% and exercise touch and pen events followed by a physical key.
The keyboard policy is simulated. The optional
[Qt Virtual Keyboard check](testing.md#replacing-a-protected-answer)
also replaces a focused answer with a real in-window panel active.
Real-device integration and compositor placement still need verification
with the input work.

### The reference application

The [travel journal](../toolkit/example/CMakeLists.txt) is built by both
projects. Run `build-toolkit/example/vela-notebook --two` in the test
session. Use `--empty` to start without entries. The tool button below
the list loads sample data and simulates failures. Ctrl+N creates a
second view, Ctrl+F focuses search, Ctrl+S submits and Alt+Left goes
back. Each window has its own search, sort order, draft and navigation
history. The generated list and edits disappear on exit.

Follow [main.cpp](../toolkit/example/src/main.cpp) for startup and
destruction order. The [model](../toolkit/example/src/notebook.cpp)
outlives the engine. Each [window](../toolkit/example/qml/NotebookWindow.qml)
borrows the model and owns a proxy, [list](../toolkit/example/qml/JournalList.qml)
and [editor](../toolkit/example/qml/EntryPage.qml). A write carries
the revision seen by the editor. If a second view has already saved,
the writer can copy its draft or confirm that it wants to use the saved
title. The [Qt Quick scenarios](../toolkit/example/tests/tst_notebook.qml)
deliver results by ticket. The [Wayland test](../tests/functional/test_apps.py)
checks window lifetime and translated titles on Vulkan.

Ship a buildable example in the source tree, separate from the gallery.
Use a deterministic in-memory collection with a list, detail page and
editable title. The example supplies data, translated labels and application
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

Use a controllable asynchronous model so the same example can exercise
failure and recovery without network or disk access.

| Scenario | Required outcome |
|---|---|
| Load an empty collection. Start a refresh, supersede it with another, fail the newer request and retry. Deliver the older result last. | Distinct loading, empty and error states. Retry is keyboard accessible and only the latest result appears. |
| Load 10,000 rows, scroll beyond the first delegates, filter, reorder and resize until commands overflow. | Reused delegates show the right items. Selection follows the item key. A disabled command stays disabled in the bar, menu and keyboard path. |
| Edit a title, submit twice while saving, fail the save and retry. | One request while busy. Keep the draft and focus after failure. One successful write updates both windows. |
| Edit the same record in both windows and commit one revision. | Detect the stale revision in the other window, preserve its draft and offer recovery without overwriting the first edit. |
| Close a view with a request pending, then deliver success or failure after reopening. | The model owns any accepted write. Stale callbacks cannot focus a replacement view, show an unrelated error or repeat a write. |

Keep revisions and conflict resolution in the example's model. Use the
toolkit's documented QML properties, signals and slots for all feedback,
navigation and command state. Run these scenarios in CI for both looks.

## Migration across Vela

Start with the [menus](#move-the-shared-menus) and
[preference rows](#try-preference-rows-in-settings). Then exercise the same
building blocks in these production paths. For each migration list the
old implementation removed, the common source that replaces it, any
local exception and the test that would catch a regression. Rebuild all
consumers at every change to `Vela.Controls`.

| Consumers | Work for 0.3 | What must remain local |
|---|---|---|
| [Settings navigation](../settings/qml/Main.qml) and [Files places](../explorer/qml/NavPane.qml) | Adopt a shared navigation row with an icon, selected state, focus ring and trailing slot. Verify focus and selection through a model reorder. | Settings page routing, Files volumes, middle click, context actions and drop targets. |
| [Page header](../settings/qml/PageHeader.qml) and [address bar](../explorer/qml/AddressBar.qml) | Share breadcrumb layout, accessible activation and overflow. Test a deep path in a narrow window. | Page ancestry, editable paths, tab history and subfolder menus. |
| [Files command bar](../explorer/qml/CommandBar.qml) and [Start shortcuts](../shell/qml/StartMenu.qml) | Share command sizing, identity and overflow. Exercise [both focus models](#who-receives-an-input-event) through a resize and activate the same command once. | Files Tab focus, selection and Recycle Bin actions. Start search focus, logical selection, shortcut order, launch policy and Power. |
| [Quick Settings](../shell/qml/QuickSettings.qml) and [Accessibility](../settings/qml/pages/AccessibilityPage.qml) | Share one accessible toggle interaction for Magnifier, Color filters and Sticky keys. Exercise compact and card layouts with one activation per gesture. | Which area is clickable, secondary descriptions and the clients that apply each change. |
| [Start](../shell/qml/StartMenu.qml), [notification center](../shell/qml/NotificationCenter.qml) and [taskbar](../shell/qml/Taskbar.qml) | Apply the shared text, icon, focus, motion and overlay rules. Change a style while a panel is open and verify keyboard ownership and placement. | Layer windows, output selection, search, task grouping, notification policy and compositor requests. |
| [Files](../explorer/qml/Main.qml) and [Settings](../settings/qml/Main.qml) | Migrate both to the window context and shared setup. Exercise Back, command routing, a scrolling dialog and live appearance changes. | Files tabs and operations, Settings catalogue, persistence and watcher timing. |
| [Bluetooth UI](../common/bluetooth/qml/BluetoothQuestion.qml) and [polkit prompt](../polkit/prompt/qml/Dialog.qml) | Apply shared field, button, typography and accessibility contracts. Test cancellation, long labels and missing effects with fakes. | Service questions, prompt lifetime, authentication and exclusive input. The [lock screen](../lock/CMakeLists.txt) keeps its independent rendering path. |

Apply the same rules to the remaining Qt Quick surfaces. Keep the
[standalone reporter](reporting.md#3-architecture-and-entry-points)
in Qt Widgets. It must start on other desktops without a Vela session
or a shell integration dependency. Record local controls and patterns
in the [inventory](#component-inventory). Remove redundant implementations
as their callers move. If two hosts need different behavior, share only
the part with the same contract. Check that the old and new consumers
can run together before removing compatibility code.

### Move the shared menus

[MenuStack.qml](../common/controls/MenuStack.qml) belongs to `Vela.Controls`.
[MenuPanel.qml](../common/controls/MenuPanel.qml) and the
[filter](../common/controls/menufilter.js) are private. The stack exposes
`open(entries, x, y, options)`, opening and closing signals, fill and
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

#### Checking the module boundary

[Files](../explorer/CMakeLists.txt) and the [shell](../shell/CMakeLists.txt)
consume a single [module](../common/CMakeLists.txt). Files has no
`shell/qml` source paths. The [stack](../common/tests/tst_menustack.qml)
tests check the public import. The [panel](../common/tests/tst_menupanel.qml)
and [Expressive](../common/tests/expressive/tst_menu.qml) tests exercise it
through the stack. The [filter tests](../common/tests/tst_menufilter.qml)
load the JavaScript from the module's resources. Keep window, target,
focus and translation tests with the hosts.

#### Keep behavior changes separate

Give each actionable entry a stable identity within its parent, separate
from the visibility key and translated label. [MenuPanel](../common/controls/MenuPanel.qml)
tracks the command ID or original action, even after filtering. Pin `A/report.pdf`
and `B/report.pdf` in one [jump list](../shell/qml/Taskbar.qml). Both
display `report.pdf` and use `taskbar.pinned`. Select B and hide an
unrelated entry. The previous text lookup selected A. Enter must open B
once, including after reordering the two entries. Remove B or make its
identity ambiguous and verify that selection clears and Enter does nothing.

Change language while a submenu is open. Rebuild labels, mnemonics and
accessible names in every open level using the original targets. Check
the new text and access keys without reopening the menu. Change the
underlying view's selection and activate the original target once.

[Icon rows](../common/controls/menufilter.js) expand for keyboard access
even after a menu opened from another device. Open a file's menu with the mouse, hover over
**Open with** and use the arrow keys to reach Copy before the hover timer
fires. Wait past 400 ms and verify that the submenu stays closed and
focus stays on Copy. Activate it once. Repeat the keyboard path after
opening by touch.

#### Commands whose targets can change

The shared stack delivers a command to its owner. The owner checks
the captured target again where it applies the command. Test changes
both while the menu is open and after the click, during queued delivery.

| Action | Change during the test | Required outcome |
|---|---|---|
| Close, rename or reorder a desktop in [Task View](../shell/qml/TaskView.qml), or move a window from [Alt+Space](../shell/qml/Menus.qml) | Target B in A, B, C. Remove A or reorder the desktops, including two with the same name. | Act on B or cancel. [Workspace commands](../shell/src/workspaces.cpp) carry an `@id` string to the [compositor](../compositor/src/command_parse.c). Existing index-based commands keep their meaning. |
| Undo in the [Files menu](../explorer/qml/TabPage.qml) | Open on operation A. Let transfer B complete, even with the same label, or change the pending trash queue. | Bind the command to the offered undo step. If it is no longer the next step, cancel without popping either one. A fresh Ctrl+Z in the file view still follows the current [undo order](../explorer/src/fileops.cpp). |
| Duplicate, move or close a [Files tab](../explorer/qml/Main.qml) | Rebuild the tab delegates, reorder the tabs or close the target. | Resolve the original tab by identity or cancel. A replacement delegate at the same index cannot receive the action. For Close other tabs, preserve the original tab or cancel if it is gone. |

Capture the destination directory when opening New, Paste or Paste
shortcut. [TabPage](../explorer/qml/TabPage.qml) captures the directory
identity with the originating page. A worker can pin an open directory
for the operation. The [Files menu tests](../explorer/tests/tst_tabmenus.qml)
use fake operations. Open in folder A, then navigate to B or switch
tabs. Test this both before activation and between dismissal and queued
delivery. An accepted command must run once in A if the owner and
destination remain valid. Destroy the tab or remove A and verify
cancellation. Require zero operations in B.

Open the **same directory in two tabs** with different selections.
The [created signal](../explorer/src/fileops.h) carries a path, rename
flag, request ID and published entry identity. Both tabs can refresh.
Only the view expecting that request can select the entry and start
inline rename. A replacement at the same path cannot inherit the edit. Complete a paste or creation after switching tabs, navigating
away or closing and reopening the original tab. Preserve the other
tab's selection and editor. With the original view still active, select
the new item once and start renaming only when requested.

In 0.3 the tab owns a single [inline editor](../explorer/qml/TabPage.qml).
A row supplies its position. A large batch of interleaved results can
replace the row while a name is being typed. Keeping the input alive
preserves the draft, selection and undo history without submitting on
focus loss. The [layout tests](../explorer/tests/tst_renamelayout.qml)
require the editor to follow the same entry in all four views.
The [model](../explorer/src/foldermodel.cpp) updates its current row
inside a row change and notifies the view after the insertion or removal
has finished. An early notification could give two delegates the same
file path at different indexes. A replacement cancels the edit and a
late command cannot change its target.

[ViewPosition](../explorer/qml/ViewPosition.qml) keeps the offset from
the view's origin through a sort or a bulk merge. The origin can move
when a file appears above a scrolled folder. A new search or folder
clears the pending restore. Bringing an item into view after Paste also
takes priority, even when the new entries require a model reset.

#### Confirming a permanent deletion

Keep the identity of each item from the original selection through
[confirmation](../explorer/qml/TabPage.qml) and into the
[Files worker](../explorer/src/fileops.cpp). A matching path at the
time of the click cannot establish what the worker will remove. Files
owns this check. Revalidate each item at confirmation and again in the
worker at removal. Reject a changed or uncertain target and report the
outcome per item, including partial completion and cancellation.

First use fake operations to replace an item before confirmation and
verify that Files queues no deletion for the replacement.
Then extend the [Files operation tests](../explorer/tests/transfers.cpp)
in a private temporary directory. Pause the worker after confirmation
and again between two items of a batch. Replace the next item at the
same path, resume and verify the replacement and its contents survive.
Repeat with an unchanged item to verify a single deletion, then cancel
mid-batch and check that remaining items stay untouched. Keep this
behavior change separate from the QML move.

#### Copy from the active view

Use Copy in Files to verify the command model. The toolbar follows the
active selection while the menu keeps its opening target. Share metadata
where it agrees and route shortcuts once per active view. Extend the
[button test](../explorer/tests/tst_toolbutton.qml) to count model calls.
Require one for click, Space, Return, keypad Enter and Ctrl+C in the
file view. Require zero file copies on Home, This PC and during text
editing with a retained folder selection. Both Enter keys use the same
[command](../common/controls/Command.qml) as a click. A single input
must never trigger both the action and a second activation handler.

### Try preference rows in Settings

The baseline had 133 imports of `Vela.Controls` in 138 QML files under
`shell/qml`, `settings/qml` and `explorer/qml`. Settings had 45 inline
switches and 44 inline choices in card trailing slots. The migration
uses [SwitchRow](../settings/qml/SwitchRow.qml) and
[ChoiceRow](../settings/qml/ChoiceRow.qml) on six pages. Accessibility,
Bluetooth, Mouse, Power, Taskbar and Touchpad together use 37 rows.
The counts after the migration are 137 imports in 148 files, 22 inline
switches and 31 inline choices including the row implementations. The six pages use
23 switch rows and 14 choice rows.

```sh
git ls-files 'shell/qml/*.qml' 'settings/qml/*.qml' 'explorer/qml/*.qml' | wc -l
git grep -l '^import Vela\.Controls' -- 'shell/qml/*.qml' 'settings/qml/*.qml' 'explorer/qml/*.qml' | wc -l
git grep -h 'trailing: Switch {' -- 'settings/qml/*.qml' | wc -l
git grep -h 'trailing: Choice {' -- 'settings/qml/*.qml' | wc -l
```

The two rows compose [Card](../settings/qml/Card.qml)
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
   and the changing Bluetooth adapter list. Both use [Choice](../common/controls/Choice.qml).
   The picker holds its open list steady. It resolves a captured key
   against the live model on activation.
   Reorder and remove adapters between those events. Select the original
   address once or cancel. For an index-only model, cancel on a revision change.

Preserve [Bluetooth's refusal handling](../common/bluetooth/bluetooth.cpp).
[Requested](../common/src/requested.h) distinguishes a pending request from
a refusal that can still explain what happened. After timeout the switch
shows the actual value. A late refusal of that last request can still
explain why it went back. Suppress errors from superseded requests,
requests confirmed while pending and previous service owners. This
supersedes the original proposal to ignore every reply after timeout.

Scope power feedback to the adapter in use. In the fake service, hold
`SetPowered` for A, then select B or unplug A without restarting the
service. Show B's reported value immediately, even when both adapters
started in the same state. A late reply for A must leave B's value,
pending request and error unchanged. Repeat after switching back to A.
Keep the [platform unblock case](bluetooth.md#63-operations) working
when the first adapter appears after a request made with none present.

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

In CI, configure the [reference application](#the-reference-application)
in an empty build directory with only the documented dependencies.
Exercise the [dependency boundary](#build-and-dependency-boundary)
by building and running it without a desktop build tree or installed
Vela modules. Also run the gallery fixtures in CI.

Separately, use a [clean desktop build](development.md#build) with
tools, compositor, shell, updater and polkit enabled and
`dbus-run-session` available. Rebuild all consumers of `Vela.Controls`,
including the prompt. Run the [Qt checks](ci-lanes.md) and
[static checks](static-checks.md). For the focused runs below, compare
the registered tests with the expected suites and report missing and
skipped cases separately. Check the tray, taskbar model, Bluetooth and
update clients in particular, since their registration is conditional.

```sh
cmake --build build --target all_qmllint
views='^(controls|shell-controls|shell-taskbar|settings-controls|files-views)(-|$)'
menus='^(shell-taskbarmodel|shell-tray|shell-appearance-effects|shell-notification-activation|context-menu-keys|qml-motion|shared-values)$'
files='^(files-copies|files-foldermodel)$'
clients='^(bluetooth-client|updates-client|shell-requested-switches|settings-preferences)$'
platform='^(compositor[.]discovery|navigation-buttons|wheelscroller|dates|shell-themefile|shell-icon-provider|text-rendering-rhi)$'
suites="$views|$menus|$files|$clients|$platform|-qt-imports$"
ctest --test-dir build -N -R "$suites"
ctest --test-dir build --no-tests=error --output-on-failure -R "$suites"
```

Use the [headless harness](testing.md#headless-functional-harness) with
a private bus and isolated configuration, cache, data and state. Verify
the test Wayland display on each invocation. Use the mock polkit harness.
Extend `functional-apps` for real menus and navigation. Exercise
`functional-shell` and `functional-shell-taskbar` for input ownership.
Run [`functional-shell-notification-activation`](../tests/functional/test_shell_notification_activation.py)
for activation from popups and the notification center with Wayland
and X11 clients. Repeat after changing outputs and with blur unavailable.
Check the [shell look](../tests/functional/test_shell_look.py),
[decoration](../tests/functional/test_decorations.py), [layer](../tests/functional/test_layers.py)
and [animation](../tests/functional/test_animation.py) suites for the
final result. The [RHI text test](testing.md#qt-quick-text-rendering)
requires Qt 6.6 or newer. Report an unavailable Vulkan instance (exit 77)
as a skip in CTest. A pass with lavapipe cannot establish hardware
presentation behavior.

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

Pin the `main` commit before the first implementation change as the
baseline for the series. It already includes the shared menu stack.
Compare each change with its immediate base, then compare the complete
migration with the pinned baseline. Apply the limits below to both
comparisons so small regressions cannot accumulate unnoticed. Record
both commits for each pair and isolate unrelated changes on `main`
before attributing a difference to the toolkit.

Follow the [performance methodology](performance.md). Count production
lines once per file across old and new paths, including wrappers and adapters.
Show QML, JavaScript and C++ separately. Report build files, tests, gallery
and documentation separately. Moving the menu can remove a dependency
even if it saves zero lines. Report how many production consumers use
each pattern, which dependencies disappeared and which local exceptions
remain. A new import alone says little about reuse.

Use identical Release flags, compiler, CPU target, Qt, hardware, driver,
backend, theme, scale, refresh rate and power source. For each host and
configuration, alternate at least five paired runs with a fresh process
per run. Repeat under the same competing load. Keep entries and input
timing fixed.

Measure from input to the first presented frame showing the requested
content. Correlate presentation timestamps with a visible change in the
target region. A mapped layer can still be
[fully transparent](qt-private-api.md#local-measurements-1718-december-2026).
Record client swaps separately. Mark a sample incomplete if the harness
cannot identify the frame. Time the root menu and submenu separately.
Use click or key activation to exclude the intentional hover delay.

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

Also scroll a large folder in [Details view](../explorer/qml/DetailsView.qml)
with delegate reuse, resize Files through the command bar's overflow
threshold, drag a Settings slider backed by a fake provider and reverse
Start during entry. Keep the model, window sizes, gesture distance,
duration and reversal point identical. Compare the median of per-run p95 input
latencies and frame intervals during motion. Record CPU time per sequence,
GPU time where available and any redraws after settling.

Use these proposed limits per host and configuration. Keep stricter
limits from the relevant subsystem.

- For Settings and Files, measure process start to first visible content.
  Run separately with an empty private XDG cache and with one primed by
  the same build. Keep each median within one refresh period of baseline.
  Inspect the first frame for unstyled content, missing icons and
  incorrect opacity.
- Preserve the [Start budgets](start-menu.md#91-budgets). Super to the
  first visible frame must be no slower than baseline. At 180 Hz, show
  search results on the next frame after each key with no missed refresh.
- Allow at most one extra refresh period per other latency metric at a
  fixed rate. Require zero lost or double actions, no repeatable increase
  in missed refreshes or p95 frame intervals during motion and no new
  recurring redraws at idle. Report VRR separately.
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

Keep raw samples, failed openings, valid counts and variation between
runs. Repeat noisy comparisons and report inconclusive results. The
[0.3 measurements](toolkit-measurements.md) give the revisions and
results for the [repeated openings](toolkit-measurements.md#openings),
[memory](toolkit-measurements.md#memory),
[motion](toolkit-measurements.md#motion) and
[180 Hz searches](toolkit-measurements.md#start-search). They also
identify cases above the proposed limits. Repeat the affected
measurements when changing lifetime or rendering policy.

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
