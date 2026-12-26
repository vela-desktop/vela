# SPDX-License-Identifier: GPL-3.0-or-later
"""Offline, cooperative maintenance of optional Vela workspace notes."""

import argparse
import datetime as dt
import fcntl
import hashlib
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

HEADER_LIMIT = 65536
ROOT = Path(".vela-local")
GROUPS = "preferences knowledge active handoffs backlog verification recovery".split()
SECRET = re.compile(
    r"-----BEGIN (?:\w+ )?PRIVATE KEY-----|\b(?:gh[pousr]_|github_pat_|sk-)[\w-]{20,}|\b(?:password|token|secret)\s*=\s*['\"]?[\w/+.-]{12,}",
    re.I,
)
FIELDS = "source checked topics".split()


def digest(data):
    return hashlib.sha256(data).hexdigest()


def note(name):
    parts = Path(name).parts
    if name != "INDEX.md" and (
        len(parts) != 2
        or parts[0] not in GROUPS
        or not re.fullmatch(r"[\w.-]+\.md", parts[1])
    ):
        raise ValueError("invalid note path")
    path = ROOT / name
    if path.is_symlink() or path.parent.is_symlink() and path.parent != ROOT:
        raise ValueError("unexpected nested symlink")
    if path.exists() and not path.is_file():
        raise ValueError("expected a regular note file")
    return path


def atomic(path, data):
    path.parent.mkdir(mode=0o700, exist_ok=True)
    with tempfile.NamedTemporaryFile(dir=path.parent, delete=False) as out:
        try:
            out.write(data)
            out.flush()
            os.fsync(out.fileno())
            os.replace(out.name, path)
        finally:
            Path(out.name).unlink(missing_ok=True)


def save(name, expected, data):
    path = note(name)
    if not data.strip() or SECRET.search(data.decode()):
        raise ValueError("empty note or possible credential")
    history = ROOT / ".history"
    if history.is_symlink() or (history / "versions").is_symlink():
        raise ValueError("invalid history directory")
    fd = os.open(ROOT, os.O_DIRECTORY)
    try:
        fcntl.flock(fd, fcntl.LOCK_EX)
        old = path.read_bytes() if path.exists() else None
        if expected != (digest(old) if old is not None else "new"):
            raise ValueError("note changed, reread and reconcile")
        if old is not None:
            atomic(history / digest(old), old)
            with (history / "versions").open("a") as log:
                print(dt.datetime.now(dt.UTC).isoformat(), digest(old), name, file=log)
            print(f"Previous version: {digest(old)}", file=sys.stderr)
        atomic(path, data)
    finally:
        os.close(fd)


def read_header(path):
    with path.open() as stream:
        return header_text(stream.read(HEADER_LIMIT))


def header_text(body):
    if not body.startswith("---\n"):
        return ""
    end = body.find("\n---\n", 4, HEADER_LIMIT)
    return body[: end + 5] if end >= 0 else ""


def metadata(body):
    header = header_text(body)[4:-5]
    return {
        k: v.strip()
        for k, sep, v in (line.partition(":") for line in header.splitlines())
        if sep
    }


def git(*args):
    result = subprocess.run(
        ["git", "--no-lazy-fetch", *args],
        stdout=subprocess.PIPE,
        stderr=subprocess.DEVNULL,
        text=True,
    )
    return result.stdout.strip() if result.returncode == 0 else ""


def expired(meta):
    try:
        age = (dt.date.today() - dt.date.fromisoformat(meta["checked"])).days
        return not 0 <= age < int(meta.get("days", 90))
    except (ValueError, KeyError):
        return True


