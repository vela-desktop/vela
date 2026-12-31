#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Account for Vela suppressions in CTest Memcheck's per-test JUnit output."""

import argparse
from collections import Counter
import json
import re
import sys
from pathlib import Path
import xml.etree.ElementTree as ET


# Counts are Valgrind loss records, not blocks. Bound each process so a
# change in how many children a test starts cannot mask an extra leak.
PER_PROCESS_LIMITS = {
    "glib-thread-default-contexts-in-tls": 1,
    "glibc-search-scopes-queued-at-exit": 1,
    "librsvg-servo-arc-interior-pointers": 4,
}


def parse_log(log):
    # -s repeats ERROR SUMMARY. Compare the last value for each process
    # with all records, including Valgrind's own default suppressions.
    parents = set(re.findall(r"==(\d+)== Memcheck, a memory error detector", log))
    # Forked children have no banner. A child can emit warnings before
    # exec without a summary. Any other diagnostic can be part of a
    # truncated error report, even before the heap summary starts.
    reporting = {pid for pid, message in re.findall(r"==(\d+)==[ \t]*(\S.*)", log)
                 if not message.startswith("Warning:")}
    errors, reported = {}, {}
    for pid, found, suppressed in re.findall(
            r"==(\d+)== ERROR SUMMARY: ([\d,]+) errors from [\d,]+ contexts \(suppressed: ([\d,]+) from [\d,]+\)", log):
        errors[pid] = int(found.replace(",", ""))
        reported[pid] = int(suppressed.replace(",", ""))
    if not parents:
        raise ValueError("missing Memcheck log")
    missing = (parents | reporting) - errors.keys()
    if missing:
        raise ValueError(f"missing Memcheck summary for {', '.join('PID ' + pid for pid in sorted(missing))}")
    actual = Counter()
    counts = Counter()
    for line in log.splitlines():
        if "used_suppression:" in line:
            # A path may contain spaces and colons. Split off Valgrind's
            # optional byte count before looking for the final line number.
            match = re.match(r"--(\d+)-- used_suppression:\s+([\d,]+)\s+(\S+)\s+", line)
            location = line[match.end():].partition(" suppressed: ")[0] if match else ""
            path, _, lineno = location.rpartition(":")
            if not match or not path or not lineno.isdecimal():
                raise ValueError(f"unrecognised suppression record: {line}")
            pid, number, rule = match.groups()
            count = int(number.replace(",", ""))
            actual[pid] += count
            if Path(path).name == "valgrind.supp":
                counts[pid, rule] += count
    for pid in actual.keys() | reported.keys():
        if actual[pid] != reported.get(pid):
            raise ValueError(f"PID {pid}: {actual[pid]} suppression uses, summary reports {reported.get(pid)}")
    return counts, parents, errors


def read_case(case):
    try:
        return parse_log(case.findtext("system-out", ""))
    except ValueError as error:
        raise ValueError(f"{case.attrib['name']}: {error}") from error


def report(results, selected, diagnose, allowed):
    cases = ET.parse(results).findall("testcase")
    names = {case.attrib["name"] for case in cases}
    if not cases or len(names) != len(cases) or names != selected:
        raise ValueError(f"missing, extra or duplicate test cases: {sorted(names ^ selected)}")
    unexpected = []
    with results.with_suffix(".tsv").open("w") as out:
        print("test\tparent_pids\tsummary_pids\trule\tuses", file=out)
        for case in cases:
            name = case.attrib["name"]
            records, parents, errors = read_case(case)
            summaries = errors.keys()
            if not diagnose:
                # The test process can return 0 after a child fails.
                unexpected.extend(f"{name}: PID {pid} reported {n} unsuppressed error{'s' if n != 1 else ''}"
                                  for pid, n in errors.items() if n)
            # activateLaunches and activateKeepsTheRowItLaunched each
            # start a detached process. Each helper reports its own PID.
            if diagnose and name == "shell-searchresults" and len(summaries - parents) < 2:
                raise ValueError(f"{name}: missing child diagnostics for one or both launches")
            counts = Counter()
            for (pid, rule), count in records.items():
                # The GLib queue is owned by a live thread in the parent.
                # Only a child can lose that thread's TLS across fork.
                if rule == "glib-thread-default-contexts-in-tls" and pid not in summaries - parents:
                    unexpected.append(f"{name}: {rule} outside a forked child (PID {pid})")
                limit = PER_PROCESS_LIMITS.get(rule)
                if limit is not None and count > limit:
                    unexpected.append(f"{name}: {rule} used {count} times in PID {pid} (limit {limit})")
                counts[rule] += count
            if diagnose and counts:
                raise ValueError(f"{name}: Vela suppression active during diagnosis")
            unexpected.extend(f"{name}: {rule}" for rule in counts if name not in allowed.get(rule, []))
            for rule, count in sorted(counts.items()) or [("-", 0)]:
                print(name, ",".join(sorted(parents)), ",".join(sorted(summaries)), rule, count,
                      sep="\t", file=out)
    if unexpected:
        raise ValueError("unexpected Memcheck findings:\n" + "\n".join(sorted(unexpected)))


def targets(results):
    cases = ET.parse(results).findall("testcase")
    if not cases:
        raise ValueError("no standard Memcheck results")
    for case in cases:
        name = case.attrib["name"]
        records, _, _ = read_case(case)
        if name == "shell-searchresults" or records:
            yield name


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("results", type=Path)
    mode = parser.add_mutually_exclusive_group()
    mode.add_argument("--targets", action="store_true")
    mode.add_argument("--diagnose", action="store_true")
    args = parser.parse_args()
    try:
        if args.targets:
            for name in targets(args.results):
                print(name)
        else:
            allowed = json.loads(Path(__file__).with_name("memcheck-allowlist.json").read_text())
            report(args.results, set(sys.stdin.read().splitlines()), args.diagnose, allowed)
    except (OSError, ValueError, ET.ParseError) as error:
        sys.exit(f"{args.results}: {error}")
