// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "region.h"

#include "alloc/alloc.h"

#include <limits.h>
#include <stdlib.h>
#include <string.h>

// The allocation-failure tests lower this threshold without changing the ABI.
#ifndef VELA_REGION_INLINE
#define VELA_REGION_INLINE 8
#endif
_Static_assert(
    VELA_REGION_INLINE > 0 && VELA_REGION_INLINE <= sizeof(((struct vela_region *)0)->local) / sizeof(struct vela_rect),
    "inline capacity");

static int32_t lower(int32_t a, int32_t b)
{
    return a < b ? a : b;
}
static int32_t upper(int32_t a, int32_t b)
{
    return a > b ? a : b;
}

static bool valid(const struct vela_rect *r)
{
    return r->x1 < r->x2 && r->y1 < r->y2;
}

static bool overlaps(const struct vela_rect *a, const struct vela_rect *b)
{
    return a->x1 < b->x2 && a->y1 < b->y2 && a->x2 > b->x1 && a->y2 > b->y1;
}

static bool covers(const struct vela_rect *a, const struct vela_rect *b)
{
    return a->x1 <= b->x1 && a->y1 <= b->y1 && a->x2 >= b->x2 && a->y2 >= b->y2;
}

static int32_t endpoint(int32_t start, unsigned length)
{
    int64_t end = (int64_t)start + length;
    return end > INT32_MAX ? INT32_MAX : (int32_t)end;
}

static struct vela_rect *storage(struct vela_region *r)
{
    return r->heap ? r->heap : r->local;
}

static bool single(struct vela_region *r, struct vela_rect box)
{
    r->bounds = box;
    r->count = 1;
    storage(r)[0] = box;
    return true;
}

void vela_region_init_rect(struct vela_region *r, int x, int y, unsigned width, unsigned height)
{
    vela_region_init(r);
    struct vela_rect box = { x, y, endpoint(x, width), endpoint(y, height) };
    if (valid(&box)) single(r, box);
}

void vela_region_fini(struct vela_region *r)
{
    if (r->heap) free(r->heap);
    vela_region_init(r);
}

static bool fail(struct vela_region *r)
{
    vela_region_clear(r);
    r->count = -1;
    return false;
}

static bool reserve(struct vela_region *r, int n)
{
    if (n <= VELA_REGION_INLINE || n <= r->capacity) return true;
    int capacity = r->capacity ? r->capacity : VELA_REGION_INLINE;
    while (capacity < n) capacity = capacity > INT_MAX / 2 ? n : capacity * 2;
    bool was_local = !r->heap;
    struct vela_rect *p = vela_try_realloc(r->heap, (size_t)capacity, sizeof(*p));
    if (!p) return false;
    if (was_local && r->count) memcpy(p, r->local, (size_t)r->count * sizeof(*p));
    r->heap = p;
    r->capacity = capacity;
    return true;
}

struct vela_rect *vela_region_set_size(struct vela_region *r, int count)
{
    if (count < 0 || vela_region_broken(r) || !reserve(r, count)) {
        fail(r);
        return NULL;
    }
    r->count = count;
    return storage(r);
}

static struct vela_rect bounds_of(const struct vela_rect *rects, int n)
{
    if (!n) return (struct vela_rect) { 0 };
    struct vela_rect box = rects[0];
    box.y2 = rects[n - 1].y2;
    for (int i = 1; i < n; ++i) {
        box.x1 = lower(box.x1, rects[i].x1);
        box.x2 = upper(box.x2, rects[i].x2);
    }
    return box;
}

void vela_region_update_extents(struct vela_region *r)
{
    r->bounds = bounds_of(storage(r), vela_region_n_rects(r));
}

bool vela_region_copy(struct vela_region *dst, const struct vela_region *src)
{
    if (vela_region_broken(src) || vela_region_broken(dst)) return fail(dst);
    if (dst == src) return true;
    if (!reserve(dst, src->count)) return fail(dst);
    dst->bounds = src->bounds;
    dst->count = src->count;
    if (src->count) memcpy(storage(dst), vela_region_rectangles(src, NULL), (size_t)src->count * sizeof(*src->local));
    return true;
}

