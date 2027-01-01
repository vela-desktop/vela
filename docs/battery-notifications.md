# Battery notifications

Design of the notifications Vela shows when a battery runs low: the PC's
own and the peripherals' (mice, keyboards, headsets, game controllers),
whatever way they connect (a Logitech receiver, Bluetooth, USB). Only
UPower is read; there is no backend for any one vendor.

> **Status:** Implemented. **Checked:** 26 December 2026, 0.3 development branch.
>
> **Remaining:** a check in a real session, with a real mouse running low and a laptop. The tests are in §9.

Battery notifications were left out of the first Bluetooth work
([bluetooth.md §3](bluetooth.md#3-scope)) to keep it smaller; this
is where they come back, for every device UPower knows.

## 1. Goals

1. **Right, or silent.** A notification only when the device's own report
   says its battery is low. A guess (a percentage UPower itself marks
   "should be ignored", a 0% before the first reading) never warns.
2. **Once.** Low is told once, and critical once more. A reading that
   bounces between low and normal, a device that reconnects, UPower
   restarting: none of them says it again.
3. **No polling.** Signals only: devices added and removed, each device's
   PropertiesChanged, UPower's owner.
4. **The user decides.** The PC's notifications can be turned off and their
   low level chosen; the peripherals' can be turned off.

## 2. Decisions taken

| Decision | Choice | Consequence |
|---|---|---|
| Source | **UPower only** (§3) | HID++ receivers, Bluetooth (BlueZ's Battery1) and USB devices alike; nothing vendor-specific |
| When a peripheral is low | **UPower's `WarningLevel`** (§4.1) | its thresholds and `UPower.conf` decide, already weighing the coarse `BatteryLevel`; Vela has no thresholds of its own for them |
| When the PC is low | **the user's level**, 20% by default (§4.2) | Settings > System > Power; critical stays UPower's, just before its critical action |
| Rearming | **charging**, or **coming back** with a normal charge (§4.4) | a normal reading while connected doesn't rearm: voltage-based readings bounce |
| Do not disturb | low ones respect it, **critical ones pass** (§5) | the low one waits in the notification center |
| How long critical stays | **the PC's until dismissed**, a peripheral's **expires** like others (§5) | `x-vela-expires`, a hint of Vela's own |
| Switches | the PC's battery (both levels) in Power, the peripherals' in Bluetooth & devices (§6) | off: nothing at all, critical included |

## 3. Where the readings come from

`UPowerBatteries` (shell/src/upowerbatteries.h) follows UPower on the
system bus:

- `EnumerateDevices` at start, after resume and whenever UPower gets a
  new owner. Read the daemon and **DisplayDevice** separately.
- `DeviceAdded` and `DeviceRemoved`.
- Each `PropertiesChanged` refreshes its sender's object path. Inconsistent
  source readings trigger bounded retries of the relevant power devices.
- Each reading is a `GetAll`, async. A reply older than the last request
  for the device, or from a previous UPower, is dropped. Requests are
  numbered across devices, so a device removed and added again at the same
  path never takes a reply owed to its previous self.
- A read that fails (UPower busy, a timeout) is asked again after 1, 2 and
  3 seconds, then left until the device's next signal.

Starting with 0.3, the shell shares this observer with the taskbar and
Quick Settings. It follows line power and the physical system packs
(BAT0, BAT1) for [source detection](power-management.md#source-and-battery-state).
System packs never generate individual alerts. When a UPS occupies
DisplayDevice, the system reading comes from the laptop's packs. Multiple
packs require valid energy and full capacity in Wh for each percentage
calculation. A combined warning requires agreement across the packs.
The stable system identity avoids duplicate alerts on a change of source.

## 4. When to tell

`BatteryAlerts` (shell/src/batteryalerts.h) is the whole policy, pure:
readings go in, "show" and "close" come out. It is tested without D-Bus.

### 4.1 Peripherals: UPower's warning level

UPower already computes `WarningLevel` for every device: from the coarse
`BatteryLevel` when the device reports one (HID++ mice: "low", "normal"),
otherwise from the percentage and its own thresholds, which the system can
change in `UPower.conf`. Vela takes it as it is: Low is low, Critical and
Action are critical, None is normal.

Two exceptions, both about not trusting a guess:

- `BatteryLevel` **Unknown** (not None): nothing is known, whatever
  `WarningLevel` or the percentage say.
- **0%** from a device with no coarse level that isn't discharging: a
  device just connected, before its first real reading.

A device is not present when it is of unknown type, or a battery bay
(`Type` Battery) with `IsPresent` false. Bluetooth headsets report
`IsPresent` false while giving their charge, so it counts only for bays.

### 4.2 The PC: the user's level

The system reading comes from a present DisplayDevice of type Battery
or the physical packs when a UPS occupies that device (§3). While it
discharges, low is **at or under the user's level** (`battery/lowLevel`,
§6), not UPower's low warning: the user's choice wins. Critical is UPower's
`WarningLevel` Critical or Action, just before UPower's critical action
(hibernate, power off). With a state other than charging or discharging
(a charge limit reached, unknown), nothing is told, critical included.

### 4.3 Who a device is

A device's identity is its **vendor and serial**, otherwise its **native
path**, otherwise its object path. HID++ devices can come back under
another object path (`hidpp_battery_0`, then `_1`); the serial stays. The
identity is fixed at a device's first reading for as long as it stays: a
serial that shows up later doesn't make it another device.

### 4.4 Once, and rearming

For each device, what was told: nothing, low or critical.

- **Higher than told:** told. Critical after low closes the low one and
  pops up on its own, even if the low one already waits in the
  notification center.
- **Lower or equal:** nothing.
- **Charging**, fully charged or waiting to charge: **rearmed**, and the
  notification closes, from the notification center too.
- **Normal while connected:** nothing. HID++ batteries measured by voltage
  bounce between low and normal; rearming there would warn again and again.
- **Removed:** what was told stays. Back with the same level: nothing.
  Back with a normal charge (the batteries were replaced) at its first
  known reading: rearmed.
- **Unknown:** changes nothing.
- **The PC's level moved while its charge isn't known:** the first known
  reading decides, as if it had moved then (§6).
- **Dismissed** by the user: still told, until it rearms.

The state lives only in the shell: after the shell restarts, a battery
still low is told once more.

## 5. The notifications

`BatteryNotices` (shell/src/batterynotices.h) shows them through Vela's
notification server.

| | App | Title | Text | Urgency | Expires |
|---|---|---|---|---|---|
| PC, low | Power | Battery low | "18% remaining. Plug in your PC." | normal | like others |
| PC, critical | Power | Battery critically low | "4% remaining. Plug in your PC now." | critical | **no**, until dismissed or plugged in |
| Peripheral, low | Devices | "Logitech MX Vertical battery is low" | "Recharge the device soon.", or "15% remaining. Recharge the device soon." | normal | like others |
| Peripheral, critical | Devices | "... battery is critical" | "Recharge the device now.", or "3% remaining. ..." | critical | **yes**, into the notification center |

The percentage is there only when it is real. A device with a coarse
`BatteryLevel` (HID++ mice: the kernel's `capacity_level`, no `capacity`)
has none: UPower makes one up from the level (low is 10%, "should be
ignored") and Vela leaves it out rather than show a number the device
never gave. Headsets and keyboards over Bluetooth report a real one.

A peripheral without a model is named by its kind ("Mouse battery is low",
"Headset", "Game controller"...), "Wireless device" when the kind isn't
known; its icon is its kind's (`input-mouse`, `audio-headset`...).

Critical notifications pass Do not disturb, the user's and the one while
the screen is shared ([screen sharing](screen-sharing.md) §7); low ones
wait in the notification center. A critical notification normally stays
until dismissed, even when more than four popups crowd it (the oldest
others go into the notification center first); `x-vela-expires` (a boolean hint, Vela's own) makes it
expire like any other: a mouse at its last charge needs to be seen, not to
stay on screen.

On the Orbit taskbar, the PC's low warning offers **Enable energy saver**
when the power service lists `power-saver` and another profile is active.
Only the shell's own warning can offer this action. The server ignores a
client's `x-vela-low-battery` hint. Choosing the action uses the same profile
control as the battery menu. The warning alone never changes the profile.
The `shell-battery-notices` and `shell-notification-activation` tests check
the distinction between system, peripheral and external notifications.

## 6. Settings

In `vela-shell.conf` ([configuration](configuration.md#shell-settings)),
written by Settings and followed live by the shell:

| Key | Default | Settings |
|---|---|---|
| `battery/notify` | `true` | System > Power > Battery notifications: the PC's, low and critical |
| `battery/lowLevel` | `20` | System > Power > Low battery level: 10, 15, 20, 25, 30, 40 or 50%; the file may hold any whole number from 5 to 95, anything else is 20 |
| `battery/devices` | `true` | Bluetooth & devices > Low battery notifications: the peripherals' |

The Power group shows only when the PC has a battery. The peripherals'
switch shows even without Bluetooth: receivers are devices too.

Changes apply at once. Turned off: whatever is shown closes. Turned on: a
battery already low is told. The level raised over the charge: told now;
lowered under it: the low notification closes and comes again at the new
level. A critical one is never closed by the level.

## 7. Not in scope

- Battery levels shown for peripherals outside the Bluetooth page (a
  devices panel in quick settings, the tray). Settings' Bluetooth page
  already shows BlueZ's levels.
- UPower's critical action itself: it's the system's (`UPower.conf`).
- Remembering what was told across shell restarts (§4.4).

## 8. Code

| File | Role |
|---|---|
| shell/src/upowerbatteries.h | UPower on D-Bus, readings out (§3) |
| shell/src/powerstate.h | Shared source, system charge and pack inventory |
| shell/src/batteryalerts.h | the policy, pure (§4) |
| shell/src/batterynotices.h | readings in, notifications out (§5) |
| shell/src/batterysettings.h | the `[battery]` keys, read alike by the shell and Settings (§6) |

## 9. Tests

| Test | What it covers |
|---|---|
| `shell-battery-alerts` | Source and charging state, pack inventory, weighted charge, warnings, unknown and coarse readings, identity, notification thresholds and deduplication |
| `shell-battery-notices` | Fake UPower and logind on a private bus, source negotiation, UPS and pack replacement, delayed and failed reads, resume and restart, notification delivery, expiry, dismissal and settings changes |
| `shell-requested-switches` | Status labels, source, unknown charge and icon state |
| `shell-notification-silence` | `x-vela-expires`; a critical notification that stays kept on screen when the popups are full |
| `shell-config`, `settings-preferences` | the `[battery]` keys, read and written, a bad level ignored |

The original alert tests at `215337ef` used mutation checks on reading,
rearming, thresholds, delivery and retry limits. The old expectation that
the observer stops following BAT0 is superseded in 0.3. The sender-only
test now changes BAT0 and verifies that the aggregate stays untouched.
Two additional regressions were reproduced on a private bus before
fixing them. A conflict with an offline supply needs a fresh reading of
the pack when a UPS occupies DisplayDevice. Re-enabling alerts during
resume must wait for the new percentage.
