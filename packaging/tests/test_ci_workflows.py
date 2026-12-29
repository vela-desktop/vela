#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Guard build job structure and ownership of the updater contract suite."""

from collections import Counter
import os
from pathlib import Path
import re
import shlex
import shutil
import subprocess
import sys
import tempfile
import textwrap
import unittest
from unittest.mock import patch


ROOT = Path(__file__).resolve().parents[2]


class CIUpdaterTestOwnership(unittest.TestCase):
    def test_partial_distro_builds_keep_the_cpu_benchmarks_and_rhi(self):
        for workflow, job in (("fedora.yml", "fedora"), ("ubuntu.yml", "ubuntu-build")):
            with self.subTest(workflow=workflow):
                steps = job_steps(workflow, job)
                self.assertNotIn("VELA_BUILD_GPU_TEST_TOOLS=OFF", steps)
                self.assertIn("--target ${{ github.event_name == 'pull_request' && "
                              "'vela-desktop vela-cpu-tests vela-text-rendering-test' || 'all' }}", steps)
                self.assertLess(steps.index("vela-cpu-tests"), steps.index("ctest --test-dir"))
                if workflow == "ubuntu.yml":
                    self.assertLess(steps.index("cpack --config"), steps.index("vela-cpu-tests"))

    def test_build_dependencies_wait_for_the_source_filter(self):
        workflows = ROOT / ".github/workflows"
        for filename, jobs in {
            "build.yml": ("build", "package", "fedora-package"),
            "fedora.yml": ("fedora",),
            "static-analysis.yml": ("native-part", "qt-part"),
            "sanitizers.yml": ("asan-ubsan",),
            "nix.yml": ("nix",),
        }.items():
            workflow = (workflows / filename).read_text()
            for name in jobs:
                with self.subTest(workflow=filename, job=name):
                    job = workflow.split(f"\n  {name}:\n", 1)[1]
                    job = re.split(r"\n  [\w-]+:\n", job, maxsplit=1)[0]
                    steps = job.split("\n      - ")[1:]
                    source = next(i for i, step in enumerate(steps)
                                  if "id: sources" in step or step.startswith("*sources"))
                    if name == "qt-part":
                        self.assertGreater(steps.index("*dependencies"), source)
                        continue
                    dependencies = next(i for i, step in enumerate(steps)
                                        if "$DEPENDENCIES" in step or "cmake ninja" in step
                                        or ".github/images/analysis/packages" in step
                                        or "packaging tools" in step.lower() or "docker run" in step
                                        or "scripts/ci/nix-run.sh" in step)
                    self.assertGreater(dependencies, source)
                    self.assertIn("if: steps.sources.outputs.heavy == 'true'", steps[dependencies])
                    if name == "nix":
                        self.assertIn("bash scripts/ci/nix-run.sh", steps[dependencies])
                        self.assertIn("docker run", (ROOT / "scripts/ci/nix-run.sh").read_text())

    def test_parallel_runner_discovers_classes_once_and_reports_failure(self):
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            script = Path("scripts/ci/packaging-tests.py")
            (root / script.parent).mkdir(parents=True)
            shutil.copyfile(ROOT / script, root / script)
            tests = root / "packaging/tests"
            tests.mkdir(parents=True)
            (tests / "test_new.py").write_text(textwrap.dedent("""\
                import unittest

                class First(unittest.TestCase):
                    def test_one(self):
                        self.fail("sample failure")
                    def test_two(self):
                        pass

                class Second(unittest.TestCase):
                    def test_three(self):
                        pass
            """))
            result = subprocess.run([sys.executable, script], cwd=root, capture_output=True, text=True)
            self.assertEqual(result.returncode, 1, result.stderr)
            self.assertIn("AssertionError: sample failure", result.stdout)
            for name in ("test_one", "test_two", "test_three"):
                lines = [line for line in result.stdout.splitlines() if line.startswith(f"{name} (test_new.")]
                self.assertEqual(len(lines), 1, result.stdout)

    def test_build_job_names_are_unique(self):
        """Reject duplicated job keys instead of accepting a silently overwritten workflow."""
        jobs = (ROOT / ".github/workflows/build.yml").read_text().split("\njobs:\n", 1)[1]
        names = re.findall(r"^  ([\w-]+):\s*$", jobs, re.M)
        duplicates = [name for name, count in Counter(names).items() if count > 1]
        self.assertFalse(duplicates, f"Duplicate build jobs: {duplicates}")

    def test_fedora_44_and_45_are_both_release_gates(self):
        build = (ROOT / ".github/workflows/build.yml").read_text()
        fedora = (ROOT / ".github/workflows/fedora.yml").read_text()
        for workflow in (build, fedora):
            self.assertIn("fedora: 44", workflow)
            self.assertIn("fedora: 45", workflow)
        self.assertIn("artifact: vela-fedora-rpm", build)
        self.assertIn("artifact: vela-fedora-45-rpm", build)
        self.assertIn("SHA256SUMS-fedora-45", build)
        self.assertIn("fedora-package-smoke", build)
        self.assertIn("fedora-tests, fedora-package, fedora-package-smoke", build)
        self.assertIn("updater_fixtures: true", build)
        for fixture in ("ci-updater-local-build.sh", "ci-dnf-transactions.sh"):
            with self.subTest(fixture=fixture):
                self.assertIn(fixture, fedora)
                self.assertNotIn(fixture, build)

    def test_package_builds_start_early_but_beta_waits_for_contracts(self):
        build = (ROOT / ".github/workflows/build.yml").read_text()
        for name in ("package", "fedora-package", "fedora-package-45"):
            with self.subTest(job=name):
                self.assertRegex(build, rf"(?m)^  {name}:\n    needs: changes$")
        publish = build.split("\n  publish-beta:\n", 1)[1]
        dependencies = re.search(r"(?m)^    needs: \[([^\]]+)\]$", publish)
        self.assertIsNotNone(dependencies)
        self.assertIn("packaging-tests", dependencies[1].split(", "))

    def test_each_smoke_waits_only_for_its_package_and_release_metadata(self):
        build = (ROOT / ".github/workflows/build.yml").read_text()
        publish = build.split("\n  publish-beta:\n", 1)[1]
        needs = re.search(r"(?m)^    needs: \[([^\]]+)\]$", publish)[1].split(", ")
        for package, smoke in (("package", "package-smoke"),
                               ("fedora-package", "fedora-package-smoke"),
                               ("fedora-package-45", "fedora-package-smoke-45")):
            with self.subTest(job=smoke):
                self.assertIn(f"\n  {smoke}:\n    needs: [changes, {package}]\n", build)
                self.assertIn(package, needs)
                self.assertIn(smoke, needs)

    def test_source_filter_on_the_pr_merge_and_without_parents(self):
        script = ROOT / "scripts/ci/source-changes.sh"
        with tempfile.TemporaryDirectory() as work:
            root = Path(work)
            # A hook can point Git at the caller's index even after changing cwd.
            index = root / "caller-index"
            index.write_bytes(b"sentinel")
            self.enterContext(patch.dict(os.environ, GIT_INDEX_FILE=str(index)))
            git_env = {"PATH": os.environ["PATH"], "HOME": work,
                       "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1"}

            def git(*args):
                return subprocess.check_output(
                    ["git", "-c", "user.name=Test", "-c", "user.email=test@example.org",
                     "-c", "commit.gpgsign=false", *args], cwd=root, env=git_env, text=True).strip()

            def check(expected, event="pull_request"):
                output = root / "output"
                output.write_text("")
                env = dict(git_env, GITHUB_EVENT_NAME=event, GITHUB_OUTPUT=str(output))
                subprocess.run(["bash", script], cwd=root, env=env, check=True)
                self.assertEqual(output.read_text().strip(), f"heavy={expected}")

            git("init", "--quiet", "-b", "base")
            (root / "file.c").write_text("code")
            git("add", "file.c")
            git("commit", "-qm", "base")
            check("true")
            for branch, path, expected in (
                ("readme", "README.md", "false"),
                ("guide", "docs/guides/shortcuts.md", "false"),
                ("image", "docs/screenshots/example.png", "false"),
                ("shortcuts", "docs/shortcuts.md", "true"),
                ("source", "new.c", "true"),
            ):
                git("switch", "-qc", branch)
                (root / path).parent.mkdir(parents=True, exist_ok=True)
                (root / path).write_text("change")
                git("add", path)
                git("commit", "-qm", branch)
                git("switch", "-q", "base")
                git("merge", "--no-ff", "-qm", "merge", branch)
                with self.subTest(path=path):
                    check(expected)
                    check("true", "push")
            self.assertEqual(index.read_bytes(), b"sentinel")

    def test_fedora_beta_tag_pipeline_is_version_independent(self):
        # 0.1.2 is built from release/0.1 and 0.2.0 from main. Neither
        # release number should be embedded in the RPM or release asset names.
        build = (ROOT / ".github/workflows/build.yml").read_text()
        spec = (ROOT / "packaging/fedora/vela.spec").read_text()
        self.assertIn("tags: ['v0.*', 'rehearsal/v0.*']", build)
        self.assertIn('version="$VELA_BETA_VERSION"', build)
        self.assertIn('test "$version" = "$VELA_BETA_VERSION"', build)
        self.assertIn("fedora44_packages=(vela-[0-9]*.fc44.x86_64.rpm)", build)
        self.assertIn("fedora45_packages=(vela-[0-9]*.fc45.x86_64.rpm)", build)
        self.assertIn("Version:        %{vela_version}", spec)
        self.assertIn("Release:        1%{?dist}", spec)
        self.assertIn("SHA256SUMS-fedora-45", build)

    def test_updater_suite_runs_once_in_shared_packaging_job(self):
        """Keep distro-oriented updater contracts in their single shared packaging job."""
        build = (ROOT / ".github/workflows/build.yml").read_text()
        fedora = (ROOT / ".github/workflows/fedora.yml").read_text()

        # The packaging job runs on PRs and main pushes, independently of CTest.
        self.assertIn("  pull_request:", build)
        self.assertIn("  push:", build)
        command = "python3 scripts/ci/packaging-tests.py"
        self.assertEqual(build.count(command), 1)
        self.assertIn(command, build.split("\n  packaging-tests:\n", 1)[1].split("\n  build:\n", 1)[0])
        # Check the CTest arguments, not their literal formatting/order:
        # CI may add parallelism or other flags without rerunning updater tests.
        ctest_runs = [
            shlex.split(line.strip().removeprefix("run:").strip())
            for line in build.splitlines()
            if line.strip().startswith("run: ctest ")
        ]
        self.assertEqual(len(ctest_runs), 1)
        ctest_args = ctest_runs[0]
        self.assertEqual(ctest_args[0], "ctest")
        self.assertIn("--test-dir", ctest_args)
        self.assertGreater(len(ctest_args), ctest_args.index("--test-dir") + 1)
        self.assertEqual(ctest_args[ctest_args.index("--test-dir") + 1], "build")
        self.assertIn("--output-on-failure", ctest_args)
        self.assertIn("-E", ctest_args)
        self.assertGreater(len(ctest_args), ctest_args.index("-E") + 1)
        self.assertEqual(ctest_args[ctest_args.index("-E") + 1], "^packaging-update$")

        # Fedora cannot re-run Arch-oriented updater mocks just because the
        # event changes from pull_request to push/dispatch.
        self.assertIn(
            "-LE gpu -E '^packaging-update$'",
            fedora,
        )
        self.assertEqual(fedora.count("ctest --test-dir build-fedora"), 1)
        self.assertNotIn("GITHUB_EVENT_NAME", fedora)



