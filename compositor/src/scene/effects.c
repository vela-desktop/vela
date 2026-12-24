// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "scene/effects.h"

#include "alloc/alloc.h"
#include "listen.h"
#include "region_wlr.h"
#include "scene/scene.h"

#include <stdlib.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/util/addon.h>

#include "ext-background-effect-v1-protocol.h"

struct blur_state {
    struct vela_region region;
    bool dirty;
};

// A surface's effect: pending region (from the client), cached states while
// commits are held (scene/ready.c), and current one, synchronized via
// wlr_surface_synced. Lives as long as the client's resource; if the surface
// dies first, it stays inert.
struct effect {
    struct wl_resource *resource;
    struct wlr_surface *surface; // NULL once the surface is gone
    struct vela_scene *scene;
    struct blur_state pending;
    struct blur_state current;
    uint64_t serial;
    struct wlr_surface_synced synced;
    struct wlr_addon addon;
};

static void blur_state_init(void *state)
{
    struct blur_state *s = state;
    vela_region_init(&s->region);
    s->dirty = false;
}

static void blur_state_finish(void *state)
{
    struct blur_state *s = state;
    vela_region_fini(&s->region);
}

static void blur_state_move(void *dst_ptr, void *src_ptr)
{
    struct blur_state *dst = dst_ptr;
    struct blur_state *src = src_ptr;
    if (!src->dirty) {
        return;
    }
    struct vela_region old = dst->region;
    dst->region = src->region;
    src->region = old;
    vela_region_clear(&src->region);
    dst->dirty = true;
    src->dirty = false;
}

static void blur_state_commit(struct wlr_surface_synced *synced)
{
    struct effect *effect = wl_container_of(synced, effect, synced);
    if (effect->current.dirty) {
        effect->current.dirty = false;
        ++effect->serial;
        vela_scene_changed(effect->scene);
    }
}

static const struct wlr_surface_synced_impl blur_synced_impl = {
    .state_size = sizeof(struct blur_state),
    .init_state = blur_state_init,
    .finish_state = blur_state_finish,
    .move_state = blur_state_move,
    .commit = blur_state_commit,
};

static void detach_surface(struct effect *effect)
{
    if (!effect->surface) {
        return;
    }
    wlr_surface_synced_finish(&effect->synced);
    wlr_addon_finish(&effect->addon);
    effect->surface = NULL;
}

// The surface goes away: the object stays, inert.
static void handle_surface_gone(struct wlr_addon *addon)
{
    struct effect *effect = wl_container_of(addon, effect, addon);
    detach_surface(effect);
}

static const struct wlr_addon_interface effect_addon = {
    .name = "vela-background-effect",
    .destroy = handle_surface_gone,
};

static void handle_destroy(struct wl_client *client, struct wl_resource *resource)
{
    wl_resource_destroy(resource);
}

static void handle_set_blur_region(struct wl_client *client, struct wl_resource *resource, struct wl_resource *region)
{
    struct effect *effect = wl_resource_get_user_data(resource);
    if (!effect->surface) {
        wl_resource_post_error(resource, EXT_BACKGROUND_EFFECT_SURFACE_V1_ERROR_SURFACE_DESTROYED,
            "the surface is gone");
        return;
    }
    if (region) {
        if (!vela_region_from_wlr(&effect->pending.region, wlr_region_from_resource(region))) {
            effect->pending.dirty = false;
            wl_resource_post_no_memory(resource);
            return;
        }
    } else {
        vela_region_clear(&effect->pending.region);
    }
    effect->pending.dirty = true;
}

static const struct ext_background_effect_surface_v1_interface surface_impl = {
    .destroy = handle_destroy,
    .set_blur_region = handle_set_blur_region,
};

static void handle_resource_destroy(struct wl_resource *resource)
{
    struct effect *effect = wl_resource_get_user_data(resource);
    bool shown = effect->surface && vela_region_not_empty(&effect->current.region);
    struct vela_scene *scene = effect->scene;
    detach_surface(effect);
    free(effect);
    if (shown) {
        vela_scene_changed(scene);
    }
}

static void handle_get_effect(struct wl_client *client, struct wl_resource *manager, uint32_t id,
    struct wl_resource *surface_resource)
{
    struct wlr_surface *surface = wlr_surface_from_resource(surface_resource);
    if (wlr_addon_find(&surface->addons, NULL, &effect_addon)) {
        wl_resource_post_error(manager, EXT_BACKGROUND_EFFECT_MANAGER_V1_ERROR_BACKGROUND_EFFECT_EXISTS,
            "the surface already has an effect");
        return;
    }
    struct wl_resource *resource = VELA_MUST(wl_resource_create(client, &ext_background_effect_surface_v1_interface,
        wl_resource_get_version(manager), id));
    struct effect *effect = VELA_NEW(struct effect);
    effect->resource = resource;
    effect->surface = surface;
    effect->scene = wl_resource_get_user_data(manager);
    if (!wlr_surface_synced_init(&effect->synced, surface, &blur_synced_impl, &effect->pending, &effect->current)) {
        free(effect);
        wl_resource_destroy(resource);
        wl_client_post_no_memory(client);
        return;
    }
    wlr_addon_init(&effect->addon, &surface->addons, NULL, &effect_addon);
    wl_resource_set_implementation(resource, &surface_impl, effect, handle_resource_destroy);
}

static void handle_manager_destroy(struct wl_client *client, struct wl_resource *resource)
{
    wl_resource_destroy(resource);
}

static const struct ext_background_effect_manager_v1_interface manager_impl = {
    .destroy = handle_manager_destroy,
    .get_background_effect = handle_get_effect,
};

static void bind_manager(struct wl_client *client, void *data, uint32_t version, uint32_t id)
{
    struct wl_resource *resource = VELA_MUST(wl_resource_create(client, &ext_background_effect_manager_v1_interface,
        (int)version, id));
    wl_resource_set_implementation(resource, &manager_impl, data, NULL);
    ext_background_effect_manager_v1_send_capabilities(resource, EXT_BACKGROUND_EFFECT_MANAGER_V1_CAPABILITY_BLUR);
}

void vela_background_effects_init(struct wl_display *display, struct vela_scene *scene)
{
    VELA_MUST(wl_global_create(display, &ext_background_effect_manager_v1_interface, 1, scene, bind_manager));
}

const struct vela_region *vela_blur_region(struct wlr_surface *surface)
{
    struct wlr_addon *addon = wlr_addon_find(&surface->addons, NULL, &effect_addon);
    if (!addon) {
        return NULL;
    }
    struct effect *effect = wl_container_of(addon, effect, addon);
    return vela_region_not_empty(&effect->current.region) ? &effect->current.region : NULL;
}

uint64_t vela_blur_serial(struct wlr_surface *surface)
{
    struct wlr_addon *addon = wlr_addon_find(&surface->addons, NULL, &effect_addon);
    if (!addon) {
        return 0;
    }
    struct effect *effect = wl_container_of(addon, effect, addon);
    return effect->serial;
}
