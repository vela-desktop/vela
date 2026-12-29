# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
FROM docker.io/library/archlinux@sha256:522dd24e4a16f41afe71c7561febe519f7575404c291565e9f0be823d1794ca4
COPY packages /etc/vela-analysis-packages
RUN pacman-key --init && pacman-key --populate archlinux \
    && xargs pacman -Syu --noconfirm --needed < /etc/vela-analysis-packages \
    && pacman -Scc --noconfirm \
    && rm -rf /etc/pacman.d/gnupg/private-keys-v1.d /etc/pacman.d/gnupg/openpgp-revocs.d \
    && clang-tidy --version && clazy-standalone --version && cppcheck --version \
    && /usr/lib/qt6/bin/qmllint --version && pkg-config --modversion wlroots-0.20 vulkan

ENV HOME=/tmp
USER 65532:65532
