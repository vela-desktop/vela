# Vela release channels

Vela publishes two channels. They update **Vela only**, not the host operating
system or packages unrelated to Vela.

| Channel | Native package | Target | Binaries |
| --- | --- | --- | --- |
| Beta | `vela` | Latest numbered `v0.x.y` release | Signed official release assets |
| Experimental | `vela-git` | Development `main` or a selected commit | Source build, or a signed CI artifact (Arch, Fedora) |

There are no release candidates. The `0.x.y` series is Beta; `1.0.0` is
the future stable milestone.

Numbered Beta versions are normal GitHub Releases, with "Beta" in the title.
The updater identifies them by their `v0.x.y` tags, regardless of GitHub's
prerelease flag; it also accepts older releases still marked as prereleases.
Drafts and tags outside that format are ignored.

## Maintainer release process

For a patch, run `python3 scripts/release.py backports` from `main` first.
Review the [maintenance queue](release-automation.md#maintenance-backports)
and merge the backports chosen for this patch before preparing the version.

1. Prepare: `scripts/release.py prepare 0.x.y` opens the pull request
   that sets `VELA_VERSION=0.x.y` in `packaging/versions.conf` (and its
   `project(VERSION)` copy) on the release branch (`main` for a
   `.0`, whose version is already set) and moves the CHANGELOG's
   "Unreleased" entries under `0.x.y`. Review and merge it.
2. Rehearse: `scripts/release.py rehearse 0.x.y` pushes
   `rehearsal/v0.x.y` on the branch tip, which runs the whole pipeline and
   publishes a draft release (see [Rollout validation](#rollout-validation)),
   and starts both full GPU suites on that commit.
   `v0.*` tags in this repository can be neither moved nor deleted, so a tag
   whose pipeline fails burns that version number.
3. Check and tag: `scripts/release.py status 0.x.y` lists what the commit
   still lacks: the pipeline, the draft and both full GPU suites, all
   green on that exact commit. When it is all green,
   `scripts/release.py tag 0.x.y` asks you to type `v0.x.y`, signs the tag
   with your own key (never a key in CI), pushes it and removes the
   rehearsal.
4. GitHub Actions builds Arch/CachyOS, Fedora 44/45 and Ubuntu 26.10 packages
   for the **tagged** commit, verifies package installs and their runtime
   requirements, then publishes a normal GitHub Release titled `Vela 0.x.y Beta`.
5. The published release includes the package files and one SHA-256 manifest
   per distribution. Each binary must be accompanied by GitHub-hosted
   cryptographic provenance that binds the build to the tag and commit.
6. If a build, smoke test or verification fails, there is no new Beta release.
7. The notes are the version's CHANGELOG section as plain text
   (`scripts/release-notes.py`); the draft of the rehearsal already shows
   them. Settings shows them as plain text ([Updates](updates.md)), so they
   must read well without Markdown rendering. To fix them after
   publication, `gh release edit v0.x.y --notes-file …` changes the text and
   leaves the assets untouched.
8. Finish: once the release is published, `scripts/release.py finish 0.x.y`
   opens the pull requests that point manual builds at it, and after a `.0`
   creates `release/0.<minor>` and moves `main` to the next minor version
   ([release automation §7](release-automation.md#7-after-publication)).

Pushes to `main` build and test Experimental in CI but do not create
GitHub Releases. Temporary CI artifacts are **not** a public update channel.
The historical per-commit `alpha-<sha>` releases have been retired.

A Beta tag must match the project version exactly and follow the
`v0.<minor>.<patch>` format. Do not retag an already published version:
create a new patch release to correct a bad Beta.

### Updating older Beta installations

The updater shipped through 0.1.2 only discovers GitHub prereleases. After
those releases are reclassified as normal releases, that installed updater
cannot discover them. For the first update, run the corrected helper from an
up-to-date source checkout:

```sh
sh packaging/vela-update --channel beta
```

This still installs an official package with checksum and provenance
verification. Once a package containing the corrected updater is installed,
Settings and `vela-update` discover normal numbered releases directly.

## Release branches

`main` is the next minor version in development (the project version on
`main` is that version, e.g. `0.2.0`), and Experimental follows it. Each
published minor version has a maintenance branch, `release/0.<minor>`,
created from its `v0.<minor>.0` tag. The current maintenance branch
receives fixes only. Both `main` and the current maintenance branch are
protected the same way: changes go through pull requests and the same
required checks, and CI runs on pushes to either.

- **Fixes go to `main` first.** During review, check the published Beta.
  Label the source PR `backport-0.<minor>` only for important fixes affecting
  that series. Examples include data loss, crashes, security fixes after
  coordinated disclosure, serious regressions and broken installation or
  updates. Keep features, refactoring and routine improvements for the next
  minor. A fix specific to the maintenance branch goes straight to it.
- **The label requests a backport.** The [Backports workflow](release-automation.md#maintenance-backports)
  collects the merged fixes in a draft against `release/0.<minor>`. This
  replaces manually opening a PR for every cherry-pick. Review and test
  the resulting batch on that branch. A complex adaptation can still use
  a dedicated PR with `git cherry-pick -x -s <squash-sha>`.
- **A patch release** (`v0.<minor>.<patch>`) is tagged on the release
  branch, after a pull request there sets `VELA_VERSION` to that
  version. The rehearsal and the GPU suites run on that commit.
- **A minor release** (`v0.<minor>.0`) is tagged on `main`; its
  `release/0.<minor>` branch is then created from the tag, and `main`
  moves to the next minor version (`release.py finish` does both). The
  fallback version in `packaging/arch/PKGBUILD.beta`, used by manual
  builds, stays on the latest published tag.

Only the latest published Beta series is supported. Publishing a new minor
Beta ends support for the previous series, including patch releases,
security updates and backports. For example, publishing `v0.2.0` ends
support for 0.1.x and moves maintenance to 0.2.x. The Beta updater offers
the highest published `v0.x.y` tag. The updater shipped through 0.1.2 only
sees prereleases, so 0.1.x installations reach `v0.2.0` through the
[one-time manual step](#updating-older-beta-installations); Settings on
0.1.x never offers it.

## Updater behavior

Install **Cosign** before installing Beta: it verifies GitHub-hosted Sigstore
attestations for the exact package, release tag and commit. Arch and Ubuntu
Beta packages declare Cosign as a runtime dependency; on Fedora, install a
trusted Cosign executable separately before starting the updater. `curl`, Git
and Python 3 are also required and are native package dependencies.

Use `vela-update --channel beta --check --json` for versioned machine-readable
Beta status and `vela-update --channel beta` to install the signed native
package. A newer installed Beta is never silently downgraded: explicitly select
an older release with `--tag=v0.x.y` when a downgrade is intended.
Use `vela-update --channel experimental` for an exact development
revision. On Arch and Fedora, a signed CI artifact for that commit can be
used through an authenticated GitHub CLI; otherwise Vela builds locally. The installed package determines the default channel; an
explicit `--channel` chooses a transition.

Cross-channel transitions replace the native package rather than installing
both simultaneously. Both packages conflict with one another, and user data
must remain outside the package payload. The installation needs native package
manager privileges and might replace a newer development commit with an older
Beta snapshot. Confirm channel changes in the Settings UI before invoking the
package manager.

The Beta updater deliberately **fails closed** if a release manifest is
missing, corrupt or lacks signed provenance. It never silently compiles a
source snapshot as an alternative to a missing official Beta binary. The
check JSON is schema-versioned (schema 2, both channels); the desktop reads
it and the state files `vela-update` writes, never its log lines.

## Settings integration

Settings > System > Updates ([Updates](updates.md)) shows both channels
through `vela-update-daemon`, which runs the checks and starts `vela-update`
in a terminal. Its channel selector asks before a transition: what the other
channel is, that the package is replaced, that the version may go back, and
that the update runs in a terminal.

## Rollout validation

Before every Beta, rehearse the tag pipeline on the exact release commit:

```sh
scripts/release.py rehearse 0.x.y   # --commit <sha> for another commit on the branch
```

The candidate is the tip of `release/0.<minor>`, or of `main` for a `.0`
release. The script refuses unless its `VELA_VERSION` is `0.x.y`
and `v0.x.y` does not exist yet, then pushes `rehearsal/v0.x.y`. That tag
runs every Beta job of `build.yml`, and `publish-beta` creates a **draft**
release with the same packages and manifests. The updater ignores drafts
and tag names other than `v0.x.y`, and drafts are not immutable, so running
the same command again replaces the rehearsal. `scripts/release.py clean
0.x.y` deletes the draft and the tag; it never deletes a published release.
The details are in [release automation](release-automation.md#4-the-rehearsal-tag).
Then check:

- a rerun of `publish-beta` keeps the draft's assets unchanged;
- each package matches its manifest and its attestation names this
  repository, the rehearsal tag, the commit and the expected workflow;
- `beta-upgrade` upgraded the previous published Beta to the candidate
  packages in each clean container with an older package available.
  For 0.1.1 → 0.1.2, it runs in Arch, Fedora 44 and Ubuntu 26.10 and
  skips Fedora 45 because 0.1.1 has no package for it
  ([release automation §5](release-automation.md#5-upgrade-tests)).

The updater cannot read a draft, so its own path is tried after publication.
`beta-update-check` uses the previous Beta's installed updater in each
container with an older package available. For a previous Beta earlier
than 0.2.0, it uses `packaging/vela-update` from the release tree.
For 0.1.1 → 0.1.2, the check runs in Arch, Fedora 44 and Ubuntu 26.10
and skips Fedora 45 because 0.1.1 has no package for it.
The check skips superseded Betas. It pins both updater commands to the
tested tag and requires the installed updater to report `up-to-date`.
Run the check manually only for the newest published Beta with
`gh workflow run beta-update-check.yml -f version=0.x.y`. The updater's
verifier, channel replacement and the way back to Experimental are
covered offline by `packaging/tests` and the Fedora fixture jobs. The
public fork once used for rehearsals is no longer needed.

For `v0.1.0` (31 October 2026) the rehearsal found two pipeline bugs that
only tag builds reach (`cosign` missing from the Arch package job, and the
channel-replacement smoke test mistaking `vela-git` for `vela` through
`provides`), fixed in [#177](https://github.com/vela-desktop/vela/pull/177)
before the real tag. Interrupted installations and missing releases were
covered by the Updates container tests ([Updates §11](updates.md#11-stages)).
