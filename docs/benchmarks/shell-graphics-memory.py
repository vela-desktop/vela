# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""One sample of docs/shell-graphics-memory.md: the shell's VRAM and GTT
with panels opened and closed, and how soon they open again.

    VELA_BUILD=build python3 docs/benchmarks/shell-graphics-memory.py build/shell/vela-shell --windows 4

Prints one JSON object. The output is headless, 1920x1080 at 100 Hz."""

import argparse
import json
import os
from pathlib import Path
import re
import statistics
import sys
import time
import unittest

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "tests" / "functional"))
import test_shell  # noqa: E402

PANELS = (("toggle-start", "vela-start-menu"), ("notification-center", "vela-notification-center"),
          ("quick-settings", "vela-quick-settings"), ("clipboard", "vela-clipboard"),
          ("task-view", "vela-task-view"))
KEPT = 10  # panelGraphicsKept in shell/src/main.cpp
COMMIT = re.compile(r"^(.*)->[ \t]*wl_surface[@#](\d+)\.commit\(\)", re.M)
STAMP = re.compile(r"^\[[ \t]*(?:(\d{2}):(\d{2}):)?(\d{1,7}\.\d+)\]")


class Desktop(test_shell.RealShell):
    # RealShell checks VELA_BUILD at import. This script validates its own
    # executable, which can come from a different build than the tools.
    __unittest_skip__ = False
    shell_settings = "[clipboard]\nhistory=true\n"

    def __init__(self, windows):
        super().__init__()
        self.windows = windows

    def runTest(self):
        self.measurement = sample(self, self.windows)


def memory_mib(pid):
    """drm-resident-vram and -gtt of the process's DRM clients, in MiB."""
    clients, total = set(), {}
    for fd in Path("/proc", str(pid), "fdinfo").iterdir():
        try:
            info = fd.read_text()
        except FileNotFoundError:
            continue
        client = re.search(r"^drm-client-id:\s+(\d+)", info, re.M)
        if not client:
            continue
        device = re.search(r"^drm-pdev:\s+(\S+)", info, re.M)
        key = (device[1] if device else "", client[1])
        if key in clients:
            continue
        clients.add(key)
        for region, kib in re.findall(r"^drm-resident-(vram|gtt):\s+(\d+) KiB", info, re.M):
            total[region] = total.get(region, 0) + int(kib)
    return {region: round(kib / 1024, 1) for region, kib in total.items()}


def toggle(desktop, command, namespace, opening):
    """Milliseconds from the shell command to the compositor's (un)mapping."""
    start = time.monotonic()
    desktop.shell_command(command)
    while desktop.mapped(desktop.vela.state(), namespace) != opening:
        if time.monotonic() - start > 5:
            raise TimeoutError(f"{namespace} did not {'map' if opening else 'unmap'}")
        time.sleep(0.002)
    return round((time.monotonic() - start) * 1000, 1)


def open_all(desktop, resident=None):
    times = {}
    for command, namespace in PANELS:
        if times:
            time.sleep(0.4)
        times[namespace] = toggle(desktop, command, namespace, True)
        time.sleep(0.6)
        if resident is not None:
            resident[namespace] = memory_mib(desktop.shell.pid)
        toggle(desktop, command, namespace, False)
    return times


def start_frames(desktop):
    """Gaps between Start's commits while it opens at 300% duration."""
    mark = len(desktop.vela.log_text())
    desktop.shell_command("toggle-start")
    time.sleep(0.7)
    text = desktop.vela.log_text()[mark:]
    desktop.shell_command("toggle-start")
    desktop.vela.wait_for(lambda s: not desktop.mapped(s, "vela-start-menu"), what="Start closed")
    return start_pacing(text)


def start_pacing(text):
    """Keep the memory sample even when the trace cannot provide frame times."""
    start = re.search(r'get_layer_surface\([^,\n]*, wl_surface[@#](\d+), [^"\n]*"vela-start-menu"', text)
    if not start:
        print("Start's layer surface is missing from the Wayland trace.", file=sys.stderr)
        return None
    commits, period = [], None
    for commit in COMMIT.finditer(text, start.end()):
        if commit[2] != start[1]:
            continue
        stamp = STAMP.match(commit[1])
        if not stamp:
            print("Unrecognized Wayland timestamp for Start.", file=sys.stderr)
            return None
        hours, minutes, value = stamp.groups()
        # Wayland 1.24 prints a 32-bit microsecond counter in milliseconds.
        # Newer traces use wall time, wrapping at midnight.
        wrap = 86_400_000 if hours else (1 << 32) / 1000
        if period is not None and period != wrap:
            print("Inconsistent Wayland timestamps for Start.", file=sys.stderr)
            return None
        period = wrap
        if hours:
            ms = (int(hours) * 3600 + int(minutes) * 60 + float(value)) * 1000
        else:
            ms = float(value)
        commits.append(ms)
    if len(commits) < 6:
        print("Too few timed commits to measure Start's animation.", file=sys.stderr)
        return None
    # Skip the initial burst of four intervals.
    gaps = [(b - a) % period for a, b in zip(commits[4:], commits[5:])]
    if max(gaps) > period / 2:
        print("Wayland timestamps for Start went backwards.", file=sys.stderr)
        return None
    return {"median_ms": round(statistics.median(gaps), 1), "max_ms": round(max(gaps), 1)}


def sample(desktop, windows):
    for i in range(windows):
        desktop.vela.open_window(320, 200, title=f"Panel test {i}", app_id="panel-test")
    time.sleep(2.5)
    desktop.check_desktop()
    desktop.assertEqual(len(desktop.vela.state().windows), windows)
    pid = desktop.shell.pid
    result = {"windows": windows, "idle": memory_mib(pid), "first_open_mib": {}}
    if "vram" not in result["idle"]:
        print("No drm-resident-vram counter for this shell. VRAM is unavailable.", file=sys.stderr)
    result["first_open_ms"] = open_all(desktop, result["first_open_mib"])
    time.sleep(1)
    result["closed_1s"] = memory_mib(pid)
    result["reopen_within_ms"] = open_all(desktop)
    time.sleep(KEPT + 1)
    result["closed_11s"] = memory_mib(pid)
    result["reopen_after_ms"] = open_all(desktop)
    time.sleep(KEPT + 1)
    desktop.slow_animations()
    result["start_frames_after"] = start_frames(desktop)
    desktop.check_desktop()
    return result


def run_sample(windows):
    """Include the harness's shutdown and Vulkan validation checks."""
    desktop = Desktop(windows)
    result = unittest.TestResult()
    desktop.run(result)
    if result.skipped:
        raise RuntimeError(result.skipped[0][1])
    if not result.wasSuccessful():
        raise RuntimeError("\n".join(message for _, message in result.errors + result.failures))
    return desktop.measurement


if __name__ == "__main__":
    import harness

    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("shell", type=Path, help="vela-shell executable to measure")
    parser.add_argument("--windows", type=int, default=0, help="windows to populate Task View")
    args = parser.parse_args()
    if args.windows < 0:
        parser.error("--windows must be non-negative")
    if not args.shell.is_file() or not os.access(args.shell, os.X_OK):
        parser.error(f"expected a shell executable at {args.shell}")
    harness.isolate_from_host()
    if not harness.gpu_available():
        parser.error("a GPU render node is required")
    test_shell.SHELL = str(args.shell.resolve(strict=True))
    print(json.dumps(run_sample(args.windows)))
