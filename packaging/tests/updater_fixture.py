# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

"""Point only the disposable updater copies at the test Cosign and CPU."""

import hashlib
from pathlib import Path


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
