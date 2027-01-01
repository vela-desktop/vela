#!/bin/sh
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later

# Test both launchers and the real session hook without contacting any user
# manager, credential store or display. Run even in a default (prototype off)
# build so the opt-in path is covered in regular CI.
set -eu
umask 077
src=$1
# No activation outside the prototype and no implicit migration/login helper.
unit="$src/vela-secrets.service.in"
grep -Fxq 'ConditionEnvironment=VELA_SECRET_BACKEND=oo7' "$unit"
grep -Fxq 'PartOf=vela-session.target' "$unit"
grep -Fxq 'Environment=XDG_DATA_HOME=%S/vela/secrets' "$unit"
grep -Fxq 'Environment=OO7_PAM_SOCKET=%t/vela-secrets-pam.sock' "$unit"
grep -Fxq 'StandardInput=null' "$unit"
grep -Fxq 'ExecStart="@VELA_OO7_DAEMON@" --login' "$unit"
if grep -Eq '^\[Install\]|^(Restart|ImportCredential)=' "$unit"; then exit 1; fi

tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT HUP INT TERM
mkdir -p "$tmp/bin" "$tmp/credential-compat" "$tmp/config/vela" "$tmp/runtime"
export HOME="$tmp" XDG_RUNTIME_DIR="$tmp/runtime" XDG_CONFIG_HOME="$tmp/config"
export XDG_CACHE_HOME="$tmp/cache" XDG_STATE_HOME="$tmp/state" XDG_DATA_HOME="$tmp/data"
export VELA_LOGIN_ID=login XDG_SESSION_ID=probe WAYLAND_DISPLAY=wayland-test PATH="$tmp/bin:$PATH"
export DBUS_SESSION_BUS_ADDRESS="unix:path=$tmp/no-bus" DBUS_SYSTEM_BUS_ADDRESS="unix:path=$tmp/no-bus"
export VELA_CREDENTIAL_TEST_ROOT="$tmp" VELA_SECRET_BACKEND=oo7 KDE_SESSION_VERSION=6
cp "$src/vela-session-env" "$tmp/"
cp "$src/credential-compat/ensure-backend" "$src/credential-compat/select-backend" "$tmp/credential-compat/"
# The real process and listener checks have their own fixture. Never
# inspect the test runner's providers or rely on its process list.
cat >> "$tmp/credential-compat/ensure-backend" <<'EOF'
vela_credential_kwallet_pending()
{
    case "$SCENARIO" in
        pending) echo pending ;;
        unknown-pending) echo unknown ;;
        late-pending) if [ -f "$HOME/started" ]; then echo pending; else echo none; fi ;;
        *) echo none ;;
    esac
}
EOF
sed "s|@VELA_OO7_DAEMON@|$tmp/bin/oo7-daemon|g" "$src/credential-compat/start-secrets.in" \
    > "$tmp/credential-compat/start-secrets"
for provider in compat oo7; do
    sed -e "s|@CMAKE_INSTALL_FULL_BINDIR@|$tmp/bin|g" -e "s|@CMAKE_INSTALL_FULL_LIBEXECDIR@|$tmp|g" \
        -e "s|@VELA_SESSION_PROVIDER@|$provider|g" "$src/vela-session.in" > "$tmp/$provider"
done
for command in vela-cpu-check bin/dbus-update-activation-environment bin/sleep bin/oo7-daemon bin/notify-send; do
    printf '#!/bin/sh\nexit 0\n' > "$tmp/$command"
done
cat > "$tmp/bin/vela-compositor" <<'EOF'
#!/bin/sh
echo "$VELA_SECRET_BACKEND $VELA_SECRET_CONFIGURED $XDG_CURRENT_DESKTOP ${KDE_SESSION_VERSION:-unset}"
EOF
cat > "$tmp/bin/vela-settings" <<'EOF'
#!/bin/sh
touch "$HOME/prompt"
EOF
cat > "$tmp/bin/mktemp" <<'EOF'
#!/bin/sh
case "$SCENARIO:$1" in
    no-state:*/vela-session-wayland-test.??????|no-env:*/vela-session-wayland-test.env.*|\
    no-claim:*/vela-secrets.owner.??????|no-status:*/.vela-credential-compat.*)
        echo "no space left" >&2
        exit 1 ;;
