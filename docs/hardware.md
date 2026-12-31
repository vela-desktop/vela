# Hardware coverage and known limitations

## CPU baseline: x86-64-v3

Vela's supported x86-64 builds require **x86-64-v3** (AVX2, FMA, BMI1/2
and the other features in the x86-64-v3 psABI level). The design reference is
**2017-era CPUs**, including first-generation AMD Ryzen and mainstream Intel
Core 7th generation, but CPU age is not used as a compatibility test. Some
older CPUs support v3; some newer entry-level processors do not.

The CMake default is `-march=x86-64-v3`; official Beta packages and normal
Experimental builds use this minimum. Local builders may explicitly select a
more specific CPU target (for example `znver5` for AMD Zen 5) by setting
`VELA_CPU_TARGET`. Such native packages are not portable to CPUs with fewer
features.

### Older CPUs

CPUs below x86-64-v3 are **not supported**: no package is published for them,
and Vela may not run at full performance. It can still be compiled on such a
machine:

```sh
vela-update --channel experimental
# If Vela isn't installed yet, from a clone of the repository:
sh vela/packaging/vela-update --channel experimental
```

This warns, asks whether to continue, and builds for the highest level the CPU
has, `x86-64-v2` or `x86-64` ([updates](updates.md#cpus-below-x86-64-v3)). Add
`--force` if the current version is installed but doesn't start. When building by hand, set
`-DVELA_CPU_TARGET=x86-64-v2`, `x86-64` or `native`. The Vulkan 1.4
requirement does not change. The distribution's own packages, such as Qt and
Mesa, must run on the CPU too.

### Session preflight

For installed desktop sessions, `vela-session` runs a POSIX-shell
`vela-cpu-check` preflight **before** starting the optimized compositor.
On an unsupported x86-64 CPU it exits with a readable error in
`~/.local/state/vela/vela.log` (or `$XDG_STATE_HOME/vela/vela.log`)
rather than knowingly launching a binary that may fault with `SIGILL`.
It checks the x86-64 level the installed build was compiled for: v3 for the
packages, `x86-64-v2` or `x86-64` for a local build on an older CPU. CMake asks
the compiler which level `VELA_CPU_TARGET` includes, so `native` and CPU names
work too. It does not check the additional features of locally specialized
`native`, `x86-64-v4` or `znver5` builds. Starting the compositor directly
bypasses the installed session preflight.

The CPU instruction set and **Vulkan 1.4** requirements are independent.
A graphics upgrade cannot supply missing CPU instructions. A machine using
CPU rendering still needs a Vulkan 1.4 driver.

## GPU baseline

Hardware acceleration needs a **Vulkan 1.4** GPU with the DMA-BUF and DRM
capabilities listed in [the renderer guide](renderer.md#71-minimum-requirement).
This remains the minimum for Beta 0.2. On `main` (0.3), Vela can also run
on [Mesa Lavapipe](virtual-machines.md#without-3d-acceleration) using writable
output buffers and shared-memory clients. This costs CPU time and one extra
image per output buffer. Verify the intended display backend and workload.

## Evidence, not a compatibility guarantee

Two hardware-backed paths provide mandatory GPU-labeled test coverage
(functional, sharpness and sharpness-cpu): the self-hosted
**AMD Radeon RX 9070 XT** and a **rented NVIDIA RTX GPU on Vast.ai**,
whose model may vary by run. The RTX 4070 laptop was used by the previous
NVIDIA runner, not the current CI. A third, experimental manual Intel
ANV runner is informational, not mandatory: its full GPU suite first passed
(27 of 27, none skipped) on `main` at `10e43095` on 15 November 2026. See the
[GPU CI policy](ci-quality.md#gpu-ci-policy) for mandatory coverage,
candidate revision checks and release rules.

| Environment | What has been established | What remains uncertain |
|---|---|---|
| AMD Radeon RX 9070 XT + Mesa/RADV, CachyOS | Primary development machine and the AMD GPU CI runner: the GPU suites run on it for relevant GPU changes and releases, and it is used daily as a DRM session | Not representative of every AMD generation or every multi-display setup |
| NVIDIA RTX GPU + proprietary driver, Vast.ai rental (digest-pinned Arch Linux image) | The current NVIDIA GPU CI rents a supported single-GPU instance per run to execute the same GPU suites; actual model and driver vary | Runs are headless, so physical DRM/KMS, screen sharing and suspend/resume still need manual verification; known failures are tracked as issues (such as [#132](https://github.com/vela-desktop/vela/issues/132)) |
| Intel Alder Lake-UP3 UHD Graphics (8086:46b3) + Mesa/ANV 26.2.5, CachyOS | Hardware Vulkan 1.4 and required DRM/dma-buf extensions confirmed; the experimental manual Intel GPU CI passes the full GPU suites (first on 15 November 2026) | Not a mandatory check, so a release may ship without an Intel run; timing-sensitive synchronization on a shared GPU engine and physical KMS need further testing |
| NVK | Listed as an intended Vulkan driver option | Compatibility is not demonstrated by the AMD test runs |
| VMs and virtio/Venus | One Fedora 44 KDE guest verified with [Vulkan output allocation and Zink clients](virtual-machines.md), without GPU passthrough: nested and DRM/KMS login, Vulkan/X11 windows, capture and 125% scale | Other stacks, full GPU suites, lock/unlock and logout remain unverified; a client stall and KDE autostart observation are recorded in the VM guide |
| QEMU/KVM with 3D disabled | [Mesa Lavapipe on two vCPUs](virtual-machines.md#without-3d-acceleration) with DRM/KMS, shell, Files, Settings and capture on virtio-gpu, standard VGA, Bochs and QXL. XWayland tested on virtio-gpu | The kernel rejected QEMU's VMware SVGA adapter. Slower CPUs and complete login sessions need testing |
| Hybrid and multi-GPU systems | Supported configurations are an architectural goal | Correct operation across GPU boundaries needs dedicated tests |

These are **coverage descriptions**, not a ranking of hardware or a statement that every item was individually tested in this documentation change.

## Before trying Vela

- Retain a working desktop session or TTY as a fallback. Vela is beta software.
- Confirm Vulkan 1.4 and compatible drivers. Hardware rendering also needs a usable render node.
- Prefer [running nested](development.md#run-vela-nested) before using Vela as your login session. Nested mode does not prove physical DRM/scanout works.
- For reporting, note distro, kernel, GPU, Vulkan driver, GPU driver version, display mode/refresh/scale, nested or DRM session and the Vela commit.
- The headless functional and sharpness tests check important invariants but do not replace observing the real monitor and driver.

## Integration services

On Arch, the Beta ([`vela`](../packaging/arch/PKGBUILD.beta)) and Experimental ([`vela-git`](../packaging/arch/PKGBUILD)) packages install Vela Core and the standard Vela Desktop integration together. Both the [Fedora package](../packaging/fedora/vela.spec) and the Ubuntu DEB (Beta `v0.2.0` and Experimental) require the wlr portal backend and recommend the GTK one, which DNF and APT install by default. Additional hardware and services remain optional.

| Feature | Typically needed |
|---|---|
| Network / Wi-Fi | NetworkManager |
| Bluetooth | BlueZ, with `bluetooth.service` running ([installation](installation.md#bluetooth)) |
| Audio controls and per-app volumes | PipeWire and WirePlumber (PulseAudio without PipeWire is not supported) |
| X11 apps and older games | Xwayland |
| Removable and unmounted storage | UDisks2 |
| Screen sharing / application portals | `xdg-desktop-portal` with `xdg-desktop-portal-gtk` for file choosers and other generic portals, and `xdg-desktop-portal-wlr` for screenshots and screencasts. KDE is an optional fallback for generic portals if already installed |
| KDE styling and secrets | Appropriate KDE icon/theme/wallet components |

Vela does not install `xdg-desktop-portal-kde` or Plasma Workspace. Konsole and Breeze icons remain default desktop components. BlueZ remains optional for native Vela Bluetooth integration; Bluedevil plus bluez-obex are optional for Bluetooth file sending from Files.

The Vela compositor and Vulkan renderer are Vela's own; reusing standard Linux services and selected KDE components does not mean running KDE's compositor or Plasma shell.

## Suggested manual smoke tests

On the affected physical GPU, test login/logout, multiple displays and scaling (arranging them in Settings, unplugging one and plugging it back in), Alt+Tab and snapping, locking/unlocking, audio mute and network scanning, screenshots and screen sharing, device hotplug, suspend/resume (on a laptop, closing the lid with and without an external display), the taskbar on every display and recovery from a compositor/shell crash where safe. Record observed pass/fail/untested status per test; do not infer it from a generic CI green check. Specifically verify the file chooser through a sandboxed application, GTK as the selected generic portal, actual screencast and screenshot portal calls through wlr, and an interactive screen-share chooser. When testing the optional KDE fallback, remove GTK only in a disposable test environment and confirm the file chooser still works with KDE installed. After a coordinated Qt and LayerShellQt upgrade, launch the unchanged packages and record any failure before attempting a rebuild. Follow the [Qt upgrade checks](qt-private-api.md).

### Sound

The automated audio tests run on a private PipeWire whose devices are null sinks ([audio](audio.md#11-tests)): no sound card, no Bluetooth, no hardware mixer. These need a real machine:

- **Volume**: the volume keys and a knob on a real sound card move the hardware mixer (through the device's route); the volume is the same after logging out and in.
- **Headphones**: unplugging hides them and moves the sound to the next output; plugging them back returns the sound to them if they were the default.
- **Sound card**: switching profiles, HDMI/DisplayPort audio, turning a device off and on.
- **Bluetooth headset**: battery, codecs, call mode, devices with few volume steps.
- **Microphone**: the mute key and its indicator; on laptops, its LED. The microphone icon in the tray with real apps (a browser, Discord, OBS), including a paused recording and echo-cancelling or noise filters.
- **Sample rate and format** (Sound › Advanced and a device's properties): on a USB DAC, "Automatic" following the music, a fixed device rate, a sample format, and the format shown live while the music changes; an HDMI receiver and a Bluetooth headset with "Automatic".
- **Restart audio**: sound comes back, and the shell and Settings follow without restarting.
- **Rename**: a device's new name shows at once in Vela, and in other apps (pavucontrol, a browser's device list) after logging out and in or "Restart audio"; going back to the device's own name the same way.

### Bluetooth

The automated Bluetooth tests run the real `vela-bluetooth` against a fake BlueZ ([Bluetooth](bluetooth.md#11-tests)): no radio, no real device. In a Vela session with only `bluez` installed (no BlueDevil or blueman), these need a real machine:

- **Devices**: an LE mouse; a keyboard (passkey or legacy PIN); a phone (numeric comparison, started from Vela and from the phone); a headset (battery in quick settings and in the sound page, codec and profile in Sound).
- **Two at once**: a phone asking to pair while a mouse is pairing.
- **Adapters**: unplugging a USB dongle; two adapters at once, and choosing one in Settings › Bluetooth & devices › Advanced.
- **A laptop with a platform Bluetooth switch** (asus-wmi, hp-wmi...), blocked from Plasma: the switch in Vela shows Off and turning it on brings the radio back.
- **`systemctl restart bluetooth`** with Settings open: the page empties and comes back by itself.
- **Searching, other scan first**: start `bluetoothctl scan on`, then open "Add a device". Vela says another app is searching and does not make the PC discoverable. Close both searches.
- **Searching, Vela first**: open "Add a device" while nothing else scans, then start `bluetoothctl scan on` and close Vela's Add dialog. If BlueZ leaves the PC visible, Vela offers "Stop being visible".
- **Locking** the screen with "Add a device" open: the search and the pairing stop; after unlocking, "Search again".
- **Another desktop** (Plasma) on another console at the same time:
  - pairing from Plasma while Vela is in the background works with Plasma's agent;
  - Plasma's discoverability is not changed by Vela;
  - switching back to Vela gives Vela the agent again.

`vela-bluetooth` writes what it does (adapters, operations, questions, searches, the session) to the session log, `~/.local/state/vela/vela.log` (the previous session's is `vela.log.old`; [reporting](reporting.md) collects it): `grep vela-bluetooth ~/.local/state/vela/vela.log`. `bluetoothctl show` and `bluetoothctl devices` are the reference for what BlueZ itself says.

### Brightness

The automated brightness tests run on fake monitors and a fake backlight ([brightness](brightness.md#12-tests)). Vela speaks DDC/CI itself, on `/dev/i2c-N`, and installs what it needs: a udev rule that gives the session's user the I²C buses of display adapters (`/usr/lib/udev/rules.d/70-vela-i2c.rules`) and `i2c-dev` at boot (`/usr/lib/modules-load.d/vela-i2c.conf`). `ddcutil` is not needed; it is the reference for checking the slider.

- **No slider for an external monitor**: many monitors ship with **DDC/CI turned off** in their own menu (Settings › Display says so). Turning it on and coming back to Settings is enough. Docks and MST hubs often don't pass DDC/CI through.
- **"Vela can't reach this display"**: the udev rule or `i2c-dev` isn't active yet; log out and in after installing, or reboot.
- **NVIDIA's proprietary driver** may need the I²C options that ddcutil documents (its `nvidia-i2c.conf`).
- `vela-brightness --probe` (in `/usr/lib/vela`, or `/usr/libexec/vela` on Fedora) prints each connector, its bus and one read; it only reads. Vela Report includes it under "Display brightness".

To check on a real machine, with `ddcutil getvcp 10` as the reference:

- Every monitor gets a slider or the right reason; a drag ends on the value shown; 0% and back.
- The monitor's own buttons move a slider that is on screen.
- Unplug and replug, idle off and back on, VT switch, suspend and resume with Settings open.
- NVIDIA (the `read()`/`write()` fallback) and Intel; a laptop: the backlight chosen, its minimum, OLED if available; a dock or MST hub.

See [testing.md](testing.md) and [reporting.md](reporting.md) for automated tests and privacy-aware diagnostics.

## GPU resource cleanup and driver regression checks

The normal compositor shutdown releases its renderer, allocator, and Vulkan
device in that order, after wlroots backends, buffers, and scene listeners.
Historically, nested amdgpu sessions sometimes crashed during explicit Vulkan
cleanup. A dangling `wlr_buffer` destroy-listener bug was subsequently fixed,
so resource teardown is re-enabled. This does **not** establish that all Mesa
or driver combinations are free of lifecycle bugs.

`VELA_SKIP_VULKAN_CLEANUP=1` is an emergency diagnostic opt-out for a
regression on a particular driver: it restores the previous behavior where
remaining Vulkan objects are left to process teardown. Do not enable this
by default or describe the opt-out as a fix for the root cause.

The functional suite checks shutdown with a live client, normal and supervised
logout, repeated clean exits, output power-state changes while locked, and the
explicit opt-out. Every cleanup test asserts the **completion** log, not merely
the announcement that teardown is about to start. On dedicated GPU CI runners,
`VELA_SHUTDOWN_STRESS_CYCLES=30 VELA_SHUTDOWN_VALIDATE=1` enables thirty
consecutive exits and Vulkan validation for these scenarios. Ensure
`VK_LAYER_KHRONOS_validation` is installed: the harness fails when requested
validation cannot be enabled. AMD and NVIDIA GPU CI workflows still use
the **headless** backend and cannot exercise connector power cycling.

Before merging a change to teardown behavior, verify on **AMD RADV, NVIDIA
proprietary, and Intel ANV** as hardware becomes available, and record
driver/Mesa/kernel versions, session type, cycle count and pass/fail:

- Direct DRM/KMS session on a dedicated VT and nested Wayland/X11 session,
  each exiting cleanly with an application still open.
- At least 30 successive login/logout cycles; check that the supervisor
  does not restart the compositor on a voluntary logout.
- Lock, *physically* power the display off/on (including a monitor replug
  where safe), unlock, and log out. Repeat a logout while still locked.
- With `VELA_VULKAN_VALIDATION=1`, confirm the layer is enabled and check for
  errors. Require the `Shutdown: Vulkan resource cleanup complete` line,
  exit code 0 and no compositor-crash message.
- Inspect kernel/driver messages (`journalctl -k -b`) and session/supervisor
  logs for GPU resets, faults or hangs; a clean exit code alone is not enough.

Do not run these physical-display scenarios unattended on a workstation's
active graphical session. Record **not tested** separately from **passed**.
A headless GPU CI pass must never be reported as a direct DRM/KMS pass.
