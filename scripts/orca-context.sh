#!/usr/bin/env bash
# Run from the checkout root. No network, builds, dependencies or desktop changes.
set -eu
git status --short --branch
git worktree list
if [[ -d .vela-local ]]; then
    printf '%s\n' 'Local context available. Read .vela-local/INDEX.md if present.'
    if [[ -d .vela-local/active ]]; then
        find .vela-local/active -maxdepth 1 -type f -name '*.md' -printf 'Active note: %f\n'
    fi
    if [[ -d .vela-local/handoffs ]]; then
        find .vela-local/handoffs -maxdepth 1 -type f -name '*.md' -printf 'Handoff: %f\n'
    fi
else
    printf '%s\n' 'Optional local context unavailable. See docs/orca.md.'
fi
