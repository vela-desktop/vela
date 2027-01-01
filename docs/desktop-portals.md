# Desktop portals in Vela 0.3

When an app requests a file through the desktop portal, Vela opens a
dedicated window with File Explorer's navigation pane, address bar,
search, Details and Icons views. File activation returns the selection
to the app. It never launches the selected file. Existing Files windows
and tabs stay independent.

## Choosing files

- Use **Ctrl+L** for a location, including a full path or a path relative
  to the current folder. **Ctrl+F** searches below the current folder.
  Escape first leaves an active editor. **Ctrl+H** toggles hidden files.
  **Alt+Up** goes to the parent. Back and Forward remember successful
  visits only. A later visit supersedes a slow one. While a location
  is opening, the sidebar and address bar still work. Rows from the
  previous folder cannot become a new selection. A typed file address
  brings its row into view, including in a long list.
- Double-click a folder or press Enter on it to browse. In folder mode
  the action button or **Ctrl+Enter** confirms the selected folder, or
  the current one when there is no selection. Ctrl and Shift extend a
  selection if the caller asked for several items.
- **Open** returns local file URIs. **Allow editing** starts off. Turn it
  on to request write access for a sandboxed app. Existing permissions
  still apply. The frontend and Documents portal handle access grants.
  The switch cannot restrict a program that already has direct access.
- **Save** takes a name in the current folder. A file selected in search
  results keeps its own parent directory. Confirm a replacement against
  that exact destination. **Enter** alone cancels this prompt. To
  replace, click **Replace** or focus it with **Tab** and press **Enter**.
  If the destination changes, check the selection again.
  **SaveFiles** chooses one folder and suggests unused names for the
  batch in the original order. Within a batch, case and canonical
  Unicode variants also get distinct names so they can coexist on
  case-insensitive drives. Check the proposed input names in
  **Options**. Only the calling app writes the files. A returned path
  does not reserve a name against a later writer.
- **Options** also contains any checkboxes and lists supplied by the
  caller. Name and MIME filters leave folders available for navigation.
  **Ctrl+Shift+N** creates a folder. The chooser omits file management
  operations, service menus, drag and drop and the normal startup check
  for interrupted deletions. Use a regular Files window for those tasks.

The picker supports local paths and mounted locations. Activating an
unmounted volume uses the same UDisks request as Files. Navigating away
discards its eventual destination. The picker does not eject drives or
browse virtual network URLs. It uses file extensions
and, for an unknown type, samples at most 4 KiB from a regular file in
the listing worker. Unrepresentable names are excluded from text-based
listings. Suggested locations that cannot be decoded safely are ignored.
Batch names travel as bytes and round-trip through escaped URIs.

## Session and activation

