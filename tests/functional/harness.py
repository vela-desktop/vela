# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""A display-less Vela session, driven by the tests as a person would.

The compositor runs on the wlroots headless backend, in temporary
configuration directories: nothing it does touches the real session. The
windows are vela-pattern's; keyboard and mouse are vela-input's virtual
ones; the state is read with the "state" request on the command socket
(state_json in command.c).

Python standard library only. The hardware suites require a Vulkan 1.4 GPU.
The separate Lavapipe test opts into software rendering explicitly."""

import atexit
import builtins
from contextlib import contextmanager
import json
import math
import os
import re
import select
import shutil
import struct
import signal
import socket
import subprocess
import tempfile
import threading
import time
from xml.sax.saxutils import escape as xml_escape
import zlib

from renderer_identity import verify_renderer_vendor

# Opt-in only: keep the functional test harness standard-library-only.
_PROFILE = os.environ.get("VELA_FUNCTIONAL_PROFILE") == "1"
_WAYLAND_TRACE = re.compile(r"\[\d{2}:\d{2}:\d{2}\.\d{6}\] ")
_METRICS = {}
# Hosts with slow CPUs (the rented GPU CI's) wait this many times longer for
# what the tests expect to happen; what they check stays the same.
TIME_SCALE = float(os.environ.get("VELA_TEST_TIME_SCALE") or 1)
if not math.isfinite(TIME_SCALE) or TIME_SCALE <= 0:
    raise ValueError(f"VELA_TEST_TIME_SCALE must be a positive number, not {TIME_SCALE}")


def _profile(metric, duration):
    if _PROFILE:
        count, seconds = _METRICS.get(metric, (0, 0.0))
        _METRICS[metric] = (count + 1, seconds + duration)


@atexit.register
def _print_profile():
    if _PROFILE:
        for metric, (count, seconds) in sorted(_METRICS.items()):
            print(f"test-profile {metric}: {seconds:.3f}s / {count} calls", flush=True)


ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.environ.get("VELA_BUILD", os.path.join(ROOT, "build"))


def tool(name):
    return os.path.join(BUILD, "tools", name)


def build_option(name, default=True):
    """A boolean CMake option of the build under test, from its CMakeCache.txt
    (`default` without one)."""
    try:
        with open(os.path.join(BUILD, "CMakeCache.txt"), errors="replace") as cache:
            text = cache.read()
    except OSError:
        return default
    match = re.search(rf"^{re.escape(name)}:BOOL=(.*)$", text, re.MULTILINE)
    if not match:
        return default
    value = match.group(1).strip().upper()  # CMake's false constants
    return value not in ("", "0", "OFF", "NO", "N", "FALSE", "IGNORE", "NOTFOUND") and not value.endswith("-NOTFOUND")


class TimeoutError(AssertionError):
    pass


# What would connect a process to the session the tests run in (the
# developer's own Vela, or any desktop), rather than to the one under test.
HOST_DISPLAY_VARIABLES = ("WAYLAND_DISPLAY", "DISPLAY", "QT_WAYLAND_RECONNECT", "WAYLAND_SOCKET")


def environment_without_display():
    """os.environ without the host session's display."""
    return {key: value for key, value in os.environ.items() if key not in HOST_DISPLAY_VARIABLES}


# What the functional tests keep of the environment they are run in
# (docs/testing.md, "What the tests take from the machine"): the programs,
# the user, the GPU driver's and the analyzers' settings, and their own
# knobs. Everything else is the host session's (its buses, runtime
# directory, displays, Qt and KDE settings, language, keyboard, time zone),
# and would make a result depend on the machine and on who runs it.
KEPT_VARIABLES = re.compile(
    r"PATH|USER|LOGNAME|TMPDIR|LD_LIBRARY_PATH|PYTHONPATH|PYTHONDONTWRITEBYTECODE|PYTHONUNBUFFERED"
    r"|[A-Z]*SAN_OPTIONS|LLVM_PROFILE_FILE|GCOV_PREFIX|GCOV_PREFIX_STRIP"
    r"|VK_[A-Z0-9_]+|MESA_[A-Z0-9_]+|RADV_[A-Z0-9_]+|AMD_[A-Z0-9_]+|ANV_[A-Z0-9_]+|INTEL_[A-Z0-9_]+"
    r"|__GL[A-Z0-9_]*|__EGL[A-Z0-9_]*|__NV[A-Z0-9_]*|LIBGL_[A-Z0-9_]+|GBM_BACKEND|DRI_PRIME"
    r"|QSG_INFO|QT_FORCE_STDERR_LOGGING"
    r"|VELA_(BUILD|TEST_[A-Z0-9_]+|GPU_[A-Z0-9_]+|FUNCTIONAL_PROFILE|SHUTDOWN_[A-Z0-9_]+|CAPTURE_TEST_[A-Z0-9_]+"
    r"|QT_SYNC_FILE|VULKAN_VALIDATION)")

