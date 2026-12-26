# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
"""Reconcile the current Beta's labelled fixes with its maintenance PRs."""

from collections import Counter
import json
import os
from pathlib import Path
import re
import subprocess
import sys
import tempfile

from backport_git import apply_fix, update_base

PICK = re.compile(r"^\(cherry picked from commit ([0-9a-f]{40})\)$", re.M)
PR_FIELDS = "number,state,isCrossRepository,headRefName,headRefOid,isDraft,commits,mergeCommit"


def command(*args, cwd=None):
    return subprocess.run(args, cwd=cwd, check=True, capture_output=True, text=True).stdout.strip()


def listing(repo, kind, fields, *filters, limit=1000):
    rows = json.loads(command("gh", kind, "list", "--repo", repo, *filters,
                              "--json", fields, "--limit", str(limit)))
    if not isinstance(rows, list) or len(rows) >= 1000:
        raise RuntimeError(f"Incomplete GitHub {kind} inventory")
    return rows


def latest(repo):
    versions = []
    for row in listing(repo, "release", "tagName,isDraft"):
        match = re.fullmatch(r"v0\.(\d+)\.(\d+)", row["tagName"])
        if match and not row["isDraft"]:
            versions.append(tuple(map(int, match.groups())))
    if not versions:
        raise RuntimeError("No published Beta")
    minor, patch = max(versions)
    return f"0.{minor}", f"0.{minor}.{patch}"


def targets(repo, branch):
    # gh requests 100 authors per commit and 100 commits per PR. A 50-PR
    # page already exceeds GitHub's GraphQL node budget.
    filters = ("--base", branch, "--state", "all")
    rows = listing(repo, "pr", PR_FIELDS, *filters, limit=40)
    if len(rows) == 40:
        rows = listing(repo, "pr", PR_FIELDS.replace(",commits", ""), *filters)
        for row in rows:
            if not row["isCrossRepository"] or row["state"] == "MERGED":
                row["commits"] = json.loads(command("gh", "pr", "view", str(row["number"]),
                                                     "--repo", repo, "--json", "commits"))["commits"]
    return [pr for pr in rows if not pr["isCrossRepository"] or pr["state"] == "MERGED"]


def sources(repo, series):
    rows = listing(repo, "pr", "number,mergeCommit", "--base", "main",
                   "--state", "merged", "--label", f"backport-{series}")
    return {pr["mergeCommit"]["oid"]: pr["number"] for pr in rows}


def origins(pr):
    if len(pr["commits"]) >= 100:
        raise RuntimeError(f"PR #{pr['number']} may have truncated commit history")
    return {oid for commit in pr["commits"] for oid in PICK.findall(commit["messageBody"])}


def inventory(prs, prefix):
    """The PR's original commits retain -x even when GitHub squashes the batch."""
    known = {}
    priority = {"CLOSED": 0, "OPEN": 1, "MERGED": 2}
    queue = None
    for pr in prs:
        managed = re.fullmatch(re.escape(prefix) + r"\d+", pr["headRefName"])
        if pr["state"] == "CLOSED" and not managed:
            continue
        if pr["state"] == "OPEN" and managed:
            if queue:
                raise RuntimeError("Multiple open queue PRs, reconcile them before retrying")
            queue = pr
        for oid in origins(pr):
            if oid not in known or priority[pr["state"]] > priority[known[oid]["state"]]:
                known[oid] = pr
    return queue, known


def refs(remote, branch, prefix):
    lines = command("git", "ls-remote", "--heads", remote, "refs/heads/main",
                    f"refs/heads/{branch}", f"refs/heads/{prefix}*")
    return {name.removeprefix("refs/heads/"): sha for sha, name in
            (line.split("\t") for line in lines.splitlines())}


def warn(message):
    print(message)
    if os.environ.get("GITHUB_ACTIONS") == "true":
        print(f"::warning::{message}", file=sys.stderr)


def problem(number, paths):
    # The report can be sent to a GitHub Actions step summary.
    names = ", ".join(re.sub(r"[^a-zA-Z0-9_./ +()-]", "?", path) for path in paths)
    warn(f"{number} needs manual work on {names}")


def recover(tree, fork, start, pending, first):
    """Prove that a branch left by a failed PR creation contains only these picks."""
    commits = command("git", "rev-list", "--reverse", "--parents", f"{fork}..{start}")
    parent = fork
    for line in commits.splitlines():
        commit, *parents = line.split()
        ids = PICK.findall(command("git", "show", "-s", "--format=%B", commit))
        if (parents != [parent] or len(ids) != 1 or ids[0] not in pending
                or (parent == fork and pending[ids[0]] != first)
                or apply_fix(tree, ids[0])
                or command("git", "diff", "--name-only", commit, "HEAD", cwd=tree)):
            raise RuntimeError("Unexpected unpublished queue contents, inspect before retrying")
        print(f"#{pending.pop(ids[0])} already staged")
        parent = commit
    if parent == fork:
        raise RuntimeError("Empty unpublished queue")
    command("git", "switch", "--quiet", "--detach", start, cwd=tree)


