"""Fast unit tests for the policy enforced after Sigstore verification."""
from __future__ import annotations

import base64
import hashlib
import importlib.util
import json
import os
import stat
from pathlib import Path
import subprocess
import tempfile
import unittest
from unittest.mock import patch

MODULE = Path(__file__).resolve().parents[1] / "verify-attestation.py"
spec = importlib.util.spec_from_file_location("vela_verification", MODULE)
assert spec and spec.loader
verification = importlib.util.module_from_spec(spec)
spec.loader.exec_module(verification)


def bundle(digest: str, runner: str = "github-hosted") -> dict:
    statement = {
        "predicateType": "https://slsa.dev/provenance/v1",
        "subject": [{"name": "vela-git", "digest": {"sha256": digest}}],
        "predicate": {"buildDefinition": {"internalParameters": {
            "github": {"runner_environment": runner}}}},
    }
    return {"dsseEnvelope": {
        "payload": base64.b64encode(json.dumps(statement).encode()).decode(),
        "payloadType": "application/vnd.in-toto+json",
    }}


class SystemCosignTests(unittest.TestCase):
    def setUp(self):
        self.local = Path("/usr/local/bin/cosign")
        self.enterContext(patch.object(Path, "is_file", lambda path: path == self.local))
        self.enterContext(patch.object(Path, "resolve", lambda path, **kw: path))
        self.enterContext(patch.object(os, "access", return_value=True))

    def test_system_local_installation_works_without_path(self):
        with patch.dict(os.environ, PATH="/usr/bin"), \
                patch.object(Path, "stat", return_value=os.stat_result((0o755,) + (0,) * 9)):
            self.assertEqual(verification.system_cosign(), str(self.local))

    def test_reject_user_owned_executable_and_writable_parent(self):
        for unsafe, uid, mode in [(self.local, 1000, 0o755), (self.local.parent, 0, 0o775)]:
            def metadata(path):
                owner, permissions = (uid, mode) if path == unsafe else (0, 0o755)
                return os.stat_result((permissions, 0, 0, 0, owner, 0, 0, 0, 0, 0))

            with self.subTest(unsafe=unsafe), patch.object(Path, "stat", metadata), \
                    self.assertRaisesRegex(ValueError, "root-owned cosign"):
                verification.system_cosign()


