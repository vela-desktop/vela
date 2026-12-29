// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "lock.h"
#include "activation.h"
#include "touch.h"
#include "buffer.h"
#include "command.h"
#include "alloc/alloc.h"
#include "lock_retry_policy.h"
#include "lock_state.h"
#include "sleep.h"
#include "power.h"

#include "listen.h"
#include "a11y.h"
#include "switcher.h"
#include "snap.h"
#include "focus.h"
#include "config.h"
#include "error_screen.h"
#include "input.h"
#include "interact.h"
#include "output.h"
#include "process.h"
#include "render/renderer.h"
#include "scene/frame.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "screensaver.h"
#include "bluetooth.h"
#include "path_security.h"
#include "util.h"
#include "view.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <signal.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_idle_inhibit_v1.h>
#include <wlr/types/wlr_idle_notify_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_session_lock_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/util/log.h>

#define SCREEN_OFF_AFTER_LOCK_MS 5000 // locked for inactivity: then it turns off

static int handle_respawn(void *data);

// A surface of the lock program, as large as its output.
struct lock_surface {
    struct vela_server *server;
    struct wlr_session_lock_surface_v1 *wlr;
    struct vela_tree *tree;
    struct vela_surface_node *surface_node;
    struct wl_listener map;
    struct wl_listener destroy;
};

// The layers the lock hides: all but its own.
static void set_desktop_enabled(struct vela_server *server, bool enabled)
{
    struct vela_layers *l = &server->layers;
    struct vela_tree *layers[] = {
        l->background,
        l->bottom,
        l->windows,
        l->windows_out,
        l->top,
        l->fullscreen,
        l->x11_popups,
        l->overlay,
        l->drag,
    };
    for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
        vela_node_set_enabled(&layers[i]->node, enabled);
    }
}

// An unsafe supervisor marker (or a broken retry timer) ends the session.
// First submit an opaque black frame for every active output. Committing a
 // frame isn't proof of physical scanout, so allow another few refresh cycles
 // before exit; a bounded fallback avoids hanging on a failed GPU/connector.
#define VELA_LOCK_FATAL_TIMEOUT_MS 2000
#define VELA_LOCK_FATAL_SCANOUT_GRACE_MS 200

static __attribute__((noreturn)) void lock_unsafe_exit(struct vela_lock *lock)
{
    // Older supervisors do not understand exit 77 (no lock_state page) and
    // would restart unlocked. Their existing SIGTERM handler ends the session
    // instead. Only signal an older supervisor, never a current supervisor or
    // an unsupervised parent process.
    if (!lock->server->lock_state && lock->server->supervised && lock->server->runtime_dir_fd >= 0 && getppid() > 1) {
        kill(getppid(), SIGTERM);
    }
    _exit(VELA_EXIT_LOCK_UNSAFE);
}

static int handle_lock_fatal_exit(void *data)
{
    lock_unsafe_exit(data);
}

// Reserve fatal_waiting for every output, so that the fatal path never has
// to grow it. Called whenever the fatal path becomes reachable (the lock
// engages) and whenever the outputs change while locked.
static void lock_reserve_fatal_waiting(struct vela_lock *lock)
{
    int outputs = wl_list_length(&lock->server->outputs);
    if (outputs > lock->fatal_waiting_capacity) {
        lock->fatal_waiting = vela_grow(lock->fatal_waiting, &lock->fatal_waiting_capacity,
            outputs, sizeof(*lock->fatal_waiting));
    }
    if (outputs > lock->hidden_waiting_capacity) {
        lock->hidden_waiting =
            vela_grow(lock->hidden_waiting, &lock->hidden_waiting_capacity, outputs, sizeof(*lock->hidden_waiting));
    }
}

// "watch lock" learns that the desktop is hidden, or shown again.
static void lock_set_hidden(struct vela_lock *lock, bool hidden)
{
    if (lock->hidden != hidden) {
        lock->hidden = hidden;
        vela_commands_notify(lock->server, "lock");
    }
}

// "watch lock" learns the new state whatever it is: `locked` changed even
// when `hidden` stays false.
static void lock_publish(struct vela_lock *lock, bool hidden)
{
    lock->hidden = hidden;
    vela_commands_notify(lock->server, "lock");
}

static bool lock_hidden_waits_for(const struct vela_lock *lock, const struct vela_output *output)
{
    for (int i = 0; i < lock->hidden_waiting_count; ++i) {
        if (lock->hidden_waiting[i] == output) {
            return true;
        }
    }
    return false;
}

// From the moment the lock engages: wait for every active output to render
// the black backdrop (vela_lock_output_rendered).
static void lock_track_hidden(struct vela_lock *lock)
{
    lock->hidden_waiting_count = 0;
    struct vela_output *output;
    wl_list_for_each(output, &lock->server->outputs, link)
    {
        output->lock_shown = false;
        if (output->wlr->enabled && lock->hidden_waiting_count < lock->hidden_waiting_capacity) {
            lock->hidden_waiting[lock->hidden_waiting_count++] = output;
            vela_output_schedule_frame(output);
        }
    }
    lock_publish(lock, lock->hidden_waiting_count == 0);
}

// An output enabled while locked (plugged in, turned on) is waited for too:
// the desktop isn't hidden, even if it was, until it has drawn the black
// backdrop. One turned off must draw it again when it comes back, and must
// not block pending `hidden` or `locked` notifications while disabled.
static void lock_track_new_outputs(struct vela_lock *lock)
{
    bool added = false;
    struct vela_output *output;
    wl_list_for_each(output, &lock->server->outputs, link)
    {
        if (!output->wlr->enabled) {
            output->lock_shown = false;
            continue;
        }
        if (output->lock_shown || lock_hidden_waits_for(lock, output)
            || lock->hidden_waiting_count >= lock->hidden_waiting_capacity) {
            continue;
        }
        lock->hidden_waiting[lock->hidden_waiting_count++] = output;
        vela_output_schedule_frame(output);
        added = true;
    }
    int kept_hidden = 0;
    for (int i = 0; i < lock->hidden_waiting_count; ++i) {
        if (lock->hidden_waiting[i]->wlr->enabled) {
            lock->hidden_waiting[kept_hidden++] = lock->hidden_waiting[i];
        }
    }
    bool hidden_pruned = kept_hidden != lock->hidden_waiting_count;
    lock->hidden_waiting_count = kept_hidden;
    if (added) {
        lock_set_hidden(lock, false);
    } else if (hidden_pruned && lock->hidden_waiting_count == 0 && lock->server->locked) {
        lock_set_hidden(lock, true);
    }
    if (lock->lock && lock->waiting_count > 0) {
        int kept = 0;
        for (int i = 0; i < lock->waiting_count; ++i) {
            if (lock->waiting[i]->wlr->enabled && !lock->waiting[i]->lock_shown) {
                lock->waiting[kept++] = lock->waiting[i];
            }
        }
        lock->waiting_count = kept;
        if (lock->waiting_count == 0) {
            wlr_session_lock_v1_send_locked(lock->lock);
        }
    }
}

