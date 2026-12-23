# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read the small part of an audited P5 export needed for timeline plots."""

from datetime import datetime
import hashlib
from pathlib import Path
from statistics import quantiles

from . import BenchError
from .archive import decode_json, read_json
from .campaign import _archived_file
from .diagnostics import distribution
from .measurements import VERSION
from .series import MIN_P95_SAMPLES
from .suite import scenarios


def _evidence(directory, files, name):
    """Only reopen listed inputs. Bind the exact bytes plotted to their digest."""
    if name not in files:
        return None
    raw = _archived_file(directory, name).read_bytes()
    if hashlib.sha256(raw).hexdigest() != files[name]:
        raise BenchError("Report input changed after the campaign audit")
    return raw


def _records(directory, files, name):
    raw = _evidence(directory, files, name)
    return [decode_json(line) for line in raw.splitlines()] if raw else []


def _percentiles(events, injections, sample):
    """Match input_metrics, retaining order statistics only up to the p95 budget."""
    frames = {r["input_id"]: r["frame"] for r in events if r.get("event") == "commit"}
    stamps = {r["frame"]: r["presentation_ns"] for r in events if r.get("event") == "presented"}
    warmup = sample["warmup_actions"]
    shown = [stamps[frames[i]] for i in range(warmup + 1, len(injections) + 1)]
    if len(shown) < MIN_P95_SAMPLES:
        return []
    curves = []
    for endpoint, key in (("lower", "after_monotonic_ns"), ("upper", "before_monotonic_ns")):
        values = [max(0, stamp - event[key]) for stamp, event in zip(shown, injections[warmup:])]
        if distribution(values) != sample[f"injection_to_presentation_{endpoint}_ms"]:
            raise BenchError("Input curve disagrees with audited presentation times")
        # Inclusive quantiles interpolate at (n - 1) * q within each block.
        curves.append([ns / 1e6 for ns in quantiles(values, n=100, method="inclusive")[:95]])
    return [list(pair) for pair in zip(*curves)]


def _intervals(events, motion):
    shown = [r for r in events if r.get("event") == "presented" and r["frame"] > motion["warmup_frames"]]
    if motion["method"] == VERSION:
        shown.sort(key=lambda r: r["frame"])
    gaps = [b["presentation_ns"] - a["presentation_ns"] for a, b in zip(shown, shown[1:])]
    if not gaps or distribution(gaps) != motion["presentation_intervals_ms"]:
        raise BenchError("Frame trace disagrees with audited presentation intervals")
    return [gap / 1e6 for gap in gaps]


def _timing(events):
    if not events:
        return ""
    start, end = events[0], events[-1]
    try:
        when = datetime.fromisoformat(start["wall_time"]).isoformat(sep=" ", timespec="seconds")
    except (KeyError, TypeError, ValueError):
        return ""
    if start.get("boot_id") and start["boot_id"] == end.get("boot_id"):
        seconds = (end["monotonic_ns"] - start["monotonic_ns"]) // 1_000_000_000
        hours, remainder = divmod(seconds, 3600)
        minutes, seconds = divmod(remainder, 60)
        when += f" · Journal span {hours}h {minutes:02}m {seconds:02}s"
    return when


def report_context(directory, data):
    directory = Path(directory)
    if not (directory / "manifest.json").exists():
        return "", [], []
    files = read_json(_archived_file(directory, "manifest.json"))["files"]
    timing = _timing(_records(directory, files, "campaign-events.jsonl"))
    traces, curves = [], []
    for block in data["blocks"]:
        if block["status"] != "complete" or block["track"] != "client":
            continue
        phase, target = block["phase"], block["target"]
        for scenario in scenarios(phase, "client"):
            label = dict(target=target, phase=phase, scenario=scenario, repetition=block["repetition"])
            sample = block["audit"]["measurements"]["scenarios"][scenario]
            prefix = f"{block['id']}/{target}-measure-"
            if "motion" in sample:
                events = _records(directory, files, prefix + scenario + "-motion.jsonl")
                if events:
                    traces.append(dict(label, intervals=_intervals(events, sample["motion"])))
            if "input" in sample:
                stem = prefix + ("" if scenario == "neutral" else scenario + "-") + "input"
                events = _records(directory, files, stem + ".jsonl")
                injections = _evidence(directory, files, stem + ".injections.json")
                if events and injections:
                    points = _percentiles(events, decode_json(injections), sample["input"])
                    if points:
                        curves.append(dict(label, percentiles=points))
    return timing, traces, curves
