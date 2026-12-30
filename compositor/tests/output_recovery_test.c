// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the real hotplug and timer paths with a private Wayland display.
// Simulate failure of every protected modeset in the first dispatch.
#undef NDEBUG
#include "output.h"
#include "output_manager.h"
#include "render/render.h"
#include "server.h"

#include <assert.h>
#include <unistd.h>
#include <wlr/backend/headless.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>

static int attempts;
static bool ready;
static bool lose_device;
static int delay;

// Compress backoff for this fixture while checking every requested delay.
int __real_wl_event_source_timer_update(struct wl_event_source *source, int ms);
int __wrap_wl_event_source_timer_update(struct wl_event_source *source, int ms)
{
    delay = ms;
    return __real_wl_event_source_timer_update(source, ms ? 1 : 0);
}

static void tick(struct vela_server *server)
{
    delay = 0;
    usleep(3000);
    assert(wl_event_loop_dispatch(server->loop, 0) == 0);
}

bool __wrap_vela_output_enable_fallback(struct vela_output *output)
{
    ++attempts;
    if (lose_device) output->server->vulkan->loss.lost = true;
    if (!ready) return false;
    assert(output->server->locked);
    assert(wlr_output_layout_add(output->server->output_layout, output->wlr, 0, 0));
    output->initial_failed = false;
    return true;
}

int main(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_server server = { .display = wl_display_create(), .locked = true, .vulkan = &vk };
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.backend = wlr_headless_backend_create(server.loop);
    server.output_layout = wlr_output_layout_create(server.display);
    assert(server.backend && server.output_layout);
    wl_list_init(&server.outputs);
    wl_list_init(&server.views);
    vela_output_manager_init(&server);
    assert(wlr_backend_start(server.backend));
    struct vela_output panel = { .server = &server,
        .wlr = wlr_headless_add_output(server.backend, 1920, 1080),
        .drm_connector = true,
        .internal_panel = true,
        .initial_failed = true,
        .powered = true };
    assert(panel.wlr);
    panel.wlr->data = &panel;
    wl_list_insert(&server.outputs, &panel.link);
    vela_output_manager_hotplug(&server);
    wl_event_loop_dispatch_idle(server.loop);
    assert(attempts == 1 && delay == 100 && !wlr_output_layout_get(server.output_layout, panel.wlr));
    ready = true;
    tick(&server);
    assert(attempts == 2 && !delay && wlr_output_layout_get(server.output_layout, panel.wlr));

    // A persistent failure has a finite retry budget.
    wlr_output_layout_remove(server.output_layout, panel.wlr);
    panel.initial_failed = true;
    ready = false;
    vela_output_manager_hotplug(&server);
    wl_event_loop_dispatch_idle(server.loop);
    for (int i = 0; i < 5; ++i) {
        assert(attempts == 3 + i && delay == (100 << i));
        tick(&server);
    }
    assert(attempts == 8 && !delay);

    // A terminal failure during the locked modeset must not arm a retry.
    lose_device = true;
    vela_output_manager_hotplug(&server);
    wl_event_loop_dispatch_idle(server.loop);
    assert(attempts == 9 && vk.loss.lost && !delay);
    lose_device = vk.loss.lost = false;

    // A new hotplug batch resets the budget. Unplug the last panel
    // before the next retry and ensure it does not rearm.
    vela_output_manager_hotplug(&server);
    wl_event_loop_dispatch_idle(server.loop);
    assert(attempts == 10 && delay == 100);
    wl_list_remove(&panel.link);
    wlr_output_destroy(panel.wlr);
    vela_output_manager_hotplug(&server);
    wl_event_loop_dispatch_idle(server.loop);
    assert(!delay);
    tick(&server);
    assert(attempts == 10 && !delay);
    vela_output_manager_finish(&server);
    wlr_backend_destroy(server.backend);
    wl_display_destroy(server.display);
    return 0;
}