void vela_lock_json(struct vela_server *server, struct vela_buffer *json)
{
    vela_buffer_appendf(json, "{\"locked\":%s,\"hidden\":%s}", server->locked ? "true" : "false",
        server->locked && server->lock->hidden ? "true" : "false");
}

// The fatal path itself allocates nothing (docs/memory-allocation-policy.md,
// "The premise", item 3): the black backdrop is already current (the lock is
// engaged, and every layout change while locked rebuilds it), fatal_waiting
// is reserved, and the timer was created with the lock. What it cannot avoid
// is the frame path that renders the black frames, and libwayland's leave
// events; a crash there restarts locked through the shared lock state.
static void lock_fatal_shutdown(struct vela_lock *lock)
{
    if (lock->fatal_exit_pending) {
        return;
    }
    lock->fatal_exit_pending = true;
    struct vela_server *server = lock->server;
    // Suppress any currently displayed lock-client surfaces as well: a
    // terminal failure must leave only the compositor's opaque backdrop.
    set_desktop_enabled(server, false);
    vela_node_set_enabled(&server->layers.lock->node, true);
    if (lock->lock) {
        struct wlr_session_lock_surface_v1 *surface;
        wl_list_for_each (surface, &lock->lock->surfaces, link) {
            struct lock_surface *mapped = surface->data;
            if (mapped) {
                vela_node_set_enabled(&mapped->tree->node, false);
            }
        }
    }
    wlr_seat_keyboard_clear_focus(server->seat);
    wlr_seat_pointer_clear_focus(server->seat);
    vela_scene_changed(server->scene);
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        if (!output->wlr->enabled || !output->powered) {
            continue;
        }
        if (output->frame) {
            vela_output_frame_damage_whole(output->frame);
        }
        vela_output_schedule_frame(output);
        if (lock->fatal_waiting_count < lock->fatal_waiting_capacity) {
            lock->fatal_waiting[lock->fatal_waiting_count++] = output;
        } else {
            lock->fatal_waiting_incomplete = true; // a missed reservation: never expected
        }
    }
    if (lock->fatal_waiting_count == 0 && !lock->fatal_waiting_incomplete) {
        wlr_log(WLR_ERROR, "Lock: no active outputs to blank before terminating session");
        lock_unsafe_exit(lock);
    }
    if (lock->fatal_waiting_incomplete) {
        wlr_log(WLR_ERROR, "Lock: not every output is tracked; waiting for the full blackout timeout");
    }
    if (!lock->fatal_timer ||
        wl_event_source_timer_update(lock->fatal_timer, VELA_LOCK_FATAL_TIMEOUT_MS) < 0) {
        wlr_log_errno(WLR_ERROR, "Lock: cannot schedule bounded session shutdown");
        lock_unsafe_exit(lock);
    }
    wlr_log(WLR_ERROR, "Lock: ending session after the black backdrop is committed");
}

// The launch's connection stops being trusted: a later attempt gets a new
// one. The client itself goes when its process does.
static void lock_forget_locker_client(struct vela_lock *lock)
{
    if (!lock->locker_client) {
        return;
    }
    lock->locker_client = NULL;
    wl_list_remove(&lock->locker_client_destroy.link);
    wl_list_init(&lock->locker_client_destroy.link);
}

static void handle_locker_client_destroy(struct wl_listener *listener, void *data)
{
    struct vela_lock *lock = wl_container_of(listener, lock, locker_client_destroy);
    lock_forget_locker_client(lock);
}

static void signal_launcher(pid_t pid)
{
    // Signal before reaping to prevent PID reuse across retries.
    if (kill(-pid, SIGKILL) < 0 && errno != ESRCH) {
        wlr_log_errno(WLR_ERROR, "Lock: failed to stop launcher process group");
    }
    if (kill(pid, SIGKILL) < 0 && errno != ESRCH) {
        wlr_log_errno(WLR_ERROR, "Lock: failed to stop launcher");
    }
}

static void stop_launcher(pid_t pid)
{
    signal_launcher(pid);
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) {}
}

static void lock_stop_launcher(struct vela_lock *lock)
{
    if (lock) {
        lock_forget_locker_client(lock);
        if (lock->launcher_pid > 0) {
            stop_launcher(lock->launcher_pid);
            lock->launcher_pid = 0;
        }
    }
}

// The client must receive the roundtrip after unlock_and_destroy before it
// can finish. Keep its PID unreaped until the grace period ends, so cleanup
// also covers surviving members of the original launcher's process group.
struct exiting_launcher {
    struct wl_list link;
    struct wl_event_source *timer;
    pid_t pid;
};

static void forget_exiting_launcher(struct exiting_launcher *launcher)
{
    wl_event_source_remove(launcher->timer);
    wl_list_remove(&launcher->link);
    free(launcher);
}

static int finish_launcher(void *data)
{
    struct exiting_launcher *launcher = data;
    signal_launcher(launcher->pid);
    pid_t done;
    do {
        done = waitpid(launcher->pid, NULL, WNOHANG);
    } while (done < 0 && errno == EINTR);
    if (done == 0 && wl_event_source_timer_update(launcher->timer, 50) == 0) {
        return 0;
    }
    if (done == 0) {
        stop_launcher(launcher->pid);
    }
    forget_exiting_launcher(launcher);
    return 0;
}

static void allow_launcher_exit(struct vela_lock *lock)
{
    lock_forget_locker_client(lock);
    if (!lock->launcher_pid) {
        return;
    }
    struct exiting_launcher *launcher = VELA_NEW(struct exiting_launcher);
    launcher->pid = lock->launcher_pid;
    launcher->timer = wl_event_loop_add_timer(lock->server->loop, finish_launcher, launcher);
    if (!launcher->timer || wl_event_source_timer_update(launcher->timer, lock->retiring ? 1 : 1000) < 0) {
        if (launcher->timer) {
            wl_event_source_remove(launcher->timer);
        }
        free(launcher);
        if (lock->retiring) {
            signal_launcher(lock->launcher_pid);
            waitpid(lock->launcher_pid, NULL, WNOHANG);
            lock->launcher_pid = 0;
            lock_fatal_shutdown(lock);
        } else {
            lock_stop_launcher(lock);
        }
        return;
    }
    wl_list_insert(&lock->exiting_launchers, &launcher->link);
    lock->launcher_pid = 0;
}

