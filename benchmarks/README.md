# Vela benchmark P0 session checks

P0 checks whether a local machine can run isolated Vela and Plasma Wayland
sessions, acquire input and presentation evidence, and restore the machine
after normal exit, a worker crash or a hung benchmark session. It is an
instrument qualification tool. Its timing samples describe the test client
and the compositor protocol; they cannot establish optical latency,
whole-desktop performance, or a Vela/Plasma ranking.

## Preview and setup

Run these commands from the checkout. Previews do not change the host.

```sh
scripts/vela-bench setup --dry-run
scripts/vela-bench session-test --dry-run
scripts/vela-bench qualify --dry-run --target vela --target plasma
```

The standalone tool uses Python 3.11 or newer and systemd/logind on seat0.
Setup requires the Arch-style `system-login` PAM stack with `pam_systemd`.
It creates a locked, unprivileged `vela-benchmark` account with an owned,
disposable profile and two supervised systemd units. The installed launcher
and its sources are root-owned and hash-checked. Setup does not install
packages, change password authentication, or grant sudoers or polkit access.

```sh
sudo scripts/vela-bench setup
```

`sudo scripts/vela-bench setup` runs the checkout's Python code as root before
checking or refreshing the installed launcher. Run setup only from a trusted
checkout and native build directory that other users cannot modify.

For presentation, input and controlled display qualification, build and
install the four native tools. The input helper uses libevdev, and the desktop
adapter uses Qt 6 and KF6 Screen. Replace `build` with your configured build
directory.

```sh
cmake --build build --target vela-bench-probe vela-bench-input vela-bench-desktop vela-screen-dump
sudo scripts/vela-bench setup --tools-dir build/tools
```

Controlled runs need an active Plasma Login or SDDM Wayland greeter,
`powerprofilesctl` with a performance profile, and verified hardware brightness
control through an internal backlight or `ddcutil`. The Vela output adapter uses
`wlr-randr`. Input calibration and fault checks require `/dev/uinput`; the
worker requires access to the physical seat's evdev devices for input
isolation. Unavailable instruments and unsupported hardware stop the affected
run. The tool does not silently choose another display mode or capture backend.

Rerun setup after changing the checkout or rebuilding instruments. Setup
refreshes owned code and units while retaining the account, PAM configuration
and evidence. A partially interrupted owned update requires the same source
to resume. The installed recovery command can still run when the checkout
and the installed launcher differ.

## Run a pilot

Log out of personal graphical sessions and log in to a local, active TTY on
seat0. The display manager may remain at the login screen. Read the takeover
notice and type `START` to authorize the session changes.

```sh
sudo scripts/vela-bench session-test --target vela --target plasma
sudo scripts/vela-bench session-test --target vela --target plasma --calibrate
```

The basic pilot validates the full session and detached user manager under
the reserved UID. It checks a synthetic isolation fixture in both process trees
and refreshes the benchmark profile between desktops. `--probe` adds neutral
presentation controls with and without a fixed client CPU delay.
`--conditions` applies and verifies primary-only, native fixed-refresh,
scale-1 output, hardware brightness and performance power conditions.
`--calibrate` enables both flags and checks F24 delivery, capture off and on,
a known 40 ms client delay, and UID-wide CPU accounting during the control.
Capture evidence verifies coarse visible state without estimating frame-level
desktop motion.

Physical keyboard and pointer input is isolated while the pilot owns the
desktop. The worker monitors input hotplug and permits emergency recovery with
**Ctrl+Alt+Esc**. From an independent authorized console the printed
`systemctl stop` command cancels the supervised unit. Systemd invokes
restoration even after worker crash or expiry of its runtime deadline.

The coordinator writes `benchmark-results/pilot-RUN_ID/summary.json` and an
offline HTML report. `--output` chooses the parent directory. To export the
latest pilot again, pass a fresh parent directory with
`sudo scripts/vela-bench pilot-report --output NEW_PARENT` (re-export refuses
to overwrite an existing `pilot-RUN_ID` directory). Original evidence stays
under `/var/lib/vela-benchmark/pilots/`.

## Qualify P0

```sh
sudo scripts/vela-bench qualify --target vela --target plasma
```

One confirmation runs four independent pilots per target. Two fresh-profile
calibrations establish A/A repeatability. A deliberate worker crash and a hung
reserved UID then exercise PID 1 recovery, including uinput cleanup. Each
pilot retains its own evidence. The qualification stops on the first failed
acceptance, cancellation or restoration error. The root-owned
`/var/lib/vela-benchmark/qualifications/RUN_ID/summary.json` references the
pilot IDs and records the checks and final result. Skip-free fixture tests
and private compositor tests complement a physical TTY qualification.

After an interrupted or failed restoration, run
`sudo scripts/vela-bench recover` from the local TTY before starting another
pilot. Recovery verifies configuration and monitor identities, including when
the greeter already has its original settings. An eligible native KScreen
rejection can trigger one recorded greeter restart. Recovery preserves
evidence of any unsuccessful attempt.

```sh
sudo scripts/vela-bench uninstall
```

Uninstall removes the owned setup resources after verifying that the account
is idle and restoration has completed. It retains pilot and qualification
evidence and exported reports.