class BetaVersionDerivation(unittest.TestCase):
    """A release tag and its rehearsal take the same path through every job."""

    WORKFLOWS = ("build.yml", "ubuntu.yml", "fedora.yml")

    def derive(self, ref):
        build = (ROOT / ".github/workflows/build.yml").read_text()
        step = build.split("- name: Derive the Beta version from a release or rehearsal tag\n", 1)[1]
        script = textwrap.dedent(step.split("        run: |\n", 1)[1].split("\n      - ", 1)[0])
        with tempfile.NamedTemporaryFile("r", prefix="vela-output-") as output:
            result = subprocess.run(["bash", "-c", script], capture_output=True, text=True,
                                    env={**os.environ, "REF": ref, "GITHUB_OUTPUT": output.name},
                                    timeout=10)
            return result.returncode, dict(line.split("=", 1) for line in output.read().split())

    def test_release_and_rehearsal_tags_build_the_same_beta_version(self):
        self.assertEqual(self.derive("refs/tags/v0.2.1"), (0, {"beta_version": "0.2.1", "rehearsal": "false"}))
        self.assertEqual(self.derive("refs/tags/rehearsal/v0.2.1"), (0, {"beta_version": "0.2.1", "rehearsal": "true"}))

    def test_branches_and_pull_requests_build_experimental(self):
        for ref in ("refs/heads/main", "refs/heads/release/0.2", "refs/pull/305/merge"):
            with self.subTest(ref=ref):
                self.assertEqual(self.derive(ref), (0, {"beta_version": "", "rehearsal": "false"}))

    def test_malformed_tags_stop_the_pipeline(self):
        for ref in ("refs/tags/v0.2", "refs/tags/v0.2.1-rc1", "refs/tags/rehearsal/v0.2.1a",
                    "refs/tags/rehearsal/0.2.1", "refs/tags/v1.0.0"):
            with self.subTest(ref=ref):
                self.assertNotEqual(self.derive(ref)[0], 0)

    def test_no_job_matches_the_tag_ref_on_its_own(self):
        for name in self.WORKFLOWS:
            text = (ROOT / ".github/workflows" / name).read_text()
            with self.subTest(workflow=name):
                self.assertNotIn("refs/tags/v0.*", text)
                self.assertNotIn("startsWith(github.ref, 'refs/tags/v0.')", text)
                self.assertNotIn("${GITHUB_REF_NAME#v}", text.split("- name: Publish signed Beta release")[0])

    def test_tag_only_jobs_read_the_derived_version(self):
        build = (ROOT / ".github/workflows/build.yml").read_text()
        for job in ("ubuntu-beta", "publish-beta"):
            body = build.split(f"\n  {job}:\n", 1)[1].split("\n  # ", 1)[0]
            with self.subTest(job=job):
                self.assertIn("needs.changes.outputs.beta_version != ''", body)
        for job in ("package-smoke", "fedora-package-smoke"):
            with self.subTest(job=job):
                self.assertRegex(build, rf"(?m)^  {job}:\n    needs: \[changes, ")
        self.assertIn("beta_version: ${{ needs.changes.outputs.beta_version }}", build)


