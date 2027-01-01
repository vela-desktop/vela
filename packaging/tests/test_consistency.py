#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Facts the updater states in more than one place must agree."""

import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import tempfile
import unittest


ROOT = Path(__file__).resolve().parents[2]


def read(path):
    return (ROOT / path).read_text()


class RepositoryIdentity(unittest.TestCase):
    """The official repository is named by both channels' scripts, the daemon
    and the packages; moving it must not leave one of them behind."""

    def setUp(self):
        match = re.search(r"^REPO=([A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+)$",
                          read("packaging/vela-update-beta"), re.M)
        self.assertIsNotNone(match, "vela-update-beta must set REPO=owner/name")
        self.repo = match.group(1)
        self.https = f"https://github.com/{self.repo}"

    def test_experimental_default_source(self):
        update = read("packaging/vela-update")
        self.assertIn(f'DEFAULT_SOURCE="{self.https}.git"', update)
        # githubHTTPS canonicalizes the official URL's aliases, lowercase.
        aliases = re.search(r"^\s*(https://github\.com/[^)\n]*)\)$", update, re.M)
        self.assertIsNotNone(aliases)
        lower = self.repo.lower()
        for alias in aliases.group(1).split("|"):
            self.assertTrue(alias.endswith((lower, lower + ".git")), alias)
        # The bootstrap accepts the official origin with or without .git.
        self.assertIn(f'"$DEFAULT_SOURCE"|{self.https})', update)

    def test_daemon_default_source(self):
        self.assertIn(f'"{self.https}.git"', read("updates/src/state.c"))

    def test_package_metadata(self):
        for path in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta"):
            self.assertIn(f'url="{self.https}"', read(path), path)
        self.assertRegex(read("packaging/fedora/vela.spec"),
                         r"(?m)^URL:\s+" + re.escape(self.https) + "$")


class InstallDestinations(unittest.TestCase):
    """Packages that can only write below their own prefix (Nix) choose where
    the files for /etc go; every other package keeps /etc."""

    def test_no_absolute_destination(self):
        # Not the build trees, which may be inside the checkout.
        listing = [str(path.relative_to(ROOT)) for path in ROOT.rglob("CMakeLists.txt")
                   if not path.relative_to(ROOT).parts[0].startswith("build")]
        self.assertIn("lock/CMakeLists.txt", listing)
        for path in listing:
            self.assertNotRegex(read(path), r'DESTINATION\s+"?/', path)

    def test_etc_is_the_default(self):
        self.assertIn('set(VELA_INSTALL_SYSCONFDIR "/etc" CACHE STRING', read("CMakeLists.txt"))
        for path, directory in (("lock/CMakeLists.txt", "pam.d"),
                                ("session/CMakeLists.txt", "xdg/xdg-desktop-portal-wlr")):
            self.assertIn("DESTINATION ${VELA_INSTALL_SYSCONFDIR}/" + directory, read(path), path)

    def test_updater_package_queries_ship_with_both_channels(self):
        helper = "packaging/vela-update-packages"
        for recipe in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta",
                       "packaging/fedora/vela.spec", "CMakeLists.txt"):
            with self.subTest(recipe=recipe):
                self.assertIn(helper, read(recipe))

    def test_arch_beta_stages_updater_from_selected_release(self):
        # Manual builds can still fetch 0.2.1. Run the recipe's package()
        # against both source layouts without a checkout or a CMake build.
        recipe = ROOT / "packaging/arch/PKGBUILD.beta"
        cases = (("0.2.1", False), ("0.2.1", True), ("0.3.0", True), ("0.3.0", False))
        for version, has_helper in cases:
            with self.subTest(version=version, has_helper=has_helper), tempfile.TemporaryDirectory() as tmp:
                source = Path(tmp) / "vela/packaging"
                (source / "arch").mkdir(parents=True)
                for name in ("vela-update", "vela-update-beta", "vela-update-state", "verify-attestation.py",
                             "arch/vela-qt-private-rebuild.hook", "arch/vela-qt-rebuild-notice"):
                    (source / name).touch()
                if has_helper:
                    shutil.copyfile(ROOT / "packaging/vela-update-packages", source / "vela-update-packages")
                pkgdir = Path(tmp) / "pkg"
                env = {"PATH": os.environ["PATH"], "pkgdir": str(pkgdir), "VELA_RELEASE_VERSION": version}
                result = subprocess.run(
                    ["bash", "-ec", 'source "$1"; cmake() { :; }; package', "bash", recipe],
                    cwd=tmp, env=env, text=True, capture_output=True, timeout=30)
                if version == "0.3.0" and not has_helper:
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("vela-update-packages", result.stderr)
                    continue
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertTrue((pkgdir / "usr/bin/vela-update").is_file())
                helper = pkgdir / "usr/lib/vela/vela-update-packages"
                self.assertEqual(helper.is_file(), has_helper)
                if has_helper:
                    self.assertEqual(helper.read_bytes(), (source / helper.name).read_bytes())


