# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the CI cache boundary without Docker, KVM or a host Nix store."""
import os
from pathlib import Path
import subprocess
import tempfile
import unittest

CI = Path(__file__).resolve().parents[1] / "ci"


class NixCache(unittest.TestCase):
    def setUp(self):
        self.root = Path(self.enterContext(tempfile.TemporaryDirectory()))
        self.cache = self.root / "nix-cache"
        self.output = self.root / "output"
        self.env = {
            "PATH": f"{self.root}:{os.environ['PATH']}", "HOME": str(self.root),
            "RUNNER_TEMP": str(self.root), "GITHUB_OUTPUT": str(self.output),
            "GITHUB_EVENT_NAME": "push", "GITHUB_REF": "refs/heads/main",
            "IMAGE": "image", "CACHE_HIT": "", "CACHE_MISS": "true",
        }
        self.tool("stat", "echo 666")
        self.tool("git", "exit 0")
        self.tool("docker", '''echo "$*"
if [ "${COMPLETE:-yes}" = yes ] && [ -d nix-cache ]; then touch nix-cache/complete; fi
exit "${FAIL:-0}"''')

    def tool(self, name, body):
        path = self.root / name
        path.write_text("#!/bin/sh\nset -eu\n" + body + "\n")
        path.chmod(0o755)

    def invoke(self, script, expected=0, **env):
        self.output.write_text("")
        shell = "bash" if script == "nix-run.sh" else "sh"
        result = subprocess.run([shell, CI / script, self.root], cwd=self.root, env=self.env | env,
                                text=True, capture_output=True, timeout=10)
        self.assertEqual(result.returncode, expected, result.stdout + result.stderr)
        return result.stdout

    def test_only_main_push_can_fill_an_empty_cache_after_success(self):
        for event, ref in (("pull_request", "main"), ("workflow_dispatch", "main"),
                           ("schedule", "main"), ("push", "release/0.3")):
            log = self.invoke("nix-run.sh", GITHUB_EVENT_NAME=event, GITHUB_REF=f"refs/heads/{ref}")
            self.assertNotIn("/cache", log)
            self.assertIn("nix-check.sh", log)
        self.assertNotIn("/cache", self.invoke("nix-run.sh", CACHE_MISS="false"))
        for status, complete in ((1, "yes"), (0, "no"), (0, "yes")):
            log = self.invoke("nix-run.sh", status, FAIL=str(status), COMPLETE=complete)
            self.assertIn("NIX_CACHE_OUT=/cache", log)
            self.assertEqual(self.output.read_text(), "save=true\n" if not status and complete == "yes" else "")
            self.cache.rename(self.root / f"archive-{status}-{complete}")

    def test_exact_hits_are_read_only_and_partial_restores_are_never_saved(self):
        self.cache.mkdir()
        self.assertNotIn("/cache", self.invoke("nix-run.sh"))
        self.assertEqual(self.output.read_text(), "")
        log = self.invoke("nix-run.sh", CACHE_HIT="true", CACHE_MISS="false")
        self.assertIn(":/cache:ro -e NIX_CACHE_IN=/cache", log)
        self.assertEqual(self.output.read_text(), "")

    def test_failed_import_still_checks_the_same_revision_and_propagates_failures(self):
        self.tool("nix", '''echo "$*"
if [ "$1" = copy ]; then exit 1; fi
exit 19''')
        for pin, args in (("", "--no-update-lock-file"), ("github:stable", "--override-input nixpkgs github:stable")):
            log = self.invoke("nix-check.sh", 19, NIXPKGS=pin, NIX_CACHE_IN="/cache")
            self.assertIn("copy --quiet --from file:///cache --all", log)
            self.assertIn("::warning::", log)
            self.assertIn(f"flake check git+file://{self.root}?shallow=1 --print-build-logs {args}", log)

    def test_only_small_signed_roots_and_bounded_dependencies_are_saved(self):
        self.cache.mkdir()
        self.tool("nix", '''case "$*" in
    "flake check "*) exit 0 ;;
    "path-info --all --sigs")
        echo "/vela local"
        for path in /unit /huge /desktop; do echo "$path cache.nixos.org-1:abc"; done ;;
    "path-info --stdin --size --closure-size")
        cat > signed
        echo "/unit 1024 4096"
        echo "/huge 9000000 9000000"
        echo "/desktop 100 900000000" ;;
    "path-info --stdin --recursive --size --closure-size")
        cat > roots
        echo "/over 170000000 180000000"
        echo "/shared 120000000 120000000"
        echo "/unit 1024 4096" ;;
    "copy --quiet --stdin --no-recursive --to "*)
        cat > selected
        exit "${FAIL:-0}" ;;
    *) exit 99 ;;
esac''')
        self.invoke("nix-check.sh", NIX_CACHE_OUT=str(self.cache), FAIL="1")
        self.assertFalse((self.cache / "complete").exists())
        self.tool("du", 'echo "257"')
        self.invoke("nix-check.sh", NIX_CACHE_OUT=str(self.cache))
        self.assertFalse((self.cache / "complete").exists())
        (self.root / "du").unlink()
        self.invoke("nix-check.sh", NIX_CACHE_OUT=str(self.cache))
        self.assertTrue((self.cache / "complete").exists())
        self.assertEqual((self.root / "signed").read_text(), "/unit\n/huge\n/desktop\n")
        self.assertEqual((self.root / "roots").read_text(), "/unit\n")
        self.assertEqual((self.root / "selected").read_text(), "/unit\n/shared\n")
