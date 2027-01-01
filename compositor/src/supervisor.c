// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The session supervisor (vela-compositor --supervise ...).
//
// If the compositor crashes, the session must not go down with it. The
// supervisor is a tiny process that touches neither the GPU nor wlroots: it
// creates the Wayland socket (wayland-N), keeps it open and starts the real
// compositor handing it the socket. If the compositor dies by mistake, it
// starts another one on the same socket: Qt and KDE apps, with
// QT_WAYLAND_RECONNECT=1, reconnect by themselves and show up again, as in
// Plasma when KWin restarts. The others (Chromium, Electron, GTK, X11) close.
//
// If the screen was locked, the new compositor starts locked (black, and
// vela-lock): a crash must never reveal the desktop. The lock state lives in a
// sealed shared page (lock_state.h) that the compositor keeps up to date and
// every restarted compositor reads, together with the lock marker file. If the
// compositor crashes three times in a minute, the supervisor gives up and the
// session ends (back to the login screen).
//
// The supervisor adopts the apps started in the session (subreaper): when the
// session ends it closes those left, which would otherwise hang waiting for a
// compositor that never comes back.

#include "supervisor.h"
#include "diagnostics.h"
#include "error_screen.h"
#include "incident.h"
#include "lock_state.h"
#include "path_security.h"
#include "process.h"
#include "supervisor_child.h"
#include "supervisor_children.h"
#include "supervisor_monitor.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define MAX_CRASHES 3 // within CRASH_WINDOW_NS: then give up
#define CRASH_WINDOW_NS (INT64_C(60) * VELA_MONITOR_NS_PER_SEC)
#define NS_PER_MS INT64_C(1000000)
// After the end of the session is requested, how long the compositor gets to
// exit before the supervisor writes what it knows: a hung compositor may never
// exit, and systemd's SIGKILL would take the unlogged samples with it.
#define STOP_GRACE_NS (INT64_C(1) * VELA_MONITOR_NS_PER_SEC)

// No-op handler (never SIG_IGN): blocked SIGCHLD is reliably queued for
// sigtimedwait, and caught handlers reset to SIG_DFL across execv before
// Wayland registers its own signalfd for SIGUSR1.
static void on_noop_signal(int signal)
{
    (void)signal;
}

static bool is_termination_signal(int signal)
{
    return signal == SIGTERM || signal == SIGINT || signal == SIGHUP;
}

static void say(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    fprintf(stderr, "vela-supervise: ");
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

static void write_all(int fd, const char *data, size_t length)
{
    size_t written = 0;
    while (written < length) {
        ssize_t n = write(fd, data + written, length - written);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            break;
        }
        written += (size_t)n;
    }
}

static void emit_resource_sample(pid_t pid, const struct vela_resource_sample *sample)
{
    // A compact single-write record. No paths, window titles or app names.
    char line[256];
    size_t length = vela_resource_sample_format(line, sizeof(line), (long)pid, sample);
    if (length > 0) {
        write_all(STDERR_FILENO, line, length);
    }
}

static void flush_unemitted_samples(pid_t pid, struct vela_supervisor_monitor *monitor)
{
    struct vela_resource_sample pending[VELA_MONITOR_RING_CAPACITY];
    size_t count = vela_supervisor_monitor_take_unemitted(monitor, pending, VELA_MONITOR_RING_CAPACITY);
    for (size_t i = 0; i < count; ++i) {
        emit_resource_sample(pid, &pending[i]);
    }
}

static int64_t now_ns(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (int64_t)t.tv_sec * VELA_MONITOR_NS_PER_SEC + (int64_t)t.tv_nsec;
}

// The compositor did not exit after the end of the session was requested: it
// may be hung (not necessarily stopped, so no stall records). Write the
// unlogged trail of the ring and one fresh sample before systemd kills us.
static void log_unresponsive_stop(pid_t pid, struct vela_supervisor_monitor *monitor)
{
    say("the compositor has not exited %lld s after the end of the session was requested",
        (long long)(STOP_GRACE_NS / VELA_MONITOR_NS_PER_SEC));
    // The trail first: once a newer sample is emitted, older ones are not.
    flush_unemitted_samples(pid, monitor);
    struct vela_process_resources resources;
    struct vela_resource_sample sample;
    if (vela_process_resources(pid, &resources)
        && vela_supervisor_monitor_record(monitor, now_ns(), &resources, &sample)) {
        emit_resource_sample(pid, &sample);
    }
    flush_unemitted_samples(pid, monitor);
}

