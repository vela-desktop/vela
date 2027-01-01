# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Fixed display, brightness and power operations with durable restoration."""

import hashlib
import json
import math
from pathlib import Path
import pwd
import re
import shlex
import stat
import time

from . import BenchError
from .archive import decode_json
from .host import SAFE_ENV, Layout, HostOperationError
from .diagnostics import user_command
from .targets import KSCREEN, WLR_RANDR, measured

# Fixed timing/configuration across targets. The root worker intentionally
# has no operator HOME; ddcutil's default DSA cache otherwise fails at init.
DDC_COMMAND = ("/usr/bin/ddcutil", "--noconfig", "--disable-dynamic-sleep", "--disable-capabilities-cache")
DDC_READ_SECONDS, DDC_READ_ATTEMPTS = 8, 4


def connector(value):
    if not isinstance(value, str) or not re.fullmatch(r"[A-Za-z][A-Za-z0-9_-]{0,63}", value):
        raise BenchError("Invalid physical connector identity")
    return value


class OutputsUnavailable(BenchError):
    """A valid adapter has not announced any connected output yet."""


def normalized_outputs(raw, adapter):
    try:
        data = decode_json(raw)
    except ValueError as exc:
        raise BenchError(f"Malformed {adapter} output JSON: {exc}") from exc
    display = measured(adapter).display
    if display == KSCREEN:
        if not isinstance(data, dict) or data.get("backend") != "libkscreen-wayland-v1":
            raise BenchError("Unexpected Plasma output backend")
        rows = data.get("outputs")
    elif display == WLR_RANDR:
        rows = data
    else:
        raise BenchError("No qualified display adapter for this target")
    if not isinstance(rows, list) or len(rows) > 16:
        shape = f"list with {len(rows)} entries" if isinstance(rows, list) else type(rows).__name__
        raise BenchError(f"Invalid {adapter} output inventory: expected at most 16 outputs, got {shape}")
    if not rows:
        raise OutputsUnavailable(f"{adapter} output inventory is empty: compositor inactive or outputs not announced")
    result = []
    for row in rows:
        if not isinstance(row, dict):
            raise BenchError("Invalid output inventory entry")
        name = connector(row.get("name"))
        if display == WLR_RANDR:
            raw_modes = row.get("modes", [])
            if not isinstance(raw_modes, list):
                raise BenchError("Missing display state")
            modes = []
            for mode in raw_modes:
                if not isinstance(mode, dict):
                    raise BenchError("Invalid advertised output mode")
                width, height, refresh = mode.get("width"), mode.get("height"), mode.get("refresh")
                if (type(width) is not int or type(height) is not int
                        or not isinstance(refresh, (int, float)) or isinstance(refresh, bool)
                        or not math.isfinite(refresh) or refresh <= 0):
                    raise BenchError("Invalid advertised output mode")
                modes.append({"id": f"{width}x{height}@{refresh:.6f}",
                              "width": width, "height": height, "refresh_mhz": round(refresh * 1000),
                              "preferred": mode.get("preferred") is True, "current": mode.get("current") is True})
            current = next((mode["id"] for mode in modes if mode["current"]), None)
            rotation = {"normal": 1, "90": 2, "180": 4, "270": 8,
                        "flipped": 16, "flipped-90": 32, "flipped-180": 64, "flipped-270": 128}.get(row.get("transform"))
            adaptive = row.get("adaptive_sync")
            if adaptive is False:
                vrr = 0
            elif adaptive is True:
                vrr = 1
            elif row.get("enabled") is False:
                vrr = None
            else:
                raise BenchError(f"Cannot verify {adapter} adaptive-sync state")
            position = row.get("position")
            if position is None:
                position = {}
            elif not isinstance(position, dict):
                raise BenchError("Unverifiable current output state")
            item = {"name": name, "enabled": row.get("enabled"), "scale": row.get("scale", 1),
                    "x": position.get("x", 0), "y": position.get("y", 0),
                    "rotation": rotation, "vrr": vrr, "priority": 0, "current_mode_id": current, "modes": modes}
        else:
            item = {key: row.get(key) for key in ("name", "enabled", "scale", "x", "y", "rotation", "vrr", "priority", "current_mode_id", "modes")}
        if type(item["enabled"]) is not bool or not isinstance(item["modes"], list):
            raise BenchError("Missing display state")
        for mode in item["modes"]:
            if (not isinstance(mode, dict) or not isinstance(mode.get("id"), str)
                    or any(type(mode.get(key)) is not int or mode[key] <= 0 for key in ("width", "height", "refresh_mhz"))
                    or mode["width"] > 16384 or mode["height"] > 16384 or mode["refresh_mhz"] > 1000000):
                raise BenchError("Invalid advertised output mode")
        if item["enabled"]:
            if (not isinstance(item["scale"], (int, float)) or isinstance(item["scale"], bool)
                    or not math.isfinite(item["scale"]) or not .5 <= item["scale"] <= 4
                    or item["rotation"] not in (1, 2, 4, 8, 16, 32, 64, 128) or item["vrr"] not in (0, 1, 2)
                    or any(type(item[key]) is not int for key in ("x", "y", "priority"))
                    or item["current_mode_id"] not in {mode["id"] for mode in item["modes"]}):
                raise BenchError("Unverifiable current output state")
        result.append(item)
    if len({row["name"] for row in result}) != len(result) or not any(row["enabled"] for row in result):
        raise BenchError("Ambiguous or entirely disabled output inventory")
    return result


