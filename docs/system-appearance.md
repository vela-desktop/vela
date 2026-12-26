# System appearance

Settings → Personalization → Themes → System appearance chooses what Vela
shares with KDE and Qt apps: the system font, the icon theme, and the cursor
theme and size. This document says where those choices are stored, how Vela
writes them without KDE, and how every part of the desktop picks them up at
once.

> **Status:** Implemented. **Checked:** 28 November 2026.
>
> **Remaining:** a run in a real session (§8), and the limits in §7.

Based on the work of Madvith-d in
[#312](https://github.com/vela-desktop/vela/pull/312).

## 1. Goals

1. **Shared.** A font or theme chosen in Vela is the one KDE and Qt apps
   use, and a choice made in KDE's settings shows in Vela. There is no second
   copy that could disagree.
2. **KDE optional.** It works the same with or without Plasma, KDE's
   platform plugin or `kwriteconfig6`.
3. **At once.** The title bars, the pointer, the shell, Vela's apps and
   running KDE/Qt apps change without a restart.
4. **Honest.** Settings offers only what is installed. When a write fails
   or KDE marks the setting immutable, the file stays as it was, the choice
   goes back to what the file says and Settings names the file it could not
   write.

## 2. Where the choices live

KDE's own files. The compositor already read them for the title bars
(`compositor/src/text.c`, `icons.c`), and KDE's platform plugin reads them
for every Qt app.

| Choice | File | Keys |
| --- | --- | --- |
| System font | `kdeglobals` | `[General]` `font`, `menuFont`, `toolBarFont`, `smallestReadableFont`; `[WM]` `activeFont` (title bars) |
| Icon theme | `kdeglobals` | `[Icons]` `Theme` |
| Cursor theme | `kcminputrc` | `[Mouse]` `cursorTheme` |
| Cursor size | `kcminputrc` | `[Mouse]` `cursorSize` (logical pixels, 8–256) |

The font keys are the ones Plasma's font settings write, except the fixed-width
font. Each key keeps its own size and weight; only the family changes.

Each file is read as KConfig reads it, a cascade, most important first: the
user's file in `~/.config`, Plasma's Global Theme defaults in
`~/.config/kdedefaults/`, then the same name in each `XDG_CONFIG_DIRS`
directory (`/etc/xdg`). A Global Theme stores its choices only in
`kdedefaults`: a Plasma user who never changed the cursor by hand has
`cursorTheme` there and not in `~/.config/kcminputrc`. Vela reads it from
there too, so Vela and Plasma show the same cursor and icons. Plasma's
session puts `kdedefaults` in `XDG_CONFIG_DIRS` for KDE apps; Vela's session
does the same (`compositor/src/session.c`), so KDE apps started in Vela see
it too: first, moved there if it was listed lower, and with `/etc/xdg` kept
when the variable named no other directory. Two spellings of one directory
(`/cfg//kdedefaults/`) are one, where it counts most. The title bars' icons
also come from `~/.icons`, as the lists do. Writes go to the user's file only.

The lists hold only what is installed. Fonts come from fontconfig. Icon and
cursor themes come from `~/.icons` and from `icons/` in the XDG data
directories. An icon theme has icon directories (`Directories=` in its
`index.theme`). A cursor theme has `cursors/default` or `cursors/left_ptr`.
So `breeze_cursors` appears only in the cursor list. As in KDE's settings:

- Each theme shows by its `Name=` ("Breeze Dark"), by its directory when it
  has none, and by both when two share a name.
- An icon theme with `Hidden=true` (`hicolor`, `AdwaitaLegacy`: fallbacks
  the specification keeps out of choosers) is listed only when it is the
  choice.
- A `-dark` icon theme whose plain theme is installed is offered as the
  plain one: Vela's apps show the mode's variant of either (§5), and KDE apps
  recolor Breeze's monochrome icons with their palette.
- **System default (…)**, first, names what applies without a choice: a
  Global Theme's, the system's, else the fallbacks (§5, §6). Choosing it
  removes the user's key, so a later Global Theme applies again. The font
  has it too (it removes the five keys), and the cursor size a **Default**
  button beside the field, shown while the size is the user's own.

The installed fonts and themes are read once, when the Themes page opens
(`refreshDesktopThemes()`), not at every look at the lists, and a theme's
cursor sizes once per theme. Settings watches `kdeglobals` and `kcminputrc`
(their cascade) and reads them again when it is shown: a choice made in KDE
meanwhile shows at once, and a change that leaves what the page shows as it
was says nothing.

The cursor size is a field with − and + beside it, from 8 to 256, that always
lands on a size the cursor theme is drawn at. Those sizes are the nominal
sizes in the table of contents of the theme's arrow (its Xcursor file), or of
the theme it inherits (`default` naming Adwaita). − and + go to the previous
or next one: from 24 with Capitaine, + gives 36. A typed size goes to the
nearest; halfway between two, to the smaller, as wlroots chooses. The reason:
wlroots shows the theme's drawing nearest to the size asked, unchanged, so a
size between two would show one of them anyway. A size written elsewhere (by
KDE) shows as the one the pointer really has. A new cursor theme that isn't
drawn at the size in use moves the size to its nearest, in the same write, so
that KDE and the apps that draw their own pointer have the size it shows. When the theme's sizes can't be
read, every size from 8 to 256 is accepted. A question mark beside the field
opens this explanation, with the theme's sizes and what the display scale
does to them (§6).

## 3. Writing without KDE

`common/src/kdeconfig.h` (`vela-kdeconfig`) reads and writes these files the
way KConfig does, and the compositor reads them with the same rules
(`compositor/src/kde_config.h`, for the title bars' font and icons and the
pointer):

- **Line by line.** A write rewrites the key's lines in place. A missing key
  goes at the end of its group, and a missing group at the end of the file.
  Every other line stays byte for byte: comments, other groups, localized
  keys (`key[it]`), flags.
- **KConfig's escapes.** Values are read and written with `\s`, `\t`, `\n`,
  `\\` and `\xNN`. Commas stay as they are.
- **Atomic, under KConfig's lock.** All the keys of one choice go in a
  single replacement of the file (`QSaveFile`), taken under `<file>.lock`, the
  lock KConfig uses. A KDE app saving the same file can't interleave with
  Vela. A failure leaves the old file whole. A symbolic link is followed and
  the file's mode is kept.
- **Immutable is final.** `[$i]` on the file, the group or the key, in the
  user's file or in any file below it in the cascade, makes the write fail.
  That is the administrator's lock, and KDE would ignore the user's value
  anyway. A file below that can't be read to the end refuses it too: its
  lock may be past where the read stopped.
- **Bytes kept.** A line that isn't UTF-8 stays as it was, and so does a last
  line without a newline. `\xNN` escapes are UTF-8 bytes, as KConfig reads
  them, decoded before a value is measured (the compositor's are 255 bytes at
  most: a longer one counts as none, never as a part of itself).
- **KConfig's entries.** `key[$d]`, with or without `=`, deletes the key over
  the files below; a reset removes it with the key's other lines. An
  immutable entry keeps its value over the same key later in its file. The
  cursor size is digits only, no space around them, in Settings as in the
  compositor; the theme and the size come from one read of each file.
- **Never waiting.** A file that isn't a regular file (a FIFO at the path) is
  read as none and never written over, without an open that would wait.
- **System default.** A key can be removed from the user's file, every line
  of it: then the files below decide (a Global Theme's, the system's).

QSettings is not a KConfig reader. It maps `[General]` to its own top-level
keys, reads `Noto Sans,10,-1,5,400,…` as a list (an empty string) and writes a
value with commas in quotes that KDE then keeps as part of the value.
`kwriteconfig6` would be correct but would make KDE a dependency, with a
second code path for systems without it.

## 4. Telling the rest of the desktop

After a successful write, Settings sends:

| To | Message | For |
| --- | --- | --- |
| The compositor | `reload-font`, `reload-icons`, `reload-cursor` | title bars, pointer (§6) |
| KConfig watchers | `org.kde.kconfig.notify.ConfigChanged` on `/kdeglobals` or `/kcminputrc`, the changed keys | what `kwriteconfig6 --notify` sends |
| KDE's platform plugin | `org.kde.KDEPlatformTheme.refreshFonts` | running Qt apps reload their fonts |
| KDE's platform plugin | `org.kde.KGlobalSettings.notifyChange` (1 font, 4 icons, 5 cursor) | running Qt apps reload their icon theme |
| KIconLoader | `org.kde.KIconLoader.iconChanged` | KDE apps empty their icon cache |
| The session, GNOME's settings | `XCURSOR_THEME`, `XCURSOR_SIZE`; `cursor-theme`, `cursor-size` | apps that draw their own pointer (§6) |

Vela's own apps (the shell, Settings, Files) watch `kdeglobals` (its
cascade). When the icon theme changes, `Style.iconRevision` goes up. Every
icon address carries it and the mode (`image://icon/v<n>/l/<name>`,
`Theme.fileIcons`, `Theme.versionedIcon()`), so QML asks for each icon again
with a new theme or mode.