// The locker gets a connection of its own, already open (WAYLAND_SOCKET):
// the compositor then knows which client it launched. Everything the child
// needs is prepared before fork(): the compositor has other threads.
static void lock_start_launcher(struct vela_lock *lock, const char *command)
{
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) != 0) {
        wlr_log_errno(WLR_ERROR, "Lock: unable to create the locker's connection");
        return; // retry already scheduled
    }
    char wrapped[PATH_MAX + 128];
    if (!vela_format(wrapped, sizeof(wrapped), "export WAYLAND_SOCKET=%d; unset QT_WAYLAND_RECONNECT; %s; %s", pair[1],
            lock->recovery_message ? "export VELA_LOCK_RECOVERY=1" : "unset VELA_LOCK_RECOVERY", command)) {
        wlr_log(WLR_ERROR, "Lock: locker command too long");
        close(pair[0]);
        close(pair[1]);
        return;
    }
    struct wl_client *client = wl_client_create(lock->server->display, pair[0]);
    if (!client) {
        wlr_log_errno(WLR_ERROR, "Lock: unable to create the locker's client");
        close(pair[0]);
        close(pair[1]);
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        wlr_log_errno(WLR_ERROR, "Lock: unable to launch locker");
        close(pair[1]);
        wl_client_destroy(client);
        return; // retry already scheduled
    }
    if (pid == 0) {
        // Async-signal-safe only: keep the locker's end across exec.
        if (fcntl(pair[1], F_SETFD, 0) != 0) {
            _exit(127);
        }
        vela_exec_shell(wrapped);
    }
    close(pair[1]);
    lock->launcher_pid = pid;
    lock->locker_client = client;
    lock->locker_client_destroy.notify = handle_locker_client_destroy;
    wl_client_add_destroy_listener(client, &lock->locker_client_destroy);
}

// All retry paths share this arm operation, including crashes after registration.
static bool lock_arm_retry(struct vela_lock *lock, int delay_ms)
{
    if (!lock->respawn) {
        lock->respawn = wl_event_loop_add_timer(lock->server->loop, handle_respawn, lock);
    }
    if (!lock->respawn || wl_event_source_timer_update(lock->respawn, delay_ms) < 0) {
        wlr_log_errno(WLR_ERROR, "Lock: retry timer unavailable; ending session safely");
        lock_fatal_shutdown(lock);
        return false;
    }
    lock->retry.scheduled = true;
    return true;
}

static void place_surface(struct lock_surface *surface)
{
    struct wlr_box box = { 0 };
    wlr_output_layout_get_box(surface->server->output_layout, surface->wlr->output, &box);
    vela_node_set_position(&surface->tree->node, box.x, box.y);
    if (box.width > 0 && box.height > 0) {
        wlr_session_lock_surface_v1_configure(surface->wlr, (uint32_t)box.width, (uint32_t)box.height);
    }
}

/** Focus a newly mapped locker surface even for a stationary pointer. */
static void handle_surface_map(struct wl_listener *listener, void *data)
{
    struct lock_surface *surface = wl_container_of(listener, surface, map);
    struct vela_server *server = surface->server;
    // The keyboard goes to the output where the mouse is (or the first).
    struct vela_output *under = vela_output_under_cursor(server);
    if (!server->seat->keyboard_state.focused_surface || (under && under->wlr == surface->wlr->output)) {
        vela_input_keyboard_enter(server->input, surface->wlr->surface);
    }
    // A stationary pointer must receive focus without an artificial motion.
    vela_interact_retarget_lock_pointer(server);
    vela_scene_changed(server->scene);
}

/**
 * After the lock surface with the keyboard went away with its output, give
 * the keyboard to another one of the same locker: under the mouse, or any
 * that is left. Otherwise the password can't be typed until a click.
 */
static void refocus_keyboard(struct vela_server *server, const struct wlr_session_lock_surface_v1 *gone)
{
    struct vela_lock *lock = server->lock;
    // Unlocked, or the locker itself is going away, or nothing it draws may
    // be shown any more.
    if (!server->locked || !lock->lock || lock->fatal_exit_pending) {
        return;
    }
    const struct vela_output *under = vela_output_under_cursor(server);
    struct wlr_surface *next = NULL;
    struct wlr_session_lock_surface_v1 *surface;
    wl_list_for_each(surface, &lock->lock->surfaces, link)
    {
        if (surface == gone || !surface->surface->mapped) {
            continue;
        }
        if (under && under->wlr == surface->output) {
            next = surface->surface;
            break;
        }
        if (!next) {
            next = surface->surface;
        }
    }
    if (next) {
        vela_input_keyboard_enter(server->input, next);
    }
}

/** Move focus off a removed lock surface before destroying its scene nodes. */
static void handle_surface_destroy(struct wl_listener *listener, void *data)
{
    struct lock_surface *surface = wl_container_of(listener, surface, destroy);
    struct vela_server *server = surface->server;
    struct wlr_seat *seat = server->seat;
    if (seat->keyboard_state.focused_surface == surface->wlr->surface) {
        wlr_seat_keyboard_clear_focus(seat);
        refocus_keyboard(server, surface->wlr);
    }
    if (seat->pointer_state.focused_surface == surface->wlr->surface) {
        wlr_seat_pointer_clear_focus(seat);
    }
    wl_list_remove(&surface->map.link);
    wl_list_remove(&surface->destroy.link);
    vela_node_destroy(&surface->surface_node->node);
    vela_node_destroy(&surface->tree->node);
    free(surface);
    // A different mapped lock surface may now be under the pointer.
    vela_interact_retarget_lock_pointer(server);
}

static void handle_new_surface(struct wl_listener *listener, void *data)
{
    struct vela_lock *lock = wl_container_of(listener, lock, new_surface);
    struct wlr_session_lock_surface_v1 *wlr = data;
    struct lock_surface *surface = VELA_NEW(struct lock_surface);
    surface->server = lock->server;
    surface->wlr = wlr;
    surface->tree = vela_tree_create(lock->server->layers.lock);
    surface->surface_node = vela_surface_node_create(surface->tree, wlr->surface);
    wlr->data = surface;
    place_surface(surface);
    vela_listen(&wlr->surface->events.map, &surface->map, handle_surface_map);
    vela_listen(&wlr->events.destroy, &surface->destroy, handle_surface_destroy);
}

// Cursor relocation on output removal can occur after the layout-change
// listener. Retarget at the end of the dispatch, once wlroots has warped it.
/** Recheck pointer focus after all output-layout listeners have run. */
static void retarget_pointer_after_layout(void *data)
{
    struct vela_lock *lock = data;
    lock->pointer_retarget_idle = NULL;
    vela_interact_retarget_lock_pointer(lock->server);
}

static void clear_backdrop(struct vela_lock *lock)
{
    for (int i = 0; i < lock->backdrop_count; ++i) {
        vela_node_destroy(&lock->backdrop[i]->node);
    }
    lock->backdrop_count = 0;
}