def desired_profile(outputs, primary=None, fixed_mode=None):
    if primary is None:
        candidates = [row for row in outputs if row["enabled"] and row["priority"] == 1]
        if len(candidates) != 1:
            candidates = [row for row in outputs if row["enabled"]]
        if len(candidates) != 1:
            raise BenchError("Cannot resolve exactly one primary output before takeover")
        primary = candidates[0]["name"]
    primary = connector(primary)
    matches = [row for row in outputs if row["name"] == primary]
    if len(matches) != 1:
        raise BenchError("Resolved primary monitor is no longer connected")
    modes = matches[0]["modes"]
    if fixed_mode is None:
        preferred = [mode for mode in modes if mode.get("preferred")]
        if not preferred:
            raise BenchError("Primary output does not advertise a native preferred mode")
        native = max(preferred, key=lambda mode: mode["width"] * mode["height"])
        modes = [mode for mode in modes if (mode["width"], mode["height"]) == (native["width"], native["height"])]
        chosen = max(modes, key=lambda mode: mode["refresh_mhz"])
        fixed_mode = {key: chosen[key] for key in ("width", "height", "refresh_mhz")}
    available = [mode for mode in modes if all(mode[key] == fixed_mode[key] for key in fixed_mode)]
    if not available:
        raise BenchError("Requested physical mode/refresh is unavailable; no alternate mode was selected")
    if (fixed_mode["width"] > 8192 or fixed_mode["height"] > 8192
            or fixed_mode["width"] * fixed_mode["height"] > 16777216):
        raise BenchError("Selected display mode exceeds the bounded 8192x8192 / 16 MiPx capture limit")
    desired = []
    for original in outputs:
        item = dict(original, enabled=original["name"] == primary)
        if not item["enabled"]:
            item["priority"] = 0
        if item["enabled"]:
            item.update(current_mode_id=available[0]["id"], scale=1.0, x=0, y=0, rotation=1, vrr=0, priority=1)
        desired.append(item)
    return {"primary": primary, "mode": fixed_mode, "outputs": desired}


def compare_outputs(observed, wanted, *, priorities=False):
    actual = {row["name"]: row for row in observed}
    if set(actual) != {row["name"] for row in wanted}:
        raise BenchError("Connected output set changed")
    enabled_wanted = [row for row in wanted if row["enabled"]]
    min_x = min((row["x"] for row in enabled_wanted), default=0)
    min_y = min((row["y"] for row in enabled_wanted), default=0)
    # KScreen 6.4+ shifts connected enabled outputs so their minimum origin is
    # (0, 0). Accept either exact saved coordinates or the uniformly shifted
    # zero-origin equivalent when the saved layout had a nonzero minimum origin.
    exact_positions = all(actual[row["name"]]["x"] == row["x"] and actual[row["name"]]["y"] == row["y"]
                          for row in enabled_wanted)
    normalized_positions = ((min_x != 0 or min_y != 0)
                            and all(actual[row["name"]]["x"] == row["x"] - min_x
                                    and actual[row["name"]]["y"] == row["y"] - min_y
                                    for row in enabled_wanted))
    for row in wanted:
        current = actual[row["name"]]
        keys = ("enabled", "scale", "rotation", "vrr") if row["enabled"] else ("enabled",)
        if any(current[key] != row[key] for key in keys):
            raise BenchError(f"Output condition read-back mismatch: {row['name']}")
        if row["enabled"] and not (exact_positions or normalized_positions):
            raise BenchError(f"Output condition read-back mismatch: {row['name']}")
        # Enabled priority 0 means the backend did not advertise an order.
        # Verify every known rank, and the disabled state independently.
        if priorities and row["priority"] > 0 and current["priority"] != row["priority"]:
            raise BenchError("Primary-output priority was not restored")
        if row["enabled"]:
            before = next(mode for mode in row["modes"] if mode["id"] == row["current_mode_id"])
            after = next(mode for mode in current["modes"] if mode["id"] == current["current_mode_id"])
            if any(before[key] != after[key] for key in ("width", "height", "refresh_mhz")):
                raise BenchError(
                    f"Applied mode differs from the recorded physical mode for {row['name']}: "
                    f"expected {before['width']}x{before['height']} at {before['refresh_mhz']} mHz, "
                    f"observed {after['width']}x{after['height']} at {after['refresh_mhz']} mHz"
                )


