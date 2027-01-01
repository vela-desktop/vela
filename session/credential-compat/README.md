# Temporary credential backend compatibility

**Delete this shim when Vela Secrets is ready.** It is not a password-provider
framework: it never opens, reads, deletes, migrates, or copies credential files.

This page describes the regular Vela login. The opt-in
[Vela Secrets prototype](../../docs/secrets.md) uses `start-secrets` for
its own session only. It shares the login lock and ownership checks, skips
the compatibility selection and starts neither compatibility unit. Keep
those checks if removing the temporary selection code.

## Choice and first login

- `secret-backend=kwallet` exports `XDG_CURRENT_DESKTOP=Vela:KDE` and
  `KDE_SESSION_VERSION=6` for Chromium/Electron compatibility with Plasma.
- `secret-backend=gnome` exports `XDG_CURRENT_DESKTOP=Vela:GNOME` and removes
  `KDE_SESSION_VERSION`, so Chromium/Electron select GNOME's password store.
  GNOME's family is GNOME Keyring or oo7 (Fedora 45's default): an owner
  running either counts as GNOME. When neither owns Secret Service, Vela
  starts GNOME Keyring through its own unit, else oo7 through the packaged
  `oo7-daemon.service`.
- `DesktopNames=Vela;` in the session entry avoids overriding the choice
  before `vela-session` reads `~/.config/vela/vela.conf`.
- When the key is **not configured** and only one family is installed (or
  none), `select-backend` uses it with `VELA_SECRET_CONFIGURED=auto`:
  there is nothing to ask and nothing is written to `vela.conf`.
- When the key is not configured and **both** are installed, the backend is
  provisional (`VELA_SECRET_CONFIGURED=0`): the family already owning
  `org.freedesktop.secrets` at login (PAM may have unlocked it), else
  KWallet as before. Nothing is stopped. This is *not* a decision on the
  user's behalf: on the first graphical login (and each later login while
  unset), Vela opens a **choice dialog** in Settings that says the session
  is provisional and why. The user can choose KWallet, GNOME, or defer
  until the next login.
  The session retries opening Settings for a bounded period and cancels a
  pending prompt when its original session ends (even if the display is reused).
  Settings > System also shows an unselected choice until one is saved.
  Choosing even the already-used KWallet persists the decision explicitly.
  Supervised compositor restarts never relaunch the dialog.
- The choice is fixed before the compositor/supervisor and autostarts launch.
  Changing it requires a full logout/login. No password migration takes place.
- In 0.3, Settings > System lists only installed providers. With none, it
  explains what to install. With one, it shows the name unless a saved
  choice is missing. In that case the user can explicitly select the
  remaining provider. A package change never rewrites the saved choice.
- `VELA_SECRET_CONFIGURED` only communicates whether the choice was explicit
  during this session; it does not change the selected provider.

## Secret Service verification and lifecycle

On the first compositor start in a real session, `vela-session-env` sources
`ensure-backend`, which queries the *actual* `org.freedesktop.secrets` bus
owner using `busctl --user` and `GetConnectionUnixProcessID`:

0. With a **saved choice** (`VELA_SECRET_CONFIGURED=1`), and only while no
   other graphical session is active, `vela_credential_claim` first keeps the
   other family out of this session. Another session means an active
   `graphical-session.target`, or any other Wayland/X11 login of the user
   that logind lists and is not closing: a desktop still starting has no
   target yet. If logind or this login's `XDG_SESSION_ID` is unknown, Vela
   assumes another session and stops nothing. Vela checks again before
   each mask, stop and signal, and once more when the claim ends, whatever
   the owner lookup found. If another desktop appears during the claim,
   Vela undoes the masks and restarts the sockets it stopped. Each mask
   and socket stop is recorded before it is made, so logout can undo it.
   After the claim `vela-login-watch` (libexec, built with libsystemd)
   gives the units back as soon as another Wayland, X11 or Mir login of
   the user appears, with the same rules as the checks above. It arms an
   `sd_login_monitor` before its first check, so a login while the watch
   starts is not missed, and it sleeps until logind changes a session: no
   polling. It ends with Vela's login. A build without libsystemd has no
   watcher, and the masks stay until Vela logs out. This replaces the
   earlier `busctl wait` watcher, which could miss a login before it had
   subscribed.
   Installed desktops' PAM
   modules start their providers for any session: Plasma Login loads `pam_gnome_keyring`
   too once GNOME is installed, and Arch enables `gnome-keyring-daemon.socket`
   globally. When KWallet is chosen, the GNOME family's units
   (`gnome-keyring-daemon.socket`/`.service`, `oo7-daemon.service`) are
   runtime-masked and stopped if active. If the other family still owns
   Secret Service (a PAM-started daemon has no unit), its process receives
   SIGTERM after checking its executable and that it runs as this user.
   KWallet has no units: when GNOME is chosen, only a `ksecretd` owning the
   name is stopped. D-Bus activation files without `SystemdService=` cannot
   be masked; they only activate while the name has no owner. A provider
   Vela does not recognize is never stopped, and a provisional or automatic
   backend never stops anything.
