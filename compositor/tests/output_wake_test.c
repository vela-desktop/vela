// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Real idle reset, mode selection and Wayland timers. Simulate backend
// failures with two headless outputs. No GPU or login session.
#undef NDEBUG
#include "lock.h"
#include "output.h"
#include "render/render.h"
#include "scene/frame.h"
#include "server.h"
#include "util.h"

#include <assert.h>
#include <errno.h>
#include <unistd.h>
#include <wlr/backend/headless.h>
#include <wlr/render/swapchain.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>

static struct vela_output outputs[2];
static int attempts[2], delay;
static struct wl_event_source *idle_timer;
static int idle_delay;
static bool refuse, refuse_blank, lose_device, fail_timer;
static int configurations, acquisitions;
static int64_t now = VELA_NS_PER_SEC;

int64_t __wrap_vela_now_ns(void)
{
    return now;
}

int __real_wl_event_source_timer_update(struct wl_event_source *source, int ms);
int __wrap_wl_event_source_timer_update(struct wl_event_source *source, int ms)
{
    if (source == idle_timer) {
        idle_delay = ms;
        return __real_wl_event_source_timer_update(source, ms);
    }
    delay = ms;
    if (ms && fail_timer) {
        errno = ENOMEM;
        return -1;
    }
    return __real_wl_event_source_timer_update(source, ms ? 1 : 0);
}

void __wrap_vela_server_animate(struct vela_server *server, int64_t present_ns)
{
    (void)server;
    (void)present_ns;
}

bool __wrap_wlr_output_configure_primary_swapchain(
    struct wlr_output *wlr, const struct wlr_output_state *state, struct wlr_swapchain **swapchain)
{
    (void)state;
    assert(wlr == outputs[1].wlr && swapchain == &wlr->swapchain);
    return ++configurations > 1;
}

struct wlr_buffer *__wrap_wlr_swapchain_acquire(struct wlr_swapchain *swapchain)
{
    (void)swapchain;
    ++acquisitions;
    return NULL;
}

bool __wrap_wlr_output_commit_state(struct wlr_output *wlr, const struct wlr_output_state *state)
{
    assert(state->committed & WLR_OUTPUT_STATE_ENABLED);
    if (!state->enabled && refuse_blank) return false;
    if (state->enabled) {
        const int i = wlr == outputs[0].wlr ? 0 : 1;
        ++attempts[i];
        if (lose_device) {
            outputs[i].server->vulkan->loss.lost = true;
            return false;
        }
        if (i == 1 && refuse) return false;
    }
    wlr->enabled = state->enabled;
    ++wlr->commit_seq;
    return true;
}

static void tick(struct vela_server *server)
{
    delay = 0;
    usleep(3000);
    assert(wl_event_loop_dispatch(server->loop, 0) == 0);
}

static int unexpected_idle(void *data)
{
    (void)data;
    assert(false);
    return 0;
}

