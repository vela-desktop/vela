// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The damage fallback of the frame path (docs/memory-allocation-policy.md,
// "Design for (4)") on the CPU: the real, private functions of frame.c,
// with real allocation failures in both Vela and the wlroots damage ring.
// The test build of the region module keeps one rectangle inline, so two
// disjoint rectangles suffice to exercise its growth path.
// Function sections let the linker discard the rendering paths. Not built
// with ASan, whose allocator this malloc would replace.

#include "../src/scene/frame.c"

#include "region_wlr.h"
#include "undervalgrind.h"

#include <errno.h>
#include <stdio.h>

extern void *__libc_malloc(size_t size);
extern void *__libc_calloc(size_t count, size_t size);
extern void *__libc_realloc(void *pointer, size_t size);

static bool failing;

void *malloc(size_t size)
{
    if (failing) {
        errno = ENOMEM;
        return NULL;
    }
    return __libc_malloc(size);
}

void *calloc(size_t count, size_t size)
{
    if (failing) {
        errno = ENOMEM;
        return NULL;
    }
    return __libc_calloc(count, size);
}

void *realloc(void *pointer, size_t size)
{
    if (failing) {
        errno = ENOMEM;
        return NULL;
    }
    return __libc_realloc(pointer, size);
}

static unsigned scheduled;

void vela_output_schedule_frame(struct vela_output *output)
{
    (void)output;
    ++scheduled;
}

bool vela_texture_is_opaque(struct wlr_texture *texture)
{
    (void)texture;
    return true;
}

// CTest builds with NDEBUG in RelWithDebInfo, so assert() would skip checks.
#define CHECK(expr) do { \
    if (!(expr)) { \
        fprintf(stderr, "FAILED: %s (%s:%d)\n", #expr, __FILE__, __LINE__); \
        exit(EXIT_FAILURE); \
    } \
} while (0)

// Force a broken native region without incrementing the frame failure counter.
static void make_broken(struct vela_region *region)
{
    vela_region_init_rect(region, 0, 0, 10, 10);
    failing = true;
    bool ok = vela_region_union_rect(region, region, 50, 50, 10, 10);
    failing = false;
    CHECK(!ok);
    CHECK(!vela_region_selfcheck(region));
}

static bool is_rect(const struct vela_region *region, int x, int y, int width, int height)
{
    int count = 0;
    const struct vela_rect *boxes = vela_region_rectangles(region, &count);
    return count == 1 && boxes[0].x1 == x && boxes[0].y1 == y && boxes[0].x2 == x + width
        && boxes[0].y2 == y + height;
}

static void break_ring(struct wlr_damage_ring *ring)
{
    vela_wlr_region_clear(&ring->current);
    wlr_damage_ring_add_box(ring, &(struct wlr_box) { 0, 0, 10, 10 });
    failing = true;
    wlr_damage_ring_add_box(ring, &(struct wlr_box) { 50, 50, 10, 10 });
    failing = false;
    CHECK(!vela_wlr_region_valid(&ring->current));
    struct vela_region imported = { 0 };
    CHECK(!vela_region_from_wlr(&imported, &ring->current));
    CHECK(vela_region_broken(&imported));
    vela_region_fini(&imported);
}