esac
exec /usr/bin/mktemp "$@"
EOF
cat > "$tmp/bin/loginctl" <<'EOF'
#!/bin/sh
if [ "$SCENARIO" = late ] && [ -f "$HOME/started" ]; then SCENARIO=concurrent; fi
case "$*" in
    show-user*) if [ "$SCENARIO" = concurrent ] || [ "$SCENARIO" = tty ]; then echo "probe other"; else echo probe; fi ;;
    *Type*) if [ "$SCENARIO" = tty ]; then echo tty; else echo wayland; fi ;;
    *State*) echo active ;;
esac
EOF
cat > "$tmp/bin/systemctl" <<'EOF'
#!/bin/sh
echo "$*" >> "$HOME/calls"
case "$*" in
    *'import-environment '*)
        [ "$SCENARIO" != import-failed ] || exit 1
        printf 'WAYLAND_DISPLAY=%s\nVELA_SECRET_BACKEND=oo7\n' "$WAYLAND_DISPLAY" > "$HOME/environment" ;;
    *'show-environment') cat "$HOME/environment" 2>/dev/null || : ;;
    *'unset-environment KDE_SESSION_VERSION') [ "$SCENARIO" != kde-refused ] || { echo refused >&2; exit 1; } ;;
    *'unset-environment '*'WAYLAND_DISPLAY='*) rm -f "$HOME/environment" ;;
    *'is-active graphical-session.target'|*'is-active vela-session.target') test -e "$HOME/active-target" ;;
    *'show -p RequiredBy '*)
        if [ "$SCENARIO" = holder ]; then echo plasma-workspace.target; else echo vela-session.target; fi ;;
    *'show -p ActiveState -p Job plasma-workspace.target') printf 'ActiveState=active\nJob=\n' ;;
    *'show -p LoadState --value vela-secrets.service')
        case "$SCENARIO" in absent|removed|missing-*|pam-wallet) echo not-found ;; *) echo loaded ;; esac ;;
    *'show --all -p ActiveState -p Job graphical-session.target')
        if [ -e "$HOME/active-target" ]; then printf 'ActiveState=active\nJob=\n'; exit 0; fi
        if [ "$SCENARIO" = console ] && [ -f "$HOME/started" ]; then echo ActiveState=active; exit 0; fi
        if [ "$SCENARIO" = stale ]; then echo ActiveState=active; else printf 'ActiveState=inactive\nJob=\n'; fi ;;
    *'show --all -p ActiveState -p Job vela-session.target')
        if [ -e "$HOME/active-target" ]; then echo ActiveState=active; else echo ActiveState=inactive; fi
        if [ "$SCENARIO" = queued ]; then echo Job=42; else echo Job=; fi ;;
    *'show --all -p ActiveState -p Job oo7-daemon.service')
        [ "$SCENARIO" != standalone ] || exit 4
        if [ "$SCENARIO" = stock ]; then echo ActiveState=activating; else printf 'ActiveState=inactive\nJob=\n'; fi ;;
    *'show -p LoadState --value oo7-daemon.service') echo not-found ;;
    *'show --all -p ActiveState -p Job vela-secrets.service')
        [ "$SCENARIO" != absent ] || exit 4
        case "$SCENARIO" in
            missing-inactive|pam-wallet) printf 'ActiveState=inactive\nJob=\n'; exit 4 ;;
            missing-queued) printf 'ActiveState=inactive\nJob=42\n'; exit 4 ;;
            missing-failed) printf 'ActiveState=inactive\nJob=\n'; exit 1 ;;
            missing-live|missing-mismatch)
                if [ -e "$HOME/started" ]; then printf 'ActiveState=active\nJob=\n'; exit 0; fi ;;
        esac
        if [ "$SCENARIO" = busy ]; then echo ActiveState=activating; else printf 'ActiveState=inactive\nJob=\n'; fi ;;
    *'show --all -p ActiveState -p Job '*) printf 'ActiveState=inactive\nJob=\n' ;;
    *'show -p ActiveState --value vela-secrets.service')
        if [ "$SCENARIO" = skipped ]; then echo inactive; else echo active; fi ;;
    *'show -p MainPID --value vela-secrets.service')
        case "$SCENARIO" in race|missing-mismatch) echo 999 ;; *) echo 123 ;; esac ;;
    *'start vela-secrets.service')
        [ "$SCENARIO" != failed ] || exit 1
        touch "$HOME/started" ;;
    *'stop vela-secrets.service')
        [ "$SCENARIO" != stop-refused ] || exit 1
        rm -f "$HOME/started" ;;
    *'stop vela-session.target'*)
        [ "$SCENARIO" != target-stop-refused ] || exit 1
        rm -f "$HOME/active-target" ;;
    *'start vela-session.target')
        [ "$SCENARIO" != target ] || exit 1
        if [ -e "$HOME/track-target" ]; then touch "$HOME/active-target"; fi
        test -f "$XDG_RUNTIME_DIR/vela-credential-compat.status" || touch "$HOME/early" ;;
