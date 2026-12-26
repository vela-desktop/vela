#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Local Markdown links and anchors, and the build dependency lists that the
# documentation repeats from the workflows.
set -euo pipefail
exec python3 scripts/check-docs.py
