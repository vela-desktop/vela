# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the CLI in private fixtures, including competing worktrees."""

import datetime
import hashlib
import os
import runpy
from unittest.mock import Mock, mock_open
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "memory.py"
HEADER = (
    f"---\nsource: observed\nchecked: {datetime.date.today()}\ntopics: renderer\n---\n"
)


class MemoryTest(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory()
        self.addCleanup(tmp.cleanup)
        self.cwd = Path(tmp.name)
        self.root = self.cwd / "notes"
        self.root.mkdir()
        (self.cwd / ".vela-local").symlink_to(self.root)
        (self.root / "INDEX.md").write_text("Local notes")

    def cli(self, *args, data="", ok=True):
        result = subprocess.run(
            [sys.executable, SCRIPT, *args],
            cwd=self.cwd,
            input=data,
            text=True,
            capture_output=True,
        )
        self.assertEqual(result.returncode, 0 if ok else 1, result)
        return result

    def test_compare_and_save(self):
        before = self.cli("read", "INDEX.md")
        sha = before.stderr.strip()
        self.assertEqual(sha, hashlib.sha256(before.stdout.encode()).hexdigest())
        writers = [
            subprocess.Popen(
                [sys.executable, SCRIPT, "save", "INDEX.md", sha],
                cwd=self.cwd,
                stdin=subprocess.PIPE,
                stderr=subprocess.PIPE,
            )
            for _ in range(2)
        ]
        for i, writer in enumerate(writers):
            writer.stdin.write(str(i).encode())
            writer.stdin.close()
        self.assertEqual(sorted(w.wait() for w in writers), [0, 1])
        for writer in writers:
            writer.stderr.close()
        self.assertEqual((self.root / ".history" / sha).read_text(), before.stdout)
        self.assertIn(self.cli("read", "INDEX.md").stdout, ("0", "1"))

    def test_context_and_overlap(self):
        for name in ("active/a.md", "active/b.md", "verification/test.md"):
            self.cli("save", name, "new", data=HEADER + "private body")
        out = self.cli("context", "--topic", "fix/renderer").stdout
        self.assertIn("Possible overlap", out)
        self.assertIn("verification/test.md", out)
        self.assertNotIn("private body", out)
        self.assertNotIn(
            "verification/test.md", self.cli("context", "--topic", "audio").stdout
        )
        self.assertIn("verification/test.md", self.cli("find", "PRIVATE").stdout)

    def test_validation(self):
        self.cli("check")
        self.cli(
            "save",
            "handoffs/old.md",
            "new",
            data=HEADER.replace(str(datetime.date.today()), "2000-01-01")
            + "[missing](gone.md)",
        )
        out = self.cli("check", ok=False).stdout
        for issue in ("review date", "missing next", "broken link"):
            self.assertIn(issue, out)

    def test_unsafe_writes(self):
        (self.root / "active").symlink_to(self.cwd)
        for name in ("active/out.md", "../out.md", "/tmp/out.md"):
            self.cli("save", name, "new", data="test", ok=False)
        self.cli("save", "backlog/a.md", "new", data="ghp_" + "x" * 30, ok=False)
        self.assertFalse((self.cwd / "out.md").exists())
        self.assertFalse((self.root / "backlog").exists())

    def test_absent(self):
        (self.cwd / ".vela-local").unlink()
        self.assertIn("unavailable", self.cli("context").stdout)
        self.cli("check", ok=False)

    def test_restore(self):
        old = self.cli("read", "INDEX.md")
        sha = old.stderr.strip()
        self.cli("save", "INDEX.md", sha, data="updated")
        history = self.root / ".history"
        self.assertIn(sha, (history / "versions").read_text())
        current = self.cli("read", "INDEX.md").stderr.strip()
        self.cli("save", "INDEX.md", current, data=(history / sha).read_text())
        self.assertEqual(self.cli("read", "INDEX.md").stdout, old.stdout)

    def test_setup_fresh_process(self):
        subprocess.run(
            ["git", "init", "-q", "-b", "fix/renderer"], cwd=self.cwd, check=True
        )
        (self.cwd / "scripts").mkdir()
        (self.cwd / "scripts/memory.py").symlink_to(SCRIPT)
        self.cli("save", "verification/test.md", "new", data=HEADER)

        def setup():
            return subprocess.run(
                ["bash", SCRIPT.with_name("orca-context.sh")],
                cwd=self.cwd,
                capture_output=True,
                text=True,
                check=True,
                env={"PATH": os.environ["PATH"]},
            ).stdout

        self.assertIn("verification/test.md", setup())
        (self.root / "active").symlink_to(self.cwd)
        self.assertIn("manually", setup())

    def test_uri_links(self):
        index = self.root / "INDEX.md"
        links = "[email](mailto:dev@example.com) [inline](data:text/plain,ok)"
        index.write_text(links)
        self.cli("check")
        index.write_text(links + " [local](missing.md#section)")
        self.assertIn("broken link", self.cli("check", ok=False).stdout)

    def test_long_header(self):
        header = HEADER.replace("observed", "x" * 5000)
        self.cli("save", "verification/opaque.md", "new", data=header + "body")
        self.cli("check")
        out = self.cli("context", "--topic", "renderer").stdout
        self.assertIn("verification/opaque.md", out)
        self.assertIn("0 dates need review", out)

    def test_local_head_before_origin(self):
        def git(*args):
            return subprocess.check_output(
                [
                    "git",
                    "-c",
                    "user.name=Test",
                    "-c",
                    "user.email=test@example.com",
                    "-c",
                    "commit.gpgSign=false",
                    "-c",
                    "core.hooksPath=/dev/null",
                    *args,
                ],
                cwd=self.cwd,
                text=True,
            ).strip()

        git("init", "-q", "-b", "topic")
        git("commit", "-q", "--allow-empty", "-m", "base")
        base = git("rev-parse", "HEAD")
        git("update-ref", "refs/remotes/origin/topic", base)
        git("commit", "-q", "--allow-empty", "-m", "local")
        head = git("rev-parse", "HEAD")
        path = self.root / "handoffs" / "task.md"
        path.parent.mkdir()
        body = HEADER[:-4] + (
            f"owner: test\nbranch: topic\nbase: {base}\nhead: {head}\n"
            "status: pending\nnext: review\nfiles: none\ntests: pending\nblockers: none\n---\n"
        )
        path.write_text(body)
        self.cli("check")
        path.write_text(body.replace(head, base))
        self.assertIn("branch moved", self.cli("check", ok=False).stdout)
        git("branch", "-m", "other")
        self.cli("check")

    def test_header_limit(self):

        read_header = runpy.run_path(str(SCRIPT))["read_header"]
        malformed = "---\n" + "x" * 100000
        path = mock_open(read_data=malformed)
        self.assertEqual(read_header(Mock(open=path)), "")
        self.assertTrue(path.return_value.read())
        header = HEADER.replace("observed", "x" * 65536)
        self.cli("save", "verification/large.md", "new", data=header)
        self.assertIn("header", self.cli("check", ok=False).stdout)
