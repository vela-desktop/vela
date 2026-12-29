#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Balance clang-tidy by measured file cost, keeping the lane database authoritative.

Refresh the estimates from a successful Static Analysis run:
  gh run download RUN --pattern 'static-analysis-*-logs-*' --dir REPORTS
  python3 scripts/ci-tidy.py update REPORTS
"""
import argparse
from collections import Counter
import json
from pathlib import Path
import re
import shlex

ROOT = Path(__file__).resolve().parents[1]
COSTS = ROOT / "scripts/ci-tidy-costs.json"
SHARDS = 3


def partition(files: set[str], measured: dict[str, int], count: int) -> list[list[str]]:
    """Longest processing time first. Break ties by source path, then shard number."""
    # Use the upper quartile of current files for new or renamed sources.
    known = sorted(measured[name] for name in files if name in measured)
    fallback = known[3 * len(known) // 4] if known else 1
    costs = {name: measured.get(name, fallback) for name in files}
    parts = [[] for _ in range(count)]
    loads = [0] * count
    for name in sorted(files, key=lambda name: (-costs[name], name)):
        index = loads.index(min(loads))
        parts[index].append(name)
        loads[index] += costs[name]
    return parts


def prepare(out: Path, lane: str, shard: str) -> None:
    index, count = map(int, shard.split("/"))
    entries = json.loads((out / "compile_commands.json").read_text())
    paths = [Path(e["directory"], e["file"]).resolve().relative_to(ROOT).as_posix() for e in entries]
    files = set(paths)
    if not 1 <= index <= count <= len(files):
        raise SystemExit(f"invalid clang-tidy shard {shard} for {len(files)} files")
    (out / "files-cpp.txt").write_text("".join(f"{ROOT / f}\n" for f in sorted(files) if not f.endswith(".c")))
    if count == 1:
        # The cppcheck runner supplies the independent full-lane manifest.
        mine = files
        manifest = "tidy-lane.json"
    else:
        costs = json.loads(COSTS.read_text())[lane]
        mine = set(partition(files, costs, count)[index - 1])
        manifest = f"tidy-{index}.json"

    tidy = out / "tidy"
    tidy.mkdir(exist_ok=True)
    (tidy / "compile_commands.json").write_text(json.dumps(
        [e for e, name in zip(entries, paths, strict=True) if name in mine], indent=1) + "\n")
    (out / manifest).write_text(json.dumps(sorted(mine)) + "\n")
    print(f"clang-tidy shard {shard}: {len(mine)} of {len(files)} files")


def check(logs: Path) -> None:
    expected = Counter(json.loads((logs / "tidy-lane.json").read_text()))
    actual = Counter()
    for i in range(1, SHARDS + 1):
        planned = json.loads((logs / f"tidy-{i}.json").read_text())
        analysed = measure(logs / f"clang-tidy-{i}.log")
        if sorted(analysed) != sorted(planned):
            raise SystemExit(f"clang-tidy: shard {i} did not analyse exactly its assigned files")
        actual.update(analysed.keys())
    if actual != expected:
        raise SystemExit(f"clang-tidy: missing {expected - actual}, extra or repeated {actual - expected}")
    print(f"clang-tidy covered all {len(expected)} files exactly once")


def measure(log: Path) -> dict[str, int]:
    """Read run-clang-tidy's [index/count][seconds] lines. Store integer tenths."""
    source = Path((log.parent / "source.txt").read_text().strip())
    costs = {}
    count = 0
    for line in log.read_text().splitlines():
        match = re.match(r"^\[\s*\d+/(\d+)\]\[(\d+)\.(\d)s\] (.+)$", line)
        if match:
            count = int(match[1])
            name = Path(shlex.split(match[4])[-1]).relative_to(source).as_posix()
            if name in costs:
                raise SystemExit(f"{log}: repeated clang-tidy result for {name}")
            costs[name] = max(1, 10 * int(match[2]) + int(match[3]))
    if not count or len(costs) != count:
        raise SystemExit(f"{log}: incomplete clang-tidy timings")
    return costs


def update(reports: Path) -> None:
    costs = {}
    for lane in ("native", "qt"):
        costs[lane] = {}
        for i in range(1, SHARDS + 1):
            logs = list(reports.glob(f"static-analysis-{lane}-logs-*/clang-tidy-{i}.log"))
            if len(logs) != 1:
                raise SystemExit(f"{reports}: expected one {lane} clang-tidy log for shard {i}, got {len(logs)}")
            log = logs[0]
            measured = measure(log)
            if costs[lane].keys() & measured.keys():
                raise SystemExit(f"{log}: source already measured in another shard")
            costs[lane].update(measured)
    COSTS.write_text(json.dumps(costs, indent=2, sort_keys=True) + "\n")


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="action", required=True)
    split = commands.add_parser("prepare")
    split.add_argument("out", type=Path)
    split.add_argument("lane", choices=("native", "qt"))
    split.add_argument("shard")
    commands.add_parser("check").add_argument("logs", type=Path)
    commands.add_parser("update").add_argument("reports", type=Path)
    args = parser.parse_args()
    if args.action == "prepare":
        prepare(args.out, args.lane, args.shard)
    elif args.action == "check":
        check(args.logs)
    else:
        update(args.reports)