static struct timespec timespec_from_ns(int64_t ns)
{
    if (ns <= 0) {
        return (struct timespec) { 0, 0 };
    }
    return (struct timespec) {
        .tv_sec = (time_t)(ns / VELA_MONITOR_NS_PER_SEC),
        .tv_nsec = (long)(ns % VELA_MONITOR_NS_PER_SEC),
    };
}

static bool pending_termination(const sigset_t *term_mask)
{
    const struct timespec zero = { 0, 0 };
    for (;;) {
        int sig = sigtimedwait(term_mask, NULL, &zero);
        if (sig > 0) {
            return true;
        }
        if (errno != EINTR) {
            return false;
        }
    }
}

// The Wayland socket, like wl_display_add_socket_auto: the first free
// wayland-N, with its lock file. It belongs to the supervisor until the end.
struct wayland_socket {
    char name[32];
    char path[PATH_MAX];
    char lock_path[PATH_MAX];
    int fd;
    int lock_fd;
};

static bool create_socket(int runtime_fd, struct wayland_socket *s)
{
    struct sockaddr_un address = { .sun_family = AF_UNIX };
    for (int n = 0; n < 32; ++n) {
        snprintf(s->name, sizeof(s->name), "wayland-%d", n);
        int length = snprintf(s->lock_path, sizeof(s->lock_path), "%s.lock", s->name);
        if (length < 0 || (size_t)length >= sizeof(s->lock_path)) {
            return false;
        }
        snprintf(s->path, sizeof(s->path), "%s", s->name);
        s->lock_fd = openat(runtime_fd, s->lock_path,
            O_CREAT | O_CLOEXEC | O_RDWR | O_NOFOLLOW | O_NONBLOCK, S_IRUSR | S_IWUSR);
        if (s->lock_fd < 0) {
            continue;
        }
        // The lock must be an ordinary file owned by this session's UID;
        // O_NOFOLLOW also rejects pre-existing symlink lock files.
        struct stat lock_info;
        if (fstat(s->lock_fd, &lock_info) != 0 || !S_ISREG(lock_info.st_mode)
            || lock_info.st_uid != geteuid()) {
            close(s->lock_fd);
            continue;
        }
        if (flock(s->lock_fd, LOCK_EX | LOCK_NB) != 0) {
            close(s->lock_fd); // there is already a compositor on this number
            continue;
        }
        // Reclaim only a stale socket owned by us. Never unlink a regular
        // file, directory or symlink just because it has a Wayland name.
        struct stat previous;
        if (fstatat(runtime_fd, s->path, &previous, AT_SYMLINK_NOFOLLOW) == 0) {
            if (!S_ISSOCK(previous.st_mode) || previous.st_uid != geteuid()
                || unlinkat(runtime_fd, s->path, 0) != 0) {
                close(s->lock_fd);
                continue;
            }
        } else if (errno != ENOENT) {
            close(s->lock_fd);
            continue;
        }
        s->fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
        if (s->fd < 0) {
            close(s->lock_fd);
            return false;
        }
        // A bounded copy even if the runtime directory was supplied externally.
        int copied = snprintf(address.sun_path, sizeof(address.sun_path),
            "/proc/self/fd/%d/%s", runtime_fd, s->path);
        if (copied < 0 || (size_t)copied >= sizeof(address.sun_path)) {
            close(s->fd);
            close(s->lock_fd);
            return false;
        }
        if (bind(s->fd, (struct sockaddr *)&address, sizeof(address)) != 0 || listen(s->fd, 128) != 0) {
            close(s->fd);
            close(s->lock_fd);
            continue;
        }
        return true;
    }
    return false;
}

static void reap_all(void)
{
    while (waitpid(-1, NULL, WNOHANG) > 0) {
    }
}

