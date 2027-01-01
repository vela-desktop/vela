# Compositor security model

> **Status:** Implemented. **Checked:** 17 November 2026, `d784004`.
>
> **Remaining:** no unfinished implementation work is identified in this document; continue security regression testing and review as the compositor evolves.

This page describes the trust boundaries of `vela-compositor`: who may talk
to it, which Wayland protocols each client may use, how the screen lock
survives crashes, and what the renderer refuses from clients. To report a
vulnerability, follow [SECURITY.md](../SECURITY.md).

## Who is trusted

| Peer | Trust |
|---|---|
| Processes of the session user, outside any sandbox | Full: the shell, Settings, the CLI, screenshot tools, the screen-sharing portal. Wayland cannot tell these apart. |
| Sandboxed clients (Flatpak, strict or devmode Snap, or any sandbox using `wp_security_context_v1`) | Ordinary windows only: no privileged protocols, no command socket. |
| Xwayland | Ordinary windows only: X11 apps capture the screen through the portal. |
| Other users | None. |

## Configuration and icon metadata paths

The session user chooses the XDG configuration and data roots. Configuration
and icon INI/desktop metadata are read through directory descriptors, with
each subsequent filename component checked before `openat`. Parent (`..`)
components and control characters are refused. Ordinary symlink aliases,
duplicate separators and `.` components remain supported for dotfile managers.
The final inode must be a regular file; a FIFO is opened nonblocking and
rejected without waiting for a writer. Read descriptors are close-on-exec.

The title bar icon (`compositor/src/icons.c`) follows the same rules. Any
client chooses its own `app_id` (or X11 class), so the `app_id` is only ever
an icon name: one path component looked up in the icon theme, never a path.
An absolute path or one with a `/` finds no icon, and matches no `.desktop`
file either, not even through `StartupWMClass`. Only a `.desktop` file's
`Icon=` may name an absolute file. Every icon file and `index.theme` is opened
as above, so a FIFO or a device there is refused at once instead of the
compositor's main thread waiting for a writer. Regular files are still read
synchronously, as all icon and configuration files are. The icon is read
whole into memory, at most 8 MiB, and decoded from there: librsvg gets no
base file, so an SVG cannot make it open other files, and a PNG whose header
declares more than 4096 pixels on a side is not decoded. `index.theme` has no
size limit: it comes from the icon theme the user chose, not from a client.

Wayland clients may set icons only on their own toplevels. Client icon names must be
valid UTF-8 path components of at most 255 bytes and cannot encode a URL or
a list of alternatives. For X11 the compositor reads at most 2 MiB of
`_NET_WM_ICON` asynchronously with one request in flight. On both backends
it accepts images up to 512 pixels per side, keeps a premultiplied copy at
most 128 pixels square and budgets 16 MiB for all snapshots, including
cached commits. If a replacement would exceed the budget, the previous
icon stays in place. A reset always takes effect. The privileged
`vela_toplevel_icon_v1` interface sends only
that copy in a sealed memory file. A client's shared-memory pool can contain
unrelated data and is never passed on to the shell.

## Command socket

`$XDG_RUNTIME_DIR/vela-$WAYLAND_DISPLAY.sock` acts on the whole session
(logout, lock, window actions, end task), so:

- it is created only inside a private `XDG_RUNTIME_DIR` (mode `0700`, owned by
  the user), so no other user can reach it, and is then set to mode `0600`; a
  pre-existing file with that name is replaced only if it is a socket owned by
  the user;
- every connection is checked with `SO_PEERCRED`: another user's process, or a
  process inside a Flatpak or Snap sandbox, is refused;
- at most 32 connections are open at once, with capacity reserved for the
  supervised shell to establish its power channel;
- `test-output`, `test-power`, `test-shell`, `test-title-line-box`,
  `test-touch` and `test-pen` exist only for the functional tests.
  They are refused unless the compositor runs on the headless backend,
  outside a real session, with `VELA_TEST_COMMANDS=1`
  ([testing](testing.md)).