esac
EOF
cat > "$tmp/bin/busctl" <<'EOF'
#!/bin/sh
echo "$*" >> "$HOME/calls"
case "$*" in
    *NameHasOwner*org.kde.kwalletd[56])
        if [ "$SCENARIO" = native ]; then echo 'b true'; else echo 'b false'; fi ;;
    *NameHasOwner*)
        if [ "$SCENARIO" = unreadable ]; then exit 1; fi
        if [ "$SCENARIO" = noowner ]; then echo 'b false'; exit 0; fi
        if [ "$SCENARIO" = existing ] || [ "$SCENARIO" = pam-wallet ] || [ -f "$HOME/started" ]; then
            echo 'b true'
        else echo 'b false'; fi ;;
    *GetConnectionUnixProcessID*)
        if [ "$SCENARIO" = changed ] && [ -f "$HOME/read" ]; then echo 'u 456'; else echo 'u 123'; fi
        touch "$HOME/read" ;;
    *) exit 1 ;;
esac
EOF
cat > "$tmp/bin/readlink" <<'EOF'
#!/bin/sh
if [ "$1" != /proc/123/exe ]; then exec /usr/bin/readlink "$@"; fi
if [ "$SCENARIO" = pam-wallet ]; then echo /usr/bin/ksecretd; exit 0; fi
if [ "$SCENARIO" = wrong ]; then echo /usr/bin/gnome-keyring-daemon; else echo "$HOME/bin/oo7-daemon"; fi
EOF
chmod +x "$tmp/vela-cpu-check" "$tmp/bin/"*
echo secret-backend=kwallet > "$tmp/config/vela/vela.conf"
[ "$(sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
[ "$(sh "$tmp/oo7")" = 'oo7 auto Vela:GNOME unset' ]
[ "$(cat "$tmp/config/vela/vela.conf")" = secret-backend=kwallet ]

export VELA_SECRET_CONFIGURED=auto XDG_CURRENT_DESKTOP=Vela:GNOME
unset KDE_SESSION_VERSION
status="$XDG_RUNTIME_DIR/vela-credential-compat.status"
state="$XDG_RUNTIME_DIR/vela-session-$WAYLAND_DISPLAY"
owner="$XDG_RUNTIME_DIR/vela-secrets.owner"
hook="$tmp/vela-session-env"
unset VELA_RESTARTED

# Every refused login is followed by the same teardown as the compositor
# and supervisor. No successful hook means no shell or autostart target.
reject()
{
    if sh "$hook" start-secrets 2>"$tmp/error"; then
        echo "accepted $SCENARIO" >&2
        exit 1
    fi
    [ -s "$tmp/error" ]
    if grep -q 'start vela-session.target' "$tmp/calls"; then
        echo "$SCENARIO activated the desktop" >&2
        exit 1
    fi
    sh "$hook" stop
    sh "$hook" stop
}

check_calls()
{
    [ ! -e "$status" ] && [ ! -e "$tmp/prompt" ] && [ ! -e "$tmp/early" ] || exit 1
    [ "$(grep -c 'start vela-secrets.service' "$tmp/calls" || :)" = "$1" ]
    [ "$(grep -c 'stop vela-secrets.service' "$tmp/calls" || :)" = "$2" ]
    if grep -Eq '(start|stop|mask) .*oo7-daemon.service|(start|stop) vela-(gnome|kwallet)|mask .*gnome|StartUnit' "$tmp/calls"; then
        echo "$SCENARIO: touched another provider or fell back" >&2
        exit 1
    fi
}

for SCENARIO in ok standalone; do
    export SCENARIO
    : > "$tmp/calls"
    sh "$hook" start-secrets
    [ "$(cat "$status")" = ok ]
    [ "$(cat "$state"):target" = "$(cat "$owner")" ]
    [ "$owner" -ef "$owner.active" ]
    # A nested supervisor can inherit the login identity on another socket.
    WAYLAND_DISPLAY=wayland-nested sh "$hook" stop
    [ -f "$tmp/started" ] && [ -f "$owner" ] && [ "$(cat "$status")" = ok ] || exit 1
    # A private login starting between a regular launcher and its hook
    # must also prevent the regular shell from using the private store.
    code=0
    VELA_SECRET_BACKEND=gnome WAYLAND_DISPLAY=wayland-late sh "$hook" start 2>"$tmp/error" || code=$?
    [ "$code" -eq 80 ]
    # Even a failed lock redirection must not let an ordinary shell use oo7.
    lock="$XDG_RUNTIME_DIR/vela-credential-compat.lock"
    mv "$lock" "$lock.orig"
    mkdir "$lock"
    code=0
    VELA_SECRET_BACKEND=gnome WAYLAND_DISPLAY=wayland-late sh "$hook" start 2>"$tmp/error" || code=$?
    [ "$code" -eq 80 ]
    rmdir "$lock"
    mv "$lock.orig" "$lock"
    VELA_RESTARTED=1 sh "$hook" start-secrets
    [ "$(grep -c 'start vela-session.target' "$tmp/calls")" = 2 ]
    # A desktop that appeared later cannot keep the prototype provider alive.
    SCENARIO=concurrent sh "$hook" stop
    [ ! -f "$tmp/started" ]
    check_calls 1 1
done

for SCENARIO in existing native pending unknown-pending late-pending concurrent stock busy absent race wrong \
    changed unreadable noowner failed skipped late console missing; do
    export SCENARIO
    rm -f "$tmp/read"
    : > "$tmp/calls"
    [ "$SCENARIO" != missing ] || chmod -x "$tmp/bin/oo7-daemon"
    reject
    case "$SCENARIO" in
        race|wrong|changed|noowner|failed|skipped|late|late-pending|console) check_calls 1 1 ;;
        *) check_calls 0 0 ;;
    esac
    if grep -q 'stop vela-session.target' "$tmp/calls"; then exit 1; fi
