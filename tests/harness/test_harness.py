# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""CPU checks for test infrastructure: no compositor, Qt or GPU is required."""

import contextlib
import io
import json
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from unittest.mock import Mock, patch
import zlib

from harness import (
    Image,
    PrivateBus,
    Session,
    State,
    TimeoutError,
    build_option,
    hermetic_environment,
    isolate_from_host,
)


class PersistentInput(unittest.TestCase):
    def run_input(self, reply):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        program = os.path.join(directory, "input")
        commands = os.path.join(directory, "commands")
        with open(program, "w") as script:
            script.write(f"#!{sys.executable}\nimport sys\n"
                         "for number, line in enumerate(sys.stdin):\n"
                         f"    with open({commands!r}, 'a') as log: log.write(line)\n"
                         "    if number == 0: print('OK', flush=True)\n"
                         f"    else: {reply}\n")
        os.chmod(program, 0o700)
        self.enterContext(patch("harness.tool", return_value=program))
        session = Session()
        session.client_env = dict(os.environ)
        return session, commands

    def test_one_keyboard_handles_multiple_actions_and_closes_after_a_failure(self):
        session, commands = self.run_input("print('OK', flush=True)")
        with self.assertRaisesRegex(RuntimeError, "test failure"):
            with session.input_session() as send:
                send("type", "first")
                send("key", "Return")
                raise RuntimeError("test failure")
        # The initialization appears once, before any panel input, and
        # cleanup closes stdin even when the caller raises inside the scene.
        with open(commands) as log:
            self.assertEqual(log.read(), "sleep\t0\ntype\tfirst\nkey\tReturn\n")

    def test_partial_reply_times_out_and_cleans_up(self):
        session, _ = self.run_input("sys.stdout.write('O'); sys.stdout.flush()")
        with patch("harness.TIME_SCALE", 0.02):
            with self.assertRaisesRegex(TimeoutError, "timed out replying"):
                with session.input_session() as send:
                    send("key", "Return")

    def test_refused_actions_and_exited_devices_fail(self):
        for reply, message in (("print('ERROR', flush=True)", "refused"),
                               ("sys.exit(0)", "exited before replying")):
            with self.subTest(reply=reply):
                session, _ = self.run_input(reply)
                with self.assertRaisesRegex(AssertionError, message):
                    with session.input_session() as send:
                        send("key", "Return")