static void test_damage_copies(void)
{
    // Two rectangles need an allocation in wlroots. Seventeen also need
    // temporary storage in the adapter before it hands anything to wlroots.
    const int counts[] = { 2, 17 };
    for (size_t sample = 0; sample < sizeof(counts) / sizeof(counts[0]); ++sample) {
        int count = counts[sample];
        struct vela_region src = { 0 }, dst = { 0 };
        for (int i = 0; i < count; ++i) {
            CHECK(vela_region_union_rect(&src, &src, i * 10, 0, 5, 5));
        }
        CHECK(vela_region_n_rects(&src) == count);
        struct vela_wlr_damage damage;
        CHECK(vela_wlr_damage_init(&damage, &src, 640, 480));

        struct wlr_output_state state;
        wlr_output_state_init(&state);
        failing = true;
        vela_wlr_set_damage(&state, &damage, 640, 480);
        failing = false;
        CHECK(state.committed & WLR_OUTPUT_STATE_DAMAGE);
        CHECK(vela_region_from_wlr(&dst, &state.damage));
        CHECK(is_rect(&dst, 0, 0, 640, 480));
        wlr_output_state_finish(&state);
        vela_region_clear(&dst);

        failing = true;
        bool copied = vela_region_copy(&dst, &src);
        failing = false;
        CHECK(!copied && vela_region_broken(&dst));
        vela_region_clear(&dst);

        failing = true;
        bool imported = vela_region_from_wlr(&dst, &damage.region);
        failing = false;
        CHECK(!imported && vela_region_broken(&dst));
        vela_region_clear(&dst);
        CHECK(vela_region_from_wlr(&dst, &damage.region));
        CHECK(vela_region_equal(&src, &dst));
        vela_wlr_damage_finish(&damage);
        vela_region_fini(&dst);

        // Even while memory is exhausted, a failed export must still give
        // the backend one whole-buffer rectangle and report the failure.
        vela_region_init(&dst);
        failing = true;
        bool exported = vela_wlr_damage_init(&damage, &src, 640, 480);
        imported = vela_region_from_wlr(&dst, &damage.region);
        failing = false;
        CHECK(!exported && imported && is_rect(&dst, 0, 0, 640, 480));
        vela_wlr_damage_finish(&damage);
        vela_region_fini(&dst);
        vela_region_fini(&src);
    }
}

static void add_element(struct vela_elements *list, int x, int y, int width, int height)
{
    struct vela_element *e = push_element(list);
    e->box = (struct wlr_box) { x, y, width, height };
    e->color = (struct wlr_render_color) { 0.2f, 0.3f, 0.4f, 1.0f };
    e->opacity = 1.0f;
}

static struct wlr_output output = { .name = "TEST-1" };

static void frame_init(struct vela_output_frame *frame)
{
    memset(frame, 0, sizeof(*frame));
    frame->output = &output;
    wlr_damage_ring_init(&frame->ring);
    vela_region_init(&frame->scene_damage);
    frame->region_failures_seen = vela_region_failures;
}

static void frame_finish(struct vela_output_frame *frame)
{
    wlr_damage_ring_finish(&frame->ring);
    vela_region_fini(&frame->scene_damage);
}

// Compare culling with the original region subtraction. Translucent probes
// all see the same opaque mask, including holes and one-pixel slivers.
static void test_visible_area(void)
{
    const struct wlr_box probes[] = {
        { -1, -1, 3, 3 },
        { 0, 0, 1, 1 },
        { -2, 0, 2, 3 },
        { 2, -1, 1, 1 },
        { INT_MIN, INT_MIN, INT_MAX, INT_MAX },
        { -2, -1, INT_MAX, INT_MAX },
        { INT_MAX - 3, INT_MAX - 2, 8, 8 },
        { INT_MAX, 0, 1, 1 },
    };
    struct vela_elements list = { 0 };
    for (size_t i = 0; i < sizeof(probes) / sizeof(probes[0]); ++i) {
        const struct wlr_box *b = &probes[i];
        add_element(&list, b->x, b->y, b->width, b->height);
        list.items[i].opacity = 0.5f;
    }
    const int count = list.count;
    for (int mask = 0; mask < (1 << 10); ++mask) {
        list.count = count;
        for (int bit = 0; bit < 9; ++bit) {
            if (mask & (1 << bit)) add_element(&list, bit % 3 - 1, bit / 3 - 1, 1, 1);
        }
        // Repeat each 3x3 mask with a large intersection and a clipped one.
        if (mask & (1 << 9)) {
            add_element(&list, INT_MIN, INT_MIN, 100000, 100000);
            add_element(&list, INT_MAX - 2, INT_MAX - 1, 8, 8);
        }
        unsigned long before = vela_region_failures;
        cull_occluded(&list);
        CHECK(vela_region_failures == before);

        struct vela_region covered = { 0 };
        for (int i = count; i < list.count; ++i) {
            const struct wlr_box *b = &list.items[i].box;
            CHECK(vela_region_union_rect(&covered, &covered, b->x, b->y, (unsigned)b->width, (unsigned)b->height));
        }
        for (int i = 0; i < count; ++i) {
            const struct wlr_box *b = &probes[i];
            struct vela_region visible;
            vela_region_init_rect(&visible, b->x, b->y, (unsigned)b->width, (unsigned)b->height);
            CHECK(vela_region_subtract(&visible, &visible, &covered));
            int n;
            const struct vela_rect *rects = vela_region_rectangles(&visible, &n);
            int64_t area = 0;
            for (int j = 0; j < n; ++j) {
                area += (int64_t)(rects[j].x2 - rects[j].x1) * (rects[j].y2 - rects[j].y1);
            }
            CHECK(list.items[i].visible == vela_region_not_empty(&visible));
            CHECK(list.items[i].visible_area == area);
            vela_region_fini(&visible);
        }
        vela_region_fini(&covered);
    }
    free(list.items);
}