The system font's family is their application font too (`Appearance`), from
`kdeglobals`, with or without KDE's platform plugin; Vela's sizes stay its
theme's. Removed, it gives way to a Global Theme's or the system's, else the
platform's family as it was before Vela changed it. The family the open texts
are in is remembered on its own: KDE's platform plugin may change the
application's font first (`refreshFonts`), not theirs. A Qt Quick text keeps the font it was made with, so a new
application font alone would show only in what is made later: every text
of the open windows in the old family takes the new one at once (its size
still bound), and a text in a family of its own (a monospace one) keeps it.

## 5. The icon theme and the light or dark mode

`[Icons] Theme` is the theme as chosen. Vela's apps show its light or dark
variant to match the mode (`breeze` or `breeze-dark`, `applyIconTheme()` in
`common/src/iconprovider.h`). The variant is never written back. Before this
change, switching the mode wrote the variant into `kdeglobals` and replaced
the user's choice. KDE apps follow the mode by themselves: KIconLoader
recolors the theme's monochrome icons with the app's palette.

Without a choice, the theme is a Global Theme's or the system's, else the
platform's, but only when `QT_QPA_PLATFORMTHEME` asks for a platform theme (the
session sets `kde` when KDE's plugin is installed; any other value, such as
`qt6ct` or `gtk3`, is the user's). If there is none, or it has no icon theme
(`hicolor`), it is `VELA_ICON_THEME`, else Breeze Dark. `hicolor` that was
actually chosen stays `hicolor`. "The platform's" is the theme the platform
named before Vela set its own: once `applyIconTheme()` has given QIcon the
mode's variant, `QIcon::themeName()` is Vela's, and reading it back as the
platform's would make every reload after a mode switch look like a new icon
theme (and load every icon again).

