// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the compositor's main, startup and Wayland loop with a private
// display and no graphics device, listening socket or session programs.
#undef NDEBUG
#include "error_screen.h"
#include "render/render.h"
#include "server.h"
#include "session.h"
#include "shell.h"
#include "sleep.h"

#include <assert.h>
#include <getopt.h>
#include <stdlib.h>

enum failure {
    NONE,
    EARLY_LOSS,
    BACKEND_ERROR,
    DEVICE_LOST,
    DEVICE_LOST_AND_BACKEND_ERROR,
    RENDER_ERROR,
    CURSOR_LOST,
    SECRETS_REFUSED,
    LATE_LOSS,
    RUNTIME_LOSS
};
enum phase { CREATED, BACKEND, CURSOR, COMMANDS, SESSION, SHELL, SERVICES, DISPATCHED };
static enum failure failure;
static enum phase reached;
static struct vela_server server;
static struct vela_vulkan vk;
static bool destroyed;

struct vela_server *__wrap_vela_server_create(bool *unsupported_gpu, bool *device_lost)
{
    *unsupported_gpu = *device_lost = false;
    reached = CREATED;
    if (failure == EARLY_LOSS) vela_vulkan_result(&vk, VK_ERROR_DEVICE_LOST, "before backend start");
    return &server;
}

const char *__wrap_wl_display_add_socket_auto(struct wl_display *display)
{
    assert(display == server.display);
    return "wayland-test";
}

bool __wrap_wlr_backend_start(struct wlr_backend *backend)
{
    assert(backend == server.backend);
    reached = BACKEND;
    // A locked DRM output can render inside the new_output callback.
    if (failure == DEVICE_LOST || failure == DEVICE_LOST_AND_BACKEND_ERROR) {
        vela_vulkan_result(&vk, VK_ERROR_DEVICE_LOST, "first frame");
    } else if (failure == RENDER_ERROR) {
        vela_vulkan_abort(&vk, "first frame");
    }
    return failure != BACKEND_ERROR && failure != DEVICE_LOST_AND_BACKEND_ERROR;
}

void __wrap_vela_input_set_cursor_name(struct vela_server *s, const char *name)
{
    assert(s == &server && name);
    reached = CURSOR;
    if (failure == CURSOR_LOST) vela_vulkan_result(&vk, VK_ERROR_DEVICE_LOST, "cursor");
}

void __wrap_vela_commands_listen(struct vela_server *s)
{
    assert(s == &server);
    reached = COMMANDS;
}

bool __wrap_vela_session_start(bool has_session, bool supervised, const struct vela_cursor_config *cursor)
{
    assert(reached == COMMANDS && !has_session && !supervised && !cursor);
    reached = SESSION;
    return failure != SECRETS_REFUSED;
}

void __wrap_vela_shell_start(struct vela_server *s, const char *command)
{
    assert(s == &server && reached == SESSION && command && *command);
    reached = SHELL;
}

void __wrap_vela_polkit_agent_start(struct vela_server *s)
{
    assert(s == &server && reached == SHELL);
    reached = SERVICES;
}
void __wrap_vela_bluetooth_start(struct vela_server *s)
{
    assert(s == &server && reached == SERVICES);
}
void __wrap_vela_updates_start(struct vela_server *s)
{
    assert(s == &server && reached == SERVICES);
}
void __wrap_vela_brightness_start(struct vela_server *s)
{
    assert(s == &server && reached == SERVICES);
    if (failure == LATE_LOSS) vela_vulkan_result(&vk, VK_ERROR_DEVICE_LOST, "before dispatch");
}

void __wrap_vela_server_destroy(struct vela_server *s)
{
    assert(s == &server);
    destroyed = true;
}

static int quit(void *data)
{
    reached = DISPATCHED;
    if (failure == RUNTIME_LOSS) {
        vela_vulkan_result(&vk, VK_ERROR_DEVICE_LOST, "during dispatch");
    } else {
        wl_display_terminate(data);
    }
    return 0;
}

int __real_main(int argc, char **argv);
static void check(enum failure fault, int expected, enum phase last)
{
    failure = fault;
    destroyed = false;
    vk = (struct vela_vulkan) { 0 };
    server = (struct vela_server) { .display = wl_display_create(), .vulkan = &vk, .runtime_dir_fd = -1 };
    assert(server.display);
    vela_vulkan_set_display(&vk, server.display);
    server.loop = wl_display_get_event_loop(server.display);
    struct wl_event_source *timer = wl_event_loop_add_timer(server.loop, quit, server.display);
    assert(timer && wl_event_source_timer_update(timer, 1) == 0);

    char *argv[] = { "vela-compositor", "-s", "test-shell", NULL };
    optind = 0;
    assert(__real_main(3, argv) == expected);
    assert(reached == last);
    assert(destroyed == (last >= SESSION));
    wl_event_source_remove(timer);
    vela_sleep_destroy(server.sleep);
    wl_display_destroy(server.display);
}

int __wrap_main(void)
{
    assert(clearenv() == 0);
    check(NONE, 0, DISPATCHED);
    check(BACKEND_ERROR, 1, BACKEND);
    check(DEVICE_LOST, VELA_EXIT_DEVICE_LOST, BACKEND);
    check(DEVICE_LOST_AND_BACKEND_ERROR, VELA_EXIT_DEVICE_LOST, BACKEND);
    check(RENDER_ERROR, 1, BACKEND);
    check(EARLY_LOSS, VELA_EXIT_DEVICE_LOST, CREATED);
    check(CURSOR_LOST, VELA_EXIT_DEVICE_LOST, CURSOR);
    check(SECRETS_REFUSED, VELA_EXIT_SECRETS_UNAVAILABLE, SESSION);
    check(LATE_LOSS, VELA_EXIT_DEVICE_LOST, SERVICES);
    check(RUNTIME_LOSS, VELA_EXIT_DEVICE_LOST, DISPATCHED);
    return 0;
}
