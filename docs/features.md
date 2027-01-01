# Features

What Vela does today on `main`, area by area. Some of it is newer than the latest
Beta: the [roadmap](roadmap.md) says which release carries what, and what is planned.
The [README](../README.md) keeps only the overview; this page is the detailed list and
changes as the desktop evolves. For the complete key reference see
[keyboard shortcuts](shortcuts.md).

## Screenshots

<table>
<tr>
<td width="50%" valign="top"><img src="screenshots/snap.webp" alt="File manager and Settings snapped side by side"><br><sub><b>Snap</b>: windows side by side with Super+arrows or by dragging to an edge or corner.</sub></td>
<td width="50%" valign="top"><img src="screenshots/task-view.webp" alt="Task View with two virtual desktops"><br><sub><b>Task View</b> (Super+Tab): live window previews and virtual desktops.</sub></td>
</tr>
<tr>
<td width="50%" valign="top"><img src="screenshots/start.webp" alt="The Start menu: pinned apps above the list of all apps, with its alphabet"><br><sub><b>Start</b> (Super): pinned apps, and all apps in a list with an alphabet to jump through it.</sub></td>
<td width="50%" valign="top"><img src="screenshots/alt-tab.webp" alt="Alt+Tab switcher with the previews of three windows"><br><sub><b>Alt+Tab</b> with previews, minimized windows included.</sub></td>
</tr>
<tr>
<td width="50%" valign="top"><img src="screenshots/light.webp" alt="Vela in light mode: the file manager and Quick Settings"><br><sub><b>Light and dark</b> modes for the shell and for apps, switched instantly.</sub></td>
<td width="50%" valign="top"><img src="screenshots/lock.webp" alt="The Vela lock screen"><br><sub><b>Lock screen</b>: built on ext-session-lock, so a crash never reveals the desktop.</sub></td>
</tr>
</table>

<table>
<tr>
<td width="60%" rowspan="2" valign="top"><img src="screenshots/panels.webp" alt="Quick settings and the notification center"><br><sub><b>Quick settings</b> (Super+A) and the <b>notification center</b> (Super+N).</sub></td>
<td width="40%" valign="top"><img src="screenshots/snap-layouts.webp" alt="Snap layouts flyout over the maximize button"><br><sub><b>Snap layouts</b>: hover the maximize button or press Super+Z.</sub></td>
</tr>
<tr>
<td width="40%" valign="top"><img src="screenshots/context-menu.webp" alt="Vela desktop context menu"><br><sub><b>Context menus</b> with KDE service menus right in the menu, and the entries you don't use hidden from Settings.</sub></td>
</tr>
</table>

**New in 0.2**

<table>
<tr>
<td width="50%" valign="top"><img src="screenshots/themes.webp" alt="Settings, Personalization, Themes: a gallery of four themes with previews"><br><sub><b>Themes</b> in one click, with previews and Undo, and a style for each surface on its own page.</sub></td>
<td width="50%" valign="top"><img src="screenshots/expressive.webp" alt="Quick settings in Vela Expressive, with tonal pill-shaped tiles above a floating taskbar"><br><sub><b>Vela Expressive</b>: tonal colors from the wallpaper, round shapes and its own quick settings.</sub></td>
</tr>
<tr>
<td width="50%" valign="top"><img src="screenshots/start-search.webp" alt="Start searching for doc: an app, an open File Explorer window and three Settings pages"><br><sub><b>Start search</b> finds open windows and Settings pages as well as apps, and forgives accents and typos.</sub></td>
<td width="50%" valign="top"><img src="screenshots/keyboard.webp" alt="Adding a keyboard layout in Settings: the Italian layout drawn key by key"><br><sub><b>Keyboard layouts</b> drawn key by key before you add them, with a field to try them.</sub></td>
</tr>
</table>

<table>
<tr>
<td width="31%" valign="top"><img src="../themes/screenshots/notifications/round-qs.png" alt="Quick Settings in the Round style, with rounded tiles inset from the curved panel"><br><sub><b>Round</b> quick settings: each corner tile follows the panel's curve, so the gap stays even around the bend.</sub></td>
<td width="69%" valign="top"><img src="screenshots/expressive-clock.webp" alt="The same lock-screen clock in pale blue on a dark wallpaper and white on a lighter one"><br><sub><b>Expressive lock screen</b> with the same accent over two wallpapers. The clock adjusts the contrast of the time and date to the picture behind them.</sub></td>
</tr>
</table>

