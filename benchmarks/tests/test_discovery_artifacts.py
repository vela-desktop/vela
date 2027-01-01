# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Installed target identity without launching a desktop, reporter or updater."""
import gzip
import hashlib
from pathlib import Path
import subprocess
import tempfile
from types import SimpleNamespace
import unittest
from unittest.mock import patch

from vela_bench import BenchError, discovery

REVISION = "ab12345" + "6" * 33
RPM_VERSION = "0.2.0-1.42.gab12345.fc45"


class InstalledArtifacts(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory()
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.report = self.root / "vela-report"
        template = Path(__file__).resolve().parents[2] / "report/vela-report.in"
        self.report.write_text(template.read_text().replace("@PROJECT_VERSION@", "0.2.0")
                               .replace("@VELA_REPORT_COMMIT@", REVISION).replace("@VELA_REPORT_DIRTY@", "false"))
        for name in ("vela-session", "vela-compositor", "vela-shell"):
            binary = self.root / name
            binary.write_text("test-only " + name)
            binary.chmod(0o755)
        (self.root / "vela.desktop").write_text(
            f"[Desktop Entry]\nExec={self.root}/vela-session\nTryExec={self.root}/vela-compositor\n")
        self.files = {str(path): discovery.file_hash(path) for path in self.root.iterdir()}

    def fedora(self, package="vela-git", version=RPM_VERSION, mesa="26.2-1.fc45"):
        def query(manager, flags, names):
            self.assertEqual(manager, "rpm")
            if flags == discovery.QUERY_FLAGS["rpm"]:
                self.assertIn("vela-git", names)
                self.assertIn("vela", names)
                return [f"{package}\t{version}\tx86_64\t0", "package kwin-wayland is not installed",
                        "plasma-workspace\t6.7.1-1.fc45\tx86_64\t1", f"mesa-vulkan-drivers\t{mesa}\tx86_64\t0",
                        f"mesa-vulkan-drivers\t{mesa}\ti686\t0", "kernel-core\t6.4-1\tx86_64\t0",
                        "kernel-core\t6.3-1\tx86_64\t0", "unrelated\t1-1\tx86_64\t0"]
            self.assertEqual(names, [package])
            self.assertIn("FILEDIGESTS", flags[-1])
            return [f"{package}\t{version}\t8\t{path}\t{sha}" for path, sha in self.files.items()]

        with (patch.object(discovery, "query_database", side_effect=query),
              patch.object(discovery.platform, "freedesktop_os_release", return_value={"ID": "fedora"}),
              patch.object(discovery.subprocess, "run", side_effect=AssertionError("unexpected command"))):
            return discovery.discover(session_dir=self.root, sysroot=self.root, procroot=self.root)

    def test_installed_channel_revision_and_runtime_are_separate(self):
        experimental = self.fedora()
        beta = self.fedora("vela", "0.2.0-1.fc45")
        self.assertEqual(experimental["environment"], beta["environment"])
        self.assertNotEqual(experimental["environment"], self.fedora(mesa="26.3-1.fc45")["environment"])
        runtime = experimental["environment"]["packages"]
        self.assertEqual(runtime["versions"]["kernel-core"], ["6.3-1", "6.4-1"])
        self.assertEqual(len(runtime["variants"]["mesa-vulkan-drivers"]), 2)
        for desktop in ("vela", "vela-git", "plasma-workspace", "kwin-wayland", "unrelated"):
            self.assertNotIn(desktop, runtime["versions"])
            self.assertNotIn(desktop, runtime["missing"])
        for inventory, name in ((experimental, "experimental"), (beta, "beta")):
            target = inventory["targets"]["vela"]
            self.assertEqual(target["binary_source_revision"], REVISION)
            self.assertEqual(target["artifact"]["channel"], name)
            self.assertEqual(target["artifact"]["reported_version"], "0.2.0")
            self.assertIsNone(target["artifact"]["build_flags"])
            self.assertFalse(target["artifact"]["dirty"])
            self.assertEqual(target["components"]["vela-shell"]["path"], str(self.root / "vela-shell"))
            verified, errors = discovery.sessions(self.root)
            self.assertEqual(errors, [])
            self.assertEqual(discovery.campaign_targets(verified, inventory), {"vela": target})

    def test_target_package_alone_does_not_establish_a_runtime_inventory(self):
        with patch.object(discovery, "query_database", return_value=["vela\t1.0-1\tx86_64\t0"]):
            packages = discovery.package_inventory({"ID": "fedora"})
        target = discovery.package_subset(packages, discovery.TARGET_PACKAGES["vela"])
        runtime = discovery.package_subset(packages, discovery.RUNTIME_PACKAGES["rpm"])
        self.assertEqual(target["status"], "observed")
        self.assertEqual(runtime["versions"], {})
        self.assertEqual(runtime["status"], "unavailable")
        self.assertFalse(discovery.runtime_packages_observed({"packages": runtime}))
        self.assertFalse(discovery.runtime_packages_observed({"packages": target}))
        self.assertEqual(discovery.runtime_inventory(self.fedora()["environment"]), "partial")
        for manager, packages in (("rpm", ["glibc", "libwayland-client", "qt6-qtbase", "mesa-vulkan-drivers"]),
                                  ("pacman", ["glibc", "wayland", "qt6-base", "nvidia-utils"]),
                                  ("dpkg-query", ["libc6", "libwayland-server0", "libqt6gui6t64", "libgl1-mesa-dri"])):
            with self.subTest(manager=manager):
                versions = {packages[0]: "1"}
                env = {"packages": {"status": "observed", "manager": manager, "versions": versions}}
                self.assertTrue(discovery.runtime_packages_observed(env, historical=True))
                for name in packages[1:]:
                    self.assertFalse(discovery.runtime_packages_observed(env))
                    versions[name] = "2"
                self.assertTrue(discovery.runtime_packages_observed(env))

    def test_overlaid_binary_and_stale_metadata_cannot_claim_package_revision(self):
        original = self.fedora()
        (self.root / "vela-shell").write_text("different local build")
        changed = self.fedora()["targets"]["vela"]
        self.assertEqual(changed["artifact"]["status"], "file-mismatch")
        self.assertIsNone(changed["artifact"]["channel"])
        self.assertIsNone(changed["binary_source_revision"])
        with self.assertRaisesRegex(BenchError, "changed"):
            discovery.campaign_targets(discovery.sessions(self.root)[0], original)

    def test_only_stale_reporter_preserves_fedora_session_package_identity(self):
        installed = self.report.read_text().replace("0.2.0", "0.3.0").replace(REVISION, "3fd7bed1" + "0" * 32)
        self.files[str(self.report)] = hashlib.sha256(installed.encode()).hexdigest()
        self.report.write_text(self.report.read_text().replace(REVISION, "dda6b872"))
        version = "0.3.0-1.413.g3fd7bed1.fc45"
        target = self.fedora(version=version)["targets"]["vela"]
        artifact = target["artifact"]
        self.assertEqual(artifact["session_files"], "matched")
        self.assertEqual(artifact["metadata_status"], "metadata-file-mismatch")
        self.assertEqual(artifact["status"], "metadata-file-mismatch")
        self.assertEqual(artifact["package"], "vela-git")
        self.assertEqual(artifact["version"], version)
        self.assertEqual(artifact["channel"], "experimental")
        self.assertEqual(target["binary_source_revision"], "3fd7bed1")
        self.assertEqual(artifact["revision_source"], "package-version")
        self.assertIsNone(artifact["reported_version"])
        self.assertIsNone(artifact["dirty"])
        self.assertEqual(artifact["metadata"]["source_commit"], "dda6b872")
        self.assertNotEqual(artifact["metadata"]["sha256"], self.files[str(self.report)])
        for component in target["components"].values():
            self.assertEqual(component["sha256"], self.files[component["path"]])

    def test_never_expands_a_package_abbreviation_using_the_checkout(self):
        conflict = self.fedora(version="0.2.0-1.2.gabcdef0.fc45")["targets"]["vela"]
        self.assertEqual(conflict["artifact"]["status"], "conflicting-metadata")
        self.assertIsNone(conflict["binary_source_revision"])
        self.report.write_text("not the installed build template")
        abbreviated = self.fedora()["targets"]["vela"]
        self.assertEqual(abbreviated["binary_source_revision"], "ab12345")
        self.assertIsNone(abbreviated["artifact"]["reported_version"])
        self.assertIsNone(self.fedora(version="0.2.0-1.0.g0000000.fc45")["targets"]["vela"]["binary_source_revision"])

    def test_arch_provider_and_debian_install_status(self):
        for distro, manager, stdout, version in (
                ("arch", "pacman", "vela-git 0.2.0.r3.gab12345-1\n" * 2, "0.2.0.r3.gab12345-1"),
                ("ubuntu", "dpkg-query", "config-files\tvela\t0.1.0\tamd64\n"
                 "installed\tvela-git\t0.2.0+gitab12345\tamd64\n", "0.2.0+gitab12345")):
            with (self.subTest(manager=manager), patch.object(discovery.shutil, "which", return_value="/usr/bin/" + manager),
                  patch.object(discovery.subprocess, "run", return_value=SimpleNamespace(stdout=stdout, returncode=1)) as query):
                result = discovery.package_inventory({"ID": distro})
                self.assertEqual(result["versions"], {"vela-git": version})
                self.assertIn("vela", result["missing"])
                self.assertEqual(query.call_args.args[0][0], "/usr/bin/" + manager)
                self.assertEqual(query.call_args.kwargs["timeout"], 8)
                self.assertNotIn("HOME", query.call_args.kwargs["env"])
        with patch.object(discovery, "query_database", side_effect=subprocess.TimeoutExpired("rpm", 8)):
            self.assertEqual(discovery.package_inventory({"ID_LIKE": "fedora"})["status"], "unavailable")

    def test_arch_and_deb_local_manifests_check_actual_component_bytes(self):
        arch = self.root / "pacman/local/vela-0.2.0-1/mtree"
        arch.parent.mkdir(parents=True)
        with gzip.open(arch, "wt") as stream:
            for path, digest in self.files.items():
                stream.write(f".{path} type=file sha256digest={digest}\n")
        deb = self.root / "dpkg/info/vela.md5sums"
        deb.parent.mkdir(parents=True)
        deb.write_text("".join(f"{hashlib.md5(Path(path).read_bytes(), usedforsecurity=False).hexdigest()}  "
                               f"{path[1:]}\n" for path in self.files))
        descriptor = discovery.sessions(self.root)[0]["vela"]
        for manager in ("pacman", "dpkg-query"):
            manifest = discovery.vela_package_files(manager, "vela", "0.2.0-1", self.root)
            with self.subTest(manager=manager), patch.object(discovery, "vela_package_files", return_value=manifest):
                observed = discovery.artifact_identity("vela", descriptor, {"manager": manager, "versions": {"vela": "0.2.0-1"}})
                self.assertEqual(observed["source_revision"], REVISION)
                manifest[str(self.report)] = "unexpected"
                changed = discovery.artifact_identity("vela", descriptor, {"manager": manager, "versions": {"vela": "0.2.0-1"}})
                self.assertIsNone(changed["source_revision"])
