// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "shell.h"

#include "alloc/alloc.h"
#include "focus.h"
#include "incident.h"
#include "output.h"
#include "process.h"
#include "recovery_panel.h"
#include "render/renderer.h"
#include "server.h"
#include "shell_retry.h"
#include "util.h"
#include "view.h"

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/pidfd.h>
#include <sys/prctl.h>
#include <sys/wait.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <sys/un.h>
#include <unistd.h>
#include <wayland-server-core.h>
#include <wlr/util/log.h>
#include <wlr/types/wlr_output.h>

bool vela_shell_send(struct vela_server *server, const char *line)
{
    return vela_shell_send_to(server, NULL, line);
}

bool vela_shell_send_to(struct vela_server *server, const struct vela_output *output, const char *line)
{
    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    if (!runtime_dir || !server->socket_name[0]) {
        return false;
    }
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    if (!vela_format(address.sun_path, sizeof(address.sun_path), "%s/vela-shell-%s.sock", runtime_dir,
            server->socket_name)) {
        return false;
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0) {
        return false;
    }
    bool sent = false;
    if (connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0) {
        // One newline-terminated frame: even if stream reads split or interleave,
        // the shell cannot dispatch the command with another frame's output.
        if (!output) {
            output = vela_active_output(server);
        }
        const char *name = output ? output->wlr->name : "";
        // "active-output <name>\t<line>\n"
        static const char prefix[] = "active-output ";
        const size_t prefix_length = strlen(prefix);
        size_t name_length = strlen(name);
        size_t line_length = strlen(line);
        size_t length = vela_size_add(vela_size_add(prefix_length, name_length), vela_size_add(line_length, 2));
        char *message = VELA_NEW_N(char, length);
        char *at = message;
        memcpy(at, prefix, prefix_length);
        at += prefix_length;
        memcpy(at, name, name_length);
        at += name_length;
        *at++ = '\t';
        memcpy(at, line, line_length);
        at += line_length;
        *at = '\n';
        sent = send(fd, message, length, MSG_NOSIGNAL) == (ssize_t)length;
        free(message);
    } else {
        wlr_log(WLR_DEBUG, "Shell not reachable on %s", address.sun_path);
    }
    close(fd);
    return sent;
}

// -------------------------------------------------------------- supervision --

// The shell failed and is about to start again: the next one offers a report
// (docs/post-crash-notification.md). Never in the way of the restart.
static void shell_restarting(struct vela_child *child, const char *reason)
{
    struct vela_server *server = wl_container_of(child, server, shell);
    // The supervisor is our parent, and vela-session's PID (incident.h).
    const long session = server->supervised ? (long)getppid() : 0;
    bool recorded;
    if (server->runtime_dir_fd >= 0) {
        recorded = vela_incident_record_at(
            server->runtime_dir_fd, server->socket_name, "shell", reason, time(NULL), NULL, session);
    } else {
        recorded = vela_incident_record(server->socket_name, "shell", reason, session);
    }
    if (!recorded) {
        wlr_log(WLR_INFO, "Can't record the shell's failure for a report");
    }
}

static int retry_timeout(void *data);

static void ensure_timer(struct vela_server *server)
{
    struct vela_shell_recovery *r = &server->shell_recovery;
    if (!r->timer) {
        r->timer = wl_event_loop_add_timer(server->loop, retry_timeout, server);
        if (!r->timer) {
            wlr_log_errno(WLR_ERROR, "Cannot create shell recovery timer");
        }
    }
}

static bool can_show_panel(struct vela_server *server)
{
    return !server->locked && !vela_focus_is_modal(server) && !vela_views_system_prompt(server);
}

// Count down to an absolute deadline: rendering, a modeset or a slow
// event loop must not add another second to every tick. When hidden, wake
// only for the actual retry. The timer is disarmed while a child is alive.
static void update_recovery(struct vela_server *server)
{
    struct vela_shell_recovery *r = &server->shell_recovery;
    int64_t left = r->deadline_ns - vela_now_ns();
    int ms = left > 0 ? (int)((left + VELA_NS_PER_MS - 1) / VELA_NS_PER_MS) : 0;
    bool visible = r->active && can_show_panel(server);
    int seconds = r->deadline_ns && !r->timer ? VELA_RECOVERY_MANUAL : (ms + 999) / 1000;
    vela_recovery_panel_update(server, visible ? seconds : VELA_RECOVERY_HIDDEN);
    if (r->deadline_ns && r->timer) {
        bool countdown = server->recovery_panel && !r->minimized;
        int next = ms > 0 && countdown ? (ms - 1) % 1000 + 1 : vela_max(1, ms);
        if (wl_event_source_timer_update(r->timer, next) < 0) {
            wlr_log_errno(WLR_ERROR, "Cannot schedule shell recovery");
            wl_event_source_remove(r->timer);
            r->timer = NULL;
            r->active = true;
            if (can_show_panel(server)) {
                vela_recovery_panel_update(server, VELA_RECOVERY_MANUAL);
            }
        }
    }
}