/** Restore desktop input only after the lock client explicitly unlocks. */
static void handle_unlock(struct wl_listener *listener, void *data)
{
    struct vela_lock *lock = wl_container_of(listener, lock, unlock);
    struct vela_server *server = lock->server;
    if (lock->fatal_exit_pending || lock->sleep_barrier) {
        return; // never show desktop after an unsafe lock transition
    }
    // Really unlocked: the desktop is back as it was.
    if (lock->pointer_retarget_idle) {
        wl_event_source_remove(lock->pointer_retarget_idle);
        lock->pointer_retarget_idle = NULL;
    }
    // Neither a held pen tip nor a finger on the locker owns a press
    // on the restored desktop.
    vela_touch_cancel_all(server->input->touch);
    server->locked = false;
    // Only now may a crash restart the session unlocked.
    vela_lock_state_store(server->lock_state, false);
    vela_lock_update_idle_inhibit(lock);
    vela_bluetooth_report_lock(server, false);
    if (server->runtime_dir_fd >= 0
        && !vela_lock_marker_remove_at(server->runtime_dir_fd, server->socket_name)) {
        wlr_log(WLR_ERROR, "Could not remove secure screen-lock marker");
    }
    set_desktop_enabled(server, true);
    vela_node_set_enabled(&server->layers.lock->node, false);
    clear_backdrop(lock);
    lock->hidden_waiting_count = 0;
    lock_publish(lock, false);
    vela_sleep_lock_changed(server);
    wlr_seat_keyboard_clear_focus(server->seat);
    wlr_seat_pointer_clear_focus(server->seat);
    vela_focus_refocus(server);
    // Re-target the pointer to the restored desktop immediately, without
    // waiting for a new physical motion event.
    vela_interact_motion(server, 0);
    vela_scene_changed(server->scene);
    wlr_log(WLR_INFO, "Screen unlocked");
}

static void handle_lock_destroy(struct wl_listener *listener, void *data)
{
    struct vela_lock *lock = wl_container_of(listener, lock, destroy);
    if (lock->server->locked) {
        vela_touch_cancel_all(lock->server->input->touch);
    }
    if (lock->server->locked && !lock->retiring) {
        lock_stop_launcher(lock);
    } else {
        allow_launcher_exit(lock);
    }
    // This wlroots lock is being torn down. A timer-arm failure may initiate
    // terminal blackout, which must never walk surfaces on the dying object.
    lock->lock = NULL;
    // If it didn't unlock (crash), everything stays locked and black: a new
    // vela-lock can take its place.
    if (lock->server->locked && !lock->retiring) {
        wlr_log(WLR_ERROR, "The locker went away without unlocking: staying locked");
        // It's relaunched in a second (at most 5 times a minute): otherwise
        // only the black screen would be left.
        int64_t now = vela_now_ns() / VELA_NS_PER_MS;
        int kept = 0;
        for (int i = 0; i < lock->respawn_count; ++i) {
            if (now - lock->respawns[i] <= 60000) {
                lock->respawns[kept++] = lock->respawns[i];
            }
        }
        lock->respawn_count = kept;
        if (lock->respawn_count < VELA_LOCK_RESPAWNS) {
            lock->respawns[lock->respawn_count++] = now;
            lock_arm_retry(lock, 1000);
        } else {
            // A repeatedly crashing locker remains black, but can recover
            // after a cooldown instead of requiring a new login.
            wlr_log(WLR_ERROR, "Lock: repeated crashes; retrying after cooldown");
            lock_arm_retry(lock, VELA_LOCK_RETRY_COOLDOWN_MS);
        }
    }
    lock->waiting_count = 0;
    wl_list_remove(&lock->new_surface.link);
    wl_list_remove(&lock->unlock.link);
    wl_list_remove(&lock->destroy.link);
    wl_list_init(&lock->new_surface.link);
    wl_list_init(&lock->unlock.link);
    wl_list_init(&lock->destroy.link);
}

static void handle_new_lock(struct wl_listener *listener, void *data)
{
    struct vela_lock *lock = wl_container_of(listener, lock, new_lock);
    struct vela_server *server = lock->server;
    struct wlr_session_lock_v1 *wlr = data;
    if (lock->fatal_exit_pending || lock->lock) {
        wlr_log(WLR_INFO, "Lock: refusing duplicate or unsafe locker registration");
        wlr_session_lock_v1_destroy(wlr);
        return;
    }
    // Locked by Vela (Win+L, inactivity, a restart, a locker that crashed):
    // only the locker Vela launched may take over. Whoever holds the lock can
    // unlock, so any other client would be a way around the password.
    struct wl_client *client = wl_resource_get_client(wlr->resource);
    if (server->locked && (!lock->locker_client || client != lock->locker_client)) {
        pid_t pid = 0;
        wl_client_get_credentials(client, &pid, NULL, NULL);
        wlr_log(WLR_ERROR, "Lock: refusing a lock from a client Vela did not launch (process %d)", (int)pid);
        wlr_session_lock_v1_destroy(wlr);
        return;
    }
    lock->lock = wlr;
    // Establish the black, input-isolated state before any cancellation error
    // can enter the terminal failure path, including unsolicited clients.
    vela_lock_engage(lock);
    if (lock->fatal_exit_pending) {
        wlr_session_lock_v1_destroy(wlr);
        lock->lock = NULL;
        return;
    }
    vela_lock_retry_registered(&lock->retry);
    if (lock->respawn && wl_event_source_timer_update(lock->respawn, 0) < 0) {
        wlr_log_errno(WLR_ERROR, "Lock: could not cancel pending retry timer");
        lock_fatal_shutdown(lock);
        wlr_session_lock_v1_destroy(wlr);
        lock->lock = NULL;
        return;
    }
    // The app is told "locked" once every enabled output has shown black.
    // Outputs that already rendered the black backdrop (lock_shown) need not
    // wait for another damaged frame.
    lock->waiting_count = 0;
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        if (output->wlr->enabled && !output->lock_shown) {
            lock->waiting = vela_grow(lock->waiting, &lock->waiting_capacity, lock->waiting_count + 1,
                sizeof(*lock->waiting));
            lock->waiting[lock->waiting_count++] = output;
            if (output->frame) {
                vela_output_frame_damage_whole(output->frame);
            }
            vela_output_schedule_frame(output);
        }
    }
    if (lock->waiting_count == 0) {
        wlr_session_lock_v1_send_locked(wlr);
    }
    vela_scene_changed(server->scene);

    vela_listen(&wlr->events.new_surface, &lock->new_surface, handle_new_surface);
    vela_listen(&wlr->events.unlock, &lock->unlock, handle_unlock);
    vela_listen(&wlr->events.destroy, &lock->destroy, handle_lock_destroy);
}

static int handle_respawn(void *data)
{
    struct vela_lock *lock = data;
    lock_stop_launcher(lock);
    vela_lock_retry_timer_fired(&lock->retry);
    vela_lock_screen(lock);
    return 0;
}

// ------------------------------------------------------------- inactivity --

// An inactivity inhibitor (a video): only mapped, paced surfaces inhibit.
struct inhibitor_watch {
    struct vela_lock *lock;
    struct wlr_idle_inhibitor_v1 *inhibitor;
    struct wl_listener destroy;
};

