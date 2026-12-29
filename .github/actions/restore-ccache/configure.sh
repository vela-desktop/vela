#!/usr/bin/env bash
# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
set -euo pipefail

{
    echo "CCACHE_DIR=$GITHUB_WORKSPACE/$CACHE_PATH"
    echo "CCACHE_MAXSIZE=2G"
    echo "VELA_CACHE_START=$(date +%s)"
} >> "$GITHUB_ENV"
if [[ $GITHUB_EVENT_NAME == pull_request ]]; then
    mkdir -p .ccache-pr
    # ccache takes a list of URLs. Escape separators in the workspace path.
    url=${GITHUB_WORKSPACE//%/%25}
    url=${url// /%20}
    url=${url//|/%7C}
    url=${url//\?/%3F}
    url=${url//#/%23}
    # Re-sharing local hits would copy the entire base into each PR.
    {
        echo "CCACHE_REMOTE_STORAGE=file:$url/.ccache-pr"
        echo "CCACHE_NORESHARE=1"
    } >> "$GITHUB_ENV"
    if [[ $DELTA_HIT != true ]]; then
        if bytes=$(du -sb .ccache-pr | cut -f1); then
            echo "VELA_PR_BYTES=$bytes" >> "$GITHUB_ENV"
            echo "save-key=$DELTA_KEY" >> "$GITHUB_OUTPUT"
        else
            echo "::warning::Could not measure the PR cache, skipping upload"
        fi
    fi
elif [[ $GITHUB_EVENT_NAME == push || $GITHUB_EVENT_NAME == schedule ]]; then
    if [[ $BASE_HIT != true && ( $GITHUB_REF == refs/heads/main || $GITHUB_REF == refs/heads/release/* ) ]]; then
        echo "save-key=$BASE_KEY" >> "$GITHUB_OUTPUT"
    fi
fi
