#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Check that the ordinary build exercises the assertions omitted by instrumentation."""

import argparse
from pathlib import Path
import re
import sys
import xml.etree.ElementTree as ET

# Pin the individual GoogleTest cases. A suite with a missing case still passes.
SECRETS = {
    "polkit.Secret.TheWatchSeesAFreedCopy",
    "polkit.Secret.WipedStringLeavesNothing",
    "polkit.Secret.EncodedResponseLeavesNothing",
    "polkit.Secret.LineBufferGrowingLeavesNothing",
    "polkit.Secret.LineBufferLeavesNoTailBehind",
    "polkit.Secret.AgentLeavesNothingOfTheResponse",
}
NEW = "alloc.new-handler"
DAMAGE = "compositor.damage-fallback"
RESOURCES = "compositor.ProcessResources.CountsDescriptorsAndReturnsToBaseline"
# These depend on a mounted squashfs and an optional program in the runner.
ENVIRONMENT = {"caller.Sandbox.BaseSnapSquashfsRoot", "terminal.Terminal.LauncherReceivesOriginalProfileAndArguments"}


def check(mode, reports, lane=None):
    cases = {}
    errors = []
    for report in reports:
        for case in ET.parse(report).findall("testcase"):
            name = case.attrib["name"]
            if name in cases:
                errors.append(f"{name}: duplicate test")
            cases[name] = case
    if not cases:
        return ["empty test report"]

    required = SECRETS | {NEW, DAMAGE, RESOURCES, "alloc.helpers"}
    allowed = set()
    if mode == "memcheck":
        if lane != "native":
            # With --split, the notifications runner owns all Shell programs.
            required = {"shell-searchresults"} if lane == "notifications" else set()
        else:
            allowed = SECRETS | {NEW, DAMAGE}
            print("Memcheck replaces new/delete and malloc. The normal build checks these and the nofile limit.")
    else:
        required.add("settings-preferences")
        if mode == "sanitizers":
            required.remove(DAMAGE)  # Its malloc replacement conflicts with ASan.
            allowed.add(NEW)
            print("ASan intercepts operator new, omits damage-fallback and skips alloc.helpers' address-space limit.")

    for name in sorted(required - cases.keys()):
        errors.append(f"{name}: missing test")
    for name, case in cases.items():
        skipped = case.find("skipped") is not None
        if skipped and case.get("status") != "notrun" and (mode == "memcheck" or name in required):
            errors.append(f"{name}: inconsistent skip result")
        if name in required and (case.find("failure") is not None or case.find("error") is not None
                                 or (not skipped and case.get("status") != "run")):
            errors.append(f"{name}: did not pass")
        elif mode == "memcheck" and not skipped and case.get("status") in {"notrun", "disabled"}:
            errors.append(f"{name}: disabled or missing skip result")
        if skipped:
            if mode == "memcheck" or name in required:
                print(f"{mode}: skipped {name}")
            if name not in allowed and (name in required or (mode == "memcheck" and name not in ENVIRONMENT)):
                errors.append(f"{name}: unexpected skip")
        # A QSKIP inside a Qt executable does not skip the CTest test.
        output = case.findtext("system-out", "")
        if mode == "memcheck":
            for subcase in re.findall(r"^SKIP\s*:\s*(.+)", output, re.MULTILINE):
                print(f"{mode}: {name} skipped {subcase}")
        if mode != "memcheck" and name == "settings-preferences":
            if not re.search(r"^PASS\s*:\s*PreferencesTest::brokenFolderOpener\(\)", output, re.MULTILINE):
                errors.append(f"{name}: brokenFolderOpener did not pass")
    return errors


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("normal", "sanitizers", "memcheck"))
    parser.add_argument("reports", type=Path, nargs="+")
    parser.add_argument("--lane", choices=("native", "qt", "notifications"))
    args = parser.parse_args()
    if (args.mode == "memcheck") != bool(args.lane):
        parser.error("--lane is required only with memcheck")
    errors = check(args.mode, args.reports, args.lane)
    for error in errors:
        print(f"error: {error}", file=sys.stderr)
    return int(bool(errors))


if __name__ == "__main__":
    sys.exit(main())