def parse_versions_conf():
    values = {}
    for line in read("packaging/versions.conf").splitlines():
        stripped = line.split("#", 1)[0].strip()
        if not stripped:
            continue
        key, sep, value = stripped.partition("=")
        if not sep or key in values:
            raise AssertionError(f"invalid or duplicate line in packaging/versions.conf: {line!r}")
        values[key] = value
    return values


def deb_package_fields():
    cmake = read("CMakeLists.txt")
    fields = {}
    for kind in ("DEPENDS", "RECOMMENDS"):
        match = re.search(rf'set\(CPACK_DEBIAN_PACKAGE_{kind}\s+"([^"]+)"\)', cmake)
        if not match:
            raise AssertionError(f"CPack {kind} metadata not found")
        fields[kind] = {name.strip() for name in match.group(1).split(",")}
    return fields


def fedora_spec_field(name):
    return {
        line.split(":", 1)[1].strip()
        for line in read("packaging/fedora/vela.spec").splitlines()
        if line.startswith(f"{name}:")
    }


def arch_array(path, name):
    match = re.search(rf"(?m)^{name}=\(([^\n)]*)\)", read(path))
    if not match:
        match = re.search(rf"(?ms)^{name}=\((.*?)\n\)", read(path))
    if not match:
        raise AssertionError(f"{name}=(...) not found in {path}")
    # Comments can contain apostrophes between quoted package names.
    return shlex.split(match.group(1), comments=True)


class ArchBuildFlags(unittest.TestCase):
    def test_build_paths_with_spaces_are_remapped_in_c_and_cxx(self):
        generators = [name for tool, name in (("make", "Unix Makefiles"), ("ninja", "Ninja"))
                      if shutil.which(tool)]
        if not generators or not all(shutil.which(tool) for tool in ("cmake", "cc", "c++")):
            self.skipTest("Arch flag checks require CMake, C and C++ compilers and Make or Ninja")
        for generator in generators:
            for recipe, package in (("PKGBUILD", "vela-git"), ("PKGBUILD.beta", "vela")):
                with self.subTest(recipe=recipe, generator=generator):
                    self.check_build(recipe, package, generator)

    def check_build(self, recipe, package, generator):
        # Exercise the real build() with a tiny project, without fetching or
        # installing packages. makepkg adds its own raw mapping with debug on.
        with tempfile.TemporaryDirectory(prefix="città d'arte price$tag ") as tmp:
            root = Path(tmp)
            source = root / "vela"
            source.mkdir()
            (source / "CMakeLists.txt").write_text(
                "cmake_minimum_required(VERSION 3.22)\n"
                "project(paths LANGUAGES C CXX)\n"
                "add_library(paths STATIC probe.c probe.cpp)\n")
            env = {"HOME": tmp, "PATH": os.environ["PATH"], "srcdir": tmp, "pkgbase": package}
            env.update(LC_ALL="C", CMAKE_GENERATOR=generator)
            if recipe == "PKGBUILD.beta":
                env["DBGSRCDIR"] = "/custom debug$dir"
            destination = f"{env.get('DBGSRCDIR', '/usr/src/debug')}/{package}"
            for suffix, flags in (("c", "CFLAGS"), ("cpp", "CXXFLAGS")):
                (source / f"probe.{suffix}").write_text(
                    f"#ifndef KEEP_{flags}\n#error lost makepkg flags\n#endif\n"
                    f"const char *path_{suffix} = __FILE__;\n")
                env[flags] = f"-O2 -DKEEP_{flags}"
                if "DBGSRCDIR" in env:
                    env[flags] += f" -g -ffile-prefix-map={tmp}={destination}"
            # The first CMake probe exceeded 30 seconds on a hosted runner.
            # Keep its progress in the failure report if it stalls again.
            try:
                result = subprocess.run(
                    ["bash", "-ec", 'source "$1"; build', "bash", ROOT / "packaging/arch" / recipe],
                    cwd=root, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                    text=True, timeout=120)
            except subprocess.TimeoutExpired as exc:
                output = (exc.stdout or b"").decode(errors="replace")
                self.fail(f"Arch build timed out after {exc.timeout}s\n{output}")
            self.assertEqual(result.returncode, 0, result.stdout)
            archive = (root / "build/libpaths.a").read_bytes()
            self.assertNotIn(tmp.encode(), archive)
            for suffix in ("c", "cpp"):
                self.assertIn(f"{destination}/vela/probe.{suffix}\0".encode(), archive)


