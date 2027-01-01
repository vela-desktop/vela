# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Sustained rendering and post-hang evidence, with a real GPU and 1024 FDs.

The NVIDIA report exhausted descriptors after seconds of rendering. Exercise
both synchronization paths beyond that limit and check actual /proc growth.
"""

import os
import json
import math
import re
import resource
import signal
import socket
import struct
import tempfile
import time
import unittest

from harness import BUILD, TIME_SCALE, Session, tool


class WaylandResources(unittest.TestCase):
    def test_temporary_registry_released_before_disconnect(self):
        # libwayland-client consumes delete_id internally. Read the core
        # protocol directly to check the acknowledgement for this exact ID.
        display, registry, fixes = 1, 2, 4
        with Session() as vela, socket.socket(socket.AF_UNIX) as client, client.makefile("rb") as events:
            client.settimeout(5 * TIME_SCALE)
            client.connect(os.path.join(vela.client_env["XDG_RUNTIME_DIR"], vela.display))

            def request(sender, opcode, payload):
                client.sendall(struct.pack("=II", sender, (8 + len(payload)) << 16 | opcode) + payload)

            def roundtrip(callback):
                request(display, 0, struct.pack("=I", callback))  # wl_display.sync
                while True:
                    header = events.read(8)
                    self.assertEqual(len(header), 8, "Wayland connection closed")
                    sender, word = struct.unpack("=II", header)
                    size, opcode = word >> 16, word & 0xffff
                    payload = events.read(size - 8)
                    self.assertEqual(len(payload), size - 8)
                    if sender == callback and opcode == 0:  # wl_callback.done
                        return
                    yield sender, opcode, payload

            def release_registry(callback):
                request(fixes, 1, struct.pack("=I", registry))  # wl_fixes.destroy_registry
                deleted = [struct.unpack("=I", payload)[0] for sender, opcode, payload in roundtrip(callback)
                           if sender == display and opcode == 1]  # wl_display.delete_id
                self.assertIn(registry, deleted, "missing wl_display.delete_id for the registry")

            request(display, 1, struct.pack("=I", registry))  # wl_display.get_registry
            binding = None
            for sender, opcode, payload in roundtrip(3):
                if sender == registry and opcode == 0:  # wl_registry.global
                    _, length = struct.unpack_from("=II", payload)
                    if payload[8:8 + length] == b"wl_fixes\0":
                        # Reuse the advertised name and interface, then bind v1.
                        binding = payload[:-4] + struct.pack("=II", 1, fixes)
            self.assertIsNotNone(binding, "wl_fixes was not advertised")
            request(registry, 0, binding)  # wl_registry.bind
            release_registry(5)

            # The ID is reusable and the wl_fixes binding still works.
            request(display, 1, struct.pack("=I", registry))
            release_registry(6)


def descriptor_counts(pid):
    links = []
    for fd in os.scandir(f"/proc/{pid}/fd"):
        try:
            links.append(os.readlink(fd.path))
        except FileNotFoundError:
            pass
    return len(links), sum("sync_file" in link for link in links)


def limit_with_room_for(pid, count):
    """The RLIMIT_NOFILE that leaves the process room for count more
    descriptors: one above its count-th lowest free number, since a new
    descriptor takes the lowest free one and a gap may sit below the last."""
    used = {int(name) for name in os.listdir(f"/proc/{pid}/fd")}
    number = -1
    for _ in range(count):
        number += 1
        while number in used:
            number += 1
    return number + 1


class DescriptorExhaustion(unittest.TestCase):
    """Authentication and event sources fail locally (allocation policy 2b).

    Real RLIMIT_NOFILE pressure covers authentication and output timers; a
    library shim isolates watch registration after authentication succeeds.
    """

    def test_command_authentication_fails_closed_without_descriptors(self):
        with Session() as vela:
            pid = vela.process.pid
            vela.state()
            soft, hard = resource.prlimit(pid, resource.RLIMIT_NOFILE)
            try:
                # accept() consumes the last descriptor. Authentication then
                # cannot get the peer's pidfd, so it must refuse the peer.
                resource.prlimit(pid, resource.RLIMIT_NOFILE, (limit_with_room_for(pid, 1), hard))
                with socket.socket(socket.AF_UNIX) as connection:
                    connection.settimeout(5)
                    connection.connect(vela.socket_path)
                    self.assertEqual(connection.recv(1), b"")
                vela.wait_for_log("Command socket: refused a unverifiable peer")
            finally:
                resource.prlimit(pid, resource.RLIMIT_NOFILE, (soft, hard))
            vela.state()  # The refused connection did not break the socket.

    def test_command_watch_failure_is_local(self):
        # Authentication needs more transient FDs than the watch does. A
        # process-wide limit therefore cannot isolate watch registration.
        # Fail that library call only after the real peer check has passed.
        shim = os.path.join(BUILD, "compositor", "libvela-libc-fail-preload.so")
        self.assertTrue(os.path.exists(shim), "build the vela-libc-fail-preload target")
        with tempfile.TemporaryDirectory(prefix="vela-command-watch-") as directory:
            directory_fd = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)
            try:
                with Session(env={"LD_PRELOAD": shim, "VELA_TEST_FAIL_DIR": str(directory_fd)},
                             pass_fds=(directory_fd,)) as vela:
                    trigger = os.path.join(directory, "command-watch")
                    with open(trigger, "w") as file:
                        file.write(vela.socket_path + "\n")
                    with socket.socket(socket.AF_UNIX) as connection:
                        connection.settimeout(5)
                        connection.connect(vela.socket_path)
                        self.assertEqual(connection.recv(1), b"")
                    vela.wait_for_log("Can't watch a command connection")
                    os.unlink(trigger)
                    vela.state()  # A later connection can register normally.
            finally:
                os.close(directory_fd)

    def test_output_timers_fail_locally(self):
        with Session() as vela:
            pid = vela.process.pid
            soft, hard = resource.prlimit(pid, resource.RLIMIT_NOFILE)
            try:
                with socket.socket(socket.AF_UNIX) as connection:
                    connection.settimeout(5)
                    connection.connect(vela.socket_path)
                    # Establish authentication and the event watch while
                    # descriptors are available. A state reply proves both.
                    connection.sendall(b"state\n")
                    response = b""
                    while not response.endswith(b"\n"):
                        chunk = connection.recv(65536)
                        self.assertTrue(chunk, "command socket closed before authentication completed")
                        response += chunk
                    self.assertTrue(json.loads(response)["outputs"])
                    # Existing socket I/O needs no new FD. Only the output's
                    # buffer/timer creation now encounters real EMFILE.
                    resource.prlimit(pid, resource.RLIMIT_NOFILE, (0, hard))
                    connection.sendall(b"test-output add 640x480\n")
                    vela.wait_for_log("HEADLESS-2: no virtual vblank, frames follow the backend")
                    vela.wait_for_log("test-output: connected HEADLESS-2")
            finally:
                resource.prlimit(pid, resource.RLIMIT_NOFILE, (soft, hard))
            # Its buffers could not be made under the same limit either, so it
            # starts off. Switched on now, it draws without its timers: each
            # redraw (SIGUSR1 redraws everything) presents a frame, following
            # the backend's frame events, and the compositor keeps answering.
            def frames(state):
                return next(o for o in state["outputs"] if o["name"] == "HEADLESS-2")["frames"]
            vela.randr("--output", "HEADLESS-2", "--on")
            before = frames(vela.wait_for(
                lambda s: any(o["name"] == "HEADLESS-2" and o["enabled"] for o in s["outputs"]),
                what="the output without its timers on"))
            os.kill(pid, signal.SIGUSR1)
            vela.wait_for(lambda s: frames(s) > before,
                          what="frames on the output without its timers")


def voluntary_context_switches(pid):
    with open(f"/proc/{pid}/status") as status:
        for line in status:
            if line.startswith("voluntary_ctxt_switches:"):
                return int(line.split()[1])
    raise AssertionError(f"voluntary_ctxt_switches missing for {pid}")


def process_age(pid):
    """Seconds since `pid` started, at the kernel's clock-tick resolution."""
    with open(f"/proc/{pid}/stat") as stat:
        start_ticks = int(stat.read().rpartition(")")[2].split()[19])
    with open("/proc/uptime") as uptime:
        return float(uptime.read().split()[0]) - start_ticks / os.sysconf("SC_CLK_TCK")


