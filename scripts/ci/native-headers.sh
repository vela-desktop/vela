#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
# The native clang-tidy shards need protocol headers and embedded shaders.
# Ask Ninja for generated includes so new protocols need no second list.
set -euo pipefail
build=${1:?usage: native-headers.sh BUILD}
headers=$(ninja -C "$build" -t targets all |
    sed -nE 's#^([^/].*\.(h|hpp|inc)): CUSTOM_COMMAND$#\1#p')
[[ -n "$headers" ]] || { echo "No generated headers found" >&2; exit 1; }
mapfile -t targets <<< "$headers"
cmake --build "$build" --target "${targets[@]}"
