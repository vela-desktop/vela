// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The actual child and Wayland timer callbacks without graphics. Simulate
// failed launches (no pidfd to signal exit), then a real child that exits 0.
#undef NDEBUG
#include "incident.h"
#include "recovery_language.h"
#include "scene/scene.h"
#include "server.h"
#include "shell_retry.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <unistd.h>

static void policy(void)
{
    assert(vela_shell_command("vela-shell"));
    assert(vela_shell_command("/usr/bin/vela-shell"));
    assert(!vela_shell_command("/usr/bin/other-vela-shell"));
    assert(!vela_shell_command("exec echo /usr/bin/vela-shell"));
    assert(!vela_shell_command("other;/bin/vela-shell"));
    assert(!vela_shell_command("sh -c 'exit 3'"));

    unsigned failures = 0;
    const int seconds[] = { 0, 0, 10, 30, 120, 300, 900, 900, 900 };
    for (size_t i = 0; i < sizeof(seconds) / sizeof(seconds[0]); ++i) {
        assert(vela_shell_retry_delay(&failures, 60 * VELA_NS_PER_SEC - 1) == seconds[i]);
    }
    // Reset on a stable instance. Its own failure doesn't consume one of
    // the three replacement instances.
    assert(vela_shell_retry_delay(&failures, 60 * VELA_NS_PER_SEC) == 0);
    assert(failures == 0);
    assert(vela_shell_retry_delay(&failures, 0) == 0);
    assert(vela_shell_retry_delay(&failures, 0) == 0);
    assert(vela_shell_retry_delay(&failures, 0) == 10);
}

static void language(void)
{
    const char *codes = "en,de,es_150,it";
    assert(setenv("LANGUAGE", "it:en", 1) == 0);
    assert(setenv("LC_ALL", "C", 1) == 0);
    assert(setenv("LC_MESSAGES", "it_IT.UTF-8", 1) == 0);
    assert(setenv("LANG", "en_US.UTF-8", 1) == 0);
    assert(vela_recovery_italian("unknown", codes));
    assert(vela_recovery_italian("", codes));
    assert(vela_recovery_italian("es", codes));
    assert(!vela_recovery_italian("es_150", codes));
    assert(!vela_recovery_italian("de", codes));
    assert(!vela_recovery_italian(" de\t", codes));
    assert(!vela_recovery_italian("en", codes));

    assert(unsetenv("LANGUAGE") == 0);
    assert(vela_recovery_italian("it", codes));
    assert(vela_recovery_italian("it ", codes));
    assert(!vela_recovery_italian("it_IT", codes));
    assert(setenv("LC_ALL", "", 1) == 0);
    assert(vela_recovery_italian("unknown", codes));
    assert(unsetenv("LC_MESSAGES") == 0);
    assert(!vela_recovery_italian("", codes));
    assert(setenv("LANG", "it", 1) == 0);
    assert(vela_recovery_italian("", codes));
}

static int launches;
static bool fail_timer;

int __real_wl_event_source_timer_update(struct wl_event_source *source, int ms);

int __wrap_wl_event_source_timer_update(struct wl_event_source *source, int ms)
{
    if (fail_timer) {
        fail_timer = false;
        errno = ENOMEM;
        return -1;
    }
    return __real_wl_event_source_timer_update(source, ms);
}

bool __real_vela_child_start(struct vela_child *child, struct wl_event_loop *loop, const char *command);

bool __wrap_vela_child_start(struct vela_child *child, struct wl_event_loop *loop, const char *command)
{
    assert(strcmp(command, "/test/vela-shell") == 0);
    assert(child->pid == -1 && child->source == NULL);
    return ++launches > 3 && __real_vela_child_start(child, loop, "exit 0");
}

static void recovery(bool quit)
{
    struct vela_server server = { .locked = true, .socket_name = "test" };
    char directory[] = "shell-recovery-XXXXXX";
    assert(mkdtemp(directory));
    server.runtime_dir_fd = open(directory, O_DIRECTORY | O_RDONLY | O_CLOEXEC);
    assert(server.runtime_dir_fd >= 0);
    server.display = wl_display_create();
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    vela_child_init(&server.shell, "Shell", SIGKILL, -1);
    launches = 0;
    fail_timer = !quit;
    vela_shell_start(&server, "/test/vela-shell");
    struct vela_shell_recovery *r = &server.shell_recovery;
    if (!quit) {
        // A failed timer arm must still permit a manual attempt, even if
        // the immediate retry deadline has passed during the lock.
        struct vela_tree overlay = { 0 };
        wl_list_init(&overlay.children);
        wl_list_init(&server.views);
        wl_list_init(&server.outputs);
        server.layers.overlay = &overlay;
        assert(!r->timer && r->active && !vela_shell_retry(&server));
        server.locked = false;
        assert(vela_shell_retry(&server) && r->timer);
        int64_t pending = r->deadline_ns;
        assert(vela_shell_retry(&server) && r->deadline_ns == pending);
        assert(launches == 1);
        server.locked = true;
        server.layers.overlay = NULL;
    }
    while (launches < 3) {
        assert(wl_event_loop_dispatch(server.loop, 50) == 0);
    }
    assert(r->active && r->deadline_ns > vela_now_ns());
    assert(server.recovery_panel == NULL && !vela_shell_retry(&server));
    // Expire the one deadline without waiting ten seconds on every CPU lane.
    r->deadline_ns = vela_now_ns();
    assert(wl_event_source_timer_update(r->timer, 1) == 0);
    if (quit) {
        vela_server_quit(&server);
    }
    while (r->timer) {
        assert(wl_event_loop_dispatch(server.loop, 50) == 0);
    }
    assert(wl_event_loop_dispatch(server.loop, 10) == 0);
    assert(launches == (quit ? 3 : 4));
    assert(!r->active && !r->deadline_ns && server.shell.pid == -1);
    vela_shell_stop(&server);
    wl_display_destroy(server.display);
    vela_incident_remove_at(server.runtime_dir_fd, server.socket_name);
    close(server.runtime_dir_fd);
    assert(rmdir(directory) == 0);
}

int main(void)
{
    policy();
    recovery(true);
    recovery(false);
    language();
    return 0;
}