The [Vela configuration](../session/vela-portals.conf) supersedes the
0.2 default for file selection. It applies only when the frontend
selects the Vela desktop. Other desktop configurations stay unchanged.
A user override can change [which implementation the frontend
selects](https://flatpak.github.io/xdg-desktop-portal/docs/portals.conf.html).

| Portal interface | Preference in Vela |
|---|---|
| FileChooser | Vela, then GTK and KDE |
| Settings | Vela first, with GTK and KDE for other settings |
| ScreenCast and Screenshot | wlr with Vela's [source chooser](screen-sharing.md) |
| Inhibit | Vela's [power service](power-management.md) |
| Other interfaces | GTK, then KDE |

Selection happens when the frontend discovers the backends. If Vela's
descriptor is absent, a matching installed fallback can supply the
interface. A failed or cancelled request ends there. The broker never
opens a second prompt through another backend.

Vela 0.3 uses two processes behind the same public portal. The
`vela-apps` backend owns FileChooser and Settings under
`org.freedesktop.impl.portal.desktop.vela.apps`. The [power
backend](../shell/portal/vela.portal) keeps the `vela` name, its own
request objects and its connection to the compositor. Restarting the
file chooser service leaves active idle and suspend requests in place.
A failure to restore power requests cannot block appearance queries.

Install the [descriptor](../portals/data/vela-apps.portal), the D-Bus service
file, the systemd user unit and the executable together with Files.
The executable uses the configured installation path for Files. The
session bus can activate it with or without systemd. The unit is part of
the graphical session. The process also checks for Vela in
`XDG_CURRENT_DESKTOP`. The frontend is `xdg-desktop-portal`. It remains
responsible for routing, application identity and sandbox access.

## Appearance

The [Settings backend](../portals/src/settings.cpp) exposes
`org.freedesktop.appearance` according to the
[portal settings contract](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.Settings.html).
It uses [the same reader as Vela's applications](../common/src/looksettings.cpp).

| Key | D-Bus type | Source |
|---|---|---|
| `color-scheme` | `u` | Application theme, 1 for dark and 2 for light. The shell can use a different theme. |
| `accent-color` | `(ddd)` | Resolved sRGB accent including the current theme and wallpaper source. |
| `reduced-motion` | `u` | 1 when animation effects are disabled, otherwise 0. |
| `contrast` | `u` | 0. Vela has no independent increased contrast setting. |
| `button-placement` | `(asas)` | Empty leading group. Minimize, maximize and close in the trailing group, following the [decorations](../compositor/src/decoration.c). |

`ReadAll` accepts namespace prefixes such as `org.freedesktop.*`.
`Read` reports `NotFound` for an unknown key. The service follows changes
and atomic file replacements, including the creation of a configuration
directory. An incomplete theme keeps the previous valid values.
`SettingChanged` carries only changed keys. The service needs no window,
GPU or connection to Wayland for these operations.

## Request lifetime

The [broker](../portals/src/filechooser.cpp) accepts
[FileChooser calls](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.impl.portal.FileChooser.html)
only from the owner of `org.freedesktop.portal.Desktop`. It handles
`OpenFile`, `SaveFile` and `SaveFiles`. Request handles share one D-Bus
subtree so that an immediate `Close` cannot overtake the registration of
a new handle. Only the original sender can close it. A change of owner
abandons pending requests.

Each request starts one `vela-files --portal` child. Request data stays
off the command line. Private [framed pipes](../portals/src/wire.h)
carry a version tag, payload size and JSON. Paths with byte semantics use
base64. The broker retains the original filters and choice IDs and checks
the returned indexes. It limits the number of child processes to eight,
each frame to 4 MiB, choices to 128 and filters to 512.

The [child](../explorer/src/pickerprocess.cpp) acknowledges the first
frame swap. Startup times out after 20 seconds. The user can then take
as long as needed. A partial reply has three seconds to finish. The
first complete valid answer is final, even if a listing worker is still
waiting on a mount while Qt shuts down. The broker reaps the child
separately. Success returns 0, cancellation 1 and failure 2. When the
broker dies, pipe closure and a parent death signal end the chooser.
A display restart invalidates the parent handle. The child exits and
the application can ask again on the new display.

[Picker](../explorer/src/picker.cpp) owns request state. Workers check
locations and selections. Editing a new address or search in an open
folder retires an unfinished visit, including a pending mount destination.
A newer file name keeps its text and caret when the folder arrives.
A new search, location or explicit selection invalidates obsolete work. Unrelated directory refreshes leave the
current choice and any matching overwrite prompt intact. Opening a
growing file is allowed when its identity can still be established.
Replacement uses a stricter check including the destination version
and a symlink target where present.

## Parent windows

The compositor exports xdg-foreign v1 and v2 on one registry. A
sandboxed Wayland caller may export its own surface. Import is
[restricted](security-model.md#privileged-protocols). The
[chooser](../explorer/src/foreignparent.cpp) imports a `wayland:` handle
through v2 and uses the toolkit's watch for its own surface. It sends
the parent relationship before the first buffer when discovery is
available. A 500 ms bound on setup keeps a missing protocol from
stranding the dialog.

A mapped parent supplies its output, workspace and sticky state. A
cross-client child is centered over the parent and kept in the usable
output area. A parent on another workspace draws attention there
without changing the current workspace. Releasing a handle leaves the
dialog open. A late association affects stacking without moving a
window the user may already have positioned.

Qt conveys the requested modality with xdg-dialog when supported.
This is a hint. The application remains responsible for blocking its
own input. Empty, invalid and X11 parent identifiers open an independent
window. xdg-foreign cannot identify an X11 window by XID.

## Why a dedicated window

Two prototypes used the same folder model and selection logic. The
second embedded the request in a full Files window with tabs, preview
and file operations. In a private session, both completed the same
seven tasks with the keyboard and again with the mouse. They opened
one file and several files, chose a folder, named a new file, confirmed
a replacement, accepted a batch and cancelled. Checks compared the
returned paths and original bytes.

The dedicated window keeps the decision local to one request and
avoids loading the file operation controller. It also used less memory
in every comparison. In an early version, reopening a four-entry
folder took 152 ms against 122 ms for the full window. The chooser
could swap an empty frame, then wait for the next refresh to show
the entries. It now starts the listing before showing the window.
The first batch or completion of an empty listing lets it show on the
next event loop turn. A 12 ms timer lets slow folders open with a
loading state. The event loop remains available throughout.

| Folder and launch | Dedicated first / complete (ms) | Full first / complete (ms) | Dedicated / full PSS (KiB) |
|---|---:|---:|---:|
| Four entries, first | 109 / 109 | 148 / 148 | 55,455 / 58,377 |
| Four entries, repeat | 97 / 97 | 122 / 122 | 50,846 / 53,417 |
| 10,000 additional files, first | 152 / 201 | 197 / 214 | 71,500 / 74,131 |
| 10,000 additional files, repeat | 156 / 173 | 159 / 192 | 66,331 / 69,189 |

Each cell is the median of ten paired trials. Both used Clang Release,
Qt 6.12.1, the same private frontend and a headless compositor on a
Ryzen 9 9950X and Radeon RX 9070 XT with RADV 26.3.3. The clock starts
at the request and ends at the child swap with visible entries or the
complete listing. This measures client swaps. Scanout can be later.
Median resident graphics memory was 125,808 KiB for the dedicated
chooser and 132,400 KiB for the full window. Each opening created a
new process. The second launch reused the same private cache. The full
window was a comparison prototype. These figures describe the two
builds tested and include later fixes to the dedicated chooser.

## Verification

Run the [automated and application checks](testing.md#desktop-portals)
on the target build. The real frontend and permission store run on a
private bus. The combined test keeps idle and suspend inhibited while
reading Settings, closing a chooser and stopping its backend. It then
closes the Inhibit handle and checks both counters. In the reverse test
the power service stops while a chooser is open. The client can still
read Settings and accept the intended file. GPU tests use headless
outputs. For the Fedora Venus check,
use the same graphics environment as a Vela login when launching external
clients. See [Vulkan recovery](vulkan-device-loss.md#reopening-a-window-on-mesa-venus).
