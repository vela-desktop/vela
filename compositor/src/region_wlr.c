// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "region_wlr.h"
#include "alloc/alloc.h"

#include <stdlib.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>

bool vela_wlr_region_valid(const pixman_region32_t *region)
{
    // The diagnostic predates const-correct region queries.
    return pixman_region32_selfcheck((pixman_region32_t *)region);
}

bool vela_wlr_region_not_empty(const pixman_region32_t *region)
{
    return pixman_region32_not_empty(region);
}

void vela_wlr_region_clear(pixman_region32_t *region)
{
    pixman_region32_clear(region);
}

bool vela_region_from_wlr(struct vela_region *dst, const pixman_region32_t *src)
{
    if (!vela_wlr_region_valid(src)) {
        vela_region_set_size(dst, -1);
        return false;
    }
    int count;
    const pixman_box32_t *boxes = pixman_region32_rectangles(src, &count);
    struct vela_rect *rects = vela_region_set_size(dst, count);
    if (!rects) {
        return false;
    }
    // Both sides use disjoint horizontal bands. No sorting, merging or
    // type-punning through an unrelated structure is needed.
    for (int i = 0; i < count; ++i) {
        rects[i] = (struct vela_rect) { boxes[i].x1, boxes[i].y1, boxes[i].x2, boxes[i].y2 };
    }
    vela_region_update_extents(dst);
    return true;
}

bool vela_region_surface_damage(struct vela_region *dst, struct wlr_surface *surface)
{
    pixman_region32_t damage;
    pixman_region32_init(&damage);
    wlr_surface_get_effective_damage(surface, &damage);
    bool ok = vela_region_from_wlr(dst, &damage);
    pixman_region32_fini(&damage);
    return ok;
}

bool vela_region_rotate_buffer(struct vela_region *dst, struct wlr_damage_ring *ring, struct wlr_buffer *buffer)
{
    pixman_region32_t damage;
    pixman_region32_init(&damage);
    wlr_damage_ring_rotate_buffer(ring, buffer, &damage);
    bool ok = vela_region_from_wlr(dst, &damage);
    pixman_region32_fini(&damage);
    return ok;
}

static bool export_region(pixman_region32_t *out, const struct vela_region *src)
{
    if (vela_region_broken(src)) {
        return false;
    }
    int count;
    const struct vela_rect *rects = vela_region_rectangles(src, &count);
    if (count == 0) {
        pixman_region32_init(out);
        return true;
    }
    if (count == 1) {
        const struct vela_rect *r = rects;
        pixman_region32_init_rect(out, r->x1, r->y1, (unsigned)r->x2 - r->x1, (unsigned)r->y2 - r->y1);
        return true;
    }
    pixman_box32_t local[16];
    pixman_box32_t *boxes = count <= 16 ? local : vela_try_realloc(NULL, (size_t)count, sizeof(*boxes));
    if (!boxes) {
        return false;
    }
    for (int i = 0; i < count; ++i) {
        boxes[i] = (pixman_box32_t) { rects[i].x1, rects[i].y1, rects[i].x2, rects[i].y2 };
    }
    bool ok = pixman_region32_init_rects(out, boxes, count);
    if (boxes != local) {
        free(boxes);
    }
    if (!ok) {
        pixman_region32_fini(out);
    }
    return ok;
}

bool vela_wlr_damage_init(struct vela_wlr_damage *out, const struct vela_region *damage, int width, int height)
{
    if (damage && export_region(&out->region, damage)) {
        return true;
    }
    pixman_region32_init_rect(&out->region, 0, 0, width > 0 ? (unsigned)width : 0, height > 0 ? (unsigned)height : 0);
    return !damage;
}

void vela_wlr_damage_finish(struct vela_wlr_damage *damage)
{
    pixman_region32_fini(&damage->region);
}

// The setter takes another copy with no return value. If that fails,
// supply full damage to the backend without allocating.
void vela_wlr_set_damage(struct wlr_output_state *state, const struct vela_wlr_damage *damage, int width, int height)
{
    wlr_output_state_set_damage(state, &damage->region);
    if (!vela_wlr_region_valid(&state->damage)) {
        pixman_region32_fini(&state->damage);
        pixman_region32_init_rect(&state->damage, 0, 0, (unsigned)width, (unsigned)height);
    }
}