class SessionReconnect(unittest.TestCase):
    def session(self):
        session = Session()
        session.process = Mock()
        session.process.poll.return_value = None
        session.log_text = lambda: "restart diagnostic"
        return session

    def test_restarted_process_can_exist_before_its_socket_listens(self):
        session = self.session()
        with tempfile.TemporaryDirectory() as directory, socket.socket(socket.AF_UNIX) as listener:
            session.socket_path = os.path.join(directory, "command.sock")
            listener.bind(session.socket_path)  # The old path can exist but refuse connections.
            listener.settimeout(2)

            def start_command_socket():
                time.sleep(0.03)
                listener.listen()
                with listener.accept()[0] as connection:
                    connection.recv(1024)
                    connection.sendall(b'{"outputs":[{"name":"HEADLESS-1"}]}\n')

            server = threading.Thread(target=start_command_socket)
            server.start()
            try:
                state = session.wait_for(lambda s: s["outputs"], reconnect=True, timeout=1, interval=0.005)
                self.assertEqual(state["outputs"][0]["name"], "HEADLESS-1")
            finally:
                server.join(timeout=3)
            self.assertFalse(server.is_alive())

    def test_reconnection_errors_are_only_retried_when_requested(self):
        for error in (FileNotFoundError(), ConnectionRefusedError(), ConnectionResetError(), BrokenPipeError()):
            with self.subTest(error=type(error).__name__):
                session = self.session()
                session.state = Mock(side_effect=[error, State({"outputs": [1]})])
                with self.assertRaises(type(error)):
                    session.wait_for(lambda s: s["outputs"])
                session.state = Mock(side_effect=[error, State({"outputs": [1]})])
                self.assertTrue(session.wait_for(lambda s: s["outputs"], reconnect=True)["outputs"])

    def test_reconnection_is_bounded_and_reports_the_last_error(self):
        session = self.session()
        session.state = Mock(side_effect=ConnectionRefusedError("not ready"))
        with self.assertRaisesRegex(TimeoutError, "ConnectionRefusedError.*not ready"):
            session.wait_for(lambda s: s["outputs"], reconnect=True, timeout=0.01, interval=0.001)

    def test_exited_supervisor_and_unrelated_errors_fail_immediately(self):
        session = self.session()
        session.process.poll.return_value = 7
        session.process.returncode = 7
        with self.assertRaisesRegex(AssertionError, "supervisor exited.*7"):
            session.wait_for(lambda s: s["outputs"], reconnect=True)
        session.process.poll.return_value = None
        for error in (PermissionError("denied"), json.JSONDecodeError("invalid state", "", 0)):
            session.state = Mock(side_effect=error)
            with self.assertRaises(type(error)):
                session.wait_for(lambda s: s["outputs"], reconnect=True)

    def test_accepted_socket_without_a_reply_still_times_out(self):
        session = self.session()
        with tempfile.TemporaryDirectory() as directory, socket.socket(socket.AF_UNIX) as listener:
            session.socket_path = os.path.join(directory, "command.sock")
            listener.bind(session.socket_path)
            listener.listen()
            with self.assertRaisesRegex(TimeoutError, "last connection error:.*[Tt]imeout"):
                session.wait_for(lambda s: s["outputs"], reconnect=True, timeout=0.02, interval=0.001)


