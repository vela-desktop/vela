// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Two touchpads and one switcher. Exercise the cursor's actual gesture
// signals, including a device disappearing before its end event.

#undef NDEBUG
#include "input.h"
#include "lock.h"
#include "scene/scene.h"
#include "server.h"
#include "switcher.h"
#include "view.h"
#include "workspace.h"

#include <assert.h>
#include <stdlib.h>
#include <wlr/backend/headless.h>
#include <wlr/interfaces/wlr_pointer.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_ext_foreign_toplevel_list_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_xcursor_manager.h>

static void begin(struct wlr_pointer *pad)
{
    struct wlr_pointer_swipe_begin_event event = { .pointer = pad, .fingers = 3 };
    wl_signal_emit_mutable(&pad->events.swipe_begin, &event);
}

static void move(struct wlr_pointer *pad)
{
    struct wlr_pointer_swipe_update_event event = { .pointer = pad, .fingers = 3, .dx = 150 };
    wl_signal_emit_mutable(&pad->events.swipe_update, &event);
}

static void cancel(struct wlr_pointer *pad)
{
    struct wlr_pointer_swipe_end_event event = { .pointer = pad, .cancelled = true };
    wl_signal_emit_mutable(&pad->events.swipe_end, &event);
}

int main(void)
{
    // No backend outputs, user settings or real shell connection.
    assert(setenv("XDG_CONFIG_HOME", "/dev/null", 1) == 0);
    assert(setenv("HOME", "/dev/null", 1) == 0);
    struct vela_server server = { .display = wl_display_create() };
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.backend = wlr_headless_backend_create(server.loop);
    assert(server.backend);
    server.output_layout = wlr_output_layout_create(server.display);
    assert(server.output_layout);
    struct vela_lock lock = { .server = &server };
    server.lock = &lock;
    server.scene = vela_scene_create();
    server.layers.overlay = vela_tree_create(server.scene->root);
    wl_list_init(&server.outputs);
    wl_list_init(&server.views);
    server.switcher = vela_switcher_create();
    struct vela_workspaces desktops = { .count = 1 };
    server.workspaces = &desktops;
    struct wlr_ext_foreign_toplevel_handle_v1 handle = { .identifier = "app" };
    struct vela_view window = { .server = &server, .mapped = true, .ext_handle = &handle };
    wl_list_insert(&server.views, &window.link);
    server.input = vela_input_create(&server);

    static const struct wlr_pointer_impl impl = { .name = "test" };
    struct wlr_pointer a = { 0 }, b = { 0 };
    wlr_pointer_init(&a, &impl, "A");
    wlr_pointer_init(&b, &impl, "B");
    wl_signal_emit_mutable(&server.backend->events.new_input, &a.base);
    wl_signal_emit_mutable(&server.backend->events.new_input, &b.base);
    begin(&a);
    move(&a);
    assert(vela_switcher_active(&server));
    begin(&b);
    move(&b);
    cancel(&b);
    assert(vela_switcher_active(&server));
    assert(server.input->swipe.steps == 1);
    cancel(&a);
    assert(!vela_switcher_active(&server));

    begin(&b);
    move(&b);
    assert(vela_switcher_active(&server));
    wlr_pointer_finish(&b);
    assert(!vela_switcher_active(&server));
    begin(&a);
    move(&a);
    assert(vela_switcher_active(&server));
    vela_input_cancel_swipe(server.input);
    assert(!vela_switcher_active(&server));
    move(&a);
    assert(!vela_switcher_active(&server));
    cancel(&a);

    // Explicit Alt+Tab takes over, so the end of the swipe cannot close it.
    begin(&a);
    move(&a);
    vela_switcher_step(&server, 1);
    cancel(&a);
    assert(vela_switcher_active(&server) && !server.switcher->gesture);
    vela_switcher_finish(&server, false);
    wlr_pointer_finish(&a);

    vela_input_destroy(server.input);
    vela_switcher_destroy(server.switcher);
    wlr_xcursor_manager_destroy(server.cursor_manager);
    wlr_cursor_destroy(server.cursor);
    wlr_output_layout_destroy(server.output_layout);
    wlr_backend_destroy(server.backend);
    vela_node_destroy(&server.layers.overlay->node);
    vela_scene_destroy(server.scene);
    wl_display_destroy(server.display);
    return 0;
}
