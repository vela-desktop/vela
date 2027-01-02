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
- **Shell graphics.** The shell skips the depth/stencil attachment. Before adding a rotated or nonrectangular clip, custom render node or 3D content, check [shell graphics memory](docs/shell-graphics-memory.md) and verify clipping on Vulkan. Keep shell rendering defaults private to the process.
- **Interaction.** Judge changes by usability and consistency across Vela. Use SVG assets for scalable icons. For service-backed switches show the requested state immediately, ignore stale replies and revert on refusal or timeout. See [Requested](common/src/requested.h) and [visual coherence](docs/visual-coherence.md).
- **Panel windows.** Before adding a full-size shell window, check [shell graphics memory](docs/shell-graphics-memory.md). Reuse hidden windows only when geometry, layer and input rules match. Test switching roles, overlapping panels, display changes and graphics release.
- **Responsiveness.** Keep synchronous I/O and process launches off hot paths. Prefer incremental updates. Set a measurable budget for performance work and compare the same workload on the base and candidate with identical build settings. Record hardware, driver and regressions. See [performance](docs/performance.md).
- **Repeated work.** Trace one user action from its source to every consumer, including hidden panels, other outputs and other processes. Put shared work in one owner and remove duplicate subscriptions. Use [the shell update rules](docs/performance.md#shell-updates) for previews, catalog lookups, model changes and multi-selection. Pass a selection as one operation. Cancel obsolete work on close and reject stale replies after reopening.
- **Audio and displays.** Use the shared PipeWire/WirePlumber backend and cap volume writes at 100%. Use DDC/CI for supported external monitors and logind for built-in backlight changes. Avoid software dimming. See [audio](docs/audio.md) and [brightness](docs/brightness.md).
- **Language.** Use English for code, comments, logs, source strings, docs, commits and PRs. Use Qt translation APIs. For new or changed strings maintain English plurals and Italian translations. Preserve community translations and leave new entries in other locales unfinished unless the task specifically concerns them.

## Build and verify

- Follow [development](docs/development.md) and [testing](docs/testing.md). Use a separate build directory per worktree. Rebuild all consumers after changing Vela.Controls. Check [CI lanes](docs/ci-lanes.md) for the affected subsystem.
- Write all new native compositor tests in C17, including new cases for modules already covered by GoogleTest. Register them with CTest as in [the region test](compositor/tests/region_test.c) and [its CMake target](compositor/CMakeLists.txt).
- Before every push run `bash scripts/ci-local.sh` and fix what it reports. It runs the static CI lanes in the CI image and never changes files. Add a new static check as a lane in `scripts/ci/static`, not as a workflow step. See [static checks](docs/static-checks.md).
- A worktree shares the host desktop. For headless tests use `scripts/run-headless.sh` as documented. Verify the test WAYLAND_DISPLAY for every tool invocation. Isolate XDG_CONFIG_HOME, XDG_CACHE_HOME, XDG_DATA_HOME and XDG_STATE_HOME and use a private D-Bus session. If isolation is uncertain, skip the host-affecting step and report it.
- Keep automated tests away from live audio, real login credentials and the user's desktop settings. Never send failed authentication attempts to real PAM accounts or kill processes by name. Obtain permission before adjusting physical monitors.
- Reproduce regressions on the base where feasible and show that the test catches the original failure. Exercise relevant real triggers including keyboard, mouse, taskbar, Qt clients and multiple outputs. For display work cover 100%, 125% and 150% scaling and relevant refresh rates from 60 to 360 Hz, including VRR where available. Report hardware gaps explicitly.
- For a repeated-work regression, add a test that counts the expensive operation at its owner. Cover a large input, one change, identical input and the inactive or cancelled case where applicable. Verify that unaffected rows and selections survive. Guard a known bypass in the shared static lanes when it can be identified reliably. Record the operation counts and any timing or memory regressions in the PR.
- Distinguish passed, skipped, not run and not applicable. CPU results cannot establish GPU behavior. For documentation changes run `python3 scripts/check-docs.py` and `git diff --check`.

## Choose backports during review

- For each fix on `main`, check whether the latest published Beta is affected. Record the decision and evidence in the PR. Apply `backport-0.<minor>` to the source PR for important fixes only, including crashes, data loss, security fixes after disclosure, serious regressions and broken installs or updates. Leave ordinary improvements, features and refactors for the next minor. Flag uncertainty for the maintainer. See [release branches](docs/release-channels.md#release-branches).
- Keep fixes separable from refactors. Include the regression test and any user-visible note. For a conflict, inspect the [backport report](docs/release-automation.md#maintenance-backports), preserve the original SHA and author, and verify the adaptation on the supported branch. Never discard changes to the cumulative draft or use a blanket conflict override.

## Review before external feedback

Review the full diff against the target branch before the first push, before pushing substantial revisions and before requesting external review. Reuse an audit if the diff and base are unchanged. Choose the depth by the impact of a failure.

- **Routine changes** such as documentation and translations need a self-review and the applicable checks above.
- **Behavior changes** need an audit of every path that relies on the same assumption, including unchanged code. State what must remain true, test the failure on the base where feasible and verify both the fix and a working case that must stay unchanged.
- **High-risk changes** involving data integrity, authentication, updates, compositor state or concurrency also need two independent reviews. Use separate subagents when available. Ask one to check correctness, ownership and recovery, and the other to check regressions, coverage and compatibility. Inject relevant failures, cancellation and concurrent changes at state transitions. Report untested paths and residual risks.

Verify each finding against the code and check related paths for the same defect. If the same class of defect appears in successive reviews, audit the affected subsystem before pushing again. After two consecutive rounds of fixes and pushes with unresolved failures, reassess the approach. Consult the user before changing scope, architecture or product behavior beyond the request.

When the user asks for an audit followed by an external review, such as a CodeRabbit full review, complete these steps in order.

1. Finish the audit, including any independent reviews. Fix confirmed issues within scope, add regression tests and review the resulting diff again.
2. Run the relevant tests and checks. Commit and push the verified fixes to the task branch. If no changes are needed, skip the commit and push.
3. Read the PR head from the hosting service. Verify that it matches the tested local commit and that no task changes remain unpublished. Only then send the requested review command, once for that commit.

If a confirmed issue remains unresolved, a required check fails or the head changes, hold the review request. Resolve the problem and repeat the affected steps, or report what blocks progress. Respect explicit limits on edits and publication.

## Deliver and hand off

- Follow [CONTRIBUTING.md](CONTRIBUTING.md) for formatting, CI, DCO and PR scope. Stage only intended files. Target main by default. Check [release channels](docs/release-channels.md) for branch-specific fixes. Read the branch version from `packaging/versions.conf`.
- Keep standalone audits, status checks and discussions read-only. For an audit followed by external review, follow the sequence above. Follow [SECURITY.md](SECURITY.md) for private disclosure.
- When asked to implement or fix a change, agents should commit verified work, push the task branch (including its first push) and open a draft PR without asking again, unless the user limits delivery. Update an existing PR for the task in place. Verify the remote head and check CI and review feedback on that commit. Apply the same checks and push verified fixes within the requested scope.
- Require explicit approval for marking a PR ready, merging a specific PR, posting public comments, pushing directly to `main` or `release/*`, rewriting history, force-pushing, deleting remote branches, tagging, releasing or publishing other artifacts. Use squash merges for approved Vela PRs.
- Document durable decisions in the relevant subsystem guide with the rationale, affected branch or version, alternatives and verification evidence. Mark superseded guidance explicitly. Keep credentials, private paths, raw logs and personal preferences out of Git.
- Before closing, check for reusable discoveries, invalidated facts, lasting user corrections and unfinished work. Use the version-checked writer in [Orca](docs/orca.md#shared-memory) for shared local notes. For unfinished work leave the branch, base SHA, changed files, tests, blockers and next action in a handoff. State what remains uncertain.
