# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""One temporary desktop idle inhibitor in the reserved, disposable login."""

import os
import select
import subprocess
import time

from . import BenchError
from .archive import atomic_json
from .calibration import Lines, stop_process
from .diagnostics import user_prefix
from .host import PILOT_SECONDS
from .targets import MEASURED, measured

BACKENDS = {target: measured(target).idle for target in MEASURED}
UNITS = {"inhibitor": "vela-benchmark-idle.service", "transport": "vela-benchmark-idle.scope"}
POLICY = "desktop-inhibitor-until-worker-release-v1"


def command(record, layout, target):
    if target not in BACKENDS or type(record["uid"]) is not int or record["uid"] <= 0:
        raise BenchError("Invalid idle control target or account")
    # Keep both the service and its synchronous systemd-run client inside
    # the reserved UID's accounting boundary. Only the inner service gets
    # the graphical user manager's environment and private home namespace.
    transport = ["/usr/bin/systemd-run", "--user", "--quiet", "--collect"]
    limit = f"--property=RuntimeMaxSec={PILOT_SECONDS}"
    return [*user_prefix(record, layout), *transport, "--scope", "--unit=" + UNITS["transport"], limit,
            *transport, "--wait", "--pipe", "--service-type=exec", "--unit=" + UNITS["inhibitor"], limit,
            "--property=TimeoutStopSec=3", "--property=NoNewPrivileges=yes",
            str(layout.helper.parent / "vela-bench-desktop"), "--idle-inhibit", target]


def _signal(row, target, uid, status):
    if (type(row.get("uid")) is not int or type(row.get("pid")) is not int or row["pid"] <= 1
            or row != {"target": target, "uid": uid, "pid": row["pid"], "backend": BACKENDS[target],
                       "status": status}):
        raise BenchError("Invalid desktop idle control handshake")


def audit(receipt, target, uid, start, end):
    """Check acquisition before output configuration and release after the final read-back."""
    try:
        if receipt["policy"] != POLICY or receipt["returncode"] != 0 or type(receipt["returncode"]) is not int:
            raise BenchError("Missing or unsuccessful desktop idle control")
        for status in ("held", "released"):
            _signal(receipt[status], target, uid, status)
        bound = receipt["processes"]
        if (set(bound) != set(UNITS) or bound["inhibitor"]["pid"] != receipt["held"]["pid"]
                or receipt["held"]["pid"] != receipt["released"]["pid"]
                or bound["inhibitor"]["pid"] == bound["transport"]["pid"]):
            raise BenchError("Idle control process changed")
        for role, unit in UNITS.items():
            process = bound[role]
            if (any(type(process[key]) is not int or process[key] <= 0 for key in ("pid", "start_ticks"))
                    or process["pid"] <= 1 or not process["cgroup"].startswith(f"0::/user.slice/user-{uid}.slice/")
                    or not process["cgroup"].endswith("/" + unit)):
                raise BenchError("Invalid idle control accounting boundary")
        times = [receipt["acquired_ns"], start, end, receipt["release_requested_ns"], receipt["released_ns"]]
        if (any(type(t) is not int or t <= 0 for t in times)
                or any(a >= b for a, b in zip(times, times[1:]))):
            raise BenchError("Idle inhibitor does not cover the session")
        return bound
    except (AttributeError, KeyError, TypeError) as exc:
        raise BenchError("Incomplete idle control evidence") from exc


class IdleGuard:
    def __init__(self, host, layout, record, directory, target):
        self.host, self.layout, self.record = host, layout, record
        self.directory, self.target, self.uid = directory, target, record["uid"]
        self.path = directory / f"{target}-idle-inhibitor.json"
        self.process = None

    def identities(self):
        from .pilot import _process_lifetime
        proc = self.layout.path("proc")
        bound = {}
        for role, pid, path in (("transport", self.process.pid, "/usr/bin/systemd-run"),
                                ("inhibitor", self.receipt["held"]["pid"],
                                 str(self.layout.helper.parent / "vela-bench-desktop"))):
            process = _process_lifetime(proc, pid, self.uid)
            if os.readlink(proc / str(pid) / "exe") != path:
                raise BenchError("Unexpected desktop idle control executable")
            process["cgroup"] = (proc / str(pid) / "cgroup").read_text().strip()
            if (not process["cgroup"].startswith(f"0::/user.slice/user-{self.uid}.slice/")
                    or not process["cgroup"].endswith("/" + UNITS[role])):
                raise BenchError("Desktop idle control escaped its registered cgroup")
            bound[role] = process
        return bound

    def acquire(self):
        args = command(self.record, self.layout, self.target)
        with self.path.with_suffix(".stderr").open("xb") as err:
            self.process = self.host.spawn(args, err)
        self.stream = Lines(self.process, max_record_bytes=4096)
        row = self.stream.next(time.monotonic() + 15)
        _signal(row, self.target, self.uid, "held")
        self.receipt = {"policy": POLICY, "held": row, "acquired_ns": time.monotonic_ns()}
        self.receipt["processes"] = self.identities()
        self.check()
        atomic_json(self.path, self.receipt)

    def check(self):
        if (self.process.poll() is not None or self.stream.pending
                or select.select([self.process.stdout], [], [], 0)[0]):
            raise BenchError("Desktop idle inhibitor did not remain active")

    def release(self):
        self.check()
        if self.receipt["processes"] != self.identities():
            raise BenchError("Desktop idle control identity changed")
        self.receipt["release_requested_ns"] = time.monotonic_ns()
        self.process.stdin.write(b"release\n")
        self.process.stdin.close()
        row = self.stream.next(time.monotonic() + 12)
        _signal(row, self.target, self.uid, "released")
        if row["pid"] != self.receipt["held"]["pid"]:
            raise BenchError("Desktop idle inhibitor changed before release")
        code = self.process.wait(timeout=8)
        if (code or self.stream.pending or not select.select([self.process.stdout], [], [], 1)[0]
                or os.read(self.process.stdout.fileno(), 1)):
            raise BenchError("Desktop idle control did not finish cleanly")
        self.receipt.update(released=row, released_ns=time.monotonic_ns(), returncode=code)
        atomic_json(self.path, self.receipt)
        self.close()

    def close(self):
        if self.process is None:
            return
        try:
            self.process.stdin.close()
            self.process.wait(timeout=8)
        except (BrokenPipeError, subprocess.TimeoutExpired):
            pass
        finally:
            stop_process(self.process)
            self.process = None
