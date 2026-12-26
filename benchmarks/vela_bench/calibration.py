# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Fixed input/capture instrument checks; no desktop ranking."""

import base64
from concurrent.futures import ThreadPoolExecutor
import hashlib
import json
import os
from pathlib import Path
import select
import resource
import re
import struct
import subprocess
import threading
import time

from . import BenchError
from .archive import atomic_json, decode_json
from .conditions import connector
from .diagnostics import distribution, parse_probe, stop_instrument, user_command
from .pixels import CAPTURE_LIMIT, require_capture_space, save_capture
from .targets import DESKTOPS, EXT_IMAGE_COPY, KWIN_SCREENSHOT, measured

INPUTS = 20
MEASUREMENT_INPUT_TIMEOUT = 40
UINPUT_READY_TIMEOUT = 5
UINPUT_DISCOVERY_SECONDS = 1
INPUT_PROBE_GRACE = 2
INPUT_EXIT_GRACE = 3
CAPTURES = 12
MAX_CAPTURE_STDOUT_BYTES = 192 * 1024 * 1024


def require_uinput():
    if not Path('/dev/uinput').is_char_device():
        raise BenchError('Missing kernel uinput device; enable uinput before input benchmarks')


class Lines:
    def __init__(self, process, *, max_record_bytes=65536):
        self.process, self.pending, self.records = process, bytearray(), []
        self.max_record_bytes = max_record_bytes

    def next(self, deadline):
        # A capture can span many reads. Search only the new bytes, and
        # charge bytes following a newline to the next record.
        offset = 0
        while (newline := self.pending.find(b"\n", offset)) < 0:
            if len(self.pending) > self.max_record_bytes:
                raise BenchError("Oversized instrument record")
            if time.monotonic() >= deadline:
                raise BenchError("Instrument output deadline")
            ready, _, _ = select.select([self.process.stdout], [], [], min(.1, max(0, deadline - time.monotonic())))
            if not ready:
                continue
            data = os.read(self.process.stdout.fileno(), 65536)
            if not data:
                raise BenchError("Instrument stream ended before its expected record")
            offset = len(self.pending)
            self.pending.extend(data)
        if newline > self.max_record_bytes:
            raise BenchError("Oversized instrument record")
        raw = self.pending[:newline]
        del self.pending[:newline + 1]
        row = decode_json(raw)
        if not isinstance(row, dict):
            raise BenchError("Invalid instrument record")
        self.records.append(row)
        return row