static bool inhibitor_is_active(const struct wlr_idle_inhibitor_v1 *inhibitor)
{
    if (!inhibitor || !inhibitor->surface || !inhibitor->surface->mapped) {
        return false;
    }
    const struct vela_surface_state *state = vela_surface_state_get(inhibitor->surface);
    return state && state->pacing != NULL;
}

static bool session_inhibited(const struct vela_lock *lock)
{
    return lock->caffeine || ((lock->dbus_inhibited || lock->portal_idle) && !lock->server->locked);
}

static bool idle_is_inhibited_except(const struct vela_lock *lock, const struct wlr_idle_inhibitor_v1 *ignore)
{
    if (session_inhibited(lock)) {
        return true;
    }
    if (!lock->idle_inhibit) {
        return false;
    }
    const struct wl_list *head = &lock->idle_inhibit->inhibitors;
    for (const struct wl_list *link = head->next; link && link != head; link = link->next) {
        const struct wlr_idle_inhibitor_v1 *inhibitor = wl_container_of(link, inhibitor, link);
        if (ignore && inhibitor == ignore) {
            continue;
        }
        if (inhibitor_is_active(inhibitor)) {
            return true;
        }
    }
    return false;
}

static bool idle_is_inhibited(const struct vela_lock *lock)
{
    return idle_is_inhibited_except(lock, NULL);
}

// screens_off also protects a single dark monitor from being woken by
// background activity. Keep timing inactivity on the other monitors and
// during recovery, including a change from Never to a finite deadline.
static bool screen_timer_paused(const struct vela_lock *lock)
{
    if (!lock->screens_off) return false;
    struct vela_output *output;
    wl_list_for_each(output, &lock->server->outputs, link)
    {
        if ((output->powered && output->wlr->enabled) || output->wake_retry || output->wake_after_ns) return false;
    }
    return true;
}

static void sync_idle_inhibit(struct vela_lock *lock, const struct wlr_idle_inhibitor_v1 *ignore, bool rearm_timer)
{
    const bool inhibited = idle_is_inhibited_except(lock, ignore);
    if (lock->idle_notifier) {
        wlr_idle_notifier_v1_set_inhibited(lock->idle_notifier, inhibited);
    }
    // Rearm the idle timer only on an active -> inactive transition (e.g. a
    // video player closing or unmapping its window). A manually locked
    // screen still needs a deadline when the last inhibitor ends.
    if (rearm_timer && lock->was_inhibited && !inhibited && !lock->locking && lock->idle_timer
        && !screen_timer_paused(lock)) {
        // Even with Never on this source, a later source change counts
        // the idle interval from the last release.
        lock->screen_origin_ns = vela_now_ns();
        if (lock->screen_off_ms > 0) wl_event_source_timer_update(lock->idle_timer, lock->screen_off_ms);
    }
    const bool changed = lock->was_inhibited != inhibited;
    lock->was_inhibited = inhibited;
    if (changed) vela_power_sleep_changed(lock->server);
}

void vela_lock_update_idle_inhibit(struct vela_lock *lock)
{
    if (!lock) {
        return;
    }
    sync_idle_inhibit(lock, NULL, true);
}

static void handle_inhibitor_destroy(struct wl_listener *listener, void *data)
{
    (void)data;
    struct inhibitor_watch *watch = wl_container_of(listener, watch, destroy);
    struct vela_lock *lock = watch->lock;
    struct wlr_idle_inhibitor_v1 *dying = watch->inhibitor;
    wl_list_remove(&watch->destroy.link);
    free(watch);
    sync_idle_inhibit(lock, dying, true);
}

static void handle_new_inhibitor(struct wl_listener *listener, void *data)
{
    struct vela_lock *lock = wl_container_of(listener, lock, new_inhibitor);
    struct wlr_idle_inhibitor_v1 *inhibitor = data;
    struct inhibitor_watch *watch = VELA_NEW(struct inhibitor_watch);
    watch->lock = lock;
    watch->inhibitor = inhibitor;
    vela_listen(&inhibitor->events.destroy, &watch->destroy, handle_inhibitor_destroy);
    vela_lock_update_idle_inhibit(lock);
}

static int handle_idle_timer(void *data)
{
    struct vela_lock *lock = data;
    struct vela_server *server = lock->server;
    // A timed caffeine that ran out while its timer was still queued.
    if (lock->caffeine && lock->caffeine_until_ns > 0 && vela_now_ns() >= lock->caffeine_until_ns) {
        vela_lock_set_caffeine(lock, false);
        if (server->a11y) vela_a11y_announce(server->a11y);
        return 0; // the last release just armed a fresh interval
    }
    // An app is showing something (a video), or caffeine: try again later.
    bool inhibited = idle_is_inhibited(lock);
    vela_lock_update_idle_inhibit(lock);
    if (inhibited && !lock->locking) {
        return 0;
    }
    if (lock->lock_on_idle && !server->locked && !lock->locking) {
        lock->locking = true;
        vela_lock_screen(lock);
        wl_event_source_timer_update(lock->idle_timer, SCREEN_OFF_AFTER_LOCK_MS);
        return 0;
    }
    lock->locking = false;
    lock->screens_off = true;
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        vela_output_set_powered(output, false);
    }
    return 0;
}

void vela_lock_screen_timeout(struct vela_lock *lock, int ms, bool restart)
{
    if (!lock->idle_timer) return;
    const int64_t now = vela_now_ns();
    if (restart || !lock->screen_origin_ns) lock->screen_origin_ns = now;
    if (!restart && lock->screen_off_ms == ms) return;
    lock->screen_off_ms = ms;
    if (!ms) {
        lock->locking = false;
        wl_event_source_timer_update(lock->idle_timer, 0);
        return;
    }
    if (screen_timer_paused(lock)) return;
    const int64_t previous = (now - lock->screen_origin_ns) / VELA_NS_PER_MS;
    const int elapsed = previous < INT_MAX ? (int)previous : INT_MAX;
    // Keep an overdue screen's existing grace period. A later deadline
    // replaces the pending blank, leaving the session locked.
    if (lock->locking && elapsed >= ms) return;
    lock->locking = false;
    wl_event_source_timer_update(lock->idle_timer, vela_max(1, ms - elapsed));
}

