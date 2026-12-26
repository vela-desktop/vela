#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Whitespace errors (trailing blanks, space before tab, blank lines at the
# end of a file, leftover conflict markers) in the lines changed since BASE.
set -euo pipefail
base=$(git merge-base -- HEAD "${1:?usage: whitespace.sh BASE}")
exec git -c core.quotePath=false diff --check "$base"
