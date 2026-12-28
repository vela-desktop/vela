// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Check cached locks on real Wayland surfaces and verify
// that walking committed subsurfaces (present in both current and pending
// lists) stays linear in the number of subsurfaces rather than exponential.
#undef NDEBUG
#include "scene/ready.h"

#include <assert.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_subcompositor.h>

enum { CHAIN_DEPTH = 16, COMMIT_ROUNDS = 256 };

struct server_fixture {
    struct wl_display *display;
    struct wl_event_loop *loop;
    struct wlr_compositor *compositor;
    struct wlr_subcompositor *subcompositor;
    struct vela_ready ready;
};

struct client_fixture {
    struct wl_display *display;
    struct wl_client *server_side;
    struct wl_compositor *compositor;
    struct wl_subcompositor *subcompositor;
};

static void on_alarm(int sig)
{
    (void)sig;
    const char msg[] = "ready_test: timed out (exponential subsurface walk)\n";
    (void)!write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(1);
}

static void global(void *data, struct wl_registry *registry, uint32_t name, const char *interface, uint32_t version)
{
    (void)version;
    struct client_fixture *client = data;
    if (strcmp(interface, wl_compositor_interface.name) == 0) {
        client->compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 1);
    } else if (strcmp(interface, wl_subcompositor_interface.name) == 0) {
        client->subcompositor = wl_registry_bind(registry, name, &wl_subcompositor_interface, 1);
    }
}

static void global_remove(void *data, struct wl_registry *registry, uint32_t name)
{
    (void)data;
    (void)registry;
    (void)name;
}

static const struct wl_registry_listener registry_listener = { global, global_remove };

static void pump(struct server_fixture *server, struct client_fixture *client)
{
    for (int i = 0; i < 8; ++i) {
        assert(wl_display_flush(client->display) >= 0);
        assert(wl_event_loop_dispatch(server->loop, 0) >= 0);
        wl_display_flush_clients(server->display);
        while (wl_display_prepare_read(client->display) != 0) {
            assert(wl_display_dispatch_pending(client->display) >= 0);
        }
        struct pollfd fd = { wl_display_get_fd(client->display), POLLIN, 0 };
        if (poll(&fd, 1, 1) > 0) {
            assert(wl_display_read_events(client->display) >= 0);
        } else {
            wl_display_cancel_read(client->display);
        }
        assert(wl_display_dispatch_pending(client->display) >= 0);
    }
}

static int64_t now_ms(void)
{
    struct timespec ts;
    assert(clock_gettime(CLOCK_MONOTONIC, &ts) == 0);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void connect_client(struct server_fixture *server, struct client_fixture *client)
{
    int fds[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, fds) == 0);
    client->server_side = wl_client_create(server->display, fds[0]);
    assert(client->server_side);
    client->display = wl_display_connect_to_fd(fds[1]);
    assert(client->display);
    struct wl_registry *registry = wl_display_get_registry(client->display);
    wl_registry_add_listener(registry, &registry_listener, client);
    pump(server, client);
    wl_registry_destroy(registry);
    assert(client->compositor && client->subcompositor);
}

static void test_cached_locks(struct server_fixture *server, struct client_fixture *client)
{
    struct wl_surface *window = wl_compositor_create_surface(client->compositor);
    pump(server, client);
    uint32_t id = wl_proxy_get_id((struct wl_proxy *)window);
    struct wlr_surface *surface = wlr_surface_from_resource(wl_client_get_object(client->server_side, id));
    assert(vela_ready_can_drain(surface, 0));

    // One lock per frame belongs to the readiness gate. An extra lock
    // models wlroots waiting for the producer to submit a later point.
    uint32_t first = wlr_surface_lock_pending(surface);
    wl_surface_commit(window);
    pump(server, client);
    assert(vela_ready_can_drain(surface, 1));
    uint32_t next = wlr_surface_lock_pending(surface);
    assert(wlr_surface_lock_pending(surface) == next);
    assert(!vela_ready_can_drain(surface, 1));
    wl_surface_commit(window);
    pump(server, client);
    assert(!vela_ready_can_drain(surface, 2));
    wlr_surface_unlock_cached(surface, next);
    assert(vela_ready_can_drain(surface, 2));

    // A later frame can be ready but queued behind the first one.
    wlr_surface_unlock_cached(surface, next);
    assert(vela_ready_can_drain(surface, 1));
    wlr_surface_unlock_cached(surface, first);
    assert(wl_list_empty(&surface->cached));
    wl_surface_destroy(window);
    pump(server, client);
}

