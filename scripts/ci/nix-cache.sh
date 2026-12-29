#!/bin/sh
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Publish a small binary cache after a successful check in a fresh container.
# Only consider substitutes from cache.nixos.org. In particular we never save
# the package, its install checks or the result of running the VMs.
set -eu
destination=$1
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

# Many small downloads cost a round trip each. Avoid pulling in a large
# runtime for a tiny program. Compute closure sizes only for the substitutes,
# not the thousands of derivations that evaluation put in the store.
nix path-info --all --sigs > "$work/paths"
grep -F 'cache.nixos.org-1:' "$work/paths" | grep -o '^[^[:space:]]*' > "$work/signed"
nix path-info --stdin --size --closure-size < "$work/signed" > "$work/sizes"
while read -r path size closure; do
    if [ "$size" -le $((512 * 1024)) ] && [ "$closure" -le $((64 * 1024 * 1024)) ]; then
        echo "$path"
    fi
done < "$work/sizes" > "$work/roots"
test -s "$work/roots"

# Count shared references once, including dependencies already in the pinned
# container image. Smallest closures first keeps references before users.
nix path-info --stdin --recursive --size --closure-size < "$work/roots" > "$work/closure"
sort -k3,3n "$work/closure" > "$work/sorted"
total=0
while read -r path size _; do
    total=$((total + size))
    [ "$total" -le $((240 * 1024 * 1024)) ] || break
    echo "$path"
done < "$work/sorted" > "$work/selected"
test -s "$work/selected"
echo "Exporting $(wc -l < "$work/selected") Nix paths"
nix copy --quiet --stdin --no-recursive --to "file://$destination?compression=zstd" < "$work/selected"
[ "$(du -sm "$destination" | cut -f1)" -le 256 ]
touch "$destination/complete"