enum operation { JOIN, INTERSECT, SUBTRACT };

// A cursor walks the input bands once, even when the other input cuts
// the current band into several horizontal strips.
struct bands {
    const struct vela_rect *first, *end, *limit;
};

static void next_band(struct bands *b)
{
    b->first = b->end;
    while (b->end != b->limit && b->end->y1 == b->first->y1) ++b->end;
}

static struct bands bands_of(const struct vela_region *r)
{
    const struct vela_rect *p = vela_region_rectangles(r, NULL);
    struct bands b = { p, p, p + r->count };
    next_band(&b);
    return b;
}

static int32_t next_edge(const struct bands *b, int32_t y)
{
    if (b->first == b->limit) return INT32_MAX;
    return b->first->y1 > y ? b->first->y1 : b->first->y2;
}

static bool append(struct vela_region *out, int32_t x1, int32_t x2, int32_t y1, int32_t y2)
{
    if (out->count == INT_MAX || !reserve(out, out->count + 1)) return false;
    storage(out)[out->count++] = (struct vela_rect) { x1, y1, x2, y2 };
    return true;
}

// The inputs are already sorted and disjoint within each band. Merge
// their x intervals at this strip's y limits without sorting or scratch arrays.
static bool emit_strip(struct vela_region *out, enum operation op, const struct bands *left, const struct bands *right,
    int32_t y1, int32_t y2)
{
    const struct vela_rect *a = left->first, *b = right->first;
    if (a != left->end && a->y1 > y1) a = left->end;
    if (b != right->end && b->y1 > y1) b = right->end;
    if (op == JOIN) {
        int start = out->count;
        while (a != left->end || b != right->end) {
            const struct vela_rect *r = b == right->end || (a != left->end && a->x1 <= b->x1) ? a++ : b++;
            if (out->count > start) {
                struct vela_rect *last = &storage(out)[out->count - 1];
                if (r->x1 <= last->x2) {
                    last->x2 = upper(last->x2, r->x2);
                    continue;
                }
            }
            if (!append(out, r->x1, r->x2, y1, y2)) return false;
        }
    } else if (op == INTERSECT) {
        while (a != left->end && b != right->end) {
            int32_t x1 = upper(a->x1, b->x1), x2 = lower(a->x2, b->x2);
            if (x1 < x2 && !append(out, x1, x2, y1, y2)) return false;
            if (a->x2 < b->x2)
                ++a;
            else
                ++b;
        }
    } else {
        for (; a != left->end; ++a) {
            int32_t x = a->x1;
            while (b != right->end && b->x1 < a->x2) {
                if (b->x1 > x && !append(out, x, b->x1, y1, y2)) return false;
                x = upper(x, b->x2);
                if (x >= a->x2) break;
                ++b;
            }
            if (x < a->x2 && !append(out, x, a->x2, y1, y2)) return false;
        }
    }
    return true;
}

static bool same_intervals(const struct vela_rect *a, const struct vela_rect *b, int count)
{
    for (int i = 0; i < count; ++i) {
        if (a[i].x1 != b[i].x1 || a[i].x2 != b[i].x2) return false;
    }
    return true;
}

static bool sweep(struct vela_region *out, enum operation op, const struct vela_region *a, const struct vela_region *b)
{
    struct bands left = bands_of(a), right = bands_of(b);
    int previous = 0;
    int32_t y = lower(a->bounds.y1, b->bounds.y1);
    while (y < INT32_MAX) {
        int32_t end = lower(next_edge(&left, y), next_edge(&right, y));
        int start = out->count;
        if (!emit_strip(out, op, &left, &right, y, end)) return false;
        int n = out->count - start;
        if (n) {
            struct vela_rect *rects = storage(out);
            if (start - previous == n && rects[previous].y2 == y
                && same_intervals(rects + previous, rects + start, n)) {
                for (int i = previous; i < start; ++i) rects[i].y2 = end;
                out->count = start;
            } else {
                previous = start;
            }
        }
        y = end;
        if (left.first != left.limit && left.first->y2 == y) next_band(&left);
        if (right.first != right.limit && right.first->y2 == y) next_band(&right);
        if (left.first == left.limit && right.first == right.limit) break;
    }
    vela_region_update_extents(out);
    return true;
}

