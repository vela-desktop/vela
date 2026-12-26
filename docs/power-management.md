# Laptop power management in Vela 0.3

> **Status:** Proposed. **Checked:** 26 December 2026, `669e380f`.
>
> **Remaining:** Review the defaults and service boundaries, implement the
> [three stages](#implementation-stages) and collect
> [physical evidence](#release-evidence) on Intel and AMD laptops.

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

## What ships today

| Area | Behavior at the checked revision | Boundary of the change |
|---|---|---|
| [Power page](../settings/qml/pages/PowerPage.qml) | One screen timeout, optional lock, manual profiles, battery status and alerts. [Mobility Center](../shell/src/systemactions.cpp) opens this page too. | The System page mentions sleep and battery usage. The timeout only powers down displays. There is no usage graph. |
| [Inactivity](../compositor/src/lock.c) | Input, timed or indefinite Caffeine and active Wayland idle inhibitors already drive the compositor's timer. The default is ten minutes, with a five-second interval between idle lock and screen-off. | Add a separate deadline for suspending the computer. Keep the existing Caffeine menu and countdown. |
| [SleepGuard](../shell/src/sleepguard.cpp) | Start checks suspend and hibernate support. The shell handles `PrepareForSleep`, waits for the compositor to hide the desktop and reports refusals. | Preserve interactive actions and the [lock handshake](start-menu.md#71-power). Add a noninteractive path for automatic requests. |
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

Proposed defaults for a new laptop installation follow. The two columns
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
at 20% as a separate choice, initially on for new laptops with temporary
profile support. A warning, a performance change and a charging limit
each have their own control. Changing one leaves the other two alone.

For upgrades, use an existing explicit `screen-off` value for both columns
until overridden, including zero. Preserve `lock-on-idle`, notification
preferences and manual profiles. For an existing installation with power
preferences, leave the new suspend and saver automations off until selected.
Treat an installation with no saved power preferences like a new installation.
At the first power preference edit, save the defaults version (legacy or
0.3) in `vela.conf` atomically with the edit. For a first edit targeting
`vela-shell.conf`, persist the version in `vela.conf` first and abort the
edit if it fails. Never infer the version again from later changes.
Never infer laptop defaults solely from a peripheral or UPS. Without a
system battery, keep the current single screen timeout, optional lock and
available manual profiles. Offer manual opt-in to a suspend timeout.

Keep the screen and suspend durations in [vela.conf](configuration.md),
in minutes with zero meaning Never. Store the two sources separately.
Retain the existing keys as fallbacks for older configurations. Put
per-source profile choices, saver threshold and hardware action choices
with the shell's existing power preferences in `vela-shell.conf`. Validate
each value independently. Write only the edited preference, preserve
unrelated keys and restore the old control on save failure. Reading a
configuration must never rewrite it.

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
| Compositor | Tracks input, active idle inhibitors, Caffeine, timeouts, lid and enabled outputs. Applies display changes, confirms lock coverage and reports when suspend is due. |
| Shell | Combines source, settings, session activity and inhibitors. Owns temporary requests, decides whether a deadline is still valid and calls logind through SleepGuard. |
| UPower | Reports the power source, aggregate charge, individual batteries, history, available charge controls and keyboard lights. Owns critical battery action. |
| Logind | Authorizes and executes sleep. Handles hardware actions by default. Reports the active session and sleep transitions. |
| Power profile provider | Reports available and effective modes, owns temporary profile requests and resolves competing requests. |

Extend the [private compositor connection](security-model.md#command-socket)
with a versioned snapshot on subscription and on each policy change. Include
the policy revision, idle generation, due state, inhibitor state, lid,
external display availability and a layout generation. The shell supplies
the current source and any session-level idle inhibition. The compositor
reads the configured durations on reload. Send changes at transitions,
never a stream of input events or a once-per-second countdown. Reuse
`watch lock` and its fresh `lock-state` reply for lock confirmation.

Only the active local Vela session on the physical seat may apply automatic
policy. Nested, headless and test sessions never act on the host. On loss
of session activity, drop pending requests and release Vela's temporary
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

Use [UPower](https://upower.freedesktop.org/docs/UPower.html) `OnBattery`
for the source and `DisplayDevice` for aggregate battery readings.
Keep source, presence, charging state and percentage independent. For
example, a laptop can report external power, 80% charge and pending
charge. Show **Plugged in · 80% · Charging paused**. Only attribute the
pause to a limit when confirmed by the device.

Share one interpretation of UPower readings between SystemStatus and
[UPowerBatteries](../shell/src/upowerbatteries.cpp). The latter already
recognizes pending states. The former currently displays every state
other than charging or fully charged as discharging. Preserve unknown,
empty, pending charge and pending discharge as distinct states. Keep
the aggregate and peripheral [alert rules](battery-notifications.md#4-when-to-tell)
and never count a physical pack twice.

Subscribe before requesting the initial values. Reconcile on owner,
device and property changes and on resume. Invalidate an undispatched
sleep request immediately on a source change. During USB-C negotiation
coalesce source changes for one second before applying a new policy.
Show confirmed battery readings as they arrive. If the source is unknown,
preserve the existing screen policy, cancel pending automatic suspend
and release source-dependent profile requests. Retry on service recovery.
Never treat loss of UPower as unplugging the charger.

Show `TimeToEmpty` during discharge and `TimeToFull` during charging.
Use positive, current estimates only. Round to minutes and mark them as
estimates. Drop an old estimate on a direction change, restart or wake.
When unknown or paused, show charge and state alone. Keep the critical
warning independent of estimates, saver mode and Caffeine. Mention the
system action only when `GetCriticalAction` confirms it. Vela never
schedules a competing critical shutdown or hibernation.

## Inactivity and sleep

Measure both deadlines against the same monotonic time of last activity.
At 5 and 15 minutes, lock at minute five, power the screens down after
the existing lock interval and request suspend at minute fifteen. The
five-second interval never extends the suspend deadline. If suspend
comes first or both expire together, take the lock and suspend path
once. If sleep is unavailable, the screen deadline still applies.

| Transition | Required result |
|---|---|
| Key, pointer, touchpad activity or lid opening | Invalidate the current deadline, cancel any pending automatic request and rearm both timers. Input on the lock screen counts too. |
| Screen turns off, the session locks, or a new window draws | Keep the suspend deadline. Compositor work and display changes do not count as user input. |
| Last applicable inhibitor ends | Give the user a full interval for the affected action. A transfer ending must leave a sleeping screen off. |
| Source or relevant setting changes | Cancel the pending action. Start the new intervals from the change. Do not light an already dark display. Unrelated Settings writes leave deadlines alone. |
| Session reactivated, shell reconnected or computer resumed | Discard missed deadlines. Reconcile source, outputs, lock, inhibitors and service owners before starting fresh intervals. |

### One request per deadline

The [command socket](../compositor/src/command.c) can coalesce updates
and send a reply ahead of a queued snapshot. Keep the due state in every
snapshot until consumed or invalidated. Discard older revisions within
each connection. Never interpret delivery of a notification as permission
to suspend.

1. The shell handles each due generation once. It checks that
   this is still the active session, no sleep or shutdown is underway,
   no relevant inhibitor applies and logind answers `yes` to `CanSuspend`.
   A challenge, missing service or unknown answer defers automatic sleep.
2. Use the existing compositor lock path even when idle lock is off.
   Wait for a **fresh** confirmation that the session is locked and the
   desktop hidden on every enabled output. A hotplug invalidates coverage.
   Outputs already powered off must display the lock before desktop
   content on wake. They need no wake-up just to confirm the lock.
3. Recheck inhibitors and the generation after asynchronous work. Ask the
   compositor to validate and consume the deadline against current input,
   policy, layout and lock state immediately before dispatch. Cancel on any
   mismatch, timeout or disconnect. A cancelled request never unlocks
   an already locked session.
4. Issue one noninteractive `Suspend` through
   [login1](https://www.freedesktop.org/software/systemd/man/latest/org.freedesktop.login1.html).
   Never override inhibitors or prompt for a password on an idle timer.
   After dispatch the system owns the transition. A late reply or a
   timeout cannot justify sending a second request.

An external `PrepareForSleep(true)` or shutdown cancels any local attempt
still waiting for confirmation. While a request is outstanding, merge
concurrent sleep signals into the same transition. On refusal, keep the
desktop recoverable, record one reason for Settings and wait for a new
activity cycle or a relevant capability change. On a missing reply
reconcile with logind before rearming. Manual Start actions retain their
interactive authorization and error notifications.

For **all** logind sleep paths, including another program's request,
preserve SleepGuard's delay and fresh check on `PrepareForSleep(true)`.
The delay has a system deadline. Vela can abandon its own automatic
request before dispatch, but cannot veto an external sleep by holding
the delay indefinitely. On `false`, including a cancelled transition,
reacquire the delay, refresh service state and recover outputs. Never
reveal a desktop merely because the locker, shell or compositor restarted.
Keep the [existing recovery rules](security-model.md#screen-lock-across-crashes).

## What keeps the computer awake

An application that needs time to finish writing files should let the
screen turn off. A presentation may need the screen itself. Classify
each request by the action it prevents.

| Request | Idle lock and screen-off | Vela automatic suspend |
|---|---|---|
| Caffeine or an active Wayland idle inhibitor | Defer | Defer |
| Session idle request, including a supported portal idle request | Defer | Defer |
| Files transfer, update transaction or suspend-only request | Allow | Defer |
| Logind blocking `idle` or `sleep` request | Keep the local screen and lock preference | Defer |
| SleepGuard's own `sleep` delay | Allow | Allow preparation |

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

Test the [Inhibit portal](https://flatpak.github.io/xdg-desktop-portal/docs/doc-org.freedesktop.portal.Inhibit.html)
with the installed [portal routes](../session/vela-portals.conf).
Trace idle and suspend requests separately through acquisition, cancellation
and client exit. A portal reply alone proves no effect on Vela. Where a
backend cannot convey the request, provide a session adapter for that
interface before claiming support. Preserve the existing routes for file
dialogs and capture. Never let a sandbox open the private command socket.

### Files and updates

Add a suspend-only request to the session's private compositor connection.
One owning connection per producer can represent concurrent jobs by count.
The first active job acquires it and the last releases it. Acknowledgement
invalidates any pending suspend generation. The shell sees the aggregate
in its power snapshot. This keeps the request alive across shell restarts
and avoids a machine-wide sleep block. Close on disconnect, mark descriptors
close-on-exec and reacquire active requests after compositor recovery.
On acquisition failure expose the loss of protection and let the existing
operation report its own result. Never restart a job to retry inhibition.

- [Files](../explorer/src/fileops.cpp) acquires before worker I/O, after
  resolving preflight conflicts. Cover copy, move, restore, archive creation
  and extraction. Keep the request through sync, verification, publication,
  source removal and cleanup. Cancellation starts cleanup. A retained
  progress card or dismissed window has no bearing on the request.
- [Experimental](../packaging/vela-update) and [Beta](../packaging/vela-update-beta)
  acquire in the unprivileged update path for both terminal and Settings
  launches. A small mode of the existing update tooling can hold the
  connection while the transaction runs. Wait for acknowledgement or a
  bounded failure before the first dependency change, build or install.
  Keep it through the final package operation and cleanup. Preserve exit
  status and signal handling. Never pass the connection through privilege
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

**Manual choice.** Settings and Quick Settings share the list of offered
profiles and the effective mode. For an explicit permanent selection,
release Vela's hold first, re-read the mode and write `ActiveProfile`.
A held mode can already match the selection. If another hold masks the
result, report the effective mode without claiming a lasting change.
Indicate degraded performance when the provider reports it.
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

**Low battery.** Enter once at or below the selected threshold when
`OnBattery` is true and the battery is discharging. External power wins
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
returned to this connection, then re-read the effective mode. If the
provider restores a previous Performance selection, show it. Another
application's hold may win. Never restore a cached profile by writing it
over a newer selection. On `ProfileReleased` honor the new choice and
suppress automatic reacquisition until the next applicable transition.
Persist a manual dismissal across shell restarts within the session.
On service replacement forget old cookies. Release late successful holds
that are no longer wanted on the same connection. No hold survives Vela
losing the active session.

## Lid and power button

Start with **System default** for each trigger. In this mode leave the
trigger with [logind](https://www.freedesktop.org/software/systemd/man/latest/logind.conf.html)
and send no second sleep request. Vela still manages the layout. Never
edit system configuration. A dock recognized by logind and an external
output enabled in Vela can differ, particularly with an external keyboard
or a monitor that the user disabled.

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
trigger. Check for competing handlers. A logind inhibitor suppresses
logind's handler and does not guarantee sole ownership among desktops.
On refusal show System default and the reason. On loss of the input
path, seat, shell connection or service, disarm event handling and
release affected descriptors. Reconcile from fresh state before rearming.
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
| Reopen or reconnect during a pending action | Re-evaluate the layout and respect an explicitly disabled panel. | Cancel any undispatched close action. Opening counts as activity. |

Coalesce USB-C display and source events for one second after the last
change, with a three-second upper bound before resampling the actual
layout. Never act on a stale disconnect, a preview rollback or the
initial closed level alone at login or resume. An already handled close
does not fire again merely because the charger changes. An explicit
lid action follows its own policy even during Caffeine. Check capability
and lock coverage before sleep. Respect logind refusals.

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
handler. Dispatch once on release before two seconds of monotonic time.
At two seconds or later consume the release without a short action.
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
Identify devices separately. A key controls the matching keyboard, or
the sole available backlight. With ambiguous devices let the user
choose the target in Keyboard settings.

Handle brightness up, down and toggle. Toggle restores the last confirmed
nonzero level for that device, defaulting to its maximum. Use one native
step per press, with repeat only on up and down. Show a keyboard-specific
OSD with the same focus and lock rules. Prefer `BrightnessChangedWithSource`
to follow firmware keys and external changes. Fall back to the older
signal without double-counting. Drop outstanding writes on removal and
refresh after resume. Never replay a previous device's level on a new one.

## Battery details, history and charging

Use [UPower device data](https://upower.freedesktop.org/docs/Device.html)
on demand while the details page is open. Enumerate present physical
system batteries with type Battery and `PowerSupply` true. Keep each
pack separate from the aggregate, UPS and peripherals. For multiple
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
rate (W) over 86,400 seconds, targeting roughly 288 points per series.
Bound and downsample returned data before plotting. Use timestamps and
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
explicit user request, separately for each supported battery.

| Capability | Control |
|---|---|
| No charge limit support or only a start threshold | Omit the maximum control. Keep health and history available. |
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

Use the service's normal authorization. Confirm the enabled state
separately. A configured percentage may remain visible when disabled.
Show an effective maximum only if the provider can read back the actual
hardware value, including any rounding. On denial, timeout,
unplug or a competing change discard the pending value and re-read that
same pack if still present. Never retry a write on a replacement battery,
force a setting at login or restore an old ceiling on logout.

## Implementation stages

All 18 items below are proposed for 0.3. Priorities order implementation
and testing. Each row describes a user-visible result to demonstrate.
Existing features in [the baseline](#what-ships-today) stay covered
throughout. Hardware-dependent controls appear only where supported.

### P0 — Daily use

| Item | Acceptance example |
|---|---|
| Independent power source | Connecting a charger with charging paused selects Plugged in. Restarting UPower never selects battery by accident. |
| Separate screen and suspend times | Set 5 and 15 on battery and 10 and Never on AC. Reconnect, restart and verify both columns, including an explicit legacy zero. |
| Automatic suspend | One sleep request at minute 15, with or without screen-off. Input at the deadline cancels an undispatched request. Wake returns to the lock. |
| Inhibitor coordination | Overlap video, Caffeine and a sleep blocker. Screens can turn off after the first two end. Suspend waits a full interval after the third ends. |
| Display keys and OSD | Change the targeted panel from a physical keyboard with Settings closed. Hold the key, unplug mid-repeat and verify no write reaches another output. |

### P1 — Mobile work

| Item | Acceptance example |
|---|---|
| Time remaining | A valid discharge estimate appears and disappears when unknown. |
| Time to full | Charging shows its own estimate. Pausing or unplugging clears it immediately. |
| Automatic energy saving | Crossing the threshold once acquires one temporary request. Repeated readings and disabled notifications do not change this. |
| Profile restoration | Turn the quick saver off after starting in Performance. Verify return to the previous mode without overwriting an intervening manual choice. |
| Per-source preferences | Switch AC to battery during sleep. Apply the current preference once after resume, preserving another application's hold. |
| Lid actions | Exercise system handling and an override, with and without a dock. Detach while closed, reopen and recover after sensor loss. |
| Power button actions | Exercise releases just below, at and above two seconds, repeats, a lost release, denied ownership and a seat switch. |
| Keyboard backlight | Adjust, toggle and restore a native level. A firmware press changes it once. Test missing and multiple devices. |
| Reasons for staying awake | Show overlapping reasons, remove the correct one as each owner exits and protect other sessions' details. |
| Transfers and updates | Concurrent jobs defer suspend through cleanup. A cancelled archive, failed install and a killed client leave no orphan request. |

### P2 — Battery care

| Item | Acceptance example |
|---|---|
| Health | Two packs with different capacities and one unknown cycle count remain distinguishable after a hot swap. |
| Usage history | Compare a 24-hour view with the provider's samples. Preserve gaps, empty history and rate direction through a clock change. |
| Maximum charge | Test unsupported, start-only, firmware and configured limits, refusal and replacement while pending. Verify rounding separately on any editable provider. |

## Release evidence

### Automated coverage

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

Exercise cancellation at every asynchronous boundary. Include a service
restart between request and reply, a lost hold cookie, stale snapshots,
out-of-order confirmations, lock failure, external sleep during lock,
same-name output replacement and a compositor or shell restart with work
in progress. Verify a fresh laptop still has its original defaults after
editing just one value and restarting. Test a desktop with a Bluetooth
battery and no system battery. For each regression reproduce the failure
on the base where feasible and retain a working control case.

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

### Cost and reporting

Use the [performance method](performance.md) and
[Vela Bench energy accounting](../benchmarks/energy.md). Compare the
implementation base on `main` and the candidate on the same laptop with
identical build flags, panel brightness, refresh, power mode, workload
and radios. Alternate at least five paired runs. Hold profiles equal for
the overhead comparison, then measure automatic saving separately with
completion time alongside energy. Report individual values, medians and
spread. Repeat inconclusive runs before drawing conclusions.

| Proposed budget | Measurement |
|---|---|
| No new continuous polling or redraws on a static desktop | Compare wakeups, frame submissions and bus traffic with Settings and OSD closed. |
| Less than 5 MiB additional idle PSS | Sum the shell and compositor deltas after opening and closing Power and waiting for normal resource release. |
| At most 5% more whole-machine energy than the base at equal settings | Measure 30 minutes idle with the display on and a repeatable reading, typing and local video workload separately. Keep the display policy identical during each paired run. |
| No regression in recovery | Report median and 95th percentile time to an interactive lock screen. Investigate any regression against the same machine and sleep mode. |

Measure eight hours suspended separately using battery energy before and
after, elapsed wall time and recorded wake events. Never extrapolate this
from active samples or component counters. Compare a working reference
desktop on the same hardware for context. Report unsupported readings,
tests not run, skipped cases and failures explicitly. Headless results
alone cannot qualify a laptop. These are proposed criteria. No candidate
measurements have been collected for this design.