done
chmod +x "$tmp/bin/oo7-daemon"

# A restart cannot use yesterday's status after the provider changed or
# disappeared. Never replace a missing private service on restart.
for failure in wrong race noowner concurrent pending; do
    SCENARIO=ok sh "$hook" start-secrets
    : > "$tmp/calls"
    SCENARIO=$failure VELA_RESTARTED=1 reject
    check_calls 0 1
done

# No service survives a lost state file. A missing proof blocks restarting
# desktop clients but the surviving user-wide claim still covers logout.
for record in "$state" "$owner" "$owner.active"; do
    SCENARIO=ok sh "$hook" start-secrets
    : > "$tmp/calls"
    rm -f "$record"
    SCENARIO=ok VELA_RESTARTED=1 reject
    check_calls 0 1
    [ ! -f "$tmp/started" ] && [ ! -f "$tmp/environment" ] || exit 1
    [ ! -e "$owner" ] && [ ! -e "$owner.active" ] && [ ! -e "$state" ] || exit 1
    grep -q 'stop vela-session.target' "$tmp/calls"
done

# A failed login must neither publish success nor strand shared variables.
for SCENARIO in no-state no-env import-failed kde-refused no-claim no-status; do
    export SCENARIO
    : > "$tmp/calls"
    reject
    [ ! -f "$tmp/environment" ] && [ ! -e "$state" ] && [ ! -e "$owner" ] || exit 1
    case "$SCENARIO" in
        no-state|no-env)
            check_calls 0 0
            if grep -q 'import-environment' "$tmp/calls"; then exit 1; fi ;;
        no-claim|no-status) check_calls 1 1 ;;
        *) check_calls 0 0 ;;
    esac
done

# Simulate a full runtime directory after oo7 starts and two refused stops.
# A regular launcher must not let the ordinary selector adopt this service.
: > "$tmp/calls"
if SCENARIO=no-claim sh "$hook" start-secrets 2>"$tmp/error"; then exit 1; fi
for attempt in 1 2; do
    if SCENARIO=stop-refused sh "$hook" stop 2>"$tmp/error"; then exit 1; fi
    [ -e "$owner" ] && [ -f "$tmp/started" ] || exit "$attempt"
