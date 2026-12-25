# Installing and updating Vela

Vela is beta software. Keep a working desktop or TTY available, and review
the [hardware coverage](hardware.md) before using a full session.

Vela requires Python 3.13 or newer, Linux 6.5 or later ([why](security-model.md#privileged-protocols)), a Vulkan 1.4 GPU and a working PipeWire/WirePlumber audio stack.
`vela-update` installs it on Arch, Fedora 44/45 and Ubuntu 26.10 as a native
package, on one of two [channels](release-channels.md):

| Channel | Package | What it installs |
|---|---|---|
| **Beta** (recommended) | `vela` | The newest numbered [release](https://github.com/vela-desktop/vela/releases): a prebuilt package, verified with Cosign against its signed provenance before installing. Never built locally. |
| Experimental | `vela-git` | A development commit (`main`, or a branch or commit you choose), built locally; on Arch and Fedora it can instead use that commit's signed CI package through an authenticated GitHub CLI. |

Run `vela-update --channel beta` for Beta; without `--channel`, the first
installation is Experimental. Afterwards the installed package picks the
channel, and Settings → System → Updates can switch it.

The Beta needs **Cosign** on every distribution: installation stops if it
is missing, rather than trusting an unverified binary.

After installing, sign out, choose **Vela** from the session menu on the
login screen, and sign back in.

## Arch Linux, CachyOS, EndeavourOS

Install `git`, `curl`, `base-devel` and `cosign` (GitHub CLI is not required):

```sh
sudo pacman -S --needed git curl base-devel cosign
git clone https://github.com/vela-desktop/vela.git
sh vela/packaging/vela-update --channel beta
```

**`vela-update` also handles the first installation**; you do not need to build Vela
or install a package separately. Beta downloads the release's `vela` package
and verifies its SHA-256 checksum **and signed build provenance** before
installing it with pacman.

Experimental (`sh vela/packaging/vela-update`) installs `vela-git`. On first
run it reuses Git objects from the checkout instead of downloading the full
repository twice. It can use a temporary, attested CI artifact for the
selected commit through an authenticated [GitHub CLI](https://cli.github.com/),
verified the same way; otherwise it builds the native package locally.

Once installed, use **`vela-update`** to install updates.

### Optional benchmark suite

On Arch Linux and CachyOS, `vela-bench` lets you measure an installed
Vela or Plasma desktop without keeping a checkout. The package includes
the runner and all 11 native tools. Install the desktop separately.
`vela-update` manages only the desktop.

To build the [package](../packaging/arch/vela-bench/PKGBUILD) at the exact
commit of a trusted checkout, run these commands as a regular user from
the repository root. Without `VELA_GIT_URL`, `makepkg` fetches the latest
upstream commit.

```sh
cd packaging/arch/vela-bench
VELA_GIT_URL="file://$(git rev-parse --show-toplevel)#commit=$(git rev-parse HEAD)" makepkg -si
```

If you already have a package, use `sudo pacman -U FILE`, replacing `FILE`
with its `.pkg.tar.zst` path. The [Build workflow](../.github/workflows/build.yml)
keeps an unsigned `vela-bench` test artifact for 14 days. Only install
packages from sources you trust. Setup runs their code as root.

Preview setup and all five benchmark families without changing the machine.
This example selects one repetition on Vela. Use `--target plasma` for
Plasma or omit `--target` to include all supported installed desktops.

```sh
vela-bench setup --dry-run
vela-bench run-all --dry-run --target vela --fast
```

Check the [benchmark requirements](../benchmarks/README.md), also in
`/usr/share/doc/vela-bench/README.md`. Controlled runs need a supported
Wayland greeter, a performance profile through `powerprofilesctl` and
hardware brightness control (such as `ddcutil` for external displays).
The [operator guide](../benchmarks/suite.md) is also installed as
`/usr/share/doc/vela-bench/suite.md`.

Run `sudo vela-bench setup` once to create the locked `vela-benchmark`
account, PAM configuration and systemd units. This step is separate from
package installation and finds the packaged tools automatically.

Sign out of all personal graphical sessions and log in on a local TTY.
From a writable directory, start the run and review the prompt before
confirming. The benchmark takes control of input and temporarily changes
display settings, brightness and the power profile.

```sh
sudo vela-bench run-all --target vela --fast
```

Omit `--fast` for three repetitions. To stop the campaign from another
console, run `sudo vela-bench cancel RUN_ID` with the displayed ID.
If restoration fails, run `sudo vela-bench recover` from the TTY before
continuing. After export the CLI prints the path to `report.html` under
`benchmark-results/`.
Keep the same suite revision for comparisons. Finish or recover a campaign
before upgrading the package. Status, cancellation and resume require the
matching launcher. After upgrading, run `sudo vela-bench setup --update`
before starting a new campaign.

If you ran setup, remove its resources before removing the package.
Exported reports and recorded evidence are retained.

```sh
sudo vela-bench uninstall && sudo pacman -R vela-bench
```

## Fedora 44 and 45

Fedora 44 and 45 (x86_64) have distinct native Beta `vela` and Experimental
`vela-git` RPMs. RPMs are not supported on other Fedora releases or DNF-based
derivatives. The same updater installs Vela and handles subsequent updates
through DNF.

**Fedora 45 Beta releases:** Installing or rolling back to a Beta release on
Fedora 45 requires that release to publish a Fedora 45 RPM and its
`SHA256SUMS-fedora-45` manifest. Fedora 45 packages are published from
`v0.1.2` onward (including the current `v0.2.0` Beta); `v0.1.0` and `v0.1.1`
have none, so `vela-update` cannot install them or roll back to them on
Fedora 45. Never substitute a Fedora 44 RPM.

**Fedora verification prerequisite:** Fedora 44 does not currently ship
`cosign` in its default repositories. Install the official upstream Cosign RPM
first; the Beta needs it, and Experimental needs it to use precompiled RPMs:

```sh
version=$(curl -fsSL https://api.github.com/repos/sigstore/cosign/releases/latest |
    python3 -c 'import json,sys; print(json.load(sys.stdin)["tag_name"].removeprefix("v"))')
curl -fL -o cosign.rpm "https://github.com/sigstore/cosign/releases/download/v${version}/cosign-${version}-1.x86_64.rpm"
sudo dnf install ./cosign.rpm
rm cosign.rpm
```

Only obtain Cosign from the official Sigstore release. This HTTPS bootstrap
assumes the upstream Cosign distribution is trustworthy; it is not independently
authenticated by Vela. Then install Vela:

```sh
sudo dnf install git curl rpm-build dnf5-plugins
git clone https://github.com/vela-desktop/vela.git
sh vela/packaging/vela-update --channel beta
```

No `gh` installation or GitHub login is needed for Beta releases. If Cosign
is missing or verification fails, Beta stops without installing anything;
Experimental builds the selected source commit locally instead of trusting an
unsigned binary.

For Experimental, the updater can use the signed CI RPM for the exact selected
commit through an authenticated GitHub CLI, and verifies both its checksum and
signed GitHub build provenance. If no trusted RPM exists, it builds one from
that commit with `rpmbuild` and installs it with DNF. On Fedora, `--build` also installs build dependencies with
`dnf builddep`. An existing Arch package is **never** installed on Fedora.
Use `vela-update --check` to inspect changes without installing.

The RPM requires Git, DNF5, RPM and `flock` (from util-linux), even when
installed directly without following the bootstrap commands above. It recommends
`curl` for signed binary downloads, plus `rpm-build` and
`dnf5-plugins` for the local build fallback. If weak dependencies were
disabled during installation, install those optional tools before using their
respective updater modes. Cosign is installed separately (see above).

The RPM also requires `bsdtar` on `main` (`0.3.0`, Fedora 44 and 45 `vela` and
`vela-git` packages). Files (`vela-files`) invokes `bsdtar` for Compress and
Extract All ([`explorer/src/fileops.cpp`](../explorer/src/fileops.cpp)), and
Fedora ships the CLI in its own `bsdtar` package rather than with `libarchive`.
Making it a weak dependency (`Recommends`) would break archive actions when
weak dependencies are disabled, while linking `libarchive` directly was
deferred to keep archive work isolated in the existing subprocess path.
Verification: the Fedora 44 and 45 `fedora-package-smoke` CI jobs install the
built RPM in fresh Fedora containers via DNF; the `explorer` CTest suite skips
archive cases when `bsdtar` is absent
([`explorer/tests/transfers.cpp`](../explorer/tests/transfers.cpp)), so manual
Compress and Extract All checks on a clean Fedora 45 installation remain to be
confirmed on-system before release.

Fedora RPMs are built and installation-tested in separate Fedora 44 and 45
containers before release. Vela verifies downloaded packages' Sigstore provenance
before passing local RPMs to DNF; this is not an OpenPGP RPM signature. Vela's
RPMs do not currently have OpenPGP signatures. DNF disables `localpkg_gpgcheck`
by default, but enabling it rejects these unsigned Beta RPMs, so that policy
is not supported for Vela Beta installation or updates. Vela does not bypass
DNF's signature policy. Actual Wayland logins on physical GPUs still require
manual testing. Fedora's immutable/ostree-based variants are not supported by
this DNF-based installer.

Once installed, use **`vela-update`** on either distribution to install
updates.

### After upgrading Fedora 44 to Fedora 45

An updater installed from an older Fedora 44 RPM may reject Fedora 45 before
it can download a replacement. Get a **fresh Vela checkout** for the
Fedora 45 updater and its Beta helper.

```sh
git clone https://github.com/vela-desktop/vela.git vela-fedora-45
```

Then run only the command for your installed package.

**Beta (`vela`)**, which installs the current Beta (`v0.2.0` or later;
Fedora 45 RPMs are available from `v0.1.2` onward):

```sh
sh vela-fedora-45/packaging/vela-update --channel beta
```

**Experimental (`vela-git`):**

```sh
sh vela-fedora-45/packaging/vela-update --channel experimental
```

## Ubuntu 26.10

Ubuntu **26.10** has a Beta `vela` DEB and an Experimental, **locally built**
`vela-git` DEB. Enable the **universe** repository first. Other Ubuntu
releases are not supported, and Ubuntu support is newer and less tested than
Arch and Fedora. Keep a working desktop or TTY available.

For Beta, install Cosign first (Ubuntu 26.10 has it in universe), then
bootstrap from a trusted Vela checkout:

```sh
sudo apt update
sudo apt install git ca-certificates sudo cosign
git clone https://github.com/vela-desktop/vela.git
sh vela/packaging/vela-update --channel beta
```

Beta downloads the release's DEB, verifies its checksum and signed
provenance, and installs it with APT.

The Experimental DEB and Beta packages starting with `v0.2.1` require
`libarchive-tools`. It provides `bsdtar` for Compress and Extract All
even when APT skips recommendations.

Both the Beta `v0.2.0` and Experimental DEBs require `xdg-desktop-portal-wlr`
and recommend `xdg-desktop-portal` and `xdg-desktop-portal-gtk`, so file
choosers in sandboxed apps, screenshots and screen sharing work after a
normal installation. Install them manually only if APT skips recommendations
(or when still on Beta `0.1.0–0.1.2`):

```sh
sudo apt install xdg-desktop-portal xdg-desktop-portal-gtk xdg-desktop-portal-wlr
```

Experimental (`sh vela/packaging/vela-update`) installs the Ubuntu build
dependencies through APT, compiles the exact selected Git revision with
CMake/CPack, and installs a native DEB.
The DEB contains `/usr/bin/vela-update` for subsequent updates. Run
`vela-update --check` to inspect pending changes, `vela-update --force` to
rebuild and reinstall the default branch, or `vela-update --commit SHA` to
downgrade. Use `vela-update --force --commit SHA` to reinstall a specific commit.
Commits older than the revision-stamping support cannot be installed
through this updater unless they produce a correctly stamped DEB.

**On Ubuntu, Experimental never downloads CI preview binaries.** Even
`vela-update --download` builds locally. Those artifacts lack the release
provenance used by Arch/Fedora and Beta; do not install them as trusted
packages. `--build` explicitly opts into the
same local build path.

Build dependencies come from the selected revision's
`packaging/ubuntu/build-depends`. The updater runs `apt-get` for dependencies
only when one is missing. To return to an earlier revision, use
`vela-update --channel experimental --commit SHA --force`. If a
previous package transaction left dpkg incomplete, first run
`sudo dpkg --configure -a`, then retry the update.

CI also publishes **unsigned experimental preview packages** for manual
testing. Its build includes development tools; updater builds omit them.
See [development.md](development.md#distribution-dependencies) for the
manual source build and prerequisites. CI checks compilation, DEB metadata,
installed entry points, dependency resolution, and removal in a fresh
Ubuntu 26.10 container. **That does not prove a graphical session works.**
Real GPU/DRM, portal, audio, polkit and display-manager testing is still
required. Do not install these packages on other Ubuntu releases.

## Bluetooth

Bluetooth needs only **BlueZ**, with its service running. Vela pairs,
connects and answers devices itself ([Bluetooth](bluetooth.md)): BlueDevil,
blueman or GNOME's Bluetooth panel are not needed.

| Distribution | BlueZ |
|---|---|
| Arch Linux and derivatives | `bluez` is an optional dependency: `sudo pacman -S --needed bluez` |
| Fedora 44/45 | `bluez` is a weak dependency, installed unless weak dependencies are disabled |
| Ubuntu 26.10 | `bluez` is recommended, installed unless recommends are disabled |

Then turn the service on once: `sudo systemctl enable --now bluetooth`.

Vela's daemon, `vela-bluetooth`, starts with the session (in `/usr/lib/vela`
on Arch, `/usr/libexec/vela` on Fedora and Ubuntu). It shares BlueZ with other desktops on
the same machine: while you are in another session, that desktop answers
its devices, and Vela changes nothing.

## Updating from the desktop

**Settings > System > Updates** shows whether an update is available, what's
new (Beta's release notes, or Experimental's commits) and the update channel.
Automatic checks run daily by default, skip metered connections and notify
you when an update is available. You can turn these checks on or off, choose
an interval of 6, 12, 24 or 48 hours or one week, and see when the next
automatic check is due. (Users still on `0.1.0–0.1.2` need the
[one-time manual update step](release-channels.md#updating-older-beta-installations)
to reach `v0.2.0`.)

**Install now** runs `vela-update` in a terminal, where the package manager
asks for your password and the build stays readable. The updater also shows
the packaging recipe for the selected release or commit; if it opens in
`less`, press `q` to continue. Updates started by hand in a terminal
show on the page too. The terminal is the one chosen in Settings > Apps >
Default apps, else the default of `xdg-terminal-exec` (a dependency of the
package). After an update,
sign out and in again to use the new version: the page and a notification say
so. The design is in [Updates](updates.md).

## Updating, selecting revisions, and rollback

Repository downloads use public HTTPS and need no GitHub account or SSH keys.
Saved GitHub SSH URLs and cached mirrors from older versions are migrated to
HTTPS automatically. `--source` can still select a local Git copy.

On Beta, `vela-update` installs the newest release, `vela-update --check`
only checks, `--force` reinstalls it, and `--tag=v0.x.y` goes back to an
older release (a newer installed Beta is never downgraded without it).
The other options are Experimental's:

```sh
vela-update                 # update if something new is available
vela-update --check         # only check, and list the changes
vela-update --download      # download a verified CI package if available, or build
vela-update --build         # always build locally
vela-update --jobs 2        # build locally with at most 2 parallel compile jobs
vela-update --branch YOUR_TEST_BRANCH --download  # replace with an existing branch
vela-update --commit abc1234 --download    # test an exact commit
```

`--branch` and `--commit` apply only to that invocation and cannot be combined.
The next plain `vela-update` returns to the repository's default branch (`main`
on GitHub), including when this means installing an older version. Commit SHAs
may be full or abbreviated, provided the abbreviation is unambiguous.
Both options also work with `--check` and `--build`; local builds use the exact
selected commit too. `--download` uses that commit's CI package if available,
otherwise it builds locally as usual.

To prepare a package for a test branch, run the **Build** workflow manually in
GitHub Actions, selecting that branch (or run
`gh workflow run build.yml --ref YOUR_TEST_BRANCH` for maintainers). Replace `YOUR_TEST_BRANCH` with a real branch name. Manual runs produce both the `vela-git` Arch artifact and the
`vela-fedora-rpm` (44) and `vela-fedora-45-rpm` (45) artifacts, as on pushes to `main`; workflow artifacts expire
after 14 days. PR builds also smoke-test both packages, but their artifacts are
not attested, and `vela-update` does not accept them as trusted downloads.
The GitHub CLI is only needed for optional private workflow-artifact retrieval;
Sigstore/Cosign performs all package verification.
Pushes to `main` do not publish GitHub releases (see
[release channels](release-channels.md)), and the historical per-commit
`alpha-<full-commit-sha>` prereleases have been retired. Experimental
downloads therefore need the GitHub CLI and an unexpired workflow artifact;
otherwise `vela-update` builds locally. Signed packages that need no GitHub
account are the Beta channel's.
The tester needs a version of `vela-update` that already supports these options.

### Integrity of downloaded packages

Both verification steps look for Cosign in `/usr/bin` and then `/usr/local/bin`.
The executable and its parent directories must be owned by root and must
not allow group or other users to write to them.

For official downloads the updater checks signed provenance before caching
a package. After authorization, a helper reads the cache with the invoking
user's permissions, leaving standard input available for package manager
prompts. The installer copies the input to a new
private directory under `/var/cache`, checks its length and SHA-256 against the
first verification and repeats the Cosign check on that copy. The native
package manager installs the same file. Allow disk space for one extra copy
and network access to the attestation service during installation. A failure
at this stage stops the installation.

The installed updater uses the system verifier. For a first installation,
start from a trusted checkout. Both updater scripts pin the SHA-256 of
`packaging/verify-attestation.py` for this case. When changing the verifier,
update both pins with the output of `sha256sum packaging/verify-attestation.py`.

Local builds trust the selected source and build environment. They have no
GitHub attestation. For third-party repositories Experimental skips binary
lookups during both checks and updates and builds locally.

The last three packages per channel stay in `~/.cache/vela-update/packages/`.
Other programs running as your user can change these files. For retries and
rollback, use the updater instead of installing directly from the cache.
Use `vela-update --channel beta --tag=v0.x.y --force` with the exact published
tag, or `vela-update --channel experimental --commit SHA --force` with the
desired revision.

On Fedora, a forced Beta update uses `dnf reinstall` for the exact installed
RPM and `dnf install` when the package release changes, including after a
Fedora upgrade. On Ubuntu, forcing the current Beta adds `--reinstall` to
the APT transaction. Both paths use the same verified private copy as a
first installation.

## Other distributions

On NixOS, the experimental flake runs Vela in a window or installs it as a
session ([NixOS](nixos.md)).

Manual source installations do **not** resolve runtime package dependencies.
Install `xdg-desktop-portal` and `xdg-desktop-portal-wlr` before launching
Vela: `session/vela-portals.conf` routes ScreenCast and Screenshot to `wlr`.
For generic portals such as file selection, Vela currently prefers
`xdg-desktop-portal-gtk` (KDE is an optional fallback). Screen sharing also
requires a working PipeWire/WirePlumber stack.

For example, on Debian Unstable (forky/sid):

```sh
sudo apt install xdg-desktop-portal xdg-desktop-portal-wlr xdg-desktop-portal-gtk
```

Follow the [source-build instructions](development.md#build), then:

```sh
sudo cmake --install build   # into /usr/local, plus /etc/pam.d and /etc/xdg
```

If the session doesn't show up, your display manager may not look in `/usr/local`:

```sh
sudo ln -s /usr/local/share/wayland-sessions/vela.desktop /usr/share/wayland-sessions/
```

For source-build prerequisites, see the [developer build guide](development.md#distribution-dependencies).
