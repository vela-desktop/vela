// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_REGION_H
#define VELA_REGION_H

#include <stdbool.h>
#include <stdint.h>

// Half-open rectangles, in horizontal bands. Within a band the rectangles
// have the same y limits, sorted by x with gaps. Adjacent bands with the
// same x intervals are coalesced. No pixel may be drawn twice.
struct vela_rect {
    int32_t x1, y1, x2, y2;
};

// Keep the same saturated endpoints for area queries and stored regions.
static inline struct vela_rect vela_rect_from_size(int x, int y, unsigned width, unsigned height)
{
    int64_t right = (int64_t)x + width;
    int64_t bottom = (int64_t)y + height;
    return (struct vela_rect) { x, y, right > INT32_MAX ? INT32_MAX : (int32_t)right,
        bottom > INT32_MAX ? INT32_MAX : (int32_t)bottom };
}

static inline bool vela_rect_overlaps(const struct vela_rect *a, const struct vela_rect *b)
{
    return a->x1 < b->x2 && a->y1 < b->y2 && a->x2 > b->x1 && a->y2 > b->y1;
}

enum vela_region_overlap { VELA_REGION_OUT, VELA_REGION_IN, VELA_REGION_PART };

// Zero-initialization gives an empty region. A region owns its storage:
// use copy for an independent region and fini before dropping it. No field
// points into the struct itself, so embedding arrays may be relocated.
struct vela_region {
    struct vela_rect bounds;
    struct vela_rect *heap;
    int count, capacity;
    struct vela_rect local[8];
};

// Failure leaves a broken destination until clear or fini. Queries see no
// rectangles, but operations involving it fail so callers can redraw fully.
static inline bool vela_region_broken(const struct vela_region *region)
{
    return region->count < 0;
}

static inline bool vela_region_not_empty(const struct vela_region *region)
{
    return region->count > 0;
}

static inline int vela_region_n_rects(const struct vela_region *region)
{
    return region->count > 0 ? region->count : 0;
}

static inline const struct vela_rect *vela_region_rectangles(const struct vela_region *region, int *count)
{
    if (count) *count = vela_region_n_rects(region);
    return region->heap ? region->heap : region->local;
}

static inline const struct vela_rect *vela_region_extents(const struct vela_region *region)
{
    return &region->bounds;
}

static inline void vela_region_clear(struct vela_region *region)
{
    region->count = 0;
    region->bounds = (struct vela_rect) { 0 };
}

static inline void vela_region_init(struct vela_region *region)
{
    region->heap = 0;
    region->capacity = 0;
    vela_region_clear(region);
}

void vela_region_init_rect(struct vela_region *region, int x, int y, unsigned width, unsigned height);
void vela_region_fini(struct vela_region *region);

// Import already canonical bands. Fill every returned slot, then call
// update_extents before querying or combining the region. NULL on failure.
struct vela_rect *vela_region_set_size(struct vela_region *region, int count);
void vela_region_update_extents(struct vela_region *region);

// The destination may be either input.
bool vela_region_copy(struct vela_region *dst, const struct vela_region *src);
bool vela_region_union(struct vela_region *dst, const struct vela_region *a, const struct vela_region *b);
bool vela_region_intersect(struct vela_region *dst, const struct vela_region *a, const struct vela_region *b);
bool vela_region_subtract(struct vela_region *dst, const struct vela_region *a, const struct vela_region *b);
bool vela_region_union_rect(
    struct vela_region *dst, const struct vela_region *src, int x, int y, unsigned width, unsigned height);
bool vela_region_intersect_rect(
    struct vela_region *dst, const struct vela_region *src, int x, int y, unsigned width, unsigned height);

enum vela_region_overlap vela_region_contains_rectangle(const struct vela_region *region, const struct vela_rect *rect);
bool vela_region_equal(const struct vela_region *a, const struct vela_region *b);
bool vela_region_selfcheck(const struct vela_region *region);

#endif
