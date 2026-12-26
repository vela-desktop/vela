# Laptop power management in Vela 0.3

> The 0.3 draft implements P0.1 through P0.7 against the 26 December
> 2026 baseline (`669e380f`) and includes the ScreenSaver service from
> [#391](https://github.com/vela-desktop/vela/pull/391). P1 and P2 are
> proposals. The starting-point table describes the pre-P0 behavior.
>
> Automatic suspend requires an explicit timer or acceptance of laptop
> defaults. Keep upgrades and unversioned configurations opted out.
> [Installed and physical qualification](#release-evidence) on Intel and
> AMD laptops remains open before recommending 0.3 for daily use.

The goal for 0.3 is to recommend Vela for everyday use on a laptop with
integrated graphics. Someone should be able to unplug the charger, give a
presentation, work with the lid closed at a desk, disconnect the dock and
open the laptop later to a locked, usable session. They should be able to
tell why their computer is still awake and how much battery they have left.

This design covers machines that meet the [hardware requirements](hardware.md)
and have **no discrete GPU**. Hybrid graphics, GPU switching and ports wired
to a second GPU need separate validation. Existing desktop installations
keep their sleep behavior. Vela keeps the user's refresh rate, live blur,
animation and accessibility choices on both power sources, as required by
the [project philosophy](philosophy.md#on-battery).

| For a decision about | Read |
|---|---|
| What the user can change | [Defaults and upgrades](#settings-and-defaults), [profiles](#power-profiles-and-automatic-saving), [battery care](#battery-details-history-and-charging) |
| When the machine can sleep | [Ownership](#ownership-and-communication), [source](#source-and-battery-state), [deadlines](#inactivity-and-sleep), [inhibitors](#what-keeps-the-computer-awake) |
| Physical controls | [Lid and button](#lid-and-power-button), [screen and keyboard brightness](#display-and-keyboard-lighting) |
| What to build and verify | [P0](#p0--daily-use), [P1](#p1--mobile-work), [P2](#p2--battery-care), [release evidence](#release-evidence) |

## Starting point

| Area | Baseline including #391 | Boundary of the change |
|---|---|---|
| [Power page](../settings/qml/pages/PowerPage.qml) | One screen timeout, optional lock, manual profiles, battery status and alerts. [Mobility Center](../shell/src/systemactions.cpp) opens this page too. | The System page mentions sleep and battery usage. The timeout only powers down displays. There is no usage graph. |
| [Inactivity](../compositor/src/lock.c) | Input, timed or indefinite Caffeine and active Wayland idle inhibitors already drive the compositor's timer. The default is ten minutes, with a five-second interval between idle lock and screen-off. | Add a separate deadline for suspending the computer. Keep the existing Caffeine menu and countdown. |
| [ScreenSaver](https://github.com/vela-desktop/vela/pull/391) | The compositor tracks session bus idle requests and one-shot simulated activity. | Include them in suspend timing. Cover the portal's separate suspend flag. |
| [SleepGuard](../shell/src/sleepguard.cpp) | Start checks suspend and hibernate support. The shell handles `PrepareForSleep`, waits for the compositor to hide the desktop and reports refusals. | Keep Start interactive. Move protection across sleep into the compositor so it survives a shell restart. |
| [Lid and displays](../compositor/src/output_manager.c) | Closing the lid with an enabled external DRM output temporarily removes the internal panel. Reopening or losing the last external output restores it. Logind handles the sleep decision. | Preserve the saved layout. Test actual sleep independently of the display change. |
| [SystemStatus](../shell/src/systemstatus.cpp) and [battery notifications](battery-notifications.md) | The shell reads UPower's aggregate battery. Alerts already cover peripherals, deduplication, a configurable low level and persistent critical warnings. Settings selects a system profile. The quick switch always chooses Balanced when turned off. | Unify state interpretation, add estimates and distinguish temporary saving from a lasting profile selection. |
| [Brightness](brightness.md) and [energy measurements](../benchmarks/energy.md) | Sliders control individual backlights and DDC/CI displays. Vela Bench can measure whole-machine discharge and component energy. | Add hardware keys and feedback. Keep benchmark collection out of the running desktop. |

This proposal brings brightness keys, battery health and charge limits into
the 0.3 discussion. The [roadmap](roadmap.md) currently leaves the keys
unscheduled and lists health and thresholds as possible 0.5 work. Those
dates remain provisional until this design is accepted. Ambient light and
adaptive performance policies remain separate.

## Settings and defaults

Use the existing **System → Power** page. On laptops label it **Power &
battery** and link it from the battery percentage in Quick Settings. Keep
the existing navigation identifiers and the Super+X entry points. Start
with current charge, state, time estimate and effective profile. Follow
with screen and sleep, hardware actions, reasons the machine is awake,
alerts, history and battery health. Put keyboard lighting under **Keyboard**.
Keep individual monitor controls under **Display**.

Proposed **0.3 laptop defaults** follow. The two columns
remain visible together so changing one never requires unplugging the
machine. Indicate the active column in text.

| Choice | On battery | Plugged in |
|---|---|---|
| Turn off the screen after | 5 minutes | 10 minutes |
| Suspend after | 15 minutes | 30 minutes |
| Preferred power mode | Follow system | Follow system |
| Lid close | System default | System default |
| Power button | System default | System default |

Both timers offer **Never** independently. Keep **Lock when the screen
turns off** on by default. Turning this off leaves lock before sleep in
effect. Keep the existing 20% low warning. Offer automatic energy saving
at 20% as a separate choice, initially on with the 0.3 defaults and temporary
profile support. A warning, a performance change and a charging limit
each have their own control. Changing one leaves the other two alone.

### Upgrades and first use

The shell resolves both configuration files into one versioned policy.
Settings displays that policy and submits edits against its revision.
The compositor keeps enforcing local screen and lock settings without
the shell. It accepts a new pair of timers only with a complete policy.

| Evidence or user choice | Result |
|---|---|
| An explicit defaults version in `vela.conf` | Use that version, even after subsequent edits. Only stored values can enable automation. |
| Provisioning a confirmed new laptop user, or choosing **Use laptop defaults** in Power | Initialize the values above. In Power show the proposed changes before applying them. |
| No version, including no files or only battery preferences in `vela-shell.conf` | Keep legacy behavior. Screen timeout ten minutes, automatic suspend and automatic saving off. Offer the 0.3 choice in Power. |
| **No thanks** in the offer, or a suspend time already chosen | Stop offering. `power-offer=no` records the refusal and changes no timer. |
| Unreadable or partial file, or invalid version | Keep the last valid local settings, disarm new automation and report the error. Retry on reload. With no valid snapshot use the legacy screen and lock defaults. |

An upgrade that never changed a preference can look identical to a fresh
login. A package upgrade, an empty directory or a profile stored only by
the provider cannot establish first use. Until a setup path can positively
identify a new user, Power is the explicit way to select the 0.3 defaults.
Never enable automation just because a preference disappeared. On adoption
store both suspend durations explicitly with the defaults version in
one atomic `vela.conf` update. Accepting the offer sets only what it names:
automatic saving needs its own choice when P1 adds it, not a value stored
ahead of the feature. Missing or
invalid automation keys mean off, including on 0.3. The first edit of an
unversioned file drops its suspend times, which were never in effect. Never infer a new
opt-in from the loss of `vela-shell.conf`.

Explicit values win. Use legacy `screen-off` for both columns until
overridden, including zero and valid custom durations outside the picker.
Preserve the precision accepted by the compositor. Keep `lock-on-idle`,
`battery/notify`, `battery/lowLevel`, `battery/devices` and the provider's
manual profile. Save the defaults version atomically with the first
power edit in `vela.conf`. For an edit in `vela-shell.conf`, persist the
unchanged effective version first. Abort if this fails. A failed second
write must leave the previous policy in effect. Serialize concurrent edits
and re-read both files before publishing a revision.

A line without a value, such as a section header or an indented comment,
is skipped as in the compositor. Only a power key cut short counts as a
partial file, because the setting it carried may be missing.

In 0.3 a read failure sends a versioned `power-disarm` command. It
revokes suspend permission without changing the last local lock choice
or screen deadline. A generic reload during a shell restart cannot
replace those choices with the legacy timeout. On recovery compare
against the last valid snapshot to distinguish edits from a re-read.
Settings acknowledges a write only if the resulting policy matches
the snapshot read back from disk. Settings sends one edit at a time and
queues those made meanwhile, keeping only the last for each setting. The
controls stay usable and show the requested values. A refusal drops the
queue and returns to the saved values. When the shell goes away the page
keeps the last known values, disabled: an empty control read as **Never**.

On a confirmed desktop without a system battery keep one screen timeout,
optional lock and manual profiles. Offer one source-independent suspend
timer, initially off. A temporarily missing battery never converts a laptop
to a desktop or erases either column.

Keep the screen and suspend durations in [vela.conf](configuration.md),
in minutes with zero meaning Never. Store the two sources separately.
Retain the existing keys as fallbacks for older configurations. Put
per-source profile choices, saver threshold and hardware action choices
with the shell's existing power preferences in `vela-shell.conf`. Validate
each value independently. For individual edits write only the changed
preference and any required version marker. Preserve unrelated keys and
restore the old control on save failure. Reading a configuration must
never rewrite it.

Use existing Vela controls, SVG icons, keyboard navigation, accessible
names and a textual equivalent for charts. Use Qt translations for all
strings and durations, with English plurals and Italian translations.
Keep community translations and leave new entries in other locales unfinished.

## Ownership and communication

Keep one clock for user activity in the C17 compositor. Put policy in a
small, testable component in the existing Qt shell. It runs with Settings
closed. Settings edits preferences and reads the same state as the shell.
An extra power daemon would have to reconstruct input, display and
session state that these two processes already own.

| Owner | Inputs and outputs |
|---|---|
| Compositor | Owns activity, idle inhibitors, timers, hardware events, layout and lock coverage. Protects the desktop across logind transitions. Commits and queues automatic sleep in one event-loop turn. |
| Shell | Combines source, settings, session eligibility and blockers. Authorizes a specific due generation, manages temporary profiles and presents errors. SleepGuard retains interactive Start requests. |
| UPower | Reports the power source, aggregate charge, individual batteries, history, available charge controls and keyboard lights. Owns critical battery action. |
| Logind | Authorizes and executes sleep. Handles hardware actions by default. Reports the active session and sleep transitions. |
| Power profile provider | Reports available and effective modes, owns temporary profile requests and resolves competing requests. |

Extend the [private compositor connection](security-model.md#command-socket)
with a versioned snapshot on subscription and on each policy change. Include
the compositor instance, policy revision, idle generation, transition ID
and phase, lock generation, inhibitor classes, lid level, external display
availability and layout generation. The shell supplies the current source,
resolved durations and policy revision. Send changes at transitions.
Keep input local and avoid countdown traffic. Coalesce state snapshots.
Deliver requests and their outcomes in order, keyed by instance and ID.
After a disconnect recover state from a fresh snapshot. Never replay edges.

Reserve a persistent shell control path within the [32-client limit](security-model.md#command-socket),
including capacity to reconnect. Bind policy updates and authorization
to the session's shell. Use the same ordered connection for lock requests,
`watch lock` and fresh `lock-state` replies. A failed send is observable.
External sleep protection in the compositor must work with every client
slot occupied and the shell absent.

Only the active local Vela session on the physical seat may apply automatic
policy. Nested, headless and test sessions never automate host power.
The existing interactive Start actions remain user initiated. On loss
of session activity, cancel uncommitted actions and release Vela's temporary
holds and hardware handling. Defer machine-wide automation when another
local session is active on another seat. Preserve manual system controls.
Gate these decisions on logind session state. Identify the session from
the running process. A user can have several sessions. Recheck after
a seat switch or logind restart. When eligibility is unknown, disarm
automatic actions while retaining local lock and screen-off.

The shell is the sole writer for profile changes requested through Vela.
Route Settings requests to the active shell with an acknowledgement
and return the effective state to both views. Keep the existing
[caller checks](security-model.md#who-is-trusted) for privileged session
requests. Send only fixed action types and validated values. A client
cannot supply a command line, hardware path or target session.

Use asynchronous calls. Bind requests to the service owner, device or
output identity and a request number. On reconnect discard old replies,
rebuild from a snapshot and re-evaluate once. Follow the
[requested-state convention](../shell/src/requested.h) for controls.
Show the requested value immediately, confirm against reported state and
revert on refusal or timeout. Show the actual state separately while a
change is pending. A late reply cannot undo a newer choice. Never replay
a sleep action, key press or battery write after a restart.

## Source and battery state

Keep machine type, source, charging state and percentage independent.
In [UPower 1.91.6](https://gitlab.freedesktop.org/upower/upower/-/blob/v1.91.6/src/up-daemon.c#L897-899),
`OnBattery` depends on the aggregate discharging and no AC supply
being online. False alone cannot identify a connected charger. An
[attached UPS](https://gitlab.freedesktop.org/upower/upower/-/blob/v1.91.6/src/up-daemon.c#L199-212)
can replace the laptop batteries in `DisplayDevice`.

Enumerate [UPower devices](https://upower.freedesktop.org/docs/Device.html)
in P0. Keep present `Battery` devices with `PowerSupply` true as the
physical pack inventory. A peripheral or UPS alone never selects laptop
defaults. Retain the last known machine type during re-enumeration and
pack replacement. Resolve the following cases from one settled snapshot.

| Evidence on a laptop | Selected policy |
|---|---|
| An external `LinePower` supply reports `Online` and the readings agree | Plugged in, even during discharge on a weak charger or a charge pause. |
| Complete, nonempty line supply inventory, all offline, or a battery aggregate with `OnBattery` true and no evidence of external power | On battery, including an offline charger with a full pack. |
| Incomplete or contradictory readings, or no usable line data and no positive battery evidence | Unknown. Re-read before selecting either column. |

Use the aggregate for charge, estimates and alerts only when it represents
the system packs. With a UPS aggregate use the single system pack directly
or sum valid remaining and full Wh across all present packs and divide
the totals. Omit an unavailable aggregate or time estimate. Never mix UPS
energy into a laptop percentage. A laptop at 80% with confirmed external
power and pending charge shows **Plugged in · 80% · Charging paused**.
Attribute the pause to a limit only when confirmed by the device.

The shell shares one [UPower observer](../shell/src/upowerbatteries.cpp)
between SystemStatus and battery notices. Settings uses the same
[resolution rules](../shell/src/powerstate.cpp) in its own process.
Unknown, empty, pending charge and pending discharge are distinct states. Keep
the aggregate and peripheral [alert rules](battery-notifications.md#4-when-to-tell)
and never count a physical pack twice.

Subscribe before requesting the initial values. Reconcile on owner,
device and property changes and on resume. Any source change immediately
invalidates uncommitted idle authorization. During USB-C negotiation
wait for one second of stability before selecting the new column.
Show confirmed battery readings as they arrive. Policy uses the settled
source. Labels keep the previous one for up to three seconds, so plugging
in a charger doesn't flash an unknown source, and then show the battery
state alone. Each label omits what the other already says: **80% · Charging**,
**On battery · 80%**. If the source is unknown,
preserve the existing screen policy, defer laptop automatic suspend,
disarm source-specific actions and release source-dependent profile
requests. Retry on service recovery. A confirmed desktop's explicit
source-independent timer needs no battery service.
Never treat loss of UPower as unplugging the charger.

Show `TimeToEmpty` during discharge and `TimeToFull` during charging.
Use positive, current estimates only. Round to minutes and mark them as
estimates. Drop an old estimate on a direction change, restart or wake.
When unknown or paused, show charge and state alone. Keep the critical
warning independent of estimates, saver mode and Caffeine. Mention the
system action only when `GetCriticalAction` confirms it. Vela never
schedules a competing critical shutdown or hibernation.

## Inactivity and sleep

Keep the last real input time in the compositor's monotonic clock.
Each timer counts from the later of that time and its own last eligible
restart, such as the end of its final blocker. Store these times separately.
At 5 and 15 minutes, lock at minute five, power the screens down after
the existing lock interval and request suspend at minute fifteen. The
five-second interval never extends the suspend deadline. If suspend
comes first or both expire together, take the lock and suspend path
once. If sleep is unavailable, the screen deadline still applies.

| Transition | Required result |
|---|---|
| Real key, pointer, touchpad activity or lid opening | Record activity before shortcut or Move/Size handling can consume it. Invalidate uncommitted idle work and rearm both timers. Input on the lock screen counts too. |
| Screen turns off, the session locks, or a new window draws | Keep the suspend deadline. Compositor work and display changes do not count as user input. |
| Last applicable inhibitor ends | Give the user a full interval for the affected action. A transfer ending must leave a sleeping screen off. |
| Source settles | Recompute both deadlines from their existing origins. Apply an overdue screen deadline once. Revalidate overdue sleep against the new policy. A flapping source cannot postpone local lock indefinitely. |
| User edits a timer | Restart only the edited timer if active. Never light an already dark display. Unrelated writes and reloads leave deadlines alone. |
| Shell reconnects | Continue local lock and screen timing. Reconcile the current generation, blockers and services before arming a fresh suspend interval. |
| Session reactivates or computer resumes | Discard missed actions. Reconcile source, outputs, lock, inhibitors and service owners. Start fresh intervals behind any required lock. |

Preserve the time of the last release even if the current screen
timeout is Never. During the five seconds between lock and blanking,
a later screen deadline replaces the pending blank and leaves the
session locked. An already overdue deadline keeps the existing grace
period. A timeout while waiting for permission or presentation stays
failed across layout changes and unrelated logind refreshes.

### One request per deadline

The [command socket](../compositor/src/command.c) can coalesce updates
and send a reply ahead of a queued snapshot. Keep the due state in every
snapshot until consumed or invalidated. Discard older revisions within
each connection. Never interpret delivery of a notification as permission
to suspend.

| Phase | Decision and exit |
|---|---|
| Due | The shell checks the active physical session, stable policy, inhibitors, working sleep guard and absence of pending sleep or shutdown. Only `CanSuspend=yes` qualifies. |
| Waiting for protection | Engage the lock even with idle lock off. Obtain fresh output coverage. Recheck asynchronous inputs before authorizing this instance, generation, policy and layout exactly once. |
| Final check | The compositor validates the authorization against current activity, local blockers, lock, layout, shell connection and known logind state. A stale authorization cannot consume a newer deadline. |
| Committed | In the **same compositor event-loop turn**, prevent unlock, consume the generation and queue one noninteractive `Suspend(false)` call to [login1](https://www.freedesktop.org/software/systemd/man/latest/org.freedesktop.login1.html). Publish the outcome with its transition ID. |
| Preparing and recovering | Merge the corresponding sleep signal into this transition. Reconcile the outcome before arming another interval. Never replay a consumed generation. |

Sending permission back to the shell for a later call would allow an
input event or transfer to invalidate the decision between processes.
Order events as observed by the compositor. Remote changes can still
race delivery. Revoke authorization on each known policy, owner or seat
change. Before commitment, cancel on activity, an acknowledged blocker,
timeout, lost eligibility or disconnect. A layout change invalidates
authorization and coverage. When the layout settles, issue a fresh
generation if still due. Cancellation never unlocks the session.
External sleep or shutdown takes precedence over pending work.

After commitment, new activity cannot retract the queued call. A producer
gets **sleep already pending** instead of a false promise of protection.
Logind remains authoritative for concurrent system requests and blockers.
Never override inhibitors or show an authorization prompt for automation.
On a definite queue failure or refusal with no observed system transition,
retain the delay, end preparation and allow fresh authentication behind
the lock. Report one reason: logind's own message when it refuses,
and that the computer wasn't ready in time otherwise. Retry only after new activity or a relevant
capability change. An observed external transition always takes precedence
over a local failure. For an ambiguous timeout or lost reply, reconcile
the compositor's local transition ID with logind's current preparation
state. Never send a second call to find out.

### Protection across sleep

For 0.3 this supersedes the [shell-owned delay](start-menu.md#71-power)
on physical sessions. Keep interactive authorization and errors in Start.
Move the single Vela sleep `delay` and `PrepareForSleep` subscription
to the compositor. Use bounded asynchronous sd-bus dispatch on the
Wayland loop as in [Bluetooth](../compositor/src/bluetooth.c). Subscribe
before reading `PreparingForSleep`. Acquire the delay in advance, track
its owner and deadline and reacquire it after each transition. A shell
restart cannot interrupt this path. Without a working guard, disable
automatic sleep and report degraded protection.

Negotiate ownership when versions differ. Until the compositor confirms
the subscription and delay, a new shell retains the old SleepGuard path.
Hand over only outside a transition. During any overlap both sides must
release their own delays independently. Require compatible peers and a
completed handover before enabling the new automatic path.

1. On commitment or any `PrepareForSleep(true)`, whichever comes first,
   start a single protected transition. Record the lock in the supervisor
   page and marker, revoke desktop focus and suppress desktop content.
   Invalidate outstanding authentication and the previous locker's right
   to unlock, including a result queued before sleep that arrives after
   resume. Retire that client asynchronously. Never wait for authentication,
   shell IPC or child exit to release the delay.
2. Keep the barrier through the whole transition. Another program can
   still hold a [delay](https://systemd.io/INHIBITOR_LOCKS/) after Vela
   releases its own. Release only after logind reports preparation, then
   on fresh coverage or just before logind's limit. A timeout records
   missing coverage and leaves the lock engaged. An external sleep cannot
   be vetoed indefinitely.
3. On `false`, including a cancelled sleep, refresh the session, outputs,
   source and services. A new trusted locker connection and fresh
   authentication are required for unlock. On a lost signal or owner
   change re-read `PreparingForSleep` with bounded retries. If logind
   remains unavailable, keep automation off. For a missed resume require
   an active physical seat, fresh local input and independent evidence
   of a completed sleep cycle before accepting new authentication. Compare
   the gap between [boottime and monotonic time](https://man7.org/linux/man-pages/man2/clock_gettime.2.html)
   before and after the transition. Require an increase beyond sampling
   uncertainty.
   Never clear the lock on a timer. If the transition cannot be resolved,
   keep a visible recovery message and retry when the service returns.

Protect inactive physical sessions too. Gate their first visible frame
on reactivation without waiting for presentation on an inactive VT.
Keep the [crash recovery rules](security-model.md#screen-lock-across-crashes).
If a compositor restart leaves a gap in sleep observation, start locked
before the backend or clients can display content, even if the previous
page said unlocked. Apply the same protection on loss of the system bus
after observation started. A current false value cannot rule out a missed
cycle. Once logind confirms it is idle, allow a fresh unlock. For bus
loss outside a known transition, keep local authentication available on
the active seat. Never accept a result from before the interruption.

### What a lock confirmation proves

| Evidence | Required condition |
|---|---|
| Desktop protected | The compositor has disabled the desktop scene and its input. The existing `hidden` notification follows a [safe render commit](../compositor/src/output.c#L833-L847). |
| Output covered | For each powered DRM output, [successful presentation](../compositor/src/output.c#L664-L671) of a protected commit matches the output instance, commit sequence, layout and lock generation. A black backdrop suffices. |
| Locker usable | The current locker responds to local input. Measure this separately on resume. |

Automatic sleep requires the first two conditions. A lost, failed or old
presentation cannot satisfy coverage. Recheck after hotplug and modeset.
An output confirmed off needs no wake-up for this check. On re-enable,
present protected content first, including on the fallback modeset path.
Keep an unprotected output dark if that fails and retry recovery.
If initial modesetting leaves the locked session without any output
in the layout, retry the protected fallback after 100, 200, 400, 800
and 1600 ms. A new hotplug or VT activation with an empty layout gives
it a fresh budget. DPMS wake alone cannot recover a missing layout entry.

## What keeps the computer awake

An application that needs time to finish writing files should let the
screen turn off. A presentation may need the screen itself. Classify
each request by the action it prevents.

| Request | Idle lock and screen-off | Vela automatic suspend |
|---|---|---|
| Caffeine or an active Wayland idle inhibitor | Defer | Defer |
| ScreenSaver cookie or portal Idle | Defer while unlocked | Defer while unlocked |
| Portal Suspend | Allow | Defer even when locked |
| Portal Idle and Suspend together | Defer while unlocked | Defer even when locked |
| Files transfer, update transaction or suspend-only request | Allow | Defer |
| Logind blocking `idle` or `sleep` request | Keep the local screen and lock preference | Defer |
| Compositor's own `sleep` delay | Allow | Allow preparation |

Keep the compositor's existing mapped-surface and frame pacing checks.
Do not infer a veto from an open application, full-screen state, microphone
use or the screen-sharing indicator. Caffeine affects inactivity only.
Manual lock, explicit sleep, lid policy and UPower's critical action
remain independent. Logind still enforces its own rules for explicit sleep.

Observe [system inhibitors](https://systemd.io/INHIBITOR_LOCKS/) even
with Settings closed. Watch `BlockInhibited`, `BlockWeakInhibited` where
available and the logind owner. Refresh `ListInhibitors` on relevant
changes, when the reasons panel opens and before suspend. When the last
blocker disappears, arm a fresh suspend interval without waiting for input.
A union of inhibitor types cannot identify all holders. Treat blocking
and weak blocking requests as reasons to defer Vela's automatic action
even where the caller could bypass them. Distinguish delays from blockers.
If the query fails, defer automatic suspend, retry after one, two and
four seconds, then wait for a service or session change or new input.

### ScreenSaver and the Inhibit portal

Reuse the compositor service from [#391](https://github.com/vela-desktop/vela/pull/391).
Preserve both object paths, per-connection cookies, cleanup on disconnect,
request limits and the decision to leave an existing bus owner alone.
An idle request remains valid when its application is minimized. Extend
its unlocked idle effect to the new suspend deadline. Preserve the
one-shot effect of `SimulateUserActivity` only when unlocked, with screens
on and no lock in progress. Neither path wakes a dark display, overrides
manual lock, changes Caffeine or delays protection before sleep. Treat
loss of the bus as loss of the requests. Show a generic reason because
the service keeps only sender and cookie.

The [GTK fallback](https://github.com/flatpak/xdg-desktop-portal-gtk/blob/main/src/inhibit.c#L310-L347)
can forward Idle to ScreenSaver but rejects flags including Suspend.
In P0 install a Vela backend for the [Inhibit interface](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.impl.portal.Inhibit.html).
Register its portal descriptor and D-Bus activation, and override only
`org.freedesktop.impl.portal.Inhibit` in the [Vela routes](../session/vela-portals.conf).
Keep the file dialog, screenshot and screencast routes intact.

- Authenticate the portal frontend. Bind each handle to its owner and
  the target Vela session. Use one private backend connection to the
  compositor. Sandboxed clients never open it. Apply Idle (8), Suspend
  (4) and both (12) atomically using the classes above. Count each
  handle once. Do not send a second ScreenSaver request.
- Confirm acquisition before reporting success. On `Request.Close`,
  client exit, cancellation during acquisition or frontend loss, drop
  exactly the affected handles and unwind late successes. On backend
  disconnect clear its aggregate. Reconcile live handles after a
  compositor restart before allowing automatic sleep again.
  The 0.3 backend records confirmed local paths and flags in a private,
  atomically replaced file beside the compositor socket in the runtime
  directory. A backend restart restores them only for the same bus,
  frontend owner and display. Recheck each client and release on exit.
  Acknowledge acquisition or close only after recording the change.
  A fresh probe alone cannot reconstruct another application's request.
- Routing selects a whole interface. Preserve or explicitly delegate
  Logout (1), User Switch (2), monitor creation, state changes,
  `QueryEndResponse` and session close where supported. Reject unsupported
  combinations as a unit. Verify parity with the installed GTK and KDE
  routes before switching. Test the actual effect through the
  [public portal](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.Inhibit.html)
  with a sandboxed client and a private bus.

### Files and updates

Add a suspend-only request to the session's private compositor connection.
One owning connection per producer can represent concurrent jobs by count.
The first active job acquires it and the last releases it. A successful
acknowledgement invalidates only the uncommitted suspend generation.
The shell sees the aggregate in its power snapshot. This keeps the
request alive across shell restarts and avoids a machine-wide sleep
block. Close on disconnect, mark descriptors close-on-exec and reacquire
active requests after compositor recovery.
If sleep is already committed, defer new work until recovery and acquire
again before starting it. If protection is unavailable, log the loss and
carry on without a dialog, which would read as a failed operation. A
compositor that accepts and never answers, such as one from before an
update, delays only the first operation. Preserve the existing operation's error and cancellation paths.
Never restart a job to retry inhibition. Reconcile live producers before
rearming after recovery. Cleanup alone never wakes a dark screen.

- [Files](../explorer/src/fileops.cpp) acquires before worker I/O, after
  resolving preflight conflicts. Cover copy, move, restore, archive creation
  and extraction. Keep the request through sync, verification, publication,
  source removal and cleanup. For [Trash restore](../explorer/src/fileops.cpp#L2645-L2687)
  acquire before scheduling metadata work, including same-device rename,
  and transfer ownership to any cross-device fallback without a gap.
  Keep archive children covered until they exit. Cancellation starts
  cleanup. A retained progress card or dismissed window has no bearing
  on the request.
- [Experimental](../packaging/vela-update) and [Beta](../packaging/vela-update-beta)
  acquire in the unprivileged update path for both terminal and Settings
  launches. An unprivileged transaction supervisor in the update tooling
  owns the connection independently of the initiating UI or script.
  Wait for acknowledgement or a bounded failure before the first
  dependency change, build or install.
  Track the actual build, elevation and package-manager process tree
  through final exit and cleanup, including descendants that outlive
  their caller. Use a per-transaction [systemd scope](https://www.freedesktop.org/software/systemd/man/latest/systemd.scope.html)
  and observe when it empties. Keep the observer outside that scope.
  Verify membership through elevation on each backend. Where a helper
  leaves the scope, require its own completion acknowledgement before
  releasing protection. Losing the caller starts reconciliation. Keep
  protection until the work ends. If the observer dies, close
  its connection and let a replacement rediscover live scopes. Before
  authorizing idle suspend the shell independently checks Vela update
  scopes for this session. A live or unresolved transaction defers it
  even if the observer is absent for an entire idle interval. After
  failed inventory retries at one, two and four seconds, request a
  fresh inventory on the next real input or service recovery. Observe
  completion to rearm the full suspend interval. Preserve exit status
  and signal handling. Never pass the connection through privilege
  elevation, the build environment or package-manager children. Exclude
  periodic checks, recipe viewing and `--check`. The current Arch script
  builds with dependency installation and later calls `installPackage`.
  Observing the terminal or the final install phase alone misses work.

Show **Keeping the computer awake** only when relevant. Group by action
prevented, with application, reason and remaining time where known. Use
plain bounded text. For an unidentified client or another user's request,
show a generic reason. Omit file paths, arguments and window titles.
Let users stop their own Caffeine timer. Never offer to revoke another
application's request. Refresh while visible on relevant changes.

## Power profiles and automatic saving

Use the [Power Profiles interface](https://upower.pages.freedesktop.org/power-profiles-daemon/gdbus-org.freedesktop.UPower.PowerProfiles.html)
already used by Vela. Respect compatible providers installed by the
distribution. Do not start a competing power manager or change global
service configuration. If only battery reporting is available, all
unrelated functions continue to work.

**Manual choice.** Settings and Quick Settings share the offered profiles
and effective mode. Explain that a permanent system selection can end
other applications' temporary requests. Only an explicit user choice
may write `ActiveProfile`. Release Vela's hold first and re-read the mode
and holds. Avoid a redundant write. If a third-party hold already sets
the selected mode, show that it is temporary and leave it alone. After
success or failure re-read both properties. Indicate degraded performance
when the provider reports it.
Replace the quick switch's unconditional return to Balanced with a
temporary Energy saver request. If another program owns the active saver,
show its status and offer the profile picker. Do not claim to release it.

**Per-source choice.** Selecting **Follow system** releases Vela's source request.
Where available, offer temporary Energy saver or Performance on each
source. Apply on session activation or a settled source change. The
standard `HoldProfile` API supports these two modes only. Balanced remains
available as an explicit manual baseline. A user who wants Balanced on
AC and Energy saver on battery chooses Balanced once, Follow system on AC
and Energy saver on battery. A provider without temporary holds gets the
manual picker alone.

**Low battery.** Enter once at or below the selected threshold when the
settled source is battery and the system packs are discharging. External power wins
even if a weak charger lets the pack discharge. Reuse the low-level
percentage choices but store this threshold separately from alerts.
Exit on external power, an explicit opt-out or a confirmed rise of five
percentage points above the threshold.
A reading oscillating around 20% must not repeatedly switch profiles.
Changing the threshold re-evaluates the current reading once.

Resolve Vela's own temporary requests in this order, highest first.

1. A manual selection wins. Cancel Vela's automatic choices for the
   current source interval. A quick temporary saver can be stopped
   independently. Turning it off while low also dismisses that low episode.
   Turning it off while a source preference requests saving suspends that
   preference until the next source change.
2. Low-battery saving takes precedence over a per-source performance
   preference. A quick saver and low-battery saver share one request.
3. Otherwise use the current source preference or follow the system.

Use a dedicated D-Bus connection for temporary holds. Serialize acquisition
and release. If a timeout leaves ownership uncertain, close this connection
so the provider can release any orphaned hold. Never guess a cookie from
`ActiveProfileHolds`. Keep at most one Vela hold. Release only the cookie
returned to this connection, then re-read the effective mode. Another
application's hold may win. The provider chooses the resulting baseline.
Never restore a cached profile by writing it over a newer selection.

[PPD 0.30](https://gitlab.freedesktop.org/upower/power-profiles-daemon/-/blob/0.30/src/power-profiles-daemon.c#L765-790)
and [TuneD](https://github.com/redhat-performance/tuned/blob/master/tuned/ppd/controller.py#L143-L193)
can emit `ProfileReleased` for a voluntary release. Record the expected
release by service owner, connection, cookie and request before calling.
Consume its signal once, before or after the reply, and continue the
pending policy change. Ignore unrelated or obsolete cookies. An unexpected
revocation of the live hold suppresses reacquisition until the next
applicable transition. Persist manual dismissal across shell restarts
within that session and source interval.
On service replacement forget old cookies. Release late successful holds
that are no longer wanted on the same connection. No hold survives Vela
losing the active session.

Test provider differences explicitly. After startup PPD 0.30 can have
Performance active and Balanced as its restoration target. A voluntary
release may therefore return Balanced. [TuneD can clear other holds](https://github.com/redhat-performance/tuned/blob/master/tuned/ppd/controller.py#L434-L447)
even on a same-mode write or a failed switch. In both cases the UI must
match the reported outcome and automation must issue no permanent write.

## Lid and power button

Start with **System default** for each trigger. In this mode leave the
trigger with [logind](https://www.freedesktop.org/software/systemd/man/latest/logind.conf.html)
and send no second sleep request. Vela still manages the layout. Never
edit system configuration. A dock recognized by logind and an external
output enabled in Vela can differ, particularly with an external keyboard
or a monitor that the user disabled. **Never** on the idle timer applies
only to Vela's inactivity policy.

With the lid closed Vela [keeps a blanked monitor in the layout](../compositor/src/output_manager.c#L43)
while [disabling its DRM output](../compositor/src/output.c#L561-L584).
Logind can [recheck a closed lid](https://github.com/systemd/systemd/blob/main/src/login/logind-button.c#L121-L157)
and stop counting a blanked external monitor without a hardware dock
or external keyboard. Under System default the machine may then sleep.
Explain this in Power and record the actual initiator in qualification.
Do not silently take over lid handling to mask the difference.

Offer a separate opt-in override for each trigger. Once selected, the
user chooses actions for **both** power sources. The low-level inhibitor
covers a whole trigger, so do not offer System default for just one
column of an override. Offer **Do nothing**, **Lock**, **Suspend** and
**Hibernate** where supported. For a short power press also offer
**Ask to shut down**, using a confirmation on the unlocked desktop.
Never turn a failed sleep into a shutdown.

Before enabling an override, establish a working physical input path,
a stable source, the active session and the corresponding logind
`handle-lid-switch` or `handle-power-key` block. Use one descriptor per
trigger, owned by the compositor that observes the physical input.
Check for competing handlers. A logind inhibitor suppresses
logind's handler and does not guarantee sole ownership among desktops.
On refusal show System default and the reason. During bounded USB-C
negotiation keep the descriptors but pause source-specific decisions.
Discard power-key gestures spanning an uncertain source. At the end
of negotiation, if the source remains unknown, disarm and return to
System default. On loss of the input path, seat, shell connection or
service, disarm immediately and release affected descriptors. Reconcile
from fresh state before rearming.
Never release a lid inhibitor as a way to retry a refused action. The
system may re-evaluate a lid that is still closed.

### Lid transitions

Use the compositor's [lid switch](../compositor/src/input.c) and
[output policy](../compositor/src/output_manager.c). An external screen
counts when enabled in the configured layout, even while blanked for
inactivity. A charger, a USB hub or a disabled monitor alone does not count.

| Transition | Display behavior in both modes | Action with a Vela override |
|---|---|---|
| Close with an external display enabled | Remove the internal panel temporarily. Keep the external layout usable. | Continue working on the external display. |
| Close without one | Preserve the panel configuration for reopening. | Run the selected close action once. |
| Last external display disappears while closed | Keep the internal output recoverable. Preserve its mode, scale and saved position. | After a stable disconnect, run the close action once for the resulting source. |
| Reopen or reconnect during a pending action | Re-evaluate the layout and respect an explicitly disabled panel. | Invalidate the pending decision. Opening counts as activity. An enabled external output cancels the close action. |

Track a pending close separately from idle sleep. Create it on a real
close without an external display or loss of the last enabled external
display while closed. A USB-C source change invalidates the chosen
action but retains this event. Coalesce layout and source changes for
one second after the last change. At three seconds resample lid, layout
and source together even if events continue. Recheck all three at
commit. With unresolved state, cancel this event, report why and wait
for a new physical trigger. On loss of the handler disarm as above.

Consume the event at most once, including Do nothing and refusal.
Never act on a stale disconnect, preview rollback, charger change alone
or an initial closed level at login or resume. Exercise dock power first
and display first, a brief reconnect and source loss at the three-second
boundary. An explicit hardware action remains independent of Caffeine
and idle blockers. For sleep or hibernation use the same coverage,
single commitment and recovery rules with the matching capability.
Do not race another sleep in progress or bypass a logind refusal.

Today [output recovery](../compositor/src/output.c) can re-enable the
internal output after the last external disconnect even with the lid
closed. This protects against a session with no reachable output.
Preserve that recovery while keeping a closed panel physically dark.
Track lid blanking independently from idle blanking so pointer motion,
Caffeine or an idle wake cannot light it. On opening, clear only the
lid restriction, recompute the layout and retry a failed modeset. A
logical output in a test cannot establish actual backlight behavior.

Read the current lid level again on resume, sensor replacement and seat
reactivation. A missing switch or unreliable reading means unknown. Cancel
undispatched overrides and synthesize no close event. If the internal
panel is the only output, allow deliberate local keyboard input to bring
it back behind the lock when the level is unknown. A missed lid-open event
must never leave the user with an unrecoverable black screen.

### Power key

Consume a physical press and its matching release from the same device
only while the override is armed. Ignore repeats and orphan releases.
Cancel on unplug, seat loss, lock transition, sleep or any change of
handler. Dispatch once for a release before two seconds of monotonic time.
At two seconds or later consume the release without a short action.
Keep a release provisional until the input batch completes.
[wlroots can release keys before destroying the keyboard](../compositor/src/keyboard.c#L678-L681).
Discard the gesture on destruction or device generation change. Never
infer a short press from a missing release or a key held across resume.

On a voluntary policy change with the key down, cancel Vela's action
and defer handing control back until release. Logind can decide its
[short action on release](https://github.com/systemd/systemd/blob/main/src/login/logind-button.c#L323-L338).
Order across the two input readers is independent. A forced loss of the
descriptor or a handoff cannot guarantee suppression of a system action.
After a lost release require fresh device state before rearming.
Logind uses the [same handling path](https://github.com/systemd/systemd/blob/main/src/login/logind-button.c)
for short and long presses. Tell users that overriding the key also
replaces its software long-press action. Suppress the short action after
a long press. Leave firmware emergency behavior untouched. When locked,
never open a shell prompt above the locker.

## Display and keyboard lighting

### Display brightness keys

Add `XF86MonBrightnessUp` and `XF86MonBrightnessDown` to the
[shared binding table](../common/shortcuts/table.c) with the volume
keys' repeat and priority rules. Use the output under the pointer as
specified in [Brightness](brightness.md#10-later) and requested in
[#337](https://github.com/vela-desktop/vela/issues/337). Keep that target
for one press including repeats. Stop on removal or replacement. Never
redirect an unsupported external monitor's key to the laptop panel.

The [repeat path](../compositor/src/keyboard.c#L377-L401) runs the binding
again and [the shell command](../compositor/src/shell.c#L48-L50) looks
up the active output each time. Capture the keyboard instance, physical
key, press ID and target instance at key-down instead. Associate repeats
and release with that press. Two keyboards can hold the same key
independently. Pointer motion never retargets a press. Cancel the series
on device loss, seat change, sleep or reconnect. Drop stale completions.

Use the [brightness model](../shell/src/brightness.cpp) and command
path behind the wheel. Use its step of two percentage points. Advance by at
least one device unit on coarse hardware. Respect the helper's minimum
and OLED safeguards. Keep logind for built-in backlights and DDC/CI
for external displays. Leave `brightness=no` and unsupported outputs
alone. No software dimming.

The sliders currently request live reads only while visible. On the
first key of a burst, refresh a stale baseline asynchronously and
accumulate repeats against the latest target. Add a relative step
request with an output instance token, checked in the compositor just
before applying it. A connector name can be reused. Complete the read
even when the level is unchanged. On a timeout drop the step instead of
writing from a stale value. Coalesce pending writes.
Reconcile firmware changes without turning a reported value into
another increment. On devices that deliver both a key and a firmware
change, validate a single step per press. Offer firmware-only handling
for that trigger if both paths cannot be distinguished reliably.

Show one volume-style on-screen display (OSD) on the target monitor.
Update it in place, show the requested level immediately and correct it
to the confirmed value on rounding, timeout or refusal. Explain when the
monitor is unavailable. Keep keyboard focus unchanged. While locked,
allow the hardware adjustment and suppress shell overlays above the lock.

### Keyboard backlight

Use UPower's [keyboard backlight interface](https://upower.freedesktop.org/docs/KbdBacklight.html).
Discover devices through `EnumerateKbdBacklights` when available and
try the legacy single object on older services. Query the native maximum
and current integer level. Hide the control if unavailable. Show a
switch for a single on level or discrete steps including Off for several.
Identify devices separately. Reuse the per-press context above. A key
controls the sole backlight or one positively matched to that keyboard.
The LED's native path and signal source alone cannot identify a press.
With ambiguous devices require an explicit target in Keyboard settings.
Until selected, leave the lights unchanged.

Handle brightness up, down and toggle. Toggle restores the last confirmed
nonzero level for that device, defaulting to its maximum. Use one native
step per press, with repeat only on up and down. Show a keyboard-specific
OSD with the same focus and lock rules. Prefer `BrightnessChangedWithSource`
to follow firmware keys and external changes. Fall back to the older
signal without double-counting. If firmware and software both receive a
key and cannot be distinguished reliably, use firmware-only handling for
that device and update the OSD from confirmed changes. Drop outstanding
writes on removal and refresh after resume. Never replay a previous
device's level on a new one.

## Battery details, history and charging

Reuse the [P0 pack inventory](#source-and-battery-state). Fetch additional
[device details](https://upower.freedesktop.org/docs/Device.html)
on demand while the page is open. Keep each pack separate from the
aggregate, UPS and peripherals. For multiple
packs show an identifiable selector and invalidate pending reads on
removal or replacement. Never use a serial number as a display label.

### Health

Show current charge separately from health. Display design and present
full energy in Wh, remaining energy, rate in W with direction, technology,
cycle count and capacity when reported. Prefer `Capacity` for health.
If missing, a valid pair of positive `EnergyFull` and `EnergyFullDesign`
readings allows a clearly labeled estimate of their ratio in percent.
Omit unsupported or inconsistent readings, including negative cycle counts.
Missing information is never evidence of a worn-out battery.

### Last 24 hours

For devices with `HasHistory`, request `GetHistory` for charge (%) and
rate (W). [UPower 1.91.6](https://gitlab.freedesktop.org/upower/upower/-/blob/v1.91.6/src/up-history.c#L201-229)
searches backwards over 95% of the requested span. Request 26 hours
and clip to the last 86,400 seconds at the time of the request. Accept
oldest-first or newest-first samples. Normalize direction within continuous
runs, preserve clock jumps, reject future samples and collapse identical
duplicates. Never sort across discontinuities. Bound and downsample to
roughly 288 points per series before plotting. Use timestamps and
reported charging state. Distinguish charging from discharge in text and
line style. Leave periods without observations and clock discontinuities
blank. Label sleep only if another source confirms the interval.
Do not interpolate across a device change or infer energy for an unobserved
interval. Label partial coverage and provide a textual range and time span.

Fetch on opening, pack selection or explicit refresh. Cancel stale results
when leaving the page. Use only the history the service provides. No
background sampler, local usage database, application attribution or
telemetry. Keep current readings usable with no history.

### Maximum charge

A charge ceiling limits future charging. It does not set the low warning
or force the battery to discharge. Explain that it can persist across
sessions and affect other operating environments. Apply it only on an
explicit user request. Identify the affected batteries and whether the
provider retains a shared or independent preference before enabling writes.

| Capability | Control |
|---|---|
| No charge limit support or only a start threshold | Omit the maximum control. Keep health and history available. |
| Multiple packs and shared or unverified persistence | Show per-pack readings and explain the shared or unknown scope. Keep changes disabled. |
| Firmware chooses the limit | Offer an optimized charging switch. Never invent a percentage. |
| A configured maximum is readable | Offer a switch labeled with the configured ceiling. Show the start threshold when meaningful. |
| An authorized provider can set and confirm a numerical ceiling | Offer only its valid range and steps, preserving the start threshold and the provider's ordering constraints. |

Check `ChargeThresholdSupported` and `ChargeThresholdEnabled`. Decode
`ChargeThresholdSettingsSupported` when present. Ignore unset sentinel
values. UPower exposes `EnableChargeThreshold` for configured or firmware
limits. Its start and end properties are read-only. This is the first
implementation path for 0.3. An editable percentage needs a separately
verified writable provider. The [Linux power supply ABI](https://www.kernel.org/doc/Documentation/ABI/testing/sysfs-class-power)
allows hardware rounding. Direct privileged writes from Settings, a
generic root helper and changes to device permissions are excluded.

In [UPower 1.91.6](https://gitlab.freedesktop.org/upower/upower/-/blob/v1.91.6/src/up-device-battery.c#L705-729)
the service writes a shared `charging-threshold-status` file before
applying the hardware change. It [reads that state on insertion](https://gitlab.freedesktop.org/upower/upower/-/blob/v1.91.6/src/up-device-battery.c#L447-494).
On a single-pack machine explain that this may affect a future replacement.
On multi-pack systems allow per-pack changes only after verifying isolated
persistence through restart and replacement. If scope is uncertain, show
readings only. Check scope before applying the capability table.

Use the service's normal authorization. Confirm the enabled state
separately. A configured percentage may remain visible when disabled.
Show an effective maximum only if the provider can read back the actual
hardware value, including any rounding. On denial, timeout,
unplug or a competing change discard the pending value and re-read that
same pack if still present. A hardware error after persistence may still
affect the next startup. Report that uncertainty and refresh after a
service restart. Never retry a write on a replacement battery,
force a setting at login or restore an old ceiling on logout.

## Implementation stages

The 18 proposed features for 0.3 share one additional prerequisite,
protection across sleep. Priorities order implementation and testing.
Each row describes a user-visible result to demonstrate.
Existing features in [the baseline](#starting-point) stay covered
throughout. Hardware-dependent controls appear only where supported.

### P0 — Daily use

Develop in the order below. The third step strengthens the existing
lock path and is a prerequisite for the automatic suspend item. Keep
automatic suspend disabled until protection, inhibitor routing and job
lifetimes pass together. The reasons panel can follow in P1.

| Item | Acceptance example |
|---|---|
| P0.1 · Independent power source | Identify the physical packs even with a UPS attached. A paused charge selects Plugged in with AC online. Restarting UPower never invents a source. |
| P0.2 · Separate screen and suspend times | Set 5 and 15 on battery and 10 and Never on AC. Reconnect and verify both columns, including an explicit legacy zero. |
| P0.3 · Protection across sleep | Start and external sleep stay protected through concurrent authentication, shell loss, hotplug and recovery. |
| P0.4 · Inhibitor coordination | Overlap video, Caffeine, ScreenSaver, portal and logind requests. Restart only the affected timer when its last blocker ends. |
| P0.5 · Transfers and updates | Concurrent jobs defer suspend through cleanup. A surviving package manager stays protected. Cancelled or failed work leaves no orphan request. |
| P0.6 · Automatic suspend | At minute 15 queue one request with or without screen-off. Input processed before commitment cancels it. Wake returns to an interactive lock. |
| P0.7 · Display keys and OSD | With Settings closed hold a key, move the pointer and unplug mid-repeat. No write reaches another output. |

### P1 — Mobile work

| Item | Acceptance example |
|---|---|
| Time remaining | A valid discharge estimate appears and disappears when unknown. |
| Time to full | Charging shows its own estimate. Pausing or unplugging clears it immediately. |
| Automatic energy saving | Crossing the threshold once acquires one temporary request. Repeated readings and disabled notifications do not change this. |
| Profile restoration | Turn the quick saver off after starting in Performance. Verify the provider's actual result and no overwrite of an intervening manual choice. |
| Per-source preferences | Switch AC to battery during sleep. Apply the current preference once after resume, preserving another application's hold. |
| Lid actions | Exercise system handling and an override, with and without a dock. Detach while closed, reopen and recover after sensor loss. |
| Power button actions | Exercise releases just below, at and above two seconds, repeats, a lost release, denied ownership and a seat switch. |
| Keyboard backlight | Adjust, toggle and restore a native level. A firmware press changes it once. Test missing and multiple devices. |
| Reasons for staying awake | Show overlapping reasons, remove the correct one as each owner exits and protect other sessions' details. |

### P2 — Battery care

| Item | Acceptance example |
|---|---|
| Health | Two packs with different capacities and one unknown cycle count remain distinguishable after a hot swap. |
| Usage history | Compare a 24-hour view with the provider's samples. Preserve gaps, empty history and rate direction through a clock change. |
| Maximum charge | Test unsupported, start-only, firmware and configured limits, refusal and replacement while pending. Test shared persistence after restart and rounding on any editable provider. |

## Release evidence

### Automated coverage

The P0 implementation separates reproducible tests from the device
measurements below. The following checks run without changing host power.

| Test | What it exercises |
|---|---|
| [Power policy](../shell/tests/powerpolicy_test.cpp) and [Settings](../tests/functional/test_settings_text.py) | Legacy and fractional durations, concurrent edits, malformed files, requested state, stale acknowledgements and lost connections. |
| [Controller](../shell/tests/powercontroller_test.cpp) and [deadlines](../compositor/tests/power_test.c) | Two private peers and a deterministic compositor clock. Blockers, new input, query retries and changes to configuration or lock coverage revoke old permissions. |
| [Sleep](../compositor/tests/sleep_test.c), [locker](../compositor/tests/lock_launcher_test.c) and [SleepGuard](../shell/tests/sleepguard_test.cpp) | A private logind fixture and test lock client cover delay ownership, late unlocks, restart, refusal and reconciliation. |
| [Display recovery](../compositor/tests/output_recovery_test.c) | Simulated initial modeset failure, recovery without another hotplug, bounded retries and removal of the final panel. Direct KMS testing is still required. |
| [Portal recovery](../shell/portal/test_portal.py) | A public request survives a backend crash. An unconfirmed request is discarded. Failed persistence cannot acknowledge a release. |
| [ScreenSaver](../compositor/tests/screensaver_test.c) and [public portal](../tests/functional/portal_integration.py) | Independent cookies, locked timeouts, the distribution frontend, a sandboxed client and delegation to installed GTK and KDE backends. |
| [Files](../explorer/tests/transfers.cpp) and [updates](updates.md) | Concurrent transfers, cancellation, scope rejection, observer death and a surviving installer fixture. |
| [Brightness keys](../tests/functional/test_brightness.py) | Simulated devices and multiple headless outputs, two keyboards, removal during repeat, firmware changes, focus and OSD behavior. |

Keep the time and policy decisions deterministic with a fake monotonic
clock. Extend [session tests](../tests/functional/test_session.py),
[SleepGuard tests](../shell/tests/sleepguard_test.cpp),
[battery notices](../shell/tests/batterynotices.cpp),
[service controls](../shell/tests/requested_switches.cpp),
[display tests](../settings/tests/displays_test.cpp) and
[backlight tests](../tests/functional/test_brightness.py). Use private
system and session buses with fake services, a private display, isolated
XDG directories and fake devices per [testing](testing.md). Use disposable
package fixtures and fake package managers for updater tests. No host
sleep, monitor changes, real credentials or writes to live batteries.

Inject cancellation at each asynchronous boundary. For each regression
reproduce the failure on the base where feasible and retain a working
control case. Record transition IDs, the number of calls and observed
policy changes in the test harness. No per-input logging in production.

| Fixture | Required observation |
|---|---|
| Old installation, missing files, shell-only settings, read error, invalid marker, failed second write | No unexpected automation. A custom 7-minute timeout, explicit zero and the remaining defaults survive one edit and restart. |
| Bluetooth battery only, UPS only, UPS plus laptop, full pack offline, weak charger, UPower restart | Machine type, source and direction stay distinct. No missed or duplicate system alerts. |
| Reconnect the shell at 4:59 of a five-minute screen interval, then repeat with source churn | The original local lock still fires without human input. Test Move/Size, media keys and locker input as control cases. |
| Delay a socket reply, inject input or grant a job before commitment, then repeat just after it | A successful cancellation results in zero calls. A committed request results in one. A lost reply or shell restart never duplicates the call. |
| Hold a second delay, complete a simulated unlock before and after resume, cancel sleep, lose logind or restart shell and compositor separately | Stale authentication never restores focus. A fresh authentication works after recovery. Saturate all general client slots and repeat external sleep. |
| Mix shell and compositor versions, drop a preparation signal or lose a whole sleep cycle during a bus outage | Keep one steady-state guard, fail closed on uncertain coverage, recover with fresh authentication and never arm automatic sleep during handover. |
| Delay, fail or reorder presentation events, replace a connector under the same name, wake a blanked display | Only a protected presentation on the current instance qualifies. Pending automatic sleep cannot use stale coverage. |
| ScreenSaver requests from two bus clients, bus name taken, bus loss, portal flags 4, 8 and 12 | Verify independent lifetimes, idle notifications, cancellation before acquisition, Close and client exit, including manual lock and dark displays. |
| Restore across filesystems, cancel an archive, terminate an updater with a fake package manager still running | Protection spans handoff and cleanup. Test shell restart, observer absence past an idle deadline, final child exit and both channels from terminal and Settings. |
| PPD and TuneD, voluntary release signal before or after reply, external revocation, provider replacement and lost cookie | Source changes and low battery switch once. Never release a foreign hold or write a cached profile. |
| Power key down, synthetic release then keyboard destruction, handler change while held, two brightness keys on separate keyboards | No accidental short action or crossed target. A firmware change plus a key produces one step. |
| Reverse history, duplicates, partial data, clock jump, shared threshold state and hardware failure after persistence | Clip to the requested day without bridging gaps. Re-read after restart or pack replacement without a write. |

### Installed services

For laptop qualification include UPower, logind with the compositor's
libsystemd integration, the portal frontend and the Vela Inhibit backend
in the normal supported install. Check the Arch, Fedora, Debian-family
and NixOS packages explicitly before enabling defaults. Never depend on
another desktop pulling these services in. A profile provider is optional.
Respect the distribution's existing choice.

P0.1 includes UPower in both Arch packages and recommends it in the RPM
and DEB packages. NixOS already enables it by default. This supplies
battery reporting on a standalone laptop without another desktop installed.
On minimal installations that omit recommendations, install UPower for
these readings. The profile provider remains independent.

Check capability loss on the running session as well as clean startup.
Without UPower keep local screen controls and hide unavailable battery
features. Without logind keep the local lock, disable sleep automation
and release hardware overrides. Without an effective portal route or
session idle service, withhold automatic suspend until inhibition is
available. Explain the missing prerequisite in Power. Unrelated desktop
features must keep working. Never change global services at login.

### Physical qualification

The [lid PR](https://github.com/vela-desktop/vela/pull/302#issuecomment-7043535842)
has positive feedback for an external USB-C dock plus HDMI. Reproduce the
whole sequence on the candidate. Keep screen wake after idle
([#410](https://github.com/vela-desktop/vela/issues/410)) separate from a
machine suspend cycle. Coordinate coverage with the
[physical GPU test plan](https://github.com/vela-desktop/vela/issues/494).

Run the following checks on **one Intel laptop and one AMD laptop**, both
with integrated graphics only. Use installed packages and a physical DRM
session on each machine.

- Complete 100 suspend/resume cycles per machine, split among idle, Start
  and lid. Include AC changes while asleep, a locked session and an
  external monitor added during the transition. Verify system sleep from
  the system journal as well as a usable lock screen on wake.
- Complete 50 dock cycles per machine, including a closed-lid detach,
  a power-only dock, USB-C renegotiation and a disabled external monitor.
  With the lid closed and idle suspend set to Never, blank a directly
  connected HDMI display with and without an external keyboard. Compare
  System default with an explicit override and identify who requested
  any sleep. Test both event orders on USB-C detach and a brief reconnect.
  Check reachable windows, actual panel light and saved layout. Exercise
  100%, 125% and 150% scales, mixed refresh rates from 60 to 360 Hz and
  VRR where available. Record missing combinations.
- Require zero exposed desktop frames before unlock, lost sessions,
  duplicate sleep requests or unrecoverable screens. Verify local input,
  Wi-Fi, sound, Bluetooth and a real video call after resume. Test portal
  requests in a sandboxed application. Exercise manual refusals too.
- On fresh supported distribution installs verify UPower, logind, the
  selected profile provider and portal route. Repeat without each optional
  service. Record the actual sleep mode, firmware, kernel, driver, GPU,
  display topology, service versions and candidate commit.

Use a recognizable test image on the desktop and an external recording
of each physical output synchronized with the transition. Verify that
the setup can detect a single deliberately displayed test frame in an
unlocked control run at that refresh rate. Missing capture coverage
remains unverified. A journal entry, a black frame or `hidden` alone
cannot establish both privacy and an interactive locker. Measure resume
from the wake trigger to the first visible response to a harmless local
input on the lock screen. Include failed and timed-out cycles in the report.

### Cost and reporting

Use the [performance method](performance.md) and
[Vela Bench energy accounting](../benchmarks/energy.md). Compare the
implementation base on `main` and the candidate on the same laptop with
identical build flags, panel brightness, refresh, power mode, workload
and radios. Alternate at least five paired runs. Hold profiles equal for
the overhead comparison, then measure automatic saving separately with
completion time alongside energy. Report individual values, medians and
spread. Repeat inconclusive runs before drawing conclusions.

Use a separate, versioned laptop workload. The [existing resource test](../benchmarks/vela_bench/platform_workloads.py#L531-L535)
validates a 30-second idle window and its [installed plan](../benchmarks/resources.md)
can inhibit idle. Keep that test unchanged. For the 30-minute overhead
runs disable screen-off on both builds and idle suspend where available.
Leave Caffeine off. Replay the same timed reading, typing and video inputs
only in the active workload.
Measure normal defaults and automatic saving in separate runs. Use the
same local media, player, brightness, charge range and thermal starting
conditions. Record elapsed time, completed work and battery Wh. Reject
power-source changes and incomplete samples. With multiple packs use
validated whole-machine metering or report energy as unsupported.

| Proposed budget | Measurement |
|---|---|
| No new continuous polling or redraws on a static desktop | Compare timer activity, frame submissions and bus traffic with Settings and OSD closed. Report voluntary context switches separately from actual wakeups. |
| Less than 5 MiB additional idle PSS | Compare the combined PSS of the shell, compositor and resident portal or job components after opening and closing Power and allowing resources to settle. |
| At most 5% more whole-machine energy than the base at equal settings | Compare median paired percentage changes separately for screen-on idle and active work, 30 minutes each. An unsupported reading cannot pass. |
| No measurable regression in recovery | Compare median and 95th percentile time to an interactive lock screen for each shared trigger with matched cycle counts, machine and sleep mode. Report candidate-only idle cycles separately. A repeatable increase above capture resolution fails. |

Measure eight hours suspended separately using battery energy before and
after, elapsed wall time and recorded wake events. Never extrapolate this
from active samples or component counters. Compare a working reference
desktop on the same hardware for context. Report unsupported readings,
tests not run, skipped cases and failures explicitly. Headless results
alone cannot qualify a laptop. These are proposed criteria. No candidate
measurements have been collected for this design.
