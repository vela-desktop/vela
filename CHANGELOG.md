<!-- SPDX-FileCopyrightText: 2026 Brando Giuffrida -->
<!-- SPDX-License-Identifier: GPL-3.0-or-later -->

# Changelog

Notable changes in each Beta release, newest first. The full notes, with
packages and verification steps, are on the
[releases page](https://github.com/vela-desktop/vela/releases). Add a line
under "Unreleased" in the pull request that makes a user-visible change.

## Unreleased

- Task View and Alt+Tab do less work when many windows are open. Moving
  several desktop icons keeps their offsets from the start of the drag.
- Quick Settings keeps the latest Wi-Fi results visible when an older
  request finishes late or a second scan fails. You can retry sharing
  after KDE Connect fails to start.
- Desktop benchmarks now stop and recover more reliably after interruptions.
  Reports show how many frames reached the display and distinguish idle
  power from the total energy spent during a sample. Slow screen capture
  can still confirm a window reached its destination even when the report
  cannot measure the movement.
- The shell uses less video memory at idle and while keeping recently
  closed panels ready to reopen.
- The XDG desktop portal now recognizes the shell and User Account Control.
  Opening the dialog or restarting the portal no longer logs a missing
  application ID.
- The lock screen shows a text cursor in the password field and requests
  the default mouse pointer when it opens or you move between displays.
- The shell uses less graphics memory when you switch between Task View
  and Snap Assist or between a context menu and Snap Layouts.
- Apps installed during a session, including Firefox, now get their icons
  in Start and on the taskbar without signing out.
- Settings > System offers only installed password managers. If yours is
  missing, you can reinstall it or choose a replacement. Vela keeps your
  saved choice until you change it.

- Repeatedly opening dialogs in GTK 4 apps using Vulkan on supported Mesa
  drivers now leaves fewer temporary objects in the compositor.
- Vela can start in a [virtual machine without 3D acceleration](docs/virtual-machines.md#without-3d-acceleration)
  using Mesa Lavapipe with Vulkan 1.4. It keeps live blur and automatically
  prefers a compatible GPU when one is available.

- Sharing a window can recover from a failed buffer allocation when
  starting a capture or resizing the window.

- A Wayland dialog opened by another application can appear over the
  window that requested it, even on a second monitor. If that window is
  on another desktop, Vela signals the dialog there without switching
  desktops.
- If a monitor fails to wake or display its first frame after inactivity,
  Vela retries automatically. A change of power source during wake now
  keeps the correct screen timeout. A GPU failure during compositor
  startup returns control to the supervisor.

- If the taskbar and desktop repeatedly crash, Vela keeps the session open
  and retries with longer pauses. A recovery panel lets you retry sooner,
  open a terminal or sign out. You can minimize it to keep working and
  press Super to retry.

- File Explorer no longer crashes when you type a name with no matching
  first letter before selecting a file.

- In a Vela session, applications using the desktop portal can open and
  save files with File Explorer's navigation and views. For sandboxed
  apps, choose "Allow editing" to let the app write back to the selected
  files.
  Apps can also follow Vela's colors and reduced motion preference.

- File Explorer finishes loading a slow folder even when other apps keep
  adding files. It groups changes into a follow-up refresh.

- File Explorer keeps an unfinished name in the editor when more files
  arrive and the list is rebuilt. F2 brings the Name column back into
  view, and a delayed menu command cannot move the edit to another file.
  A file that appears earlier in the list no longer shifts the editor or
  adds a neighboring file to a new drag selection. The scroll bar reaches
  the last row in large folders. A pasted file stays in view after a refresh.

- Shift-click and Shift-arrow selection in File Explorer now follow the
  original file when the folder is sorted or new files appear. An active
  selection rectangle stops when the rows move. Going up a folder
  reveals the child at its final position even when entries arrive in
  batches. A late folder listing no longer replaces a newer choice.

- When moving files, File Explorer preserves a new save that arrives
  while it removes the copied source. Properties reports permission
  errors and stays open so you can correct a name or retry.

- File Explorer checks the source again after you confirm a replacement,
  including when you merge folders. Properties also checks which file
  you opened before renaming it or changing its permissions.

- Compressing files on the desktop now opens a Files progress window.
  Canceling leaves an unrelated save alone. Undo uses the completed
  archive's actual name. A restore that keeps its Recycle Bin record
  tells you where the file went.

- File Explorer checks the selected items again before permanently deleting
  them. It reports each outcome and offers to review files left behind by
  interrupted deletions. Emptying the Recycle Bin from Files or the desktop
  leaves later arrivals alone.

- Deleting a file inside a folder in the Recycle Bin now preserves the
  restore information of a separate item with the same name.

- Properties saves Read-only and Execute together. If another app edits
  the file while permissions change, even through a symbolic link, you
  can review the current permissions before trying again.

- Touchscreens now work in Wayland and X11 apps. You can drag windows by
  their title bars, press and hold for a menu, and scroll with two fingers
  in apps that expect a mouse. A pen works as a pointer, including its
  side buttons (#94).

- Swipe in from the left for Task View, from the right for Notification
  Center or from the bottom for Start. Tap a group on the taskbar to see
  its windows, or swipe a notification to the right to dismiss it. You can
  adjust gestures, tap timing and the touch indicator in Settings.

- An app that hangs no longer freezes the taskbar and panels for a moment
  when you press a media key or open its icon's menu.

- On displays that consistently finish frames on time, Vela can pick up
  input up to a quarter of a millisecond later for the same refresh.
  After a pause or a late frame it returns to the full safety margin.

- Vela keeps a window's title within reach after a move, a restore or a
  monitor change. It also brings back Wine and Proton games that disappear
  when leaving fullscreen because their saved position is off screen.
- Wine and Proton games no longer lose a title bar's worth of height
  each time they switch back to a window.
- The lock screen follows your desktop background or a picture you choose in
  Settings → Personalization → Lock screen. Preview the clock there and opt in
  to playback controls. The password stays on one display, accepts dead keys
  and Compose, and has an on-screen keyboard. The clock shows battery status
  when available.

- In **System → Power & battery**, set separate screen-off and suspend
  times on battery and when plugged in. Automatic suspend stays off until
  you choose a time or accept the laptop defaults. File transfers, updates
  and applications can keep the computer awake.
- On a laptop the battery is a button of its own on the taskbar. Click it
  to change the power mode or open the power settings, or point at it for
  the charge and the power source.
- The compositor protects the desktop across sleep and resume even when
  the shell restarts. Display brightness keys show the level on the
  selected monitor and keep that target while held.
- Unplugging or disabling the monitor that shows the authentication dialog, or
  closing a laptop's lid over it, no longer loses it. The dialog moves to
  another monitor, or waits for one, with what you had typed. Before, it
  disappeared, the app kept waiting and later requests queued behind it. While
  Vela waits for the dialog to come back, what you type is discarded. If it
  doesn't come back within about two seconds of having a monitor for it, the
  windows get the keyboard again.

- Quickly hiding and reopening a dialog while its last frame is still
  rendering no longer disconnects the app or closes the desktop session
  when Vela is waiting for that frame.

- After a touch, moving the mouse over a taskbar button shows its
  preview or tooltip again. Pressing a preview with a finger or pen
  keeps it open until you release or cancel.

- Opening and closing menus repeatedly uses less memory. Vela now
  releases the shader for each shadow strip when it removes the menu.

- Menus in File Explorer and the shell keep the chosen item when labels
  change or entries move. Dialogs keep keyboard focus as text wraps.
  File Explorer and Settings share navigation, breadcrumbs and preference
  controls with the rest of Vela. Page titles use the available space on
  first open. Menus and choices resize when the font changes. Both existing
  looks remain available.

- While you choose a password manager in Settings, screen reader actions
  can no longer switch pages or activate Undo behind the dialog. Closing
  it returns focus to the previous control when it is still available.

- Scrolling with the mouse wheel reaches the end of lists with uneven
  rows, even when the last row is taller than expected.

- After a long scroll in File Explorer, selected icons show their own
  highlight immediately, including on Qt 6.7 and 6.8.

- Vela can be compiled on x86-64 CPUs older than x86-64-v3. They are still not
  supported, Vela may not run at full performance on them, and the packages do
  not change. `vela-update` warns, asks whether to continue and builds for the
  CPU, and the session then starts on it. An update to a Beta package, which
  can't run there, stops before downloading it ([older CPUs](docs/hardware.md#older-cpus)). Thanks to @Samenal-sys for
  part of the code (#502).

- Steam, SDL games and media players can keep the screen on and prevent
  automatic locking through `org.freedesktop.ScreenSaver`. Closing the app
  releases its requests. You can still lock the screen at any time.

- Quick Settings and the Power page show the power source separately from
  the battery's charge and state. A laptop can be plugged in while charging
  is paused or the battery is discharging. Selecting the battery in Quick
  Settings opens Power. Battery alerts also follow the laptop's own packs
  when UPower displays a UPS.

- File Explorer, Settings and the authentication dialog now draw with Vulkan,
  like the shell and the compositor, instead of OpenGL. Apps opened from File
  Explorer and Settings keep their own graphics settings. Closing or
  reopening a window on Qt 6.7 and 6.8 no longer crashes the app when
  Wayland retires its Vulkan surface.

- Tooltips, menus and window previews are no longer hidden. The tooltips of the
  icons in the taskbar's hidden icons panel appeared behind it and now rest
  beside it, and the taskbar's tooltips and previews show above open panels such
  as Start. The tooltips and menus of Wayland apps that reached the taskbar went
  behind it and now stay clear of it. In File Explorer the status bar's tooltips,
  and in Settings the "..." menus near the bottom, were cut by the window's edge
  and now open upwards.

- Choosing a window on the taskbar, or its preview, while Task View or Snap
  Assist is open closes them and goes to that window. Before, they stayed open
  over it (#488).

- The dialogs of a fullscreen app stay in front of it, and of the dialog each was
  opened from, also with several monitors and when another window or Start comes
  to the front (#488).

- Experimental: on NixOS, `nix run github:vela-desktop/vela` builds Vela and opens
  it in a window, without installing it. The flake's module installs Vela as a
  session of the login screen ([NixOS](docs/nixos.md), #475).

- Logging out of Vela and back in within a few seconds starts a complete session
  again. On Fedora 44 and 45, autostart apps, file dialogs and screen sharing
  could be missing until the next login.

- For packagers: `VELA_BUILD_UPDATER=OFF` builds Vela without its updater, for
  distributions where only the system updates it, and Settings says so.
  `VELA_INSTALL_SYSCONFDIR` chooses where the files for `/etc` are installed.
  These prepare the experimental NixOS support (#475).

- Clicking a notification lets the app that sent it come to the front, also when
  its window is minimized, on another desktop or behind a fullscreen app.
  Before, its taskbar button only flashed. Apps still can't come to the front on
  their own (#449).

- Text in Files is even again on systems with KDE's Plasma integration
  installed: some letters looked blurred or thicker than others, most of all
  at fractional scales.

- On the lock screen, holding Backspace keeps deleting at the key repeat rate
  chosen in Settings, and Ctrl+A selects the whole password so that Backspace
  or typing replaces it. Ctrl with a digit or a punctuation mark no longer
  types it into the password. With several displays, unplugging the one in use
  while locked leaves the keyboard working on the others (#450).

- A Windows game started from Steam shows its icon and name in the taskbar,
  Alt+Tab and the title bar when it has a shortcut in Start, and shares the
  button of its pinned shortcut. Without a shortcut Vela also looks for
  the icon Steam installed. Games and other apps can supply their own
  window icons on Wayland and XWayland, including apps run with Wine (#446).

- Dates follow the interface language and its region everywhere in Vela, so
  American English shows the month first. Settings > Date & time has a new
  Date format to choose another order. `LC_TIME` is not consulted: with an
  American system and European dates, choose them there (#451).

- Closing and minimizing a window are visible again: it fades over the whole
  animation, and a minimized one stays opaque until it is near its taskbar
  button. Maximizing, snapping and restoring are one continuous motion, with no
  second image of the window. Notifications slide and fade out when dismissed
  or expired (#452).

- Animations are a little shorter all over Vela: closing a window takes 150 ms
  instead of 200, opening, minimizing and maximizing 200 instead of 250, and
  switching desktops 250 instead of 300. The duration slider in Settings still
  scales them (#452).

- The mouse wheel scrolls every list in Vela by the same distance, and turning
  it quickly no longer loses notches. Files moved only a fraction of the
  expected distance. The lines per notch in Settings > Mouse now apply in full
  (#447).

- "Choose another app" has a search field: type part of an app's name and
  press Enter to open the file with the best match (#447).

- "Open with" and Settings > Default apps also offer apps that open a file
  type but are in no menu, such as Wine for Windows programs (#448).

- Vela's benchmark suite now generates a printable English report and an
  offline explorer with interactive charts, repetition filters and CSV
  export. Release comparisons list what changed and explain which results
  can be compared.

- Icons no longer turn into a generic gear when Vela uses GNOME's password
  manager: Vela uses Breeze unless you choose another icon theme, and takes
  from Breeze the icons that theme lacks (#431).

- On Fedora, `vela-update` now installs every package that a local build
  needs, so the build no longer stops while CMake generates its files
  (#426).

- Windows keep their normal size and position when you switch snapped sides
  quickly or cancel a keyboard resize, including X11 windows and apps
  that draw their own shadows. At fractional scales, floating
  windows keep their last row and column, and side-by-side windows at 175%
  can fit both outer edges on screen (#413, #416).

- In virtual machines using Mesa Venus, Vela stays responsive while another
  application is using the GPU heavily (#412).

- On AMD GPUs using RADV, an app that reuses buffers with implicit
  synchronization no longer stalls animations in other windows (#438).

- Settings offers a language once any Vela app has a finished translation.
  Spanish (Spain) also picks up Weblate's European Spanish catalog.
  Apps without that translation fall back to English.

- Start now finds Flatpak apps and their icons even if you install Flatpak
  during the current session. You can search for and launch them immediately
  without signing out (#408).

- Switching desktops or minimizing a window releases its pointer lock and
  ends any window move or resize. Hidden windows stay hidden during animations,
  and a desktop shortcut no longer sends an arrow key to the newly focused app.
  X11 windows reopened during a desktop switch accept clicks again.

- Clicking another mouse button while moving or resizing a window no longer
  interrupts the drag, including in Qt apps with their own title bars.
  A drag continues while a second mouse holds the same button.

- With Sticky Keys enabled, releasing Ctrl before an arrow key restores
  the normal step when moving or resizing a window with the keyboard.

- Fullscreen windows follow display scale changes, and X11 games use the
  exact display resolution at fractional scales without covering the next
  monitor. Reverting a display preview brings windows back to the original
  monitor. Maximized windows remember their normal size when a larger
  monitor disconnects and returns. Restoring a window after a scale change
  keeps its title bar within reach.

- Icons in the system tray and across Vela stay sharp at 100% and fractional
  scales. Open Wayland windows now redraw at the new scale when you change
  it, even if the windows stay in place. Thanks to @juan-giovanolli (#370).

- The shell, Settings, Files and authorization prompt no longer link
  directly to private Qt APIs, reducing the risk of startup failures after
  Qt updates. Settings uses an opaque background outside Vela.

- Quick Settings and Notification Center keep their shadows as they
  slide past their resting position with Expressive motion enabled.

- Vela uses only the password manager you chose. On a computer with both
  Plasma and GNOME installed, the login could start KWallet and GNOME
  Keyring (or oo7) together, so apps saved passwords in different places
  and Vela warned that the password manager was unavailable. With a choice
  saved in Settings > System, Vela now stops the other one when it signs in,
  and KWallet is unlocked with the login password as in Plasma. If Plasma or
  GNOME then logs in alongside Vela, its password manager can start again.
  With only one of them installed Vela uses it without asking; with both installed
  and no choice yet, a window explains that the session is provisional
  until you choose.

- Logging out of Vela while a Plasma or GNOME session of the same user is
  still running no longer breaks that session: Vela used to clear the display
  and desktop variables in the user's shared systemd environment even after
  the other session had replaced them, so apps started there afterwards could
  not find their display. Vela now removes only what is still its own.

- A `vela-compositor` that can't find its session hook or a helper program,
  such as one built for another install layout and copied over an installed
  Vela, now logs an error that names the compositor's directory and the
  libexec directory it searched, and how to build a matching one. The missing session hook, which leaves the services
  that D-Bus and systemd start without a display, was only an INFO line. The
  development guide lists the build options that match each package. Thanks to
  @20plays.

- German: the shell, Files, Settings, the lock screen and the authorization
  prompt, chosen in Settings > Time and language or from the system's
  language.

- The benchmark CLI adds campaign planning, resumable instrument checks and
  offline reports with verified evidence and preserved export checkpoints.

- The benchmark CLI measures native Wayland input, animation and paired CPU/GPU
  workloads in isolated Vela and Plasma sessions.

- By default, `vela-bench run` now also checks fractional scaling and
  measures session CPU and memory use on Vela and Plasma. It records
  energy use when supported counters are available.

- Choosing an entry in a notification area menu no longer acts on another
  app when the icon's own app quits while the menu is open.

- In Files, "Open" and "Delete permanently" in the right-click menu act on the
  files the menu was opened on, even if a copy that finishes in the meantime
  changes the selection.

- Turning Bluetooth or automatic update checks on and off quickly no longer
  shows an error about a request you have already changed. If their service
  restarts, the switch shows its actual state right away.

- Files picks up a theme or a menu preference changed while it was starting.

- Unpinning the last file in a jump list with no other visible entries closes
  the menu. An invisible one used to take the next click.

- Screen readers announce what each switch, drop-down and slider in Settings
  is for.

## 0.2.1 — 22 December 2026

- Files now compresses the selected files from different folders, even
  when they share a name. It reports success and offers Undo only after
  the archive is complete.

- The Ubuntu package now requires `libarchive-tools` for Compress and
  Extract All. The Fedora package requires the default Breeze icons
  even when optional dependencies are disabled.

- The updater now verifies the signed provenance of the exact package it
  installs after authorization, on both Beta and Experimental downloads.
  Experimental no longer suggests installing cached files directly after
  a failed build. On Fedora and Ubuntu, Beta `--force` now reinstalls an
  already installed version.

- **Copy as path** in Files and on the desktop now quotes each path for a
  POSIX shell. Pasting several paths passes them as separate arguments.

- When a move requires copying, Files leaves newly added files behind
  if the copy did not include them. If copying or syncing an item fails,
  Files keeps that item's source. Files checks that an item approved
  for replacement still matches and that a new name is still free.
  Another program can still change an approved item between the last
  check and the rename. On NFS and some FUSE filesystems, it can also
  take a new name in that interval. Files no longer offers to undo a
  merged move by moving the entire destination folder. During a merge,
  Files reports an error if it would need to follow a folder link in
  the destination (#407).

- Copying a named pipe or another special file in Files now reports an
  error instead of blocking the transfer (#407).

- Signing out with Settings or Files open no longer crashes Qt when it
  tries to reconnect. Both apps can still reconnect after a compositor
  crash (#397).

- X11 games under Wine, such as STRAFE, regain focus and resume after
  switching away and back: Vela now tells X11 windows when they are
  minimized or restored. A fullscreen game restored from the taskbar or
  with Alt+Tab no longer minimizes itself again at once, and one Alt+Tab
  brings back a fullscreen game that minimized itself when left. A game that
  locked the mouse lets it go as soon as it is minimized, so the cursor is
  back on the desktop right away. An X11 game still playing music while it
  is minimized, covered or on another desktop no longer stutters. Thanks to
  @20plays.

- The authorization dialog's own code no longer leaves copies of the password
  in freed memory: the answer it sends, the line the agent reads and the
  answer the agent parses are wiped before they are freed. Qt's text field
  and the libraries that take the password to PAM keep their own copies.

- The shell no longer restarts at random when a panel opens again while the
  GPU is busy, such as when starting a browser: the compositor used to send
  the panel a configure that it then forgot, and closed the shell for
  acknowledging it. Thanks to @cyberdarius for the report.

- The lock screen keeps the typed password in one fixed buffer, wipes it
  after use and never writes it to a core dump. It gives the password only to
  a hidden password prompt, and reuses its images instead of allocating a
  full-screen one for every key.

- Bluetooth and the updater recognize sandboxed apps by the same rules as the
  compositor: they no longer refuse classic Snap apps, and a strict Snap app
  can no longer hide its sandbox by covering the files that reveal it.

- In Files, the column borders in the Details view can be dragged to any
  width again.

- On Fedora, the package now installs `bsdtar`, which Files needs for
  Compress and Extract All.

- `vela-update` chooses how many files to compile at once from the CPUs and
  the free memory on Arch, Fedora and Ubuntu, and `--jobs` now works where
  `makepkg.conf` sets its own value (#401).

- Ubuntu packages match Arch and Fedora: File Explorer's quick preview plays
  videos and sounds (`qml6-module-qtmultimedia` is recommended), the Beta
  package installs Cosign itself, and NumPy and Pillow, used only by tests,
  are no longer installed. Fedora packages require `sudo`, which the
  updater uses.

- `VELA_CPU_TARGET` (such as `znver5` or `native`) now applies to local
  Experimental builds on Fedora and Ubuntu too, not only on Arch.

## 0.2.0 — 1 December 2026

- Brazilian Portuguese: the shell, Files, Settings, the lock screen and the
  authorization prompt, chosen in Settings > Time and language or from the
  system's language. Thanks to @arthurlozano.

- The shell renders with Vulkan, like the compositor, instead of OpenGL.
  Apps started from the shell keep the graphics settings they inherit.

- The shell uses less memory: clipboard images keep a preview sized for the
  screen, large notification images are scaled down, and tray icons and
  hidden panels hold less. Clipboard history keeps its scroll position and
  selection when the history changes. A panel hidden for 10 seconds gives
  its graphics memory back.

- Strict and devmode Snap apps now stay behind the same compositor security
  boundary as Flatpak apps: they cannot use session-wide screen capture,
  clipboard, window, output, desktop or command-socket privileges merely by
  connecting through the regular Wayland socket. Classic snaps are not
  sandboxed and keep them, as do the programs they start.

- An app can no longer freeze the session through the name it gives its
  window. Title bars take that name only as an icon name, never as a path to
  a file, and refuse icon files that would make the compositor wait (a FIFO,
  a device), are larger than 8 MiB or are drawn over 4096 pixels on a side.

- File and folder icons in Files and on the desktop stay colored at sizes
  between the icon theme's own: with Breeze, Files' Quick access tiles and
  the desktop's small icons at 125% showed the monochrome icons meant for
  menus.

- With Breeze, the Start entries of Settings and of Start's search, and the
  volume mixer button of Vela Expressive's Quick Settings, show their icons
  instead of a placeholder; and
  the keyboard drawn before adding a layout no longer piles a letter key's
  AltGr characters on top of each other.

- Settings → Personalization → Themes chooses the system font, the icon theme
  and the cursor theme and size, shared with KDE and Qt apps, or goes back to
  the system's default. The choices of KDE's settings and of a Plasma Global
  Theme now apply in Vela too. They apply at once: title bars, the pointer,
  Vela's apps and running KDE apps; GTK 3 and X11 apps get the cursor too.
  They also work without Plasma or kwriteconfig6. Switching between light and
  dark no longer replaces the chosen icon theme with its dark variant in KDE's
  settings. Based on work by Madvith-d.

- The volume indicator, Start and the other panels opened from the keyboard
  (Quick Settings, the notification center, Task View, the clipboard, Alt+Tab,
  the Win+X menu, the Caps Lock and desktop displays) appear on the display
  you are working on (the focused window's, else the pointer's), not always on
  the main one. With a video fullscreen on a second monitor, the volume keys
  seemed to do nothing: the indicator was appearing on the other screen.

- Start's search ignores accents and case, forgives a typo, matches initials
  and command names, learns which apps you open (Settings > Start can clear
  it) and also finds Settings pages, open windows, calculations and unit
  conversions. All apps is a list with an alphabet along its side, where
  apps can be hidden from Start, apps with the same name are told apart and
  new apps are labeled. Pins are reordered by dragging. The power menu adds
  Lock and Hibernate, and shortcuts to Settings, Files and your folders sit
  beside it. Every part of Start can be reached from the keyboard.

- After a crash Vela recovered from, a notification offers to create a
  report, with the time and category filled in. Vela Report is also in
  Settings > System > About. Reports have Display, Audio, Bluetooth and
  Screen sharing categories, can include crash stack traces after a separate
  confirmation, and come with issue text to paste on GitHub. On Beta
  installs, reports include Vela's version, which they missed.

- The battery icon in the taskbar, Quick Settings and Settings shows the
  battery's charge; it always looked nearly full. Settings > Power says
  "Fully charged" instead of "Charging" for a full battery on its charger.

- Window titles keep all their letters' ink (a title starting with "j" lost
  its tail), stay inside the title bar with fonts taller than it, and move
  with the window to the pixel at fractional scales.

- Large compositor state replies now reach slower IPC clients in full. The
  lock screen can finish a clean unlock and works from build paths containing
  an apostrophe. Dark blurred panels use finer dithering.

- Keyboard settings have their own section in Settings, with Layouts and
  Typing pages. When no layout is chosen, Settings shows the one in use and
  where it comes from (the system, or the XKB_DEFAULT_* variables). Vela no
  longer takes the layout from KDE's settings.

- Adding a keyboard layout lists every layout the system has, including
  EurKEY, APL, the phonetic alphabet and the layouts in your own XKB rules,
  grouped with their variants, named in Vela's language and found by name,
  language or country. Settings allows up to four layouts, as many as Vela
  can switch between.

- Before adding a layout, Settings draws its keyboard (ISO, ANSI, JIS or
  ABNT2) with every level's characters and lets you type with it in a
  test field, dead keys and Compose included, without changing the layout
  in use. Installed layouts have the same Preview.

- Settings > Keyboard > Typing chooses what the Caps Lock key does (Ctrl,
  Esc, Backspace or nothing), a Compose key, swapped Ctrl and Alt or Alt
  and Win, and a numeric keypad that always types digits. Other XKB
  options in vela.conf are kept. The system's XKB options (localectl) now
  apply with layouts chosen in Settings too, until Settings changes one.

- Num Lock can be on when Vela starts, off, or as it was at the end of the
  last session (Settings > Keyboard > Typing, as asked in #214). Caps Lock
  and Num Lock are now shared by every keyboard, and changing the layout
  no longer turns them off.

- The lock screen says when Caps Lock is on, under the password field, and
  the authorization dialog now reads Caps Lock's real state instead of
  guessing it from the letters typed.

- Turning Caps Lock on or off shows *Caps Lock on* or *Caps Lock off* at
  the bottom of the screen for a moment, on the lock screen too, unless
  the key does something else. *Show Caps Lock on screen* in Settings >
  Keyboard > Typing turns it off.

- Settings > Keyboard > Custom shortcuts: your own key combinations to
  open an app, run a command, or open a link or file. Recording catches
  Win and Vela's combinations; Vela's and the reserved ones are refused,
  and those without Win need a confirmation, since apps use them.

- Shortcut modifiers are now exact, so Win+Shift+E no longer opens Files
  and Win+Shift+L no longer locks: those combinations are free for apps
  and custom shortcuts. Letters follow the layout in use (Win+Z where the
  Z is printed, on AZERTY too) and work with a Russian or Greek layout
  active; Print alone opens the Snipping Tool.

- *Open Start with the Win key* in Settings > Keyboard > Typing: turned
  off, the Win key by itself no longer opens Start, while Win shortcuts,
  the taskbar numbers and the Start button keep working.

- Settings > Apps > Default apps has a *Terminal* row: *Automatic* or one
  of the installed terminals. Win+Enter and updates now open the same
  terminal. The packaged `xdg-terminal-exec` handles XDG choices and
  profile actions. `VELA_TERMINAL` remains available as an override
  when there is no explicit Vela preference.

- Closing a laptop lid with an active external display temporarily turns off
  the built-in panel. Reopening the lid restores its display settings.
  System suspend on lid close follows the system's logind policy.

- The Fedora and Ubuntu packages require the wlr portal backend, and the
  Ubuntu package recommends the GTK one, so file choosers in sandboxed apps,
  screenshots and screen sharing work after a normal installation.

- Display layouts keep monitors from overlapping. Unplugging a monitor closes
  gaps that would otherwise trap the pointer on one screen.

- The taskbar filters windows by desktop and display, opens keyboard-accessible
  previews on click, and adds Super+number shortcuts, attention indicators,
  app badges and progress, a tray drawer chosen icon by icon (drag an icon in
  or out of "^", its menu, or Settings), and drag-to-pin and drag-to-raise.
  The taskbar can sit at the bottom, the top, the left or the right of the
  screen (Settings > Personalization > Taskbar > Taskbar position).

- Context menus: the entries apps add (KDE service menus) are in the menu
  itself, with no "Show more options"; Settings > Personalization > Context
  menu hides the entries it lists, menu by menu. Start shows one menu for
  every app, the window menu can move a window to another desktop, and
  commands have monochrome icons.

- Run (Win+R) is gone, with three Win+X entries that opened often-missing KDE
  tools and the network icon's always-disabled troubleshooter.

- Themes: Settings > Personalization applies a theme in one click, with Undo.
  Vela Official, Vela Floating, Window Glass and Vela Expressive are
  installed, and the taskbar, Start, and quick settings with the notification
  center each have their own styles. Your own themes and styles go in
  `~/.config/vela/themes/` ([theme files](docs/configuration.md#theme-files)).

- Vela Expressive, inspired by Material 3 Expressive: tonal colors from the
  wallpaper or the accent, round shapes and lively motion in Vela's apps and
  shell, notifications grouped by app, and a matching lock screen.

- Personalization: an accent from the wallpaper or any HEX color; the taskbar
  clock with or without the date and seconds, in 12 or 24 hours, and the
  notification count; the Start button shows the sail, the distribution's logo
  or a picture; Start's pinned apps and the desktop icons can be hidden.

- Battery alerts when the PC or a peripheral (mouse, keyboard, headset) runs
  low or critical, with the PC's low level set in Settings > System > Power.

- While an app shares or records the screen, the taskbar shows which app is
  capturing what. By default, Do Not Disturb silences ordinary popups while
  sharing. Critical notifications can still appear on the shared screen.
  Settings > System > Notifications turns the automatic Do Not Disturb off.

- Right-click a notification to dismiss it.

- Settings > System > Updates chooses how often Vela checks (6 hours to 7 days)
  and shows the next check; the updater shows the packaging recipe before it
  installs.

- Experimental virtual machines: QEMU/KVM guests with virtio-gpu and Vulkan
  Venus ([virtual machines](docs/virtual-machines.md)).

- Notifications keep only safe body markup and refuse malformed images, and
  only the real credential programs get the system prompt's place above
  full-screen windows.

- Official packages need an x86-64-v3 CPU (AVX2, FMA, BMI1/2); the session
  checks it before starting the desktop
  ([hardware](docs/hardware.md#cpu-baseline-x86-64-v3)).

## 0.1.2 — 16 November 2026

- Fedora 45 packages, beside Fedora 44.
- Settings > System chooses KWallet or GNOME Keyring for app passwords; a
  dialog asks at login until one is chosen. KWallet starts through ksecretd.
- Background chat apps no longer steal focus; the taskbar handles overflowing
  buttons and tray icons; Start keeps its grid; X11 windows get their final
  positions.
- Settings reports failed saves and keeps the previous preferences.
- More allocation failures recover instead of ending the desktop; Vulkan
  allocations from clients and the icon cache have budgets.
- Stricter checks on the command socket, privileged protocols, client buffers
  and configuration paths; the lock survives compositor crashes.
- Linux 6.5 or later is required.
- The updater shipped up to this release only finds prereleases. Beta releases
  are now normal releases. For the first update, run
  `sh packaging/vela-update --channel beta` from the root of an up-to-date
  source checkout
  ([details](docs/release-channels.md#updating-older-beta-installations)).

[All changes](https://github.com/vela-desktop/vela/compare/v0.1.1...v0.1.2)

## 0.1.1 — 3 November 2026

- Volume wheel, keys and knobs no longer stick on devices that report a
  slightly different volume.
- A resize starts only on a window border you can see.
- Hover and cursor update when a window opens, closes or moves under a still
  pointer.
- The Ubuntu package is 2.7 MiB instead of 78 MiB.

[All changes](https://github.com/vela-desktop/vela/compare/v0.1.0...v0.1.1)

## 0.1.0 — 31 October 2026

The first Beta: Vela's own Wayland compositor and Vulkan 1.4 renderer, a
Qt Quick shell, Files and Settings, in English and Italian, for Arch,
Fedora 44 and Ubuntu 26.10.

- Window management: snap layouts and Snap Assist, snap groups, Task View
  with virtual desktops, Alt+Tab with live previews.
- Settings > System > Updates with the Beta and Experimental channels.
- Native Bluetooth pairing through `vela-bluetooth`.
- X11 apps at native resolution, direct scanout for fullscreen games.
- Recovery from compositor crashes (apps reconnect, the lock holds) and from
  Vulkan device loss.
- Signed packages, verified with Cosign before installation.
