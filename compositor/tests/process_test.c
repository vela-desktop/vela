// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Children of the compositor (process.c), on a real event loop, no GPU: a
// child's exit reaches its callback, and a child whose pidfd can't be
// watched (descriptors exhausted) is stopped and reaped instead of staying
// unwatched (docs/memory-allocation-policy.md, point 2b).

#undef NDEBUG // CI uses RelWithDebInfo: assertions must remain active.
#include "process.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <wayland-server-core.h>

static int exits;
static int last_status;

static void exited(struct vela_child *child, int status)
{
    (void)child;
    ++exits;
    last_status = status;
}

static int lowest_free_descriptor(void)
{
    int fd = 0;
    while (fcntl(fd, F_GETFD) != -1 || errno != EBADF) {
        ++fd;
    }
    return fd;
}

static void exit_reaches_the_callback(struct wl_event_loop *loop)
{
    struct vela_child child;
    vela_child_init(&child, "test", SIGTERM, -1);
    child.exited = exited;
    assert(vela_child_start(&child, loop, "exit 3"));
    assert(child.pid > 0 && child.source);
    for (int i = 0; i < 100 && !exits; ++i) {
        wl_event_loop_dispatch(loop, 50);
    }
    assert(exits == 1);
    assert(WIFEXITED(last_status) && WEXITSTATUS(last_status) == 3);
    assert(child.pid == -1 && child.pidfd == -1 && !child.source);
    vela_child_stop(&child);
}

static void an_unwatched_child_is_reaped(struct wl_event_loop *loop, int free_fds)
{
    struct rlimit saved;
    assert(getrlimit(RLIMIT_NOFILE, &saved) == 0);
    // Zero descriptors fails pidfd_open; one fails the watch's duplicate.
    struct rlimit low = { (rlim_t)lowest_free_descriptor() + free_fds, saved.rlim_max };
    assert(setrlimit(RLIMIT_NOFILE, &low) == 0);
    struct vela_child child;
    vela_child_init(&child, "test", SIGTERM, -1);
    child.exited = exited;
    bool started = vela_child_start(&child, loop, "exec sleep 30");
    assert(setrlimit(RLIMIT_NOFILE, &saved) == 0);
    assert(!started);
    assert(child.pid == -1 && child.pidfd == -1 && !child.source);
    // Reaped already: no child is left, not even a zombie.
    errno = 0;
    assert(waitpid(-1, NULL, WNOHANG) == -1 && errno == ECHILD);
    assert(exits == 1); // its exit was not reported as one of the child's
    vela_child_stop(&child);
}

// What `restarting` heard: the shell's failure is recorded for a report
// (incident.h) only when it is restarted, never for a clean exit.
static int restarts;
static char restart_reason[64];

static void restarting(struct vela_child *child, const char *reason)
{
    assert(child->pid == -1); // the failed process is gone, the new one not started yet
    ++restarts;
    snprintf(restart_reason, sizeof(restart_reason), "%s", reason);
}

static void restart_policy(struct wl_event_loop *loop, const char *command, int expected_starts, const char *reason)
{
    struct vela_child child;
    vela_child_init(&child, "restart-policy", SIGTERM, 42);
    child.restarting = restarting;
    restarts = 0;
    restart_reason[0] = '\0';
    assert(vela_child_start(&child, loop, command));
    int starts = 0;
    while (child.source) {
        pid_t pid = child.pid;
        do {
            assert(wl_event_loop_dispatch(loop, 100) == 0);
        } while (child.pid == pid);
        ++starts;
        assert(starts <= expected_starts);
    }
    assert(starts == expected_starts && child.pidfd == -1 && !child.command);
    // Every start but the first was a restart; the last failure, after which
    // it isn't restarted, isn't one.
    assert(restarts == expected_starts - 1);
    assert(strcmp(restart_reason, reason) == 0);
    vela_child_stop(&child);
}

// Vela's programs: next to the compositor, else in VELA_LIBEXECDIR, else in
// the $VELA_LIBEXECDIR of the session launcher (a compositor built for
// another prefix or layout than the installed Vela).
static void programs_are_found(void)
{
    char path[4096];
    char command[4200];
    assert(vela_find_executable("vela-process-test", NULL, path, sizeof(path)));
    assert(strstr(path, "/vela-process-test"));

    // The test's own directory (mkdtemp: private to us), in the working
    // directory: the build tree under ctest.
    char dir[512];
    assert(getcwd(dir, sizeof(dir) - 32));
    strcat(dir, "/vela-process-test-XXXXXX");
    assert(mkdtemp(dir));
    const char *name = "vela-process-test-helper";
    char helper[600];
    snprintf(helper, sizeof(helper), "%s/%s", dir, name);

    unsetenv("VELA_LIBEXECDIR");
    assert(!vela_find_executable(name, NULL, path, sizeof(path)));
    setenv("VELA_LIBEXECDIR", dir, 1);
    assert(!vela_find_executable(name, NULL, path, sizeof(path))); // not there yet

    int fd = open(helper, O_WRONLY | O_CREAT | O_EXCL, 0600);
    assert(fd >= 0);
    close(fd);
    assert(!vela_find_executable(name, NULL, path, sizeof(path))); // not executable
    assert(chmod(helper, 0700) == 0);
    assert(vela_find_executable(name, NULL, path, sizeof(path)));
    assert(strcmp(path, helper) == 0);
    assert(vela_find_program(name, NULL, command, sizeof(command)));
    char quoted[640];
    snprintf(quoted, sizeof(quoted), "'%s'", helper);
    assert(strcmp(command, quoted) == 0);

    setenv("VELA_LIBEXECDIR", dir + 1, 1); // relative: ignored
    assert(!vela_find_executable(name, NULL, path, sizeof(path)));

    unsetenv("VELA_LIBEXECDIR");
    unlink(helper);
    rmdir(dir);
}

int main(void)
{
    programs_are_found();
    struct wl_event_loop *loop = wl_event_loop_create();
    assert(loop);
    exit_reaches_the_callback(loop);
    an_unwatched_child_is_reaped(loop, 0);
    an_unwatched_child_is_reaped(loop, 1);
    restart_policy(loop, "exit 0", 1, "");
    restart_policy(loop, "exit 42", 1, "");
    restart_policy(loop, "exit 1", 3, "code 1");
    restart_policy(loop, "kill -TERM $$", 3, "signal Terminated");
    wl_event_loop_destroy(loop);
    puts("process: ok");
    return 0;
}