done
for SCENARIO in concurrent stale stop-refused; do
    export SCENARIO
    if sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
    [ ! -s "$tmp/output" ] && [ -e "$owner" ] && [ -f "$tmp/started" ] || exit 1
done
SCENARIO=ok
[ "$(sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
[ ! -e "$owner" ] && [ ! -f "$tmp/started" ] || exit 1
check_calls 1 4
sh "$hook" stop

# Even when logind has closed the old login, its delayed supervisor may
# retain a valid display token. A new login owns the user-wide unit.
: > "$tmp/calls"
SCENARIO=ok sh "$hook" start-secrets
rm -f "$tmp/started"
SCENARIO=ok VELA_LOGIN_ID=new WAYLAND_DISPLAY=wayland-new sh "$hook" start-secrets
: > "$tmp/calls"
sh "$hook" stop
VELA_SECRET_BACKEND=kwallet sh "$hook" stop
[ -f "$tmp/started" ] && [ "$(cat "$status")" = ok ] || exit 1
if grep -Eq 'stop |unset-environment' "$tmp/calls"; then exit 1; fi
VELA_LOGIN_ID=new WAYLAND_DISPLAY=wayland-new sh "$hook" stop
check_calls 0 1
rm -f "$state" "$state.env"

# An earlier login's records do not authorize a new launcher on its display.
echo previous:token > "$state"
echo previous:token > "$owner"
echo ok > "$status"
: > "$tmp/calls"
SCENARIO=stale reject
[ "$(cat "$state")" = previous:token ]
[ "$(cat "$owner")" = previous:token ]
[ "$(cat "$status")" = ok ]
if grep -Eq 'stop |start |import-environment' "$tmp/calls"; then exit 1; fi
# Once the stale target and provider are gone the new login can use the
# display. The obsolete supervisor cannot tear down the new service.
SCENARIO=ok sh "$hook" start-secrets
VELA_LOGIN_ID=previous sh "$hook" stop
[ -f "$tmp/started" ]
sh "$hook" stop
check_calls 1 1

# If the manager refused the first stop, the supervisor's final stop still
# owns the record. A subsequent stop is a no-op.
: > "$tmp/calls"
SCENARIO=ok sh "$hook" start-secrets
if SCENARIO=stop-refused sh "$hook" stop 2>"$tmp/error"; then exit 1; fi
[ -f "$owner" ]
sh "$hook" stop
sh "$hook" stop
[ ! -e "$owner" ]
check_calls 1 2
: > "$tmp/calls"
SCENARIO=ok VELA_RESTARTED=1 reject
check_calls 0 0

# Failure to submit the session target is also fatal.
: > "$tmp/calls"
if SCENARIO=target sh "$hook" start-secrets 2>"$tmp/error"; then exit 1; fi
sh "$hook" stop
check_calls 1 1

# Track the shared target across calls. Two failed service stops after a
# successful login must release the target and preserve the private claim.
touch "$tmp/track-target"
SCENARIO=ok
sh "$hook" start-secrets
[ -f "$tmp/active-target" ]
for attempt in 1 2; do
    if SCENARIO=stop-refused sh "$hook" stop 2>"$tmp/error"; then exit 1; fi
    [ -e "$owner" ] && [ -f "$tmp/started" ] && [ ! -e "$tmp/active-target" ] || exit "$attempt"
done
[ "$(sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
[ ! -e "$owner" ] && [ ! -e "$owner.active" ] && [ ! -e "$tmp/started" ] || exit 1

# A missed logout can leave both the private service and Vela target.
# Another desktop (including a console desktop) or a live supervisor on
# this display still forbids recovery, even when logind reports only ttys.
sh "$hook" start-secrets
: > "$tmp/calls"
for conflict in concurrent holder queued; do
    if SCENARIO="$conflict" sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
done
(
    flock -x 7
    if SCENARIO="tty" sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
) 7>"$XDG_RUNTIME_DIR/$WAYLAND_DISPLAY.lock"
cp "$state" "$tmp/old-state"
echo replacement:login > "$state"
if sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
mv "$tmp/old-state" "$state"
if grep -q ' stop ' "$tmp/calls"; then exit 1; fi
[ -e "$owner" ] && [ -e "$tmp/active-target" ] && [ -e "$tmp/started" ] || exit 1
if SCENARIO=target-stop-refused sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
[ -e "$owner" ]
[ "$(sh "$tmp/oo7")" = 'oo7 auto Vela:GNOME unset' ]
[ ! -e "$owner" ] && [ ! -e "$tmp/active-target" ] && [ ! -e "$tmp/started" ] || exit 1

# A downgrade removes both the optional helper and unit. Do not lose the
# record if the manager cannot yet rule out a surviving private process.
mv "$tmp/credential-compat/start-secrets" "$tmp/optional"
echo stale:trial:target > "$owner"
: > "$tmp/calls"
touch "$tmp/started"
if SCENARIO=absent sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
[ -e "$owner" ]
rm -f "$tmp/started"
[ "$(SCENARIO=absent sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
[ ! -e "$owner" ]
echo stale:trial:target > "$owner.active"
[ "$(SCENARIO=removed sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
[ ! -e "$owner.active" ]
echo stale:trial:target > "$owner"
for conflict in missing-queued missing-failed; do
    if SCENARIO="$conflict" sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
    [ -e "$owner" ]
done
[ "$(SCENARIO=missing-inactive sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
echo stale:trial:target > "$owner"
[ "$(SCENARIO=pam-wallet sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
if grep -q ' stop ' "$tmp/calls"; then exit 1; fi
mv "$tmp/optional" "$tmp/credential-compat/start-secrets"

# A removed unit file can leave an active service until the manager stops
# it. The recorded session alone cannot prove the identity of a survivor.
sh "$hook" start-secrets
mv "$tmp/credential-compat/start-secrets" "$tmp/optional"
: > "$tmp/calls"
if SCENARIO=missing-mismatch sh "$tmp/compat" > "$tmp/output"; then exit 1; fi
if grep -q 'stop vela-secrets.service' "$tmp/calls"; then exit 1; fi
[ -f "$owner" ] && [ -f "$tmp/started" ] || exit 1
[ "$(SCENARIO=missing-live sh "$tmp/compat")" = 'kwallet 1 Vela:KDE 6' ]
[ ! -e "$owner" ] && [ ! -e "$tmp/started" ] || exit 1
mv "$tmp/optional" "$tmp/credential-compat/start-secrets"

# Suspend the regular worker after its hook returns and before it requests
# the shared target. Only that login may proceed until logout, even if it
# came from a tty and has no bus owner yet.
cat >> "$tmp/credential-compat/ensure-backend" <<'EOF'
vela_credential_kwallet_provider()
{
    touch "$HOME/waiting"
    while [ -e "$HOME/pause" ]; do /bin/sleep 0.01; done
    echo mock
}
vela_credential_ensure()
{
    vela_credential_write_status ok ''
}
EOF
SCENARIO="tty"
: > "$tmp/calls"
touch "$tmp/pause"
ordinary()
{
    VELA_SECRET_BACKEND=kwallet VELA_LOGIN_ID=fromtty XDG_SESSION_ID=other WAYLAND_DISPLAY=wayland-A "$@"
}
ordinary sh -c '. "$0"; touch "$HOME/returned"; wait' "$hook" start &
worker=$!
trap 'rm -f "$tmp/pause"; wait "$worker" || :; rm -rf "$tmp"' EXIT
for attempt in $(seq 1 300); do
    if [ -e "$tmp/returned" ] && [ -e "$tmp/waiting" ]; then break; fi
    /bin/sleep 0.01
done
[ -e "$tmp/returned" ] && [ -e "$tmp/waiting" ] || exit 1
reject
if grep -Eq 'start vela-secrets.service| stop |unset-environment' "$tmp/calls"; then exit 1; fi
rm "$tmp/pause"
wait "$worker"
trap 'rm -rf "$tmp"' EXIT
[ "$(grep -c 'start vela-session.target' "$tmp/calls")" = 1 ]
[ -f "$tmp/active-target" ]
ordinary sh "$hook" stop

# Reverse the order. The ordinary startup fails before scheduling a worker
# and its delayed stop cannot act on the private service or the target.
: > "$tmp/calls"
sh "$hook" start-secrets
code=0
ordinary sh "$hook" start 2>"$tmp/error" || code=$?
[ "$code" -eq 80 ]
ordinary sh "$hook" stop
[ "$(grep -c 'start vela-session.target' "$tmp/calls")" = 1 ]
[ -e "$owner" ] && [ -e "$tmp/started" ] && [ -e "$tmp/active-target" ] || exit 1
sh "$hook" stop