class UbuntuBuildDepends(unittest.TestCase):
    def listed_packages(self):
        listed = [line.split("#", 1)[0].strip()
                  for line in read("packaging/ubuntu/build-depends").splitlines()]
        return [name for name in listed if name]

    def test_workflow_installs_the_listed_packages(self):
        listed = self.listed_packages()
        self.assertEqual(len(listed), len(set(listed)), "duplicate package")
        for name in listed:
            self.assertRegex(name, r"^[a-z0-9][a-z0-9.+-]+$")
        # CI reads the file with vela-update's parsing, not a copy of it.
        update = read("packaging/vela-update")
        workflow = read(".github/workflows/ubuntu.yml")
        parse = "sed 's/#.*//'"
        self.assertIn(f"show \"$latestFull:packaging/ubuntu/build-depends\" |\n            {parse} | tr -s ' \\t' '\\n\\n' | sed '/^$/d'", update)
        self.assertIn(f"{parse} packaging/ubuntu/build-depends |\n            tr -s ' \\t' '\\n\\n' | sed '/^$/d'", workflow)

    def test_updater_fallback_matches_build_depends(self):
        update = read("packaging/vela-update")
        match = re.search(r'build_depends="([^"]+)"', update)
        self.assertIsNotNone(match, "vela-update fallback build_depends not found")
        fallback = match.group(1).split()
        # Only revisions predating build-depends use the fallback. They
        # still compile the old Qt private window bridge.
        self.assertEqual(sorted(fallback), sorted(self.listed_packages() + ["qt6-base-private-dev"]))

    def test_build_depends_omits_gpu_test_only_python_packages(self):
        listed = set(self.listed_packages())
        for package in ("python3-numpy", "python3-pil"):
            self.assertNotIn(package, listed)


class PortalRuntimeDependencies(unittest.TestCase):
    """The selected screen capture portal must not be a weak dependency."""

    def test_portal_frontend_is_required(self):
        self.assertRegex(read("packaging/fedora/vela.spec"), r"(?m)^Requires:\s+xdg-desktop-portal$")
        self.assertIn("xdg-desktop-portal", deb_package_fields()["DEPENDS"])
        for pkg in ("PKGBUILD", "PKGBUILD.beta"):
            self.assertIn("'xdg-desktop-portal'", read("packaging/arch/" + pkg))

    def test_fedora_wlr_is_required_not_recommended(self):
        spec = read("packaging/fedora/vela.spec")
        self.assertRegex(spec, r"(?m)^Requires:\s+xdg-desktop-portal-wlr$")
        self.assertNotRegex(spec, r"(?m)^Recommends:\s+xdg-desktop-portal-wlr$")

    def test_ubuntu_wlr_is_a_hard_dependency(self):
        fields = deb_package_fields()
        self.assertIn("xdg-desktop-portal-wlr", fields["DEPENDS"])
        self.assertNotIn("xdg-desktop-portal-wlr", fields["RECOMMENDS"])


