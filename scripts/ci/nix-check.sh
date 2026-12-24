#!/bin/sh
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the Nix package and checks the flake of the commit checked out in $1
# (.github/workflows/nix.yml), with the nixpkgs of flake.lock or NIXPKGS.
set -eu
export NIX_CONFIG="experimental-features = nix-command flakes
sandbox = true
sandbox-fallback = false"
git config --global --add safe.directory "$1"
git config --global --add safe.directory "$1/.git"
if [ -n "${NIXPKGS:-}" ]; then
    set -- "$1" --override-input nixpkgs "$NIXPKGS"
else
    set -- "$1" --no-update-lock-file
fi
source=$1
shift
exec nix flake check "git+file://$source?shallow=1" --print-build-logs "$@"
