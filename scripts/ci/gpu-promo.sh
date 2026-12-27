#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

set -euo pipefail
for required in ffmpeg ffprobe dbus-daemon pipewire wireplumber pw-cat pw-dump unshare; do
  command -v "$required" >/dev/null || { echo "::error::Missing promo dependency: $required"; exit 1; }
done
for scale in 1.0 1.25; do
  out="$RUNNER_TEMP/vela-promo-smoke-$scale"
  /usr/bin/python3 scripts/record-promo.py desktop start-menu snap-assist \
    --build "$RUNNER_TEMP/vela-gpu-build" \
    --out "$out" --resolution 1280x720 --scale "$scale" --fps 30 --no-reel
  /usr/bin/python3 scripts/verify-promo.py --out "$out" desktop start-menu snap-assist
  # Do not retain massive frames or footage on a self-hosted runner.
  rm -rf -- "$out"
done
