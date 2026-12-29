# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
FROM docker.io/library/ubuntu:26.04@sha256:59ece4bf6b7ecc5850550e13c2703fd252715fa4b0108bddb402651f68274c4c
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
        clang-18 libclang-rt-18-dev llvm-18 g++ qt6-base-dev pkgconf python3 \
    && rm -rf /var/lib/apt/lists/* \
    && clang-18 --version && pkg-config --modversion Qt6Core Qt6Gui
ENV ASAN_SYMBOLIZER_PATH=/usr/bin/llvm-symbolizer-18
ENV HOME=/tmp
USER 65532:65532