def reconcile(repo, remote, sync, project_version):
    series, version = latest(repo)
    branch, prefix = f"release/{series}", f"backport/{series}-queue-"
    requested = sources(repo, series)
    prs = targets(repo, branch)
    queue, known = inventory(prs, prefix)
    print(f"Beta {version} | {branch} | backport-{series}")
    counts = Counter()
    pending = {}
    for oid, number in requested.items():
        if oid in known:
            pr = known[oid]
            if pr["state"] == "CLOSED":
                warn(f"#{number} held in closed queue #{pr['number']}, review or reopen it")
                counts["held"] += 1
                continue
            state = "integrated" if pr["state"] == "MERGED" else "in review"
            print(f"#{number} {state} via #{pr['number']}")
            counts[state] += 1
        else:
            pending[oid] = number
    print(f"{counts['integrated']} integrated, {counts['in review']} in review, "
          f"{counts['held']} held, {len(pending)} to process")
    for pr in prs:
        if pr["state"] == "OPEN" and pr != queue:
            extra = origins(pr) - requested.keys()
            if extra:
                noun = "pick" if len(extra) == 1 else "picks"
                print(f"#{pr['number']} also tracks {len(extra)} {noun} outside this label")
    if queue and (removed := origins(queue) - requested.keys()):
        for oid in sorted(removed):
            warn(f"Unlabelled pick {oid[:12]} still present in #{queue['number']}, queue paused")
        return
    if queue and not queue["isDraft"]:
        print(f"Queue #{queue['number']} frozen for review")
        return
    if not pending and not queue:
        return
    if any(p["state"] == "OPEN" and p["headRefName"].startswith(f"prepare/v{series}.") for p in prs):
        print(f"Queue paused for the open {series}.x preparation PR")
        return

    tips = refs(remote, branch, prefix)
    if branch not in tips:
        raise RuntimeError(f"{branch} missing for {version}, check release.py finish")
    base = tips[branch]
    # A push can succeed while PR creation fails. Only recover a reserved
    # branch with no PR history. Never recycle a closed or squashed batch.
    used = {p["headRefName"] for p in prs}
    orphans = [h for h in tips if re.fullmatch(re.escape(prefix) + r"\d+", h) and h not in used]
    if orphans and (queue or len(orphans) > 1):
        raise RuntimeError("Inspect unexpected queue branches before retrying")
    head = queue["headRefName"] if queue else next(iter(orphans), None)
    if queue and tips.get(head) != queue["headRefOid"]:
        raise RuntimeError("Draft changed during inventory, retry")
    start = tips[head] if head else base
    command("git", "fetch", "--quiet", "--no-tags", "--no-write-fetch-head", remote,
            *sorted({tips["main"], base, start}))
    if project_version(base)[0] != version:
        print(f"Queue paused while {branch} differs from published {version}")
        return
    # A late label can even name a fix shipped in the original .0.
    history = command("git", "rev-list", "--first-parent", "--reverse", tips["main"], "--not", base)
    order = [sha for sha in history.splitlines() if sha in pending]
    for sha in pending.keys() - set(order):
        command("git", "merge-base", "--is-ancestor", sha, base)
        print(f"#{pending.pop(sha)} already on {branch}")
    fork = command("git", "merge-base", base, start) if orphans else start
    with tempfile.TemporaryDirectory(prefix="vela-backports-") as directory:
        tree = Path(directory) / "tree"
        command("git", "worktree", "add", "--quiet", "--detach", str(tree), fork)
        try:
            if orphans:
                recover(tree, fork, start, pending, int(head.removeprefix(prefix)))
                # Publish the verified branch unchanged before adding new work.
                order = []
            elif blocked := update_base(tree, base):
                problem("Draft base", blocked)
                return
            conflicts = 0
            for sha in order:
                number = pending[sha]
                if blocked := apply_fix(tree, sha):
                    conflicts += 1
                    problem(f"#{number}", blocked)
                else:
                    author, message = command("git", "log", "-1", "--format=%an <%ae>%n%B", cwd=tree).split("\n", 1)
                    if f"Signed-off-by: {author}".casefold() not in message.casefold().splitlines():
                        warn(f"#{number} check original author DCO before merging")
                    print(f"#{number} staged from {sha[:12]}")
                    if not head:
                        head = prefix + str(number)
            result = command("git", "rev-parse", "HEAD", cwd=tree)
            print(f"Applied {len(order) - conflicts} fixes, deferred {conflicts} for manual work")
            if not sync or not head or (queue and result == start):
                return
            if head in used and not queue:
                raise RuntimeError("Queue previously closed, review it before retrying")
            if project_version(result)[0] != version:
                raise RuntimeError("Backports must not change the release version")
            # Refuse stale decisions and ready/closed PRs. A concurrent new
            # commit after this check also rejects the ordinary non-force push.
            if (latest(repo) != (series, version) or sources(repo, series) != requested
                    or targets(repo, branch) != prs or refs(remote, branch, prefix) != tips):
                raise RuntimeError("Backport inputs changed before publication, retry")
            publish(repo, remote, branch, series, head, queue, tree, result != start)
        finally:
            command("git", "worktree", "remove", "--force", str(tree))


def publish(repo, remote, branch, series, head, queue, tree, changed):
    if changed:
        command("git", "push", "--quiet", "--no-follow-tags", remote, f"HEAD:refs/heads/{head}", cwd=tree)
    if not queue:
        body = (f"Maintenance fixes for `{branch}`. Each commit records the source squash SHA. "
                "Review the commits and run the applicable tests on this branch.\n\n"
                "While this PR is a draft the [Backports workflow]"
                f"(https://github.com/{repo}/actions/workflows/backports.yml) can append fixes. "
                "Run `python3 scripts/release.py backports` on main for current conflicts "
                "and outstanding fixes. Marking this PR ready freezes the batch.")
        command("gh", "pr", "create", "--draft", "--repo", repo, "--base", branch,
                "--head", head, "--title", f"Backport maintenance fixes to {series}.x", "--body", body)
    print(f"Draft updated on {head}")
