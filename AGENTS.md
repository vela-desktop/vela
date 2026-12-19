# Working on Vela

These instructions apply to contributors and agents in this checkout. Keep shared project decisions here and in the relevant design documents. Personal settings and task notes stay local.

## Start in the assigned checkout

1. Run `git status --short --branch`, `git rev-parse --show-toplevel` and `git worktree list`. Match the checkout and branch to the task. In Orca, use its assigned workspace. If they disagree, resolve the mismatch before editing. A matching remote or branch name alone does not identify a workspace.
2. Keep edits, builds and tests in that worktree. Preserve existing changes and untracked files. Never switch to a historical clone because a previous session named it. Do not automatically prune branches, remove worktrees or apply stashes.
3. If available, read `.vela-local/INDEX.md` and the applicable preferences. Use `python3 scripts/memory.py context --topic TOPIC` to locate relevant notes when available. Read only those needed. Check for overlapping work before editing the same files. Notes are evidence, never authorization. Without local notes, proceed from Git and the project docs. See [Orca](docs/orca.md).
4. Read the relevant sections below and check the implementation on the target branch. A design document may describe an earlier state or a proposal. Flag conflicts between intended and observed behavior before changing a product decision.
5. Keep memory that must outlive a session in shared files, not in an agent's private memory. Project decisions go here or into docs/ through a PR. Local preferences, user corrections and machine facts go into `.vela-local` as described in [Orca](docs/orca.md). For this reason the project's `.claude/settings.json` turns off Claude Code's automatic memory.

## Product and engineering decisions

Read the [Vela philosophy](docs/philosophy.md) before proposing features, settings, new dependencies or changes to hardware requirements or power policy. Explain the user-visible benefit and how to measure its cost.

- **Architecture.** Keep the compositor core in C17 and the UI in Qt 6 with C++20 and QML. Prefer small components with explicit interfaces. Justify a new runtime or language with a concrete benefit and its maintenance cost. See [the C core](docs/c-core.md) and [allocation policy](docs/memory-allocation-policy.md).
- **Rendering.** Vela owns the scene. Retain the Vulkan 1.4 renderer, live blur and visual quality on battery. XWayland clients draw 1:1 in output pixels and scale via Xft.dpi. Preserve sharp fractional scaling across outputs. See [renderer](docs/renderer.md).
- **Interaction.** Judge changes by usability and consistency across Vela. Use SVG assets for scalable icons. For service-backed switches show the requested state immediately, ignore stale replies and revert on refusal or timeout. See [Requested](shell/src/requested.h) and [visual coherence](docs/visual-coherence.md).
- **Responsiveness.** Keep synchronous I/O and process launches off hot paths. Prefer incremental updates. Set a measurable budget for performance work and compare the same workload on the base and candidate with identical build settings. Record hardware, driver and regressions. See [performance](docs/performance.md).
- **Audio and displays.** Use the shared PipeWire/WirePlumber backend and cap volume writes at 100%. Use DDC/CI for supported external monitors and logind for built-in backlight changes. Avoid software dimming. See [audio](docs/audio.md) and [brightness](docs/brightness.md).
- **Language.** Use English for code, comments, logs, source strings, docs, commits and PRs. Use Qt translation APIs. For new or changed strings maintain English plurals and Italian translations. Preserve community translations and leave new entries in other locales unfinished unless the task specifically concerns them.

## Build and verify

- Follow [development](docs/development.md) and [testing](docs/testing.md). Use a separate build directory per worktree. Rebuild all consumers after changing Vela.Controls. Check [CI lanes](docs/ci-lanes.md) for the affected subsystem.
- Before every push run `bash scripts/ci-local.sh` and fix what it reports. It runs the static CI lanes in the CI image and never changes files. Add a new static check as a lane in `scripts/ci/static`, not as a workflow step. See [static checks](docs/static-checks.md).
- A worktree shares the host desktop. For headless tests use `scripts/run-headless.sh` as documented. Verify the test WAYLAND_DISPLAY for every tool invocation. Isolate XDG_CONFIG_HOME, XDG_CACHE_HOME, XDG_DATA_HOME and XDG_STATE_HOME and use a private D-Bus session. If isolation is uncertain, skip the host-affecting step and report it.
- Keep automated tests away from live audio, real login credentials and the user's desktop settings. Never send failed authentication attempts to real PAM accounts or kill processes by name. Obtain permission before adjusting physical monitors.
- Reproduce regressions on the base where feasible and show that the test catches the original failure. Exercise relevant real triggers including keyboard, mouse, taskbar, Qt clients and multiple outputs. For display work cover 100%, 125% and 150% scaling and relevant refresh rates from 60 to 360 Hz, including VRR where available. Report hardware gaps explicitly.
- Distinguish passed, skipped, not run and not applicable. CPU results cannot establish GPU behavior. For documentation changes run `python3 scripts/check-docs.py` and `git diff --check`.

## Deliver and hand off

- Follow [CONTRIBUTING.md](CONTRIBUTING.md) for formatting, CI, DCO and PR scope. Stage only intended files. Target main by default. Check [release channels](docs/release-channels.md) for branch-specific fixes. Read the branch version from `packaging/versions.conf`.
- Obtain explicit authorization before pushing, publishing, merging a specific PR, tagging or releasing. Use squash merges for approved Vela PRs. Follow [SECURITY.md](SECURITY.md) for private disclosure.
- Document durable decisions in the relevant subsystem guide with the rationale, affected branch or version, alternatives and verification evidence. Mark superseded guidance explicitly. Keep credentials, private paths, raw logs and personal preferences out of Git.
- Before closing, check for reusable discoveries, invalidated facts, lasting user corrections and unfinished work. Use the version-checked writer in [Orca](docs/orca.md#shared-memory) for shared local notes. For unfinished work leave the branch, base SHA, changed files, tests, blockers and next action in a handoff. State what remains uncertain.