static void test_rounded_bounds(void)
{
    const struct vela_element e = { .shape_rect = { -4, 1, 8, 6 }, .shape_radius = 1.5f };
    // The shadow must stay visible just outside the window and in all
    // four corner squares. Test the first pixel on both sides of each edge.
    for (int y = 0; y <= 7; ++y) {
        for (int x = -5; x <= 4; ++x) {
            bool inside = x >= -4 && x < 4 && y >= 1 && y < 7;
            bool corner = (x < -2 || x >= 2) && (y < 3 || y >= 5);
            struct vela_rect pixel = { x, y, x + 1, y + 1 };
            CHECK(inside_cross(&pixel, &e.shape_rect, 2) == (inside && !corner));
        }
    }

    // A strip ending at the corner needs no temporary storage. Moving
    // one pixel into the corner must still remove the overlapping part.
    struct vela_region region;
    vela_region_init_rect(&region, -4, 3, 8, 2);
    unsigned long before = vela_region_failures;
    failing = true;
    subtract_corners(&e, &region);
    failing = false;
    CHECK(vela_region_failures == before && is_rect(&region, -4, 3, 8, 2));
    vela_region_fini(&region);
    vela_region_init_rect(&region, -4, 2, 8, 2);
    subtract_corners(&e, &region);
    CHECK(vela_region_n_rects(&region) == 2);
    CHECK(visible_pixels(&(struct wlr_box) { -4, 2, 8, 2 }, &region) == 4);
    vela_region_fini(&region);
}

// Occlusion culling drops what opaque elements cover; when its regions
// fail it must keep everything instead.
static void test_culling(void)
{
    // A hole would split a temporary visible region into four rectangles.
    // Measuring it must still work when all allocations fail.
    struct vela_region covered;
    vela_region_init_rect(&covered, 1, 1, 1, 1);
    unsigned long failures = vela_region_failures;
    failing = true;
    int64_t area = visible_pixels(&(struct wlr_box) { 0, 0, 3, 3 }, &covered);
    failing = false;
    CHECK(area == 8 && vela_region_failures == failures);
    const struct wlr_box clipped = { INT_MAX - 3, INT_MAX - 2, 8, 8 };
    CHECK(visible_pixels(&clipped, &covered) == 6);
    vela_region_fini(&covered);

    // A broken mask keeps the full logical area, even at a saturated edge.
    make_broken(&covered);
    CHECK(visible_pixels(&clipped, &covered) == 64);
    CHECK(vela_region_failures == failures + 1);
    vela_region_fini(&covered);

    for (int fail = 0; fail < 2; ++fail) {
        struct vela_elements list = { 0 };
        add_element(&list, 60, 10, 10, 10); // below the right one: covered
        add_element(&list, 50, 0, 50, 100);
        add_element(&list, 0, 0, 30, 30); // top: with the right one, two rectangles
        unsigned long before = vela_region_failures;
        failing = fail;
        cull_occluded(&list);
        failing = false;
        CHECK(list.items[2].visible && list.items[1].visible);
        if (fail) {
            CHECK(vela_region_failures > before);
            CHECK(list.items[0].visible); // kept: drawing too much is correct
            CHECK(list.items[0].visible_area == 100);
        } else {
            CHECK(vela_region_failures == before);
            CHECK(!list.items[0].visible); // culled
        }
        free(list.items);
    }
}

