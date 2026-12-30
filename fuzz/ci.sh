#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# One worker per parser. Each worker builds its own binary and spends the
# full time budget fuzzing, even when another build or run fails.
set -euo pipefail

out=${1:?usage: fuzz/ci.sh OUTPUT SECONDS TARGET...}
seconds=${2:?missing duration}
shift 2
if [[ ! $seconds =~ ^[1-9][0-9]*$ || $# -eq 0 ]]; then
    echo "Expected a positive duration and at least one target" >&2
    exit 2
fi
declare -A pids=()
for target in "$@"; do
    [[ $target =~ ^[a-z]+$ && ! -v pids[$target] ]] || { echo "Invalid or duplicate target: $target" >&2; exit 2; }
    pids[$target]=0
done
mkdir -p "$out"
mkdir "$out/logs" "$out/crashes" "$out/corpus"

run_target() {
    local target=$1
    sh fuzz/build.sh "$out" "$target"
    mkdir "$out/crashes/$target" "$out/corpus/$target"
    cp "fuzz/corpus/$target/"* "$out/corpus/$target/"
    cd "$out"
    exec "./vela-fuzz-$target" -max_total_time="$seconds" -timeout=10 -rss_limit_mb=2048 \
        -artifact_prefix="crashes/$target/" -print_final_stats=1 "corpus/$target"
}

# Give each worker its own process group so cancellation reaches compilers
# and fuzzers even when the runner signals just this script.
set -m
cancel() {
    local pid
    while read -r pid; do
        kill -TERM -- "-$pid" 2>/dev/null || true
    done < <(jobs -pr)
    wait
    exit "$1"
}
trap 'cancel 130' INT
trap 'cancel 143' TERM
for target in "$@"; do
    run_target "$target" > "$out/logs/$target.log" 2>&1 &
    pids[$target]=$!
done

failed=0
for target in "$@"; do
    status=0
    wait "${pids[$target]}" || status=$?
    echo "::group::$target (exit $status)"
    cat "$out/logs/$target.log"
    echo "::endgroup::"
    if ((status != 0)); then
        echo "::error::$target failed with exit status $status"
        failed=1
    fi
done
exit "$failed"
