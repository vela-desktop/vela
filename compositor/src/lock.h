// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_LOCK_H
#define VELA_LOCK_H

// Screen lock and inactivity.
//
// The lock is ext-session-lock-v1: a program (vela-lock) asks to lock, and
// from then on the compositor shows only its surfaces, one per output, over
// black. Everything else is off: no windows, no shortcuts, no keyboard for
// apps. It unlocks only when the program says so (right password); if it
// crashes, the screen stays black and locked, and a new lock program can take
// its place (it's relaunched, at most 5 times a minute).
//
// Inactivity: after some minutes without input (10 by default; 0: never) the
// screen locks and, a few seconds later, turns off. Minutes and locking are in
// vela.conf ("screen-off", "lock-on-idle"; VELA_SCREEN_OFF and
// VELA_LOCK_ON_IDLE take precedence). An app can prevent it while showing
// something (a video: idle-inhibit). Apps learn the user is idle through
// ext-idle-notify. Caffeine (quick settings, "caffeine on|off|toggle", with an
// optional duration in minutes: "caffeine on 30") keeps the user "here" until
// turned off or the time runs out: neither of them, nor apps' idle
// notifications. Nested or headless nothing turns off, unless VELA_SCREEN_OFF
// is set (tests; minutes, fractions too).

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>
#include "lock_retry_policy.h"
#include <wayland-server-core.h>

struct vela_buffer;
struct vela_output;
struct vela_rect_node;
struct vela_screensaver;
struct vela_server;
struct vela_tree;
struct wlr_idle_inhibit_manager_v1;
struct wlr_idle_notifier_v1;
struct wlr_session_lock_manager_v1;
struct wlr_session_lock_v1;

#define VELA_LOCK_RESPAWNS 5 // at most, in one minute
#define VELA_CAFFEINE_MAX_MINUTES 1440 // 24 hours, an integer for _Static_assert; fits the event-loop timer

struct vela_lock {
    struct vela_server *server;
    struct wlr_session_lock_manager_v1 *manager;
    struct wlr_session_lock_v1 *lock; // the active lock program, or NULL
    struct vela_tree *backdrop_tree; // at the bottom of the lock layer
    struct vela_rect_node **backdrop; // black, one per output
    int backdrop_count;
    int backdrop_capacity;
    // The outputs that still have to show black before telling the app
    // "locked".
    struct vela_output **waiting;
    int waiting_count;
    int waiting_capacity;
    // The same from the moment the lock engages, lock program or not: once
    // every output has rendered its black backdrop the desktop is hidden,
    // and "watch lock" says so (the shell holds logind's sleep delay until
    // then, docs/start-menu.md §7.1). Reserved like fatal_waiting.
    struct vela_output **hidden_waiting;
    int hidden_waiting_count;
    int hidden_waiting_capacity;
    bool hidden;
    bool sleep_barrier; // no client may unlock until logind recovery
    bool recovery_message; // only the built-in, non-authenticating locker
    bool retiring; // deliberate revocation, outside the crash retry budget
    struct wl_list exiting_launchers; // clean unlocks waiting for their clients to finish
    pid_t launcher_pid; // child process group for a pending locker launch
    // The Wayland connection handed to that launch (WAYLAND_SOCKET). While
    // Vela holds the screen locked, only this client may take the lock: any
    // other could register one and then unlock the desktop.
    struct wl_client *locker_client;
    struct wl_listener locker_client_destroy;
    struct wl_event_source *respawn; // relaunches vela-lock if it goes away
    int64_t respawns[VELA_LOCK_RESPAWNS]; // when (ms), so as not to insist forever
    int respawn_count;
    struct vela_lock_retry retry; // registration timeout and bounded retry/cooldown
    bool fatal_exit_pending; // cannot safely continue this session
    // The fatal path allocates nothing of its own: its timer exists from the
    // start, and fatal_waiting is reserved for every output while locked.
    struct wl_event_source *fatal_timer;
    struct wl_event_source *pointer_retarget_idle; // after output-layout cursor warps
    struct vela_output **fatal_waiting;
    int fatal_waiting_count;
    int fatal_waiting_capacity;
    // An active output could not be tracked: wait for the full timeout
    // instead of ending after the tracked outputs' black frames.
    bool fatal_waiting_incomplete;

    struct wlr_idle_notifier_v1 *idle_notifier;
    bool was_inhibited; // tracks active->inactive transition to rearm idle_timer
    struct wlr_idle_inhibit_manager_v1 *idle_inhibit;
    struct vela_screensaver *screensaver;
    bool dbus_inhibited; // owned by applications, independent of Caffeine
    bool portal_idle;
    bool screensaver_ready;
    int64_t screen_origin_ns;
    struct wl_event_source *idle_timer; // only in the real session
    int screen_off_ms; // 0: never
    bool screen_policy_received;
    bool lock_on_idle;
    bool locking; // locked for inactivity, outputs to turn off shortly
    bool screens_off;
    bool caffeine; // for this session only
    int64_t caffeine_until_ns; // CLOCK_MONOTONIC deadline, 0: no deadline
    int caffeine_duration_s; // originally chosen duration; 0 if indefinite or off
    struct wl_event_source *caffeine_timer; // turns itself off when time is up

    struct wl_listener new_lock;
    struct wl_listener new_surface;
    struct wl_listener unlock;
    struct wl_listener destroy;
    struct wl_listener new_inhibitor;
};

struct vela_lock *vela_lock_create(struct vela_server *server);
void vela_lock_destroy(struct vela_lock *lock);

// Win+L, inactivity, before suspend: starts vela-lock (VELA_LOCK picks
// another).
void vela_lock_screen(struct vela_lock *lock);
// "watch lock": {"locked":…,"hidden":…}, hidden once every output has
// rendered the black backdrop since the lock engaged.
void vela_lock_json(struct vela_server *server, struct vela_buffer *json);
// Hides everything but the lock layer (black until vela-lock shows up) and
// tells the supervisor.
void vela_lock_engage(struct vela_lock *lock);
// Revoke the current locker, including queued unlock requests. A recovery
// client only explains why the password prompt is temporarily unavailable.
void vela_lock_sleep_barrier(struct vela_lock *lock, bool active, bool message);
// Re-evaluates active idle inhibitors + caffeine and updates ext-idle-notify.
void vela_lock_update_idle_inhibit(struct vela_lock *lock);
// The user is here: turns the outputs back on and restarts the wait.
void vela_lock_note_activity(struct vela_lock *lock);
void vela_lock_screen_timeout(struct vela_lock *lock, int ms, bool restart);
// First/last D-Bus inhibitor or a SimulateUserActivity request.
void vela_lock_screensaver_update(struct vela_lock *lock, bool inhibited);
// Caffeine: no inactivity (no lock, outputs on, apps never told idle).
void vela_lock_set_caffeine(struct vela_lock *lock, bool on);
// Caffeine for a while: accept only positive finite minutes and only if its
// expiry timer was armed successfully. On timer failure, fail closed (off).
bool vela_lock_set_caffeine_for(struct vela_lock *lock, double minutes);
// Seconds left (rounded up): 0 when off, -1 when on with no deadline.
int vela_lock_caffeine_remaining_s(struct vela_lock *lock);
// Rereads vela.conf (the "reload-config" command).
void vela_lock_load_settings(struct vela_lock *lock);
// On every delivered frame: the lock waits for black on every output.
void vela_lock_output_rendered(struct vela_lock *lock, struct vela_output *output);
// The outputs changed while locked.
void vela_lock_update_layout(struct vela_lock *lock);

#endif
