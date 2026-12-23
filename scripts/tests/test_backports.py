# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

"""Exercise the backport queue with a local bare remote and an offline gh."""

import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

SCRIPT = Path(__file__).resolve().parents[1] / "release.py"
BASE = "release/0.2"
GH = r'''#!/usr/bin/env python3
import json, os, subprocess, sys
from pathlib import Path

state = Path(os.environ["TEST_GH_STATE"])
data = json.loads(state.read_text())
args = sys.argv[1:]
def arg(flag):
    return args[args.index(flag) + 1]

def git(*args):
    return subprocess.check_output(["git", "--git-dir", str(state.parent / "remote.git"), *args],
                                   text=True).strip()

if args[:2] == ["release", "list"]:
    result = [{"tagName": tag, "isDraft": tag == "v0.3.0"}
              for tag in ("v0.3.0", "v0.1.12", "rehearsal/v0.2.1", "v0.2.0")]
elif args[:2] == ["pr", "list"] and arg("--base") == "main":
    assert arg("--label") == "backport-0.2" and arg("--state") == "merged"
    result = data["sources"]
elif args[:2] == ["pr", "list"]:
    assert arg("--base") == "release/0.2" and arg("--state") == "all"
    limit = int(arg("--limit"))
    assert limit <= 40 or "commits" not in arg("--json").split(",")
    result = [pr.copy() for pr in data["prs"][:limit]]
    if os.environ.get("TEST_READY_DURING_SYNC"):
        data["prs"][0]["isDraft"] = False
        state.write_text(json.dumps(data))
    for pr in result:
        if "commits" in pr:
            continue
        head = pr["headRefName"]
        pr["headRefOid"] = git("rev-parse", head)
        pr["commits"] = [
            {"oid": sha, "messageHeadline": git("show", "-s", "--format=%s", sha),
             "messageBody": git("show", "-s", "--format=%b", sha)}
            for sha in git("rev-list", "--reverse", "release/0.2.." + head).splitlines()]
elif args[:2] == ["pr", "view"]:
    assert arg("--json") == "commits"
    pr = next(row for row in data["prs"] if row["number"] == int(args[2]))
    data.setdefault("views", []).append(pr["number"])
    state.write_text(json.dumps(data))
    print(json.dumps({"commits": pr["commits"]}))
    sys.exit(0)
elif args[:2] == ["pr", "create"]:
    assert "--draft" in args and arg("--base") == "release/0.2"
    if os.environ.get("TEST_FAIL_CREATE"):
        sys.exit("Unable to create draft")
    head = arg("--head")
    assert git("rev-parse", "--verify", "refs/heads/" + head)
    assert not any(pr["headRefName"] == head for pr in data["prs"])
    data["prs"].append(dict(number=999, state="OPEN", isDraft=True, headRefName=head,
                            isCrossRepository=False, mergeCommit=None))
    state.write_text(json.dumps(data))
    print("https://github.com/vela-desktop/vela/pull/999")
    sys.exit(0)
else:
    sys.exit("Unexpected gh command: " + repr(args))
print(json.dumps([{key: row[key] for key in arg("--json").split(",")} for row in result]))
'''


