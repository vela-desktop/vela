#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Measure Task View and the held Alt+Tab switcher with real Wayland windows.

Run each build separately on the same Vulkan GPU with identical build flags.
    VELA_BUILD=build-work/baseline python3 benchmarks/shell_scaling.py > before.jsonl
    VELA_BUILD=build-work/candidate python3 benchmarks/shell_scaling.py > after.jsonl

Each window count starts a private 1920x1080@100 desktop. Round zero warms
both panels. Compare later rounds by panel and window count. CPU and PSS
cover only vela-shell. Output frame counters are headless compositor totals
over the same open, hold and close cycle. Mapping time includes input,
polling and the switcher's intentional delay. It does not measure scanout
or the time at which every thumbnail is ready. Run separately with
--trace-captures to compare completed and failed frames without confusing
dropped previews with faster rendering.
"""

import argparse
from contextlib import redirect_stdout
import json
import os
from pathlib import Path
import subprocess
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "tests" / "functional"))
from harness import BUILD, gpu_available, isolate_from_host, tool
from test_shell import RealShell, preview_counts


PANELS = (
    ("vela-task-view", ("key", "super+Tab"), ("key", "Escape")),
    ("vela-switcher", ("keydown", "alt", "key", "Tab"), ("keyup", "alt")),
)
TICK_MS = 1000 / os.sysconf("SC_CLK_TCK")


def cpu_ticks(pid):
    # /proc/PID/stat fields 14 and 15, after the parenthesized process name.
    fields = Path(f"/proc/{pid}/stat").read_text().rsplit(")", 1)[1].split()
    return int(fields[11]) + int(fields[12])


def pss_kib(pid):
    try:
        for line in Path(f"/proc/{pid}/smaps_rollup").read_text().splitlines():
            if line.startswith("Pss:"):
                return int(line.split()[1])
    except (FileNotFoundError, PermissionError):
        return None


class Desktop(RealShell):
    # Avoid per-message debug logging in the measured processes.
    compositor_env = {"VELA_DEBUG_ANIMATION": "0"}

    def start_shell(self):
        if not self.trace:
            self.shell_environment.pop("WAYLAND_DEBUG")
        self.shell_environment.pop("VELA_DEBUG_SELECTION")
        super().start_shell()

    def populate(self, count):
        # Map in a stable order without waiting for every opening animation.
        for number in range(1, count + 1):
            command = [tool("vela-pattern"), "--app-id", "vela-scaling",
                       "--title", f"Window {number:03}", "320", "200"]
            client = subprocess.Popen(command, env=self.vela.client_env,
                                      stdout=self.vela.log, stderr=subprocess.STDOUT)
            self.vela.clients.append(client)
            self.vela.wait_for(lambda s: len(s.windows) == number, interval=0.005,
                               what=f"{number} mapped windows")
        time.sleep(1)
        self.check_desktop()
        self.assertEqual({w["title"] for w in self.vela.state().windows},
                         {f"Window {n:03}" for n in range(1, count + 1)})

    def measure(self, send, count, panel, show, hide):
        pid = self.shell.pid
        before = self.vela.state()
        self.assertEqual(len(before.windows), count)
        self.assertFalse(self.mapped(before, panel))
        mark = len(self.vela.log_text()) if self.trace else 0
        idle = pss_kib(pid)
        cpu = cpu_ticks(pid)
        start = time.monotonic()
        send(*show)
        self.vela.wait_for(lambda s: self.mapped(s, panel), interval=0.005, timeout=15, what=panel)
        mapped = time.monotonic()
        time.sleep(1.5)
        self.assertTrue(self.mapped(self.vela.state(), panel))
        opened = pss_kib(pid)
        if self.trace:
            ready, failed = preview_counts(self.vela.log_text()[mark:])
        send(*hide)
        self.vela.wait_for(lambda s: not self.mapped(s, panel), interval=0.005,
                           timeout=15, what=f"{panel} closed")
        time.sleep(0.5)
        after = self.vela.state()
        elapsed = time.monotonic() - start
        used = cpu_ticks(pid) - cpu
        self.assertEqual({w["id"] for w in before.windows}, {w["id"] for w in after.windows})
        if panel == "vela-switcher":
            self.assertNotEqual(before["focused"], after["focused"])
        if self.trace:
            return {"panel": panel, "ready": ready, "failed": failed, "pending_or_missing": count - ready - failed}
        return {
            "panel": panel, "map_ms": round((mapped - start) * 1000, 2),
            "elapsed_ms": round(elapsed * 1000, 2),
            "shell_cpu_ms": used * TICK_MS, "cpu_tick_ms": TICK_MS,
            "pss_before_kib": idle, "pss_open_kib": opened, "pss_after_kib": pss_kib(pid),
            "frames": after.output["frames"] - before.output["frames"],
            "missed": after.output["missed"] - before.output["missed"],
            "refresh_mhz": before.output["refreshMhz"],
        }


def run(count, repeats, output, trace):
    desktop = Desktop()
    desktop.trace = trace
    try:
        desktop.setUp()
        desktop.populate(count)
        log = desktop.vela.log_text().splitlines()
        renderer = next(line.split("Vela renderer: ", 1)[1] for line in log if "Vela renderer: " in line)
        driver = next((line.split("synchronization (driver ", 1)[1].split(";")[0]
                       for line in log if "synchronization (driver " in line), None)
        with desktop.input_session() as send:
            for index in range(repeats + 1):
                for panel in PANELS:
                    row = desktop.measure(send, count, *panel)
                    row.update(build=Path(BUILD).name, renderer=renderer, driver=driver, windows=count, round=index)
                    print(json.dumps(row), file=output, flush=True)
        desktop.check_desktop()
    finally:
        if not desktop.doCleanups():
            raise RuntimeError("Private session failed to shut down cleanly")


def main():
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sizes = [10, 50, 100, 200]
    parser.add_argument("--windows", type=int, nargs="+", choices=[4, *sizes], default=sizes)
    parser.add_argument("--repeats", type=int, default=3, help="measured rounds per size after warm-up")
    parser.add_argument("--trace-captures", action="store_true",
                        help="report Wayland capture outcomes instead of timings")
    args = parser.parse_args()
    if args.repeats < 1:
        parser.error("--repeats must be positive")
    isolate_from_host()
    if not gpu_available():
        print("No Vulkan GPU render node available, skipping", file=sys.stderr)
        return 77
    # Harness diagnostics must never become part of the JSON lines.
    output = sys.stdout
    with redirect_stdout(sys.stderr):
        for count in args.windows:
            run(count, args.repeats, output, args.trace_captures)
    return 0


if __name__ == "__main__":
    sys.exit(main())
