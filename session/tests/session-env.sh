#!/bin/sh
# SPDX-FileCopyrightText: 2026 Vela contributors
# SPDX-License-Identifier: GPL-3.0-or-later
#
# vela-session-env against a stateful mock of the user manager's environment:
# on exit Vela removes what it imported, but never the variables another
# session (GNOME, Plasma) set in the same manager after Vela started.
# Usage: session-env.sh SESSION_ENV_HOOK
set -eu

# The developer's own Vela session must not leak into the mocks.
unset VELA_LOGIN_ID XDG_SESSION_ID

hook=$1
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT
mockbin="$tmp/bin"
mkdir -p "$mockbin" "$tmp/runtime"
chmod 700 "$tmp/runtime"
manager="$tmp/manager-environment"

# systemctl --user {import,unset,show}-environment on a file; the rest succeeds.
cat > "$mockbin/systemctl" <<'EOF'
#!/bin/sh
printf '%s\n' "$*" >> "$MOCK_CALLS"
printf '%s\n' "$*" >> "${0%/*}/../all-calls"
[ "$1" = --user ] && shift
[ "$1" = -q ] && shift
command=$1
shift
case "$command" in
import-environment)
    for name in "$@"; do
        eval "value=\${$name-}"
        grep -v "^$name=" "$MOCK_MANAGER" > "$MOCK_MANAGER.new" || :
        printf '%s=%s\n' "$name" "$value" >> "$MOCK_MANAGER.new"
        mv "$MOCK_MANAGER.new" "$MOCK_MANAGER"
    done
    if [ "${MOCK_IMPORT_RACE:-0}" = 1 ]; then
        sed -i 's/^WAYLAND_DISPLAY=.*/WAYLAND_DISPLAY=wayland-9/;s/^XDG_CURRENT_DESKTOP=.*/XDG_CURRENT_DESKTOP=KDE/' "$MOCK_MANAGER"
    fi ;;
unset-environment)
    [ "${MOCK_UNSET_FAIL:-0}" = 0 ] || exit 1
    for name in "$@"; do
        case "$name" in
            *=*) grep -Fqx -e "$name" "$MOCK_MANAGER" || continue; name=${name%%=*} ;;
        esac
        grep -v "^$name=" "$MOCK_MANAGER" > "$MOCK_MANAGER.new" || :
        mv "$MOCK_MANAGER.new" "$MOCK_MANAGER"
    done ;;
show-environment)
    [ "${MOCK_SHOW_FAIL:-0}" = 0 ] || exit 1
    # systemctl quotes values containing whitespace.
    sort "$MOCK_MANAGER" | sed "s/^XCURSOR_THEME=Fancy Cursor$/XCURSOR_THEME=\$'Fancy Cursor'/" ;;
show)
    case "$*" in
        *RequisiteOf*) printf '%s\n' "${MOCK_PINNING-}"; exit ;;
        *RequiredBy*)
            [ "${MOCK_HOLDERS_FAIL:-0}" = 0 ] || exit 1
            printf '%s\n' 'plasma-workspace.target' 'plasma-workspace.target vela-session.target' ''
            exit ;;
        *'-p Job '*plasma-workspace.target)
            printf 'ActiveState=%s\nJob=%s\n' "${MOCK_HOLDER_STATE:-inactive}" "${MOCK_HOLDER_JOB-}"
            exit ;;
    esac
    # One answer per call: still stopping while MOCK_STOPPING has lines.
    if [ -n "${MOCK_STOPPING:-}" ] && [ -s "$MOCK_STOPPING" ]; then
        sed -i 1d "$MOCK_STOPPING"
        printf '%s\n' inactive inactive deactivating
    else
        printf '%s\n' inactive inactive inactive
    fi ;;
is-active)
    case "$*" in
        *vela-session.target) [ "${MOCK_VELA_TARGET_ACTIVE:-0}" = 1 ] ;;
        *) [ "${MOCK_GRAPHICAL_ACTIVE:-0}" = 1 ] ;;
    esac
    exit ;;
esac
exit 0
EOF
# The credential check finds the selected provider already running.
cat > "$mockbin/busctl" <<'EOF'
#!/bin/sh
printf 'busctl %s\n' "$*" >> "$MOCK_CALLS"
case "$*" in
    *NameHasOwner*) printf '%s\n' 'b true' ;;
    *) printf '%s\n' 'u 1234' ;;