class Backports(unittest.TestCase):
    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="vela-backports-")
        self.addCleanup(tmp.cleanup)
        root = Path(tmp.name)
        self.work = root / "work"
        self.work.mkdir()
        self.state = root / "gh.json"
        self.state.write_text('{"sources": [], "prs": []}')
        (root / "gh").write_text(GH)
        (root / "gh").chmod(0o755)
        self.env = {"HOME": str(root), "PATH": f"{root}:{os.environ['PATH']}", "TEST_GH_STATE": str(self.state),
                    "GIT_CONFIG_GLOBAL": os.devnull, "GIT_CONFIG_NOSYSTEM": "1", "GIT_ALLOW_PROTOCOL": "file",
                    "GIT_AUTHOR_NAME": "Test", "GIT_AUTHOR_EMAIL": "test@example.invalid",
                    "GIT_COMMITTER_NAME": "Test", "GIT_COMMITTER_EMAIL": "test@example.invalid"}
        self.git("init", "--bare", "--initial-branch=main", str(root / "remote.git"))
        self.git("init", "--initial-branch=main")
        self.git("remote", "add", "origin", str(root / "remote.git"))
        self.change("CMakeLists.txt", "project(vela\n    VERSION 0.2.0\n)")
        self.git("tag", "v0.2.0")
        self.git("branch", BASE)
        self.change("CMakeLists.txt", "project(vela\n    VERSION 0.3.0\n)")
        self.git("push", "--tags", "origin", "main", BASE)

    def git(self, *args):
        return subprocess.check_output(["git", *args], cwd=self.work, env=self.env, text=True,
                                       stderr=subprocess.PIPE).strip()

    def change(self, name, text, number=None):
        (self.work / name).write_text(text + "\n")
        self.git("add", name)
        flag = "-m" if self.env.get("TEST_NO_SIGNOFF") else "-sm"
        self.git("commit", flag, f"Update {name}" + (f" (#{number})" if number else ""))
        if number:
            self.git("push", "origin", "main")
            data = self.data()
            # gh does not return the commits in main's application order.
            data["sources"].insert(0, dict(number=number, mergeCommit={"oid": self.git("rev-parse", "HEAD")},
                                           mergedAt="2026-12-01T00:00:00Z"))
            self.state.write_text(json.dumps(data))

    def data(self):
        return json.loads(self.state.read_text())

    def run_queue(self, *args, status=0):
        proc = subprocess.run([sys.executable, "-I", str(SCRIPT), "backports", *args],
                              text=True, capture_output=True, timeout=30, cwd=self.work, env=self.env)
        self.assertEqual(proc.returncode, status, proc.stdout + proc.stderr)
        return proc.stdout

    def refs(self):
        return self.git("ls-remote", "origin")

    def test_forty_targets_fetch_commits_only_for_eligible_prs(self):
        self.change("first", "merged port", 349)
        first = self.git("rev-parse", "HEAD")
        self.change("second", "open port", 359)
        second = self.git("rev-parse", "HEAD")
        data = self.data()
        # A merged fork and an open local port count. Open forks do not.
        data["prs"] = [dict(number=n, state="OPEN", isDraft=True, isCrossRepository=True,
                            headRefName=f"port-{n}", headRefOid=second, mergeCommit=None, commits=[])
                       for n in range(400, 440)]
        data["prs"][0].update(state="MERGED", isDraft=False, mergeCommit={"oid": first},
                              commits=[{"messageBody": f"(cherry picked from commit {first})"}])
        data["prs"][-1].update(isCrossRepository=False,
                               commits=[{"messageBody": f"(cherry picked from commit {second})"}])
        self.state.write_text(json.dumps(data))
        report = self.run_queue()
        self.assertIn("#349 integrated via #400", report)
        self.assertIn("#359 in review via #439", report)
        self.assertCountEqual(self.data()["views"], [400, 439])

    def test_preview_and_cumulative_queue_skip_only_the_conflict(self):
        self.change("shared", "one", 379)
        self.change("new-api", "Experimental only")
        self.change("new-api", "needs the new API", 407)
        self.change("shared", "two", 387)
        before = self.refs()
        self.assertIn("#407 needs manual work on new-api", self.run_queue())
        self.assertEqual(self.refs(), before)
        self.assertEqual(self.data()["prs"], [])
        self.assertIn("#407 needs manual work on new-api", self.run_queue("--sync"))
        pr, = self.data()["prs"]
        head = pr["headRefName"]
        self.assertTrue(head.startswith("backport/0.2-queue-"))
        self.assertEqual(self.git("show", f"origin/{head}:shared"), "two")
        self.assertEqual(self.git("ls-tree", f"origin/{head}", "new-api"), "")
        self.assertEqual(self.git("rev-list", "--count", f"{BASE}..origin/{head}"), "2")
        self.git("switch", "--detach", f"origin/{head}")
        self.change("notes", "Reviewed manually")
        manual = self.git("rev-parse", "HEAD")
        self.git("push", "origin", f"HEAD:refs/heads/{head}")
        self.git("switch", "main")
        self.change("later", "another fix", 423)
        self.run_queue("--sync")
        self.assertEqual(self.git("rev-parse", f"origin/{head}^"), manual)
        self.assertEqual(self.git("show", f"origin/{head}:later"), "another fix")
        after = self.refs()
        self.run_queue("--sync")
        self.assertEqual(self.refs(), after)
        self.assertEqual(self.data()["prs"], [pr])

    def test_retry_after_push_and_freeze_once_ready(self):
        self.change("fix", "first", 349)
        self.env["TEST_FAIL_CREATE"] = "1"
        self.run_queue("--sync", status=1)
        pushed = self.refs()
        self.assertIn("refs/heads/backport/", pushed)
        self.assertEqual(self.data()["prs"], [])
        del self.env["TEST_FAIL_CREATE"]
        self.run_queue("--sync")
        self.assertEqual(self.refs(), pushed)
        data = self.data()
        pr, = data["prs"]
        pr["isDraft"] = False
        self.state.write_text(json.dumps(data))
        self.change("late", "for next batch", 359)
        frozen = self.refs()
        self.run_queue("--sync")
        self.assertEqual(self.refs(), frozen)
        self.assertEqual(self.data()["prs"], [pr])

    def test_ready_during_sync_stops_publication(self):
        self.change("fix", "first", 349)
        self.run_queue("--sync")
        self.change("other", "second", 359)
        self.env["TEST_READY_DURING_SYNC"] = "1"
        before = self.refs()
        self.run_queue("--sync", status=1)
        self.assertFalse(self.data()["prs"][0]["isDraft"])
        self.assertEqual(self.refs(), before)

    def test_release_preparation_pauses_picks(self):
        self.change("fix", "next patch", 349)
        self.git("switch", BASE)
        self.change("CMakeLists.txt", "project(vela\n    VERSION 0.2.1\n)")
        self.git("push", "origin", BASE)
        before = self.refs()
        self.assertIn("paused", self.run_queue("--sync"))
        self.assertEqual(self.refs(), before)
        self.assertEqual(self.data()["prs"], [])

    def test_manual_adaptation_counts_before_and_after_squash(self):
        self.change("transfer", "main implementation", 407)
        sha = self.git("rev-parse", "HEAD")
        branch = "backport/0.2-files-transfers"
        self.git("switch", "-c", branch, BASE)
        (self.work / "other-file").write_text("adapted to 0.2\n")
        self.git("add", "other-file")
        self.git("commit", "-sm", f"Port to 0.2\n\n(cherry picked from commit {sha})")
        self.git("push", "origin", branch)
        data = self.data()
        pr = dict(number=435, headRefName=branch, state="OPEN", isDraft=True,
                  isCrossRepository=False, mergeCommit=None)
        data["prs"].append(pr)
        # A proposed port in a fork or a closed, unmerged draft cannot claim the fix.
        for alternate in (dict(pr, isCrossRepository=True), dict(pr, state="CLOSED")):
            self.state.write_text(json.dumps(dict(data, prs=[alternate])))
            self.assertIn("#407 staged", self.run_queue())
        for state in ("OPEN", "MERGED"):
            with self.subTest(state=state):
                if state == "MERGED":
                    self.git("switch", BASE)
                    self.git("merge", "--squash", branch)
                    self.git("commit", "-sm", "Files backport (#435)")
                    self.git("push", "origin", BASE)
                    pr.update(state=state, isDraft=False, mergeCommit={"oid": self.git("rev-parse", "HEAD")})
                self.state.write_text(json.dumps(data))
                before = self.refs()
                expected = "in review" if state == "OPEN" else "integrated"
                self.assertIn(f"#407 {expected} via #435", self.run_queue("--sync"))
                self.assertEqual(self.refs(), before)
                self.assertEqual(self.data(), data)

    def test_removed_label_and_closed_queue_do_not_discard_work(self):
        self.change("fix", "first", 349)
        self.run_queue("--sync")
        data = self.data()
        before = self.refs()
        self.state.write_text(json.dumps(dict(data, sources=[])))
        self.assertIn("Unlabelled pick", self.run_queue("--sync"))
        self.assertEqual(self.refs(), before)
        data["prs"][0]["state"] = "CLOSED"
        self.state.write_text(json.dumps(data))
        self.change("another", "independent", 359)
        self.assertIn("#349 held in closed queue", self.run_queue("--sync"))
        self.assertEqual(len(self.data()["prs"]), 2)
        self.assertEqual(self.git("show", "origin/backport/0.2-queue-359:another"), "independent")

    def test_interrupted_push_with_unexpected_commits_is_not_published(self):
        self.change("fix", "first", 349)
        self.env["TEST_FAIL_CREATE"] = "1"
        self.run_queue("--sync", status=1)
        del self.env["TEST_FAIL_CREATE"]
        head = "backport/0.2-queue-349"
        self.git("switch", "--detach", f"origin/{head}")
        self.change("local", "unreviewed")
        self.git("push", "origin", f"HEAD:refs/heads/{head}")
        before = self.refs()
        self.run_queue("--sync", status=1)
        self.assertEqual(self.refs(), before)
        self.assertEqual(self.data()["prs"], [])

    def test_no_follow_tags_and_skip_already_published_fix(self):
        self.git("config", "push.followTags", "true")
        self.change("late", "independent", 359)
        self.git("tag", "-am", "Never push this", "local-test", BASE)
        data = self.data()
        data["sources"].append(dict(number=300, mergeCommit={"oid": self.git("rev-parse", BASE)}))
        self.state.write_text(json.dumps(data))
        self.assertIn("#300 already on release/0.2", self.run_queue("--sync"))
        self.assertNotIn("local-test", self.refs())
        self.assertEqual(len(self.data()["prs"]), 1)

    def test_unsigned_squash_gets_a_warning_and_only_bot_signoff(self):
        self.env["TEST_NO_SIGNOFF"] = "1"
        self.change("fix", "new", 359)
        self.env.update(GIT_COMMITTER_NAME="Bot", GIT_COMMITTER_EMAIL="bot@example.invalid")
        self.assertIn("#359 check original author DCO", self.run_queue("--sync"))
        msg = self.git("log", "-1", "--format=%B", "origin/backport/0.2-queue-359")
        self.assertIn("Signed-off-by: Bot <bot@example.invalid>", msg)
        self.assertNotIn("Signed-off-by: Test", msg)

    def test_late_label_during_preparation_is_reported_but_not_applied(self):
        self.change("fix", "new", 359)
        branch = "prepare/v0.2.1"
        self.git("push", "origin", f"{BASE}:refs/heads/{branch}")
        data = self.data()
        data["prs"].append(dict(number=400, headRefName=branch, state="OPEN", isDraft=False,
                                isCrossRepository=False, mergeCommit=None))
        self.state.write_text(json.dumps(data))
        before = self.refs()
        self.assertIn("paused", self.run_queue("--sync"))
        self.assertEqual(self.refs(), before)

    def test_merge_commit_defers_only_its_own_fix(self):
        self.change("first", "before merge", 349)
        self.git("switch", "-c", "topic")
        self.change("topic-only", "requires a mainline decision")
        self.git("switch", "main")
        self.git("merge", "--no-ff", "--signoff", "-m", "Merge topic", "topic")
        data = self.data()
        data["sources"].append(dict(number=350, mergeCommit={"oid": self.git("rev-parse", "HEAD")}))
        self.state.write_text(json.dumps(data))
        self.change("last", "after merge", 359)

        report = self.run_queue("--sync")
        self.assertIn("#350 needs manual work on merge commit", report)
        pr, = self.data()["prs"]
        head = f"origin/{pr['headRefName']}"
        self.assertEqual(self.git("diff", "--name-only", BASE, head).splitlines(), ["first", "last"])
        before = self.refs()
        self.assertIn("#350 needs manual work on merge commit", self.run_queue("--sync"))
        self.assertEqual(self.refs(), before)
