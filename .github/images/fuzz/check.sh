#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
test "$(id -u)" -ne 0
export CC=clang-18 CXX=clang++-18
test -x "$ASAN_SYMBOLIZER_PATH"
bash fuzz/ci.sh /tmp/native 1 config ini command icons
bash fuzz/ci.sh /tmp/qt-and-ddc 1 notifications themefile calculator ddc
