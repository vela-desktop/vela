# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

"""Point only the disposable updater and verifier copies at the test Cosign."""

import hashlib
from pathlib import Path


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
