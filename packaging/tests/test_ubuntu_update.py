#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Offline Ubuntu 26.10 updater contracts: real Git, mocked APT/CMake/CPack."""

import json
import unittest

from test_update import UpdateFixture
from updater_fixture import CPU_V2, set_cpu


UBUNTU_STUB = r'''#!/usr/bin/env python3
import json, os, pathlib, sys

name = pathlib.Path(sys.argv[0]).name
args = sys.argv[1:]
state_file = pathlib.Path(os.environ["TEST_DEB_STATE"])
calls_file = pathlib.Path(os.environ["TEST_CALLS"])

def record(**values):
    with calls_file.open("a") as log:
        log.write(json.dumps(dict(tool=name, args=args, **values)) + "\n")

if name == "dpkg-query":
    if args[-1] == "vela":
        if os.environ.get("TEST_BETA_INSTALLED") == "1":
            print("vela\tinstall ok installed\t0.1.0")
            sys.exit(0)
        sys.exit(1)
    packages = [arg for arg in args if not arg.startswith("-")]
    if len(packages) > 1:
        # The build dependency check: all installed, or none known.
        if not os.environ.get("TEST_BUILD_DEPS_INSTALLED"):
            sys.exit(1)
        for package in packages:
            print(package + "\tinstall ok installed")
        sys.exit(0)
    if not state_file.exists():
        sys.exit(1)
    state = json.loads(state_file.read_text())
    print("vela-git\t" + state["status"] + "\t" + state["version"])
elif name == "dpkg-deb":
    data = json.loads(pathlib.Path(args[1]).read_text())
    print(data[args[2]])
elif name == "cmake":
    record()
    if args[:1] == ["--build"]:
        if os.environ.get("TEST_FAIL_BUILD"):
            sys.exit(1)
    else:
        source = pathlib.Path(args[args.index("-S") + 1])
        build = pathlib.Path(args[args.index("-B") + 1])
        assert (source / "packaging/vela-update").is_file()
        sha = next(a.split("=", 1)[1] for a in args
                   if a.startswith("-DVELA_PACKAGE_COMMIT="))
        build.mkdir(parents=True, exist_ok=True)
        (build / "selected-sha").write_text(sha)
elif name == "cpack":
    record()
    if "TEST_DEB_DURING_BUILD" in os.environ:
        state_file.write_text(os.environ["TEST_DEB_DURING_BUILD"])
    if os.environ.get("TEST_FAIL_CPACK"):
        sys.exit(1)
    build = pathlib.Path(args[args.index("--config") + 1]).parent
    dest = pathlib.Path(args[args.index("-B") + 1])
    sha = (build / "selected-sha").read_text()
    dest.mkdir(parents=True, exist_ok=True)
    metadata = {
        "Package": "wrong-package" if os.environ.get("TEST_WRONG_DEB_PACKAGE") else "vela-git",
        "Version": "0.1.0" if os.environ.get("TEST_BAD_DEB_VERSION")
                   else "0.1.0+git" + sha,
    }
    (dest / ("vela-git_0.1.0+git" + sha + "_amd64.deb")).write_text(json.dumps(metadata))
elif name == "sudo":
    record()
    if args[:2] == ["apt-get", "update"] and os.environ.get("TEST_FAIL_APT_UPDATE"):
        sys.exit(1)
    if args[:2] == ["apt-get", "install"] and "--reinstall" in args:
        if os.environ.get("TEST_FAIL_INSTALL"):
            sys.exit(1)
        package = json.loads(pathlib.Path(args[-1]).read_text())
        state_file.write_text(json.dumps(
            {"status": "install ok installed", "version": package["Version"]}))
elif name == "apt-get":
    record()
else:
    sys.exit("Unexpected Ubuntu stub: " + name)
'''


class UbuntuFixture(UpdateFixture):
    def setUp(self):
        super().setUp()
        self.os_release.write_text('ID=ubuntu\nVERSION_ID="26.10"\n')
        bin_dir = self.directory / "bin"
        (bin_dir / "pacman").write_text("#!/bin/sh\nexit 1\n")
        for name in ("dpkg-query", "dpkg-deb", "apt-get", "cmake", "cpack", "sudo"):
            stub = bin_dir / name
            stub.write_text(UBUNTU_STUB)
            stub.chmod(0o755)
        self.state_file = self.directory / "dpkg-state.json"
        self.env["TEST_DEB_STATE"] = str(self.state_file)

    def set_installed(self, sha, status="install ok installed"):
        self.state_file.write_text(json.dumps({
            "status": status, "version": "0.1.0+git" + sha[:7],
        }))

    def installed_version(self):
        return json.loads(self.state_file.read_text())["version"]

    def package_install_calls(self):
        return [c for c in self.calls("sudo")
                if c["args"][:2] == ["apt-get", "install"]
                and "--reinstall" in c["args"]]


