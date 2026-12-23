// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#ifndef VELA_REGION_WLR_H
#define VELA_REGION_WLR_H

// wlroots 0.20 exchanges regions in Pixman's ABI. Keep borrowed data on
// that side of the boundary. All imports and exports make owned copies.
#include "region.h"
#include <pixman.h>

struct wlr_buffer;
struct wlr_damage_ring;
struct wlr_output_state;
struct wlr_surface;

bool vela_region_from_wlr(struct vela_region *dst, const pixman_region32_t *src);
bool vela_wlr_region_valid(const pixman_region32_t *region);
bool vela_wlr_region_not_empty(const pixman_region32_t *region);
void vela_wlr_region_clear(pixman_region32_t *region);
bool vela_region_surface_damage(struct vela_region *dst, struct wlr_surface *surface);
bool vela_region_rotate_buffer(struct vela_region *dst, struct wlr_damage_ring *ring, struct wlr_buffer *buffer);

// For one call into wlroots, including synchronous capture events. NULL
// damage or failed conversion yields a full rectangle without allocating.
// Always finish the temporary, including on failure.
struct vela_wlr_damage {
    pixman_region32_t region;
};
bool vela_wlr_damage_init(struct vela_wlr_damage *out, const struct vela_region *damage, int width, int height);
void vela_wlr_set_damage(struct wlr_output_state *state, const struct vela_wlr_damage *damage, int width, int height);
void vela_wlr_damage_finish(struct vela_wlr_damage *damage);

#endif
