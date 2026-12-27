// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Real session bus protocol and idle timer, with no backend, outputs or PAM.
#include "lock.h"
#include "scene/scene.h"
#include "server.h"
#include "util.h"

#undef NDEBUG
#include <assert.h>
#include <poll.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <systemd/sd-bus.h>
#include <unistd.h>
#include <wlr/types/wlr_seat.h>

#define SERVICE "org.freedesktop.ScreenSaver"
#define PATH "/org/freedesktop/ScreenSaver"

static struct vela_server server;
static sd_bus *service_bus;
static unsigned idle_resets;
static int screen_delay;

// Keep a reference to the service connection so we can cut it without
// disconnecting the clients or stopping the private bus.
int __real_sd_bus_open_user(sd_bus **bus);
int __wrap_sd_bus_open_user(sd_bus **bus)
{
    int r = __real_sd_bus_open_user(bus);
    if (r >= 0) service_bus = sd_bus_ref(*bus);
    return r;
}

int __real_wl_event_source_timer_update(struct wl_event_source *source, int ms);
int __wrap_wl_event_source_timer_update(struct wl_event_source *source, int ms)
{
    if (server.lock && source == server.lock->idle_timer) {
        screen_delay = ms;
        if (ms == server.lock->screen_off_ms) ++idle_resets;
    }
    return __real_wl_event_source_timer_update(source, ms);
}

static bool has_owner(sd_bus *bus)
{
    sd_bus_message *reply = NULL;
    assert(sd_bus_call_method(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
               "NameHasOwner", NULL, &reply, "s", SERVICE)
        >= 0);
    int owned;
    assert(sd_bus_message_read(reply, "b", &owned) > 0);
    sd_bus_message_unref(reply);
    return owned;
}

static int received(sd_bus_message *reply, void *data, sd_bus_error *error)
{
    sd_bus_message **out = data;
    *out = sd_bus_message_ref(reply);
    return 1;
}

static uint32_t call(
    sd_bus *client, const char *path, const char *method, const char *expected_error, const char *signature, ...)
{
    sd_bus_message *request = NULL, *reply = NULL;
    assert(sd_bus_message_new_method_call(client, &request, SERVICE, path, SERVICE, method) >= 0);
    va_list args;
    va_start(args, signature);
    assert(sd_bus_message_appendv(request, signature, args) >= 0);
    va_end(args);
    assert(sd_bus_call_async(client, NULL, request, received, &reply, 0) >= 0);
    sd_bus_message_unref(request);
    while (!reply) {
        assert(wl_event_loop_dispatch(server.loop, 2) >= 0);
        assert(sd_bus_process(client, NULL) >= 0);
    }
    uint32_t cookie = 0;
    if (expected_error) {
        assert(sd_bus_message_is_method_error(reply, expected_error));
    } else {
        assert(!sd_bus_message_is_method_error(reply, NULL));
        if (strcmp(method, "Inhibit") == 0) {
            assert(sd_bus_message_read(reply, "u", &cookie) > 0 && cookie);
        } else {
            assert(sd_bus_message_is_empty(reply));
        }
    }
    sd_bus_message_unref(reply);
    return cookie;
}

static void expire_idle_timer(void)
{
    assert(wl_event_source_timer_update(server.lock->idle_timer, 1) == 0);
    usleep(3000);
    assert(wl_event_loop_dispatch(server.loop, 0) == 0);
}