1. If the **correct** daemon already owns Secret Service (for example one
   unlocked by PAM), do not launch or manage it.
2. If **another** daemon still owns the bus name, report a conflict. Do not
   replace or reconfigure someone else's password store.
3. For KWallet, **also inspect `org.kde.kwalletd6`**, the native KDE API:
   `kwalletd6` is the compatibility wrapper, while `ksecretd` owns
   `org.freedesktop.secrets`. Starting `kwalletd6` does not start the
   Secret Service provider reliably. If only the native API is running,
   check for an existing **ksecretd** before starting another provider;
   leave the native daemon untouched.
   Report `limited` only if Secret Service is still unavailable, because
   libsecret clients (including `gh`) need it.
4. A PAM-started KWallet can be alive without owning any D-Bus name. Inspect
   current-user process metadata and the live listener named by
   `PAM_KWALLET5_LOGIN`, which also covers the interval before `ksecretd` execs.
   The inherited variable or a stale socket pathname alone is insufficient.
   A live listener first gets the session's environment from
   `pam_kwallet_init`, as `plasma-kwallet-pam.service` does in Plasma;
   without it that `ksecretd` never registers and the wallet stays locked.
   Wait for the provider to register or exit, with ten bounded 200 ms retries.
   If it remains pending, or metadata cannot be verified, report `unverified`
   and leave it alone; do not start or stop a compatibility unit. This reads
   only `/proc` metadata: never process arguments/environment, PAM socket
   contents, file descriptors or credentials.
5. If no compatible Secret Service owner or pending KWallet exists, check the selected daemon
   executable explicitly (for KWallet, `/usr/bin/ksecretd`, not
   `/usr/bin/kwalletd6`). Start the matching compatibility unit or the
   distribution's oo7 unit, then verify the bus owner.
   `ConditionFileIsExecutable` and a successful `systemctl start` on their
   own **do not** prove that the provider is usable.
6. Recheck Secret Service after the final verification wait, before native-only
   cleanup. A matching owner that registered during that wait is accepted;
   it must not be stopped or reported as limited.
7. If the bus response is unreadable, no owner appears, or the selected
   executable is missing, report the failure without claiming success.

The result is written to `$XDG_RUNTIME_DIR/vela-credential-compat.status`
with a private umask: `ok`, `limited`, `missing`, `conflict`, `unverified`, or `failed`.
Settings > System displays persistent failure guidance; notification delivery
for actual provider failures is best effort after Vela's notification server
starts. The missing-choice dialog is separate from those warnings. Logs also explain
failures. This state is removed at session teardown.

At logout Vela stops the two Vela-owned compatibility units, removes the
runtime masks and restarts the sockets recorded in
`$XDG_RUNTIME_DIR/vela-session-$WAYLAND_DISPLAY.units`. Daemons Vela stopped
can start again on demand through PAM or activation. A session started
before an upgrade has a state file without login ID, and its launcher sets
no `VELA_LOGIN_ID`: a compositor restart keeps that session, and its logout
gets the same teardown. Logout removes only the environment a restart
after the upgrade imported and recorded; without such a record the
environment stays. A launcher that sets `VELA_LOGIN_ID` treats such a file
as stale.

