# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Read the small part of an audited P5 export needed for timeline plots."""

from contextlib import ExitStack
from datetime import datetime
import hashlib
import os
from pathlib import Path
import stat
from statistics import quantiles

from . import BenchError
from .archive import decode_json, read_json
from .campaign import _archived_file
from .diagnostics import distribution
from .measurements import INPUT_SAMPLES, INPUT_WARMUP, ORDERED_VERSIONS
from .pixels import PNGRowCache, png_rgb
from .series import MIN_P95_SAMPLES
from .suite import scenarios

# Match pixels.image_bytes and png_rgb when reading from a pinned file descriptor.
_PNG_LIMIT = 64 * 1024 * 1024


def _evidence(directory, files, name, *, limit=None):
    """Only reopen listed inputs. Bind the exact bytes plotted to their digest."""
    if name not in files:
        return None
    path = _archived_file(directory, name)
    # Pin the archive and each validated subdirectory while opening the
    # listed file. A replacement link must not redirect a plot read.
    flags = os.O_RDONLY | os.O_NOFOLLOW
    with ExitStack() as stack:
        parent = os.open(directory, os.O_RDONLY | os.O_DIRECTORY)  # NOSONAR S8707: local operator-selected export, no agent input.
        stack.callback(os.close, parent)
        for part in path.relative_to(directory).parts[:-1]:
            parent = os.open(part, flags | os.O_DIRECTORY, dir_fd=parent)
            stack.callback(os.close, parent)
        fd = os.open(path.name, flags | os.O_NONBLOCK, dir_fd=parent)  # NOSONAR S8707: validated manifest basename under a pinned directory.
        stack.callback(os.close, fd)
        if not stat.S_ISREG(os.fstat(fd).st_mode):
            raise BenchError("Report input must be a regular archive file")
        with os.fdopen(fd, "rb", closefd=False) as stream:
            raw = stream.read(-1 if limit is None else limit + 1)
            if limit is not None and len(raw) > limit:
                raise BenchError("PNG exceeds the evidence size limit")
    if hashlib.sha256(raw).hexdigest() != files[name]:
        raise BenchError("Report input changed after the campaign audit")
    return raw


def _records(directory, files, name):
    raw = _evidence(directory, files, name)
    return [decode_json(line) for line in raw.splitlines()] if raw else []


def refresh_period_ms(data):
    mode = (data.get("resolved_conditions") or {}).get("mode")
    rate = mode.get("refresh_mhz") if isinstance(mode, dict) else None
    return 1e6 / rate if isinstance(rate, (int, float)) and rate > 0 else None


def _latencies(events, injections, sample):
    """Match input_metrics. Return every measured action at both injection bounds, in ns."""
    frames = {r["input_id"]: r["frame"] for r in events if r.get("event") == "commit"}
    stamps = {r["frame"]: r["presentation_ns"] for r in events if r.get("event") == "presented"}
    if len(injections) - INPUT_WARMUP < MIN_P95_SAMPLES:
        return []
    if (sample["warmup_actions"] != INPUT_WARMUP or sample["actions"] != INPUT_SAMPLES
            or len(injections) != INPUT_WARMUP + INPUT_SAMPLES):
        raise BenchError("Input curve differs from the client measurement budget")
    shown = [stamps[frames[i]] for i in range(INPUT_WARMUP + 1, INPUT_WARMUP + INPUT_SAMPLES + 1)]
    bounds = []
    for endpoint, key in (("lower", "after_monotonic_ns"), ("upper", "before_monotonic_ns")):
        values = [max(0, stamp - event[key]) for stamp, event in zip(shown, injections[INPUT_WARMUP:], strict=True)]
        if distribution(values) != sample[f"injection_to_presentation_{endpoint}_ms"]:
            raise BenchError("Input curve disagrees with audited presentation times")
        bounds.append(values)
    return bounds


def _percentiles(bounds):
    """Retain order statistics only up to the p95 budget."""
    # Inclusive quantiles interpolate at (n - 1) * q within each block.
    curves = [[ns / 1e6 for ns in quantiles(values, n=100, method="inclusive")[:95]] for values in bounds]
    return [list(pair) for pair in zip(*curves)]


