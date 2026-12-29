// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the production output source without a GPU. Observe emitted damage
// and scheduled output frames, including two asynchronous consumers finishing
// at different times and a final change with no later desktop activity.
#undef NDEBUG
#include "../src/scene/output_capture.c"

static int scheduled;
static struct wlr_ext_image_copy_capture_frame_v1 *expected_copy;

void wlr_output_update_needs_frame(struct wlr_output *output)
{
    ++scheduled;
}

// Leave completion to the test so it can interleave damage with frame destruction.
void vela_capture_copy_frame(struct wlr_ext_image_capture_source_v1 *source,
    struct wlr_ext_image_copy_capture_frame_v1 *frame, struct wlr_buffer *buffer, struct vela_renderer *renderer,
    struct wl_event_loop *loop, enum wl_output_transform transform, const struct timespec *when)
{
    assert(frame == expected_copy);
    assert(wl_signal_get(&frame->events.destroy, output_capture_frame_destroy));
    expected_copy = NULL;
}

// Sanitizers may retain the source vtables. Never enter the real renderer.
struct wlr_renderer *vela_renderer_wlr(struct vela_renderer *renderer) { abort(); }

struct observer {
    struct wl_listener frame;
    struct vela_region damage;
    int frames;
};

static void observe_frame(struct wl_listener *listener, void *data)
{
    struct observer *observer = wl_container_of(listener, observer, frame);
    struct vela_output_capture_source_frame_event *event = data;
    ++observer->frames;
    assert(vela_region_from_wlr(&observer->damage, event->base.damage));
}

static void commit(struct vela_output_capture_source *source, int x, int y, int width, int height)
{
    struct wlr_buffer buffer = { .width = 128, .height = 96 };
    struct wlr_output_state state = { .committed = WLR_OUTPUT_STATE_BUFFER | WLR_OUTPUT_STATE_DAMAGE,
        .buffer = &buffer };
    struct vela_region delta;
    vela_region_init_rect(&delta, x, y, width, height);
    struct vela_wlr_damage damage;
    assert(vela_wlr_damage_init(&damage, &delta, buffer.width, buffer.height));
    state.damage = damage.region;
    struct wlr_output_event_commit event = { .state = &state };
    source_handle_output_commit(&source->output_commit, &event);
    vela_wlr_damage_finish(&damage);
    vela_region_fini(&delta);
}

static void begin_frame(struct vela_output_capture_source *source, struct wlr_ext_image_copy_capture_frame_v1 *frame)
{
    struct vela_output_capture_source_frame_event event = { 0 };
    wl_signal_init(&frame->events.destroy);
    expected_copy = frame;
    output_source_copy_frame(&source->base, frame, &event.base);
    assert(!expected_copy);
}

static void terminate_frame(struct wlr_ext_image_copy_capture_frame_v1 *frame)
{
    wl_signal_emit_mutable(&frame->events.destroy, frame);
    assert(wl_list_empty(&frame->events.destroy.listener_list));
}

int main(void)
{
    struct wlr_output output = { 0 };
    struct vela_server server = { 0 };
    struct vela_output_capture_source source = { .output = &output, .server = &server };
    struct wlr_ext_image_copy_capture_frame_v1 first = { 0 }, second = { 0 };
    struct observer observer = { .frame.notify = observe_frame };
    wl_signal_init(&source.base.events.frame);
    wl_signal_add(&source.base.events.frame, &observer.frame);
    vela_region_init(&source.damage);
    vela_region_init(&observer.damage);

    // An idle persistent session does not wake presentation. A new session's
    // initial full damage can still request its first buffer.
    output_source_request_frame(&source.base, false);
    assert(scheduled == 0);
    output_source_request_frame(&source.base, true);
    assert(scheduled == 1);
    commit(&source, 2, 3, 4, 5);
    assert(observer.frames == 1);
    struct vela_region expected;
    vela_region_init_rect(&expected, 2, 3, 4, 5);
    assert(vela_region_equal(&observer.damage, &expected));

    // These changes must not reach wlroots' session damage before both old
    // ready() callbacks have cleared that session damage.
    begin_frame(&source, &first);
    begin_frame(&source, &second);
    assert(source.pending == 2);
    commit(&source, 10, 11, 12, 13);
    commit(&source, 20, 21, 22, 23);
    assert(observer.frames == 1);
    output_source_request_frame(&source.base, false);
    assert(scheduled == 1);
    terminate_frame(&first);
    assert(source.pending == 1 && scheduled == 1);
    terminate_frame(&second);
    assert(source.pending == 0 && scheduled == 2);
    // The next output image need not itself have new scene damage: the last
    // change already happened while the old capture was in flight.
    commit(&source, 0, 0, 0, 0);
    vela_region_clear(&expected);
    vela_region_union_rect(&expected, &expected, 10, 11, 12, 13);
    vela_region_union_rect(&expected, &expected, 20, 21, 22, 23);
    assert(observer.frames == 2 && vela_region_equal(&observer.damage, &expected));
    assert(!vela_region_not_empty(&source.damage));
    output_source_request_frame(&source.base, false);
    assert(scheduled == 2);

    // If no client has requested the next frame yet, keep the final damage
    // until it does, without generating a gratuitous output commit.
    begin_frame(&source, &first);
    commit(&source, 1, 2, 3, 4);
    terminate_frame(&first);
    assert(scheduled == 2 && observer.frames == 2);
    output_source_request_frame(&source.base, false);
    assert(scheduled == 3);
    commit(&source, 0, 0, 0, 0);
    vela_region_clear(&expected);
    vela_region_union_rect(&expected, &expected, 1, 2, 3, 4);
    assert(observer.frames == 3 && vela_region_equal(&observer.damage, &expected));

    begin_frame(&source, &first);
    source.frame_requested = source.finishing = true;
    terminate_frame(&first);
    assert(source.pending == 0 && scheduled == 3);
    wl_list_remove(&observer.frame.link);
    vela_region_fini(&expected);
    vela_region_fini(&observer.damage);
    vela_region_fini(&source.damage);
    return 0;
}
