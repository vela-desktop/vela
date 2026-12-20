#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run the offline packaging contracts on four cores of one CI runner."""

from collections import defaultdict
from concurrent.futures import ThreadPoolExecutor, as_completed
from pathlib import Path
import subprocess
import sys
import unittest


def cases(suite):
    for test in suite:
        if isinstance(test, unittest.TestSuite):
            yield from cases(test)
        else:
            yield test


def run_class(directory, names):
    # A fresh interpreter isolates cwd, environment and mocks. Keep the
    # output together so tracebacks from concurrent classes stay readable.
    return subprocess.run([sys.executable, "-m", "unittest", "-v", *names],
                          cwd=directory, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True)


def main():
    directory = Path(__file__).resolve().parents[2] / "packaging/tests"
    loader = unittest.TestLoader()
    suite = loader.discover(str(directory))
    if loader.errors:
        sys.exit("\n".join(loader.errors))
    groups = defaultdict(list)
    seen = set()
    for test in cases(suite):
        name = test.id()
        if name in seen:
            sys.exit(f"Duplicate packaging test: {name}")
        seen.add(name)
        groups[type(test)].append(name)
    if not seen:
        sys.exit("No packaging tests discovered")

    # Start large classes first. test_update alone would dominate a split
    # by module. Each class keeps unittest's fixture lifetime and test order.
    print(f"Running {len(seen)} packaging tests in {len(groups)} classes", flush=True)
    failed = False
    with ThreadPoolExecutor(max_workers=4) as pool:
        jobs = [pool.submit(run_class, directory, names)
                for names in sorted(groups.values(), key=len, reverse=True)]
        for job in as_completed(jobs):
            result = job.result()
            print(result.stdout, flush=True)
            if result.returncode:
                failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