Without `QT_QPA_PLATFORMTHEME`, Qt picks a platform theme from
`XDG_CURRENT_DESKTOP`. In a Vela session that variable follows the password
manager ([credential compatibility](../session/credential-compat/README.md)):
`Vela:GNOME` gave GNOME's Adwaita, which lacks a third of the names Vela
uses, and the shell filled with the generic executable icon
([#431](https://github.com/vela-desktop/vela/issues/431)). 0.2 does so only
with the GNOME backend saved; 0.3.0 also picks that backend by itself when
it is the only one installed or already owns Secret Service. The title bars
never followed the platform (`compositor/src/icons.c`).

A chosen theme may lack icons too. `IconProvider` then draws Breeze's, in the
variant for the address's mode, before the generic icon, so all packages
require Breeze. `common/src/breezeicons.h` finds the file itself instead of
setting `QIcon`'s fallback theme, which belongs to the whole process:
`QIcon::hasThemeIcon()` would find Breeze's names in every theme, and a list of
names or Files' icons by type would leave the chosen theme where it has a more
generic drawing. Setting it only during the lookup isn't enough, because
asynchronous images ask for their icons from another thread.

Earlier versions of Vela wrote the dark variant into `kdeglobals` on every mode
switch. That value is left as it is: it may be a choice made in KDE, and Vela
shows the mode's variant of it anyway. Settings lists it as its plain theme
(`breeze-dark` as Breeze); choosing a theme, or System default, replaces it.

## 6. The cursor theme in the compositor

At startup, and on `reload-cursor`, the compositor reads `[Mouse]
cursorTheme` and `cursorSize` from `kcminputrc` (`cursor_config.c`). Without
them, or with a name that is not a single directory name or a size out of
8–256, it falls back to `XCURSOR_THEME` and `XCURSOR_SIZE`, checked the same
way, else the `default` theme at 24. Settings shows the size by the same rule.
The size is
logical: wlroots loads the theme again at each output's scale, so a 24 px
cursor is 30 physical pixels at 125%. On `reload-cursor` it:

1. creates a manager for the theme and size;
2. shows the current cursor again from it, if the pointer is showing one of
   the theme's cursors (Vela's own, or one an app asked for by name with
   cursor-shape-v1);
3. gives Xwayland its new default cursor, and the X11 apps their theme and
   size (below);
4. destroys the old manager.

`wlr_cursor` holds a manager, and an animated cursor's timer holds its
images, only while one of that manager's cursors is shown. Step 2 guarantees
that nothing holds the old one in step 4. All the pointer image changes go
through `vela_input_set_cursor_name()` and `vela_input_set_cursor_surface()`,
so the compositor always knows which kind is shown. An app's own cursor
surface stays as it is, and so does a hidden pointer: an app hides the pointer
by setting no surface, and a new theme must not bring it back.

### Apps that draw their own pointer

Apps with cursor-shape-v1 (Qt 6, GTK 4, recent Chromium and Electron) show
the compositor's pointer. Many others load the cursor theme themselves: every
GTK 3 app (Firefox, Thunderbird, GIMP), SDL and Java apps, and every X11 app
through libXcursor. They get the same choice, as Plasma's cursor settings
give it to them:

| Who | How | When |
| --- | --- | --- |
| X11 apps | `Xcursor.theme` and `Xcursor.size` in Xwayland's resources, appended beside `Xft.dpi` (`xwayland.c`); the size in the root's pixels, since X11 apps draw 1:1: 24 at 125% is 30 | at Xwayland's start and on every `reload-cursor` |
| Apps Vela starts (Start, Run, Files, the desktop) | `XCURSOR_THEME` and `XCURSOR_SIZE` from `kcminputrc` in their environment (`externalProcessEnvironment()`) | at every launch |
| Apps systemd and D-Bus start (autostart, portals) | the session hook exports them (`vela-session-env`), and Settings updates them after a change (`UpdateActivationEnvironment`, systemd's `SetEnvironment`) | at login and after a change |
| GTK 3 apps | GNOME's `org.gnome.desktop.interface` `cursor-theme` and `cursor-size` (`gsettings`), which GTK 3 reads, also through the GTK portal | after a change; running apps follow at once |

The compositor never changes `XCURSOR_*` in its own environment: they stay
the session's, the fallbacks of §6. The session's environment and GNOME's
settings are touched only in Vela's own session, the display the session hook
marked (`$XDG_RUNTIME_DIR/vela-session-<display>`): never by a test, a nested
Vela or Settings run in another desktop.

## 7. Limits

- **GTK apps' icons and font** come from GNOME's settings, which Vela writes
  only for the cursor. Writing the icon theme and the font there too is a
  separate choice.
- **Font size** is not offered.
- **Running apps that draw their own pointer** without GNOME's settings (X11
  apps, SDL) keep the cursor they started with; the next one they start has
  the new one.

## 8. Tests

- `kdeconfig`: the reader and writer against Plasma's own files. It checks
  the cascade (user, Global Theme, system; immutable below, deleted above),
  a write the system locks, a removed key, bytes that aren't UTF-8,
  escapes, locales, subgroups, `[$d]`, the immutable marks, lines KConfig
  doesn't understand (kept where they are), a busy lock, an unreadable file,
  a directory where the file or its folder should be, a write that changes
  nothing (no file made, none replaced), a symbolic link and the file's mode,
  what `kreadconfig6` reads back (when installed), and the D-Bus messages on
  a private bus.
- `compositor.KdeConfig*`: the compositor's reader, with the same cases as
  `kdeconfig`, the cascade's files from the environment, the session's
  `XDG_CONFIG_DIRS`, and KDE's platform plugin wherever a distribution puts
  Qt's plugins.
- `compositor.CursorEnvironment*`, `compositor.X11Space.ResourcesLines`: the
  session hook's environment, and the resources' lines for X11 apps.
- `process-launch-environment`: an app started by Vela gets the chosen
  cursor, and not a name or size the compositor would refuse.
- `compositor.CursorConfig*`: the compositor's choice of theme and size, from
  `kcminputrc` (a Global Theme's too) or the `XCURSOR_*` variables, with
  names and sizes that don't count.
- `compositor.text`, `compositor.icons`: the title bars' font from a Global
  Theme's `kdeglobals`, and the user's over it; the icon theme read again.
- `settings-preferences` (on a bus of its own): the font without
  `kwriteconfig6` (every key, sizes and weights kept, the smallest readable
  font at 8 points, no quotes, the real `[General]`), the lists as KDE shows
  them (names, hidden themes, folded variants, twins, System default and the
  key it removes), the cursor size moved with a new theme, the font list (sorted, a missing configured family first),
  the icon and cursor lists (a cursor-only theme in the right list,
  `~/.icons`), the chosen theme written rather than its dark variant, the
  compositor's `reload-*` commands on a test socket, an immutable `kcminputrc`
  or `kdeglobals` reported with nothing applied and nothing sent, a Global
  Theme's cursor and the system's lock, the cursor shared with the session
  (systemd on the test's bus, a stand-in `gsettings`) only in Vela's own, and
  the cursor sizes (from an Xcursor table of contents, through `Inherits`; the
  steps of − and +, a typed size snapped to the nearest, only the theme's
  sizes written; any size when they can't be read, none from a file that
  isn't Xcursor).
- `settings-controls` (`tst_cursorsizefield`): the field's − and +, a typed
  size and where it lands, the ends, a size set elsewhere, and the question
  mark's popup.
- `shell-icon-provider`: the configured theme read again at every call, the
  platform's theme not mistaken for the variant Vela set, an explicit
  `hicolor`, `~/.icons` in the search paths, and a test
  `kdeglobals` so the host's theme can't interfere.
- `shell-appearance-effects`: a new icon theme in `kdeglobals` changes the
  `image://icon` prefix once, and the other mode only the mode's part of it;
  without a chosen theme, mode switches and other reloads never change it;
  the system font in the application and in an open window's texts, their
  sizes still bound, a monospace text left alone.
- `functional-system_appearance` (GPU): read on screen. It checks the cursor
  from `kcminputrc` at startup (theme and size), a new theme and a new size
  without moving, a name outside the cursor directories refused,
  over a window border after an app's own cursor, an app's cursor and a
  hidden one left alone, and an animated cursor replaced while outputs come
  and go. It also checks the title bars' icons following a new theme, an
  inactive window's icon staying dimmed, and a title moving after an icon
  that appears. `vela-pattern --cursor surface|hidden` plays the apps.
- `functional-x11-native`: X11 apps' `Xcursor.theme` and `Xcursor.size`, in
  the root's pixels, at Xwayland's start and after `reload-cursor`.

Each test was checked to fail with its fix removed. The cursor tests also run
against an AddressSanitizer build.

In a real session: choose a font, an icon theme and a cursor theme with
Dolphin and Kate open, then check them after a restart of the session.