class UbuntuUpdates(UbuntuFixture):
    def test_install_shows_selected_ubuntu_dependency_and_cpack_recipe(self):
        dependencies = self.source / "packaging/ubuntu/build-depends"
        dependencies.parent.mkdir(parents=True, exist_ok=True)
        dependencies.write_text("ca-certificates\ncmake\n")
        (self.source / "CMakeLists.txt").write_text(
            'project(Vela VERSION 0.1.0)\n'
            'option(VELA_PACKAGE_DEB "DEB" OFF)\n'
            'if(VELA_PACKAGE_DEB)\n'
            '    set(CPACK_GENERATOR "DEB")\n'
            '    include(CPack)\n'
            'endif()\n')
        revision = self.commit("add Debian packaging metadata")
        result = self.run_update("--build")
        self.assertIn("Packaging recipe for ubuntu at " + revision, result.stdout)
        self.assertIn("--- packaging/ubuntu/build-depends ---", result.stdout)
        self.assertIn("ca-certificates", result.stdout)
        self.assertIn("--- CMakeLists.txt (DEB / CPack configuration) ---", result.stdout)
        self.assertIn('set(CPACK_GENERATOR "DEB")', result.stdout)
        self.assertLess(result.stdout.index('set(CPACK_GENERATOR "DEB")'),
                        result.stdout.index(":: Building the ubuntu package"))


    def test_installed_beta_defaults_to_beta_helper_on_ubuntu(self):
        self.env["TEST_BETA_INSTALLED"] = "1"
        result = self.run_update("--check", source=False)
        self.assertIn("beta-dispatched", result.stdout)
        self.assertEqual(self.calls("cmake"), [])

    def test_bootstrap_builds_selected_commit_and_installs_local_deb(self):
        self.run_update("--build", "--jobs", "1")
        configure = [c for c in self.calls("cmake")
                     if c["args"][:1] != ["--build"]]
        self.assertEqual(len(configure), 1)
        self.assertIn("-DVELA_PACKAGE_COMMIT=" + self.main[:7], configure[0]["args"])
        build = next(c for c in self.calls("cmake") if c["args"][:1] == ["--build"])
        self.assertEqual(build["args"][-1], "1")
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.main[:7])
        installs = self.package_install_calls()
        self.assertEqual(len(installs), 1)
        self.assertIn("--allow-downgrades", installs[0]["args"])
        self.assertEqual(len(list((self.mirror.parent / "packages").glob("*.deb"))), 1)
        self.run_update("--check", status=1)
        self.assertEqual(len(self.package_install_calls()), 1)

    def test_default_jobs_follow_cpus_and_available_memory(self):
        # Ubuntu used to build with two jobs regardless of the machine.
        self.env["TEST_NPROC"] = "8"
        self.set_available_memory(5 * 1024 * 1024)
        result = self.run_update("--build")
        build = next(c for c in self.calls("cmake") if c["args"][:1] == ["--build"])
        self.assertEqual(build["args"][-2:], ["--parallel", "3"])
        self.assertIn(":: Building the ubuntu package (3 parallel compile jobs)", result.stdout)

    def test_check_reports_pending_changes_without_building(self):
        self.set_installed(self.base)
        result = self.run_update("--check")
        self.assertIn("What's new", result.stdout)
        self.assertEqual(self.calls("cmake"), [])
        self.assertEqual(self.calls("sudo"), [])

    def test_check_identical_commit_is_noop(self):
        self.set_installed(self.main)
        self.run_update("--check", status=1)
        self.run_update()
        self.assertEqual(self.package_install_calls(), [])
        self.assertEqual(self.calls("cmake"), [])

    def test_force_reinstalls_same_version(self):
        self.set_installed(self.main)
        self.run_update("--force", "--build")
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.main[:7])
        self.assertEqual(len(self.package_install_calls()), 1)

    def test_commit_downgrade_installs_older_revision(self):
        self.set_installed(self.main)
        self.run_update("--commit", self.base, "--build")
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.base[:7])
        self.assertIn("--allow-downgrades", self.package_install_calls()[0]["args"])

    def test_download_does_not_consume_unsigned_ci_artifacts(self):
        self.env.update(TEST_CI_RUN="123", TEST_RELEASE_SHA=self.main,
                        TEST_DOWNLOAD_SHA=self.main[:7])
        self.run_update("--download")
        self.assertEqual(len(self.package_install_calls()), 1)
        self.assertEqual(self.calls("curl"), [])
        self.assertEqual(self.calls("gh"), [])
        self.assertEqual(self.calls("cosign"), [])

    def test_unconfigured_dpkg_entry_is_not_considered_installed(self):
        self.set_installed(self.main, status="install ok unpacked")
        self.run_update("--check", status=0)
        self.run_update("--build")
        self.assertEqual(json.loads(self.state_file.read_text())["status"],
                         "install ok installed")
        self.assertEqual(len(self.package_install_calls()), 1)

    def test_partial_deb_changes_during_build_stop_install(self):
        for sha, status in ((self.main, "install ok unpacked"), (self.base, "install ok half-configured")):
            with self.subTest(sha=sha, status=status):
                self.set_installed(sha, status)
                self.env["TEST_DEB_DURING_BUILD"] = self.state_file.read_text()
                self.set_installed(self.base, "install ok unpacked")
                self.run_update("--build", status=1)
                self.assertEqual(json.loads((self.state / "install.json").read_text())["error"]["code"], "busy")
                self.assertEqual(self.package_install_calls(), [])

    def test_failed_build_does_not_replace_installed_desktop(self):
        self.set_installed(self.base)
        self.env["TEST_FAIL_BUILD"] = "1"
        self.run_update("--build", status=1)
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.base[:7])
        self.assertEqual(self.package_install_calls(), [])

    def test_failed_apt_install_keeps_cached_deb(self):
        self.set_installed(self.base)
        self.env["TEST_FAIL_INSTALL"] = "1"
        result = self.run_update("--build", status=1)
        self.assertIn("package is ready but wasn't installed", result.stderr)
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.base[:7])
        self.assertEqual(len(self.package_install_calls()), 1)
        self.assertEqual(len(list((self.mirror.parent / "packages").glob("*.deb"))), 1)

    def test_rejects_deb_without_selected_git_revision(self):
        self.set_installed(self.base)
        self.env["TEST_BAD_DEB_VERSION"] = "1"
        result = self.run_update("--build", status=1)
        self.assertIn("does not identify selected commit", result.stderr)
        self.assertEqual(self.package_install_calls(), [])
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.base[:7])

    def test_rejects_package_with_unexpected_name(self):
        self.env["TEST_WRONG_DEB_PACKAGE"] = "1"
        result = self.run_update("--build", status=1)
        self.assertIn("valid vela-git DEB", result.stderr)
        self.assertEqual(self.package_install_calls(), [])

    def test_rejects_other_ubuntu_releases(self):
        self.os_release.write_text('ID=ubuntu\nVERSION_ID="24.04"\n')
        result = self.run_update("--check", status=1)
        self.assertIn("Ubuntu 26.10", result.stderr)
        self.assertEqual(self.calls("sudo"), [])

    def test_unsupported_install_uses_apt_even_with_pacman_in_path(self):
        self.os_release.write_text("ID=debian\nVERSION_ID=13\n")
        self.run_update("--channel", "experimental", "--allow-unsupported=ubuntu")
        self.assertEqual(self.installed_version(), "0.1.0+git" + self.main[:7])
        self.assertEqual(len(self.package_install_calls()), 1)
        # Neither the daemon nor a later unqualified install can infer
        # permission to use pacman instead of the original DEB.
        before = self.calls("sudo")
        check = self.run_update("--check", "--json", status=1)
        self.assertEqual(json.loads(check.stdout)["error"]["code"], "unsupported")
        self.run_update("--build", status=1)
        self.run_update("--allow-unsupported=arch", status=1)
        self.assertEqual(self.calls("sudo"), before)

    def test_explicit_target_does_not_dispatch_another_managers_beta(self):
        self.os_release.write_text("ID=debian\n")
        self.set_installed(self.main)
        (self.directory / "bin/pacman").write_text(
            '#!/bin/sh\n[ "$2" = vela ] || exit 1\necho "vela 0.1.0-1"\n')
        result = self.run_update("--allow-unsupported=ubuntu", source=False, status=1)
        self.assertNotIn("beta-dispatched", result.stdout)
        self.assertIn("package conflict", result.stderr)
        self.assertEqual(self.calls("sudo"), [])

    def test_dpkg_selection_does_not_change_the_installed_version(self):
        for selection in ("hold", "deinstall", "purge"):
            with self.subTest(selection=selection):
                self.set_installed(self.main, status=selection + " ok installed")
                result = self.run_update("--check", "--json")
                self.assertEqual(json.loads(result.stdout)["status"], "up-to-date")

    def test_partially_configured_deb_still_owns_its_files(self):
        self.os_release.write_text("ID=debian\n")
        self.set_installed(self.main, status="install ok unpacked")
        result = self.run_update("--allow-unsupported=arch", status=1)
        self.assertIn("package conflict", result.stderr)
        self.assertEqual(self.calls("sudo"), [])

    def test_rejects_other_debian_derivatives(self):
        self.os_release.write_text('ID=debian\nID_LIKE=ubuntu\nVERSION_ID="26.10"\n')
        result = self.run_update("--check", status=1)
        self.assertIn("unsupported distribution", result.stderr)
        self.assertEqual(self.calls("sudo"), [])

    def test_dependency_failure_does_not_build_or_install(self):
        self.env["TEST_FAIL_APT_UPDATE"] = "1"
        self.run_update("--build", status=1)
        self.assertEqual(self.calls("cmake"), [])
        self.assertEqual(self.package_install_calls(), [])

    def test_cpu_target_env_is_forwarded_to_cmake(self):
        self.env["VELA_CPU_TARGET"] = "znver5"
        self.run_update("--build")
        configure = [c for c in self.calls("cmake") if c["args"][:1] != ["--build"]]
        self.assertEqual(len(configure), 1)
        self.assertIn("-DVELA_CPU_TARGET=znver5", configure[0]["args"])

    def test_old_cpu_target_reaches_cmake(self):
        set_cpu(self.cpuinfo, CPU_V2)
        self.env["VELA_CPU_TARGET"] = "x86-64-v2"
        result = self.run_update("--build")
        configure = [c for c in self.calls("cmake") if c["args"][:1] != ["--build"]]
        self.assertEqual(len(configure), 1)
        self.assertIn("-DVELA_CPU_TARGET=x86-64-v2", configure[0]["args"])
        self.assertIn("WARNING: this CPU's architecture is old", result.stdout)

    def test_invalid_cpu_target_is_rejected(self):
        for bad in ("-native", "x86-64-v3;true"):
            with self.subTest(target=bad):
                self.env["VELA_CPU_TARGET"] = bad
                result = self.run_update("--build", status=1)
                self.assertIn("invalid VELA_CPU_TARGET", result.stderr)
                self.assertEqual(self.calls("cmake"), [])


