// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Differential test against an independent bitmap. Painting a pixel twice
// is a failure even if the resulting set would be correct: clips also apply
// to translucent draws.
#undef NDEBUG
#include <assert.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>

#include "region.h"

enum { SIDE = 24, ORIGIN = -12 };

struct grid {
    bool covered[SIDE][SIDE];
};

static uint32_t seed = 0x7d91ca43u;

static int pick(int n)
{
    seed = seed * 1664525u + 1013904223u;
    return (int)((seed >> 8) % (unsigned)n);
}

static struct vela_rect random_box(void)
{
    int x = pick(SIDE), y = pick(SIDE);
    return (
        struct vela_rect) { x + ORIGIN, y + ORIGIN, x + ORIGIN + 1 + pick(SIDE - x), y + ORIGIN + 1 + pick(SIDE - y) };
}

static void paint(struct grid *g, const struct vela_rect *box, bool disjoint)
{
    assert(box->x1 >= ORIGIN && box->y1 >= ORIGIN && box->x2 <= ORIGIN + SIDE && box->y2 <= ORIGIN + SIDE);
    for (int y = box->y1; y < box->y2; ++y) {
        for (int x = box->x1; x < box->x2; ++x) {
            bool *pixel = &g->covered[y - ORIGIN][x - ORIGIN];
            assert(!disjoint || !*pixel);
            *pixel = true;
        }
    }
}

static void check(const struct vela_region *region, const struct grid *expected)
{
    assert(vela_region_selfcheck(region));
    struct grid actual = { 0 };
    int count;
    const struct vela_rect *rects = vela_region_rectangles(region, &count);
    assert(count == vela_region_n_rects(region));
    assert((count > 0) == vela_region_not_empty(region));
    for (int i = 0; i < count; ++i) paint(&actual, &rects[i], true);
    for (int y = 0; y < SIDE; ++y) {
        for (int x = 0; x < SIDE; ++x) assert(actual.covered[y][x] == expected->covered[y][x]);
    }
}

static void generate(struct vela_region *r, struct grid *g)
{
    int n = pick(15);
    for (int i = 0; i < n; ++i) {
        struct vela_rect b = random_box();
        paint(g, &b, false);
        assert(vela_region_union_rect(r, r, b.x1, b.y1, (unsigned)(b.x2 - b.x1), (unsigned)(b.y2 - b.y1)));
    }
    check(r, g);
}

static void compare_operation(const struct vela_region *a, const struct vela_region *b, const struct grid *expected,
    bool (*op)(struct vela_region *, const struct vela_region *, const struct vela_region *))
{
    struct vela_region out = { 0 }, alias = { 0 };
    assert(op(&out, a, b));
    check(&out, expected);
    assert(vela_region_copy(&alias, a));
    assert(op(&alias, &alias, b));
    assert(vela_region_equal(&out, &alias));
    assert(vela_region_copy(&alias, b));
    assert(op(&alias, a, &alias));
    assert(vela_region_equal(&out, &alias));
    vela_region_fini(&alias);
    vela_region_fini(&out);
}

static void randomized(void)
{
    for (int i = 0; i < 4000; ++i) {
        struct vela_region a = { 0 }, b = { 0 };
        struct grid left = { 0 }, right = { 0 };
        generate(&a, &left);
        generate(&b, &right);
        struct vela_rect box = random_box();
        struct grid joined, overlap, difference, clipped;
        bool inside = false, outside = false;
        for (int y = 0; y < SIDE; ++y) {
            for (int x = 0; x < SIDE; ++x) {
                bool l = left.covered[y][x], r = right.covered[y][x];
                joined.covered[y][x] = l || r;
                overlap.covered[y][x] = l && r;
                difference.covered[y][x] = l && !r;
                bool in_box =
                    x + ORIGIN >= box.x1 && x + ORIGIN < box.x2 && y + ORIGIN >= box.y1 && y + ORIGIN < box.y2;
                clipped.covered[y][x] = l && in_box;
                if (in_box) {
                    inside |= l;
                    outside |= !l;
                }
            }
        }
        compare_operation(&a, &b, &joined, vela_region_union);
        compare_operation(&a, &b, &overlap, vela_region_intersect);
        compare_operation(&a, &b, &difference, vela_region_subtract);
        enum vela_region_overlap expected = !inside ? VELA_REGION_OUT : outside ? VELA_REGION_PART : VELA_REGION_IN;
        assert(vela_region_contains_rectangle(&a, &box) == expected);
        assert(vela_region_intersect_rect(
            &a, &a, box.x1, box.y1, (unsigned)(box.x2 - box.x1), (unsigned)(box.y2 - box.y1)));
        check(&a, &clipped);
        assert(vela_region_subtract(&b, &b, &b));
        assert(!vela_region_not_empty(&b));
        vela_region_fini(&a);
        vela_region_fini(&b);
    }
}

