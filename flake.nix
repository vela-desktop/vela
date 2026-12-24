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
      vela = pkgs.callPackage ./packaging/nix/package.nix {
        commit = self.rev or self.dirtyRev or null;
      };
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

      formatter.${system} = pkgs.nixfmt;

      checks.${system} = { inherit vela nested; };
    };
}
