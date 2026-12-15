#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# clang-format 18 on the C and C++ lines changed since BASE, nothing else:
# existing code follows .clang-format as it is touched. Prints the patch
# that would format them and fails when it is not empty.
set -euo pipefail

# git-clang-format writes both an index and new objects. Give it a private
# Git directory, borrowing existing objects from the read-only checkout.
# Resolve BASE before switching GIT_DIR, since the scratch directory has no refs.
base=$(git rev-parse --verify "${1:?usage: clang-format.sh BASE}^{commit}")
scratch=$(mktemp -d)
trap 'rm -rf "$scratch"' EXIT
git init -q --bare --object-format="$(git rev-parse --show-object-format)" "$scratch"
git rev-parse HEAD > "$scratch/HEAD"
git rev-parse --path-format=absolute --git-path objects > "$scratch/objects/info/alternates"
if [[ $(git rev-parse --is-shallow-repository) == true ]]; then
    cp "$(git rev-parse --git-path shallow)" "$scratch/shallow"
fi
cp "$(git rev-parse --git-path index)" "$scratch/index"
shared=$(git rev-parse --shared-index-path)
if [[ -n $shared ]]; then
    cp "$shared" "$scratch/"
fi
export GIT_DIR="$scratch" GIT_WORK_TREE="$PWD"
bash scripts/format-changed.sh "$base" --diff
