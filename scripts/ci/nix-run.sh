#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

# Cache outside the checkout. Never write into a partial restore, or allow
# a PR, manual run or moving channel to populate the shared archive.
cache="$RUNNER_TEMP/nix-cache"
mount=()
writer=false
if [[ ${CACHE_HIT:-} == true ]]; then
    if [[ -d $cache && ! -L $cache ]]; then
        mount=(-v "$cache:/cache:ro" -e NIX_CACHE_IN=/cache)
    fi
elif [[ ${CACHE_MISS:-} == true && $GITHUB_EVENT_NAME == push && $GITHUB_REF == refs/heads/main ]] &&
    mkdir "$cache"; then
    mount=(-v "$cache:/cache" -e NIX_CACHE_OUT=/cache)
    writer=true
fi
docker run --rm --privileged -v "$PWD:/src:ro" "${mount[@]}" -e NIXPKGS "$IMAGE" \
    sh /src/scripts/ci/nix-check.sh /src
if [[ $writer == true && -f $cache/complete ]]; then
    echo "save=true" >> "$GITHUB_OUTPUT"
fi