esac
EOF
# logind: this login (c2) and MOCK_OTHER_SESSION, "TYPE STATE" of c3.
# A later launch replaces this login right after its worker checked it.
cat > "$mockbin/cat" <<'EOF'
#!/bin/sh
if [ "$#" -eq 1 ] && [ -n "${MOCK_REPLACE_AFTER_READ:-}" ] && [ "$1" = "$MOCK_REPLACE_AFTER_READ" ] &&
    [ ! -e "$1.replaced" ]; then
    /bin/cat "$1"
    : > "$1.replaced"
    printf '%s\n' replacement:login > "$1"
    exit 0
fi
exec /bin/cat "$@"
EOF
cat > "$mockbin/loginctl" <<'EOF'
#!/bin/sh
case "$*" in
    show-user*)
        if [ -n "${MOCK_OTHER_LATER:-}" ] && [ ! -e "$MOCK_OTHER_LATER" ]; then
            : > "$MOCK_OTHER_LATER"
            echo c2
        elif [ -n "${MOCK_OTHER_SESSION:-}" ]; then
            echo 'c2 c3'
        else
            echo c2
        fi ;;
    'show-session c3 -p Type --value') echo "${MOCK_OTHER_SESSION%% *}" ;;
    'show-session c3 -p State --value') echo "${MOCK_OTHER_SESSION#* }" ;;
    *) echo active ;;
esac
EOF
cat > "$mockbin/readlink" <<'EOF'
#!/bin/sh
printf '%s\n' /usr/bin/ksecretd
EOF
for tool in dbus-update-activation-environment notify-send vela-settings; do
    printf '#!/bin/sh\nexit 0\n' > "$mockbin/$tool"
done
chmod 700 "$mockbin/"*
export PATH="$mockbin:$PATH" MOCK_MANAGER="$manager" MOCK_CALLS="$tmp/systemctl-calls"
XDG_RUNTIME_DIR="$tmp/runtime"

# Only the session's own variables: nothing from the developer's desktop.
vela_env()
{
    env -i PATH="$PATH" HOME="$tmp" MOCK_MANAGER="$MOCK_MANAGER" MOCK_CALLS="$MOCK_CALLS" \
        VELA_LOGIN_ID="${VELA_LOGIN_ID-}" XDG_SESSION_ID="${XDG_SESSION_ID-}" \
        MOCK_VELA_TARGET_ACTIVE="${MOCK_VELA_TARGET_ACTIVE:-0}" MOCK_UNSET_FAIL="${MOCK_UNSET_FAIL:-0}" \
        MOCK_PINNING="${MOCK_PINNING-xdg-desktop-portal.service}" \
        MOCK_HOLDER_STATE="${MOCK_HOLDER_STATE-}" MOCK_HOLDER_JOB="${MOCK_HOLDER_JOB-}" MOCK_HOLDERS_FAIL="${MOCK_HOLDERS_FAIL:-0}" \
        MOCK_OTHER_LATER="${MOCK_OTHER_LATER-}" MOCK_OTHER_SESSION="${MOCK_OTHER_SESSION-}" MOCK_SHOW_FAIL="${MOCK_SHOW_FAIL:-0}" \
        MOCK_STOPPING="${MOCK_STOPPING-}" MOCK_REPLACE_AFTER_READ="${MOCK_REPLACE_AFTER_READ-}" \
        MOCK_GRAPHICAL_ACTIVE="${MOCK_GRAPHICAL_ACTIVE:-0}" XDG_RUNTIME_DIR="$XDG_RUNTIME_DIR" \
        VELA_SECRET_BACKEND=kwallet VELA_SECRET_CONFIGURED=1 \
        MOCK_IMPORT_RACE="${MOCK_IMPORT_RACE:-0}" XCURSOR_THEME="Fancy Cursor" \
        WAYLAND_DISPLAY="${MOCK_WAYLAND:-wayland-7}" DISPLAY="${MOCK_DISPLAY-:3}" XDG_CURRENT_DESKTOP=Vela:KDE \
        KDE_SESSION_VERSION=6 XDG_SESSION_TYPE=wayland XDG_SESSION_DESKTOP=vela \
        QT_QPA_PLATFORMTHEME=kde "$@"
}
hook_start()
{
    # The hook's credential worker runs in the background: wait for it.
    vela_env sh -c '. "$0"; wait' "$hook" start
}
hook_stop()
{
    vela_env sh "$hook" stop
}
has()
{
    grep -Fqx -e "$1" "$manager"
}
fail()
{
    echo "session-env: $*" >&2
    sort "$manager" >&2
    exit 1
}