static void check_modeset_retries(struct vela_server *server)
{
    struct vela_lock *lock = server->lock;
    struct vela_output *second = &outputs[1];
    refuse = true;
    vela_lock_note_activity(lock);
    assert(attempts[0] == 1 && attempts[1] == 1 && lock->screens_off && delay == 100);
    for (int i = 0; i < 12; ++i) vela_lock_note_activity(lock);
    assert(attempts[0] == 1 && attempts[1] == 1 && delay == 100);
    // Unplug AC during recovery. The battery deadline starts at the last
    // input, even while one output is still waiting for its modeset.
    now += 50 * VELA_NS_PER_MS;
    vela_lock_screen_timeout(lock, 300000, false);
    refuse = false;
    tick(server);
    assert(attempts[0] == 1 && attempts[1] == 2 && second->powered && !lock->screens_off);
    assert(idle_delay == 299950);
    vela_lock_screen_timeout(lock, 0, false);
    assert(!idle_delay);

    // With no locker, retry without waiting for another input event.
    server->locked = false;
    vela_output_set_powered(second, false);
    refuse = true;
    attempts[1] = 0;
    vela_lock_note_activity(lock);
    for (int i = 0; i < 5; ++i) {
        assert(attempts[1] == i + 1 && delay == (100 << i));
        tick(server);
    }
    assert(attempts[1] == 6 && !delay && lock->screens_off);
    vela_lock_note_activity(lock);
    assert(attempts[1] == 6);
    now += 2 * VELA_NS_PER_SEC;
    vela_lock_note_activity(lock);
    assert(attempts[1] == 7 && delay == 100);

    // A new blank cancels even a wake of a monitor that is still dark.
    vela_output_set_powered(second, false);
    tick(server);
    assert(attempts[1] == 7 && !second->powered);
    fail_timer = true;
    vela_lock_note_activity(lock);
    assert(attempts[1] == 8);
    fail_timer = refuse = false;
    now += 2 * VELA_NS_PER_SEC;
    vela_lock_note_activity(lock);
    assert(attempts[1] == 9 && second->powered && !lock->screens_off);
}

static void check_vt_deadline(struct vela_server *server)
{
    struct vela_lock *lock = server->lock;
    struct vela_output *second = &outputs[1];
    attempts[1] = 0;
    // On VT return the protected commit fails while the other display
    // is off. A policy change still applies to the recovering output.
    vela_output_set_powered(&outputs[0], false);
    second->drm_connector = true;
    server->locked = true;
    vela_lock_screen_timeout(lock, 0, true);
    vela_output_reactivate_locked(second);
    assert(!second->powered && lock->screens_off);
    assert(configurations == 1 && !attempts[1] && delay == 100);
    now += 80 * VELA_NS_PER_MS;
    vela_lock_screen_timeout(lock, 60000, false);
    assert(idle_delay == 59920);
    server->locked = false;
    tick(server);
    assert(second->powered && lock->screens_off && idle_delay == 59920);
    vela_lock_screen_timeout(lock, 0, false);
    vela_lock_note_activity(lock);
    assert(attempts[1] == 1 && second->powered && !lock->screens_off);
}

static void check_first_scene(struct vela_server *server)
{
    struct vela_lock *lock = server->lock;
    struct vela_output *second = &outputs[1];
    attempts[1] = 0;
    second->drm_connector = true;
    // The protected DPMS path must never commit a raw buffer on failure.
    // Unlock while the retry is pending. Recheck the lock at dispatch.
    vela_output_set_powered(second, false);
    configurations = 0;
    server->locked = true;
    vela_lock_note_activity(lock);
    assert(configurations == 1 && !attempts[1] && delay == 100);
    server->locked = false;
    second->commit_retries = 5; // a previous cycle exhausted its budget
    second->drawing = false;
    configurations = 0;
    tick(server);
    assert(attempts[1] == 1 && second->powered && !lock->screens_off);

    // A modeset can succeed but the first scene buffer can be unavailable.
    // The compositor alone schedules this frame and its delayed retries.
    assert(configurations == 1 && acquisitions == 0 && delay == 100);
    for (int i = 0; i < 5; ++i) {
        assert(delay == (100 << i));
        vela_lock_note_activity(lock);
        assert(configurations == i + 1);
        tick(server);
    }
    assert(configurations == 6 && acquisitions == 5 && !delay);
    assert(second->wake_failures == 6);
    // After the last attempt only a new input past the cooldown can
    // restart the series. Never repeat the already successful modeset.
    now += 1599 * VELA_NS_PER_MS;
    vela_lock_note_activity(lock);
    tick(server);
    assert(configurations == 6 && !delay);
    now += VELA_NS_PER_MS;
    fail_timer = true;
    vela_lock_note_activity(lock);
    wl_event_loop_dispatch_idle(server->loop);
    assert(configurations == 7 && acquisitions == 6 && delay == 100 && attempts[1] == 1);
    fail_timer = false;
    tick(server);
    assert(configurations == 7 && !delay);
    now += 1600 * VELA_NS_PER_MS;
    vela_lock_note_activity(lock);
    wl_event_loop_dispatch_idle(server->loop);
    assert(configurations == 8 && delay == 100 && attempts[1] == 1);
    // Damage can trigger more draws before the timer fires. None should
    // move the deadline, use another attempt or omit a failed acquisition.
    delay = 0;
    for (int i = 0; i < 4; ++i) {
        vela_output_schedule_frame(second);
        wl_event_loop_dispatch_idle(server->loop);
    }
    assert(!delay && configurations == 12 && second->wake_failures == 12);
    // A refused blank leaves the display on and still awaiting a scene.
    refuse_blank = true;
    vela_output_set_powered(second, false);
    refuse_blank = false;
    tick(server);
    assert(second->powered && configurations == 13 && delay == 200);
    vela_output_set_powered(second, false);
    tick(server);
    assert(configurations == 13 && !delay && !second->wake_failures);
    second->drawing = true;
    second->drm_connector = false;
}

