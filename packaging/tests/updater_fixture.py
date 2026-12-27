# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

"""Point only the disposable updater copies at the test Cosign, CPU and logind."""

import hashlib
from pathlib import Path
import time


CPU_V2 = "cx16 lahf_lm popcnt pni sse4_1 sse4_2 ssse3"
CPU_V3 = CPU_V2 + " avx avx2 bmi1 bmi2 f16c fma abm movbe xsave"


def set_cpu(cpuinfo: Path, features: str) -> None:
    cpuinfo.write_text(f"processor : 0\nflags : fpu sse2 {features}\n")


def install_test_cpu_check(root: Path) -> Path:
    """The real preflight in root/session, on a CPU the test chooses instead
    of the host's: x86-64-v3 until set_cpu changes it."""
    cpuinfo = root / "cpuinfo"
    set_cpu(cpuinfo, CPU_V3)
    original = (Path(__file__).resolve().parents[2] / "session/vela-cpu-check").read_text()
    if original.count("${1:-/proc/cpuinfo}") != 1 or original.count("$(uname -m)") != 1:
        raise AssertionError("vela-cpu-check must read /proc/cpuinfo by default")
    (root / "session").mkdir()
    (root / "session/vela-cpu-check").write_text(
        original.replace("${1:-/proc/cpuinfo}", f"${{1:-{cpuinfo}}}").replace("$(uname -m)", "x86_64"))
    return cpuinfo


def install_test_inhibitor(bindir: Path) -> Path:
    """systemd-inhibit without the host's logind. Its log says when the lock
    is taken, with the options, and released."""
    log = bindir / "awake"
    stub = bindir / "systemd-inhibit"
    stub.write_text(f"""#!/bin/sh
# Opened once: the test's directory may be going away at the end.
exec 5>> '{log}'
echo "held $*" >&5
while [ "${{1#--}}" != "$1" ]; do shift; done
"$@" 5>&-
echo released >&5
""")
    stub.chmod(0o755)
    return log


def awake_released(log: Path) -> bool:
    """Whether the only lock taken is released, soon after the updater ends."""
    deadline = time.monotonic() + 10
    while log.read_text().splitlines()[-1] != "released" and time.monotonic() < deadline:
        time.sleep(0.05)
    lines = log.read_text().splitlines()
    return len(lines) == 2 and "--what=idle" in lines[0] and lines[1] == "released"


def install_test_verifier(script: Path, bindir: Path) -> None:
    original = (Path(__file__).resolve().parents[1] / "verify-attestation.py").read_text()
    pin = hashlib.sha256(original.encode()).hexdigest()
    updater = script.read_text()
    if updater.count(pin) != 1:
        raise AssertionError("updater must pin the current verifier")
    # Leave all the signature and package checks in place. The fixture's
    # tools live under a temporary user-owned directory by design.
    entry = 'if __name__ == "__main__":'
    fixture = f"""
COSIGN_PATHS = (Path({str(bindir / "cosign")!r}),)
def root_controlled(path):
    return True
"""
    verifier = original.replace(entry, fixture + entry)
    script.with_name("verify-attestation.py").write_text(verifier)
    script.write_text(updater.replace(pin, hashlib.sha256(verifier.encode()).hexdigest()))
