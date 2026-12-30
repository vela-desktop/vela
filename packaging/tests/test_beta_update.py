#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline contracts for the numbered Beta release channel."""

import json
import os
import pty
from pathlib import Path
import shutil
import subprocess
import tempfile
import unittest

from updater_fixture import (
    CPU_V2,
    awake_released,
    install_test_cpu_check,
    install_test_inhibitor,
    install_test_verifier,
    set_cpu,
)

ROOT = Path(__file__).resolve().parents[2]
UPDATER = ROOT / "packaging/vela-update-beta"
COMMIT = "b" * 40
MOCK = r'''#!/usr/bin/env python3
import hashlib, json, os, pathlib, sys
name = pathlib.Path(sys.argv[0]).name
args = sys.argv[1:]
if name in ("pacman", "rpm", "dpkg-query") and args[0] != "--eval":
    if name != os.environ["TEST_OWNER"]:
        sys.exit(1)
if name == "curl":
    url = args[-1]
    with open(os.environ["TEST_CURL_LOG"], "a") as log:
        log.write(url + "\n")
    if "/attestations/sha256:" in url:
        import base64
        statement = {"predicateType": "https://slsa.dev/provenance/v1",
                     "subject": [{"digest": {"sha256": hashlib.sha256(b"verified-beta-test-payload").hexdigest()}}],
                     "predicate": {"buildDefinition": {"internalParameters":
                                  {"github": {"runner_environment": "github-hosted"}}}}}
        payload = base64.b64encode(json.dumps(statement).encode()).decode()
        print(json.dumps({"attestations": [{"bundle": {"dsseEnvelope": {"payload": payload}}}]}))
        sys.exit(0)
    output = pathlib.Path(args[args.index("-o") + 1])
    def respond(data):
        output.write_bytes(data)
        if "-w" in args:
            print("200", end="")
    def refuse(code):
        # curl -f: exit 22 on an HTTP error, -w still prints the code.
        if "-w" in args:
            print(code, end="")
        sys.exit(22)
    if url.startswith("https://raw.githubusercontent.com/vela-desktop/vela/"):
        if os.environ.get("TEST_RECIPE_MISSING") == "1":
            refuse("404")
        prefix = "https://raw.githubusercontent.com/vela-desktop/vela/" + os.environ["TEST_COMMIT"] + "/"
        if not url.startswith(prefix):
            sys.exit("Recipe is not pinned to the release commit: " + url)
        path = url[len(prefix):]
        known = {"packaging/arch/PKGBUILD.beta": "pkgname=vela",
                 "packaging/fedora/vela.spec": "Name: vela",
                 "packaging/ubuntu/build-depends": "cmake",
                 "CMakeLists.txt": 'option(VELA_PACKAGE_DEB "DEB" OFF)\nset(CPACK_GENERATOR "DEB")'}
        if path not in known:
            sys.exit("Unexpected recipe URL: " + url)
        respond(known[path].encode())
        sys.exit(0)
    if "/releases?per_page=100&page=" in url:
        if os.environ.get("TEST_API_STATUS"):
            refuse(os.environ["TEST_API_STATUS"])
        releases = json.loads(os.environ["TEST_RELEASE_LIST"])
        page = int(url.rsplit("page=", 1)[1])
        respond(json.dumps(releases[(page - 1) * 100:page * 100]).encode())
    elif os.environ.get("TEST_SIGNED_MANIFEST") != "1":
        refuse("404")
    else:
        payload = b"verified-beta-test-payload"
        pkg = os.environ["TEST_PACKAGE"]
        digest = hashlib.sha256(payload).hexdigest()
        if os.environ.get("TEST_BAD_DIGEST"):
            digest = "0" * 64
        if url.endswith("/" + os.environ["TEST_MANIFEST"]):
            respond((digest + "  " + pkg + "\n").encode())
        elif url.endswith("/" + pkg):
            respond(payload + (b"bad" if os.environ.get("TEST_CORRUPT") else b""))
        else:
            refuse("404")
elif name == "git":
    if args[0] == "ls-remote":
        print(os.environ["TEST_COMMIT"] + "\trefs/tags/" + args[-2].split("/")[-1])
    else:
        sys.exit(2)
elif name == "pacman":
    if pathlib.Path(os.environ["HOME"], "removed").exists():
        sys.exit(1)
    experimental = "vela-git 0.1.0.r1.gabcdef0-1"
    if args == ["-Q", "vela-git"]:
        if not os.environ.get("TEST_EXP_INSTALLED"):
            sys.exit(1)
        print(experimental)
        sys.exit(0)
    if args[:2] != ["-Q", "vela"]:
        sys.exit(1)
    if os.environ.get("TEST_INSTALLED"):
        print("vela " + os.environ["TEST_INSTALLED"])
    elif os.environ.get("TEST_EXP_INSTALLED"):
        # Like pacman: vela-git provides vela, so -Q vela answers with it.
        print(experimental)
    else:
        sys.exit(1)
elif name == "rpm":
    if args == ["--eval", "%{?fedora}"]:
        print(os.environ.get("TEST_FEDORA_RELEASE", ""))
        sys.exit(0)
    if args[-1] != "vela" or not os.environ.get("TEST_INSTALLED"):
        sys.exit(1)
    print("vela\t" + os.environ["TEST_INSTALLED"])
elif name == "dpkg-query":
    if pathlib.Path(os.environ["HOME"], "updated").exists():
        os.environ["TEST_INSTALLED"] = "0.2.0"
    if args[-1] != "vela" or not os.environ.get("TEST_INSTALLED"):
        sys.exit(1)
    status = os.environ.get("TEST_DEB_STATUS", "install ok installed")
    print("vela\t" + status + "\t" + os.environ["TEST_INSTALLED"])
elif name == "dpkg":
    # Version order for the fixture's published Beta and local DEBs.
    assert args[0] == "--compare-versions" and args[3] == "0.1.11"
    order = {"0.1.9": "lt", "0.1.11": "eq", "0.1.11-1": "gt", "0.2.0": "gt"}
    sys.exit(0 if args[2] == order[args[1]] else 1)
elif name == "flock":
    if os.environ.get("TEST_REMOVED_AT_LOCK"):
        pathlib.Path(os.environ["HOME"], "removed").touch()
    if os.environ.get("TEST_UPDATED_AT_LOCK"):
        pathlib.Path(os.environ["HOME"], "updated").touch()
    sys.exit(1 if os.environ.get("TEST_BUSY") else 0)
elif name == "cosign":
    if os.environ.get("TEST_UPDATED_DURING_DOWNLOAD"):
        pathlib.Path(os.environ["HOME"], "updated").touch()
    pathlib.Path(os.environ["TEST_VERIFIED"]).write_text(json.dumps(args))
    sys.exit(1 if os.environ.get("TEST_REJECT_ATTEST") else 0)
elif name in ("dnf", "apt-get"):
    sys.exit(0)
elif name == "sudo":
    assert args[:4] == ["/usr/bin/python3", "-I", "-S", "-c"]
    if "TEST_CONFIRM" in os.environ:
        assert sys.stdin.read() == os.environ["TEST_CONFIRM"]
    cache = pathlib.Path(args[args.index("--install") - 1])
    assert cache.parts == (cache.name,) and pathlib.Path.cwd().name == "packages"
    cache = cache.absolute()
    data = cache.read_bytes()
    assert int(args[args.index("--size") + 1]) == len(data)
    assert args[args.index("--sha256") + 1] == hashlib.sha256(data).hexdigest()
    assert args[args.index("--release-tag") + 1].startswith("v0.")
    assert args[args.index("--commit") + 1] == os.environ["TEST_COMMIT"]
    # Record the installer selection and unprivileged input, not a root pathname.
    args = args[args.index("--install") + 1:] + [str(cache)]
    with open(os.environ["TEST_UNEXPECTED_SUDO"], "w") as f:
        json.dump(args, f)
    sys.exit(1 if os.environ.get("TEST_FAIL_INSTALL") else 0)
else:
    sys.exit("Unexpected executable: " + name)
'''


