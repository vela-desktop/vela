// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#undef NDEBUG
#include "a11y.h"
#include "buffer.h"
#include "command.h"
#include "input.h"
#include "lock.h"
#include "scene/scene.h"
#include "server.h"
#include "workspace.h"

#include <assert.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>
#include <wlr/types/wlr_seat.h>

static unsigned table_reads;
static bool fail_table_open;
static bool tables_in_etc; // as on NixOS, without /usr/share/zoneinfo
static struct sockaddr_un address = { .sun_family = AF_UNIX };

FILE *__real_fopen(const char *path, const char *mode);
FILE *__wrap_fopen(const char *path, const char *mode)
{
    static char primary[] = "# zone fixture\nIT +4154+01229 Europe/Rome\n";
    static char fallback[] = "AU -3352+15113 Australia/Sydney\n";
    const bool usr = strncmp(path, "/usr/share/zoneinfo/", 20) == 0;
    const bool etc = strncmp(path, "/etc/zoneinfo/", 14) == 0;
    if (!usr && !etc) {
        return __real_fopen(path, mode);
    }
    if (etc != tables_in_etc) {
        errno = ENOENT;
        return NULL;
    }
    const char *file = strrchr(path, '/') + 1;
    assert(strcmp(file, "zone1970.tab") == 0 || strcmp(file, "zone.tab") == 0);
    char *table = strcmp(file, "zone1970.tab") == 0 ? primary : fallback;
    ++table_reads;
    if (fail_table_open) {
        errno = EMFILE;
        return NULL;
    }
    return fmemopen(table, strlen(table), "r");
}

// Make a modest pipeline fill the real socket regardless of host defaults.
int __real_accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags);
int __wrap_accept4(int fd, struct sockaddr *addr, socklen_t *len, int flags)
{
    int client = __real_accept4(fd, addr, len, flags);
    if (client >= 0) {
        int size = 4096;
        assert(setsockopt(client, SOL_SOCKET, SO_SNDBUF, &size, sizeof(size)) == 0);
    }
    return client;
}

static int connect_client(struct wl_event_loop *loop)
{
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    assert(fd >= 0 && connect(fd, (struct sockaddr *)&address, sizeof(address)) == 0);
    assert(wl_event_loop_dispatch(loop, 0) == 0);
    return fd;
}

static void request(int fd, const void *bytes, size_t length)
{
    assert(send(fd, bytes, length, MSG_NOSIGNAL) == (ssize_t)length);
}

// Read until the server closes its half of the socket. Keep dispatching
// while it waits for room to send a partial line or accepts another batch.
static void receive(struct wl_event_loop *loop, int fd, struct vela_buffer *reply)
{
    assert(shutdown(fd, SHUT_WR) == 0);
    for (;;) {
        assert(wl_event_loop_dispatch(loop, 0) == 0);
        char chunk[1024];
        ssize_t n = recv(fd, chunk, sizeof(chunk) - 1, MSG_DONTWAIT);
        if (!n) {
            break;
        }
        if (n < 0) {
            assert(errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR);
            continue;
        }
        chunk[n] = '\0';
        vela_buffer_append(reply, chunk);
    }
    close(fd);
}