static void test_before_drawing(void)
{
    const struct wlr_box whole = { 0, 0, 640, 480 };
    struct vela_output_frame frame;

    // Nothing failed: the damage is left as it is, and no frame is added.
    frame_init(&frame);
    CHECK(vela_region_union_rect(&frame.scene_damage, &frame.scene_damage, 5, 5, 10, 10));
    unsigned before = scheduled;
    CHECK(check_damage_before_drawing(&frame, &whole) == vela_region_failures);
    CHECK(!frame.damage_unknown && is_rect(&frame.scene_damage, 5, 5, 10, 10));
    CHECK(scheduled == before);
    frame_finish(&frame);

    // A failure since the last frame, even one that broke no region of ours.
    // It may have hit the elements just built (a blur region): one more frame
    // builds them again, and only one.
    frame_init(&frame);
    CHECK(!vela_region_ok(0));
    before = scheduled;
    unsigned long checked = check_damage_before_drawing(&frame, &whole);
    CHECK(frame.damage_unknown && is_rect(&frame.scene_damage, 0, 0, 640, 480));
    CHECK(scheduled == before + 1);
    check_damage_after_drawing(&frame, checked); // drawn whole
    check_damage_before_drawing(&frame, &whole);
    CHECK(scheduled == before + 1);
    frame_finish(&frame);

    // Broken scene damage, even if a caller missed the failed operation.
    frame_init(&frame);
    vela_region_fini(&frame.scene_damage);
    make_broken(&frame.scene_damage);
    check_damage_before_drawing(&frame, &whole);
    CHECK(frame.damage_unknown && is_rect(&frame.scene_damage, 0, 0, 640, 480));
    frame_finish(&frame);

    // A broken ring.
    frame_init(&frame);
    break_ring(&frame.ring);
    check_damage_before_drawing(&frame, &whole);
    CHECK(frame.damage_unknown && is_rect(&frame.scene_damage, 0, 0, 640, 480));
    CHECK(vela_wlr_region_valid(&frame.ring.current));
    frame_finish(&frame);

    // The previous frame was not drawn whole.
    frame_init(&frame);
    frame.damage_unknown = true;
    check_damage_before_drawing(&frame, &whole);
    CHECK(is_rect(&frame.scene_damage, 0, 0, 640, 480));
    frame_finish(&frame);
}

static void test_after_ring(void)
{
    struct vela_output_frame frame;
    struct vela_region frame_damage, buffer_damage;

    // Nothing failed.
    frame_init(&frame);
    vela_region_init_rect(&frame_damage, 1, 1, 2, 2);
    vela_region_init_rect(&buffer_damage, 3, 3, 4, 4);
    unsigned long checked = vela_region_failures;
    CHECK(check_damage_after_ring(&frame, checked, &frame_damage, &buffer_damage, 640, 480) == checked);
    CHECK(is_rect(&frame_damage, 1, 1, 2, 2) && is_rect(&buffer_damage, 3, 3, 4, 4));
    vela_region_fini(&frame_damage);
    vela_region_fini(&buffer_damage);
    frame_finish(&frame);

    // A counted failure, either native region broken, or a ring broken
    // inside wlroots where the operation does not report failure.
    for (int which = 0; which < 4; ++which) {
        frame_init(&frame);
        vela_region_init_rect(&frame_damage, 1, 1, 2, 2);
        vela_region_init_rect(&buffer_damage, 3, 3, 4, 4);
        checked = vela_region_failures;
        if (which == 0) {
            CHECK(!vela_region_ok(0));
        } else if (which == 3) {
            break_ring(&frame.ring);
        } else {
            struct vela_region *broken = which == 1 ? &frame_damage : &buffer_damage;
            vela_region_fini(broken);
            make_broken(broken);
        }
        // The changed counter tells the caller to replace both exported
        // clips, even if the ring broke without reporting the failure.
        CHECK(check_damage_after_ring(&frame, checked, &frame_damage, &buffer_damage, 640, 480) != checked);
        CHECK(vela_wlr_region_valid(&frame.ring.current));
        CHECK(is_rect(&frame_damage, 0, 0, 640, 480) && is_rect(&buffer_damage, 0, 0, 640, 480));
        vela_region_fini(&frame_damage);
        vela_region_fini(&buffer_damage);
        frame_finish(&frame);
    }
}