class BetaReleaseNotes(unittest.TestCase):
    def test_notes_are_checked_first_and_published_from_the_changelog(self):
        build = (ROOT / ".github/workflows/build.yml").read_text()
        changes = build.split("\n  changes:\n", 1)[1].split("\n\n  ", 1)[0]
        self.assertIn("if: steps.release.outputs.beta_version != ''", changes)
        notes_command = 'scripts/release-notes.py "$VERSION" --source-ref "$GITHUB_REF_NAME"'
        self.assertIn("        run: python3 -I " + notes_command, changes.splitlines())
        publish = build.split("\n  publish-beta:\n", 1)[1].split("\n\n  ", 1)[0]
        self.assertIn(notes_command + ' > release-notes.txt', publish)
        self.assertLess(publish.index("release-notes.txt"), publish.index("- name: Publish signed Beta release"))
        self.assertNotIn("--generate-notes", build)


class BetaUpgradeJobs(unittest.TestCase):
    """Upgrades from the previous Beta gate publication; the updater check follows it."""

    DISTROS = ("arch", "fedora-44", "fedora-45", "ubuntu")

    def job(self, workflow, name):
        text = (ROOT / ".github/workflows" / workflow).read_text()
        return text.split(f"\n  {name}:\n", 1)[1].split("\n\n  ", 1)[0]

    def test_package_upgrade_gates_publication_on_every_distro(self):
        upgrade = self.job("build.yml", "beta-upgrade")
        self.assertIn("needs.changes.outputs.beta_version != ''", upgrade)
        self.assertIn("ci-beta-upgrade.py packages", upgrade)
        for distro in self.DISTROS:
            with self.subTest(distro=distro):
                self.assertIn(f"- distro: {distro}\n", upgrade)
        for artifact in ("vela-git", "vela-fedora-rpm", "vela-fedora-45-rpm", "vela-ubuntu-26.10-deb"):
            with self.subTest(artifact=artifact):
                self.assertIn(f"artifact: {artifact}\n", upgrade)
        publish = self.job("build.yml", "publish-beta")
        needs = re.search(r"(?m)^    needs: \[([^\]]+)\]$", publish)[1].split(", ")
        self.assertIn("beta-upgrade", needs)

    def test_updater_check_runs_after_real_releases_only(self):
        check = self.job("build.yml", "beta-update-check")
        self.assertIn("needs: [changes, publish-beta]", check)
        self.assertIn("needs.changes.outputs.rehearsal == 'false'", check)
        self.assertIn("needs.changes.outputs.beta_version != ''", check)
        self.assertIn("uses: ./.github/workflows/beta-update-check.yml", check)

    def test_updater_check_covers_every_distro_and_the_release_tree(self):
        workflow = (ROOT / ".github/workflows/beta-update-check.yml").read_text()
        for distro in self.DISTROS:
            with self.subTest(distro=distro):
                self.assertIn(f"- distro: {distro}\n", workflow)
        self.assertIn("ref: refs/tags/v${{ inputs.version }}", workflow)
        self.assertIn('ci-beta-upgrade.py updater --version "$VERSION" --checkout "$GITHUB_WORKSPACE/release-tree"',
                      workflow)
        self.assertIn("workflow_dispatch:", workflow)


