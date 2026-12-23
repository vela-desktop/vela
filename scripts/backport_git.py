# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Apply one fix or update a backport draft in a clean, temporary worktree."""

from pathlib import Path
import re
import subprocess
from xml.etree import ElementTree as ET

LISTS = ("CHANGELOG.md", "CONTRIBUTORS.md")
VERSIONS = {
    "CMakeLists.txt": re.compile(r"^\s*VERSION\s+([0-9][0-9.]*)", re.M),
    "packaging/versions.conf": re.compile(r"^VELA_VERSION=(.*)$", re.M),
}


def _git(tree, *args, check=True):
    result = subprocess.run(["git", "-c", "rerere.enabled=false", *args],
                            cwd=tree, capture_output=True, check=check)
    # Do not let universal newline translation rewrite the rest of a document.
    result.stdout = result.stdout.decode("utf-8", "surrogateescape")
    return result


def _section(name, text):
    """Keep the introduction and published history byte-for-byte."""
    title = "Unreleased" if name == "CHANGELOG.md" else "Contributors"
    heading = f"## {title}\n\n"
    if text.count(heading) != 1:
        raise ValueError
    before, body = text.split(heading)
    if before and not before.endswith("\n"):
        raise ValueError
    end = re.search(r"^## ", body, re.M)
    if not end:
        raise ValueError
    return before + heading, body[:end.start()], body[end.start():]


def _entries(name, body):
    """Map a complete note or a contributor login to the original wording."""
    entries = {}
    if not body:
        return entries
    if not body.endswith("\n\n"):
        raise ValueError
    notes = name == "CHANGELOG.md"
    for item in body[:-2].split("\n\n" if notes else "\n"):
        if notes:
            if not re.fullmatch(r"- \S[^\n]*(?:\n  \S[^\n]*)*", item):
                raise ValueError
            key = " ".join(item.split())
        else:
            match = re.fullmatch(r"- \*\*\[@([a-zA-Z0-9-]+)\]\(https://github\.com/\1\)\*\* .+", item)
            if not match:
                raise ValueError
            key = match[1].lower()
        if key in entries:
            raise ValueError
        entries[key] = item
    return entries


def _combine(name, base, draft, incoming):
    """Take only whole additions from the incoming delta, never unrelated entries."""
    old_head, old, old_tail = _section(name, base)
    head, current, tail = _section(name, draft)
    new_head, new, new_tail = _section(name, incoming)
    if (old_head, old_tail) != (new_head, new_tail):
        raise ValueError
    original = _entries(name, old)
    ours = _entries(name, current)
    theirs = _entries(name, new)
    if [v for k, v in theirs.items() if k in original] != list(original.values()):
        raise ValueError
    added = []
    for key, value in theirs.items():
        if key in original:
            continue
        if key not in ours:
            added.append(value)
        elif name == "CONTRIBUTORS.md" and ours[key] != value:
            raise ValueError
    sep = "\n\n" if name == "CHANGELOG.md" else "\n"
    return head + "".join(item + sep for item in added) + current + tail


def _check_fix(tree, base, tip):
    """Keep automatic picks out of workflow files and previously released notes."""
    changed = _git(tree, "diff", "--name-only", "-z", "--no-renames", base, tip, "--",
                   ".github/workflows", *LISTS, *VERSIONS, ":(glob)*/i18n/*.ts").stdout.split("\0")
    blocked = [file for file in changed if file.startswith(".github/workflows")]
    if blocked:
        return blocked
    for name in changed:
        if not name:
            continue
        texts = []
        for ref in (base, tip):
            result = _git(tree, "cat-file", "blob", f"{ref}:{name}", check=False)
            if result.returncode:
                return [name]
            texts.append(result.stdout)
        if name in VERSIONS:
            version = VERSIONS[name]
            if version.findall(texts[0]) != version.findall(texts[1]):
                return [name]
            continue
        try:
            if name.endswith(".ts"):
                old_meta, old = _catalog(texts[0])
                meta, current = _catalog(texts[1])
                if old_meta != meta or any(key not in current or current[key].group() != block.group()
                                           for key, block in old.items()):
                    return [name]
                continue
            old_head, _, old_tail = _section(name, texts[0])
            new_head, new, new_tail = _section(name, texts[1])
            if (old_head, old_tail) != (new_head, new_tail):
                return [name]
            _entries(name, new)  # Reject duplicates even after a clean merge.
        except (ValueError, ET.ParseError):
            return [name]
    return []


def _catalog(text):
    """Pair unambiguous Qt message keys with their original XML, including indentation."""
    if re.search(r"<!(?!DOCTYPE TS>)|<\?(?!xml )", text):
        raise ValueError
    root = ET.fromstring(text)
    if (root.tag != "TS" or root.get("version") != "2.1" or not root.get("language")
            or root.get("sourcelanguage") != "en"):
        raise ValueError
    contexts, keys = set(), []
    for context in root:
        name = context.findtext("name")
        if (context.tag != "context" or not name or name in contexts
                or context[0].tag != "name" or len(context[0])):
            raise ValueError
        contexts.add(name)
        for message in context[1:]:
            parts = [node.tag for node in message]
            if (message.tag != "message" or parts not in (["source", "translation"],
                    ["source", "comment", "translation"], ["source", "extracomment", "translation"])
                    or not message[0].text or len(message[0]) or message.attrib not in ({}, {"numerus": "yes"})
                    or bool(len(message[-1])) != bool(message.attrib)
                    or any(form.tag != "numerusform" or len(form) for form in message[-1])):
                raise ValueError
            keys.append((name, message[0].text, message.findtext("comment", "")))
    blocks = re.finditer(r"^[ \t]*<message(?: numerus=\"yes\")?>.*?</message>\n", text, re.M | re.S)
    messages = dict(zip(keys, blocks, strict=True))
    if len(messages) != len(keys):
        raise ValueError
    return root.attrib, messages


