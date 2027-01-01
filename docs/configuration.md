# Vela configuration

Most user-facing settings should be changed through **Vela Settings**. This document describes the files and environment variables behind those controls, plus development/debug overrides that are intentionally kept out of the main README.

## Persistent compositor settings

The compositor stores non-display settings in:

```text
~/.config/vela/vela.conf
```

or, when `XDG_CONFIG_HOME` is set:

```text
$XDG_CONFIG_HOME/vela/vela.conf
```

The format is intentionally simple:

```ini
# comments begin with #
key=value
```

Vela Settings preserves unrelated lines when it updates a key and asks the compositor to reload the file. Boolean values are `yes` or `no` (`1` and `true` work too).

### `vela.conf` keys

| Key | Default | Meaning |
|---|---|---|
| `language` | system | Interface language from the [built catalogs](development.md#translations). Use the exact filename suffix, such as `it`, `de` or `pt` (Brazilian Portuguese), or `en` for English. An empty or unknown value follows the system. |
| `theme` | `vela` | A theme's name (Settings > Personalization > Themes): `themes/<name>.conf`, see [Theme files](#theme-files). `vela` (or empty) is Vela Official, Vela's own look. |
| `taskbar-style`, `startmenu-style`, `notifications-style` | empty | A style's name for that surface over the theme (Settings > Personalization > Taskbar for the taskbar and quick settings, > Start for the Start menu): `themes/taskbar/<name>.conf`, `themes/startmenu/`, `themes/notifications/`. Empty: as the theme draws it. |
| `screen-off` | `10` | Screen timeout in minutes. This is also the fallback for both laptop columns. Fractions are accepted. Zero means Never. |
| `screen-off-battery`, `screen-off-ac` | `screen-off` | Independent screen timeouts on battery and external power. |
| `power-defaults` | absent | The first power edit records `legacy`. **Use laptop defaults** records `0.3` and fills missing timers. Neither a missing version nor a missing suspend time enables sleep. |
| `power-offer` | absent | `no` after **No thanks**: Settings no longer offers the laptop defaults. |
| `suspend-battery`, `suspend-ac` | `0` | Laptop suspend times in minutes. Adopting [laptop defaults](power-management.md#upgrades-and-first-use) offers 15 and 30 minutes, with screen-off at 5 and 10. Explicit screen times, including zero, take precedence. |
| `suspend` | `0` | Single automatic suspend time for a confirmed desktop. As on a laptop, zero means Never. Automatic suspend requires a version, an active local session, working protection and inhibitor monitoring. |
| `lock-on-idle` | `yes` | Lock before turning displays off. |
| `polkit-agent` | `yes` | Start Vela's polkit agent (the User Account Control dialog) in the real session. `no` leaves the job to another agent. |
| `secret-backend` | automatic | **Temporary until Vela Secrets:** `kwallet` or `gnome` (GNOME Keyring or oo7). When absent and only one of them is installed, Vela uses that one; with both installed it uses one provisionally (the one already running, else KWallet), stops neither, and Settings asks for a choice at every login. With a saved choice and no other graphical session, Vela keeps the other provider from starting and stops the one PAM or D-Bus activation already started, so apps use only the chosen store. The chosen provider must be installed and own `org.freedesktop.secrets`; errors appear in Settings and the session log. Changes require a new login and never migrate passwords. |
| `bluetooth-adapter` | empty | The address of the Bluetooth adapter to use when there are two or more ([Bluetooth](bluetooth.md#62-the-model)), written by Settings > Bluetooth & devices > Advanced. Empty, or an adapter that isn't there: the first one. |
| `brightness` | `yes` | Drive the monitors' own brightness ([brightness](brightness.md)) in the real session. `no` starts no `vela-brightness` and shows no brightness slider. |
| `brightness-keys` | `vela` | Use `firmware` when the laptop already adjusts its backlight on a key press. Vela then [reads the level](brightness.md#display-keys) without writing it. |
| `update-check` | `yes` | Check for Vela updates in the background and notify when one is available ([updates](updates.md#62-checking)), never on a metered connection. Written by Settings > System > Updates. |
| `update-check-interval` | `24` | Hours between automatic checks: `6`, `12`, `24`, `48` or `168` (7 days). Set in Settings > System > Updates; invalid values fall back to 24 hours. |
| `keyboard-layout` | system/default | Comma-separated XKB layouts, for example `it,us`. Empty: systemd-localed's layout (`localectl`), then `us`; other desktops' settings are not read. Settings > Keyboard > Layouts. |
| `keyboard-variant` | empty | Comma-separated XKB variants matching `keyboard-layout`. |
| `keyboard-options` | system | XKB options, comma-separated. When the key is present, even empty, these are the options and systemd-localed's are not used; Settings > Keyboard > Typing writes its Caps Lock, Compose, bottom-left and keypad choices here and keeps the other options. |
| `numlock` | `off` | Num Lock when Vela starts: `off`, `on`, or `last` (as it was at the end of the last session, kept in `$XDG_STATE_HOME/vela/numlock`). Settings > Keyboard > Typing. |
| `caps-lock-osd` | `yes` | Shows *Caps Lock on* or *Caps Lock off* at the bottom of the screen for a moment each time Caps Lock changes, on the lock screen too. Settings > Keyboard > Typing. |
| `super-opens-start` | `yes` | The Win key pressed and released by itself opens Start. With `no` it does nothing; Win shortcuts, the taskbar numbers while Win is held and the Start button are unchanged. Settings > Keyboard > Typing. |
| `keyboard-repeat-delay` | `400` | Key-repeat delay in milliseconds. |
| `keyboard-repeat-rate` | `30` | Key repeats per second. |
| `night-light` | `no` | Enable Night light. |
| `night-light-temperature` | `4200` | Night light's color temperature in kelvin, 1700–6500 in steps of 100 (6500 is the screen's normal white). Without it, the older `night-light-strength` (0–100: 6500 to 1700 K) is read. |
| `night-light-nvidia-fix` | `no` | Experimental NVIDIA workaround: apply Night light in Vulkan instead of the monitor's DRM gamma LUT (may disable direct scanout). |
| `night-light-schedule` | `no` | Night-light schedule: `no`, `sunset` or `hours`. |
| `night-light-from` | `21:00` | Manual Night-light start time. |
| `night-light-to` | `07:00` | Manual Night-light end time. |
| `color-filters` | `no` | Enable the color filter. |
| `color-filter` | `grayscale` | `grayscale`, `deuteranopia`, `protanopia` or `tritanopia`. |
| `color-filters-shortcut` | `no` | Allow Super+Ctrl+C to toggle color filters. |
| `magnifier-step` | `100` | Magnifier step in percent. |
| `sticky-keys` | `no` | Sticky modifier keys. |
| `super-number-keys` | `apps` | `apps` opens taskbar apps, `desktops` switches desktops, `off` releases the digit shortcuts. Settings > Personalization > Taskbar. |
| `animation-effects` | `yes` | Windows and the shell's panels move as they open, close and change. `no`: nothing moves (no rise, slide, scale, flight to the taskbar or magnifier zoom) and what fades takes at most 100 ms ([visual coherence](visual-coherence.md#65-animation-effects-one-switch-d11)). Settings > Accessibility > Visual effects. |
| `animation-duration` | `100` | How long animations take, in percent of Vela's durations: 50–300 (Settings' slider, in steps of 25). With `animation-effects=no` fades stay at 100 ms. |
| `tearing` | `yes` | Allow fullscreen apps that explicitly request tearing. |
| `direct-scanout` | `auto` | `auto` (`yes` is a compatibility alias): a fullscreen app's buffer goes straight to the screen when the output allows it. `no`: always composite; use it if a game shows a black screen or garbage with the hardware cursor active. Disabling scanout also disables asynchronous tearing (`tearing=yes` only takes effect on the scanout path), and may increase game latency. Applied by `reload-config`; `VELA_SCANOUT=0` takes precedence. Settings > Display > Gaming. |
| `variable-refresh` | `games` | VRR policy: `no`, `games` or `always`. |
| `mouse-speed` | `10` | Pointer speed, 1–20. |
| `mouse-precision` | `yes` | Pointer acceleration / enhanced precision. |
| `mouse-primary-button` | `left` | Primary mouse button: `left` or `right`. |
| `mouse-scroll-lines` | `3` | Scroll lines per wheel notch. Vela's own lists move 24 pixels a line. |
| `touchpad` | `yes` | Enable touchpad input. |
| `touchpad-with-mouse` | `yes` | Keep the touchpad enabled when a mouse is connected. |
| `touchpad-speed` | `10` | Touchpad pointer speed, 1–20. |
| `touchpad-tap` | `yes` | Tap to click. |
| `touchpad-natural-scroll` | `yes` | Natural scrolling. |
| `touchpad-three-fingers` | `app` | Three-finger gesture mode: `app`, `desktop` or `no`. |
| `touchpad-four-fingers` | `desktop` | Four-finger gesture mode. |
| `touchscreen` | `yes` | Take input from touchscreens and pens ([touch](touch.md#510-settings)). `no` ignores them; they stay detected. |
| `touchscreen-output` | empty | A built-in touchscreen or pen uses the enabled built-in panel. With just one output enabled every device uses it, even with the lid closed. With multiple outputs, external devices need a valid enabled connector here (such as `HDMI-A-1`). A built-in device without an enabled panel then stays unmapped. Unmapped devices are ignored ([touch](touch.md#52-which-output-a-device-belongs-to)). |
| `touch-hold` | `yes` | Hold and release for a right click on title bars, in the shell, in Files and in apps using the emulated pointer. With `no`, the emulated press goes down after a short wait. |
| `touch-hold-time` | `500` | Press and hold time in milliseconds, 300–2000. |
| `touch-double-tap-time` | `500` | Time between the taps of a double tap in milliseconds, 200–1500. |
| `touch-tolerance` | `8` | Movement allowed for a tap or hold in logical pixels, 4–32. Two taps on a title bar, a file or a desktop icon can be up to twice this distance apart. |
| `touch-indicator` | `no` | Show a circle under each finger while the screen is unlocked. |
| `touchscreen-edge-right` | `notifications` | Action on swiping inward. Each edge accepts `notifications`, `quick-settings`, `task-view`, `start`, `desktop` (show the desktop) or `no`. The reserved `keyboard` value has no effect yet. |
| `touchscreen-edge-left` | `task-view` | Action from the left edge. |
| `touchscreen-edge-bottom` | `start` | Action from the bottom edge. |
| `touchscreen-edge-top` | `no` | Action from the top edge. |
| `touchscreen-edge-fullscreen` | `tab` | Over a fullscreen app, swipe twice from the same spot within two seconds (`tab`), swipe once (`yes`) or leave the edges to the app (`no`). |
| `touchscreen-three-fingers` | `app` | Swipe sideways to switch apps (`app`) or desktops (`desktop`), up for Task View or down to show the desktop. `no` turns off all three-finger gestures. Native touch apps keep their fingers. |
| `touchscreen-four-fingers` | `desktop` | The same choices for four fingers. Independent of the touchpad. |

In Settings, **Accessibility › Touch** controls taps, holds and the indicator.
**Bluetooth & devices › Touchscreen** chooses the display and gestures. Both
pages appear when a touchscreen is connected, even if input is switched off.
Without another input device, turning it off can leave you unable to turn it
back on. A pen alone does not make the pages appear. Settings validates and
applies changes. After editing `vela.conf` by hand, send `reload-config`.

### Custom shortcuts

The user's own keyboard shortcuts live in `$XDG_CONFIG_HOME/vela/shortcuts.conf`, one `combination=kind target` per line: `Ctrl+Alt+t=app org.kde.konsole.desktop`, `Shift+Super+k=command kcalc`, `Super+FK01=open https://example.org/`. Settings > Keyboard > Custom shortcuts writes it; the compositor rereads it on `reload-config` and skips, with a log line, a line that doesn't parse ([keyboard](keyboard.md#94-the-file)).

### Theme files

Select **Vela Orbit** in Settings → Personalization → Themes or set
`theme=vela-orbit` in `vela.conf`. Choose **From the theme** for Start and
the taskbar to see both layouts. The separate `startmenu-style=orbit` and
`taskbar-style=orbit` choices bring the radial launcher and the three islands
to other themes. Orbit remembers its own Start lists, taskbar edge and
compact setting. Switching away restores the other layouts’ choices. See [Vela Orbit](theme-system.md#vela-orbit).

A **theme** is a complete look of the shell and of Vela's apps: colors and corner radii, the blur behind the shell's panels, and the shape of any shell surface. A **style** changes one surface of the shell over the theme, like Windhawk's three stylers: the taskbar, the Start menu, or quick settings with the notification center. `theme=mine` loads the first `vela/themes/mine.conf` found in `~/.config` (your own) and then in the data directories (`/usr/share/vela/themes/`, the installed ones); `taskbar-style=aero` loads `vela/themes/taskbar/aero.conf` the same way. A style's values win over the theme's. The shell and the apps reload them when they, or what they inherit, change.

Vela's own look is a theme like the others, `vela.conf` (Vela Official): it sets no token, so every one keeps Vela's value, and it is the one used when `theme=` names none. The other installed themes are Lowell137's **Window Glass** (`window-glass.conf`, after Windhawk's WindowGlass: flat gray glass over a light blur, a floating pill taskbar as wide as its apps, round Start and quick settings, and a see-through Settings; the surfaces of Lowell137's Window Glass styles come with it) **Vela Floating**, Vela Official with a floating taskbar and glass quick settings, and **Vela Expressive** (`vela-expressive.conf`), a look inspired by Material 3 Expressive: tonal colors from the wallpaper, round shapes, lively motion and its own quick settings, notification center and Start ([Expressive look](#expressive-look)). The installed styles are each on its surface's page in Settings. 22 are Lowell137's, from Windhawk's stylers: one of each look, for the taskbar (11), the Start menu (5) and quick settings with the notification center (6); their names say what they look like, never another product's name, and each file's comments name the Windhawk theme it comes from. Two more, both named **Expressive**, are Vela Expressive's surfaces on their own over any theme: `startmenu/expressive.conf` and `notifications/expressive.conf` (quick settings and the notification center) ([Expressive look](#expressive-look)).

```ini
# Mine: the first line names the theme in Settings
# Original author: your name
inherits=vela
dark.background=#191724
light.background=#FAF4ED
accent=#C4A7E7
radius=6
```

The first comment line names the file in Settings, and a `# Original author:` line among the first comments credits it there; every installed file has one. Each other key is a token: `dark.<token>` or `light.<token>` for one mode, `<token>` for both. A token left out keeps Vela's value, so with no theme and no style nothing changes. A token is a color (`#RRGGBB` or `#AARRGGBB`), a number or one of Vela's layouts, as its property in [`Theme.qml`](../common/controls/Theme.qml) or [`Styles.qml`](../shell/qml/Styles.qml) says. The list of tokens and their types is generated at build time (`common/CMakeLists.txt`) from `Theme.qml` and from [`surface-tokens.txt`](../common/controls/surface-tokens.txt), which lists the surface keys: a token added to `Theme.qml` is themable at once, one added to `Styles.qml` once it is listed there too (ctest `shell-themefile` fails until it is). A theme may set any token; a style only its own surface's and the blur's.

- `inherits=<name>` starts from another file of the same kind (a theme from a theme, a taskbar style from a taskbar style): its tokens first, then this file's over them. A file of yours can inherit the installed one of the same name (`~/.config/vela/themes/vela.conf` with `inherits=vela`). A parent that isn't installed, or that inherits back, is left out and the file keeps its own tokens; a chain stops after 16 files.
- `schema-version=1` is the format, optional. A file with another version is not used, nor what it inherits.
- `blur-saturation`, `blur-strength` and `blur-tint` are the blur the compositor draws behind Vela's acrylic surfaces (the shell's panels and menus, and the windows of Vela's apps when they are see-through), numbers for both modes. `blur-saturation` is the acrylic's saturation, 1–3 (Vela's: 1.25); `blur-strength` multiplies the blur's radius (Vela's: 1; the compositor keeps the result between half and six times its smallest blur); `blur-tint` is the opacity of the acrylic's gray wash, 0–1 (Vela's: 0.55; `0` leaves only the panels' own fills). A value outside its range is brought within it. In a style they apply to that surface only.

A line that isn't a token, a value of the wrong type, a layout Vela doesn't have, a style's key for another surface and a broken `inherits=` are skipped with a warning in the log that names the file, the line and what is wrong. A file larger than 64 KiB is not read at all. Settings > Personalization > Themes lists the theme's under it too.

A click on a theme in Settings > Personalization (or > Themes) writes `theme=` at once, and **Undo**, for a few seconds, goes back to the one before. A theme with its own `accent` replaces the accent color chosen in Settings > Colors in the modes it sets it for: when every mode in use takes the theme's, Colors shows the grid disabled and says why, and when only one does it says in which mode the chosen color shows. Above the grid, Colors chooses where the accent comes from (`appearance/accentSource`, [Shell settings](#shell-settings)): **From the theme**, **From the wallpaper** or **My color**, with the wallpaper's color beside the choice; the grid is enabled only while the color chosen in it is the one in use, and the card always says why it isn't. Each surface's styles are on its page: the Start menu's under Start, after **From the theme**; the taskbar's and quick settings' under Taskbar, after the taskbar's own settings, each in a card that opens its gallery. A click writes the `*-style=` key at once, with Undo too. While the taskbar is a pill that places its apps itself (`taskbar-fit=1`), Taskbar shows the alignment disabled and says whether the theme or the style decides it. **Reset** goes back to Vela Official and no styles. **Open folder**, by your own themes in Themes and under each gallery of styles, opens the folder they go in (`~/.config/vela/themes/` and its `taskbar/`, `startmenu/`, `notifications/`), made first if it isn't there.

The pictures are made by `scripts/theme-pictures.py` from the real shell on a headless Vela, with the clock stopped (`VELA_STILL`), in `vela/themes/screenshots/`:

| Picture | What it shows |
|---|---|
| `themes/<theme>.png` | the desktop in the theme, with Settings and quick settings open |
| `themes/<theme>/<surface>.png` | a surface as the theme draws it: `taskbar.png`, `startmenu.png`, `notifications-qs.png` and `notifications-nc.png` |
| `<surface>/<style>.png` | a style: `taskbar/<style>.png`, `startmenu/<style>.png`, `notifications/<style>-qs.png` and `-nc.png` |

Quick settings and the notification center have two pictures, `-qs.png` and `-nc.png`, the other surfaces one. Your own themes and styles can have theirs in `~/.config/vela/themes/screenshots/`, with the same names; without one, a theme shows the desktop in miniature in its colors, and a style its name. **From the theme** shows a surface as the theme draws it: with a theme of your own that has no picture of it, the picture of the theme it builds on (`inherits=`), and the card says which.

The compositor draws title bars and the snap preview, so the shell sends it the theme's `background` (the title bars) and `accent` in place of Mica and the chosen accent, and the `blur-*` keys: the theme's for every acrylic surface, then each panel's with its own style. A panel with a look of its own (a style, or the theme's keys for that surface) has its blur rounded like it, and glass from 4% alpha instead of half. The subtle hover of buttons is not themed: it is also the title bar buttons' hover.

A `background` that is not opaque (`#AARRGGBB`) makes Settings see-through: it asks the compositor to blur what is behind it (`ext-background-effect-v1`), with the theme's blur, like the shell's panels. The title bars keep Mica then, as in Lowell137's fork. File Explorer stays opaque, in the same color: Qt draws its half-transparent toolbar washed out over a see-through window.

Theme tokens ([`Theme.qml`](../common/controls/Theme.qml)):

| Tokens | Kind |
|---|---|
| `background` (windows), `taskbar`, `surface` (shell panels), `popup` (shell menus), `backdrop` (Task View), `taskCard`, `taskCardHover` | color |
| `control`, `controlHover`, `controlPressed`, `controlStroke`, `stroke` | color |
| `card`, `cardHover`, `cardPressed`, `cardStroke`, `flyout`, `dialog`, `dialogFooter`, `field` | color |
| `text`, `textSecondary`, `textTertiary` | color |
| `accent` (over the one chosen in Settings > Colors) | color |
| `attention` (the taskbar's highlight for an app asking for attention; the mode's caution color if unset). A theme token only: a taskbar style can't set it | color |
| `primary`, `onPrimary`, `primaryContainer`, `onPrimaryContainer`, `secondary`, `onSecondary`, `secondaryContainer`, `onSecondaryContainer`, `tertiary`, `onTertiary`, `tertiaryContainer`, `onTertiaryContainer`, `error`, `onError`, `errorContainer`, `onErrorContainer` | color: Material's tonal roles ([Expressive look](#expressive-look)) |
| `surfaceBase` (Material's `surface`), `surfaceContainerLowest`, `surfaceContainerLow`, `surfaceContainer`, `surfaceContainerHigh`, `surfaceContainerHighest`, `onSurface`, `onSurfaceVariant`, `outline`, `outlineVariant`, `inverseSurface`, `inverseOnSurface`, `inversePrimary` | color: Material's surface roles |
| `radius` (controls) | pixels, 0–24 |
| `radiusCard`, `radiusOverlay` (menus, dialogs, panels) | pixels, 0–32 |
| `shapeExtraSmall` (4), `shapeSmall` (8, 0–24), `shapeMedium` (12, 0–32), `shapeLarge` (24), `shapeExtraLarge` (28) | pixels, 0–48 unless said: corners of the expressive controls |
| `fontCaption` (12), `fontBody` (14), `fontBodyLarge` (18), `fontSubtitle` (20), `fontTitle` (28) | pixels, clamped to readable sizes |

Surface tokens ([`Styles.qml`](../shell/qml/Styles.qml)), for a theme or that surface's style; flags are `0` or `1`:

| Tokens | Meaning |
|---|---|
| `taskbar-height`, `taskbar-margin`, `taskbar-radius`, `taskbar-side-margin` | The bar's height; a margin or a radius makes it a floating pill, that far from the screen's sides at most. |
| `taskbar-fit`, `taskbar-split-gap`, `taskbar-split-radius`, `taskbar-edge` (1 apps centered, 2 at the left), `taskbar-flush` | A pill that shrinks to the apps and the tray; the tray a pill of its own; the tray at the screen's edge; the apps' pill on the bottom edge. |
| `taskbar-spacing` | The gap between buttons. |
| `taskbar-button-width`, `taskbar-button-height`, `taskbar-button-radius`, `taskbar-icon-size` | The buttons. |
| `taskbar-stroke` | The bar's hairline (none under the expressive controls). |
| `startmenu-width`, `startmenu-height` (with the margins: 660 × 732 is Vela's), `startmenu-radius`, `startmenu-surface`, `startmenu-cell-height` | The Start menu's size, corners, tint and rows. |
| `quicksettings-radius`, `quicksettings-tile-radius`, `quicksettings-surface` | Quick settings' corners and tint. |
| `quicksettings-borderless`, `quicksettings-inline-arrow`, `quicksettings-flat-footer`, `quicksettings-thick-slider` | WindowGlass's: no borders, the arrow beside the icon, no footer band, a thick slider. |
| `notifications-radius`, `notifications-card-radius`, `notifications-surface`, `notifications-today-radius`, `notifications-focus` | The notification center's corners, tint and today's mark; the focus timer. |

What sits in the corner of a rounder shape follows that shape: its radius is at least the outer one less the gap between them, so the two corners are concentric, and its own radius counts only up to that gap ([visual coherence §6.12](visual-coherence.md#612-corners-inside-corners)). `taskbar-button-radius`, `quicksettings-tile-radius` and `notifications-card-radius` are therefore those pieces' own radii, used where the bar does not float, where the panel's radius is no larger than its padding, or where they are rounder than the rule asks and no larger than the padding (16 for quick settings, 12 in the expressive variant; 8 for the notification center's list). A menu's rows, the buttons in a panel's corners, shadows and the pictures in round tiles follow the same rule with nothing to set.

Variants name layouts Vela implements, never code from the file; the numeric tokens above can tune them further:

| Token | Layouts |
|---|---|
| `taskbar-variant` | `default`, `floating`, `floating-split`, `dock`, `orbit` |
| `quicksettings-variant` | `default`, `glass`, `classic`, `expressive` |
| `startmenu-variant` | `default`, `expressive`, `orbit` |
| `notifications-variant` | `default`, `expressive` |
| `controls-variant` | `default`, `expressive`: the controls of Vela's apps and shell |
| `motion-variant` | `default`, `expressive`: Material's spatial curves for what moves in Vela's QML |
| `color-source` | `accent`, `wallpaper`: what the accent comes from when the user leaves it to the theme |

```ini
# Vela Floating: floating taskbar and glass quick settings
# Original author: Brando Giuffrida
schema-version=1
inherits=vela
taskbar-variant=floating
quicksettings-variant=glass
```

#### Expressive look

`controls-variant=expressive` draws the controls of Vela's apps and shell (Settings, File Explorer, the shell's menus, dialogs, tooltips and OSDs, Vela.Controls' buttons, switches, sliders, lists, text fields and dialogs) in Material 3 Expressive's shapes, sizes and state layers, and recolors every token above from Material's tonal roles: windows on `surfaceBase`, cards on `surfaceContainerLow`, controls and menus on `surfaceContainerHigh`, fields on `surfaceContainerHighest`, text in `onSurface` and `onSurfaceVariant`, strokes in `outlineVariant`, the accent's fills in `primary`. The title bars take the apps' `surfaceBase` too. Labels and titles get heavier weights; the system font stays. It applies only to Vela's own interfaces, never to third-party Qt or GTK apps.

The roles are Material's Tonal Spot scheme (`common/color/`, ported from Material Color Utilities) of one source color in each mode: the theme's `primary` if it sets one, else the accent in use. A theme can set any role; one it leaves out comes from the scheme, so a theme that sets only `primary` still gets matching containers. The `on…` roles are a request, not a guarantee: when one would read below 4.5:1 on its role, Vela uses black or white instead. The shell variants (`quicksettings-`, `startmenu-` and `notifications-variant=expressive`) give quick settings wide tiles that change shape, the notification center an app's notifications as one container, and Start a tonal grid of pins; under them the panels' corners default to 28, the tiles' to 16, the notification cards' to `shapeLarge`.

Each key works on its own, with any combination of the others; only the full look sets them together. The shell variants are also installed as styles, so Settings can pick them without the theme: **Expressive** under Start (`startmenu-style=expressive`) and under Taskbar's quick settings (`notifications-style=expressive`), with Vela Expressive's corners (panels 28, tiles and cards 16). Over a theme without the expressive controls the variants keep their shapes, layout and motion and take the colors of the controls in use: the panels stay the theme's (acrylic in Vela Official), an off tile is the default tile's control fill with its outline and an on tile the accent, toasts keep the theme's look. `controls-variant=expressive` alone keeps the default shell surfaces in the tonal colors; `motion-variant=expressive` alone moves Fluent's controls on the spatial curves; `color-source=wallpaper` alone gives the accent, and the palette, the wallpaper's color. Controls, motion and the color's source are chosen in a theme file (the source also in Settings > Colors), not one by one in Settings.

The accent follows one rule, the same for the shell, the apps and the lock screen: a theme's own `accent` wins in the mode it sets it for; else the wallpaper's color when the user chooses it (`appearance/accentSource=wallpaper`) or leaves it to the theme (`theme`, the default) and the theme asks for it (`color-source=wallpaper`); else the color chosen in Settings > Colors. The shell finds the wallpaper's color when the wallpaper changes (Material's quantizer and score on a picture at most 128 pixels wide) and keeps it in `~/.cache/vela/wallpaper-color`; a wallpaper with no usable color (grays) gives the chosen one.

`motion-variant=expressive` moves positions, sizes and corners in Vela's QML on Material's spatial curves, which overshoot a little; colors and opacity still fade without overshoot, and what leaves doesn't bounce. Windows keep the compositor's one curve ([visual coherence](visual-coherence.md#64-one-duration-scale-written-twice-and-checked-d10)).

```ini
# Vela Expressive: tonal colors from your wallpaper or accent, round shapes and lively motion, inspired by Material 3 Expressive
# Original author: Brando Giuffrida
schema-version=1
inherits=vela
controls-variant=expressive
motion-variant=expressive
color-source=wallpaper
taskbar-variant=floating
quicksettings-variant=expressive
notifications-variant=expressive
startmenu-variant=expressive
shapeLarge=16
radiusOverlay=16
```

Vela Expressive (`themes/vela-expressive.conf`) also sets its corners from Material's scale and no color: its palette is the wallpaper's or the accent's. Theme files name variants and values, never code: no QML or script is loaded from them, and keyboard, pointer, accessibility and the animation preferences stay Vela's.

The design and what is still planned are in [theme-system.md](theme-system.md).

## Shell settings

If Settings cannot save a choice, it shows the affected configuration file and
keeps the saved value selected. Wallpaper and its recent-image list, and the
Start icon kind and picture, are saved together. App-mode changes reach GTK and
KDE only after the shell configuration is saved. Failures in the shell and
compositor files are reported independently; a successful write clears the
error for that file.

The shell's own choices (wallpaper, accent, mode, taskbar, Start, desktop) are in `~/.config/Vela/vela-shell.conf`, a Qt `QSettings` INI file that Settings writes and the shell rereads as soon as it changes. Among them, those of Settings → Personalization, except the time and date formats (Settings → Time & language → Date & time), the notification ones (Settings → System → Notifications) and the battery ones (Settings → System → Power, Settings → Bluetooth & devices):

| Key | Default | Meaning |
|---|---|---|
| `clock/hours` | `24` | `24` or `12`: how the taskbar, the notification center, the lock screen and Settings' Date & time write the time (`13:45` or `1:45 PM`) |
| `lock/wallpaper` | empty | Follow the desktop background or choose a separate local picture in Settings → Personalization → Lock screen. The preview and the next lock use `VELA_WALLPAPER` if set. An unreadable picture falls back to Vela's built-in wallpaper. |
| `lock/mediaControls` | `false` | Show Previous, Play/Pause and Next on the clock. Anyone can operate them while locked. The lock screen never displays track details. |
| `clock/date` | *(empty)* | The order of a date's day, month and year everywhere in Vela: `dmy` (`14/01/2026`), `mdy` (`01/14/2026`) or `ymd` (`2026-01-14`). Empty or anything else follows the interface language and its region ([dates](development.md#dates)) |
| `taskbar/position` | `bottom` | The edge of every display the taskbar sits on: `bottom`, `top`, `left` or `right`. Start, the previews and the tray's panels open from that edge; on the left and the right the bar is a column at least 56 wide. |
| `taskbar/orbitPosition` | `top` | Move all Orbit islands to the `top` or `bottom` of each display |
| `taskbar/orbitCompact` | `false` | Reserve 44 logical pixels for Orbit instead of 64, keeping 32-unit buttons |
| `taskbar/windowsFrom` | `desktop` | `desktop` shows windows on the current desktop, `all` shows windows on every desktop. |
| `taskbar/appsOn` | `all` | `window` limits windows to their display's taskbar when taskbars are on all displays. |
| `taskbar/clickActive` | `previews` | On an active app with several windows, show `previews` or cycle to the `next` window. |
| `taskbar/attention` | `true` | Highlight apps asking for attention. |
| `taskbar/trayShown` | empty | The notification area icons on the taskbar, in order, by their StatusNotifierItem `Id` (the title when there is none); the others are in the drawer behind "^". New icons start in the drawer. |
| `taskbar/badges` | `true` | Count badges on app buttons. |
| `taskbar/progress` | `true` | Progress indicators on app buttons. |
| `taskbar/numberHints` | `true` | Show shortcut numbers while holding Super in the `apps` mode. |
| `taskbar/clockSeconds` | `false` | The seconds in the taskbar's clock |
| `taskbar/showDate` | `true` | The date under the time in the taskbar's clock |
| `taskbar/notificationCount` | `true` | The number of notifications next to the clock (Do not disturb's bell shows anyway) |
| `notifications/silenceWhileSharing` | `true` | Silences ordinary popups while an app shares or records the screen. Critical notifications can still appear. The user's Do Not Disturb switch (`notifications/doNotDisturb`) keeps its setting ([screen sharing](screen-sharing.md) §7) |
| `battery/notify` | `true` | Notifications about the PC's battery, low and critical (Settings → System → Power, [battery notifications](battery-notifications.md#6-settings)) |
| `battery/lowLevel` | `20` | The PC's low battery level in percent: 5–95 (Settings offers 10, 15, 20, 25, 30, 40, 50); anything else is 20 |
| `battery/devices` | `true` | Notifications about the peripherals' batteries: mice, keyboards, headsets (Settings → Bluetooth & devices) |
| `start/icon` | `vela` | The Start button's icon: `vela` (the sail), `distribution` (os-release's `LOGO=`, from the icon theme or a loose file in `icons/` or `pixmaps/`) or `picture`; one that can't be shown (no logo, a picture gone or not a picture) is the sail |
| `start/iconPicture` | | The picture's file for `start/icon=picture`; the shell watches it, so an edited or deleted picture shows at once |
| `start/showPinned` | `true` | The apps pinned to Start above all apps; off, Start opens on all apps and keeps the pins (`start/pinned`) |
| `start/orbitShowPinned` | `true` | Show Orbit’s pinned apps, including the first three on the ring |
| `start/orbitPinned`, `start/orbitHidden`, `start/orbitShortcuts` | [Start defaults](start-menu.md#orbit-overview) | The Orbit Start layout’s ordered pins, hidden apps and shortcuts beside Power |
| `appearance/accentSource` | `theme` | Where the accent comes from: `theme` (the theme's wish: its `color-source`), `wallpaper` (the wallpaper's color) or `chosen` (`appearance/accent`, the color chosen in Settings > Colors). A theme's own `accent` wins over all three ([Expressive look](#expressive-look)) |
| `desktop/showIcons` | `true` | The Desktop folder's icons on the main display (Settings → Background, or the desktop's menu) |
| `menus/hidden` | empty | The context-menu entries turned off in Settings → Personalization → Context menu, by key (`desktop.view`, `file.copy`, `service/<file>/<action>`...); the shell and Files hide them at once ([context menus](renderer.md#14-context-menus)) |

## Window activation

An already-running app cannot raise a background window merely because a
message arrived. This applies with ordinary windows and fullscreen games.
Wayland activation requires a single-use token issued with a valid seat input
serial and, outside the panel cases below, the keyboard-focused source surface.
A valid grant can be passed to another app even after its launcher closes.
Legacy X11 activation requests
carry no such grant, so only the foreground window and its transients may
request focus while another surface has the keyboard; minimized windows and
windows on another desktop stay where they are.

Clicking or tapping a notification or one of its buttons, in its popup or in the
notification center, lets the app that sent it come to the front, also when its
window is minimized, on another desktop or behind a fullscreen app. Whether it
does is the app's choice: it must offer the action and raise its window. The
click is the approval, and it is handed on in two ways, before the app hears of
the click:

- **Wayland.** The shell asks for a token and sends it to that app alone, with
  the `ActivationToken` signal of the notification specification. The popups
  never take the keyboard, so a token is also valid when it carries the serial
  of the last button press and names the layer surface under the pointer.
  A native tap leaves the pointer in place. In that case the panel's client
  can request one token with the seat and the touch-down serial alone, within
  two seconds of lifting the finger. A later tap replaces this grant. If two
  fingers were down together on the same panel client, each keeps its own
  serial and deadline regardless of release order. Cancellation gives no
  grant, and locking the screen clears all grants. Ordinary windows
  get neither exception. An app or toolkit that ignores the signal still
  only asks for attention.
- **X11.** The shell names the sender's process to the compositor
  (`allow-activation <pid>` on the command socket). The next activation request
  from a window of that process, as the X server reports it, is approved, once
  and within two seconds. A sender whose process on the bus isn't the window's,
  such as an X11 app in a Flatpak behind its D-Bus proxy, still only asks for
  attention.

The app waits for the compositor's answers at most 300 ms, then hears of the
click anyway. The shell doesn't look for the app's window itself: with several
windows open it could raise the wrong one, while the app knows which
conversation or page was clicked. Links in a notification's text and other
programs the shell starts don't carry a token yet.

Only the originating D-Bus connection may replace (`replaces_id`) or close
(`CloseNotification`) a notification, and shell-owned notifications (emitted
in-process with no bus sender) cannot be replaced or closed over D-Bus. A
non-owning `replaces_id` receives a fresh notification ID instead of modifying
the existing item. This prevents a local or sandboxed bus client from hijacking
another app's or Vela's notification sender, `ActivationToken`, or X11
`allow-activation` grant. Matching on the bus unique name avoids synchronous
D-Bus lookups and PID-reuse ambiguity, at the cost that separate short-lived
connections (such as `notify-send -p` followed by `notify-send -r`) receive a
new ID instead of replacing in place. Enforced on `main` (0.3.0; flagged for
backport alongside #473 on `release/0.2`) and covered by
`shell-notification-activation` (`otherClientCannotHijackReplacement`).

Selecting a window by clicking it, the taskbar or Alt+Tab remains explicit
activation. Initial window mapping keeps the existing new-window behavior.
This policy does not depend on Do not disturb and has no configuration switch.

## Display configuration

Persistent display layout is stored separately in:

```text
~/.config/vela/outputs.conf
```

Each physical display gets its own section identified from make, model and serial when available:

```ini
[Vendor Model Serial]
enabled=yes
mode=2560x1440@180.000
scale=1.25
rotation=normal
position=0,0
```

Supported rotation names are `normal`, `90`, `180`, `270`, `flipped`, `flipped-90`, `flipped-180` and `flipped-270`.

Files written before October 2026 used Italian names (`schermi.conf`, and Italian keys and values in `vela.conf`). Vela still reads them and rewrites them with the English names.

Normally this file should be managed through **Settings → Displays** rather than edited by hand.

Settings > System > Display lets you mark any enabled monitor as the main
display. The connector name is stored under `display/primaryOutput` in
`~/.config/Vela/vela-shell.conf`. The shell uses the selected screen for
notification popups, main taskbar/desktop icons and keyboard-invoked panels.
If unavailable, it falls back temporarily without erasing the preference,
then restores it when the monitor reconnects. The Settings button can also
pin the current Qt default as an explicit preference.

Vela keeps the *relative* monitor arrangement while shifting its global layout
so the upper-left corner of the enabled display group is always at (0,0).
For example, a 1920×1080 monitor physically **above** a 2048×1152 primary
will appear as (0,0) and (0,1080) respectively. This avoids exposing
negative monitor coordinates to XWayland/Wine while leaving the perceived
screen arrangement unchanged. Saved positions keep their own origin, so a
save while a monitor is unplugged keeps that monitor in the same arrangement.
Windows on a translated output move with it, including during Settings
preview and revert. Settings snaps dragged displays to a free edge that keeps
every monitor reachable. Changing a monitor's scale, resolution, or rotation
can move its neighbors to make room. The compositor rejects explicitly
positioned configurations with intersecting active displays.

At startup and when monitors are plugged or unplugged, Vela moves overlapping
or isolated displays to a shared edge so the pointer can still reach every
screen. Disabling a monitor in Settings closes gaps within the preview, so
Revert restores the prior positions. These temporary positions keep the saved
arrangement available when the original set of monitors returns.

Settings talks directly to `wlr-output-management`; no external display utility
is required. Changes are previewed for 15 seconds. Vela's compositor keeps the
previous configuration and restores it when the deadline expires, Settings
exits or crashes, or the user chooses **Revert**. The countdown does not depend
on Settings remaining responsive. Only **Keep changes** attempts to write the new settings
to `outputs.conf`.

The preview uses `protocols/vela-output-preview-v1.xml`, bound on the same
Wayland connection as the output configuration. While a preview is pending,
competing display changes are rejected. Plugging or unplugging an active
monitor cancels the preview before Vela rearranges the current outputs.
If a confirmed change cannot be saved, the active display configuration is
kept, but Settings warns that it may be lost after a restart. A failed apply
whose rollback also fails is reported distinctly.
Settings declines to apply changes on compositors that lack the preview extension.
Ordinary output-management clients retain their immediate-apply behavior when
no preview is pending. Backend failures are reported; restoration cannot guarantee
recovery from a hardware failure that also rejects the previous configuration.

## Runtime environment variables

These are useful for one-off overrides, nested sessions, experiments and troubleshooting.

### Display and input

| Variable | Effect |
|---|---|
| `VELA_SCALE` | Force output scale. A single value applies to all outputs (`1.25`); per-output values can be supplied as `DP-1=1.5,HDMI-A-1=1`. Without it, Vela chooses a scale from each monitor's DPI. |
| `VELA_OUTPUT_SIZE` | Resolution/refresh for nested or headless outputs, for example `1920x1080@144`. |
| `VELA_NATURAL_SCROLL=0` | Force classic touchpad scrolling; this override wins over the stored natural-scrolling setting. |
| `XKB_DEFAULT_LAYOUT` | Keyboard layout, for example `it`; wins over `keyboard-layout`, and Settings > Keyboard > Layouts says so. `XKB_DEFAULT_VARIANT`, `_OPTIONS`, `_MODEL` and `_RULES` work the same, field by field. |
| `VELA_TERMINAL` | Terminal for Super+Enter and updates, a command with options, unless one is chosen in Settings > Apps > Default apps. The packaged `xdg-terminal-exec` resolves XDG preferences ([keyboard](keyboard.md#11-the-terminal)). |

### Presentation, VRR and power

| Variable | Effect |
|---|---|
| `VELA_VRR=1` | Force VRR always on where supported. |
| `VELA_VRR=0` | Force VRR off. |
| `VELA_TEARING=0` | Disable tearing even for applications that request it. |
| `VELA_SCANOUT=0` | Disable direct scanout. Useful for A/B comparisons and debugging. |
| `VELA_READY_WAIT=0` | Apply app commits immediately even if the app's GPU has not finished drawing the buffer, so frames wait for it. Only for comparison: by default commits wait for their fences and the screen never waits for an app. |
| `VELA_LATCH=0` | Disable late latching and render when the backend frame event arrives. |
| `VELA_LATCH_MARGIN` | Set a minimum late-latching margin in milliseconds. When unset, the margin starts at 1 ms and can fall to 0.75 ms on a stable output. An explicit value, including `1`, disables that reduction. Late frames can still increase the margin. |
| `VELA_REALTIME=0` | Disable realtime scheduling for the compositor main thread. |
| `VELA_CAPTURE_UNREPORTED=1` | Don't report screen captures: no taskbar indicator, no automatic Do not disturb. For recordings of Vela itself (`scripts/recording_core.py` sets it); see [screen sharing](screen-sharing.md) §4.3. |
| `VELA_SCREEN_OFF` | Override idle timeout in minutes (fractions allowed). Default is 10 if no stored setting exists; `0` disables idle screen-off. Set, it also enables the idle timeout nested and headless (tests). |
| `VELA_LOCK_ON_IDLE=0` | Turn displays off on idle without locking first. |
| `VELA_LOCK` | Use another locker instead of `vela-lock`, for example `swaylock`. |
| `VELA_POLKIT_AGENT` | Start this polkit agent instead of `vela-polkit-agent`; `0` starts none. Without it, Vela's agent starts only in a real (DRM) session, never nested or headless. |
| `VELA_POLKIT_PROMPT` | For `vela-polkit-agent`: the dialog to run instead of `vela-polkit-prompt`. |
| `VELA_BLUETOOTH` | Start this Bluetooth daemon instead of `vela-bluetooth` ([Bluetooth](bluetooth.md#61-start-and-lifetime)); `0` starts none. Without it, the daemon starts only in a real (DRM) session, never nested or headless. |
| `VELA_UPDATE_DAEMON` | Start this update daemon instead of `vela-update-daemon` ([Updates](updates.md#6-vela-update-daemon)); `0` starts none. Without it, the daemon starts only in a real (DRM) session, never nested or headless. |
| `VELA_RFKILL`, `VELA_SYSFS` | For tests: a fake `/dev/rfkill` and `/sys` for turning Bluetooth on. The shell reads `VELA_RFKILL` and `VELA_SYSFS`; of the daemons, only the test build `vela-bluetooth-testing` does, never the installed one. |
| `VELA_BRIGHTNESS` | Start this helper instead of `vela-brightness` for each output (it gets `ddc <connector>` and the socket in `VELA_BRIGHTNESS_FD`); `0` starts none. Without it, helpers start only in a real (DRM) session. Either way, only DRM outputs get one. |
| `VELA_BRIGHTNESS_FAKE` | A file of fake monitors ([brightness](brightness.md#12-tests)) for `vela-brightness`: helpers then start in any session and for every output, headless included, and never touch the hardware. For tests: only builds with `VELA_BUILD_TOOLS=ON` read it; the packages' `vela-brightness` ignores it. |
| `VELA_BRIGHTNESS_SYSFS` | With `VELA_BRIGHTNESS_FAKE` only: a fake sysfs tree where the compositor looks for backlights and `vela-brightness` reads and writes them, straight into its files (never through logind). For tests, in builds with `VELA_BUILD_TOOLS=ON` only, like `VELA_BRIGHTNESS_FAKE`. |

### Appearance and shell integration

| Variable | Effect |
|---|---|
| `VELA_WALLPAPER` | Override the wallpaper image. SVG, PNG, JPEG and other supported formats can be used. |
| `VELA_ICON_THEME` | Icon theme when none is chosen in Settings or KDE and no `QT_QPA_PLATFORMTHEME` names one ([system appearance](system-appearance.md#5-the-icon-theme-and-the-light-or-dark-mode)). Default: `breeze-dark`. |
| `VELA_NESTED=1` | Set by the compositor for its apps when it runs in a window of another desktop (never inherited otherwise): Settings then treats the nested Alt shortcuts (Alt+E...) as taken. |

## Development and renderer diagnostics

These variables are for diagnosis rather than normal user configuration.

| Variable | Effect |
|---|---|
| `VELA_STATS=1` | Print per-output FPS, frame cost, draw-to-light latency and missed vblanks every two seconds. |
| `VELA_REQUIRE_GPU=1` | Require hardware Vulkan. A session with only [Mesa Lavapipe](virtual-machines.md#without-3d-acceleration) exits at startup. |
| `VELA_VULKAN_VALIDATION=1` | Enable Vulkan validation layers. |
| `VELA_DEBUG=1` | Enable verbose wlroots logging. |
| `VELA_DEBUG_SCANOUT=1` | Log why a fullscreen surface is not eligible for direct scanout. |
| `VELA_DEBUG_DAMAGE=1` | Force full-output damage every frame, bypassing normal damage reduction for diagnosis. |
| `VELA_DEBUG_ANIMATION=1` | Log, per output and frame, the presentation and wall times and each running animation's progress and geometry (position, scale, opacity), and a line when an animation retires (`tests/functional/test_animation.py` reads it). |
| `VELA_DEBUG_SYNC=1` | Make the CPU wait for the GPU on every renderer submission; useful when isolating synchronization problems. |
| `VELA_DEBUG_LINEAR=1` | Force linear render buffers instead of normal tiled/modifier allocation; useful for allocator/modifier diagnosis. |
| `VELA_DEBUG_DMABUF=1` | Trace output commits and DMA-BUF allocation/import, including Vulkan calls and FD identities; see [VM diagnostics](virtual-machines.md). |
| `VELA_ALLOCATOR=auto\|gbm\|vulkan` | Auto selects Vulkan DMA-BUF export on Venus and AMD DRM native context, GBM on other GPUs and writable buffers on Lavapipe. Both explicit overrides require a GPU. See [VM comparisons](virtual-machines.md). |
| `MESA_LOADER_DRIVER_OVERRIDE` | On Venus and AMD DRM native context (`virtio_gpu` + RADV), Vela defaults this to `zink` for launched OpenGL clients, so their buffers come from the Vulkan device too. Explicit values are preserved; see [VM diagnostics](virtual-machines.md). |
| `VELA_DEBUG_INPUT=1` | Enable the virtual keyboard/pointer protocol used by `vela-input`. Off by default for security. |
| `VELA_FILES_TIMING=1` | Make `vela-files` print startup timing data; used by `scripts/measure.sh`. |
| `VELA_STILL=<date and time>` | For still pictures that don't change with when they are taken (`scripts/theme-pictures.py`): the shell's clock and calendar show this ISO date and time, such as `2026-01-14T10:30:00`, and text carets don't blink. |
| `VELA_SCREEN_DUMP_OUTPUT` | Select which output `vela-screen-dump` captures by zero-based index. |
| `VELA_ROUNDED_DUMP=<directory>` | Make any of Vela's Qt programs write, twice a second, every shown item with corners, its position and its radii, for `scripts/check-corners.py` ([visual coherence](visual-coherence.md#612-corners-inside-corners)). |

## Internal variables

The supervisor, session launcher and test harness also use internal variables such as `VELA_WAYLAND_SOCKET_FD`, `VELA_WAYLAND_DISPLAY`, `VELA_BRIGHTNESS_FD`, `VELA_START_LOCKED`, `VELA_RESTARTED`, `VELA_SECRET_BACKEND`, `VELA_SECRET_CONFIGURED`, `VELA_BUILD` and `VELA_TEST_MARK`.

They are implementation details, are not intended as stable user configuration, and may change without notice.

## Examples

Run Vela nested at 1440p/180 Hz with 125% scale:

```sh
VELA_OUTPUT_SIZE=2560x1440@180 VELA_SCALE=1.25 sh scripts/run-nested.sh
```

Compare composited fullscreen rendering against direct scanout:

```sh
VELA_SCANOUT=0 VELA_DEBUG_SCANOUT=1 sh scripts/run-nested.sh
```

Run with Vulkan validation and renderer statistics:

```sh
VELA_VULKAN_VALIDATION=1 VELA_STATS=1 sh scripts/run-nested.sh
```

Force full damage while diagnosing rendering artifacts:

```sh
VELA_DEBUG_DAMAGE=1 sh scripts/run-nested.sh
```