def job_steps(workflow, job):
    """The text of one job's steps, up to the next job, with its step aliases resolved."""
    text = (ROOT / ".github/workflows" / workflow).read_text()
    body = re.split(r"\n  [\w-]+:\n", text.split(f"\n  {job}:\n", 1)[1], maxsplit=1)[0]
    for alias in set(re.findall(r"(?m)^      - \*([\w-]+)$", body)):
        anchor = re.search(rf"(?ms)^      - &{alias}\n(.*?)(?=^      - |\Z)", text)
        if anchor:
            body = body.replace(f"      - *{alias}\n", f"      - {anchor.group(1)}")
    return body


# Anywhere in a command, so that `then`, `sudo`, `env X=y`, `xargs` or a path
# before it cannot hide an installation.
PACKAGE_MANAGER = re.compile(r"(?:^|\s)(?:\S*/)?(dnf5?|yum|pacman|apt-get|apt)\s+(.*)")
# Commands that install nothing by name: refreshing metadata or upgrading.
REFRESH = {"update", "upgrade", "makecache", "check-update"}


def installed_before(steps, marker):
    """Every word that a package-manager command before `marker` could install.

    Flags and subcommands are skipped; anything else, including a variable such
    as $DEPENDENCIES, is returned for comparison with an allowlist.
    """
    end = steps.index(marker)
    lines = [line for line in steps[:end].splitlines() if not line.lstrip().startswith("#")]
    commands, index = [], 0
    while index < len(lines):
        raw = lines[index]
        line = raw.strip()
        index += 1
        if re.fullmatch(r"(?:- )?run: >-?", line):
            # A folded block is one command: its lines indented past run:.
            indent = len(raw) - len(raw.lstrip()) + (2 if line.startswith("- ") else 0)
            folded = []
            while (index < len(lines) and lines[index].strip()
                   and len(lines[index]) - len(lines[index].lstrip()) > indent):
                folded.append(lines[index].strip())
                index += 1
            line = " ".join(folded)
        while line.endswith("\\") and index < len(lines):
            line = line[:-1] + " " + lines[index].strip()
            index += 1
        commands.append(line)
    words = set()
    for line in commands:
        for command in re.split(r"&&|\|\||[;|(]", line):
            match = PACKAGE_MANAGER.search(command)
            if not match:
                continue
            text = re.split(r"[<>)]", match.group(2), maxsplit=1)[0]
            try:
                tokens = shlex.split(text)
            except ValueError:
                tokens = text.split()
            flags, names, skip = [], [], False
            for token in tokens:
                if skip:
                    skip = False  # The value of an option such as --define.
                elif token.startswith("-"):
                    flags.append(token)
                    skip = token in ("--define", "-D")
                else:
                    names.append(token)
            if names[:1] == ["builddep"] and all(name.endswith(".spec") for name in names[1:]) \
                    and len(names) > 1:
                continue  # The recipe's own installer.
            if names and names[0] in REFRESH | {"install", "reinstall"}:
                subcommand, names = names[0], names[1:]
            else:
                subcommand = None
            pacman_refresh = match.group(1) == "pacman" and all(
                re.fullmatch(r"-S[yu]+", flag) or flag.startswith("--") for flag in flags)
            if not names and subcommand not in REFRESH and not pacman_refresh:
                # Packages from stdin or a file (xargs, -) escape the allowlist.
                names = [f"<unnamed {match.group(1)} packages>"]
            words.update(names)
    return words


