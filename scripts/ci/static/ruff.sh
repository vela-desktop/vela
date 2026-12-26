#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Ruff over every Python source, with the rules and version of ruff.toml.
set -euo pipefail
format=concise
if [[ ${GITHUB_ACTIONS:-} == true ]]; then
    format=github
fi
exec ruff check --no-cache --output-format="$format" .