def problems(name, body, meta, index):
    group = name.split("/")[0]
    if SECRET.search(body):
        yield "possible credential"
    for link in re.findall(r"\]\(([^)# ]+)", body):
        if re.match(r"[A-Za-z][A-Za-z0-9+.-]*:", link):
            continue
        if not (ROOT / name).parent.joinpath(link).is_file():
            yield "broken link"
    if name == "INDEX.md":
        return
    if not header_text(body):
        yield f"missing or incomplete header within {HEADER_LIMIT} characters"
    if group in ("knowledge", "preferences") and f"({name})" not in index:
        yield "missing from index"
    required = FIELDS.copy()
    if group in ("active", "handoffs"):
        required.extend("owner branch base status next".split())
        if group == "handoffs":
            required.extend("head files tests blockers".split())
    for key in required:
        if not meta.get(key):
            yield f"missing {key}"
    if expired(meta):
        yield "review date or interval"
    if re.search(r"~/[^\s`]+/", body) and group in ("handoffs", "recovery"):
        yield "warning: historical path, verify workspace before use"
    for key in ("base", "head"):
        sha = meta.get(key)
        if sha and (
            not re.fullmatch("[0-9a-f]{7,40}", sha)
            or not git("rev-parse", "--verify", sha + "^{commit}")
        ):
            yield f"unresolved {key}"
    branch = meta.get("branch")
    if branch:
        refs = [
            git(
                "rev-parse",
                "--verify",
                "--end-of-options",
                prefix + branch + "^{commit}",
            )
            for prefix in ("refs/heads/", "refs/remotes/origin/")
        ]
        if not any(refs):
            yield "warning: branch absent locally"
        elif meta.get("head") and not (refs[0] or refs[1]).startswith(meta["head"]):
            yield "branch moved"


def scan(command, topic):
    if not ROOT.is_dir():
        print("Optional local notes unavailable. See docs/orca.md.")
        return int(command == "check")
    index = note("INDEX.md")
    body = index.read_text() if index.exists() else ""
    names = ["INDEX.md"] if body else []
    for group in GROUPS:
        if (ROOT / group).is_symlink():
            raise ValueError("unexpected nested symlink")
        names.extend(
            sorted(str(p.relative_to(ROOT)) for p in (ROOT / group).glob("*.md"))
        )
    warnings = []
    issues = [] if body else ["Missing INDEX.md"]
    active = {}
    matches = []
    terms = set(re.findall(r"\w+", topic.lower())) - {"main", "feat", "fix", "chore"}
    docs = terms | ({"testing", "performance"} if "renderer" in terms else set())
    if len(body.encode()) > 3072:
        issues.append("Index exceeds 3 KiB")
    pending = 0
    for name in names:
        path = note(name)
        if command in ("status", "context"):
            content = read_header(path)
        else:
            content = path.read_text()
        meta = metadata(content)
        topics = set(meta.get("topics", "").lower().split())
        if name.startswith("active/"):
            for key in topics:
                if key in active:
                    issues.append(f"Possible overlap: {active[key]} and {name}")
                active[key] = name
        if command == "context" and name != "INDEX.md":
            pending += expired(meta)
        if command == "check":
            for msg in problems(name, content, meta, body):
                target = warnings if msg.startswith("warning:") else issues
                target.append(f"{name}: {msg}")
        elif command == "find":
            if topic.casefold() in (name + content).casefold():
                print(name)
        elif command == "context":
            if name.startswith("active/") or terms & (
                topics | set(re.findall(r"\w+", name.lower()))
            ):
                matches.append(name)
    if command != "find":
        print(
            f"{len(names)} notes, index {len(body.encode())} bytes. Read .vela-local/INDEX.md."
        )
        if command == "context":
            for doc in sorted(Path("docs").glob("*.md")):
                if docs & set(re.findall(r"\w+", doc.stem)):
                    print(doc)
            print(*matches, sep="\n")
            print(
                f"{pending} dates need review. {sum(n.startswith('handoffs/') for n in names)} handoffs available."
            )
            print("Recheck volatile facts. Use memory.py find or check for details.")
        else:
            for group in GROUPS:
                print(group, sum(n.startswith(group + "/") for n in names))
        for issue in warnings + issues:
            print(issue)
    return int(bool(issues) and command == "check")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    commands = parser.add_subparsers(dest="command", required=True)
    for cmd in ("status", "check"):
        commands.add_parser(cmd)
    commands.add_parser("context").add_argument("--topic", default="")
    commands.add_parser("find").add_argument("topic")
    commands.add_parser("read").add_argument("name")
    write = commands.add_parser("save")
    write.add_argument("name")
    write.add_argument("expected")
    args = parser.parse_args()
    if args.command == "save":
        save(args.name, args.expected, sys.stdin.buffer.read())
    elif args.command == "read":
        data = note(args.name).read_bytes()
        print(digest(data), file=sys.stderr)
        sys.stdout.buffer.write(data)
    else:
        return scan(args.command, getattr(args, "topic", ""))


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (OSError, ValueError) as error:
        sys.exit(str(error))
