#!/usr/bin/env bash
# Run from the checkout root. No network, builds, third-party packages or desktop changes.
set -eu
git status --short --branch
git worktree list
if [[ -d .vela-local ]]; then
    topic=${VELA_MEMORY_TOPIC:-$(git branch --show-current)}
    if ! python3 scripts/memory.py context --topic="$topic"; then
        printf '%s\n' 'Cannot summarize notes. Check .vela-local/INDEX.md and active/ manually.'
    fi
else
    printf '%s\n' 'Optional local context unavailable. See docs/orca.md.'
fi
