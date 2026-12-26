# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
{
  lib,
  stdenv,
  buildEnv,
  cmake,
  ninja,
  pkg-config,
  shaderc,
  wayland-scanner,
  qt6,
  kdePackages,
  wlroots_0_20,
  wayland,
  wayland-protocols,
  libxkbcommon,
  pixman,
  libinput,
  libdrm,
  libgbm,
  vulkan-loader,
  mesa,
  xvfb-run,
  dejavu_fonts,
  vulkan-headers,
  freetype,
  harfbuzz,
  fontconfig,
  librsvg,
  cairo,
  libxcb,
  pam,
  polkit,
  glib,
  systemd,
  pipewire,
  wireplumber,
  python3,
  xkeyboard_config,
  # The Git commit, for the version and Vela Report. Not `commit`: callPackage
  # would fill it with the nixpkgs package of that name.
  velaCommit ? null,
}:

let
  root = ../..;
  release = lib.pipe (root + "/packaging/versions.conf") [
    builtins.readFile
    (lib.splitString "\n")
    (lib.findFirst (lib.hasPrefix "VELA_VERSION=") (throw "packaging/versions.conf: no VELA_VERSION"))
    (lib.removePrefix "VELA_VERSION=")
  ];

  # What the programs load at run time, as one Qt installation for qt.conf.
  qtModules = [
    qt6.qtbase
    qt6.qtdeclarative
    qt6.qtsvg
    qt6.qtwayland
    qt6.qtmultimedia
    kdePackages.layer-shell-qt
  ];
  qtRuntime = buildEnv {
    name = "vela-qt-${qt6.qtbase.version}";
    paths = map lib.getBin qtModules ++ map lib.getLib qtModules;
    pathsToLink = [
      "/${qt6.qtbase.qtPluginPrefix}"
      "/${qt6.qtbase.qtQmlPrefix}"
    ];
  };
in
stdenv.mkDerivation {
  pname = "vela";
  version =
    release
    + lib.optionalString (velaCommit != null) (
      "-g${builtins.substring 0 7 velaCommit}"
      + lib.optionalString (lib.hasSuffix "-dirty" velaCommit) "-dirty"
    );

  # Without what the build doesn't read, so that changing it doesn't rebuild.
  src = lib.fileset.toSource {
    inherit root;
    fileset = lib.fileset.difference root (
      lib.fileset.unions [
        (lib.fileset.maybeMissing (root + "/.github"))
        (root + "/benchmarks")
        (root + "/docs")
        (root + "/flake.nix")
        (root + "/flake.lock")
        (root + "/packaging/nix")
        (lib.fileset.fileFilter (file: file.hasExt "md") root)
      ]
    );
  };

  # NixOS has neither /usr/bin nor /usr/share. The scripts look for the password
  # managers' programs by themselves, but a unit needs one path.
  postPatch = ''
    substituteInPlace session/vela-kwallet-compat.service \
      --replace-fail /usr/bin/ksecretd /run/current-system/sw/bin/ksecretd
    substituteInPlace session/vela-gnome-keyring-compat.service \
      --replace-fail /usr/bin/gnome-keyring-daemon /run/wrappers/bin/gnome-keyring-daemon
    substituteInPlace settings/src/keyboardlayouts.cpp \
      --replace-fail /usr/share/locale ${xkeyboard_config}/share/locale
  '';

  strictDeps = true;

  nativeBuildInputs = [
    cmake
    ninja
    pkg-config
    shaderc
    wayland-scanner
    python3
    qt6.qttools
  ];

  buildInputs = [
    wlroots_0_20
    wayland
    wayland-protocols
    libxkbcommon
    pixman
    libinput
    libdrm
    libgbm
    vulkan-loader
    vulkan-headers
    freetype
    harfbuzz
    fontconfig
    librsvg
    cairo
    libxcb
    pam
    polkit
    glib
    systemd
    pipewire
    wireplumber
    python3
  ]
  ++ qtModules;

  # Qt's wrappers would rename the programs to .vela-shell-wrapped, and the
  # daemons recognize Vela's own by the path of their executable
  # (common/caller). A qt.conf next to them tells Qt the same, and the apps
  # that Vela starts don't inherit its variables.
  dontWrapQtApps = true;

  cmakeFlags = [
    (lib.cmakeBool "VELA_BUILD_TOOLS" false)
    (lib.cmakeBool "VELA_BUILD_TREE_PATHS" false)
    # The store is read-only: the system's configuration updates Vela.
    (lib.cmakeBool "VELA_BUILD_UPDATER" false)
    (lib.cmakeFeature "VELA_INSTALL_SYSCONFDIR" "${placeholder "out"}/etc")
    (lib.cmakeFeature "VELA_PACKAGE_COMMIT" (if velaCommit == null then "unknown" else velaCommit))
  ];

  postInstall = ''
    for directory in "$out/bin" "$out/libexec"; do
      cat > "$directory/qt.conf" <<EOF
    [Paths]
    Prefix=${qtRuntime}
    Plugins=${qt6.qtbase.qtPluginPrefix}
    QmlImports=${qt6.qtbase.qtQmlPrefix}
    EOF
    done
  '';

  # The apps find Qt's plugins and QML modules, and keep their own path.
  doInstallCheck = true;
  installCheckPhase = ''
    runHook preInstallCheck

    export HOME=$(mktemp -d) XDG_RUNTIME_DIR=$(mktemp -d)
    # Qt's offscreen QPA cannot create VkSurfaceKHR. Exercise the
    # installed applications on Xvfb with Mesa's CPU Vulkan driver.
    export FONTCONFIG_FILE="$PWD/fonts.conf"
    cat > "$FONTCONFIG_FILE" <<EOF
    <fontconfig>
      <dir>${dejavu_fonts}/share/fonts</dir>
      <cachedir>$HOME/cache</cachedir>
    </fontconfig>
    EOF
    for icd in ${mesa}/share/vulkan/icd.d/lvp_icd*.json; do
      test -f "$icd"
      export VK_DRIVER_FILES="$icd"
    done
    ${xvfb-run}/bin/xvfb-run -a bash ${./check-vulkan.sh} "$out"

    runHook postInstallCheck
  '';

  passthru.providedSessions = [ "vela" ];

  meta = {
    description = "Modern, fluid and sharp desktop environment for Wayland";
    homepage = "https://github.com/vela-desktop/vela";
    license = lib.licenses.gpl3Plus;
    platforms = [ "x86_64-linux" ];
  };
}