static void test_surfaces(void)
{
    assert(unsetenv("VELA_READY_WAIT") == 0);
    struct server_fixture server = { 0 };
    server.display = wl_display_create();
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.compositor = wlr_compositor_create(server.display, 6, NULL);
    assert(server.compositor);
    server.subcompositor = wlr_subcompositor_create(server.display);
    assert(server.subcompositor);
    vela_ready_init(&server.ready, server.compositor);

    struct client_fixture client = { 0 };
    connect_client(&server, &client);
    test_cached_locks(&server, &client);

    struct wl_surface *surfaces[CHAIN_DEPTH + 1] = { 0 };
    struct wl_subsurface *subs[CHAIN_DEPTH] = { 0 };
    surfaces[0] = wl_compositor_create_surface(client.compositor);
    assert(surfaces[0]);
    for (int i = 0; i < CHAIN_DEPTH; ++i) {
        surfaces[i + 1] = wl_compositor_create_surface(client.compositor);
        assert(surfaces[i + 1]);
        subs[i] = wl_subcompositor_get_subsurface(client.subcompositor, surfaces[i + 1], surfaces[i]);
        assert(subs[i]);
        wl_subsurface_set_sync(subs[i]);
    }
    // Commit bottom-up so every subsurface enters both current and pending
    // subsurfaces_above lists of its parent.
    for (int i = CHAIN_DEPTH; i >= 0; --i) {
        wl_surface_commit(surfaces[i]);
    }
    pump(&server, &client);

    const uint64_t visits_before = server.ready.subsurface_visits;
    const int64_t start = now_ms();
    for (int r = 0; r < COMMIT_ROUNDS; ++r) {
        wl_surface_commit(surfaces[0]);
    }
    pump(&server, &client);
    const int64_t elapsed = now_ms() - start;
    const uint64_t visits = server.ready.subsurface_visits - visits_before;
    fprintf(stderr, "ready_test: %d commits on %d-deep chain took %lld ms (%llu visits)\n", COMMIT_ROUNDS, CHAIN_DEPTH,
        (long long)elapsed, (unsigned long long)visits);
    assert(visits == (uint64_t)COMMIT_ROUNDS * CHAIN_DEPTH);

    // An unsynchronized direct child is skipped, while a desync descendant
    // under a synchronized parent is still visited because its ancestor is
    // synchronized.
    wl_subsurface_set_desync(subs[0]);
    const uint64_t desync_root_before = server.ready.subsurface_visits;
    wl_surface_commit(surfaces[0]);
    pump(&server, &client);
    assert(server.ready.subsurface_visits == desync_root_before);

    wl_subsurface_set_sync(subs[0]);
    wl_subsurface_set_desync(subs[1]);
    // Also exercise subsurfaces_below across current and pending lists.
    wl_subsurface_place_below(subs[0], surfaces[0]);
    const uint64_t desync_child_before = server.ready.subsurface_visits;
    wl_surface_commit(surfaces[0]);
    pump(&server, &client);
    assert(server.ready.subsurface_visits - desync_child_before == CHAIN_DEPTH);

    for (int i = CHAIN_DEPTH - 1; i >= 0; --i) {
        wl_subsurface_destroy(subs[i]);
        wl_surface_destroy(surfaces[i + 1]);
    }
    wl_surface_destroy(surfaces[0]);
    wl_subcompositor_destroy(client.subcompositor);
    wl_compositor_destroy(client.compositor);
    pump(&server, &client);
    wl_display_disconnect(client.display);
    wl_display_destroy_clients(server.display);
    vela_ready_finish(&server.ready);
    wl_display_destroy(server.display);
}

static void test_disabled_env(void)
{
    assert(setenv("VELA_READY_WAIT", "0", 1) == 0);
    struct server_fixture server = { 0 };
    server.display = wl_display_create();
    assert(server.display);
    server.compositor = wlr_compositor_create(server.display, 6, NULL);
    assert(server.compositor);
    vela_ready_init(&server.ready, server.compositor);
    assert(!server.ready.enabled);
    assert(server.ready.subsurface_visits == 0);
    vela_ready_finish(&server.ready);
    wl_display_destroy(server.display);
    assert(unsetenv("VELA_READY_WAIT") == 0);
}

int main(void)
{
    assert(signal(SIGALRM, on_alarm) != SIG_ERR);
    alarm(120); // room for Valgrind (VELA_TEST_TIMEOUT_SCALE)
    test_surfaces();
    test_disabled_env();
    puts("ready passed");
    return 0;
}
