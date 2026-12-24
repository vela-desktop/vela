#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Every scrolling view has a WheelScroll (docs/visual-coherence.md 6.13).
set -euo pipefail
exec python3 scripts/check-qml-scroll.py