void vela_lock_load_settings(struct vela_lock *lock)
{
    if (!lock->idle_timer) {
        return; // nested or headless nothing turns off
    }
    // A generic reload may race the shell's restart. The legacy keys
    // alone cannot reconstruct a previously accepted per-source policy.
    const bool managed = lock->screen_policy_received || vela_power_managed(lock->server);
    if (managed && !getenv("VELA_SCREEN_OFF") && !getenv("VELA_LOCK_ON_IDLE")) return;
    struct vela_config settings;
    vela_config_read(&settings);
    const char *minutes = getenv("VELA_SCREEN_OFF");
    if (!minutes || !*minutes) {
        minutes = vela_config_get(&settings, "screen-off", "");
    }
    char *end = NULL;
    errno = 0;
    const double parsed = *minutes ? strtod(minutes, &end) : 10.0; // fractions for tests
    const bool valid = !*minutes || (end != minutes && *end == '\0' && errno != ERANGE
        && isfinite(parsed) && parsed >= 0 && parsed <= INT_MAX / 60000.0);
    if (!valid) {
        wlr_log(WLR_ERROR, "Invalid screen-off timeout: using 10 minutes");
    }
    const double wait = valid ? parsed : 10.0;
    const int ms = wait > 0 ? vela_max(1, (int)ceil(wait * 60000.0)) : 0;
    const char *on_idle = getenv("VELA_LOCK_ON_IDLE");
    if (!on_idle || !*on_idle) {
        on_idle = vela_config_get(&settings, "lock-on-idle", "");
    }
    if (!managed || getenv("VELA_LOCK_ON_IDLE")) {
        lock->lock_on_idle = strcmp(on_idle, "0") != 0 && strcmp(on_idle, "no") != 0;
    }
    vela_config_finish(&settings);
    if (!managed || getenv("VELA_SCREEN_OFF")) {
        vela_lock_screen_timeout(lock, ms, lock->screen_off_ms != ms);
    }
}

static void reset_idle(struct vela_lock *lock, bool physical)
{
    struct vela_server *server = lock->server;
    if (physical) vela_sleep_input(server);
    vela_power_activity(server, physical);
    lock->screen_origin_ns = vela_now_ns();
    if (lock->idle_notifier) {
        wlr_idle_notifier_v1_notify_activity(lock->idle_notifier, server->seat);
    }
    if (!lock->idle_timer) {
        return;
    }
    bool any_off = false;
    struct vela_output *output;
    wl_list_for_each(output, &server->outputs, link)
    {
        if (!output->powered || (physical && output->wake_after_ns)) {
            vela_output_set_powered(output, true);
            if (!output->powered) {
                any_off = true;
            }
        }
    }
    lock->screens_off = any_off;
    lock->locking = false;
    if (lock->screen_off_ms > 0) {
        wl_event_source_timer_update(lock->idle_timer, lock->screen_off_ms);
    }
}

void vela_lock_note_activity(struct vela_lock *lock)
{
    reset_idle(lock, true);
}

void vela_lock_screensaver_update(struct vela_lock *lock, bool inhibited)
{
    lock->dbus_inhibited = inhibited;
    // A background app must not wake a dark display or postpone power-off
    // after a manual lock. Start a fresh timeout after the last release.
    const bool note = !lock->server->locked && !lock->locking && !lock->screens_off;
    sync_idle_inhibit(lock, NULL, !note);
    if (note) {
        reset_idle(lock, false);
    }
}

// Arm from the monotonic deadline, rounding up whole milliseconds.
static bool arm_caffeine_timer(struct vela_lock *lock, int64_t deadline_ns)
{
    if (!lock->caffeine_timer) {
        return false;
    }
    int64_t remaining = deadline_ns - vela_now_ns();
    if (remaining < 1) {
        remaining = 1;
    }
    const int ms = (int)((remaining + VELA_NS_PER_MS - 1) / VELA_NS_PER_MS);
    if (wl_event_source_timer_update(lock->caffeine_timer, ms) < 0) {
        wlr_log_errno(WLR_ERROR, "Could not arm caffeine expiry timer");
        return false;
    }
    return true;
}

void vela_lock_set_caffeine(struct vela_lock *lock, bool on)
{
    lock->caffeine = on;
    lock->caffeine_until_ns = 0;
    lock->caffeine_duration_s = 0;
    if (lock->caffeine_timer) {
        wl_event_source_timer_update(lock->caffeine_timer, 0);
    }
    sync_idle_inhibit(lock, NULL, false);
    // Turning it on wakes the outputs; turning it off starts the wait from zero.
    reset_idle(lock, false);
    wlr_log(WLR_INFO, "Caffeine %s", on ? "on" : "off");
}

bool vela_lock_set_caffeine_for(struct vela_lock *lock, double minutes)
{
    if (!isfinite(minutes) || minutes <= 0 || minutes > VELA_CAFFEINE_MAX_MINUTES) {
        wlr_log(WLR_ERROR, "Invalid caffeine duration");
        return false;
    }
    if (!lock->caffeine_timer) {
        wlr_log(WLR_ERROR, "Caffeine expiry timer unavailable; refusing timed inhibition");
        vela_lock_set_caffeine(lock, false); // A previous indefinite session must not survive.
        return false;
    }
    const int64_t duration_ns = (int64_t)ceil(minutes * 60.0 * VELA_NS_PER_SEC);
    const int64_t deadline_ns = vela_now_ns() + duration_ns;
    // A timed session must never become active without a working expiry
    // timer. If rearming fails, fail closed even when replacing old caffeine.
    if (!arm_caffeine_timer(lock, deadline_ns)) {
        vela_lock_set_caffeine(lock, false);
        return false;
    }
    lock->caffeine_until_ns = deadline_ns;
    lock->caffeine_duration_s = (int)ceil(minutes * 60.0);
    lock->caffeine = true;
    sync_idle_inhibit(lock, NULL, false);
    reset_idle(lock, false);
    wlr_log(WLR_INFO, "Caffeine on for %.2f minutes", minutes);
    return true;
}

int vela_lock_caffeine_remaining_s(struct vela_lock *lock)
{
    if (!lock->caffeine) {
        return 0;
    }
    if (lock->caffeine_until_ns <= 0) {
        return -1;
    }
    int64_t left = lock->caffeine_until_ns - vela_now_ns();
    if (left <= 0) {
        return 0;
    }
    return (int)((left + VELA_NS_PER_SEC - 1) / VELA_NS_PER_SEC);
}

static int handle_caffeine_timer(void *data)
{
    struct vela_lock *lock = data;
    if (!lock->caffeine || lock->caffeine_until_ns <= 0) {
        return 0;
    }
    if (vela_now_ns() < lock->caffeine_until_ns) {
        if (arm_caffeine_timer(lock, lock->caffeine_until_ns)) {
            return 0; // timer woke before the monotonic deadline
        }
        // Timer rearming failed: do not leave indefinite idle inhibition.
        vela_lock_set_caffeine(lock, false);
        vela_a11y_announce(lock->server->a11y);
        return 0;
    }
    vela_lock_set_caffeine(lock, false);
    vela_a11y_announce(lock->server->a11y);
    wlr_log(WLR_INFO, "Caffeine time is up");
    return 0;
}

// -------------------------------------------------------------- creation --

static void handle_pacing_changed(void *data)
{
    vela_lock_update_idle_inhibit(data);
}