def parse_input(rows, injections, *, count=INPUTS, delay=0):
    if (not isinstance(rows, list) or not isinstance(injections, list)
            or any(not isinstance(row, dict) for row in rows)
            or any(not isinstance(row, dict) for row in injections)):
        raise BenchError("Invalid input or injection evidence structure")
    ready = [row for row in rows if row.get("event") == "input-ready"]
    inputs = [row for row in rows if row.get("event") == "input"]
    if len(ready) != 1 or len(inputs) != count or len(injections) != count:
        raise BenchError("Lost or unexpected input actions")
    if type(ready[0].get("monotonic_ns")) is not int or ready[0]["monotonic_ns"] < 0:
        raise BenchError("Invalid input readiness clock")
    raw = "".join(json.dumps(row) + "\n" for row in rows if row.get("event") not in ("input-ready", "input"))
    metrics = parse_probe(raw, frames=count + 1, delay=delay, method="wayland-input-presentation-v1",
                          scope="software-input-to-reported-presentation")
    if metrics["clock"]["presentation_clock_id"] != metrics["clock"]["monotonic_clock_id"] or metrics["clock"]["monotonic_clock_id"] != 1:
        raise BenchError("Input and presentation do not establish a shared CLOCK_MONOTONIC domain")
    committed = [row for row in rows if row.get("event") == "commit"]
    if any(type(row.get("input_id")) is not int for row in committed):
        raise BenchError("Invalid input submission identity")
    commits = {row["input_id"]: row for row in committed}
    presented = {row["frame"]: row for row in rows if row.get("event") == "presented"}
    if set(commits) != set(range(count + 1)):
        raise BenchError("Input actions do not map one-to-one to visual submissions")
    upper, lower, receipt, uncertainty = [], [], [], []
    for action, received, injection in zip(range(1, count + 1), inputs, injections):
        if (type(received.get("action_id")) is not int or type(injection.get("action_id")) is not int
                or received.get("action_id") != action or injection.get("action_id") != action
                or injection.get("event") != "injected"):
            raise BenchError("Input action identity mismatch")
        keys = (injection.get("before_monotonic_ns"), injection.get("after_monotonic_ns"),
                received.get("received_monotonic_ns"), received.get("delivered_ms"))
        if any(type(value) is not int or value < 0 for value in keys) or keys[3] > 0xffffffff:
            raise BenchError("Invalid input clock values")
        before, after, delivered, delivered_ms = keys
        commit = commits[action]
        feedback = presented.get(commit["frame"])
        if (not feedback or before > after or before < ready[0]["monotonic_ns"] or delivered < before
                or delivered > commit["monotonic_ns"] or commit["input_received_monotonic_ns"] != delivered
                or commit["input_delivered_ms"] != delivered_ms or feedback["presentation_ns"] < delivered):
            raise BenchError("Input/presentation clock ordering or feedback failed")
        # wl_keyboard has a wrapping millisecond clock. Establish its relation
        # to the injection interval instead of treating it as nanoseconds.
        distance = ((delivered_ms - ((before // 1_000_000) & 0xffffffff) + (1 << 31)) % (1 << 32)) - (1 << 31)
        if distance < -2 or distance > (after - before) / 1_000_000 + 2:
            raise BenchError("Delivered key clock is incompatible with injection time")
        upper.append(feedback["presentation_ns"] - before)
        lower.append(max(0, feedback["presentation_ns"] - after))
        receipt.append(delivered - before)
        uncertainty.append(after - before)
    return {"status": "passed", "method": "linux-uinput-f24-to-wayland-presentation-v1", "actions": count,
            "delay_ms": delay, "injection_to_presentation_upper_ms": distribution(upper),
            "injection_to_presentation_lower_ms": distribution(lower), "injection_to_client_receipt_ms": distribution(receipt),
            "injection_interval_ms": distribution(uncertainty), "presentation": metrics,
            "excludes": ["physical switch", "USB polling", "panel scanout position", "pixel response"]}


def capture_worker(target, primary, layout, count=CAPTURES, *, raw=False):
    """Called only in a reserved-UID user unit, never by a root workload."""
    primary = connector(primary)
    if count not in (1, CAPTURES):
        raise BenchError('Unknown fixed capture sample count')
    helper = layout.helper.parent / "vela-bench-desktop"
    backend = measured(target).capture
    if raw:
        if count != CAPTURES or backend not in (EXT_IMAGE_COPY, KWIN_SCREENSHOT):
            raise BenchError("Invalid raw desktop capture request")
        # Inherit the unit's pipe directly so RGB never passes through text I/O.
        os.execv(helper, [str(helper), "--capture-raw", primary, backend])
    if backend == KWIN_SCREENSHOT:
        # Stream through the fixed native API, retaining its request/receipt
        # bounds. No portal or other capture backend is attempted.
        # Forward records immediately. Desktop actions synchronize against
        # their first pre-action captures, not completion of the whole batch.
        with subprocess.Popen([str(helper), "--capture", primary, str(count)],
                              stdout=subprocess.PIPE, text=True) as process:
            for line in process.stdout:
                print(line, end="", flush=True)
            if process.wait(timeout=5):
                raise BenchError(f"{DESKTOPS[target].title} capture failed")
        return
    if backend != EXT_IMAGE_COPY:
        raise BenchError("Unknown fixed capture adapter")
    path = layout.home / ".benchmark-capture.png"
    try:
        for index in range(count):
            require_capture_space(layout.home)
            begin = time.monotonic_ns()
            env = {key: value for key, value in os.environ.items() if not key.startswith("VELA_SCREEN_DUMP_")}
            completed = subprocess.run([str(layout.helper.parent / "vela-screen-dump"), str(path)], env=env,
                                       capture_output=True, text=True, timeout=8)
            end = time.monotonic_ns()
            if completed.returncode:
                raise BenchError(completed.stderr.strip() or f"{DESKTOPS[target].title} capture failed")
            decoded = subprocess.run([str(helper), "--analyze", str(path)], capture_output=True, text=True, timeout=8)
            if decoded.returncode:
                raise BenchError(decoded.stderr.strip() or "Capture marker analysis failed")
            row = decode_json(decoded.stdout)
            row.update(event="capture", backend=backend, index=index,
                       begin_monotonic_ns=str(begin), end_monotonic_ns=str(end))
            print(json.dumps(row), flush=True)
            if index + 1 < count:
                time.sleep(.1)
    finally:
        path.unlink(missing_ok=True)


def _validate_capture_row(row, index, directory, target, profile, backend, previous_end):
    if not isinstance(row, dict) or type(row.get("index")) is not int or row.get("index") != index or row.get("backend") != backend or row.get("event") != "capture":
        raise BenchError("Capture backend or sample identity changed")
    if (row.get("width"), row.get("height")) != (profile["mode"]["width"], profile["mode"]["height"]):
        raise BenchError("Capture geometry is not the requested physical output geometry")
    try:
        png = base64.b64decode(row.pop("png_base64"), validate=True)
    except (ValueError, KeyError, TypeError) as exc:
        raise BenchError("Invalid capture PNG encoding") from exc
    if (len(png) > CAPTURE_LIMIT or len(png) < 24 or png[:8] != b"\x89PNG\r\n\x1a\n"
            or png[8:16] != b"\x00\x00\x00\rIHDR" or struct.unpack("!II", png[16:24]) != (row["width"], row["height"])):
        raise BenchError("Capture PNG header/size does not match recorded geometry")
    image = directory / f"{target}-capture-{index:02d}.png"
    save_capture(image, png)
    row.update(image_file=image.name, image_sha256=hashlib.sha256(png).hexdigest())
    for key in ("begin_monotonic_ns", "end_monotonic_ns"):
        if not isinstance(row.get(key), str) or not row[key].isascii() or not row[key].isdigit():
            raise BenchError("Invalid capture request/receipt clock")
        row[key] = int(row[key])
    if row["begin_monotonic_ns"] > row["end_monotonic_ns"] or row["begin_monotonic_ns"] < previous_end:
        raise BenchError("Capture request/receipt intervals are reversed or overlapping")
    markers = row.get("markers")
    if not isinstance(markers, list) or len(markers) != 1 or not isinstance(markers[0], dict) or markers[0].get("marker") != "vela-frame-id-v2":
        raise BenchError("Expected exactly one calibration marker in each output capture")
    marker = markers[0]
    if (any(type(marker.get(key)) is not int for key in ("frame", "x", "y"))
            or not 0 <= marker["frame"] <= 0xffffffff or not 0 <= marker["x"] <= row["width"] - 608
            or not 0 <= marker["y"] <= row["height"] - 32):
        raise BenchError("Invalid calibration marker identity or geometry")
    return row["end_monotonic_ns"]


def collect_capture(host, record, directory, target, profile, layout, *, ready=None):
    command = user_command(record, layout, "capture", ["/usr/bin/python3", "-I", str(layout.helper),
                           "_capture", target, profile["primary"]], runtime_seconds=60)
    backend = measured(target).capture
    rows = []
    previous_end = -1
    if hasattr(host, "spawn"):
        stderr_path = directory / f"{target}-capture.stderr"
        process = None
        try:
            with stderr_path.open("wb") as errors:
                process = host.spawn(command, errors)
                deadline = time.monotonic() + 65
                pending, total_bytes = b"", 0
                while True:
                    if time.monotonic() >= deadline:
                        raise BenchError("Capture adapter deadline expired")
                    ready_fds, _, _ = select.select([process.stdout], [], [], min(.1, max(0, deadline - time.monotonic())))
                    if not ready_fds:
                        continue
                    chunk = os.read(process.stdout.fileno(), 65536)
                    if not chunk:
                        break
                    total_bytes += len(chunk)
                    if total_bytes > MAX_CAPTURE_STDOUT_BYTES:
                        raise BenchError("Oversized capture evidence")
                    pending += chunk
                    while b"\n" in pending:
                        raw_line, pending = pending.split(b"\n", 1)
                        if len(rows) >= CAPTURES:
                            raise BenchError("Capture sample count mismatch")
                        try:
                            row = decode_json(raw_line)
                        except ValueError as exc:
                            raise BenchError(f"Malformed capture record: {exc}") from exc
                        previous_end = _validate_capture_row(row, len(rows), directory, target, profile, backend, previous_end)
                        rows.append(row)
                        if ready is not None and len(rows) == 1:
                            ready.set()
                    if len(pending) > 20 * 1024 * 1024:
                        raise BenchError("Oversized capture evidence")
                if pending:
                    raise BenchError("Truncated capture stream")
                remaining = max(0.1, deadline - time.monotonic())
                if process.wait(timeout=remaining):
                    detail = stderr_path.read_text(encoding="utf-8", errors="replace")[-1000:]
                    raise BenchError("Capture adapter failed: " + detail)
            if len(rows) != CAPTURES:
                raise BenchError("Capture sample count mismatch")
            return rows
        finally:
            if ready is not None:
                ready.set()
            if process is not None:
                stop_process(process)
    try:
        result = host.run(command, check=False, timeout=65)
        (directory / f"{target}-capture.stderr").write_text(result.stderr)
        if result.returncode:
            raise BenchError("Capture adapter failed: " + result.stderr[-1000:])
        if len(result.stdout) > MAX_CAPTURE_STDOUT_BYTES:
            raise BenchError("Oversized capture evidence")
        try:
            raw_rows = [decode_json(line) for line in result.stdout.splitlines()]
        except ValueError as exc:
            raise BenchError(f"Malformed capture record: {exc}") from exc
        if len(raw_rows) != CAPTURES:
            raise BenchError("Capture sample count mismatch")
        for index, row in enumerate(raw_rows):
            previous_end = _validate_capture_row(row, index, directory, target, profile, backend, previous_end)
            rows.append(row)
        return rows
    finally:
        if ready is not None:
            ready.set()


def stop_process(process):
    if process is None:
        return
    if process.stdin:
        try:
            process.stdin.close()
        except BrokenPipeError:
            pass
    if process.poll() is None:
        process.terminate()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=3)
    for stream in (process.stdout, process.stderr):
        if stream is not None:
            stream.close()


def run_input(host, record, directory, target, layout, health, *, delay=0, capture_profile=None,
              measurement_name=None, on_instrument=None):
    if measurement_name not in (None, "measure-input", "measure-explicit-control-input", "measure-implicit-control-input", "measure-explicit-input", "measure-implicit-input", "measure-cpu-control-input", "measure-cpu-input", "measure-gpu-control-input", "measure-gpu-input"):
        raise BenchError("Unknown fixed input measurement")
    count = 105 if measurement_name else (5 if delay else INPUTS)
    if measurement_name and (delay or capture_profile):
        raise BenchError("Neutral input measurements require fixed no-delay, capture-off conditions")
    prefix = directory / (target + "-" + measurement_name if measurement_name else
                          target + ("-input-delay" if delay else "-input-capture" if capture_profile else "-input"))
    injector = probe = None
    pool, capture = ThreadPoolExecutor(max_workers=1), None
    outcome = {"status": "failed", "target": target, "method": "linux-uinput-f24-to-wayland-presentation-v1"}
    input_rows, injections, capture_rows = [], [], []
    sysname = None
    usage = resource.getrusage(resource.RUSAGE_SELF)
    start = time.monotonic_ns()
    cpu_path = layout.path(f"sys/fs/cgroup/user.slice/user-{record['uid']}.slice/cpu.stat")
    def cpu_usage():
        try:
            counters = dict(line.split() for line in cpu_path.read_text().splitlines())
            return int(counters["usage_usec"])
        except (OSError, ValueError, KeyError):
            return None
    before_cpu = cpu_usage()
    try:
        with prefix.with_suffix(".stderr").open("wb") as errors:
            injector = host.spawn([str(layout.helper.parent / "vela-bench-input")], errors)
            injection_lines = Lines(injector)
            ready = injection_lines.next(time.monotonic() + UINPUT_READY_TIMEOUT)
            if (ready.get("event") != "uinput-ready" or ready.get("method") != "linux-uinput-f24-v1"
                    or ready.get("clock") != "CLOCK_MONOTONIC"
                    or not re.fullmatch(r"/sys/devices/virtual/input/input[0-9]+", ready.get("sysfs", ""))):
                raise BenchError("uinput device did not become ready")
            sysname = ready["sysfs"]
            if on_instrument is not None:
                on_instrument(sysname)
            time.sleep(UINPUT_DISCOVERY_SECONDS)  # udev/libinput device discovery, outside measurement.
            timeout = MEASUREMENT_INPUT_TIMEOUT if measurement_name else 20
            args = [str(layout.probe), "--inputs", str(count), "--delay-ms", str(delay), "--timeout", str(timeout)]
            if capture_profile:
                args.append("--hold")
            probe = host.spawn(user_command(record, layout, "calibration", args,
                                            runtime_seconds=60 if (measurement_name or capture_profile) else 25), errors)
            lines, deadline = Lines(probe), time.monotonic() + timeout + INPUT_PROBE_GRACE
            while lines.next(deadline).get("event") != "input-ready":
                pass
            time.sleep(.5)  # Bounded window-animation settling, outside sampled actions.
            if capture_profile:
                first_capture = threading.Event()
                capture = pool.submit(collect_capture, host, record, directory, target, capture_profile, layout, ready=first_capture)
                # Synchronize input actions against the first pre-action capture
                # so cold capture startup cannot miss all transitions before --hold.
                wait_deadline = time.monotonic() + 15
                while not first_capture.wait(timeout=.2):
                    health()
                    if time.monotonic() >= wait_deadline:
                        raise BenchError("Capture did not emit its initial pre-action frame before deadline")
                if capture.done():
                    capture.result()
            for action in range(1, count + 1):
                health()
                time.sleep(.08 + ((action * 7) % 20) / 1000)
                injector.stdin.write(b"pulse\n")
                injector.stdin.flush()
                injection = injection_lines.next(deadline)
                if injection.get("action_id") != action:
                    raise BenchError("uinput action identity mismatch")
                injections.append(injection)
                # Drain the probe while injecting, and wait for this action's
                # visual feedback. Large samples must not fill the pipe and
                # stall the client or overlap unresolved actions.
                while True:
                    row = lines.next(deadline)
                    if row.get("event") in ("presented", "discarded") and row.get("frame") == action + 1:
                        if row["event"] == "discarded":
                            raise BenchError("Input action's visual submission was discarded")
                        break
                    if row.get("event") == "summary":
                        raise BenchError("Input client ended before the requested action")
            if row.get("event") != "summary":
                while lines.next(deadline).get("event") != "summary":
                    pass
            input_rows = lines.records
            metrics = parse_input(input_rows, injections, count=count, delay=delay)
            if capture:
                capture_rows = capture.result(timeout=65)
                ids = {row["frame"] for row in input_rows if row.get("event") == "presented"}
                commits = {row["frame"]: row for row in input_rows if row.get("event") == "commit"}
                seen = [row["markers"][0].get("frame") for row in capture_rows]
                if any(type(frame) is not int or frame not in ids for frame in seen) or len(set(seen)) < 3:
                    raise BenchError("Capture did not observe distinct matching presented frame IDs")
                if any(a > b for a, b in zip(seen, seen[1:])):
                    raise BenchError("Capture observed non-monotonic frame IDs")
                for row in capture_rows:
                    frame = row["markers"][0]["frame"]
                    if row["end_monotonic_ns"] < commits[frame]["monotonic_ns"]:
                        raise BenchError("Capture predates the commit of the frame it claims to show")
                gaps = [b["begin_monotonic_ns"] - a["begin_monotonic_ns"] for a, b in zip(capture_rows, capture_rows[1:])]
                metrics["capture"] = {"status": "passed", "backend": capture_rows[0]["backend"], "frames": capture_rows,
                    "distinct_visual_ids": len(set(seen)), "request_intervals_ms": distribution(gaps),
                    "request_receipt_ms": distribution([row["end_monotonic_ns"] - row["begin_monotonic_ns"] for row in capture_rows]),
                    "scope": "coarse-output-state-observation", "fine_grained_motion_supported": False}
            if probe.stdin:
                probe.stdin.close()
            if probe.wait(timeout=INPUT_EXIT_GRACE):
                raise BenchError("Input probe returned a failure status")
            outcome.update(status="passed", metrics=metrics)
    except (BenchError, OSError, ValueError, subprocess.TimeoutExpired) as exc:
        outcome["error"] = str(exc)
    finally:
        for process in (probe, injector):
            try:
                stop_process(process)
            except (OSError, subprocess.TimeoutExpired) as exc:
                outcome.update(status="failed", error="Instrument process cleanup failed: " + str(exc))
        if capture is not None:
            try:
                stop_instrument(host, record, layout, "capture")
            except (BenchError, OSError) as exc:
                outcome.update(status="failed", error="Capture instrument stop failed: " + str(exc))
        pool.shutdown(wait=True, cancel_futures=True)
        try:
            stop_instrument(host, record, layout, "calibration")
        except (BenchError, OSError) as exc:
            outcome.update(status="failed", error="Instrument stop failed: " + str(exc))
        outcome["uinput_cleanup"] = "passed" if sysname and not Path(sysname).exists() else "failed"
        if outcome["uinput_cleanup"] != "passed":
            outcome.update(status="failed", error=outcome.get("error", "uinput device cleanup was not verified"))
        after = resource.getrusage(resource.RUSAGE_SELF)
        after_cpu = cpu_usage()
        outcome["collector"] = {"scope": "root-coordinator-process-only", "cpu_seconds":
            after.ru_utime + after.ru_stime - usage.ru_utime - usage.ru_stime,
            "elapsed_seconds": (time.monotonic_ns() - start) / 1_000_000_000, "max_rss_kib_at_end": after.ru_maxrss}
        outcome["session_accounting"] = {"scope": "entire-reserved-UID-cgroup-including-probe-and-capture",
            "status": "passed" if before_cpu is not None and after_cpu is not None and after_cpu >= before_cpu else "unsupported",
            "cpu_usage_begin_usec": before_cpu, "cpu_usage_end_usec": after_cpu}
        if not input_rows and probe is not None and 'lines' in locals():
            input_rows = lines.records
        prefix.with_suffix(".jsonl").write_text("".join(json.dumps(row) + "\n" for row in input_rows))
        atomic_json(prefix.with_suffix(".injections.json"), injections)
        if capture_rows:
            atomic_json(directory / f"{target}-capture.json", capture_rows)
        atomic_json(prefix.with_suffix(".json"), outcome)
    return outcome


def prepare_fault_input(host, layout, directory):
    with (directory / "fault-input.stderr").open("wb") as errors:
        process = host.spawn([str(layout.helper.parent / "vela-bench-input")], errors)
        try:
            row = Lines(process).next(time.monotonic() + 5)
            if (row.get("event") != "uinput-ready" or row.get("method") != "linux-uinput-f24-v1"
                    or not re.fullmatch(r"/sys/devices/virtual/input/input[0-9]+", row.get("sysfs", ""))):
                raise BenchError("Fault fixture could not establish its live uinput device")
            return process, row["sysfs"]
        except BaseException:
            stop_process(process)
            raise