## Window management and multitasking
- **Snap layouts**: halves, quarters, and six layouts (thirds, 2/3 + 1/3,
  and more). **Snap Assist** offers your other windows for the empty space. Windows you
  arrange this way form a **snap group** that the taskbar shows and restores together.
- **Task View and virtual desktops** (Super+Tab): drag windows between desktops,
  rename and reorder desktops, and switch with Super+Ctrl+←/→ and a sliding animation.
  Your desktops are remembered across sessions.
- **Alt+Tab** with live previews, including minimized windows. A quick Alt+Tab just
  switches without showing the panel.
- **Window animations**: windows fade and rise as they open, shrink away as they close,
  fly into their taskbar button when minimized, and grow into their new place when
  maximized or snapped. Notifications slide out when they go.
- **Rounded corners and soft shadows**, drawn by the compositor and sharp at every
  scale. They turn off when a window is maximized, snapped or fullscreen.
- **Vela's own title bar** for apps that accept server-side decorations (Qt, KDE, X11),
  with the app icon and a wallpaper-tinted translucent surface. Apps that draw their own
  title bar, such as Chromium with tabs on top, keep theirs.
- Invisible resize borders, Super+drag to move, Super+right-drag to resize, and a window
  menu (Alt+Space) with keyboard move and resize, and entries to move the window to
  another desktop or show it on all of them.

## Shell
- **[Taskbar](taskbar.md)**: per-desktop and per-monitor window filters, jump
  lists, keyboard-accessible previews, Super+number shortcuts, attention
  indicators, badges and progress, and a tray whose icons go on the bar or
  into a drawer, one by one. Drag a launcher to pin it, or hover a dragged
  file over an app to bring its window forward. The bar sits on any edge
  of the screen.
- **[Start](start-menu.md)**: a search that forgives accents and typos and also finds
  Settings pages, open windows and calculations; All apps with an alphabet along its side;
  pins you reorder by dragging; Lock, Hibernate and folder shortcuts beside Power; every
  part reachable from the keyboard. Also a Super+X power-user menu.
- **Quick settings** (Super+A): Wi-Fi network picker, Bluetooth, airplane mode, power
  mode, Night light, accessibility, brightness, volume and battery, and a sound page
  (Super+Ctrl+V) to pick the output, see Bluetooth headsets' charge, and set each app's
  volume and output.
- **Media, volume and microphone keys** that work whatever has the focus, with an
  indicator; the wheel over an app's taskbar button sets that app's volume.
- **Notifications** with actions, a **notification center** with a calendar (Super+N),
  and Do Not Disturb. Right-click a notification to dismiss it; Vela Expressive groups
  them by app.
- **[Battery alerts](battery-notifications.md)** when the PC or a peripheral (mouse,
  keyboard, headset, game controller) runs low or critical. Settings chooses the PC's
  low level and can turn the peripherals' alerts off.
- **[Screen-sharing indicator](screen-sharing.md)** that names the app and the screen or
  window it captures, with optional Do Not Disturb while you share or record.
- **Clipboard history** (Super+V): text and images, pinned items that survive a reboot,
  and one-click paste into the focused app.
- **Snipping tool** (Super+Shift+S or PrtSc): capture a rectangle, a window or a full
  screen, straight to the clipboard and to `Pictures/Screenshots`.
- **Desktop icons** with thumbnails, drag and drop to and from apps, Properties, and
  undo. Also **Show desktop** (Super+D).
- **Light and dark** modes and a coordinated accent palette, applied to KDE and GTK apps
  too.
