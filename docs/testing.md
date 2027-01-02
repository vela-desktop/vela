# Testing Vela

Vela's test strategy covers pure compositor logic, desktop components, full headless sessions and pixel-level rendering correctness.

The goal is not only to test individual functions, but to verify properties that are visible to the user: frame timing, exact geometry at fractional scales, window state transitions, output hotplug, lock behavior, crash recovery and copy safety.

## Run everything

After building with `VELA_BUILD_TOOLS=ON` (the default):

```sh
ctest --test-dir build --output-on-failure
```

CTest includes both CPU-only and GPU-dependent suites.
The `gpu` label groups `functional`, `sharpness` and `sharpness-cpu`; the latter
uses CPU fence synchronization while rendering still requires a GPU.
The `lavapipe` label runs a separate CPU Vulkan session when the driver is
available. The `rhi` label covers Qt Quick's Vulkan glyph shaders. Hosted CI
uses Mesa's lavapipe CPU driver. Run the GPU suites separately to verify
Vulkan presentation and integration with Vela on hardware.

```sh
ctest --test-dir build -LE 'gpu|rhi|lavapipe' --output-on-failure # Driver-independent suites
ctest --test-dir build -L '^gpu$' --output-on-failure  # Real-GPU suites
xvfb-run -a env LIBGL_ALWAYS_SOFTWARE=1 ctest --test-dir build -L '^rhi$' --output-on-failure # Qt RHI via Mesa
```

With test tools enabled, build `vela-cpu-tests` before running only the
CPU suites with `-LE 'gpu|rhi|lavapipe'`. Use the default build for RHI, Lavapipe or for
an unfiltered CTest run.

For a development tree configured with the compositor and test tools, use
`cmake --build build --target vela-gpu-tests` before running only the
`gpu` label. This builds the desktop, clients and fixtures used by the GPU
jobs. When a Python test starts a new binary or loads a module by path, add
the dependency to this target. Use the full build when collecting coverage.

## Test suites

Run `ctest --test-dir build -R '^(functional-foreign|functional-outputs|compositor\.SecurityPolicy\..*)$' --output-on-failure`
to check cross-client Wayland dialogs. Independent `vela-pattern` clients
export a parent through xdg-foreign v1 or v2 and import it through v2.
The tests cover two outputs at 100%, 125% and 150%, placement during
the opening animation, focus on remap, late imports and lost handles.
Same-client dialogs retain their output-centered placement.