struct vela_lock *vela_lock_create(struct vela_server *server)
{
    struct vela_lock *lock = VELA_NEW(struct vela_lock);
    lock->server = server;
    lock->lock_on_idle = true;
    vela_node_set_enabled(&server->layers.lock->node, false);
    // First the backdrop, then (above) the lock program's surfaces.
    wl_list_init(&lock->exiting_launchers);
    lock->backdrop_tree = vela_tree_create(server->layers.lock);
    lock->respawn = wl_event_loop_add_timer(server->loop, handle_respawn, lock);
    if (!lock->respawn) {
        wlr_log_errno(WLR_ERROR, "Unable to create locker retry timer");
    }
    // Created now, armed only by the fatal path: that path must not need a
    // new event source (an allocation and a descriptor) to end the session.
    // Without it, the fatal path exits at once instead of after the blackout.
    lock->fatal_timer = wl_event_loop_add_timer(server->loop, handle_lock_fatal_exit, lock);
    if (!lock->fatal_timer) {
        wlr_log_errno(WLR_ERROR, "Unable to create the lock's fatal shutdown timer");
    }
    wl_list_init(&lock->new_surface.link);
    wl_list_init(&lock->unlock.link);
    wl_list_init(&lock->destroy.link);
    wl_list_init(&lock->locker_client_destroy.link);

    lock->manager = VELA_MUST(wlr_session_lock_manager_v1_create(server->display));
    vela_listen(&lock->manager->events.new_lock, &lock->new_lock, handle_new_lock);

    // Timed caffeine turns itself off (cheap in every session, tests too).
    lock->caffeine_timer = wl_event_loop_add_timer(server->loop, handle_caffeine_timer, lock);
    if (!lock->caffeine_timer) {
        wlr_log_errno(WLR_ERROR, "Unable to create caffeine expiry timer");
    }

    lock->idle_notifier = VELA_MUST(wlr_idle_notifier_v1_create(server->display));
    lock->idle_inhibit = VELA_MUST(wlr_idle_inhibit_v1_create(server->display));
    vela_listen(&lock->idle_inhibit->events.new_inhibitor, &lock->new_inhibitor, handle_new_inhibitor);
    server->scene->pacing_changed = handle_pacing_changed;
    server->scene->pacing_changed_data = lock;

    // Only in the real session: nested or headless nothing turns off (tests
    // ask for it with VELA_SCREEN_OFF).
    const char *screen_off = getenv("VELA_SCREEN_OFF");
    if (server->session || (screen_off && *screen_off)) {
        lock->idle_timer = wl_event_loop_add_timer(server->loop, handle_idle_timer, lock);
        if (!lock->idle_timer) {
            wlr_log_errno(WLR_ERROR, "Unable to create the idle timer: screens stay on and nothing locks on idle");
        }
        vela_lock_load_settings(lock);
    }
#ifdef VELA_HAVE_LOGIND
    // Nested and headless sessions may share the host desktop's bus.
    if (server->session) {
        lock->screensaver = vela_screensaver_create(lock);
    }
#endif
    return lock;
}

/** Release the lock manager and any deferred pointer retarget callback. */
void vela_lock_destroy(struct vela_lock *lock)
{
    lock_stop_launcher(lock);
    if (!lock) {
        return;
    }
#ifdef VELA_HAVE_LOGIND
    vela_screensaver_destroy(lock->screensaver);
#endif
    if (lock->server && lock->server->scene && lock->server->scene->pacing_changed_data == lock) {
        lock->server->scene->pacing_changed = NULL;
        lock->server->scene->pacing_changed_data = NULL;
    }
    struct exiting_launcher *launcher, *next;
    wl_list_for_each_safe(launcher, next, &lock->exiting_launchers, link)
    {
        stop_launcher(launcher->pid);
        forget_exiting_launcher(launcher);
    }
    if (lock->caffeine_timer) {
        wl_event_source_remove(lock->caffeine_timer);
    }
    if (lock->respawn) {
        wl_event_source_remove(lock->respawn);
    }
    if (lock->idle_timer) {
        wl_event_source_remove(lock->idle_timer);
    }
    if (lock->fatal_timer) {
        wl_event_source_remove(lock->fatal_timer);
    }
    if (lock->pointer_retarget_idle) {
        wl_event_source_remove(lock->pointer_retarget_idle);
    }
    free(lock->fatal_waiting);
    clear_backdrop(lock);
    vela_node_destroy(&lock->backdrop_tree->node);
    free(lock->backdrop);
    free(lock->waiting);
    free(lock->hidden_waiting);
    wl_list_remove(&lock->new_lock.link);
    wl_list_remove(&lock->new_inhibitor.link);
    wl_list_remove(&lock->new_surface.link);
    wl_list_remove(&lock->unlock.link);
    wl_list_remove(&lock->destroy.link);
    free(lock);
}

// ------------------------------------------------------------------- lock --

/** Engage the screen lock and revoke any previously issued window-source captures. */
void vela_lock_engage(struct vela_lock *lock)
{
    struct vela_server *server = lock->server;
    if (server->locked) {
        return;
    }
    server->locked = true;
    // First, before anything else can fail or crash: from here on a restart
    // starts locked even if the marker below cannot be created.
    vela_lock_state_store(server->lock_state, true);
    vela_lock_update_idle_inhibit(lock);
    // The fatal path is reachable from now on: reserve what it needs.
    lock_reserve_fatal_waiting(lock);
    vela_bluetooth_report_lock(server, true);
    // Cancel any active DnD or popup grab before hiding the desktop, and drop
    // any in-progress swipe gesture.
    vela_input_end_grabs(server->input, true);
    vela_input_cancel_swipe(server->input);
    // Invalidate old isolated window sources; output capture still shows the
    // composed lock screen, but window capture could bypass occlusion.
    vela_views_revoke_capture_on_lock(server);
    // A pre-lock output readback must not deliver desktop pixels after lock.
    vela_renderer_cancel_readbacks(server->renderer);
    // Before exposing the locked state to the supervisor, persist its marker.
    // If we cannot, a compositor restart might reveal the desktop: end the
    // entire session instead of ever allowing a restart without a marker.
    bool marker_failed = server->runtime_dir_fd >= 0
        && !vela_lock_marker_create_at(server->runtime_dir_fd, server->socket_name);
    set_desktop_enabled(server, false);
    vela_node_set_enabled(&server->layers.lock->node, true);
    // Touches in progress end here, without a click or a drop
    // (docs/touch.md, invariant 4).
    vela_touch_cancel_all(server->input->touch);
    // Drop every pre-lock interaction, including keyboard Move/Size and
    // suppressed mouse releases, before handing input to the locker.
    server->x11_grant_pid = 0;
    server->x11_grant_until = 0;
    vela_activation_revoke_touch(server);
    vela_interact_cancel_for_lock(server);
    // No drags, Alt+Tab or panels with the keyboard.
    vela_snap_end_zone(server, false);
    vela_switcher_finish(server, false);
    server->focused_layer = NULL;
    // Revoke constraints before clearing pointer focus so any cursor hint is
    // applied cleanly, and the lock never survives into session locking.
    vela_input_constrain(server->input, NULL);
    wlr_seat_keyboard_clear_focus(server->seat);
    wlr_seat_pointer_clear_focus(server->seat);
    vela_input_set_cursor_name(server, "default");
    vela_lock_update_layout(lock);
    lock_track_hidden(lock);
    vela_sleep_lock_changed(server);
    vela_scene_changed(server->scene);
    wlr_log(WLR_INFO, "Screen locked");
    if (marker_failed) {
        wlr_log(WLR_ERROR, "Could not create secure screen-lock marker");
        lock_fatal_shutdown(lock);
    }
}

