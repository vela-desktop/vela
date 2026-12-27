# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The NixOS module: Vela as a session of the login screen (docs/nixos.md).
{
  config,
  lib,
  pkgs,
  ...
}:

let
  cfg = config.services.desktopManager.vela;
  wlr = config.xdg.portal.wlr;
  portal = "${pkgs.xdg-desktop-portal-wlr}/libexec/xdg-desktop-portal-wlr";

  # nixpkgs' xdg-desktop-portal-wlr reads no configuration from /etc. Its
  # service is one for every desktop: Vela's source chooser in Vela, what
  # xdg.portal.wlr asks for elsewhere.
  portalLauncher = pkgs.writeShellScript "xdg-desktop-portal-wlr" ''
    case ":''${XDG_CURRENT_DESKTOP:-}:" in
      *:Vela:*)
        # The user's own configuration comes first, as the portal would do.
        for name in ''${XDG_CURRENT_DESKTOP//:/ } config; do
          if [ -e "''${XDG_CONFIG_HOME:-$HOME/.config}/xdg-desktop-portal-wlr/$name" ]; then
            exec ${portal}
          fi
        done
        exec ${portal} --config=${cfg.package}/etc/xdg/xdg-desktop-portal-wlr/Vela
        ;;
      ${lib.optionalString wlr.enable ''
        *)
          exec ${portal} --config=${
            (pkgs.formats.ini { }).generate "xdg-desktop-portal-wlr.ini" wlr.settings
          }
          ;;
      ''}
    esac
    exec ${portal}
  '';
in
{
  options.services.desktopManager.vela = {
    enable = lib.mkEnableOption "Vela, a desktop environment for Wayland (experimental)";

    package = lib.mkOption {
      type = lib.types.package;
      default = pkgs.callPackage ./package.nix { };
      defaultText = lib.literalExpression "Vela, built with this system's nixpkgs";
      description = "The Vela package.";
    };
  };

  config = lib.mkIf cfg.enable {
    services.displayManager.sessionPackages = [ cfg.package ];
    services.graphical-desktop.enable = true;
    systemd.packages = [ cfg.package ];

    environment.systemPackages = [
      cfg.package
    ]
    ++ (with pkgs; [
      # What Vela's packages for other distributions depend on.
      hicolor-icon-theme
      kdePackages.breeze-icons
      kdePackages.konsole
      xdg-terminal-exec
      # Programs that Vela runs: gsettings, notify-send and bsdtar.
      glib
      libnotify
      libarchive
    ]);
    environment.pathsToLink = [ "/share/vela" ];
    # gsettings finds no schemas in the system's profile.
    environment.sessionVariables.XDG_DATA_DIRS = [
      (pkgs.glib.getSchemaDataDirPath pkgs.gsettings-desktop-schemas)
    ];

    # The lock screen checks the login password. Without fingerprints, faces,
    # smart cards and security keys, which would come first and keep it waiting.
    security.pam.services.vela-lock = {
      allowNullPassword = true;
      fprintAuth = lib.mkDefault false;
      howdy.enable = lib.mkDefault false;
      p11Auth = lib.mkDefault false;
      u2f.enable = lib.mkDefault false;
    };
    security.polkit.enable = true;
    security.rtkit.enable = lib.mkDefault true;

    programs.dconf.enable = lib.mkDefault true;
    programs.xwayland.enable = lib.mkDefault true;

    xdg.portal = {
      enable = true;
      extraPortals = [
        cfg.package
        pkgs.xdg-desktop-portal-gtk
        pkgs.xdg-desktop-portal-wlr
      ];
      configPackages = [ cfg.package ];
    };
    systemd.user.services.xdg-desktop-portal-wlr.serviceConfig.ExecStart = lib.mkForce [
      "" # replaces the package's
      "${portalLauncher}"
    ];

    # Settings' and the shell's services.
    hardware.bluetooth.enable = lib.mkDefault true;
    networking.networkmanager.enable = lib.mkDefault true;
    services.power-profiles-daemon.enable = lib.mkIf (
      !config.services.auto-cpufreq.enable && !config.services.tlp.enable && !config.services.tuned.enable
    ) (lib.mkDefault true);
    # Stronger than the default of NixOS's minimal profile, which is false.
    services.udisks2.enable = lib.mkOverride 900 true;
    services.upower.enable = lib.mkDefault true;

    # The brightness of external monitors, for the user of the active session.
    services.udev.packages = [ cfg.package ];
    boot.kernelModules = [ "i2c-dev" ];

    # A password manager, unless the system already has one (Plasma: KWallet).
    # Only a definition of true: other desktops' modules define it too.
    services.gnome.gnome-keyring.enable = lib.mkIf (
      !config.services.desktopManager.plasma6.enable && !config.services.oo7.enable
    ) (lib.mkDefault true);

    # Whose password prompts stay in front (docs/security-model.md, "System
    # prompts"): only packages that this configuration installs.
    environment.etc."vela/system-prompts".text =
      lib.concatMapStrings (package: "${lib.getBin package}\n")
        (
          lib.optional config.services.gnome.gnome-keyring.enable pkgs.gcr_3
          ++ lib.optional (
            config.services.desktopManager.plasma6.enable || config.security.pam.services.login.kwallet.enable
          ) pkgs.kdePackages.kwallet
          ++ lib.optional (
            config.programs.gnupg.agent.enable && config.programs.gnupg.agent.pinentryPackage != null
          ) config.programs.gnupg.agent.pinentryPackage
        );
  };
}
