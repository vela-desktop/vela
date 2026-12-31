#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# Run all three CPU lanes even when one fails. A separate CTest root gives
# Scripts its own Testing/Temporary logs and cost data during the overlap.
set -euo pipefail
cd "${1:?usage: sanitizer-tests.sh BUILD}"
mkdir -p ctest-scripts
printf 'subdirs("..")\n' > ctest-scripts/CTestTestfile.cmake

run_lane() {
    local lane=$1 root=$2 jobs=$3
    shift 3
    ctest --test-dir "$root" --output-on-failure --parallel "$jobs" --timeout 180 \
        --no-tests=error --tests-from-file "$PWD/lane-$lane.txt" \
        --test-output-size-passed 65536 --output-junit "$PWD/sanitizer-$lane.xml" "$@"
}

# Build owns packaging-update except during standalone manual checks.
exclude='^packaging-update$'
if [[ $GITHUB_EVENT_NAME == workflow_dispatch ]]; then
    exclude='^$'
fi
run_lane scripts ctest-scripts 2 -E "$exclude" &
scripts_pid=$!
failed=0
jobs=$(nproc)
run_lane native . "$jobs" || failed=1
run_lane qt . "$jobs" || failed=1
wait "$scripts_pid" || failed=1
exit "$failed"
