# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The image of the static CI lanes (docs/static-checks.md). The workflow and
# scripts/ci-local.sh build it from this directory and run every lane in it,
# so CI and a local run use the same tools at the same versions.
# PyPI wheels are hash-pinned in requirements.txt. Linux arm64 needs the
# upstream ShellCheck release because shellcheck-py has no wheel for it.
FROM docker.io/library/python:3.13-slim-trixie@sha256:168d3a5d10f2152f8e8d77b6843ac82c22a846cfefeef7afdf9aa630404e82a7

RUN apt-get update \
    && apt-get install -y --no-install-recommends git \
    && rm -rf /var/lib/apt/lists/*

COPY requirements.txt /tmp/requirements.txt
RUN pip install --no-cache-dir --disable-pip-version-check --require-hashes \
        --only-binary=:all: -r /tmp/requirements.txt \
    && rm /tmp/requirements.txt

RUN if [ "$(uname -m)" = aarch64 ]; then \
        python -c "from urllib.request import urlretrieve; urlretrieve('https://github.com/koalaman/shellcheck/releases/download/v0.11.0/shellcheck-v0.11.0.linux.aarch64.tar.xz', '/tmp/shellcheck.tar.xz')" \
        && echo '12b331c1d2db6b9eb13cfca64306b1b157a86eb69db83023e261eaa7e7c14588  /tmp/shellcheck.tar.xz' | sha256sum -c - \
        && python -m tarfile -e /tmp/shellcheck.tar.xz /tmp --filter data \
        && install -m 755 /tmp/shellcheck-v0.11.0/shellcheck /usr/local/bin/shellcheck \
        && rm -rf /tmp/shellcheck.tar.xz /tmp/shellcheck-v0.11.0; \
    fi
RUN shellcheck --version

# The checkout is mounted read-only and may belong to another user.
RUN git config --system --add safe.directory '*'

ENV PYTHONDONTWRITEBYTECODE=1 \
    RUFF_NO_CACHE=true \
    LANG=C.UTF-8 \
    HOME=/tmp

# The runner overrides this default to match the host checkout owner.
USER 65532:65532