static void test_screen_deadlines(void)
{
    struct vela_lock *lock = server.lock;
    const int duration = lock->screen_off_ms;
    // On AC, Never suppresses the timer. Dropping the last portal hold
    // still sets the origin for the next battery interval.
    vela_lock_screen_timeout(lock, 0, true);
    lock->portal_idle = true;
    vela_lock_update_idle_inhibit(lock);
    lock->screen_origin_ns = vela_now_ns() - 600 * VELA_NS_PER_SEC;
    const int64_t release = vela_now_ns();
    lock->portal_idle = false;
    vela_lock_update_idle_inhibit(lock);
    assert(!screen_delay && lock->screen_origin_ns >= release);
    vela_lock_screen_timeout(lock, 300000, false);
    assert(screen_delay > 299000 && screen_delay <= 300000);

    // The lock has engaged on battery. Plugging in during the five
    // seconds before DPMS must honor the longer AC timer without unlocking.
    server.locked = lock->locking = true;
    lock->screen_origin_ns = vela_now_ns() - 302 * VELA_NS_PER_SEC;
    assert(wl_event_source_timer_update(lock->idle_timer, 1) == 0);
    vela_lock_screen_timeout(lock, 600000, false);
    assert(!lock->locking && server.locked && screen_delay > 297000 && screen_delay <= 298000);
    usleep(3000);
    assert(wl_event_loop_dispatch(server.loop, 0) == 0 && !lock->screens_off);
    // A shorter, already overdue timeout must not extend the grace period.
    lock->locking = true;
    assert(wl_event_source_timer_update(lock->idle_timer, 2000) == 0);
    vela_lock_screen_timeout(lock, 120000, false);
    assert(lock->locking && screen_delay == 2000);
    // Editing the current timeout explicitly restarts its interval.
    vela_lock_screen_timeout(lock, duration, true);
    assert(!lock->locking && screen_delay == duration && server.locked);
    server.locked = false;
}

static void test_clients(sd_bus *steam, sd_bus *sdl)
{
    struct vela_lock *lock = server.lock;
    vela_lock_set_caffeine(lock, true);
    lock->caffeine_until_ns = 1;
    expire_idle_timer();
    assert(!lock->caffeine && !lock->screens_off);
    call(steam, PATH, "SimulateUserActivity", NULL, "");
    uint32_t first = call(steam, PATH, "Inhibit", NULL, "ss", "Steam", "User/Controller Activity");
    uint32_t game = call(sdl, PATH, "Inhibit", NULL, "ss", "SDL Application", "Playing a game");
    uint32_t second = call(steam, "/ScreenSaver", "Inhibit", NULL, "ss", "Steam", "Video");
    assert(first != game && first != second && second != game);
    call(sdl, PATH, "SimulateUserActivity", NULL, "");
    assert(lock->dbus_inhibited && !lock->caffeine);
    // Neither a held request nor the bus connection needs a polling tick.
    struct pollfd loop = { .fd = wl_event_loop_get_fd(server.loop), .events = POLLIN };
    assert(poll(&loop, 1, 50) == 0);
    expire_idle_timer();
    assert(!lock->screens_off);

    call(steam, PATH, "UnInhibit", SD_BUS_ERROR_INVALID_ARGS, "u", game);
    call(sdl, PATH, "UnInhibit", NULL, "u", game);
    call(sdl, PATH, "UnInhibit", SD_BUS_ERROR_INVALID_ARGS, "u", game);
    call(steam, PATH, "UnInhibit", NULL, "u", first);
    assert(lock->dbus_inhibited);
    vela_lock_set_caffeine(lock, true);
    unsigned before = idle_resets;
    call(steam, "/ScreenSaver", "UnInhibit", NULL, "u", second);
    assert(idle_resets == before + 1);
    assert(!lock->dbus_inhibited && lock->caffeine);
    expire_idle_timer();
    assert(!lock->screens_off);
    vela_lock_set_caffeine(lock, false);

    // Activity without an inhibitor resets the timer just once.
    before = idle_resets;
    call(sdl, PATH, "SimulateUserActivity", NULL, "");
    assert(idle_resets == before + 1);
    assert(!lock->screens_off && !lock->dbus_inhibited);
    expire_idle_timer();
    assert(lock->screens_off);
    vela_lock_note_activity(lock);

    for (int i = 0; i < 32; ++i) call(steam, PATH, "Inhibit", NULL, "ss", "Steam", "Playing");
    call(steam, PATH, "Inhibit", SD_BUS_ERROR_LIMITS_EXCEEDED, "ss", "Steam", "Playing");
    game = call(sdl, PATH, "Inhibit", NULL, "ss", "SDL", "Playing");
    // Losing an auxiliary name is not a disconnect.
    assert(sd_bus_request_name(sdl, "org.vela.TestPlayer", 0) >= 0);
    assert(sd_bus_release_name(sdl, "org.vela.TestPlayer") >= 0);
    vela_lock_set_caffeine(lock, true);
    vela_lock_set_caffeine(lock, false);
    expire_idle_timer();
    assert(!lock->screens_off);

    server.locked = true;
    vela_lock_update_idle_inhibit(lock);
    // The existing lock does not disable screen-off. Once a local hold
    // expires, restart its timer even if it already fired while inhibited.
    lock->caffeine = true;
    vela_lock_update_idle_inhibit(lock);
    expire_idle_timer();
    assert(!lock->screens_off);
    before = idle_resets;
    lock->caffeine = false;
    vela_lock_update_idle_inhibit(lock);
    assert(idle_resets == before + 1);
    before = idle_resets;
    call(sdl, PATH, "SimulateUserActivity", NULL, "");
    assert(idle_resets == before);
    expire_idle_timer();
    assert(lock->screens_off);
    call(sdl, PATH, "SimulateUserActivity", NULL, "");
    assert(server.locked && lock->screens_off);
    vela_lock_note_activity(lock);
    const int duration = lock->screen_off_ms;
    lock->locking = true;
    assert(wl_event_source_timer_update(lock->idle_timer, 1) == 0);
    vela_lock_screen_timeout(lock, 0, false);
    vela_lock_note_activity(lock);
    usleep(3000);
    assert(wl_event_loop_dispatch(server.loop, 0) == 0);
    assert(!lock->screens_off && !lock->locking);
    vela_lock_screen_timeout(lock, duration, true);
    server.locked = false;
    vela_lock_note_activity(lock);
    call(sdl, PATH, "UnInhibit", NULL, "u", game);
    assert(lock->dbus_inhibited);
}

