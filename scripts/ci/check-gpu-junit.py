# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

import os
import sys
import xml.etree.ElementTree as ET

cases = list(ET.parse(sys.argv[1]).iter("testcase"))
skipped = [case.attrib.get("name", "<unnamed>")
           for case in cases if case.find("skipped") is not None]
if not cases:
    print("::error::No GPU tests were executed")
    sys.exit(1)

names = {case.attrib.get("name", "") for case in cases}
missing = [name for name in ("sharpness", "sharpness-cpu")
           if name not in names]
has_functional = any(name.startswith("functional-") for name in names)
if not has_functional:
    missing.append("functional-*")
# test_filter applies only to functional-* entries: on sharpness
# alone it would be ignored, and the run would pass without it.
if os.environ["TEST_FILTER"] and not has_functional:
    print("::error::test_filter selected no functional test: tests must pick a functional-* entry")
    sys.exit(1)
# A partial run, asked for by name, needs only what it selected.
if missing and os.environ["PARTIAL"] != "true":
    print("::error::Required GPU suites missing: " + ", ".join(missing))
    sys.exit(1)
if skipped:
    print("::error::GPU tests skipped: " + ", ".join(skipped))
    sys.exit(1)
print(f"All {len(cases)} GPU CTest entries were executed (none skipped).")
