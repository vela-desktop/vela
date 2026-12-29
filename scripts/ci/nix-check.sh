#!/bin/sh
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the Nix package, checks the flake of the commit checked out in $1 and
# tries the NixOS module in virtual machines (.github/workflows/nix.yml), with
# the nixpkgs of flake.lock or NIXPKGS. It runs as root in Nix's container.
set -eu
# Build independent inputs of the two VMs in parallel. The Vela build
# keeps all cores, and both machines still run in one test derivation.
export NIX_CONFIG="experimental-features = nix-command flakes
sandbox = true
max-jobs = 4
sandbox-fallback = false
system-features = kvm nixos-test benchmark big-parallel"
# Give the virtual machines' device to Nix's build users, unless everyone can
# open it. The container has its own /dev: the host's stays as it is.
case $(stat -c %a /dev/kvm) in
    *[67]) ;;
    *) chgrp nixbld /dev/kvm ;;
esac
git config --global --add safe.directory "$1"
git config --global --add safe.directory "$1/.git"
if [ -n "${NIXPKGS:-}" ]; then
    set -- "$1" --override-input nixpkgs "$NIXPKGS"
else
    set -- "$1" --no-update-lock-file
fi
source=$1
shift
if [ -n "${NIX_CACHE_IN:-}" ]; then
    # Keep Nix's normal signature and content checks. Even a damaged archive
    # can only leave verified paths in this fresh store.
    if ! nix copy --quiet --from "file://$NIX_CACHE_IN" --all; then
        echo "::warning::Could not restore Nix dependencies, continuing with normal substitutes"
    fi
fi
nix flake check "git+file://$source?shallow=1" --print-build-logs "$@"
if [ -n "${NIX_CACHE_OUT:-}" ]; then
    if ! sh "$(dirname "$0")/nix-cache.sh" "$NIX_CACHE_OUT"; then
        echo "::warning::Could not prepare the Nix cache, skipping upload"
    fi
fi