def resource_samples_for_pid(log_text, pid):
    pattern = re.compile(rf"vela-supervise: resources pid={pid} elapsed_s=(\d+)\b")
    return [int(match[1]) for match in pattern.finditer(log_text)]


# The supervisor samples every 2 s from the compositor's start during its 15 s
# warm-up (supervisor_monitor.h): sample n falls at n * 2 s of the compositor's
# age, and a logged record says when as elapsed_s, floored. Its last warm-up
# sample, at 14 s, keeps the fast cadence, so the next one still falls at 16 s.
SAMPLE_INTERVAL_S = 2
LAST_WARMUP_SAMPLE_S = 14


def wait_for_quiet_samples(vela, pid, quiet):
    """Wait until the newest logged resource sample is followed by `quiet`
    regular samples the supervisor kept unlogged in its ring (no drift, no
    stall), and return the logged samples. It returns half a second after a
    regular sample, so the next one is 1.5 s away."""
    while True:
        logged = resource_samples_for_pid(vela.log_text(), pid)
        assert logged, f"no resource sample logged for {pid}"
        age = process_age(pid)
        # The first instant half a second after a regular sample that is both
        # still ahead and past the `quiet` samples after the newest record.
        earliest = max(age, logged[-1] + quiet * SAMPLE_INTERVAL_S + 0.5)
        target = math.ceil((earliest - 0.5) / SAMPLE_INTERVAL_S) * SAMPLE_INTERVAL_S + 0.5
        if target > LAST_WARMUP_SAMPLE_S + 0.5:
            raise AssertionError(f"resource samples kept changing during the warm-up: {logged}")
        time.sleep(target - age)
        if resource_samples_for_pid(vela.log_text(), pid) == logged:
            return logged


