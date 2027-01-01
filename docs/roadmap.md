# Roadmap

<a id="01--first-beta-stability-integration-release-readiness"></a>
<a id="02--personalization-productivity-and-architectural-hardening"></a>

The current Beta is [`v0.2.1`](https://github.com/vela-desktop/vela/releases/tag/v0.2.1).
The [release history](release-history.md) covers every Beta series and its
maintenance releases. `main` carries the next release, available on the
Experimental channel. The targets for 0.3–0.6 are provisional. See
[hardware coverage](hardware.md) for the GPU and driver combinations tested
so far.

<a id="03--touch-pen-input-methods-and-on-screen-keyboard-indicative"></a>
<a id="03--input-and-experimental-hdr-indicative"></a>

## 0.3 — Input, UI toolkit and experimental HDR (indicative)

Everything merged into `main` ships in the next Beta (0.3); until then it is on
the Experimental channel.

**0.3 work already merged into `main`:**

- **Wayland dialogs across applications.** The compositor supports
  xdg-foreign v1 and v2 and the xdg-dialog modal hint. A sandboxed app
  can [export its own window](security-model.md#privileged-protocols)
  to a dialog service.
- **Lock screen, supervisor and compositor reliability:** hardened secret
  wiping, PAM conversation/thread lifecycle and SHM buffers in `vela-lock`
  ([#349](https://github.com/vela-desktop/vela/pull/349)); event-driven
  supervisor wait loop with adaptive resource logging
  ([#348](https://github.com/vela-desktop/vela/pull/348)); compositor fix
  avoiding layer-shell configures over a held commit that caused random shell
  restarts under GPU load ([#362](https://github.com/vela-desktop/vela/pull/362));
  hardware cursor active from login on Mesa GPUs
  ([#367](https://github.com/vela-desktop/vela/pull/367)); Files Details header
  columns preserved while dragging their border
  ([#359](https://github.com/vela-desktop/vela/pull/359)); one Flatpak and
  Snap sandbox detection for the compositor and the Bluetooth and update
  services, which no longer reject classic snaps and fail closed on planted
  symlinks ([#372](https://github.com/vela-desktop/vela/pull/372)).
- **Qt decoupling and build hygiene:** isolated `Qt6::GuiPrivate` and decoupled
  `Vela.Controls` from `vela-shell`
  ([#363](https://github.com/vela-desktop/vela/pull/363)); wired the Vulkan
  application version from CMake and expanded libFuzzer coverage from 3 to 8
  parser targets ([#350](https://github.com/vela-desktop/vela/pull/350));
  aligned Arch, Fedora and Ubuntu packaging around a single branch-specific
  version defined in `packaging/versions.conf`
  ([#373](https://github.com/vela-desktop/vela/pull/373)).
- The shell and Files now share the same [context menu stack](renderer.md#14-context-menus).
  Settings cards give their controls accessible names
  ([#465](https://github.com/vela-desktop/vela/pull/465),
  [#484](https://github.com/vela-desktop/vela/pull/484)).
  App tooltips use the shared `HoverTip` to stay inside the window
  ([#488](https://github.com/vela-desktop/vela/pull/488)).
- **Benchmarks (`vela-bench`):** isolated TTY session qualification (P0,
  [#353](https://github.com/vela-desktop/vela/pull/353)), campaign core
  planner, resumable instrument checks and offline reports (P1,
  [#355](https://github.com/vela-desktop/vela/pull/355)), and native Wayland
  input, animation and paired CPU/GPU workloads in isolated Vela and Plasma
  sessions (P2, [#358](https://github.com/vela-desktop/vela/pull/358)).
- **Test isolation and CI:** functional test sessions isolated from host
  environment and state ([#366](https://github.com/vela-desktop/vela/pull/366)),
  real-shell functional suite split into five modules
  ([#371](https://github.com/vela-desktop/vela/pull/371)), and NVIDIA Vast.ai
  container render-node group hardening
  ([#369](https://github.com/vela-desktop/vela/pull/369)).

The proposed input scope covers touch, pen, input methods and the on-screen
keyboard.

- **Wayland text input and IMEs:** text-input-v3, input-method-v2,
  focus and preedit/commit correctness, real fcitx5/IBus interoperability.
  Reconcile the input-method stages with the OSK design.
- **Touch, pressure-sensitive pen and tablet mode.**
  [Steps 1 and 2](touch.md#11-steps) cover native `wl_touch`, pointer
  compatibility including X11, pen buttons, gestures, decorations and
  controls that work without hover. Hardware validation remains open.
  Step 3 covers pen pressure, tilt, eraser, curves,
  tablet mode and sensor rotation.
  Mapping multiple external touchscreens to outputs remains explicitly
  outside the initial design unless separately scoped.
- **Native on-screen keyboard:**
  [design #95](https://github.com/vela-desktop/vela/pull/95), K0–K5,
  with hardware layouts, manual and touch-triggered invocation,
  docked/floating and specialized layouts, variants/emoji/clipboard,
  secure input and touch-only lock/polkit access. The [lock screen](keyboard.md)
  has its own local panel in 0.3. It accepts both pointer clicks and
  [native taps](touch.md#59-the-lock-screen).
- **Keyboard, second pass** (deferred from the 0.2
  [keyboard design](keyboard.md#14-not-in-scope)): an editor for Vela's own
  shortcuts; a taskbar layout indicator and on-screen layout switcher; a
  choice of the layout-switch combination; a layout per window or app and
  one layout for every keyboard; reordering layouts by dragging and custom
  labels; the full XKB option list; special keys (Calculator, Mail,
  Search) bound to Vela's actions; accents on a held key and an emoji
  picker, with the input methods; keyboard backlight; slow, bounce and
  mouse keys.

**Validation:** real touchscreen, pen and convertible/tablet testing;
rotation/scaling and gestures, touch-only unlock and password entry,
IME/Xwayland interoperability; no regressions for existing desktop
input, compositor or GPU behavior.

The **[Vela UI Toolkit](ui-toolkit.md)** targets 0.3. A developer
should be able to build a complete Vela application in Qt Quick using
the same components as the desktop. A change to a shared control should
reach the shell and applications together, including keyboard navigation,
screen-reader access, touch interaction and fractional scaling.

- Consolidate `Vela.Controls`, themes and motion into one internal toolkit.
  Define shared design tokens for color, typography, spacing, shape,
  iconography, effects and animation. Keep compositor decorations aligned
  through the same values while the compositor stays in C17 without Qt.
- Provide controls, layouts, navigation, actions, dialogs and menus,
  together with window and application setup. Remove dependencies from
  shared UI code back into the shell. Document how to build and use it
  and prove it with a [two-window application](ui-toolkit.md#the-reference-application)
  built independently of the desktop. Exercise large collections,
  concurrent edits and recovery from failed operations.
- Use the [component inventory](ui-toolkit.md#component-inventory) to
  track adoption in the shell, Settings, Files and other first-party
  Qt Quick interfaces. Test both looks, including transitions between
  touch, keyboard and mouse. The shared menu move, gallery and preference
  rows are early steps. [Completion](ui-toolkit.md#what-completes-03)
  requires real workflows and a comparison of the whole migration
  against the desktop before it began.

**[Desktop portals](desktop-portals.md)** also target 0.3. Give apps a
dedicated file chooser with Files navigation and selection. Publish
application colors and reduced motion through the Settings portal.
Select both backends only in Vela. Keep the existing GTK and KDE
fallbacks and wlr capture. Support Wayland window parenting for the
chooser, including across displays.

**Experimental HDR** is a parallel candidate for 0.3. The initial scope of
[renderer stage S7](renderer.md#11-stages) is 10-bit HDR output on compatible
DRM/KMS displays, with Wayland `color-management-v1` support for parametric
color descriptions and correct composition of SDR and HDR content. Define
reference white and brightness behavior, and verify SDR fallback, mixed
SDR/HDR displays and capture on physical hardware before shipping. The
input milestone can ship independently. Per-display ICC profiles remain a
later candidate under 0.5.

## 0.4 — Coordinated visual redesign (highly indicative)

Possible milestone for a distinctive, coherent default Vela visual language
across compositor-owned chrome, shell, Settings, Files and first-party
tools. The theme system and Vela Expressive (shipped in 0.2) are
not themselves the coordinated default redesign. Candidate supporting UX
work includes Start's Recommended content and pinned-app folders, further
taskbar layouts such as uncombined buttons, system sounds, font and regional
settings, and printing/scanning integration. Which of these belongs in 0.4
is provisional.

Use the [0.3 toolkit](ui-toolkit.md) to develop the new
default look. Explore typography, icons, layouts, materials and motion in
the gallery, then apply them across the desktop. Compare the compositor's
decorations with the shell and applications on the same display. Preserve
interaction, accessibility and compatibility with existing themes as
each surface adopts the design.

**Design development is intentionally independent of release integration.**
A dedicated long-lived branch may be used for gradual exploration and
prototyping **ahead of 0.4**. Early exploration does not by itself
justify merging an unfinished cross-desktop redesign into 0.3.
Validate reusable components, scaling, accessibility and migration before
proposing an integration series.

Type and icon work may live in **separate dedicated repositories**
(for a Vela font and an icon system, respectively), allowing independent
iteration, licensing, versioning and tests. Those repositories and their
interfaces are **future possibilities, not already created projects**;
decisions on ownership and integration stay open. Alternative visual
styles (including a more Windows-like secondary option) are exploration
ideas, not a commitment to imitate another desktop.

## 0.5 — Hardware, graphics and platform depth (indicative)

Candidate larger systems work:

- **Vela UI Toolkit maturation:** extend the application patterns, examples
  and component tests as new first-party applications adopt the toolkit.
  Complete any remaining migrations from the 0.4 redesign. Define versioning
  and compatibility for the documented QML and CMake interfaces. Evaluate
  standalone packaging, an independent repository and third-party developer
  support once those interfaces are sufficiently stable.
- Per-display ICC profiles and broader color-management support.
- Hybrid/multi-GPU rendering and device selection, plus optional
  per-monitor virtual desktops where the architecture permits.
- Battery health/charge thresholds, ambient-light and adaptive
  power policy, users/accounts, calendar-event integration.
- A shared file/content indexing service, Files remote locations
  (if not completed earlier), disk-image mounting and more complete
  physical-device integration where appropriate.
- A native Task Manager, a standalone image viewer if justified,
  Debian packaging and a practical live image or VM distribution.

These are substantial independent projects; do not treat them as one
all-or-nothing compatibility promise.

## 0.6 — Ecosystem and longer-horizon completeness (indicative)

Potential future work includes full session/app restore, widgets and
their data sources, file tagging, deeper system/application services,
optional audio ducking, and **only if justified** additional first-party
apps such as a text editor, terminal or calculator. Each would need its
own design, cost/maintenance analysis and definition of done.

## In progress

| Work | Design | Pull request | Status | Release target |
|---|---|---|---|---|
| **Snipping Tool extensions**: OCR, delay, color picker and recording | in PR | [#118](https://github.com/vela-desktop/vela/pull/118) | draft; rebase, review and test | unassigned (deferred from 0.2) |
| **Always-on-top** | in PR | [#108](https://github.com/vela-desktop/vela/pull/108) | draft; review and test | unassigned (deferred from 0.2) |
| **Desktop preferences** | [#236](https://github.com/vela-desktop/vela/issues/236) | [#235](https://github.com/vela-desktop/vela/pull/235) | open fix PR | 0.2.x / 0.3 candidate |
| **Text input and IME** | reconcile with OSK | — | not implemented | 0.3 proposed |
| **Touch, pen and tablet mode** | [Touch and pen](touch.md) | [#94](https://github.com/vela-desktop/vela/pull/94) | steps 1 and 2 merged, hardware checks and step 3 pending | 0.3 proposed |
| **On-screen keyboard** | [#95](https://github.com/vela-desktop/vela/pull/95) | #95 (design) | design open, code pending | 0.3 proposed |
| **Experimental HDR** (renderer S7) | [renderer §11](renderer.md#11-stages) | — | not implemented | 0.3 candidate |
| **Vela UI Toolkit** | [Toolkit guide](ui-toolkit.md) | [#440](https://github.com/vela-desktop/vela/pull/440) | application toolkit, gallery, reference app and desktop migrations in review | 0.3 |
| **Desktop portals** | [Portal guide](desktop-portals.md) | based on [#440](https://github.com/vela-desktop/vela/pull/440) | Files, Settings and cross-client Wayland dialogs | 0.3 |
| **Benchmark suite** | in PR | [#109](https://github.com/vela-desktop/vela/pull/109) | P0–P2 merged ([#353](https://github.com/vela-desktop/vela/pull/353), [#355](https://github.com/vela-desktop/vela/pull/355), [#358](https://github.com/vela-desktop/vela/pull/358)); further stages ongoing | 0.3 / unassigned |

## Next — Not yet assigned to a release

These ideas are open for evaluation. The release sections above record any
provisional targets.

| Candidate | Status |
|---|---|
| Window rules, remembering position/size, cross-monitor/desktop shortcuts and picture-in-picture | Unscheduled |
| Super+P projection menu, mirroring and improved VRR/animation policy | Unscheduled; physical display validation required |
| External touchscreen-to-output mapping beyond initial #94 scope | Unscheduled |
| Start file search and taskbar auto-hide | Unscheduled; Settings pages in Start's search shipped in 0.2 (#334) |
| Brightness key OSD | Unscheduled; emoji picker, keyboard backlight and shortcut editor proposed for 0.3 |
| Fullscreen-aware DND and broader grouped notifications beyond Expressive | Unscheduled; screen-sharing DND and Expressive grouping already implemented |
| Screenshot annotations, Files batch rename | Unscheduled; the post-crash notification leading to Vela Report merged via #335 |
| Voluntary project support: a localized Support Vela link in Settings > System > About, and on a welcome page if one is introduced, to the project's support page | Proposed for 0.3; never a donation prompt at login, recurring notifications or supporter-only features |
| Further Ubuntu updater and package integration validation | Continuous |
| More Wayland protocols (fifo, commit-timing) | Evaluate individually; security-context support already merged via #258 |
| Live blur behind compositor title bars | Unscheduled; a cache for unchanged blurred backgrounds was rejected ([visual coherence §9](visual-coherence.md#9-rejected)) |
| Official pacman package repository for system-managed updates | Unscheduled |
| Additional languages and community translation workflow | Continuous |

## Not planned

Decisions already taken. Each design document explains why.

- **A separate GL or CPU renderer.** Vela keeps one Vulkan 1.4 renderer.
  Since 0.3 it can also run on the CPU through
  [Mesa Lavapipe](renderer.md#71-minimum-requirement).
- **Fewer effects on battery.** There is no automatic power-saving mode that
  turns off blur or animations ([renderer §2](renderer.md#2-decisions-taken)).
- **PulseAudio without PipeWire**, and `libpulse` as a backend
  ([audio §2](audio.md#2-decisions-taken)).
- **Echo cancellation, noise suppression, mono audio, spatial sound and audio
  "enhancements"** ([audio §10](audio.md#10-not-in-scope)).
- **Software dimming in SDR** for monitors without DDC/CI: it costs contrast
  and saves no power ([#45](https://github.com/vela-desktop/vela/pull/45)).
- **One brightness slider for all monitors** ([#45](https://github.com/vela-desktop/vela/pull/45)).
- **32-bit builds.**

## Done

This is an overview of capabilities implemented on `main`. The release
sections above record when work was integrated or published.

- **Session**: login entry, systemd and D-Bus, portals, Xwayland, lock screen,
  idle, notifications, system tray, and Vela's own
  [polkit agent](polkit-agent.md) (User Account Control).
- **Updates**: the [Updates page](updates.md) in Settings, background checks
  and notifications, over `vela-update-daemon`, with configurable check
  intervals; Beta and Experimental
  [release channels](release-channels.md) on Arch, Fedora 44 and 45, and Ubuntu 26.10.
- **Compositor and renderer**: a [C core](c-core.md), Vela's own scene and
  [Vulkan renderer](renderer.md), pixel-exact fractional scaling, late
  latching, live acrylic blur, rounded corners and shadows, Vela's title bar,
  a clean exit on [Vulkan device loss](vulkan-device-loss.md), and a shell
  that renders with Vulkan too.
- **Displays and gaming**: native display configuration with compositor-owned
  rollback, multi-monitor hotplug with per-output scale and layouts that
  never overlap, laptop lids with external displays, direct scanout, VRR,
  tearing control, explicit sync, X11 apps and games at native resolution,
  Night Light, and
  [brightness](brightness.md) per monitor over DDC/CI and the kernel backlight
  (implemented and tested, including on real hardware).
- **Desktop**: Settings, Files (with a quick preview on Space: pictures, PDFs,
  text, videos and sounds), [Start](start-menu.md) (fuzzy search across apps,
  Settings pages, open windows and calculations, alphabetical All apps,
  drag-reordered pins, Lock/Hibernate and folder shortcuts), desktop icons,
  virtual desktops, Task View, snap layouts and Snap Assist, context menus with
  entries that can be hidden in Settings, light mode, a show-desktop strip,
  Caffeine, and file transfers in the taskbar.
- **Taskbar**: placement on any screen edge, window filters by desktop and
  display, attention indicators, app badges and progress, a configurable tray
  drawer, drag and drop, paging when space runs out, and Super+1…9 and
  Super+0 ([design](taskbar.md)).
- **Personalization**: a [theme engine](theme-system.md) with declarative
  themes and per-surface styles, theme galleries with previews and Undo,
  accent, clock and Start icon settings, [system appearance](system-appearance.md)
  (font, icon and cursor themes shared with KDE/Qt), and Vela Expressive with a
  palette that can follow the wallpaper.
- **Visual coherence**: the same pixels, clock and motion across compositor,
  shell and apps, and shared controls for all of Vela's interfaces
  ([plan](visual-coherence.md)).
- **Keyboard**: every system layout with a drawn preview to type with, Caps
  Lock, Compose and modifier options, Num Lock at startup, Caps Lock on
  screen, custom shortcuts and a default terminal ([design](keyboard.md)).
- **Daily comfort**: clipboard history, snipping tool, touchpad gestures,
  mouse and touchpad settings, [battery alerts](battery-notifications.md) for
  the PC and peripherals, and a [screen-sharing indicator](screen-sharing.md)
  with optional automatic Do Not Disturb.
- **Power**: manual energy-saver/balanced/performance profiles where
  `power-profiles-daemon` offers them; screen-off idle timeout and
  lock-on-idle controls in Settings.
- **Audio**: one [native backend](audio.md) for the shell and Settings, with
  per-app inputs and outputs, levels, microphone in use, device profiles,
  codecs and sample rates.
- **Bluetooth**: the [`vela-bluetooth`](bluetooth.md) daemon with its own
  pairing agent, used by the shell, quick settings, Settings and audio.
- **Reliability, security and testing**: compositor and shell crash recovery,
  hardened lock screen and Snap sandbox boundary, [`vela-report`](reporting.md)
  for guided and post-crash bug reports, `vela-update`,
  [signed packages with verified provenance](package-provenance.md) for Arch
  and Fedora and for every Beta release, [rehearsed releases](release-automation.md),
  8 libFuzzer parser targets, nightly Valgrind Memcheck, `vela-bench` P0–P2
  isolated TTY benchmarking, and CI with sanitizers, native/Qt static-analysis
  lanes and real AMD and NVIDIA GPUs (self-hosted RX 9070 XT and per-run
  Vast.ai NVIDIA RTX rentals) for GPU-affecting changes and releases.
- **Virtual machines** (experimental): [QEMU/KVM guests](virtual-machines.md)
  with virtio-gpu and Vulkan Venus.
- **Languages**: English, Italian, Brazilian Portuguese and German, switched
  live from Settings.

## Keeping this page current

This page changes in the same pull request as the work it describes:

- A new design document adds its row to **In progress**.
- The pull request that finishes a feature records it in the relevant release section.
- When a new minor Beta ships, update the supported series here and move the
  completed milestone to the [release history](release-history.md).
- Distinguish merged main changes, proposed release candidates and
  actually published Beta features.
- Finalize each release's remaining scope explicitly; review and either accept
  or defer old draft PRs, never merge them unconditionally.
- Mark all unreleased targets as estimates and revise them after testing.
- Work on a future redesign branch or independent font/icon repositories
  may begin early without merging unfinished designs into `main`.
- Keep **Done** as a summary of existing capabilities, and add each merged
  capability to it. List remaining work in **Next**; never re-list
  implemented features such as clipboard history as future work.

To propose a feature, open an issue that describes the behavior first
(see [CONTRIBUTING](../CONTRIBUTING.md)).