`xdg-desktop-portal` 1.22.0 to 1.22.2 has `Requisite=graphical-session.target`
(Arch removes it), which keeps that target active after Vela's is gone: a login
a few seconds later would take it for another desktop's. Logout therefore stops
the units with that `Requisite` too, when nobody else uses the target: logind
lists no other graphical login **and** no unit but Vela's and those requires,
binds or wants it. The second check is for a Plasma started from a text console, which
logind keeps calling `tty`. If either answer is missing, those units stay.

Vela never stops the target itself. systemd does it when no unit needs it any
more, so a desktop that starts between the checks and the stop keeps its
session: at worst the units with that `Requisite` stop. D-Bus starts the portal
again; another service may need a restart. A service that only binds the target
counts as another desktop.

A new login normally leaves alone an active `graphical-session.target`,
which belongs to another desktop. When the same two checks find nobody else,
an earlier login missed its stop or is still stopping: the new login starts
normally, and its credential worker first stops Vela's old target, the
compatibility units and the units that keep the shared target, before it
checks the password manager. It repeats the checks and submits the stop
under the session lock, only while its login is still current, so a later
login's units are never stopped, and waits outside the lock until the units
are down (about 90 seconds at most, longer if logind doesn't answer). A
D-Bus call can start the portal again before systemd releases the target, so
the worker repeats the request every two seconds. If logind cannot answer,
the target stays.

An environment cleanup that fails keeps its record: when the user manager
refuses the request, or cannot report its environment to attribute the
values. A new login retries the record of its own display, and those of
other displays whose state file is gone, with their unit records. A
display whose state file remains (a login still running, or one that
crashed) is left to its own next login.

The user manager controls the lifetime of the distribution's
`oo7-daemon.service`. Even after an idle check, systemd can merge Vela's
`StartUnit` request with another client's job in mode `fail`. Both callers
then see the same job and `InvocationID`. Vela verifies the bus owner but
leaves oo7 running on verification failure and logout, including when
replaying an older session's `started` record. This supersedes the earlier
cleanup by invocation ID. The separate rules for an explicit KWallet
choice at login still apply.

The launcher generates a new `VELA_LOGIN_ID` for every login. On a reused
display a fresh launcher replays the unit record even if the previous
session left its state file behind. Failed restoration actions remain in
the record for retry. A supervised compositor restart inherits the same
login ID, keeps the initial selection and skips provider startup. The
GNOME `--start` command can reuse a daemon initialized or unlocked by PAM.
KWallet's `ksecretd` can be started by PAM before Vela; if it already owns
Secret Service, or is still awaiting its PAM handoff, Vela does not launch or
stop another instance. The native
`kwalletd6` wrapper is left to KDE's normal D-Bus activation.
Automatic unlocking itself depends on the host distribution's PAM configuration
and is not promised by this workaround. `busctl` is provided by systemd on
supported distributions.

Startup ordering was checked against upstream
[KWallet 6.14](https://github.com/KDE/kwallet/blob/v6.14.0/src/runtime/ksecretd/main.cpp)
and [6.31](https://github.com/KDE/kwallet/blob/v6.31.0/src/runtime/ksecretd/main.cpp),
and [kwallet-pam 6.8.2](https://github.com/KDE/kwallet-pam/blob/v6.8.2/pam_kwallet.c).
Both KWallet versions receive PAM data before registering the unique service;
6.31 additionally lets a PAM instance replace an earlier non-PAM instance.
The guard does not depend on that newer replacement behavior. These source
checks do not establish automatic unlocking on a particular display manager.

**Caveat:** `XDG_CURRENT_DESKTOP=Vela:GNOME` intentionally influences more
than Chromium. It also matches `OnlyShowIn=GNOME;` XDG autostarts and some
desktop-specific integrations. Vela needs to audit those autostarts on each
supported distribution; the compatibility shim never claims to isolate GNOME
autostarts. The Vela-specific portal configuration must remain the preferred
configuration. Avoid adding GNOME-only units to Vela's package dependencies.

## Validation

CPU-only deterministic tests:

```sh
ctest --test-dir build -R '^session\.(credential-(compat|pending)|session-env)$' --output-on-failure
```

They cover explicit/unset/invalid selection, automatic and provisional
selection over fake installations (including oo7 on Fedora and Arch paths),
claiming Secret Service from a real competitor process with mocked bus and
systemd, its refusal for the chosen family, unknown providers, another
active session and an earlier login, a login during the claim, merged oo7
start jobs and legacy stop records, failed restoration and missed logout, a concurrent
environment import, a restart without Xwayland, `pam_kwallet_init`, a
pre-existing PAM daemon, a wrong bus owner, a missing daemon, failed systemd
start, an unrecognizable D-Bus response, native-only KWallet and ksecretd
ownership, pending PAM registration/exit/timeout, read-only process and listener
metadata, final-wait registration, successful startup, and prompt launch only on the first start
of an unconfigured session.

**Manual acceptance before merge:**

- Fedora 44/45 GDM + a real existing GNOME login keyring: select GNOME,
  login again, check stored Brave/Chromium/Electron sessions and `gh auth status`,
  and confirm that the provider's process owns `org.freedesktop.secrets`.
- Arch SDDM + an existing KWallet: select KWallet, login again, check the
  same clients and confirm both `org.kde.kwalletd6` and, when enabled,
  `org.freedesktop.secrets` (often owned by `ksecretd`). Verify that a
  native-only KWallet causes Vela to attempt starting `ksecretd` only after
  ruling out a pending PAM instance,
  and that a failure is reported as `limited` rather than claiming success.
  Verify that a missing `ksecretd` is clearly reported.
- With both families installed, verify the first-login modal appears even
  when the provisional backend works, and repeats on a new login when
  dismissed; with one family installed it never appears; choosing either provider
  persists `secret-backend` in `vela.conf`. After saving, verify that it
  does not return, including after a supervised compositor restart. Verify that
  forwarding to an already-open Settings instance still displays the modal.
  Also verify that a delayed prompt cannot open after logout. Remove one
  provider and refocus Settings. The prompt should close and the unavailable
  provider should disappear from the list. Check that the saved choice only
  changes after an explicit selection.
- With GNOME and with Plasma active on another VT, confirm that Vela neither
  steals their bus name nor stops their daemon. Switch desktop environments
  and confirm previous credentials remain available.
- Crash and restart the supervised compositor: the chosen backend and its
  bus owner must remain unchanged; there must be no second provider start.
- Inspect `/etc/xdg/autostart` and `~/.config/autostart` for entries with
  `OnlyShowIn=GNOME;` or `OnlyShowIn=KDE;` and verify no unwanted autostart
  side-effects under the chosen desktop alias. Check portal selection as well.
- Confirm that no passwords are migrated and no empty wallet is silently
  treated as the originally selected one.

For a failing session, inspect:

```sh
cat "${XDG_RUNTIME_DIR}/vela-credential-compat.status"
busctl --user status org.freedesktop.secrets
busctl --user status org.kde.kwalletd6 # Native KWallet API; may be inactive until first use
systemctl --user status vela-gnome-keyring-compat.service vela-kwallet-compat.service
```

## Removal plan

Delete `session/credential-compat/`, both `*-compat.service` units,
their CMake and packaging entries, session hook branches, and
`VELA_SECRET_BACKEND` / `VELA_SECRET_CONFIGURED` handling. Remove the
Settings preferences and cards, the `secret-backend` config documentation,
and the reporting test fixture. Restore Vela-only desktop identity after
verifying Chromium uses libsecret with Vela Secrets.

Provider verification runs in a worker after the synchronous environment hook
returns, so a KWallet GUI can complete its Wayland initialization. The first
session target starts after verification; a supervised restart reimports the
environment and does not start a second provider. The worker checks the login
token before changing status or stopping its own unit, so an older login cannot
report or tear down a later login's provider.

Login-state changes and credential side effects share a private runtime `flock`
(util-linux, already a package dependency). Provider discovery never holds it.
Status replacement, nonblocking unit requests and session-target activation
hold it through token validation and the action; logout/new login use the same
lock. An in-flight old action therefore completes before logout cleans it up,
and cannot run after the next login begins. The lock file is never unlinked.