static void import_and_failure(void)
{
    struct vela_region region = { 0 }, copy = { 0 };
    struct vela_rect *rects = vela_region_set_size(&region, 64);
    assert(rects);
    for (int i = 0; i < 64; ++i) rects[i] = (struct vela_rect) { 2 * i, -3, 2 * i + 1, 4 };
    vela_region_update_extents(&region);
    assert(vela_region_selfcheck(&region));
    assert(vela_region_extents(&region)->x2 == 127);
    assert(vela_region_copy(&copy, &region));
    assert(vela_region_equal(&copy, &region));
    rects[1].x1 = 1; // adjacent intervals should already have been merged
    assert(!vela_region_selfcheck(&region));
    assert(vela_region_selfcheck(&copy));
    assert(!vela_region_set_size(&region, -1));
    assert(vela_region_broken(&region) && !vela_region_not_empty(&region));
    assert(!vela_region_union_rect(&region, &region, 0, 0, 1, 1));
    assert(vela_region_broken(&region));
    assert(!vela_region_selfcheck(&region));
    assert(!vela_region_copy(&region, &copy));
    assert(!vela_region_union(&copy, &copy, &region));
    assert(vela_region_broken(&copy));
    vela_region_clear(&region);
    assert(vela_region_selfcheck(&region));
    assert(vela_region_union_rect(&region, &region, 0, 0, 1, 1));
    vela_region_fini(&copy);
    vela_region_fini(&region);
}

static void add_and_check(struct vela_region *r, struct grid *g, struct vela_rect b)
{
    paint(g, &b, false);
    assert(vela_region_union_rect(r, r, b.x1, b.y1, (unsigned)(b.x2 - b.x1), (unsigned)(b.y2 - b.y1)));
    check(r, g);
}

static void ordered_damage(void)
{
    struct vela_region r = { 0 };
    struct grid g = { 0 };
    // Cross the inline capacity. Each completed row must merge with the
    // preceding one, including when a touching span completes the row.
    for (int y = -12; y < 0; y += 2) {
        for (int x = -12; x < 12; x += 2) {
            add_and_check(&r, &g, (struct vela_rect) { x, y, x + 1, y + 2 });
        }
        assert(vela_region_n_rects(&r) == 12);
    }
    // Repeated damage in an earlier span changes nothing. A gap in the
    // same bounds must still be filled.
    add_and_check(&r, &g, (struct vela_rect) { -8, -9, -7, -1 });
    add_and_check(&r, &g, (struct vela_rect) { -7, -9, -6, -1 });
    // A matching suffix is not a matching band. Leave a vertical gap and
    // then add two identical, adjacent rows with a split final span.
    add_and_check(&r, &g, (struct vela_rect) { 10, 0, 11, 1 });
    add_and_check(&r, &g, (struct vela_rect) { 10, 2, 11, 3 });
    add_and_check(&r, &g, (struct vela_rect) { -5, 3, 0, 6 });
    add_and_check(&r, &g, (struct vela_rect) { 2, 3, 9, 6 });
    add_and_check(&r, &g, (struct vela_rect) { -5, 6, 0, 9 });
    add_and_check(&r, &g, (struct vela_rect) { 2, 6, 4, 9 });
    add_and_check(&r, &g, (struct vela_rect) { 4, 6, 9, 9 });
    vela_region_fini(&r);
}

static void edges(void)
{
    struct vela_region r;
    vela_region_init_rect(&r, INT32_MIN, INT32_MIN, UINT32_MAX, UINT32_MAX);
    struct vela_rect all = { INT32_MIN, INT32_MIN, INT32_MAX, INT32_MAX };
    assert(vela_region_contains_rectangle(&r, &all) == VELA_REGION_IN);
    assert(vela_region_intersect_rect(&r, &r, INT32_MAX - 2, INT32_MAX - 1, 10, 10));
    assert(vela_region_extents(&r)->x2 == INT32_MAX && vela_region_extents(&r)->y2 == INT32_MAX);
    assert(vela_region_union_rect(&r, &r, INT32_MIN, INT32_MIN, 3, 4));
    assert(vela_region_contains_rectangle(&r, &all) == VELA_REGION_PART);
    assert(vela_region_selfcheck(&r));
    assert(vela_region_intersect_rect(&r, &r, 1, 1, 0, 3));
    assert(!vela_region_not_empty(&r));
    assert(vela_region_union_rect(&r, &r, 0, 0, 3, 3));
    assert(vela_region_union_rect(&r, &r, 0, 3, 3, 3));
    assert(vela_region_union_rect(&r, &r, 3, 0, 3, 6));
    assert(vela_region_n_rects(&r) == 1);
    assert(vela_region_extents(&r)->x2 == 6 && vela_region_extents(&r)->y2 == 6);
    vela_region_fini(&r);
}

int main(void)
{
    edges();
    import_and_failure();
    ordered_damage();
    randomized();
    puts("Region operations passed");
    return 0;
}