def _intervals(events, motion):
    shown = [r for r in events if r.get("event") == "presented" and r["frame"] > motion["warmup_frames"]]
    if motion["method"] in ORDERED_VERSIONS:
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
    period = refresh_period_ms(data)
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
                    motion = sample["motion"]
                    traces.append(dict(label, intervals=_intervals(events, motion), presented=motion["presented"],
                                       submitted=motion["submitted"], window=motion.get("window_monotonic_ns")))
            if "input" in sample:
                stem = prefix + ("" if scenario == "neutral" else scenario + "-") + "input"
                events = _records(directory, files, stem + ".jsonl")
                injections = _evidence(directory, files, stem + ".injections.json")
                if events and injections:
                    bounds = _latencies(events, decode_json(injections), sample["input"])
                    if bounds:
                        curve = dict(label, percentiles=_percentiles(bounds), inputs=len(bounds[0]))
                        if period:
                            # The rule already used for long frame intervals.
                            curve["slow"] = [sum(ns > 1.5e6 * period for ns in values) for values in bounds]
                        curves.append(curve)
    return timing, traces, curves


def _edge_depths(metrics, image):
    """Farthest differing pixel from each window edge, by its nearest edge."""
    from .pixels import address_rgb
    width, height, rgb = image
    (ox, oy), (columns, rows) = metrics["origin"], metrics["buffer_size"]
    corner = metrics["excluded_corner_side_pixels"]
    first, last = max(0, -ox), min(columns, width - ox)
    expected = bytearray(3 * (last - first))
    expected[0::3] = bytes(x & 255 for x in range(first, last))
    depths, count, tile = {}, 0, None
    for y in range(max(0, -oy), min(rows, height - oy)):
        # The same coordinate encoding as pixels.pattern_metrics. Whole rows
        # match almost everywhere, so only the others need a pixel scan.
        if metrics.get("row_major"):
            expected[:] = bytes(c for x in range(first, last) for c in address_rgb(y*columns + x))
        else:
            expected[1::3] = bytes([y & 255]) * (last - first)
            if tile != y >> 8:
                tile = y >> 8
                expected[2::3] = bytes(((x >> 8) & 15) * 16 + (tile & 15) for x in range(first, last))
        start = 3 * ((oy + y) * width + ox + first)
        observed = rgb[start:start + len(expected)]
        if observed == expected:
            continue
        for x in range(first, last):
            i = 3 * (x - first)
            if (observed[i:i+3] == expected[i:i+3]
                    or (x < corner or x >= columns - corner) and (y < corner or y >= rows - corner)):
                continue
            count += 1
            depth, side = min((x + 1, "left"), (columns - x, "right"), (y + 1, "top"), (rows - y, "bottom"))
            depths[side] = max(depths.get(side, 0), depth)
    if count != metrics["different_pixels"]:
        raise BenchError("Capture disagrees with the audited count of different pixels")
    return depths


def pixel_edges(directory, data):
    """Locate the differences of each reference pattern in the accepted captures.

    A count alone cannot separate a shadow drawn over the window border from
    wrong content across the window. Key each result by target and scenario.
    """
    directory = Path(directory)
    if not (directory / "manifest.json").exists():
        return {}
    files = read_json(_archived_file(directory, "manifest.json"))["files"]
    cases = [(block["target"], name, block["repetition"], block["id"], sample)
             for block in data["blocks"] if block["phase"] == "scaling" and block["status"] == "complete"
             for name, sample in block["audit"]["measurements"]["scenarios"].items()
             if sample["metrics"].get("scope") == "native-wayland-coordinate-pattern-only"
             and sample["metrics"]["different_pixels"]]
    located, cache = {}, PNGRowCache()
    # Adjacent repetitions of a case share most rows, which the cache reuses.
    for target, name, _, block, sample in sorted(cases, key=lambda case: case[:3]):
        raw = _evidence(directory, files, f"{block}/{sample['image_file']}", limit=_PNG_LIMIT)
        if raw is None:
            raise BenchError("Pattern capture is not listed in the archive")
        metrics = sample["metrics"]
        depths = _edge_depths(metrics, png_rgb(None, raw=raw, row_cache=cache))
        item = located.setdefault((target, name), {"sides": {}, "border": metrics["excluded_corner_side_pixels"]})
        for side, depth in depths.items():
            item["sides"][side] = max(item["sides"].get(side, 0), depth)
    return located