// End of the session: the adopted apps left are closed (SIGTERM, and after two
// seconds SIGKILL for those that didn't listen).
static void close_children(const sigset_t *chld_mask)
{
    // No heap allocations: even under severe OOM, session children should
    // receive SIGTERM and (after the grace period) SIGKILL before we exit.
    int count = vela_supervisor_children(SIGTERM);
    if (count < 0) {
        say("could not enumerate session children for shutdown");
        return;
    }
    if (count == 0) {
        return;
    }
    say("closing the remaining apps (%d)", count);
    int64_t deadline = now_ns() + INT64_C(2) * VELA_MONITOR_NS_PER_SEC;
    for (;;) {
        reap_all();
        count = vela_supervisor_children(0);
        if (count <= 0) {
            break;
        }
        int64_t remaining = deadline - now_ns();
        if (remaining <= 0) {
            break;
        }
        int64_t step = remaining < INT64_C(100) * NS_PER_MS ? remaining : INT64_C(100) * NS_PER_MS;
        struct timespec pause = timespec_from_ns(step);
        (void)sigtimedwait(chld_mask, NULL, &pause);
    }
    if (count < 0) {
        say("could not enumerate remaining session children");
        return;
    }
    if (count > 0) {
        if (vela_supervisor_children(SIGKILL) < 0) {
            say("could not enumerate session children for SIGKILL");
        }
        struct timespec grace = timespec_from_ns(INT64_C(100) * NS_PER_MS);
        (void)sigtimedwait(chld_mask, NULL, &grace);
        reap_all();
    }
}

bool vela_session_hook_path(char *out, size_t size)
{
    return vela_find_executable("vela-session-env", NULL, out, size);
}