static void pipelined_replies(struct vela_server *server)
{
    char state[512];
    assert(vela_a11y_json(server->a11y, state, sizeof(state)));
    assert(strstr(state, "\"sunrise\":") && strstr(state, "\"sunset\":"));
    unsigned before = table_reads;
    struct vela_buffer expected = { 0 }, replies = { 0 }, commands = { 0 };
    // Start with a single reply larger than SO_SNDBUF to force a short
    // write within a line as well as EAGAIN between pipelined questions.
    char name[201];
    memset(name, 'w', sizeof(name) - 1);
    name[sizeof(name) - 1] = '\0';
    struct vela_workspace desktops[96];
    for (size_t i = 0; i < sizeof(desktops) / sizeof(desktops[0]); ++i) {
        desktops[i] = (struct vela_workspace) { .name = name, .id = i + 1 };
    }
    struct vela_workspaces ws = { .desktops = desktops, .count = 96 };
    server->workspaces = &ws;
    vela_buffer_append(&commands, "workspaces\n");
    vela_workspaces_json(server, &expected);
    vela_buffer_append(&expected, "\n");
    for (int i = 0; i < 192; ++i) {
        vela_buffer_append(&commands, "accessibility\ncaffeine status\n");
        vela_buffer_appendf(&expected, "%s\noff\n", state);
    }
    int slow = connect_client(server->loop);
    request(slow, commands.data, commands.length);
    assert(wl_event_loop_dispatch(server->loop, 0) == 0);

    // The first client is stalled. A second one still gets complete lines,
    // even when the beginning of the next command came in a previous read.
    int fast = connect_client(server->loop);
    const char first[] = "watch capture\nignored\0caffeine on\ncaff";
    request(fast, first, sizeof(first) - 1);
    assert(wl_event_loop_dispatch(server->loop, 0) == 0);
    const char rest[] = "eine status\n";
    request(fast, rest, sizeof(rest) - 1);
    receive(server->loop, fast, &replies);
    assert(strcmp(replies.data, "{\"clients\":[]}\noff\n") == 0);
    vela_buffer_finish(&replies);

    receive(server->loop, slow, &replies);
    assert(strcmp(replies.data, expected.data) == 0);
    assert(table_reads == before);
    vela_buffer_finish(&replies);
    vela_buffer_finish(&expected);
    vela_buffer_finish(&commands);
    server->workspaces = NULL;
}

static void check_workspaces(struct vela_server *server, const char *commands, const char *expected)
{
    int fd = connect_client(server->loop);
    request(fd, commands, strlen(commands));
    request(fd, "workspaces\n", strlen("workspaces\n"));
    struct vela_buffer reply = { 0 };
    receive(server->loop, fd, &reply);
    assert(strstr(reply.data, expected));
    vela_buffer_finish(&reply);
}

static void workspace_identity(struct vela_server *server)
{
    server->workspaces = vela_workspaces_create(server);
    server->workspaces->unreadable = true; // Keep fixture changes in memory.
    check_workspaces(server, "workspace new\nworkspace new\n", "\"ids\":[1,2,3]");
    check_workspaces(
        server, "workspace rename 1 Work\n", "\"names\":[\"Desktop 1\",\"Work\",\"Desktop 3\"],\"ids\":[1,2,3]");
    check_workspaces(server, "workspace move 1 0\n",
        "\"current\":1,\"names\":[\"Work\",\"Desktop 2\",\"Desktop 3\"],\"ids\":[2,1,3]");
    check_workspaces(server, "workspace move 0 2\n",
        "\"current\":0,\"names\":[\"Desktop 1\",\"Desktop 2\",\"Work\"],\"ids\":[1,3,2]");
    check_workspaces(server, "workspace close 1\nworkspace new\n", "\"ids\":[1,2,4]");
    server->workspaces->current = 2; // The fixture has no switcher. Close inactive desktops here.
    // A, B and C have the same title. A menu captured B (2) before A
    // closed. Its actions can still rename or move B without touching C.
    check_workspaces(server,
        "workspace rename 0 Same\nworkspace rename 1 Same\nworkspace rename 2 Same\n"
        "workspace close 0\nworkspace rename @2 Selected\n",
        "\"names\":[\"Selected\",\"Same\"],\"ids\":[2,4]");
    check_workspaces(server, "workspace move @2 right\nworkspace move @2 right\n", "\"ids\":[4,2]");
    check_workspaces(server, "workspace move @2 left\nworkspace move @2 left\n", "\"ids\":[2,4]");
    check_workspaces(server,
        "workspace close @2\nworkspace new\nworkspace rename @2 Gone\n"
        "workspace close @2\nworkspace move @2 left\n",
        "\"names\":[\"Same\",\"Desktop 2\"],\"ids\":[4,5]");
    vela_workspaces_destroy(server->workspaces);
    server->workspaces = NULL;
}

static void check_caffeine(struct vela_server *server, const char *line, bool ok, bool active)
{
    int fd = connect_client(server->loop);
    request(fd, line, strlen(line));
    struct vela_buffer reply = { 0 };
    receive(server->loop, fd, &reply);
    assert(strstr(reply.data, ok ? "\"ok\":true" : "\"ok\":false"));
    assert(strstr(reply.data, active ? "\"caffeine\":true" : "\"caffeine\":false"));
    vela_buffer_finish(&reply);
}