void vela_shell_recovery_refresh(struct vela_server *server, bool layout_changed)
{
    if (server->shell_recovery.active
        && (layout_changed || can_show_panel(server) != (server->recovery_panel != NULL))) {
        update_recovery(server);
    }
}

void vela_shell_recovered(struct vela_server *server)
{
    server->shell_recovery.active = false;
    server->shell_recovery.minimized = false;
    vela_recovery_panel_update(server, VELA_RECOVERY_HIDDEN);
}

bool vela_shell_retry(struct vela_server *server)
{
    struct vela_shell_recovery *r = &server->shell_recovery;
    if (!r->active || !r->deadline_ns || !can_show_panel(server)) {
        return false;
    }
    // A user action and the timer can arrive in the same dispatch. Move
    // the one deadline forward instead of spawning from the input path.
    int64_t now = vela_now_ns();
    int64_t target = now > r->earliest_ns ? now : r->earliest_ns;
    if (target < r->deadline_ns || !r->timer) {
        ensure_timer(server);
        r->deadline_ns = target;
        update_recovery(server);
    }
    return true;
}

static void schedule_retry(struct vela_server *server, int64_t uptime_ns, const char *reason)
{
    struct vela_shell_recovery *r = &server->shell_recovery;
    int seconds = vela_shell_retry_delay(&r->failures, uptime_ns);
    wlr_log(WLR_ERROR, "Shell \"%s\" failed (%s): retrying in %d s", r->command, reason, seconds);
    shell_restarting(&server->shell, reason);
    int64_t now = vela_now_ns();
    ensure_timer(server);
    r->active = seconds > 0 || !r->timer;
    r->earliest_ns = now + VELA_NS_PER_SEC;
    r->deadline_ns = now + seconds * VELA_NS_PER_SEC;
    update_recovery(server);
}

static void shell_exited(struct vela_child *child, int status)
{
    struct vela_server *server = wl_container_of(child, server, shell);
    if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        wlr_log(WLR_INFO, "Shell \"%s\" exited (code 0)", server->shell_recovery.command);
        vela_shell_stop(server);
        return;
    }
    char reason[64];
    vela_child_reason(status, reason, sizeof(reason));
    schedule_retry(server, vela_now_ns() - child->started_ns, reason);
}

static void start_attempt(struct vela_server *server)
{
    struct vela_shell_recovery *r = &server->shell_recovery;
    r->deadline_ns = 0;
    if (!vela_child_start(&server->shell, server->loop, r->command)) {
        // A fork or watch failure has no pidfd event to advance the policy.
        schedule_retry(server, 0, "could not start or watch the shell");
    } else if (r->active) {
        update_recovery(server);
    }
}

static int retry_timeout(void *data)
{
    struct vela_server *server = data;
    const struct vela_shell_recovery *r = &server->shell_recovery;
    if (vela_vulkan_terminal_failure(server->vulkan)) {
        return 0;
    }
    if (r->deadline_ns && vela_now_ns() >= r->deadline_ns) {
        start_attempt(server);
    } else if (r->deadline_ns) {
        update_recovery(server);
    }
    return 0;
}

void vela_shell_start(struct vela_server *server, const char *command)
{
    if (!vela_shell_command(command)) {
        server->shell.restarting = shell_restarting;
        vela_child_start(&server->shell, server->loop, command);
        return;
    }
    server->shell.exited = shell_exited;
    server->shell_recovery.command = command;
    start_attempt(server);
}

void vela_shell_stop(struct vela_server *server)
{
    if (server->shell_recovery.timer) {
        wl_event_source_remove(server->shell_recovery.timer);
    }
    server->shell_recovery = (struct vela_shell_recovery) { 0 };
    vela_recovery_panel_update(server, VELA_RECOVERY_HIDDEN);
    vela_child_stop(&server->shell);
}
