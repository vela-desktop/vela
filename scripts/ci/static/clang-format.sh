#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# clang-format 18 on the C and C++ lines changed since BASE, nothing else:
# existing code follows .clang-format as it is touched. Prints the patch
# that would format them and fails when it is not empty.
set -euo pipefail
exec bash scripts/format-changed.sh "${1:?usage: clang-format.sh BASE}" --diff
