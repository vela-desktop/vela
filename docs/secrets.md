# Vela Secrets

> **Status:** Accepted. **Checked:** 30 December 2026, 0.3 development branch.
>
> **Remaining:** This 0.3 development prototype is for a disposable VM.
> [Limits](#limits) cover sign-in, application compatibility and recovery.

The test login lets applications share one oo7 Secret Service while the user
manages credentials in Qt Quick. It leaves the
[regular login's choice](../session/credential-compat/README.md) in place.
Keeping the two sessions separate lets a tester return to Vela without
changing a saved preference or converting the original archives.

## Try it in a VM

Take a snapshot and use a throwaway account, synthetic archives and a fresh
browser profile. A browser can generate a different encryption key if opened
before its credential is available. Do not use a real profile for this test.

1. Follow [development](development.md) for the desktop dependencies. Add
   libsecret 0.21 or later with headers, the packaged oo7 daemon, a GCR
   system prompter, systemd user services and `/usr/bin/dbus-daemon`.
   The Fedora 45 test used `libsecret-devel`, `oo7-daemon`, `gcr3` and
   `dbus-daemon`. Set `VELA_OO7_DAEMON` to the absolute daemon path if it
   differs from `/usr/libexec/oo7-daemon`.

   ```sh
   cmake -S . -B build-secrets -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo \
       -DCMAKE_INSTALL_PREFIX=/usr -DCMAKE_INSTALL_LIBEXECDIR=libexec/vela \
       -DVELA_BUILD_SECRETS=ON
   cmake --build build-secrets
   ```

2. Install this build **inside the disposable guest only** using the
   [development instructions](development.md). Start a fresh login with
   no other graphical session or Secret Service owner for the test user.
   Choose **Vela Secrets (prototype)** in the display manager.
   If the display manager starts KWallet for users with an existing
   wallet, put the synthetic source files in place **after** signing in
   to the throwaway account, then refresh the manager.
3. Open **Settings → System → Vela Secrets (prototype) → Open**. Choose
   **Unlock**. On first use, choose a new nonempty test password in oo7's
   prompt. Use it again after signing out. Vela passes no login password.
4. Close apps that might write credentials. Choose **Import**, select one
   archive and enter its own password. Leave it empty only for an unprotected
   GNOME keyring. Import before launching the test browser. Review the
   separate totals for copied, skipped and failed items. Repeat for another
   archive if needed.
5. Search by label, service or account. Add a password, change a manually
   added password, lock the collection or delete a copy after confirmation.
   Existing secret values stay out of the list and details. Removing an
   app's key can make its encrypted data unreadable.

Sign out and choose **Vela** to return to the ordinary desktop. This leaves
the test store in place. Restore the VM snapshot to discard all test data.
The default build has `VELA_BUILD_SECRETS=OFF` and installs no extra login,
manager or service.

## Ownership and storage

The dedicated launcher ignores `secret-backend` and selects the Secret
Service client path with `XDG_CURRENT_DESKTOP=Vela:GNOME`. The login hook
checks for conflicting sessions and services before starting
`vela-secrets.service`. It waits for the bus name and checks the owner's
PID against the user unit and executable before starting desktop clients.
A failure returns to login. A supervised compositor restart checks ownership
again. Logout stops the service belonging to this login and display. If a
stop failed, the next launcher must retire that private service before the
regular selector can mistake it for the distribution's oo7. It refuses to
do this while another graphical session may still need the service.

Both builds install the recovery hook. A failed service stop keeps the
login record for a retry but still requests target shutdown. If an earlier
login left the target running, recovery requires a matching display record,
no live display lock or starting worker, and no competing desktop or queued
target job. The ordinary login reserves its display before starting its
asynchronous credential check, including when logind still calls it a TTY.
Keep the records in place if recovery refuses a login.

The unit uses a separate data home under `$XDG_STATE_HOME/vela/secrets`
(normally `~/.local/state/vela/secrets`) and a private PAM socket. This
keeps [oo7's automatic discovery](https://github.com/linux-credentials/oo7/blob/0.7.3/server/src/service/discovery.rs)
away from the regular archives. The service starts locked. Its login
collection must be the persistent default.

The manager uses a short-lived worker per operation. This keeps I/O off the
UI thread and lets [libsecret](https://gnome.pages.gitlab.gnome.org/libsecret/class.Service.html)
address a specific D-Bus owner. A changed owner invalidates the displayed
records. A per-user lock serializes Vela writers. Values travel by pipe to
the worker and over an encrypted Secret Service session to the destination.
Vela never puts passwords in command arguments or environment variables.

oo7 exposes timestamps in seconds. Before changing or deleting a record,
Vela publishes a new random revision for that item in a private runtime
file. It stores only D-Bus object paths and revisions. A stale confirmation
is rejected even if two Vela windows submit edits during the same second.
An interrupted write can require a refresh even when the value did not
change. A separate record lock protects revision reads without blocking
lists during a long import.

The manager preserves drafts across unrelated writes. A changed target or
source invalidates its dialog. Lock and owner changes clear the view.
Notifications start a 100 ms refresh timer without postponing a pending
refresh. A stalled edit can prevent a consistent read. After ten retries
at 500 ms intervals the manager discards the old view and drafts.

## What import copies

The sources are regular, user-owned files of up to 32 MiB each under
`$XDG_DATA_HOME` (normally `~/.local/share`). Selection binds the file
identities and modification checks to one import. Links and changed files
are rejected. The worker gives a second oo7 process a temporary copy in a
private directory on runtime tmpfs. Its two-client bus has no service
activation. The worker reads that copy over a plain session on this private
bus. Migration stamps and rewrites stay with the copy. Normal completion and
cancellation remove it.

| Source | Supported data |
|---|---|
| `keyrings/*.keyring` | Legacy GNOME Keyring files supported by oo7, including unprotected files. Keep the application attributes. |
| `kwalletd/*.kwl` | Password-protected classic KWallet files. Use the matching `.salt` and `_attributes.json` when present. Restore Secret Service attributes and binary data. Recognize Chrome, Chromium and Brave Safe Storage by both folder and key. |

The worker checks the whole source before reading individual values.
Matching uses lookup attributes, including browser application names and
CLI service/username pairs. When a lookup could identify several source
entries, the worker skips all of them regardless of order. It also skips
all KWallet locations sharing one ambiguous attributes-file key. A slash
in an otherwise unambiguous entry name remains valid. Existing matches
are skipped and creation never requests replacement. Entries without a
usable identity or value count as failures. An interruption can leave
earlier copies in place. The service can also finish a write just as a
cancellation arrives. The manager reports
the minimum confirmed number of copies and stops on an unconfirmed write.
Refresh and retry to skip any saved items. The manager refuses changes
and deletions if the displayed name, service and account do not distinguish
the record, even when hidden profile attributes differ.

Totals cover entries exposed by [oo7's converter](https://github.com/linux-credentials/oo7/blob/0.7.3/server/src/migration.rs).
It can omit unsupported wallet entries and normalize custom MIME types to
text or binary. Check the applications you care about before discarding a
test environment.

## Verification

```sh
ctest --test-dir build-secrets --output-on-failure \
    -R '^(session\.|compositor\.session-environment|settings-preferences|settings-controls|secrets-|vela-secrets-qt-imports)'
cmake --build build-secrets --target vela-secrets_qmllint
python3 secrets/tests/oo7_smoke.py build-secrets/secrets/vela-secrets
```

The last command needs Python 3.11+, dbus-python, PyGObject, `secret-tool`
and the configured oo7 binary. Pass `--daemon PATH` for a nonstandard
installation. It starts an isolated test bus, simulates the systemd identity
queries and uses a real oo7 store in tmpfs. It exercises ownership changes,
duplicate handling, interrupted input, writer contention, persistence,
ambiguous deletion, same-second changes, both import orders, locking and
resuming a cancelled batch of 128 items.

For a session test record the source checksums and create synthetic browser
and CLI entries with the original providers before signing out. Verify the
session's bus owner against `systemctl --user show -p MainPID vela-secrets`.
After import, check a CLI lookup without printing the value, launch a
disconnected Chromium test profile, reimport and verify the checksums.
Repeat after a compositor restart and after logout. Try a conflicting
owner and check that it survives the refused login. Compare the session
hook duration in the compositor log and the service's memory use on the
same VM and build for both logins.

The Fedora 45 prototype run used oo7 0.7.3 and a real systemd user manager.
It exercised classic KWallet, protected and unprotected GNOME keyrings,
Chromium, `secret-tool`, `git-credential-libsecret`, restart and conflict
handling. Signing in to ordinary Vela before and after the prototype
kept KWallet as the saved and active provider on the same test account.

SDDM and Plasma Login both listed the two Vela sessions in test mode.
In a separate offline container in the VM, a throwaway account authenticated
through LightDM on a virtual seat. Selecting **Vela** started KWallet.
Selecting **Vela Secrets (prototype)** started the private oo7 service
with its login collection locked. Importing two records from each of
the sample archives through the manager produced four usable credentials.
Repeating an import skipped the two existing records. Both source
checksums still matched. The test used the installed session entries and
a wrapper to select the virtual input and display devices. It did not
change the VM's login screen or use a physical seat.

The rootless containers needed exceptions for two kernel namespace
protections and GCR icon loading. The daemon was also checked separately
with the full unit protections on an isolated guest bus.

## Limits

- There is no automatic unlock using the PAM login password, KWallet native
  API emulation, GPG wallet support, browser profile conversion or
  synchronization. The target is applications using
  `org.freedesktop.secrets`. Browser-specific mappings
  beyond Chromium still need end-to-end testing.
- The dedicated launcher requires an actual seat session. The prototype
  refuses an existing Secret Service owner, a native KWallet bus owner
  or a pending PAM KWallet handoff, even before D-Bus registration.
  It does not change distribution activation rules. If the service dies,
  close clients and sign out. Other apps can trigger distribution activation.
- In oo7 0.7.3, dismissing the GCR unlock prompt can leave a subsequent
  request pending. Close the prompt and sign out and back in if retry fails.
- The Secret Service API has no transaction covering another application's
  concurrent writes. Only import while other writers are closed. Runtime
  copies can survive an abrupt loss of both manager and worker until the
  runtime directory is removed. Qt and library buffers can retain input.
