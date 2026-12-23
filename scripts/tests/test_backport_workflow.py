# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the privileged backport workflow offline, without GitHub credentials."""

from pathlib import Path
import re
import subprocess
import tempfile
import textwrap
import unittest

ROOT = Path(__file__).resolve().parents[2]
WORKFLOW = (ROOT / ".github/workflows/backports.yml").read_text(encoding="utf-8")


class BackportWorkflow(unittest.TestCase):
    def test_trusted_triggers_and_checkout(self):
        events = WORKFLOW.split("\non:\n", 1)[1].split("\npermissions:", 1)[0]
        self.assertEqual(re.findall(r"^  (\w+):", events, re.M), ["push", "schedule", "workflow_dispatch"])
        self.assertIn("branches: [main, 'release/**']", events)
        self.assertIn("github.repository == 'vela-desktop/vela'", WORKFLOW)
        self.assertIn("github.ref == 'refs/heads/main' ||", WORKFLOW)
        self.assertIn("github.event_name == 'push' && startsWith(github.ref, 'refs/heads/release/')", WORKFLOW)
        steps = WORKFLOW.split("    steps:\n", 1)[1]
        self.assertEqual(steps.count("actions/checkout@"), 1)
        self.assertIn("ref: refs/heads/main\n          fetch-depth: 0\n          persist-credentials: false", steps)
        self.assertNotRegex(steps, r"github\.(event|head_ref)|allow-unsafe-pr-checkout")
        for action in re.findall(r"uses: (\S+)", steps):
            self.assertRegex(action, r"^actions/[a-z-]+@[0-9a-f]{40}$")

    def test_one_queue_and_repository_scoped_permissions(self):
        self.assertIn("group: vela-backports\n      cancel-in-progress: false", WORKFLOW)
        self.assertIn("permissions: {}", WORKFLOW)
        self.assertEqual(re.findall(r"^ +([\w-]+): write\b", WORKFLOW, re.M), [
            "contents", "pull-requests", "permission-contents", "permission-pull-requests"])
        self.assertNotRegex(WORKFLOW, r"(?m)^ +(?:owner|repositories):")
        self.assertIn("steps.app.outputs.token || github.token", WORKFLOW)
        self.assertIn("steps.app.outputs.app-slug || 'github-actions'", WORKFLOW)

    def test_bot_identity_and_sync_failure_reach_the_job(self):
        script = textwrap.dedent(WORKFLOW.split("        run: |\n", 1)[1])
        stubs = """
            gh() {
                case "$*" in
                    "auth setup-git --hostname github.com") touch setup ;;
                    "api /users/${BOT_SLUG}[bot] --jq .id") echo 42 ;;
                    *) return 91 ;;
                esac
            }
            python3() {
                test -f setup && test "$*" = "scripts/release.py backports --sync" || return 92
                git config user.name
                git config user.email
                return "$SYNC_STATUS"
            }
        """
        for slug, status in (("github-actions", 0), ("vela-backports", 7)):
            with self.subTest(slug=slug), tempfile.TemporaryDirectory() as tmp:
                summary = Path(tmp) / "summary"
                env = {"HOME": tmp, "BOT_SLUG": slug, "SYNC_STATUS": str(status), "GITHUB_STEP_SUMMARY": str(summary)}
                subprocess.run(["git", "init", "--quiet"], cwd=tmp, env=env, check=True)
                run = subprocess.run(["bash", "-c", stubs + script], cwd=tmp, env=env)
                self.assertEqual(run.returncode, status)
                self.assertEqual(summary.read_text(), f"    {slug}[bot]\n    42+{slug}[bot]@users.noreply.github.com\n")