def display_command(layout, adapter, outputs=None):
    display = measured(adapter).display
    if display == KSCREEN:
        if outputs is None:
            return [str(layout.helper.parent / "vela-bench-desktop"), "--outputs"]
        # Strip non-selected modes so high-mode-count multi-monitor configs stay
        # well under vela-bench-desktop's fixed 64 KiB JSON payload cap.
        compact = []
        for row in outputs:
            modes = ([mode for mode in row["modes"] if mode["id"] == row["current_mode_id"]]
                     if row["enabled"] else [])
            compact.append(dict(row, modes=modes))
        return [str(layout.helper.parent / "vela-bench-desktop"), "--apply", json.dumps(compact, allow_nan=False)]
    if display != WLR_RANDR:
        raise BenchError("Unsupported display adapter")
    if outputs is None:
        return ["/usr/bin/wlr-randr", "--json"]
    command = ["/usr/bin/wlr-randr"]
    for row in outputs:
        command += ["--output", connector(row["name"]), "--on" if row["enabled"] else "--off"]
        if row["enabled"]:
            mode = next(mode for mode in row["modes"] if mode["id"] == row["current_mode_id"])
            transform = {1: "normal", 2: "90", 4: "180", 8: "270", 16: "flipped", 32: "flipped-90", 64: "flipped-180", 128: "flipped-270"}[row["rotation"]]
            command += ["--mode", f"{mode['width']}x{mode['height']}@{mode['refresh_mhz'] / 1000:.6f}Hz",
                        "--scale", str(row["scale"]), "--pos", f"{row['x']},{row['y']}", "--transform", transform,
                        "--adaptive-sync", "disabled" if row["vrr"] == 0 else "enabled"]
    return command


def greeter_environment(sessions, proc=Path("/proc"), *, host=None, run=Path("/run"), desktop=None):
    greeters = [row for row in sessions if row.get("Class") == "greeter" and row.get("Type") == "wayland"
                and row.get("Remote") == "no" and row.get("Seat") == "seat0" and row.get("State") != "closing"]
    if len(greeters) != 1:
        raise BenchError("Controlled P0 needs exactly one Wayland greeter to snapshot/restore the original outputs")
    session = greeters[0]
    identity = session.get("Id", "")
    vt = session.get("VTNr", "")
    if (not re.fullmatch(r"[A-Za-z0-9_-]+", identity) or not session.get("User", "").isdigit()
            or not vt.isdigit() or not 1 <= int(vt) <= 63):
        raise BenchError("Invalid greeter session identity")
    try:
        user = pwd.getpwuid(int(session["User"]))
    except KeyError as exc:
        raise BenchError("Greeter UID no longer resolves in NSS") from exc
    if user.pw_name not in ("plasmalogin", "sddm") or user.pw_uid == 0:
        raise BenchError("Greeter output adapter is currently qualified only for Plasma Login/SDDM")
    runtime = str(run / "user" / str(user.pw_uid))
    try:
        info = Path(runtime).lstat()
        if not stat.S_ISDIR(info.st_mode) or info.st_uid != user.pw_uid or stat.S_IMODE(info.st_mode) != 0o700:
            raise BenchError("Greeter runtime has an unexpected owner, type or permissions")
    except OSError as exc:
        raise BenchError("Greeter runtime is unavailable") from exc

    def environment(env):
        wayland = env.get("WAYLAND_DISPLAY", "")
        if (env.get("XDG_RUNTIME_DIR") != runtime or not re.fullmatch(r"wayland-[A-Za-z0-9_-]{1,64}", wayland)
                or not env.get("DBUS_SESSION_BUS_ADDRESS", "").startswith("unix:")):
            return None
        try:
            endpoint = (Path(runtime) / wayland).lstat()
            if not stat.S_ISSOCK(endpoint.st_mode) or endpoint.st_uid != user.pw_uid:
                return None
        except OSError:
            return None
        return {"uid": user.pw_uid, "gid": user.pw_gid, "vt": int(vt), "environment": {**SAFE_ENV, "HOME": user.pw_dir,
                "XDG_RUNTIME_DIR": runtime, "WAYLAND_DISPLAY": wayland,
                "DBUS_SESSION_BUS_ADDRESS": env["DBUS_SESSION_BUS_ADDRESS"], "QT_QPA_PLATFORM": "wayland"}}

    # Plasma Login's compositor/greeter live under user@UID.service, not the
    # logind session scope. WAYLAND_DISPLAY is imported into the manager
    # after its start, so /proc/PID/environ is not an authoritative source.
    manager_error = "no native user bus"
    if host is not None:
        try:
            info = (Path(runtime) / "bus").lstat()
            if not stat.S_ISSOCK(info.st_mode) or info.st_uid != user.pw_uid:
                raise BenchError("user bus is not an owned socket")
            bus = "unix:path=" + runtime + "/bus"
            manager = {"uid": user.pw_uid, "gid": user.pw_gid, "environment": {**SAFE_ENV, "HOME": user.pw_dir,
                       "XDG_RUNTIME_DIR": runtime, "DBUS_SESSION_BUS_ADDRESS": bus}}
            result = host.run(greeter_command(manager, ["/usr/bin/systemctl", "--user", "show-environment"]), check=False, timeout=5)
            if result.returncode:
                raise BenchError("user manager environment query failed")
            env = {"XDG_RUNTIME_DIR": runtime, "DBUS_SESSION_BUS_ADDRESS": bus}
            for line in result.stdout.splitlines():
                key, separator, value = line.partition("=")
                if separator and key in ("WAYLAND_DISPLAY", "XDG_RUNTIME_DIR", "DBUS_SESSION_BUS_ADDRESS"):
                    parsed = shlex.split(value)
                    if key == "WAYLAND_DISPLAY" and not parsed:
                        continue
                    if len(parsed) != 1:
                        raise BenchError("user manager returned a malformed display variable")
                    env[key] = parsed[0]
            if env["DBUS_SESSION_BUS_ADDRESS"] != bus:
                raise BenchError("user manager returned a foreign bus address")
            if not env.get("WAYLAND_DISPLAY"):
                # Direct kwin_wayland (as shipped by Plasma Login) need not
                # export WAYLAND_DISPLAY. Resolve its actual listening socket
                # by matching SO_PEERCRED with the org.kde.KWin bus owner.
                helper = desktop or Layout().helper.parent / "vela-bench-desktop"
                result = host.run(greeter_command(manager, [str(helper), "--resolve-wayland"]), check=False, timeout=8)
                if result.returncode:
                    raise BenchError("KWin socket validation failed: " + result.stderr.strip()[-1000:])
                endpoint = decode_json(result.stdout)
                if (not isinstance(endpoint, dict) or type(endpoint.get("schema")) is not int or endpoint["schema"] != 1
                        or endpoint.get("method") != "kwin-socket-peer-v1" or not isinstance(endpoint.get("wayland_display"), str)
                        or type(endpoint.get("uid")) is not int or endpoint["uid"] != user.pw_uid
                        or type(endpoint.get("pid")) is not int or endpoint["pid"] <= 0):
                    raise BenchError("KWin socket resolver returned an invalid owner")
                env["WAYLAND_DISPLAY"] = endpoint.get("wayland_display")
            resolved = environment(env)
            if resolved:
                return resolved
            manager_error = "user manager has no live owned Wayland endpoint"
        except (BenchError, OSError, ValueError) as exc:
            manager_error = str(exc)

    # Older SDDM configurations launch a private bus inside the greeter's
    # own session. Preserve this explicit route without reading other UIDs.
    for directory in proc.glob("[0-9]*"):
        try:
            status = (directory / "status").read_text()
            uid_line = next(line for line in status.splitlines() if line.startswith("Uid:"))
            if set(map(int, uid_line.split()[1:])) != {user.pw_uid}:
                continue
            if not any(f"session-{identity}.scope" in line.split(":", 2)[-1].split("/")
                       for line in (directory / "cgroup").read_text().splitlines()):
                continue
            env = dict(item.decode().split("=", 1) for item in (directory / "environ").read_bytes().split(b"\0") if b"=" in item)
            resolved = environment(env)
            if resolved:
                return resolved
        except (OSError, UnicodeError, ValueError, StopIteration):
            continue
    raise BenchError(f"Cannot locate greeter {user.pw_name} (UID {user.pw_uid}, session {identity}): "
                     f"{manager_error}; no valid session-scoped environment")


