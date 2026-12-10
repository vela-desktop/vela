# Release history

What each Beta series shipped and how it was validated. The
[changelog](../CHANGELOG.md) lists every user-visible change by version, and the
[roadmap](roadmap.md) covers what comes next.

## 0.2

### Personalization, productivity and architectural hardening

Vela [0.2.0](https://github.com/vela-desktop/vela/releases/tag/v0.2.0)
shipped on 1 December 2026 for Arch Linux, Fedora 44 and 45, and Ubuntu 26.10,
beginning maintenance on `release/0.2` and moving `main` to `0.3.0`.
It was the first Beta prepared and finished through the
[release automation](release-automation.md) pipeline
([#345](https://github.com/vela-desktop/vela/pull/345),
[#346](https://github.com/vela-desktop/vela/pull/346),
[#347](https://github.com/vela-desktop/vela/pull/347)).

Key additions and changes in 0.2.0:

- **Theme engine, personalization and system appearance:** declarative themes
  and per-surface styles with live reload, one-click theme galleries with
  previews and Undo (`Vela Official`, `Vela Floating`, `Window Glass`, and
  `Vela Expressive` with a wallpaper-driven palette and matching lock screen),
  custom hex accents, taskbar clock/notification count options, Start icon and
  desktop icon toggles, and system font, icon theme and cursor settings shared
  with KDE and Qt apps with or without Plasma. See
  [#207](https://github.com/vela-desktop/vela/pull/207),
  [#212](https://github.com/vela-desktop/vela/pull/212),
  [#216](https://github.com/vela-desktop/vela/pull/216),
  [#244](https://github.com/vela-desktop/vela/pull/244),
  [#248](https://github.com/vela-desktop/vela/pull/248),
  [#330](https://github.com/vela-desktop/vela/pull/330) (based on
  [#312](https://github.com/vela-desktop/vela/pull/312) by
  [@Madvith-d](https://github.com/Madvith-d)),
  [#340](https://github.com/vela-desktop/vela/pull/340) and
  [system appearance](system-appearance.md).
- **Taskbar, Start menu and context menus:** taskbar placement on any screen
  edge, per-desktop and per-display filters, keyboard-accessible previews,
  attention indicators, app badges and progress, a per-icon tray drawer,
  drag-to-pin/raise, and Super+1…9/Super+0 ([#299](https://github.com/vela-desktop/vela/pull/299),
  [design](taskbar.md)); Start menu second pass with accent- and typo-forgiving
  search across apps, Settings pages, open windows and calculations, an
  alphabetical All apps list with hiding and "New" labels, drag-reordered pins,
  Lock/Hibernate and folder shortcuts, and full keyboard access
  ([#334](https://github.com/vela-desktop/vela/pull/334),
  [design](start-menu.md)); flat Desktop and Files context menus with KDE
  service menus and per-menu visibility toggles in Settings
  ([#298](https://github.com/vela-desktop/vela/pull/298)).
- **Keyboard, displays, notifications and reporting:** dedicated Keyboard
  section in Settings listing every system layout in Vela's language with a
  drawn preview and test field before adding, Caps Lock/Compose/modifier
  options, startup Num Lock ([#214](https://github.com/vela-desktop/vela/issues/214)),
  on-screen and lock-screen Caps Lock indicators, custom shortcuts with exact
  layout-aware modifiers, and a default terminal setting
  ([#311](https://github.com/vela-desktop/vela/pull/311),
  [design](keyboard.md)); non-overlapping monitor layouts with unplug gap
  closure ([#303](https://github.com/vela-desktop/vela/pull/303)), laptop lid
  handling with external displays ([#302](https://github.com/vela-desktop/vela/pull/302)),
  keyboard-opened panels appearing on the active display
  ([#320](https://github.com/vela-desktop/vela/pull/320)), and uncut
  pixel-aligned title text ([#316](https://github.com/vela-desktop/vela/pull/316));
  PC and peripheral battery alerts ([#215](https://github.com/vela-desktop/vela/pull/215))
  and accurate battery charge icons ([#332](https://github.com/vela-desktop/vela/pull/332));
  screen-sharing indicator with optional automatic Do Not Disturb
  ([#220](https://github.com/vela-desktop/vela/pull/220)) and right-click
  notification dismissal ([#188](https://github.com/vela-desktop/vela/pull/188));
  post-crash Vela Report notifications, new categories, optional backtraces and
  GitHub issue text ([#335](https://github.com/vela-desktop/vela/pull/335),
  [reporting](reporting.md), [post-crash notification](post-crash-notification.md)).
- **Languages and virtual machines:** Brazilian Portuguese (`pt-BR`) across the
  shell, Files, Settings, lock screen and polkit prompt, contributed by
  [@arthurlozano](https://github.com/arthurlozano)
  ([#317](https://github.com/vela-desktop/vela/pull/317)); experimental
  [QEMU/KVM + virtio-gpu + Vulkan Venus](virtual-machines.md) guest support
  ([#251](https://github.com/vela-desktop/vela/pull/251)), verified on one
  Fedora 44 KDE guest.
- **Architecture, security, packaging and CI:** official packages require an
  x86-64-v3 CPU with a session preflight check
  ([#245](https://github.com/vela-desktop/vela/pull/245)); `vela-shell` renders
  Qt Quick with Vulkan ([#286](https://github.com/vela-desktop/vela/pull/286))
  and holds less retained memory and VRAM, releasing hidden panels after 10 s
  ([#285](https://github.com/vela-desktop/vela/pull/285),
  [#322](https://github.com/vela-desktop/vela/pull/322),
  [#329](https://github.com/vela-desktop/vela/pull/329),
  [graphics memory](shell-graphics-memory.md)); stricter Snap sandbox
  boundaries and full RELRO ([#342](https://github.com/vela-desktop/vela/pull/342)),
  safe `app_id` icon handling ([#341](https://github.com/vela-desktop/vela/pull/341)),
  notification markup/image hardening
  ([#288](https://github.com/vela-desktop/vela/pull/288),
  [#289](https://github.com/vela-desktop/vela/pull/289)), restricted system
  prompts ([#290](https://github.com/vela-desktop/vela/pull/290)) and compositor
  audit fixes ([#321](https://github.com/vela-desktop/vela/pull/321));
  configurable update check intervals ([#190](https://github.com/vela-desktop/vela/pull/190)),
  packaging recipe previews ([#247](https://github.com/vela-desktop/vela/pull/247)),
  normal GitHub Beta releases ([#282](https://github.com/vela-desktop/vela/pull/282)),
  and wlr/GTK portal dependencies in Fedora and Ubuntu packages
  ([#310](https://github.com/vela-desktop/vela/pull/310),
  [#313](https://github.com/vela-desktop/vela/pull/313)); release automation
  ([#306](https://github.com/vela-desktop/vela/pull/306)–[#309](https://github.com/vela-desktop/vela/pull/309)),
  native/Qt static-analysis lanes with finding ceilings
  ([#327](https://github.com/vela-desktop/vela/pull/327), [lanes](ci-lanes.md)),
  nightly Valgrind Memcheck ([#324](https://github.com/vela-desktop/vela/pull/324)),
  parser fuzzing ([#294](https://github.com/vela-desktop/vela/pull/294)),
  digest-pinned NVIDIA CI images ([#300](https://github.com/vela-desktop/vela/pull/300))
  and experimental Intel ANV GPU CI ([#226](https://github.com/vela-desktop/vela/pull/226)).

[All changes](https://github.com/vela-desktop/vela/compare/v0.1.2...v0.2.0)

## 0.1

### The first Beta

Vela [0.1.0](https://github.com/vela-desktop/vela/releases/tag/v0.1.0)
shipped on 31 October 2026 for Arch Linux, Fedora 44 and Ubuntu 26.10.
Users could install a signed native package, choose Vela at login and get
updates from Settings. The Updates page was the one feature admitted during
the freeze. It showed the installed and available versions and the release
notes, then opened a terminal for the installation.
Real updates were tested in clean containers for all three distributions.
See the [Updates design](updates.md) and [#161](https://github.com/vela-desktop/vela/pull/161),
which superseded [#133](https://github.com/vela-desktop/vela/pull/133).

Several changes made the desktop ready for daily use. Vela's Bluetooth
agent handled pairing and PIN or passkey prompts from the shell and Settings.
The GTK and wlr portals supplied file choosers, screenshots and screen
sharing without requiring Plasma Workspace. X11 games could run at native
resolution and use direct scanout, and the lock screen kept its blurred
wallpaper sharp. See the [Bluetooth design](bluetooth.md),
[#146](https://github.com/vela-desktop/vela/pull/146),
[#157](https://github.com/vela-desktop/vela/pull/157),
[portal packaging](https://github.com/vela-desktop/vela/pull/120),
[X11 scaling](https://github.com/vela-desktop/vela/pull/167) and the
[lock-screen change](lock-wallpaper-quality.md) in [#149](https://github.com/vela-desktop/vela/pull/149).

On NVIDIA, deferred shared-memory readback kept screen capture from blocking
presentation while preserving the existing test thresholds.
The compositor also learned to detect Vulkan device loss and exit so the
supervisor could restart it. See [capture issue #132](https://github.com/vela-desktop/vela/issues/132),
[#156](https://github.com/vela-desktop/vela/pull/156),
[#173](https://github.com/vela-desktop/vela/pull/173) and the
[device-loss policy](vulkan-device-loss.md) implemented in [#147](https://github.com/vela-desktop/vela/pull/147).

Before publishing, the project ran the full AMD and NVIDIA suites on the
release commit and tested physical login sessions. A release rehearsal on a
public fork caught two bugs before the official tag. In a real session,
Settings found the Beta, opened the update terminal and prompted the user to
sign out to finish. The two [release channels](release-channels.md) established in 0.1 were Beta for
signed releases and Experimental for development revisions.
See the [GPU test policy](ci-quality.md#gpu-ci-policy),
[rehearsal](release-channels.md#rollout-validation),
[release fixes](https://github.com/vela-desktop/vela/pull/177),
[session checks](updates.md#11-stages) and [channel implementation](https://github.com/vela-desktop/vela/pull/160).

### Maintenance releases

[0.1.1](https://github.com/vela-desktop/vela/releases/tag/v0.1.1) shipped
on 3 November 2026. It addressed everyday input problems, including volume
controls that could stick and window borders that caught an unexpected
resize. It also reduced the size of the Ubuntu package.

[0.1.2](https://github.com/vela-desktop/vela/releases/tag/v0.1.2) shipped
on 16 November 2026 with two exceptions to the maintenance scope: Fedora 45
gained its own RPM alongside Fedora 44, and, to fix
[#222](https://github.com/vela-desktop/vela/issues/222), users could choose
KWallet or GNOME Keyring for app passwords while Vela Secrets was still
pending.
See the [Fedora packaging change](https://github.com/vela-desktop/vela/pull/224)
and the keyring changes in [#255](https://github.com/vela-desktop/vela/pull/255)
and [#277](https://github.com/vela-desktop/vela/pull/277).

Other backports improved allocation recovery, renderer pass reuse, resource
limits and compositor security. They also stabilized [text during animation
and scrolling](https://github.com/vela-desktop/vela/pull/217), prevented
[background apps from stealing focus](https://github.com/vela-desktop/vela/pull/264)
and reduced [copying during screen capture](https://github.com/vela-desktop/vela/pull/260).
Fixes kept [crowded taskbars navigable](https://github.com/vela-desktop/vela/pull/266),
preserved [preferences after a failed save](https://github.com/vela-desktop/vela/pull/267)
and restored [XDG icon theme discovery](https://github.com/vela-desktop/vela/pull/259).
The [0.1.2 tracker](https://github.com/vela-desktop/vela/issues/225) records
the backports.

### Moving to 0.2

With [0.2.0](https://github.com/vela-desktop/vela/releases/tag/v0.2.0) shipped
on 1 December 2026, maintenance and security updates moved to `0.2.x`
(`release/0.2`) and support for `0.1.x` ended. The updater shipped in
0.1.0–0.1.2 discovers only GitHub prereleases, so any remaining `0.1.x`
installations reach `0.2.x` through the
[one-time update instructions](release-channels.md#updating-older-beta-installations).
See the [release branch policy](release-channels.md#release-branches) and
the [roadmap](roadmap.md) for what comes next.
