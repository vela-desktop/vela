#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reject private Qt imports in the output of nm -D -C -u on stdin."""

import re
import sys

# Several generated QML helpers carry the ordinary Qt_6 symbol version.
# llvm-nm can leave versioned names mangled even with -C.
AOT = re.compile(r"QQmlPrivate::AOT|11QQmlPrivate\d+AOT")
FORBIDDEN = re.compile(
    r"@Qt_6(?:\.\d+)*_PRIVATE_API|QNativeInterface::Private::|16QNativeInterface7Private"
)


def main():
    seen = False
    failed = False
    for line in sys.stdin:
        if not line.strip():
            continue
        seen = True
        if AOT.search(line) or FORBIDDEN.search(line):
            print(line.strip(), file=sys.stderr)
            failed = True
    if not seen:
        sys.exit("No dynamic imports to check")
    return int(failed)


if __name__ == "__main__":
    sys.exit(main())
