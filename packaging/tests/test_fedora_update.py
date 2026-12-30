#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Offline Fedora updater contracts using real Git and simulated dnf/rpmbuild."""

from test_update import ROOT, STUB, UpdateFixture
from updater_fixture import set_cpu


class FedoraFixture(UpdateFixture):
    def setUp(self):
        super().setUp()
        tools = self.directory / "bin"
        # Mask any host pacman without reporting the simulated RPM as Arch.
        (tools / "pacman").write_text("#!/bin/sh\nexit 1\n")
        for name in ("rpm", "dnf", "rpmbuild"):
            stub = tools / name
            stub.write_text(STUB)
            stub.chmod(0o755)
        self.env["TEST_FEDORA"] = "1"
        # Base fixture already retargets the disposable updater copy.
        self.os_release.write_text("ID=fedora\n")
        # The source archive version is read from the selected Git commit.
        (self.source / "CMakeLists.txt").write_text("project(vela\n    VERSION 0.1.0\n)\n")
        fedora = self.source / "packaging/fedora"
        fedora.mkdir(parents=True)
        self.spec = fedora / "vela.spec"
        self.spec.write_text((ROOT / "packaging/fedora/vela.spec").read_text())
        self.main = self.commit("add Fedora spec")
        self.git("checkout", "-B", "fix/nvidia", self.main)
        self.spec.write_text(self.spec.read_text() + "\n# branch spec\n")
        self.nvidia = self.commit("test Fedora branch")
        self.git("checkout", "main")


