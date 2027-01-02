# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

import copy
import json
import os
from pathlib import Path
import socket
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError, conditions
from vela_bench.conditions import (brightness_snapshot, compare_outputs, desired_profile, display_command,
                                   greeter_environment, greeter_outputs, normalized_outputs, output_identities, restore_conditions, set_brightness, set_power, OutputsUnavailable)
from vela_bench.host import HostOperationError, Layout


def plasma():
    mode = {"id": "preferred", "width": 1920, "height": 1080, "refresh_mhz": 60000, "preferred": True}
    return [{"name": "DP-1", "enabled": True, "priority": 1, "scale": 1.25, "x": 100, "y": 0,
             "rotation": 1, "vrr": 2, "current_mode_id": "preferred", "modes": [mode]},
            {"name": "HDMI-A-1", "enabled": True, "priority": 2, "scale": 1.0, "x": 1636, "y": 0,
             "rotation": 1, "vrr": 0, "current_mode_id": "preferred", "modes": [copy.deepcopy(mode)]}]


def encoded(rows):
    return json.dumps({"backend": "libkscreen-wayland-v1", "outputs": rows})


class ControlledConditions(unittest.TestCase):
    def greeter_fixture(self, base, user_name="plasmalogin"):
        # CI containers can run as root, but greeter_environment intentionally
        # refuses UID 0. Keep fixtures unprivileged on every test runner.
        uid, gid = os.getuid(), os.getgid()
        if uid == 0:
            uid, gid = 65534, 65534
        user = SimpleNamespace(pw_uid=uid, pw_gid=gid, pw_name=user_name, pw_dir="/var/lib/" + user_name)
        session = {"Id": "c4", "User": str(user.pw_uid), "VTNr": "1", "Class": "greeter", "Type": "wayland",
                   "Remote": "no", "Seat": "seat0", "State": "online"}
        # Keep Unix socket paths short even if TMPDIR points into a long or multibyte build tree.
        if len(os.fsencode(base / "run/user" / str(user.pw_uid) / "wayland-0")) > 96:
            short = tempfile.TemporaryDirectory(prefix="vb-", dir="/tmp")
            self.addCleanup(short.cleanup)
            base = Path(short.name)
        run, proc = base / "run", base / "proc"
        runtime = run / "user" / str(user.pw_uid)
        runtime.mkdir(parents=True, mode=0o700)
        proc.mkdir()
        for name in ("bus", "wayland-0"):
            endpoint = socket.socket(socket.AF_UNIX)
            self.addCleanup(endpoint.close)
            try:
                endpoint.bind(str(runtime / name))
            except PermissionError:
                self.skipTest("sandbox denies Unix socket fixtures; rerun outside the sandbox")
        # Bind as the test runner, then match the simulated greeter's UID/GID.
        # The production ownership checks must remain exercised in root CI.
        if os.geteuid() == 0:
            os.chown(runtime, uid, gid)
            for name in ("bus", "wayland-0"):
                os.chown(runtime / name, uid, gid)
        return user, session, runtime, run, proc

    def test_greeter_fixture_is_unprivileged_and_owns_its_sockets(self):
        with tempfile.TemporaryDirectory() as temporary:
            user, _, runtime, _, _ = self.greeter_fixture(Path(temporary))
            self.assertNotEqual(user.pw_uid, 0)
            for path in (runtime, runtime / "bus", runtime / "wayland-0"):
                self.assertEqual(path.lstat().st_uid, user.pw_uid)
                self.assertEqual(path.lstat().st_gid, user.pw_gid)

    def test_root_greeter_is_rejected_before_querying_user_manager(self):
        from unittest.mock import Mock
        host = SimpleNamespace(run=Mock())
        session = {"Id": "c4", "User": "0", "VTNr": "1", "Class": "greeter", "Type": "wayland",
                   "Remote": "no", "Seat": "seat0", "State": "online"}
        root = SimpleNamespace(pw_uid=0, pw_gid=0, pw_name="plasmalogin", pw_dir="/var/lib/plasmalogin")
        with patch("vela_bench.conditions.pwd.getpwuid", return_value=root), self.assertRaisesRegex(BenchError, "only for Plasma"):
            greeter_environment([session], host=host)
        host.run.assert_not_called()

    def test_plasma_login_services_use_manager_environment_outside_session_scope(self):
        with tempfile.TemporaryDirectory() as temporary:
            user, session, runtime, run, proc = self.greeter_fixture(Path(temporary))
            # This reproduces the real layout: the only greeter process in
            # the session has no Wayland variable; services are in user@UID.
            process = proc / "10"
            process.mkdir()
            (process / "status").write_text("Uid:\t" + "\t".join([str(user.pw_uid)] * 4))
            (process / "cgroup").write_text("0::/user.slice/user-1000.slice/session-c4.scope\n")
            (process / "environ").write_bytes(b"HOME=/var/lib/plasmalogin\0")
            from unittest.mock import Mock
            host = SimpleNamespace(run=Mock(return_value=SimpleNamespace(returncode=0, stdout=
                f"WAYLAND_DISPLAY=wayland-0\nXDG_RUNTIME_DIR={runtime}\nDBUS_SESSION_BUS_ADDRESS='unix:path={runtime}/bus'\nSECRET=never-forwarded\n")))
            with patch("vela_bench.conditions.pwd.getpwuid", return_value=user):
                result = greeter_environment([session], proc, host=host, run=run)
            self.assertEqual(result["environment"]["WAYLAND_DISPLAY"], "wayland-0")
            self.assertEqual(result["environment"]["DBUS_SESSION_BUS_ADDRESS"], f"unix:path={runtime}/bus")
            self.assertNotIn("SECRET", result["environment"])
            argv = host.run.call_args.args[0]
            self.assertEqual(argv[:4], ["setpriv", f"--reuid={user.pw_uid}", f"--regid={user.pw_gid}", "--clear-groups"])
            self.assertEqual(argv[-3:], ["/usr/bin/systemctl", "--user", "show-environment"])

    def test_manager_environment_cannot_select_foreign_runtime_bus_or_missing_socket(self):
        for variable in ("XDG_RUNTIME_DIR=/run/user/999999", "DBUS_SESSION_BUS_ADDRESS=unix:path=/run/user/999999/bus",
                         "WAYLAND_DISPLAY=../../foreign", "WAYLAND_DISPLAY=wayland-missing"):
            with self.subTest(variable=variable), tempfile.TemporaryDirectory() as temporary:
                user, session, runtime, run, proc = self.greeter_fixture(Path(temporary))
                host = SimpleNamespace(run=lambda *args, **kwargs: SimpleNamespace(returncode=0,
                                       stdout="WAYLAND_DISPLAY=wayland-0\n" + variable + "\n"))
                with patch("vela_bench.conditions.pwd.getpwuid", return_value=user), self.assertRaisesRegex(BenchError, "Cannot locate greeter"):
                    greeter_environment([session], proc, host=host, run=run)

    def test_missing_manager_display_uses_fixed_unprivileged_peer_resolver(self):
        from unittest.mock import Mock
        for case in ("good", "foreign-uid", "missing-name", "boolean-pid", "wrong-method"):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as temporary:
                user, session, runtime, run, proc = self.greeter_fixture(Path(temporary))
                result = {"schema": 1, "method": "kwin-socket-peer-v1", "uid": user.pw_uid, "pid": 777, "wayland_display": "wayland-0"}
                if case == "foreign-uid":
                    result["uid"] += 1
                elif case == "missing-name":
                    result["wayland_display"] = None
                elif case == "boolean-pid":
                    result["pid"] = True
                elif case == "wrong-method":
                    result["method"] = "unverified-guess"
                helper = Path("/fixed/vela-bench-desktop")
                host = SimpleNamespace(run=Mock(side_effect=[SimpleNamespace(returncode=0, stdout="", stderr=""),
                    SimpleNamespace(returncode=0, stdout=json.dumps(result), stderr="")]))
                with patch("vela_bench.conditions.pwd.getpwuid", return_value=user):
                    if case == "good":
                        resolved = greeter_environment([session], proc, host=host, run=run, desktop=helper)
                        self.assertEqual(resolved["environment"]["WAYLAND_DISPLAY"], "wayland-0")
                    else:
                        with self.assertRaises(BenchError):
                            greeter_environment([session], proc, host=host, run=run, desktop=helper)
                argv = host.run.call_args.args[0]
                self.assertEqual(argv[:4], ["setpriv", f"--reuid={user.pw_uid}", f"--regid={user.pw_gid}", "--clear-groups"])
                self.assertEqual(argv[-2:], [str(helper), "--resolve-wayland"])

    def test_sddm_private_session_bus_still_works_and_scope_prefix_is_not_accepted(self):
        with tempfile.TemporaryDirectory() as temporary:
            user, session, runtime, run, proc = self.greeter_fixture(Path(temporary), "sddm")
            process = proc / "10"
            process.mkdir()
            (process / "status").write_text("Uid:\t" + "\t".join([str(user.pw_uid)] * 4))
            (process / "cgroup").write_text("0::/user.slice/session-c4.scope\n")
            (process / "environ").write_bytes(f"XDG_RUNTIME_DIR={runtime}\0WAYLAND_DISPLAY=wayland-0\0DBUS_SESSION_BUS_ADDRESS=unix:abstract=/tmp/private-greeter-bus\0".encode())
            with patch("vela_bench.conditions.pwd.getpwuid", return_value=user):
                result = greeter_environment([session], proc, run=run)
                self.assertEqual(result["environment"]["DBUS_SESSION_BUS_ADDRESS"], "unix:abstract=/tmp/private-greeter-bus")
                (process / "cgroup").write_text("0::/user.slice/session-c4.scope-forged\n")
                with self.assertRaises(BenchError):
                    greeter_environment([session], proc, run=run)

    def test_non_greeter_account_is_rejected_before_querying_its_user_manager(self):
        from unittest.mock import Mock
        host = SimpleNamespace(run=Mock())
        with tempfile.TemporaryDirectory() as temporary:
            user, session, runtime, run, proc = self.greeter_fixture(Path(temporary), "personal")
            with patch("vela_bench.conditions.pwd.getpwuid", return_value=user), self.assertRaisesRegex(BenchError, "only for Plasma"):
                greeter_environment([session], proc, host=host, run=run)
        host.run.assert_not_called()

    def test_greeter_runtime_and_socket_types_are_verified(self):
        for case in ("runtime-permissions", "bus-file", "wayland-file", "wayland-symlink"):
            with self.subTest(case=case), tempfile.TemporaryDirectory() as temporary:
                user, session, runtime, run, proc = self.greeter_fixture(Path(temporary))
                if case == "runtime-permissions":
                    runtime.chmod(0o755)
                else:
                    endpoint = runtime / ("bus" if case == "bus-file" else "wayland-0")
                    endpoint.unlink()
                    if case == "wayland-symlink":
                        endpoint.symlink_to(runtime / "bus")
                    else:
                        endpoint.write_text("not a socket")
                host = SimpleNamespace(run=lambda *args, **kwargs: SimpleNamespace(returncode=0, stdout="WAYLAND_DISPLAY=wayland-0\n"))
                with patch("vela_bench.conditions.pwd.getpwuid", return_value=user), self.assertRaises(BenchError):
                    greeter_environment([session], proc, host=host, run=run)

    def test_primary_mode_scale_and_vrr_are_resolved_once_without_lower_mode_fallback(self):
        outputs = normalized_outputs(encoded(plasma()), "plasma")
        profile = desired_profile(outputs)
        self.assertEqual(profile["primary"], "DP-1")
        self.assertEqual([row["enabled"] for row in profile["outputs"]], [True, False])
        self.assertEqual(profile["outputs"][0]["scale"], 1)
        self.assertEqual(profile["outputs"][0]["vrr"], 0)
        with self.assertRaisesRegex(BenchError, "no alternate mode"):
            desired_profile(outputs, "DP-1", {"width": 1920, "height": 1080, "refresh_mhz": 144000})
        ambiguous = plasma()
        for row in ambiguous:
            row["priority"] = 0
        with self.assertRaisesRegex(BenchError, "primary"):
            desired_profile(ambiguous)

    def test_wlr_inventory_uses_observed_boolean_adaptive_sync_and_exact_refresh(self):
        rows = [{"name": "DP-1", "enabled": True, "modes": [{"width": 1920, "height": 1080, "refresh": 59.94,
                 "current": True, "preferred": True}], "scale": 1.0, "position": {"x": 0, "y": 0},
                 "transform": "normal", "adaptive_sync": False}]
        result = normalized_outputs(json.dumps(rows), "vela")
        self.assertEqual(result[0]["modes"][0]["refresh_mhz"], 59940)
        self.assertEqual(result[0]["vrr"], 0)
        del rows[0]["adaptive_sync"]
        with self.assertRaisesRegex(BenchError, "adaptive-sync"):
            normalized_outputs(json.dumps(rows), "vela")

    def test_readback_rejects_hotplug_wrong_scaling_mode_and_unrestored_primary(self):
        wanted = desired_profile(plasma())["outputs"]
        for field, value in (("scale", 1.5), ("vrr", 2), ("x", 10), ("enabled", False), ("priority", 2)):
            rows = copy.deepcopy(wanted)
            rows[0][field] = value
            with self.subTest(field=field), self.assertRaises(BenchError):
                compare_outputs(rows, wanted, priorities=True)
        with self.assertRaisesRegex(BenchError, "Connected"):
            compare_outputs(wanted[:1], wanted)
        rows = copy.deepcopy(wanted)
        rows[0]["modes"][0]["refresh_mhz"] = 75000
        with self.assertRaisesRegex(BenchError, "physical mode"):
            compare_outputs(rows, wanted)

    def test_nonzero_origin_normalized_layout_and_compact_plasma_payload(self):
        two_head = plasma()
        two_head[0]["x"], two_head[0]["y"] = -800, 0
        two_head[1]["x"], two_head[1]["y"] = 0, 0
        shifted = copy.deepcopy(two_head)
        shifted[0]["x"], shifted[0]["y"] = 0, 0
        shifted[1]["x"], shifted[1]["y"] = 800, 0
        compare_outputs(shifted, two_head, priorities=True)
        shifted[1]["x"] = 801
        with self.assertRaises(BenchError):
            compare_outputs(shifted, two_head, priorities=True)
        many_modes = copy.deepcopy(two_head)
        for i in range(400):
            many_modes[0]["modes"].append({"id": f"extra-{i}", "width": 1920, "height": 1080, "refresh_mhz": 60000 + i, "preferred": False})
        cmd = display_command(Layout(), "plasma", many_modes)
        self.assertLess(len(cmd[2]), 4096)

    def test_malformed_output_rows_and_oversized_modes_fail_as_bench_error(self):
        for raw in ("{not json", json.dumps({"backend": "libkscreen-wayland-v1", "outputs": [None]})):
            with self.subTest(raw=raw), self.assertRaises(BenchError):
                normalized_outputs(raw, "plasma")
        oversized = plasma()
        oversized[0]["modes"][0].update(width=6016, height=3384)
        with self.assertRaisesRegex(BenchError, "16 MiPx"):
            desired_profile(oversized)

    def test_invalid_connectors_cannot_become_command_options_or_paths(self):
        for name in ("--help", "../DP-1", "DP-1\n--off", "DP-1/other"):
            rows = plasma()
            rows[0]["name"] = name
            with self.subTest(name=name), self.assertRaises(BenchError):
                normalized_outputs(encoded(rows), "plasma")
        command = display_command(Layout(), "vela", desired_profile(plasma())["outputs"])
        self.assertEqual(command[0], "/usr/bin/wlr-randr")
        self.assertIn("1920x1080@60.000000Hz", command)
        self.assertIn("--off", command)

    def test_brightness_uses_drm_endpoint_and_edid_and_refuses_monitor_replacement(self):
        with tempfile.TemporaryDirectory() as directory:
            sysfs = Path(directory)
            drm = sysfs / "class/drm/card1-DP-1"
            drm.mkdir(parents=True)
            (drm / "status").write_text("connected\n")
            (drm / "edid").write_bytes(b"A" * 128)
            bus = sysfs / "devices/i2c-7"
            bus.mkdir(parents=True)
            (drm / "ddc").symlink_to(bus)
            class Host:
                def __init__(self):
                    self.value, self.calls = 25, []
                def run(self, command, **kwargs):
                    self.calls.append(command)
                    if "setvcp" in command:
                        self.value = int(command[-1])
                    return SimpleNamespace(stdout=f"VCP 10 C {self.value} 100\n")
            host = Host()
            snapshot = brightness_snapshot(host, "DP-1", sysfs)
            identities = output_identities([{"name": "DP-1"}], sysfs)
            self.assertEqual(identities["DP-1"]["edid_sha256"], snapshot["edid_sha256"])
            self.assertEqual(set_brightness(host, snapshot, 100, sysfs)["value"], 100)
            self.assertEqual(set_brightness(host, snapshot, snapshot["value"], sysfs)["value"], 25)
            written = list(host.calls)
            host.calls.clear()
            self.assertEqual(set_brightness(host, snapshot, 25, sysfs)["value"], 25)
            self.assertFalse(any("setvcp" in call for call in host.calls))
            self.assertTrue(any("getvcp" in call for call in host.calls))
            # Every read, write and recovery read must bypass per-user config
            # and caches; the actual root Host deliberately omits HOME.
            for call in written + host.calls:
                self.assertEqual(call[0], "/usr/bin/ddcutil")
                for option in ("--noconfig", "--disable-dynamic-sleep", "--disable-capabilities-cache"):
                    self.assertIn(option, call)
            (drm / "edid").write_bytes(b"B" * 128)
            host.calls.clear()
            with self.assertRaisesRegex(BenchError, "identity changed"):
                set_brightness(host, snapshot, 100, sysfs)
            self.assertFalse(any("setvcp" in call for call in host.calls))

    def test_actual_panel_level_must_match_maximum_when_reported(self):
        from vela_bench.conditions import check_actual_brightness
        with tempfile.TemporaryDirectory() as tmp:
            sysfs = Path(tmp)
            drm = sysfs / "class/drm/card0-eDP-1"
            drm.mkdir(parents=True)
            (drm / "status").write_text("connected")
            (drm / "edid").write_bytes(b"A"*128)
            panel = sysfs / "class/backlight/panel"
            panel.mkdir(parents=True)
            (panel / "device").symlink_to(drm)
            (panel / "brightness").write_text("400")
            (panel / "max_brightness").write_text("400")
            check_actual_brightness(brightness_snapshot(None, "eDP-1", sysfs))
            (panel / "actual_brightness").write_text("400")
            check_actual_brightness(brightness_snapshot(None, "eDP-1", sysfs))
            (panel / "actual_brightness").write_text("37")
            with self.assertRaisesRegex(BenchError, "Actual panel brightness"):
                check_actual_brightness(brightness_snapshot(None, "eDP-1", sysfs))

    def panel_readback(self, levels, *, initial, applied=None, power=None, sampled=None):
        from unittest.mock import Mock

        outputs = plasma()
        outputs[0]["name"] = "eDP-1"
        profile = desired_profile(outputs)
        identities = {row["name"]: {"connector": "card0-" + row["name"], "edid_sha256": "a" * 64}
                      for row in outputs}
        panel = dict(identities["eDP-1"], backend="sysfs-backlight", device="panel", maximum=400, value=230)
        snapshot = dict(profile=profile, output_identities=identities, brightness=panel,
                        power_sources={} if power is None else power[0])
        host = Mock()
        host.run.return_value.stdout = encoded(profile["outputs"])
        readings = [dict(panel, value=400) | level for level in levels]
        # Exercise the setter's readback as well as the subsequent display
        # verification. Only the temporary brightness file may be written.
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        root = Path(temporary.name)
        (root / "class/backlight/panel").mkdir(parents=True)
        if initial:
            readings[:0] = [panel, dict(panel, value=400) | (applied or {})]
        with (patch.object(conditions, "user_command"), patch.object(conditions, "set_power"),
              patch.object(conditions, "output_identities", return_value=identities),
              patch.object(conditions, "power_snapshot", return_value="performance"),
              patch.object(conditions, "power_sources", return_value={} if power is None else power[1]),
              patch.object(conditions, "set_brightness",
                           side_effect=lambda *args: set_brightness(*args, sysfs=root)) as self.write_panel,
              patch.object(conditions, "brightness_snapshot", side_effect=readings) as self.read_panel,
              patch.object(conditions.time, "sleep") as self.wait_panel):
            operation = conditions.apply_conditions if initial else conditions.verify_conditions
            options = {"sampled": sampled} if sampled is not None else {}
            return operation(host, {}, Layout(), "plasma", snapshot, **options)

    def test_supply_readback_records_gaps_without_claiming_a_change(self):
        for initial in (False, True):
            for start, current in ((None, "1"), ("1", None)):
                power = ({"AC": start}, {"AC": current})
                with self.subTest(initial=initial, power=power):
                    observed = self.panel_readback([{}], initial=initial, power=power)
                    self.assertEqual(observed["power_sources"], {"AC": current})
                    self.assertEqual(power[0], {"AC": start})
            for power in (({"AC": "1"}, {"AC": "0"}), ({"AC": None}, {}), ({}, {"AC": None})):
                with self.subTest(initial=initial, power=power), self.assertRaisesRegex(BenchError, "[Pp]ower source"):
                    self.panel_readback([{}], initial=initial, power=power)

        from vela_bench.energy import SampledConditions
        start = {"AC": None}
        sampled = SampledConditions({"brightness": {}, "power_sources": start})
        self.panel_readback([{}], initial=True, power=(start, {"AC": "1"}), sampled=sampled)
        self.panel_readback([{}], initial=False, power=(start, {"AC": None}), sampled=sampled)
        with self.assertRaisesRegex(BenchError, "Power source changed"):
            self.panel_readback([{}], initial=False, power=(start, {"AC": "0"}), sampled=sampled)

    def test_initial_panel_ramp_requires_exact_maximum_without_rewriting(self):
        from unittest.mock import call

        for levels in ([{}], [{"actual": 400}], [{"actual": 230}, {"actual": 399}, {"actual": 400}]):
            with self.subTest(levels=levels):
                result = self.panel_readback(levels, initial=True)
                self.assertEqual(result["brightness"].get("actual"), levels[-1].get("actual"))
                self.write_panel.assert_called_once()
                self.assertEqual(self.wait_panel.call_args_list, [call(.1)] * (len(levels) - 1))
        with self.assertRaisesRegex(BenchError, "Actual panel brightness"):
            self.panel_readback([{"actual": 399}] * 11 + [{"actual": 400}], initial=True)
        self.assertEqual(self.wait_panel.call_count, 10)
        self.assertEqual(self.read_panel.call_count, 13)
        self.write_panel.assert_called_once()

    def test_initial_panel_ramp_starts_at_the_setter_readback(self):
        with self.assertRaisesRegex(BenchError, "became unavailable"):
            self.panel_readback([{}], initial=True, applied={"actual": 299})
        result = self.panel_readback([{"actual": 400}], initial=True, applied={"actual": 299})
        self.assertEqual(result["brightness"]["actual"], 400)
        self.wait_panel.assert_not_called()
        self.write_panel.assert_called_once()

    def test_initial_panel_ramp_does_not_hide_identity_changes_or_missing_readback(self):
        for change in ({"device": "other"}, {"edid_sha256": "b" * 64}, {"value": 399},
                       {"value": 401, "maximum": 401, "actual": 401}):
            with self.subTest(change=change), self.assertRaisesRegex(BenchError, "brightness/identity"):
                self.panel_readback([{"actual": 399}, {"actual": 400} | change], initial=True)
        with self.assertRaisesRegex(BenchError, "became unavailable"):
            self.panel_readback([{"actual": 399}, {}, {"actual": 400}], initial=True)

    def test_in_session_readback_rejects_even_transient_dimming(self):
        with self.assertRaisesRegex(BenchError, "Actual panel brightness"):
            self.panel_readback([{"actual": 399}, {"actual": 400}], initial=False)
        self.read_panel.assert_called_once()
        self.wait_panel.assert_not_called()
        self.write_panel.assert_not_called()

    def test_power_profile_readback_is_mandatory_and_governor_is_not_a_substitute(self):
        class Host:
            def run(self, command, **kwargs):
                return SimpleNamespace(stdout="balanced\n")
        with self.assertRaisesRegex(BenchError, "read-back"):
            set_power(Host(), "performance")
        with self.assertRaisesRegex(BenchError, "Invalid"):
            set_power(Host(), "schedutil")

    def test_output_restore_refuses_replaced_monitor_before_writing_layout(self):
        host = SimpleNamespace(run=lambda argv, **kwargs: SimpleNamespace(stdout="1\n" if argv == ["fgconsole"] else encoded(plasma())))
        from unittest.mock import Mock
        host.run = Mock(side_effect=host.run)
        with patch("vela_bench.conditions.greeter_environment", return_value={"uid": 957, "gid": 957, "vt": 1, "environment": {}}), \
                patch("vela_bench.conditions.output_identities", return_value={"DP-1": "replacement"}), \
                patch("vela_bench.conditions.set_brightness"), patch("vela_bench.conditions.set_power"):
            result = restore_conditions(host, Layout(), {"outputs": plasma(), "output_identities": {"DP-1": "original"},
                                       "brightness": {"value": 25}, "power_profile": "balanced"}, lambda: [])
        self.assertEqual(result["status"], "failed")
        self.assertIn("replacement hardware", result["errors"][0])
        self.assertFalse(any("--apply" in call.args[0] for call in host.run.call_args_list))

    def test_inactive_greeter_is_activated_before_query_and_empty_announcements_are_retried(self):
        # Real DRM greeters may publish no heads while another VT is active.
        calls, active, reads = [], 3, 0
        def run(argv, **kwargs):
            nonlocal active, reads
            calls.append(argv)
            if argv[0] == "chvt":
                active = int(argv[1])
                return SimpleNamespace(stdout="")
            if argv == ["fgconsole"]:
                return SimpleNamespace(stdout=str(active))
            self.assertEqual(active, 1)
            reads += 1
            return SimpleNamespace(stdout=encoded([] if reads == 1 else plasma()))
        greeter = {"uid": 957, "gid": 957, "vt": 1, "environment": {}}
        with patch("vela_bench.conditions.time.sleep"):
            actual = greeter_outputs(SimpleNamespace(run=run), Layout(), greeter, activate=True)
        self.assertEqual(calls[:2], [["chvt", "1"], ["fgconsole"]])
        self.assertEqual(reads, 2)
        self.assertEqual(actual[0]["name"], "DP-1")

    def test_only_native_setconfig_rejection_after_identity_validation_permits_restart(self):
        from unittest.mock import Mock
        marker = {"schema": 1, "event": "output-configuration-failed", "stage": "kscreen-set-config"}
        saved = plasma()
        fresh = plasma()
        fresh[0]["x"] = 0
        cases = ((marker, 1, None, True), ({}, 1, None, False),
                 (dict(marker, stage="get-config"), 1, None, False),
                 (marker, 2, None, False), (marker, None, 8, False))
        for failure, code, timeout, eligible in cases:
            with self.subTest(failure=failure, code=code, timeout=timeout):
                def run(argv, **kwargs):
                    if "--apply" in argv:
                        raise HostOperationError(argv, code, json.dumps(failure), "driver rejected", timeout=timeout)
                    return SimpleNamespace(stdout="1\n" if argv == ["fgconsole"] else encoded(fresh))
                host = SimpleNamespace(run=Mock(side_effect=run))
                with patch("vela_bench.conditions.greeter_environment", return_value={"uid": 957, "gid": 957, "vt": 1, "environment": {}}), \
                        patch("vela_bench.conditions.output_identities", return_value={"DP-1": "original"}), \
                        patch("vela_bench.conditions.set_brightness"), patch("vela_bench.conditions.set_power"):
                    result = restore_conditions(host, Layout(), {"outputs": saved, "output_identities": {"DP-1": "original"},
                        "brightness": {"value": 25}, "power_profile": "balanced"}, lambda: [])
                self.assertEqual(result["status"], "failed")
                self.assertEqual(result["output_restart_eligible"], eligible)
                self.assertEqual(result["output_failed_operation"]["stderr"], "driver rejected")
                self.assertEqual(result["outputs_requested"], saved)
                self.assertEqual(result["outputs_before"], fresh)

    def test_restore_verifies_matching_layout_without_reapplying_duplicate_mode(self):
        from unittest.mock import Mock
        saved, fresh = plasma(), plasma()
        fresh[0]["modes"] = [dict(saved[0]["modes"][0], id=mode_id) for mode_id in ("159", "161")]
        fresh[0]["current_mode_id"] = "161"
        reads = iter((encoded(fresh), encoded(saved)))

        def run(argv, **kwargs):
            if "--apply" in argv:
                self.fail("An unchanged physical layout must not reach KScreen SetConfig")
            if argv[0] == "chvt":
                return SimpleNamespace(stdout="")
            return SimpleNamespace(stdout="1\n" if argv == ["fgconsole"] else next(reads))

        host = SimpleNamespace(run=Mock(side_effect=run))
        identities = {"DP-1": "original", "HDMI-A-1": "original-hdmi"}
        with patch("vela_bench.conditions.greeter_environment", return_value={"uid": 957, "gid": 957, "vt": 1, "environment": {}}), \
                patch("vela_bench.conditions.output_identities", return_value=identities), \
                patch("vela_bench.conditions.set_brightness"), patch("vela_bench.conditions.set_power"):
            result = restore_conditions(host, Layout(), {"outputs": saved, "output_identities": identities,
                                       "brightness": {"value": 25}, "power_profile": "balanced"}, lambda: [])
        self.assertEqual(result["status"], "passed")
        self.assertIs(result["output_apply_needed"], False)
        self.assertEqual(result["outputs_before"], fresh)
        self.assertEqual(result["outputs_after"], saved)
        self.assertEqual(sum("--outputs" in call.args[0] for call in host.run.call_args_list), 2)

    def test_restore_corrects_mode_that_changes_after_a_matching_first_query(self):
        from unittest.mock import Mock
        saved, fresh, drifted, corrected = (plasma() for _ in range(4))
        saved[1]["modes"][0]["refresh_mhz"] = 74973
        for rows, mode_id in ((fresh, "159"), (drifted, "162"), (corrected, "96")):
            rows[1]["modes"].append(dict(saved[1]["modes"][0], id=mode_id))
            rows[1]["current_mode_id"] = mode_id
        drifted[1]["current_mode_id"] = "preferred"
        identities = {"DP-1": "original", "HDMI-A-1": "original-hdmi"}
        snapshot = {"outputs": saved, "output_identities": identities,
                    "brightness": {"value": 25}, "power_profile": "balanced"}
        greeter = {"uid": 957, "gid": 957, "vt": 1, "environment": {}}

        for case in ("corrected", "still wrong", "missing mode", "replaced monitor", "personal session", "rejected"):
            with self.subTest(case=case):
                read_back = copy.deepcopy(drifted)
                if case == "missing mode":
                    read_back[1]["modes"].pop()
                final = drifted if case == "still wrong" else corrected
                reads = iter(map(encoded, (fresh, read_back, final)))
                seen_identities = [identities, identities, identities]
                if case == "replaced monitor":
                    seen_identities[1] = identities | {"HDMI-A-1": "replacement"}

                def run(argv, **kwargs):
                    if argv == ["fgconsole"]:
                        return SimpleNamespace(stdout="1\n")
                    if "--apply" in argv and case == "rejected":
                        marker = {"schema": 1, "event": "output-configuration-failed", "stage": "kscreen-set-config"}
                        raise HostOperationError(argv, 1, json.dumps(marker), "driver rejected")
                    if argv[0] == "chvt" or "--apply" in argv:
                        return SimpleNamespace(stdout="")
                    return SimpleNamespace(stdout=next(reads))

                host = SimpleNamespace(run=Mock(side_effect=run))
                late_sessions = [{"Type": "wayland", "Class": "user"}] if case == "personal session" else []
                sessions = Mock(side_effect=[[], [], late_sessions])
                with patch("vela_bench.conditions.greeter_environment", return_value=greeter), \
                        patch("vela_bench.conditions.output_identities", side_effect=seen_identities), \
                        patch("vela_bench.conditions.set_brightness"), patch("vela_bench.conditions.set_power"):
                    result = restore_conditions(host, Layout(), snapshot, sessions)
                self.assertEqual(result["status"], "passed" if case == "corrected" else "failed")
                self.assertFalse(result.get("output_restart_eligible"))
                if case == "still wrong":
                    self.assertIn("HDMI-A-1: expected 1920x1080 at 74973 mHz, observed 1920x1080 at 60000 mHz",
                                  result["errors"][0])
                applies = [call.args[0] for call in host.run.call_args_list if "--apply" in call.args[0]]
                if case in ("corrected", "still wrong", "rejected"):
                    self.assertEqual(len(applies), 1)
                    requested = json.loads(applies[0][-1])[1]
                    self.assertEqual(requested["current_mode_id"], "162")
                    self.assertEqual(requested["modes"], [drifted[1]["modes"][1]])
                    self.assertEqual(result["outputs_before_correction"], drifted)
                else:
                    self.assertEqual(applies, [])
                if case == "corrected":
                    self.assertEqual(result["outputs_after"], corrected)

    def test_only_exhausted_output_announcement_permits_query_restart(self):
        for error, eligible in ((OutputsUnavailable('announcement deadline'), True),
                                (BenchError('invalid socket or inventory'), False)):
            with self.subTest(error=error), \
                    patch('vela_bench.conditions.greeter_environment', return_value={}), \
                    patch('vela_bench.conditions.greeter_outputs', side_effect=error), \
                    patch('vela_bench.conditions.set_brightness'), patch('vela_bench.conditions.set_power'):
                result = restore_conditions(SimpleNamespace(), Layout(),
                    {'brightness': {'value':25}, 'power_profile':'balanced'}, lambda: [])
                self.assertEqual(result['status'], 'failed')
                self.assertEqual(result.get('output_restart_eligible', False), eligible)
                if eligible:
                    self.assertEqual(result['output_restart_reason'], 'output-announcement-deadline')

    def test_restoration_readback_checks_identity_and_exact_layout_without_a_restart(self):
        from unittest.mock import Mock
        for changed in (False, True):
            with self.subTest(changed=changed):
                saved, fresh = plasma(), plasma()
                fresh[0]["x"] = 0
                reads = iter((encoded(fresh), encoded(saved)))

                def run(argv, **kwargs):
                    if argv[0] == "chvt" or "--apply" in argv:
                        return SimpleNamespace(stdout="")
                    return SimpleNamespace(stdout="1\n" if argv == ["fgconsole"] else next(reads))

                host = SimpleNamespace(run=Mock(side_effect=run))
                with patch("vela_bench.conditions.greeter_environment", return_value={"uid": 957, "gid": 957, "vt": 1, "environment": {}}), \
                        patch("vela_bench.conditions.output_identities", side_effect=[{"DP-1": "original"},
                            {"DP-1": "replacement" if changed else "original"}]), \
                        patch("vela_bench.conditions.set_brightness"), patch("vela_bench.conditions.set_power"):
                    result = restore_conditions(host, Layout(), {"outputs": saved, "output_identities": {"DP-1": "original"},
                        "brightness": {"value": 25}, "power_profile": "balanced"}, lambda: [])
                self.assertEqual(result["status"], "failed" if changed else "passed")
                self.assertIs(result["output_apply_needed"], True)
                self.assertFalse(result.get("output_restart_eligible"))
                self.assertEqual(result["outputs_after"], saved)
                self.assertEqual(sum("--apply" in call.args[0] for call in host.run.call_args_list), 1)

    def test_read_only_probe_refuses_inactive_greeter_without_switching_vt(self):
        from unittest.mock import Mock
        host = SimpleNamespace(run=Mock(return_value=SimpleNamespace(stdout="3\n")))
        with self.assertRaisesRegex(BenchError, "after START"):
            greeter_outputs(host, Layout(), {"vt": 1}, activate=False)
        host.run.assert_called_once_with(["fgconsole"], timeout=5)

    def test_empty_output_deadline_is_bounded_and_identifies_adapter_and_vt(self):
        host = SimpleNamespace(run=lambda argv, **kwargs: SimpleNamespace(stdout="1\n" if argv == ["fgconsole"] else encoded([])))
        with patch("vela_bench.conditions.time.monotonic", side_effect=[0, 9]), self.assertRaisesRegex(BenchError, "tty1: plasma.*empty.*deadline"):
            greeter_outputs(host, Layout(), {"vt": 1, "uid": 957, "gid": 957, "environment": {}}, activate=True)

    def test_restore_attempts_brightness_and_power_even_when_output_restore_fails(self):
        class Host:
            def run(self, command, **kwargs):
                raise BenchError("display unavailable")
        with patch("vela_bench.conditions.greeter_environment", return_value={"uid": 957, "gid": 957,
                    "vt": 1, "environment": {}}), patch("vela_bench.conditions.set_brightness") as brightness, \
                patch("vela_bench.conditions.set_power") as power:
            result = restore_conditions(Host(), Layout(), {"outputs": plasma(), "brightness": {"value": 25},
                                        "power_profile": "balanced"}, lambda: [])
            self.assertEqual(result["status"], "failed")
            self.assertEqual(result["components"], {"outputs": "failed", "brightness": "passed", "power_profile": "passed"})
            brightness.assert_called_once_with(unittest.mock.ANY, {"value": 25}, 25, retry_ddc_write=True)
            power.assert_called_once()

    def test_personal_session_cannot_supply_the_greeter_environment(self):
        with self.assertRaisesRegex(BenchError, "greeter"):
            greeter_environment([{"Class": "user", "Type": "wayland", "Seat": "seat0", "Remote": "no"}])


if __name__ == "__main__":
    unittest.main()