int main(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_server server = { .display = wl_display_create(), .locked = true, .vulkan = &vk };
    assert(server.display);
    server.loop = wl_display_get_event_loop(server.display);
    server.backend = wlr_headless_backend_create(server.loop);
    server.output_layout = wlr_output_layout_create(server.display);
    assert(server.backend && server.output_layout && wlr_backend_start(server.backend));
    wl_list_init(&server.outputs);
    wl_list_init(&server.views);
    wl_list_init(&server.layer_surfaces);
    struct vela_lock lock = { .server = &server,
        .screens_off = true,
        .idle_timer = wl_event_loop_add_timer(server.loop, unexpected_idle, NULL) };
    assert(lock.idle_timer);
    idle_timer = lock.idle_timer;
    server.lock = &lock;
    struct vela_renderer renderer = { .vk = &vk };
    wl_list_init(&renderer.uploads);
    server.scene = vela_scene_create();
    for (int i = 0; i < 2; ++i) {
        struct vela_output *out = &outputs[i];
        out->server = &server;
        out->wlr = wlr_headless_add_output(server.backend, 1920, 1080);
        assert(out->wlr && wlr_output_layout_add(server.output_layout, out->wlr, i * 1920, 0));
        out->wlr->enabled = false;
        out->drawing = true; // do not schedule unrelated frame callbacks
        out->latch_fd = out->vblank_fd = -1;
        vela_frame_clock_init(&out->clock);
        out->frame = vela_output_frame_create(server.scene, &renderer, out->wlr, out);
        wl_list_insert(server.outputs.prev, &out->link);
    }

    check_modeset_retries(&server);
    check_vt_deadline(&server);
    check_first_scene(&server);

    // A terminal failure on the first output precludes even the first
    // attempt on the other output and must never schedule recovery work.
    server.locked = true;
    for (int i = 0; i < 2; ++i) vela_output_set_powered(&outputs[i], false);
    // A deliberately dark desktop stays asleep on a policy change.
    vela_lock_screen_timeout(&lock, 60000, false);
    assert(!idle_delay);
    attempts[0] = attempts[1] = 0;
    lose_device = true;
    delay = 0;
    vela_lock_note_activity(&lock);
    assert(attempts[0] == 1 && !attempts[1] && !delay && lock.screens_off);
    tick(&server);
    assert(attempts[0] == 1 && !attempts[1]);
    for (int i = 0; i < 2; ++i) {
        if (outputs[i].retry_timer) wl_event_source_remove(outputs[i].retry_timer);
        vela_output_frame_destroy(outputs[i].frame);
    }
    vela_scene_destroy(server.scene);
    wl_event_source_remove(lock.idle_timer);
    wlr_backend_destroy(server.backend);
    wl_display_destroy(server.display);
    return 0;
}
