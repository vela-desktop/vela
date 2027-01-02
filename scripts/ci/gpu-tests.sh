#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

set -euo pipefail
if [[ -n "$VELA_TEST_FILTER" && -z "$TESTS" ]]; then
  echo '::error::test_filter needs tests too, to pick the suite it filters'
  exit 1
fi
only=()
if [[ -n "$TESTS" ]]; then only=(-R "$TESTS"); fi
ctest --test-dir "$RUNNER_TEMP/vela-gpu-build" \
  -L '^gpu$' "${only[@]}" --output-on-failure \
  --output-junit "$RUNNER_TEMP/vela-$1-junit.xml" \
  | tee "$RUNNER_TEMP/vela-$1-ctest.log"
