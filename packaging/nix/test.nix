# SPDX-FileCopyrightText: 2026 Brando Giuffrida
# SPDX-License-Identifier: GPL-3.0-or-later
#
# The NixOS module in virtual machines: the session on the login screen, the
# lock screen's password, the units, the portals and the password managers.
# They have no GPU, so Vela itself doesn't start here.
vela: {
  name = "vela";

  nodes =
    let
      common = {
        imports = [ vela ];
        services.desktopManager.vela.enable = true;
        services.displayManager.sddm = {
          enable = true;
          wayland.enable = true;
        };
        users.users.alice = {
          isNormalUser = true;
          password = "correct horse";
        };
        virtualisation.memorySize = 2048;
      };
    in
    {
      # Vela as the only desktop.
      alone =
        { pkgs, ... }:
        {
          imports = [ common ];
          services.xserver.xkb.layout = "it";
          environment.systemPackages = [ pkgs.pamtester ];

          # A login and logout with the hook that the compositor runs. In the
          # "shared" case a desktop that logind doesn't list holds the target,
          # like a Plasma started from a text console.
          systemd.user.targets.console-desktop.unitConfig = {
            BindsTo = "graphical-session.target";
          };
          environment.etc."vela-login.sh".text = ''
            set -eux
            export WAYLAND_DISPLAY=wayland-9 XDG_CURRENT_DESKTOP=Vela:GNOME VELA_LOGIN_ID=$2
            export VELA_SECRET_BACKEND=gnome VELA_SECRET_CONFIGURED=auto
            becomes() {
              timeout 30 sh -c "until [ \"\$(systemctl --user is-active $1)\" = $2 ]; do sleep 0.2; done"
            }
            sh "$1" start
            becomes vela-session.target active
            # In releases with this Requisite it pins graphical-session.target.
            systemctl --user show -p Requisite xdg-desktop-portal.service
            systemctl --user start xdg-desktop-portal.service
            if [ "$2" = shared ]; then
              systemctl --user start console-desktop.target
            fi
            sh "$1" stop
            becomes vela-session.target inactive
            if [ "$2" = shared ]; then
              sleep 2
              systemctl --user is-active graphical-session.target
              systemctl --user is-active console-desktop.target
            fi
          '';
        };
      # Next to Plasma, and to a desktop that configures the wlr portal.
      plasma =
        { ... }:
        {
          imports = [ common ];
          services.desktopManager.plasma6.enable = true;
          xdg.portal.wlr = {
            enable = true;
            settings.screencast.chooser_type = "none";
          };
        };
    };

  testScript = ''
    import shlex

    start_all()

    def user(machine, command):
        return machine.succeed(f"systemd-run --quiet --pipe --wait --user --machine=alice@ /run/current-system/sw/bin/bash -lc {shlex.quote(command)}")

    def portal(machine, desktop):
        """The command that the portal's service runs in `desktop`."""
        unit = user(machine, "systemctl --user show -p ExecStart --value xdg-desktop-portal-wlr.service")
        launcher = unit.split("path=")[1].split(" ")[0]
        script = machine.succeed(f"sed 's/exec \\(.*\\)/{{ echo \\1; exit; }}/' {launcher}")
        command = user(machine, f"XDG_CURRENT_DESKTOP={desktop} sh -c {shlex.quote(script)}").strip()
        machine.succeed(f"test -x {command.split()[0]}")
        return command

    for machine in (alone, plasma):
        machine.wait_for_unit("display-manager.service")
        machine.succeed("loginctl enable-linger alice")
        machine.wait_for_unit("user@1000.service")

        with subtest(f"{machine.name}: the session is on the login screen"):
            sessions = machine.succeed("sed -n 's/^SessionDir=//p' /etc/sddm.conf.d/*").strip()
            entry = machine.succeed(f"cat {sessions}/vela.desktop")
            for key in ("Exec=", "TryExec="):
                machine.succeed("test -x " + next(l for l in entry.splitlines() if l.startswith(key)).removeprefix(key))

        with subtest(f"{machine.name}: the user's units"):
            user(machine, "systemctl --user cat vela-session.target vela-kwallet-compat.service vela-gnome-keyring-compat.service")
            user(machine, "systemd-analyze --user verify vela-session.target")

        with subtest(f"{machine.name}: portals"):
            machine.succeed("test -e /run/current-system/sw/share/xdg-desktop-portal/vela-portals.conf")
            machine.succeed("test -e /run/current-system/sw/share/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.service")
            user(machine, "systemctl --user cat xdg-desktop-portal-vela-apps.service")
            machine.succeed("test -e /run/current-system/sw/share/dbus-1/services/org.freedesktop.impl.portal.desktop.vela.apps.service")
            for name in ("vela", "vela-apps", "gtk", "wlr"):
                machine.succeed(f"test -e /run/current-system/sw/share/xdg-desktop-portal/portals/{name}.portal")
            command = portal(machine, "Vela:GNOME")
            config = command.split("--config=")[1]
            chooser = machine.succeed(f"sed -n 's/^chooser_cmd=//p' {config}").split()
            assert chooser[1:] == ["--choose-source"], chooser
            machine.succeed(f"test -x {chooser[0]}")
            # The user's own file wins.
            user(machine, "mkdir -p ~/.config/xdg-desktop-portal-wlr && touch ~/.config/xdg-desktop-portal-wlr/Vela")
            assert "--config" not in portal(machine, "Vela:GNOME")

        with subtest(f"{machine.name}: the rest of the system"):
            machine.succeed("grep -r vela /etc/udev/rules.d/70-vela-i2c.rules")
            machine.succeed("test -d /sys/module/i2c_dev")
            machine.succeed("test -d /run/current-system/sw/share/vela/themes")
            user(machine, "gsettings get org.gnome.desktop.interface color-scheme")
            user(machine, "command -v konsole xdg-terminal-exec notify-send bsdtar vela-settings vela-files")
            assert machine.succeed("stat -Lc '%u %a' /etc/vela/system-prompts").strip() == "0 444"
            directories = machine.succeed("cat /etc/vela/system-prompts").split()
            prompt = "gcr-prompter" if machine is alone else "ksecretd"
            machine.succeed(f"find {' '.join(d + '/' for d in directories)} -name '*{prompt}*' | grep -q .")

    with subtest("the lock screen's password"):
        alone.succeed("test -e /etc/pam.d/vela-lock")
        check = "su alice -c 'pamtester vela-lock alice authenticate'"
        alone.succeed(f"echo 'correct horse' | {check}")
        alone.fail(f"echo wrong | {check}")
        alone.fail(f"echo | {check}")

    # As vela-session does before it starts the compositor.
    select = "cd {}/libexec/credential-compat && . ./ensure-backend && . ./select-backend"
    package = alone.succeed("dirname $(dirname $(readlink -f /run/current-system/sw/bin/vela-shell))").strip()
    choice = select.format(package) + ' && echo "$VELA_SECRET_BACKEND $VELA_SECRET_CONFIGURED"'

    with subtest("the password manager without another desktop"):
        assert user(alone, choice).strip() == "gnome auto"
        user(alone, "systemctl --user start vela-gnome-keyring-compat.service")
        alone.wait_until_succeeds(
            "systemd-run --quiet --pipe --wait --user --machine=alice@ busctl --user status org.freedesktop.secrets", timeout=30)
        owner = user(alone, select.format(package) + " && vela_credential_owner").strip()
        assert owner == "gnome", owner

    with subtest("logout, and a login right after it"):
        login = "systemd-run --quiet --pipe --wait -p PAMName=login -p User=alice -E XDG_SESSION_TYPE=wayland /run/current-system/sw/bin/bash -l /etc/vela-login.sh"
        for case in ("first", "second", "shared"):
            alone.succeed(f"{login} {package}/libexec/vela-session-env {case}")

    with subtest("next to Plasma"):
        assert user(plasma, choice).strip() == "kwallet auto"
        plasma.succeed("test -x /run/current-system/sw/libexec/pam_kwallet_init")
        assert not portal(plasma, "KDE").endswith("/Vela")
        config = portal(plasma, "sway").split("--config=")[1]
        plasma.succeed(f"grep -q 'chooser_type=none' {config}")

    with subtest("the file where Vela finds the keyboard layout"):
        alone.succeed("grep -q '\"XkbLayout\" \"it\"' /etc/X11/xorg.conf.d/00-keyboard.conf")
  '';
}