def greeter_command(greeter, command):
    return ["setpriv", f"--reuid={greeter['uid']}", f"--regid={greeter['gid']}", "--clear-groups", "/usr/bin/env", "-i",
            *(f"{key}={value}" for key, value in greeter["environment"].items()), *command]


def output_identities(outputs, sysfs=Path("/sys")):
    result = {}
    for row in outputs:
        matches = [path for path in (sysfs / "class/drm").glob("card*-" + connector(row["name"]))
                   if (path / "status").read_text().strip() == "connected"]
        if len(matches) != 1:
            raise BenchError("Cannot identify every connected DRM output uniquely")
        edid = (matches[0] / "edid").read_bytes()
        if len(edid) < 128:
            raise BenchError("Connected output has no usable monitor identity")
        result[row["name"]] = {"connector": matches[0].name, "edid_sha256": hashlib.sha256(edid).hexdigest()}
    return result


def read_ddc_brightness(host, bus):
    """Bound DDC readiness after a VT/link transition; never retry writes.

    Code 1 is ddcutil's device/communication failure, not proof the monitor
    is unsupported immediately after a compositor resumes. Syntax errors
    and signaled processes are not transport readiness retries.
    """
    command = [*DDC_COMMAND, "--bus", str(bus), "--terse", "getvcp", "10"]
    deadline, attempts, last_error = time.monotonic() + DDC_READ_SECONDS, [], None
    for attempt in range(DDC_READ_ATTEMPTS):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            break
        try:
            result = host.run(command, timeout=min(5, remaining))
            attempts.append({"argv": command, "returncode": 0, "stdout": result.stdout[-8192:],
                             "stderr": getattr(result, "stderr", "")[-8192:]})
            return result.stdout, attempts
        except HostOperationError as exc:
            last_error = exc
            attempts.append(dict(exc.operation))
            transient = exc.operation["returncode"] == 1 or exc.operation["timeout_seconds"] is not None
            remaining = deadline - time.monotonic()
            if not transient or attempt + 1 == DDC_READ_ATTEMPTS or remaining <= .3:
                exc.operation["attempts"] = attempts
                raise
            time.sleep(.3)
    if last_error is not None:
        last_error.operation["attempts"] = attempts
        raise last_error
    raise BenchError(f"DDC readiness deadline expired on bus {bus}")