- **Themes**: Vela Official, Vela Floating, Window Glass and Vela Expressive (inspired by
  Material 3 Expressive), plus your own; the accent can follow the wallpaper's color,
  with Material's tonal palette for Vela's apps and shell ([themes](configuration.md#theme-files)).

## Files (`vela-files`)
- Tabs, breadcrumb address bar, search in subfolders, Details and icon views (remembered
  per folder), a **preview pane** (images, text, video and PDF thumbnails), and a
  **quick preview** on Space for pictures, PDFs, text, videos and sounds.
- Background copy and move with progress and conflict resolution, drag and drop
  everywhere, ZIP/7z/TAR, shortcuts, Favorites, Trash with restore.
- **Atomic file replacement and staged copies.** Each file is written to a hidden temporary
  next to its destination and renamed into place only once complete. Replacing a file keeps
  the previous contents until the new copy is safely written, so a full disk or read error
  does not turn a good destination file into a partial one.
- **Unmounted drives** (udisks) in This PC: double-click to mount, eject from the menu.

## Settings (`vela-settings`)
- **Displays**: drag-and-drop arrangement, scale, resolution, refresh rate, rotation, and
  "Keep these settings?" with compositor-owned revert on timeout or a Settings crash.
  Native Wayland configuration requires no external display utility. Also **Night
  light**, variable refresh rate, tearing, and [brightness](brightness.md) for each
  monitor over DDC/CI or the backlight.
- **Several monitors and laptops**: monitors snap together and never overlap. Unplug
  the middle of three monitors and Vela closes the gap, even keeping a window resize in
  progress under the pointer; reconnect it and the saved arrangement returns. Closing a
  laptop's lid with an external display connected turns the built-in panel off until
  the lid opens.
- **Sound** (outputs, inputs, per-app levels, device profiles, codecs and sample
  rates), **Notifications, Clipboard**, **mouse and touchpad** (tap to click, scroll
  direction, three- and four-finger gestures), **touchscreen** (display, gestures
  and tap preferences) and Network.
- **Power**: energy saver, balanced and performance modes where
  `power-profiles-daemon` offers them, when the screen turns off and whether it locks,
  and the low battery level.
- **Bluetooth**: Vela's own `vela-bluetooth` daemon pairs, connects and forgets
  devices, and answers pairing questions (PIN, passkey, confirmation) from the shell,
  even after Settings is closed ([design](bluetooth.md)).
- **Updates**: the installed and newest version, what's new, the Beta or Experimental
  channel, and an update that runs in a terminal, after showing the packaging recipe it
  will build. Vela checks in the background at an interval you choose, shows when the
  next check is due, and sends a notification when an update is available
  ([design](updates.md)).
- **Personalization**: themes in one click with previews and Undo, a style for each
  surface on its own page, wallpaper, an accent from the wallpaper or any HEX color, the
  taskbar (position, filters, badges, tray icons), Start (its icon, pinned apps,
  shortcuts beside Power and hidden apps), the [system font, icon theme and
  cursor](system-appearance.md) shared with KDE and Qt apps,
  desktop icons, the clock (date, seconds, 12 or 24 hours) and which entries the context
  menus show.
- **Apps**: installed and default apps, the terminal included. **Time and language**:
  date and time, and the interface language (English, Italian, Brazilian
  Portuguese or German), switched live.
- **Keyboard**: every layout the system has (extras and the user's own
  included), named in Vela's language and found by name, language or
  country, drawn and tried by typing before it is added; where the layout in use comes from when none is chosen; key
  repeat; what the Caps Lock key does, a Compose key, swapped Ctrl, Alt
  and Win, a keypad that always types digits; Num Lock at startup, and
  Caps Lock and Num Lock shared by every keyboard; custom shortcuts
  ([design](keyboard.md)).
- **Accessibility**: magnifier, color filters, sticky keys.

## Graphics and gaming
- Vela's **own scene graph and Vulkan 1.4 renderer**: no `wlr_scene`, no GL fallback.
- **Live acrylic blur** (dual Kawase) behind the shell, exposed to apps through the
  standard `ext-background-effect-v1` protocol.
- **Direct scanout** for fullscreen apps, **VRR** (FreeSync/G-Sync, automatic for
  fullscreen apps by default), **tearing control** for games, explicit sync
  (`linux-drm-syncobj-v1`), relative pointer and pointer constraints.
- **Night light** fades in a shader to keep the pointer moving smoothly. Once the fade
  ends, supported displays apply the tint in hardware, so screenshots keep their colors
  and games can use direct scanout. It can follow sunrise and sunset offline.
- Picks the **highest refresh rate** at native resolution, even when the monitor
  advertises 60 Hz as "preferred".
- **Virtual machines** (experimental): [QEMU/KVM guests](virtual-machines.md) with
  virtio-gpu and Vulkan Venus.
- **Xwayland** on demand for Steam, games and older apps. X11 apps run 1:1 in the
  monitor's pixels, so a fullscreen game gets the native resolution even at 125%, stays
  sharp and can use direct scanout; `Xft.dpi` follows the scale.

## Accessibility and input
- Magnifier (Super+Plus), grayscale and color-blindness filters (Super+Ctrl+C), and sticky
  keys.
- Familiar touchpad defaults and gestures: three or four fingers up for Task View,
  down for the desktop, sideways to switch apps or desktops.
- [Touchscreens](touch.md) work with Wayland and X11 apps. Swipe in from the
  right for Notification Center, from the left for Task View or from the
  bottom for Start. Hold a taskbar button or file for its menu. Settings lets
  you change the gestures, tap timing, movement tolerance and touch indicator.
  A pen works as a pointer.

## A session you can rely on
- **Crash recovery.** A tiny supervisor holds the Wayland socket. If the compositor
  crashes, a new one starts on the same socket and Qt/KDE apps reconnect and reappear,
  as with KWin. If the screen was locked, Vela comes back **locked**. Three crashes in a
  minute end the session cleanly.
- If the shell crashes, the compositor restarts it, and your windows stay open.
- After either recovery, a notification offers a [Vela Report](reporting.md) with the
  time of the failure filled in ([design](post-crash-notification.md)).
- A **secure lock screen** (`ext-session-lock-v1`): if the locker dies, the screen stays
  black and locked, and the locker is restarted. Choose a background, preview the
  clock and enable playback controls in Settings → Personalization → Lock screen.
  The password field and [on-screen keyboard](keyboard.md) stay on one display.
- **GPU resets are handled.** If the Vulkan device is lost, the compositor stops
  touching the GPU and exits cleanly, so the supervisor can start a new one
  ([policy](vulkan-device-loss.md)).
- **User Account Control.** When an app needs administrator rights, the whole desktop
  dims and blurs and one dialog asks: who is asking, for what, and the password. Nothing
  else takes the keyboard until you answer; requests queue up instead of being refused
  ([design](polkit-agent.md)).
- **Opens and saves files from other apps** through the [desktop
  portal](desktop-portals.md). Use Files navigation, search and views.
  Choose whether the app can edit the selection. Apps can follow Vela's
  colors and reduced motion preference.
- **Integrates with desktop services** including GTK for other portals,
  wlr for screen capture and the KDE wallet so Chrome, Brave and VS Code
  keep their logins. Vela also uses KDE color schemes and icon themes.

## Under the surface

A modern shell is only the surface. Vela also controls the path underneath it, from the
moment an app commits a Wayland surface to the moment the pixel lights up on your monitor.

```
input → state → predicted frame → render as late as possible → presentation feedback → correct the model
```

- **Its own scene graph and Vulkan renderer** on top of wlroots, with no `wlr_scene` and
  no wlroots renderer. Flattening, occlusion, damage history with buffer age, damage
  expanded for blur, and per-surface pacing are all Vela's.
- **A frame clock that models time.** Each output keeps a grid of real vblanks and
  measures what frames cost (worst case over the last second). It starts rendering as
  late as it safely can and widens its margin after a miss. It even tells a slow frame
  apart from constant latency added by a host compositor.
- **A slow app can't hold the screen back.** A commit whose buffer the app's GPU is
  still drawing waits for its fence (explicit or implicit sync), and until then the
  screen keeps the app's previous frame: the cursor, the animations and every other
  window stay on the vblank. Buffers stay imported only while they're on screen, because
  the kernel would otherwise make every frame wait for each app redrawing one of them.
  Measured with an app whose GPU finishes 150 ms late: 0 missed vblanks, down from 47.
- **Direct scanout done properly.** A single opaque surface covering the output 1:1
  goes straight to the display plane, with dmabuf feedback and explicit-sync timelines.
  The moment that stops being true, Vela falls back to compositing.
- **Fractional scaling it can prove.** Exact preferred scales, pixel-snapped
  positions, and nearest sampling whenever a buffer maps 1:1, verified bit for bit by
  an automated test.

The whole design is written down in [docs/renderer.md](renderer.md).