class FedoraUpdates(FedoraFixture):
    def test_selected_branch_spec_is_visible_before_rpmbuild(self):
        result = self.run_update("--branch", "fix/nvidia", "--build")
        self.assertIn("Packaging recipe for fedora at " + self.nvidia, result.stdout)
        self.assertIn("--- packaging/fedora/vela.spec ---", result.stdout)
        self.assertIn("# branch spec", result.stdout)
        self.assertLess(result.stdout.index("# branch spec"),
                        result.stdout.index(":: Building the fedora package"))

    def test_rpm_declares_updater_dependencies(self):
        # The RPM must work when installed directly, not only through the
        # README bootstrap command that already installs these utilities.
        spec = self.spec.read_text()
        required = {
            line.split(":", 1)[1].strip()
            for line in spec.splitlines() if line.startswith("Requires:")
        }
        recommended = {
            line.split(":", 1)[1].strip()
            for line in spec.splitlines() if line.startswith("Recommends:")
        }
        for name in ("git", "curl", "sudo", "util-linux", "rpm", "dnf5"):
            self.assertIn(name, required)
        for name in ("rpm-build", "dnf5-plugins"):
            self.assertIn(name, recommended)

    def test_multiple_runs_select_the_fedora_artifact(self):
        self.env.update(TEST_CI_RUNS="303,202,101",
                        TEST_CI_MISSING_RUNS="303,202",
                        TEST_DOWNLOAD_SHA=self.main[:7])
        self.run_update("--download")
        download = next(c for c in self.calls("gh")
                        if c["args"][:2] == ["run", "download"])
        self.assertEqual(download["args"][2], "101")
        self.assertEqual(
            download["args"][download["args"].index("-n") + 1],
            "vela-fedora-rpm",
        )
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo")[0]["args"][:3], ["dnf", "install", "-y"])

    def test_check_is_read_only(self):
        self.run_update("--check")
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_installed_commit_is_identified_with_rpm(self):
        self.env["TEST_INSTALLED"] = self.main[:7]
        self.run_update("--check", status=1)
        self.run_update()
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_default_jobs_follow_cpus_and_available_memory(self):
        # rpmbuild used every CPU, whatever the available memory.
        self.env["TEST_NPROC"] = "16"
        self.set_available_memory(7 * 1024 * 1024)
        self.run_update("--build")
        self.assertEqual(self.calls("rpmbuild")[0]["jobs"], "5")

    def test_local_build_uses_exact_branch_revision(self):
        self.run_update("--branch", "fix/nvidia", "--build", "--jobs", "2")
        built = self.calls("rpmbuild")
        self.assertEqual(len(built), 1)
        self.assertEqual(built[0]["sha"], self.nvidia)
        self.assertEqual(built[0]["jobs"], "2")
        self.assertIn("Name:           vela-git", built[0]["spec"])
        self.assertEqual(self.calls("sudo")[0]["args"][:2], ["dnf", "builddep"])
        self.assertIn("vela_version 0.1.0", self.calls("sudo")[0]["args"])
        self.assertEqual(self.calls("sudo")[0]["args"][-1].split("/")[-1], "vela.spec")
        self.assertEqual(self.calls("sudo")[1]["args"][:3], ["dnf", "install", "-y"])
        self.assertIn(".g" + self.nvidia[:7] + ".fc44.x86_64.rpm",
                      self.calls("sudo")[1]["args"][-1])
        self.assertEqual(len(list((self.mirror.parent / "packages").glob("*.rpm"))), 1)

    def test_force_same_commit_uses_dnf_reinstall(self):
        self.env["TEST_INSTALLED"] = self.main[:7]
        self.run_update("--force", "--build")
        self.assertEqual(self.calls("sudo")[-1]["args"][:3],
                         ["dnf", "reinstall", "-y"])

    def test_artifact_download_is_signed_and_platform_specific(self):
        self.env.update(TEST_CI_RUN="123", TEST_DOWNLOAD_SHA=self.nvidia[:7])
        self.run_update("--branch", "fix/nvidia", "--download")
        downloads = [call for call in self.calls("gh")
                     if call["args"][:2] == ["run", "download"]]
        self.assertEqual(downloads[0]["args"][downloads[0]["args"].index("-n") + 1],
                         "vela-fedora-rpm")
        verification = next(call for call in self.calls("cosign")
                            if call["args"][:1] == ["verify-blob-attestation"])
        self.assertEqual(verification["args"][verification["args"].index("--certificate-github-workflow-sha") + 1],
                         self.nvidia)
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo")[0]["args"][:3], ["dnf", "install", "-y"])

    def test_bad_workflow_attestation_never_installs_download(self):
        self.env.update(TEST_CI_RUN="123", TEST_DOWNLOAD_SHA=self.main[:7],
                        TEST_REJECT_ATTEST="1")
        self.run_update("--download")
        self.assertEqual(self.calls("rpmbuild")[0]["sha"], self.main)
        self.assertEqual(len([c for c in self.calls("sudo")
                              if c["args"][:2] == ["dnf", "install"]]), 1)

    def test_public_release_uses_fedora_manifest_and_checks_provenance(self):
        self.env.update(TEST_RELEASE_SHA=self.main)
        self.run_update("--download")
        curls = self.calls("curl")
        self.assertTrue(any(c["args"][-1].endswith("SHA256SUMS-fedora") for c in curls))
        self.assertEqual(self.calls("rpmbuild"), [])
        verification = next(c for c in self.calls("cosign")
                            if c["args"][:1] == ["verify-blob-attestation"])
        self.assertEqual(verification["args"][verification["args"].index("--certificate-github-workflow-ref") + 1],
                         "refs/heads/main")

    def test_bad_public_release_checksum_falls_back_to_local_build(self):
        self.env.update(TEST_RELEASE_SHA=self.main, TEST_BAD_RELEASE_DIGEST="1")
        self.run_update("--download")
        self.assertEqual(self.calls("rpmbuild")[0]["sha"], self.main)
        self.assertEqual(len([c for c in self.calls("sudo")
                              if c["args"][:2] == ["dnf", "install"]]), 1)

    def test_fedora_44_is_supported(self):
        self.env["TEST_FEDORA_RELEASE"] = "44"
        self.run_update("--check")
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_fedora_45_is_supported(self):
        self.env["TEST_FEDORA_RELEASE"] = "45"
        self.run_update("--check")
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_fedora_45_uses_own_signed_ci_artifact(self):
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_CI_RUN="123",
                        TEST_DOWNLOAD_SHA=self.main[:7])
        self.run_update("--download")
        download = next(c for c in self.calls("gh") if c["args"][:2] == ["run", "download"])
        self.assertEqual(download["args"][download["args"].index("-n") + 1],
                         "vela-fedora-45-rpm")
        self.assertIn(".fc45.x86_64.rpm", self.calls("sudo")[0]["args"][-1])

    def test_fedora_45_public_release_uses_own_manifest(self):
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_RELEASE_SHA=self.main)
        self.run_update("--download")
        self.assertTrue(any(c["args"][-1].endswith("SHA256SUMS-fedora-45")
                            for c in self.calls("curl")))
        self.assertEqual(self.calls("rpmbuild"), [])

    def test_fedora_45_local_build(self):
        self.env["TEST_FEDORA_RELEASE"] = "45"
        self.run_update("--build")
        self.assertIn(".fc45.x86_64.rpm", self.calls("sudo")[-1]["args"][-1])

    def test_fedora_45_same_commit_fc44_requires_native_replacement(self):
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_INSTALLED_FEDORA_RELEASE="44",
                        TEST_INSTALLED=self.main[:7])
        self.run_update("--check")
        self.assertEqual(self.calls("sudo"), [])
        self.run_update("--build")
        self.assertEqual(len(self.calls("rpmbuild")), 1)
        installs = [c for c in self.calls("sudo") if c["args"][:2] == ["dnf", "install"]]
        self.assertEqual(len(installs), 1)
        self.assertIn(".fc45.x86_64.rpm", installs[0]["args"][-1])
        self.assertFalse(any(c["args"][:2] == ["dnf", "reinstall"] for c in self.calls("sudo")))

    def test_fedora_45_same_commit_fc44_force_does_not_reinstall_wrong_rpm(self):
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_INSTALLED_FEDORA_RELEASE="44",
                        TEST_INSTALLED=self.main[:7])
        self.run_update("--force", "--build")
        installs = [c for c in self.calls("sudo") if c["args"][:2] == ["dnf", "install"]]
        self.assertEqual(len(installs), 1)
        self.assertIn(".fc45.x86_64.rpm", installs[0]["args"][-1])
        self.assertFalse(any(c["args"][:2] == ["dnf", "reinstall"] for c in self.calls("sudo")))

    def test_fedora_45_same_commit_fc44_downloads_native_artifact(self):
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_INSTALLED_FEDORA_RELEASE="44",
                        TEST_INSTALLED=self.main[:7], TEST_CI_RUN="123",
                        TEST_DOWNLOAD_SHA=self.main[:7])
        self.run_update("--download")
        downloads = [c for c in self.calls("gh") if c["args"][:2] == ["run", "download"]]
        self.assertEqual(len(downloads), 1)
        self.assertEqual(downloads[0]["args"][downloads[0]["args"].index("-n") + 1],
                         "vela-fedora-45-rpm")
        installs = [c for c in self.calls("sudo") if c["args"][:2] == ["dnf", "install"]]
        self.assertEqual(len(installs), 1)
        self.assertIn(".fc45.x86_64.rpm", installs[0]["args"][-1])
        self.assertEqual(self.calls("rpmbuild"), [])

    def test_fedora_45_same_commit_fc45_remains_up_to_date(self):
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_INSTALLED=self.main[:7])
        self.run_update("--check", status=1)
        self.run_update()
        self.assertEqual(self.calls("sudo"), [])
        self.assertEqual(self.calls("rpmbuild"), [])

    def test_reject_unsupported_fedora_release(self):
        self.env["TEST_FEDORA_RELEASE"] = "46"
        result = self.run_update("--check", status=1)
        self.assertIn("Fedora 44/45", result.stderr)
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_unsupported_fedora_install_always_builds_for_the_host(self):
        self.os_release.write_text("ID=fedora\nVERSION_ID=46\n")
        self.env.update(TEST_FEDORA_RELEASE="46", TEST_RELEASE_SHA=self.main)
        self.run_update("--allow-unsupported=fedora", "--download")
        self.assertEqual(self.calls("curl") + self.calls("gh"), [])
        self.assertEqual(self.calls("rpmbuild")[0]["sha"], self.main)
        self.assertIn(".fc46.x86_64.rpm", self.calls("sudo")[-1]["args"][-1])

    def test_unsupported_install_never_downloads_an_ambiguous_rpm(self):
        for distro, status in (("fedora", "0"), ("derivative", "1")):
            with self.subTest(distro=distro):
                self.os_release.write_text(f"ID={distro}\nVERSION_ID=46\n")
                self.env.update(TEST_FEDORA_RELEASE="45", TEST_RPM_EVAL_STATUS=status)
                self.run_update("--allow-unsupported=fedora", "--download")
                self.assertEqual(self.calls("curl") + self.calls("gh"), [])
        self.assertEqual(len(self.calls("rpmbuild")), 2)

    def test_stale_fedora_macro_does_not_make_an_old_rpm_native(self):
        self.os_release.write_text("ID=fedora\nVERSION_ID=46\n")
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_INSTALLED=self.main[:7],
                        TEST_RELEASE_SHA=self.main)
        refused = self.run_update("--download", status=1)
        self.assertIn("Fedora 44/45", refused.stderr)
        self.assertEqual(self.calls("sudo"), [])
        self.run_update("--allow-unsupported=fedora", "--download")
        self.assertEqual(self.calls("curl") + self.calls("gh"), [])
        self.assertEqual([build["sha"] for build in self.calls("rpmbuild")], [self.main])
        # A stale dist macro can give the rebuilt package the same NEVRA.
        self.assertEqual(self.calls("sudo")[-1]["args"][:3], ["dnf", "reinstall", "-y"])

    def test_unsupported_local_rpm_accepts_optional_dist(self):
        self.os_release.write_text("ID=derivative\n")
        for dist in ("", ".el10"):
            with self.subTest(dist=dist):
                self.env.update(TEST_FEDORA_RELEASE="", TEST_RPM_DIST=dist)
                self.env.pop("TEST_INSTALLED", None)
                self.run_update("--allow-unsupported=fedora", "--download")
                install = self.calls("sudo")[-1]["args"]
                self.assertEqual(install[:3], ["dnf", "install", "-y"])
                self.assertTrue(install[-1].endswith(f".g{self.main[:7]}{dist}.x86_64.rpm"))
                self.env["TEST_INSTALLED"] = self.main[:7]
                builds = len(self.calls("rpmbuild"))
                self.run_update("--allow-unsupported=fedora")
                self.assertEqual(len(self.calls("rpmbuild")), builds)
                self.run_update("--allow-unsupported=fedora", "--force")
                self.assertEqual(len(self.calls("rpmbuild")), builds + 1)
                self.assertEqual(self.calls("sudo")[-1]["args"][:3], ["dnf", "reinstall", "-y"])
                self.assertEqual(self.calls("curl") + self.calls("gh"), [])

    def test_derivative_accepts_fedora_and_local_release_suffixes(self):
        self.os_release.write_text("ID=derivative\n")
        self.env.update(TEST_FEDORA_RELEASE="45", TEST_INSTALLED=self.main[:7], TEST_RPM_DIST=".custom45")
        self.run_update("--allow-unsupported=fedora", "--build")
        self.env["TEST_INSTALLED_FEDORA_RELEASE"] = "45"
        self.run_update("--allow-unsupported=fedora", "--build")
        self.assertEqual(self.calls("rpmbuild") + self.calls("sudo"), [])

    def test_local_rpm_requires_exact_revision_before_optional_dist(self):
        self.os_release.write_text("ID=derivative\n")
        self.env.update(TEST_FEDORA_RELEASE="", TEST_RPM_DIST="",
                        TEST_RPM_BUILD_SHA=self.main[:7] + "a")
        result = self.run_update("--allow-unsupported=fedora", "--build", status=1)
        self.assertIn("rpmbuild did not produce the selected revision", result.stderr)
        self.assertEqual([call["args"][:2] for call in self.calls("sudo")], [["dnf", "builddep"]])

    def test_unsupported_local_rpm_replaces_a_different_dist(self):
        self.os_release.write_text("ID=derivative\n")
        self.env.update(TEST_FEDORA_RELEASE="", TEST_RPM_DIST=".el10",
                        TEST_INSTALLED=self.main[:7], TEST_INSTALLED_FEDORA_RELEASE="45")
        self.run_update("--allow-unsupported=fedora")
        self.assertEqual(len(self.calls("rpmbuild")), 1)
        install = self.calls("sudo")[-1]["args"]
        self.assertEqual(install[:3], ["dnf", "install", "-y"])
        self.assertTrue(install[-1].endswith(f".g{self.main[:7]}.el10.x86_64.rpm"))

    def test_unsupported_install_refuses_ostree(self):
        self.ostree.touch()
        result = self.run_update("--allow-unsupported=fedora", status=1)
        self.assertIn("OSTree", result.stderr)
        self.assertFalse(self.mirror.exists())
        self.assertEqual(self.calls("sudo"), [])

    def test_reject_dnf_based_fedora_derivative(self):
        # DNF/RPM and a Fedora macro are not enough to allow the RPM backend.
        self.os_release.write_text("ID=nobara\nID_LIKE=fedora\n")
        self.env["TEST_FEDORA_RELEASE"] = "44"
        result = self.run_update("--check", status=1)
        self.assertIn("unsupported distribution", result.stderr)
        self.assertEqual(self.calls("rpmbuild"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_local_build_selects_main_rpm_not_debug_subpackages(self):
        self.run_update("--build")
        installed = [c for c in self.calls("sudo") if c["args"][:2] == ["dnf", "install"]]
        self.assertEqual(len(installed), 1)
        self.assertNotIn("debuginfo", installed[0]["args"][-1])
        self.assertNotIn("debugsource", installed[0]["args"][-1])
        self.assertEqual(len(list((self.mirror.parent / "packages").glob("*.rpm"))), 1)

    def test_legacy_project_version_controls_rpm_version(self):
        # A revision from before packaging/versions.conf: the selected
        # commit's project(VERSION), not this checkout's.
        self.assertIn("Version:        %{vela_version}", self.spec.read_text())
        self.run_update("--build")
        self.assertIn("vela_version 0.1.0", self.calls("rpmbuild")[0]["args"])

    def test_versions_conf_controls_rpm_version(self):
        (self.source / "packaging/versions.conf").write_text(
            "VELA_VERSION=0.4.0\n")
        self.commit("versions.conf")
        self.run_update("--build")
        self.assertIn("vela_version 0.4.0", self.calls("rpmbuild")[0]["args"])

    def test_missing_commit_does_not_install(self):
        self.run_update("--commit", "0" * 40, status=1)
        self.assertEqual(self.calls("sudo"), [])
        self.assertEqual(self.calls("rpmbuild"), [])

    def test_cpu_target_env_is_forwarded_to_rpmbuild(self):
        self.env["VELA_CPU_TARGET"] = "znver5"
        self.run_update("--build")
        self.assertIn("vela_cpu_target znver5", self.calls("rpmbuild")[0]["args"])

    def test_invalid_cpu_target_is_rejected(self):
        for bad in ("-native", "x86-64-v3 --eval"):
            with self.subTest(target=bad):
                self.env["VELA_CPU_TARGET"] = bad
                result = self.run_update("--build", status=1)
                self.assertIn("invalid VELA_CPU_TARGET", result.stderr)
                self.assertEqual(self.calls("rpmbuild"), [])

    def test_empty_cpu_target_means_the_default(self):
        # As the PKGBUILD's ${VELA_CPU_TARGET:-x86-64-v3}.
        self.env["VELA_CPU_TARGET"] = ""
        self.run_update("--build")
        self.assertIn("vela_cpu_target x86-64-v3", self.calls("rpmbuild")[0]["args"])

    def test_old_cpu_target_reaches_rpmbuild(self):
        set_cpu(self.cpuinfo, "")
        self.env["VELA_CPU_TARGET"] = "x86-64"
        self.env.update(TEST_CI_RUN="101", TEST_DOWNLOAD_SHA=self.main[:7])
        self.run_update()
        self.assertEqual(self.calls("gh"), [])
        self.assertIn("vela_cpu_target x86-64", self.calls("rpmbuild")[0]["args"])

    def test_check_ignores_the_cpu_target(self):
        import json
        # A check builds nothing: a bad build setting must not fail it.
        self.env["VELA_CPU_TARGET"] = "-native"
        result = self.run_update("--check", "--json")
        self.assertEqual(json.loads(result.stdout)["status"], "update-available")