static bool combine(
    struct vela_region *dst, const struct vela_region *a, const struct vela_region *b, enum operation op)
{
    if (vela_region_broken(a) || vela_region_broken(b) || vela_region_broken(dst)) return fail(dst);
    if (op == JOIN) {
        if (a == b || !b->count || (a->count == 1 && covers(&a->bounds, &b->bounds))) return vela_region_copy(dst, a);
        if (!a->count || (b->count == 1 && covers(&b->bounds, &a->bounds))) return vela_region_copy(dst, b);
    } else if (!a->count || !b->count || !overlaps(&a->bounds, &b->bounds)) {
        if (op == SUBTRACT) return vela_region_copy(dst, a);
        vela_region_clear(dst);
        return true;
    } else if (op == INTERSECT) {
        if (a == b) return vela_region_copy(dst, a);
        if (a->count == 1 && b->count == 1) {
            return single(dst,
                (struct vela_rect) { upper(a->bounds.x1, b->bounds.x1), upper(a->bounds.y1, b->bounds.y1),
                    lower(a->bounds.x2, b->bounds.x2), lower(a->bounds.y2, b->bounds.y2) });
        }
        if (a->count == 1 && covers(&a->bounds, &b->bounds)) return vela_region_copy(dst, b);
        if (b->count == 1 && covers(&b->bounds, &a->bounds)) return vela_region_copy(dst, a);
    } else if (a == b || (b->count == 1 && covers(&b->bounds, &a->bounds))) {
        vela_region_clear(dst);
        return true;
    }

    // Write directly into a separate destination. With aliased inputs,
    // finish the sweep before replacing either source.
    if (dst != a && dst != b) {
        vela_region_clear(dst);
        return sweep(dst, op, a, b) || fail(dst);
    }
    struct vela_region tmp;
    vela_region_init(&tmp);
    if (!sweep(&tmp, op, a, b)) {
        vela_region_fini(&tmp);
        return fail(dst);
    }
    if (!tmp.heap) return vela_region_copy(dst, &tmp);
    free(dst->heap);
    dst->heap = tmp.heap;
    dst->capacity = tmp.capacity;
    dst->count = tmp.count;
    dst->bounds = tmp.bounds;
    return true;
}

bool vela_region_union(struct vela_region *dst, const struct vela_region *a, const struct vela_region *b)
{
    return combine(dst, a, b, JOIN);
}

bool vela_region_intersect(struct vela_region *dst, const struct vela_region *a, const struct vela_region *b)
{
    return combine(dst, a, b, INTERSECT);
}

bool vela_region_subtract(struct vela_region *dst, const struct vela_region *a, const struct vela_region *b)
{
    return combine(dst, a, b, SUBTRACT);
}

// Adding the rightmost span may complete a copy of the preceding band.
// Find the start by y, so building a long row does not rescan it each time.
static void coalesce_tail(struct vela_region *r)
{
    struct vela_rect *p = storage(r);
    int32_t y = p[r->count - 1].y1;
    if (y == r->bounds.y1) return;
    int start = 1, end = r->count - 1;
    while (start < end) {
        int mid = start + (end - start) / 2;
        if (p[mid].y1 < y)
            start = mid + 1;
        else
            end = mid;
    }
    int n = r->count - start;
    int previous = start - n;
    if (previous < 0 || p[start - 1].y2 != y || p[previous].y1 != p[start - 1].y1
        || (previous > 0 && p[previous - 1].y1 == p[previous].y1) || !same_intervals(p + previous, p + start, n))
        return;
    for (int i = previous; i < start; ++i) p[i].y2 = r->bounds.y2;
    r->count = start;
}

