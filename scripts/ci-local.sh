#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# Run the static CI lanes (docs/static-checks.md) in the image that CI uses.
# Every executable scripts/ci/static/<lane>.sh is a lane: the Static checks
# workflow runs this same script, so a lane added there runs in both places.
#
#   bash scripts/ci-local.sh [--base REF] [--lines N] [LANE...]
#   bash scripts/ci-local.sh --list
#
# A lane checks the working tree against the merge base of HEAD and REF
# (default origin/main; pass the release branch for a fix that targets one).
# The checkout's files are mounted read-only and without network, so a lane
# can never change them. Locally, a failed lane prints its first N lines (default 40) and
# the path of its full log; in GitHub Actions every lane prints all of it.
# The container engine is podman when installed, otherwise docker; set
# VELA_CI_ENGINE to choose. On SELinux-enforcing hosts where policy denies
# reading the checkout, set VELA_CI_DISABLE_LABEL=1 for trusted code.
set -euo pipefail

root=$(git rev-parse --show-toplevel)
cd "$root"
lane_dir=scripts/ci/static
image_dir=.github/images/static

base=origin/main
lines=40
list=false
lanes=()
while (($#)); do
    case $1 in
        --base) base=${2:?--base needs a ref}; shift 2 ;;
        --lines) lines=${2:?--lines needs a number}; shift 2 ;;
        --list) list=true; shift ;;
        -h|--help) sed -n '5,19p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        -*) echo "ci-local.sh: unknown option $1" >&2; exit 2 ;;
        *) lanes+=("$1"); shift ;;
    esac
done
if [[ ! $lines =~ ^[0-9]+$ ]]; then
    echo "ci-local.sh: --lines needs a non-negative integer, got $lines" >&2
    exit 2
fi

available=()
for script in "$lane_dir"/*.sh; do
    [[ -x $script ]] && available+=("$(basename "$script" .sh)")
done
if $list; then
    printf '%s\n' "${available[@]}"
    exit 0
fi
if ((${#lanes[@]} == 0)); then
    lanes=("${available[@]}")
fi
for lane in "${lanes[@]}"; do
    if [[ ! -x $lane_dir/$lane.sh ]]; then
        echo "ci-local.sh: no lane $lane; lanes: ${available[*]}" >&2
        exit 2
    fi
done

if ! base_sha=$(git rev-parse --verify --quiet "$base^{commit}"); then
    echo "ci-local.sh: unknown base $base; fetch it or pass --base" >&2
    exit 2
fi

engine=${VELA_CI_ENGINE:-}
if [[ -z $engine ]]; then
    for candidate in podman docker; do
        if command -v "$candidate" >/dev/null; then
            engine=$candidate
            break
        fi
    done
fi
if [[ -z $engine ]]; then
    echo "ci-local.sh: install podman or docker, or set VELA_CI_ENGINE" >&2
    exit 2
fi

ci=false
[[ ${GITHUB_ACTIONS:-} == true ]] && ci=true
logs=$(git rev-parse --path-format=absolute --git-path vela-ci)
mkdir -p "$logs"

# The tag is a hash of the image's sources, committed or not, so an edited
# Dockerfile or requirements.txt builds a new image and an unchanged one is
# reused.
digest=$(cd "$image_dir" && find . -type f -print0 | LC_ALL=C sort -z |
    xargs -0 sha256sum | sha256sum | cut -c1-16)
image=vela-ci-static:$digest
if ! "$engine" image inspect "$image" >/dev/null 2>&1; then
    echo "Building $image"
    if ! "$engine" build -t "$image" -f "$image_dir/Dockerfile" "$image_dir" \
        > "$logs/image.log" 2>&1; then
        tail -n "$lines" "$logs/image.log" >&2
        echo "ci-local.sh: image build failed; log: $logs/image.log" >&2
        exit 1
    fi
fi

# A linked worktree needs the common Git directory at its original path.
# The formatter writes its temporary index and objects inside the container.
common=$(git rev-parse --path-format=absolute --git-common-dir)
version=$("$engine" --version 2>&1 || true)
if [[ $(basename "$engine") == podman || $version == *[Pp]odman* ]]; then
    user=(--userns=keep-id)
else
    security=$("$engine" info --format '{{range .SecurityOptions}}{{println .}}{{end}}')
    if grep -qx 'name=rootless' <<< "$security"; then
        # Only container UID 0 maps to the unprivileged daemon owner.
        user=(--user 0:0 --cap-drop=ALL --security-opt=no-new-privileges)
    else
        user=(--user "$(id -u):$(id -g)")
    fi
fi
# Opt in per invocation on SELinux hosts. Never relabel a user's checkout.
if [[ ${VELA_CI_DISABLE_LABEL:-} == 1 ]]; then
    user+=(--security-opt=label=disable)
fi
mounts=(-v "$root:$root:ro")
if [[ $common != "$root" && $common != "$root"/* ]]; then
    mounts+=(-v "$common:$common:ro")
fi

failed=()
summary=()
for lane in "${lanes[@]}"; do
    log=$logs/$lane.log
    $ci && echo "::group::$lane"
    start=$SECONDS
    status=0
    "$engine" run --rm --network=none "${user[@]}" "${mounts[@]}" -w "$root" \
        -e GITHUB_ACTIONS="${GITHUB_ACTIONS:-}" \
        "$image" bash "$lane_dir/$lane.sh" "$base_sha" > "$log" 2>&1 || status=$?
    elapsed=$((SECONDS - start))
    if $ci; then
        cat "$log"
        echo "::endgroup::"
    fi
    if ((status == 0)); then
        printf 'ok    %-14s %3ds\n' "$lane" "$elapsed"
        summary+=("| $lane | passed | ${elapsed} s |")
    else
        failed+=("$lane")
        printf 'FAIL  %-14s %3ds  exit %d\n' "$lane" "$elapsed" "$status"
        summary+=("| $lane | **failed** (exit $status) | ${elapsed} s |")
        if $ci; then
            echo "::error title=Static checks::$lane failed; its log is in the $lane group above"
        else
            head -n "$lines" "$log" | sed 's/^/      /'
            if (($(wc -l < "$log") > lines)); then
                echo "      ... full log: $log"
            fi
        fi
    fi
done

if $ci && [[ -n ${GITHUB_STEP_SUMMARY:-} ]]; then
    {
        echo "| Lane | Result | Time |"
        echo "|---|---|---|"
        printf '%s\n' "${summary[@]}"
    } >> "$GITHUB_STEP_SUMMARY"
fi

if ((${#failed[@]})); then
    echo "Failed: ${failed[*]}"
    exit 1
fi
