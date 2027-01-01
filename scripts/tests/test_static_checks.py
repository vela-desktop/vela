# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Offline tests for scripts/ci-local.sh and scripts/ci/static lanes."""

import json
import os
import shutil
import stat
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
CI_LOCAL = ROOT / "scripts" / "ci-local.sh"
LANE_DIR = ROOT / "scripts" / "ci" / "static"
_GIT_REPO_ENV = (
    "GIT_DIR",
    "GIT_WORK_TREE",
    "GIT_INDEX_FILE",
    "GIT_COMMON_DIR",
    "GIT_OBJECT_DIRECTORY",
    "GIT_ALTERNATE_OBJECT_DIRECTORIES",
)


def _git_env(extra: dict[str, str] | None = None) -> dict[str, str]:
    env = {k: v for k, v in os.environ.items() if k not in _GIT_REPO_ENV}
    if extra:
        env.update(extra)
    return env


def _git(repo: Path, *args: str) -> str:
    res = subprocess.run(
        ["git", "-C", str(repo), *args],
        check=True,
        capture_output=True,
        text=True,
        env=_git_env(),
    )
    return res.stdout.strip()


def _init_repo(repo: Path) -> str:
    repo.mkdir(parents=True, exist_ok=True)
    _git(repo, "init", "-q", "-b", "main")
    _git(repo, "config", "user.email", "test@example.invalid")
    _git(repo, "config", "user.name", "Test")
    _git(repo, "config", "commit.gpgsign", "false")
    (repo / "scripts" / "ci" / "static").mkdir(parents=True)
    (repo / ".github" / "images" / "static").mkdir(parents=True)
    shutil.copy2(CI_LOCAL, repo / "scripts" / "ci-local.sh")
    (repo / ".github" / "images" / "static" / "Dockerfile").write_text("FROM scratch\n", encoding="utf-8")
    lane = repo / "scripts" / "ci" / "static" / "dummy.sh"
    lane.write_text("#!/usr/bin/env bash\nexit 0\n", encoding="utf-8")
    lane.chmod(0o755)
    _git(repo, "add", ".")
    _git(repo, "commit", "-q", "-m", "initial")
    return _git(repo, "rev-parse", "HEAD")


def _write_fake_engine(
    path: Path,
    *,
    version_output: str,
    info_output: str,
    log_file: Path,
) -> None:
    script = f"""#!/usr/bin/env python3
import json, sys
from pathlib import Path

log_file = Path({str(log_file)!r})
args = sys.argv[1:]
if args == ["--version"]:
    print({version_output!r})
    raise SystemExit(0)
if args[:2] == ["image", "inspect"]:
    raise SystemExit(0)
if args[:1] == ["info"]:
    print({info_output!r})
    raise SystemExit(0)
if args[:1] == ["run"]:
    records = json.loads(log_file.read_text()) if log_file.exists() else []
    records.append(args)
    log_file.write_text(json.dumps(records))
    raise SystemExit(0)
raise SystemExit(f"unexpected engine invocation: {{args!r}}")
"""
    path.write_text(script, encoding="utf-8")
    path.chmod(0o755)


