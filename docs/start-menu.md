# Start menu

Design of the second pass on Vela's Start menu: a search that finds what is
meant and also reaches Settings pages, open windows and quick calculations;
an "All apps" view that stays readable with a hundred apps; pins reordered
by dragging; Lock and Hibernate among the power entries; folder and app
shortcuts beside Power; and a menu that the keyboard reaches entirely; all of it without
making Start any slower to open or to answer a key. As in
the [taskbar's pass](taskbar.md), Windows is one reference among KDE Plasma,
GNOME, macOS and COSMIC, never the rule.

> **Status:** Implemented in [#334](https://github.com/vela-desktop/vela/pull/334)
> (every stage of [§12](#12-stages); 5,000 apps take 0.6 ms per key at the
> 95th percentile on the development machine). **Checked:** 10 December 2026, `8cae03c`.
>
> **Remaining:** real-session checks in [§14](#14-tests) (Hibernate on a
> machine that supports it, Orca reading the announcements, two displays).

## 1. Goals

1. **Instant, always.** Start opens and answers each key within the next
   frame, with a thousand apps as with fifty; every feature below has
   to fit the budgets of §9, or it waits.
2. **Typing finds it.** A typo, a missing accent, an acronym or the
   program's command name still lead to the app; the apps used most come
   first among equal matches.
3. **One box for the everyday.** The same search opens a Settings page,
   brings forward an open window and answers `12*7` or `5 km in mi`,
   without becoming a file indexer.
4. **A hundred apps stay readable.** "All apps" can be scanned and
   jumped through, two apps never look the same, and the user removes the
   clutter they don't want.
5. **The keyboard reaches everything.** Every tile, shortcut and power
   entry, with names that a screen reader can say.
6. **The user decides.** Usage history, shortcuts and hidden apps are
   choices in Settings > Personalization > Start, each with a default that
   suits most people.

## 2. Decisions taken

| # | Decision |
|---|---|
| 1 | Search matches ignoring case and accents, matches substrings, initials and the command name, tolerates one typo, and stops matching inside the whole `Exec=` line (§4.1). |
| 2 | Among results of equal strength, the apps launched more often and more recently come first. The history stays on the computer and can be turned off and cleared (§4.2). |
| 3 | Settings pages are found by name and keywords and opened at that page (§4.4). |
| 4 | Open windows are found by app name and title, and Enter brings the window forward (§4.5). |
| 5 | Arithmetic and unit conversions are answered in the results; Enter copies the answer (§4.6). |
| 6 | Files are **not** searched, not even recent ones (§13). |
| 7 | Pinned tiles are reordered by dragging; an app dragged from "All apps" onto the pins is pinned where it is dropped (§6). |
| 8 | Lock is always among the power entries, Hibernate when logind allows it (§7.1). |
| 9 | Shortcuts to folders and to Settings or Files sit beside Power, chosen in Settings (§7.2). |
| 10 | The keyboard reaches every part of the menu, power menu included (§8). |
| 11 | "All apps" is a list with an alphabet along its side, after Niagara Launcher; there is no grid to choose instead (§5). |
| 12 | "Hide from Start" removes an app from Start entirely, search included; Settings brings it back (§5.4). |
| 13 | Apps installed recently are labelled "New" (§5.6). |
| 14 | The shortcuts beside Power are Settings and Files by default (§7.2). |
| 15 | In the list, a letter marks the first app of its group in a column on the left; the alphabet on the side swells in a wave under the pointer; the pins stay a grid of icons above the list (§5.3). |
| 16 | Open windows have their own group after the apps (§4.3). Enter launches an app except in [Orbit](#orbit-overview), where it brings an existing window forward. |
| 17 | Start stays instant: the budgets of §9 are requirements, measured in CI, not wishes. |
| 18 | No folders of pins, no badges on Start's tiles, no "Update and restart", no clickable avatar (§13). |
| 19 | Choosing a letter narrows "All apps" to that letter's apps; hovering the alphabet only swells it. Each other way to choose a letter and to let go is a switch in Settings, all on by default but the keyboard's (§5.3). |

## 3. The Start menu today

From top to bottom ([StartMenu.qml](../shell/qml/StartMenu.qml)): a search
field that always has the keyboard, "Pinned" (a grid of six columns,
saved by layout in `vela-shell.conf`, §11), "All apps" (the same grid, sorted by
name), and a footer with the user's initial and name and a Power button
whose menu offers Sleep, Sign out, Restart and Shut down.

- **Search** ([appmodel.cpp](../shell/src/appmodel.cpp),
  `filteredIndices`) gives each app one of five fixed scores: the name
  starts with the text (100), a word of the name does (80), the name
  contains it (60), `GenericName=` or `Keywords=` do (40), `Comment=` or
  `Exec=` do (20). It is case-insensitive only: "eclair" doesn't find
  "Éclair", "firfox" finds nothing, "vsc" doesn't find Visual Studio Code,
  and "sh" matches every app whose command line contains `sh`. Ties keep
  the alphabetical order; nothing is learned from use.
- **Pins** are reordered only with "Move to front" in a tile's menu.
  Tiles can already be dragged out, onto the desktop or the taskbar, as
  `text/uri-list`.
- **All apps** is a flat grid. With 150 apps it is long to scroll, two
  names cut at the same point look identical ("Esploratore Avahi per
  ser…" twice in [the 0.1 screenshot](https://github.com/vela-desktop/vela/blob/42c8a07f/docs/screenshots/start.webp)), and
  launchers that a desktop installs for itself (Avahi browsers, KDE's
  menu editor, a second file manager) can't be removed from it.
- **Power** has no Lock, though the shell can lock (`Shell.lock()`, used by
  Super+L), and no Hibernate.
- **Keyboard:** the arrows and Tab move through the tiles; nothing moves to
  the footer, so the Power menu is out of the keyboard's reach. Tiles
  expose no accessible name or role.

### Orbit overview

With the [Orbit variant](theme-system.md#vela-orbit), press Super or click
the sail. The first three visible pins follow Orbit's order. Empty positions
offer navigation actions. The lower half opens Media, Work and System, with
up to six visible launchers per group from the desktop files' categories.
The first pass chooses one app for each task, so several text editors
cannot crowd mail and office apps out of Work. Within a task the most
used app comes first when usage history is enabled (§4.2). Ties follow
catalogue order. Remaining places go to alternatives. The center names
the current group. Click it to go back, or click the center of the main
ring for All apps. Start accepts typing immediately. Esc backs out one
level at a time.

Orbit brings the most recently active window forward when an app
is already open, including on another desktop. This applies to the ring,
the pins, All apps and app search results, which mark running apps as
**Open**. A window result still picks that specific window. An app's
context menu retains its own actions, such as New window. Other Start
layouts keep their existing launch behavior.

Orbit has its own pins, hidden apps, visibility of the pinned section and
shortcuts beside Power. It starts with the usual defaults, even if another
layout was customized first. Vela Official, Expressive and the other layouts
keep sharing the original lists. This lets users arrange the three ring
positions independently of the wider grid. Removing the last pin leaves
that list empty, including after a restart.

The effective `startmenu-variant` chooses the lists, including a Start style
override or a light or dark mode override. This applies to the ring, the
compact view, the desktop's pin command and Settings > Start. Changing
only the taskbar style leaves the lists alone. The Start icon, letter
controls and app usage history remain shared.

On the ring, hold Shift and press Q, W or E for the upper half, A, S or
D for the lower half, or 1 through 6 for a visible window. The numbers
follow the previews on this desktop, including windows on all desktops.
These shortcuts also work during search and in All apps. Both keep
the previews and desktop tabs beside the compact panel. Window matches
use the same criteria as §4.5, including accent folding. Every matching
preview gets an outline, even beyond the five results shown in the list.
Window results show the corresponding preview number when available.
Use Page Up, Page Down or the wheel for more windows. Tab and the arrow
keys visit the choices, Lock, Power and desktop tabs. Enter activates the
selection. Lock and Power stay at the lower right. Searching for an
available session action selects it in the Power menu for confirmation.
Escape cancels the choice.
When [Relay](taskbar.md#93-relay-in-vela-orbit) holds an item, the center
keeps it in the island and All apps moves beside the desktop tabs.

## 4. Search

### 4.1 Matching

Each app's searchable text is prepared once, when the catalogue loads: the
name, `GenericName=`, `Keywords=`, `Comment=`, and the **command name**.
The command name comes from the arguments that `DesktopExec::split()`
already gives the launcher (no second `Exec=` parser): the file name of
the program, without its path, after skipping the usual wrappers:

- `env`, with its options and `NAME=value` assignments;
- `flatpak run`: the value of `--command=` if there is one, else the last
  part of the app id, in lower case (`org.gimp.GIMP` → `gimp`);
- `snap run` and `/snap/bin/…`: the snap's name;
- `sh -c` (and `bash`, `dash`, `zsh`): the first word of the command;
- an AppImage: the file name without `.AppImage` and a trailing version.

All of it is folded to lower case and stripped of accents (NFD, then
without the combining marks); so is the query, so "eclair", "ÉCLAIR" and
"éclair" are the same. The whole `Exec=`
line stops being searched: its paths and flags only added noise.

A match is given a **tier**; an app takes its best tier over all its
fields.

| Tier | Match | Example |
|---|---|---|
| 1 | The name is the query | "kate" → Kate |
| 2 | The name starts with the query | "fir" → Firefox |
| 3 | A word of the name starts with it | "code" → Visual Studio Code |
| 4 | The initials of the name's words start with it | "vsc" → Visual Studio Code |
| 5 | The command name starts with it | "btop" → btop++, "code" |
| 6 | The name or the command name contains it, queries of 3 letters or more | "top" → btop++, "office" → LibreOffice |
| 7 | A word of `GenericName=` or `Keywords=` starts with it | "browser" → Firefox |
| 8 | The name, with one typo (a letter missing, extra, wrong, or two swapped), queries of 4 letters or more | "firfox" → Firefox |
| 9 | The letters appear in order in the name | "thndr" → Thunderbird |
| 10 | A word of `Comment=` starts with it | "spreadsheet" → LibreOffice Calc |

An exact substring (tier 6) always ranks above an approximate match
(tiers 8 and 9). The typo check is a Damerau–Levenshtein distance bounded
at 1, against each word of the name, that gives up at the second
difference: it never builds a full distance matrix.

A query of several words matches when every word matches somewhere
(name, generic name, keywords or comment), and takes the weakest tier of
its words. Tier 9 needs at least three letters, the first at the start
of a word and each of the others at most three letters after the
previous one or at the start of a word, so that short queries don't
match half the catalogue.

### 4.2 Usage

The shell counts launches per desktop id: every app of the catalogue it
starts, from Start (tiles, search, jump list entries), the taskbar,
Super+1…9, custom shortcuts, and shortcuts or files opened from the
desktop. Apps started by other programs (Files, a terminal) aren't seen
and don't count. Each app keeps a
**frecency** score: every launch adds 1, and the score halves every 14
days (stored as the score and the time it was last brought up to date, so
nothing grows over time). The file is
`$XDG_STATE_HOME/vela/app-usage`, one line per app; apps no longer
installed are dropped when the catalogue reloads, and an app's line is
dropped once its score falls below 0.05.

The file is read once, when the shell starts. A launch updates the score
in memory; the file is written atomically (`QSaveFile`) at most once
every 10 seconds after a launch, and when the shell exits, never while
the user types. A file larger than 1 MiB is ignored, lines that don't
parse are skipped, and at most 4,096 apps are kept (the one used least
makes room).

Since every score halves at the same rate, the order of two apps doesn't
change while neither is launched: the model sorts by
log2(score) + time / half-life, computed once per app when the usage
changes, not per key.

Results are ordered by tier, then by frecency, then by name. Frecency never
lifts an app over a stronger tier: "fi" puts the File manager the user
opens every day before Firefox, but "fire" still puts Firefox first.

Settings > Start gets **"Remember which apps I use"** (on by default) and a
**"Clear"** button. Turned off, nothing is recorded, `app-usage` is
removed and the ordering is by tier and name only. "Clear" writes the time
it was pressed (`start/usageClearedAt`, one more if the last press was in
the same second). A running shell takes every new value as a press and
forgets every launch until then, whatever the clock says; starting, it
forgets the launches in the file from before that time. Either way it
writes the file at once. Neither touches `known-apps` (§5.6), which
says nothing about use.

### 4.3 The results

While there is text, the pins and "All apps" give way to the **results**,
rows like those of §5.3, in groups:

- **Calculator** (§4.6), one row, first, only when the query is a
  calculation.
- **Apps**, every match.
- **Windows** (§4.5), at most five rows, always right after the apps,
  even when a title matches better than any app's name.
- **Settings** (§4.4), at most five rows.
- **Power** in Orbit only (§7.1), available commands by name or word
  prefix. A typo cannot suggest a session action. The first activation
  opens Power and highlights the command. Confirm with another press or
  click. Holding Enter cannot confirm the command.

Apps (with their windows) and Settings are ordered by the best tier in
each group: an exact Settings page ("night light", tier 1) comes before
apps that only match approximately; on equal tiers, apps come first. The
order depends only on the query and the installed apps, so the same
query always puts the same kind of result first.

The first row of the first group is selected, so Enter does what the
first result says. Up and Down go through all the groups; an app row's
menu keeps its jump list, and an app's row can be dragged out as its
launcher, like a tile.

`SearchResults` (`shell/src/searchresults.h`) is the list the view shows:
it takes the apps `AppModel` matches for the query, in their order, adds
the other groups as they come, orders the groups and, like `AppModel`,
changes by difference. Each group is a section of one `ListView`, so the
keyboard and the view's recycling cover every result. "No results" replaces "No apps
found", and the placeholder becomes "Search apps, settings and windows".

### 4.4 Settings pages

A catalogue of Settings, shared by Settings and the shell
([settingscatalog.h](../common/src/settingscatalog.h)), gives each page
its id (the one `vela-settings --page` accepts, whose help lists them
from the same table), its title, its parent page and its icon; and the
entries that Settings' own search box finds, a page or a setting on it,
each with its keywords ("Display": resolution, scale, refresh rate,
orientation; "Night light": blue, warm, evening). A row shows the entry,
and where it is: "Night light — System › Display", "Refresh rate —
System › Display". Enter runs `vela-settings --page <id>`, as the
taskbar's "Display settings" does; without Vela's Settings installed
there are no Settings rows. Pages that need something chosen first (a
sound device's properties, an app in Default apps) are never offered.

Matching uses the tiers of §4.1: the entry's title by tiers 1–4 and 6, a
keyword by tier 7; nothing approximate (tiers 8–10), so that a typo finds
apps rather than settings. The texts are translated in their own
context, `SettingsCatalog`, compiled into both programs, so the shell
never names a page differently from Settings; the shell prepares them
when they are first searched and again when the language changes.

### 4.5 Open windows

The windows the taskbar knows about (every desktop, every display) match
by app name (tiers 1–4) and by their title (tier 6: a word of it starts
with the query, or, from three letters, it contains the query); with
several words, each must match one or the other. Dialogs are left out:
their window is the one to find. A row shows the app's icon, the title,
the app's name and the desktop when it isn't the current one ("Konsole —
Desktop 2"); Enter activates the window the same way a click on its
preview does, and the compositor switches desktop when needed. An app's
row in "Apps" still launches a new instance: the row in "Windows" is how
to get back to the one already open. Vela's own panels and the Start
menu are never listed. Titles are folded when they change, not per key;
a window opened, closed or renamed while Start shows results updates
them by difference.

### 4.6 Calculator and conversions

The query is read as a calculation when it contains a digit and an
operator, or starts with `=`; a bare number is not a calculation.

- **Arithmetic:** `+ - * / ^ %`, `×` and `÷`, parentheses, the decimal
  separator of the locale (and `.` always), `pi`, `e`, and `sqrt`, `abs`,
  `ln`, `log`, `sin`, `cos`, `tan` (degrees). An expression still being
  typed ("12*(") shows nothing rather than an error.
- **Conversions:** `<number> <unit> in|to <unit>`: length, mass,
  temperature, volume, area, speed, time, and data sizes (both kB = 1000
  and KiB = 1024). Units by symbol and by English name; the connecting
  word also in the user's language ("in", "a").
- **No currencies:** they need rates from the network.

The rules, where calculators disagree:

| Input | Result | Rule |
|---|---|---|
| `2^3^2` | 512 | `^` is right-associative |
| `-2^2` | -4 | `^` binds tighter than unary minus |
| `2^-3` | 0.125 | a sign is allowed after `^` |
| `10%3` | 1 | `%` between two operands is the remainder |
| `50*20%` | 10 | `%` with no operand after it divides by 100 |
| `1,5+2` | 3,5 (Italian) | the locale's decimal separator; `.` too |
| `1.000+1` | 2 (Italian too) | no thousands separators: `.` is always decimal |
| `1/0`, `sqrt(-1)`, `ln 0` | no row | an undefined result shows nothing, as an unfinished expression does |
| `10^400` | no row | overflow, infinity and NaN show nothing |
| `0 °C in °F` | 32 °F | offsets for temperatures, not only factors |
| `1 GiB in GB` | 1.073741824 GB | binary and decimal prefixes |
| `8 Mb in MB` | 1 MB | unit symbols are case-sensitive (`b` bit, `B` byte, `m` metre, `M` mega); unit names are not |

Arithmetic is done in `double`; the result is shown rounded to 12
significant digits, so `0.1+0.2` shows 0.3, and whole numbers below
10^15 in full (`2^40` is 1099511627776). Without `=`, a bare number
(`42`, `-5`) is not answered.

The row shows the result, formatted for the locale (with the target unit
of a conversion), over the expression. Enter copies the number as text
to the clipboard and closes Start; the row's menu also offers "Copy
expression". The words between two units are "in" and "to", and those of
the user's language (a translatable list: "in|a" in Italian).

The expression is parsed by a small recursive-descent parser in C++
([calculator.h](../shell/src/calculator.h)) with fixed limits (256
characters, 64 levels of parentheses, signs and functions). It is never
handed to a JavaScript or shell interpreter. It has no dependency on the
shell, so Run (Super+R) or a future calculator can reuse it. A query
that has no digit, or neither an operator, a letter nor a space after
it, never reaches the parser.

## 5. All apps

"All apps" becomes a **list**, after Niagara Launcher's: one app per row,
names in full, an alphabet along the side to jump through it. Icons are
recognized faster, but names are read faster than a grid of six is scanned,
and a list has room for the full name and for what tells two apps apart.

### 5.1 What goes wrong today

- **Finding by sight.** An alphabetical grid without landmarks: to reach
  "VLC" the user scrolls and reads names until the V's.
- **Telling apps apart.** Names cut at one line; two launchers with the
  same name (the same app as a package and as a Flatpak) look identical.
- **Clutter.** Launchers nobody opens (Avahi's browsers, "Menu editor",
  a desktop's second set of settings) take as much room as real apps.
- **Nothing new stands out.** An app just installed is somewhere in the
  list, unmarked.

### 5.2 Ways to organize it

| Option | Seen in | For | Against |
|---|---|---|---|
| A. Grid with letter headings and an alphabet to jump | Windows 11, Android | Keeps large icons | Headings break the six columns into short rows; names stay cut |
| **B. List with an alphabet** | Niagara Launcher, Kickoff (KDE) | Full names, room for a second line, the alphabet always in sight | Smaller icons |
| C. Categories from `Categories=` | Kickoff, Cinnamon, Whisker | Grouping by purpose | Launchers are often miscategorized; an app's place is unpredictable |
| D. Pages of icons | GNOME, macOS Launchpad | Positions learned by heart | Needs folders to stay tidy (excluded in §2) |

B is the decision; it is the only layout of "All apps", not one choice
among several.

### 5.3 The list

- **A row** is the app's icon (32) and its name in full, a pixel above
  the body size, on one line, cut at the end only if it doesn't fit the
  panel's width; the second line of §5.5 when it has one. Rows are 48
  high (56 with a second line), with the theme's list highlight.
- **Groups by letter:** the first app of each letter carries the letter in
  a narrow column on the left, the others leave it empty; no full-width
  heading rows, so the list stays one continuous column. Digits and
  symbols go under `#`, non-Latin initials under their own letter when
  the collator gives one, else under `…`.
- **The alphabet** runs down the right edge of the list, every letter
  that has apps (`#` first), sized to fit the list's height. Hovering it,
  the letters near the pointer swell and push out to the left in a wave,
  the one under the pointer the most, on a pale accent pill, the cursor
  a pointing hand; nothing else moves, so a pointer crossing the edge on
  its way elsewhere doesn't shake the list. With reduced motion
  (`Theme.motion` 0) the letters don't move, only the pill marks the
  one under the pointer.
- **Choosing a letter** narrows the list to that letter's apps, the pins
  hidden, the list at its top (`AppModel.letter`; the rows of the other
  letters leave by difference, §9.2, so the letter's own keep their
  delegates). The letter chosen sits on a filled accent pill, in the
  alphabet and beside its first app. The search still looks through
  every app, and the letter comes back once the text is cleared; a
  letter whose last app is hidden or uninstalled lets go by itself.
  A press on the alphabet chooses the letter under it, and a drag along
  it chooses each letter it passes. The other ways, each a switch in
  Settings > Start (`start/letterFilter`, §11), on by default unless
  said:
  - a click on the letter beside the first app of a group, on its own
    pill under the pointer (`listLetter`);
  - the wheel over the alphabet, a letter chosen: a notch a letter, a
    touchpad's 30 pixels a letter (`wheel`); with no letter chosen it
    scrolls the list;
  - a sideways swipe over the list, a letter chosen: the letter after
    when the content would go left (fingers to the left with natural
    scrolling), before the other way, once a swipe, mirrored right to
    left (`swipe`); up and down still scroll the list;
  - the keyboard, **off** by default (`keyboard`): Alt+letter chooses
    it, Alt+Left and Alt+Right go to the one before or after, Backspace
    with no text lets go. Off, Alt+letter selects the first app of that
    letter among all apps, as before.
- **Letting go**, back to all apps on the letter that was chosen, the
  pins above again; each also a switch, all on by default:
  - a chip beside the title, "R ×", a click on it or on the title
    (`chip`);
  - a click on the letter chosen, in the alphabet or beside its first
    app (`clickAgain`);
  - the first Esc with no text; the next closes Start (`escape`);
  - Start opening again: it always opens on all apps (`resetOnOpen`).
- **The pins** stay above the list as today's grid of tiles, in a group
  that scrolls away with the list.
- The wheel and the touchpad scroll as usual; Page Up/Down move a
  screen.
- In a right-to-left language the layout mirrors: the letters on the
  right, the alphabet on the left.
- **Cost:** the wave moves at most the alphabet's ~28 letters, by
  transform (scale and x), never by layout; the list doesn't relayout
  while the pointer moves along it. Rows are plain items, text and an
  icon from the shell's icon cache: no `Shape`, no layer, no effect per
  row.

### 5.4 Hiding apps

A row's menu gets **"Hide from Start"** (key `start.hide`, so it can itself
be hidden in Settings > Personalization > Context menus). A hidden app
**leaves Start entirely**: "All apps", the pins and the search results. It
comes back from Settings > Start, which lists the hidden apps with "Show"
beside each. The list is `start/orbitHidden` for Orbit and `start/hidden`
for all other layouts, by desktop id. Orbit's groups use its hidden list too.

Hidden is not uninstalled and doesn't touch the `.desktop` file: other
desktops and Vela's taskbar (pins, running windows) still see the app, and
Run (Super+R) still starts its command.

### 5.5 Two apps with the same name

When two visible apps have the same name after folding (§4.1), each row
shows a second, dimmed line: the first of these that differs between them:

1. `GenericName=` ("Web Browser" against "Web Browser (Nightly)");
2. the origin: "Flatpak", "Snap", "AppImage", "Web app" (a desktop file
   that runs a browser with `--app=`) or nothing for the system package;
3. the command name;
4. the desktop id, as a last resort, since it is unique.

Apps are never merged by name; the same desktop id is never listed twice.
The same rule replaces the old pin de-duplication by name, which hid the
second app outright; a pinned tile shows the line under its name, in
place of the name's second line. The lines are worked out when the
catalogue loads and when an app is hidden or shown, never per row.

### 5.6 New apps

An app that appears while the shell runs, or since the last time Start was
opened, gets a small "New" label at the end of its row (and a dot on its
letter in the alphabet), until it is launched or Start has been opened
three times since. The known ids are kept in their own file,
`$XDG_STATE_HOME/vela/known-apps`, written like `app-usage` (§4.2), so
turning off usage doesn't reset them and the first start after an update
doesn't mark every app as new.

### 5.7 Flatpak exports

On `main` (0.3.0), installing Flatpak during a session works even though
the running shell keeps the `XDG_DATA_DIRS` it inherited at login. Start
checks the XDG data directories first, in their original order. A hidden
entry there still masks a lower-priority launcher with the same desktop id.
It then adds any missing `exports/share` directories from the user and
system installations, in that order. The defaults are
`$XDG_DATA_HOME/flatpak` (normally `~/.local/share/flatpak`) and
`/var/lib/flatpak`. The installation overrides are `FLATPAK_USER_DIR` and
`FLATPAK_SYSTEM_DIR`. Omitting `/usr/share` from a custom XDG profile
still leaves both installations available. Tests use private installation
paths explicitly. Other installations already in `XDG_DATA_DIRS` keep their
place. Uninstall uses the selected user or system scope, including for
custom paths and symlink aliases of those installations. For an additional
installation it passes the exported app id to Flatpak and leaves
installation selection to its interactive command.

The catalogue watches the nearest existing parent until the export appears,
then follows the export directories and launcher links. It compares device
and inode numbers to reattach watches after a deployment or directory
replacement. It records each directory's identity before attaching an
early watch so that a swap during the first scan also triggers a rescan.
Reading each launcher's identity from its open file avoids resolving the
whole link chain again on each scan. This matters for the catalogue
load budget in §9.1. Scans never run `flatpak` or change the environment
of launched apps.

An icon can arrive after its launcher in an existing `hicolor/<size>/apps`
directory. Starting in 0.3, the catalogue watches these directories and
their parents in native XDG data locations as well as Flatpak exports.
An installer can replace the whole `icons` tree while its old directories
remain alive. On parent notifications the catalogue checks the identity
of `icons` and `hicolor` so unrelated writes to the data directory neither
trigger a scan nor delay one already scheduled.
Qt can remember a failed lookup across a package installation, and Flatpak
can replace a PNG while preserving its name, size and timestamp. Changes
refresh Qt's icon index, invalidate the pixmap cache and update QML icon
URLs without changing the order of native theme search paths.
`shell-appearance-effects` checks the rendered pixels in both cases.
`shell-appmodel-watch` covers installation, search, launch, whole-tree
replacement and removal. `shell-uninstall` checks commands using a
recording terminal in a private directory.

## 6. Reordering pins

A pinned tile dragged within the pinned grid moves there: the other tiles
make room as the pointer passes, sliding with the theme's motion, and the
order is saved on drop (`Shell.moveStartPin(id, beforeId)`: before the
pin it lands in front of, at the end when there is none, so pins hidden
or not installed keep their place in the saved list). A row from "All
apps" dropped among the pins is pinned at that place; a pin dropped on
the list goes back where it was.

The same drag still carries `text/uri-list` for the desktop and the
taskbar. Inside Start the drag also carries
`application/x-vela-start-pin` with the desktop id; the pinned grid's drop
area reacts only to that type **and** to a drag whose source is a tile of
this Start menu (`drag.source`, which is only set for drags inside the
shell's process): another app can offer the same type, but never pins or
moves anything. On drop the id must still be in the catalogue (an app
uninstalled during the drag is ignored); dropping an app already pinned
moves its pin rather than adding a second one; a cancelled drag (Esc, a
drop outside every target) leaves the order as it was. A drop among
the pins doesn't close Start; dragging out of the panel's edge, Start
stays open until the drop, as before, and closes when the launcher is
copied. The drag only ever offers to copy: a file manager must never be
offered to move a launcher.

With the keyboard (§8), Alt+Shift+arrows move the selected pin one place;
the tile menu keeps "Move to front".

## 7. Footer

### 7.1 Power

The Power menu becomes, top to bottom: **Lock**, Sleep, **Hibernate**,
Sign out, Restart, Shut down.

- **Lock** is always there and does what Super+L does.
- **Hibernate** shows when logind's `CanHibernate` answers `yes` or
  `challenge`.
- **Asking logind:** `CanSuspend` and `CanHibernate` are asked
  asynchronously each time Start opens, never with a blocking call (today
  `CanSuspend` blocks once, when the shell starts); the entries follow
  the answers, which arrive long before the Power menu can be opened.
- **Lock before sleep and hibernation.** In 0.3 the compositor monitors
  logind preparation directly on a physical session. It holds a delay,
  locks the desktop, retires the previous authenticator and waits for
  protected presentation on each powered output within logind's time
  limit. A missing presentation leaves the lock engaged. A fresh locker
  can authenticate after reconciliation. This also covers sleep
  initiated outside Start and a shell restart during preparation.
  [SleepGuard](../shell/src/sleepguard.h) retains the earlier ordered
  `watch lock` and `lock-state` fallback until the compositor confirms
  its guard outside a transition. See [the handover and recovery
  rules](power-management.md#protection-across-sleep).
- **Errors:** the call is interactive, so polkit may ask; if logind or
  polkit refuses, or the call fails, the shell shows a notification
  ("Couldn't hibernate") with the reason logind gave.

### 7.2 Shortcuts beside Power

Between the user's name and Power, a row of icon buttons that the user
chooses in Settings > Start > "Shortcuts beside Power": **Settings**,
**Files**, **Documents**, **Downloads**, **Pictures**, **Music**,
**Videos**, **Home folder**, **Trash**. Each is a toggle in a fixed order,
off by default except Settings and Files. Folders open in the default file
manager (the xdg user directories, so the names follow the user's
language); Settings and Files open the apps. Each button has a tooltip and
an accessible name. When they don't fit (many shortcuts, a large font,
a narrow style) the user's name is cut first, down to its initial; then
the shortcuts that still don't fit move, from the end, into a "…" button
that opens them as a menu. Folders open in Vela Files (else in the
default file manager); a shortcut whose folder or program is missing is
left out. The shortcuts' names and icons are worked out when the choice
changes, not when Start opens.

## 8. Keyboard and accessibility

The keyboard stays in the search field, so typing always searches; a
**selection** moves through the menu's parts, shown once a key moves it,
as today.

| Key | Effect |
|---|---|
| Arrows | Left/Right/Up/Down through the pinned tiles, Up/Down through the list and the results; Up from the first item goes to the search field, Down from the last row to the footer |
| Tab / Shift+Tab | Next / previous part: search, pins, All apps (or results), footer shortcuts, Power |
| Left/Right in the footer | Between the shortcuts and Power |
| Enter, Space (with no text) | Activate: launch, open, copy, open the Power menu |
| Menu key, Shift+F10 | The selected tile's menu, at the tile |
| Alt+Shift+arrows | Move the selected pin (§6) |
| Home / End (with no text) | First / last item of the part; with text they move the cursor |
| Page Up / Page Down | A screen of the list |
| Alt+letter (with no text) | The first app of that letter (the keyboard's alphabet; typing a letter alone searches); with the keyboard's way of §5.3, only that letter's apps |
| Alt+Left / Alt+Right (with no text) | With the keyboard's way of §5.3: the letter before / after |
| Backspace (with no text) | With the keyboard's way of §5.3: all apps again |
| Esc | Close the Power menu if open; else let go of the letter chosen (§5.3); else close Start |

Everything else stays with the text field: Ctrl+A, Shift+arrows and the
other selection keys, the clipboard, undo. While an input method is
composing (`inputMethodComposing`), every key goes to it, arrows and
Enter included.

In the Power menu the arrows move through the entries, Enter activates,
Esc goes back to the Power button. Left and Right stay with the text in
the results and the list (there they would move the cursor), and move
the selection among the pins and in the footer. The rules are one pure
function, [startkeys.js](../shell/qml/startkeys.js), tested row by row;
the search field hands every key to Start before the text gets it.

**Screen readers.** Tiles, rows, the alphabet's letters and buttons get
`Accessible.role` and `Accessible.name` (with the second line of §5.5 as
the description), and the selected one reports itself selected. A role
and a name don't make Orca speak a selection that the keyboard focus
doesn't follow, so each selection change also sends an announcement
(`Accessible.announce`, Qt 6.8 or later, polite): the name, the kind
("app", "window", "setting", "result") and the position ("3 of 12").
Whether Orca reads it as expected is one of the real-session checks of
§14.

## 9. Speed

Start is opened dozens of times a day and judged by how fast it answers.
Nothing in this design may make it slower to open or to react to a key
than it is on `main` today.

### 9.1 Budgets

| Measure | Budget |
|---|---|
| Search (match, rank, groups) for one key, 1,000 apps | ≤ 1 ms, 95th percentile |
| The same, 5,000 apps | ≤ 4 ms, 95th percentile |
| A key to the frame that shows its results | the next frame, with no frame missed at 180 Hz |
| Super to Start's first frame | no slower than `main`, A/B as in [performance.md](performance.md) |
| Synchronous file or D-Bus calls while opening or typing | none |
| Loading the catalogue (shell start, an app installed) | at most 10% slower than `main` |
| Shell memory at rest | at most 1 MiB more than `main`, measured as in [shell-memory.md](shell-memory.md) |
| New processes or daemons | none |

The search times are those of the development machine of
[performance.md](performance.md) (Ryzen 9 9950X); CI checks a ceiling
several times higher, against a regression rather than the absolute
figure (§14).

### 9.2 How it stays within them

- **The work is done before the key.** Every app's text is folded, split
  into words and given its initials and command name when the catalogue
  loads; a key folds only the query. Window titles are folded when they
  change; the Settings catalogue when it is first searched and when the
  language changes.
- **Search is C++,** on the shell's thread: at a fraction of a millisecond
  a worker thread would cost more than it saves. QML only shows the
  results.
- **No debounce:** the results follow every key. A delay would be latency
  added on purpose.
- **Cheap checks first:** a tier is tried only if a stronger one failed,
  the typo distance gives up at the second difference, and the
  calculator's parser runs only when the query has a digit and an
  operator.
- **The model changes, it isn't rebuilt.** Before, every key reset the
  whole model (`applyFilter`), so the view destroyed and recreated every
  delegate. The model now compares the new list with the old one
  (`listdiff.h`) and sends removals in ranges, moves and insertions in
  runs, so rows that stay keep their delegates: one more letter usually
  costs a single removal. Past 32 steps (a list turned upside down) a
  reset costs less than the signals, and is used instead.
- **One view at a time:** while there is text, the "All apps" grid is
  detached from its model, so it doesn't follow the keys behind the
  results.
- **Light rows** (§5.3), created only for what is visible: the list is a
  `ListView`; whether it reuses delegates (`reuseItems`) is decided by
  measurement, keeping in mind the delegates that Qt 6.12.1's pool left
  behind in tests ([#325](https://github.com/vela-desktop/vela/pull/325)).
- **Nothing is read from disk on open or while typing.** `app-usage` and
  `known-apps` are read when the shell starts and written later, in
  batches (§4.2); the Settings catalogue is compiled in; logind is asked
  asynchronously (§7.1).
- **Windows come from memory:** the taskbar's window list, which the
  shell already keeps; a key asks the compositor nothing.

## 10. Settings > Personalization > Start

1. Start button icon.
2. Show pinned apps.
3. **Shortcuts beside Power** (§7.2): the toggles.
4. **Choosing a letter** and **Back to all apps** (§5.3): a toggle for
   each way.
5. **Hidden apps** (§5.4): the list, with "Show"; an app no longer
   installed says so.
6. **Remember which apps I use**, with "Clear" (§4.2).
7. Style.

Each is also an entry of Settings' search, and so of Start's (§4.4).

## 11. Configuration

In `vela-shell.conf`, which the shell and Settings both write (the shell
follows Settings' changes as it does for every other key):

| Key | Values | Default |
|---|---|---|
| `start/pinned`, `start/orbitPinned` | desktop ids, in order | built-in list |
| `start/hidden`, `start/orbitHidden` | desktop ids | empty |
| `start/showPinned`, `start/orbitShowPinned` | bool | `true` |
| `start/shortcuts`, `start/orbitShortcuts` | ids among `settings`, `files`, `documents`, `downloads`, `pictures`, `music`, `videos`, `home`, `trash` | `settings, files` |
| `start/letterFilter` | ids among `listLetter`, `wheel`, `swipe`, `keyboard`, `chip`, `clickAgain`, `escape`, `resetOnOpen` (§5.3); `none` for none | all but `keyboard` |
| `start/rememberUsage` | bool | `true` |
| `start/usageClearedAt` | seconds since the epoch | `0` |

In `$XDG_STATE_HOME/vela/`: `app-usage`, the frecency of §4.2, and
`known-apps`, the ids of §5.6.

## 12. Stages

All in PR #334, one commit per group.

1. **Search** (§4): folding, tiers and command name; usage; the results
   list; Settings pages; windows; calculator and conversions.
2. **All apps and pins** (§5, §6): the list and its alphabet, hiding,
   same-name lines, "New"; dragging pins.
3. **Footer and keyboard** (§7, §8, §10): Lock and Hibernate, shortcuts,
   complete keyboard navigation and accessibility, the Settings page.

## 13. Not in scope

- **File search**, recent files included: they stay in Files and in each
  app's jump list.
- **Folders of pins**, **badges on Start's tiles**, a **Recommended**
  section: left to the visual redesign of the [roadmap](roadmap.md)'s 0.4,
  if at all.
- **"Update and restart"** in the Power menu.
- **A clickable avatar** or a picture from AccountsService.
- **Currency conversion**, and any search that needs the network.
- A resizable or full-screen Start menu.

## 14. Tests

Unit tests (`shell/tests`):

- folding and every tier of §4.1, with a counter-example per tier (what
  must not match); several-word queries; tier 9's limits; the command
  name behind `env`, `flatpak run`, `snap run` and AppImages;
- frecency: halving over time, ordering within a tier never across tiers,
  cleanup of uninstalled apps; turning it off removes `app-usage` and
  keeps `known-apps`; "Clear"; writes batched and atomic, none while
  typing;
- the calculator: every row of §4.6's table, unfinished expressions,
  limits, every unit family, both data conventions and case-sensitive
  symbols; fuzzing the parser with random input;
- the Settings catalogue: every id is one that `vela-settings --page`
  accepts, every page of Settings is in it;
- same-name lines (§5.5), the origin detection, the desktop id as the
  last resort;
- the results model: typing and deleting send removals and insertions,
  never a reset, checked by `QAbstractItemModelTester`; the plan of
  `listdiff.h` on hand-picked and 5,000 random pairs of lists;
- the letter of an app for the list and the alphabet, `#`, CJK and
  right-to-left names;
- the order of groups (§4.3) for the same query is always the same.

Benchmarks (`QBENCHMARK`, a synthetic catalogue of 1,000 and 5,000 apps
with real-world names): the search per key, the catalogue's load. CI
fails above a ceiling several times the budgets of §9.1; the budgets
themselves are checked on the development machine before the PR leaves
draft, together with the A/B of opening Start and of the shell's memory.

QML tests (`shell/tests`, Qt Quick Test):

- results groups and their order, Enter on the first row of each kind;
- the alphabet: only letters with apps, hovering chooses nothing, a
  press and a drag choose, a click on the letter chosen lets go only
  when asked, the wheel steps between letters (a touchpad slower), the
  wave stays still with reduced motion; a row's letter as a button;
  the model narrowed to a letter by removals, the search ignoring it,
  the letter let go when its last app goes; Alt+letter;
- dragging a pin within the grid, from All apps, out to the taskbar's drop
  type, and a foreign `text/uri-list` that pins nothing;
- the keyboard table of §8, row by row, including the Power menu; Home,
  End, Ctrl+A and Shift+arrows in the text; keys during an input
  method's composition;
- a drag with the right type from another source pins nothing; a
  cancelled drag; dropping an existing pin; an app uninstalled during
  the drag;
- the catalogue changing while Start is open (an app installed, removed,
  renamed), with the selection kept or moved to a row that exists;
- a language switch while Start is open: Settings rows and headings
  follow;
- every Start style, the scales 100%, 125% and 150%, and a large font:
  footer overflow, the alphabet fitting, rows not cut;
- existing `start/pinned` lists keep working, including pins that
  today's de-duplication by name hid;
- change the Start style in both directions with different pins, hidden
  apps, shortcut lists and pin visibility, then restart with one list empty;
- hiding: the app leaves the list, the pins and the search,
  "Show" brings it back.

Headless (`scripts/run-headless.sh` with `vela-input` and `vela-shot`):
open Start with Super, search, launch, switch to a window found by title
on another desktop, drag a pin, open the Power menu with the keyboard
(without activating its entries: they act on the real computer). Each
test is checked to fail with the feature removed.

Lock before sleep, with a fake logind on a private bus: the inhibitor
is released when the compositor confirms the lock, at the limit without
an answer, and the screen is locked even when `vela-lock` fails to
start.

Real session, by hand: Hibernate on a machine that supports it, and
refused by polkit; Lock; Orca reading the selection's announcements; two
displays with Start on each.