class PackageJobsUseThePackagingMetadata(unittest.TestCase):
    """CI builds each package from its recipe's dependencies, as vela-update does.

    A hand-written dependency list in the package job hid a package missing
    from the Fedora spec, and vela-update failed on users' systems (#426).
    Before the recipe's own installer runs, a package job may install only
    the tools below, which a recipe cannot declare.
    """

    def test_fedora_rpm_job_takes_build_dependencies_from_the_spec(self):
        steps = job_steps("build.yml", "fedora-package")
        builddep = 'dnf builddep -y --define "vela_version $VELA_RPM_VERSION"'
        self.assertIn(builddep, steps)
        self.assertLess(steps.index(builddep), steps.index("rpmbuild -bb"))
        # Up to rpmbuild itself: nothing may be added after builddep either.
        self.assertEqual(installed_before(steps, "rpmbuild -bb"),
                         {"git-core", "git", "rpm-build", "dnf5-plugins", "ccache"})
        self.assertIn("steps: *rpm-build", job_steps("build.yml", "fedora-package-45"))

    def test_arch_package_job_takes_dependencies_from_the_pkgbuild(self):
        # Ninja is CI's choice of generator (CMAKE_GENERATOR); the PKGBUILD uses make.
        tools = {"base-devel", "git", "ccache", "ninja"}
        recipe = set()
        for name in ("PKGBUILD", "PKGBUILD.beta"):
            # Comments may contain parentheses: drop them first.
            text = re.sub(r"(?m)\s+#.*$|^#.*$", "", (ROOT / "packaging/arch" / name).read_text())
            for array in ("depends", "makedepends"):
                match = re.search(rf"(?ms)^{array}=\((.*?)\)", text)
                self.assertIsNotNone(match, f"{name} {array}")
                for entry in re.findall(r"""'([^']+)'|"([^"]+)"|([^\s'"]+)""", match.group(1)):
                    recipe.add(re.split(r"[<>=]", "".join(entry))[0])
        # Checkout needs Git before makepkg could install it.
        self.assertEqual(sorted(tools & recipe), ["git"])
        for workflow, job in (("build.yml", "package"), ("package-smoke.yml", "package-build")):
            with self.subTest(workflow=workflow, job=job):
                steps = job_steps(workflow, job)
                makepkg = "makepkg --syncdeps --noconfirm"
                self.assertIn(makepkg, steps, "makepkg must install the PKGBUILD's dependencies")
                self.assertNotIn("makepkg --noconfirm", steps)
                self.assertIn("NOPASSWD: /usr/bin/pacman", steps[:steps.index(makepkg)])
                self.assertLessEqual(installed_before(steps, makepkg), tools)
                self.assertIn("base-devel", installed_before(steps, makepkg))

    def test_ubuntu_deb_is_built_from_build_depends_alone(self):
        steps = job_steps("ubuntu.yml", "ubuntu-build")
        cpack = "cpack --config build-ubuntu/CPackConfig.cmake -G DEB"
        self.assertIn(cpack, steps)
        self.assertEqual(installed_before(steps, cpack),
                         {"ca-certificates", "git", "${build_depends[@]}", "ccache"})
        before = steps[:steps.index(cpack)]
        # The DEB build matches vela-update's: no tools, so no private Qt headers.
        self.assertIn("-DVELA_BUILD_TOOLS=OFF", before)
        self.assertNotIn("-DVELA_BUILD_TOOLS=ON", before)
        after = steps[steps.index(cpack):]
        self.assertLess(after.index("qt6-base-private-dev"), after.index("-DVELA_BUILD_TOOLS=ON"))
        self.assertLess(after.index("-DVELA_BUILD_TOOLS=ON"), after.index("ctest --test-dir build-ubuntu"))

    def test_install_parser_sees_every_spelling(self):
        steps = textwrap.dedent("""\
              - run: dnf install -y git && dnf -y install foo; echo done
              - run: pacman -S --needed --noconfirm $DEPENDENCIES
              - run: |
                  sudo apt install -y bar \\
                    baz
                  echo 'x NOPASSWD: /usr/bin/pacman' > /etc/sudoers.d/x
                  # apt-get install commented
              - run: >-
                  pacman -Syu
                  qux
              - run: if true; then apt-get install -y qt6-base-private-dev; fi
              - run: |
                  env DEBIAN_FRONTEND=noninteractive /usr/bin/apt-get install -y envpkg
                  sed 's/#.*//' list | xargs apt-get install -y
                  for package in a b; do dnf5 install -y "$package"; done
                  apt-get update && pacman -Syu --noconfirm && dnf makecache
                  dnf builddep -y --define "vela_version 1" vela.spec
                  dnf builddep -y boost
              - run: MARKER
            """)
        self.assertEqual(installed_before(steps, "MARKER"),
                         {"git", "foo", "$DEPENDENCIES", "bar", "baz", "qux",
                          "qt6-base-private-dev", "envpkg", "<unnamed apt-get packages>",
                          "$package", "builddep", "boost"})


if __name__ == "__main__":
    unittest.main()