def brightness_snapshot(host, primary, sysfs=Path("/sys")):
    matches = [path for path in (sysfs / "class/drm").glob("card*-" + connector(primary)) if (path / "status").read_text().strip() == "connected"]
    if len(matches) != 1:
        raise BenchError("Cannot identify the primary DRM connector uniquely")
    physical = matches[0]
    raw_edid = (physical / "edid").read_bytes()
    if len(raw_edid) < 128:
        raise BenchError("Primary monitor has no usable EDID identity for reversible brightness control")
    edid = hashlib.sha256(raw_edid).hexdigest()
    backlight_dir = sysfs / 'class/backlight'
    backlights = list(backlight_dir.iterdir()) if backlight_dir.exists() else []
    if primary.startswith('eDP-') and backlights:
        physical_real = physical.resolve()
        bound = [item for item in backlights if (item / 'device').exists() and (item / 'device').resolve() == physical_real]
        if len(bound) == 1:
            selected = bound[0]
        elif not bound and len(backlights) == 1 and not (backlights[0] / 'device').exists():
            selected = backlights[0]
        else:
            selected = None
        if selected is not None:
            if not re.fullmatch(r'[A-Za-z0-9_-]+', selected.name):
                raise BenchError('Invalid backlight brightness range')
            try:
                value, maximum = int((selected / 'brightness').read_text()), int((selected / 'max_brightness').read_text())
            except ValueError as exc:
                raise BenchError('Invalid backlight brightness value') from exc
            if not 0 <= value <= maximum or maximum <= 0:
                raise BenchError('Invalid backlight brightness range')
            try:
                actual = int((selected / 'actual_brightness').read_text())
            except (OSError, ValueError):
                actual = None
            return {'backend': 'sysfs-backlight', 'device': selected.name, 'value': value, 'maximum': maximum,
                    **({'actual': actual} if actual is not None else {}),
                    'connector': physical.name, 'edid_sha256': edid}
    ddc = physical / "ddc"
    endpoint = ddc.resolve() if ddc.exists() else None
    if endpoint is not None and re.fullmatch(r"i2c-[0-9]+", endpoint.name):
        bus = int(endpoint.name.removeprefix("i2c-"))
        try:
            raw, attempts = read_ddc_brightness(host, bus)
        except BenchError as exc:
            raise BenchError(f"DDC brightness read failed on bus {bus}: {exc}") from exc
        match = re.fullmatch(r"VCP\s+10\s+C\s+(\d+)\s+(\d+)\s*", raw.strip())
        if not match or not 0 <= int(match[1]) <= int(match[2]) <= 65535 or int(match[2]) == 0:
            raise BenchError("Primary monitor has no verified DDC brightness range")
        if ((physical / "edid").read_bytes() != raw_edid or
                (physical / "status").read_text().strip() != "connected" or ddc.resolve() != endpoint):
            raise BenchError("Primary monitor changed during DDC readiness checks")
        return {"backend": "ddcutil-vcp10", "bus": bus, "value": int(match[1]), "maximum": int(match[2]),
                "connector": physical.name, "edid_sha256": edid, "read_attempts": attempts}
    raise BenchError("No verified primary brightness control; no software dimming substitute selected")


def set_brightness(host, snapshot, value, sysfs=Path("/sys"), *, retry_ddc_write=False):
    if type(value) is not int or not 0 <= value <= snapshot["maximum"]:
        raise BenchError("Brightness outside recorded hardware range")

    def read_current():
        current = brightness_snapshot(host, snapshot["connector"].split("-", 1)[1], sysfs)
        for key in ("backend", "connector", "edid_sha256", "maximum", "bus", "device"):
            if current.get(key) != snapshot.get(key):
                raise BenchError("Brightness endpoint identity changed")
        return current

    current = read_current()
    # A verified read is sufficient when the panel is already at its target.
    # In particular, failed startup before configuration needs no DDC write.
    if current["value"] == value:
        return current
    if snapshot["backend"] == "ddcutil-vcp10":
        bus = snapshot["bus"]
        command = [*DDC_COMMAND, "--bus", str(bus), "setvcp", "10", str(value)]
        attempts = 2 if retry_ddc_write else 1
        for attempt in range(attempts):
            try:
                host.run(command, timeout=5)
            except BenchError as exc:
                failure = f"DDC brightness write failed on bus {bus}: {exc}"
                if not retry_ddc_write or not isinstance(exc, HostOperationError):
                    raise BenchError(failure) from exc
                operation = exc.operation
                combined = operation["stdout"] + "\n" + operation["stderr"]
                transient_markers = (
                    f"DDC communication failed for monitor on bus /dev/i2c-{bus}",
                    "Display not found",
                    "Device or resource busy",
                    "Display communication failed",
                )
                lost_communication = operation["returncode"] == 1 and any(marker in combined for marker in transient_markers)
                if not lost_communication and operation["timeout_seconds"] is None:
                    raise BenchError(failure) from exc
                # The monitor may have applied the absolute value before the
                # command failed. Verify identity and value before retrying.
                time.sleep(.3)
                try:
                    current = read_current()
                except (BenchError, OSError) as read_error:
                    raise BenchError(f"{failure}; DDC read-back: {read_error}") from read_error
                if current["value"] == value:
                    return current
                if attempt + 1 == attempts:
                    raise BenchError(failure) from exc
            else:
                break
    else:
        path = sysfs / "class/backlight" / snapshot["device"] / "brightness"
        path.write_text(str(value))
    for _ in range(3):
        current = read_current()
        if current["value"] == value:
            return current
        time.sleep(.1)
    raise BenchError("Hardware brightness did not reach the requested value")


