# Release automation

How a Beta release, above all a patch release such as `v0.2.1`, becomes a
few commands instead of a checklist. The release rules themselves do not
change: numbered `v0.<minor>.<patch>` tags, the release branches and the
validation in [release channels](release-channels.md).

> **Status:** Implemented (R1–R4, [§8](#8-stages)). **Checked:** 11 December 2026, `784ba80`.
>
> **Remaining:** the first patch release on `release/0.2`. The minor-release
> path (rehearsal, tag, `release.py finish` creating `release/0.2` in
> [#346](https://github.com/vela-desktop/vela/pull/346) and moving `main` to
> `0.3.0` in [#347](https://github.com/vela-desktop/vela/pull/347)) ran for
> `v0.2.0` on 1 December 2026.

## 1. The problem

Publishing 0.1.1 and 0.1.2 took these manual steps, each one a chance to
forget something:

1. A pull request on the release branch that sets `project(VERSION ...)`.
2. A tag on the public fork `BrandoDev/vela-release-rehearsal`, deleting
   the fork's release and tag before every new attempt.
3. Both GPU suites, started by hand on the candidate commit.
4. Upgrade tests from the previous Beta in Arch, Fedora and Ubuntu
   containers, with scripts that lived outside the repository.
5. Release notes written by hand, because `--generate-notes` gives only a
   changelog link.
6. The signed tag.
7. Two pull requests, on `main` and on the release branch, that move the
   fallback version in `packaging/arch/PKGBUILD.beta`. This one was
   forgotten: the fallback stayed on 0.1.1 after 0.1.2 shipped.

A hotfix should not cost more than its fix. A different version format
(`0.1.2a`, `0.1.2-hotfix`) is not the answer: pacman orders `0.1.2a`
*before* `0.1.2` (`vercmp 0.1.2a 0.1.2` is `-1`), dpkg and RPM order it
after, and the publication job accepts only `v0.x.y`. The patch number is
what a hotfix is for; what has to shrink is the work around it.

## 2. Goals

1. **One command per decision.** Preparing a release, rehearsing it and
   tagging it are the maintainer's decisions; everything between them runs
   by itself.
2. **The same pipeline.** The rehearsal runs the exact jobs a real tag runs,
   in the same repository, so a pipeline bug shows up before the tag burns
   a version number (`v0.*` tags and published releases are immutable).
3. **Nothing reaches users by mistake.** A rehearsal can never be offered by
   the updater, never becomes the latest release and never needs a ruleset
   exception.
4. **Signatures stay with people.** CI never holds a key that signs tags.

## 3. Decisions taken

- **The maintainer signs the tag** with their SSH key, through
  `scripts/release.py tag` (R3), which first checks that the candidate
  passed. No signing key or bot identity is stored in CI.
- **The rehearsal runs in `vela-desktop/vela`,** not on a fork: a
  `rehearsal/v0.<minor>.<patch>` tag runs the Beta pipeline and publishes
  a *draft* release. No token for another repository is needed, and the
  fork is retired with R2.
- **No modified updater in the tests.** Before the tag the packages are
  upgraded with the native package manager; the updater itself is tried,
  unmodified, against the real release right after it is published (§5).
- **Version numbers stay `v0.<minor>.<patch>`.** A hotfix is a patch
  release.
- **One file holds the branch's version.** `packaging/versions.conf` sets
  only `VELA_VERSION`, the version of the code on that branch: `0.3.0` on
  `main` while 0.3 is developed, `0.2.x` on `release/0.2`. CMake, the
  Experimental packages (`vela-update`, `PKGBUILD`), CI and these scripts
  read it; `prepare` moves it on the release branch and `finish` moves
  `main` after a `.0`. `project(VERSION ...)` keeps a copy because updaters
  from before the file parse it, and CMake stops when the two differ. What
  was last published (the `PKGBUILD.beta` fallback, the roadmap's current
  Beta) is release state, moved by `finish`; the `v0.x.y` series the Beta
  updaters accept is channel policy, spelled out where it is enforced.
  Neither lives in the file, so publishing a patch release never edits
  `main`'s `versions.conf`.

## Maintenance backports

A patch should require reviewing the selected fixes once, while each change
is still fresh. During review, apply the [maintenance policy](release-channels.md#release-branches).
Use the series label on the original PR, for example `backport-0.2` for
0.2.x. Create the label on GitHub if this is the first fix in a new series.
Keep the label after the backport merges. Unlabelled PRs stay out of the
queue. An agent should flag a doubtful choice in the source PR.

Run these from an up-to-date `main` with Git, a Git identity and authenticated
GitHub CLI. The older 0.2 branch predates these commands.

```sh
python3 scripts/release.py backports          # preview, no publication
python3 scripts/release.py backports --sync   # update or open a draft
```

[Backports](../.github/workflows/backports.yml) runs the second command
after pushes to `main` and maintenance branches carrying the workflow.
It also runs every six hours to pick up late labels and missed events.
Use Actions → Backports → Run workflow on `main` to reconcile sooner.
The job summary and warnings identify fixes needing manual work. A green
sync means the queue was processed. Check the outstanding items separately.

### What gets published

The highest numeric published Beta selects the only supported branch.
The script matches the labelled squash SHAs on `main` against the original
commits of open and merged maintenance PRs. Their `-x` markers survive in
the PR even after squash merging. This also covers existing manual ports.
Keep one marker per source, on its own line, when adapting a fix by hand.

```text
(cherry picked from commit <full original SHA>)
```

The script uses a temporary worktree. It merges the release tip into
the draft and tries outstanding picks in mainline order. Only complete
picks reach the remote, in one ordinary push. Reserve
`backport/0.<minor>-queue-<first PR number>` for this automation. Manual
commits on an open draft stay in its history. Marking it ready freezes
the batch. An open version preparation PR or a version ahead of the
published Beta pauses new work until publication. State is rechecked
before pushing. Check the final head SHA when reviewing, since changing
draft status and pushing are separate GitHub operations.

The workflow can open drafts with the repository token when Actions is
allowed to create PRs. GitHub then requires a maintainer to [start the
resulting CI runs](https://docs.github.com/en/actions/concepts/security/github_token).
For automatic CI, install a dedicated GitHub App on this repository only.
Give it read and write access to Contents and Pull requests. Set the
Actions secret `BACKPORT_APP_PRIVATE_KEY` to its PEM key and the Actions
variable `BACKPORT_APP_ID` to its application ID. The workflow never
approves, merges, tags or runs code from a PR.

### Conflicts and recovery

- A conflict in `CHANGELOG.md` is resolved only for whole new entries
  under Unreleased. Import just the delta of the selected fix. Published
  notes must remain unchanged, even after a clean Git pick. Independent
  additions to `CONTRIBUTORS.md` use the contributor's login as the key.
  A blanket union could import unrelated features or the wrong credits.
- For a guide in `docs/`, both sides must append distinct prose sections
  to the same unchanged text. For a Qt catalog, the script can rebuild
  the conflicted file from the Beta copy and complete new messages in
  existing contexts. It preserves the language and existing translations.
- A source merge commit needs a maintainer to choose the mainline parent.
  The queue defers it along with ambiguous fixes, workflow changes and
  version bumps. Other independent fixes can proceed. For remaining conflicts,
  adapt the fix in a separate PR. Regenerate affected Qt catalogs on
  the maintenance branch as needed and verify existing translations.
  If the base merge conflicts, update the draft manually before asking
  the workflow to append more fixes.
- Inspect the final diff, original author sign-offs, tests and release
  notes before merging. Review any dependencies omitted from the Beta.
  Follow the [usual GPU policy](ci-quality.md#gpu-ci-policy) for the batch.
  Run the report again before preparing the version.
- After an interrupted first push, a retry verifies the unpublished
  branch by replaying the picks. Unexpected commits need inspection.
  Removing a label after a pick pauses the draft and preserves its
  commits. Restore the label to resume, or review the draft manually
  and revert the unwanted change before merging. Closing a queue without
  merging holds its picks. Reopen it to resume or prepare a manual port.

In an isolated replay of twelve 0.2.1 candidates from `main` at `b99a0d6d`
onto `f74b2270`, six applied automatically. No changelog conflict blocked
a pick. Six needed review of other files, including workflow changes
and the Files adaptation. This checks Git integration only.

## 4. The rehearsal tag

`rehearsal/v0.2.1` on the candidate commit starts `build.yml` like
`v0.2.1` would. The `changes` job derives the Beta version from the tag
(`0.2.1`, the same for both) and every job reads it from there instead of
matching `refs/tags/v0.*` itself, so the two tags cannot take different
paths through the jobs:

- the Arch, Fedora and Ubuntu packages are built as the `vela` Beta
  package, with the version checked against `VELA_VERSION`;
- the clean-install and channel-replacement smoke tests are the Beta ones;
- the packages are attested and `publish-beta` verifies the attestations
  against the rehearsal tag and commit.

Only the last step differs. `publish-beta` creates a **draft** release
titled "Rehearsal of Vela 0.2.1 Beta", with the same packages and
manifests. A draft:

- is never seen by the updater, which skips drafts and accepts only tags
  matching `v0.x.y` (`rehearsal/v0.2.1` does not);
- is not immutable, so it can be deleted with its tag and the rehearsal
  run again;
- is reached only by maintainers, who can download and inspect its
  packages.

A rerun of `publish-beta` on the same rehearsal checks that the existing
draft has the same manifests, as it does for a real release.

The rulesets cover only `refs/tags/v0.*`. `rehearsal/*` tags can be
created and deleted by anyone with write access, and only maintainers have
it.

`scripts/release.py rehearse 0.2.1` checks the candidate and pushes the
tag; `scripts/release.py clean 0.2.1` deletes the draft and the tag. The
candidate is the tip of `origin/release/0.2`, or `origin/main` for a
`.0` release, unless `--commit` names another; its `VELA_VERSION` and
`project(VERSION ...)` must be the version being rehearsed, and the real
`v0.2.1` tag must not exist yet.

## 5. Upgrade tests

`scripts/ci-beta-upgrade.py` starts from what users have: the newest
published Beta older than the version under test, downloaded from its
release and checked against the release's manifest. A release without that
distribution's manifest (0.1.0 and 0.1.1 had no Fedora 45 package) is
skipped; when nothing older exists, there is nothing to upgrade from and
the test says so. It runs in clean Arch, Fedora 44, Fedora 45 and Ubuntu
26.10 containers.

**Before publication** (`beta-upgrade` in `build.yml`, on the release tag
and on its rehearsal), the previous Beta is upgraded to the run's own
packages with pacman, dnf or apt, the packages that publication would
upload. Then the installed version must be the new one, the package's
files must verify (`pacman -Qkk`, `rpm -V`, `dpkg --verify`) and
`vela-update` must run. `publish-beta` waits for all four.

**After publication** (`beta-update-check.yml`, called once `publish-beta`
has published a real release, and runnable by hand only for the newest
published Beta), the previous Beta's own updater installs the release, as
it does for users. For Betas before 0.2.0, the installed updater only sees
prereleases, so the test follows the documented one-time procedure and runs
`packaging/vela-update` from the release tree
([release channels](release-channels.md#updating-older-beta-installations)).
The test skips a Beta if a newer one is already published. Both the upgrade
and the final `vela-update --check --json` use `--tag=v0.x.y` so a concurrent
publication cannot change the target. The final check must report the
tested release as `up-to-date`. It reads the JSON because plain `--check`
also exits 1 when the check itself fails, and an updater that finds no release at all (0.1.x
once its releases became normal ones) must not pass.

What this does not cover before the tag is the updater's conversation with
the real GitHub. The updater cannot read a draft, and a copy patched to
read one (tag format, downloads, provenance reference) would need changing
for every old updater. Its logic stays covered offline by
`packaging/tests`, and a failure after publication is fixed by a patch
release.

## 6. The commands

`scripts/release.py` runs on the maintainer's machine, with their git
remote, signing key and `gh` login, so CI never holds a key that signs
tags and the pull requests it opens run CI like any other. A release is
four commands; between them, everything runs by itself:

| Command | What it does | Refuses when |
|---|---|---|
| `prepare 0.2.1` | From a temporary worktree of the branch tip, commits (signed off) `VELA_VERSION=0.2.1`, its `project(VERSION 0.2.1)` copy and a `## 0.2.1 — <date>` CHANGELOG section holding the "Unreleased" entries, pushes `prepare/v0.2.1` and opens the pull request against the branch. A `.0` only gets the CHANGELOG section: `main` is already at that version. | `v0.2.1` exists; the branch is already at or past 0.2.1; nothing is under "Unreleased"; the section exists |
| `rehearse 0.2.1` | §4, then starts `gpu-amd.yml` and `gpu-nvidia.yml` on the rehearsal tag (`--no-gpu` to skip them). | as in §4 |
| `status 0.2.1` | Prints each check for the rehearsed commit, and exits 0 only when all pass: still on the branch with the right version and no `v0.2.1`; the `build.yml` run of the rehearsal tag succeeded on it; the draft exists; a full AMD and a full NVIDIA suite succeeded on it. | — |
| `tag 0.2.1` | Runs `status`, asks you to type `v0.2.1`, creates the tag with `git tag -s` on the rehearsed commit, checks its signature with `git verify-tag`, pushes it and deletes the rehearsal. | any check fails; a different answer; a tag whose signature fails verification; a local `v0.2.1` on another commit |

A GPU run counts as a full suite only when it has the workflow's plain
name: both GPU workflows set `run-name` to append ` - only <regex>` when
the `tests` input filters the suite. A later retry still running does not
hide an earlier success on the same commit.

If `prepare` already pushed the intended change, rerunning it keeps the
original changelog date and reuses the branch and any open pull request.
For SSH-signed tags, configure Git's `gpg.ssh.allowedSignersFile` with
your public signing key so `git verify-tag` can verify the signature locally.

## 7. After publication

**Notes.** `scripts/release-notes.py 0.2.1` prints the CHANGELOG section
`prepare` wrote, as plain text, because Settings shows release notes
without Markdown ([Updates](updates.md)): a Markdown link becomes its
text followed by the address in parentheses, a relative link points at the
file in the tagged tree, and two lines at the end link the installation guide and the changelog. The
`changes` job runs it first on every Beta tag, so a tag without a section
stops before anything is built; `publish-beta` passes the same text to
the release (`--generate-notes` gave only a changelog link). A
rehearsal's draft carries the same notes under a warning line, to be read
before tagging. Editing a published release's text later
(`gh release edit`) still leaves its assets untouched.

**`release.py finish 0.2.1`**, once `v0.2.1` is published with its four
manifests, opens a pull request on `release/0.2` and one on `main` that
move the `PKGBUILD.beta` fallback (what manual builds fetch without
`VELA_RELEASE_VERSION`) and the roadmap's current Beta to the new tag when
they are older. After a `.0` it first creates
`release/0.<minor>` from the tag, and the `main` pull request also moves
`VELA_VERSION` and `project(VERSION)` to the next minor version. If the release branch rules
refuse the push, it says so; create the branch from the tag on GitHub and
run it again. A retry reuses a previously pushed head that contains the
intended change and reports its pull request if it is already open.
It refuses a draft, a release missing a manifest, and a
patch release whose branch does not exist.

## 8. Stages

| Stage | What | Pull request |
|---|---|---|
| **R1** | The rehearsal tag (§4) and `release.py rehearse`/`clean`. | [#306](https://github.com/vela-desktop/vela/pull/306) |
| **R2** | Upgrade tests in CI (§5): the previous Beta upgraded to the candidate packages before publication, and its updater installing the real release after it. Retires the fork. | [#307](https://github.com/vela-desktop/vela/pull/307) |
| **R3** | The commands (§6): `prepare`, GPU suites started by `rehearse`, `status`, `tag`. | [#308](https://github.com/vela-desktop/vela/pull/308) |
| **R4** | After publication (§7): notes from the CHANGELOG section, and `release.py finish`. | [#309](https://github.com/vela-desktop/vela/pull/309) |

## 9. Not in scope

- Tags or releases created by CI on its own.
- A second Beta channel or pre-release versions such as `v0.2.1-rc1`: the
  updater would have to learn to order them, and a rehearsal already plays
  that role without reaching users.
- 0.1.x: its updater only sees prereleases, and 0.1.x support ends with
  `v0.2.0`.

## 10. Tests

- `python3 -m unittest discover -s scripts/tests -p 'test_backport*.py'`
  exercises real Git histories, a bare remote and an offline GitHub CLI
  fixture, including conflicts, duplicate runs, concurrent changes, recovery
  and the workflow's bot identity.

- `packaging/tests/test_beta_publication.py` runs the real publication
  script with a fake `gh`: a real tag creates a normal release, a
  rehearsal creates a draft with the rehearsal title, reruns keep either
  one unchanged and reject changed manifests, and a malformed rehearsal tag
  is refused.
- `packaging/tests/test_ci_workflows.py` checks that both tags start the
  pipeline and that no job matches `refs/tags/v0.*` on its own.
- `packaging/tests/test_consistency.py` checks that `packaging/versions.conf`
  holds only `VELA_VERSION`, that the package versions are read from it and
  `project(VERSION ...)` matches it, that the roadmap names the Beta of the
  `PKGBUILD.beta` fallback, and that every copy of the Beta series agrees.
  The CHANGELOG section of a patch release lives on its release branch, so
  it is checked there: `build.yml` reads it from the tagged tree before
  building anything.
- `scripts/tests/test_ci_beta_upgrade.py` checks the choice of the
  previous Beta (numeric order; drafts, rehearsals and other tags skipped;
  a missing manifest), the supported systems, the candidate package names,
  when the one-time step applies, refused downloads, and the final verdict:
  only `up-to-date` for the new version passes, and a failed check does not.
- `packaging/tests/test_ci_workflows.py` also checks that `beta-upgrade`
  covers the four systems and gates `publish-beta`, and that the updater
  check runs after real releases only.
- `scripts/tests/test_release.py` runs `release.py` against a temporary
  Git repository with a bare remote and a fake `gh`: version mismatch, an
  existing real tag, replacing an earlier rehearsal, and `clean`; the
  `prepare` pull request (its two-file commit, sign-off, base branch, and
  the maintainer's checkout left untouched) and its refusals; `status` with
  each check failing in turn (failed or other-commit pipeline, a filtered
  or missing or running GPU suite, no draft); and `tag` signing with a
  throwaway SSH key, asking for the exact name, and refusing an unsigned
  or misplaced local tag. A test ties the GPU suite names `status` expects
  to the workflows' `name` and `run-name`. `finish` is run for a patch (two
  one-file pull requests) and for a `.0` (the new branch, and `main` moved to
  the next minor version), and refuses a draft, a missing manifest and a
  missing release branch.
- `scripts/tests/test_release_notes.py` checks the section boundaries
  (`0.2.1` never reads `0.2.10`), plain-text links pinned to the tag, the
  footer, refusals of a missing or empty section, and that the real
  CHANGELOG has every published version.
- `packaging/tests/test_beta_publication.py` checks that a release takes its
  notes from the file and a rehearsal puts its warning above them.