bool vela_region_union_rect(
    struct vela_region *dst, const struct vela_region *src, int x, int y, unsigned width, unsigned height)
{
    if (dst == src) {
        if (vela_region_broken(dst)) return false;
        struct vela_rect box = { x, y, endpoint(x, width), endpoint(y, height) };
        if (!valid(&box)) return true;
        if (!dst->count || covers(&box, &dst->bounds)) return single(dst, box);
        struct vela_rect *last = &storage(dst)[dst->count - 1];
        if (covers(last, &box)) return true;

        // Damage often arrives in raster order. Only the last band changes
        // when starting a new row or adding to the right of its last span.
        bool right = y == last->y1 && box.y2 == last->y2 && x >= last->x1;
        if (right || y >= last->y2) {
            if (right && x <= last->x2) {
                last->x2 = box.x2;
            } else if (!append(dst, x, box.x2, y, box.y2)) {
                return fail(dst);
            }
            dst->bounds.x1 = lower(dst->bounds.x1, x);
            dst->bounds.x2 = upper(dst->bounds.x2, box.x2);
            dst->bounds.y2 = box.y2;
            coalesce_tail(dst);
            return true;
        }
        // A removed element may cover exactly what its replacement damaged.
        if (dst->count > 1 && covers(&dst->bounds, &box) && vela_region_contains_rectangle(dst, &box) == VELA_REGION_IN)
            return true;
    }
    struct vela_region rect;
    vela_region_init_rect(&rect, x, y, width, height);
    return vela_region_union(dst, src, &rect);
}

bool vela_region_intersect_rect(
    struct vela_region *dst, const struct vela_region *src, int x, int y, unsigned width, unsigned height)
{
    struct vela_region rect;
    vela_region_init_rect(&rect, x, y, width, height);
    return vela_region_intersect(dst, src, &rect);
}

enum vela_region_overlap vela_region_contains_rectangle(const struct vela_region *r, const struct vela_rect *box)
{
    if (!r->count || vela_region_broken(r) || !valid(box) || !overlaps(&r->bounds, box)) return VELA_REGION_OUT;
    if (r->count == 1) return covers(&r->bounds, box) ? VELA_REGION_IN : VELA_REGION_PART;
    const struct vela_rect *rects = vela_region_rectangles(r, NULL);
    int32_t y = box->y1;
    for (int i = 0; i < r->count; ++i) {
        const struct vela_rect *p = &rects[i];
        if (p->y1 >= box->y2) break;
        if (!overlaps(p, box)) continue;
        // A band with any uncovered part of the box cannot become full:
        // the next rectangle starts after a horizontal gap.
        if (p->y1 > y || p->x1 > box->x1 || p->x2 < box->x2) return VELA_REGION_PART;
        y = p->y2;
        if (y >= box->y2) return VELA_REGION_IN;
    }
    return y == box->y1 ? VELA_REGION_OUT : VELA_REGION_PART;
}

bool vela_region_equal(const struct vela_region *a, const struct vela_region *b)
{
    if (a->count != b->count || vela_region_broken(a)) return false;
    const struct vela_rect *left = vela_region_rectangles(a, NULL), *right = vela_region_rectangles(b, NULL);
    for (int i = 0; i < a->count; ++i) {
        if (left[i].x1 != right[i].x1 || left[i].x2 != right[i].x2 || left[i].y1 != right[i].y1
            || left[i].y2 != right[i].y2)
            return false;
    }
    return true;
}

bool vela_region_selfcheck(const struct vela_region *r)
{
    int count = r->count;
    if (count < 0 || count > (r->heap ? r->capacity : VELA_REGION_INLINE)) return false;
    const struct vela_rect *rects = vela_region_rectangles(r, NULL);
    int previous = 0;
    for (int i = 0; i < count;) {
        int start = i;
        while (i < count && rects[i].y1 == rects[start].y1) {
            if (!valid(&rects[i]) || rects[i].y2 != rects[start].y2 || (i > start && rects[i].x1 <= rects[i - 1].x2))
                return false;
            ++i;
        }
        if (start > 0
            && (rects[start].y1 < rects[previous].y2
                || (rects[start].y1 == rects[previous].y2 && i - start == start - previous
                    && same_intervals(rects + previous, rects + start, i - start))))
            return false;
        previous = start;
    }
    struct vela_rect b = bounds_of(rects, count);
    return b.x1 == r->bounds.x1 && b.y1 == r->bounds.y1 && b.x2 == r->bounds.x2 && b.y2 == r->bounds.y2;
}
