# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# Experimental Nix package of Vela (docs/nixos.md).
{
  description = "Vela, a modern, fluid and sharp desktop environment for Wayland";

  # For development, CI and `nix run`. Systems that install Vela build it with
  # their own nixpkgs (`inputs.vela.inputs.nixpkgs.follows`).
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable";

  outputs =
    { self, nixpkgs }:
    let
      system = "x86_64-linux";
      pkgs = nixpkgs.legacyPackages.${system};
      velaCommit = self.rev or self.dirtyRev or null;
      vela = pkgs.callPackage ./packaging/nix/package.nix { inherit velaCommit; };
      nested = pkgs.callPackage ./packaging/nix/nested.nix { inherit vela; };
    in
    {
      packages.${system} = {
        default = vela;
        inherit vela nested;
      };

      # nix run: Vela in a window of the current Wayland session.
      apps.${system}.default = {
        type = "app";
        program = "${nested}/bin/vela-nested";
        meta.description = "Vela in a window of the current Wayland session";
      };

      # Vela as a session of the login screen, built with the system's nixpkgs.
      nixosModules.default =
        { lib, pkgs, ... }:
        {
          imports = [ ./packaging/nix/module.nix ];
          services.desktopManager.vela.package = lib.mkDefault (
            pkgs.callPackage ./packaging/nix/package.nix { inherit velaCommit; }
          );
        };

      # nix develop: what CMake needs, with the tools and the tests.
      devShells.${system}.default = pkgs.mkShell {
        inputsFrom = [ vela ];
        packages = with pkgs; [
          clang-tools
          gtest
          zlib
        ];
      };

      formatter.${system} = pkgs.nixfmt;

      checks.${system} = {
        inherit vela nested;
        nixos = pkgs.testers.runNixOSTest (import ./packaging/nix/test.nix self.nixosModules.default);
        # Only evaluated: options that other modules define too.
        nixos-options = import ./packaging/nix/options-test.nix {
          inherit nixpkgs system;
          vela = self.nixosModules.default;
        };
      };
    };
}