class BetaUpdateTests(unittest.TestCase):
    def setUp(self):
        temp = tempfile.TemporaryDirectory(prefix="vela-beta-updater-")
        self.addCleanup(temp.cleanup)
        self.root = Path(temp.name)
        bindir = self.root / "bin"
        bindir.mkdir()
        for name in ("curl", "git", "pacman", "rpm", "dpkg", "dpkg-query",
                     "dnf", "apt-get", "cosign", "flock", "sudo"):
            path = bindir / name
            path.write_text(MOCK)
            path.chmod(0o755)
        # Exercise the release updater on a synthetic OS, not the CI host.
        scripts = self.root / "scripts"
        scripts.mkdir()
        self.script = scripts / "vela-update-beta"
        self.os_release = self.root / "os-release"
        self.ostree = self.root / "ostree-booted"
        original = UPDATER.read_text()
        self.assertEqual(original.count("/etc/os-release"), 2)
        self.script.write_text(original.replace("/etc/os-release", str(self.os_release))
                               .replace("/run/ostree-booted", str(self.ostree)))
        self.verified = self.root / "verified.json"
        self.requests = self.root / "curl-requests"
        install_test_verifier(self.script, bindir)
        self.cpuinfo = install_test_cpu_check(self.root)
        self.awake = install_test_inhibitor(bindir)
        shutil.copyfile(ROOT / "packaging/vela-update-state", scripts / "vela-update-state")
        shutil.copyfile(ROOT / "packaging/vela-update-packages", scripts / "vela-update-packages")
        self.state = self.root / ".local/state/vela-update"
        self.calls = self.root / "sudo-called"
        releases = [
            {"tag_name": "v0.1.9", "prerelease": True, "draft": False},
            {"tag_name": "v0.1.11", "prerelease": True, "draft": False},
            {"tag_name": "v0.2.0", "prerelease": True, "draft": True},
            {"tag_name": "v1.0.0", "prerelease": False, "draft": False},
            {"tag_name": "v0.9.0-rc.1", "prerelease": True, "draft": False},
        ]
        self.env = {**os.environ,
                    "PATH": f"{bindir}:{os.environ['PATH']}",
                    "HOME": str(self.root),
                    "XDG_CACHE_HOME": str(self.root / "cache"),
                    "TEST_RELEASE_LIST": json.dumps(releases),
                    "TEST_COMMIT": COMMIT,
                    "TEST_UNEXPECTED_SUDO": str(self.calls),
                    "TEST_VERIFIED": str(self.verified),
                    "TEST_CURL_LOG": str(self.requests),
                    "TEST_SIGNED_MANIFEST": "0",
                    "TEST_INSTALLED": ""}
        self.configure_os("arch")
        # Keep updater state under this test's HOME even in parallel runs.
        self.env.pop("XDG_STATE_HOME", None)

    def run_update(self, *args):
        return subprocess.run(["sh", str(self.script), *args], env=self.env,
                              capture_output=True, text=True, timeout=20)

    def test_latest_beta_selected_by_numeric_semver_and_drafts_ignored(self):
        result = self.run_update("--channel", "beta", "--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertEqual(payload["channel"], "beta")
        self.assertEqual(payload["version"], "0.1.11")
        self.assertEqual(payload["tag"], "v0.1.11")
        self.assertEqual(payload["commit"], COMMIT)
        self.assertEqual(payload["schema_version"], 2)
        self.assertEqual(payload["status"], "not-installed")  # nothing installed
        self.assertEqual(payload["installed_package"], "")
        self.assertEqual(payload["changes"], [])
        self.assertIsNone(payload["error"])
        self.assertFalse(self.calls.exists())

    def test_same_installed_release_is_up_to_date(self):
        self.env["TEST_INSTALLED"] = "0.1.11-1"
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["status"], "up-to-date")
        self.assertFalse(self.calls.exists())

    def test_numbered_releases_are_discovered_with_either_github_flag(self):
        for prerelease in (False, True):
            with self.subTest(prerelease=prerelease):
                releases = json.loads(self.env["TEST_RELEASE_LIST"])
                for release in releases:
                    release["prerelease"] = prerelease
                self.env["TEST_RELEASE_LIST"] = json.dumps(releases)
                result = self.run_update("--check", "--json")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(result.stdout)["tag"], "v0.1.11")
                self.assertFalse(self.calls.exists())

    def test_reclassified_release_can_be_pinned_and_installed(self):
        releases = json.loads(self.env["TEST_RELEASE_LIST"])
        for release in releases:
            release["prerelease"] = False
        self.env["TEST_RELEASE_LIST"] = json.dumps(releases)
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.assertEqual(self.run_update("--check").returncode, 0)
        self.assertFalse(self.awake.exists())
        result = self.run_update("--tag=v0.1.11")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(self.calls.exists())
        self.assertTrue(self.verified.exists())
        self.assertTrue(awake_released(self.awake))

    def test_human_check_exit_codes(self):
        self.assertEqual(self.run_update("--check").returncode, 0)
        self.env["TEST_INSTALLED"] = "0.1.11-1"
        self.assertEqual(self.run_update("--check").returncode, 1)

    def test_pinned_release_does_not_advance(self):
        result = self.run_update("--check", "--json", "--tag=v0.1.9")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["tag"], "v0.1.9")

    def test_no_beta_release_does_not_install_anything(self):
        self.env["TEST_RELEASE_LIST"] = "[]"
        result = self.run_update("--check", "--json")
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("no official Beta", result.stderr)
        self.assertFalse(self.calls.exists())

    def test_rejects_unsupported_option(self):
        result = self.run_update("--channel", "experimental", "--check")
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.calls.exists())

    def test_missing_signed_manifest_blocks_install(self):
        result = self.run_update()
        self.assertNotEqual(result.returncode, 0)
        self.assertFalse(self.calls.exists())


    def configure_os(self, distro, version="", package_version="0.1.11", *, target=None):
        self.os_release.write_text("ID=" + distro + "\n" +
                                   ('VERSION_ID="' + version + '"\n' if version else ""))
        backend = target or distro
        self.env["TEST_OWNER"] = {"ubuntu": "dpkg-query", "fedora": "rpm"}.get(backend, "pacman")
        if backend == "fedora":
            if distro != "fedora":
                version = self.env["TEST_FEDORA_RELEASE"]
            self.env["TEST_PACKAGE"] = f"vela-{package_version}-1.fc{version}.x86_64.rpm"
            self.env["TEST_MANIFEST"] = "SHA256SUMS-fedora-45" if version == "45" else "SHA256SUMS-fedora"
        elif backend == "ubuntu":
            self.env["TEST_PACKAGE"] = "vela_0.1.11_amd64.deb"
            self.env["TEST_MANIFEST"] = "SHA256SUMS-ubuntu"
        elif backend == "arch":
            self.env["TEST_PACKAGE"] = "vela-0.1.11-1-x86_64.pkg.tar.zst"
            self.env["TEST_MANIFEST"] = "SHA256SUMS"

    def test_beta_release_after_first_page_is_discovered(self):
        releases = [
            {"tag_name": f"v0.1.{n}", "prerelease": True, "draft": False}
            for n in range(100)
        ]
        releases.append({"tag_name": "v0.99.0", "prerelease": True, "draft": False})
        self.env["TEST_RELEASE_LIST"] = json.dumps(releases)
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["tag"], "v0.99.0")

    def test_beta_interactive_recipe_has_a_readonly_pager_with_quit_hint(self):
        pager = self.root / "bin/less"
        pager.write_text(
            "#!/usr/bin/env python3\n"
            "import json, os, pathlib, sys\n"
            "pathlib.Path(os.environ['TEST_PAGER_CAPTURE']).write_text(sys.stdin.read())\n"
            "pathlib.Path(os.environ['TEST_PAGER_ARGS']).write_text(json.dumps("
            "{'args': sys.argv[1:], 'secure': os.getenv('LESSSECURE'), "
            "'options': os.getenv('LESS')}))\n")
        pager.chmod(0o755)
        capture = self.root / "recipe-preview.txt"
        options = self.root / "pager-options.json"
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_PAGER_CAPTURE=str(capture),
                        TEST_PAGER_ARGS=str(options))
        master, slave = pty.openpty()
        try:
            result = subprocess.run(
                ["sh", str(self.script)], env=self.env,
                stdin=slave, stdout=slave, stderr=subprocess.PIPE,
                text=True, timeout=30)
        finally:
            os.close(slave)
            os.close(master)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("pkgname=vela", capture.read_text())
        pager_options = json.loads(options.read_text())
        args = pager_options["args"]
        self.assertEqual(args[args.index("-P") + 1],
                         "Scroll with arrows or PgUp/PgDn | [q] Close and continue")
        self.assertEqual(pager_options["secure"], "1")
        self.assertEqual(pager_options["options"], "")
        self.assertTrue(self.verified.exists())

    def test_beta_install_shows_pinned_arch_pkgbuild(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("Beta packaging recipe for arch at v0.1.11 (" + COMMIT + ")", result.stdout)
        self.assertIn("--- packaging/arch/PKGBUILD.beta ---", result.stdout)
        self.assertIn("pkgname=vela", result.stdout)

    def test_beta_install_shows_fedora_spec_and_ubuntu_cpack(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.configure_os("fedora", "45")
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--- packaging/fedora/vela.spec ---", result.stdout)
        self.assertIn("Name: vela", result.stdout)
        self.configure_os("ubuntu", "26.10")
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--- packaging/ubuntu/build-depends ---", result.stdout)
        self.assertIn("--- CMakeLists.txt ---", result.stdout)
        self.assertIn('set(CPACK_GENERATOR "DEB")', result.stdout)

    def test_beta_recipe_outage_does_not_bypass_signature_or_block_install(self):
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_RECIPE_MISSING="1")
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("couldn't display packaging/arch/PKGBUILD.beta", result.stderr)
        self.assertTrue(self.verified.exists())

    def test_beta_check_json_has_no_package_recipe(self):
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["commit"], COMMIT)
        self.assertNotIn("packaging recipe", result.stdout.lower())

    def test_arch_confirmation_reaches_sudo_on_stdin(self):
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_CONFIRM="y\n" * 20)
        result = subprocess.run(["sh", str(self.script)], env=self.env, input=self.env["TEST_CONFIRM"],
                                capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.calls.read_text())[:-1], ["pacman", "-U"])

    def test_user_only_cosign_rejected_before_authorization(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        user_bin = self.root / "user-bin"
        user_bin.mkdir()
        (self.root / "bin/cosign").rename(user_bin / "cosign")
        self.env["PATH"] = f"{user_bin}:{self.env['PATH']}"
        result = self.run_update()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("cosign", result.stderr.lower())
        self.assertFalse(self.calls.exists())

    def test_signed_arch_beta_installs_successfully(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.calls.read_text())[:2], ["pacman", "-U"])
        verified = json.loads(self.verified.read_text())
        self.assertEqual(verified[verified.index("--certificate-github-workflow-ref") + 1], "refs/tags/v0.1.11")
        self.assertEqual(verified[verified.index("--certificate-github-workflow-sha") + 1], COMMIT)


    def test_arch_experimental_to_beta_replaces_in_one_transaction(self):
        self.env["TEST_EXP_INSTALLED"] = "1"
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update("--channel", "beta")
        self.assertEqual(result.returncode, 0, result.stderr)
        args = json.loads(self.calls.read_text())
        self.assertEqual(args[:4], ["pacman", "--noconfirm", "--ask=4", "-U"])
        self.assertTrue(self.verified.exists())

    def test_fedora_uses_dnf_even_if_pacman_exists(self):
        self.configure_os("fedora", "44")
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.calls.read_text())[:4],
                         ["dnf", "install", "-y", "--allowerasing"])

    def test_fedora_45_selects_native_signed_rpm(self):
        self.configure_os("fedora", "45")
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(".fc45.x86_64.rpm", json.loads(self.calls.read_text())[-1])

    def test_force_reinstalls_the_same_native_beta(self):
        cases = [
            ("fedora", "44", "0.1.11-1.fc44", ["dnf", "reinstall", "-y"]),
            ("fedora", "45", "0.1.11-1.fc45", ["dnf", "reinstall", "-y"]),
            ("ubuntu", "26.10", "0.1.11", ["apt-get", "install", "-y", "--reinstall"]),
        ]
        for distro, release, installed, command in cases:
            with self.subTest(distro=distro, release=release):
                self.configure_os(distro, release)
                self.env.update(TEST_INSTALLED=installed, TEST_SIGNED_MANIFEST="1")
                self.calls.unlink(missing_ok=True)
                result = self.run_update("--tag=v0.1.11")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertFalse(self.calls.exists())
                result = self.run_update("--tag=v0.1.11", "--force")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(self.calls.read_text())[:-1], command)

    def test_force_keeps_install_for_a_different_rpm_release(self):
        self.configure_os("fedora", "45")
        for installed in ("0.1.11-1.fc44", "0.1.11-2.fc45", "0.1.9-1.fc45", "0.2.0-1.fc45"):
            with self.subTest(installed=installed):
                self.env.update(TEST_INSTALLED=installed, TEST_SIGNED_MANIFEST="1")
                self.calls.unlink(missing_ok=True)
                result = self.run_update("--tag=v0.1.11", "--force")
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(self.calls.read_text())[:-1],
                                 ["dnf", "install", "-y", "--allowerasing"])

    def test_fedora_distro_upgrade_reinstalls_same_version_for_new_release(self):
        self.configure_os("fedora", "45")
        self.env["TEST_INSTALLED"] = "0.1.11-1.fc44"
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        check = self.run_update("--check", "--json")
        self.assertEqual(check.returncode, 0, check.stderr)
        self.assertEqual(json.loads(check.stdout)["status"], "update-available")
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn(".fc45.x86_64.rpm", json.loads(self.calls.read_text())[-1])


    def test_fedora_beta_both_release_lines_select_native_signed_rpms(self):
        # These are the same packaged code paths used after backport to
        # release/0.1 (v0.1.2) and directly on main (v0.2.0).
        for project_version in ("0.1.2", "0.2.0"):
            for fedora_release in ("44", "45"):
                with self.subTest(beta=project_version, fedora=fedora_release):
                    self.configure_os("fedora", fedora_release,
                                      package_version=project_version)
                    self.env["TEST_RELEASE_LIST"] = json.dumps([
                        {"tag_name": "v" + project_version,
                         "prerelease": True, "draft": False}
                    ])
                    self.env["TEST_INSTALLED"] = "0.1.1-1.fc" + fedora_release
                    self.env["TEST_SIGNED_MANIFEST"] = "1"
                    self.calls.unlink(missing_ok=True)
                    self.verified.unlink(missing_ok=True)

                    check = self.run_update("--check", "--json")
                    self.assertEqual(check.returncode, 0, check.stderr)
                    state = json.loads(check.stdout)
                    self.assertEqual(state["version"], project_version)
                    self.assertEqual(state["status"], "update-available")
                    self.assertFalse(self.calls.exists())

                    install = self.run_update()
                    self.assertEqual(install.returncode, 0, install.stderr)
                    args = json.loads(self.calls.read_text())
                    self.assertEqual(args[:4], ["dnf", "install", "-y", "--allowerasing"])
                    self.assertEqual(
                        Path(args[-1]).name,
                        f"vela-{project_version}-1.fc{fedora_release}.x86_64.rpm")
                    verification = json.loads(self.verified.read_text())
                    self.assertEqual(verification[verification.index("--certificate-github-workflow-ref") + 1],
                                     "refs/tags/v" + project_version)
                    self.assertEqual(verification[verification.index("--certificate-github-workflow-sha") + 1],
                                     COMMIT)

    def test_fedora_45_same_beta_version_migrates_fc44_for_both_release_lines(self):
        for project_version in ("0.1.2", "0.2.0"):
            with self.subTest(beta=project_version):
                self.configure_os("fedora", "45", package_version=project_version)
                self.env["TEST_RELEASE_LIST"] = json.dumps([
                    {"tag_name": "v" + project_version,
                     "prerelease": True, "draft": False}
                ])
                self.env["TEST_INSTALLED"] = project_version + "-1.fc44"
                self.env["TEST_SIGNED_MANIFEST"] = "1"
                self.calls.unlink(missing_ok=True)
                self.verified.unlink(missing_ok=True)

                check = self.run_update("--check", "--json")
                self.assertEqual(check.returncode, 0, check.stderr)
                self.assertEqual(json.loads(check.stdout)["status"], "update-available")
                install = self.run_update()
                self.assertEqual(install.returncode, 0, install.stderr)
                self.assertEqual(Path(json.loads(self.calls.read_text())[-1]).name,
                                 f"vela-{project_version}-1.fc45.x86_64.rpm")

    def test_ubuntu_uses_apt_even_if_pacman_exists(self):
        self.configure_os("ubuntu", "26.10")
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.calls.read_text())[:-1], ["apt-get", "install", "-y"])

    def test_beta_reads_installed_version_after_taking_lock(self):
        self.configure_os("ubuntu", "26.10")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_INSTALLED="0.1.9", TEST_UPDATED_AT_LOCK="1")
        result = self.run_update()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("refusing implicit downgrade", result.stderr)
        self.assertFalse(self.calls.exists())
        # A deliberately selected older release remains installable.
        result = self.run_update("--tag=v0.1.11")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--allow-downgrades", json.loads(self.calls.read_text()))

    def test_implicit_beta_update_cannot_reinstall_a_removed_package(self):
        dispatcher = self.script.with_name("vela-update")
        shutil.copyfile(UPDATER.with_name("vela-update"), dispatcher)
        self.env.update(TEST_INSTALLED="0.1.9", TEST_REMOVED_AT_LOCK="1", TEST_SIGNED_MANIFEST="1")
        result = subprocess.run(["sh", str(dispatcher)], env=self.env, input="",
                                capture_output=True, text=True, timeout=20)
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("changed", result.stderr)
        self.assertFalse(self.calls.exists())
        self.assertFalse(self.requests.exists())

    def test_beta_refuses_install_if_package_changed_during_download(self):
        self.configure_os("ubuntu", "26.10")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_INSTALLED="0.1.9", TEST_UPDATED_DURING_DOWNLOAD="1")
        result = self.run_update()
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("changed during this update", result.stderr)
        self.assertFalse(self.calls.exists())

    def test_partial_deb_requires_explicit_rollback_even_on_retry(self):
        self.configure_os("ubuntu", "26.10")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_INSTALLED="0.2.0", TEST_DEB_STATUS="install ok unpacked")
        result = self.run_update("--force")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.read_state("install.json")["error"]["code"], "downgrade-refused")
        self.assertFalse(self.calls.exists())
        for state in ("unpacked", "half-installed", "half-configured", "triggers-awaited", "triggers-pending"):
            with self.subTest(state=state):
                self.env["TEST_DEB_STATUS"] = "install ok " + state
                retry = [] if state == "unpacked" else ["--force"]
                result = self.run_update("--tag=v0.1.11", *retry)
                self.assertEqual(result.returncode, 0, result.stderr)
                self.assertEqual(json.loads(self.calls.read_text())[:-1],
                                 ["apt-get", "install", "-y", "--allow-downgrades"])
                self.calls.unlink()

    def test_partial_deb_uses_debian_revision_for_rollback(self):
        self.configure_os("debian", "13", target="ubuntu")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_INSTALLED="0.1.11-1", TEST_DEB_STATUS="install ok unpacked")
        result = self.run_update("--allow-unsupported=ubuntu", "--tag=v0.1.11", "--force")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertIn("--allow-downgrades", json.loads(self.calls.read_text()))

    def test_partial_deb_at_target_is_not_current_or_a_downgrade(self):
        self.configure_os("ubuntu", "26.10")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_INSTALLED="0.1.11", TEST_DEB_STATUS="install ok unpacked")
        report = json.loads(self.run_update("--check", "--json").stdout)
        self.assertEqual(report["status"], "update-available")
        self.assertEqual(report["installed_version"], "")
        result = self.run_update("--tag=v0.1.11")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(self.calls.read_text())[:-1], ["apt-get", "install", "-y", "--reinstall"])

    def test_partial_deb_version_change_during_download_stops_install(self):
        self.configure_os("ubuntu", "26.10")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_INSTALLED="0.1.9", TEST_UPDATED_DURING_DOWNLOAD="1",
                        TEST_DEB_STATUS="install ok half-configured")
        result = self.run_update("--tag=v0.1.11")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(self.read_state("install.json")["error"]["code"], "busy")
        self.assertFalse(self.calls.exists())

    def test_unsupported_distributions_and_versions_are_rejected(self):
        for distro, version in (("fedora", "43"), ("ubuntu", "24.04"),
                                ("debian", "13")):
            with self.subTest(distro=distro):
                self.configure_os(distro, version)
                result = self.run_update("--check")
                self.assertNotEqual(result.returncode, 0)
                self.assertFalse(self.calls.exists())

    def test_unsupported_install_uses_only_the_requested_native_package(self):
        # All three package managers are present. The derivative's VERSION_ID
        # need not match the Fedora release its RPMs target.
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_FEDORA_RELEASE="45")
        for distro, version, backend, manager in (
                ("manjaro", "", "arch", "pacman"), ("debian", "13", "ubuntu", "apt-get"),
                ("ubuntu", "24.04", "ubuntu", "apt-get"), ("nobara", "44", "fedora", "dnf")):
            with self.subTest(distro=distro):
                self.configure_os(distro, version, target=backend)
                self.calls.unlink(missing_ok=True)
                self.verified.unlink(missing_ok=True)
                self.assertEqual(self.run_update("--force").returncode, 1)
                self.assertFalse(self.calls.exists())
                install = self.run_update("--allow-unsupported=" + backend)
                self.assertEqual(install.returncode, 0, install.stderr)
                self.assertIn("WARNING", install.stderr)
                self.assertTrue(self.verified.exists())
                self.assertEqual(json.loads(self.calls.read_text())[0], manager)

    def test_unsupported_install_cannot_change_family_or_guess_a_fedora_release(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        for distro, version, backend, rpm in (
                ("arch", "", "ubuntu", ""), ("ubuntu", "24.04", "arch", ""),
                ("fedora", "46", "fedora", "45"), ("nobara", "45", "fedora", "46")):
            with self.subTest(distro=distro):
                self.configure_os(distro, version)
                self.env["TEST_FEDORA_RELEASE"] = rpm
                self.assertEqual(self.run_update("--allow-unsupported=" + backend).returncode, 1)
        self.assertFalse(self.requests.exists())
        self.assertFalse(self.calls.exists())

    def test_beta_refuses_to_replace_another_managers_experimental(self):
        self.configure_os("debian", "13", target="ubuntu")
        self.env.update(TEST_OWNER="pacman", TEST_EXP_INSTALLED="1", TEST_SIGNED_MANIFEST="1")
        result = self.run_update("--channel", "beta", "--allow-unsupported=ubuntu")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("package conflict", result.stderr)
        self.assertFalse(self.requests.exists())
        self.assertFalse(self.calls.exists())

    def test_beta_rechecks_the_channel_seen_by_the_installer(self):
        self.env.update(TEST_EXP_INSTALLED="1", TEST_SIGNED_MANIFEST="1", VELA_EXPECTED_PACKAGE="none")
        result = self.run_update("--channel", "beta", "--allow-unsupported=arch")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertIn("changed", result.stderr)
        self.assertFalse(self.requests.exists())
        self.assertFalse(self.calls.exists())
        self.env["VELA_EXPECTED_PACKAGE"] = "vela-git"
        result = self.run_update("--channel", "beta", "--allow-unsupported=arch")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(self.calls.exists())

    def test_unsupported_install_refuses_ostree(self):
        self.ostree.touch()
        self.configure_os("fedora", "45")
        result = self.run_update("--allow-unsupported=fedora")
        self.assertEqual(result.returncode, 1)
        self.assertIn("OSTree", result.stderr)
        self.assertFalse(self.requests.exists())
        self.assertFalse(self.calls.exists())

    def test_unsupported_retry_keeps_channel_and_target(self):
        self.configure_os("debian", "13", target="ubuntu")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_FAIL_INSTALL="1")
        result = self.run_update("--allow-unsupported=ubuntu")
        self.assertEqual(result.returncode, 1)
        self.assertIn("sh packaging/vela-update --channel beta --allow-unsupported=ubuntu", result.stderr)

    def test_unsupported_install_keeps_cpu_and_signature_checks(self):
        self.configure_os("manjaro")
        self.env.update(TEST_SIGNED_MANIFEST="1", TEST_REJECT_ATTEST="1")
        self.assertEqual(self.run_update("--allow-unsupported=arch").returncode, 1)
        self.assertTrue(self.verified.exists())
        self.verified.unlink()
        set_cpu(self.cpuinfo, CPU_V2)
        result = self.run_update("--allow-unsupported=arch")
        self.assertIn("docs/hardware.md#older-cpus", result.stderr)
        self.assertFalse(self.verified.exists())
        self.assertFalse(self.calls.exists())

    def test_unsupported_backend_requires_a_known_target_and_an_install(self):
        for args in (("--allow-unsupported=other",), ("--allow-unsupported=arch", "--check")):
            with self.subTest(args=args):
                self.assertEqual(self.run_update(*args).returncode, 2)
        self.assertFalse(self.requests.exists())

    def test_newer_installed_beta_is_not_silently_downgraded(self):
        self.env["TEST_INSTALLED"] = "0.2.0-1"
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertEqual(json.loads(result.stdout)["status"], "downgrade-available")
        result = self.run_update()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("refusing implicit downgrade", result.stderr)
        self.assertFalse(self.calls.exists())

    def test_explicit_pinned_downgrade_is_allowed(self):
        self.env["TEST_INSTALLED"] = "0.2.0-1"
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update("--tag=v0.1.11")
        self.assertEqual(result.returncode, 0, result.stderr)
        self.assertTrue(self.calls.exists())

    def test_corrupted_download_fails_before_attestation(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_CORRUPT"] = "1"
        self.assertNotEqual(self.run_update().returncode, 0)
        self.assertFalse(self.calls.exists())
        self.assertFalse(self.verified.exists())

    def test_invalid_checksum_fails_before_install(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_BAD_DIGEST"] = "1"
        self.assertNotEqual(self.run_update().returncode, 0)
        self.assertFalse(self.calls.exists())

    def test_rejected_signature_fails_before_install(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_REJECT_ATTEST"] = "1"
        self.assertNotEqual(self.run_update().returncode, 0)
        self.assertTrue(self.verified.exists())
        self.assertFalse(self.calls.exists())

    def test_modified_bootstrap_verifier_never_runs_under_sudo(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        with (self.script.parent / "verify-attestation.py").open("a") as script:
            script.write("# unexpected change\n")
        result = self.run_update()
        self.assertNotEqual(result.returncode, 0)
        self.assertIn("bootstrap verifier", result.stderr)
        self.assertFalse(self.calls.exists())

    def test_verified_package_is_kept_for_rollback(self):
        packages = self.root / "cache/vela-update/packages"
        packages.mkdir(parents=True)
        for index, name in enumerate(("vela-0.1.5-1-x86_64.pkg.tar.zst",
                                      "vela-0.1.6-1-x86_64.pkg.tar.zst",
                                      "vela-0.1.7-1-x86_64.pkg.tar.zst",
                                      "vela-git-0.1.0.r1.gabcdef0-1-x86_64.pkg.tar.zst")):
            (packages / name).touch()
            os.utime(packages / name, (1000 + index, 1000 + index))
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        result = self.run_update()
        self.assertEqual(result.returncode, 0, result.stderr)
        installed = json.loads(self.calls.read_text())[-1]
        self.assertEqual(Path(installed), packages / "vela-0.1.11-1-x86_64.pkg.tar.zst")
        # Three Beta packages, newest first; Experimental's are not Beta's.
        self.assertEqual(sorted(path.name for path in packages.iterdir()),
                         ["vela-0.1.11-1-x86_64.pkg.tar.zst",
                          "vela-0.1.6-1-x86_64.pkg.tar.zst",
                          "vela-0.1.7-1-x86_64.pkg.tar.zst",
                          "vela-git-0.1.0.r1.gabcdef0-1-x86_64.pkg.tar.zst"])

    def test_failed_install_keeps_verified_package_to_retry(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_FAIL_INSTALL"] = "1"
        result = self.run_update()
        self.assertNotEqual(result.returncode, 0)
        cached = self.root / "cache/vela-update/packages/vela-0.1.11-1-x86_64.pkg.tar.zst"
        self.assertTrue(cached.is_file())
        self.assertIn("vela-update --channel beta --tag=v0.1.11 --force", result.stderr)
        self.assertNotIn("sudo pacman", result.stderr)

    def test_unverified_package_is_never_kept(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_REJECT_ATTEST"] = "1"
        self.assertNotEqual(self.run_update().returncode, 0)
        self.assertFalse((self.root / "cache/vela-update/packages").exists())

    def test_package_manager_failure_is_not_reported_as_success(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_FAIL_INSTALL"] = "1"
        self.assertNotEqual(self.run_update().returncode, 0)
        self.assertTrue(self.calls.exists())

    # Schema 2 and the state files (docs/updates.md §5).

    def read_state(self, name):
        return json.loads((self.state / name).read_text())

    def test_check_reports_installed_package_and_release_notes(self):
        self.env["TEST_INSTALLED"] = "0.1.9-1"
        releases = json.loads(self.env["TEST_RELEASE_LIST"])
        for release in releases:
            release["body"] = "Notes of " + release["tag_name"]
        releases.append({"tag_name": "v0.1.10", "prerelease": True, "draft": False, "body": "Ten"})
        # A reclassified latest release and older prereleases contribute notes.
        for release in releases:
            if release["tag_name"] == "v0.1.11":
                release["prerelease"] = False
        self.env["TEST_RELEASE_LIST"] = json.dumps(releases)
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertEqual(payload["status"], "update-available")
        self.assertEqual(payload["installed_package"], "vela")
        self.assertEqual(payload["installed_version"], "0.1.9-1")
        # Every release newer than the installed one, newest first; never a
        # draft, a stable 1.0 or a release candidate.
        self.assertEqual(payload["notes"], [{"version": "0.1.11", "text": "Notes of v0.1.11"},
                                            {"version": "0.1.10", "text": "Ten"}])
        self.assertEqual(self.read_state("check.json"), payload)
        self.assertFalse((self.state / "run.json").exists())

    def test_vela_git_providing_vela_is_not_taken_for_beta(self):
        self.env["TEST_EXP_INSTALLED"] = "1"
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 1, result.stderr)
        self.assertEqual(json.loads(result.stdout)["error"]["code"], "busy")
        self.assertFalse(self.requests.exists())
        result = self.run_update("--channel", "beta", "--check", "--json")
        self.assertEqual(result.returncode, 0, result.stderr)
        payload = json.loads(result.stdout)
        self.assertEqual(payload["status"], "update-available")
        self.assertEqual(payload["installed_package"], "vela-git")
        self.assertEqual(payload["installed_version"], "0.1.0.r1.gabcdef0-1")
        self.assertEqual([n["version"] for n in payload["notes"]], ["0.1.11"])

    def test_failed_check_is_json_with_a_code_and_exit_1(self):
        for status, code in (("403", "rate-limited"), ("429", "rate-limited"), ("500", "network")):
            with self.subTest(status=status):
                self.env["TEST_API_STATUS"] = status
                result = self.run_update("--check", "--json")
                self.assertEqual(result.returncode, 1, result.stderr)
                payload = json.loads(result.stdout)
                self.assertEqual(payload["status"], "error")
                self.assertEqual(payload["error"]["code"], code)
                self.assertEqual(self.read_state("check.json")["error"]["code"], code)
        self.env.pop("TEST_API_STATUS")
        self.env["TEST_RELEASE_LIST"] = "[]"
        payload = json.loads(self.run_update("--check", "--json").stdout)
        self.assertEqual(payload["error"]["code"], "not-found")

    def test_busy_check_reports_without_touching_the_state(self):
        self.run_update("--check", "--json")
        before = (self.state / "check.json").read_text()
        self.env["TEST_BUSY"] = "1"
        result = self.run_update("--check", "--json")
        self.assertEqual(result.returncode, 1)
        self.assertEqual(json.loads(result.stdout)["error"]["code"], "busy")
        self.assertEqual((self.state / "check.json").read_text(), before)

    def test_human_check_writes_check_json_too(self):
        self.env["TEST_INSTALLED"] = "0.1.11-1"
        self.assertEqual(self.run_update("--check").returncode, 1)
        self.assertEqual(self.read_state("check.json")["status"], "up-to-date")

    def test_install_records_its_result(self):
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        self.env["TEST_INSTALLED"] = "0.1.9-1"
        self.assertEqual(self.run_update().returncode, 0)
        install = self.read_state("install.json")
        self.assertEqual(install["result"], "success")
        self.assertEqual(install["channel"], "beta")
        self.assertIsNone(install["error"])
        self.assertFalse((self.state / "run.json").exists())

    def test_failed_installs_record_why(self):
        cases = (({"TEST_REJECT_ATTEST": "1"}, "verification-failed"),
                 ({"TEST_CORRUPT": "1"}, "verification-failed"),
                 ({"TEST_FAIL_INSTALL": "1"}, "install-failed"),
                 ({"TEST_SIGNED_MANIFEST": "0"}, "not-found"))
        for extra, code in cases:
            with self.subTest(code=code, extra=extra):
                env = dict(self.env)
                self.env.update({"TEST_SIGNED_MANIFEST": "1", **extra})
                self.assertEqual(self.run_update().returncode, 1)
                install = self.read_state("install.json")
                self.assertEqual(install["result"], "failed")
                self.assertEqual(install["error"]["code"], code)
                self.env = env

    def test_old_cpu_stops_before_the_download(self):
        # Beta packages are x86-64-v3 and Beta never compiles.
        set_cpu(self.cpuinfo, CPU_V2)
        self.env["TEST_SIGNED_MANIFEST"] = "1"
        check = self.run_update("--channel", "beta", "--check", "--json")
        self.assertEqual(json.loads(check.stdout)["status"], "not-installed")
        result = self.run_update("--channel", "beta")
        self.assertEqual(result.returncode, 1)
        self.assertIn("docs/hardware.md#older-cpus", result.stderr)
        self.assertNotIn("xperimental", result.stderr)
        self.assertNotIn("Beta packaging recipe", result.stdout)
        # Only the list of releases: no recipe, checksums or package.
        for url in self.requests.read_text().splitlines():
            self.assertIn("/releases?per_page=100&page=", url)
        self.assertFalse(self.verified.exists())
        self.assertFalse(self.calls.exists())
        self.assertEqual(self.read_state("install.json")["error"]["code"], "unsupported")

    def test_refused_downgrade_has_its_code(self):
        self.env["TEST_INSTALLED"] = "0.2.0-1"
        self.assertEqual(self.run_update().returncode, 1)
        self.assertEqual(self.read_state("install.json")["error"]["code"], "downgrade-refused")


if __name__ == "__main__":
    unittest.main()