def power_snapshot(host):
    profile = host.run(["/usr/bin/powerprofilesctl", "get"], timeout=5).stdout.strip()
    if profile not in ("performance", "balanced", "power-saver"):
        raise BenchError("Unsupported platform power-profile state")
    return profile


def set_power(host, profile):
    if profile not in ("performance", "balanced", "power-saver"):
        raise BenchError("Invalid fixed platform profile")
    host.run(["/usr/bin/powerprofilesctl", "set", profile], timeout=5)
    if power_snapshot(host) != profile:
        raise BenchError("Platform power-profile read-back differs from requested state")


EXTERNAL_POWER_TYPES = ("Mains", "USB", "USB_C", "USB_PD")


def power_sources(sysfs=Path("/sys")):
    result = {}
    for path in (sysfs / "class/power_supply").glob("*"):
        try:
            if (path / "type").read_text().strip() in EXTERNAL_POWER_TYPES:
                result[path.name] = (path / "online").read_text().strip()
        except OSError:
            continue
    return result


def greeter_outputs(host, layout, greeter, *, activate=False):
    if activate:
        host.run(["chvt", str(greeter["vt"])], timeout=5)
    if host.run(["fgconsole"], timeout=5).stdout.strip() != str(greeter["vt"]):
        raise BenchError("Greeter output query requires its active VT; snapshot belongs after START in the supervised worker")
    now = time.monotonic()
    deadline = now + 8
    while True:
        remaining = deadline - now
        try:
            raw = host.run(greeter_command(greeter, display_command(layout, "plasma")), timeout=min(8, max(0.1, remaining))).stdout
            return normalized_outputs(raw, "plasma")
        except OutputsUnavailable as exc:
            now = time.monotonic()
            if now >= deadline:
                raise OutputsUnavailable(f"Greeter snapshot on tty{greeter['vt']}: {exc}; output announcement deadline expired") from exc
            time.sleep(min(.2, max(0.0, deadline - now)))
            now = time.monotonic()
            if now >= deadline:
                raise OutputsUnavailable(f"Greeter snapshot on tty{greeter['vt']}: {exc}; output announcement deadline expired") from exc


def snapshot_conditions(host, layout, sessions, *, activate=False):
    greeter = greeter_environment(sessions, host=host, desktop=layout.helper.parent / "vela-bench-desktop")
    outputs = greeter_outputs(host, layout, greeter, activate=activate)
    profile = desired_profile(outputs)
    identities = output_identities(outputs)
    brightness = brightness_snapshot(host, profile["primary"])
    primary_identity = identities.get(profile["primary"])
    if (not primary_identity or brightness.get("connector") != primary_identity["connector"]
            or brightness.get("edid_sha256") != primary_identity["edid_sha256"]):
        raise BenchError("Primary monitor identity changed between output and brightness snapshots")
    return {"schema": 1, "source": "declared-wayland-greeter", "outputs": outputs, "profile": profile,
            "greeter": {"uid": greeter['uid'], "gid": greeter['gid'],
                        "account": pwd.getpwuid(greeter['uid']).pw_name},
            "output_identities": identities,
            "brightness": brightness, "power_profile": power_snapshot(host),
            "power_sources": power_sources()}


def apply_conditions(host, record, layout, target, snapshot):
    query = user_command(record, layout, "display", display_command(layout, target))
    actual = normalized_outputs(host.run(query, timeout=32).stdout, target)
    if output_identities(actual) != snapshot["output_identities"]:
        raise BenchError("Connected monitor identities changed before applying conditions")
    profile = desired_profile(actual, snapshot["profile"]["primary"], snapshot["profile"]["mode"])
    host.run(user_command(record, layout, "display", display_command(layout, target, profile["outputs"])), timeout=32)
    set_power(host, "performance")
    set_brightness(host, snapshot["brightness"], snapshot["brightness"]["maximum"])
    return verify_conditions(host, record, layout, target, snapshot, settle_panel=True)


def check_actual_brightness(brightness):
    """Some drivers expose a separate applied level alongside the requested one."""
    if brightness.get("backend") == "sysfs-backlight" and "actual" in brightness:
        if type(brightness["actual"]) is not int or brightness["actual"] != brightness["maximum"]:
            raise BenchError("Actual panel brightness differs from the controlled maximum")


