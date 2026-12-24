# Vela on NixOS

> **Status:** experimental, `main` only, `x86_64-linux` only. The flake builds
> Vela and runs it in a window. The NixOS module, for a full session chosen at
> login, is still to come ([#475](https://github.com/vela-desktop/vela/issues/475)).

## Try it in a window

On NixOS, from a terminal of any Wayland session:

```sh
nix run github:vela-desktop/vela
```

If Nix says that flakes are disabled, add
`--extra-experimental-features 'nix-command flakes'` after `nix`.

Vela is compiled on your computer, because there is no binary cache yet. It
opens with a temporary home and its own session bus, so it leaves your settings
alone. It isn't a sandbox: volume, network, Restart and Shut down act on your
computer. The host session keeps the Super key, so use the
[Alt shortcuts](shortcuts.md).

To stop it, press Ctrl+C in the terminal or choose **Sign out** in the Start
menu: this also deletes the temporary home. Closing the window alone leaves
Vela running without one.

To try a specific commit, or to go back to an earlier one:

```sh
nix run github:vela-desktop/vela/COMMIT
```

Nothing is installed: `nix-collect-garbage` frees the space afterwards.

## Requirements and limits

- **NixOS.** On other distributions Nix's Vulkan loader doesn't find the
  graphics driver, which NixOS puts in `/run/opengl-driver`. Use
  [`vela-update`](installation.md) or build from source there.
- **A Vulkan 1.4 GPU**, as everywhere else ([hardware](hardware.md)). A virtual
  machine needs [Venus](virtual-machines.md); software rendering isn't enough.
- **No session yet.** The package has the session's files, but installing it
  doesn't set up login, PAM for the lock screen, portals or password managers.
  Don't use it as your desktop before the module exists.
- **No updater.** The Nix store is read-only, so the package is built with
  `VELA_BUILD_UPDATER=OFF` and Settings says that the system updates Vela.

## Supported channels

`nixos-unstable` and the latest stable release, now `nixos-26.11`. When a new
stable release comes out it replaces the previous one. An older release may lack
the versions of wlroots, Qt or Python that Vela needs.

`flake.lock` pins the `nixos-unstable` revision that `nix run` uses. A flake
that takes Vela as an input should build it with its own nixpkgs, so that Qt and
Mesa match the rest of the system:

```nix
inputs.vela.url = "github:vela-desktop/vela";
inputs.vela.inputs.nixpkgs.follows = "nixpkgs";
```

## How the package is made

- [`flake.nix`](../flake.nix) has the outputs: `vela` (the default package),
  `nested` (what `nix run` starts), the formatter and the checks.
- [`packaging/nix/package.nix`](../packaging/nix/package.nix) is the only
  definition of the package, for both channels. The version comes from
  `packaging/versions.conf`, followed by the commit.
- **No Qt wrappers.** nixpkgs normally renames each Qt program to
  `.name-wrapped` and starts it through a wrapper that sets variables. Vela
  recognizes its own programs by the path of their executable, and the apps it
  starts would inherit those variables. A `qt.conf` next to the programs tells Qt
  where its plugins and QML modules are instead. The build starts Settings and
  Files to check it.
- [`packaging/nix/nested.nix`](../packaging/nix/nested.nix) runs the installed
  programs through `scripts/private-session.py`, like
  [`run-nested.sh`](development.md#run-vela-nested).

The [Nix workflow](../.github/workflows/nix.yml) builds the package on both
channels, at pinned revisions so that a change in nixpkgs doesn't fail an
unrelated pull request. CI has no GPU: it doesn't show that Vela starts. To
update the pins, run `nix flake update` and change the 26.11 revision in the
workflow, then try `nix run` on a real GPU.

To check a change locally with Nix installed:

```sh
nix flake check -L
nix flake check -L --override-input nixpkgs github:NixOS/nixpkgs/nixos-26.11
nix fmt
```