# 1. Vela alone: everything it imported is removed, other variables stay.
printf '%s\n' SSH_AUTH_SOCK=/run/user/1000/ssh PATH=/usr/bin > "$manager"
hook_start
has WAYLAND_DISPLAY=wayland-7 || fail "start did not import WAYLAND_DISPLAY"
has VELA_SECRET_BACKEND=kwallet || fail "start did not import VELA_SECRET_BACKEND"
hook_stop
for name in WAYLAND_DISPLAY DISPLAY XDG_CURRENT_DESKTOP KDE_SESSION_VERSION \
    VELA_SECRET_BACKEND XDG_SESSION_TYPE XDG_SESSION_DESKTOP QT_QPA_PLATFORMTHEME; do
    ! grep -q "^$name=" "$manager" || fail "alone: $name left after stop"
done
has SSH_AUTH_SOCK=/run/user/1000/ssh || fail "alone: unrelated variable removed"
[ ! -e "$XDG_RUNTIME_DIR/vela-session-wayland-7.env" ] || fail "record not removed"

# 2. Plasma logs in after Vela and imports its own environment, partly with
# the same values. Vela's exit must leave Plasma's session intact and remove
# only what can be Vela's alone.
: > "$manager"
hook_start
for line in WAYLAND_DISPLAY=wayland-1 XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=plasma \
    KDE_SESSION_VERSION=6 XDG_SESSION_TYPE=wayland; do
    grep -v "^${line%%=*}=" "$manager" > "$manager.new" || :
    printf '%s\n' "$line" >> "$manager.new"
    mv "$manager.new" "$manager"
done
hook_stop
for line in WAYLAND_DISPLAY=wayland-1 XDG_CURRENT_DESKTOP=KDE XDG_SESSION_DESKTOP=plasma \
    KDE_SESSION_VERSION=6 XDG_SESSION_TYPE=wayland QT_QPA_PLATFORMTHEME=kde; do
    has "$line" || fail "after Plasma: Vela's stop removed $line"
done
! grep -q '^VELA_SECRET_BACKEND=' "$manager" || fail "after Plasma: VELA_SECRET_BACKEND left"

# 3. A GNOME session came and went (its exit unsets WAYLAND_DISPLAY) but left
# XDG_CURRENT_DESKTOP=GNOME: Vela neither removes GNOME's value nor claims
# the display; its own marker still goes.
: > "$manager"
hook_start
grep -v '^WAYLAND_DISPLAY=' "$manager" | grep -v '^XDG_CURRENT_DESKTOP=' > "$manager.new" || :
printf '%s\n' XDG_CURRENT_DESKTOP=GNOME >> "$manager.new"
mv "$manager.new" "$manager"
hook_stop
has XDG_CURRENT_DESKTOP=GNOME || fail "after GNOME: removed GNOME's XDG_CURRENT_DESKTOP"
! grep -q '^VELA_SECRET_BACKEND=' "$manager" || fail "after GNOME: VELA_SECRET_BACKEND left"

# 4. Another graphical session was active when Vela started: nothing is
# imported, and stop touches nothing.
printf '%s\n' WAYLAND_DISPLAY=wayland-0 XDG_CURRENT_DESKTOP=GNOME > "$manager"
cp "$manager" "$tmp/before"
export MOCK_GRAPHICAL_ACTIVE=1
hook_start
hook_stop
unset MOCK_GRAPHICAL_ACTIVE
cmp -s "$manager" "$tmp/before" || fail "concurrent: manager environment changed"