class CiLocalCliTests(unittest.TestCase):
    def test_list_reports_every_executable_lane(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            for script in LANE_DIR.glob("*.sh"):
                shutil.copy2(script, repo / "scripts" / "ci" / "static" / script.name)
            (repo / "scripts" / "ci" / "static" / "dummy.sh").unlink()

            res = subprocess.run(
                ["bash", "scripts/ci-local.sh", "--list"],
                cwd=repo,
                env=_git_env(),
                check=True,
                capture_output=True,
                text=True,
            )
            expected = sorted(
                p.stem for p in LANE_DIR.glob("*.sh") if os.access(p, os.X_OK)
            )
            self.assertEqual(res.stdout.splitlines(), expected)

    def test_help_mentions_disable_label(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            res = subprocess.run(
                ["bash", "scripts/ci-local.sh", "--help"],
                cwd=repo,
                env=_git_env(),
                check=True,
                capture_output=True,
                text=True,
            )
            self.assertIn("VELA_CI_ENGINE", res.stdout)
            self.assertIn("VELA_CI_DISABLE_LABEL=1", res.stdout)

    def test_rejects_invalid_arguments(self):
        cases = [
            (["--nope"], "unknown option"),
            (["--lines", "abc"], "non-negative integer"),
            (["not-a-lane"], "no lane"),
            (["--base", "refs/heads/does-not-exist-9999"], "unknown base"),
        ]
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            for args, expected_err in cases:
                with self.subTest(args=args):
                    res = subprocess.run(
                        ["bash", "scripts/ci-local.sh", *args],
                        cwd=repo,
                        env=_git_env(),
                        capture_output=True,
                        text=True,
                    )
                    self.assertEqual(res.returncode, 2)
                    self.assertIn(expected_err, res.stderr)


class CiLocalEngineTests(unittest.TestCase):
    def _run_with_engine(
        self,
        repo: Path,
        engine_name: str,
        *,
        version_output: str,
        info_output: str = "",
        extra_env: dict[str, str] | None = None,
    ) -> list[str]:
        with tempfile.TemporaryDirectory() as bin_dir:
            engine = Path(bin_dir) / engine_name
            log_file = Path(bin_dir) / "runs.json"
            _write_fake_engine(
                engine,
                version_output=version_output,
                info_output=info_output,
                log_file=log_file,
            )
            env = {
                "PATH": os.environ.get("PATH", "/usr/bin:/bin"),
                "VELA_CI_ENGINE": str(engine),
            }
            if "TMPDIR" in os.environ:
                env["TMPDIR"] = os.environ["TMPDIR"]
            if extra_env:
                env.update(extra_env)
            res = subprocess.run(
                ["bash", "scripts/ci-local.sh", "--base", "main", "dummy"],
                cwd=repo,
                env=env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(res.returncode, 0, msg=res.stdout + res.stderr)
            runs = json.loads(log_file.read_text(encoding="utf-8"))
            self.assertEqual(len(runs), 1)
            return runs[0]

    def test_podman_uses_keep_id_and_single_mount_in_normal_checkout(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            args = self._run_with_engine(repo, "podman", version_output="podman version 5.4.0")
            self.assertIn("--userns=keep-id", args)
            self.assertIn("--network=none", args)
            mounts = [args[i + 1] for i, a in enumerate(args) if a == "-v"]
            self.assertEqual(mounts, [f"{repo.resolve()}:{repo.resolve()}:ro"])

    def test_podman_docker_shim_is_detected_as_podman(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            args = self._run_with_engine(
                repo,
                "docker",
                version_output="Emulate Docker CLI using podman.\npodman version 5.4.0",
            )
            self.assertIn("--userns=keep-id", args)
            self.assertNotIn("--user", args)

    def test_rootful_docker_uses_caller_uid_gid(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            args = self._run_with_engine(
                repo,
                "docker",
                version_output="Docker version 27.5.1",
                info_output="name=seccomp,profile=builtin\nname=cgroupns",
            )
            idx = args.index("--user")
            self.assertEqual(args[idx + 1], f"{os.getuid()}:{os.getgid()}")
            self.assertNotIn("--cap-drop=ALL", args)

    def test_rootless_docker_uses_uid_zero_without_caps(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            args = self._run_with_engine(
                repo,
                "docker",
                version_output="Docker version 27.5.1",
                info_output="name=seccomp,profile=builtin\nname=rootless\nname=cgroupns",
            )
            idx = args.index("--user")
            self.assertEqual(args[idx + 1], "0:0")
            self.assertIn("--cap-drop=ALL", args)
            self.assertIn("--security-opt=no-new-privileges", args)

    def test_disable_label_opt_in_adds_security_opt(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            args = self._run_with_engine(
                repo,
                "podman",
                version_output="podman version 5.4.0",
                extra_env={"VELA_CI_DISABLE_LABEL": "1"},
            )
            self.assertIn("--security-opt=label=disable", args)

    def test_linked_worktree_mounts_common_git_dir_separately(self):
        with tempfile.TemporaryDirectory() as tmp:
            main_repo = Path(tmp) / "main"
            wt_repo = Path(tmp) / "wt"
            _init_repo(main_repo)
            _git(main_repo, "worktree", "add", "-q", "-b", "feat", str(wt_repo))
            args = self._run_with_engine(wt_repo, "podman", version_output="podman version 5.4.0")
            mounts = [args[i + 1] for i, a in enumerate(args) if a == "-v"]
            self.assertEqual(
                mounts,
                [
                    f"{wt_repo.resolve()}:{wt_repo.resolve()}:ro",
                    f"{(main_repo / '.git').resolve()}:{(main_repo / '.git').resolve()}:ro",
                ],
            )


class StaticLaneTests(unittest.TestCase):
    def test_clang_format_lane_accepts_symbolic_ref_and_isolates_git_dir(self):
        with tempfile.TemporaryDirectory() as tmp:
            main_repo = Path(tmp) / "main"
            wt_repo = Path(tmp) / "wt"
            base_sha = _init_repo(main_repo)
            _git(main_repo, "worktree", "add", "-q", "-b", "feat", str(wt_repo))
            _git(wt_repo, "config", "core.splitIndex", "true")
            _git(wt_repo, "update-index", "--split-index")

            shutil.copy2(LANE_DIR / "clang-format.sh", wt_repo / "scripts" / "ci" / "static" / "clang-format.sh")
            probe_out = Path(tmp) / "probe.json"
            stub = wt_repo / "scripts" / "format-changed.sh"
            stub.write_text(
                f"""#!/usr/bin/env bash
set -euo pipefail
base=$(git merge-base -- HEAD "$1")
git status --short >/dev/null
python3 -c 'import json, os, sys; open(sys.argv[3], "w", encoding="utf-8").write(json.dumps({{"arg1": sys.argv[1], "base": sys.argv[2], "git_dir": os.environ["GIT_DIR"]}}))' "$1" "$base" {str(probe_out)!r}
""",
                encoding="utf-8",
            )

            git_dir = main_repo / ".git"
            saved_modes: list[tuple[Path, int]] = []
            try:
                if os.geteuid() != 0:
                    for dirpath, dirnames, filenames in os.walk(git_dir, topdown=False):
                        for name in filenames + dirnames:
                            p = Path(dirpath) / name
                            mode = stat.S_IMODE(p.stat().st_mode)
                            saved_modes.append((p, mode))
                            p.chmod(mode & ~0o222)
                    mode = stat.S_IMODE(git_dir.stat().st_mode)
                    saved_modes.append((git_dir, mode))
                    git_dir.chmod(mode & ~0o222)

                res = subprocess.run(
                    ["bash", "scripts/ci/static/clang-format.sh", "main"],
                    cwd=wt_repo,
                    env=_git_env(),
                    capture_output=True,
                    text=True,
                )
                self.assertEqual(res.returncode, 0, msg=res.stdout + res.stderr)
            finally:
                for p, mode in reversed(saved_modes):
                    p.chmod(mode)

            data = json.loads(probe_out.read_text(encoding="utf-8"))
            self.assertEqual(data["arg1"], base_sha)
            self.assertEqual(data["base"], base_sha)
            self.assertNotEqual(Path(data["git_dir"]).resolve(), git_dir.resolve())

    def test_whitespace_lane_catches_staged_trailing_spaces(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            shutil.copy2(LANE_DIR / "whitespace.sh", repo / "scripts" / "ci" / "static" / "whitespace.sh")

            clean = subprocess.run(
                ["bash", "scripts/ci/static/whitespace.sh", "main"],
                cwd=repo,
                env=_git_env(),
                capture_output=True,
                text=True,
            )
            self.assertEqual(clean.returncode, 0, msg=clean.stdout + clean.stderr)

            bad = repo / "trailing.txt"
            bad.write_text("hello   \n", encoding="utf-8")
            _git(repo, "add", "trailing.txt")
            dirty = subprocess.run(
                ["bash", "scripts/ci/static/whitespace.sh", "main"],
                cwd=repo,
                env=_git_env(),
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(dirty.returncode, 0)
            self.assertIn("trailing whitespace", dirty.stdout)

    def test_shellcheck_lane_reports_syntax_errors(self):
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp) / "repo"
            _init_repo(repo)
            shutil.copy2(LANE_DIR / "shellcheck.sh", repo / "scripts" / "ci" / "static" / "shellcheck.sh")

            fake_bin = Path(tmp) / "bin"
            fake_bin.mkdir()
            fake_sc = fake_bin / "shellcheck"
            fake_sc.write_text(
                "#!/usr/bin/env bash\n"
                "if [[ ${1:-} == --version ]]; then\n"
                "  printf 'ShellCheck\\nversion: 0.11.0\\n'\n"
                "  exit 0\n"
                "fi\n"
                "exit 0\n",
                encoding="utf-8",
            )
            fake_sc.chmod(0o755)
            env = {
                "PATH": f"{fake_bin}:{os.environ.get('PATH', '/usr/bin:/bin')}",
                "TMPDIR": tmp,
            }

            ok = subprocess.run(
                ["bash", "scripts/ci/static/shellcheck.sh", "main"],
                cwd=repo,
                env=env,
                capture_output=True,
                text=True,
            )
            self.assertEqual(ok.returncode, 0, msg=ok.stdout + ok.stderr)

            broken = repo / "broken.sh"
            broken.write_text("#!/usr/bin/env bash\nif true; then\n", encoding="utf-8")
            _git(repo, "add", "broken.sh")
            fail = subprocess.run(
                ["bash", "scripts/ci/static/shellcheck.sh", "main"],
                cwd=repo,
                env=env,
                capture_output=True,
                text=True,
            )
            self.assertNotEqual(fail.returncode, 0)


class SourceLaneTests(unittest.TestCase):
    lane: str

    def run_lane(self, files: dict[str, str]) -> subprocess.CompletedProcess[str]:
        with tempfile.TemporaryDirectory() as tmp:
            repo = Path(tmp)
            _git(repo, "init", "-q")
            for name, text in files.items():
                path = repo / name
                path.parent.mkdir(parents=True, exist_ok=True)
                path.write_text(text, encoding="utf-8", newline="")
            _git(repo, "add", ".")
            # timeout(1) also ends the Python that the lane starts.
            return subprocess.run(["timeout", "10", "bash", str(LANE_DIR / self.lane)], cwd=repo,
                                  env=_git_env(), capture_output=True, text=True)


class QtPrivateLaneTests(SourceLaneTests):
    lane = "qt-private.sh"

    def test_class_names_and_private_dependencies_are_reported(self):
        files = {
            "audio.cpp": 'dispatcher->inherits("QEventDispatcherGlib")',
            "dispatcher.cpp": 'constexpr auto name = "QEventDispatcherGlib";',
            "view.h": 'item->inherits(\n    "QQuickTableView")',
            "view.cpp": 'strcmp(item->metaObject()->className(), "QQuickImage")',
            "data.hpp": 'constexpr auto name = "QQuickFlickable";',
            "list.cpp": 'constexpr auto name = "QQuickListView";',
            "grid.cpp": 'constexpr auto name = "QQuickGridView";',
            "shape.cpp": 'constexpr auto name = "QQuickShape";',
            "native.cc": "QNativeInterface :: Private :: QWaylandWindow",
            "aot.cpp": "QQmlPrivate::AOTLookupValidation",
            "warning.cxx": "#define QT_NO_PRIVATE_MODULE_WARNING",
            "CMakeLists.txt": "find_package(Qt6 COMPONENTS QuickPrivate)",
            "module.cmake": "target_link_libraries(app PRIVATE Qt6::QmlPrivate)",
            "include.cmake": 'include("${Qt6GuiPrivate_DIR}/Qt6GuiPrivateConfig.cmake")',
            "subdir/CMakeLists.txt": 'set(package_dir "${Qt6QuickPrivate_DIR}")',
            "config.cmake": 'include("Qt6CorePrivateConfig.cmake")',
            "targets.cmake.in": "include(Qt6GuiPrivateTargets)",
            "core.cpp": '#include "QtCore/private/qobject.h"',
            "item.cpp": "#include <qquickitem_p.h>",
            "qml.cpp.in": "#include <QtQml/qqmlprivate.h>",
            "nested.h": "#include <qquickitem_p_p.h>",
            "window.cpp": "#include <QtGui/qpa/qplatformwindow.h>",
            "gpu.cpp": "#include <rhi/qrhi.h>",
            "Page.qml": "import QtQuick.Controls.Basic.impl as C",
            "Dialog.qml": "import QtQuick.Dialogs.quickimpl",
            "ui.cmake": "qt_add_qml_module(ui URI Demo IMPORTS QtQuick.Controls.impl)",
            "view.js": ".import QtQuick.Private 1.0 as P",
            "tools.mjs": ".import QtQml.private as P",
            "common/tests/text_rendering.cpp": "#include <rhi/other.h>",
            "common/tests/text_rendering.cmake": "target_link_libraries(app PRIVATE Qt6::GuiPrivate)",
        }
        result = self.run_lane(files)
        self.assertEqual(result.returncode, 1, result.stderr)
        for path in files:
            with self.subTest(path=path):
                self.assertIn(f"{path}:1:", result.stdout)

    def test_public_apis_and_glyph_test_pass(self):
        result = self.run_lane({
            "view.cpp": '// QQuickFlickable is private.\n#include <QQuickItem>\n#include <QQuickImageProvider>\n'
                        'auto *item = qobject_cast<QQuickItem *>(object);\n'
                        'qDebug() << item->metaObject()->className();\n'
                        'return mime.inherits(QStringLiteral("text/plain"));',
            "CMakeLists.txt": "target_link_libraries(app PRIVATE Qt6::Quick Vela::TestPrivate)",
            "include.cmake": 'include("${Qt6Gui_DIR}/Qt6GuiConfig.cmake")',
            "helper.h": "class GuiPrivateHelper {};",
            "Page.qml": "import QtQuick.Controls.Basic as C\nimport Vela.Private",
            "common/tests/text_rendering.cpp": "#include <rhi/qrhi.h>",
            "common/tests/text_rendering.cmake": "find_package(Qt6 6.6 REQUIRED COMPONENTS GuiPrivate)\n"
                "target_link_libraries(vela-text-rendering-test PRIVATE\n"
                "    vela-controls vela-controlsplugin Qt6::GuiPrivate)",
        })
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


class QmlControlsLaneTests(SourceLaneTests):
    lane = "qml-controls.sh"

    def test_every_form_of_the_generic_imports_is_reported(self):
        for module in ("QtQuick.Controls", "QtQuick.Dialogs"):
            for line in (f"import {module}\n", f"import {module}", f"import {module} as C\n", f"import\t{module}\n",
                         f"import {module}\tas C\n", f"import {module} 2.15\n", f"import {module};\n",
                         f"import {module}\r\n", f"import {module}// why\n", f"import QtQuick; import {module}\n"):
                with self.subTest(line=line):
                    result = self.run_lane({"explorer/qml/A.qml": line})
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("explorer/qml/A.qml:1:", result.stdout)

    def test_a_named_style_templates_and_settings_dialogs_pass(self):
        result = self.run_lane({
            "common/controls/A.qml": "import QtQuick.Controls.Basic as C\nimport QtQuick.Templates as T\n",
            "settings/qml/B.qml": "import QtQuick.Dialogs\n",
        })
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_a_private_tooltip_or_popup_is_reported(self):
        for line in ("    QQC.ToolTip.visible: hovered\n", "    ToolTip { text: name }\n", "    C.Popup {\n",
                     "    popup: T.Popup{\n", "    C.Menu {\n", "    C.Popup\n    {\n", "    C.Popup // why\n    {\n",
                     "    C.ToolTip /* why */ { text: name }\n", "    C.Menu /* two\n lines */ {\n"):
            with self.subTest(line=line):
                result = self.run_lane({"settings/qml/A.qml": line})
                self.assertEqual(result.returncode, 1, result.stderr)
                self.assertIn("settings/qml/A.qml:1:", result.stdout)

    def test_no_text_before_it_hides_one(self):
        popup = 'C.Popup { property string text: "Details"; width: e / 2 }'
        for before in ('property var a: /"/;', "property var a: /[/'\"]/g;", 'property var a: /\\/"/;',
                       'property bool a: b ? /"/.test(c) : /\'/.test(c);', 'function a() { return /"/ }',
                       'property var a: /* why */ /"/;', "property string a: `it's`;", 'property string a: `"`;',
                       "property real a: (b) / 2; property real c: d[0] / 2;", "/* it's */",
                       'property string a: `${"`"}`;', "function a() { return b++ / 2 }", "function a() { return b-- / 2 }",
                       'property string a: "image/*";', 'property string a: "https://vela.example";'):
            for declaration in (popup, popup.replace("Popup", "Menu"), popup.replace("Popup", "ToolTip")):
                with self.subTest(before=before, declaration=declaration):
                    result = self.run_lane({"settings/qml/A.qml": f"Item {{ {before} {declaration} }}\n"})
                    self.assertEqual(result.returncode, 1, result.stderr)
                    self.assertIn("settings/qml/A.qml:1:", result.stdout)

    def test_many_comments_after_a_name_take_no_time(self):
        for gap in ("/*x*/", "/* * **/", "// x\n", " \n"):
            for name in ("Popup", "Menu", "ToolTip", "ToolTip."):
                with self.subTest(gap=gap, name=name):
                    result = self.run_lane({"settings/qml/A.qml": f"// {name} {gap * 2000}\nItem {{ }}\n"})
                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)

    def test_the_shared_ones_pass(self):
        result = self.run_lane({
            "common/controls/Flyout.qml": "T.Popup {\n",
            "settings/qml/B.qml": "Flyout {\n    HoverTip { }\n    MoreMenu { }\n    TextMenu { }\n}\n",
            "settings/qml/C.qml": "// Not a Popup, a ToolTip. Nor a Menu\nItem { property string a: \"Menu\" }\n",
        })
        self.assertEqual(result.returncode, 0, result.stdout + result.stderr)


if __name__ == "__main__":
    unittest.main()