In 0.3 the supervised shell owns one ordered channel for `watch power`,
policy revisions, sleep permissions and lock requests. Disconnecting
revokes authorization. Only the compositor can consume a permission,
after matching the instance, policy, activity, layout and lock generations
and rechecking local blockers. The compositor retains sleep protection
when the shell exits. See [sleep protection](power-management.md#protection-across-sleep).

No client can defer automatic suspend through the command socket: jobs hold
logind's `idle` inhibitor, which any local user can take. The compositor
accepts the combined portal flags only from the Vela backend executable. The backend checks the session bus owner
of the portal frontend. A sandboxed app requests inhibition through this
frontend. The shell's separate `.power` socket admits same-user processes
outside sandboxes for Settings. It accepts a revision, a predefined
preference and a bounded value. It has no suspend or unlock operation.

## Privileged protocols

These globals are withheld from sandboxed clients and from Xwayland
(`compositor/src/security_policy.c`):

| Purpose | Globals |
|---|---|
| Reading the screen or other windows | `zwlr_screencopy_manager_v1`, `ext_image_copy_capture_manager_v1`, `ext_output_image_capture_source_manager_v1`, `ext_foreign_toplevel_image_capture_source_manager_v1` |
| Discovering surfaces on the same connection | `vela_surface_discovery_v1` |
| Listing and driving other windows | `ext_foreign_toplevel_list_v1`, `zwlr_foreign_toplevel_manager_v1`, `vela_toplevel_identifier_v1`, `vela_toplevel_icon_v1` |
| Parenting a window to another client's exported surface | `zxdg_importer_v1`, `zxdg_importer_v2` |
| The clipboard without focus | `zwlr_data_control_manager_v1`, `ext_data_control_manager_v1` |
| Synthetic input (only with `VELA_DEBUG_INPUT`) | `zwlr_virtual_pointer_manager_v1`, `zwp_virtual_keyboard_manager_v1` |
| Outputs and the desktop | `zwlr_output_manager_v1`, `vela_output_preview_manager_v1`, `zwlr_layer_shell_v1`, `ext_session_lock_manager_v1` |
| Whether the user is away | `ext_idle_notifier_v1` |
| Minting sandbox sockets | `wp_security_context_manager_v1` |

In 0.3, sandboxed applications can export their own Wayland windows
through xdg-foreign v1 or v2. Both versions use one registry so a
dialog service can import a handle from either kind of client. The
opaque handle identifies the exported surface while the export lasts.
It grants no window enumeration and conveys no application identity.
Vela accepts the xdg-dialog modal hint. The application remains
responsible for blocking input to its own windows.

An imported parent on another desktop must not let a dialog switch
desktops and take focus. Vela signals attention there instead. A
relationship established after the dialog maps changes stacking but
leaves the dialog where the user placed it. Releasing the handle
leaves the dialog open. See the [two-client tests](../tests/functional/test_foreign.py).

As of 0.3 every client may bind `org_kde_kwin_appmenu_manager`, which names the
D-Bus service and object of its own window's menu bar
([renderer §9.7](renderer.md#97-the-apps-menu-bar)). The compositor only checks that
they are well-formed and that the service is a connection's unique name, which can't
pass to another program. The shell reads the menu through `com.canonical.dbusmenu`
alone, never starts a service for it, and runs an entry only when the user picks it.
A client can therefore show another app's menu in its own title bar, but not use it.
Any program on the session bus can register menus too. The compositor matches those
to a window by X11 window number or by the process the bus reports, and takes entry
labels as text without control characters. The shell keeps at most 256 registrations,
64 for each connection to the bus, with paths up to 128 characters. It reads at most
4096 entries, 16 levels and 512 characters a label from a menu, and has one request
for the whole menu in flight per window.

A client is sandboxed when it connected through a `wp_security_context_v1`
socket (Flatpak 1.15 and later create one per app), when its process has
`/.flatpak-info` in its root, or when it is a strict or devmode Snap. A Snap is
recognized by its AppArmor label (`snap.<snap>.<app>`) or, where AppArmor is
not active, by its root: snap-confine makes the base snap the app's root. A
classic snap keeps the host's root, so only a root other than the inspecting
process's own counts (Ubuntu Core boots from a base snap too). On such a root,
any of three signs makes a Snap, because the app can hide one but not all of
them:

- the root is a squashfs, as base snaps are, which no layout changes;
- the root has the base's `/meta/snap.yaml` (a base mounted with squashfuse
  is a FUSE filesystem), which a layout can cover;
- the process is in a snap's systemd scope (`snap.<snap>.<app>-<id>.scope`),
  which an app could leave only where no AppArmor profile keeps it from
  writing to the cgroup tree.

The scope alone is no sign: classic snaps, which are not sandboxed, run in one
too, and so does every program they start, such as `grim` or `wl-copy` in the
terminal of a classic-snap editor. Another root without any of these signs,
such as a toolbox or distrobox container sharing the host's pid namespace, is
not a sandbox. Only a client positively verified to be outside a sandbox
counts as unsandboxed. These cases count as sandboxed:

- the peer's process can't be inspected, for example a non-dumpable process
  whose `/proc/<pid>/root` is unreadable, or its root is another one and its
  cgroup can't be read;
- the peer is in another pid namespace;
- the peer has already exited, or its pid can't be tied to the connection.
  `SO_PEERPIDFD` (Linux 6.5 and later) provides that tie: the inspected pid
  must be the pidfd's own process, still alive after the inspection.

Vela therefore needs Linux 6.5 or later. On older kernels every peer counts as
sandboxed, so the shell can't use the command socket.

The same rule applies to the command socket. The global filter hides the
globals from the registry and libwayland refuses to bind them, so a client
cannot reach them by guessing names.

The session daemons apply the same detection (`common/caller/sandbox.c`,
shared with the compositor) to the D-Bus calls that act, refusing them to a
Flatpak or a strict or devmode Snap and to a caller they can't inspect, but
not to a classic snap. Reading needs only the same user: `vela-bluetooth`'s
properties and `Devices` (docs/bluetooth.md §7.3), and `vela-update-daemon`'s
properties (docs/updates.md §7).

## System prompts

Credential prompts (KWallet and ksecretd, KDE's polkit agent, pinentry,
GNOME's keyring prompt) stay above full-screen windows and take the keyboard
back when another window is activated. A window gets that place only if both
of these hold (`security_policy.c`):

- its app id names one of those prompts; this is what the window claims to be;
- at map, its process is unsandboxed and runs one of those programs from
  a trusted directory, read from `/proc/<pid>/exe` with the pid tied to the
  connection as above; this is what the window is.

The trusted directory is `/usr`, where only an administrator installs programs.
On NixOS programs are in `/nix/store`, where any user can add one with any name.
There the system's configuration lists the trusted packages, one directory per
line, in `/etc/vela/system-prompts`. Vela ignores the file unless it is a regular
file that belongs to root and that no one else can write.

This stops sandboxed apps and apps that only claim a prompt's name. It doesn't
stop an unsandboxed program of the same user that sets out to deceive: it can
start a real prompt with its own code preloaded, or mount its own files over a
trusted directory in a private namespace.

An app that only calls itself `pinentry` is an ordinary window. X11 windows
never get the place: their client is Xwayland, and `_NET_WM_PID` is whatever
the app writes. The functional tests trust a private directory instead of
`/usr` (`VELA_TEST_PROMPT_DIR`), honoured only with `VELA_TEST_COMMANDS` on
the headless backend.

## Application requests to stay awake

On the 0.3.0 development branch, the compositor serves the
[freedesktop idle inhibition API](https://specifications.freedesktop.org/idle-inhibit/latest/)
on the session bus when built with libsystemd. It owns
`org.freedesktop.ScreenSaver` only in a real desktop session. Nested and
headless instances leave the host alone. If the name is taken, Vela neither
replaces the owner nor queues behind it.

- A client with bus access can call `Inhibit(application, reason)` on
  `/org/freedesktop/ScreenSaver` or the legacy `/ScreenSaver` path. Each
  request returns a separate unsigned 32-bit cookie. Only the same bus
  connection can release it with `UnInhibit(cookie)`. Disconnecting releases
  all of that connection's requests. Losing the bus clears all requests.
- While the desktop is unlocked, a request prevents idle locking, display
  power-off due to inactivity and idle notifications. The last release starts
  a fresh timeout. Steam and SDL also use `SimulateUserActivity()` to reset
  the timeout once. These calls cannot unlock the session, wake a dark display,
  block a manual lock or delay locking before sleep.
- The bus protocol identifies a connection, with no associated Wayland
  surface. A minimized game can therefore keep the session awake until it
  releases its cookie or disconnects. Inferring activity from fullscreen or
  frame rate would also keep paused games awake and miss controller input.
  The user's Caffeine setting and timer remain independent.

The compositor retains only the bus-assigned sender and cookie, up to 32
requests per connection and 256 total. It processes at most 16 bus messages
per batch and uses socket readiness and deadlines instead of polling.
`compositor.screensaver` exercises the service and idle timer on a private
bus with two clients, including name conflicts, disconnects, locked state
and Caffeine. It also checks that a held request leaves the loop quiet.

## Screen lock across crashes

- The locked state lives in a sealed shared page owned by the supervisor and
  in a marker file. Anything other than a page saying "unlocked" with a marker
  positively absent restarts the compositor locked; an unreadable marker counts
  as locked.
- A restarted compositor engages the lock (black backdrop, desktop layers
  disabled, focus revoked) before the backend starts and before any client is
  served, so every output appears already behind the backdrop.
- `vela-lock` (or `VELA_LOCK`) is launched with a Wayland connection created
  for it (`WAYLAND_SOCKET`). While Vela holds the screen locked (Win+L,
  inactivity, a restart, or a locker that crashed) only that connection may
  register an `ext_session_lock_v1`; any other client's lock is refused,
  because whoever holds the lock can unlock it. While the session is unlocked a
  client may still lock it (for example `swaylock`), and can only unlock its own
  lock.
- A locker that crashes leaves the screen black and is relaunched with a new
  connection; the old one is no longer trusted.

## Client buffers

- Shared-memory buffers: every upload checks that rows hold their pixels
  (`stride >= width * bytes per pixel`) and that the last byte read is
  addressable, on the first upload, on damage updates and on deferred uploads.
- Dma-bufs: before Vulkan sees an explicit plane layout, the compositor checks
  it against the dma-buf's size (`lseek(SEEK_END)`): plane 0's rows must fit,
  auxiliary planes must start inside the buffer, and the image's memory
  requirement must not exceed the buffer. This covers client textures and
  client buffers used as capture targets, which the GPU writes.
- Commits wait for their fences in the event loop before they are applied
  (`compositor/src/scene/ready.c`). A CPU wait for the GPU is bounded
  (`VELA_RENDERER_WAIT_TIMEOUT_NS`, 10 s, longer than the drivers' hang
  detection): past it the compositor ends and the supervisor restarts it,
  locked if it was, instead of freezing the session.
