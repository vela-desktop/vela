// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// An sd-bus connection driven by the Wayland event loop (src/buswatch.h),
// between two peers over a socket pair: no bus is needed.

#include "buswatch.h"

#undef NDEBUG
#include <assert.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/socket.h>
#include <unistd.h>

struct peer {
    sd_bus *bus;
    struct vela_bus_watch watch;
    int dispatches, most, calls, replies, timeouts, in_turn;
    bool closed;
};

static int dispatch(void *data)
{
    struct peer *peer = data;
    ++peer->dispatches;
    peer->in_turn = 0;
    int more = vela_bus_process(peer->bus);
    if (peer->in_turn > peer->most) {
        peer->most = peer->in_turn;
    }
    if (more < 0 || vela_bus_watch_update(&peer->watch, peer->bus, more) < 0) {
        vela_bus_watch_stop(&peer->watch);
        peer->closed = true;
    }
    return 0;
}

static int called(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct peer *peer = data;
    ++peer->in_turn;
    if (!sd_bus_message_is_method_call(message, "org.vela.Test", "Ping")) {
        return 0;
    }
    ++peer->calls;
    return sd_bus_reply_method_return(message, "");
}

static int swallowed(sd_bus_message *message, void *data, sd_bus_error *error)
{
    return 1; // no reply: the caller times out
}

static int replied(sd_bus_message *message, void *data, sd_bus_error *error)
{
    struct peer *peer = data;
    if (!sd_bus_message_is_method_error(message, NULL)) {
        ++peer->replies;
    } else if (sd_bus_message_get_errno(message) == ETIMEDOUT) {
        ++peer->timeouts;
    }
    return 0;
}

static void open_peer(struct peer *peer, struct wl_event_loop *loop, int fd, bool server)
{
    sd_id128_t id;
    assert(sd_id128_randomize(&id) >= 0);
    assert(sd_bus_new(&peer->bus) >= 0 && sd_bus_set_fd(peer->bus, fd, fd) >= 0);
    if (server) {
        assert(sd_bus_set_server(peer->bus, 1, id) >= 0);
    }
    assert(sd_bus_start(peer->bus) >= 0);
    peer->watch = (struct vela_bus_watch) { .loop = loop, .dispatch = dispatch, .data = peer };
    assert(vela_bus_watch_update(&peer->watch, peer->bus, true) == 0);
}

static void ping(struct peer *client, const char *member, uint64_t timeout_us)
{
    sd_bus_message *call = NULL;
    assert(sd_bus_message_new_method_call(client->bus, &call, NULL, "/", "org.vela.Test", member) >= 0);
    assert(sd_bus_call_async(client->bus, NULL, call, replied, client, timeout_us) >= 0);
    sd_bus_message_unref(call);
}

static void run(struct wl_event_loop *loop, const int *count, int until)
{
    for (int i = 0; i < 2000 && *count < until; ++i) {
        assert(wl_event_loop_dispatch(loop, 5) >= 0);
    }
    assert(*count == until);
}

int main(void)
{
    struct wl_event_loop *loop = wl_event_loop_create();
    assert(loop);
    int fds[2];
    assert(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0, fds) == 0);
    struct peer server = { 0 }, client = { 0 };
    open_peer(&server, loop, fds[0], true);
    open_peer(&client, loop, fds[1], false);
    assert(sd_bus_add_filter(server.bus, NULL, called, &server) >= 0);

    // Sent from outside a dispatch: woken, it goes out and is answered.
    ping(&client, "Ping", 0);
    vela_bus_watch_wake(&client.watch);
    run(loop, &client.replies, 1);

    // A burst is spread over several turns, and all of it is handled.
    for (int i = 0; i < 100; ++i) {
        ping(&client, "Ping", 0);
    }
    vela_bus_watch_wake(&client.watch);
    run(loop, &client.replies, 101);
    assert(server.calls == 101 && server.most <= 16);

    // With nothing to do it doesn't wake up.
    for (int i = 0; i < 5; ++i) {
        assert(wl_event_loop_dispatch(loop, 5) >= 0);
    }
    int idle = client.dispatches + server.dispatches;
    for (int i = 0; i < 5; ++i) {
        assert(wl_event_loop_dispatch(loop, 10) >= 0);
    }
    assert(client.dispatches + server.dispatches == idle);

    // A call nobody answers ends by itself, with nothing left to read.
    assert(sd_bus_add_filter(server.bus, NULL, swallowed, &server) >= 0);
    ping(&client, "Silence", 30000);
    vela_bus_watch_wake(&client.watch);
    run(loop, &client.timeouts, 1);

    // Stopped, nothing runs, waking does nothing and stopping again neither.
    vela_bus_watch_stop(&server.watch);
    vela_bus_watch_wake(&server.watch);
    vela_bus_watch_stop(&server.watch);
    int stopped = server.dispatches;
    ping(&client, "Ping", 0);
    vela_bus_watch_wake(&client.watch);
    for (int i = 0; i < 5; ++i) {
        assert(wl_event_loop_dispatch(loop, 5) >= 0);
    }
    assert(server.dispatches == stopped);

    // The other side goes away: the dispatch hears of it.
    server.bus = sd_bus_close_unref(server.bus);
    for (int i = 0; i < 200 && !client.closed; ++i) {
        assert(wl_event_loop_dispatch(loop, 5) >= 0);
    }
    assert(client.closed);
    client.bus = sd_bus_close_unref(client.bus);
    wl_event_loop_destroy(loop);
    return 0;
}