# What the host's data directories may not show the sessions under test:
# its applications (Start and the default apps would list them), the Vela
# installed on it (its themes and pictures, older or newer than the build),
# its portals' and D-Bus services' choices.
HIDDEN_SYSTEM_DATA = ("applications", "desktop-directories", "vela", "xdg-desktop-portal", "dbus-1")
SYSTEM_DATA_DIRS = ("/usr/local/share", "/usr/share")


def _system_data_view(directory, sources=SYSTEM_DATA_DIRS, hidden=HIDDEN_SYSTEM_DATA):
    """For each system data directory, one in `directory` with a link to
    each of its entries but the hidden ones; their paths, in order."""
    views = []
    for index, source in enumerate(sources):
        view = os.path.join(directory, f"share-{index}")
        os.makedirs(view, exist_ok=True)
        try:
            names = os.listdir(source)
        except OSError:
            names = []
        for name in names:
            if name not in hidden:
                os.symlink(os.path.join(source, name), os.path.join(view, name))
        views.append(view)
    return views


def hermetic_environment(host, directory):
    """The environment the functional tests run in: the variables of `host`
    that KEPT_VARIABLES allows, and private directories in `directory` for
    everything a session would otherwise find of the machine.

    No session bus (each test that needs one starts a PrivateBus) and a
    system bus that doesn't exist: UPower's batteries, NetworkManager,
    BlueZ, logind and polkit are this machine's (a low mouse battery's
    notification covered the panels under test). A runtime directory of its
    own: no PipeWire, Wayland or X11 socket and no user service of the host
    session. Neither its configuration nor its applications, keyboard
    layout (systemd-localed's file), distribution (os-release), batteries
    (/sys/class/power_supply), language or time zone."""
    env = {key: value for key, value in host.items() if KEPT_VARIABLES.fullmatch(key)}
    env.setdefault("PATH", "/usr/local/bin:/usr/bin:/bin")
    for name in ("home", "config", "data", "cache", "state", "etc-xdg", "power-supply"):
        os.makedirs(os.path.join(directory, name), exist_ok=True)
    runtime = os.path.join(directory, "runtime")
    os.makedirs(runtime, mode=0o700, exist_ok=True)
    env.update({
        "HOME": os.path.join(directory, "home"),
        "XDG_CONFIG_HOME": os.path.join(directory, "config"),
        "XDG_DATA_HOME": os.path.join(directory, "data"),
        "XDG_CACHE_HOME": os.path.join(directory, "cache"),
        "XDG_STATE_HOME": os.path.join(directory, "state"),
        "XDG_RUNTIME_DIR": runtime,
        "XDG_CONFIG_DIRS": os.path.join(directory, "etc-xdg"),
        "XDG_DATA_DIRS": ":".join(_system_data_view(directory)),
        # System Flatpak launchers live outside the XDG data directories.
        "FLATPAK_SYSTEM_DIR": os.path.join(directory, "flatpak"),
        "DBUS_SYSTEM_BUS_ADDRESS": "unix:path=" + os.path.join(directory, "no-system-bus"),
        "VELA_LOCALED_KEYBOARD": os.path.join(directory, "no-00-keyboard.conf"),
        "VELA_OS_RELEASE": os.path.join(directory, "no-os-release"),
        "VELA_POWER_SUPPLY": os.path.join(directory, "power-supply"),
        "SHELL": "/bin/sh",
        "LANG": "C.UTF-8",
        "TZ": "UTC",
    })
    return env


_ISOLATED_DIRECTORY = None


def isolate_from_host():
    """Replace this process's environment with hermetic_environment(), once:
    the sessions, tools and helpers the tests start inherit it. run.py does
    it before loading the tests; the recording scripts, which want the
    host's apps, don't."""
    global _ISOLATED_DIRECTORY
    if _ISOLATED_DIRECTORY:
        return _ISOLATED_DIRECTORY
    directory = tempfile.mkdtemp(prefix="vela-host-")
    atexit.register(shutil.rmtree, directory, True)
    env = hermetic_environment(os.environ, directory)
    os.environ.clear()
    os.environ.update(env)
    time.tzset()
    _ISOLATED_DIRECTORY = directory
    return directory


def _group_has_live_members(group):
    """Linux /proc: zombies still have PIDs and a process group, but no fds.

    Services orphaned by a D-Bus daemon may stay zombies until PID 1 reaps
    them (which some CI containers never do). killpg(group, 0) reports such
    a zombie-only group as present even though nothing is running.
    """
    with os.scandir("/proc") as processes:
        for entry in processes:
            if not entry.name.isdecimal():
                continue
            try:
                with open(f"/proc/{entry.name}/stat") as stat:
                    fields = stat.read().rsplit(")", 1)[1].split()
                # Fields after (comm): state, ppid, process group, ...
                if int(fields[2]) == group and fields[0] not in ("Z", "X", "x"):
                    return True
            except (OSError, ValueError, IndexError):
                # The process can exit while /proc is being inspected.
                continue
    return False


