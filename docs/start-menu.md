# Start menu

Design of the second pass on Vela's Start menu: a search that finds what is
meant and also reaches Settings pages, open windows and quick calculations;
an "All apps" view that stays readable with a hundred apps; pins reordered
by dragging; Lock and Hibernate among the power entries; folder and app
shortcuts beside Power; and a menu that the keyboard reaches entirely. As in
the [taskbar's pass](taskbar.md), Windows is one reference among KDE Plasma,
GNOME, macOS and COSMIC, never the rule.

> **Status:** Draft in PR #334 (29 November 2026). The search, pins, footer
> and keyboard parts reflect the decisions of §2; "All apps" (§5) is still
> being discussed. Nothing is implemented yet.

## 1. Goals

1. **Typing finds it.** A typo, a missing accent, an acronym or the
   program's command name still lead to the app; the apps used most come
   first among equal matches.
2. **One box for the everyday.** The same search opens a Settings page,
   brings forward an open window and answers `12*7` or `5 km in mi`,
   without becoming a file indexer.
3. **A hundred apps stay readable.** "All apps" can be scanned and
   jumped through, two apps never look the same, and the user removes the
   clutter they don't want.
4. **The keyboard reaches everything.** Every tile, shortcut and power
   entry, with names that a screen reader can say.
5. **The user decides.** Usage history, shortcuts and hidden apps are
   choices in Settings > Personalization > Start, each with a default that
   suits most people.

## 2. Decisions taken

| # | Decision |
|---|---|
| 1 | Search matches ignoring case and accents, tolerates one typo, matches initials and the command name, and stops matching inside the whole `Exec=` line (§4.1). |
| 2 | Among results of equal strength, the apps launched more often and more recently come first. The history stays on the computer and can be turned off and cleared (§4.2). |
| 3 | Settings pages are found by name and keywords and opened at that page (§4.4). |
| 4 | Open windows are found by app name and title, and Enter brings the window forward (§4.5). |
| 5 | Arithmetic and unit conversions are answered in the results; Enter copies the answer (§4.6). |
| 6 | Files are **not** searched, not even recent ones (§12). |
| 7 | Pinned tiles are reordered by dragging; an app dragged from "All apps" onto the pins is pinned where it is dropped (§6). |
| 8 | Lock is always among the power entries, Hibernate when logind allows it (§7.1). |
| 9 | Shortcuts to folders and to Settings or Files sit beside Power, chosen in Settings (§7.2). |
| 10 | The keyboard reaches every part of the menu, power menu included (§8). |
| 11 | No folders of pins, no badges on Start's tiles, no "Update and restart", no clickable avatar (§12). |

## 3. The Start menu today

From top to bottom ([StartMenu.qml](../shell/qml/StartMenu.qml)): a search
field that always has the keyboard, "Pinned" (a grid of six columns,
`start/pinned` in `vela-shell.conf`), "All apps" (the same grid, sorted by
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
  ser…" twice in [the screenshot](screenshots/start.webp)), and
  launchers that a desktop installs for itself (Avahi browsers, KDE's
  menu editor, a second file manager) can't be removed from it.
- **Power** has no Lock, though the shell can lock (`Shell.lock()`, used by
  Super+L), and no Hibernate.
- **Keyboard:** the arrows and Tab move through the tiles; nothing moves to
  the footer, so the Power menu is out of the keyboard's reach. Tiles
  expose no accessible name or role.

## 4. Search

### 4.1 Matching

Each app's searchable text is prepared once, when the catalogue loads: the
name, `GenericName=`, `Keywords=`, `Comment=`, and the **command name**
(the file name of the first word of `Exec=`, without its path or
arguments: `btop`, `gimp`, `code`). All of it is folded to lower case and
stripped of accents (NFD, then without the combining marks); so is the
query, so "eclair", "ÉCLAIR" and "éclair" are the same. The whole `Exec=`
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
| 6 | A word of `GenericName=` or `Keywords=` starts with it | "browser" → Firefox |
| 7 | The name, with one typo (a letter missing, extra, wrong, or two swapped), queries of 4 letters or more | "firfox" → Firefox |
| 8 | The letters appear in order in the name | "flx" → Flatpak Explorer |
| 9 | A word of `Comment=` starts with it | "spreadsheet" → LibreOffice Calc |

A query of several words matches when every word matches somewhere
(name, generic name, keywords or comment), and takes the weakest tier of
its words. Tier 8 needs at least three letters and the letters close
enough together (a gap of at most three between two of them), so that
two-letter queries don't match half the catalogue.

### 4.2 Usage

The shell counts launches per desktop id: from Start (tiles, search,
jump list entries), from the taskbar and from Super+1…9. Each app keeps a
**frecency** score: every launch adds 1, and the score halves every 14
days (stored as the score and the time it was last brought up to date, so
nothing grows over time). The file is
`$XDG_STATE_HOME/vela/app-usage`, one line per app; apps no longer
installed are dropped when the catalogue reloads, and an app's line is
dropped once its score falls below 0.05.

Results are ordered by tier, then by frecency, then by name. Frecency never
lifts an app over a stronger tier: "fi" puts the File manager the user
opens every day before Firefox, but "fire" still puts Firefox first.

Settings > Start gets **"Remember which apps I use"** (on by default) and a
**"Clear"** button. Turned off, nothing is recorded, the file is removed
and the ordering is by tier and name only.

### 4.3 The results

While there is text, the grid gives way to a **list of results in
groups**, in this order:

1. **Calculator** (§4.6), one row, only when the query is a calculation.
2. **Apps**, as today's tiles in rows of six, every match.
3. **Windows** (§4.5), at most five rows.
4. **Settings** (§4.4), at most five rows.

The first row of the first group is selected, so Enter does what the
first result says. The arrows go through all the groups in reading order;
an app tile's menu keeps its jump list. "No results" replaces "No apps
found", and the placeholder becomes "Search apps, settings and windows".

### 4.4 Settings pages

A catalogue of Settings pages, shared by Settings and the shell, gives for
each page its id (the one `vela-settings --page` accepts), its title, the
title of its parent page and a list of keywords ("Display": resolution,
scale, refresh rate, rotation, HDR; "Night light": blue light, warm,
evening). A row shows the page's icon, its title and its parent ("Night
light — System › Display"); Enter runs `vela-settings --page <id>` with
an activation token, as the taskbar already does for "Display settings".

Matching uses the tiers of §4.1 on the title (tiers 1–4 and 7) and on the
keywords (tier 6). The titles and keywords are translated; they live in
one source file with its own translation context, compiled into both
programs, so that the shell never says a page's name differently from
Settings.

### 4.5 Open windows

The windows the taskbar knows about (every desktop, every display) match by
app name (tiers 1–4) and by a word of their title (tier 6). A row shows
the app's icon, the title, and the desktop when it isn't the current one;
Enter activates the window the same way a click on its preview does, and
switches desktop when needed. An app's tile in "Apps" still launches a new
instance: the row in "Windows" is how to get back to the one already open.
Vela's own panels and the Start menu are never listed.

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

The row shows the expression and the result, formatted for the locale
with at most 12 significant digits. Enter copies the result as text to the
clipboard and closes Start; the row's menu also offers "Copy expression".

The expression is parsed by a small recursive-descent parser in C++ with
fixed limits (256 characters, 64 levels of nesting). It is never handed to
a JavaScript or shell interpreter.

## 5. All apps

> **Open.** The options below are under discussion; §5.3 is a proposal, not
> a decision yet.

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
| **A. Grid with letter headings**, a heading opens an alphabet to jump to a letter | Windows 11, Android | Keeps the icons (fast to recognize); the alphabet makes 150 apps three clicks away | Headings break the six-column rhythm into short rows; the alphabet is one more overlay |
| **B. List**, icon, name and a second line (`GenericName=` or `Comment=`), with letter headings | Kickoff (KDE), Windows 10 | Full names on two lines; the second line tells apps apart; denser | Weaker for recognizing icons; looks more "technical" |
| **C. Categories** from `Categories=` (Internet, Office, Graphics, Games, Development, System…), as tabs or a side column | Kickoff, Cinnamon, Xfce's Whisker | Grouping by purpose; useful when the name is forgotten | Many launchers are miscategorized or in several categories; an app's place is unpredictable; KDE puts half its apps in "System" |
| **D. Pages of icons**, swiped or scrolled sideways | GNOME, macOS Launchpad | Stable positions to learn by heart | Unordered after the first install, needs folders to stay tidy (excluded in §2) |
| **E. Grid as today, grid by category, list** as a choice in Settings | — | Each user picks | Three layouts to design, test and keep consistent in every theme |

### 5.3 Proposal

- **The grid stays the default and gains letter headings** (option A).
  Each letter is a heading the width of the grid, with the apps under it
  in rows of six; digits and symbols go under `#`, non-Latin initials
  under their own letter when the collator gives one, else under `…`.
- **A click on a heading opens the alphabet** in place of the grid: every
  letter in a grid, those without apps dimmed and inert; a click scrolls to
  that letter. Esc or a click on the same heading goes back. With the
  keyboard, the headings are stops for Up/Down like a row of tiles.
- **A list view** (option B) is the only alternative, in Settings > Start
  ("Grid" or "List"), sharing the headings and the alphabet. It is the
  answer for whoever prefers names to icons; categories (C) and pages (D)
  are not offered.
- **Names on two lines** in the grid, cut in the middle of the second
  ("Esploratore Avahi per… SSH") rather than at the end, and a tooltip
  with the full name and `Comment=` after the usual delay.

### 5.4 Hiding apps

A tile's menu gets **"Hide from Start"** (key `start.hide`, so it can itself
be hidden in Settings > Personalization > Context menus). The app leaves
"All apps" and the pins; it is **still found by search** but placed after
the visible apps whatever its tier, so hiding never makes an app
unreachable and still keeps it out of the way. Settings > Start lists the
hidden apps with "Show" beside each. The list is `start/hidden` in
`vela-shell.conf`, by desktop id.

Hidden is not uninstalled and doesn't touch the `.desktop` file: other
desktops, and Vela's own taskbar, still see the app.

### 5.5 Two apps with the same name

When two visible apps have the same name after folding (§4.1), each tile
shows a second, dimmed line: the first of these that differs between them:

1. `GenericName=` ("Web Browser" against "Web Browser (Nightly)");
2. the origin: "Flatpak", "Snap", "AppImage", "Web app" (a desktop file
   that runs a browser with `--app=`) or nothing for the system package;
3. the command name.

The same rule replaces today's pin de-duplication by name, which hides
the second app outright.

### 5.6 New apps

An app that appears while the shell runs, or since the last time Start was
opened, gets a small "New" label on its tile and its letter heading,
until it is launched or Start has been opened three times since. The
known ids are kept in `$XDG_STATE_HOME/vela/app-usage` with the usage, so
the first start after an update doesn't mark every app as new.

## 6. Reordering pins

A pinned tile dragged within the pinned grid moves there: the other tiles
make room as the pointer passes, sliding with the theme's motion, and the
order is saved on drop (`Shell.moveStartPin(id, index)`). A tile from "All
apps" dropped among the pins is pinned at that place; a pin dropped on
"All apps" goes back where it was.

The same drag still carries `text/uri-list` for the desktop and the
taskbar. Inside Start the drag also carries
`application/x-vela-start-pin` with the desktop id; the pinned grid's drop
area reacts only to that type, so a file dragged from Files into Start
pins nothing. Dragging out of the panel's edge, Start stays open until the
drop, as today, and closes when the launcher is copied.

With the keyboard (§8), Alt+Shift+arrows move the selected pin one place;
the tile menu keeps "Move to front".

## 7. Footer

### 7.1 Power

The Power menu becomes, top to bottom: **Lock**, Sleep, **Hibernate**,
Sign out, Restart, Shut down.

- **Lock** is always there and does what Super+L does.
- **Hibernate** shows when logind's `CanHibernate` answers `yes` or
  `challenge`, asked once when Start is created, like `CanSuspend`. It
  takes the same path as Sleep: the lock screen first, logind's sleep
  delay held until it is up, then `Hibernate`.

### 7.2 Shortcuts beside Power

Between the user's name and Power, a row of icon buttons that the user
chooses in Settings > Start > "Shortcuts beside Power": **Settings**,
**Files**, **Documents**, **Downloads**, **Pictures**, **Music**,
**Videos**, **Home folder**, **Trash**. Each is a toggle in a fixed order,
off by default except Settings and Files. Folders open in the default file
manager (the xdg user directories, so the names follow the user's
language); Settings and Files open the apps. Each button has a tooltip and
an accessible name. With every shortcut on, the user's name is cut before
the buttons are.

## 8. Keyboard and accessibility

The keyboard stays in the search field, so typing always searches; a
**selection** moves through the menu's parts, shown once a key moves it,
as today.

| Key | Effect |
|---|---|
| Arrows | Move through tiles, letter headings and result rows; Up from the first row goes to the search field, Down from the last tile to the footer |
| Tab / Shift+Tab | Next / previous part: search, pins, All apps (or results), footer shortcuts, Power |
| Left/Right in the footer | Between the shortcuts and Power |
| Enter, Space (with no text) | Activate: launch, open, copy, open the alphabet or the Power menu |
| Menu key, Shift+F10 | The selected tile's menu, at the tile |
| Alt+Shift+arrows | Move the selected pin (§6) |
| Home / End | First / last item of the part |
| Page Up / Page Down | A screen of All apps |
| Esc | Close the open overlay (alphabet, Power menu), else Start |

In the Power menu the arrows move through the entries, Enter activates,
Esc goes back to the Power button. Tiles, rows, headings and buttons get
`Accessible.role` and `Accessible.name` (with the second line of §5.5 as
the description); the selected item takes the accessibility focus, so a
screen reader follows the selection although the keyboard focus stays in
the search field.

## 9. Settings > Personalization > Start

1. Start button icon (today).
2. Show pinned apps (today).
3. All apps: **Grid / List** (§5.3).
4. **Shortcuts beside Power** (§7.2): the toggles.
5. **Hidden apps** (§5.4): the list, with "Show".
6. **Remember which apps I use**, with "Clear" (§4.2).
7. Style (today).

## 10. Configuration

In `vela-shell.conf` (the shell's own state):

| Key | Values | Default |
|---|---|---|
| `start/pinned` | desktop ids, in order | today's |
| `start/hidden` | desktop ids | empty |

In `vela.conf` (preferences Settings writes):

| Key | Values | Default |
|---|---|---|
| `start/showPinned` | bool | `true` |
| `start/allAppsView` | `grid`, `list` | `grid` |
| `start/shortcuts` | ids among `settings`, `files`, `documents`, `downloads`, `pictures`, `music`, `videos`, `home`, `trash` | `settings, files` |
| `start/rememberUsage` | bool | `true` |

In `$XDG_STATE_HOME/vela/app-usage`: the frecency of §4.2 and the known
ids of §5.6.

## 11. Stages

All in PR #334, one commit per group.

1. **Search** (§4): folding, tiers and command name; usage; the results
   list; Settings pages; windows; calculator and conversions.
2. **All apps and pins** (§5, §6): headings and alphabet, list view, two
   lines and tooltips, hiding, same-name lines, "New"; dragging pins.
3. **Footer and keyboard** (§7, §8, §9): Lock and Hibernate, shortcuts,
   complete keyboard navigation and accessibility, the Settings page.

## 12. Not in scope

- **File search**, recent files included: they stay in Files and in each
  app's jump list.
- **Folders of pins**, **badges on Start's tiles**, a **Recommended**
  section: left to the visual redesign of the [roadmap](roadmap.md)'s 0.4,
  if at all.
- **"Update and restart"** in the Power menu.
- **A clickable avatar** or a picture from AccountsService.
- **Currency conversion**, and any search that needs the network.
- A resizable or full-screen Start menu.

## 13. Tests

Unit tests (`shell/tests`):

- folding and every tier of §4.1, with a counter-example per tier (what
  must not match); several-word queries; tier 8's limits;
- frecency: halving over time, ordering within a tier never across tiers,
  cleanup of uninstalled apps, turning it off removes the file;
- the calculator: precedence, unary minus, `%`, locale separators,
  unfinished expressions, limits, every unit family and both data
  conventions; fuzzing the parser with random input;
- the Settings catalogue: every id is one that `vela-settings --page`
  accepts, every page of Settings is in it;
- same-name lines (§5.5) and the origin detection;
- the letter of an app for headings, `#` and non-Latin names.

QML tests (`shell/tests`, Qt Quick Test):

- results groups and their order, Enter on the first row of each kind;
- the alphabet: dimmed letters, a click scrolls, Esc goes back;
- dragging a pin within the grid, from All apps, out to the taskbar's drop
  type, and a foreign `text/uri-list` that pins nothing;
- the keyboard table of §8, row by row, including the Power menu;
- hiding: the app leaves the grid and the pins, stays last in search,
  "Show" brings it back.

Headless (`scripts/run-headless.sh` with `vela-input` and `vela-shot`):
open Start with Super, search, launch, switch to a window found by title
on another desktop, drag a pin, open the Power menu with the keyboard
(without activating its entries: they act on the real computer). Each
test is checked to fail with the feature removed.

Real session, by hand: Hibernate on a machine that supports it; Lock;
screen reader (Orca) following the selection; two displays with Start on
each.

## 14. Open questions

1. §5: grid with headings and alphabet as the default, list as the only
   alternative? Or list by default, or categories after all?
2. §5.4: should hidden apps still be found by search (proposed), or vanish
   completely?
3. §5.6: is the "New" label wanted?
4. §7.2: the default shortcuts (proposed: Settings and Files).
5. §4.3: windows after apps (proposed), or before when an open window
   matches more strongly than any app?
