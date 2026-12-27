// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// A locker that has sent unlock_and_destroy still owns its process group
// during cleanup. A subsequent launch must have independent supervision.
#undef NDEBUG
#include <assert.h>
#include "../src/lock.c"

static void assert_reaped(pid_t child)
{
    assert(waitpid(child, NULL, WNOHANG) == -1 && errno == ECHILD);
}

// Exercise the real wlroots protocol without a display socket, PAM or a GPU.
// Queue unlock_and_destroy before the barrier, dispatch it only after resume.
static void stale_unlock(struct vela_server *server, struct vela_lock *lock)
{
    int pair[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, pair) == 0);
    server->lock = lock;
    server->seat = wlr_seat_create(server->display, "private");
    server->locked = true;
    wl_list_init(&server->outputs);
    lock->locker_client = wl_client_create(server->display, pair[0]);
    assert(lock->locker_client);
    lock->locker_client_destroy.notify = handle_locker_client_destroy;
    wl_client_add_destroy_listener(lock->locker_client, &lock->locker_client_destroy);

    // wl_display.get_registry(2), wl_registry.bind(manager, 3), manager.lock(4).
    const uint32_t global = wl_global_get_name(lock->manager->global, lock->locker_client);
    const char interface[] = "ext_session_lock_manager_v1";
    const uint32_t bind[] = { 1, (12u << 16) | 1, 2, 2, (24u + sizeof(interface)) << 16, global, sizeof(interface) };
    const uint32_t request[] = { 1, 3, 3, (12u << 16) | 1, 4 };
    _Static_assert(sizeof(interface) % 4 == 0, "Wayland string padding");
    assert(write(pair[1], bind, sizeof(bind)) == sizeof(bind));
    assert(write(pair[1], interface, sizeof(interface)) == sizeof(interface));
    assert(write(pair[1], request, sizeof(request)) == sizeof(request));
    assert(wl_event_loop_dispatch(server->loop, 5) >= 0);
    assert(lock->lock);

    const uint32_t unlock[] = { 4, (8u << 16) | 2 };
    assert(write(pair[1], unlock, sizeof(unlock)) == sizeof(unlock));
    vela_lock_sleep_barrier(lock, true, false);
    assert(!lock->lock && !lock->locker_client && !lock->retry.scheduled);
    handle_unlock(&lock->unlock, NULL);
    assert(server->locked);
    vela_lock_sleep_barrier(lock, false, false);
    assert(lock->retry.scheduled);
    assert(wl_event_source_timer_update(lock->respawn, 0) == 0); // don't launch a real locker
    vela_lock_retry_registered(&lock->retry);
    assert(wl_event_loop_dispatch(server->loop, 5) >= 0);
    assert(server->locked && !lock->sleep_barrier && !lock->lock);
    close(pair[1]);
    server->locked = false;
}

int main(void)
{
    unsetenv("VELA_SCREEN_OFF");
    struct vela_input input = { 0 };
    struct vela_server server = { .display = wl_display_create(), .runtime_dir_fd = -1, .input = &input };
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.scene = vela_scene_create();
    server.layers.lock = vela_tree_create(server.scene->root);
    struct vela_lock *lock = vela_lock_create(&server);

    lock_start_launcher(lock, "exit 19");
    pid_t clean = lock->launcher_pid;
    assert(clean > 0 && lock->locker_client);
    handle_lock_destroy(&lock->destroy, NULL);
    assert(!lock->launcher_pid && !lock->locker_client);
    // Observe the actual exit code without consuming the production reaper's child.
    siginfo_t info = { 0 };
    assert(waitid(P_PID, clean, &info, WEXITED | WNOWAIT) == 0);
    assert(info.si_code == CLD_EXITED && info.si_status == 19);

    lock_start_launcher(lock, "exec sleep 30");
    pid_t next = lock->launcher_pid;
    assert(next > 0 && next != clean);
    while (!wl_list_empty(&lock->exiting_launchers)) {
        assert(wl_event_loop_dispatch(server.loop, -1) == 0);
    }
    assert_reaped(clean);
    assert(lock->launcher_pid == next && waitpid(next, NULL, WNOHANG) == 0);

    // The second locker stays alive after unlock. Its grace timer must reap
    // it too, while the display and command loop continue running.
    handle_lock_destroy(&lock->destroy, NULL);
    while (!wl_list_empty(&lock->exiting_launchers)) {
        assert(wl_event_loop_dispatch(server.loop, -1) == 0);
    }
    assert_reaped(next);

    stale_unlock(&server, lock);

    // Shutdown while another launcher is still in its grace period.
    lock_start_launcher(lock, "exec sleep 30");
    pid_t last = lock->launcher_pid;
    assert(last > 0);
    handle_lock_destroy(&lock->destroy, NULL);
    vela_lock_destroy(lock);
    assert_reaped(last);
    wl_display_destroy_clients(server.display);
    vela_node_destroy(&server.layers.lock->node);
    vela_scene_destroy(server.scene);
    wl_display_destroy(server.display);
    return 0;
}
