#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reject direct private Qt imports in the given linked ELF targets."""

import argparse
import re
import subprocess
import sys

# Several generated QML helpers carry the ordinary Qt_6 symbol version.
# llvm-nm can leave versioned names mangled even with -C.
AOT = re.compile(r"QQmlPrivate::AOT|11QQmlPrivate\d+AOT")
FORBIDDEN = re.compile(
    r"@Qt_6(?:\.\d+)*_PRIVATE_API|QNativeInterface::Private::|16QNativeInterface7Private"
)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--nm", default="nm")
    parser.add_argument("--qml-only", action="store_true", help="check only generated QML AOT helpers")
    parser.add_argument("binaries", nargs="+")
    args = parser.parse_args()
    failed = False
    for binary in args.binaries:
        result = subprocess.run([args.nm, "-D", "-C", "-u", binary], capture_output=True, text=True)
        if result.returncode or not result.stdout.strip():
            print(f"{binary}: cannot read dynamic imports: {result.stderr.strip()}", file=sys.stderr)
            failed = True
            continue
        for line in result.stdout.splitlines():
            if AOT.search(line) or (not args.qml_only and FORBIDDEN.search(line)):
                print(f"{binary}: {line.strip()}", file=sys.stderr)
                failed = True
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
