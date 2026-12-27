# Updates

Design of Vela's updates in the desktop: Settings > System > Updates, the
background check and the notification, on top of the release channels of
[release-channels.md](release-channels.md). It was a 0.1 release blocker in
the [roadmap](roadmap.md). This document came before the code: the decisions
were made here, and the code follows them. Configurable check intervals
(#190) and recipe previews (#247) came after 0.1.

> **Status:** Implemented. **Checked:** 20 November 2026, `215337ef`.
>
> **Remaining:** nothing. Stages U0–U7, including real updates on real systems, are in §11.

## 1. What there was before (October 2026)

- **`vela-update`** (`packaging/vela-update`) updates Vela from the command
  line. The installed package picks the channel: `vela` is Beta, `vela-git`
  (or nothing) is Experimental.
  - Beta (`packaging/vela-update-beta`) installs the newest signed `v0.x.y`
    release. `--check --json` prints a schema-versioned status (v1).
  - Experimental fetches a Git mirror, then downloads a signed package for
    that commit or builds one, and installs it. `--check` prints only text.
- **PR #133** (Lowell137) added a first Updates page: Settings runs
  `vela-update --check`, reads its text, and opens a terminal to install.
  It came before the channels; this design supersedes it and keeps its
  good parts (the terminal, what's new, the source).

Problems this design fixes:

1. `--check` exits with 1 both when Vela is up to date and when the check
   fails: a caller cannot tell them apart.
2. Experimental has no machine-readable output, and the page would have to
   read log lines.
3. Nothing checks while Settings is closed, so nobody learns that an update
   exists. The roadmap requires a notification.
4. An update started from the command line is invisible to the desktop, and
   the desktop cannot tell how an update it started ended.
5. On Arch, `pacman -Q vela` also answers for `vela-git`, which provides
   `vela`: an Experimental installation was taken for Beta, and
   `vela-update` without `--channel` went to the Beta channel. Packages are
   now matched by their own name.

## 2. Goals

1. **One source of truth.** `vela-update` stays the only code that knows
   how to check, verify and install. The rest of Vela runs it and reads
   what it reports, never its log lines.
2. **The user learns about updates without looking.** One notification per
   new version, never repeated, never on a metered connection.
3. **The password goes where the user can see what asks for it.** The
   update always runs in a terminal: the package manager asks for the
   password there, and the build and its errors stay readable.
4. **Updates from anywhere are seen.** One started from a terminal by hand
   shows in Settings like one started from Settings.
5. **Nothing gets stuck.** Every check and every update ends as done,
   failed (with a reason in plain words) or cancelled, also when the
   terminal is closed or the script is killed.
6. **It can be tested without a network or a package manager.**

## 3. Scope

In 0.1:

- the Updates page: state, last check, what's new, install, channel, the
  Experimental advanced options;
- automatic checks (on by default) and the notification;
- "Sign out to finish" after an update;
- the `vela-update` changes of §5.

Not in 0.1: installing without a terminal, automatic installation, pausing
updates, update history and rollback from the page (see the
[rollback instructions](installation.md#integrity-of-downloaded-packages)),
a "Terminal" entry in Default apps.

## 4. Decisions taken

| Question | Decision | Why |
|---|---|---|
| Where the logic lives | a session daemon, `vela-update-daemon`, serving `org.vela.Updates` | checks run while Settings is closed; one owner for state, schedule and the running update |
| How the daemon is started | by the compositor, supervised, like `vela-bluetooth` | it lives exactly as long as the session; no unit files to install |
| Install | always in a terminal | the password prompt and the build output are visible; no privileged helper to audit |
| Which terminal | the one Win+Enter opens ([keyboard](keyboard.md#11-the-terminal)): the choice in Settings, `VELA_TERMINAL`, then the system default through `xdg-terminal-exec` | the freedesktop proposal, packaged by Arch, Fedora and Ubuntu, with the user's choice first |
| How the desktop follows an update | state files written by `vela-update` itself (§5.3) | they work for updates started by hand too, and survive the terminal |
| JSON in C | `sd-json` from libsystemd (257 or later) | already a dependency; no new library |
| Who notifies | the shell, when the daemon says so (§6.4) | notification texts are translated with Qt; the daemon has no translations |
| What's new | Experimental: the commits; Beta: the release texts | commit subjects mean something only on the development channel |

## 5. `vela-update`

### 5.1 `--check --json`, schema 2

Both channels print the same object. Schema 1 (Beta only) has no caller
outside this repository yet, so it is replaced, not kept beside 2.

```json
{
  "schema_version": 2,
  "channel": "beta",
  "status": "update-available",
  "installed_package": "vela",
  "installed_version": "0.1.10-1",
  "version": "0.1.11",
  "tag": "v0.1.11",
  "commit": "<40 hex>",
  "source": "https://github.com/vela-desktop/vela",
  "changes": [],
  "changes_total": 0,
  "notes": [{ "version": "0.1.11", "text": "..." }],
  "checked_at": 1793289600,
  "error": null
}
```

- `status`: `up-to-date`, `update-available`, `downgrade-available`
  (Beta: the installed release is newer than the newest published one),
  `not-installed` (no Vela package: a development build), or `error`.
- `installed_package`: `vela`, `vela-git` or empty, whatever the channel
  checked: a channel transition shows what will be replaced.
- `version`: Beta, the release; Experimental, the project version at that
  commit (`VELA_VERSION` in `packaging/versions.conf`; `project(VERSION)`
  in `CMakeLists.txt` for revisions from before that file). `tag` is empty for Experimental.
- `changes`: Experimental only, `[{commit, summary}]`, newest first, at
  most 100; `changes_total` counts them all. Empty when the installed
  commit is not an ancestor of the new one (another branch).
- `notes`: Beta only, the text of every release newer than the installed
  one up to the target, newest first, at most 20 and 64 KiB each.
- `error`: `{code, message}` when `status` is `error` (§5.4).

Exit codes with `--json`: **0** when the check completed, whatever it
found; **1** when it failed (the JSON then has `status: "error"`); **2**
for wrong arguments (no JSON). Without `--json` the human output and its
exit codes stay as they are, for existing scripts.

With `--json`, stdout carries only the JSON; everything else goes to
stderr.

### 5.2 Phases

An install goes through `resolving` (fetch, select the revision),
`downloading`, `verifying`, `building`, `installing` (the package manager,
which may ask for the password). Beta skips `building`. Arch's local build
installs from makepkg, so it goes from `building` straight to the end.

### Package recipes shown during installation

When installing (not during `--check`), `vela-update` prints the relevant
packaging recipe **before** downloading/installing a prebuilt package or
starting a local build. It identifies the selected Git commit, so the recipe
matches the source revision chosen by `--branch`, `--commit`, or the Beta
release tag:

- **Arch/CachyOS**: `packaging/arch/PKGBUILD` on Experimental;
  `packaging/arch/PKGBUILD.beta` on Beta.
- **Fedora**: `packaging/fedora/vela.spec` on both channels.
- **Ubuntu 26.10**: `packaging/ubuntu/build-depends` and the DEB/CPack
  section of `CMakeLists.txt`. Ubuntu packages are built with CPack,
  not with a Debian `debian/rules` recipe.

Experimental reads from its cached Git mirror at the resolved commit. Beta
retrieves the recipe directly from GitHub using the resolved release commit,
so failure to retrieve this **informational** display does not block an
otherwise valid signed update. Printing a recipe does **not** authenticate
prebuilt binaries: checksum and Sigstore provenance verification remain
mandatory, independent steps. Automatic checks and `--check --json` never
print recipes; JSON stdout stays machine-readable.

For interactive installs with `less` available, the selected recipe opens in a
**read-only pager**, not in Vim or the user's `$EDITOR`. The updater displays
instructions before opening it and in the pager's status line: scroll with
arrow keys or PageUp/PageDown, then press **q** to close the preview and
continue the update. The viewer runs in `LESSSECURE` mode (no shell escapes).
For non-interactive runs, or if `less` is unavailable, the recipe is printed
directly as before without waiting for input. No pager is opened for checks.

### Parallel jobs for local builds

Experimental local builds use the same number of parallel compile jobs on
every distribution. `--jobs N` (1 to 9999) sets it. Otherwise `vela-update`
uses one job per CPU reported by `nproc` and at most one job per GiB of
available memory above 2 GiB. `nproc` counts CPU affinity and, in coreutils
9.12 at least, cgroup CPU quotas. The updater ignores `OMP_NUM_THREADS` and
`OMP_THREAD_LIMIT`, which `nproc` would otherwise obey. Available memory is
`MemAvailable`, or the headroom under the tightest cgroup v2 `memory.max` if
that is smaller, counting inactive file cache as free. That limit applies in
containers and with systemd's `MemoryMax`, and `/proc/meminfo` does not show
it. If the available memory is unknown, the updater uses at most two jobs.
Since 0.3 a supervised run takes the smaller of the automatic job counts
calculated before entering the update scope and just before building.
The scope can have more CPU time or memory than the launching terminal,
or less. An explicit `--jobs` still wins. The build output states the
number, and after a failed build the updater suggests half of it.

The number reaches the build tool directly:

- **Arch**: `CMAKE_BUILD_PARALLEL_LEVEL`, which takes precedence over `MAKEFLAGS`
  in `cmake --build`. makepkg keeps `MAKEFLAGS` from the environment only
  if its configuration does not set it. Before this change, the updater
  exported only `MAKEFLAGS`, and only with `--jobs`. Stock Arch, whose
  makepkg.conf leaves it unset, then built with one job by default. Where
  makepkg.conf sets it, as on CachyOS, that value overrode `--jobs`. Every
  PKGBUILD revision so far builds with `cmake --build`, so older selected
  revisions follow the same value.
- **Fedora**: `RPM_BUILD_NCPUS`, which `%cmake_build` passes to
  `cmake --build` as `-j` (checked with rpm 6.1).
- **Ubuntu**: `cmake --build --parallel`. The default used to be two jobs.

Running makepkg or rpmbuild directly still follows the distribution's
configuration and the user's: the PKGBUILDs and the RPM spec set no job count.
The updater's value takes precedence over makepkg.conf because a `MAKEFLAGS`
value written for other packages does not account for Vela's memory use. It
also replaces `MAKEFLAGS` and `CMAKE_BUILD_PARALLEL_LEVEL` from the user's
environment. `--jobs` remains the user's override. An alternative was to keep
makepkg.conf's value when it sets one. That requires the updater to parse
makepkg.conf, and the result would still lack a memory limit.

The memory limit comes from a measurement made in December 2026 with GCC 16.2,
RelWithDebInfo (`-O2 -g`) and 16 jobs. The largest translation unit,
`shell/src/main.cpp`, peaked at 986 MiB RSS. The 90th percentile was 644 MiB
and the largest link was 179 MiB. Link-time optimization, enabled by default in
Arch's makepkg.conf, runs its own parallel link jobs that this limit does not
cover. Issue #401 describes the serial build on stock Arch.

### CPUs below x86-64-v3

The packages of both channels are x86-64-v3 binaries, the baseline Vela
supports ([hardware](hardware.md#cpu-baseline-x86-64-v3)). An older CPU can't
run them, but can compile Vela for itself. `vela-update` reads the CPU's
features with `vela-cpu-check`, the same helper the session runs at login. If
any logical CPU lacks x86-64-v3:

- **Experimental** never offers or downloads a package. Before it shows the
  recipe or installs any build dependency, it warns that the architecture is
  old and not supported, lists the missing features, says that Vela may not
  run at full performance and asks whether to continue. Enter accepts. A no,
  or a terminal closed without an answer, is recorded as `cancelled`. After a
  yes it builds for `x86-64-v2` if the CPU has it, otherwise for `x86-64`. It
  asks at every update.
- Setting `VELA_CPU_TARGET` accepts in advance: the warning is printed without
  the question. Without a terminal this is the only way to continue, and
  otherwise the update ends as `unsupported`. A target of `x86-64-v2`, `v3` or
  `v4` that the CPU lacks is refused before building.
- A selected revision whose session accepts only x86-64-v3 is refused too: it
  would compile and then not start at login.
- **Beta** never compiles, so an install ends as `unsupported` before
  downloading and links to how to compile Vela.

`--check` never asks and still reports new versions. If the installed revision
is current but came as an x86-64-v3 package, the updater can't tell from its
version: it suggests `--force`, which compiles it for the CPU. If the CPU's
features can't be read, nothing changes and the session's check decides.

Publishing x86-64-v2 packages was the alternative (#502). It would double the
package builds and suggest support for hardware nobody tests Vela on. Building
without asking would hide the same fact until something fails.

### Build dependencies of local builds

A local build installs only what the selected revision's recipe declares:
makepkg `--syncdeps` for the PKGBUILD's `depends` and `makedepends`, `dnf
builddep` for the spec's `BuildRequires`, and `packaging/ubuntu/build-depends`
on Ubuntu. The recipe is therefore the whole list. A package that the build
needs but the recipe omits breaks the update only on systems that lack it.
Fedora ships `qt6waylandclient_metatypes.json` in `qt6-qtbase-private-devel`,
and the spec lost that package with the private Qt imports in #395 (#426).

CI's package jobs follow the same rule, so the omission fails in CI first.
Before building a package, each job installs only what the recipe can't
declare: Git for checkout, the package tools, ccache, and Ninja on Arch,
where CI picks the generator. The Ubuntu job builds the DEB with
`VELA_BUILD_TOOLS=OFF`, as `vela-update` does, and only afterwards installs
the packages that its tests need, such as `qt6-base-private-dev`. The
alternative was to keep hand-written lists in the workflows and compare them
with the recipes. That still lets a package from a CI-only list mask a gap,
as it did here. `packaging/tests/test_ci_workflows.py` rejects a package
job that skips the recipe's installer, or that installs anything else
except those tools before the package is built.

### 5.3 State files

In `${XDG_STATE_HOME:-~/.local/state}/vela-update/`, always written, by a
check or an install, from Settings or by hand; each one replaced with a
rename, never written in place:

| File | Written | Content |
|---|---|---|
| `run.json` | while a check or an install runs; removed at its end | `action` (`check`, `install`), `channel`, `phase`, `pid`, `start_time` (the process's start time in clock ticks, from `/proc/PID/stat`), `started_at` |
| `check.json` | at the end of every check | the §5.1 object |
| `install.json` | at the end of every install | `channel`, `result` (`success`, `failed`, `cancelled`), `error`, `installed_version`, `finished_at` |

If `run.json` names a process that no longer exists (the PID is gone, or
its start time differs), that run was killed without its exit trap: the
daemon treats it as `cancelled`.

The files are written by a small helper, `vela-update-state` (Python, in
libexec next to `verify-attestation.py`), so that both scripts produce the
same JSON and none of it is built by hand in shell.

### 5.4 Errors

Every failure goes through one function that prints the message, records
a stable code and exits. An unexpected exit (a command failing under
`set -e`) is recorded as `failed`; a signal as `cancelled`.

| Code | Meaning |
|---|---|
| `busy` | another `vela-update` holds the lock |
| `unsupported` | distribution, release or CPU not supported |
| `missing-tool` | a required program is missing (cosign, rpmbuild, flock...) |
| `network` | the repository or GitHub could not be reached |
| `rate-limited` | GitHub refused with 403 or 429 |
| `not-found` | no such revision, branch or Beta release |
| `downgrade-refused` | Beta would go back without `--tag` |
| `verification-failed` | checksum or signed provenance rejected |
| `build-failed` | the local build failed |
| `install-failed` | the package manager failed or was refused |
| `cancelled` | interrupted (Ctrl+C, the terminal closed), or the user answered no on an unsupported CPU |
| `failed` | anything else |

The page translates the codes; the message is shown under them.

## 6. `vela-update-daemon`

C17 with sd-bus, sd-event and sd-json, like `vela-bluetooth`. Installed
in libexec. The compositor starts it in the real (DRM) session and restarts
it if it crashes; `VELA_UPDATE_DAEMON` names another command, `0` none.
Exit code 2: another instance owns the name.

### 6.1 What it knows

- The last check, from `check.json` (also after a restart).
- The running check or install, from `run.json`, followed with inotify on
  the state directory.
- The last install, from `install.json`.
- Whether the session must be restarted: the running compositor's
  executable was replaced (`/proc/PID/exe` ends in ` (deleted)`), which is
  what a package upgrade does. Walking up from the daemon's parent finds
  the compositor.
- `update-check=yes|no` in `vela.conf` (automatic checks, default yes).
- The last version announced (§6.4), in `announced` in the state
  directory.

### 6.2 Checking

The daemon runs `vela-update --check --json` and reads stdout (at most 1
MiB). Outcomes are taken in the order they come, from that output or from
a new `check.json` (a check run by hand); `check.json` is taken again only
when its atomic replacement changes the file identity (device, inode and
nanosecond modification time). `checked_at` is only a user-facing timestamp:
two checks may finish in the same second. An old report must not hide an
outcome that never reached the file (`busy`, or no report at all). A failed check keeps the
last completed one shown, with the failure beside it. A check never
starts while another check or an install runs, from anyone. A check
taking more than 15 minutes is stopped (SIGTERM, then SIGKILL) together
with everything it started: the check runs in a process group of its own,
and a child holding its output (a stalled `git fetch`) would otherwise keep
it going. `vela-update` also makes Git give up on a transfer slower than
1 KB/s for a minute (`GIT_HTTP_LOW_SPEED_LIMIT` and `GIT_HTTP_LOW_SPEED_TIME`,
when not already set), which ends as a `network` error.

Automatic checks:

- the first 10 minutes after the daemon starts, or the configured interval
  after the last check if that is later;
- then every 6, 12, 24 (default), 48 or 168 hours, as selected in Settings;
  stored as `update-check-interval` in `vela.conf` and rescheduled immediately
  when changed, including across restarts. The timer uses the suspend-aware
  monotonic clock; the displayed wall-clock deadline is refreshed after
  discontinuous system-clock changes;
- skipped while NetworkManager says the connection is metered (`Metered`
  is yes or guess-yes) or not fully connected (`Connectivity` below
  full, including the unknown state `0`); retried as soon as that changes.
  Without NetworkManager, always allowed.
- after a `network` or `rate-limited` error, retried after 1, 2, 4... hours,
  at most 24.

After the daemon's own check, the next one is timed on the monotonic
clock; only the first after the start uses the dates in the reports, and
a date in the future waits one interval at most. A wrong clock never
makes checks run back to back.

### 6.3 Installing

`Install(options)` opens the terminal with:

```sh
sh -c 'vela-update "$@"; s=$?; echo; [ $s = 0 ] || echo "vela-update failed ($s)"; printf "Press Enter to close. "; read -r _' sh [options]
```

The daemon then waits for `run.json`. If no run starts within 60 seconds,
it reports that the terminal did not start the update (`terminal`), and
the page shows it. From then on, an update started here and one started by
hand look the same.

Since 0.3 both channels in a Vela session use an unprivileged
[supervisor](../packaging/vela-update-supervisor). After the recipe preview,
it moves the script and a child subreaper into one transient user scope.
It waits for the compositor to acknowledge a suspend-only request before
the script can install dependencies, build or install. A committed sleep
delays the start. A failure to acquire protection is reported in the
terminal. Checks and the preview itself hold no request.

The supervisor stays outside the scope and owns the only connection.
Both it and the worker become subreapers after the recipe preview, before
the script can start the transaction. This excludes persistent helpers
that detached during the initial Git fetch. The worker waits for the
script and any orphaned descendants, including an elevated installer
that changes cgroup. If the worker dies, the supervisor adopts those
processes and waits for them even when scope creation failed. It also
checks the scope for remaining processes. Watching only the terminal or
the final install command would miss the build and its dependencies.

The user manager can reject a scope while still returning an empty
inventory. Before requesting permission to start, the worker and supervisor
each take a shared record lock on a per-display file in the user's runtime
directory. They open it after forking the script and keep their locks
through cleanup. The [shell](../shell/src/updatescope.cpp) checks both
the session's scopes and the live locks before authorizing idle suspend,
including after a restart. It watches for acquisition and the last
writer closing the file, so even if the supervisor dies the final
worker's exit restarts the full suspend interval. The empty file remains
available for reuse. An unreadable inventory or lock prevents automatic
suspend.

The [offline tests](../packaging/tests/test_update_supervisor.py) simulate
scope creation and the three package managers. They exercise cancellation,
changes to build limits, a detached Git helper, a surviving descendant
and loss of either supervisor or worker after scope rejection. The
[shell test](../tests/updates/scope.cpp) covers a restart and overlapping
workers with an empty inventory. Real elevation
and cgroup membership still need verification on disposable systems.

After a successful install the last check describes the update just
installed: the daemon checks again once the run has ended, so the page
does not offer it a second time. A new `install.json` is told apart by
its file identity, like `check.json`: two installs can end in the same
second. Not after a failure.

Options (all optional): `channel` (`beta`, `experimental`: a transition
when it differs from the installed package), `branch`, `commit`, `source`
(Experimental only), `tag` (Beta only, to go back to an older release).
They are checked like the script checks them, so mistakes come back at
once as `InvalidArgs`.

### 6.4 Announcing

`Announce` is the commit of the update to tell the user about: set when a
check finds an update whose commit is not the one in `announced`, cleared
once announced. The shell notifies and calls `Announced(commit)`; opening
the Updates page also counts. An update is announced once, also across
sessions.

After a successful install, `NeedsRelogin` becomes true and the shell
notifies once: "Sign out to finish updating".

## 7. `org.vela.Updates`

Object `/org/vela/Updates`, interface `org.vela.Updates`, on the session
bus. Properties change with `PropertiesChanged`.

| Property | Type | |
|---|---|---|
| `Activity` | s | `idle`, `checking`, `starting` (terminal opened, the script not yet running), `installing` |
| `Phase` | s | §5.2, while installing |
| `Status` | s | the last check's `status`, or `unknown` |
| `Channel` | s | the last check's channel |
| `InstalledPackage`, `InstalledVersion` | s | |
| `Version`, `Tag`, `Commit` | s | the update found |
| `Changes` | a(ss) | commit, summary |
| `ChangesTotal` | u | |
| `Notes` | a(ss) | version, text |
| `Source` | s | Experimental's source (`updates.conf`), or the default |
| `LastCheck` | x | Unix time, 0 if never |
| `CheckInterval` | u | Configured interval in hours (`6`, `12`, `24`, `48`, `168`) |
| `NextCheck` | x | Unix time of the daemon's scheduled next automatic check, or 0 when none |
| `WaitingForNetwork` | b | An automatic check is due but blocked by network policy |
| `Error` | (ss) | the last check's code and message, or empty |
| `InstallResult` | s | the last install's `result`, or empty |
| `InstallError` | (ss) | |
| `InstallFinished` | x | Unix time of the last install's end, 0 if none |
| `NeedsRelogin` | b | |
| `AutoCheck` | b | |
| `Announce` | s | §6.4 |

| Method | |
|---|---|
| `Check()` | starts a check; `Busy` if one or an install is running |
| `Install(a{sv} options)` | §6.3; `Busy`, `InvalidArgs`, `NoTerminal` |
| `SetAutoCheck(b)` | writes `vela.conf` |
| `SetCheckInterval(u hours)` | validates and stores the interval in `vela.conf`, reschedules the timer; invalid values return `InvalidArgs` |
| `Announced(s commit)` | §6.4 |

Errors are `org.vela.Updates.Error.*`: `NotAllowed`, `Busy`, `InvalidArgs`,
`NoTerminal`, `Failed`.

**Who may call:** reading needs the same user. Methods also need a caller
that is not sandboxed (a Flatpak, or a strict or devmode Snap): a sandboxed
app must not be able to open a terminal that asks for the user's password.
Classic snaps aren't sandboxed, so they and the programs they start, such
as a shell in the terminal of a classic-snap editor, may call. Any
unsandboxed process of the user can already run `vela-update` itself, so no
more is checked. The caller check is the one of `vela-bluetooth`
(docs/bluetooth.md §7.3), moved to a small shared library; the sandbox
detection is the compositor's (docs/security-model.md).

## 8. `common/updates`

`vela-updates-client`: a Qt client of `org.vela.Updates` for Settings and
the shell, like `vela-bluetooth-client`. Without the daemon `available` is
false and the page says the update service is not running.

It gives the daemon's properties as QML reads them: `changes` and `notes`
as lists of objects, `lastCheck` as a date, `checkError` and
`installError` as `{code, message, reason}` with the code in plain words.
The automatic checks switch shows what the user asked for at once, until
the daemon reports it. Refusals of `Check`, `Install` and `SetAutoCheck`
are in `error`, in plain words; those of `Announced`, which the user did
not ask for, only in the log.

## 9. UI

### 9.1 Settings > System > Updates

Top card, after Windows Update:

- the state in words: "You're up to date", "Vela 0.1.11 is available",
  "Checking for updates...", "Updating in the terminal: building",
  "Couldn't check for updates" with the reason, "Development build: not
  installed from a package";
- "Last checked: today, 10:24";
- the button: "Check for updates", or "Install now" (accent) when there is
  an update. When an update is already available, "Check again" remains
  beside "Install now" so users can refresh the offered commit and changes
  without installing the older result or waiting for the automatic timer.
  Both actions are disabled while busy;
- "Sign out to finish updating" when `NeedsRelogin`;
- the last check's failure, below the last completed check;
- the last install's failure, if it was the last thing that happened: no
  check ended after it (`InstallFinished`, `LastCheck`).

"What's new": Beta's release texts, or Experimental's commits (the first
10, then "and N more").

Options:

- **Check for updates automatically**, a switch: "Not on metered
  connections".
- **Automatic check frequency**: 6h, 12h, 24h, 48h, or 7 days.
- **Next automatic check**: the actual deadline reported by the daemon, or
  an explanation when NetworkManager blocks an already due check.
  Hidden while checking, installing, or when automatic checks are off.
- **Update channel**: Beta or Experimental. Changing it asks first: what
  the other channel is, that the package is replaced, that the version may
  go back, and that the update runs in a terminal. Confirming calls
  `Install({channel})`.
- **Advanced** (Experimental only, collapsed): source (repository or
  folder), branch or commit, "Install this revision".
- The installed version and channel.

Built with `VELA_BUILD_UPDATER=OFF`, for distributions where only the
system updates Vela (NixOS, whose packages are read-only and declared in
the system's configuration), the page has a single card: "Your system
manages Vela's updates". It isn't the warning shown when the daemon
should run and doesn't. The client (`Updates.managedBySystem`) never looks
for the daemon, the compositor doesn't start one, and `VELA_UPDATE_DAEMON`
still starts the one it names, for development.

Settings > System links to it, and the search finds it. Opening the page
counts as being told about the update (§6.4).

### 9.2 Shell

Notifications only, as the client library tells them:

- "Vela 0.1.11 is available": "Open Updates to see what's new and install
  it." Clicking it, or "Open Updates", opens `vela-settings --page updates`.
  The shell calls `Announced` as soon as it notifies; a newer update
  replaces the older one's notification.
- "Sign out to finish updating", with a "Sign out" action, once per
  session; it stays until dismissed.

Experimental's version carries its commit, here and on the page
("0.1.1 (1a2b3c4)"): many commits share one version.

## 10. Tests

- **Script** (`packaging/tests`): schema 2 for both channels, exit codes,
  the state files for check, install, failure and signal, errors' codes,
  Beta notes and Experimental changes, stdout clean with `--json`.
- **Daemon** (`tests/updates`, on a private bus): a fake `vela-update`
  that prints chosen JSON and writes chosen state files; a fake terminal
  that records its command; a fake NetworkManager. Check, busy, timeout,
  install start and the terminal not starting, a run started by hand, a
  killed run, automatic checks with short timers, metered connections,
  `Announce` once per version (with private marker permissions), successive
  reports in the same second, full-connectivity gating, the caller check.
  Also what goes wrong around it: a check that ignores SIGTERM, a check
  whose child ignores SIGTERM and keeps its output, output too
  big to be a report, no `vela-update`, no terminal, a second daemon, a
  state directory it can't use, a marker it can't save, NetworkManager
  leaving and coming back or not there at all, no system bus, and the
  source in `updates.conf`.
- **Client** (`tests/updates`, on the daemon and the same fakes): the
  properties as QML reads them, failures and their reasons, an install,
  the switch shown at once, refusals (the ones only a sandboxed app or a
  broken daemon gets, from a fake daemon), the daemon leaving and coming
  back, the session bus by default.
- **Page** (QML tests): every state of the top card, the channel
  confirmation, the advanced options, no daemon, updates managed by the
  system.
- **Shell** (`tests/updates`, the shell's `UpdateNotices` on the daemon):
  the notifications, once per version and across sessions, a newer one
  again, none when up to date, "Sign out" once, closed or clicked elsewhere.
- **Compositor** (`compositor/tests/updates_start_test.c`): which daemon
  it starts, if any, built with the updater and without it.
- **Package jobs** (CI): every distribution builds its package from the
  recipe's dependencies alone, as `vela-update` does (see "Build
  dependencies of local builds").
- **By hand**: a real Beta and a real Experimental update on Arch, Fedora
  44 and Ubuntu 26.10; closing the terminal halfway; signing out after.

## 11. Stages

| Stage | Content | State |
|---|---|---|
| U0 | this design | done |
| U1 | `vela-update`: schema 2, exit codes, state files, error codes, `vela-update-state` | done |
| U2 | `vela-update-daemon` and `org.vela.Updates`; the caller check shared with `vela-bluetooth` | done |
| U3 | `common/updates`, the Qt client | done |
| U4 | the Settings page | done |
| U5 | the shell's notifications | done |
| U6 | packaging (`xdg-terminal-exec`, libexec files), docs, roadmap, release-channels | done |
| U7 | real updates on real systems | done |

U7 in containers (Arch, Fedora 44, Ubuntu 26.10, 30 October 2026): the
alpha of `6661621` installed with its own `vela-update`; that
`vela-update` updating to this branch; then the installed daemon, over
D-Bus, finding and installing a newer local commit through a terminal
without a window, checking again after it, and an install whose terminal
is closed halfway (SIGHUP while building) ending `cancelled` with the
package unchanged and no `run.json` left; Beta's check ending
`not-found`. All passed. It found that cosign 3 verified none of the
signed packages (fixed: `--type slsaprovenance1`). By hand, in a Vela
session: a real terminal and "Sign out to finish", both fine.

Beta (31 October 2026): in the same three containers, the installed
`vela-update-beta` pointed at the release rehearsal's fork found `v0.1.0`,
verified and installed it over `vela-git` without a terminal, then
reported `up-to-date`; the verifier refused the wrong repository, the
wrong commit and tampered bytes. Against the real release, the Beta check
finds `v0.1.0` and its notes.

## 12. Open questions and risks

- **Fedora without cosign builds locally**, and `vela-update` asks for
  `rpm-build` and `dnf5-plugins` first (`missing-tool`), where Arch
  installs `base-devel` itself.
- **xdg-terminal-exec is still a proposal.** Its command line (`-e` or
  not) could change; Vela passes the command as plain arguments, which
  every version accepts.
- **Terminals that hand off to a running instance** (Konsole) return at
  once: the daemon never relies on the terminal process, only on
  `run.json`.