# 5. A session started by an older Vela (no record): stop leaves the
# manager but still tears down Vela's own units.
printf '%s\n' WAYLAND_DISPLAY=wayland-7 XDG_CURRENT_DESKTOP=Vela:KDE > "$manager"
cp "$manager" "$tmp/before"
printf '%s\n' legacy-token > "$XDG_RUNTIME_DIR/vela-session-wayland-7"
: > "$MOCK_CALLS"
hook_stop
cmp -s "$manager" "$tmp/before" || fail "legacy: manager environment changed without a record"
grep -q 'stop vela-gnome-keyring-compat.service vela-kwallet-compat.service' "$MOCK_CALLS" ||
    fail "legacy: compatibility services left running"
grep -q 'stop vela-session.target' "$MOCK_CALLS" || fail "legacy: vela-session.target left running"
grep -q 'unmask --runtime app-org.kde.plasma' "$MOCK_CALLS" || fail "legacy: restore mask left"
[ ! -e "$XDG_RUNTIME_DIR/vela-session-wayland-7" ] || fail "legacy: state left"
# A stop from another, newer login on the same display is not this one's.
VELA_LOGIN_ID=first hook_start
: > "$MOCK_CALLS"
VELA_LOGIN_ID=second hook_stop
! grep -q 'vela-session.target' "$MOCK_CALLS" || fail "stopped another login's session"
VELA_LOGIN_ID=first hook_stop

# 6. A login whose stop never ran: the next login on the same display
# removes what it imported and still holds, even what it imports no more.
: > "$manager"
VELA_LOGIN_ID=first hook_start
MOCK_DISPLAY='' VELA_LOGIN_ID=second hook_start
has DISPLAY=:3 && fail "missed stop: the previous login's DISPLAY outlived it"
has WAYLAND_DISPLAY=wayland-7 || fail "missed stop: the new login lost its display"
VELA_LOGIN_ID=second hook_stop
grep -q '^XDG_CURRENT_DESKTOP=' "$manager" && fail "missed stop: new login's variables left"
# With another desktop running, only Vela's markers of the old login go,
# even when that desktop runs on X11 and leaves Vela's WAYLAND_DISPLAY.
VELA_LOGIN_ID=first hook_start
sed -i 's/^DISPLAY=.*/DISPLAY=:0/;s/^XDG_CURRENT_DESKTOP=.*/XDG_CURRENT_DESKTOP=KDE/' "$manager"
MOCK_GRAPHICAL_ACTIVE=1 VELA_LOGIN_ID=second hook_start
has KDE_SESSION_VERSION=6 || fail "missed stop: removed a shared value of another desktop"
has XDG_CURRENT_DESKTOP=KDE || fail "missed stop: removed another desktop's name"
grep -q '^VELA_SECRET_BACKEND=' "$manager" && fail "missed stop: Vela's marker left"
[ ! -e "$XDG_RUNTIME_DIR/vela-session-wayland-7.env" ] || fail "missed stop: record left"

# Another desktop can win between the import and saving the record.
: > "$manager"
MOCK_IMPORT_RACE=1 hook_start
hook_stop
has WAYLAND_DISPLAY=wayland-9 || fail "claimed another desktop's display during import"
has XDG_CURRENT_DESKTOP=KDE || fail "claimed another desktop's name during import"
has KDE_SESSION_VERSION=6 || fail "removed a shared value during import"

# A restart without Xwayland omits DISPLAY. Keep the original value for
# conditional removal, even when the manager quotes other imports.
: > "$manager"
hook_start
MOCK_DISPLAY='' hook_start
hook_stop
has DISPLAY=:3 && fail "restart lost the earlier DISPLAY"
has 'XCURSOR_THEME=Fancy Cursor' && fail "quoted value left behind"
hook_start
MOCK_DISPLAY='' hook_start
sed -i 's/^DISPLAY=.*/DISPLAY=:8/' "$manager"
hook_stop
has DISPLAY=:8 || fail "removed a replaced DISPLAY"

state="$XDG_RUNTIME_DIR/vela-session-wayland-7"