int main(int argc, char **argv)
{
    assert(argc == 2 && *argv[1]);
    assert(setenv("DBUS_SESSION_BUS_ADDRESS", argv[1], 1) == 0);
    assert(setenv("VELA_SCREEN_OFF", "1", 1) == 0);
    assert(setenv("VELA_LOCK_ON_IDLE", "no", 1) == 0);
    server.display = wl_display_create();
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.scene = vela_scene_create();
    server.layers.lock = vela_tree_create(server.scene->root);
    server.seat = wlr_seat_create(server.display, "test");
    wl_list_init(&server.outputs);
    server.lock = vela_lock_create(&server);
    assert(!server.lock->screensaver); // a nested guest leaves the host alone
    vela_lock_destroy(server.lock);
    server.lock = NULL;

    sd_bus *steam = NULL, *sdl = NULL;
    assert(__real_sd_bus_open_user(&steam) >= 0 && __real_sd_bus_open_user(&sdl) >= 0);
    server.session = (struct wlr_session *)&server;
    // An existing desktop keeps its name. Vela doesn't queue to take over.
    assert(sd_bus_request_name(sdl, SERVICE, 0) >= 0);
    server.lock = vela_lock_create(&server);
    assert(service_bus);
    while (sd_bus_is_open(service_bus)) assert(wl_event_loop_dispatch(server.loop, 10) >= 0);
    service_bus = sd_bus_unref(service_bus);
    assert(sd_bus_release_name(sdl, SERVICE) >= 0);
    assert(!has_owner(sdl));
    vela_lock_destroy(server.lock);
    server.lock = NULL;

    server.lock = vela_lock_create(&server);
    while (!has_owner(steam)) assert(wl_event_loop_dispatch(server.loop, 5) >= 0);
    test_screen_deadlines();
    test_clients(steam, sdl);
    sd_bus_close_unref(steam);
    while (server.lock->dbus_inhibited) assert(wl_event_loop_dispatch(server.loop, 10) >= 0);
    expire_idle_timer();
    assert(server.lock->screens_off);

    vela_lock_note_activity(server.lock);
    call(sdl, PATH, "Inhibit", NULL, "ss", "SDL", "Playing");
    assert(server.lock->dbus_inhibited);
    assert(shutdown(sd_bus_get_fd(service_bus), SHUT_RDWR) == 0);
    while (server.lock->dbus_inhibited) assert(wl_event_loop_dispatch(server.loop, 10) >= 0);
    expire_idle_timer();
    assert(server.lock->screens_off);
    service_bus = sd_bus_unref(service_bus);
    vela_lock_destroy(server.lock);
    server.lock = NULL;
    assert(!has_owner(sdl));
    sd_bus_close_unref(sdl);
    wl_display_destroy_clients(server.display);
    vela_node_destroy(&server.layers.lock->node);
    vela_scene_destroy(server.scene);
    wl_display_destroy(server.display);
    return 0;
}
