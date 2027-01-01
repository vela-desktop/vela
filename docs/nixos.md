# Vela on NixOS

> **Status:** experimental, `main` only, `x86_64-linux` only. The flake runs
> Vela in a window, and its NixOS module installs it as a session of the login
> screen. Progress is in [#475](https://github.com/vela-desktop/vela/issues/475).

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

## Install the session

These steps are for a configuration that is a flake. Add Vela to its inputs and
enable the module:

```nix
{
  inputs.nixpkgs.url = "github:NixOS/nixpkgs/nixos-unstable"; # or nixos-26.11
  inputs.vela.url = "github:vela-desktop/vela";
  inputs.vela.inputs.nixpkgs.follows = "nixpkgs";

  outputs = { nixpkgs, vela, ... }: {
    nixosConfigurations.HOSTNAME = nixpkgs.lib.nixosSystem {
      modules = [
        ./configuration.nix
        vela.nixosModules.default
        { services.desktopManager.vela.enable = true; }
      ];
    };
  };
}
```

Then run `sudo nixos-rebuild switch --flake .#HOSTNAME`, log out and choose Vela
on the login screen. The module doesn't choose the login screen: if you have
none, enable one, such as `services.displayManager.sddm` with
`wayland.enable = true`. Other desktops can stay installed. To make Vela the
default, set `services.displayManager.defaultSession = "vela"`.

**Update:** run `nix flake update vela`, then
`sudo nixos-rebuild switch --flake .#HOSTNAME` again, and log out and back in.
Until then the session is still the old version while newly opened Vela apps are
the new one, and some controls may not work.

**Go back:** `sudo nixos-rebuild switch --rollback`, or choose an earlier
generation in the boot menu. To stay on one commit, use
`github:vela-desktop/vela/COMMIT` as the input's URL.

**Remove:** delete the module and its input and rebuild. Your settings stay in
`~/.config/vela`.

### What the module sets up

Besides the session, its user services and PAM for the lock screen, it turns on
what Vela's own controls use: polkit, the [Vela](desktop-portals.md), GTK and wlr portals, PipeWire's
real-time priority, Xwayland, NetworkManager, Bluetooth, UPower, UDisks, power
profiles (unless TLP, TuneD or auto-cpufreq is enabled) and access to external
monitors' brightness for the user at the computer. Most are defaults: your
configuration can turn them off, for example with
`hardware.bluetooth.enable = false`.

- **Password manager.** With Plasma installed Vela uses KWallet. Otherwise the
  module enables GNOME Keyring, unless you enabled oo7. When both families are
  installed Vela asks which one to use, as on other distributions.
- **The lock screen** asks for the login password. Fingerprint, face, smart card
  and security key are off there, because PAM would wait for them before the
  password. To try a fingerprint, set
  `security.pam.services.vela-lock.fprintAuth = true`. Changes you made to the
  `login` PAM service don't apply to the lock screen.
- **`pkexec`** isn't available unless you set
  `security.polkit.enablePkexecWrapper = true`: it's NixOS's default. Other
  administrator prompts work.

## Requirements and limits

- **NixOS.** On other distributions Nix's Vulkan loader doesn't find the
  graphics driver, which NixOS puts in `/run/opengl-driver`. Use
  [`vela-update`](installation.md) or build from source there.
- **Vulkan 1.4** and a [compatible driver](hardware.md). For virtual machines
  see [Venus and Mesa Lavapipe](virtual-machines.md). The Lavapipe session
  path on `main` (0.3) has yet to be verified on NixOS.
- **The package alone isn't a session.** Adding it to `environment.systemPackages`
  doesn't set up login, PAM for the lock screen, portals or password managers.
  Use the module.
- **No updater.** The Nix store is read-only, so the package is built with
  `VELA_BUILD_UPDATER=OFF` and Settings says that the system updates Vela.

## Supported channels

`nixos-unstable` and the latest stable release, now `nixos-26.11`. When a new
stable release comes out it replaces the previous one. An older release may lack
the versions of wlroots, Qt or Python that Vela needs.

`flake.lock` pins the `nixos-unstable` revision that `nix run` uses. The module
builds Vela with your system's nixpkgs instead, so that Qt and Mesa match the
rest of the system. A flake that uses the package without the module needs
`inputs.vela.inputs.nixpkgs.follows = "nixpkgs"` for the same result.

## How the package is made

- [`flake.nix`](../flake.nix) has the outputs: `vela` (the default package),
  `nested` (what `nix run` starts), the module, the development shell, the
  formatter and the checks.
- [`packaging/nix/package.nix`](../packaging/nix/package.nix) is the only
  definition of the package, for both channels. The version comes from
  `packaging/versions.conf`, followed by the commit.
- **No Qt wrappers.** nixpkgs normally renames each Qt program to
  `.name-wrapped` and starts it through a wrapper that sets variables. Vela
  recognizes its own programs by the path of their executable, and the apps it
  starts would inherit those variables. A `qt.conf` next to the programs tells Qt
  where its plugins and QML modules are instead. The install check runs
  Settings and Files on a private Xvfb display with Mesa's CPU Vulkan driver
  and verifies both the executable paths and the Vulkan scene graphs.
- [`packaging/nix/nested.nix`](../packaging/nix/nested.nix) runs the installed
  programs through `scripts/private-session.py`, like
  [`run-nested.sh`](development.md#run-vela-nested).

## How the module works

[`packaging/nix/module.nix`](../packaging/nix/module.nix) uses NixOS's options
where they exist. These parts are specific to Vela:

- **Screen sharing.** nixpkgs' `xdg-desktop-portal-wlr` doesn't read `/etc`, and
  one user service starts it for every desktop. The module replaces its command
  with a launcher: in Vela it passes Vela's configuration, with the source
  chooser, unless you have your own in `~/.config/xdg-desktop-portal-wlr`. In
  other desktops it follows `xdg.portal.wlr`.
- **Programs outside `/usr`.** Vela looks for the password managers in
  `/run/current-system/sw` and `/run/wrappers` too, and recognizes programs that
  nixpkgs renamed to `.name-wrapped`.
- **System prompts.** On NixOS any program is in `/nix/store`, so its path alone
  proves nothing. The module lists the packages whose password prompts Vela keeps
  in front in `/etc/vela/system-prompts`
  ([security model](security-model.md#system-prompts)).

## Development and checks

`nix develop` opens a shell with what CMake and the tests need. Then follow
[development](development.md). A few tests fail there because they use fixed
paths that NixOS doesn't have, such as `/bin/cat` or `/usr/bin/python3`.

To check a change locally with Nix installed:

```sh
nix flake check -L
nix flake check -L --override-input nixpkgs github:NixOS/nixpkgs/nixos-26.11
nix fmt
```

[`packaging/nix/test.nix`](../packaging/nix/test.nix) installs the module in two
virtual machines, one of them next to Plasma, and checks the login screen's
entry, the user services, logout, the portals, the lock screen's password and
the password managers. It needs `/dev/kvm`.
[`packaging/nix/options-test.nix`](../packaging/nix/options-test.nix) only
evaluates Vela next to other desktops and power managers, to find options that
conflict.

The [Nix workflow](../.github/workflows/nix.yml) does the same on both channels,
at pinned revisions so that a change in nixpkgs doesn't fail an unrelated pull
request. Every week it uses the newest revisions instead. CI has no GPU: it
doesn't show that Vela starts. To update the pins, run `nix flake update` and
change the 26.11 revision in the workflow, then try the session on a real GPU.

On 0.3.0, a successful push to `main` can seed a separate [CI dependency
cache](../scripts/ci/nix-cache.sh) for each pinned channel. The lockfile,
workflow and export script select the archive. Nix selects small roots
signed by `cache.nixos.org` and includes their dependencies up to 240 MiB
of NAR data, with a final directory limit of 256 MiB. Imports use Nix's
signature and content checks. A failed import falls back to the usual
substituters. Runs against moving revisions bypass the cache.

Up to four independent derivations can build concurrently. The package,
install checks and VM tests still run in a fresh container. Caching the
entire store would compete with compiler caches and could reuse test results.
In two local unstable runs with the Nix 2.36.1 image, the 90 MiB archive
reduced downloads from 1,424 to 1,019. The same 389 derivations built and
both VMs passed. Check transfer times separately on GitHub Actions.
