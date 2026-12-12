# Vela in Orca

Use a local Git checkout. Choose a base branch containing orca.yaml and AGENTS.md.
Existing branches do not inherit files from another branch. Review changes to setup scripts before running them.

1. In the primary checkout run `mkdir -p .vela-local/active .vela-local/handoffs .vela-local/knowledge` if you want shared notes. Optionally add .vela-local/INDEX.md with local preferences. Never place secrets here. All linked agents have access to the same files.
2. Add the primary checkout as a Git project in Orca. Review the repository setup script and the launch arguments under Settings → Agents before starting sessions. Remove permission bypass options. Use trusted branches only. Worktrees share the host desktop and credentials.
3. Under Hooks & cleanup select `orca.yaml only` for setup and ask before running it. Create a workspace per task from the configured base. Keep the first tab for the agent. The second shows Git status and worktrees. Open the worktree root in VS Code with `code -n .` if needed. The setup only prints local context. See [development](development.md) for builds and [testing](testing.md) for testing.
4. Check `git check-ignore .vela-local` and `readlink -f .vela-local` in the worktree. The resolved directory should match the primary checkout. Orca links this ignored directory when it exists before workspace creation. Plain Git worktrees and independent clones do not receive it automatically. Never share build directories or runtime state.
5. For a task write one unique file such as .vela-local/active/2026-12-12-keyboard-codex.md with the owner, branch, base SHA, affected components and next step. Update only your own note. Move it to handoffs after completion with evidence and outstanding risks. Confirm stale notes against Git and the Orca dashboard. Notes are advisory and do not lock files.
6. Before archiving check untracked and ignored files, detached commits and pending work. Shared notes are live across worktrees. Never delete their contents during cleanup.

## Shared memory

Agents keep what must outlive a session in `.vela-local`, never only in their private memory. Private memory is tied to one agent and often to one checkout path, so other agents and later workspaces cannot see it. For this reason the project's `.claude/settings.json` sets `autoMemoryEnabled: false`. A contributor can override it in an untracked `.claude/settings.local.json`.

| Content | Location | Writers |
|---|---|---|
| Project decisions | AGENTS.md and docs/ | PR only |
| Local preferences and user corrections | `.vela-local/INDEX.md` | The user, and agents recording a correction or preference the user stated |
| Stable facts about the machine, tools, CI and processes | `.vela-local/knowledge/<topic>.md` | Any agent, with the date of the last check |
| A task in progress | `.vela-local/active/<date>-<task>-<agent>.md` | Its owner only |
| Unfinished or resumable work | `.vela-local/handoffs/` | The agent leaving the work |

INDEX.md lists each knowledge file in one line so an agent reads only what the task needs. Do not keep the history of merged PRs in these files: GitHub already has it. Remove a handoff when its work is merged or abandoned. Promote a knowledge entry into docs/ when it applies to every contributor.

Collaborators receive project decisions through Git. Each clone has its own private notes. Share cross-machine assignments through issues or PRs. Review and promote reusable findings into project documentation.
