# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the two compiler cache actions in an isolated runner workspace."""

import os
from pathlib import Path
import shutil
import subprocess
import tempfile
from textwrap import dedent
import unittest
from urllib.parse import unquote

ACTIONS = Path(__file__).resolve().parents[2] / ".github/actions"
RESTORE = ACTIONS / "restore-ccache/configure.sh"
SAVE = ACTIONS / "save-ccache/prepare.sh"


class CacheActions(unittest.TestCase):
    def setUp(self):
        self.workspace = Path(self.enterContext(tempfile.TemporaryDirectory())) / "runner 100% #1"
        self.workspace.mkdir()
        self.output = self.workspace / "output"
        self.exports = self.workspace / "exports"
        self.env = {
            "PATH": os.environ["PATH"], "HOME": str(self.workspace), "CCACHE_CONFIGPATH": os.devnull,
            "GITHUB_WORKSPACE": str(self.workspace), "GITHUB_OUTPUT": str(self.output),
            "GITHUB_ENV": str(self.exports), "GITHUB_REF": "refs/heads/main",
            "CACHE_PATH": ".ccache", "BASE_KEY": "branch", "DELTA_KEY": "pr",
            "BASE_HIT": "", "DELTA_HIT": "",
        }

    def invoke(self, env, *args):
        return subprocess.check_output(args, cwd=self.workspace, env=env, text=True, timeout=15)

    def configure(self, event, **overrides):
        env = self.env | {"GITHUB_EVENT_NAME": event} | overrides
        self.exports.write_text("")
        self.output.write_text("")
        self.invoke(env, "bash", RESTORE)
        env.update(line.split("=", 1) for line in self.exports.read_text().splitlines())
        return env, self.output.read_text().strip()

    def prepare(self, env):
        self.output.write_text("")
        self.invoke(env, "bash", SAVE)
        return self.output.read_text().strip()

    def test_only_the_archive_being_saved_controls_exact_hits(self):
        for base_hit in ("true", "false", ""):
            for delta_hit in ("true", "false", ""):
                with self.subTest(base=base_hit, delta=delta_hit):
                    env, output = self.configure("pull_request", BASE_HIT=base_hit, DELTA_HIT=delta_hit)
                    self.assertEqual(output, "" if delta_hit == "true" else "save-key=pr")
                    url = env["CCACHE_REMOTE_STORAGE"]
                    self.assertNotIn(" ", url)
                    self.assertEqual(unquote(url), f"file:{self.workspace}/.ccache-pr")
                    self.assertEqual(env["CCACHE_NORESHARE"], "1")

    def test_only_trusted_builds_can_refresh_the_branch(self):
        for event, ref, writes in (
            ("push", "heads/main", True), ("push", "heads/release/0.2", True),
            ("schedule", "heads/main", True), ("workflow_dispatch", "heads/main", False),
            ("push", "heads/other", False), ("push", "tags/v0.2.1", False),
            ("push", "tags/rehearsal/v0.2.1", False),
        ):
            with self.subTest(event=event, ref=ref):
                env, output = self.configure(event, GITHUB_REF=f"refs/{ref}")
                self.assertNotIn("CCACHE_REMOTE_STORAGE", env)
                self.assertEqual(output, "save-key=branch" if writes else "")
                self.assertEqual(self.configure(event, GITHUB_REF=f"refs/{ref}", BASE_HIT="true")[1], "")

    def test_upload_budget_and_no_op_builds(self):
        tool = self.workspace / "ccache"
        tool.write_text("""#!/bin/sh
echo "$*" >> calls
if [ "$1" = --print-stats ]; then
    echo "cache_miss $MISSES"
    echo "remote_storage_write $WRITES"
    echo "direct_cache_hit 90"
    echo "preprocessed_cache_hit 5"
fi
""")
        tool.chmod(0o755)
        self.env.update(PATH=f"{self.workspace}:{self.env['PATH']}", WRITES="0")
        (self.workspace / ".ccache").mkdir()
        for event, misses in (("push", "4"), ("pull_request", "0"), ("pull_request", "1")):
            env, _ = self.configure(event, MISSES=misses)
            self.assertEqual(self.prepare(env), "")
        calls = self.workspace / "calls"
        self.assertEqual(calls.read_text().splitlines(), ["--print-stats"] * 3)
        env, _ = self.configure("push", MISSES="5")
        self.assertEqual(self.prepare(env), "path=.ccache")
        self.assertIn("--evict-older-than", calls.read_text())
        self.assertIn("--cleanup", calls.read_text())
        store = self.workspace / ".ccache-pr"
        (store / "previous").write_bytes(b"x" * 100_000)
        env, _ = self.configure("pull_request", MISSES="1", WRITES="2")
        (store / "new").write_bytes(b"x" * 400)
        self.assertEqual(self.prepare(env), "")
        self.assertNotIn("--trim-dir", calls.read_text())
        (store / "new").write_bytes(b"x" * 2_000)
        self.assertEqual(self.prepare(env), "path=.ccache-pr")
        self.assertIn("--trim-dir .ccache-pr --trim-method mtime --trim-max-size 192M", calls.read_text())

    def test_memcheck_recovers_only_a_validated_nightly_into_an_empty_cache(self):
        workflow = (ACTIONS.parent / "workflows/valgrind.yml").read_text()
        self.assertIn("if: steps.cache.outputs.base-match == ''", workflow)
        self.assertIn("workflow_id: 'valgrind.yml', branch: 'main'", workflow)
        self.assertIn("event: 'schedule', status: 'success'", workflow)
        self.assertIn("digest-mismatch: error", workflow)
        self.assertIn("if: steps.recovery.outcome == 'success'", workflow)
        self.assertIn("if: github.event_name == 'schedule' && github.ref == 'refs/heads/main'", workflow)
        self.assertEqual(workflow.count("name: memcheck-objects-v1-${{ env.CACHE_LANE }}"), 2)

        def run_step(title):
            step = workflow.split(f"- name: {title}", 1)[1].split("\n      - ", 1)[0]
            script = dedent(step.split("run: |\n", 1)[1])
            self.invoke(env, "sh", "-e", "-c", script)

        env, _ = self.configure("schedule", RUNNER_TEMP=str(self.workspace))
        stub = self.workspace / "ccache"
        stub.write_text("#!/bin/sh\nexit 0\n")
        stub.chmod(0o755)
        env["PATH"] = f"{self.workspace}:{env['PATH']}"
        cache = Path(env["CCACHE_DIR"])
        cache.mkdir()
        obj = cache / "object"
        with obj.open("wb") as stream:
            stream.truncate(160 * 1024 * 1024 + 1)
        run_step("Bound the nightly fallback")
        self.assertNotIn("ready=true", self.output.read_text())
        obj.write_text("verified")
        run_step("Bound the nightly fallback")
        self.assertIn("ready=true", self.output.read_text())
        seed = self.workspace / "memcheck-seed"
        (self.workspace / "memcheck-objects").rename(seed)
        run_step("Use only a complete download after a cache miss")
        self.assertEqual(obj.read_text(), "verified")
        seed.mkdir()
        (seed / "object").write_text("unexpected")
        run_step("Use only a complete download after a cache miss")
        self.assertEqual(obj.read_text(), "verified")
        self.assertFalse((cache / "memcheck-seed").exists())

    @unittest.skipUnless(shutil.which("ccache") and shutil.which("cc"), "needs ccache and a C compiler")
    def test_real_pr_delta_survives_a_new_base_and_invalidates_changed_input(self):
        def build(env, value):
            (self.workspace / "test.c").write_text(f"int f(void) {{ return {value}; }}\n")
            self.invoke(env, "ccache", "--zero-stats")
            self.invoke(env, "ccache", "cc", "-c", "test.c")
            stats = self.invoke(env, "ccache", "--print-stats")
            return dict(line.split() for line in stats.splitlines())

        branch, _ = self.configure("push")
        pr, _ = self.configure("pull_request", BASE_HIT="true")
        build(branch, 1)
        self.assertEqual(self.prepare(branch), "path=.ccache")
        self.assertEqual(build(pr, 1)["remote_storage_write"], "0")
        self.assertEqual(self.prepare(pr), "")
        self.assertEqual(build(pr, 2)["cache_miss"], "1")
        obj = self.workspace / "test.o"
        expected = obj.read_bytes()
        self.assertEqual(self.prepare(pr), "path=.ccache-pr")
        self.assertTrue(any(f.is_file() for f in (self.workspace / ".ccache-pr").glob("*/*")))
        # A fresh runner restores a different branch cache and the same PR directory.
        Path(pr["CCACHE_DIR"]).rename(self.workspace / "old")
        build(branch, 3)
        self.assertEqual(build(pr, 2)["remote_storage_hit"], "1")
        self.assertEqual(obj.read_bytes(), expected)
        self.assertEqual(self.prepare(pr), "")
        self.assertEqual(build(pr, 4)["cache_miss"], "1")
        self.assertNotEqual(obj.read_bytes(), expected)
