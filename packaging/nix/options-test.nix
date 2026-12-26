# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The NixOS module next to modules that define the same options. It evaluates
# each configuration, with NixOS's assertions, and builds none of them.
{
  nixpkgs,
  system,
  vela,
}:

let
  inherit (nixpkgs) lib;
  configurations = {
    minimal = "${nixpkgs}/nixos/modules/profiles/minimal.nix";
    cosmic = {
      services.desktopManager.cosmic.enable = true;
      services.auto-cpufreq.enable = true;
    };
    cosmic-plasma = {
      services.desktopManager.cosmic.enable = true;
      services.desktopManager.plasma6.enable = true;
    };
    gnome-oo7 = {
      services.desktopManager.gnome.enable = true;
      services.oo7.enable = true;
    };
    niri-tlp = {
      programs.niri.enable = true;
      services.tlp.enable = true;
    };
    sway-tuned = {
      programs.sway.enable = true;
      services.tuned.enable = true;
    };
  };
  evaluate =
    configuration:
    (lib.nixosSystem {
      modules = [
        vela
        configuration
        {
          services.desktopManager.vela.enable = true;
          nixpkgs.hostPlatform = system;
          boot.loader.grub.enable = false;
          fileSystems."/" = {
            device = "none";
            fsType = "tmpfs";
          };
          system.stateVersion = lib.trivial.release;
        }
      ];
    }).config.system.build.toplevel.drvPath;
in
nixpkgs.legacyPackages.${system}.writeText "vela-nixos-options" (
  lib.concatMapAttrsStringSep "\n" (
    name: configuration: "${name} ${builtins.unsafeDiscardStringContext (evaluate configuration)}"
  ) configurations
)
