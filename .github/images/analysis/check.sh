#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail
test "$(id -u)" -ne 0
cmp .github/images/analysis/packages /etc/vela-analysis-packages
for tool in git run-clang-tidy ccache; do
    command -v "$tool"
done
cmake -S . -B /tmp/analysis -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON -DCMAKE_GLOBAL_AUTOGEN_TARGET=ON \
    -DCMAKE_AUTOGEN_ORIGIN_DEPENDS=OFF -DVELA_BUILD_TOOLS=ON -DVELA_BUILD_GPU_TEST_TOOLS=ON
cmake --build /tmp/analysis --target autogen vela-capture-protocols
clang-tidy -checks='-*,clang-analyzer-core.*' -p /tmp/analysis shell/src/windowcapture.cpp
