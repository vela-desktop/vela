#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

# The build zeroes these counters before compilation.
stats=$(ccache --print-stats)
counter() {
    awk -v key="$1" '$1 == key { print $2 }' <<< "$stats"
}
misses=$(counter cache_miss)
if (( misses == 0 )); then
    echo "No new compilations to cache"
    exit 0
fi

if [[ $GITHUB_EVENT_NAME == pull_request ]]; then
    if (( $(counter remote_storage_write) == 0 )); then
        echo "No new PR objects to cache"
        exit 0
    fi
    path=.ccache-pr
    # Generated Qt timestamps cause a few misses even with identical inputs.
    # Measure growth before trimming so a full store can still be refreshed.
    bytes=$(du -sb "$path" | cut -f1)
    if (( (bytes - VELA_PR_BYTES) * 100 < VELA_PR_BYTES )); then
        echo "Less than 1% new data, keeping the previous PR archive"
        exit 0
    fi
    # The file backend has no automatic size limit. Keep the newest writes.
    ccache --trim-dir "$path" --trim-method mtime --trim-max-size 192M
else
    # Each new SHA would otherwise duplicate a full archive for tiny edits.
    hits=$(( $(counter direct_cache_hit) + $(counter preprocessed_cache_hit) ))
    if (( misses * 20 < hits + misses )); then
        echo "Fewer than 5% misses, keeping the previous branch archive"
        exit 0
    fi
    # Local hits refresh mtimes. Discard unused variants before applying the
    # archive budget, after all compilers and tests have finished.
    path=${CCACHE_DIR#"$GITHUB_WORKSPACE/"}
    ccache --evict-older-than "$(( $(date +%s) - VELA_CACHE_START + 1 ))s"
    CCACHE_MAXSIZE=750M ccache --cleanup
fi

du -sh "$path"
echo "path=$path" >> "$GITHUB_OUTPUT"