class RetainedResources(unittest.TestCase):
    def test_supervisor_keeps_sampling_a_frozen_compositor(self):
        with Session(supervise=True) as vela:
            line = vela.wait_for_log("vela-supervise: resources ")
            pid = int(re.search(r"pid=(\d+)", line)[1])
            os.kill(pid, signal.SIGSTOP)
            try:
                before = vela.log_text().count("vela-supervise: resources ")
                vela.wait_for(lambda _: vela.log_text().count("vela-supervise: resources ") > before,
                              timeout=5, read_state=False, what="resources while compositor is stopped")
            finally:
                os.kill(pid, signal.SIGCONT)
            vela.state()  # the compositor responds after resuming

    def test_supervisor_is_event_driven_and_flushes_ring_on_crash(self):
        with Session(supervise=True) as vela:
            line = vela.wait_for_log("vela-supervise: resources ")
            pid = int(re.search(r"pid=(\d+)", line)[1])
            supervisor_pid = vela.process.pid
            # A steady baseline: two regular samples in a row without drift
            # since the newest record, so startup has settled and the ring
            # holds a quiet trail for the crash below.
            vela.state()
            before_samples = wait_for_quiet_samples(vela, pid, quiet=2)
            switches_before = voluntary_context_switches(supervisor_pid)

            # Wait over two 2 s sampling windows while idle: the supervisor must
            # neither spin at 10 Hz nor spam vela.log with unchanged samples.
            time.sleep(4.5)
            switches_after = voluntary_context_switches(supervisor_pid)
            steady_samples = resource_samples_for_pid(vela.log_text(), pid)
            self.assertEqual(steady_samples, before_samples,
                             f"steady idle session unexpectedly logged extra resource samples: {steady_samples}")
            self.assertLess(switches_after - switches_before, 12,
                            f"supervisor woke up too often while idle ({switches_after - switches_before} switches)")

            # Crashing must flush the buffered quiet samples chronologically
            # before the crash line, then recover.
            os.kill(pid, signal.SIGSEGV)
            vela.wait_for_log("vela-supervise: restarting it")
            before_crash, sep, _ = vela.log_text().partition("vela-supervise: the compositor crashed")
            self.assertTrue(sep, "expected crash line in supervisor log")
            flushed_samples = resource_samples_for_pid(before_crash, pid)
            self.assertGreater(len(flushed_samples), len(before_samples),
                               f"expected buffered samples to flush on crash: {flushed_samples}")
            self.assertEqual(flushed_samples, sorted(flushed_samples),
                             f"flushed samples must stay chronological: {flushed_samples}")
            vela.wait_for(lambda s: s["outputs"], what="restarted compositor responds", reconnect=True)

    def test_supervisor_logs_a_compositor_that_does_not_exit_when_the_session_ends(self):
        # A hung compositor never answers the end of the session, and systemd's
        # SIGKILL would take the ring's unlogged samples with it. SIGSTOP stands
        # in for the hang. The supervisor forwards SIGHUP as SIGTERM so the
        # compositor can run the same logout cleanup in all three cases.
        for ending in (signal.SIGTERM, signal.SIGINT, signal.SIGHUP):
            with self.subTest(signal=ending.name), Session(supervise=True) as vela:
                line = vela.wait_for_log("vela-supervise: resources ")
                pid = int(re.search(r"pid=(\d+)", line)[1])
                vela.state()
                # At least one quiet warm-up sample after the newest record
                # stays in the ring, unlogged. Ask to stop half a second after a
                # regular sample: the 1 s grace then ends 0.5 s before the next
                # one, so a state=T record right after the notice can only be
                # the fresh sample taken for it.
                before = wait_for_quiet_samples(vela, pid, quiet=1)
                os.kill(pid, signal.SIGSTOP)
                try:
                    os.kill(vela.process.pid, ending)
                    marker = "vela-supervise: the compositor has not exited"
                    vela.wait_for_log(marker, timeout=5)
                    vela.wait_for(lambda _: "state=T" in vela.log_text().partition(marker)[2], timeout=0.3,
                                  read_state=False, what="a fresh sample right after the notice")
                finally:
                    os.kill(pid, signal.SIGCONT)
                self.assertEqual(vela.process.wait(10 * TIME_SCALE), 0)
                after = resource_samples_for_pid(vela.log_text(), pid)
                # The unlogged trail (at least one warm-up sample) plus the fresh one.
                self.assertGreaterEqual(len(after), len(before) + 2,
                                        f"expected the ring and a final sample: {before} -> {after}")
                self.assertEqual(after, sorted(after), f"samples must stay chronological: {after}")

    def exercise_rendering(self, mode):
        with Session(supervise=True, nofile=1024, size="800x600@120",
                     env={"VELA_SYNC_FILE": mode}) as vela:
            line = vela.wait_for_log("vela-supervise: resources ")
            pid = int(re.search(r"pid=(\d+)", line)[1])
            vela.open_window(command=[tool("vela-slowgpu"), "1", "--implicit"], timeout=15)
            if mode == "0":
                self.assertIn("CPU synchronization", vela.log_text())
                self.assertNotIn("Explicit sync with apps (linux-drm-syncobj-v1) enabled", vela.log_text())
            start = vela.state().output["frames"]
            vela.wait_for(lambda s: s.output["frames"] >= start + 120, timeout=10, what="renderer warm-up")
            baseline = descriptor_counts(pid)
            start = vela.state().output["frames"]
            deadline = time.monotonic() + 35
            samples = []
            while time.monotonic() < deadline:
                state = vela.state()
                samples.append(descriptor_counts(pid))
                self.assertLessEqual(samples[-1][0], baseline[0] + 64,
                                     f"FD growth while rendering: baseline={baseline}, samples={samples}")
                if state.output["frames"] >= start + 1200:
                    break
                time.sleep(0.25)
            else:
                self.fail("compositor did not render 1200 additional frames in 35 seconds")
            self.assertLessEqual(samples[-1][1], baseline[1] + 16, f"sync_file growth: {samples}")
            self.assertNotIn("Too many open files", vela.log_text())

    def test_gpu_sync_has_bounded_descriptors_over_1200_frames(self):
        self.exercise_rendering("1")

    def test_cpu_sync_has_bounded_descriptors_over_1200_frames(self):
        self.exercise_rendering("0")


if __name__ == "__main__":
    unittest.main()