class VerificationTests(unittest.TestCase):
    def setUp(self):
        self.directory = tempfile.TemporaryDirectory()
        self.addCleanup(self.directory.cleanup)
        previous_cwd = Path.cwd()
        os.chdir(self.directory.name)
        self.addCleanup(os.chdir, previous_cwd)
        self.package = Path(self.directory.name) / "vela-git.rpm"
        self.package.write_bytes(b"test binary content")
        self.digest = hashlib.sha256(self.package.read_bytes()).hexdigest()
        self.size = self.package.stat().st_size
        self.commit = "a" * 40
        self.enterContext(patch.object(verification, "STAGING_ROOT", Path(self.directory.name)))
        self.enterContext(patch.object(verification, "system_cosign", return_value="cosign"))

    def test_install_uses_the_same_private_inode_as_cosign(self):
        original = self.package.read_bytes()
        for manager, suffix in [(["pacman", "-U"], ".pkg.tar.zst"),
                                (["dnf", "install", "-y"], ".rpm"),
                                (["dnf", "reinstall", "-y"], ".rpm"),
                                (["apt-get", "install", "-y"], ".deb"),
                                (["apt-get", "install", "-y", "--reinstall"], ".deb"),
                                (["apt-get", "install", "-y", "--allow-downgrades"], ".deb"),
                                (["apt-get", "install", "-y", "--allow-downgrades", "--reinstall"], ".deb")]:
            self.package.write_bytes(original)
            verified = []

            def check(command, **kwargs):
                path = Path(command[-1])
                self.assertTrue(path.name.endswith(suffix))
                self.assertEqual(stat.S_IMODE(path.parent.stat().st_mode), 0o700)
                self.assertNotEqual(path, self.package)
                self.assertEqual(path.read_bytes(), original)
                identity = (path, path.stat().st_dev, path.stat().st_ino)
                if command[0] == "cosign":
                    self.assertEqual(kwargs["stdin"], subprocess.DEVNULL)
                    self.assertIn("vela-desktop/vela", command)
                    self.assertIn(self.commit, command)
                    self.assertIn("refs/tags/v0.2.0", command)
                    verified.append(identity)
                    self.package.write_bytes(b"changed cache")
                else:
                    self.assertIsNone(kwargs.get("stdin"), "inherit the original confirmation stream")
                    self.assertEqual(Path.cwd(), Path("/"))
                    self.assertEqual(command[:-1], manager)
                    self.assertEqual(verified, [identity])

            with self.subTest(manager=manager), \
                 patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
                 patch.object(verification.subprocess, "run", side_effect=check) as run:
                verification.install_snapshot(Path(self.package.name), manager, self.digest, self.size,
                                              self.commit, "release", "v0.2.0", os.getuid(), os.getgid())
                self.assertEqual(run.call_count, 2)
                self.assertFalse(verified[0][0].parent.exists())

    def test_changed_download_or_invalid_manager_stops_before_verification(self):
        with patch.object(verification, "verify_snapshot") as verify, \
             patch.object(verification.subprocess, "run") as run:
            for manager, digest, size in [(["pacman", "-U"], "0" * 64, self.size),
                                          (["pacman", "-U"], self.digest, self.size - 1),
                                          (["pacman", "-U"], self.digest, self.size + 1),
                                          (["dnf", "remove"], self.digest, self.size)]:
                with self.assertRaises(ValueError):
                    verification.install_snapshot(Path(self.package.name), manager, digest, size, self.commit,
                                                  "workflow", None, os.getuid(), os.getgid())
            verify.assert_not_called()
            run.assert_not_called()

    def test_install_rechecks_provenance_and_cleans_up_on_rejection(self):
        with patch.object(verification, "verify_snapshot", side_effect=ValueError("rejected")) as verify, \
             patch.object(verification.subprocess, "run") as run, self.assertRaisesRegex(ValueError, "rejected"):
            verification.install_snapshot(Path(self.package.name), ["dnf", "reinstall", "-y"], self.digest, self.size,
                                          self.commit, "workflow", None, os.getuid(), os.getgid())
        path, *policy = verify.call_args.args
        self.assertEqual(policy, [self.digest, "vela-desktop/vela", self.commit, "workflow", None])
        self.assertFalse(path.parent.exists())
        run.assert_not_called()

    def test_cache_reader_rejects_fifo_and_symlink_without_blocking(self):
        fifo = self.package.with_name("fifo")
        os.mkfifo(fifo)
        link = self.package.with_name("link")
        link.symlink_to(self.package)
        for path in (fifo, link):
            with self.subTest(path=path), self.assertRaisesRegex(ValueError, "cannot read"), \
                 verification.cached_package(Path(path.name), os.getuid(), os.getgid()) as stream:
                stream.read()

    def test_install_rejects_paths_outside_the_cache_and_extra_arguments(self):
        manager = ["pacman", "-U"]
        name = Path(self.package.name)
        with patch.object(verification, "verify_snapshot") as verify, \
                patch.object(verification.subprocess, "run") as run:
            for path, command in [(self.package, manager), (Path("..") / name, manager),
                                  (Path("subdir") / name, manager), (name, manager + ["other.rpm"])]:
                with self.subTest(path=path, command=command), self.assertRaisesRegex(ValueError, "invalid installation"):
                    verification.install_snapshot(path, command, self.digest, self.size, self.commit,
                                                  "workflow", None, os.getuid(), os.getgid())
            verify.assert_not_called()
            run.assert_not_called()

    def test_curl_does_not_follow_redirects(self):
        url = f"https://api.github.com/repos/vela-desktop/vela/attestations/sha256:{self.digest}"
        with patch.object(verification.subprocess, "check_output", return_value=b"{}") as output:
            verification.curl(url)
        command = output.call_args.args[0]
        self.assertEqual(command[0], "curl")
        self.assertIn("-fsS", command)
        self.assertNotIn("-L", command)
        self.assertNotIn("--location", command)
        self.assertEqual(command[-1], url)

    def test_redirect_body_cannot_reach_cosign(self):
        url = "https://api.github.com/redirected-bundle"
        with patch.object(verification, "bundle_candidates", return_value=[url]), \
             patch.object(verification.subprocess, "check_output",
                          return_value=b"<html>redirect</html>") as download, \
             patch.object(verification.subprocess, "run") as run:
            with self.assertRaisesRegex(ValueError, "none of the Sigstore attestations passed"):
                verification.verify(self.package, "vela-desktop/vela", self.commit, "release")
        self.assertNotIn("-L", download.call_args.args[0])
        run.assert_not_called()

    def test_valid_main_attestation_pins_workflow_and_commit(self):
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run") as run:
            verification.verify(self.package, "vela-desktop/vela", self.commit, "release")
        args = run.call_args.args[0]
        self.assertIn("--certificate-identity", args)
        self.assertIn("https://github.com/vela-desktop/vela/.github/workflows/build.yml@refs/heads/main", args)
        self.assertEqual(args[args.index("--certificate-github-workflow-sha") + 1], self.commit)
        self.assertIn("--certificate-github-workflow-trigger", args)

    def test_package_outside_working_directory_is_rejected_before_network(self):
        inside = Path(self.directory.name) / "allowed"
        inside.mkdir()
        os.chdir(inside)
        link = inside / "escape.rpm"
        link.symlink_to(self.package)
        for package in (self.package, Path("../vela-git.rpm"), link):
            with self.subTest(package=package), \
                 patch.object(verification, "bundle_candidates") as network, \
                 self.assertRaisesRegex(ValueError, "inside the current working directory"):
                verification.verify(package, "vela-desktop/vela", self.commit, "release")
            network.assert_not_called()

    def test_fifo_is_rejected_without_blocking_or_starting_cosign(self):
        fifo = Path(self.directory.name) / "fifo.rpm"
        os.mkfifo(fifo)
        with patch.object(verification, "bundle_candidates") as network, \
             self.assertRaisesRegex(ValueError, "regular file"):
            verification.verify(fifo, "vela-desktop/vela", self.commit, "release")
        network.assert_not_called()

    def test_cosign_uses_fixed_snapshot_and_rejects_changes_to_the_original(self):
        original = self.package.read_bytes()
        dangerous = self.package.with_name("--output=unexpected.rpm")
        self.package.rename(dangerous)

        def check_snapshot(command, **kwargs):
            self.assertEqual(command[-2], "--")
            snapshot = Path(command[-1])
            self.assertEqual(snapshot.name, "package.bin")
            self.assertNotEqual(snapshot, dangerous)
            dangerous.write_bytes(b"changed after hashing")
            self.assertEqual(snapshot.read_bytes(), original)
            self.assertEqual(stat.S_IMODE(snapshot.parent.stat().st_mode), 0o700)

        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run", side_effect=check_snapshot):
            with self.assertRaisesRegex(ValueError, "package changed"):
                verification.verify(dangerous, "vela-desktop/vela", self.commit, "release")

    def test_option_like_filename_is_verified_without_becoming_an_option(self):
        dangerous = self.package.with_name("--output=unexpected.rpm")
        self.package.rename(dangerous)
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run") as run:
            verification.verify(dangerous, "vela-desktop/vela", self.commit, "release")
        self.assertEqual(run.call_args.args[0][-2], "--")
        self.assertEqual(Path(run.call_args.args[0][-1]).name, "package.bin")

    def test_replacing_download_path_during_verification_is_rejected(self):
        def replace_package(command, **kwargs):
            replacement = self.package.with_name("replacement.rpm")
            replacement.write_bytes(self.package.read_bytes())
            replacement.replace(self.package)

        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run", side_effect=replace_package):
            with self.assertRaisesRegex(ValueError, "package changed"):
                verification.verify(self.package, "vela-desktop/vela", self.commit, "release")

    def test_unchanged_in_directory_symlink_can_be_verified(self):
        selected = self.package.with_name("selected.rpm")
        selected.symlink_to(self.package.name)
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run"):
            verification.verify(selected, "vela-desktop/vela", self.commit, "release")

    def test_retargeting_original_symlink_during_verification_is_rejected(self):
        selected = self.package.with_name("selected.rpm")
        selected.symlink_to(self.package.name)
        other = self.package.with_name("other.rpm")
        other.write_bytes(b"different package")

        def retarget_selected(command, **kwargs):
            selected.unlink()
            selected.symlink_to(other.name)

        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run", side_effect=retarget_selected):
            with self.assertRaisesRegex(ValueError, "package changed"):
                verification.verify(selected, "vela-desktop/vela", self.commit, "release")
        self.assertEqual(hashlib.sha256(self.package.read_bytes()).hexdigest(), self.digest)

    def test_replacing_original_symlink_with_same_target_is_also_rejected(self):
        selected = self.package.with_name("selected.rpm")
        selected.symlink_to(self.package.name)

        def replace_selected(command, **kwargs):
            replacement = self.package.with_name("replacement-link.rpm")
            replacement.symlink_to(self.package.name)
            replacement.replace(selected)

        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run", side_effect=replace_selected):
            with self.assertRaisesRegex(ValueError, "package pathname changed"):
                verification.verify(selected, "vela-desktop/vela", self.commit, "release")

    def test_beta_release_identity_pins_exact_tag_and_commit(self):
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run") as run:
            verification.verify(self.package, "vela-desktop/vela",
                                self.commit, "release", "v0.1.0")
        args = run.call_args.args[0]
        self.assertIn("https://github.com/vela-desktop/vela/.github/workflows/build.yml@refs/tags/v0.1.0", args)
        self.assertEqual(args[args.index("--type") + 1], "slsaprovenance1")
        self.assertEqual(args[args.index("--certificate-github-workflow-ref") + 1],
                         "refs/tags/v0.1.0")
        self.assertEqual(args[args.index("--certificate-github-workflow-sha") + 1], self.commit)

    def test_beta_ubuntu_release_uses_called_workflow_identity(self):
        deb = self.package.with_name("vela_0.1.0_amd64.deb")
        deb.write_bytes(self.package.read_bytes())
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run") as run:
            verification.verify(deb, "vela-desktop/vela", self.commit,
                                "release", "v0.1.0")
        args = run.call_args.args[0]
        self.assertIn("https://github.com/vela-desktop/vela/.github/workflows/ubuntu.yml@refs/tags/v0.1.0", args)
        self.assertEqual(args[args.index("--certificate-github-workflow-ref") + 1],
                         "refs/tags/v0.1.0")

    def test_invalid_beta_release_tag_is_rejected(self):
        with self.assertRaisesRegex(ValueError, "invalid Beta release tag"):
            verification.verify(self.package, "vela-desktop/vela",
                                self.commit, "release", "v0.1.0-beta.1")

    def test_self_hosted_runner_is_rejected(self):
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest, "self-hosted")]), \
             patch.object(verification.subprocess, "run"):
            with self.assertRaisesRegex(ValueError, "non-GitHub-hosted"):
                verification.verify(self.package, "vela-desktop/vela", self.commit, "release")

    def test_digest_does_not_match_signed_statement(self):
        with patch.object(verification, "bundle_candidates", return_value=[bundle("f" * 64)]), \
             patch.object(verification.subprocess, "run"):
            with self.assertRaisesRegex(ValueError, "none of the Sigstore attestations passed"):
                verification.verify(self.package, "vela-desktop/vela", self.commit, "release")

    def test_cosign_rejection_is_fail_closed(self):
        rejection = subprocess.CalledProcessError(1, "cosign", stderr=b"invalid signature")
        with patch.object(verification, "bundle_candidates", return_value=[bundle(self.digest)]), \
             patch.object(verification.subprocess, "run", side_effect=rejection):
            with self.assertRaisesRegex(ValueError, "invalid signature"):
                verification.verify(self.package, "vela-desktop/vela", self.commit, "release")

    def test_missing_or_nonstandard_signed_runner_is_rejected(self):
        evidence = bundle(self.digest)
        decoded = json.loads(base64.b64decode(evidence["dsseEnvelope"]["payload"]))
        del decoded["predicate"]["buildDefinition"]["internalParameters"]["github"]["runner_environment"]
        evidence["dsseEnvelope"]["payload"] = base64.b64encode(json.dumps(decoded).encode()).decode()
        with patch.object(verification, "bundle_candidates", return_value=[evidence]), \
             patch.object(verification.subprocess, "run"):
            with self.assertRaisesRegex(ValueError, "runner environment"):
                verification.verify(self.package, "vela-desktop/vela", self.commit, "release")


if __name__ == "__main__":
    unittest.main()