static void test_after_drawing(void)
{
    struct vela_output_frame frame;

    // Drawn whole: safe, nothing more to schedule.
    frame_init(&frame);
    unsigned before = scheduled;
    check_damage_after_drawing(&frame, vela_region_failures);
    CHECK(vela_output_frame_safe(&frame) && scheduled == before);
    frame_finish(&frame);

    // A clip region failed while drawing: not safe, and the redraw is
    // scheduled. The next frame's first check then redraws whole.
    frame_init(&frame);
    unsigned long checked = vela_region_failures;
    CHECK(!vela_region_ok(0));
    check_damage_after_drawing(&frame, checked);
    CHECK(!vela_output_frame_safe(&frame) && scheduled == before + 1);
    CHECK(frame.region_failures_seen == vela_region_failures);
    const struct wlr_box whole = { 0, 0, 640, 480 };
    checked = check_damage_before_drawing(&frame, &whole);
    CHECK(!vela_output_frame_safe(&frame) && is_rect(&frame.scene_damage, 0, 0, 640, 480));
    check_damage_after_drawing(&frame, checked);
    CHECK(vela_output_frame_safe(&frame) && scheduled == before + 1);
    frame_finish(&frame);
}

static void test_mapping(void)
{
    struct vela_element e = {
        .origin_x = 0.25, .origin_y = 0.75, .scale_x = 1.5, .scale_y = 1.5, .box = { 0, 0, 100, 100 }
    };
    struct vela_region src = { 0 }, dst = { 0 };
    CHECK(vela_region_union_rect(&src, &src, 2, 2, 4, 4));
    // Neither end of the second rectangle fits an int after scaling.
    CHECK(vela_region_union_rect(&src, &src, INT_MAX - 100, INT_MAX - 100, 50, 50));
    surface_region_to_pixels(&e, &src, OPAQUE_PIXELS, &dst);
    CHECK(is_rect(&dst, 4, 4, 5, 5));
    surface_region_to_pixels(&e, &src, BLUR_PIXELS, &dst);
    CHECK(is_rect(&dst, 3, 3, 7, 7));
    surface_region_to_pixels(&e, &src, DAMAGED_PIXELS, &dst);
    CHECK(is_rect(&dst, 2, 2, 8, 8));

    // Extreme wp_viewport magnification must not overflow map.pad to a
    // negative int and invert/drop damage bounds.
    struct vela_element huge_mag = {
        .box = { 0, 0, 10000000, 10000000 },
        .src = { 0.0, 0.0, 1.0 / 256.0, 1.0 / 256.0 },
        .scale_x = 1.0,
        .scale_y = 1.0,
        .linear = true,
    };
    vela_region_clear(&src);
    CHECK(vela_region_union_rect(&src, &src, 0, 0, 1, 1));
    surface_region_to_pixels(&huge_mag, &src, DAMAGED_PIXELS, &dst);
    CHECK(is_rect(&dst, 0, 0, 10000000, 10000000));

    // Large, disconnected regions must keep their holes through rotations.
    vela_region_clear(&src);
    for (int i = 0; i < 128; ++i) {
        CHECK(vela_region_union_rect(&src, &src, 1 + 4 * i, 7, 2, 4));
    }
    CHECK(vela_region_copy(&dst, &src));
    transform_region(&dst, WL_OUTPUT_TRANSFORM_90, 512, 16);
    CHECK(vela_region_n_rects(&dst) == 128 && vela_region_selfcheck(&dst));
    transform_region(&dst, WL_OUTPUT_TRANSFORM_270, 16, 512);
    CHECK(vela_region_equal(&src, &dst));

    unsigned long before = vela_region_failures;
    failing = true;
    transform_region(&dst, WL_OUTPUT_TRANSFORM_90, 512, 16);
    failing = false;
    CHECK(vela_region_broken(&dst) && vela_region_failures > before);
    vela_region_fini(&src);
    vela_region_fini(&dst);
}

int main(void)
{
    test_visible_area();
    // Needs no failing allocator (its counters are local), so Memcheck
    // still sees the frame damage handling and the region cleanup.
    test_after_drawing();
    // Valgrind replaces our allocator, preventing the injected failures.
    if (VELA_UNDER_VALGRIND()) {
        puts("Valgrind: damage fallback allocator-failure checks skipped");
        return 77;
    }
    test_mapping();
    test_damage_copies();
    test_rounded_bounds();
    test_culling();
    test_before_drawing();
    test_after_ring();
    puts("damage fallback passed");
    return 0;
}