def _combine_ts(base, draft, incoming):
    """Only copy complete new messages. Never serialize or edit existing translations."""
    old_meta, old = _catalog(base)
    meta, current = _catalog(draft)
    new_meta, new = _catalog(incoming)
    if not old_meta == meta == new_meta:
        raise ValueError
    anchors = {key[0]: block.end() for key, block in current.items()}
    inserts = []
    for key, block in reversed(new.items()):
        if key in old:
            continue
        if key in current or key[0] not in anchors:
            raise ValueError
        inserts.append((anchors[key[0]], block.group()))
        incoming = incoming[:block.start()] + incoming[block.end():]
    if incoming != base or not inserts:
        raise ValueError
    for offset, block in sorted(inserts, key=lambda pair: pair[0], reverse=True):
        draft = draft[:offset] + block + draft[offset:]
    _catalog(draft)
    return draft


def _combine_guide(base, draft, incoming):
    """Both branches append a distinct, self-contained prose section to the same guide."""
    if not base.endswith("\n") or not draft.startswith(base) or not incoming.startswith(base):
        raise ValueError
    section = re.compile(r"\n## ([A-Za-z0-9 ]+)\n\n(?:[A-Za-z0-9][^\n]*\n)+")
    titles = {title.casefold() for title in re.findall(r"^#+ (.+)$", base, re.M)}
    for text in (draft, incoming):
        match = section.fullmatch(text[len(base):])
        if not match or match[1].casefold() in titles:
            raise ValueError
        titles.add(match[1].casefold())
    return draft + incoming[len(base):]


def _resolve(tree, merge):
    stages = {}
    for record in _git(tree, "ls-files", "-u", "-z").stdout.split("\0"):
        if record:
            metadata, name = record.split("\t", 1)
            mode, oid, stage = metadata.split()
            stages.setdefault(name, {})[stage] = (mode, oid)
    blocked = []
    for name, versions in stages.items():
        catalog = not merge and re.fullmatch(r"[\w-]+/i18n/[\w-]+\.ts", name)
        guide = re.fullmatch(r"docs/[\w-]+\.md", name)
        if ((name not in LISTS and not catalog and not guide) or len(versions) != 3
                or any(mode != "100644" for mode, _ in versions.values()) or (tree / name).is_symlink()):
            blocked.append(name)
            continue
        blobs = [_git(tree, "cat-file", "blob", versions[i][1]).stdout for i in "123"]
        try:
            if catalog:
                combined = _combine_ts(*blobs)
            elif guide:
                combined = _combine_guide(*blobs)
            else:
                combined = _combine(name, *blobs)
        except (ValueError, ET.ParseError):
            blocked.append(name)
            continue
        (tree / name).write_text(combined, encoding="utf-8", errors="surrogateescape")
        _git(tree, "add", "--", name)
    return blocked if stages else None


def _integrate(tree, sha, *, merge):
    if not re.fullmatch(r"[a-f0-9]{7,64}", sha):
        raise ValueError("Expected a commit SHA")
    git_dir = Path(_git(tree, "rev-parse", "--absolute-git-dir").stdout.strip())
    markers = ("CHERRY_PICK_HEAD", "MERGE_HEAD", "REVERT_HEAD", "rebase-apply", "rebase-merge", "sequencer")
    if (any((git_dir / marker).exists() for marker in markers)
            or _git(tree, "status", "--porcelain", "--untracked-files=normal").stdout):
        raise RuntimeError("Backports require a clean worktree")
    if merge:
        command = ("merge", "--ff", "--no-edit", "--signoff")
        pending = git_dir / "MERGE_HEAD"
    else:
        command = ("cherry-pick", "-x", "-s")
        pending = git_dir / "CHERRY_PICK_HEAD"
        # A maintainer must choose the mainline parent for a merge commit.
        if _git(tree, "rev-list", "--no-walk", "--merges", sha).stdout:
            return ["merge commit"]
        if blocked := _check_fix(tree, sha + "^", sha):
            return blocked

    try:
        result = _git(tree, *command, sha, check=False)
        if result.returncode == 0:
            return []
        if result.returncode != 1 or not pending.exists():
            result.check_returncode()
        blocked = _resolve(tree, merge)
        if blocked:
            return blocked
        if not merge and not _git(tree, "diff", "--cached", "--name-only").stdout:
            return ["empty cherry-pick"]
        if blocked is None:
            result.check_returncode()
        _git(tree, "commit", "--no-edit", "--cleanup=strip", "--signoff")
        return []
    finally:
        # Abort just this operation. Earlier picks and manual draft edits stay put.
        if pending.exists():
            _git(tree, command[0], "--abort")


def apply_fix(tree: Path, sha: str) -> list[str]:
    """Cherry-pick a squash commit or return what needs manual backporting."""
    before = _git(tree, "rev-parse", "HEAD").stdout.strip()
    if blocked := _integrate(tree, sha, merge=False):
        return blocked
    # A note still under Unreleased on main may already be in a published
    # section on this branch. Check the actual result even if Git merged cleanly.
    if blocked := _check_fix(tree, before, "HEAD"):
        _git(tree, "reset", "--keep", before)
        return blocked
    return []


def update_base(tree: Path, sha: str) -> list[str]:
    """Bring a draft up to the release tip without rewriting its history."""
    return _integrate(tree, sha, merge=True)