| Suite | What it covers | GPU required |
|---|---|---:|
| **Lock screen** (`lock-keyboard`, `lock-services`, `lock-security`, `lock-wallpaper-blur`, `lock-drawing`) | XKB and Compose, local panel actions, async picture delivery, private UPower and sleep signals, simulated authentication outcomes, contrast and partial repaint equivalence. `settings-preferences` checks the preview and persistence. | No |
| **Lock interaction** (`functional-lock-screen`) | Real locker in a private headless session. Checks password editing, dead keys, pointer input, panel and clock, output changes, restart and media commands with a fake shell. Simulates a recovery launch on two outputs without suspending the machine. Never submit to PAM in this suite. | Yes |
| **Benchmark coordinator** (`benchmark-core`, Python 3.13+ via CTest) | Campaign validation, repetition/order policy, evidence integrity, offline reports, simulated account/profile/session lifecycle and recovery, owned launcher migration, input/presentation/capture validation, hardware identity/read-back, fault ownership, acceptance controls and calibration checkpoint/resume/export integrity. Optional static unit validation uses `systemd-analyze`; none of these tests creates real accounts or proves PAM/logind/VT correctness. See the [implementation guide](../benchmarks/README.md). | No |
| **Benchmark probe CLI** (`benchmark-probe-cli`, `benchmark-probe-flush`, optional `benchmark-input-cli`) | Invalid options, unavailable displays, a stalled-server startup deadline, a full Wayland socket and Linux uinput instrument protocol validation. | No |
| **Benchmark Plasma preflight** (`benchmark-plasma-integration`, when KWin and the native adapter are available) | A real private virtual KWin and D-Bus: missing `WAYLAND_DISPLAY`, socket PID/UID matching, rejection of foreign/ambiguous listeners, Python preflight and KScreen output query. NSS and the user-manager boundary are fixtures; physical greeter/VT/hardware qualification remains separate. | Yes |
| **Benchmark presentation probe** (`functional-benchmark-probe`) | Standard presentation feedback, frame identity, clocks, a known client CPU delay, raw F24 fixture input, output apply/read-back and captured marker decoding in an isolated headless session. The fixture input transport does not qualify kernel uinput. This does not establish real-output benchmark validity. | Yes |
| **Benchmark P3** (`benchmark-desktop-analyze`, `benchmark-desktop-workspace`, `benchmark-p3-*`, `benchmark-plasma-p3-*`) | Pixel detector parity, workspace ownership, native panel and window actions, and paired observations under load on isolated Vela and Plasma. The integration tests use virtual input and displays. Real kernel input is tested on a disposable CI runner. See the [P3 operator guide](../benchmarks/README.md#p3-native-desktop-observation). | Integration tests only |
| **Benchmark P4** (`benchmark-core`, `benchmark-vela-bench-corpus-*-cli`) | Pixel and crop audits, workload timing, process and energy accounting, modified evidence and optional client descriptors. See the [P4 operator guide](../benchmarks/README.md#measure-scaling-and-session-resources-p4). | No |
| **Benchmark P4 display fixtures** (`benchmark-p4-integration`, `benchmark-plasma-scaling-integration`, `benchmark-*corpus-integration`, `benchmark-*resource-interaction-integration`) | Five scales and five window states on isolated Vela and KWin, toolkit captures where available, and 24 capture-free maximize/restore actions. CMake registers the three Vela fixtures only when it finds `wlr-randr`. Virtual input and displays leave kernel input, physical monitor restoration and full-session resource accounting unverified. | Yes |
| **Compositor / GoogleTest** | FrameClock, vblank grid, late latching, adaptive margin, learned host latency, animation curves, output scale selection, display arrangement (overlap repair, gaps closed after unplugging, saved positions kept), pixel geometry, night light, color filters, sunrise/sunset, `vela.conf` parsing and `outputs.conf` persistence. | No |
| **App activation** (`compositor.activation`) | Real Wayland clients and wlroots token/serial validation: background tokens with missing seat or source, stale background input and invalid serials cannot raise windows; valid foreground grants survive focus changes and source destruction, remain single-use, and cannot be issued or used while locked. Legacy X11 requests preserve the focused app or panel, minimized state and workspace; foreground dialogs still work. A click on a panel without the keyboard gives a valid token, one on an ordinary window, a stale serial or the pointer merely over the panel don't; an X11 grant works once, for its process, until it ends. Final focus effects are stubbed. `shell-notification-activation` checks on a private bus that a clicked notification's app hears the token, the action and the closing in this order, and that no other app hears the token; also that the app still hears of the click when the compositor is silent or missing, or the sender has left. `functional-shell-notification-activation` clicks popups and the notification center in the real shell and expects a Wayland and an X11 app in front, also minimized, on another desktop and behind a fullscreen app. `functional-x11` also checks repeated `_NET_ACTIVE_WINDOW` requests against both Wayland and X11 fullscreen games, including unchanged pixels and explicit restoration of the background app. | Only the functional test |
| **Files** (`files-copies`, `files-views` and `files-views-*`) | Copy/move behavior, atomic replacement across file/directory types, failed or unsupported exchanges, processes killed immediately before/after exchange, removal errors, and a simulated full disk with `RLIMIT_FSIZE`. Under Qt Quick Test, on a real `FolderModel` over 300 files: the Details and icon views' recycled delegates take their new file's state without a fade while scrolling, and the command bar's `ToolButton` (colors, `checked`, keys, focus, tooltip) ([visual coherence](visual-coherence.md#68-controls-qt-behaves-vela-looks-d12)). | No |
| **Shell** (`shell-*`) | `.desktop` `Exec=` parsing, default-app resolution, volume steps, the asynchronous network model with slow, failed or missing services, `Style` following `animation-effects` and `animation-duration` in `vela.conf`, and the Wi-Fi switch and airplane mode moving at once and turning back when a fake NetworkManager on a private bus refuses or never does it (`shell-requested-switches`). Which player the media keys go to, with fake players that play, pause or hang (`shell-media-keys`). The shell's Bluetooth is in the Bluetooth suite. | No |
| **Vela.Controls** (`controls`, `controls-no-effects`) | Qt Quick Test, offscreen, at three times Vela's durations, then with animation effects off: `Button`, `Switch` and `Slider` reach the color of each state combination, fade and turn back halfway from where they are, take the focus from Tab and not from a click, activate from Space and Enter and set their accessible role and state; a binding on `checked` or `value` survives input; the switch's knob follows a drag and slides only on its own (jumps with effects off); the slider's value is never animated and it reports when the user is done; `PanelMotion` enters, leaves, turns back when reopened without `closed()`, takes no input while leaving (mouse and keys), moves only with effects on, blurs its travel only while moving (cut to its window) and closes at once when asked; `Shadow`'s reach for each depth and its cut above and below; `ListItem`'s colors, keys and ring, `Icon`'s size and source, `Chevron`'s two shapes; `Dialog`'s buttons, Esc, Enter, one choice per opening and fade-out; `WheelScroll`'s distance a notch at any speed, its ends, strips and areas (and, in `wheelscroller`, the events Qt sends on Wayland for a wheel, a touchpad and a trackpoint) ([visual coherence](visual-coherence.md#68-controls-qt-behaves-vela-looks-d12)). The programs' own pieces have runners of their own, which add fakes of what their windows find in their context (`Vela.Bluetooth`, and the shell's `Shell` and `BluetoothPrompts`): the shell's `CheckBox`, Start's tiles, quick settings' tiles and Do not disturb (their role, name and check state read from their accessible interfaces through `AccessibleProbe`, `common/tests/accessibleprobe.h`, also when a screen reader starts later), the notification toasts and the notification center's list, quick settings' Bluetooth devices and the Bluetooth question dialog (`shell-controls`, `shell-controls-no-effects`); Settings' `RadioButton`, navigation list, theme tiles and accent swatches (their check state through `AccessibleProbe` too), brightness card and Bluetooth pieces: a device's card, a question of the agent for every kind, "Add a device" and the "still visible" line (`settings-controls`, `settings-controls-no-effects`). | No |
| **Color and the expressive look** (`color`, `lock-look`, `lock-drawing`, `controls-expressive`, `shell-controls-expressive`, `settings-controls-expressive`, `files-views-expressive`, the first three of these with a `-no-effects` twin; the single pieces `controls-expressive-controls`, `-motion`, `-color`, `shell-controls-expressive-shell`, `-controls`, `settings-controls-expressive-controls`, `files-views-expressive-controls`) | `color`: `vela-color` (`common/color/`) against values made with Material Color Utilities: ARGB to HCT and back, the Tonal Spot roles of several sources in light and dark, the quantizer and score on synthetic pictures (one color, two at 70/30, grays falling back, a picture varying in green or in blue keeping its hue), M3's 3:1 between every pair of roles for every hue in both modes. `lock-look`: the lock screen's accent and expressive look on a private configuration, a broken one included. `lock-drawing`: the lock's drawing (`lock/drawing.h`) painted offscreen and read back, clock and login, both looks, the password's dots and their selection, the message, a narrow output, 200%. The `*-expressive` entries run each suite's `tests/expressive/` folder under an expressive test theme (`VELA_TEST_THEME=expressive`, `common/tests/quicktest.h`), checking every expressive control, card, tile and panel against the live `Theme` and `Styles` values: shapes, rest, hover and pressed colors, keys, accessibility, `Spatial`'s curves and `PanelMotion`'s overshoot, the notification center's grouped corners and toasts, Settings' and Files' navigation; under the default suites those tests skip. The `*-expressive-<piece>` entries run the same folder under a theme that sets one piece alone (`VELA_TEST_THEME=controls`, `motion`, `color`, `shell`): `tst_mixed.qml` checks what that piece changes and that the rest stays the default's, and the tests that need the whole look skip. Settings' default suite also covers the accent's source (`tst_accentcard`, `tst_themeinuse`), the expressive miniature (`tst_desktoppreview`) and `appearance/accentSource` (`settings-preferences`); `shell-appearance-effects` the wallpaper's color from broken, gray, transparent or colored pictures, a broken color cache, unknown sources and a theme with `primary` but no `accent`. | No |
| **Settings** (`settings-displays`) | Native Wayland inventory and hotplug, modes, scale, rotation, dragged monitors snapping to an edge and overlapping layouts refused, confirmation-only persistence, explicit revert, compositor deadlines with the GUI thread blocked, client disconnection and SIGKILL, competing clients, failed commits and hotplug during preview. Uses real wlroots headless outputs and Vela’s output manager/preview; rendering and window rearrangement are stubbed. | No |
| **Vela Report** (`reporting`, `reporting-gui`) | Guided CLI without a display, shared Qt worker and ZIP export, explicit collection boundaries, redaction, review exclusion, process identity, resource recording, bounded commands and archive failures. | No |
| **Package updater** (`packaging-update`) | Public HTTPS defaults in both the updater and PKGBUILD, first run and cached fetches, migration of saved SSH URLs and old mirrors, local sources, branch/commit selection, exact CI artifacts, download fallback and failed fetch/build/install handling. Uses real Git repositories with simulated package tools. | No |
| **Test infrastructure** (`functional-harness`) | Unexpected compositor exits, explicit intentional failure status, failed startup cleanup, reaping clients, a private bus activating nothing by default and stopping what it was given to activate (also a service ignoring SIGTERM) without passing it the host's display, the environment the functional tests run in (only the kept variables, private directories, no system bus, the host's applications and installed Vela hidden), all five PNG filters with known pixels, and exact bounds of changed pixels. | No |
| **Scripts and documentation** (`script-tests`, `documentation`, `shared-values`, `qml-motion`) | Distribution metrics, API failures without partial writes, offline Markdown links/anchors and build dependency lists; the motion durations and curve written in both `motion.h` and `Theme.qml` agreeing ([visual coherence](visual-coherence.md#64-one-duration-scale-written-twice-and-checked-d10)); QML durations that aren't `Theme` tokens and state colors or backgrounds' opacities that don't fade, failing ([§6.11](visual-coherence.md#611-keeping-it-so)). | No |
| **Functional** (`functional`) | Opening and manipulating windows (Wayland and X11), menus (popups and X11 override-redirect menus) kept where they belong, resizing from the invisible borders (not where a game or a menu covers them), the pointer at rest following windows that open under it (X11 ones rising as they open), close above it or go fullscreen over a border (a pointer an app locked stays with it), keyboard Move/Resize, the window menu, drag-to-edge snap with Snap Assist, snap layouts and snap groups, snap, maximize/restore, minimize/Alt+Tab, virtual desktops, Vela's title bar (text, buttons, double click, the shell's Mica colors and accent, the buttons' fading hover, no seam with Settings' content), every window animation from every trigger (with the app's images in its snapshots), the shell's panels entering animated (Start, Quick Settings, Notification Center, Task View, captured at 300% duration), dialogs and panels leaving animated and menus and Task View at once, hidden panels giving their graphics back 10 s after they close (not while open or reopened) and looking the same reopened, the exit, shadow room and blur during the slide of Start, Quick Settings, Notification Center and clipboard, Quick Settings' page heights, animation durations following `animation-duration`, shell layers (reserved space, live blur, Vela's acrylic only on `vela-` surfaces and a plain blur for other clients), partial redraws identical to full redraws, output hotplug, per-output scale and position set like Settings does, accessibility quick settings (night light and its schedule, color filters, magnifier, sticky keys), Super alone opening Start, the media and volume keys (held volume keys repeat), the mouse's side buttons as Back and Forward in Vela's apps (File Explorer, also with the focus elsewhere or on an inactive window), lock/unlock, editing the password in `vela-lock` (a held Backspace, Ctrl+A and Ctrl with other keys, a layout with text on Ctrl, the display with the keyboard unplugged, a locker that crashes with two displays), screen power, compositor crash recovery, a shell that crashes (restarted, then given up) or exits cleanly (left alone), and an app whose GPU finishes 150 ms late (explicit and implicit sync) without a missed vblank, touchscreens and pens created by `test-touch` and `test-pen` ([touch](touch.md#10-tests): native `wl_touch`, the emulated pointer for Wayland and X11 apps, press and hold with its ring, two-finger tap and scroll, the title bar and borders by touch, drag and drop, rotated and fractional outputs, the device-to-output rules, the pointer's owner, the lock), and the polkit agent (below). | Yes |
| **Audio** (`audio-*`) | The private PipeWire and WirePlumber the audio tests run on ([audio](audio.md#11-tests)): fake devices, defaults, streams following the default output, recording, levels, restarts and isolation from the user's audio. On it, the `vela-audio` library: the model, changes from outside, the volume's grid and 100% cap, balance, values shown at once and the server winning, microphone actions shown only once confirmed, apps grouped by program with their volume, mute, output and input, devices appearing, PipeWire and WirePlumber restarts; a Bluetooth headset's battery from a fake `vela-bluetooth`, matched by address. The shell's sound keys on it: volume keys, the microphone key whose indicator waits for the server, the wheel on a taskbar button. | No |
| **Bluetooth** (`bluetooth.*`, `bluetooth-daemon`, `bluetooth-client`, `bluetooth-shell`) | GoogleTest: BlueZ's errors in plain words, an Add's steps, rfkill switches on a fake `/sys` (the adapter's own, platform ones, the event written), the sandbox checks on a fake `/proc`, Vela's executables, device types and names. Then the real `vela-bluetooth` against a fake BlueZ and a fake logind on private buses ([Bluetooth](bluetooth.md#11-tests)): the model and a `bluetoothd` restart, the adapter in use and the one remembered, every operation and each early ending, Cancel, one Add at a time, power with retries and refusals, only the adapter's own rfkill switch unblocked, hard blocks, a platform switch with no adapter, the agent and every kind of question, the session in the background or locked, search leases (each way one ends, the Discoverable filter only when nobody else searches, "still visible" and "Stop being visible", an Add suspending discovery, restarts three times a minute), `dbus-send` unable to draw Vela's questions; after each case, no operation, question or lease left open and no adapter-wide setting written. On the same daemon: the client library (`Vela.Bluetooth`), and the shell's side: questions as the dialog or a notification with its actions, Settings handing a question over, the "still visible" notification and airplane mode. | No |
| **Polkit agent / GoogleTest** (`polkit.*`) | The agent's queue, cancellations by polkit and by the user, a crashed dialog counting as "No", retries after a wrong password, sessions that fail by themselves, identity order and choice, the dialog protocol, and no block freed by Vela's code holding the password, as typed or escaped, long, short or with escaped characters in the middle (`polkit.Secret.*`, its own executable with a replaced `operator delete`; skipped under Valgrind, which replaces it in turn). | No |
| **Sharpness** (`sharpness`) | Pixel-level checks that windows reach the expected physical pixels across fractional scales and common window states. | Yes |

`ctest --test-dir build -N` lists the CTest entries of a build.
`ctest --test-dir build -N -R '^compositor\.'` lists the compositor entries,
including the individual GoogleTest cases. Each functional test module is
registered as a `functional-*` entry and can contain multiple scenarios.
Every scenario requires the expected compositor exit status, normally 0,
even if it exited before cleanup. The deliberate three-crash supervisor test
explicitly requires status 1. Unexpected crashes cannot become passing tests.

CPU tests of the harness and scripts are included in CTest even on GPU-less CI.
PNG decoding is checked with fixed encoded rows and independently specified
pixels, including Paeth tie breaking and byte wraparound.

`shell-clock-formats` loads the production taskbar and notification center with
the real shell `Config` and fixed times. It atomically replaces a private
`vela-shell.conf` and checks the displayed 12/24-hour text, seconds and restored
clock width, with and without the date. It also checks the taskbar's date in
several languages and with each `clock/date` order. The `dates` test checks the
patterns themselves, for every locale Qt knows. Notification timestamps cover midnight,
noon, afternoon and late evening, retain their delegate across format changes,
and remain without seconds when taskbar seconds are enabled. These format checks
run offscreen rather than requiring pixel equality across the tray or acrylic
background. The GPU personalization suite retains the live ticking-clock,
date-visibility and popup-to-notification-center interaction checks.

## Run a subset

Compositor unit tests:

```sh
ctest --test-dir build -R '^compositor\.' --output-on-failure
```

Files and shell tests:

```sh
ctest --test-dir build -R 'files-copies|shell-' --output-on-failure
```

### Delayed file commands in 0.3

The [transfer suite](../explorer/tests/transfers.cpp) uses disposable
paths and controlled pauses around publication and cleanup. It creates
a private home Recycle Bin on the same filesystem as the temporary
folders. Undo needs a usable bin even when the test runner sets
`TMPDIR` and `XDG_DATA_HOME` on different volumes. Set `TMPDIR` to a
directory on a different filesystem from `/dev/shm` for the cross-device
cases. Check the skipped count as well as CTest's status.
[Conflict tests](../explorer/tests/tst_conflicts.qml) exercise real menus
and delayed commands. The [rename tests](../explorer/tests/tst_rename.qml)
cover retries and replacement. The [layout tests](../explorer/tests/tst_renamelayout.qml)
check the requested child is visible after the last batch, insert one file
above it, then interleave 70 more entries while an editor has focus.
A slow scan can return the requested child before entries that sort
ahead of it. Keep showing each batch, then reveal the final row unless
the user has already chosen something else. On a same-folder refresh,
verify that Delete and F2 cannot act on the former selection while a
new location is pending or unavailable.

Check that the draft stays on the same row through a model reset in Details and
all three icon sizes. Verify one submission on Enter or a click elsewhere,
none on a refresh or Escape, and the same target after a retry.
After a [paste](../explorer/tests/tst_tabarrivals.qml), wait for the model
to report the new entry. A conflict dialog can outlive an entire refresh.
Check that a later sort or directory change cannot revive an earlier
scroll request. The [view tests](../explorer/tests/tst_views.qml) drag
the scroll bar to both ends of a long folder. After an insertion above
the viewport, compare the drag selection with the row under the pointer,
including an incomplete last row in a two-column grid.
The [desktop tests](../shell/tests/desktopclipboard.cpp) cover selection
retirement, the shortcut wizard and Undo.

- `replacedSourceWhileDeciding` changes the source while a conflict
  waits for an answer. Copy and Move must preserve both the replacement
  and the destination. Repeat with the original source still present
  and with a conflict two levels below a folder being merged. Check
  that renaming through an alias to the Recycle Bin cannot separate
  an item from its restore record.
- `archivePublishedOnce` and `archiveStageChanged` cover jobs that
  wait in the queue, a competing save, a renamed private directory and
  cancellation. Compression writes through a descriptor. Extraction uses
  a private working directory. `cancelExtractionKeepsUserFiles` checks
  that other users cannot enter the staging directory while the child
  waits. `compressAcrossFoldersAndExtractManagedJob` compares the result
  with a new sibling folder under the same creation mask. Publication
  claims a free name on the chosen mount. A failed or interrupted job
  never authorizes deleting a public name. Source checks cover the
  selected roots before starting the child and before publication.
  Files does not take a consistent snapshot of a tree being edited
  during compression.
- `desktopCompression` checks the `--vela-transfer` handoff to Files.
  ZIP, TAR and 7z carry source and identity pairs. The desktop receives
  the published name and its keys only after the archive is complete.
  Older paste and drop requests still parse. A newer shell can also
  specify `--folder=` before the path delimiter to reject a changed
  destination. An older client can reject a newer operation. Undo for
  a path-only reply stays in the original Files window.
- `queuedBinCommand` and `restorePublication` replace both the payload
  and its record, including between worker queues. The separate record
  read only accepts a regular file up to 64 KiB. A malformed record
  still has an identity for permanent deletion. An unrelated record
  must survive. If cleanup fails after a move, report the actual name.
- `shortcutOwnership` replaces the first new link before the last link
  is ready and before the initiating view receives its result.
  A selected name is literal, including trailing whitespace. Only the
  interactive wizard parses user input as a path or URL.

A selection is an approval of the listed top-level entries. Permanent
removal inventories the selected trees in a worker. It refuses to cross
a mount, follows no symlinks and reports partial results on cancellation.
Check [the confirmation cases](ui-toolkit.md#confirming-a-permanent-deletion).
Recovery lists surviving staging directories. In `recoveryAfterStageRename`,
a competing save prevents rollback after the private folder moves.
The immediate report uses the open directory descriptor to locate the
survivors. A later lookup accepts the new name only with a matching,
nonzero birth time. Without it, including old records with a zero value,
recovery requires the original staging name as well as the device and
inode. A replacement must not show up in recovery. A hard interruption can
leave children in separate levels of a staged tree. There is no automatic
purge. A process with the same user ID can still enter private storage or
write through a previously opened descriptor. The tests cover process
interruption and competing filesystem operations on local mounts.
They do not establish power-loss recovery or behavior on every network
filesystem.

The [Properties tests](../shell/tests/tst_propertiesdialog.qml) retry
refused permission edits after a rename. They check that the new name
still identifies the renamed item and that a symlink still points to
the same target. In `propertiesRetryUnavailableAlias`, one selected name
is temporarily unreachable while another changes permissions on the same
inode. A retry accepts the restored name and rejects a replaced link.
In `propertiesRejectEditDuringModeChange`, a writer changes the file
after `chmod` or just before the final name check. The new mode may
already be on disk. A stale request must leave even an unrelated file
in the selection untouched. Properties reloads the selection and waits
for a new edit before changing permissions again. In
`propertiesRecheckBeforeRename`, a writer edits the target just before
or after the name check. Even if the selected symlink stays unchanged,
the dialog must reload and skip the rename. The tests also combine
Read-only and Execute, including a retry after a refused permission
change and a successful rename.

### Copy and move publication

For replacements between different item types, Explorer stages the complete copy
and exchanges it with the destination using Linux `renameat2(RENAME_EXCHANGE)`.
If the exchange fails (including unsupported kernels/filesystems), the old
destination stays in place; there is no delete-then-rename fallback. After a
successful exchange, the old item is removed from the hidden staging path. If
that removal fails, the job reports the remaining path and a move retains its
source. A process killed before that cleanup may leave a hidden
`.name.vela-copy-*` item containing the old destination. These interruption
tests kill a separate process at the syscall boundary; they do not simulate
power loss. Directory-to-directory replacements still merge file by file.

For moves that require copying, Files records each source entry before
copying it. After syncing the destination it checks the recorded identities
and timestamps. Files claims each source name in a private folder, verifies
the claimed entry and checks the published destination again. It removes
only copied entries and empty directories. A fresh recursive deletion
could include files added during the transfer. The tests
`copiedSourceReplacedDuringCleanup` and `destinationReplacedDuringSourceClaim`
force a copy when hard links are unavailable. They inject saves on each
side of the move and verify that a failed rollback preserves both writers.
Same-filesystem renames skip the list. New names use `RENAME_NOREPLACE`
because an existence check alone cannot reserve them.

For folder merges, a separate worker scans overlapping names before the
conflict dialog opens, even when every transfer worker is busy. On shutdown
the worker stops between entries after the current filesystem call returns.
Files records the device and inode of each conflict and checks them again
before replacement. Top-level aliases share one approval. For files,
Files also checks size and change time. For merges, children have their
own approvals because the folder timestamps can change. Replacing the
first of several hard links changes the inode's change time. Before
replacing a later name, even in a different folder in the same selection,
Files checks the original identity, size, modification time and contents.
A merge must use the approved folder, and that folder must be distinct
from the source even when the paths differ. A move can reuse an approved
hard link to the same regular file or symbolic link.
A merged move cannot be undone as a whole because that would also move
unrelated files out of the destination. A filesystem without `RENAME_NOREPLACE` may reject
a new name. An ordinary file copy can call `syncfs` through a descriptor
on its staging file, so a write-only drop folder need not be listable.
When the first item is a folder or a symlink, Files can use an unnamed
file in that directory for `syncfs`. If neither the directory nor an
unnamed file can be opened, the transfer stops before writing that item.
The drop-folder tests probe `O_TMPFILE` only for rows that need it.
Merges stop at a different destination filesystem because syncing the
parent filesystem would leave the nested writes unchecked. Files rechecks
the destination folder before each child. A source enumeration error stops
the copy so an unreadable folder cannot pass as an empty replacement.

When a file or symlink replaces a folder, the conflict worker records
the whole destination tree before the prompt. It rejects entries on
another device and directories reported as mount points before descending
into them. A merge into an approved bind mount on the same device can
proceed because it preserves the destination folder. A nested change can
leave the root timestamps untouched. Files checks the tree before the exchange
and again at the old folder's staging path after sync. Cleanup unlinks
only recorded names, children first, and removes only empty directories.
For repeated hard links to a regular file in that tree, Files compares
each name's contents against a digest taken before the exchange. A read
failure before the exchange leaves the original folder in place. If a
read fails during cleanup, some children may already be gone. Files
rechecks the recorded parent directories before each removal and the
displaced folder's identity before removing it. A link pointing to a
moved folder must never authorize cleanup under the new path.
Cancellation stops further removals, including the final `rmdir`.

An exchange changes the old item's change time. Files verifies its size
and modification time against the approval and checks for further changes
since the exchange before deleting it. For a folder replacing a regular
file, Files also reads the old file before and after the exchange to
compare digests. This catches a same-size write with a restored timestamp
even if it happens before the first post-exchange lookup. Files checks
the published tree after reading the displaced file, then rechecks the
displaced file's metadata just before unlinking it. Files also checks
the published folder itself after verifying its children. A symlink to
the moved folder would still resolve the same child names. Cancellation
during the final lookup must stop deletion.

For type exchanges, Copy hashes each regular file as it writes, including
children of a staged folder. It compares the written bytes with the file
after its internal rename. This catches changes before the first lookup.
If cancellation interrupts that check, Files reports the path of the
unverified temporary and keeps the existing destination.
When a regular file replaces a folder, Copy checks its digest again after
the exchange and sync. These reads use the original descriptor because
the final mode may prevent reopening the copy. File replacements also
exchange names. Files reads the old regular file before and after the
exchange so an intervening edit with the same size and timestamp cannot
silently replace the approval. Filesystems without exchange support refuse
the replacement. A newly arriving file or cancellation before cleanup
causes a reverse exchange when both names can still be verified.

On a same-device move over another file, Files publishes a hard link to
the pinned source. This preserves metadata, other links and unreadable
files. The worker claims and checks the original name before unlinking it.
If linking is unsupported or denied, the worker can still attempt a
verified copy. Interruption can leave two names for one inode. The
`moveReplacingFile`, `cancelFileExchange` and
`interruptedReplacementKeepsBothItems` tests cover replacement by
another writer, the link fallback, a FIFO without a writer and a worker
killed at the exchange or before claiming the source name.

During cleanup of a displaced folder, Copy and Move recheck the published
item's identity and metadata after scanning the old tree and before each
removal, including the final `rmdir`. This catches edits during a hard
link digest read without rereading the entire replacement for each child.

Files creates temporary files and symlinks exclusively and checks their
device and inode before publication or cleanup. For a symlink, Files also
compares the raw target bytes. A relative target can become dangling in
the new folder. If Files detects a substitute, it leaves the entry alone
and reports its path. Failed staging removes only recorded entries and
empty folders. An already missing entry counts as removed. A new nested
file prevents removal of its parent.

For new directories, `mkdirat` alone does not identify the new inode.
Files pins the parent and watches it with inotify from before creation
through the first lookup. It requires a single creation for that name
and rejects a move, deletion, lost events or a mount substitution.
An unverified directory may remain for inspection. This check covers
local filesystem events. Changes made remotely may not generate events.

A write-only folder cannot be watched. Files tries to move an empty,
verified folder from the temporary directory or the drop folder's parent
with `RENAME_NOREPLACE`. This requires a usable location on the same
mount. Files refuses the fallback if it cannot rule out setgid or default
ACL inheritance that the rename could bypass.

The `files-copies-inhibit` test checks the lifetime of the idle inhibitor
during a copy, permanent deletion and archive cancellation on a private
bus. Running that case separately keeps `files-copies` under Memcheck.

The `files-copies` tests inject `EXDEV`, a competing writer and `syncfs`
errors at the syscall boundaries. The scan hook covers both `lstat` and
glibc's `lstat64` with `_FILE_OFFSET_BITS=64`. It waits for the shutdown
flag with a timeout. Tests cover merged folders, changes to the source
during sync, and failures before and after a type exchange.
After a failed post-exchange sync, Files retains the source and reports
the staging path only if it still identifies the displaced item. If the
old item has moved, Files reports that it could not locate it.
Files announces the first published item even if verification or sync
fails. In a merge, publishing a child
or creating a subfolder selects the visible merge folder even if copying
the next entry fails. A pre-existing subfolder or private staging path
does not trigger this notification. The job reports completion
after the Undo decision.

Before removing a move source, Files checks the destination against the
synced device and the inode recorded before publication, including each
child in a merge. For files and symlinks it also checks size and change
time after sync and immediately before unlinking the source. The baseline
is taken after publication because renaming changes the inode's change time.
To catch a same-size edit before that lookup, copy-based moves reread
the source and destination in bounded chunks after sync. For exchanges
this includes every copied child before the old item is removed. Files
rechecks the metadata before source cleanup. Same-device renames avoid
the extra reads. For an approved replacement, Files rechecks the
destination after looking up the source and before the rename.

A direct move onto another hard link to the same file reports an error
and leaves both names intact because the rename would silently do nothing.
A merge keeps an existing hard link to the source in a distinct
directory. Removing one source link changes
the inode's change time, which can hide a concurrent write. Before removing
another link, Files also compares its bytes with the copy. For symlinks
it compares the stored targets without following them. A mismatch or
an unreadable copy stops cleanup and leaves the remaining source intact.

The original 17 regression cases failed on both `main` at `c066da65` and
`release/0.2` at `f74b2270`. Follow-up tests reproduced 13 failures on
`4a7e87a4` and 12 on `12f63eb5` before the additional checks above.
On `400a01ea`, seven cases reproduced changes to published files, changes
inside replaced folders and failed cleanup of hard-linked symlinks. The
scan shutdown test also failed in a large-file build. On `04f15120`,
15 more cases failed at publication, exchange and cleanup. Ten cases
failed on `ef268df3` covering staging ownership, exchange integrity,
hard links and merge notifications. On `95f75b93`, 16 cases failed during
enumeration, temporary file handling, publication and cleanup. On
`16adec82`, 11 cases failed with restricted staging permissions, link
substitution and edits during folder cleanup. On `db2c8f70`, 11 cases
failed with edits and cancellation during staging, hard-linked merge
destinations and write-only drop folders. On `1b20f03e`, 16 cases failed
during merges, exchanges and cleanup. Ten cases failed on `b8272450`
during directory creation, publication and cancellation. With the fixes
applied, the transfer suite passed all 222 checks on the `main` candidate
based on `01d9c2ef`, 204 on the local backport to `f74b2270` and 205 on the local
backport to `c00b8bdf` (#396). The tests use hard links to exercise aliases
and inject write errors. They do not simulate power loss or test a
case-insensitive volume. A concurrent change can still race the final
check and rename or unlink.

The `shell-service-models` suite starts fake `nmcli` clients, with a private
D-Bus bus (`dbus-daemon` is required). It verifies that refresh calls return
while the service is waiting, GUI-thread timers continue firing, cached
networks survive errors, timeouts and slow Wi-Fi scans, saved networks reuse
their profile with friendly errors, a missing program completes and recovers,
and destroying a model terminates its clients without waiting. No real network
service is used; sound has its own tests, below.

The `shell-taskbar` and `shell-taskbar-no-effects` suites exercise the production
taskbar QML offscreen with private service models. They cover nearly full bars
with 12-hour time and seconds, changing tray icons and status indicators, all
bar layouts, an oversized tray, navigation by pointer and keyboard, app activation
and jump lists, model shrinkage and minimize targets inside the app area. They require no GPU; a live desktop
smoke test is still needed to validate the final appearance.

Audio tests:

```sh
ctest --test-dir build -R '^audio-' --output-on-failure
```

They start their own PipeWire and WirePlumber (`pipewire` and `wireplumber`
installed, nothing else) in a temporary directory, with fake devices made of
null sinks. The user's audio, WirePlumber state and D-Bus services are never
touched; without the programs the tests are reported as skipped. To look
around inside the fixture by hand:

```sh
VELA_BUILD=build python3 tests/audio/fixture.py -- wpctl status
```

Display protocol and compositor-owned recovery:

```sh
ctest --test-dir build -R '^settings-displays$' --output-on-failure
```

The display fixture uses isolated Wayland sockets and configuration directories,
with a shortened compositor deadline. Its killed process runs the same native
`Displays` backend as Settings. These tests exercise the real protocol and output
commits without a GPU; the functional suite still supplies renderer and window
placement coverage on real hardware.

Size-only changes through the native Settings backend preserve the selected
display's facing edge, gap and transverse alignment with a neighboring display.
The fixture covers monitors above, below, left and right, fractional scaling,
explicit positions, preview rollback and insufficient space between two other
outputs. An upper 1080p screen rotated to portrait must move from `y=-1080` to
`y=-1920`, rather than overlap the screen below it.

The GPU shell test repeats that reported layout with the real Qt desktop:
2560x1440 at 125% below 1920x1080 at 100%. It requests only the transform through
the actual `Displays` client, checks both wallpaper and taskbar rectangles, and
compares the main screen's pixels across 90°, 270° and landscape transitions.
Direct `vela-randr --pos` tests alone cannot verify Settings chooses the right
position. Layer entries in diagnostic `state` include their live logical bounds.

Diagnostic reporter and graphical smoke check:

```sh
ctest --test-dir build -R '^reporting' --output-on-failure
```

Functional session tests, one ctest entry per module of `tests/functional`
(`test_shell.py` is `functional-shell`; the real shell's other modules,
`test_shell_notifications.py`, `test_shell_outputs.py`, `test_shell_taskbar.py`,
`test_shell_look.py`, `test_shell_notification_activation.py`, `test_shell_touch.py` and
`test_shell_open_with.py`, are `functional-shell-notifications` and so on):

```sh
ctest --test-dir build -L '^functional$' --output-on-failure
ctest --test-dir build -R '^functional-shell$' --output-on-failure
ctest --test-dir build -R '^functional-(touch|touch-gestures|shell-touch|shell-taskbar|shell-notification-activation|settings-touch|apps)$' --output-on-failure
```

The [touch tests](touch.md#10-tests) cover routing, gesture cancellation
and replay, panels on the touched display, notification actions, settings
hotplug, Qt reconnecting to a new compositor and mixed keyboard and finger
selection in Files. The last case uses `wl-paste` on the test display to
check the selected URLs. For the Qt controls,
`shell-controls`, `settings-controls` and the Files view tests also exercise
touch offscreen. Timing and comfort on a physical panel remain manual checks.

Package and updater contracts (also runnable without building Vela):

```sh
python3 scripts/ci/packaging-tests.py
ctest --test-dir build -R '^packaging-update$' --output-on-failure
```

Both commands run up to four classes in parallel. To debug a failure
serially, run `python3 -m unittest discover -s packaging/tests -v`.
These tests require Python 3.13+, Git, Bash and a POSIX shell. The Arch
compiler flag check also uses CMake, C and C++ compilers and Make or Ninja.
Each scenario uses temporary repositories and an isolated home/config/cache.
Git's global and system configuration is disabled. Only file transport is
allowed. The test adapter records the requested clone/fetch URL, rejects
SSH and unexpected repositories, and maps the expected public HTTPS URL to
a real local Git repository. Package builds, authentication, downloads and installation
are simulated, so the suite needs no network, GPU, Arch installation, SSH keys,
GitHub login or administrator privileges.

The previous suite always passed `--source` with a local repository; package CI
also set `VELA_GIT_URL` to a local checkout. Both bypassed the public defaults.
The first-run and PKGBUILD default tests now exercise those paths explicitly.

Sharpness only:

```sh
ctest --test-dir build -R '^sharpness$' --output-on-failure
```

For direct invocation, the functional entry point is:

```sh
python3 tests/functional/run.py
python3 tests/functional/run.py --sharpness
```

The sharpness check additionally needs NumPy and Pillow available to `python3`.

### Process launching

The `process-launch-environment` test exercises actual synchronous and detached
child processes, preserving user overrides and unrelated environment variables.
It links Qt Core only and also covers empty overrides and environment changes
after initialization.
The same process object is also reused across all supported start forms to check
that new activation tokens reach every child. The CPU-only `shell-service-menus`
suite rejects empty service-menu commands and checks real launches preserve the
selected paths and working directory.
Packaging tests reject UI launch sites that bypass the environment policy.

### Apps that open a file

`shell-open-with` and `settings-defaultapps` check which apps "Open with" and
Settings offer for a file type: by every name of the type and of its parents,
with the `NoDisplay` apps that no menu shows (such as Wine's) after the others.
They install file types of their own, so the result does not depend on the
version of shared-mime-info. `functional-shell-open-with` searches for such an
app in the real dialog and opens a file with it.

### Desktop portals

[The 0.3 portal backend](desktop-portals.md) has tests at three levels.
Build the test helpers and run the first two levels without a desktop.

```sh
cmake --build build --target vela-portal-test vela-portal-settings-test \
  vela-files-picker-test vela-files-foldermodel-test vela-files-views-test
ctest --test-dir build -R '^(portal-(chooser|settings)|files-(picker|foldermodel|views-picker))$' \
  --output-on-failure
```

- [Settings](../portals/tests/settings_test.cpp) uses a private session
  bus and temporary configuration. Check D-Bus types, namespaces,
  changes, broken inheritance and wallpaper accent updates.
- [FileChooser](../portals/tests/chooser_test.cpp) uses child processes
  that control when and how they reply. Cover cancellation before startup,
  malformed or partial messages, a complete answer followed by a hang,
  a lost owner, concurrent callers and a stopped broker.
  [Picker](../explorer/tests/picker_test.cpp) controls listing and
  validation races with temporary folders. It checks growing files,
  redirected slow visits, search results, filters, changed destinations,
  overwrite approval and unused names for a batch. The [window
  tests](../explorer/tests/tst_picker.qml) deliver a visit between two
  keystrokes, check the last row in both views and toggle write access
  with the pointer and keyboard.

The third level needs Vulkan, Python GObject bindings for Gio, the
distribution's `xdg-desktop-portal` executable and permission store.
Build with `VELA_BUILD_GPU_TEST_TOOLS=ON` and use the headless harness.

```sh
cmake --build build --target vela-gpu-tests
ctest --test-dir build -R '^(functional-(foreign|portals|inhibit-portal)|portal-public)$' --output-on-failure
```

[Wayland clients](../tests/functional/test_foreign.py) check export and
import, parenting across outputs, attention on a different workspace,
late association and releasing a handle. The
[frontend tests](../tests/functional/test_portals.py) call the real
desktop portal on a private session bus, including activation. They
exercise keyboard and pointer input, selection, saving, app options,
settings changes, parent retirement and process loss. Verify that the
Wayland trace sets the parent before the first buffer at 100%, 125%
and 150%. The picker child owns no other Files window. A crash or
cancellation must end only its own request.

For an installed build use a disposable session with a private bus,
private XDG directories, a test Wayland socket and synthetic files.
Keep the system bus disconnected. Check the process path of the D-Bus
owner against the installed helper. Start the frontend separately in
`Vela:KDE`, `Vela:GNOME`, `KDE` and `GNOME`. Inspect its verbose selection
log. Only the Vela sessions should start the Vela implementation. Check
the GTK font setting as well as Vela appearance values. Keep both
capture interfaces on wlr.

- Use GTK's FileChooserNative and Qt's QFileDialog through their portal
  integrations. Open an existing file and save to a new name. Check
  the dialog's parent, the exact returned paths and the unchanged files.
  Open a local document through a browser and check its contents.
- With a private Documents portal, run a Flatpak editor without host
  filesystem access. Open a file outside the app's data directory and
  try saving in place with and without **Allow editing**. Use separate
  permission stores and inspect the original file after each attempt.
- Stop the server of a disposable read-only FUSE mount during navigation.
  Redirect to Home. Check a successful selection and a cancellation
  while the server is still stopped. Always resume that server at cleanup.
- Inspect the selected and focused row with AT-SPI. With a screen reader
  and a silent speech output, open and save by keyboard. Check the spoken
  file name, selection details, initial save name and validation error.

### Settings preferences

`settings-preferences` covers missing and broken folder openers with private
helpers instead of opening a real file manager. It also covers failed and
successful shell preference writes, both existing and absent keys, multi-key
wallpaper and Start icon choices, and pending `QSettings` changes surviving a
failure. Serialization is staged outside the live settings cache, and a separate
writer checks that recovery never replays a failed update or rollback over a
newer external choice. A separate reader process checks the persisted file after
recovery, independent of the shared settings cache.

Real Vela switches and Settings drop-downs are exercised offscreen with refused
writes and then successful retries; appearance helpers are private probes. The
suite also checks busy writers, independent shell/compositor errors and existing
compositor rollback. Theme, style and Reset tests keep Undo available after a
successful compositor save. This also applies while a shell save error is still
displayed.

The additional read-only-file case skips when running as root, which bypasses
Unix permissions. Directory-path blockers cover failed writes on root CI runners
too.

### Replacing a protected answer

The `controls` suite checks input method queries and focus when a new
question replaces the active one. If Qt Virtual Keyboard is available,
also run the [live panel test](../common/tests/LiveKeyboard.qml) with
synthetic input. Use a private D-Bus session and temporary home and
XDG directories. Run once in the default style and again with
`VELA_TEST_THEME=expressive`.

```sh
QT_IM_MODULE=qtvirtualkeyboard QT_VIRTUALKEYBOARD_DESKTOP_DISABLE=1 \
  build/common/vela-controls-test -input common/tests/LiveKeyboard.qml
```

The test loads the real input panel in the offscreen Qt Quick runner.
It keeps the panel active through five replacements, checks that
surrounding text and selection queries return empty strings and fails
on binding loops. In Qt 6.12.1, reading a newly focused editor's echo
mode could trigger a second input method update during that query.
The concealed editor now sets its password mode directly. This check
needs no authentication service. Compositor keyboard placement and
rendering require separate tests.

### Qt Quick text rendering

```sh
ctest --test-dir build -R '^text-rendering-rhi$' --output-on-failure
ctest --test-dir build -R '^functional-settings-text$' --output-on-failure
xvfb-run -a env QT_QPA_PLATFORM=xcb build/common/vela-text-rendering-test --capture-dir /tmp/vela-text-frames
```

The RHI readback test uses Qt 6.6 or newer. The desktop build requires
Qt 6.7 for LinguistTools. Install Xvfb, xvfb-run and xauth for this test.

`text-rendering-rhi` runs the production text policy through the Vulkan
RHI glyph shaders using `QQuickRenderControl`, an explicit render target
and synchronous readback. A private Xvfb supplies a platform plugin that
can create a Vulkan instance. No window is shown. Without the test display
or a Vulkan implementation the test reports a skip (77).

At 100%, 125%, 150%, 175% and 200%, for 12, 14 and 18 px text, it
checks neutral white coverage with transparent alpha/premultiplication,
correct compositing over a colored 50%-transparent background, gradual
coverage during 1/64 physical pixel scroll steps and 1.00-to-0.92 press
scales, and all RGBA channels returning after motion. Per-combination elapsed
times are diagnostics, not hardware-independent CI performance thresholds. The native bitmap renderer is
also rendered as a negative control: it must exhibit the discontinuous scroll
step that this test is designed to catch. These are coverage-continuity checks,
not a general font legibility or sharpness score.
The pressed endpoint must differ from rest, so a broken scale binding cannot
pass as perfectly smooth motion.

[`functional-settings-text`](../tests/functional/test_settings_text.py)
checks the final pixels of a real Settings window on a headless GPU output.
It captures four navigation labels in a fresh process at each scale, with
the same font and driver as the live test. The test sets `QT_HASH_SEED=0`
only for these Settings processes. Randomized hashing can change glyph
pixels even between fresh launches at the same scale. Each reference must
contain text in all four rows and stay unchanged across two captures.

The window opened at 200% fits at every scale. It stays in place through
100%, 125%, 150%, 175%, 200% and back to 100%. Starting with a window
centered at 100% would let the compositor move and resize it at 200%,
triggering a redraw that can hide a missed scale notification. Once Qt
has redrawn, each RGB channel must match its reference within one level
out of 255. This catches a stale client buffer after a scale change (#370)
without storing machine-specific screenshots. If the navigation layout
changes, check the text region in `SettingsText.labels`.

The optional RHI captures contain resting, pressed, scrolled, transparent,
colored-translucent and native pressed text at each size and scale. Inspect the PNGs at their native
size; hardware-specific results and subjective resting font preference still
need observation in a real session. `shell-controls` also presses the actual
Start tile with both mouse buttons, checks that its text metrics and renderer
stay constant, and verifies activation versus context-menu signals. Both suites
use private configuration and cache directories.

The Arch build job runs the RHI test under Xvfb with Mesa lavapipe and
DejaVu fonts, and uploads frames and a comparison report as `text-rendering-frames`.
It invokes the binary directly, so a missing context (exit 77) fails CI rather
than silently skipping. It is still required in hosted CI but no longer
belongs to the real-GPU suite; CPU-only sanitizer tests exclude both the
`gpu` and `rhi` labels.

To separate the renderer decision from the antialiasing decision, capture all
three policies in fresh processes with the same scene and font:

```sh
xvfb-run -a env QT_QPA_PLATFORM=xcb python3 scripts/compare-text-rendering.py build/common/vela-text-rendering-test \
    --output build/text-rendering-comparison --font-family 'Noto Sans'
```

Use the font configured in the Vela session; omit `--font-family` to use Qt's
default font. Each run logs its resolved font, Qt version and Vulkan device.
Without `--output`, the script creates a unique private temporary directory,
keeps the report after exit, and prints its path.
Open `build/text-rendering-comparison/index.html` for side-by-side native, Qt with
default AA, and Qt with grayscale AA captures at rest, pressed and scrolled,
over dark, light, transparent and colored-translucent backgrounds. The script
propagates capture failures and unavailable graphics instead of reporting a
successful comparison.
Before reusing an output directory, the script removes only its expected PNG
frames so old captures cannot hide missing new frames; unrelated files remain.
On CPU-only systems install Mesa's Vulkan software driver (`vulkan-swrast` on Arch).
For a one-to-one pixel comparison, view at 100% browser zoom on a 100%-scale
output, or inspect the original PNGs with a viewer that maps image pixels to
physical pixels. The report supports visual review; it does not replace the
real-session hardware checks below.

Before merging text-rendering changes, visually inspect native-resolution
captured frames in a real Vela session at 100%, 125%, and 150%: text at rest,
Start tile presses, fractional Settings scrolling, translucent panels, and
animations enabled and disabled. On available AMD, Intel, and NVIDIA hardware,
compare frame pacing and glyph-cache/GPU memory use to the previous revision.
Record monitor, scale, driver, Qt version, and measurement method. This manual
hardware check is distinct from the automated Mesa regression.

### Compositor text

```sh
ctest --test-dir build -R '^compositor\.text$' --output-on-failure
build/compositor/vela-text-test compositor/tests/fonts --capture-dir /tmp/vela-title-text
```

`compositor.text` (CPU) measures the title bar's text (`compositor/src/text.c`)
against the renderer it replaced, `legacy_render`: the old drawing line for
line, with the parts that didn't change taken from `text.c`, which the test
includes. It uses the Noto Sans subsets in `compositor/tests/fonts`, so
it needs no installed fonts. Every check measures both renderers. The old one
must show the defect, so the measurement can see it, and the new one must beat
it by a wide margin:

- **Pixels**: 23 titles, including stem-heavy ones like "File", "Ill" and
  "Il1", regular and italic, 8–16 pt, 100–300%, whole and cut with an ellipsis.
  Inside the old image, every pixel must be the old one, so stems keep their
  contrast. A title whose ink stays in its line box must make the old image
  exactly, the same size, so a stretched copy samples it the same. Some titles
  must gain ink the old renderer cut.
- **Ink**: single glyphs leaving the line box on every side, regular and
  italic, keep all their coverage. A title starting with "j" keeps its tail,
  and marks stacked above a letter are kept.
- **Margins**: whole steps of the caller's margin, the smallest that hold the
  ink, with the same ink relative to the line box.
- **Resizing**: a width inside the range `vela_text_fits` reports makes the
  identical image, and the first width outside it makes a different one. A
  resize therefore draws the title the fewest times possible, once per
  distinct image, instead of on every frame.
- **Bitmap glyphs**: a BDF font written by the test renders exactly its set
  pixels. The old renderer read past the end of 1-bit bitmaps, so it isn't run
  on them; the test checks that precondition instead.

The test prints the before and after figures. `--capture-dir` writes both
renderers' images as PGM, to inspect at their native size.
`compositor.Geometry.WholePixelUnitsKeepTheLineBoxOnItsPixels` checks that the
image's margin keeps the line box on its pixels at every window position, also
partly off the output's left edge; moving it by the exact fraction instead
would not. `compositor.Geometry.WholePixelMovesAcrossTheOutputEdge` checks that
a rectangle moved by whole pixels moves by as many across that edge, which
`lround` breaks. `compositor.Geometry.CropBox` and `CropFollowsTheBarsPixels`
check the scene's crop: whole pixels come off a 1:1 image and it stays 1:1,
and a title image taller than its bar ends exactly on the bar's pixels at every
position and scale. In `functional-decorations` (GPU), using
`vela-pattern --title`:

- `TitleFollowsTheWidth` narrows and widens a real window at 100% and 125% and
  checks that the bar never shows a stale title.
- `TitleLettersStayPut` opens the same window titled with and without marks
  stacked above a letter, and checks that the letters below the marks are the
  same pixels at 100–225%, so the margin doesn't move the line box.
- `BarImagesAtEveryPosition` also drags a window whose title has ink outside
  its line box, and checks that its pixels are the same at every position.
- `TitleStaysInTheBar` titles a window with dots stacked below a letter at
  100–150%. The app's first rows under the title must keep their pixels, and a
  click right under the title must reach the app.
- `TitleAsBefore` compares the bar's final pixels with the same window under
  `test-title-line-box on`, which draws titles as before: the line box and a
  column, uncropped. "Files" on a 100% output, in a window mostly on a 150%
  output, must be identical, and "jupyter-lab"'s letters within 8 levels. With
  an 18 pt font, taller than the bar, at 125% and 175% and four positions,
  "File – È pronto" must be identical inside the bar.
- `TitleAcrossTheOutputEdge` drags a window titled "jupyter-lab" partly off
  the output's left edge at 125% and 150%. Between positions, the title's
  pixels must move by exactly the window's move.

Before merging changes to the title text, look at titles in a real session at
100%, 125% and 150%, in both palettes, active and inactive, including titles
that start with "j" or carry accents, and resize a window across a title's
width ([font rendering](font-rendering-improvements.md)).

## GPU requirements

`tests/functional/test_output_rotation.py` exercises mixed landscape/portrait
outputs, all eight Wayland transforms on an already maximized window, an
output placed at negative coordinates (the compositor then moves the layout's
origin to 0,0) at 150% scale, and four-output layouts with explicit
transform assertions. Every interior pixel of the maximized `vela-pattern`
window is compared with its independently generated coordinate pattern;
nonblank pixels or equality with a previous capture are insufficient. Stability
captures must span distinct presented frames. A portrait crop also verifies
that screen-dump regions use upright image coordinates.
Software-cursor-only damage is checked after rotating the output, with a shader
color filter forcing cursor composition: old cursor pixels must be restored
and the new pointer drawn without relying on capture's PAINT_CURSORS option.
The output's damage event arrives in upright output coordinates (wlroots'
header says buffer-local, but its cursors emit their box as is) and joins the
scene damage unchanged; the frame converts it to the buffer once.
The four-output case also renders three simultaneous maximized coordinate
patterns and checks their pixels on the individual outputs.

`vela-screen-dump` normalizes image dimensions and samples pixels with the
inverse of the protocol's buffer-to-output transform before PNG encoding.
`VELA_SCREEN_DUMP_CURSOR=1` includes the pointer for coordinate checks.
CPU capture tests cover all eight
transforms on a rectangular buffer with padded rows, including bounds and
invalid-transform rejection. These GPU tests use real hardware with headless
outputs; physical-monitor rotation and driver coverage still need separate
validation.

`compositor.lavapipe` restricts the Vulkan loader to Mesa's CPU driver in
a private headless session. It checks selection, shared-memory uploads,
parallel captures with padded rows, ARGB and XRGB window capture, legacy screencopy and
pixels under a translucent window before and after close. A second check
compares bands on a wallpaper with and without live blur under the taskbar.
Shell builds also check the Qt Quick device preference on the real Wayland
registry, explicit overrides and the environment inherited by child processes.
The functional Vulkan test checks that GPU sessions retain their Qt defaults.

`compositor.window-capture` exercises the wlroots swapchain and capture
source with a simulated allocator. It checks format order, allocation
failure, retry at the same size, a resize with a listener attached and
the transition to a DMA-BUF-only offer.

`compositor.lavapipe` skips if no Vulkan 1.4 Lavapipe manifest is installed in a standard
location. To test a private driver, specify the
path to its ICD JSON file in `VELA_TEST_LAVAPIPE_ICD`.

```sh
ctest --test-dir build -L '^lavapipe$' --output-on-failure
```

The functional and sharpness suites set `VELA_REQUIRE_GPU=1` so a CPU
driver cannot provide a passing hardware result.

They require:

- a usable `/dev/dri/renderD*` device;
- a GPU/driver exposing Vulkan 1.4 as required by Vela;
- NumPy and Pillow for the pixel sharpness suite.

The harness skips with status 77 if no render node is available. If a node
is available but Vela cannot start a hardware Vulkan session, the test fails.

### GPU CI hardware

The mandatory GPU-dependent suite runs on two hardware-backed paths
(AMD self-hosted and NVIDIA rented per run), with an optional experimental
Intel runner, using the
[GPU CI workflows](ci-quality.md#gpu-ci-policy):

| GPU | Driver | Environment |
|---|---|---|
| AMD Radeon RX 9070 XT | Mesa/RADV | CachyOS self-hosted |
| NVIDIA RTX GPU (varies per run) | NVIDIA proprietary | Vast.ai rental, Arch Linux container |
| Intel Alder Lake-UP3 UHD Graphics (experimental) | Mesa/ANV | CachyOS self-hosted |

The [GPU CI policy](ci-quality.md#gpu-ci-policy) is the single source for
when these manually triggered runs are required and what counts as a pass.

AMD and NVIDIA provide the required real-hardware coverage; Intel ANV now
has an experimental manual workflow but no confirmed passing full-suite
baseline yet. All three workflows run headlessly rather than on physical
DRM/KMS, and this matrix cannot represent every GPU generation or setup
([hardware coverage](hardware.md)).

## Headless functional harness

`scripts/run-headless.sh` starts a real Vela session on wlroots' headless backend. No Vela window appears on the current desktop, but apps can be opened, moved, snapped and captured exactly as in a visible session.

The manual headless and nested launchers (Python 3.13+ and Linux 5.3+ with
procfs/pidfd support required) give every run a
temporary home, configuration, data, cache, and state directory. A Linux subreaper
terminates/reaps detached descendants before removal; unresponsive processes
receive SIGKILL after a bounded grace period. External/cyclic configuration
symlinks are skipped during opt-in import.

The launchers remove inherited Flatpak exports from `XDG_DATA_DIRS`
before switching to private installations. They check the default and
configured paths, including symlink aliases. For extra installations
they look for both `.changed` and `repo/config` in the installation root.
Other entries keep their order, including native directories named
`exports/share`.

The launchers retain the host runtime directory (for Wayland sockets) and session D-Bus,
so they are **not** a security boundary. By default they use fresh Vela settings;
set `VELA_TEST_COPY_CONFIG=1` to import a private copy of Vela's existing settings.
The automated functional harness goes further: it takes nothing of the host
session (see below), and may explicitly override that for specialized fixtures.

### What the tests take from the machine

`run.py` (what ctest runs) replaces its environment with
`hermetic_environment()` (`tests/functional/harness.py`) before loading the
tests, so the sessions, tools and helpers they start all inherit it. A result
must not depend on the machine running the tests or on the session they are
started from: in December 2026 the AMD runner failed eleven cases of
`functional-brightness` and `functional-shell` on every commit because the
machine's mouse had a low battery, and the shell, on the real system bus,
showed that notification over the panels under test.

Kept from the environment (`KEPT_VARIABLES`): `PATH`, the user, `TMPDIR`,
`LD_LIBRARY_PATH`, `PYTHONPATH`, the analyzers' settings (`*SAN_OPTIONS`,
`LLVM_PROFILE_FILE`, `GCOV_PREFIX`), the GPU driver's (`VK_*`, `MESA_*`,
`RADV_*`, `__GL*`, `__NV*`, …), `QSG_INFO`, `QT_FORCE_STDERR_LOGGING` and the
tests' own knobs (`VELA_BUILD`, `VELA_TEST_*`, `VELA_GPU_*`, …). Everything
else is replaced or left out:

| Of the host | In the tests |
| --- | --- |
| Session bus | None: a test that needs one starts a `PrivateBus` |
| System bus (UPower's batteries, NetworkManager, BlueZ, logind, polkit) | `DBUS_SYSTEM_BUS_ADDRESS` names a socket that doesn't exist; fakes (`fake_polkitd.py`, the Bluetooth suite's) pass their own |
| `XDG_RUNTIME_DIR` (PipeWire, Wayland and X11 sockets, user services) | A private one; the audio tests start their own PipeWire |
| Home, `XDG_*_HOME` | Private (each `Session` then gets its own) |
| `XDG_CONFIG_DIRS` (`/etc/xdg`, Plasma's `kdedefaults`) | An empty directory |
| `XDG_DATA_DIRS` | `/usr/local/share` and `/usr/share` without `applications`, `desktop-directories`, `vela` (an installed Vela's themes and pictures), `xdg-desktop-portal` and `dbus-1`; tests write their `.desktop` files in `XDG_DATA_HOME` |
| Flatpak installations | `FLATPAK_SYSTEM_DIR` points inside the fixture. The per-user installation follows the private `XDG_DATA_HOME`. |
| Keyboard layout (`/etc/X11/xorg.conf.d/00-keyboard.conf`) | `VELA_LOCALED_KEYBOARD` names a missing file: `us`, unless a test chooses one in `vela.conf` |
| Distribution (`os-release`) | `VELA_OS_RELEASE` names a missing file; a test may pass its own |
| Batteries (`/sys/class/power_supply`, the Win+X menu) | `VELA_POWER_SUPPLY` names an empty directory: a desktop |
| Language, time zone, Qt and KDE settings, cursor theme, `QT_*`, `XKB_*` | `LANG=C.UTF-8`, `TZ=UTC`, nothing else |

What stays the machine's: the GPU and its driver (what the GPU suites are
for), the installed programs, libraries, fonts and icon themes, and the user
and limits the tests run as. This is isolation for repeatable results, not a
sandbox: the processes still see the host's filesystem and devices, and no
namespace or container separates them (the rented NVIDIA runners can't
create user namespaces anyway).

`test_shell.HostIsolation` checks the real shell's own environment
(`/proc/<pid>/environ`) and that a fresh session shows no notification;
`HostIsolationControl` gives the same shell a system bus whose fake UPower
(`fake_upower.py`) has a mouse at 10%, and expects the notification, so the
first check means something on machines without a wireless mouse too. The recording scripts (`scripts/recording_core.py`
and the promo and before-after ones) use `Session` without this isolation,
since they film the host's apps.


```sh
sh scripts/run-headless.sh &
export WAYLAND_DISPLAY=wayland-1
```

Use the actual display name printed in the log.

The test tools can then drive and inspect it:

```sh
build/tools/vela-input key super+Left
build/tools/vela-windows list
build/tools/vela-screen-dump screen.png
build/tools/vela-randr --output HEADLESS-1 --scale 1.5
```

The command socket is:

```text
$XDG_RUNTIME_DIR/vela-$WAYLAND_DISPLAY.sock
```

Important test commands include:

```text
state
test-output add 2560x1440
test-output add 1920x1080 eDP-1
test-output remove HEADLESS-2
test-touch add screen
test-touch screen down 0 0.5 0.5
test-touch screen up 0
test-pen add pen
test-power off
test-power on
test-title-line-box on
reload-config
```

`state` returns JSON describing the compositor-visible state. Functional scenarios assert against that state instead of relying on arbitrary sleeps.

`test-output add` takes an optional name, for an output standing for a laptop's built-in panel (`eDP-1`). `test-touch` and `test-pen` create real touchscreen and pen devices inside the compositor, which go through the same mapping and routing as hardware; their grammar is in [touch §10](touch.md#10-tests), and the harness sends them with `vela.touch(...)` and `vela.pen(...)`. Unlike the other commands they answer with JSON (`{"ok":true}`, or `{"ok":false,"error":"..."}`).

The `test-*` commands need a headless compositor started with `VELA_TEST_COMMANDS=1` (the harness sets it); otherwise they are refused and logged. `tests/functional/test_security.py` covers the command socket and the screen lock's trust rules ([security model](security-model.md)).

A simplified scenario looks like:

```python
with Session(scale=1.25) as vela:
    window = vela.open_window()
    vela.keys("super+Left")
    vela.wait_for(lambda s: s.window(window)["snap"] == [0, 0, 6, 12])
```

## Polkit agent

`tests/functional/test_polkit.py` never talks to the real polkitd or PAM: a wrong password sent to PAM can lock the account (`pam_faillock`).

- **The dialog** (`vela-polkit-prompt`) is started by the test, which plays the agent over its stdin/stdout ([protocol](polkit-agent.md#5-agent--prompt-protocol)). Covered: veil and dialog on the right outputs, the keyboard kept by the dialog while windows open, shortcuts switched off, clicks outside going nowhere, answers, "try again", Esc, cancellation by the agent, a dead agent, unavailable authentication, choosing another identity, a keyboard Move ended by the dialog.
- **The agent** (`vela-polkit-agent`) is started by the compositor (`VELA_POLKIT_AGENT`) and registers with `fake_polkitd.py`, a fake polkitd on a private D-Bus bus passed as `DBUS_SYSTEM_BUS_ADDRESS`. `VELA_POLKIT_TEST_PASSWORD` replaces PAM with a session that accepts one password; the agent refuses that mode unless the authority reports itself as the fake one. Covered: registration for the session in Vela's language, authorizing after a wrong password, "No", a request withdrawn by polkit, a crashed dialog counting as "No", queued requests, restart after a crash, no restart when another agent owns the session, registering again when polkitd restarts, test mode refused against another authority.

The agent tests need `dbus-python` and `dbus-daemon`; without them they are skipped.
Strict self-hosted GPU CI treats these skips as failures. On the Arch/CachyOS AMD
runner, install the test dependencies **on the host** (not in the workflow):

```sh
sudo pacman -S --needed python-dbus dbus
/usr/bin/python3 -c 'import dbus; print("D-Bus Python bindings OK")'
command -v dbus-daemon
```

The AMD workflow intentionally pins `-DPython3_EXECUTABLE=/usr/bin/python3`
for CTest and verifies D-Bus on that exact interpreter before building. This
prevents CMake from preferring another `~/.local/bin/python3.12` which cannot
import the system-installed D-Bus bindings (as happened in AMD run 40130281376).
The interactive `python3` on `PATH` may be different from CMake's selection.
For CTest sharpness, `tests/functional/run.py` passes its interpreter to
`scripts/test-sharpness.sh` through `VELA_TEST_PYTHON`, ensuring all NumPy/Pillow
checks and pixel comparisons use that same interpreter. When run standalone,
the shell script still defaults to `python3` from `PATH`.

`state` also lists the layer-shell surfaces (`layers`: namespace, layer, keyboard interactivity, output) and the one with the keyboard (`focusedLayer`).

## Sharpness testing

The sharpness suite launches the compositor headlessly at several output scales and compares captured pixels against deterministic expectations.

The standalone script can also be run directly:

```sh
sh scripts/test-sharpness.sh
```

By default it checks multiple fractional scales. Explicit scales may be passed as arguments:

```sh
sh scripts/test-sharpness.sh 1 1.25 1.5 1.75 2
```

The test exercises normal, snapped, maximized and restored window states so fractional-scale correctness is checked across window-management transitions rather than only in a static scene.

Three additional tests cover live scale changes on an existing desktop.

- [`functional-outputs`](../tests/functional/test_outputs.py) keeps a
  Wayland window still and checks that the client draws a buffer at the new
  scale after each change. A fresh client at every scale misses stale
  notifications to windows whose coverage stays the same.
- [`functional-settings-text`](#qt-quick-text-rendering) compares real
  Settings labels after each change with a window opened at that scale.
- [`functional-shell-taskbar`](../tests/functional/test_shell_taskbar.py)
  supplies a checkerboard SVG in a private theme. `TaskbarIconPixels` checks
  the final pixels of the network icon and the Win+X menu's search icon at
  100%, 125%, 150%, 175%, 200% and back to 100%. Each square covers whole
  pixels so filtering on either axis shows up as mixed colours. Keep a
  case where the logical window size times the scale has a fractional
  remainder, such as 1920 pixels at 175%.

The [layout test](../common/tests/tst_pixelalignment.qml) in `controls`
also moves and reparents ancestors, resizes the slot and checks the icon's
offset during scrolling and after motion stops.

## Messages to the shell

The compositor tells the Qt shell what to show (Start, Alt+Tab, the window menu,
accessibility state) with one line per message on
`$XDG_RUNTIME_DIR/vela-shell-$WAYLAND_DISPLAY.sock`. Each line starts with the
display in use, `active-output <name>\t<command>` (an empty name when there is no
output; [taskbar §11.3](taskbar.md#113-what-opens-from-it)). In the harness,
`vela.fake_shell()` listens on that socket and collects the lines, each split into
`active-output <name>` followed by the command, so scenarios can assert on them
without the real shell:

```python
shell = vela.fake_shell()
vela.keys("super")
shell.wait_for("toggle-start")
```

## Slow apps

`tests/functional/test_ready.py` checks that an app whose GPU is late never makes the
screen wait (see [renderer.md](renderer.md) §7.3). `tools/vela-slowgpu` commits each frame
while a Vulkan compute job, on a queue separate from the graphics one, still runs for about
150 ms; its fence becomes the buffer's acquire point (`linux-drm-syncobj-v1`) or, with
`--implicit`, the dmabuf's write fence. While the cursor moves for a second, the test reads
from `state` the missed vblanks, the frames shown and the commits held back:

| Scenario | Expectation |
|---|---|
| explicit sync | at most 2 missed vblanks, commits held back |
| implicit sync | at most 2 missed vblanks, commits held back |
| CPU synchronization (`VELA_SYNC_FILE=0`) | implicit producer fences still respected, at most 2 missed vblanks |
| `VELA_READY_WAIT=0` | at least 20 missed vblanks: proves the test really detects a stall |

`tests/functional/test_benchmark_probe.py` also runs a foreground Wayland
client that repaints a shared-memory buffer on every frame. This exercises
pending uploads while the slow producer reuses DMA-BUFs (#438). Simply
counting presented frames would miss the stall, since all 120 submissions
can eventually reach the output. On RADV with a separate compute queue,
both sync modes must yield at least 100 presentation intervals with a p95
below three refresh periods (50 ms at 60 Hz). The test checks the feedback
stream on other drivers and shared queues without imposing this timing bound.

`tests/functional/test_capture.py` captures during four maximize/restore cycles
at 2560x1440@180 Hz and fails on any capture error. When the allocated readback
staging memory is cached, it also requires fewer missed vblanks than captures.
The persistent-stream cases require at least 60/30 fps with reused buffers at
1440p/4K, bound the 95th-percentile latency, and allow at most 5% missed
presentation slots. `VELA_CAPTURE_TEST_REFRESH_HZ` selects the minimum desktop
refresh (minimum 60, default 180). Each stream gets at least two presentation
slots per target capture per client. Intel uses a 60 Hz baseline, raised to
120 Hz for the single-client 1440p stream's 60 fps floor: 180 Hz 4K
composition/readback exceeds the shared iGPU engine's budget.
AMD retains the 180 Hz workload and the same assertions. Pixel, ownership,
cancellation and queue-limit tests still run on every GPU. Coverage builds
and hosts using `VELA_TEST_TIME_SCALE>1` report capture metrics and check
successful repeated completion without imposing throughput floors, including
the animation-capture case.
GPUs that fall back to uncached staging must still capture successfully, but
cannot be expected to meet this performance target. The compositor logs
`Vulkan readback staging: uncached fallback` when this happens; historically,
each uncached capture cost about three missed vblanks on the tested AMD GPU.

`tests/functional/test_resources.py` runs both GPU and CPU synchronization
under a 1024-descriptor limit, renders 1200 frames after warm-up, and checks
the compositor's actual FD and sync_file counts for bounded growth. Its
supervisor tests stop the compositor with SIGSTOP to verify that resource
records continue in the session log before resuming it, check that an idle
session stays quiet without high-frequency wakeups, and confirm that buffered
samples flush chronologically on a crash and, followed by a fresh `state=T`
sample, when a stopped compositor does not answer SIGTERM or SIGINT within the
one-second grace. The CPU-only tests
also check interrupted fence waits, closing ownership, 2048 wait/close cycles,
driver policy, adaptive monitor gating/ring flushing, the record format and
read-only process sampling. Hosted CI cannot establish
NVIDIA driver correctness; the GPU scenarios must also run on affected hardware.

Reporter fixtures cover complete logs above the former 2 MiB cap, preserving
startup and final errors in oversized logs, refreshing evidence after live
recording, rotation, historical descriptor records and matching retained logs
to their incident boot. An unknown boot must never become current-boot evidence.

Private D-Bus buses (the shell's session bus, the polkit tests' system bus)
come from `PrivateBus` in `tests/functional/harness.py`. They have no service
directories, so a call to a name nobody owns fails at once instead of
starting the host's service: the session bus's defaults would start the
desktop portal and the secret service, with the bus's environment, and so
connected to the session the tests run in. The bus runs without the host's
`WAYLAND_DISPLAY`, `DISPLAY` and `WAYLAND_SOCKET`, with its own
`XDG_RUNTIME_DIR`, in its own process group, which its cleanup stops whole
(SIGTERM, then SIGKILL), also after a failed test or setup. A program that
leaves the group itself (`setsid`) is not followed.

`tests/functional/test_shell.py` and its `test_shell_*.py` siblings run the actual Qt shell with a private D-Bus
session and isolated configuration, using threaded Vulkan rendering, CPU
compositor synchronization and a 100 Hz output. The custom shortcut test checks
that the shell renders with Vulkan while the launched process inherits the original
Qt backend settings. The suite checks repeated Super
toggles, reopening during the close animation, and the Wayland trace of each
reopening: within 10 s Start gets a new layer role on its kept surface,
configured and ACKed before the first buffer, with its blur region sent again;
Quick Settings, Notification Center and clipboard reopen the same way. Kept,
Start and Quick Settings still open on the display in use: on another display
on a new surface, with the old one destroyed. After 10 s hidden, a panel destroys its surface and releases its graphics
([shell graphics memory](shell-graphics-memory.md)). Quick Settings, Notification Center and clipboard
repeat Start's toggles; all four turn back when reopened during their exit,
with the window never unmapped, and close on a click in their shadow's room
but not on their own background. Between pages Quick Settings resizes its
window exactly twice while its panel animates (docs/visual-coherence.md §6.9,
§6.10). Run, Properties and the clipboard leave in `normal` (450 ms at 300%),
the desktop menu and Task View at once. `PanelBlur`, on a private striped
wallpaper, finds blur behind every row of Quick Settings, Start and the
clipboard in every captured frame of their entrance, also below where they
rest, and behind every column of the Notification Center sliding in from the
right; at rest the blur region is the panels only and their shadow isn't
blurred. A fake shell or `vela-panel` cannot exercise this Qt lifecycle.
Selection and snipping tests cover all eight transforms, 100%, 125% and 150%
scales, and outputs above, below, left and right in eight representative cases.
Additional snips cover odd 1367x769 dimensions at 125% and 4K at 200%.
A held virtual pointer grows
and shrinks the desktop band, then releases it; only the expected upright
rectangle may change, with exact unzoomed bounds. The 2x magnifier allows only
the three-pixel Catmull-Rom footprint at its top/left edges. A fixed private SVG
gradient avoids dependence on the installed wallpaper or theme image.
Both Print and Super+Shift+S must map overlays on every
output and save exactly the selected pixels to an isolated Pictures directory.
Odd logical selection endpoints at 125% and 150% scale additionally verify that
the crop rounds its two physical edges independently, rather than rounding
origin and width separately.
Qt PNG filters are decoded before comparison. Captures with the wlroots cursor
independently anchor image coordinates to the pointer position and shape, so
opposite errors in capture and scene rotation cannot cancel each other. A zoomed
portrait case checks that the magnifier preserves cursor/selection alignment.
The default Qt sessions use CPU synchronization; set `VELA_QT_SYNC_FILE=1` to
repeat them with GPU fence synchronization (the renderer remains Vulkan).
Coverage is sampled rather than an exhaustive product of every transform,
scale, resolution, layout, refresh rate and client buffer transform. These tests
do not measure sustained frame-drop rates or exercise DRM hardware cursor
planes, HDR/color-management combinations or every Intel/NVIDIA driver. The
physical-monitor smoke test complements the headless GPU scenarios.
The desktop tests assert the selection band's rendering; icon selection/drag
state on a portrait primary output still needs a dedicated UI scenario. Snipping
currently verifies rectangular crops; window/full-screen modes, cancellation,
pending-capture timeouts and screen removal during a snip need separate cases.
These tests do not establish that a driver-specific protocol error is fixed
on NVIDIA; they enforce the observable lifecycle and animation contracts.
Reporter fixtures separately check protocol errors and shell restarts without
descriptor exhaustion, including removing derived summaries during review.

`sharpness-cpu` repeats the pixel comparison at all five scales with
`VELA_SYNC_FILE=0` (`run.py --sharpness --sync-file=0`: an argument, since
the isolated environment keeps no `VELA_SYNC_FILE` of the host's), so CPU
compatibility must preserve exactly the same pixels; it fails if the
compositor's log doesn't confirm CPU synchronization.
Both sharpness suites honor `VELA_BUILD`, including build paths with spaces,
and fail immediately if an executable is missing.

## Icon cache budget

The title bars' icon cache keeps at most `VELA_ICON_CACHE_BUDGET` entries
and evicts the least recently used
([allocation policy](memory-allocation-policy.md#aggregate-growth)).
`compositor.icon-cache` (CPU) checks the cache on its own, against a model;
`compositor.icons` (CPU) checks it through `vela_icons_app` on an icon theme
the test writes, including a held icon whose entry is evicted (the cases
that draw an icon need librsvg). `functional-decorations` (GPU) has a
client cycle through 600 app ids with `vela-pattern --cycle-app-ids`.

For window icons (#446), `compositor.x11-icon` checks the property parser
and `compositor.window-icon` checks pixel conversion, limits and deferred
commits. The `WindowIcon` cases in `functional-shell-taskbar` compare the
title bar and taskbar pixels of real Wayland and X11 test windows before
and after an icon change or reset. They also cover per-window grouping,
shell restart, launcher priority and Steam artwork without a shortcut.

## Fuzzing

`fuzz/` holds libFuzzer targets for parsers of bytes Vela doesn't control:

| Target | Parser | Input |
| --- | --- | --- |
| `config` | `vela_config_read` (`compositor/src/config.c`) | `vela.conf` |
| `ini` | `vela_ini_read`, `vela_desktop_conf_read` | `.desktop` files of installed apps, `desktop.conf` |
| `ddc` | `vela_ddc_parse_reply`, `vela_ddc_parse_request` | DDC/CI bytes from a monitor |
| `command` | `vela_command_next_line`, `vela_command_parse_line` (`compositor/src/command_parse.c`) | IPC lines on the compositor command socket |
| `icons` | `vela_icon_theme_dirs_read`, `vela_icon_theme_chain_build`, `vela_icon_png_size_acceptable` (`compositor/src/icon_theme.c`) | Icon theme `index.theme`, PNG `IHDR` headers, client `app_id`s |
| `notifications` | `sanitizeNotificationBody`, `decodeNotificationImage` (`shell/src/notification_parse.cpp`) | D-Bus notification markup and raw `image-data` payloads |
| `themefile` | `vela::themes::read`, `taskbarLayout`, `blurLook` (`common/src/themefile.h`) | Theme and surface-style `.conf` files |
| `calculator` | `Calculator::looksLikeCalculation`, `Calculator::evaluate` (`shell/src/calculator.cpp`) | Start search arithmetic and unit-conversion queries |

Each target also checks properties, not only crashes. For example, a DDC
reply that parses re-encodes to one that parses the same, sanitized
notification markup keeps only allowlisted tags with balanced links inside the
character bound, and parsed IPC/theme values stay finite and in range. ctest
replays each target over `fuzz/corpus/<target>` plus 5,000 seeded inputs
(`fuzz-replay.<target>`, any compiler), so the sanitizer CI covers both native
and Qt targets too.
Run the file-based targets from a writable working directory you control,
with no control characters (such as tabs) in its path.
They create a private fixture directory there and remove it on normal exit.
For a libFuzzer run:

```sh
sh fuzz/build.sh build-fuzz        # Clang with libFuzzer; no wlroots needed (Qt6 Core/Gui for shell targets)
build-fuzz/vela-fuzz-config -max_total_time=60 fuzz/corpus/config
```

`-DVELA_BUILD_FUZZERS=ON` builds the same binaries with CMake when using
Clang and `VELA_BUILD_COMPOSITOR=ON` / `VELA_BUILD_SHELL=ON`.
The [fuzzing workflow](../.github/workflows/fuzz.yml) runs each target for a
minute on PRs that touch these parsers and for ten minutes every night.
Two runners each build and run four targets in parallel. Each worker builds
its own binary once and uses a private copy of that target's corpus.
Only the runner with the three Qt targets needs Qt. The fourth worker on
that runner checks DDC. A build failure or crash fails the group after the
other targets finish. The group's artifact contains per-target logs and
reproducers. Add a crash's reproducer to the target's corpus with the fix.

Use `sh fuzz/build.sh build-fuzz config` for one parser or
`bash fuzz/ci.sh build-fuzz-native 60 config ini command icons` to exercise
the native group with a fresh output directory.

## Frame-path allocations

The frame path draws without allocating once warmed
([allocation policy](memory-allocation-policy.md#7-the-frame-path)). Two tests
count the calls to Vela's allocation helpers through
`compositor/tests/alloc_count.c`, linked with `-Wl,--wrap`:

- `compositor.frame-path` (CPU, also in hosted CI) runs the production
  `pass.c`, `renderer.c` and `texture.c` with Vulkan stubbed. libvulkan is
  not linked: an entry point without its stub fails at link time.
- `functional-frame-path` (GPU) runs `vela-compositor-alloc-count`, the
  compositor built from the same objects with the counter, which appends
  every allocation's file and line to the descriptor named by
  `VELA_TEST_ALLOC_LOG_FD`, opened by the test and inherited by the
  compositor (the counter opens no file itself). The test reads the log over
  a window of frames and fails on any site it does not name.

The counted compositor also answers "what allocates here?" in other
scenarios: open a log file for appending, start
`Session(binary="vela-compositor-alloc-count",
env={"VELA_TEST_ALLOC_LOG_FD": str(fd)}, pass_fds=(fd,))`, then read the log.

## Upload staging and image limits

Shared-memory uploads are copied in pieces under a byte budget, deferred
over frames when they don't fit, and client buffers above the device's
image limits are refused
([allocation policy](memory-allocation-policy.md#6-external-sizes)):

- `compositor.upload-staging` (CPU, also in hosted CI) runs the production
  `renderer.c`, `texture.c` and `pass.c` on a fake Vulkan device that keeps
  images and buffers in memory and runs the recorded copies and draws when
  its timeline reaches them; every draw must read a whole committed buffer.
  The budget is the production code with smaller numbers. It is linked with
  the allocation counter, like `compositor.frame-path`.
- `functional-uploads` (GPU) uses `tools/vela-bigbuffer`, a client with
  buffers of any size (banded per version and per row band, scaled into a
  small window, or a linear dmabuf claiming any size), and checks the
  budget, the atomic switch frame by frame with `vela-screen-record`, the
  progress of one upload under a client committing above the budget every
  frame, and the limits the compositor logs at startup, with Vulkan
  validation on.

## Vulkan validation and renderer diagnosis

For renderer work, run relevant scenarios with Vulkan validation enabled:

```sh
VELA_VULKAN_VALIDATION=1 ctest --test-dir build -R 'functional|sharpness' --output-on-failure
```

For functional sessions, the harness also requires the requested validation
layers to be enabled and fails on logged Vulkan validation errors, including
errors emitted during compositor shutdown.

Additional rendering switches such as `VELA_DEBUG_DAMAGE`, `VELA_DEBUG_SYNC`, `VELA_DEBUG_LINEAR` and `VELA_DEBUG_SCANOUT` are documented in [configuration.md](configuration.md).

## Qt unit test isolation

On `main` for Vela 0.3.0, a shared CMake helper keeps the same isolation
defaults for local and CI runs. Repeating environment lists in each module
made it easy to miss a setting. Setting them once for the entire CTest run
would also affect integration tests that need a display or a session bus.

Qt unit tests in `common/`, `shell/`, `settings/`, `explorer/` and `lock/` are
registered through `vela_add_qt_test(...)` in
[`cmake/VelaQtTest.cmake`](../cmake/VelaQtTest.cmake). Each test defaults to
`QT_QPA_PLATFORM=offscreen`, `QT_QPA_PLATFORMTHEME=generic` and
`PIPEWIRE_REMOTE=vela-nonexistent`. CTest unsets `QT_WAYLAND_RECONNECT` and
applies a 60 s timeout scaled by `VELA_TEST_TIMEOUT_SCALE`. Use `PLATFORM <name>`
or `INHERIT_PLATFORM` for another platform and `KEEP_PIPEWIRE` for a private
audio fixture.

Both D-Bus addresses default to a nonexistent socket. `PRIVATE_DBUS` starts
a private session bus and sets `VELA_TEST_PRIVATE_BUS=1` when
`dbus-run-session` is available. Otherwise the session bus stays disabled
and CTest clears the marker, even if the parent exported it.
`REQUIRE_PRIVATE_DBUS` omits the test when the launcher is unavailable.
The system bus stays disabled in either case.

CTest clears inherited `FLATPAK_USER_DIR` and `FLATPAK_SYSTEM_DIR` unless
the test explicitly overrides them. Tests that load the application
catalogue must also isolate the system installation in their own setup
so direct runs work too. Use a private `FLATPAK_SYSTEM_DIR`, clear
`FLATPAK_USER_DIR` and set private XDG data paths before loading the model.

Use `ISOLATE_XDG` for a test that writes settings or opens local sockets.
[`qt-test-xdg.sh`](../scripts/qt-test-xdg.sh) checks the executable and every
argument against the command registered by CMake. It rejects missing or
changed arguments before creating fresh mode-0700 directories
for `HOME`, `XDG_*_HOME`, `XDG_CONFIG_DIRS` and `XDG_RUNTIME_DIR` before
starting the test or its private bus. Explicit environment overrides take
precedence. A short random path under `/tmp` keeps Unix socket names within
the kernel limit and prevents concurrent runs from sharing locks or settings.
The launcher removes the tree when the child exits.

The CTest command includes the build-tree executable so
[`ci-lanes.py`](../scripts/ci-lanes.py) can classify it. The XDG launcher
runs outside [Memcheck](ci-lanes.md#stage-3-memcheck-per-lane). CMake
resolves directory symlinks when registering the launcher because Memcheck
compares its path literally. With an unresolved checkout alias, the test
passed under CTest but Memcheck omitted it.

For the 0.3.0 change, all 13 tests in
[`test_qt_test_cmake.py`](../scripts/tests/test_qt_test_cmake.py) passed,
including the host environment, opt-out and symlink cases. With the source
directory accessed through a symlink, Valgrind 3.25.1 ran both a minimal
isolated Qt test and `lock-drawing` with zero Memcheck defects.

## Continuous integration

GitHub Actions builds Vela and runs every test that does not require a real DRM/Vulkan device. The GPU-dependent suites remain registered in CTest but are reported as skipped on hosted runners.

The fast prerequisite job also runs the reporter evidence contracts before
building the desktop, including historical boot selection and log retention.

The Build workflow runs the package/updater contracts in a separate, fast job
before compiling Vela. The suite also runs through CTest in the Arch build, and
unittest discovery automatically includes new packaging test files.

That means CI protects compilation and CPU-only logic on every push, while the primary development workstation currently provides the repeated real-GPU validation.

A future hardware CI matrix would broaden driver and GPU coverage rather than introduce GPU testing from scratch.