def verify_conditions(host, record, layout, target, snapshot, *, settle_panel=False):
    began = time.monotonic_ns()
    actual = normalized_outputs(host.run(user_command(record, layout, "display", display_command(layout, target)), timeout=32).stdout, target)
    identities = output_identities(actual)
    if identities != snapshot["output_identities"]:
        raise BenchError("Connected monitor identities changed during the block")
    profile = desired_profile(actual, snapshot["profile"]["primary"], snapshot["profile"]["mode"])
    compare_outputs(actual, profile["outputs"], priorities=measured(target).display == KSCREEN)

    def read_panel():
        level = brightness_snapshot(host, profile["primary"])
        if any(level.get(key) != snapshot["brightness"].get(key) for key in
               ("backend", "connector", "edid_sha256", "maximum", "bus", "device")) or level["value"] != level["maximum"]:
            raise BenchError("Hardware brightness/identity changed during the block")
        return level

    brightness = read_panel()
    if settle_panel and brightness["backend"] == "sysfs-backlight" and "actual" in brightness:
        # A panel can ramp after the driver accepts the request. Only the
        # initial setup may wait. Never rewrite a drifting level or endpoint.
        for _ in range(10):
            level = brightness["actual"]
            if type(level) is not int or not 0 <= level < brightness["maximum"]:
                break
            time.sleep(.1)
            brightness = read_panel()
            if "actual" not in brightness:
                raise BenchError("Actual panel brightness became unavailable while settling")
    check_actual_brightness(brightness)
    if power_snapshot(host) != "performance" or power_sources() != snapshot["power_sources"]:
        raise BenchError("Power profile or power source changed during the block")
    return {"status": "passed", "begin_monotonic_ns": began, "end_monotonic_ns": time.monotonic_ns(),
            "outputs": actual, "output_identities": identities,
            "brightness": brightness, "power_profile": "performance",
            "power_sources": snapshot["power_sources"]}


def audit_condition_readback(snapshot, target, observed):
    """Recheck a normalized physical output inventory without touching hardware."""
    try:
        profile = snapshot["profile"]
        if (snapshot["source"] != "declared-wayland-greeter" or profile != desired_profile(snapshot["outputs"])
                or observed["status"] != "passed" or observed["power_profile"] != "performance"
                or observed["power_sources"] != snapshot["power_sources"]
                or observed["output_identities"] != snapshot["output_identities"]):
            raise BenchError("Physical profile, power source or monitor identity changed")
        # Both adapters serialize the same normalized fields. Re-resolve the
        # mode using this backend's own IDs, exactly as in verify_conditions.
        outputs = observed["outputs"]
        if (len(outputs) != len(profile["outputs"])
                or {item["name"] for item in outputs} != set(snapshot["output_identities"])):
            raise BenchError("Physical output set changed")
        wanted = desired_profile(outputs, profile["primary"], profile["mode"])
        compare_outputs(outputs, wanted["outputs"], priorities=measured(target).display == KSCREEN)
        primary = snapshot["output_identities"][profile["primary"]]
        brightness = observed["brightness"]
        if (brightness["backend"] not in ("sysfs-backlight", "ddcutil-vcp10")
                or type(brightness["maximum"]) is not int or brightness["maximum"] <= 0
                or type(brightness["value"]) is not int or brightness["value"] != brightness["maximum"]
                or not re.fullmatch(r"[a-f0-9]{64}", primary["edid_sha256"])
                or any(primary[key] != brightness[key] for key in ("connector", "edid_sha256"))
                or any(brightness.get(key) != snapshot["brightness"].get(key)
                       for key in ("backend", "connector", "edid_sha256", "maximum", "bus", "device"))):
            raise BenchError("Physical brightness read-back differs from the controlled endpoint")
        check_actual_brightness(brightness)
    except (AttributeError, KeyError, TypeError, ValueError, StopIteration) as exc:
        raise BenchError("Incomplete physical condition read-back") from exc


def restore_non_output_conditions(host, snapshot):
    """Restore brightness and power profile even when output restoration is withheld."""
    result = {"status": "failed", "components": {"outputs": "withheld"}, "errors": []}
    for name, operation in (("brightness", lambda: set_brightness(host, snapshot["brightness"], snapshot["brightness"]["value"], retry_ddc_write=True)),
                            ("power_profile", lambda: set_power(host, snapshot["power_profile"]))):
        try:
            operation()
            result["components"][name] = "passed"
        except (BenchError, OSError, ValueError) as exc:
            result["components"][name] = "failed"
            result["errors"].append(f"{name} restoration: {exc}")
    return result


def _restored_output_config(saved_outputs, observed):
    """Resolve saved physical modes against the observed backend IDs."""
    wanted = []
    current = {row["name"]: row for row in observed}
    for saved in saved_outputs:
        found = current.get(saved["name"])
        if found is None:
            raise BenchError("Original monitor is no longer connected during restoration")
        restored = dict(saved, modes=found["modes"])
        if saved["enabled"]:
            mode = next(mode for mode in saved["modes"] if mode["id"] == saved["current_mode_id"])
            match = next((row for row in found["modes"]
                          if all(row[key] == mode[key] for key in ("width", "height", "refresh_mhz"))), None)
            if match is None:
                raise BenchError(f"Original output mode is unavailable during restoration: {saved['name']}")
            restored["current_mode_id"] = match["id"]
        wanted.append(restored)
    return wanted


