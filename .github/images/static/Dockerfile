# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later

# The image of the static CI lanes (docs/static-checks.md). The workflow and
# scripts/ci-local.sh build it from this directory and run every lane in it,
# so CI and a local run use the same tools at the same versions. The tools
# come from PyPI at the versions and hashes in requirements.txt; git is the
# only package from the distribution, and the lanes do not depend on its
# version.
FROM docker.io/library/python:3.13-slim-trixie@sha256:168d3a5d10f2152f8e8d77b6843ac82c22a846cfefeef7afdf9aa630404e82a7

RUN apt-get update \
    && apt-get install -y --no-install-recommends git \
    && rm -rf /var/lib/apt/lists/*

COPY requirements.txt /tmp/requirements.txt
RUN pip install --no-cache-dir --disable-pip-version-check --require-hashes \
        --only-binary=:all: -r /tmp/requirements.txt \
    && rm /tmp/requirements.txt

# The checkout is mounted read-only and may belong to another user.
RUN git config --system --add safe.directory '*'

ENV PYTHONDONTWRITEBYTECODE=1 \
    RUFF_NO_CACHE=true \
    LANG=C.UTF-8 \
    HOME=/tmp

# Never root. scripts/ci-local.sh runs the lanes as the owner of the
# checkout instead, so that git can read private checkout files.
USER 65532:65532