class UbuntuBuildDependencies(UbuntuFixture):
    def apt_calls(self):
        return [c["args"] for c in self.calls("sudo") if c["args"][:1] == ["apt-get"]
                and "--reinstall" not in c["args"]]

    def test_installed_build_dependencies_skip_apt(self):
        self.env["TEST_BUILD_DEPS_INSTALLED"] = "1"
        self.run_update("--build")
        self.assertEqual(self.apt_calls(), [])
        self.assertEqual(len(self.package_install_calls()), 1)

    def test_missing_build_dependencies_are_installed(self):
        self.run_update("--build")
        calls = self.apt_calls()
        self.assertEqual(calls[0], ["apt-get", "update"])
        self.assertIn("libwlroots-0.20-dev", calls[1])

    def test_selected_revision_lists_its_own_dependencies(self):
        listing = self.source / "packaging/ubuntu/build-depends"
        listing.parent.mkdir(parents=True)
        listing.write_text("# comment\ncmake ninja-build  # inline\nlibexample-dev\n")
        self.commit("new build dependency")
        self.run_update("--build")
        install = self.apt_calls()[1]
        self.assertEqual(install[install.index("--no-install-recommends") + 1:],
                         ["cmake", "ninja-build", "libexample-dev"])

    def test_invalid_dependency_name_never_reaches_apt(self):
        listing = self.source / "packaging/ubuntu/build-depends"
        listing.parent.mkdir(parents=True)
        listing.write_text("cmake\n-oAPT::Get::Something=1\n")
        self.commit("bad dependency list")
        result = self.run_update("--build", status=1)
        self.assertIn("invalid Ubuntu build dependency name", result.stderr)
        self.assertEqual(self.apt_calls(), [])
        self.assertEqual(self.calls("cmake"), [])


if __name__ == "__main__":
    unittest.main()
