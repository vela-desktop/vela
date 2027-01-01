# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Fedora 44/45 x86_64 Beta or Experimental package. Build exactly the selected Git commit:
#   git archive --format=tar.gz --prefix=vela-0.1.0/ HEAD > SOURCES/vela-0.1.0.tar.gz
#   rpmbuild -bb packaging/fedora/vela.spec --define "_topdir <rpmbuild-dir>" \
#     --define "vela_version <CMake project version>" \
#     --define "vela_commit <full-sha>" --define "vela_short <short-sha>" \
#     --define "vela_count <git-rev-list-count>"
#
# The release includes its Git revision to match vela-update's Arch behavior.
%{!?vela_version:%{error:Missing vela_version (read VERSION from CMakeLists.txt)}}
%{!?vela_commit:%global vela_commit unknown}
%{!?vela_short:%global vela_short 0000000}
%{!?vela_count:%global vela_count 0}
%{!?vela_cpu_target:%global vela_cpu_target x86-64-v3}

%if "%{?vela_channel}" == "beta"
Name:           vela
Version:        %{vela_version}
Release:        1%{?dist}
Conflicts:      vela-git
Obsoletes:      vela-git < 1.0.0
%else
Name:           vela-git
Version:        %{vela_version}
Release:        1.%{vela_count}.g%{vela_short}%{?dist}
Conflicts:      vela
%endif
Summary:        Modern Wayland desktop environment with its own Vulkan renderer
License:        GPL-3.0-or-later
URL:            https://github.com/vela-desktop/vela
Source0:        vela-%{version}.tar.gz
ExclusiveArch:  x86_64

BuildRequires:  cmake
BuildRequires:  ninja-build
BuildRequires:  bsdtar
BuildRequires:  gcc
BuildRequires:  gcc-c++
BuildRequires:  pkgconf-pkg-config
BuildRequires:  glslc
BuildRequires:  vulkan-headers
BuildRequires:  vulkan-loader-devel
BuildRequires:  wayland-devel
BuildRequires:  wayland-protocols-devel
BuildRequires:  wlroots-devel >= 0.20
BuildRequires:  libxkbcommon-devel
BuildRequires:  pkgconfig(xkbregistry)
BuildRequires:  pixman-devel
BuildRequires:  libinput-devel
BuildRequires:  libdrm-devel
BuildRequires:  mesa-libgbm-devel
BuildRequires:  freetype-devel
BuildRequires:  harfbuzz-devel
BuildRequires:  fontconfig-devel
BuildRequires:  librsvg2-devel
BuildRequires:  cairo-devel
BuildRequires:  zlib-devel
BuildRequires:  pam-devel
BuildRequires:  polkit-devel
BuildRequires:  qt6-qtbase-devel
# Fedora ships qt6waylandclient_metatypes.json, which qt_add_qml_module reads
# for Qt6::WaylandClient, in the private subpackage. Vela uses no private Qt API.
BuildRequires:  qt6-qtbase-private-devel
BuildRequires:  qt6-qtdeclarative-devel
BuildRequires:  qt6-qtsvg-devel
BuildRequires:  qt6-qtwayland-devel
BuildRequires:  qt6-qttools-devel
BuildRequires:  qt6-qtmultimedia-devel
BuildRequires:  layer-shell-qt-devel
BuildRequires:  python3 >= 3.13
BuildRequires:  pipewire-devel
BuildRequires:  wireplumber-devel
# sd-bus: the laptop backlight through logind (docs/brightness.md §5.3), and
# vela-bluetooth (docs/bluetooth.md).
BuildRequires:  systemd-devel

Requires:       wlroots >= 0.20
# Tools required by the installed vela-update command even without a build.
Requires:       git
Requires:       curl
Requires:       sudo
Requires:       util-linux
Requires:       systemd
# Settings > Updates runs vela-update in the user's terminal (docs/updates.md
# §6.3): xdg-terminal-exec picks it, Konsole when there is none.
Requires:       xdg-terminal-exec
Requires:       xdg-utils
Requires:       rpm
Requires:       dnf5
Requires:       qt6-qtbase
Requires:       qt6-qtdeclarative
Requires:       qt6-qtsvg
Requires:       qt6-qtwayland
Requires:       layer-shell-qt
Requires:       pam
Requires:       polkit
Requires:       python3 >= 3.13
Requires:       xorg-x11-server-Xwayland
Requires:       pipewire
Requires:       wireplumber
Requires:       bsdtar
Requires:       hicolor-icon-theme
# The icons Vela names, whatever theme is chosen (as on Arch and Ubuntu).
Requires:       breeze-icon-theme
# The portal frontend selects Vela for Files and Settings and wlr for capture.
Requires:       xdg-desktop-portal
Requires:       xdg-desktop-portal-wlr