void vela_lock_sleep_barrier(struct vela_lock *lock, bool active, bool message)
{
    lock->sleep_barrier = active;
    lock->recovery_message = active && message;
    vela_lock_engage(lock);
    if (lock->fatal_exit_pending) {
        return;
    }
    // Destroy the protocol object now, before another Wayland dispatch.
    // This also revokes a lock acquired independently of our launcher.
    // Kill and reap our own process group later, without waiting on PAM.
    lock->retiring = true;
    if (lock->lock) {
        wlr_session_lock_v1_destroy(lock->lock);
    } else {
        allow_launcher_exit(lock);
    }
    lock->retiring = false;
    if (lock->respawn && wl_event_source_timer_update(lock->respawn, 0) < 0) {
        lock_fatal_shutdown(lock);
        return;
    }
    vela_lock_retry_registered(&lock->retry);
    wlr_seat_keyboard_clear_focus(lock->server->seat);
    wlr_seat_pointer_clear_focus(lock->server->seat);
    if (!active || message) {
        lock_arm_retry(lock, 1);
    }
}

void vela_lock_screen(struct vela_lock *lock)
{
    if (lock->fatal_exit_pending || lock->lock || (lock->sleep_barrier && !lock->recovery_message)) {
        return;
    }
    // Black backdrop and revoked focus/captures precede any locker launch.
    vela_lock_engage(lock);
    if (lock->fatal_exit_pending || !vela_lock_retry_begin(&lock->retry)) {
        return; // duplicate command while waiting for registration
    }
    // Never rely on fork() success: only ext-session-lock registration cancels
    // retries. After five failed launches, back off for 60 seconds and retry.
    if (!lock_arm_retry(lock, vela_lock_retry_delay_ms(&lock->retry))) {
        return;
    }
    // VELA_LOCK picks another program (such as swaylock). Otherwise vela-lock
    // next to the compositor (installed) or in the build directory.
    char command[PATH_MAX + 2] = "";
    const char *custom = lock->recovery_message ? NULL : getenv("VELA_LOCK");
    if (custom && *custom) {
        snprintf(command, sizeof(command), "%s", custom);
    } else if (!vela_find_program("vela-lock", "lock", command, sizeof(command))) {
        command[0] = '\0';
    }
    if (!command[0]) {
        wlr_log(WLR_ERROR, "Lock: no lock program; keeping desktop hidden and retrying");
        return;
    }
    wlr_log(WLR_INFO, "Locking the screen: %s", command);
    lock_start_launcher(lock, command);
}

void vela_lock_output_rendered(struct vela_lock *lock, struct vela_output *output)
{
    if (lock->fatal_exit_pending && lock->fatal_waiting_count > 0) {
        for (int i = 0; i < lock->fatal_waiting_count; ++i) {
            if (lock->fatal_waiting[i] != output) {
                continue;
            }
            lock->fatal_waiting[i] = lock->fatal_waiting[--lock->fatal_waiting_count];
            if (lock->fatal_waiting_count == 0 && !lock->fatal_waiting_incomplete) {
                wlr_log(WLR_ERROR, "Lock: blackout committed on all active outputs; ending session");
                // Permit scanout to catch up with the committed black frames.
                if (!lock->fatal_timer ||
                    wl_event_source_timer_update(lock->fatal_timer, VELA_LOCK_FATAL_SCANOUT_GRACE_MS) < 0) {
                    lock_unsafe_exit(lock);
                }
            }
            break;
        }
    }
    if (lock->server->locked) {
        output->lock_shown = true;
    }
    if (lock->hidden_waiting_count > 0) {
        int still = 0;
        for (int i = 0; i < lock->hidden_waiting_count; ++i) {
            if (lock->hidden_waiting[i] != output) {
                lock->hidden_waiting[still++] = lock->hidden_waiting[i];
            }
        }
        lock->hidden_waiting_count = still;
        if (still == 0 && lock->server->locked) {
            lock_set_hidden(lock, true);
        }
    }
    if (!lock->lock || lock->waiting_count == 0) {
        return;
    }
    int kept = 0;
    for (int i = 0; i < lock->waiting_count; ++i) {
        if (lock->waiting[i] != output) {
            lock->waiting[kept++] = lock->waiting[i];
        }
    }
    lock->waiting_count = kept;
    if (lock->waiting_count == 0) {
        wlr_session_lock_v1_send_locked(lock->lock);
    }
}

/** Rebuild lock backdrops and recheck pointer focus after output changes. */
void vela_lock_update_layout(struct vela_lock *lock)
{
    struct vela_server *server = lock->server;
    if (!server->locked) {
        return;
    }
    lock_reserve_fatal_waiting(lock);
    // A black backdrop per output, below the lock program's surfaces: even
    // before it draws, or when it's gone, nothing else shows.
    clear_backdrop(lock);
    const struct wlr_render_color black = { 0.0f, 0.0f, 0.0f, 1.0f };
    struct vela_output *output;
    wl_list_for_each (output, &server->outputs, link) {
        struct wlr_box box = vela_output_box(output);
        if (wlr_box_empty(&box)) {
            continue;
        }
        struct vela_rect_node *rect = vela_rect_node_create(lock->backdrop_tree, box.width, box.height, &black);
        vela_node_set_position(&rect->node, box.x, box.y);
        lock->backdrop = vela_grow(lock->backdrop, &lock->backdrop_capacity, lock->backdrop_count + 1,
            sizeof(*lock->backdrop));
        lock->backdrop[lock->backdrop_count++] = rect;
    }
    if (lock->lock) {
        struct wlr_session_lock_surface_v1 *surface;
        wl_list_for_each (surface, &lock->lock->surfaces, link) {
            if (surface->data) {
                place_surface(surface->data);
            }
        }
    }
    lock_track_new_outputs(lock);
    // Defer the hit test: a layout-change callback may precede wlroots'
    // output-removal cursor warp, and a click must work without motion.
    if (!lock->pointer_retarget_idle) {
        lock->pointer_retarget_idle
            = VELA_MUST(wl_event_loop_add_idle(server->loop, retarget_pointer_after_layout, lock));
    }
}