# 7. A session from before an upgrade restarts its compositor: its launcher
# sets no login ID and its own target is still active. It keeps the
# session, and its logout still tears it down.
: > "$manager"
printf '%s\n' legacy-token > "$state"
MOCK_GRAPHICAL_ACTIVE=1 MOCK_VELA_TARGET_ACTIVE=1 hook_start
has WAYLAND_DISPLAY=wayland-7 || fail "pre-upgrade restart: environment not imported"
[ "$(cat "$state")" = legacy-token ] || fail "pre-upgrade restart: state replaced"
: > "$MOCK_CALLS"
hook_stop
grep -q 'stop vela-session.target' "$MOCK_CALLS" || fail "pre-upgrade restart: no teardown"
[ ! -e "$state" ] || fail "pre-upgrade restart: state left"
has WAYLAND_DISPLAY=wayland-7 && fail "pre-upgrade restart: imported environment left"
# A new launcher after the upgrade is a new login.
printf '%s\n' legacy-token > "$state"
VELA_LOGIN_ID=second hook_start
case "$(cat "$state")" in second:*) ;; *) fail "legacy state kept by a new login" ;; esac
VELA_LOGIN_ID=second hook_stop

# 8. An earlier Vela login missed its stop and left its target active.
# With no other login in logind, the new login replaces it.
: > "$manager"
VELA_LOGIN_ID=first hook_start
: > "$MOCK_CALLS"
printf '%s\n' stopping stopping > "$tmp/stopping"
MOCK_STOPPING="$tmp/stopping" MOCK_GRAPHICAL_ACTIVE=1 MOCK_VELA_TARGET_ACTIVE=1 XDG_SESSION_ID=c2 \
    VELA_LOGIN_ID=second hook_start
# The worker submits the stop of the earlier login's target and
# compatibility units, and waits until they are down before it asks who
# owns Secret Service.
stale_stop='--user --no-block stop vela-gnome-keyring-compat.service vela-kwallet-compat.service vela-session.target xdg-desktop-portal.service'
stale_state='--user show -p ActiveState --value vela-gnome-keyring-compat.service vela-kwallet-compat.service vela-session.target graphical-session.target'
stop_line=$(grep -nFx -e "$stale_stop" "$MOCK_CALLS" | cut -d: -f1)
waited=$(grep -cFx -e "$stale_state" "$MOCK_CALLS" || :)
last_wait=$(grep -nFx -e "$stale_state" "$MOCK_CALLS" | tail -1 | cut -d: -f1)
owner_line=$(grep -n '^busctl ' "$MOCK_CALLS" | head -1 | cut -d: -f1)
[ -n "$stop_line" ] || fail "stale target: not replaced"
[ "$waited" -eq 3 ] || fail "stale target: waited $waited times, not until the units stopped"
[ "$stop_line" -lt "$last_wait" ] && [ -n "$owner_line" ] && [ "$last_wait" -lt "$owner_line" ] ||
    fail "stale target: owner checked before its stop"
case "$(cat "$state")" in second:*) ;; *) fail "stale target: new login not recorded" ;; esac
has WAYLAND_DISPLAY=wayland-7 || fail "stale target: environment not imported"
VELA_LOGIN_ID=second hook_stop
# A worker replaced by a later launch after its own check must not stop
# that launch's provider and target.
: > "$manager"
VELA_LOGIN_ID=first hook_start
: > "$MOCK_CALLS"
MOCK_REPLACE_AFTER_READ="$state" MOCK_GRAPHICAL_ACTIVE=1 MOCK_VELA_TARGET_ACTIVE=1 XDG_SESSION_ID=c2 \
    VELA_LOGIN_ID=second hook_start
[ -e "$state.replaced" ] || fail "stale target: the replacement was not simulated"
grep -q 'stop vela-gnome-keyring-compat.service' "$MOCK_CALLS" && fail "stale target: an obsolete worker stopped a later login"
rm -f "$state.replaced"
VELA_LOGIN_ID=replacement hook_stop
# Another desktop in logind, or no answer about it: left alone.
for other in 'wayland online' unknown; do
    : > "$manager"
    VELA_LOGIN_ID=first hook_start
    : > "$MOCK_CALLS"
    if [ "$other" = unknown ]; then
        MOCK_GRAPHICAL_ACTIVE=1 MOCK_VELA_TARGET_ACTIVE=1 VELA_LOGIN_ID=second hook_start
    else
        MOCK_OTHER_SESSION=$other MOCK_GRAPHICAL_ACTIVE=1 MOCK_VELA_TARGET_ACTIVE=1 \
            XDG_SESSION_ID=c2 VELA_LOGIN_ID=second hook_start
    fi
    grep -q 'stop vela-session.target' "$MOCK_CALLS" && fail "replaced the target of another desktop ($other)"
    [ ! -e "$state" ] || fail "another desktop ($other): state written"