class CrossDistroPackagingParity(unittest.TestCase):
    """Runtime dependencies, optional features and build flags agree across distros."""

    def test_upower_is_included_in_default_installs(self):
        for path in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta"):
            self.assertIn("upower", arch_array(path, "depends"))
        self.assertIn("upower", fedora_spec_field("Recommends") | fedora_spec_field("Requires"))
        fields = deb_package_fields()
        self.assertIn("upower", fields["DEPENDS"] | fields["RECOMMENDS"])
        self.assertIn("services.upower.enable = lib.mkDefault true;", read("packaging/nix/module.nix"))

    def test_updater_runtime_tools_are_required_everywhere(self):
        core = {"git", "curl", "sudo", "util-linux", "systemd"}
        for path in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta"):
            self.assertTrue(core <= set(arch_array(path, "depends")), path)
        self.assertTrue(core <= fedora_spec_field("Requires"))
        self.assertTrue(core <= deb_package_fields()["DEPENDS"])

    def test_breeze_icons_are_required_everywhere(self):
        # Vela's icon names are Breeze's: without it most icons are the
        # theme's generic one (#431).
        for path in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta"):
            self.assertIn("breeze-icons", arch_array(path, "depends"), path)
        self.assertIn("breeze-icon-theme", fedora_spec_field("Requires"))
        self.assertNotIn("breeze-icon-theme", fedora_spec_field("Recommends"))
        self.assertIn("breeze-icon-theme", deb_package_fields()["DEPENDS"])

    def test_bsdtar_is_required_on_fedora_and_ubuntu(self):
        self.assertIn("bsdtar", fedora_spec_field("Requires"))
        self.assertIn("libarchive-tools", deb_package_fields()["DEPENDS"])

    def test_cosign_policy_matches_distribution_archives(self):
        # Arch and Ubuntu ship cosign in their repositories: Beta packages require it.
        self.assertIn("cosign", arch_array("packaging/arch/PKGBUILD.beta", "depends"))
        self.assertNotIn("cosign", arch_array("packaging/arch/PKGBUILD", "depends"))
        self.assertTrue(any(entry.startswith("cosign:") for entry in arch_array("packaging/arch/PKGBUILD", "optdepends")))
        cmake = read("CMakeLists.txt")
        self.assertRegex(
            cmake,
            r'if\(VELA_PACKAGE_CHANNEL STREQUAL "beta"\)\s+'
            r'string\(APPEND CPACK_DEBIAN_PACKAGE_DEPENDS ", cosign"\)\s+endif\(\)',
        )
        self.assertNotIn("cosign", deb_package_fields()["DEPENDS"])
        # Fedora does not ship cosign in official repositories (docs/installation.md).
        self.assertNotIn("cosign", fedora_spec_field("Requires"))
        self.assertNotIn("cosign", fedora_spec_field("Recommends"))

    def test_ubuntu_deb_omits_test_only_python_packages(self):
        fields = deb_package_fields()
        for package in ("python3-numpy", "python3-pil"):
            self.assertNotIn(package, fields["DEPENDS"])
            self.assertNotIn(package, fields["RECOMMENDS"])

    def test_fedora_spec_build_requires_cover_the_ci_source_build(self):
        # vela-update installs only the spec's BuildRequires. Fedora's CI
        # build passing with a package outside them hid #426.
        workflow = read(".github/workflows/fedora.yml")
        match = re.search(r"\n          dnf install -y\n(.*?)\n\n      - ", workflow, re.S)
        self.assertIsNotNone(match, "fedora.yml dependency installation")
        ci_build = set(match.group(1).split())
        # Version control, compiler cache and the CPU tests' runtime tools.
        ci_only = {"git", "ccache", "gtest-devel", "dbus-daemon", "shared-mime-info",
                   "pipewire", "pipewire-utils", "wireplumber"}
        self.assertTrue(ci_only <= ci_build, "CI-only package no longer installed")
        build_requires = {entry.split()[0] for entry in fedora_spec_field("BuildRequires")}
        self.assertEqual(sorted(ci_build - ci_only - build_requires), [])
        self.assertIn("qt6-qtbase-private-devel", build_requires)

    def test_qt_multimedia_preview_parity(self):
        for path in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta"):
            self.assertIn("qt6-multimedia", arch_array(path, "makedepends"), path)
            self.assertTrue(any(entry.startswith("qt6-multimedia:") for entry in arch_array(path, "optdepends")), path)
        self.assertIn("qt6-qtmultimedia-devel", fedora_spec_field("BuildRequires"))
        self.assertIn("qt6-qtmultimedia", fedora_spec_field("Recommends"))
        ubuntu_build = {
            line.split("#", 1)[0].strip()
            for line in read("packaging/ubuntu/build-depends").splitlines()
            if line.split("#", 1)[0].strip()
        }
        self.assertIn("qt6-multimedia-dev", ubuntu_build)
        self.assertIn("qml6-module-qtmultimedia", deb_package_fields()["RECOMMENDS"])

    def test_cpu_target_parity(self):
        for path in ("packaging/arch/PKGBUILD", "packaging/arch/PKGBUILD.beta"):
            self.assertIn('-DVELA_CPU_TARGET="${VELA_CPU_TARGET:-x86-64-v3}"', read(path), path)
        spec = read("packaging/fedora/vela.spec")
        self.assertIn("%{!?vela_cpu_target:%global vela_cpu_target x86-64-v3}", spec)
        self.assertIn("-DVELA_CPU_TARGET=%{vela_cpu_target}", spec)
        update = read("packaging/vela-update")
        self.assertIn('--define "vela_cpu_target $cpu_target"', update)
        self.assertIn('-DVELA_CPU_TARGET="$4"', update)

    def test_deb_packaging_defaults_install_libexec_before_gnuinstalldirs(self):
        cmake = read("CMakeLists.txt")
        gnu_pos = cmake.index("include(GNUInstallDirs)")
        libexec_default = cmake.index('set(CMAKE_INSTALL_LIBEXECDIR "libexec/vela"')
        self.assertLess(libexec_default, gnu_pos)
        # vela-update and vela-update-beta slice the recipe from option(VELA_PACKAGE_DEB ...).
        opt_pos = cmake.index('option(VELA_PACKAGE_DEB ')
        self.assertGreater(opt_pos, gnu_pos)


