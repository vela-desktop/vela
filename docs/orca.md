# Vela in Orca

Use a local Git checkout. Choose a base branch containing orca.yaml and AGENTS.md.
Existing branches do not inherit files from another branch. Review changes to setup scripts before running them.

1. In the primary checkout run `mkdir -p .vela-local/active .vela-local/handoffs .vela-local/knowledge` if you want shared notes. Optionally add .vela-local/INDEX.md with local preferences. Never place secrets here. All linked agents have access to the same files.
2. Add the primary checkout as a Git project in Orca. Review the repository setup script and the launch arguments under Settings → Agents before starting sessions. Remove permission bypass options. Use trusted branches only. Worktrees share the host desktop and credentials.
3. Under Hooks & cleanup select `orca.yaml only` for setup and ask before running it. Create a workspace per task from the configured base. Keep the first tab for the agent. The second shows Git status and worktrees. Open the worktree root in VS Code with `code -n .` if needed. The setup only prints local context. See [development](development.md) for builds and [testing](testing.md) for testing.
4. Check `git check-ignore .vela-local` and `readlink -f .vela-local` in the worktree. The resolved directory should match the primary checkout. Orca links this ignored directory when it exists before workspace creation. Plain Git worktrees and independent clones do not receive it automatically. Never share build directories or runtime state.
5. For a task write one unique file such as .vela-local/active/2026-12-12-keyboard-codex.md with the owner, branch, base SHA, affected components and next step. Update only your own note. Only hand off unfinished work. Retire your own active note after confirming completion or verifying the handoff. Confirm stale notes against Git and the Orca dashboard. Notes are advisory and do not lock files.
6. Before archiving check untracked and ignored files, detached commits and pending work. Shared notes are live across worktrees. Never delete their contents during cleanup.

## Shared memory

Agents keep what must outlive a session in `.vela-local`, never only in their private memory. Private memory is tied to one agent and often to one checkout path, so other agents and later workspaces cannot see it. For this reason the project's `.claude/settings.json` sets `autoMemoryEnabled: false`. A contributor can override it in an untracked `.claude/settings.local.json`.

| Content | Location | Writers |
|---|---|---|
| Project decisions | AGENTS.md and docs/ | PR only |
| Essential preferences and topic-specific corrections | `.vela-local/INDEX.md` and `preferences/` | The user, and agents recording a correction or preference the user stated |
| Stable facts about the machine, tools, CI and processes | `.vela-local/knowledge/<topic>.md` | Any agent, with the date of the last check |
| A task in progress | `.vela-local/active/<date>-<task>-<agent>.md` | Its owner only |
| Unfinished or resumable work | `.vela-local/handoffs/` | The agent leaving the work |
| Ideas and audits awaiting a decision | `backlog/` | The agent recording the proposal |
| Outstanding manual or hardware checks | `verification/` | The agent recording the checks |
| Inventory of unpublished local work | `recovery/` | The agent verifying the inventory |

INDEX.md lists each preference and knowledge file in one line so an agent reads only what the task needs. Do not keep the history of merged PRs in these files: GitHub already has it. Remove a handoff when its work is merged or abandoned. Promote a knowledge entry into docs/ when it applies to every contributor.

Collaborators receive project decisions through Git. Each clone has its own private notes. Share cross-machine assignments through issues or PRs. Review and promote reusable findings into project documentation.

### Finding and reviewing notes

On main (0.3.0), the existing setup hook runs a local Python summary. It uses
the branch or `VELA_MEMORY_TOPIC`, lists all active notes and matches words in
filenames and topic tags. On main or a detached HEAD supply the task topic
yourself. Optional notes and Python failures must never block setup. Keep the
index under 3 KiB and measure the full hook against a 200 ms local budget.
The summary uses filenames only in its output so private note bodies stay
out of setup logs. No network or background index is required.

```sh
python3 scripts/memory.py status
python3 scripts/memory.py context --topic renderer
python3 scripts/memory.py find benchmark
python3 scripts/memory.py check
```

Use one Markdown file per topic. Except for INDEX.md, start with flat
`key: value` lines delimited by lines containing only `---`. Include the closing newline in
the 65,536-character header limit. Setup bounds its read even if the closing
delimiter is missing. The full check flags missing or oversized headers.
For example:

```text
---
source: local test with tool version and evidence reference
checked: 2026-12-12
days: 30
topics: renderer testing
---
```

Use the date of the last review. A migration date only dates the inventory.
Retain original observations, dates and uncertainties. Mark user statements,
inferences and unverified reports separately. Review after `days` (default
90), on version or hardware changes and before relying on any volatile state.
Always refresh PR and CI state at the source. Never infer authorization from a note.

For active work and handoffs add `owner`, `branch`, `base` (commit),
`status` and `next`. Handoffs also require `head` (commit), `files`, `tests`
and `blockers`. Include the PR number when applicable. Distinguish passed,
failed, skipped and unrun tests and identify outstanding risks. Use matching
component tags across tasks for overlap warnings. Use explicit unknowns in
migrated notes and verify before resuming.

Check reports historical paths and missing local branches as warnings.
It fails on incomplete, expired or conflicting notes, unresolved commits,
moved heads, broken relative Markdown links and some credential patterns.
It checks local refs only. A clean result cannot establish that facts are
current or that notes are secret-free. Never store credentials or raw logs.

### Updating and recovering notes

Use the writer from the worktree root. The following example creates a
private draft outside the shared notes. Edit it before the save step.

```sh
draft=$(mktemp)
python3 scripts/memory.py read knowledge/example.md > "$draft"
# Keep the SHA-256 printed on stderr. Edit the draft, then substitute that digest.
python3 scripts/memory.py save knowledge/example.md DIGEST < "$draft"
python3 scripts/memory.py check
```

For a new note use `new` instead of a digest. Remove your temporary draft
after verifying the result. Writers lock the shared directory, compare the
original digest, preserve the previous bytes in `.history/<digest>` and
atomically replace the note. On conflict, reread and reconcile. Direct edits
bypass this cooperation. Only use trusted directories. The shared root may
be a symlink, nested links are unsupported.

At close, record lasting corrections immediately with dates and tell the
user. Update disproved facts. Extract costly discoveries before retiring
a handoff. For recurring faults capture symptoms, conditions, cause,
diagnosis, fix, misleading signals, version and evidence. Skip updates if
nothing reusable changed. This supersedes moving completed tasks to handoffs.

For recovery consult `.history/versions` for the previous digest, verify
with `sha256sum`, inspect the snapshot and pass it to `save` using the
**current** digest. Local history shares the same disk. For disaster recovery
pause writers and copy the resolved notes directory including hidden files
to approved private encrypted storage. Restore into an empty private
directory, compare checksums and review differences before replacing live
notes. Never include old clones or publish backups.

Run `python3 -m unittest discover -s scripts/tests -p test_memory.py` to
exercise competing writers, selective lookup, validation and optional notes.