# Public, attested binary downloads (curl + cosign) and local RPM build fallback.
# Keep the build toolchain optional for systems using prebuilt releases.
# curl and python3 are hard requirements of the Beta updater.
# Cosign is an optional verification prerequisite, separately bootstrapped
# from the official Sigstore release as documented in installation.md.
# No GitHub CLI is required by vela-update for public alpha releases.
Recommends:     rpm-build
Recommends:     dnf5-plugins
Recommends:     xdg-desktop-portal-gtk
Recommends:     NetworkManager
Recommends:     bluez
Recommends:     konsole
Recommends:     udisks2
Recommends:     kf6-kimageformats
Recommends:     qt6-qtmultimedia
Recommends:     power-profiles-daemon
Recommends:     upower
%if "%{?vela_channel}" != "beta"
Suggests:       mesa-vulkan-drivers
%endif

%description
Vela is an experimental Wayland desktop environment with a custom compositor,
Vulkan renderer, Qt Quick shell, file manager, settings, and lock screen.

%prep
%autosetup -n vela-%{version}

%build
# Use RPM's interpreter path so generated shebangs have a resolvable dependency.
%cmake -G Ninja \
    %{?vela_ccache:-DCMAKE_C_COMPILER_LAUNCHER=ccache} \
    %{?vela_ccache:-DCMAKE_CXX_COMPILER_LAUNCHER=ccache} \
    -DPython3_EXECUTABLE=%{__python3} \
    -DVELA_CPU_TARGET=%{vela_cpu_target} \
    -DCMAKE_INSTALL_LIBEXECDIR=libexec/vela \
    -DVELA_BUILD_TOOLS=OFF \
    -DVELA_PACKAGE_COMMIT=%{vela_commit}
%cmake_build

%install
%cmake_install
install -Dm755 packaging/vela-update %{buildroot}%{_bindir}/vela-update
install -Dm755 packaging/vela-update-beta %{buildroot}%{_libexecdir}/vela/vela-update-beta
install -Dm644 packaging/verify-attestation.py %{buildroot}%{_libexecdir}/vela/verify-attestation.py
install -Dm755 packaging/vela-update-state %{buildroot}%{_libexecdir}/vela/vela-update-state
install -Dm644 packaging/vela-update-packages %{buildroot}%{_libexecdir}/vela/vela-update-packages

%files
%license LICENSE
%doc README.md
%{_bindir}/vela-*
%{_libexecdir}/vela/
%{_datadir}/applications/vela-*.desktop
%{_datadir}/wayland-sessions/vela.desktop
%{_datadir}/xdg-desktop-portal/vela-portals.conf
%{_datadir}/xdg-desktop-portal/portals/vela.portal
%{_datadir}/xdg-desktop-portal/portals/vela-apps.portal
%{_datadir}/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.service
%{_datadir}/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.apps.service
%{_prefix}/lib/systemd/user/xdg-desktop-portal-vela-apps.service
%{_datadir}/vela/
%{_prefix}/lib/systemd/user/vela-session.target
%{_prefix}/lib/systemd/user/vela-gnome-keyring-compat.service
%{_prefix}/lib/systemd/user/vela-kwallet-compat.service
%{_prefix}/lib/udev/rules.d/70-vela-i2c.rules
%{_prefix}/lib/modules-load.d/vela-i2c.conf
%config(noreplace) /etc/pam.d/vela-lock
%config(noreplace) /etc/xdg/xdg-desktop-portal-wlr/Vela

%changelog
* Wed Oct 14 2026 Vela contributors <dev@velade.org> - 0.1.0-1
- Initial experimental Fedora RPM packaging
