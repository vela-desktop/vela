#!/bin/sh
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Builds the Nix package, checks the flake of the commit checked out in $1 and
# tries the NixOS module in virtual machines (.github/workflows/nix.yml), with
# the nixpkgs of flake.lock or NIXPKGS. It runs as root in Nix's container.
set -eu
export NIX_CONFIG="experimental-features = nix-command flakes
sandbox = true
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
exec nix flake check "git+file://$source?shallow=1" --print-build-logs "$@"