done

# 9. A cleanup the manager refuses keeps its record for the next attempt.
: > "$manager"
VELA_LOGIN_ID=first hook_start
MOCK_UNSET_FAIL=1 MOCK_DISPLAY='' VELA_LOGIN_ID=second hook_start
has DISPLAY=:3 || fail "refused cleanup: the mock removed DISPLAY"
VELA_LOGIN_ID=second hook_stop
has DISPLAY=:3 && fail "refused cleanup at login lost the earlier DISPLAY"
VELA_LOGIN_ID=first hook_start
MOCK_UNSET_FAIL=1 VELA_LOGIN_ID=first hook_stop
[ -s "$state.env" ] || fail "refused cleanup at logout lost the record"
VELA_LOGIN_ID=second hook_start
VELA_LOGIN_ID=second hook_stop
grep -q '^XDG_CURRENT_DESKTOP=' "$manager" && fail "refused cleanup at logout: variables left"

# 10. A manager that cannot report its environment: nothing can be
# attributed, so nothing is removed and the record stays for a retry.
: > "$manager"
VELA_LOGIN_ID=first hook_start
MOCK_SHOW_FAIL=1 VELA_LOGIN_ID=first hook_stop
[ -s "$state.env" ] || fail "unreadable manager: record dropped"
has VELA_SECRET_BACKEND=kwallet || fail "unreadable manager: removed values it could not attribute"
VELA_LOGIN_ID=second hook_start
VELA_LOGIN_ID=second hook_stop
grep -q '^DISPLAY=' "$manager" && fail "unreadable manager: the retry left DISPLAY"

# 11. A login on another display retries the records of a finished login
# whose cleanup failed, but never those of a display that still has one.
other_state="$XDG_RUNTIME_DIR/vela-session-wayland-8"
: > "$manager"
VELA_LOGIN_ID=first hook_start
MOCK_UNSET_FAIL=1 VELA_LOGIN_ID=first hook_stop
printf '%s\n' 'masked gnome-keyring-daemon.service' > "$state.units"
: > "$MOCK_CALLS"
MOCK_WAYLAND=wayland-8 MOCK_DISPLAY='' VELA_LOGIN_ID=second hook_start
has DISPLAY=:3 && fail "other display: the finished login's DISPLAY survived"
[ ! -e "$state.env" ] || fail "other display: environment record left"
[ ! -e "$state.units" ] || fail "other display: unit record left"
grep -qx -- '--user -q unmask --runtime gnome-keyring-daemon.service' "$MOCK_CALLS" ||
    fail "other display: masks of the finished login left"
[ -e "$other_state" ] || fail "other display: new login not recorded"
MOCK_WAYLAND=wayland-8 VELA_LOGIN_ID=second hook_stop
: > "$manager"
VELA_LOGIN_ID=first hook_start
printf '%s\n' 'masked gnome-keyring-daemon.service' > "$state.units"
MOCK_WAYLAND=wayland-8 VELA_LOGIN_ID=second hook_start
[ -s "$state.env" ] && [ -s "$state.units" ] || fail "other display: a running login's records touched"
MOCK_WAYLAND=wayland-8 VELA_LOGIN_ID=second hook_stop
VELA_LOGIN_ID=first hook_stop