class VersionSingleSourceOfTruth(unittest.TestCase):
    """versions.conf holds only this branch's version; the published Beta and
    the Beta series are release state and channel policy, kept apart."""

    def setUp(self):
        self.versions = parse_versions_conf()
        self.assertEqual(set(self.versions), {"VELA_VERSION"})
        self.assertRegex(self.versions["VELA_VERSION"], r"^[0-9]+\.[0-9]+\.[0-9]+$")
        # The latest published Beta: what manual PKGBUILD.beta builds fetch.
        match = re.search(r"(?m)^pkgver=\$\{VELA_RELEASE_VERSION:-([0-9]+\.[0-9]+\.[0-9]+)\}$",
                          read("packaging/arch/PKGBUILD.beta"))
        self.assertIsNotNone(match)
        self.published_beta = match.group(1)

    def test_cmake_project_version_copy_matches_ssot(self):
        # The literal copy updaters from before versions.conf parse with sed.
        cmake = read("CMakeLists.txt")
        match = re.search(r"(?m)^\s*VERSION\s+([0-9]+\.[0-9]+\.[0-9]+)\s*$", cmake)
        self.assertIsNotNone(match)
        self.assertEqual(match.group(1), self.versions["VELA_VERSION"])
        self.assertIn("include(cmake/VelaVersions.cmake)", cmake)

    def test_experimental_version_readers_use_versions_conf(self):
        # Package versions come from VELA_VERSION, never from CMakeLists.txt
        # (vela-update keeps that only for revisions without versions.conf).
        reader = "s/^VELA_VERSION=\\([0-9][0-9.]*\\)$/\\1/p"
        self.assertIn(reader + "' packaging/versions.conf", read("packaging/arch/PKGBUILD"))
        self.assertNotIn("CMakeLists.txt", read("packaging/arch/PKGBUILD"))
        build_yml = read(".github/workflows/build.yml")
        self.assertEqual(build_yml.count(reader + "' packaging/versions.conf"), 2)
        self.assertNotRegex(build_yml, r"sed[^\n]*VERSION[^\n]*CMakeLists\.txt")
        update = read("packaging/vela-update")
        self.assertIn('"$latestFull:packaging/versions.conf"', update)
        self.assertEqual(update.count("version=$(projectVersion)"), 1)

    def test_pkgbuild_pkgver_reads_versions_conf(self):
        with tempfile.TemporaryDirectory() as directory:
            clone = Path(directory) / "vela"
            (clone / "packaging").mkdir(parents=True)
            (clone / "packaging/versions.conf").write_text(
                "# comment\nVELA_VERSION=4.5.6\n")
            (clone / "CMakeLists.txt").write_text("project(vela\n    VERSION 0.0.1\n)\n")
            env = {"PATH": os.environ["PATH"], "HOME": directory,
                   "GIT_CONFIG_GLOBAL": "/dev/null", "GIT_CONFIG_NOSYSTEM": "1"}
            for args in (["init", "--quiet"], ["add", "."],
                         ["-c", "user.name=Test", "-c", "user.email=test@example.invalid",
                          "commit", "--quiet", "-m", "fixture"]):
                subprocess.run(["git", *args], cwd=clone, env=env, check=True)
            result = subprocess.run(
                ["bash", "-c", 'source "$1"; cd "$2"; pkgver', "bash",
                 str(ROOT / "packaging/arch/PKGBUILD"), directory],
                env=env, capture_output=True, text=True, check=True)
            self.assertRegex(result.stdout, r"^4\.5\.6\.r1\.g[0-9a-f]{7}$")

    def test_roadmap_names_the_published_beta(self):
        beta = self.published_beta
        roadmap = read("docs/roadmap.md")
        expected = f"The current Beta is [`v{beta}`](https://github.com/vela-desktop/vela/releases/tag/v{beta})."
        self.assertIn(expected, roadmap)

    def test_beta_series_major_agrees_across_updater_release_and_ci(self):
        # The series is channel policy, spelled out where it is enforced;
        # every copy names the series of the published Beta.
        m = self.published_beta.split(".")[0]
        next_major = str(int(m) + 1)
        update_beta = read("packaging/vela-update-beta")
        self.assertIn(f"--tag=v{m}.*)", update_beta)
        self.assertIn(f'r"v{m}\\.[0-9]+\\.[0-9]+"', update_beta)
        self.assertIn(f'r"v{m}\\.[0-9]+\\.[0-9]+"', read("packaging/verify-attestation.py"))
        self.assertIn(f'strncmp(t, "v{m}.", {len(m) + 2})', read("updates/src/report.c"))
        self.assertIn(f'r"{m}\\.(\\d+)\\.(\\d+)"', read("scripts/release.py"))
        self.assertIn(f'r"{m}\\.\\d+\\.\\d+"', read("scripts/release-notes.py"))
        ci_upgrade = read("scripts/ci-beta-upgrade.py")
        self.assertIn(f'r"v({m}\\.\\d+\\.\\d+)"', ci_upgrade)
        self.assertIn(f'r"{m}\\.\\d+\\.\\d+"', ci_upgrade)
        build_yml = read(".github/workflows/build.yml")
        self.assertIn(f"tags: ['v{m}.*', 'rehearsal/v{m}.*']", build_yml)
        self.assertIn(f"^v{m}\\.[0-9]+\\.[0-9]+$", build_yml)
        self.assertIn(f"{m}.*.*)", read(".github/workflows/beta-update-check.yml"))
        self.assertIn(f"Obsoletes:      vela-git < {next_major}.0.0", read("packaging/fedora/vela.spec"))


if __name__ == "__main__":
    unittest.main()
