# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Exercise the backport operations against isolated local Git repositories."""

import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from backport_git import apply_fix, update_base
sys.path.pop(0)


LOG = "CHANGELOG.md"
PEOPLE = "CONTRIBUTORS.md"
AUTHOR = "Contributor <contributor@example.invalid>"
SIGNOFF = "Signed-off-by: Maintainer <maintainer@example.invalid>"


def notes(*items):
    return ("# Changelog\n\n## Unreleased\n\n" + "".join(f"- {item}\n\n" for item in items)
            + "## 0.2.0\n\n- Old release.\n")


def people(*names):
    rows = "".join(f"- **[@{name}](https://github.com/{name})** — Work.\n" for name in names)
    return f"# Contributors\n\n## Contributors\n\n{rows}\n## Third-party code\n\n- Credits.\n"


class BackportGit(unittest.TestCase):
    def setUp(self):
        root = tempfile.TemporaryDirectory()
        self.addCleanup(root.cleanup)
        self.tree = Path(root.name)
        self.enterContext(patch.dict(os.environ, {
            "PATH": os.environ["PATH"], "HOME": root.name, "GIT_CONFIG_NOSYSTEM": "1",
        }, clear=True))
        self.git("init", "--initial-branch=main")
        self.git("config", "user.name", "Maintainer")
        self.git("config", "user.email", "maintainer@example.invalid")
        self.git("config", "rerere.enabled", "true")
        self.commit("0.2.0", {LOG: notes(), PEOPLE: people("Ann"), "code.c": "old\n"})
        self.git("branch", "draft")

    def git(self, *args):
        return subprocess.run(["git", *args], cwd=self.tree, capture_output=True,
                              text=True, check=True).stdout.strip()

    def commit(self, title, files):
        for name, text in files.items():
            path = self.tree / name
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_text(text)
        self.git("add", ".")
        self.git("commit", "--author", AUTHOR, "-m", title, "-m", f"Signed-off-by: {AUTHOR}")
        return self.git("rev-parse", "HEAD")

    def check_pick(self, sha):
        self.assertEqual(self.git("log", "-1", "--format=%an <%ae>"), AUTHOR)
        message = self.git("log", "-1", "--format=%B")
        self.assertIn(f"(cherry picked from commit {sha})", message)
        self.assertIn(f"Signed-off-by: {AUTHOR}", message)
        self.assertIn(SIGNOFF, message)
        self.assertNotIn("Conflicts:", message)

    def check_clean(self, sha):
        self.assertEqual(self.git("rev-parse", "HEAD"), sha)
        self.assertEqual(self.git("status", "--porcelain"), "")
        for marker in ("MERGE_HEAD", "CHERRY_PICK_HEAD"):
            self.assertFalse((self.tree / ".git" / marker).exists())
        self.assertEqual(list((self.tree / ".git/rr-cache").glob("*")), [])

    def test_select_whole_entries_and_preserve_history(self):
        # Like #376 (insertion between unrelated changes), #379 and #392.
        self.commit("New features", {LOG: notes("German", "Ubuntu")})
        polkit = self.commit("Polkit", {LOG: notes("German", "Wipe\n  secrets.", "Ubuntu")})
        wine = self.commit("Wine", {LOG: notes("Restore games.", "German", "Wipe\n  secrets.", "Ubuntu")})
        paths = self.commit("Paths", {LOG: notes("Verify.", "Quote.", "Restore games.", "German",
                                                "Wipe\n  secrets.", "Ubuntu")})
        self.git("switch", "draft")
        self.commit("Manual entries", {LOG: notes("Existing.")})
        for sha in (polkit, wine, paths):
            self.assertEqual(apply_fix(self.tree, sha), [])
            self.check_pick(sha)
        self.assertEqual((self.tree / LOG).read_text(),
                         notes("Verify.", "Quote.", "Restore games.", "Wipe\n  secrets.", "Existing."))

    def test_duplicates_even_when_git_could_merge_cleanly(self):
        self.commit("Previous", {LOG: notes("First.")})
        change = self.commit("Already recorded", {LOG: notes("Quote.", "First.")})
        credit = self.commit("Another credit", {PEOPLE: people("Ann", "Bob")})
        self.git("switch", "draft")
        tip = self.commit("Draft", {LOG: notes("First.", "Quote."), PEOPLE: people("bob", "Ann")})
        for sha, path in ((change, LOG), (credit, PEOPLE)):
            self.assertEqual(apply_fix(self.tree, sha), [path])
            self.check_clean(tip)

    def test_independent_credits_and_conflicting_edits(self):
        credit = self.commit("Credit Bob", {PEOPLE: people("Ann", "Bob")})
        edit = self.commit("Change credit", {PEOPLE: people("Ann", "Bob").replace("Work.", "Code.")})
        self.git("switch", "draft")
        self.commit("Credit Chloé", {PEOPLE: people("Ann", "Chloe")})
        self.assertEqual(apply_fix(self.tree, credit), [])
        self.check_pick(credit)
        self.assertEqual((self.tree / PEOPLE).read_text(), people("Bob", "Ann", "Chloe"))
        tip = self.commit("Manual correction", {PEOPLE: people("Bob", "Ann", "Chloe").replace("Work.", "UI.")})
        self.assertEqual(apply_fix(self.tree, edit), [PEOPLE])
        self.check_clean(tip)

    def test_only_complete_new_qt_messages_in_an_existing_context(self):
        path = "explorer/i18n/vela-files_it.ts"
        initial = """<?xml version="1.0" encoding="utf-8"?>
<!DOCTYPE TS>
<TS version="2.1" language="it_IT" sourcelanguage="en">
<context>
    <name>AddressBar</name>
    <message>
        <source>Search %1</source>
        <translation>Cerca in &quot;%1&quot;</translation>
    </message>
</context>
</TS>
"""
        added = """    <message>
        <source>Couldn&apos;t open %1</source>
        <translation>Impossibile aprire %1</translation>
    </message>
    <message>
        <source>Refresh</source>
        <translation>Aggiorna</translation>
    </message>
"""
        original = self.commit("Italian", {path: initial})
        source = initial.replace("</context>", added + "</context>")
        incoming = self.commit("New messages", {path: source})
        self.git("switch", "--detach", original)
        manual = initial.replace(
            "</context>", added.replace("Refresh", "Update").replace("open", "find") + "</context>")
        draft = self.commit("Reviewed translations", {path: manual})
        self.assertEqual(apply_fix(self.tree, incoming), [])
        self.check_pick(incoming)
        self.assertEqual((self.tree / path).read_text(), manual.replace("</context>", added + "</context>"))
        for invalid in (source.replace("Refresh", "Update"), source.replace("Cerca", "Trova"),
                        source.replace("it_IT", "de_DE"), source.replace("AddressBar", "Toolbar"),
                        source.replace("</context>", added + "</context>"), source.replace("</TS>", "")):
            self.git("switch", "--detach", original)
            change = self.commit("Ambiguous", {path: invalid})
            self.git("switch", "--detach", draft)
            self.assertEqual(apply_fix(self.tree, change), [path])
            self.check_clean(draft)

    def test_abort_entire_fix_and_preserve_previous_pick(self):
        first = self.commit("Good", {"other.c": "good\n"})
        self.commit("Feature", {LOG: notes("Feature")})
        conflict = self.commit("Mixed", {LOG: notes("New", "Feature"), "code.c": "conflict\n",
                                         "new.c": "partial\n"})
        self.git("switch", "draft")
        self.commit("Manual", {"code.c": "manual\n"})
        self.assertEqual(apply_fix(self.tree, first), [])
        self.check_pick(first)
        tip = self.git("rev-parse", "HEAD")
        self.assertEqual(apply_fix(self.tree, conflict), ["code.c"])
        self.check_clean(tip)
        self.assertFalse((self.tree / "new.c").exists())
        self.assertEqual((self.tree / LOG).read_text(), notes())
        self.assertEqual(apply_fix(self.tree, first), ["empty cherry-pick"])
        self.check_clean(tip)

    def test_refuse_history_workflow_and_ambiguous_edits(self):
        workflow = ".github/workflows/build.yml"
        change = self.commit("CI", {workflow: "tasks\n", "new.c": "new\n"})
        history = self.commit("Edit history", {LOG: notes().replace("Old release.", "Changed.")})
        self.commit("Feature", {LOG: notes("Feature")})
        edit = self.commit("Replace", {LOG: notes("Feature rewritten")})
        self.git("switch", "draft")
        tip = self.commit("Draft", {LOG: notes("Different.")})
        for sha, path in [(change, workflow), (history, LOG), (edit, LOG)]:
            self.assertEqual(apply_fix(self.tree, sha), [path])
            self.check_clean(tip)

    def test_clean_pick_would_rewrite_a_published_patch(self):
        original = self.commit("Wine", {LOG: notes("Already shipped.", "Wine minimized.")})
        edit = self.commit("Clarify", {LOG: notes("Already shipped.", "Wine minimized and restored."),
                                       "other.c": "partial\n"})
        self.git("switch", "draft")
        shipped = notes("Pending fix.", "Already shipped.", "Wine minimized.").replace(
            "- Already shipped.", "## 0.2.1\n\n- Already shipped.")
        tip = self.commit("After the patch", {LOG: shipped})
        # Demonstrate the Git merge succeeds but changes an already published note.
        self.git("switch", "--detach", tip)
        self.git("cherry-pick", "-x", "-s", edit)
        self.assertIn("Wine minimized and restored.", (self.tree / LOG).read_text())
        self.git("switch", "--detach", tip)
        self.assertEqual(apply_fix(self.tree, edit), [LOG])
        self.check_clean(tip)
        self.assertEqual((self.tree / LOG).read_text(), shipped)
        self.assertFalse((self.tree / "other.c").exists())
        # The same edit is safe in Unreleased before publication.
        self.git("switch", "--detach", original)
        self.assertEqual(apply_fix(self.tree, edit), [])
        self.check_pick(edit)

    def test_version_bumps_do_not_block_later_fixes(self):
        cmake = "CMakeLists.txt"
        conf = "packaging/versions.conf"
        project = "project(vela\n    VERSION 0.2.0\n)\n"
        base = self.commit("Version", {cmake: project, conf: "VELA_VERSION=0.2.0\n"})
        bump = self.commit("CMake bump", {cmake: project.replace("0.2.0", "0.3.0")})
        metadata = self.commit("Metadata bump", {conf: "VELA_VERSION=0.3.0\n"})
        fix = self.commit("Fix", {"code.c": "fixed\n"})
        self.git("switch", "--detach", base)
        for sha, path in ((bump, cmake), (metadata, conf)):
            self.assertEqual(apply_fix(self.tree, sha), [path])
            self.check_clean(base)
        self.assertEqual(apply_fix(self.tree, fix), [])
        self.check_pick(fix)

    def test_update_base_and_keep_manual_draft(self):
        first = self.commit("Maintenance", {"old.c": "fixed\n"})
        self.git("switch", "draft")
        self.assertEqual(update_base(self.tree, first), [])
        self.check_clean(first)
        manual = self.commit("Manual", {LOG: notes("Manual."), "code.c": "manual\n"})
        self.git("switch", "main")
        second = self.commit("Maintenance 2", {LOG: notes("Maintenance.")})
        conflict = self.commit("Incompatible", {"code.c": "conflict\n"})
        self.git("switch", "draft")
        self.assertEqual(update_base(self.tree, second), [])
        self.assertEqual(self.git("log", "-1", "--format=%P"), f"{manual} {second}")
        self.assertIn(SIGNOFF, self.git("log", "-1", "--format=%B"))
        self.assertEqual((self.tree / LOG).read_text(), notes("Maintenance.", "Manual."))
        tip = self.git("rev-parse", "HEAD")
        self.assertEqual(update_base(self.tree, second), [])
        self.check_clean(tip)
        self.assertEqual(update_base(self.tree, conflict), ["code.c"])
        self.check_clean(tip)

    def test_only_independent_guide_sections(self):
        path = "docs/updates.md"
        base = "# Updates\n\nGuide.\n"
        shared = self.commit("Guide", {path: base})
        beta = "\n## Upgrades\n\nKeep this note.\n"
        patch = "\n## Recovery\n\nPreserve downloads.\n"
        fix = self.commit("Recovery", {path: base + patch})
        self.git("switch", "--detach", shared)
        conflict = self.commit("Other upgrades", {path: base + beta.replace("Keep", "Discard")})
        self.git("switch", "--detach", shared)
        tip = self.commit("Beta guide", {path: base + beta})
        self.assertEqual(apply_fix(self.tree, conflict), [path])
        self.check_clean(tip)
        self.assertEqual(apply_fix(self.tree, fix), [])
        self.assertEqual((self.tree / path).read_text(), base + beta + patch)

    def test_dirty_worktree(self):
        sha = self.commit("Change", {"code.c": "new\n"})
        self.git("switch", "draft")
        (self.tree / "code.c").write_text("unfinished\n")
        for operation in (apply_fix, update_base):
            with self.assertRaises(RuntimeError):
                operation(self.tree, sha)
            self.assertEqual((self.tree / "code.c").read_text(), "unfinished\n")


if __name__ == "__main__":
    unittest.main()
