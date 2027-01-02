# Developing Vela

This document covers the day-to-day development workflow for Vela: building, running nested or headless sessions, the repository layout, and the tools used to inspect a live compositor.

For renderer design and frame scheduling, see [renderer.md](renderer.md). For the complete test setup, see [testing.md](testing.md). Runtime overrides and debug switches are documented in [configuration.md](configuration.md).

## Build

Vela requires CMake 3.22 or newer, Ninja, a C17 and C++20 compiler, wlroots 0.20, Qt 6.7 or newer with its Linguist tools, LayerShellQt, Vulkan headers and loader, `glslc`, GBM, libdrm, FreeType, HarfBuzz, Fontconfig and PAM. librsvg is optional (app icons in the title bar). The development tools and tests also need zlib, GoogleTest and Python 3.13 or newer. Distribution package lists are below in [distribution dependencies](#distribution-dependencies).

The [standalone toolkit](ui-toolkit.md) and Files support Qt 6.7.
Building the shell and authentication prompt also needs LayerShellQt
with `Window::setScreen()` and `Window::setWantsToBeOnActiveScreen()`.
These APIs select a specific monitor or let the compositor place the
dialog. LayerShellQt 6.2.1 and 6.3.4 lack them. We verified the
desktop with LayerShellQt 6.7.5 and Qt 6.11.2, and with LayerShellQt
6.8.4 and Qt 6.12.1. Use matching Qt and LayerShellQt packages.

## Distribution dependencies

These packages are for **building Vela from source**, not the runtime requirements of the [user installer](installation.md). Arch `vela-git` deliberately installs Core and Desktop together: Konsole, Breeze icons, `xdg-desktop-portal` and the wlr screen-capture backend are default dependencies. `xdg-desktop-portal-gtk` is installed for generic application portals, while `xdg-desktop-portal-kde` and Plasma Workspace are not required; an already installed KDE portal remains an optional fallback if GTK is missing. Optional extras include KDE Connect, BlueZ for native Bluetooth management, and Bluedevil plus BlueZ OBEX for file sending from Files. `vela-update --build` installs `base-devel` through pacman only when a local build is required; makepkg installs the selected PKGBUILD's other build dependencies. `git`, `curl`, `sudo` and `util-linux` are runtime dependencies of the updater. On unattended local builds pacman and makepkg use `--noconfirm` (sudo must already allow authentication without interaction). The Arch advisory after a Qt upgrade remains until the [package upgrade checks](qt-private-api.md) pass. Check that the distribution's LayerShellQt matches Qt before trying a local rebuild with `vela-update --force --build`.

The Fedora and Ubuntu development lists include private Qt headers for the RHI glyph test. Production builds with `VELA_BUILD_TOOLS=OFF` use public Qt headers only. Keep the development lists synchronized with CI.

Install the `libudev` development files for automatic matching of built-in touchscreens and pens to laptop panels. CMake warns if they are missing. That build treats all physical digitizers as external devices and uses the [single-output or configured mapping](touch.md#52-which-output-a-device-belongs-to).

For manual source installations, build dependencies alone are insufficient:
install the [portal frontend](desktop-portals.md) and the GTK and wlr
backends separately. Vela builds its own FileChooser and Settings backend.
See the
[manual installation notes](installation.md#other-distributions).

<details>
<summary><b>Arch / CachyOS / EndeavourOS</b></summary>

```sh
sudo pacman -S --needed base-devel git cmake ninja pkgconf wlroots0.20 wayland wayland-protocols \
    libxkbcommon pixman libinput qt6-base qt6-declarative qt6-svg qt6-wayland qt6-tools qt6-multimedia layer-shell-qt \
    vulkan-headers vulkan-icd-loader shaderc mesa libdrm freetype2 harfbuzz fontconfig cairo \
    pam polkit librsvg zlib gtest python python-numpy python-pillow hicolor-icon-theme shared-mime-info xorg-xwayland \
    pipewire wireplumber systemd-libs xdg-utils
```
</details>

<details>
<summary><b>Fedora</b></summary>

```sh
sudo dnf install git cmake ninja-build gcc gcc-c++ pkgconf-pkg-config bsdtar \
    wlroots-devel wayland-devel wayland-protocols-devel libxkbcommon-devel \
    pixman-devel libinput-devel libdrm-devel mesa-libgbm-devel \
    qt6-qtbase-devel qt6-qtbase-private-devel qt6-qtdeclarative-devel \
    qt6-qttools-devel qt6-qtsvg-devel qt6-qtwayland-devel layer-shell-qt-devel \
    vulkan-headers vulkan-loader-devel glslc freetype-devel harfbuzz-devel \
    fontconfig-devel pam-devel polkit-devel librsvg2-devel cairo-devel \
    zlib-devel gtest-devel python3 python3-numpy python3-pillow shared-mime-info \
    pipewire-devel wireplumber-devel pipewire pipewire-utils wireplumber systemd-devel xdg-utils
```
</details>

<details>
<summary><b>Ubuntu 26.10 (native DEB updater and CI validation)</b></summary>

Use Ubuntu 26.10 (Stonking Stingray) with the `universe` repository enabled.
The CI uses the official `ubuntu:26.10` container and compiles the compositor,
shell, lock screen, Settings, Files, polkit agent, reporter, and development
tools. It also builds an experimental .deb and checks installation and removal in a
clean Ubuntu 26.10 container. It does not validate a graphical login session or
GPU/DRM functionality.

```sh
sudo apt update
sudo apt install --no-install-recommends \
    ca-certificates git build-essential cmake ninja-build pkgconf xdg-utils \
    libwlroots-0.20-dev libwayland-dev wayland-protocols libxkbcommon-dev libxkbregistry-dev \
    libpixman-1-dev libinput-dev libgbm-dev libdrm-dev \
    libvulkan-dev glslc libfreetype-dev libharfbuzz-dev libfontconfig-dev \
    libcairo2-dev librsvg2-dev libpam0g-dev libpolkit-agent-1-dev \
    libpolkit-gobject-1-dev zlib1g-dev libgtest-dev libsystemd-dev \
    qt6-base-dev qt6-base-private-dev qt6-declarative-dev \
    qt6-svg-dev qt6-wayland-dev qt6-tools-dev qt6-tools-dev-tools \
    qt6-l10n-tools qt6-multimedia-dev liblayershellqtinterface-dev \
    libpipewire-0.3-dev libwireplumber-0.5-dev \
    dpkg-dev file python3 python3-numpy python3-pil dbus
cmake -S . -B build -G Ninja \
    -DCMAKE_BUILD_TYPE=RelWithDebInfo \
    -DVELA_BUILD_COMPOSITOR=ON -DVELA_BUILD_SHELL=ON \
    -DVELA_BUILD_POLKIT=ON -DVELA_BUILD_REPORT=ON -DVELA_BUILD_TOOLS=ON
cmake --build build --parallel 2
ctest --test-dir build -N -LE 'gpu|distro-packaging'
ctest --test-dir build --output-on-failure -LE 'gpu|distro-packaging'
```

Ubuntu 26.10 also has a [native DEB updater](installation.md#ubuntu-2610).
Build success alone does not prove Ubuntu graphical session functionality:
validate Wayland, portals, audio, polkit and GPU-specific behavior on real hardware.

</details>

<details>
<summary><b>openSUSE Tumbleweed (experimental; not currently validated by CI)</b></summary>

```sh
sudo zypper install cmake ninja gcc-c++ wlroots-devel wayland-protocols-devel \
    libxkbcommon-devel libxkbregistry-devel pixman-devel libinput-devel qt6-declarative-devel qt6-linguist-devel \
    qt6-svg-devel qt6-waylandclient-devel layer-shell-qt6-devel \
    vulkan-headers vulkan-devel shaderc libgbm-devel libdrm-devel \
    freetype2-devel harfbuzz-devel fontconfig-devel pam-devel librsvg-devel \
    zlib-devel gtest python3
```
</details>

Optional: `qt6-multimedia` (Fedora: `qt6-qtmultimedia-devel`, Ubuntu: `qt6-multimedia-dev`) plays videos and sounds in File Explorer's quick preview (Space); without it they show as an icon.

## Build commands

The normal development build is:

```sh
cmake -B build -G Ninja
cmake --build build
```

Without an explicit build type, Vela defaults to `RelWithDebInfo`.

To build just the desktop, including the session helpers, from the same
development tree, run `cmake --build build --target vela-desktop`. A later
`cmake --build build` adds the tools and tests and reuses the desktop objects.
For a fresh build where you will never need the tests, you can also omit
test dependencies at configuration time:

```sh
cmake -B build-desktop -G Ninja -DVELA_BUILD_TOOLS=OFF
cmake --build build-desktop
```

For the CPU test suite, use `cmake --build build --target vela-cpu-tests`
with test tools enabled. Run `ctest --test-dir build -LE 'gpu|rhi|lavapipe' --output-on-failure`.
Use the default build for RHI, Lavapipe or for an unfiltered [CTest run](testing.md).
For smaller Debug builds with GCC and binutils supporting Zstandard, add
`-DCMAKE_BUILD_TYPE=Debug "-DCMAKE_C_FLAGS_DEBUG=-g -gz=zstd"
"-DCMAKE_CXX_FLAGS_DEBUG=-g -gz=zstd"` at configure time. These options
replace the Debug flags, so preserve any other flags you need.
See [CI lanes](ci-lanes.md) for measurements.

Useful CMake options:

The table lists CMake variable names, without the command-line `-D` prefix.
To set an option when configuring a build, use `-DNAME=VALUE` (for example,
`-DVELA_BUILD_SHELL=OFF`). Boolean options accept `ON` or `OFF`.

| Option | Default | Purpose |
|---|---:|---|
| `VELA_BUILD_COMPOSITOR` | `ON` | Build the Wayland compositor and session integration. |
| `VELA_BUILD_SHELL` | `ON` | Build the Qt Quick shell, Settings, Files and lock screen. |
| `VELA_BUILD_TREE_PATHS` | `ON` | Allow the Bluetooth and update daemons to use sibling binaries and the source updater when run from the build tree. Arch packages disable this and map compiler paths to `/usr/src/debug` to keep temporary directories out of executables. |
| `VELA_BUILD_UPDATER` | `ON` | Build `vela-update-daemon`. `OFF` is for distributions where only the system updates Vela, such as NixOS: the session doesn't look for the daemon and Settings says that the system manages updates. |
| `VELA_INSTALL_SYSCONFDIR` | `/etc` | Where to install the PAM service and the screen sharing configuration. Vela and the portal still read them from `/etc`: a package that installs them below its own prefix must have the system link them there. |
| `VELA_BUILD_TOOLS` | `ON` | Build development tools and enable the CTest suites. |
| `VELA_DEV_TOOLS` | `OFF` | Use ccache and LLD where available for local builds. |
| `VELA_FAST_TESTS` | `OFF` | Build the C++ test sources of Qt Test and GoogleTest with `-Og -g1` in GCC or Clang RelWithDebInfo builds. |
| `VELA_TEST_PCH` | `OFF` | Precompile the GoogleTest header for `vela-compositor-tests`. |
| `VELA_BUILD_REPORT` | `ON` | Install the standalone diagnostic reporter; requires Python 3.13 or newer. |
| `VELA_REPORT_GUI` | Same as `VELA_BUILD_SHELL` | Build the ordinary Qt Widgets reporting window, also usable in other desktops. |
| `VELA_WLROOTS` | `wlroots-0.20` | pkg-config name used for wlroots. Only wlroots 0.20 is supported. |
| `VELA_CPU_TARGET` | `x86-64-v3` | x86-64 ISA/codegen baseline; optional local override such as `native` or `znver5` for single-machine builds. `x86-64-v2` and `x86-64` build for [older CPUs](hardware.md#older-cpus), which are not supported. The installed `vela-session` checks the CPU for the level of the build before launching the compositor. |

For example:

```sh
cmake -B build -G Ninja -DVELA_BUILD_TOOLS=ON
cmake --build build
```

### Local development presets

On main (0.3.0), use a separate Ninja directory for each preset. Keep the
same directory across edits so Ninja retains both objects and job timings.

```sh
cmake --preset dev
cmake --build --preset dev-desktop
cmake --build --preset dev
ctest --test-dir build-dev -LE 'gpu|rhi|lavapipe' --output-on-failure
```

The desktop step is optional. The last build adds the tests and tools.
For a single component use, for example,
`cmake --build --preset dev --target vela-shell`. Set `--parallel N` to
limit concurrency when memory is tight.

`dev` keeps the compiler's RelWithDebInfo settings for application code.
It reduces debug information and optimization for the test sources and
their shared fixtures. `-Og` retains optimization for glibc fortification.
Use the normal build to reproduce timing, allocation or concurrency failures
and for final validation. To try Clang with fully optimized tests in its
own directory, use `cmake --preset dev-clang` and
`cmake --build --preset dev-clang`.

Both presets use available local tools independently. CMake probes LLD
with two threads per link and respects explicit linker and compiler launcher
choices. When GCC uses link-time optimization, the presets keep the
toolchain linker because LLD cannot read GCC's LTO objects. This applies to
the whole build tree if any configuration enables GCC LTO. Set
`-DVELA_DEV_TOOLS=OFF` at configure time to disable detection.
The optional GoogleTest PCH is most useful without a compiler cache.
Keep it off for include diagnostics and analysis. Packages and automated
performance comparisons use the normal configuration.

For repeated clean builds of the same revision, Qt embeds timestamps in
translation resources. To make those resources reusable, set
`export SOURCE_DATE_EPOCH="${SOURCE_DATE_EPOCH:-$(git log -1 --format=%ct)}"`
before both builds. Respect an existing release timestamp. Leave ccache's
path handling intact. Tests use source locations for fixtures and allocation
diagnostics.

### Keeping builds incremental

On main (0.3.0), link the shell model libraries from applications and their
tests. Listing the same source and QObject header in each executable repeats
both compilation and moc work. Include the library in each relevant
`vela_add_translations(... SOURCE_TARGETS ...)` list too. Keep separate builds for
different instrumentation, such as the libFuzzer targets.

For a model with a single QObject header, use `vela_add_model` and include
the corresponding `moc_name.cpp` at the end of `name.cpp`. CMake's AUTOMOC
still generates the file. The compiler then parses the Qt headers once for
the implementation and meta-object together. Keep the fixture's definitions
and Qt Test dependency on the test executable.

CMake groups up to 32 generated QML bytecode files per compilation within
each module. This saves repeated parsing of Qt headers while keeping hand-written
sources individually visible to the analysers. Changing a QML file rebuilds
its group. Configure with `-DCMAKE_UNITY_BUILD=OFF` to compare individual
compilations or diagnose a Qt generator change.

The theme token list and language picker are generated at build time.
An edit to an existing catalog or theme value leaves the corresponding
header untouched when its contents would be identical. Adding or removing
a catalog still reconfigures CMake. With Unix Makefiles, a separate
timestamp records the last successful run so a value-only edit does not
repeat the check on subsequent builds. After changing Controls, rebuild
all its consumers before running them.

The compositor lists shader includes in `cmake/VelaShaders.cmake` because
`glslc` writes unescaped spaces in dependency files. When changing a shader's
includes, update those dependencies and run
`python3 -m unittest discover -s scripts/tests -p test_shader_build.py`.

To check the scope of a change, compare `ninja -C build -d explain` before
and after it and repeat without edits. On a full Linux build with Qt 6.12,
changing the Start search interface while keeping `AppSearch::Fields`
unchanged rebuilt four C++ objects, down from 24. A FrameClock change
required 12 link or archive steps, down from 47. The next invocation
did no work in both cases.

### Testing a build over an installed package

The compositor finds its helper programs (`vela-session-env`, the polkit
agent, Bluetooth, brightness, updates, the terminal) in the libexec directory
it was configured with. The default, `/usr/local/libexec`, is not where the
packages put them, so a `vela-compositor` built with the defaults and copied
or installed over a package's `/usr` can miss them all. Without
`vela-session-env`, the services that systemd and D-Bus start, such as the
portals or a password manager, get no display. Configure such a build with
the package's layout:

| Installed package | Configure with |
|---|---|
| Arch | `-DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBEXECDIR=lib/vela` |
| Fedora, Ubuntu | `-DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBEXECDIR=libexec/vela` |

The compositor doesn't fall back to the package's helpers: they may come from
another version than the compositor. A missing helper is logged as an error in
the session log, `~/.local/state/vela/vela.log` by default
(`$XDG_STATE_HOME/vela/vela.log` when that is set). The error names the
compositor's own directory and the libexec directory it was configured with;
the build directory, searched only when running from the build tree, isn't
listed.

### Desktop IDs for the host portal

Since 0.3, the shell and the [polkit prompt](polkit-agent.md#6-vela-polkit-prompt)
each install a `NoDisplay=true` entry in `share/applications`. Keep its basename
in sync with Qt's `desktopFileName`. The session entry in `wayland-sessions`
cannot supply this information. A missing ID can also show up when the portal
starts after the shell, as Qt can then try to register an empty string.
The entries run the matching executable with `--help` so explicit activation
exits before creating a GUI.

To check a staged install, start the portal on a private session bus with
the staged applications in its XDG data directories. With
`QT_LOGGING_RULES=qt.qpa.services=true`, check that Qt registers `vela-shell`
and `vela-polkit-prompt`. Repeat with the portal starting after the shell.
On Qt 6.12.1, D-Bus activation can trigger two registration calls from the
same connection. A successful first call followed by `Connection already
associated with an application ID` is a duplicate, distinct from `App info
not found`.

## Run Vela nested

The fastest way to work on Vela without ending the current Wayland session is:

```sh
sh scripts/run-nested.sh
```

Vela opens as a window that behaves like a virtual monitor. If `build/shell/vela-shell` exists, the script starts it together with the compositor.

Both manual launchers (`run-nested.sh` and `run-headless.sh`) use a fresh temporary
`HOME` and `XDG_CONFIG_HOME`, `XDG_DATA_HOME`, `XDG_CACHE_HOME`, and
`XDG_STATE_HOME`. These are deleted after the compositor and its detached child processes exit,
including on SIGTERM. A Linux subreaper supervises all session descendants;
unresponsive processes are SIGKILLed after a bounded grace period. The manual
launchers require Python 3.13+ and Linux kernel 5.3+ with procfs and pidfd
support for identity-safe descendant signalling. This keeps test wallpaper/cache writes away from
your real Vela state.
The test starts with default settings. To **copy** your existing Vela configuration
(`vela/` and `Vela/` only) into the temporary home, without editing the originals.
Symlinks inside the same Vela configuration tree are copied as private files;
symlinks escaping that tree or forming cycles are skipped with a warning:

```sh
VELA_TEST_COPY_CONFIG=1 sh scripts/run-nested.sh
```

These launchers are **not a security sandbox**: the host `XDG_RUNTIME_DIR`
and D-Bus addresses remain available, and nested mode retains the host Wayland
display connection. Do not use the manual launchers to test destructive system
operations. Promo recording has its own private-bus environment.

Files and Settings are launched from the same build tree when available, even if an
older Vela package is installed in `/usr/bin`. This includes opening them from
the Start menu, desktop shortcuts, and shell actions. The installed executables
are used only when no matching build-tree executable exists.

The host compositor normally owns the Super key, so Vela exposes Alt-based alternatives while nested. The full mapping is in [shortcuts.md](shortcuts.md).

A different build directory can be supplied as the first argument:

```sh
sh scripts/run-nested.sh build-debug
```

## Run Vela headless

For automated testing and compositor work that does not need a visible window:

```sh
sh scripts/run-headless.sh
```

This starts wlroots' headless backend, disables physical libinput devices, enables Vela's debug input protocol, and creates a virtual output. The log prints the `WAYLAND_DISPLAY` selected for the session.

A typical inspection workflow is:

```sh
sh scripts/run-headless.sh &
export WAYLAND_DISPLAY=wayland-1

build/tools/vela-input key super+Left
build/tools/vela-windows list
build/tools/vela-screen-dump screen.png
```

The exact display name may differ; use the one printed by the compositor.

## Development tools

The screen capture CLI, `vela-screen-dump`, can also be built without the compositor,
Qt shell, GPU test clients, or polkit agent:

```sh
cmake -S . -B build-capture -DVELA_BUILD_CAPTURE_TOOLS=ON \
    -DVELA_BUILD_TOOLS=OFF -DVELA_BUILD_COMPOSITOR=OFF \
    -DVELA_BUILD_SHELL=OFF -DVELA_BUILD_POLKIT=OFF -DVELA_BUILD_REPORT=OFF
cmake --build build-capture --target vela-screen-dump
```

### Capture memory and permission boundaries

The C core freezes width and height at SHM allocation. Late size changes
invalidate the pending frame rather than rewriting its mapping metadata.
Both C and Qt consumers check dimensions, stride and allocation length before
reading pixels. Captures are one-shot; callers must end or cancel jobs before
destroying the Wayland connection, and dispatch that connection on one thread.
`vela-screen-record` is the exception: it keeps its own session, with two
buffers, for as long as it records. It selects outputs by their stable
`wl_output.name` (`VELA_SCREEN_RECORD_OUTPUT=HEADLESS-1`) or a legacy numeric
registry index, bounds repeated capture errors, and refuses to overwrite
existing recording files. The output directory must already exist and the
`frames.raw` and `frames.txt` files must not.

Both the legacy `wlr-screencopy` protocol and the new
`ext-image-copy-capture` protocol expose the **composited output**. On
lock, Vela disables normal desktop scene layers and renders the lock surface;
either protocol must show that lock surface, not an underlying window.
Direct Wayland clients in the same unlocked session can request screenshots
without a portal prompt; this change does not introduce per-app authorization.

Foreign-toplevel window capture is different: it draws a window in isolation,
including one hidden behind other windows. Vela now rejects these requests
while locked and revokes pre-existing capture sources as the lock engages.
Check both newly requested and already-active sources on real hardware.
The current frontends support only normal-transform output frames.

The shared `vela-capture` static library requires Wayland client headers,
wayland-protocols (build time), and the Wayland scanner. The CLI additionally
needs zlib for PNG output. These dependencies do not make Qt, wlroots or Vulkan
requirements for this standalone target. `VELA_BUILD_GPU_TEST_TOOLS=OFF` disables
the special Vulkan test client in full development builds; functional GPU tests
that require that client must not be run in that configuration.

The tools under `build/tools/` are small clients intended for development and functional tests.

| Tool | Purpose |
|---|---|
| `vela-input` | Inject keys, clicks, drags and typed text when `VELA_DEBUG_INPUT=1`; `vela-input -` reads tab-separated action lines from stdin on one virtual keyboard. |
| `vela-windows` | Inspect windows and compositor-visible state. |
| `vela-screen-dump` | Capture an output or region to PNG. |
| `vela-screen-record` | Record an output or region frame by frame, each with its presentation time, until SIGINT (`frames.raw` and `frames.txt` in a directory; `VELA_SCREEN_RECORD_DOWNSCALE=2` for full outputs at high refresh rates). |
| `vela-share` | Capture like the apps that share the screen, for [screen sharing](screen-sharing.md): `ext-output [N]` and `ext-window ID` hold an ext-image-copy-capture session frame after frame (like the portal), `screencopy [N]` asks for wlr-screencopy frames one after the other (like wf-recorder), `screencopy-once` takes one frame of every output (like grim). Runs until stdin closes, or SIGTERM after `--forever`; the lines `window` and `close` on stdin open and close a window of its own (app id `org.vela.Share`). |
| `vela-pattern` | Produce deterministic visual test content (`--decorated` asks for Vela's title bar, `--popup X,Y` opens a 200×150 magenta menu anchored at that point of the window; `--transient-sizes FIFO` resizes its dialog by itself). |
| `vela-panel` | Fake shell pieces on wlr-layer-shell: `wallpaper`, `taskbar [--blur]` with a reserved area and background blur, and `menu [--no-keyboard \| --modal \| --overlay] [--wait] [--sink]`, a panel like Start, a tooltip, a password prompt or a question over it. |
| `vela-x11` | An X11 app (through Xwayland) for the X11 tests: an orange 300×200 window with class `vela.x11` that draws only on Expose, like most apps; `--menu X,Y` adds an override-redirect menu; `--wine-backdrop` adds Wine's black fullscreen backdrop (override-redirect, then managed with fullscreen, skip-taskbar and below). |
| `vela-notifier` | An app that sends a notification for each line on stdin and raises its window when it is clicked, with the activation token it got, like Chromium and libnotify's apps; `QT_QPA_PLATFORM` chooses Wayland or X11. It prints what it hears on the bus. |
| `vela-x11-present` | An X11 window that shows its frames with Present, like games: an orange pixmap until Xwayland flips it, then, after a line on stdin, a green one with an empty update region. |
| `vela-randr` | Configure outputs like Settings > Display (wlr-output-management): list them, or `--output NAME` with `--on`/`--off`, `--scale`, `--pos X,Y`, `--mode WxH`. |
| `vela-testlock` | Test the lock path without requiring a password; it unlocks itself. |
| `vela-slowgpu` | An app whose GPU finishes each frame late (Vulkan compute job, explicit or `--implicit` sync), to check that the screen never waits for it. |
| `vela-layer-remap` | A layer surface hidden and shown again as Qt does (role destroyed, NULL buffer, new role on the same `wl_surface`) while `--frames N` of its frames are still held by their linux-drm-syncobj acquire point; `--raise` creates the new role in the bottom layer, moves it to the overlay in its initial commit and holds an empty commit behind it, under an opaque surface of its own in the top layer; `--keyboard` asks for the keyboard in that initial commit (the seat needs a keyboard) and checks that the new role gets it; fails on any protocol error, or if the compositor doesn't answer, the new role is not configured or its frame is not visible within 3 s (issue #361). |

The compositor also exposes a command socket at:

```text
$XDG_RUNTIME_DIR/vela-$WAYLAND_DISPLAY.sock
```

It accepts one command per line. Headless tests use commands such as:

```text
state
watch capture
test-shell <pid>
test-output add 2560x1440
test-output remove HEADLESS-2
test-power off
test-power on
reload-config
caffeine on [minutes]
caffeine off
caffeine toggle
caffeine status
```

`state` returns the compositor's visible state as JSON and is the primary assertion surface used by the functional test harness. `watch capture` keeps the connection open and sends who captures the screen after every change, and `test-shell <pid>` names the real shell a test started itself (headless only); see [screen sharing](screen-sharing.md) §4.

The socket accepts only processes of the same user outside a sandbox. `test-output`, `test-power`, `test-shell`, `test-title-line-box`, [`test-touch` and `test-pen`](touch.md#10-tests) require the headless backend with `VELA_TEST_COMMANDS=1`, which the functional harness sets. See the [security model](security-model.md#command-socket).

### Release promo recordings

`scripts/record-promo.py` produces authentic release footage from a **single
built Vela** with the real Vulkan compositor, Qt shell and Vela applications.
It shares `scripts/recording_core.py` with the unchanged before/after CLI.

```sh
cmake --build build --target vela-compositor vela-shell vela-screen-record vela-input vela-settings vela-files
python3 scripts/record-promo.py --list
python3 scripts/record-promo.py --list-profiles
python3 scripts/record-promo.py --profile beta-trailer --out ~/videos/vela-beta
python3 scripts/record-promo.py --profile window-management --no-reel --out ~/videos/windows
python3 scripts/record-promo.py files snap-assist --resolution 2560x1440 --fps 30 --out ~/videos/highres
python3 scripts/record-promo.py --resume --out ~/videos/vela-beta
python3 scripts/verify-promo.py --out ~/videos/vela-beta desktop start-menu snap-assist
```

The `beta-trailer` profile records Desktop, Start search and real Files launch, Snap Assist, Task
View, Vela Files, virtual desktop switching, Quick Settings (including the
private PipeWire sound page) and Colors. The promo cursor is animated through
real compositor input events with smooth, time-bounded trajectories, rather
than drawn or interpolated into the final video. All of a scene's input goes
through one `vela-input -` session: a new virtual keyboard per action brings
its keymap to the seat, and Start or Snap Assist lose the keyboard and close.
An additional `alt-tab` scene records the actual app switcher, and
`window-motion` includes maximize, restore and minimize animations.
`ui-overview` and `window-management` provide focused selections, or pass
scene names explicitly. `window-motion` and `settings` remain available.
Scenes are isolated from one another and run on a headless Vela output. By
default the output is 1920×1080@60, exported at 60 fps. Optional
`--resolution WIDTHxHEIGHT`, `--scale FLOAT` and `--fps 30|60` configure
the capture; `--speed` sets playback speed and `--hold-scale` sets how
long scripted editorial holds last. State predicates and action checkpoints
are separate from these holds.

Each scene produces an MP4, WebM, PNG poster and JSON manifest. Manifests
include capture settings, SHA-256 fingerprints of the **executed binary
files** and of the recording scripts (neither asserts a verified source Git
commit), SHA-256 and sizes of each export, actual presentation/frame counts,
and a timeline of actions and ready-state checkpoints. A hard-cut
`vela-promo.mp4` and its separate `vela-promo-manifest.json` are assembled
when multiple scenes are selected. The reel manifest binds the exact ordered
scene names and MP4 hashes: `--resume` rebuilds a missing, corrupted or stale
reel even when every single-scene output can be reused. Use `--no-reel` to
keep only separate clips. `--resume` reuses complete, hash-verified scene
sets only when the binaries, recording recipe and capture settings match.
Editing either recording script invalidates the previous takes by design.
Incomplete/legacy output sets or different settings require a clean
destination or explicit `--force` without `--resume`.

The promo recorder enables the **real compositor-rendered cursor** by default
with `VELA_SCREEN_RECORD_CURSOR=1`; disable it with `--no-cursor`.
The before/after comparison recorder remains cursor-free to keep its
frame-alignment comparisons unchanged. The capture path uses true presentation
timestamps rather than generated in-between frames. Promo clips sample them
halfway between the output's vblanks: sampled on the vblanks, a frame
presented a millisecond late would show one tick late and repeat, a stutter
the screen never had. Manifests record the vblanks the compositor presented
late during the capture (`frames_missed`) and the moments a frame is shown
twice between two new ones (`repeated_frames`).

The shell, private D-Bus daemon, Settings and Files run under a synthetic
demo identity (`Alex`), private HOME/XDG paths and private PipeWire sinks and
Music stream. Start sees fixed made-up applications, while Vela Files opens a
temporary public demo directory with synthetic documents and SVG artwork.
The private D-Bus and PipeWire intentionally cannot use the host's
Bluetooth/network/audio devices, so those Quick Settings tiles may show
unavailable services. These measures **do not provide a complete network or
filesystem sandbox**. Review footage for privacy and framing before
publication. Device/configuration details on arbitrary Settings pages may
still be sensitive. User and mount namespaces are probed before capture.

`--keep` retains the very large raw source captures. Every export is written
inside a private staging directory and installed by rename, never by writing
through a destination symlink; `--force` replaces previous exports. Note
that individual exports are installed sequentially, not as a single atomic
transaction. A missing manifest after interruption is therefore considered
incomplete and not eligible for `--resume`.

This remains a footage recorder, not a video editor: voiceover, soundtrack,
titles and transitions are separate. Expect about 500 MB/s of temporary raw
frames at 1080p60, significantly more at higher resolutions. Validate all
new scenes on real AMD/NVIDIA GPU hardware, especially Snap Assist pointer
placement, cursor composition and fractional scale. Both manual GPU workflows
have an opt-in `record_promo_smoke` input: it records Desktop, Start and Snap
Assist at 1280×720 with scales 1.0 and 1.25, then runs
`scripts/verify-promo.py` to check checksums, frames, dimensions, encoded
frame rate, action checkpoints and consecutive nearly-black frames, and
reports late vblanks and frames shown twice mid-motion for the reviewer (the
first frame after a still moment can be late once, and typing repeats frames
at its own pace, so neither fails the check). The smoke
test requires `ffprobe` and `ffmpeg` on the runner. It is not run for normal
pushes, and does not replace a human review of the release footage.

Run the offline recorder regression tests with:

```sh
python3 -m unittest discover -s scripts/tests -p 'test_record*.py' -v
```

### Documentation screenshots

`scripts/docs-screenshots.py` makes the pictures of the README and
[features.md](features.md) in `docs/screenshots/` again, from the real
compositor, shell, Files and Settings:

```sh
cmake --build build
scripts/docs-screenshots.py --list
scripts/docs-screenshots.py              # all of them
scripts/docs-screenshots.py snap panels  # some
```

Each shot runs its own headless session with the same neutral data as the
recordings (the user Alex, made-up apps and sound devices, a private D-Bus,
English text), a home with made-up folders and pictures drawn by the script,
and a fixed date and time: `VELA_STILL` for the shell's clock and libfaketime
for the rest (the lock screen, notification times). A small D-Bus service on
the private bus stands in for NetworkManager, power-profiles-daemon and
Vela's Bluetooth service, so Quick Settings shows its Wi-Fi, Bluetooth and
power tiles; it needs dbus-python. The desktop menu also lists the KDE
service menus installed on the machine that runs the script, and Settings'
Home page shows its name: no shot opens that page.
`expressive-clock.webp` is a montage of two lock screens and is not made
here.

### Before/after videos

`scripts/record-before-after.py` records the same scene on two builds and puts
the takes side by side, for the journal on velade.org:

```sh
cmake --build build --target vela-screen-record
scripts/record-before-after.py --before f72a182^ --after main --pick 3fb2a40 --out ~/videos
scripts/record-before-after.py --list
```

It builds each ref in a worktree under `~/.cache/vela-before-after`, runs each
scene headless with the real shell, as the functional tests do, and records it
with this checkout's `vela-screen-record`. The takes are lined up on their
first new image after the scene starts and encoded by FFmpeg as WebM, MP4 and
a PNG poster. Each scene also writes a `SCENE-manifest.json` alongside the
videos, recording exact source commits, requested picks, output name and size,
capture/presentation counts and pixel format. Cached worktrees are verified
against their original commit and picked diff before reuse; an interrupted
cherry-pick is discarded and rebuilt. `maximize` runs without late latching (`VELA_LATCH=0`): with
it, the two monitors' leads differ by about 1 ms and the old shared clock
hardly showed (see D3 in [visual-coherence.md](visual-coherence.md)). Scenes
about frame pacing (`maximize`) also give a strip of consecutive refreshes,
before above and after below (`maximize-frames.png`), and say how many repeat
the previous image. It needs
a GPU, `dbus-daemon`, `ffmpeg`, PipeWire (with `pw-cat` and `pw-dump`) with
WirePlumber and unprivileged user namespaces, which it checks before building.
Both the session and system D-Bus addresses point to the
take's private bus; NetworkManager, BlueZ and other host services are not
available to the shell, so real network names and device identities cannot
appear in Quick Settings (those devices will show as unavailable). The text
is in English, sound devices are made up on a private PipeWire, and the shell
and Settings see a user named Alex and made-up apps.

For each take it prints the frames captured and the frames presented. Frames
where only the pointer moved are presented but not captured, since captures
leave the pointer out; otherwise fewer captured means the video misses some.
Before #111 (`3fb2a40`), copying a 1080p output into shared memory took Vela
longer than a frame at 180 Hz, so recording a build without it slows that
build down. `--pick COMMIT` applies a commit to both builds when they don't
already have it, uncommitted, in their own worktree.

### Wine/Proton fullscreen style transitions

Wine/Proton exports its native Windows window styles through
`_WINE_HWND_STYLE`. A fullscreen Windows popup can turn into a captioned
overlapped window even when Wine does not issue an EWMH fullscreen change.
Vela observes those property notifications on managed X11 windows and
reconciles its fullscreen state after an observed `WS_POPUP →`
decorated style transition while already fullscreen. The reverse change
re-enters fullscreen **only when it undoes that specific automatic exit**:
a popup window by itself never implies fullscreen. Actual fullscreen
state changes clear that restore hint, while redundant requests which
reaffirm the existing state do not. The armed return also survives
intermediate non-popup Wine styles. Non-Wine windows, other style changes,
and unknown initial styles are left alone. Property replies are polled
asynchronously to avoid blocking the compositor's event loop.

On the 0.3 branch Vela saves how much of an X11 frame was title bar.
Wine can drop the title before entering fullscreen and request it again
before leaving. Reusing the outer frame would then take another 32 logical
units from the client on every cycle. Vela restores the client rectangle
with the current title above it. It keeps fractional sizes even on the
first exit from fullscreen, so 507 native pixels at 125% remain 507.

Proton can wait for Motif title changes before requesting a fullscreen
exit, then for a fresh `_NET_WM_STATE` notification before sending the
windowed size. After the title returns, Vela gives the explicit request
one property polling interval (5 ms) before applying the style fallback.
An earlier configure can cause Wine to adopt the old size. If the style
already changed the mode, Vela acknowledges a matching Wine fullscreen
request without replaying the transition. The X11 tests check repeated
switches both with and without a new client size request.

The X11 geometry must agree with Vela's scene: when transitioning into
fullscreen, maximizing, or restoring, Vela now places the scene node *before*
calling `vela_view_configure_size` so the X11 configure request contains the
**final position and size together**, avoiding a stale root position. The
functional X11 helper can independently query root-relative geometry to detect
a mismatch after either direction of a mode change.

This also updates the window's size and scene layer through the ordinary
`vela_view_set_fullscreen` path.

The compatibility handling is based on the
documented Windows style flags, not game names or opaque pixel inspection.
The isolated `test_x11.py` tests exercise both transitions, fullscreen
at initial map, popup windows that must stay windowed, deleted style
properties and unrelated style changes.

### A game disappears on leaving fullscreen

On the 0.3 branch Vela also handles a Wine window that disappears from
the window list altogether. A Win32 client reproduced this on 0.2.1
and on main with a 1080p monitor above a 1440p monitor at 125%. Adding
the lower monitor's X11 origin of 1350 to a saved Y of 1838 put the
window at 3188, below the root's 2790 pixels. Wine withdrew the X11
window. Moving it alone left it withdrawn.

Vela watches only a focused, visible Wine fullscreen popup during the
exit. It accepts changes during the first 250 ms after withdrawal.
It requires a move completely outside every X11 output and a transition
to a captioned window. Proton can leave the popup style unchanged until
the next map. In that case the Motif hints must have changed from no
title to a requested title.

An intermediate position on screen leaves the rest of the 250 ms
available for another move without querying the client.
Once the window is off screen, the XWM immediately requests visibility
and map state. It normally waits 12 ms for related changes before checking
the replies, but polls after 1 ms near the cutoff. Reads get up to 20 ms
past the cutoff to finish. A newer change invalidates both replies and
cannot extend the deadline. The XWM makes one attempt to center and map
the window on its previous output.

Changing focus or desktops, minimizing, or a client map cancels a
pending rescue. A desktop switch counts even if the user switches back
and a pinned window keeps focus throughout. If the map has already gone
out, a late surface can return in the background without taking focus. The
[X11 tests](../tests/functional/test_x11.py) vary the order of the
style, title and geometry changes and check the rendered pixels, keyboard
focus and repeated fullscreen switches. They also leave hidden, minimized
and partially visible windows alone.

### Wine/Proton fullscreen backdrop

Wine puts a black, screen-sized window with the game's `WM_CLASS` under a
fullscreen game. It is created override-redirect and made managed later,
then asks for `_NET_WM_STATE_FULLSCREEN`, `SKIP_TASKBAR`, `SKIP_PAGER` and,
after mapping, `BELOW`. Vela follows wlroots' `set_override_redirect`: an X11
window that changes kind is recreated as a view or as an unmanaged surface,
keeping its surface and map state (otherwise the backdrop stays an
override-redirect surface above the game). Any X11 view with
`_NET_WM_STATE_BELOW` stays at the bottom of its layer (on map, on
fullscreen changes and when the state arrives later), never takes the
keyboard and is left out of Alt+Tab; `SKIP_TASKBAR` views get no taskbar
handle. `test_x11.py` reproduces the sequence with `vela-x11 --wine-backdrop`.
Even if a mapped BELOW backdrop switches back to override-redirect, it stays
in the ordinary window layer below fullscreen rather than in the X11 popup
layer above fullscreen. Other override-redirect menus retain their normal
popup stacking. `--backdrop-id-file PATH` exposes the backdrop XID for the
mapped transition regression test.
The mapped-state regression tests also use `vela-x11 --override-redirect XID on|off`
and `vela-x11 --state XID below|skip-taskbar on|off` to exercise transitions
without first unmapping the X11 window. Switching to override-redirect does
not create a close-animation snapshot: the same surface remains visible.

### Minimized state and Wine's WM_STATE sync

Many fullscreen games minimize themselves when they lose focus. Wine then
asks for `IconicState` (`WM_CHANGE_STATE`) and waits for the window
manager's `WM_STATE` answer, ignoring `WM_TAKE_FOCUS` meanwhile: without
an answer the game never gets focus back and stays paused. Vela mirrors
every minimize and restore, whoever starts it, with
`wlr_xwayland_surface_set_minimized`, before any focus change, so the
`WM_STATE` write reaches the client before the take-focus. A request that
changes nothing (already in that state, or not mapped) is still answered
with the real state. A fullscreen window is minimized like any other, as
on other desktops. wlroots keeps its minimized flag across an unmap, so
Vela clears it on the map request of a window shown again: otherwise
MapNotify would advertise `Iconic` for a visible window. The initial
state (fullscreen, maximized) is read first, because clearing the flag
deletes `_NET_WM_STATE` while the window is withdrawn. `test_x11.py`
checks each case with `vela-x11 --iconify XID` (which fails without a
`WM_STATE` answer), `--map XID on|off`, `--initial-fullscreen XID` and
`--wm-state XID`.

## Project layout

```text
compositor/src/     compositor core, in C (see c-core.md)
  scene/            scene graph, flattening, occlusion and damage
  render/           Vulkan renderer, allocation, synchronization and shaders
  supervisor.c      Wayland socket holder and compositor crash recovery
  main.c, server.c  arguments, startup, main loop, shutdown, animations
  command.c         command socket and the JSON state it answers with
  session.c         session environment (systemd, D-Bus) and hooks
  output.c          outputs, frame scheduling, refresh rate, VRR and power
  frame_clock.c     when a frame will be shown and when to start drawing it
  output_config.c   outputs.conf: what the user chose for each monitor
  output_arrangement.c  monitors that never overlap and stay reachable after unplugging
  output_preview.c  "Keep these settings?": protected changes and their revert
  output_manager.c  wlr-output-management: monitor changes from tools
  nested.c          Vela in a window of another session (scale, shortcuts)
  view.c            windows (xdg-shell), taskbar handles, open animation;
                    xwayland.c for X11 windows
  popup.c, layer.c  menus and shell pieces (wlr-layer-shell)
  decoration.c      Vela's title bar
  snapshot.c        frozen window images for close/minimize/maximize animations
  focus.c           keyboard focus between windows and shell pieces
  activation.c      app activation tokens and background focus prevention
  interact.c        pointer on windows: move, resize, title bar, keyboard move
  bindings.c        shortcuts, window menu and window actions
  switcher.c        Alt+Tab
  snap.c            snap, Snap Assist, snap layouts and snap groups
  workspace.c       virtual desktops
  a11y.c            night light, color filters, magnifier and sticky keys
  input.c           seat, pointer, touchpad, gestures, pointer constraints
  keyboard.c        keyboards, layouts and key handling
  keymap_options.c  the XKB options each keyboard gets (docs/keyboard.md)
  lock_keys.c       Caps Lock and Num Lock shared by every keyboard
  shell.c           the supervised Qt shell and messages to it
  lock.c            session lock and idle handling
  buswatch.c        an sd-bus connection driven by the event loop
  lock_state.c      the lock state shared with the supervisor across crashes
  security_policy.c, client_policy.c  which clients may use privileged protocols
                    (docs/security-model.md)
  capture_watch.c   who is capturing the screen (docs/screen-sharing.md)
  x11_space.c, x11_root.c  X11 apps at the outputs' native pixels
  polkit.c, brightness.c, bluetooth.c, updates.c  the supervised
                    vela-polkit-agent, vela-brightness, vela-bluetooth and
                    vela-update-daemon children

compositor/tests/   compositor unit tests
shell/              Qt Quick shell: taskbar, launcher, panels and desktop
explorer/           vela-files
settings/           vela-settings
lock/               vela-lock
polkit/             vela-polkit-agent and vela-polkit-prompt (docs/polkit-agent.md)
common/             Vela.Controls: theme, controls and blur shared by the Qt Quick apps;
                    audio/: vela-audio, the shell's and Settings' audio backend (docs/audio.md);
                    alloc/: allocation helpers (docs/memory-allocation-policy.md);
                    color/: wallpaper colors and tonal palettes;
                    shortcuts/: Vela's shortcut table, custom shortcuts and
                    Super+number, shared by the compositor and Settings
themes/             built-in theme files and their surface styles (docs/theme-system.md)
bluetooth/          vela-bluetooth, its pairing agent and client library (docs/bluetooth.md)
brightness/         vela-brightness: DDC/CI and backlights (docs/brightness.md)
capture/            the screen capture engine shared by tools and recorders
updates/            vela-update-daemon (docs/updates.md)
portals/            desktop portal backend and private file chooser protocol
session/            login entry, systemd target and portal integration
packaging/          cross-distro vela-update and shared updater tests
packaging/arch/     Arch Linux PKGBUILD
packaging/fedora/   Fedora RPM spec and RPM-specific tests
packaging/ubuntu/   Ubuntu build dependencies (the DEB is built by CPack)
report/             vela-report: shared Python core/CLI and standalone Qt Widgets GUI
tools/              development and test clients
tests/functional/   headless functional scenarios
tests/audio/        private PipeWire and WirePlumber for the audio tests (docs/audio.md)
fuzz/               libFuzzer targets and their corpora (docs/testing.md)
protocols/          Vela's own and wlroots Wayland protocol XML files
scripts/            nested/headless launchers, sharpness and measurements
docs/               design and developer documentation
```

## Translations

Write source strings in English using `qsTr()` in QML and
`QCoreApplication::translate()` or `QT_TRANSLATE_NOOP` in C++. Each Weblate
component tracks Qt Linguist catalogs on `main`.

| Component | File mask |
|---|---|
| Shell | `shell/i18n/vela-shell_*.ts` |
| Files | `explorer/i18n/vela-files_*.ts` |
| Settings | `settings/i18n/vela-settings_*.ts` |
| Lock screen | `lock/i18n/vela-lock_*.ts` |
| Authorization prompt | `polkit/i18n/vela-polkit-prompt_*.ts` |

Use a language code such as `fr`, `es_ES`, `zh_Hant` or `es_419` in place
of `*`. Keep the same suffix across components. Vela reserves `pt` for
Brazilian Portuguese and `en` for English. Exclude `vela-files_en.ts`
from translation in Weblate. It holds English plurals only.

CMake discovers each app's files at configure time and checks for additions
and removals on incremental builds. All catalogs receive source updates,
including empty ones. Settings offers a language once at least one enabled
app has a finished, nonempty translation. Editing the first or last such
entry updates the list on the next build. The build excludes unfinished
drafts from the embedded translations. Missing messages fall back to
English. Files keeps its English plural forms available underneath the
selected catalog, including when only part of that catalog is translated.

The system option follows Qt's preferred UI languages. For Spanish in
Spain, Vela tries `es_ES`, then Weblate's European Spanish (`es_150`),
then generic `es`. Other Spanish regions do not use this European fallback.
On Qt 6.7 and 6.8, Vela adds missing script and language fallbacks after
the explicit preferences. Qt 6.9 and newer supply them directly.
Keyboard layout names also try regional and generic gettext catalogs
when the script matches. Brazilian Portuguese uses `pt_BR` only.

After changing strings, update the catalogs and review the new entries:

```sh
cmake --build build --target update_translations
linguist settings/i18n/vela-settings_it.ts
```

[Refresh Qt translation catalogs](../.github/workflows/update-translations.yml)
also runs on relevant pushes to `main` and on manual dispatch from `main`.
It opens a draft PR or updates the existing PR from `automation/qt-catalogs` when the catalog
files change. Reserve that branch for generated changes. The workflow
uses `GITHUB_TOKEN` and needs **Allow GitHub Actions to create and approve
pull requests** in the repository's Actions settings. Review removals
before merging. After merge, the GitHub App webhook updates Weblate.
Weblate submits translated strings through its own separate PR.

The language is chosen in Settings → Time & language (`language=` in `vela.conf`, see [configuration.md](configuration.md)). Every app watches that file and retranslates itself without restarting (`common/src/language.h`). Dates, months and weekdays follow the chosen language; number formats follow the system's region.

Two habits keep translation working:

- never compare a label to find a menu entry or a state: compare an identifier, or compare against the same `qsTr()` string;
- when one English string needs two different Italian translations in the same file (Italian genders: "consigliato" for a scale, "consigliata" for a resolution), give each a disambiguation (`qsTr(" (recommended)", "scale")`).

### Dates

`common/src/dates.h` is the only place that decides how Vela writes a date.
The shell, the lock screen, Settings and Files take their patterns from it:
`Dates` in QML (`Vela.Controls`), `vela::dates::Dates` in C++. Do not write a
date pattern anywhere else or ask `QLocale` for one.

The reference is the interface language with the system's region, the same
`QLocale` that names days and months. `LC_TIME` is not consulted: a second
reference would give one order to the numbers and another to the words.
Whoever wants another order chooses it in Settings > Date & time
(`clock/date`). It applies to every numeric date. Dates in words follow it in
English, which is written in both orders, and keep the language's grammar
elsewhere. Where Qt has no English for the region, Vela uses international
English (`en_001`), day first, instead of falling back to American.

## Architecture boundaries

Vela deliberately uses wlroots for low-level Wayland, DRM/KMS, libinput and backend plumbing while keeping the parts that define the desktop's rendering behavior in Vela itself.

The compositor owns its scene graph, Vulkan renderer, frame clock, damage handling, direct-scanout policy, window-management policy and compositor-side decoration path. The shell is a separate Qt Quick process, so a shell crash does not take client windows down with it.

The renderer design is documented in detail in [renderer.md](renderer.md).

### Talking to the compositor and to services

Use these instead of another socket or watcher by hand. Each header says how
to call it.

| For | Use |
|---|---|
| a lasting connection to the compositor's [command socket](security-model.md#command-socket), or to another one that talks in lines | [`CompositorConnection`](../shell/src/compositorconnection.h): it connects again every second and limits what either side can pile up |
| one command to the compositor and its reply | [`compositor::ask()`](../shell/src/compositorsocket.h) |
| a D-Bus call or an object's properties, in Qt | [`vela::dbus::call()`, `get()` and `getAll()`](../common/dbuscall.h): they never block and always answer |
| an sd-bus connection inside the compositor | [`vela_bus_watch`](../compositor/src/buswatch.h): a few messages per turn of the event loop, no polling |
| work the computer shouldn't suspend by itself during | [`KeepAwake`](../common/src/keepawake.h) in Qt, `systemd-inhibit --what=idle` in scripts |

They carry bytes and timing, not meaning: what a lost connection or a refused
property implies stays with each caller, and so do timeouts on a reply.

## Controls

For a standalone build, start with the [toolkit guide](ui-toolkit.md#building-a-vela-application).
The [gallery](ui-toolkit.md#build-a-developer-gallery) provides interactive
examples and can [print resolved role values](ui-toolkit.md#tokens-and-theme-resolution)
without opening a window. The [journal](ui-toolkit.md#the-reference-application)
uses two windows and a deterministic list model. Both are uninstalled
development targets.

Vela's Qt Quick interfaces share one module, `Vela.Controls` (`common/controls`): `Theme` (colors, radii, shadows, durations) and the pieces more than one program uses. Their behavior is Qt's (Qt Quick Templates: input, keyboard, focus, accessibility); their look and their timing are Vela's ([visual coherence](visual-coherence.md#68-controls-qt-behaves-vela-looks-d12)).

| Piece | What it is |
|---|---|
| `AppWindow`, `PageLayout`, `PageMessage` | A window with local input routing and effect readiness, page slots and a loading, empty or retry state |
| `RoleText`, `ReplyField` | Text with a semantic size and weight, and a fresh editor for each service question |
| `NavigationPane`, `NavigationRow`, `LocationHistory`, `Breadcrumbs` | Keyed focus, keyboard navigation, back and forward history and a trail that fits the available width |
| `Command`, `CommandLayout`, `CommandStrip`, `ToolButton` | One action with a stable key, toolbar placement and overflow |
| `OverlayScope`, `MenuStack`, `Dialog` | Ordered input ownership, hierarchical menus and modal focus return |
| `PreferenceSwitch` | Shared activation for an entire row or a compact quick setting |
| `Fill` | A background whose color, chosen by the control from its state, fades in `Theme.fast` |
| `Icon`, `Chevron`, `FocusRing`, `Eased`, `ColorFade` | What controls are made of: a theme icon at its size, the ">" and "v" arrows, the keyboard focus ring, a number and a color animated on Vela's curve |
| `Spatial` | A position, a size or a corner animated on Material's spatial curve of a `speed` (`fast`, `default`) under `motion-variant=expressive`, and like `Eased` in `rest` otherwise ([§6.4](visual-coherence.md#64-one-duration-scale-written-twice-and-checked-d10)); never for colors, opacity or exits |
| `TonalSurface` | A container on Material's surface roles: `level` from `lowest` to `highest`, `highEmphasis`, an optional outline |
| `Button`, `Switch`, `Slider` | Templates' controls on `Fill`; `usable` is an alias of `enabled`; a subtle `Button` that is `checked` (what it opens is open) rests on the hover color |
| `ListItem` | A row of a list on `Fill`: subtle (resting on the hover color when `checked`, the current one), or the control's colors when `highlighted` |
| `TextBox` | A restyled Basic `TextField` |
| `Shadow` | What floats casts it outside itself; `depth` is one of `Theme.shadow`'s, `above` and `below` cut it next to another panel |
| `PanelMotion` | A panel's entrance, exit and turning back, and its blur `area` (`visibleArea`: cut to its window) ([§6.9](visual-coherence.md#69-panels-panelmotion-shadow-dialog-d14d18)) |
| `Dialog` | A window's dialog: title, text, content, `buttons` and `chosen(value)` |
| `StartIcon` | The Start button's icon: Vela's sail in the accent's colors, or the distribution's logo or a picture (`source`, as `shell/src/starticon.h` resolves Settings → Start's choice) |
| `HoverTip` | The tooltip of an app's control, whole inside the window: under the control, or above it where there is no room ([§6.14](visual-coherence.md#614-what-shows-in-front-and-where-it-fits)) |
| `WheelScroll` | The mouse wheel over a `Flickable`, a `ListView` or a `GridView`, the same distance a notch everywhere: every scrolling view has one ([§6.13](visual-coherence.md#613-one-distance-a-notch)) |
| `NavigationShortcuts` | Back and Forward for a window: `StandardKey.Back`/`Forward` and the mouse's side buttons (`common/src/navigationbuttons.cpp`), emitting `back()` and `forward()` |

Every control and piece takes the theme's `controls-variant`: under `expressive` it draws Material 3 Expressive's shapes, sizes and state layers on `Theme`'s tonal roles (`Theme.primary`, `Theme.surfaceContainerLow` and the others, `Theme.expressive`), and a control's `styleVariant` overrides it for a preview ([configuration](configuration.md#expressive-look)). The roles come from `Style.tonal`, which `Appearance` (`common/src/appearance.cpp`) computes with `vela-color` (`common/color/`): a static C++20 library without Qt, a port of Material Color Utilities (Apache-2.0, [common/color/LICENSE](../common/color/LICENSE)) with the HCT color space, tonal palettes, the Tonal Spot scheme and the quantizer and score that find a wallpaper's color. `common/src/accentsource.h` holds the accent's one rule (the theme's, the wallpaper's, the chosen one), shared by `Appearance` and the lock screen.

A control goes into `Vela.Controls` only when two programs use it; otherwise it stays with its program, built on Templates and `Fill`: the shell's `CheckBox` and `MenuTextBox` (a `TextBox` with the right-click menu of `TextMenu`), Settings' `RadioButton` and `Flyout`. Every shell panel is a `PanelMotion` holding its `Shadow` and its panel, in a window that leaves the shadow's `reach` around it; the shell's `ShadowRoom` makes a press in that room a press outside. A state color (hover, press, checked, selected) belongs to a `Fill`, and every duration is a `Theme` token: `scripts/check-qml-motion.py` (ctest `qml-motion`) fails on what doesn't, and a line that differs on purpose says why with a `// motion:` comment. A recycled delegate (`reuseItems`) sets its `Fill`'s `animated` to false when pooled and back to true when reused. The pieces are tested with Qt Quick Test (`common/tests`, ctest `controls` and `controls-no-effects`); the programs' own controls with the same runner (`shell/tests`, `settings/tests`) and Files' views with their own (`explorer/tests`, ctest `-R '^files-views(-|$)'`). Each suite's `tests/expressive/` folder holds the expressive look's tests, run under an expressive test theme by the `*-expressive` entries ([testing](testing.md)).

## Debugging rendering

The shell, Files, Settings and the polkit prompt call
`vela::rendering::selectVulkan()` after creating the application and before
constructing a window. On scene graph initialization `requireVulkan()` checks
the actual renderer on the render thread. Look for
`vela-files: Qt Quick renders with Vulkan` in the client log. The choice is
local to the process. A desktop style, a Qt environment override or a different
default on another desktop must never silently switch Qt Quick away from
Vulkan. The Vulkan device can be a GPU or [Mesa Lavapipe](virtual-machines.md#without-3d-acceleration).
Qt Quick unit tests run in separate offscreen processes. The lock screen and
the problem reporter draw on the CPU.

`selectVulkan()` also asks for a swap interval of 0, which lets Qt choose
mailbox presentation. A covered surface or one on a dark output gets no
frame callbacks. Waiting for one in a FIFO present stopped a maximized
Files when its folder changed with the screens off. Unplugging a monitor
during the veil animation could freeze the prompt indefinitely. With
mailbox, scrolling Files on an RX 9070 XT (Mesa 26.3.3) kept 60, 144 and
240 frames per second. Frames later than one and a half periods went
from none to 1.0% at 144 Hz and 1.5% at 240 Hz.

Qt exports its optional graphics libraries to CMake consumers. Vela links
with `--as-needed` and checks direct dependencies with `readelf -d` in the
`*-qt-imports` tests. Qt can load OpenGL transitively. To identify the
renderer, check the scene graph log and run the [application tests](../tests/functional/test_apps.py)
with an alternate Qt default.

`vela::controls::Application::loadWindow()` registers the root for
[recovery on compositor restart](vulkan-device-loss.md#qt-quick-windows-across-a-restart).
For immediate hide and show cycles, see [Mesa Venus](vulkan-device-loss.md#reopening-a-window-on-mesa-venus).

`SIGUSR1` forces a full redraw for damage-tracking diagnostics. The real
compositor is named `vela-compositor`; its session supervisor is named
`vela-supervise`. When debugging a running compositor, target its **exact
PID**, not a broad `pkill` that could reach other sessions. Prefer a nested
session for potentially disruptive compositor tests.

Several environment variables are intended specifically for renderer diagnosis. The most useful ones are:

```sh
VELA_VULKAN_VALIDATION=1
VELA_DEBUG_SCANOUT=1
VELA_DEBUG_DAMAGE=1
VELA_DEBUG_SYNC=1
VELA_DEBUG_LINEAR=1
VELA_STATS=1
```

Their exact behavior is documented in [configuration.md](configuration.md).

For Vulkan work, enabling `VELA_VULKAN_VALIDATION=1` during development is strongly recommended.

## Tests

Run the complete suite with:

```sh
ctest --test-dir build --output-on-failure
```

The GPU-dependent functional and sharpness suites are part of CTest.
Hosted runners skip them for lack of a usable DRM/Vulkan device; the
[GPU CI policy](ci-quality.md#gpu-ci-policy) defines required real-hardware
testing and per-release verification.

See [testing.md](testing.md) for individual suites, GPU requirements and the headless harness.

## Contributing

Vela is still moving quickly. Before a large architectural change, opening an issue first is preferred so the direction can be discussed before substantial code is written.

Code, logs, messages and interface text are in English; code comments are still in Italian. Commits should be signed off with:

```sh
git commit -s
```

Contributions are accepted under GPL-3.0-or-later and the Developer Certificate of Origin.
