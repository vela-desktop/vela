# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""System-wide context sampled outside the benchmark's timed intervals."""

import math
from pathlib import Path
import re
import time

from . import BenchError

METHOD = "linux-block-activity-v1"
MAX_ZONES = 16
SESSION = ("before-session", "after-session")
PHYSICAL = ("before-session", "before-observation", "before-workload", "after-workload")


def _line(path):
    try:
        with path.open(encoding="ascii") as stream:
            return stream.readline(512).strip()
    except (OSError, UnicodeError):
        return ""


def _reading(text, *, maximum=math.inf):
    if not re.fullmatch(r"[0-9]+(?:[.][0-9]+)?", text):
        return None
    value = float(text)
    return value if math.isfinite(value) and value <= maximum else None


def snapshot(root=Path("/")):
    """Keep only aggregate counters. Missing sources are explicit gaps."""
    begin = time.monotonic_ns()
    proc = root / "proc"
    load = _line(proc / "loadavg").partition(" ")[0]
    pressure = re.match(r"some avg10=(\S+) ", _line(proc / "pressure/cpu"))
    # /proc/stat includes guest time in user/nice. Never add it again.
    cpu = _line(proc / "stat").split()
    ticks = ([int(x) for x in cpu[1:9]] if len(cpu) >= 9 and cpu[0] == "cpu"
             and all(x.isdecimal() and len(x) <= 20 for x in cpu[1:9]) else None)
    try:
        zones = sorted(p for p in (root / "sys/class/thermal").iterdir()
                       if re.fullmatch(r"thermal_zone[0-9]+", p.name))
    except OSError:
        zones = []
    thermal = []
    for zone in zones[:MAX_ZONES]:
        kind, raw = _line(zone / "type"), _line(zone / "temp")
        thermal.append({"zone": zone.name, "type": kind[:80] or None,
                        "millidegrees_c": int(raw) if re.fullmatch("-?[0-9]{1,10}", raw) else None})
    return {"begin_ns": begin, "end_ns": time.monotonic_ns(), "cpu_ticks": ticks,
            "load_1m": _reading(load), "cpu_some_avg10_pct": _reading(pressure[1], maximum=100) if pressure else None,
            "thermal_zones": thermal, "omitted_zones": max(0, len(zones) - MAX_ZONES)}


def usage(previous, current):
    """Aggregate CPU execution and stolen time in the interval between samples."""
    a, b = previous["cpu_ticks"], current["cpu_ticks"]
    if a is None or b is None:
        return None, None
    delta = [y - x for x, y in zip(a, b, strict=True)]
    # Linux can report decreasing iowait. Suppress that whole estimate.
    if min(delta) < 0 or not sum(delta):
        return None, None
    active = sum(delta[i] for i in (0, 1, 2, 5, 6))
    return 100 * active / sum(delta), 100 * delta[7] / sum(delta)


def _valid(row):
    ticks = row["cpu_ticks"]
    zones = row["thermal_zones"]
    if ticks is not None and not (isinstance(ticks, list) and len(ticks) == 8
                                  and all(type(x) is int and 0 <= x < 10**20 for x in ticks)):
        return False
    for key, limit in (("load_1m", math.inf), ("cpu_some_avg10_pct", 100)):
        value = row[key]
        if value is not None and not (type(value) is float and math.isfinite(value) and 0 <= value <= limit):
            return False
    return (isinstance(zones, list) and len(zones) == len({z["zone"] for z in zones}) <= MAX_ZONES
            and type(row["omitted_zones"]) is int and row["omitted_zones"] >= 0
            and (not row["omitted_zones"] or len(zones) == MAX_ZONES)
            and all(re.fullmatch(r"thermal_zone[0-9]+", z["zone"])
                    and (z["type"] is None or isinstance(z["type"], str) and 0 < len(z["type"]) <= 80)
                    and (z["millidegrees_c"] is None or type(z["millidegrees_c"]) is int
                         and abs(z["millidegrees_c"]) < 10**10) for z in zones))


def audit(samples, stages, *, bounds=None):
    """Validate acquisition order and, for TTY runs, the independent block clocks."""
    try:
        if (not isinstance(samples, dict) or set(samples) != set(stages)
                or not all(_valid(row) for row in samples.values())):
            raise BenchError("Incomplete system activity samples")
        times = [samples[k][t] for k in stages for t in ("begin_ns", "end_ns")]
        if bounds is not None:
            # Display setup; pre-workload read-back; measured interval; final read-back.
            if stages != PHYSICAL or len(bounds) != 8:
                raise BenchError("Incomplete physical activity clock reference")
            times = [*times[:2], *bounds[:2], *times[2:4], *bounds[2:4],
                     *times[4:6], *bounds[4:6], *times[6:], *bounds[6:]]
        if any(type(t) is not int or t <= 0 for t in times) or any(b <= a for a, b in zip(times, times[1:])):
            raise BenchError("System activity samples do not bracket the expected intervals")
    except (AttributeError, KeyError, TypeError, ValueError) as exc:
        raise BenchError("Invalid system activity evidence") from exc
    return {"method": METHOD, "samples": samples}
