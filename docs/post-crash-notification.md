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

## Design

- **Who records.** The supervisor (`compositor/src/supervisor.c`) records an
  unexpected compositor exit — a signal, an error code or device loss — just
  before restarting it. The compositor records an unexpected shell exit in
  the shell child's `restarting` hook (`process.c`, `shell.c`), also just
  before the restart. A clean exit (0 or the child's final code), sign-out,
  shutdown, an unsupported GPU and an unsafe lock never reach those paths;
  nor does the last failure after which a child is given up (three quick
  crashes, or three compositor crashes in a minute), since no shell follows
  that could tell it. Secure-lock and restart-limit behavior are unchanged.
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