class SessionCleanup(unittest.TestCase):
    def child(self, source):
        process = subprocess.Popen([sys.executable, "-c", source], start_new_session=True,
                                   stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        self.addCleanup(self.reap, process)
        return process

    @staticmethod
    def reap(process):
        if process.poll() is None:
            process.kill()
        process.wait()
        process.stdout.close()
        process.stderr.close()

    def test_already_crashed_compositor_fails_the_scenario(self):
        session = Session()
        session.process = self.child("raise SystemExit(7)")
        session.process.wait(timeout=3)
        with self.assertRaisesRegex(AssertionError, "stopped with 7"):
            session.stop()

    def test_already_clean_compositor_exit_is_accepted(self):
        session = Session()
        session.process = self.child("raise SystemExit(0)")
        session.process.wait(timeout=3)
        session.stop()

    def test_deliberate_failure_must_match_the_explicit_expected_exit(self):
        for actual in (1, 7):
            with self.subTest(actual=actual):
                session = Session(expected_exit=1)
                session.process = self.child(f"raise SystemExit({actual})")
                session.process.wait(timeout=3)
                if actual == 1:
                    session.stop()
                else:
                    with self.assertRaisesRegex(AssertionError, "expected 1"):
                        session.stop()

    def test_running_compositor_is_stopped_and_reaped(self):
        session = Session()
        session.process = self.child("import signal,time\n"
                                     "signal.signal(signal.SIGTERM, lambda *_: exit(0))\n"
                                     "print('ready', flush=True)\nwhile True: time.sleep(1)")
        self.assertEqual(session.process.stdout.readline().strip(), "ready")
        session.stop()
        self.assertEqual(session.process.returncode, 0)

    def test_uncooperative_client_is_killed_and_reaped(self):
        session = Session()
        client = self.child("import signal,time\nsignal.signal(signal.SIGTERM, signal.SIG_IGN)\n"
                            "print('ready', flush=True)\nwhile True: time.sleep(1)")
        self.assertEqual(client.stdout.readline().strip(), "ready")
        session.clients.append(client)
        session.stop()
        self.assertIsNotNone(client.returncode)

    def test_startup_uses_private_home_and_state_paths(self):
        session = Session()
        host_home = os.environ.get("HOME")
        with tempfile.TemporaryDirectory() as missing_build, patch("harness.BUILD", missing_build):
            with contextlib.redirect_stdout(io.StringIO()), self.assertRaises(FileNotFoundError):
                session.start()
        root = session.directory
        self.assertEqual(session.env["HOME"], os.path.join(root, "home"))
        self.assertEqual(session.env["XDG_STATE_HOME"], os.path.join(root, "state"))
        for key in ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"):
            self.assertEqual(os.path.dirname(session.env[key]), root)
        self.assertNotEqual(session.env["HOME"], host_home)
        self.assertEqual(os.environ.get("HOME"), host_home)
        self.assertFalse(os.path.exists(root))

    def test_compositor_launch_receives_private_environment(self):
        """Verify the compositor receives private XDG paths, not just Session.env."""
        session = Session()
        launched = {}

        def record_popen(*args, **kwargs):
            launched.update(kwargs)
            raise FileNotFoundError("compositor launch intercepted")

        with patch("harness.subprocess.Popen", side_effect=record_popen), \
                contextlib.redirect_stdout(io.StringIO()), self.assertRaises(FileNotFoundError):
            session.start()
        env = launched["env"]
        root = session.directory
        self.assertEqual(env["HOME"], os.path.join(root, "home"))
        self.assertEqual(env["XDG_STATE_HOME"], os.path.join(root, "state"))
        for key in ("XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME"):
            self.assertEqual(os.path.dirname(env[key]), root)
        self.assertFalse(os.path.exists(root))

    def test_home_creation_failure_does_not_mask_error_or_leak_directory(self):
        """An early mkdir error must not try to dump a non-existent log."""
        session = Session()
        real_mkdir = os.mkdir

        def deny_private_home(path, *args, **kwargs):
            if os.fspath(path).endswith("/home"):
                raise PermissionError("injected home failure")
            return real_mkdir(path, *args, **kwargs)

        with patch("harness.os.mkdir", side_effect=deny_private_home), \
                contextlib.redirect_stdout(io.StringIO()), \
                self.assertRaisesRegex(PermissionError, "injected home failure"):
            session.start()
        self.assertIsNone(session.log_path)
        self.assertFalse(os.path.exists(session.directory))

    def test_failed_startup_removes_temporary_directory_and_closes_log(self):
        session = Session()
        with tempfile.TemporaryDirectory() as missing_build, patch("harness.BUILD", missing_build):
            with contextlib.redirect_stdout(io.StringIO()), self.assertRaises(FileNotFoundError):
                session.start()
        self.assertFalse(os.path.exists(session.directory))
        self.assertTrue(session.log.closed)


@unittest.skipUnless(shutil.which("dbus-daemon") and shutil.which("dbus-send"), "needs dbus-daemon and dbus-send")
class PrivateBusCleanup(unittest.TestCase):
    """What a private bus activates must neither reach the host session nor
    outlive the bus (it once kept the desktop portal of every test run
    connected to the developer's compositor)."""

    HOST = {"WAYLAND_DISPLAY": "wayland-0", "DISPLAY": ":0", "WAYLAND_SOCKET": "3",
            "XDG_RUNTIME_DIR": "/run/user/1000"}

    def activated_service(self, directory, ignore_term=False):
        """A .service file whose program reports its pid and environment."""
        report = os.path.join(directory, "report.json")
        program = os.path.join(directory, "service.py")
        with open(program, "w") as file:
            file.write("import json, os, signal, sys, time\n"
                       + ("signal.signal(signal.SIGTERM, signal.SIG_IGN)\n" if ignore_term else "")
                       + "with open(sys.argv[1] + '.part', 'w') as f:\n"
                       "    json.dump({'pid': os.getpid(), 'env': dict(os.environ)}, f)\n"
                       "os.rename(sys.argv[1] + '.part', sys.argv[1])\n"
                       "while True: time.sleep(1)\n")
        services = os.path.join(directory, "services")
        os.mkdir(services)
        with open(os.path.join(services, "org.vela.TestService.service"), "w") as file:
            file.write(f"[D-BUS Service]\nName=org.vela.TestService\nExec={sys.executable} {program} {report}\n")
        return services, report

    @staticmethod
    def start_service(bus, name):
        return subprocess.run(["dbus-send", f"--bus={bus.address}", "--print-reply", "--reply-timeout=500",
                               "--dest=org.freedesktop.DBus", "/org/freedesktop/DBus",
                               "org.freedesktop.DBus.StartServiceByName", f"string:{name}", "uint32:0"],
                              capture_output=True, text=True, timeout=10)

    @staticmethod
    def identity(pid):
        """Return a live process identity; a zombie has already released its fds."""
        try:
            with open(f"/proc/{pid}/stat") as stat:
                fields = stat.read().rsplit(")", 1)[1].split()
            if fields[0] in ("Z", "X", "x"):
                return None
            return pid, fields[19]  # starttime; distinguish a reused PID
        except FileNotFoundError:
            return None

    def check_activated_child_is_stopped(self, ignore_term):
        with tempfile.TemporaryDirectory() as directory, patch.dict(os.environ, self.HOST):
            services, report = self.activated_service(directory, ignore_term)
            bus = PrivateBus(services=services)
            bus.start()
            self.addCleanup(bus.stop)
            self.assertEqual(os.getsid(bus.process.pid), bus.process.pid)
            self.start_service(bus, "org.vela.TestService") # it never takes the name: a timeout
            deadline = time.monotonic() + 10
            while not os.path.exists(report) and time.monotonic() < deadline:
                time.sleep(0.02)
            with open(report) as file:
                child = json.load(file)
            identity = self.identity(child["pid"])
            self.assertIsNotNone(identity)
            for key in ("WAYLAND_DISPLAY", "DISPLAY", "WAYLAND_SOCKET"):
                self.assertNotIn(key, child["env"])
            runtime = child["env"]["XDG_RUNTIME_DIR"]
            self.assertEqual(os.path.dirname(runtime), bus.directory)
            private = bus.directory
            bus.stop()
            self.assertNotEqual(self.identity(child["pid"]), identity, "the activated service outlived its bus")
            self.assertFalse(os.path.exists(private))

    def test_activated_service_stops_with_the_bus(self):
        self.check_activated_child_is_stopped(ignore_term=False)

    def test_activated_service_ignoring_sigterm_is_killed(self):
        self.check_activated_child_is_stopped(ignore_term=True)

    def test_zombie_only_group_is_not_live(self):
        # A child that exits but hasn't been waited for is a zombie on Linux.
        # PID 1 can leave activated services in this state indefinitely in CI.
        from harness import _group_has_live_members, stop_process_group

        process = subprocess.Popen([sys.executable, "-c", "pass"], start_new_session=True)
        self.addCleanup(process.wait)
        deadline = time.monotonic() + 10
        while time.monotonic() < deadline:
            with open(f"/proc/{process.pid}/stat") as stat:
                state = stat.read().rsplit(")", 1)[1].split()[0]
            if state == "Z":
                break
            time.sleep(0.02)
        else:
            self.fail("test child did not become a zombie")
        self.assertIsNone(self.identity(process.pid))
        self.assertFalse(_group_has_live_members(process.pid))
        started = time.monotonic()
        stop_process_group(process, timeout=0.25)
        self.assertLess(time.monotonic() - started, 1.5)

    def test_default_bus_activates_nothing(self):
        with PrivateBus() as bus:
            result = self.start_service(bus, "org.freedesktop.portal.Desktop")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("org.freedesktop.DBus.Error.ServiceUnknown", result.stderr)

    def test_failed_start_leaves_no_directory(self):
        bus = PrivateBus()
        with patch("harness.subprocess.Popen", side_effect=FileNotFoundError("dbus-daemon")), \
                self.assertRaises(FileNotFoundError):
            bus.start()
        self.assertIsNone(bus.directory)


class HostIsolation(unittest.TestCase):
    """The sessions under test get nothing of the machine running them, or
    of the session running the tests: a low mouse battery's notification,
    from the host's UPower, once covered the panels the GPU suites look at."""

    KEPT = {"PATH": "/opt/bin:/usr/bin", "USER": "tester", "VK_DRIVER_FILES": "/usr/share/vulkan/icd.d/radeon_icd.json",
            "ASAN_OPTIONS": "detect_leaks=1", "LD_LIBRARY_PATH": "/opt/driver/lib", "__GLX_VENDOR_LIBRARY_NAME": "nvidia",
            "MESA_VK_DEVICE_SELECT": "1002:7550", "VELA_BUILD": "/src/build", "VELA_GPU_CI_STRICT": "1",
            "VELA_TEST_TIME_SCALE": "2", "QSG_INFO": "1"}
    HOST = {"WAYLAND_DISPLAY": "wayland-0", "DISPLAY": ":0", "DBUS_SESSION_BUS_ADDRESS": "unix:path=/run/user/1000/bus",
            "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/run/dbus/system_bus_socket", "XDG_RUNTIME_DIR": "/run/user/1000",
            "XDG_CONFIG_DIRS": "/home/user/.config/kdedefaults:/etc/xdg", "XDG_DATA_DIRS": "/var/lib/flatpak/exports/share:/usr/share",
            "FLATPAK_SYSTEM_DIR": "/host/system/flatpak", "FLATPAK_USER_DIR": "/host/user/flatpak",
            "XDG_CURRENT_DESKTOP": "Vela:KDE", "QT_QPA_PLATFORMTHEME": "kde", "QT_SCALE_FACTOR": "2",
            "QT_LOGGING_RULES": "*.warning=false", "LANG": "it_IT.UTF-8", "LC_TIME": "it_IT.UTF-8", "TZ": "Europe/Rome",
            "XKB_DEFAULT_LAYOUT": "it", "XCURSOR_THEME": "Adwaita", "PIPEWIRE_REMOTE": "pipewire-0",
            "AT_SPI_BUS_ADDRESS": "unix:path=/run/user/1000/at-spi/bus", "VELA_SECRET_BACKEND": "kwallet",
            "HOME": "/home/user", "XDG_CONFIG_HOME": "/home/user/.config", "SHELL": "/bin/fish"}

    def environment(self):
        directory = self.enterContext(tempfile.TemporaryDirectory())
        return directory, hermetic_environment({**self.HOST, **self.KEPT}, directory)

    def test_only_the_kept_variables_pass(self):
        directory, env = self.environment()
        for key, value in self.KEPT.items():
            self.assertEqual(env.get(key), value, key)
        for key in ("WAYLAND_DISPLAY", "DISPLAY", "DBUS_SESSION_BUS_ADDRESS", "XDG_CURRENT_DESKTOP",
                    "QT_QPA_PLATFORMTHEME", "QT_SCALE_FACTOR", "QT_LOGGING_RULES", "LC_TIME", "XKB_DEFAULT_LAYOUT",
                    "XCURSOR_THEME", "PIPEWIRE_REMOTE", "AT_SPI_BUS_ADDRESS", "VELA_SECRET_BACKEND"):
            self.assertNotIn(key, env)
        self.assertEqual((env["LANG"], env["TZ"], env["SHELL"]), ("C.UTF-8", "UTC", "/bin/sh"))
        empty = self.enterContext(tempfile.TemporaryDirectory())
        self.assertEqual(hermetic_environment({}, empty)["PATH"], "/usr/local/bin:/usr/bin:/bin")

    def test_every_host_path_is_replaced_by_a_private_one(self):
        directory, env = self.environment()
        for key in ("HOME", "XDG_CONFIG_HOME", "XDG_DATA_HOME", "XDG_CACHE_HOME", "XDG_STATE_HOME", "XDG_RUNTIME_DIR",
                    "XDG_CONFIG_DIRS", "VELA_POWER_SUPPLY"):
            self.assertTrue(os.path.isdir(env[key]), key)
            self.assertEqual(os.path.commonpath([directory, env[key]]), directory, key)
        self.assertEqual(os.stat(env["XDG_RUNTIME_DIR"]).st_mode & 0o777, 0o700)
        self.assertEqual(os.listdir(env["XDG_CONFIG_DIRS"]), [])
        self.assertEqual(os.listdir(env["VELA_POWER_SUPPLY"]), [])
        # Missing on purpose: no system bus, keyboard layout or distribution.
        self.assertTrue(env["DBUS_SYSTEM_BUS_ADDRESS"].startswith("unix:path=" + directory))
        for path in (env["DBUS_SYSTEM_BUS_ADDRESS"].removeprefix("unix:path="), env["VELA_LOCALED_KEYBOARD"],
                     env["VELA_OS_RELEASE"]):
            self.assertEqual(os.path.commonpath([directory, path]), directory)
            self.assertFalse(os.path.exists(path), path)
        for view in env["XDG_DATA_DIRS"].split(":"):
            self.assertEqual(os.path.commonpath([directory, view]), directory)
        self.assertEqual(env["FLATPAK_SYSTEM_DIR"], os.path.join(directory, "flatpak"))
        self.assertNotIn("FLATPAK_USER_DIR", env)

    def test_system_data_hides_the_hosts_applications_and_vela(self):
        from harness import _system_data_view
        root = self.enterContext(tempfile.TemporaryDirectory())
        local, system = os.path.join(root, "local"), os.path.join(root, "share")
        for name in ("icons", "mime", "fonts", "applications", "desktop-directories", "vela", "xdg-desktop-portal",
                     "dbus-1"):
            os.makedirs(os.path.join(system, name))
        os.makedirs(os.path.join(local, "applications"))
        os.makedirs(os.path.join(local, "icons"))
        views = _system_data_view(os.path.join(root, "views"), (local, system, os.path.join(root, "missing")))
        self.assertEqual(len(views), 3)
        self.assertEqual(sorted(os.listdir(views[0])), ["icons"])
        self.assertEqual(sorted(os.listdir(views[1])), ["fonts", "icons", "mime"])
        self.assertEqual(os.readlink(os.path.join(views[1], "icons")), os.path.join(system, "icons"))
        self.assertEqual(os.listdir(views[2]), [])

    def test_a_private_bus_keeps_the_tests_system_bus(self):
        with patch.dict(os.environ, {"DBUS_SYSTEM_BUS_ADDRESS": "unix:path=/nonexistent/system",
                                     "DBUS_SESSION_BUS_ADDRESS": "unix:path=/run/user/1000/bus",
                                     "DBUS_STARTER_ADDRESS": "unix:path=/run/user/1000/bus"}), PrivateBus() as bus:
            self.assertEqual(bus.env["DBUS_SYSTEM_BUS_ADDRESS"], "unix:path=/nonexistent/system")
            self.assertNotIn("DBUS_SESSION_BUS_ADDRESS", bus.env)
            self.assertNotIn("DBUS_STARTER_ADDRESS", bus.env)

    def test_the_process_environment_is_replaced_once(self):
        self.addCleanup(time.tzset)
        with patch.dict(os.environ, {**self.HOST, **self.KEPT}, clear=True), \
                patch("harness._ISOLATED_DIRECTORY", None):
            directory = isolate_from_host()
            self.addCleanup(shutil.rmtree, directory, True)
            self.assertEqual(os.environ["TZ"], "UTC")
            self.assertEqual(time.tzname[0], "UTC")
            self.assertNotIn("WAYLAND_DISPLAY", os.environ)
            self.assertEqual(os.environ["VK_DRIVER_FILES"], self.KEPT["VK_DRIVER_FILES"])
            self.assertEqual(os.path.dirname(os.environ["XDG_RUNTIME_DIR"]), directory)
            os.environ["VELA_TEST_MARKER"] = "kept"
            self.assertEqual(isolate_from_host(), directory)
            self.assertEqual(os.environ["VELA_TEST_MARKER"], "kept")


class SharpnessEnvironment(unittest.TestCase):
    """sharpness-cpu differs from sharpness only by VELA_SYNC_FILE=0: it once
    reached run.py as a ctest environment variable, which the isolation
    drops, and both tests drew with the same synchronization."""

    def test_only_the_command_line_chooses_the_synchronization(self):
        from run import sharpness_environment
        host = {"PATH": "/usr/bin", "VELA_SYNC_FILE": "1", "WAYLAND_DISPLAY": "wayland-0", "DISPLAY": ":0"}
        cpu = sharpness_environment(host, "/usr/bin/python3", "0")
        self.assertEqual(cpu["VELA_SYNC_FILE"], "0")
        self.assertEqual((cpu["VELA_TEST_PYTHON"], cpu["VELA_TEST_MARK"]), ("/usr/bin/python3", "menu"))
        self.assertEqual(cpu["VELA_REQUIRE_GPU"], "1")
        self.assertNotIn("WAYLAND_DISPLAY", cpu)
        self.assertNotIn("DISPLAY", cpu)
        self.assertNotIn("VELA_SYNC_FILE", sharpness_environment(host, "/usr/bin/python3"))
        self.assertEqual(sharpness_environment({}, "python3", "1")["VELA_SYNC_FILE"], "1")
        with self.assertRaises(ValueError):
            sharpness_environment(host, "python3", "cpu")

    def test_a_hosts_variable_never_reaches_either_test(self):
        from run import sharpness_environment
        self.addCleanup(time.tzset)
        with patch.dict(os.environ, {"PATH": "/usr/bin", "VELA_SYNC_FILE": "0"}, clear=True), \
                patch("harness._ISOLATED_DIRECTORY", None):
            self.addCleanup(shutil.rmtree, isolate_from_host(), True)
            self.assertNotIn("VELA_SYNC_FILE", sharpness_environment(os.environ, sys.executable))

    def test_ctest_asks_sharpness_cpu_for_cpu_synchronization(self):
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        with open(os.path.join(root, "CMakeLists.txt")) as file:
            text = " ".join(file.read().split())
        self.assertRegex(text, r"add_test\(NAME sharpness-cpu COMMAND \S+ \S+/run\.py --sharpness --sync-file=0\)")
        self.assertRegex(text, r"add_test\(NAME sharpness COMMAND \S+ \S+/run\.py --sharpness\)")


class ClientStartupDiagnostics(unittest.TestCase):
    def session(self, directory):
        # No compositor needed: the harness should explain failures from a
        # subprocess that never creates a Wayland window.
        session = Session()
        session.directory = directory
        session.client_env = os.environ.copy()
        session.state = lambda: State({"windows": []})
        session.log_text = lambda: "test compositor log"
        return session

    def test_early_client_exit_reports_code_and_stderr(self):
        with tempfile.TemporaryDirectory() as directory:
            session = self.session(directory)
            try:
                with self.assertRaises(AssertionError) as raised:
                    session.open_window(
                        command=[sys.executable, "-u", "-c",
                                 "import sys; print('gbm_bo_create failed', file=sys.stderr); sys.exit(7)"],
                        timeout=2)
                self.assertIn("exited with status 7", str(raised.exception))
                self.assertIn("gbm_bo_create failed", str(raised.exception))
            finally:
                session.stop()

    def test_unmapped_live_client_timeout_includes_progress_output(self):
        with tempfile.TemporaryDirectory() as directory:
            session = self.session(directory)
            try:
                with self.assertRaises(AssertionError) as raised:
                    session.open_window(
                        command=[sys.executable, "-u", "-c",
                                 "import sys,time; print('calibrating compute workload', "
                                 "file=sys.stderr); time.sleep(5)"],
                        timeout=0.5)
                self.assertIn("after 0.5 s", str(raised.exception))
                self.assertIn("calibrating compute workload", str(raised.exception))
            finally:
                session.stop()


class BuildOptions(unittest.TestCase):
    """build_option reads the build's CMakeCache.txt: tests that need an
    optional client skip only when the build was told not to make it."""

    def option(self, cache, name="VELA_BUILD_GPU_TEST_TOOLS", **kwargs):
        with tempfile.TemporaryDirectory() as build, patch("harness.BUILD", build):
            if cache is not None:
                with open(os.path.join(build, "CMakeCache.txt"), "w") as out:
                    out.write(cache)
            return build_option(name, **kwargs)

    def test_on_and_off(self):
        for value, expected in (("ON", True), ("1", True), ("TRUE", True), ("OFF", False), ("0", False),
                                ("no", False), ("", False), ("X-NOTFOUND", False)):
            with self.subTest(value=value):
                self.assertIs(self.option(f"VELA_BUILD_TOOLS:BOOL=ON\nVELA_BUILD_GPU_TEST_TOOLS:BOOL={value}\n"),
                              expected)

    def test_other_options_are_not_read(self):
        self.assertTrue(self.option("VELA_BUILD_GPU_TEST_TOOLS_EXTRA:BOOL=OFF\n"))
        self.assertFalse(self.option("VELA_BUILD_TOOLS:BOOL=ON\n", default=False))

    def test_without_a_cache_the_default(self):
        self.assertTrue(self.option(None))
        self.assertFalse(self.option(None, default=False))


class ImageChecks(unittest.TestCase):
    @staticmethod
    def png(raw, width=2, height=6):
        def chunk(kind, data):
            return (struct.pack(">I", len(data)) + kind + data
                    + struct.pack(">I", zlib.crc32(kind + data)))
        header = struct.pack(">II5B", width, height, 8, 2, 0, 0, 0)
        return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header)
                + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b""))

    def read(self, data):
        with tempfile.NamedTemporaryFile() as file:
            file.write(data)
            file.flush()
            return Image.read(file.name)

    def test_all_png_filters_against_known_pixels(self):
        # Fixed encoded scanlines, independently specified. The Paeth rows
        # exercise above, left, upper-left, tie breaking and byte wraparound.
        raw = bytes((0, 10, 20, 30, 40, 50, 60,
                     1, 15, 25, 35, 30, 30, 30,
                     2, 5, 5, 5, 5, 5, 5,
                     3, 15, 20, 25, 18, 18, 18,
                     4, 5, 5, 5, 221, 5, 216,
                     4, 20, 226, 40, 30, 20, 196))
        image = self.read(self.png(raw))
        self.assertEqual((image.width, image.height), (2, 6))
        self.assertEqual(image.rows, [bytes(row) for row in
                         ((10, 20, 30, 40, 50, 60), (15, 25, 35, 45, 55, 65),
                          (20, 30, 40, 50, 60, 70), (25, 35, 45, 55, 65, 75),
                          (30, 40, 50, 20, 70, 35), (50, 10, 90, 80, 60, 30))])

    def test_invalid_png_filter_and_scanline_length_are_rejected(self):
        for raw in (bytes((5, 1, 2, 3)), bytes((0, 1, 2))):
            with self.subTest(raw=raw), self.assertRaises(AssertionError):
                self.read(self.png(raw, width=1, height=1))

    def test_changed_bounds_include_all_rgb_channels_and_exclude_bottom_rows(self):
        original = Image(3, 3, [bytes(9)] * 3)
        changed = Image(3, 3, [bytes((0, 0, 1, 0, 0, 0, 0, 0, 0)),
                               bytes((0, 0, 0, 0, 1, 0, 0, 0, 0)),
                               bytes((0, 0, 0, 0, 0, 0, 1, 0, 0))])
        self.assertIsNone(original.changed_bounds(original))
        self.assertEqual(changed.changed_bounds(original), (0, 0, 3, 3))
        self.assertEqual(changed.changed_bounds(original, height=2), (0, 0, 2, 2))
        self.assertIsNone(changed.changed_bounds(original, height=0))
        with self.assertRaises(AssertionError):
            changed.changed_bounds(Image(1, 1, [bytes(3)]))


if __name__ == "__main__":
    unittest.main()
