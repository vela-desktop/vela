# Vela themes: declarative Level 2.5 design

> **Status:** Accepted. **Checked:** 20 November 2026, `215337ef`.
>
> **Remaining:** what "Supported today" does not list: items marked **planned** are not implemented, and the [gate before schema 1 is public](#before-schema-1-is-public) has open items.

Themes and styles reached `main` with #207 and #212 (5 November 2026); #205 and
#206 are superseded, not discarded.

## Product contract

A user installs or selects **one complete look** and receives a consistent,
predictable desktop in one action. They can then override individual
components on each surface's page (Taskbar, Start) without modifying the
installed package. The
default view never requires understanding different toolkit styles or panel
configuration files.

The author supplies **data**, never executable QML, JavaScript, native modules
or install-time scripts. Vela owns and tests every control and shell variant.
No theme may bypass common application models, accessibility, input handling,
or the compositor's frame scheduling.

## Three orthogonal axes

1. **Tokens:** semantic color, spacing, shape, typography, material, and
   motion values. Typed, validated and clamped; accessibility preferences
   retain priority.
2. **Variants:** stable identifiers selecting official Vela implementations
   (for example `taskbar-variant=floating`). The interface contract, not the
   exact QML file structure, is public.
3. **Inheritance:** one parent per package, recursively resolved before
   local overrides, without cycles or paths outside theme roots.

### Supported today

- INI-style `.conf` themes, custom user packages, layered per-surface
  styles, reactive QML tokens, compositor blur values, and built-in layouts.
  A theme is a complete look: it may set any surface's keys (Window Glass
  brings Lowell137's pill taskbar, Start and quick settings this way).
- `schema-version=1` and `inherits=<package-name>`; parent lookup within
  the same package family; maximum depth 16; no cycles.
- Typed registry generated at build time from `Theme.qml` and
  `common/controls/surface-tokens.txt` (`cmake/GenerateThemeTokens.cmake`, verified
  against `Styles.qml` by `shell-themefile`), and an explicit allowlist of
  official variants (`common/src/themefile.cpp`). Unknown keys, wrong value types,
  unknown variants and a style's keys for another surface are skipped, with the
  file, the line and the reason in the log and in Settings.
- User-provided per-surface styles cannot override unrelated surfaces.
- Themes as cards with a picture, applied with one click and undone with
  **Undo** for a few seconds (PR #212); no candidate preview, no Apply.
- Each surface's styles on its own page: the taskbar's and quick settings'
  under Taskbar, the Start menu's under Start.
- Faithful pictures of every theme and style, made by
  `scripts/theme-pictures.py` from the real shell on a headless session with
  neutral data and a stopped clock (the same pictures from every run), each
  theme's in a folder of its own; a theme's picture shows what tells it
  apart (Settings' glass, the taskbar, quick settings). Your own themes fall
  back to the `DesktopPreview` miniature unless you give them pictures in
  `~/.config/vela/themes/screenshots/`.
- No hidden conflicts: a theme's own accent disables the grid in Colors with
  the reason, and a taskbar pill that places its apps itself disables the
  alignment with the reason.
- 22 of the 80 preset files from #205: one of each look; and Vela Expressive's
  Start and notifications surfaces as styles of their own
  (`themes/startmenu/expressive.conf`, `themes/notifications/expressive.conf`).
- Vela ships Vela Official, Vela Floating, Window Glass, Vela Orbit and
  Vela Expressive. The latter takes inspiration from Material 3 Expressive and uses the
  variants below (`controls-`, `motion-`, `quicksettings-`, `startmenu-`,
  `notifications-variant=expressive`, `color-source=wallpaper`).
- Dynamic color: Material's tonal roles (the Tonal Spot scheme of
  `common/color/`, `vela-color`) from the theme's `primary` or the accent in
  use, which may be the wallpaper's color: the theme asks with
  `color-source=wallpaper`, the user chooses in Settings > Colors
  (`appearance/accentSource`); one rule (`common/src/accentsource.h`) for the
  shell, the apps and the lock screen. Colors says, in every state, where the
  accent in use comes from and why the palette is disabled when it is.
- A theme without a picture previews in its own colors: `DesktopPreview`
  draws an expressive theme's miniature with its tonal roles.

The preview is currently **schematic**, not an accurate rendering of every
surface or a full-desktop rollback mechanism.

## Layer resolution

For each semantic property, the intended order is:

```
Vela built-in defaults
  -> inherited theme chain
    -> selected complete theme
      -> explicit per-surface user override
        -> accessibility policy / mandatory platform constraints
```

The selected package is immutable; a per-user override never edits it.
An **unset** property inherits from its parent rather than being confused
with an explicit transparent/zero value.

### Compatibility policy

Existing `theme=<name>` and `taskbar-style=<name>`,
`startmenu-style=<name>`, `notifications-style=<name>` remain valid during
migration. The former defines a complete theme, while the latter are
individual user overrides. New packages can define all surfaces in one file.
The legacy numeric layout switches must keep working but should not be
documented as the public variant API.

Unknown future-schema versions must not activate silently. Missing parents,
unknown variants and malformed numeric or color values need
actionable, localized diagnostics (Settings lists the theme's; a style's are
in the log).

## Official variant contract

Each official variant must define:

- Stable versioned ID, supported property schema, and platform requirements.
- Accessible keyboard, mouse and touch behavior and common data/services.
- Supported fallback when a capability is unavailable (for example blur).
- Consistent performance constraints and an automated functional test.
- Deprecation/migration policy; do not repurpose an existing variant ID.

Rendering implementation details remain private. For example, another Start
menu layout may have its own QML delegate tree, but it must use the same app
data source, launch/search behavior and focus semantics as Vela Default.

### Current draft identifiers

| Key | Surface | IDs |
| --- | --- | --- |
| `taskbar-variant` | Taskbar | `default`, `floating`, `floating-split`, `dock`, `orbit` |
| `quicksettings-variant` | Quick settings | `default`, `glass`, `classic`, `expressive` |
| `notifications-variant` | Notification center | `default`, `expressive` |
| `startmenu-variant` | Start | `default`, `expressive`, `orbit` |
| `controls-variant` | The controls of Vela's apps and shell | `default`, `expressive` |
| `motion-variant` | What moves in Vela's QML (never the compositor's windows) | `default`, `expressive` |
| `color-source` | Where the accent comes from when the user leaves it to the theme | `accent`, `wallpaper` |

The `expressive` shell variants keep the default's data, keyboard,
`PanelMotion` and blur, and replace only the delegates; their functional test
is `ExpressiveShell` in `tests/functional/test_shell_look.py`, which also applies
the two Expressive style files over Vela Official. The expressive identifiers
are independent: each works alone with any value of the others (the
`*-expressive-<piece>` QML suites, [testing](testing.md)); a shell variant
without `controls-variant=expressive` takes the colors of the controls in
use. The others are **initial curated combinations**, not evidence that every
component already has an independent implementation.

### Vela Orbit

On `main`, [Vela Orbit](../themes/vela-orbit.conf) combines two optional
variants. The desktop keeps its wallpaper and both light and dark modes.
The [taskbar](../themes/taskbar/orbit.conf) and [Start](../themes/startmenu/orbit.conf)
styles can also be selected independently. An unset token still inherits.
For example, a style that only changes colors leaves Orbit's layout in place.

The three islands sit at the top by default. In Personalization → Taskbar,
choose Top or Bottom and turn on **Compact Orbit taskbar** to reclaim 20
logical pixels. The two choices are independent. Standard Orbit reserves
64 units with 12 above and below the islands. Compact Orbit reserves 44
with 4 on each side. Both keep the 32-unit buttons. The saved edge and
alignment of other layouts stay intact. The left island shows the
active app and opens Start. The clock stays centered as the tray changes.
The clock and system icons open [one panel](taskbar.md#113-what-opens-from-it) for
notifications, controls, calendar and session actions. Holding Super
reveals the existing numbered app buttons. A narrow output also uses that
strip when the islands would overlap. The Orbit taskbar provides
[Relay](taskbar.md#93-relay-in-vela-orbit) across outputs and desktops.

On the primary bar, an incoming notification takes the center. Hover to
expand it and click the reply field to type when the sender supports
inline replies. The time moves beside the system icons. Volume and brief
launch or completion feedback can take the same space. Ongoing activities
return in order of attention, screen sharing, file transfers and music.
Up to two more remain accessible beside the center, space permitting.
The shell observes existing services and loads the visible controls on
demand. A fullscreen app or an output too narrow for the islands keeps
the ordinary volume indicator. Test concurrent activities and changes
of primary display with the taskbar QML suite.

[Orbit Start](start-menu.md#orbit-overview) loads its overview only while
open. It shares the app catalog, search and launch actions with the other
layouts. Its pins, hidden apps and shortcuts are independent, so organizing
the ring leaves the other layouts alone. The shell asks for one snapshot per visible window, up to six on
the current page. Two readbacks at a time leave capacity for other clients.
Changing pages retires queued work. Orbit can reuse a capture in progress.
Its own captures notify only the current page, so opening Start leaves the
other preview layouts alone. Title changes reuse the images, and an
unavailable preview falls back to the window icon. Below 640 × 416 usable
units the ordinary Start list remains available.

`OrbitShell` in [test_shell_look.py](../tests/functional/test_shell_look.py)
exercises hot switching, mixed styles, multiple outputs, workspaces, search,
keyboard launch and drag handoff. Its seven-window case checks the
compositor's completed, failed and rejected readbacks per page.

## Runtime architecture (planned final form)

- **Theme resolver:** a shared C++ library used by Settings, shell, apps and
  compositor. Resolve and validate once into a versioned immutable snapshot.
- **Theme API:** QML receives stable typed properties and variant IDs rather
  than parsing arbitrary files. The compositor receives resolved numerical
  values, never author-authored scripts or QML.
- **Transaction:** validate the whole candidate before activation; publish a
  generation ID and apply consistent values across consumers. If application
  fails, restore the previous generation. A compositor restart must never be
  required simply to switch a theme.
- **Cache:** key previews and resolved themes by package version, ancestry,
  mode, accessibility and override generation; invalidate on file changes.
- **No permanent daemon required** solely for parsing themes.

The current header-only resolver and scattered `Theme.themed()` lookups are
migration-compatible foundations, **not yet** the final shared snapshot API.

## Preview and user interaction

Required UX (PR #212):

1. Gallery displays a complete-theme picture, title and author.
2. A click applies a theme at once; **Undo** stays for a few seconds and
   goes back to the previous one. User overrides and accessibility settings
   remain independent.
3. Each surface's styles, saved separately from the theme, are on that
   surface's page, with "From the theme" first; a click applies one, with
   Undo too.
4. A setting that the theme or a style overrides is shown disabled, with the
   reason, never silently ignored.
5. Test on desktop offers a time-limited preview with Keep/Revert, where
   rollback is independent of Settings staying responsive (**planned**).

Preview tiers:

- **Fast:** reuse existing Vela Settings miniature components and token
  resolver (partly implemented).
- **Faithful:** render real shell controls in a headless session with
  deterministic mock data, captured with Vela's own tooling
  (`scripts/theme-pictures.py`, PR #212). Installed themes and styles ship
  these pictures; a user's own can have theirs in their config directory,
  none are made for them yet.
- **In-session:** transactional temporary apply + rollback (**planned**).

Never use an untrusted author's screenshot as proof of the resulting theme.

## Safety, packaging and maintainability

- Data files have size, depth and range limits (64 KiB a file, checked
  before reading it; 16 files a chain; values clamped where they are used),
  no arbitrary imports, code, installation hooks or untrusted process
  execution.
- Theme pictures are looked up by the theme's or style's name under each
  themes directory's `screenshots/`; symlinks and image size limits are not
  handled explicitly yet (**planned hardening**).
- Theme IDs, schema and variant IDs are stable interfaces; implementation
  details remain private.
- A compatibility matrix separates Vela-owned controls, third-party Qt, GTK,
  and portal-exposed appearance preferences. Do not promise universal theming.
- Community themes need clear provenance, author/license metadata and a safe
  update path. Reused Windhawk material needs a provenance review (see the
  gate below).

## Before schema 1 is public

The themes are on `main`; these items decide when schema 1 can be promised.

- [x] Reuse the working theme/renderer integration from #205.
- [x] Versioned keys, type validation, guarded inheritance and official IDs.
- [x] Runtime surface isolation and explicit candidate selection.
- [x] Build, CTest and GPU functional tests (PR #207).
- [ ] Real desktop check of every style.
- [ ] Finalize immutable snapshot / cross-process consistency boundaries.
- [x] Render faithful previews (`scripts/theme-pictures.py`).
- [ ] Transactional rollback.
- [x] Schema diagnostics (`Problem` in `themetypes.h`, Settings > Themes).
- [ ] Validate third-party resources and package metadata.
- [ ] Review source licenses, assets and translations.
- [ ] Ensure visual changes respect personal preferences and accessibility.

Do not publish schema 1 as a long-term public promise before the remaining
architecture and migration issues are settled.
