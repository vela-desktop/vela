# Static checks

The formatting and lint checks run as *lanes*, one script each, in a container image that the repository defines. CI and local runs share the same scripts and image. Local checks see the working tree, including unstaged edits to tracked files. **Stage new files with `git add` before running the checks.** Git-based lanes skip untracked files. CI checks the committed changes merged into the target branch.

```sh
git fetch origin main
bash scripts/ci-local.sh                 # every lane, against origin/main
bash scripts/ci-local.sh ruff docs       # some lanes
bash scripts/ci-local.sh --base origin/release/0.2
bash scripts/ci-local.sh --list
```

It needs podman or docker and nothing else: the tools come from the image. The first run builds the image in a few seconds; later runs reuse it until its sources change.

## Lanes

Every executable `scripts/ci/static/<lane>.sh` is a lane. It runs from the repository root and receives the base commit as its only argument.

| Lane | Checks |
|---|---|
| `clang-format` | `.clang-format` on the C and C++ lines changed since the base, with clang-format 18 through [`format-changed.sh`](../scripts/format-changed.sh) |
| `docs` | [`check-docs.py`](../scripts/check-docs.py): local links, anchors and build dependency lists |
| `qml-controls` | [`qml-controls.sh`](../scripts/ci/static/qml-controls.sh): no generic `QtQuick.Controls` import, and `QtQuick.Dialogs` only in Settings. Either can load the desktop's style, which replaces the text renderer ([renderer](renderer.md)). No `ToolTip`, `Popup` or `Menu` besides Settings' `Flyout`: `HoverTip` is the apps' tooltip. It matches these types' names, in comments and strings too, not one drawn with other items or a window such as the taskbar's ([visual coherence](visual-coherence.md#614-what-shows-in-front-and-where-it-fits)) |
| `qml-scroll` | [`check-qml-scroll.py`](../scripts/check-qml-scroll.py): every scrolling view has a `WheelScroll` ([visual coherence](visual-coherence.md#613-one-distance-a-notch)) |
| `qt-private` | [Qt source checks](../scripts/check-qt-private.py) cover private headers, native interfaces, CMake modules, Qt class names and private QML/JavaScript imports. See [Qt import checks](qt-private-api.md) for the linked binaries. |
| `ruff` | The image's pinned Ruff with the rules in [`ruff.toml`](../ruff.toml) |
| `shell-updates` | [Known bypasses](../scripts/ci/static/shell-updates.sh) of the shared preview, window notification and selection APIs. The [runtime tests](performance.md#shell-updates) cover operation counts. |
| `shellcheck` | The syntax of every tracked shell script, then ShellCheck at warning level |
| `suppressions` | [Analyzer exceptions](#analyzer-exceptions), instrumentation guards and Memcheck rules against their reviewed scope |
| `whitespace` | `git diff --check` on the lines changed since the base |

To add a check, add an executable script to `scripts/ci/static` and, if it needs a tool, the tool to the image. Do not add a static check as a step of a workflow: it would run in CI only.

The `qt-private` lane also checks dependencies that leave no ELF import.
Use `qobject_cast` for public Qt classes. The lane rejects `inherits("Q…")`
checks against Qt class names and looks for the removed private names even
in constants and `className()` comparisons. It checks Qt module names for
`.impl`, `.quickimpl`, `.Private` and `.private` in QML, JavaScript and CMake. Only the
[RHI glyph test](../common/tests/text_rendering.cmake) may request and link
`GuiPrivate` and include `rhi/qrhi.h`. These are source patterns, so they
can also match strings and comments and miss names assembled at runtime.

## Analyzer exceptions

On main (0.3.0), run `python3 scripts/check-suppressions.py --list` to generate
the inventory with current locations, exact matches and review evidence.
The [scanner](../scripts/check-suppressions.py) reads tracked sources, CMake
files, scripts, workflow options and Valgrind stacks. It checks scripts
with a shebang regardless of the filename extension and decodes static
Python string and byte literals before checking flags. It separates lint
exceptions such as `NOSONAR` from coverage gaps and memory diagnostics.
Ordinary warning flags and `Q_UNUSED` do not suppress analyzer findings.

Prefer a correction to the code or fixture. If a suppression is necessary,
explain it at the site, limit it to the smallest applicable scope and add
the key printed by the lane to the [register](../scripts/suppressions.json).
Include the classification, scope, reason, tracking issue, review date and
a tracked test or other reproducible evidence. Group sites only when the
same explanation and evidence apply. Obtain reviewer approval for the scope
and evidence before merging. The check verifies the metadata. The reviewer
must establish that the explanation still holds.

Each key includes the path, check and a digest of the matched text. A
file-wide Cppcheck or Clazy directive or a ShellCheck directive before the
first command covers the entire file. For local ShellCheck directives,
Bash parses the complete command, including functions, groups and
subshells, without executing it. If the end is unclear,
the key covers the rest of the file. Other keys track the target line or
block independently of its line number. A duplicate, a changed match or
an obsolete entry fails the lane. The scanner otherwise uses lexical
checks. Extend its [tests](../scripts/tests/test_check_suppressions.py)
when introducing another directive syntax or a tool that constructs flags
dynamically. See [CI lanes](ci-lanes.md#stage-3-memcheck-per-lane) for
runtime evidence and the separate Memcheck test allowlist.

## How a run works

- **Base.** A lane checks the working tree against the merge base of `HEAD` and `--base` (default `origin/main`). In CI, `HEAD` is the pull request merged into its base and the base is `HEAD^1`. For a push to an existing branch, the reference is the branch tip before the entire push. For a new branch or a manual run it is the first parent of the latest commit.
- **Isolation.** The checkout's files are mounted read-only and the container has no network, so a lane reports problems and never changes a file. Both engines mount Git metadata read-only, including the common directory of linked worktrees. The formatting lane copies the index into a temporary Git directory and reads existing objects through Git alternates. This keeps new objects and temporary indexes inside the container without copying the repository history. Podman uses `--userns=keep-id` and rootful Docker uses the caller's UID and GID. Rootless Docker uses container UID 0, which maps to the unprivileged daemon owner on the host. The runner drops all capabilities and prevents privilege escalation in that case.
- **SELinux.** If the host policy denies access to a private checkout, run `VELA_CI_DISABLE_LABEL=1 bash scripts/ci-local.sh` only for trusted code. This disables SELinux label separation for those lane containers without changing host file labels. Read-only mounts and network isolation still apply.
- **Output.** Locally a failed lane prints its first 40 lines (`--lines N`) and the path of its full log, which is kept in the worktree's git directory (`vela-ci/<lane>.log`). In GitHub Actions every lane prints its whole log in a group, and the job summary lists each lane's result. The exit status is non-zero when any lane fails.
- **Engine.** podman when installed, otherwise docker; `VELA_CI_ENGINE` chooses. CI uses docker.

## The image

[`.github/images/static`](../.github/images/static/Dockerfile) is `python:3.13-slim-trixie`, pinned by digest, with git from Debian and Python wheels from PyPI at the versions and hashes of `requirements.txt`:

- `clang-format==18.1.3`, the clang-format-18 of Ubuntu 24.04 that CI used before;
- `ruff==0.17.5`, the minimum version accepted by `ruff.toml`.
- `shellcheck-py==0.11.0.1`, ShellCheck 0.11.0. On Linux arm64 the Dockerfile downloads the upstream release instead and verifies its SHA-256 before extraction. Update both pins together.

On main (0.3.0), `ruff.toml` also accepts later 0.17 patch releases so that
review tools such as CodeRabbit can load the same rules when they update
Ruff. The previous exact requirement stopped Ruff 0.17.6 before it checked
any files. Both local and hosted static lanes still use the same pinned image.

The image tag is a hash of the files in that directory, committed or not, so editing them builds a new image on the next run. Each CI run builds the image itself; nothing is published. To change a tool, edit `requirements.in` and regenerate `requirements.txt` with the command in its header.

## Why

A first push from an agent often failed checks that are cheap to run and fully deterministic. Between 2026-11 and 2026-12-13, 13 of the last 40 failed Static Analysis runs on pull requests failed on clang-format alone. The tools were the cause: a contributor's clang-format was not the one in CI (Arch ships version 23, CI uses 18, and they lay out the same code differently), Ruff and ShellCheck were not installed, and the checks were spread over four workflows with different commands. Pinning the tools in an image and running the lanes through one script removes the difference.

The alternatives considered:

- [`act`](https://github.com/nektos/act) runs the workflows themselves. Its runner images only approximate GitHub's, and it repeats every setup step, so it is slower and less faithful for checks this small.
- `uvx` with pinned versions gives the same tools without a container, but nothing keeps a local run read-only, and every check would need its own command.

## Verification

On 2026-12-13, against `main` at `7a3d222f`:

- All five lanes pass on `main` in about 9 seconds, including the image build.
- On the head commits of two pull requests whose clang-format job had failed (`aa63972f` and `5ad1e97e`), the `clang-format` lane prints the same patch as the CI log, line for line. The host's clang-format 23 prints a different one.
- An unused import, an unassigned shell variable, trailing blanks and a broken link each fail their lane with the expected message.
- `git diff --check` reports nothing on any of the last 80 commits on `main`, so the `whitespace` lane, which is new, would not have failed them.
- zizmor 1.30.1 reports no new finding on the workflows.

The docker path is exercised by CI only; it was not run locally. The Linux arm64 image build, rootless Docker and `VELA_CI_DISABLE_LABEL=1` on SELinux-enforcing hosts are not exercised by GitHub-hosted CI (`ubuntu-latest` is x86_64 with rootful Docker and no SELinux) and were not run locally.