def stop_process_group(process, timeout=3):
    """Stop a start_new_session process and its group, TERM then KILL.

    The group can outlive its leader. Wait for all *live* group members,
    not for orphaned zombies whose resources are already released.
    """
    group = process.pid

    def signal_group(number):
        try:
            os.killpg(group, number)
            return True
        except ProcessLookupError:
            return False

    if not signal_group(signal.SIGTERM):
        process.wait()
        return
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        process.poll()  # Reap the leader if it has exited.
        if not _group_has_live_members(group):
            process.wait()
            return
        time.sleep(0.02)
    signal_group(signal.SIGKILL)
    process.wait()
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        if not _group_has_live_members(group):
            return
        time.sleep(0.02)
    if _group_has_live_members(group):
        raise RuntimeError(f"process group {group} still has live members after SIGKILL")


_BUS_CONFIG = """<!DOCTYPE busconfig PUBLIC "-//freedesktop//DTD D-Bus Bus Configuration 1.0//EN"
 "http://www.freedesktop.org/standards/dbus/1.0/busconfig.dtd">
<busconfig>
  <type>session</type>
  <listen>unix:dir={directory}</listen>
  <auth>EXTERNAL</auth>
  <policy context="default">
    <allow send_destination="*" eavesdrop="true"/>
    <allow eavesdrop="true"/>
    <allow own="*"/>
  </policy>
{services}</busconfig>
"""


class PrivateBus:
    """A private D-Bus bus for one test, gone with everything it started.

    with PrivateBus() as bus:
        Session(env={"DBUS_SESSION_BUS_ADDRESS": bus.address})

    By default it activates nothing: no service directories, so a name
    nobody owns is an immediate error rather than the host's service (the
    session bus would start the desktop portal or the secret service, with
    the bus's environment). `services` is a directory of .service files the
    bus may activate. Activated services get no display of the host session
    and a private XDG_RUNTIME_DIR, and run in the bus's process group, which
    stop() terminates whole."""

    def __init__(self, services=None):
        self.services = services
        self.process = None
        self.directory = None
        self.address = None

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, kind, value, traceback):
        self.stop()
        return False

    def start(self):
        try:
            self._start()
        except BaseException:
            self.stop()
            raise
        return self.address

    def _start(self):
        self.directory = tempfile.mkdtemp(prefix="vela-bus-")
        runtime = os.path.join(self.directory, "runtime")
        os.mkdir(runtime, 0o700)
        services = f"  <servicedir>{xml_escape(self.services)}</servicedir>\n" if self.services else ""
        config = os.path.join(self.directory, "bus.conf")
        with open(config, "w") as file:
            file.write(_BUS_CONFIG.format(directory=xml_escape(self.directory), services=services))
        # The bus gives its services its own address; a system bus chosen
        # for the tests (isolate_from_host's missing one) stays theirs.
        env = {key: value for key, value in environment_without_display().items()
               if not key.startswith("DBUS_") or key == "DBUS_SYSTEM_BUS_ADDRESS"}
        env["XDG_RUNTIME_DIR"] = runtime
        self.env = env
        self.process = subprocess.Popen(["dbus-daemon", f"--config-file={config}", "--nofork", "--nopidfile",
                                         "--print-address=1"], env=env, stdout=subprocess.PIPE,
                                        stderr=subprocess.DEVNULL, text=True, start_new_session=True)
        self.address = self.process.stdout.readline().strip()
        if not self.address:
            raise AssertionError("the private D-Bus bus failed to start")

    def stop(self):
        if self.process:
            stop_process_group(self.process)
            self.process.stdout.close()
            self.process = None
        if self.directory:
            shutil.rmtree(self.directory, ignore_errors=True)
            self.directory = None


class SurfaceChanges:
    """Control the test compositor's globals independently of its clients."""

    def __init__(self, case):
        self.reader, self.writer = os.pipe()
        case.addCleanup(os.close, self.reader)
        case.addCleanup(os.close, self.writer)

    def session(self, *, env, **options):
        return Session(binary="vela-compositor-surface-changes", pass_fds=(self.reader,),
                       env=dict(env, VELA_TEST_SURFACE_FD=str(self.reader)), **options)

    def change(self, value):
        os.write(self.writer, value)