# 12. The portal of some releases has Requisite=graphical-session.target and
# keeps it active once Vela's target is gone. Logout stops the portal too, and
# never the target, unless another desktop uses it: one that logind lists, or
# one started from a text console, which logind calls "tty" but whose units hold
# the target.
own_stop='--user --no-block stop vela-session.target'
: > "$manager"
export XDG_SESSION_ID=c2
for case in alone unpinned satellite closing console-over wayland x11 console starting unreadable; do
    other='' holder='' job='' pinning=xdg-desktop-portal.service fails=0 expected=$own_stop
    case "$case" in
        alone) expected="$own_stop xdg-desktop-portal.service" ;;
        unpinned) pinning='' ;;
        # A unit that both binds and pins the target, like xwayland-satellite.
        satellite) holder=active pinning='a.service plasma-workspace.target' expected="$own_stop $pinning" ;;
        # A desktop that is logging out no longer needs the target.
        closing) other='wayland closing' expected="$own_stop xdg-desktop-portal.service" ;;
        console-over) other='tty active' holder=inactive expected="$own_stop xdg-desktop-portal.service" ;;
        wayland) other='wayland online' ;;
        x11) other='x11 active' ;;
        console) other='tty active' holder=active ;;
        # A target has no "activating" state: it waits with a queued job.
        starting) other='tty active' job=412 ;;
        unreadable) fails=1 ;;
    esac
    VELA_LOGIN_ID=first hook_start
    : > "$MOCK_CALLS"
    MOCK_PINNING=$pinning MOCK_OTHER_SESSION=$other MOCK_HOLDER_STATE=$holder MOCK_HOLDER_JOB=$job MOCK_HOLDERS_FAIL=$fails VELA_LOGIN_ID=first hook_stop
    grep -qFx -e "$expected" "$MOCK_CALLS" || fail "logout ($case): wrong units stopped"
done
(unset XDG_SESSION_ID; VELA_LOGIN_ID=first hook_start; : > "$MOCK_CALLS"; VELA_LOGIN_ID=first hook_stop)
grep -qFx -e "$own_stop" "$MOCK_CALLS" || fail "logout without a login ID in logind: wrong units stopped"

# 13. A login while the target of the previous one is still active without
# Vela's (its portal is stopping, or pins it): a normal login, not another
# desktop's. A console desktop that holds it is one.
: > "$MOCK_CALLS"
MOCK_GRAPHICAL_ACTIVE=1 VELA_LOGIN_ID=second hook_start
[ "$(grep -cFx -e "$stale_stop" "$MOCK_CALLS")" -eq 1 ] || fail "leftover target: not replaced"
has WAYLAND_DISPLAY=wayland-7 || fail "leftover target: environment not imported"
VELA_LOGIN_ID=second hook_stop
: > "$MOCK_CALLS"
MOCK_OTHER_SESSION='tty active' MOCK_HOLDER_STATE=active MOCK_GRAPHICAL_ACTIVE=1 MOCK_VELA_TARGET_ACTIVE=1 \
    VELA_LOGIN_ID=third hook_start
grep -q ' stop ' "$MOCK_CALLS" && fail "stopped the target of a console desktop"
[ ! -e "$state" ] || fail "console desktop: state written"
# Something starts the portal again before the target stops: ask again.
: > "$MOCK_CALLS"
seq 12 > "$tmp/stopping"
MOCK_STOPPING="$tmp/stopping" MOCK_GRAPHICAL_ACTIVE=1 VELA_LOGIN_ID=second hook_start
[ "$(grep -cFx -e "$stale_stop" "$MOCK_CALLS")" -eq 2 ] || fail "leftover target: the stop not repeated"
VELA_LOGIN_ID=second hook_stop
# A desktop that appears between the hook's check and the worker's stop keeps
# its portal, and the worker doesn't wait for its target.
: > "$MOCK_CALLS"
MOCK_OTHER_LATER="$tmp/later" MOCK_OTHER_SESSION='wayland online' MOCK_GRAPHICAL_ACTIVE=1 \
    MOCK_VELA_TARGET_ACTIVE=1 VELA_LOGIN_ID=third hook_start
[ -e "$tmp/later" ] || fail "late desktop: not simulated"
grep -q 'stop .*xdg-desktop-portal' "$MOCK_CALLS" && fail "late desktop: its portal stopped"
grep -qFx -e "${stale_stop% xdg-desktop-portal.service}" "$MOCK_CALLS" || fail "late desktop: Vela's old units left"
grep -qFx -e "$stale_state" "$MOCK_CALLS" && fail "late desktop: waited for its target"
VELA_LOGIN_ID=third hook_stop

# Never the shared target itself, in any case above.
! grep -q ' stop .*graphical-session.target' "$tmp/all-calls" || fail "stopped the shared target"

echo "session-env: ok"
