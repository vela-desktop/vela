#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# Each PR job checks its own merge checkout. A missing parent, an unexpected
# checkout or a failed diff must never silently remove a check.
set -euo pipefail
heavy=true
if [[ $GITHUB_EVENT_NAME == pull_request ]]; then
    paths=$(mktemp)
    trap 'rm -f "$paths"' EXIT
    git_cmd=(git -c "safe.directory=$PWD")
    if "${git_cmd[@]}" rev-parse --verify -q 'HEAD^2' >/dev/null &&
        "${git_cmd[@]}" diff --no-renames --name-only -z 'HEAD^1' HEAD > "$paths"; then
        heavy=false
        while IFS= read -r -d '' path; do
            case "$path" in
                # The compositor tests resolve every documented shortcut.
                docs/shortcuts.md) heavy=true; break ;;
                docs/*|*.md) ;;
                *) heavy=true; break ;;
            esac
        done < "$paths"
    fi
fi
echo "heavy=$heavy" >> "$GITHUB_OUTPUT"
