#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Run one Qt test in a fresh home, including any D-Bus daemon it starts."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile

DIRECTORIES = {
    "HOME": "home",
    "XDG_CONFIG_HOME": "config",
    "XDG_CACHE_HOME": "cache",
    "XDG_DATA_HOME": "data",
    "XDG_STATE_HOME": "state",
    "XDG_CONFIG_DIRS": "config-dirs",
    "XDG_RUNTIME_DIR": "run",
}


def main() -> int:
    # Keep socket paths short even in a deep build tree or with a long TMPDIR.
    with tempfile.TemporaryDirectory(prefix="vela-qt-", dir="/tmp") as root:
        env = os.environ.copy()
        keep = env.pop("VELA_TEST_XDG_KEEP", "").split(",")
        for key, leaf in DIRECTORIES.items():
            if key in keep:
                continue
            path = Path(root) / leaf
            path.mkdir(mode=0o700)
            env[key] = str(path)
        result = subprocess.run(sys.argv[1:], env=env)
        return result.returncode if result.returncode >= 0 else 128 - result.returncode


if __name__ == "__main__":
    sys.exit(main())