class Session:
    """A headless compositor with its command socket.

    with Session(scale=1.25) as vela:
        window = vela.open_window()
        vela.keys("super+Left")
        vela.wait_for(lambda s: s.window(window)["snap"] == [0, 0, 6, 12])
    """

    def __init__(self, scale=1.0, size="1920x1080@60", supervise=False, lock_hold_ms=None, env=None, startup=None,
                 nofile=None, expected_exit=0, pass_fds=(), binary="vela-compositor"):
        self.scale = scale
        self.binary = binary  # in build/compositor: a test build of the compositor
        self.size = size
        self.supervise = supervise
        self.lock_hold_ms = lock_hold_ms
        self.extra_env = env or {}
        self.startup = startup # the startup command (-s), like the shell
        self.nofile = nofile
        self.expected_exit = expected_exit
        self.pass_fds = tuple(pass_fds)  # descriptors the compositor inherits (test shims)
        self.process = None
        self.clients = []
        self.display = None
        self.directory = None
        self.shell = None
        self.log = None
        self.log_path = None

    # ---------------------------------------------------------- startup --

    def __enter__(self):
        self.start()
        return self

    def __exit__(self, kind, value, traceback):
        self.stop(keep_log=kind is not None)
        return False

    def start(self):
        """Start a session and clean up partial startup on failure."""
        began = time.perf_counter()
        try:
            try:
                self._start()
            except BaseException:
                self.stop(keep_log=True)
                raise
        finally:
            _profile("session-start", time.perf_counter() - began)

    def _start(self):
        """Start the compositor with private persistent paths and a session log."""
        self.directory = tempfile.mkdtemp(prefix="vela-functional-")
        os.mkdir(os.path.join(self.directory, "home"))
        env = environment_without_display()
        env.update({
            "VELA_TEST_MARK": "menu",
            # Never let a software ICD stand in for the GPU in hardware suites.
            "VELA_REQUIRE_GPU": "1",
            "WLR_BACKENDS": "headless",
            "WLR_LIBINPUT_NO_DEVICES": "1",
            "VELA_DEBUG_INPUT": "1",
            # test-output, test-power, test-shell on the command socket.
            "VELA_TEST_COMMANDS": "1",
            # Where install_prompt() puts stand-in system prompts: trusted
            # like /usr, only with VELA_TEST_COMMANDS on the headless backend.
            "VELA_TEST_PROMPT_DIR": os.path.join(self.directory, "prompts"),
            "VELA_OUTPUT_SIZE": self.size,
            "VELA_SCALE": str(self.scale),
            "HOME": os.path.join(self.directory, "home"),
            "XDG_STATE_HOME": os.path.join(self.directory, "state"),
            "XDG_CONFIG_HOME": os.path.join(self.directory, "config"),
            "XDG_DATA_HOME": os.path.join(self.directory, "data"),
            "XDG_CACHE_HOME": os.path.join(self.directory, "cache"),
        })
        if self.lock_hold_ms is not None:
            env["VELA_LOCK"] = f"{tool('vela-testlock')} {self.lock_hold_ms}"
        env.update(self.extra_env)
        self.env = env
        command = [os.path.join(BUILD, "compositor", self.binary)]
        if self.supervise:
            command.append("--supervise")
        if self.startup:
            command += ["-s", self.startup]
        if self.nofile is not None:
            # prlimit applies only to this isolated test session, including
            # its compositor after a restart; no parent limits are changed.
            command = ["prlimit", f"--nofile={self.nofile}:{self.nofile}", "--", *command]
        self.log_path = os.path.join(self.directory, "vela.log")
        self.log = open(self.log_path, "w")
        self.process = subprocess.Popen(command, env=env, stdout=self.log, stderr=subprocess.STDOUT,
                                        pass_fds=self.pass_fds,
                                        start_new_session=True)
        self.display = self.wait_for_log(r"WAYLAND_DISPLAY=", lambda line: line.split("WAYLAND_DISPLAY=")[1].split()[0])
        # On hardware CI, prove which DRM render node Vela itself opened.
        if expected_vendor := os.environ.get("VELA_GPU_EXPECT_VENDOR"):
            nodes = verify_renderer_vendor(self.log_text(), expected_vendor)
            print(f"Vela renderer PCI {expected_vendor} confirmed: {', '.join(nodes)}", flush=True)
        runtime = self.env.get("XDG_RUNTIME_DIR", "/tmp")
        self.socket_path = os.path.join(runtime, f"vela-{self.display}.sock")
        self.wait_for(lambda _: os.path.exists(self.socket_path), what="the command socket", read_state=False)
        self.client_env = dict(env, WAYLAND_DISPLAY=self.display)
        # The first frame: the output exists.
        self.wait_for(lambda s: s["outputs"], what="an output")

    def stop(self, keep_log=False):
        """Stop managed processes and clean up even after partial startup."""
        validation_errors = []
        if self.shell:
            self.shell.close()
        for client in self.clients:
            if client.poll() is None:
                client.terminate()
        for client in self.clients:
            try:
                client.wait(2)
            except subprocess.TimeoutExpired:
                client.kill()
                client.wait()
        status = self.process.poll() if self.process else 0
        if status is None:
            try:
                os.killpg(self.process.pid, signal.SIGTERM)
            except ProcessLookupError:
                pass # It exited between poll() and the signal; wait still records its status.
            try:
                status = self.process.wait(5)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(self.process.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                self.process.wait()
                status = "a hang"
        if self.directory:
            if self.log:
                self.log.close()
            if self.process and self.env.get("VELA_VULKAN_VALIDATION") == "1":
                with open(self.log_path, errors="replace") as log:
                    text = log.read()
                if "Vulkan validation layers enabled" not in text:
                    validation_errors.append("Requested Vulkan validation layers were not enabled")
                validation_errors.extend(line for line in text.splitlines()
                                         if "[ERROR]" in line and "Vulkan:" in line)
            if (self.log_path and os.path.isfile(self.log_path)
                    and (keep_log or status != self.expected_exit)):
                print(f"\n--- Vela log ({self.log_path}) ---")
                with open(self.log_path, errors="replace") as log:
                    print("".join(log.readlines()[-40:]))
            shutil.rmtree(self.directory, ignore_errors=True)
        # Asked to stop, Vela closes cleanly: a crash on the way out would look
        # like a real one to the supervisor.
        if self.process and status != self.expected_exit:
            raise AssertionError(f"vela-compositor stopped with {status} (expected {self.expected_exit})")
        if validation_errors:
            raise AssertionError("Vulkan validation failed:\n" + "\n".join(validation_errors))

    def log_text(self):
        self.log.flush()
        with open(self.log_path, errors="replace") as log:
            return log.read()

    def wait_for_log(self, needle, extract=lambda line: line, timeout=15):
        deadline = time.monotonic() + timeout * TIME_SCALE
        while time.monotonic() < deadline:
            for line in self.log_text().splitlines():
                if needle in line:
                    return extract(line)
            if self.process.poll() is not None:
                raise AssertionError(f"the compositor exited (code {self.process.returncode}):\n{self.log_text()[-3000:]}")
            time.sleep(0.05)
        raise TimeoutError(f"the log is missing «{needle}»")

    # ------------------------------------------------------- commands --

    def command(self, line):
        with socket.socket(socket.AF_UNIX) as connection:
            connection.connect(self.socket_path)
            connection.sendall((line + "\n").encode())

    def query(self, line, timeout=None):
        with socket.socket(socket.AF_UNIX) as connection:
            if timeout is not None:
                connection.settimeout(timeout)
            connection.connect(self.socket_path)
            connection.sendall((line + "\n").encode())
            data = b""
            while not data.endswith(b"\n"):
                chunk = connection.recv(65536)
                if not chunk:
                    break
                data += chunk
        return json.loads(data)

    def touch(self, *words):
        """test-touch on the command socket (docs/touch.md §10): a touchscreen
        for the tests. Waits until the compositor has handled it."""
        line = "test-touch " + " ".join(map(str, words))
        reply = self.query(line)
        if not reply.get("ok"):
            raise AssertionError(f"{line!r}: {reply.get('error')}")

    def pen(self, *words):
        """test-pen on the command socket: a pen for the tests."""
        line = "test-pen " + " ".join(map(str, words))
        reply = self.query(line)
        if not reply.get("ok"):
            raise AssertionError(f"{line!r}: {reply.get('error')}")

    def state(self, timeout=None):
        return State(self.query("state", timeout=timeout))

    def wait_for(self, condition, timeout=5.0, what="the condition", read_state=True, interval=0.05,
                 reconnect=False):
        """Wait for condition(state). Reconnection is opt-in after an expected crash."""
        deadline = time.monotonic() + timeout * TIME_SCALE
        last = None
        connection_error = None
        while time.monotonic() < deadline:
            if reconnect and self.process.poll() is not None:
                raise AssertionError(f"the supervisor exited (code {self.process.returncode}):\n"
                                     f"{self.log_text()[-3000:]}")
            try:
                if not read_state:
                    last = None
                elif reconnect:
                    last = self.state(timeout=max(0.001, deadline - time.monotonic()))
                else:
                    last = self.state()
            except (FileNotFoundError, ConnectionRefusedError, ConnectionResetError, BrokenPipeError,
                    builtins.TimeoutError) as error:
                if not reconnect:
                    raise
                connection_error = repr(error)
                time.sleep(interval)
                continue
            try:
                if condition(last):
                    return last
            except (KeyError, IndexError, TypeError):
                pass
            time.sleep(interval)
        # Leave out WAYLAND_DEBUG's protocol trace: it buries Vela's own lines.
        # Errors come first, wherever they are: the tail can be all animation.
        lines = [line for line in self.log_text().splitlines(keepends=True) if not _WAYLAND_TRACE.match(line)]
        errors = "".join(line for line in lines if "[ERROR]" in line)
        raise TimeoutError(f"after {timeout * TIME_SCALE:g} s this still isn't true: {what}\nlast state: {last}\n"
                           f"last connection error: {connection_error}\n"
                           f"--- Vela's errors ---\n{errors[-2500:]}"
                           f"--- end of the Vela log ---\n{''.join(lines)[-2500:]}")

    def config_path(self, name="vela.conf"):
        return os.path.join(self.env["XDG_CONFIG_HOME"], "vela", name)

    def fake_shell(self):
        """From here on Vela's messages to the shell reach a FakeShell."""
        self.shell = FakeShell(self.display, self.env.get("XDG_RUNTIME_DIR"))
        return self.shell

    # ------------------------------------------------ keyboard and mouse --

    def input(self, *actions):
        began = time.perf_counter()
        try:
            subprocess.run([tool("vela-input"), *map(str, actions)], env=self.client_env, check=True,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        finally:
            _profile("input-gestures", time.perf_counter() - began)

    @contextmanager
    def input_session(self):
        """One vela-input (and so one virtual keyboard) for a whole scene.

        This keeps the same devices, keymap and held keys across actions."""
        session = subprocess.Popen([tool("vela-input"), "-"], env=self.client_env,
                                   stdin=subprocess.PIPE, stdout=subprocess.PIPE, text=True)
        pending = bytearray()

        def send(*actions):
            """Execute a command, allowing its requested sleeps plus I/O overhead."""
            session.stdin.write("\t".join(map(str, actions)) + "\n")
            session.stdin.flush()
            sleep_ms = sum(int(actions[i + 1]) for i, action in enumerate(actions[:-1])
                           if action == "sleep")
            deadline = time.monotonic() + 5 * TIME_SCALE + sleep_ms / 1000
            # select + os.read also bounds partial replies: TextIO.readline()
            # can block forever after a process writes a non-newline prefix.
            while b"\n" not in pending:
                remaining = deadline - time.monotonic()
                if remaining <= 0 or not select.select([session.stdout], [], [], remaining)[0]:
                    raise TimeoutError(f"vela-input timed out replying to {actions!r}; pid={session.pid}, exit={session.poll()}")
                chunk = os.read(session.stdout.fileno(), 4096)
                if not chunk:
                    raise AssertionError(f"vela-input exited before replying to {actions!r}; exit={session.poll()}")
                pending.extend(chunk)
                if len(pending) > 4096:
                    raise AssertionError("vela-input reply exceeded 4096 bytes")
            line, _, rest = pending.partition(b"\n")
            pending[:] = rest
            if line.decode("utf-8", errors="replace").strip() != "OK":
                raise AssertionError(f"vela-input refused {actions!r}")
        try:
            send("sleep", 0)  # the device and its keymap exist before a panel takes focus
            yield send
        finally:
            try:
                session.stdin.close()
            except BrokenPipeError:
                pass  # The process may have already died after a timeout.
            try:
                session.wait(timeout=5)
            except subprocess.TimeoutExpired:
                session.kill()
                session.wait()
            session.stdout.close()

    def randr(self, *args):
        """Configures outputs as Settings > Display does (wlr-output-management)."""
        return subprocess.run([tool("vela-randr"), *map(str, args)], env=self.client_env, check=True,
                              capture_output=True, text=True).stdout

    def keys(self, *combos):
        actions = []
        for combo in combos:
            actions += ["key", combo, "sleep", "60"]
        self.input(*actions)

    # -------------------------------------------------------- windows --

    def install_prompt(self, name="pinentry-test"):
        """A copy of vela-pattern named like a system prompt program, in the
        directory the test compositor trusts as installed (VELA_TEST_PROMPT_DIR)."""
        directory = os.path.join(self.directory, "prompts")
        os.makedirs(directory, exist_ok=True)
        path = os.path.join(directory, name)
        shutil.copy2(tool("vela-pattern"), path)
        return path

    def open_window(self, width=400, height=300, command=None, timeout=5.0, app_id=None, decorated=False,
                    env=None, glass=False, title=None):
        """Opens a window (vela-pattern, or `command`); returns its identifier.

        decorated: with Vela's title bar (xdg-decoration).
        title: vela-pattern's title instead of "vela-pattern".
        glass: a 50% black window with the blur behind it (vela-pattern --glass).
        env: optional environment for protocol-specific clients (e.g. Xwayland DISPLAY)."""
        before = {w["id"] for w in self.state().windows}
        pattern = ([tool("vela-pattern")] + (["--app-id", app_id] if app_id else [])
                   + (["--title", title] if title else [])
                   + (["--decorated"] if decorated else []) + (["--glass"] if glass else [])
                   + [str(width), str(height)])
        # Preserve per-client output: GPU test tools can fail before their
        # first Wayland surface is mapped, and DEVNULL hides the actual cause.
        client_log_path = self.next_client_log()
        with open(client_log_path, "w") as client_log:
            client = subprocess.Popen(command or pattern, env=self.client_env if env is None else env,
                                      stdout=client_log, stderr=subprocess.STDOUT)
        self.clients.append(client)

        def client_output():
            with open(client_log_path, errors="replace") as output:
                return output.read()[-6000:] or "(no client output)"

        def new_window(state):
            new_ids = {w["id"] for w in state.windows} - before
            if new_ids:
                return new_ids
            status = client.poll()
            if status is not None:
                raise AssertionError(
                    f"client {command or pattern!r} exited with status {status} before mapping a window\n"
                    f"--- client output ---\n{client_output()}")
            return False

        try:
            state = self.wait_for(new_window, timeout=timeout, what="a new window")
        except TimeoutError as error:
            raise TimeoutError(
                f"{error}\nclient {command or pattern!r} (pid={client.pid}, exit={client.poll()})"
                f"\n--- client output ---\n{client_output()}") from error
        identifier = next(iter({w["id"] for w in state.windows} - before))
        self.wait_still(identifier) # the opening animation is over (it rises a few pixels)
        return identifier

    def next_client_log(self):
        """The log (stdout and stderr) of the next client open_window() starts."""
        return os.path.join(self.directory, f"client-{len(self.clients) + 1}.log")

    def wait_for_client_log(self, path, condition, what):
        """Until `condition(text)` holds for the client log at `path`."""
        def done(_):
            try:
                with open(path, encoding="utf-8", errors="replace") as log:
                    return condition(log.read())
            except FileNotFoundError:
                return False
        self.wait_for(done, read_state=False, what=what)

    def open_focused(self, width=400, height=300, **options):
        """Opens a window as open_window() does and waits until it has the
        focus; returns its identifier."""
        window = self.open_window(width, height, **options)
        self.wait_for(lambda s: s["focused"] == window, what="the new window focused")
        return window

    def keyboard_interaction(self, mode, window="active"):
        """Starts keyboard Move or Size ("move" or "resize") from the window
        menu's command and waits until it's on. The command's socket is not
        the keyboard's: arrow keys sent before it lands reach the window."""
        self.command(f"window {window} {mode}")
        self.wait_for(lambda s: s["keyboardInteraction"] == mode, what=f"keyboard {mode} started")

    def close_window(self, window):
        """Closes the window from the window menu's command and waits until
        it's gone."""
        self.command(f"window {window} close")
        self.wait_for(lambda s: not s.has(window), what="closed")

    def wait_still(self, identifier, timeout=3.0):
        """Waits until the window's geometry stays still for a while."""
        def geometry():
            window = self.state().window(identifier)
            return (window["x"], window["y"], window["w"], window["h"])
        deadline = time.monotonic() + timeout * TIME_SCALE
        last = geometry()
        still_since = time.monotonic()
        while time.monotonic() < deadline:
            time.sleep(0.05)
            current = geometry()
            if current != last:
                last = current
                still_since = time.monotonic()
            elif time.monotonic() - still_since >= 0.3:
                return current
        raise TimeoutError(f"window {identifier} doesn't settle")

    def screenshot(self, path, output=0, region=None, cursor=False):
        """Capture upright output pixels; an optional region is (x, y, width, height)."""
        began = time.perf_counter()
        try:
            env = dict(self.client_env, VELA_SCREEN_DUMP_OUTPUT=str(output),
                       VELA_SCREEN_DUMP_CURSOR="1" if cursor else "0")
            args = [tool("vela-screen-dump"), path]
            if region is not None:
                args.extend(str(value) for value in region)
            subprocess.run(args, env=env, check=True)
        finally:
            _profile("screen-dump", time.perf_counter() - began)

    def pixels(self, output=0):
        """The chosen output now, as an Image (vela-screen-dump)."""
        path = os.path.join(self.directory, "shot.png")
        self.screenshot(path, output=output)
        return Image.read(path)


def pattern_clicked(surface="window"):
    """A condition for wait_for_client_log(): vela-pattern's log
    (--log-pointer) has a press and a release of the left button on `surface`
    ("window" or "popup")."""
    def clicked(text):
        lines = text.splitlines()
        return all(f"vela-pattern: pointer-button 272 {state} {surface}" in lines for state in (1, 0))
    return clicked


class FakeShell:
    """The fake Qt shell: listens on its socket and collects the lines
    Vela sends it ("toggle-start", "accessibility {...}", ...)."""

    def __init__(self, display, runtime=None):
        # The session's runtime directory, where Vela looks for the shell.
        runtime = runtime or os.environ.get("XDG_RUNTIME_DIR", "/tmp")
        self.path = os.path.join(runtime, f"vela-shell-{display}.sock")
        if os.path.exists(self.path):
            os.unlink(self.path)
        self.server = socket.socket(socket.AF_UNIX)
        self.server.bind(self.path)
        self.server.listen(16)
        self.lines = []
        self.lock = threading.Lock()
        self.thread = threading.Thread(target=self._accept, daemon=True)
        self.thread.start()

    def _accept(self):
        while True:
            try:
                connection, _ = self.server.accept()
            except OSError:
                return
            data = b""
            with connection:
                while chunk := connection.recv(65536):
                    data += chunk
            with self.lock:
                for line in data.decode(errors="replace").splitlines():
                    if line.startswith("active-output ") and "\t" in line:
                        output, command = line.split("\t", 1)
                        self.lines.extend((output.rstrip(), command))
                    else:
                        self.lines.append(line)

    def received(self, prefix=""):
        with self.lock:
            return [line for line in self.lines if line.startswith(prefix)]

    def wait_for(self, prefix, timeout=5.0, containing=""):
        """The last line starting with `prefix` (and `containing` that), as
        soon as it arrives."""
        deadline = time.monotonic() + timeout * TIME_SCALE
        while time.monotonic() < deadline:
            lines = [line for line in self.received(prefix) if containing in line]
            if lines:
                return lines[-1]
            time.sleep(0.05)
        raise TimeoutError(f"the shell never received «{prefix}…{containing}»; it got: {self.received()[-10:]}")

    def barrier(self):
        """Wait until the socket reader processed every earlier connection.

        Use after an input/compositor checkpoint before asserting that a
        forbidden shell message was NOT sent; a fixed sleep cannot prove that.
        """
        marker = f"__test_barrier__:{time.monotonic_ns()}"
        with socket.socket(socket.AF_UNIX) as connection:
            connection.connect(self.path)
            connection.sendall((marker + "\n").encode())
        self.wait_for(marker)
        return marker

    def clear(self):
        with self.lock:
            self.lines = []

    def close(self):
        try:
            self.server.shutdown(socket.SHUT_RDWR) # wakes accept()
        except OSError:
            pass
        self.server.close()
        if os.path.exists(self.path):
            os.unlink(self.path)


class Image:
    """An 8-bit RGB PNG from screen-dump or Qt (standard library only)."""

    def __init__(self, width, height, rows):
        self.width = width
        self.height = height
        self.rows = rows

    @staticmethod
    def read(path):
        began = time.perf_counter()
        try:
            return Image._read_impl(path)
        finally:
            _profile("png-decode", time.perf_counter() - began)

    @staticmethod
    def _read_impl(path):
        with open(path, "rb") as file:
            data = file.read()
        assert data[:8] == b"\x89PNG\r\n\x1a\n", "not a PNG"
        position = 8
        width = height = 0
        packed = b""
        while position < len(data):
            length, kind = struct.unpack(">I4s", data[position:position + 8])
            chunk = data[position + 8:position + 8 + length]
            if kind == b"IHDR":
                width, height = struct.unpack(">II", chunk[:8])
                assert chunk[8:] == b"\x08\x02\x00\x00\x00", "expected non-interlaced 8-bit RGB"
            elif kind == b"IDAT":
                packed += chunk
            position += 12 + length
        raw = zlib.decompress(packed)
        stride = 1 + width * 3
        assert len(raw) == height * stride, "invalid PNG scanline size"
        rows = []
        for y in range(height):
            filter_type = raw[y * stride]
            row = bytearray(raw[y * stride + 1:(y + 1) * stride])
            assert filter_type <= 4, "invalid PNG filter"
            if filter_type:
                previous = rows[-1] if rows else bytes(width * 3)
                for x in range(len(row)):
                    left = row[x - 3] if x >= 3 else 0
                    above = previous[x]
                    upper_left = previous[x - 3] if x >= 3 else 0
                    if filter_type == 1:
                        prediction = left
                    elif filter_type == 2:
                        prediction = above
                    elif filter_type == 3:
                        prediction = (left + above) // 2
                    else:
                        p = left + above - upper_left
                        distances = (abs(p - left), abs(p - above), abs(p - upper_left))
                        prediction = (left, above, upper_left)[distances.index(min(distances))]
                    row[x] = (row[x] + prediction) & 255
            rows.append(bytes(row))
        return Image(width, height, rows)

    def at(self, x, y):
        row = self.rows[y]
        return tuple(row[x * 3:x * 3 + 3])

    def changed_bounds(self, other, height=None):
        """Half-open bounds of changed RGB pixels, or None; optionally omit bottom rows."""
        assert (self.width, self.height) == (other.width, other.height), "image dimensions differ"
        left, top, right, bottom = self.width, self.height, 0, 0
        for y in range(self.height if height is None else height):
            actual, old = self.rows[y], other.rows[y]
            if actual == old:
                continue
            first = next(i for i, (a, b) in enumerate(zip(actual, old)) if a != b) // 3
            last = self.width - next(i for i, (a, b) in enumerate(zip(reversed(actual), reversed(old)))
                                     if a != b) // 3
            left, top = min(left, first), min(top, y)
            right, bottom = max(right, last), y + 1
        return (left, top, right, bottom) if right else None

    def colors(self, x0, y0, x1, y1):
        """I colori diversi nel rettangolo [x0, x1) x [y0, y1)."""
        return {self.at(x, y) for y in range(y0, y1) for x in range(x0, x1)}


class State(dict):
    """The result of "state", with a few conveniences."""

    @property
    def windows(self):
        return self["windows"]

    def window(self, identifier):
        for window in self["windows"]:
            if window["id"] == identifier:
                return window
        raise KeyError(identifier)

    def has(self, identifier):
        return any(window["id"] == identifier for window in self["windows"])

    @property
    def output(self):
        return self["outputs"][0]


def gpu_available():
    """Hardware suites need a real GPU. This checks only for a render node."""
    return any(name.startswith("renderD") for name in os.listdir("/dev/dri")) if os.path.isdir("/dev/dri") else False