def restore_conditions(host, layout, snapshot, get_sessions):
    result = {"status": "failed", "components": {}, "errors": []}
    output_stage = "greeter-query"
    try:
        def _reject_personal_sessions(sessions_):
            if any((row.get("Type") in ("wayland", "x11") or row.get("State") == "opening")
                   and row.get("Class") != "greeter"
                   and not (row.get("State") == "closing" and row.get("Active") == "no")
                   for row in sessions_):
                raise BenchError("A personal graphical session is active; refusing output restoration")

        def read_back():
            actual = normalized_outputs(host.run(greeter_command(greeter, display_command(layout, "plasma")),
                                                 timeout=8).stdout, "plasma")
            result["outputs_after"] = actual
            if output_identities(actual) != snapshot["output_identities"]:
                raise BenchError("Connected monitors changed during output restoration")
            return actual

        deadline = time.monotonic() + 10
        while True:
            try:
                sessions_ = get_sessions()
                _reject_personal_sessions(sessions_)
                greeter = greeter_environment(sessions_, host=host, desktop=layout.helper.parent / "vela-bench-desktop")
                break
            except BenchError as exc:
                if "personal graphical session" in str(exc) or time.monotonic() >= deadline:
                    raise
                time.sleep(.25)
        # Re-check immediately before switching VT to the greeter so a personal
        # session admitted during greeter_environment lookup stops takeover.
        _reject_personal_sessions(get_sessions())
        fresh = greeter_outputs(host, layout, greeter, activate=True)
        result["outputs_before"] = fresh
        output_stage = "identity-and-mode-validation"
        if output_identities(fresh) != snapshot["output_identities"]:
            raise BenchError("Connected monitors changed; refusing output restoration to replacement hardware")
        wanted = _restored_output_config(snapshot["outputs"], fresh)
        result["outputs_requested"] = wanted
        result["output_apply_needed"] = False
        # A restarted greeter may initially report the saved layout and then
        # switch modes as the outputs settle. Verify before skipping SetConfig.
        try:
            compare_outputs(fresh, wanted, priorities=True)
        except BenchError:
            output_stage = "apply"
        else:
            output_stage = "read-back"
            actual = read_back()
            try:
                compare_outputs(actual, wanted, priorities=True)
            except BenchError:
                result["outputs_before_correction"] = actual
                output_stage = "read-back-mode-validation"
                wanted = _restored_output_config(snapshot["outputs"], actual)
                result["outputs_requested"] = wanted
                output_stage = "read-back-apply"
        if output_stage in ("apply", "read-back-apply"):
            result["output_apply_needed"] = True
            _reject_personal_sessions(get_sessions())
            host.run(greeter_command(greeter, display_command(layout, "plasma", wanted)), timeout=8)
            output_stage = "read-back"
            compare_outputs(read_back(), wanted, priorities=True)
        result["components"]["outputs"] = "passed"
    except (BenchError, OSError, ValueError, StopIteration) as exc:
        result["components"]["outputs"] = "failed"
        result["errors"].append("Output restoration: " + str(exc))
        result["output_failure_stage"] = output_stage
        # The active-VT announcement deadline can expire after greeter restart.
        # A second attempt must still rediscover and validate exact identities
        # and modes before applying anything. Other query/read-back failures
        # remain ineligible for a restart.
        if isinstance(exc, OutputsUnavailable) and output_stage == 'greeter-query':
            result['output_restart_eligible'] = True
            result['output_restart_reason'] = 'output-announcement-deadline'
        if isinstance(exc, HostOperationError):
            result["output_failed_operation"] = exc.operation
            try:
                failure = decode_json(exc.operation["stdout"])
            except (ValueError, BenchError):
                failure = None
            # Only a native SetConfig rejection after exact identity/mode
            # validation can request one supervised greeter restart. A lost
            # socket, timeout, hotplug or read-back mismatch remains a failure.
            result["output_restart_eligible"] = (output_stage == "apply"
                and exc.operation["returncode"] == 1 and exc.operation["timeout_seconds"] is None
                and isinstance(failure, dict) and failure.get("schema") == 1
                and failure.get("event") == "output-configuration-failed"
                and failure.get("stage") == "kscreen-set-config")
    for name, operation in (("brightness", lambda: set_brightness(host, snapshot["brightness"], snapshot["brightness"]["value"], retry_ddc_write=True)),
                            ("power_profile", lambda: set_power(host, snapshot["power_profile"]))):
        try:
            operation()
            result["components"][name] = "passed"
        except (BenchError, OSError, ValueError) as exc:
            result["components"][name] = "failed"
            result["errors"].append(f"{name} restoration: {exc}")
    if not result["errors"]:
        result["status"] = "passed"
    return result