static void caffeine_expiry(struct vela_server *server)
{
    check_caffeine(server, "caffeine-set on\n", true, true);
    assert(vela_lock_caffeine_remaining_s(server->lock) == -1);
    check_caffeine(server, "caffeine-set on 1441\n", false, true);
    check_caffeine(server, "caffeine-set on nan\n", false, true);
    check_caffeine(server, "caffeine-set toggle\n", true, false);
    check_caffeine(server, "caffeine-set on 0.001\n", true, true);
    while (server->lock->caffeine) {
        assert(wl_event_loop_dispatch(server->loop, -1) == 0);
    }
    assert(vela_lock_caffeine_remaining_s(server->lock) == 0);
}

static void refresh_on_timer(struct vela_server *server)
{
    assert(wl_event_source_timer_update(server->a11y->timer, 1) == 0);
    assert(wl_event_loop_dispatch(server->loop, -1) == 0);
}

static void timezone_changes(struct vela_server *server)
{
    struct vela_a11y *a11y = server->a11y;
    unsigned before = table_reads;
    refresh_on_timer(server);
    assert(table_reads == before);
    assert(setenv("TZ", ":Australia/Sydney", 1) == 0);
    refresh_on_timer(server);
    assert(a11y->has_coordinates && a11y->latitude < 0 && a11y->longitude > 150);
    assert(table_reads == before + 2);

    assert(setenv("TZ", "Etc/UTC", 1) == 0);
    refresh_on_timer(server);
    assert(!a11y->has_coordinates && table_reads == before + 4);
    char state[512];
    assert(vela_a11y_json(a11y, state, sizeof(state)) && !strstr(state, "\"sunrise\""));
    refresh_on_timer(server);
    assert(table_reads == before + 4); // missing coordinates are cached too
    vela_a11y_load(a11y);
    assert(table_reads == before + 6); // config reload retries the tables

    assert(setenv("TZ", "Europe/Rome", 1) == 0);
    fail_table_open = true;
    refresh_on_timer(server);
    assert(!a11y->has_coordinates && table_reads == before + 8);
    fail_table_open = false;
    refresh_on_timer(server);
    assert(a11y->has_coordinates && table_reads == before + 9);

    tables_in_etc = true;
    assert(setenv("TZ", "Australia/Sydney", 1) == 0);
    refresh_on_timer(server);
    assert(a11y->has_coordinates && a11y->latitude < 0 && table_reads == before + 11);
    tables_in_etc = false;
}

int main(void)
{
    // Keep the socket path short even when CTest runs in a deeply nested build directory.
    char directory[] = "/proc/self/cwd/vela-command-test-XXXXXX";
    assert(mkdtemp(directory));
    assert(setenv("XDG_RUNTIME_DIR", directory, 1) == 0);
    assert(setenv("XDG_CONFIG_HOME", directory, 1) == 0);
    assert(setenv("TZ", "Europe/Rome", 1) == 0);
    unsetenv("VELA_TEST_COMMANDS");
    unsetenv("VELA_SCREEN_OFF");

    struct vela_input input = { 0 };
    wl_list_init(&input.pointers);
    struct vela_server server = { .display = wl_display_create(), .input = &input, .socket_name = "test" };
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.seat = wlr_seat_create(server.display, "test");
    assert(server.seat);
    wl_list_init(&server.outputs);
    wl_list_init(&server.views);
    server.scene = vela_scene_create();
    server.layers.lock = vela_tree_create(server.scene->root);
    server.lock = vela_lock_create(&server);
    server.a11y = vela_a11y_create(&server);
    vela_a11y_load(server.a11y);
    assert(server.a11y->has_coordinates && table_reads == 1);
    vela_commands_listen(&server);
    snprintf(address.sun_path, sizeof(address.sun_path), "%s/vela-test.sock", directory);
    pipelined_replies(&server);
    workspace_identity(&server);
    timezone_changes(&server);
    caffeine_expiry(&server);

    vela_commands_stop(&server);
    assert(access(address.sun_path, F_OK) < 0 && errno == ENOENT);
    vela_a11y_destroy(server.a11y);
    vela_lock_destroy(server.lock);
    vela_node_destroy(&server.layers.lock->node);
    vela_scene_destroy(server.scene);
    wl_display_destroy(server.display);
    assert(rmdir(directory) == 0);
    return 0;
}