// Starts `program` and waits for it to end (without leaving a zombie).
static void run_and_wait(const char *program, const char *argument, const sigset_t *child_mask)
{
    pid_t pid = fork();
    if (pid == 0) {
        sigprocmask(SIG_SETMASK, child_mask, NULL);
        signal(SIGUSR1, SIG_DFL);
        signal(SIGCHLD, SIG_DFL);
        signal(SIGPIPE, SIG_DFL);
        execl(program, program, argument, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        while (waitpid(pid, NULL, 0) < 0 && errno == EINTR) { }
    }
}

int vela_supervise(int argc, char **argv)
{
    // Both processes execute vela-compositor. Give the supervisor its own
    // /proc/<pid>/comm so `pkill -x vela-compositor` never logs out the user.
    // Keep defensive no-op handlers for SIGUSR1 and SIGCHLD (never SIG_IGN)
    // and handle signals synchronously via sigtimedwait so the wait loop sleeps
    // without polling.
    struct sigaction redraw = { .sa_handler = on_noop_signal };
    sigemptyset(&redraw.sa_mask);
    if (sigaction(SIGUSR1, &redraw, NULL) != 0) {
        say("can't install supervisor SIGUSR1 handler: %s", strerror(errno));
        return 1;
    }
    struct sigaction child_action = { .sa_handler = on_noop_signal, .sa_flags = SA_NOCLDSTOP };
    sigemptyset(&child_action.sa_mask);
    if (sigaction(SIGCHLD, &child_action, NULL) != 0) {
        say("can't install supervisor SIGCHLD handler: %s", strerror(errno));
        return 1;
    }
    if (prctl(PR_SET_NAME, "vela-supervise", 0, 0, 0) != 0) {
        say("can't set supervisor process name: %s", strerror(errno));
        return 1;
    }

    sigset_t term_mask, chld_mask, wait_mask, saved_mask;
    sigemptyset(&term_mask);
    sigaddset(&term_mask, SIGTERM);
    sigaddset(&term_mask, SIGINT);
    sigaddset(&term_mask, SIGHUP);
    sigemptyset(&chld_mask);
    sigaddset(&chld_mask, SIGCHLD);
    wait_mask = term_mask;
    sigaddset(&wait_mask, SIGCHLD);
    sigaddset(&wait_mask, SIGUSR1);
    if (sigprocmask(SIG_BLOCK, &wait_mask, &saved_mask) != 0) {
        say("can't block supervisor signals: %s", strerror(errno));
        return 1;
    }

    const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
    int runtime_fd = vela_runtime_dir_open(runtime_dir);
    if (runtime_fd < 0) {
        say("XDG_RUNTIME_DIR must be an absolute, private directory owned by this user");
        return 1;
    }
    // Before the first fork: every compositor of this session shares it.
    int lock_state_fd = vela_lock_state_create();
    if (lock_state_fd < 0) {
        say("can't create the shared lock state: %s", strerror(errno));
        close(runtime_fd);
        return 1;
    }
    // The compositor: the same program, with the same arguments except
    // --supervise, plus the shared lock state. Built here, before socket
    // creation and any fork: the restart child must not allocate.
    char self[PATH_MAX] = { 0 };
    if (readlink("/proc/self/exe", self, sizeof(self) - 1) <= 0) {
        say("can't find my own executable");
        close(lock_state_fd);
        close(runtime_fd);
        return 1;
    }
    char lock_state_argument[32];
    char **arguments = vela_supervisor_arguments(argc, argv, self, lock_state_fd, lock_state_argument,
        sizeof(lock_state_argument));
    if (!arguments) {
        say("can't build the compositor's arguments");
        close(lock_state_fd);
        close(runtime_fd);
        return 1;
    }
    struct wayland_socket socket = { 0 };
    if (!create_socket(runtime_fd, &socket)) {
        say("can't create the Wayland socket");
        free(arguments);
        close(lock_state_fd);
        close(runtime_fd);
        return 1;
    }
    say("socket %s; starting the compositor", socket.name);
    // A session on this socket that ended without cleaning up (killed) may
    // have left its record: not this session's failure.
    vela_incident_remove_at(runtime_fd, socket.name);

    // Apps started in the session (by the shell, with a double fork) stay our
    // children: at the end of the session we know whom to close.
    prctl(PR_SET_CHILD_SUBREAPER, 1);

    int64_t crashes[MAX_CRASHES];
    int crash_count = 0;
    int exit_code = 0;
    bool stop_requested = pending_termination(&term_mask);
    for (bool restarted = false; !stop_requested; restarted = true) {
        pid_t pid = fork();
        if (pid < 0) {
            say("fork: %s", strerror(errno));
            exit_code = 1;
            break;
        }
        if (pid == 0) {
            sigprocmask(SIG_SETMASK, &saved_mask, NULL);
            signal(SIGUSR1, SIG_DFL);
            signal(SIGCHLD, SIG_DFL);
            signal(SIGPIPE, SIG_DFL);
            if (!vela_supervisor_prepare_child(socket.fd, socket.name, runtime_fd, lock_state_fd, restarted)) {
                _exit(127);
            }
            execv(self, arguments);
            _exit(127);
        }

        // Wait synchronously for child exits, termination signals, or the next
        // adaptive resource sample without periodic polling.
        int status = 0;
        bool compositor_exited = false;
        int64_t started = now_ns();
        int64_t next_sample = started;
        int64_t stop_deadline = 0; // set when a stop request is forwarded
        struct vela_supervisor_monitor monitor;
        vela_supervisor_monitor_init(&monitor, started);
        for (;;) {
            // Reap the compositor and any adopted orphans first.
            for (;;) {
                pid_t done = waitpid(-1, &status, WNOHANG);
                if (done == pid) {
                    compositor_exited = true;
                    break;
                }
                if (done < 0) {
                    if (errno == EINTR) {
                        continue;
                    }
                    compositor_exited = true;
                    break;
                }
                if (done == 0) {
                    break;
                }
            }
            if (compositor_exited) {
                break;
            }

            int64_t now = now_ns();
            if (stop_deadline && now >= stop_deadline) {
                stop_deadline = 0;
                log_unresponsive_stop(pid, &monitor);
            }
            if (now >= next_sample) {
                struct vela_process_resources resources;
                if (vela_process_resources(pid, &resources)) {
                    struct vela_resource_sample sample;
                    if (vela_supervisor_monitor_record(&monitor, now, &resources, &sample)) {
                        emit_resource_sample(pid, &sample);
                    }
                }
                next_sample = now + vela_supervisor_monitor_next_delay_ns(&monitor);
            }

            int64_t wake = stop_deadline && stop_deadline < next_sample ? stop_deadline : next_sample;
            int64_t remaining = wake - now_ns();
            if (remaining <= 0) {
                continue;
            }
            struct timespec timeout = timespec_from_ns(remaining);
            int sig = sigtimedwait(&wait_mask, NULL, &timeout);
            if (sig > 0) {
                if (is_termination_signal(sig)) {
                    if (!stop_requested) {
                        stop_deadline = now_ns() + STOP_GRACE_NS;
                    }
                    stop_requested = true;
                    // The compositor handles INT and TERM in its Wayland
                    // loop. Let it stop accepting once dispatch has ended.
                    kill(pid, sig == SIGHUP ? SIGTERM : sig);
                }
            } else if (errno != EAGAIN && errno != EINTR) {
                struct timespec fallback = timespec_from_ns(VELA_MONITOR_FAST_NS);
                nanosleep(&fallback, NULL);
            }
        }

        if (!stop_requested && pending_termination(&term_mask)) {
            stop_requested = true;
        }
        if (stop_requested) {
            // An unsafe-lock exit may have signalled an older supervisor to
            // prevent restart; preserve the dedicated status on new versions.
            if (WIFEXITED(status) && WEXITSTATUS(status) == VELA_EXIT_LOCK_UNSAFE) {
                exit_code = VELA_EXIT_LOCK_UNSAFE;
            }
            break; // the session is closing (logout, shutdown)
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == 0) {
            break; // exited by itself: "Sign out" from the menu
        }
        // Every abnormal exit writes the ring's unlogged trail before its own line.
        flush_unemitted_samples(pid, &monitor);
        if (WIFEXITED(status) && WEXITSTATUS(status) == VELA_EXIT_UNSUPPORTED_GPU) {
            say("No usable Vulkan 1.4 renderer (GPU with DMA-BUF or Mesa Lavapipe), returning to login");
            exit_code = VELA_EXIT_UNSUPPORTED_GPU;
            break; // restarting cannot make the GPU support Vulkan
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == VELA_EXIT_SECRETS_UNAVAILABLE) {
            say("Vela Secrets could not verify its private oo7 service. Returning to login");
            exit_code = VELA_EXIT_SECRETS_UNAVAILABLE;
            break;
        }
        if (WIFEXITED(status) && WEXITSTATUS(status) == VELA_EXIT_LOCK_UNSAFE) {
            say("secure lock state could not be persisted; ending session, never restarting unlocked");
            exit_code = VELA_EXIT_LOCK_UNSAFE;
            break;
        }
        char reason[96];
        if (WIFSIGNALED(status)) {
            say("the compositor crashed (%s)", strsignal(WTERMSIG(status)));
            snprintf(reason, sizeof(reason), "signal %s", strsignal(WTERMSIG(status)));
        } else if (WIFEXITED(status) && WEXITSTATUS(status) == VELA_EXIT_DEVICE_LOST) {
            say("GPU device lost: attempting bounded compositor restart");
            snprintf(reason, sizeof(reason), "GPU device lost");
        } else {
            say("the compositor exited with an error (code %d)", WEXITSTATUS(status));
            snprintf(reason, sizeof(reason), "code %d", WEXITSTATUS(status));
        }
        if (!vela_supervisor_can_accept(socket.fd)) {
            say("Wayland listener unavailable, ending session");
            exit_code = 1;
            break;
        }
        // Only the crashes of the last minute are kept.
        int64_t t = now_ns();
        int kept = 0;
        for (int i = 0; i < crash_count; ++i) {
            if (t - crashes[i] <= CRASH_WINDOW_NS) {
                crashes[kept++] = crashes[i];
            }
        }
        crash_count = kept;
        crashes[crash_count++] = t;
        if (crash_count >= MAX_CRASHES) {
            say("the compositor keeps exiting: giving up, the session ends");
            exit_code = 1;
            break;
        }
        // Before the restart: the next compositor's shell offers a report
        // (docs/post-crash-notification.md). Failing to record changes
        // nothing about the recovery.
        if (!vela_incident_record_at(runtime_fd, socket.name, "compositor", reason, time(NULL), NULL, (long)getpid())) {
            say("can't record the failure for a report");
        }
        say("restarting it");
    }
    free(arguments);

    // Cover exits without compositor cleanup, including exhausted retries.
    // Keep queued connections until session children have been stopped.
    if (shutdown(socket.fd, SHUT_RDWR) != 0) {
        say("can't stop accepting Wayland connections: %s", strerror(errno));
    }
    close_children(&chld_mask);

    // If the compositor couldn't do it (crash), the session is detached from
    // systemd; if it already did, nothing happens.
    char hook[PATH_MAX];
    if (vela_session_hook_path(hook, sizeof(hook))) {
        setenv("WAYLAND_DISPLAY", socket.name, 1);
        run_and_wait(hook, "stop", &saved_mask);
    }
    vela_lock_marker_remove_at(runtime_fd, socket.name);
    vela_incident_remove_at(runtime_fd, socket.name);
    unlinkat(runtime_fd, socket.path, 0);
    close(socket.fd);
    unlinkat(runtime_fd, socket.lock_path, 0);
    close(socket.lock_fd);
    close(lock_state_fd);
    close(runtime_fd);
    return exit_code;
}
