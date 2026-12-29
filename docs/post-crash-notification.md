# Post-crash reporting notification

> **Status:** Implemented. **Checked:** 29 November 2026, headless and nested
> sessions (a real DRM session is still to be tried).
>
> **Remaining:** cross-login notifications and a persistent crash history
> (deferred, see the end of [Design](#design)).

## Goal

After Vela recovers from an unexpected compositor or shell failure, offer a
one-click path to the existing [Vela Report](reporting.md) workflow. Recovery
must remain independent of reporting. No new diagnostic collector or upload
service is required.

## User experience

Once the recovered shell is ready and the session is unlocked, show a
non-critical notification:

- **Vela recovered from an error**
- The affected part, in plain words: "The display server stopped and was
  restarted. Apps that couldn't reconnect were closed." or "The taskbar and
  desktop stopped and were restarted.", then "It happened N times." when
  failures were coalesced.
- "You can help improve Vela by creating a diagnostic report."
- **Create report** opens the guided reporter; dismissal does nothing. The
  notification has no default action: clicking its body is not a request to
  open the reporter.

The text names the affected part, never a cause. Shell strings are translated
(`shell/i18n`). Do not disturb keeps it in the notification center like any
other notification. Repeated failures make one pending notification per
session, and the reporter is never opened by itself.

## Shell recovery

On main (0.3.0), a repeated failure of `vela-shell` no longer leaves the
session permanently without a desktop. The compositor keeps its Wayland
socket, clients and lock protections. Restarting the compositor would
disconnect clients and still leave a failing Qt installation unusable.

The compositor tries three short-lived instances in succession. At login
the first start counts. After a stable run the shell gets three immediate
replacement attempts. The next waits are **10 seconds, 30 seconds, 2 minutes,
5 minutes and then 15 minutes** between attempts. A run of at least 60 seconds
clears the failure count on exit. This also bounds retries for a shell that
fails just beyond the old five-second threshold. A clean exit stops recovery.
Only a plain `-s vela-shell` or its executable path receives this treatment.
Custom startup scripts, other children and the compositor's own restart
limit retain their earlier policies.

During the pause the compositor draws a small panel using its own scene,
Vulkan and title-bar text renderer. It can still show the recovery actions
when the Qt runtime fails to load. The C fallback has English and Italian
labels and reads the language choice when the panel opens. An empty or
unknown choice follows the session language. Other valid catalog choices
use English in the panel. The regular post-crash notification still uses
the shell's Qt catalogs.

- **Retry now** or a tap on **Super** brings the pending attempt forward.
  Repeated requests share one deadline, at least a second after failure.
  Super follows the Start preference and shortcut inhibition. Unreachable
  IPC alone never launches another process.
- **Minimize** leaves a small tab to restore the panel. It stays minimized
  across a lock or system prompt. **Open terminal**
  uses the usual terminal choice and minimizes the panel. That application
  may itself depend on the failing library. **Sign out** requires a second
  click to confirm that the session and its apps will close. A click at
  the old Retry position cannot confirm sign-out until the display has
  presented both the warning and the button label. They can appear in
  separate frames when using the magnifier. Disconnecting a mouse with
  the button held or using two mice for one press cancels any panel action.
- The panel stays out of the lock screen and system prompts. It goes away
  when the supervised replacement maps a taskbar or wallpaper. An app using
  the same layer name cannot dismiss it. An already running shell that
  hangs is outside this exit-based policy.

One event-loop timer drives the deadline and visible countdown. While
minimized, it wakes only for the next attempt. A healthy
shell needs no periodic check. If a timer cannot be armed, manual recovery
can create a new one. Failed launches and failures to watch a child count
towards the same limit. Signing out cancels pending recovery.

The CPU test `compositor.shell-recovery` exercises the schedule, timer and
launch failures, clean exit and shutdown. The headless GPU tests in
`test_session.ShellRecovery` exercise the visible actions, preserved client
input, output removal, cancellation and lock. The old stop after three
failed starts remains covered by `test_session.Shell` for custom commands.

## Design

- **Who records.** The supervisor (`compositor/src/supervisor.c`) records an
  unexpected compositor exit — a signal, an error code or device loss — just
  before restarting it. The compositor records each unexpected shell exit
  when scheduling the next attempt (`shell.c`). A custom command uses the
  generic child's `restarting` hook (`process.c`). Clean exits, sign-out,
  shutdown, unsupported GPUs and unsafe locks skip reporting. So does
  the final failure of a custom command or the compositor itself when
  the supervisor gives up.
- **The record** (`compositor/src/incident.c`): one per session,
  `$XDG_RUNTIME_DIR/vela-incident-<WAYLAND_DISPLAY>`, so nested and concurrent
  sessions never share it. Written to a temporary in the same opened runtime
  directory and renamed (atomic), 0600, never through a symlink, at most
  1 KiB, built in fixed buffers:

  ```text
  vela-incident 1
  id=<32 hex digits>
  component=compositor | shell
  reason=signal Segmentation fault | code 1 | GPU device lost
  time=2026-11-29T14:03:12+01:00     the latest failure
  first=2026-11-29T14:02:40+01:00    the first one not told yet
  count=2
  boot=<boot ID, 32 hex digits, or "unknown">
  session=<vela-session's PID, 0 without a supervisor>
  ```

  The reason is the exit status in printable ASCII only. A failure while a
  record is pending updates it (same id, one more in `count`, the latest
  component, reason and time). Failing to record is logged and changes
  nothing about the recovery. The supervisor removes the record when the
  session ends; a compositor launched without a supervisor removes it at its
  own exit. Both also remove one left on their socket when they start: a
  session killed before cleaning up must not be told in the next one.
  `session` is the supervisor's PID, which is vela-session's (it execs the
  supervisor); the compositor writes its parent's for a shell failure.
- **The shell** (`shell/src/crashnotices.cpp`) takes the record once the
  compositor says the session is unlocked ("watch lock", through
  `SleepGuard::unlocked()`; unknown counts as locked). It renames the record to
  `<record>.taken`, reads it through a descriptor that must be this user's
  private regular file, tells it, then deletes it. A `.taken` already there is
  a shell that died while telling it: deleted and never told again, so a record
  cannot make every new shell fail. A record from another boot, older than a
  day, malformed or of another version is dropped. A shell crash after telling
  but before deleting can repeat the notification once, never in a loop.
- **The action** starts the installed reporter with an argument array
  (`SystemActions::openReport`, no shell command):
  `vela-report --gui --incident-time <first> --category Crash --title
  "Vela's <part> stopped unexpectedly (<reason>[, N times])" --still-running`.
  The title is English for the maintainer, like the rest of the report; the
  user can change every prefilled answer. `--log <path>` is added only when
  `$XDG_STATE_HOME/vela/vela.log` starts with `vela-session`'s line for the
  incident's boot, its session (`pid=` equal to the record's `session`) and a
  start before the first failure; otherwise `--no-log` is added and the
  reporter preselects no retained log (the newest may be another session's),
  which the user can still choose. A nested or direct launch shares that log
  path with another session, never its PID. A reporter that is not installed leaves the
  notification without an action and a short manual hint (the issue tracker).
  Before starting it, the shell asks `vela-report --gui --probe` in the
  background whether its window can open (the launcher exists even in a build
  without the window, and only says so on stderr); when it can't, a second
  notification says to run it in a terminal.
- **Consent is unchanged.** Clicking the action opens the guided workflow:
  collection plan, review, redaction and export confirmation as always. No
  automatic collection, archive, upload or privileged operation.

Settings › System › About also offers **Report a problem** (Support), which
opens the reporter without prefilled answers; Settings' search finds it. The
card is always there, so that the search never leads to a page without it:
disabled when Vela Report isn't installed, and saying to run it in a terminal
when its window can't open.

Only recovery within the same session is in scope. After a terminal crash or
a logout, the standalone reporter remains the way to report. Cross-login
notifications and a persistent crash history are deferred.

## Acceptance criteria and tests

- Unexpected compositor and shell exits each leave the right record before the
  restart, and repeated ones make a single record
  (`tests/functional/test_session.py`, `PostCrashRecord`, on a real headless
  compositor; `compositor/tests/incident_test.cpp`;
  `compositor/tests/process_test.c` for the `restarting` hook).
- A clean exit records nothing; sign-out of a supervised session and the exit
  of a direct launch remove the record, and a session that starts removes one
  left on its socket; records name the supervisor's PID, 0 in a direct
  launch.
- The shell tells a record only when unlocked, once; stale, malformed,
  readable-by-others, symlinked and half-told records are dropped; the action
  passes the incident's first time, the category, the title, `--still-running`
  and only a verified log, else `--no-log`; a missing or failing reporter is said
  (`shell/tests/crashnotices.cpp`, `shell/tests/sleepguard_test.cpp`).
- The reporter accepts the prefill, and `--no-log` preselects no log in both
  interfaces (`report/tests/test_reporting.py`, `report/tests/gui_smoke.py`).
- Checked by hand in a headless supervised session: a compositor killed while
  the screen was locked showed only the lock until it unlocked, then the
  notification; a killed shell showed it in the notification center; "Create
  report" opened Vela Report with the title, category and incident time
  filled in; Settings › About › Report a problem opened it too.
