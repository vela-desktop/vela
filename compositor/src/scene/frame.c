// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "scene/frame.h"
#include "alloc/alloc.h"
#include "scene/night_light_policy.h"

#include "geometry.h"
#include "listen.h"
#include "output.h"
#include "region_wlr.h"
#include "render/renderer.h"
#include "scene/effects.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "util.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/backend/drm.h>
#include <wlr/backend/headless.h>
#include <wlr/config.h>
#include <wlr/render/color.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/render/swapchain.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_linux_dmabuf_v1.h>
#include <wlr/types/wlr_linux_drm_syncobj_v1.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_presentation_time.h>
#include <wlr/types/wlr_tearing_control_v1.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

#if WLR_HAS_XWAYLAND
#include <wlr/xwayland/xwayland.h>
#endif

// ------------------------------------------------------------- helpers --

// Night light as the monitor's gamma table: each sRGB-encoded value goes back
// to linear light, takes its gain and is encoded again.
static struct wlr_color_transform *night_lut(const float gains[3])
{
    enum { SIZE = 256 };
    uint16_t channels[3][SIZE];
    for (int c = 0; c < 3; ++c) {
        for (int i = 0; i < SIZE; ++i) {
            double x = (double)i / (double)(SIZE - 1);
            double linear = (x <= 0.04045 ? x / 12.92 : pow((x + 0.055) / 1.055, 2.4)) * gains[c];
            double encoded = linear <= 0.0031308 ? linear * 12.92 : 1.055 * pow(linear, 1.0 / 2.4) - 0.055;
            channels[c][i] = (uint16_t)lround(vela_clampd(encoded, 0.0, 1.0) * 65535.0);
        }
    }
    return wlr_color_transform_init_lut_3x1d(SIZE, channels[0], channels[1], channels[2]);
}

static bool same_box(const struct wlr_box *a, const struct wlr_box *b)
{
    return a->x == b->x && a->y == b->y && a->width == b->width && a->height == b->height;
}

static bool same_fbox(const struct wlr_fbox *a, const struct wlr_fbox *b)
{
    return a->x == b->x && a->y == b->y && a->width == b->width && a->height == b->height;
}

static bool same_color(const struct wlr_render_color *a, const struct wlr_render_color *b)
{
    return a->r == b->r && a->g == b->g && a->b == b->b && a->a == b->a;
}

static bool same_blur_look(const struct vela_blur_look *a, const struct vela_blur_look *b)
{
    return a->saturation == b->saturation && a->strength == b->strength && a->tint == b->tint && a->glass == b->glass;
}

static void union_box(struct vela_region *region, const struct wlr_box *box)
{
    vela_region_ok(vela_region_union_rect(region, region, box->x, box->y, (unsigned)(box->width > 0 ? box->width : 0),
        (unsigned)(box->height > 0 ? box->height : 0)));
}

static struct vela_element *push_element(struct vela_elements *list)
{
    list->items = vela_grow(list->items, &list->capacity, list->count + 1, sizeof(*list->items));
    struct vela_element *e = &list->items[list->count++];
    memset(e, 0, sizeof(*e));
    return e;
}

// A logical rectangle in pixels: the edges are rounded, not position and size
// (§3.2), so adjacent rectangles stay adjacent.
static struct wlr_box to_pixels(double x, double y, double width, double height, const struct vela_build_params *p)
{
    struct vela_pixel_box box = vela_edges_to_pixels(x, y, width, height, p->origin_x, p->origin_y, p->scale);
    return (struct wlr_box) { box.x, box.y, box.width, box.height };
}

static bool on_screen(const struct wlr_box *box, const struct vela_build_params *p)
{
    struct wlr_box clipped;
    return box->width > 0 && box->height > 0 && wlr_box_intersection(&clipped, box, &p->bounds);
}

// 1:1 copy (no resampling) when a buffer pixel lands exactly on an output
// pixel (§3.3).
static bool is_one_to_one(const struct wlr_fbox *src, const struct wlr_box *box, enum wl_output_transform transform)
{
    return vela_one_to_one(src->x, src->y, src->width, src->height, box->width, box->height,
        transform & WL_OUTPUT_TRANSFORM_90);
}

// The blur width in output pixels: the radius is in logical units, so the same
// blur at every scale (§8.3). A theme's blur-strength scales it.
static float blur_strength(const struct vela_element *e)
{
    const float strength = vela_clampf((float)(1.25 * e->scale_x), 1.0f, 3.0f);
    return e->acrylic && e->look.strength >= 0.0f ? vela_clampf(strength * e->look.strength, 0.5f, 6.0f) : strength;
}

// Opaque pixels round inward, blur rounds outward, and non-integral
// surface damage also needs the neighbors sampled by the filter.
enum projection { OPAQUE_PIXELS, BLUR_PIXELS, DAMAGED_PIXELS };

struct pixel_map {
    double x, y, scale_x, scale_y, pad;
    struct wlr_box bounds;
    bool outward;
    enum wl_output_transform transform;
};

// A rotation can change the band order and rounding can join neighboring
// rectangles. Merge groups pairwise instead of sweeping all the preceding
// bands again for each rectangle of a fragmented client region.
static bool map_rects(struct vela_region *out, const struct vela_rect *rects, int count, const struct pixel_map *map)
{
    if (count > 8) {
        struct vela_region left = { 0 }, right = { 0 };
        int mid = count / 2;
        bool ok = map_rects(&left, rects, mid, map) && map_rects(&right, rects + mid, count - mid, map)
            && vela_region_union(out, &left, &right);
        vela_region_fini(&left);
        vela_region_fini(&right);
        if (!ok) {
            vela_region_set_size(out, -1);
        }
        return ok;
    }

    double left = map->bounds.x, top = map->bounds.y;
    double right = left + map->bounds.width, bottom = top + map->bounds.height;
    for (int i = 0; i < count; ++i) {
        double x1 = map->x + rects[i].x1 * map->scale_x;
        double y1 = map->y + rects[i].y1 * map->scale_y;
        double x2 = map->x + rects[i].x2 * map->scale_x;
        double y2 = map->y + rects[i].y2 * map->scale_y;
        // A scaled INT32_MAX from a client need not fit in an int.
        x1 = fmax(left, map->outward ? floor(x1) - map->pad : ceil(x1));
        y1 = fmax(top, map->outward ? floor(y1) - map->pad : ceil(y1));
        x2 = fmin(right, map->outward ? ceil(x2) + map->pad : floor(x2));
        y2 = fmin(bottom, map->outward ? ceil(y2) + map->pad : floor(y2));
        if (x2 <= x1 || y2 <= y1) {
            continue;
        }
        struct wlr_box box = { (int)x1, (int)y1, (int)(x2 - x1), (int)(y2 - y1) };
        if (map->transform != WL_OUTPUT_TRANSFORM_NORMAL) {
            wlr_box_transform(&box, &box, map->transform, map->bounds.width, map->bounds.height);
        }
        if (!vela_region_union_rect(out, out, box.x, box.y, (unsigned)box.width, (unsigned)box.height)) {
            return false;
        }
    }
    return true;
}

static void surface_region_to_pixels(
    const struct vela_element *e, const struct vela_region *region, enum projection mode, struct vela_region *out)
{
    struct pixel_map map = { .x = e->origin_x,
        .y = e->origin_y,
        .scale_x = e->scale_x,
        .scale_y = e->scale_y,
        .bounds = e->box,
        .outward = mode != OPAQUE_PIXELS };
    if (mode == DAMAGED_PIXELS) {
        map.x = floor(e->origin_x);
        map.y = floor(e->origin_y);
        bool exact = map.x == e->origin_x && map.y == e->origin_y && map.scale_x == floor(map.scale_x)
            && map.scale_y == floor(map.scale_y);
        if (e->linear) {
            // Account for both surface-to-output scale and wp_viewport texel
            // magnification (matching pass.c's Catmull-Rom bicubic trigger).
            double src_w = (e->transform & 1) ? e->src.height : e->src.width;
            double src_h = (e->transform & 1) ? e->src.width : e->src.height;
            double mag_x = src_w > 0.0 ? (double)e->box.width / src_w : e->scale_x;
            double mag_y = src_h > 0.0 ? (double)e->box.height / src_h : e->scale_y;
            double max_mag = fmax(fmax(mag_x, mag_y), fmax(e->scale_x, e->scale_y));
            if (max_mag > 1.01) {
                // Catmull-Rom bicubic magnification samples a 4x4 texel
                // neighborhood (up to 1.5 source texels on each side).
                map.pad = ceil(1.5 * max_mag);
            } else {
                map.pad = ceil(0.5 * fmax(1.0, max_mag));
            }
        } else {
            map.pad = exact ? 0 : 1;
        }
    }
    vela_region_clear(out);
    int count;
    const struct vela_rect *rects = vela_region_rectangles(region, &count);
    vela_region_ok(map_rects(out, rects, count, &map));
}

static void transform_region(struct vela_region *region, enum wl_output_transform transform, int width, int height)
{
    if (transform == WL_OUTPUT_TRANSFORM_NORMAL || !vela_region_not_empty(region)) {
        return;
    }
    struct pixel_map map = { .scale_x = 1, .scale_y = 1, .bounds = { 0, 0, width, height }, .transform = transform };
    struct vela_region rotated = { 0 };
    int count;
    const struct vela_rect *rects = vela_region_rectangles(region, &count);
    vela_region_ok(map_rects(&rotated, rects, count, &map));
    vela_region_fini(region);
    *region = rotated;
}

// ----------------------------------------------------------- flattening --

// The rounded clip inherited from an ancestor's shape (§8.1).
struct clip {
    struct wlr_box rect;
    float radius;
    int right; // right edge before snapping, shared with the title bar
};

// Where an ancestor's stretch (scene.h) shows a logical position: `x` +
// `scale_x` times it. Without one, where it is.
struct mapping {
    double scale_x, scale_y;
    double x, y;
};

static const struct mapping unstretched = { 1.0, 1.0, 0.0, 0.0 };

static struct mapping stretch_mapping(const struct vela_stretch *stretch, double parent_x, double parent_y)
{
    double scale_x = stretch->to.width / stretch->from.width;
    double scale_y = stretch->to.height / stretch->from.height;
    return (struct mapping) {
        scale_x,
        scale_y,
        parent_x + stretch->to.x - (parent_x + stretch->from.x) * scale_x,
        parent_y + stretch->to.y - (parent_y + stretch->from.y) * scale_y,
    };
}

static struct wlr_fbox map_box(const struct mapping *map, double x, double y, double width, double height)
{
    return (struct wlr_fbox) { map->x + x * map->scale_x, map->y + y * map->scale_y, width * map->scale_x,
        height * map->scale_y };
}

static void apply_clip(struct vela_element *e, const struct clip *clip)
{
    if (clip->radius > 0.0f) {
        e->shape_rect = clip->rect;
        e->shape_radius = clip->radius;
    }
}

// A shape's shadows, like Windows 11: a wide soft one plus a narrow "contact"
// one, stronger for the active window (§8.2).
static void add_shadows(const struct vela_tree *tree, const struct wlr_box *window, float radius, float opacity,
    bool active, const struct vela_build_params *p, struct vela_elements *out)
{
    static const struct {
        double offset_y; // logical
        double sigma; // logical
        float active_alpha;
        float inactive_alpha;
    } layers[] = {
        { 8.0, 14.0, 0.42f, 0.24f },
        { 1.0, 2.0, 0.30f, 0.16f },
    };
    for (size_t i = 0; i < sizeof(layers) / sizeof(layers[0]); ++i) {
        float sigma = (float)(layers[i].sigma * p->scale);
        struct wlr_box caster = *window;
        caster.y += (int)lround(layers[i].offset_y * p->scale);
        int reach = (int)ceilf(3.0f * sigma) + 1;
        struct wlr_box box = { caster.x - reach, caster.y - reach, caster.width + 2 * reach, caster.height + 2 * reach };
        if (!on_screen(&box, p)) {
            continue;
        }
        float alpha = (active ? layers[i].active_alpha : layers[i].inactive_alpha) * opacity;
        struct vela_element *e = push_element(out);
        // A name per layer, inside the tree itself (no other node or surface
        // can have that address).
        e->key = (const char *)tree + 1 + i;
        e->color = (struct wlr_render_color) { 0.0f, 0.0f, 0.0f, alpha };
        e->box = box;
        e->opacity = 1.0f;
        e->shape_rect = caster;
        e->shape_radius = radius;
        e->shadow_window = *window;
        e->shadow_sigma = sigma;
    }
}

// What visit() needs for the surfaces of a surface node.
struct visit {
    struct vela_scene *scene;
    const struct vela_build_params *params;
    struct vela_elements *out;
    double lx, ly;
    float opacity;
    struct clip clip;
    struct mapping map;
    double density; // surface coordinates per logical unit (surface.h)
};

// Sharpness (§3.3, §3.4): an image drawn at the output's scale (a buffer as
// large as its physical area, up to rounding) snaps to a physical pixel and
// covers exactly the buffer's pixels: a 1:1 copy, unfiltered, even when the
// logical position falls in the middle of a pixel. Whoever drew it: an app, or
// the compositor (title, icon, glyphs).
static void snap_to_buffer(struct wlr_box *box, const struct wlr_fbox *src, enum wl_output_transform transform,
    double width, double height, double scale)
{
    bool swapped = transform & WL_OUTPUT_TRANSFORM_90;
    double buffer_width = swapped ? src->height : src->width;
    double buffer_height = swapped ? src->width : src->height;
    if (vela_buffer_matches_area(src->x, src->y, buffer_width, buffer_height, width, height, scale)) {
        box->width = (int)buffer_width;
        box->height = (int)buffer_height;
    }
}

// A floating window is one shape, including its title bar. Rounding the two
// edges independently can cut a row or column off a 1:1 image as it moves.
// Snap the shared clip and shadow to the same image as the live window or
// its snapshot. Only the main surface can determine the frame's extent.
static struct clip window_clip(struct vela_tree *tree, double lx, double ly, const struct vela_build_params *p)
{
    const struct vela_shape *shape = &tree->shape;
    struct wlr_box rect = to_pixels(lx + shape->x, ly + shape->y, shape->width, shape->height, p);
    int right = rect.x + rect.width;
    struct vela_node *child;
    wl_list_for_each(child, &tree->children, link)
    {
        if (!child->enabled) {
            continue;
        }
        double width, height;
        struct wlr_fbox src;
        enum wl_output_transform transform;
        if (child->type == VELA_NODE_SURFACE) {
            struct wlr_surface *root = ((struct vela_surface_node *)child)->surface;
            if (!root->mapped) {
                continue;
            }
            double density = vela_surface_density(root);
            width = root->current.width / density;
            height = root->current.height / density;
            wlr_surface_get_buffer_source_box(root, &src);
            transform = wlr_output_transform_invert(root->current.transform);
        } else if (child->type == VELA_NODE_BUFFER && ((struct vela_buffer_node *)child)->surface_root) {
            const struct vela_buffer_node *image = (struct vela_buffer_node *)child;
            width = image->width;
            height = image->height;
            src = image->src;
            transform = image->transform;
        } else {
            continue;
        }
        struct wlr_box box = to_pixels(lx + child->x, ly + child->y, width, height, p);
        // The frame uses whole logical units. An X11 image can differ by
        // up to half a unit on either axis. Keep explicit client margins,
        // and leave resampled images alone.
        if (box.x != rect.x || box.y < rect.y || fabs(shape->width - width) > 0.5
            || fabs(shape->y + shape->height - child->y - height) > 0.5) {
            continue;
        }
        snap_to_buffer(&box, &src, transform, width, height, p->scale);
        if (!is_one_to_one(&src, &box, transform)) {
            continue;
        }
        rect.width = box.width;
        rect.height = box.y - rect.y + box.height;
        break;
    }
    return (struct clip) { rect, (float)(shape->radius * p->scale), right };
}

static void add_surface(struct wlr_surface *surface, int sx, int sy, void *data)
{
    struct visit *v = data;
    const struct vela_build_params *p = v->params;
    struct wlr_texture *texture = wlr_surface_get_texture(surface);
    if (!texture || !vela_texture_shown(texture)) {
        return; // no buffer, or its first content is still being uploaded: nothing to show
    }
    const struct wlr_fbox place = map_box(&v->map, v->lx + sx / v->density, v->ly + sy / v->density,
        surface->current.width / v->density, surface->current.height / v->density);
    double lx = place.x;
    double ly = place.y;
    double width = place.width;
    double height = place.height;
    struct wlr_fbox src;
    wlr_surface_get_buffer_source_box(surface, &src);
    enum wl_output_transform transform = wlr_output_transform_invert(surface->current.transform);
    struct wlr_box box = to_pixels(lx, ly, width, height, p);

    snap_to_buffer(&box, &src, transform, width, height, p->scale);
    if (!on_screen(&box, p)) {
        return;
    }
    struct vela_element *e = push_element(v->out);
    e->key = surface;
    e->surface = surface;
    e->texture = texture;
    e->content = vela_texture_content(texture);
    e->src = src;
    e->transform = transform;
    e->box = box;
    e->opacity = v->opacity;
    e->linear = !is_one_to_one(&e->src, &box, e->transform);
    e->origin_x = (lx - p->origin_x) * p->scale;
    e->origin_y = (ly - p->origin_y) * p->scale;
    // Pixels per surface coordinate: the regions (damage, opaque, blur) are
    // in those.
    e->scale_x = width > 0 ? box.width / (double)surface->current.width : p->scale / v->density;
    e->scale_y = height > 0 ? box.height / (double)surface->current.height : p->scale / v->density;
    apply_clip(e, &v->clip);
    const struct vela_region *blur = vela_blur_region(surface);
    if (blur) {
        struct vela_region pixels;
        vela_region_init(&pixels);
        surface_region_to_pixels(e, blur, BLUR_PIXELS, &pixels);
        if (vela_region_not_empty(&pixels) || vela_region_broken(&pixels)) {
            // If bounds are unknown, include the whole element in blur
            // dependencies and retry the exact clip at drawing time.
            const struct vela_rect *ext = vela_region_extents(&pixels);
            e->blur_box = vela_region_broken(&pixels)
                ? e->box
                : (struct wlr_box) { ext->x1, ext->y1, ext->x2 - ext->x1, ext->y2 - ext->y1 };
            e->blur_serial = vela_blur_serial(surface);
            // Mechanism for clients, policy for ourselves: Vela's surfaces
            // are layer surfaces named vela-... (the shell's panels, the
            // polkit prompt) and windows whose app id is vela-... (Vela's
            // apps, blurred behind with a theme's see-through background); a
            // client that picks such a name only changes its own look. A
            // panel has its style's look, a window the theme's.
            struct wlr_surface *root = wlr_surface_get_root_surface(surface);
            struct wlr_layer_surface_v1 *layer = wlr_layer_surface_v1_try_from_wlr_surface(root);
            struct wlr_xdg_toplevel *toplevel = layer ? NULL : wlr_xdg_toplevel_try_from_wlr_surface(root);
            const char *name = layer ? layer->namespace : toplevel ? toplevel->app_id : NULL;
            e->acrylic = name && strncmp(name, "vela-", 5) == 0;
            e->look = !e->acrylic ? VELA_BLUR_LOOK_DEFAULT
                : vela_scene_blur_look(v->scene, layer ? layer->namespace : NULL);
        }
        vela_region_fini(&pixels);
    }
}

static void visit(struct vela_scene *scene, struct vela_node *node, double lx, double ly, float opacity,
    const struct vela_build_params *p, struct vela_elements *out, bool is_root, struct clip clip, struct mapping map)
{
    bool captured = is_root && p->capture_root;
    if (!node->enabled && !captured) {
        return;
    }
    const double parent_x = lx;
    const double parent_y = ly;
    lx += node->x;
    ly += node->y;
    if (!captured) {
        opacity *= node->opacity;
    }
    if (opacity <= 0.0f) {
        return;
    }

    switch (node->type) {
    case VELA_NODE_TREE: {
        struct vela_tree *tree = (struct vela_tree *)node;
        // Select the output before converting to pixels. Clipping to its
        // integer logical size could drop the last native row or column.
        if (tree->output_box.width > 0 && !p->capture_root
            && !wlr_box_contains_point(&tree->output_box, p->origin_x, p->origin_y)) {
            return;
        }
        if (node->unclipped) {
            clip = (struct clip) { 0 };
        }
        const struct vela_shape *shape = &tree->shape;
        const struct vela_stretch *stretch = &tree->stretch;
        if (stretch->enabled && !captured && stretch->from.width > 0.0 && stretch->from.height > 0.0) {
            map = stretch_mapping(stretch, parent_x, parent_y);
            const struct wlr_box rect =
                to_pixels(parent_x + stretch->to.x, parent_y + stretch->to.y, stretch->to.width, stretch->to.height, p);
            clip = (struct clip) { rect, (float)(stretch->radius * p->scale), rect.x + rect.width };
            if (stretch->shadow > 0.0f) {
                add_shadows(tree, &rect, clip.radius, opacity * stretch->shadow, stretch->active, p, out);
            }
        } else if (shape->enabled && shape->width > 0.0 && shape->height > 0.0) {
            clip = window_clip(tree, lx, ly, p);
            // The shadow has no place in captures of a window.
            if (shape->shadow && !captured) {
                add_shadows(tree, &clip.rect, clip.radius, opacity, shape->active, p, out);
            }
        }
        struct vela_node *child;
        wl_list_for_each (child, &tree->children, link) {
            visit(scene, child, lx, ly, opacity, p, out, false, clip, map);
        }
        break;
    }
    case VELA_NODE_SURFACE: {
        struct wlr_surface *root = ((struct vela_surface_node *)node)->surface;
        if (!root->mapped) {
            break;
        }
        struct visit context = { scene, p, out, lx, ly, opacity, clip, map, vela_surface_density(root) };
        vela_for_each_surface(root, add_surface, &context);
        break;
    }
    case VELA_NODE_RECT: {
        struct vela_rect_node *rect = (struct vela_rect_node *)node;
        const struct wlr_fbox place = map_box(&map, lx, ly, rect->width, rect->height);
        struct wlr_box box = to_pixels(place.x, place.y, place.width, place.height, p);
        // The bar background and rightmost button end at the frame edge.
        if (clip.radius > 0.0f && box.x + box.width == clip.right) {
            box.width = clip.rect.x + clip.rect.width - box.x;
        }
        if (!on_screen(&box, p) || rect->color.a <= 0.0f) {
            break;
        }
        struct vela_element *e = push_element(out);
        e->key = node;
        e->color = rect->color;
        e->color.r *= opacity;
        e->color.g *= opacity;
        e->color.b *= opacity;
        e->color.a *= opacity;
        e->box = box;
        e->opacity = 1.0f;
        apply_clip(e, &clip);
        break;
    }
    case VELA_NODE_BUFFER: {
        struct vela_buffer_node *buffer = (struct vela_buffer_node *)node;
        const struct wlr_fbox place = map_box(&map, lx, ly, buffer->width, buffer->height);
        struct wlr_box box = to_pixels(place.x, place.y, place.width, place.height, p);
        snap_to_buffer(&box, &buffer->src, buffer->transform, place.width, place.height, p->scale);
        struct wlr_fbox src = buffer->src;
        if (buffer->cropped && buffer->transform == WL_OUTPUT_TRANSFORM_NORMAL) {
            const struct wlr_fbox crop =
                map_box(&map, lx + buffer->crop.x, ly + buffer->crop.y, buffer->crop.width, buffer->crop.height);
            struct wlr_box clip = to_pixels(crop.x, crop.y, crop.width, crop.height, p);
            struct vela_pixel_box cut = { box.x, box.y, box.width, box.height };
            struct vela_fbox part = { src.x, src.y, src.width, src.height };
            if (!vela_crop_box(&cut, &part, &(struct vela_pixel_box) { clip.x, clip.y, clip.width, clip.height })) {
                break;
            }
            box = (struct wlr_box) { cut.x, cut.y, cut.width, cut.height };
            src = (struct wlr_fbox) { part.x, part.y, part.width, part.height };
        }
        if (!on_screen(&box, p) || !buffer->texture || !vela_texture_shown(buffer->texture)) {
            break;
        }
        struct vela_element *e = push_element(out);
        e->key = node;
        e->texture = buffer->texture;
        e->content = vela_texture_content(buffer->texture);
        e->buffer_serial = buffer->serial;
        e->src = src;
        e->transform = buffer->transform;
        e->box = box;
        e->opacity = opacity;
        e->linear = !is_one_to_one(&e->src, &box, e->transform);
        apply_clip(e, &clip);
        break;
    }
    }
}

void vela_build_elements(struct vela_scene *scene, struct vela_node *root, const struct vela_build_params *params,
    struct vela_elements *out)
{
    out->count = 0;
    double lx = 0.0;
    double ly = 0.0;
    if (root->parent) {
        vela_node_coords(&root->parent->node, &lx, &ly);
    }
    visit(scene, root, lx, ly, 1.0f, params, out, true, (struct clip) { 0 }, unstretched);
}

// ------------------------------------------------------------- occlusion --

// The two strips between the corner squares are surely inside the
// rounded box. They remain opaque and receive no shadow.
static bool inside_cross(const struct vela_rect *bounds, const struct wlr_box *box, int inset)
{
    int64_t right = (int64_t)box->x + box->width;
    int64_t bottom = (int64_t)box->y + box->height;
    return bounds->x1 >= box->x && bounds->x2 <= right && bounds->y1 >= box->y && bounds->y2 <= bottom
        && ((bounds->x1 >= (int64_t)box->x + inset && bounds->x2 <= right - inset)
            || (bounds->y1 >= (int64_t)box->y + inset && bounds->y2 <= bottom - inset));
}

// Rounded corners aren't opaque: four squares are removed.
static void subtract_corners(const struct vela_element *e, struct vela_region *region)
{
    if (e->shape_radius <= 0.0f || !vela_region_not_empty(region)) {
        return;
    }
    const struct wlr_box *r = &e->shape_rect;
    vela_region_ok(vela_region_intersect_rect(region, region, r->x, r->y, (unsigned)r->width, (unsigned)r->height));
    int c = (int)ceilf(e->shape_radius);
    if (!vela_region_not_empty(region) || inside_cross(vela_region_extents(region), r, c)) {
        return;
    }
    struct vela_region corners;
    vela_region_init(&corners);
    vela_region_ok(vela_region_union_rect(&corners, &corners, r->x, r->y, (unsigned)c, (unsigned)c));
    vela_region_ok(vela_region_union_rect(&corners, &corners, r->x + r->width - c, r->y, (unsigned)c, (unsigned)c));
    vela_region_ok(vela_region_union_rect(&corners, &corners, r->x, r->y + r->height - c, (unsigned)c, (unsigned)c));
    vela_region_ok(vela_region_union_rect(
        &corners, &corners, r->x + r->width - c, r->y + r->height - c, (unsigned)c, (unsigned)c));
    vela_region_ok(vela_region_subtract(region, region, &corners));
    vela_region_fini(&corners);
}

// The surely opaque part of an element, in pixels.
static void opaque_region(const struct vela_element *e, struct vela_region *out)
{
    vela_region_clear(out);
    if (e->opacity < 1.0f || e->shadow_sigma > 0.0f) {
        return;
    }
    if (!e->texture) {
        if (e->color.a >= 1.0f) {
            union_box(out, &e->box);
        }
        subtract_corners(e, out);
        return;
    }
    if (!e->surface) {
        if (vela_texture_is_opaque(e->texture)) {
            union_box(out, &e->box);
        }
        subtract_corners(e, out);
        return;
    }
    struct vela_region opaque = { 0 };
    if (vela_region_ok(vela_region_from_wlr(&opaque, &e->surface->opaque_region))) {
        surface_region_to_pixels(e, &opaque, OPAQUE_PIXELS, out);
    }
    vela_region_fini(&opaque);
    subtract_corners(e, out);
}

// Each covered pixel belongs to exactly one rectangle. Count the pixels
// left in the element without constructing a region for the difference.
static int64_t visible_pixels(const struct wlr_box *box, const struct vela_region *covered)
{
    if (!vela_region_ok(!vela_region_broken(covered))) {
        return (int64_t)box->width * box->height;
    }
    if (box->width <= 0 || box->height <= 0) return 0;
    struct vela_rect bounds = vela_rect_from_size(box->x, box->y, (unsigned)box->width, (unsigned)box->height);
    int64_t area = (int64_t)(bounds.x2 - bounds.x1) * (bounds.y2 - bounds.y1);
    if (!vela_region_not_empty(covered) || !vela_rect_overlaps(&bounds, vela_region_extents(covered))) {
        return area;
    }

    int count;
    const struct vela_rect *rects = vela_region_rectangles(covered, &count);
    for (int i = 0; i < count; ++i) {
        const struct vela_rect *r = &rects[i];
        if (r->y1 >= bounds.y2) break;
        if (r->y2 <= bounds.y1) continue;
        int x1 = vela_max(bounds.x1, r->x1), x2 = vela_min(bounds.x2, r->x2);
        if (x1 >= x2) continue;
        int y1 = vela_max(bounds.y1, r->y1), y2 = vela_min(bounds.y2, r->y2);
        area -= (int64_t)(x2 - x1) * (y2 - y1);
    }
    return area;
}

// Drops what is covered by opaque surfaces (top to bottom).
static void cull_occluded(struct vela_elements *elements)
{
    struct vela_region covered, opaque;
    vela_region_init(&covered);
    vela_region_init(&opaque);
    for (int i = elements->count - 1; i >= 0; --i) {
        struct vela_element *e = &elements->items[i];
        // A full redraw cannot recover a dropped element. Keep everything
        // below a failed union and let the frame retry with fresh coverage.
        e->visible_area = visible_pixels(&e->box, &covered);
        e->visible = e->visible_area > 0 || vela_region_broken(&covered);
        if (e->visible) {
            opaque_region(e, &opaque);
            vela_region_ok(vela_region_union(&covered, &covered, &opaque));
        }
    }
    vela_region_fini(&covered);
    vela_region_fini(&opaque);
}

// Blurred zones read what lies around them: if the damage touches one (within
// the blur radius) it's redrawn whole, radius included.
static void expand_damage_for_blur(const struct vela_elements *elements, struct vela_region *damage)
{
    // Several rounds: an enlarged zone can touch another (Start menu over the
    // taskbar).
    for (int round = 0; round < 3; ++round) {
        bool grown = false;
        for (int i = 0; i < elements->count; ++i) {
            const struct vela_element *e = &elements->items[i];
            if (!e->visible || wlr_box_empty(&e->blur_box)) {
                continue;
            }
            int reach = vela_blur_reach(blur_strength(e));
            const struct vela_rect zone = { e->blur_box.x - reach, e->blur_box.y - reach,
                e->blur_box.x + e->blur_box.width + reach, e->blur_box.y + e->blur_box.height + reach };
            if (vela_region_contains_rectangle(damage, &zone) == VELA_REGION_PART) {
                vela_region_ok(vela_region_union_rect(
                    damage, damage, zone.x1, zone.y1, (unsigned)(zone.x2 - zone.x1), (unsigned)(zone.y2 - zone.y1)));
                grown = true;
            }
        }
        if (!grown) {
            return;
        }
    }
}

// Surface content changes with commits, which bring their exact damage: here
// only where and how they're drawn matters. For our own nodes the texture too.
// An upload spread over several frames switches the image after its commit:
// that switch has no damage of its own, so a new content counts as a change.
static bool same_look(const struct vela_element *a, const struct vela_element *b)
{
    // Replacing a title bar icon with one of the same size can reuse both
    // addresses before the next frame. The replacement still needs damage.
    bool same_texture = a->surface || (a->buffer_serial == b->buffer_serial && a->texture == b->texture);
    return a->surface == b->surface && same_texture && a->content == b->content && same_box(&a->box, &b->box)
        && same_fbox(&a->src, &b->src) && a->transform == b->transform && a->opacity == b->opacity
        && a->linear == b->linear && same_color(&a->color, &b->color) && same_box(&a->shape_rect, &b->shape_rect)
        && a->shape_radius == b->shape_radius && same_box(&a->shadow_window, &b->shadow_window)
        && a->shadow_sigma == b->shadow_sigma && same_box(&a->blur_box, &b->blur_box)
        && a->blur_serial == b->blur_serial && a->acrylic == b->acrylic && same_blur_look(&a->look, &b->look);
}

// ---------------------------------------------------------------- drawing --

void vela_draw_elements(struct vela_scene *scene, struct vela_pass *pass, const struct vela_elements *elements,
    const struct vela_region *clip, enum wl_output_transform output_transform, int width, int height)
{
    enum wl_output_transform to_buffer = wlr_output_transform_invert(output_transform);
    const struct vela_rect *damage = clip && vela_region_not_empty(clip) ? vela_region_extents(clip) : NULL;
    for (int i = 0; i < elements->count; ++i) {
        const struct vela_element *e = &elements->items[i];
        if (!e->visible) {
            continue;
        }
        struct wlr_box dst;
        wlr_box_transform(&dst, &e->box, to_buffer, width, height);
        // Even a fully clipped client buffer must register its acquire wait.
        if (damage && !e->surface) {
            struct vela_rect bounds = vela_rect_from_size(dst.x, dst.y, (unsigned)dst.width, (unsigned)dst.height);
            if (!vela_rect_overlaps(&bounds, damage)) continue;
        }
        struct wlr_box shape = { 0 };
        if (e->shape_radius > 0.0f) {
            wlr_box_transform(&shape, &e->shape_rect, to_buffer, width, height);
        }
        if (e->shadow_sigma > 0.0f) {
            struct wlr_box window;
            wlr_box_transform(&window, &e->shadow_window, to_buffer, width, height);
            int inset = (int)ceilf(e->shape_radius);
            bool has_inner = window.width > 2LL * inset && window.height > 2LL * inset;
            if (has_inner && damage && inside_cross(damage, &window, inset)) continue;
            // Under the window the shadow isn't visible: the shader works only
            // on the frame around it (the corners stay, they're rounded).
            struct vela_region ring;
            vela_region_init_rect(&ring, dst.x, dst.y, (unsigned)dst.width, (unsigned)dst.height);
            if (clip) {
                vela_region_ok(vela_region_intersect(&ring, &ring, clip));
            }
            if (has_inner && vela_region_not_empty(&ring)) {
                struct vela_region inner;
                vela_region_init_rect(
                    &inner, window.x + inset, window.y, (unsigned)(window.width - 2 * inset), (unsigned)window.height);
                vela_region_ok(vela_region_union_rect(&inner, &inner, window.x, window.y + inset,
                    (unsigned)window.width, (unsigned)(window.height - 2 * inset)));
                vela_region_ok(vela_region_subtract(&ring, &ring, &inner));
                vela_region_fini(&inner);
            }
            vela_pass_add_shadow(pass, &dst, &shape, &window, e->shape_radius, e->shadow_sigma, &e->color, &ring);
            vela_region_fini(&ring);
            continue;
        }
        if (!e->texture) {
            vela_pass_add_rect(pass, &dst, &e->color, clip, true, &shape, e->shape_radius);
            continue;
        }
        // wlroots' texture transform and box transform use inverse mappings:
        // match its software/hardware cursor rendering, which transforms the
        // box by to_buffer and passes output_transform for the texture.
        struct vela_texture_draw draw = {
            .texture = e->texture,
            .src = e->src,
            .dst = dst,
            .transform = wlr_output_transform_compose(e->transform, output_transform),
            .alpha = e->opacity,
            .linear = e->linear,
            .blend = true,
            .clip = clip,
            .shape_rect = shape,
            .shape_radius = e->shape_radius,
        };
        // Explicit sync: the buffer is ready when the app's acquire point
        // signals.
        if (e->surface) {
            struct wlr_linux_drm_syncobj_surface_v1_state *sync
                = wlr_linux_drm_syncobj_v1_get_surface_state(e->surface);
            if (sync && sync->acquire_timeline) {
                draw.wait_timeline = sync->acquire_timeline;
                draw.wait_point = sync->acquire_point;
            }
        }
        // Under the surface, the blurred background it asked for (§8.3).
        const struct vela_region *blur =
            e->surface && !wlr_box_empty(&e->blur_box) ? vela_blur_region(e->surface) : NULL;
        if (blur) {
            struct vela_region region;
            vela_region_init(&region);
            surface_region_to_pixels(e, blur, BLUR_PIXELS, &region);
            transform_region(&region, to_buffer, width, height);
            if (clip) {
                vela_region_ok(vela_region_intersect(&region, &region, clip));
            }
            if (vela_region_not_empty(&region) || vela_region_broken(&region)) {
                struct vela_texture_draw panel = draw;
                panel.clip = NULL;
                // A theme's blur-tint replaces the acrylic tint's opacity
                // (the color stays; premultiplied) and its blur-saturation
                // Vela's 1.25.
                struct wlr_render_color tint = scene->acrylic_tint;
                if (e->look.tint >= 0.0f && tint.a > 0.0f) {
                    const float k = vela_clampf(e->look.tint, 0.0f, 1.0f) / tint.a;
                    tint = (struct wlr_render_color) { tint.r * k, tint.g * k, tint.b * k, tint.a * k };
                }
                const float saturation = e->look.saturation >= 0.0f ? vela_clampf(e->look.saturation, 1.0f, 3.0f) : 1.25f;
                vela_pass_add_blur(pass, &panel, &region, blur_strength(e), e->acrylic ? &tint : NULL, saturation,
                    e->acrylic && e->look.glass);
            }
            vela_region_fini(&region);
        }
        vela_pass_add_texture(pass, &draw);
    }
}

void vela_add_release_points(struct vela_scene *scene, const struct vela_elements *elements,
    struct vela_renderer *renderer, uint64_t sync_point)
{
    struct wlr_drm_syncobj_timeline *timeline = vela_renderer_sync_timeline(renderer);
    if (!timeline || sync_point == 0 || !scene->event_loop) {
        return;
    }
    for (int i = 0; i < elements->count; ++i) {
        const struct vela_element *e = &elements->items[i];
        if (!e->visible || !e->surface) {
            continue;
        }
        struct wlr_linux_drm_syncobj_surface_v1_state *sync = wlr_linux_drm_syncobj_v1_get_surface_state(e->surface);
        if (sync) {
            wlr_linux_drm_syncobj_v1_state_add_release_point(sync, timeline, sync_point, scene->event_loop);
        }
    }
}

// ----------------------------------------------------------------- output --

static void handle_damage(struct wl_listener *listener, void *data)
{
    struct vela_output_frame *frame = wl_container_of(listener, frame, damage);
    const struct wlr_output_event_damage *event = data;
    // Upright output coordinates, already like scene_damage: wlroots' header
    // calls them buffer-local, but its cursors emit their box as is, and its
    // own scene converts that damage to the buffer as we do in render(), once.
    struct vela_region damage = { 0 };
    vela_region_ok(vela_region_from_wlr(&damage, event->damage)
        && vela_region_union(&frame->scene_damage, &frame->scene_damage, &damage));
    vela_region_fini(&damage);
    vela_output_schedule_frame(frame->owner);
}

static void handle_needs_frame(struct wl_listener *listener, void *data)
{
    struct vela_output_frame *frame = wl_container_of(listener, frame, needs_frame);
    vela_output_schedule_frame(frame->owner);
}

struct vela_output_frame *vela_output_frame_create(struct vela_scene *scene, struct vela_renderer *renderer,
    struct wlr_output *output, struct vela_output *owner)
{
    struct vela_output_frame *frame = VELA_NEW(struct vela_output_frame);
    frame->scene = scene;
    frame->renderer = renderer;
    frame->output = output;
    frame->owner = owner;
    frame->zoom = 1.0;
    wlr_damage_ring_init(&frame->ring);
    vela_region_init(&frame->scene_damage);
    wl_list_insert(scene->frames.prev, &frame->link);

    // The cursor we draw (when there is no hardware one) and whoever asks for
    // a frame (hardware cursor, captures) come through here.
    vela_listen(&output->events.damage, &frame->damage, handle_damage);
    vela_listen(&output->events.needs_frame, &frame->needs_frame, handle_needs_frame);

    // Scanout of buffers with explicit sync needs a backend that can wait for
    // and signal timelines (DRM, nested in a host with linux-drm-syncobj). The
    // headless one claims it can, but then refuses commits with timelines.
    if (output->backend->features.timeline && vela_renderer_sync_timeline(renderer)
        && !wlr_output_is_headless(output)) {
        frame->scanout_timeline = wlr_drm_syncobj_timeline_create(vela_renderer_render_fd(renderer));
    }
    return frame;
}

static void send_feedback(struct vela_output_frame *frame, struct wlr_surface *surface, bool scanout);

void vela_output_frame_disable(struct vela_output_frame *frame)
{
    for (int i = 0; i < frame->last.count; ++i) {
        if (frame->last.items[i].surface) {
            vela_surface_forget(frame->last.items[i].surface, frame->output);
        }
    }
    frame->last.count = 0;
    frame->visible_count = 0;
    if (frame->feedback_surface) {
        send_feedback(frame, frame->feedback_surface, false);
        frame->feedback_surface = NULL;
        frame->feedback_debounce = 0;
    }
    frame->commit_failed = false;
    vela_output_frame_external_commit(frame);
}

void vela_output_frame_destroy(struct vela_output_frame *frame)
{
    wl_list_remove(&frame->damage.link);
    wl_list_remove(&frame->needs_frame.link);
    wl_list_remove(&frame->link);
    for (int i = 0; i < frame->last.count; ++i) {
        if (frame->last.items[i].surface) {
            vela_surface_forget(frame->last.items[i].surface, frame->output);
        }
    }
    if (frame->feedback_surface) {
        send_feedback(frame, frame->feedback_surface, false);
    }
    if (frame->night_transform) {
        wlr_color_transform_unref(frame->night_transform);
    }
    if (frame->scanout_timeline) {
        wlr_drm_syncobj_timeline_unref(frame->scanout_timeline);
    }
    wlr_damage_ring_finish(&frame->ring);
    vela_region_fini(&frame->scene_damage);
    free(frame->last.items);
    free(frame->current.items);
    free(frame->found);
    free(frame->match_heads);
    free(frame->match_next);
    free(frame->visible_surfaces);
    free(frame);
}

/**
 * Select the DRM gamma LUT or Vulkan shader for the next output commit.
 * If the shader path is forced, first remove an installed LUT to prevent
 * applying the same warm tint twice.
 */
static void prepare_night_light(struct vela_output_frame *frame)
{
    struct vela_scene *scene = frame->scene;
    if (scene->night_version == frame->night_version && !frame->gamma_retry_pending) {
        return;
    }
    bool was_shader = scene->night_active && !frame->night_in_gamma;
    frame->night_version = scene->night_version;
    // Only real DRM outputs have a gamma LUT. An earlier failure suppresses
    // repeated tests during the animation, except on an explicit retry.
    if (!wlr_output_is_drm(frame->output)) {
        frame->night_in_gamma = false;
        return;
    }
    if (scene->night_force_shader) {
        // Never submit a new gamma LUT in this mode. If the hardware still
        // holds an old one, remove it atomically with the shader-tinted frame.
        // A failed NULL commit must never let a shader-tinted buffer through
        // the still-active LUT (double tint).
        if (frame->night_transform) {
            wlr_color_transform_unref(frame->night_transform);
            frame->night_transform = NULL;
        }
        bool keep_old_lut = vela_night_light_defer_clear(frame->gamma_refused, frame->night_clear_needed,
            frame->gamma_retry_pending, frame->night_gamma_committed);
        frame->gamma_retry_pending = false;
        frame->night_clear_needed = frame->night_gamma_committed;
        frame->night_commit_pending = frame->night_clear_needed && !keep_old_lut;
        frame->night_in_gamma = keep_old_lut;
        if (scene->night_active || frame->night_clear_needed) {
            vela_output_frame_damage_whole(frame);
        }
        return;
    }
    if (frame->gamma_refused && !frame->gamma_retry_pending) {
        // If clearing the old LUT failed, keep drawing without a shader:
        // otherwise its still-committed LUT would apply a second tint.
        frame->night_in_gamma = frame->night_clear_needed && frame->night_gamma_committed
            && !frame->night_commit_pending;
        return;
    }
    struct wlr_color_transform *transform = scene->night_active ? night_lut(scene->night_gains) : NULL;
    struct wlr_output_state test;
    wlr_output_state_init(&test);
    wlr_output_state_set_color_transform(&test, transform);
    int64_t test_start = vela_now_ns();
    bool ok = wlr_output_test_state(frame->output, &test);
    if (vela_env_flag("VELA_STATS")) {
        wlr_log(WLR_INFO, "%s: gamma LUT test: %.2f ms", frame->output->name, (double)(vela_now_ns() - test_start) / 1e6);
    }
    wlr_output_state_finish(&test);
    if (!ok) {
        wlr_log(WLR_INFO, "%s: the monitor doesn't accept night light in the gamma LUT, rendering applies it",
            frame->output->name);
        if (transform) {
            wlr_color_transform_unref(transform);
        }
        bool was_refused = frame->gamma_refused;
        frame->gamma_refused = true;
        frame->gamma_retry_pending = false;
        frame->night_in_gamma = false;
        if (frame->night_transform) {
            wlr_color_transform_unref(frame->night_transform);
            frame->night_transform = NULL;
        }
        // Removing the old LUT is an explicit color commit. Omitting the
        // transform from the state leaves the hardware LUT installed.
        frame->night_clear_needed = frame->night_gamma_committed;
        frame->night_commit_pending = frame->night_clear_needed;
        if (scene->night_active && (!was_refused || frame->night_clear_needed)) {
            // The shader path changes all pixels. A previously failed clear
            // also needs a fresh repaint when it is attempted again.
            vela_output_frame_damage_whole(frame);
        }
        return;
    }
    bool recovering = frame->gamma_refused;
    frame->gamma_refused = false;
    frame->gamma_retry_pending = false;
    if (frame->night_transform) {
        wlr_color_transform_unref(frame->night_transform);
    }
    frame->night_transform = transform;
    frame->night_commit_pending = true;
    frame->night_in_gamma = scene->night_active;
    if ((recovering || was_shader) && scene->night_active) {
        // Previously rendered buffers may contain the shader's warm tint.
        // Redraw them once without the shader when the LUT comes back.
        vela_output_frame_damage_whole(frame);
    }
}

// Only a rejected color commit enters this path; ordinary buffer/render
// failures must not poison gamma support. A rejected new LUT falls back to
// Vulkan on the next frame. If a LUT is already installed, first attempt to
// clear it atomically with the Vulkan frame. A rejected NULL commit is
// deferred until the next explicit retry instead of spinning every frame.
static void night_color_commit_failed(struct vela_output_frame *frame)
{
    bool tried_lut = frame->night_transform != NULL;
    if (frame->night_transform) {
        wlr_color_transform_unref(frame->night_transform);
        frame->night_transform = NULL;
    }
    frame->gamma_refused = true;
    frame->gamma_retry_pending = false;
    frame->night_clear_needed = frame->night_gamma_committed;
    frame->night_commit_pending = tried_lut && frame->night_clear_needed;
    frame->night_in_gamma = frame->night_clear_needed && !frame->night_commit_pending;
    wlr_log(WLR_INFO, "%s: gamma color commit rejected, %s", frame->output->name,
        frame->night_commit_pending ? "clearing previous LUT before Vulkan fallback"
                                    : frame->night_clear_needed ? "deferring LUT clear until retry"
                                                                : "falling back to Vulkan");
    vela_output_frame_damage_whole(frame);
}

void vela_output_frame_set_magnifier(struct vela_output_frame *frame, double zoom, double x, double y)
{
    zoom = zoom > 1.0 ? zoom : 1.0;
    if (zoom == frame->zoom && (zoom == 1.0 || (x == frame->zoom_x && y == frame->zoom_y))) {
        return;
    }
    frame->zoom = zoom;
    frame->zoom_x = x;
    frame->zoom_y = y;
    // Everything moves: comparing with the previous frame finds the damage.
    vela_output_schedule_frame(frame->owner);
}

void vela_output_frame_damage_whole(struct vela_output_frame *frame)
{
    int width = 0;
    int height = 0;
    wlr_output_transformed_resolution(frame->output, &width, &height);
    const struct wlr_box whole = { 0, 0, width, height };
    union_box(&frame->scene_damage, &whole);
    vela_output_schedule_frame(frame->owner);
}

/** Request fresh pixels for shader color changes or a gamma-only commit. */
void vela_output_frame_color_changed(struct vela_output_frame *frame, bool filter_changed, bool night_changed)
{
    if (vela_night_light_repaint_required(filter_changed, night_changed, wlr_output_is_drm(frame->output),
            frame->scene->night_force_shader, frame->gamma_refused, frame->night_in_gamma)) {
        vela_output_frame_damage_whole(frame);
    } else if (night_changed) {
        // A DRM gamma transform can be committed with unchanged pixels.
        vela_output_schedule_frame(frame->owner);
    }
}

/** Permit one more hardware color commit after an earlier gamma LUT rejection. */
void vela_output_frame_retry_night_light(struct vela_output_frame *frame)
{
    if ((!frame->gamma_refused && !frame->night_clear_needed) || frame->gamma_retry_pending
        || !wlr_output_is_drm(frame->output) || !frame->output->enabled) {
        return;
    }
    // The retry flag bypasses the version guard without inventing a version.
    frame->gamma_retry_pending = true;
    vela_output_schedule_frame(frame->owner);
}

static struct vela_element *last_element(struct vela_output_frame *frame, const void *key)
{
    for (int i = 0; i < frame->last.count; ++i) {
        if (frame->last.items[i].key == key) {
            return &frame->last.items[i];
        }
    }
    return NULL;
}

bool vela_output_frame_shows(struct vela_output_frame *frame, struct wlr_surface *surface)
{
    return last_element(frame, surface) != NULL;
}

void vela_output_frame_surface_committed(struct vela_output_frame *frame, struct wlr_surface *surface)
{
    const struct vela_element *e = last_element(frame, surface);
    if (!e) {
        return;
    }
    struct vela_region region;
    vela_region_init(&region);
    vela_region_ok(vela_region_surface_damage(&region, surface));
#if WLR_HAS_XWAYLAND
    // Xwayland flips a presented pixmap with only the Present update region
    // as damage, which can be empty: nothing would be redrawn and the window
    // kept its previous frame. A new buffer from X11 is damaged whole.
    if (!vela_region_not_empty(&region) && (surface->current.committed & WLR_SURFACE_STATE_BUFFER)
        && wlr_surface_state_has_buffer(&surface->current) && wlr_xwayland_surface_try_from_wlr_surface(surface)) {
        vela_region_ok(vela_region_union_rect(
            &region, &region, 0, 0, (unsigned)surface->current.width, (unsigned)surface->current.height));
    }
#endif
    if (vela_region_not_empty(&region)) {
        struct vela_region pixels = { 0 };
        surface_region_to_pixels(e, &region, DAMAGED_PIXELS, &pixels);
        vela_region_ok(vela_region_union(&frame->scene_damage, &frame->scene_damage, &pixels));
        vela_region_fini(&pixels);
    }
    vela_region_fini(&region);
    // Even without damage: the app waits for its frame callback.
    vela_output_schedule_frame(frame->owner);
}

void vela_output_frame_surface_destroyed(struct vela_output_frame *frame, struct wlr_surface *surface)
{
    if (surface == frame->feedback_surface) {
        frame->feedback_surface = NULL;
        frame->feedback_debounce = 0;
    }
    struct vela_element *e = last_element(frame, surface);
    if (!e) {
        return;
    }
    union_box(&frame->scene_damage, &e->box);
    // Out of the previous frame (duplicates included).
    int kept = 0;
    for (int i = 0; i < frame->last.count; ++i) {
        if (frame->last.items[i].key != surface) {
            frame->last.items[kept++] = frame->last.items[i];
        }
    }
    frame->last.count = kept;
    kept = 0;
    for (int i = 0; i < frame->visible_count; ++i) {
        if (frame->visible_surfaces[i] != surface) {
            frame->visible_surfaces[kept++] = frame->visible_surfaces[i];
        }
    }
    frame->visible_count = kept;
    vela_output_schedule_frame(frame->owner);
}

static void update_surfaces(struct vela_output_frame *frame, const struct vela_elements *elements)
{
    frame->visible_count = 0;
    const struct wlr_box bounds = { 0, 0, frame->width, frame->height };
    for (int i = 0; i < elements->count; ++i) {
        const struct vela_element *e = &elements->items[i];
        if (!e->surface) {
            continue;
        }
        struct wlr_box on_output = { 0 };
        wlr_box_intersection(&on_output, &e->box, &bounds);
        vela_surface_report(e->surface, frame->output, (int64_t)on_output.width * on_output.height, e->visible_area);
        if (e->visible) {
            frame->visible_surfaces = vela_grow(frame->visible_surfaces, &frame->visible_capacity,
                frame->visible_count + 1, sizeof(*frame->visible_surfaces));
            frame->visible_surfaces[frame->visible_count++] = e->surface;
        }
    }
}

// A successful commit outside vela_output_frame_render() replaces the buffer
// (or disables the output). The last scanout/tearing delivery is no longer
// current, even when the regular Vulkan render path could not run.
void vela_output_frame_external_commit(struct vela_output_frame *frame)
{
    if (frame->scanout) {
        wlr_log(WLR_INFO, "%s: direct scanout off (external output commit)", frame->output->name);
    }
    if (frame->tearing) {
        wlr_log(WLR_INFO, "%s: tearing off (external output commit)", frame->output->name);
    }
    frame->scanout = false;
    frame->tearing = false;
    frame->delivered = (struct vela_frame_delivered) { 0, -1, false, false };
    vela_output_frame_reset_damage(frame);
}

// A policy change must not leave a fullscreen app using DRM-plane format
// feedback once the user has requested compositing. This bypasses the normal
// 30-frame feedback debounce intentionally: an idle app may never reach it.
void vela_output_frame_scanout_policy_changed(struct vela_output_frame *frame)
{
    if (!frame->scene->allow_scanout && frame->feedback_surface) {
        send_feedback(frame, frame->feedback_surface, false);
        frame->feedback_surface = NULL;
        frame->feedback_debounce = 0;
    }
}

bool vela_output_frame_safe(const struct vela_output_frame *frame)
{
    return !frame->damage_unknown;
}

// Damage is unknown: every region that tracks it may be broken. Start over
// with whole-buffer damage. A single-rectangle region needs no allocation, so
// this cannot fail in turn, and neither can the damage ring's reset.
static void restart_damage_whole(struct vela_output_frame *frame, const struct wlr_box *whole)
{
    wlr_damage_ring_finish(&frame->ring);
    wlr_damage_ring_init(&frame->ring);
    vela_region_fini(&frame->scene_damage);
    vela_region_init_rect(&frame->scene_damage, whole->x, whole->y, (unsigned)whole->width, (unsigned)whole->height);
}

static void region_set_whole(struct vela_region *region, int width, int height)
{
    vela_region_fini(region);
    vela_region_init_rect(region, 0, 0, (unsigned)(width > 0 ? width : 0), (unsigned)(height > 0 ? height : 0));
}

// The three damage checks of vela_output_frame_render, each covering the
// failures since the previous one (docs/memory-allocation-policy.md,
// "Design for (4)"). They return the failure count they checked up to.

// Before drawing: a failure since the last frame (here, or in damage
// reported between frames), a broken scene damage or ring, or a previous
// frame that was not drawn whole. The damage is unknown: every buffer is
// redrawn whole, in this same frame.
//
// A counted failure may also have hit this frame's elements, built just
// before. One more frame, scheduled now, builds them again. It
// does not repeat, since check_damage_after_drawing records the count.
static unsigned long check_damage_before_drawing(struct vela_output_frame *frame, const struct wlr_box *whole)
{
    bool failed_since = vela_region_failures != frame->region_failures_seen;
    if (frame->damage_unknown || failed_since || vela_region_broken(&frame->scene_damage)
        || !vela_wlr_region_valid(&frame->ring.current)) {
        if (!frame->damage_unknown) {
            wlr_log(WLR_ERROR, "%s: damage lost (out of memory); redrawing the whole output", frame->output->name);
        }
        restart_damage_whole(frame, whole);
        frame->damage_unknown = true;
    }
    if (failed_since) {
        vela_output_schedule_frame(frame->owner);
    }
    return vela_region_failures;
}

// After the damage ring: wlroots does not report allocation failures, so
// check the ring as well as both regions imported from it.
static unsigned long check_damage_after_ring(struct vela_output_frame *frame, unsigned long checked,
    struct vela_region *frame_damage, struct vela_region *buffer_damage, int width, int height)
{
    if (vela_region_failures != checked || vela_region_broken(frame_damage) || vela_region_broken(buffer_damage)
        || !vela_wlr_region_valid(&frame->ring.current)) {
        if (!frame->damage_unknown) {
            wlr_log(WLR_ERROR, "%s: damage lost (out of memory); redrawing the whole output", frame->output->name);
        }
        // The caller must also replace any already exported clips.
        if (vela_region_failures == checked) {
            vela_region_ok(false);
        }
        region_set_whole(frame_damage, width, height);
        region_set_whole(buffer_damage, width, height);
        // The ring's history is no longer trustworthy either.
        wlr_damage_ring_finish(&frame->ring);
        wlr_damage_ring_init(&frame->ring);
    }
    return vela_region_failures;
}

// After drawing: a failure while drawing (a clip region in the pass) can
// leave parts of the buffer undrawn. The frame is not safe, and the next
// one, scheduled now even if nothing else changes, redraws everything.
static void check_damage_after_drawing(struct vela_output_frame *frame, unsigned long checked)
{
    bool drawn_whole = vela_region_failures == checked;
    if (!drawn_whole) {
        wlr_log(WLR_ERROR, "%s: drawing hit a failed region operation; redrawing the whole output",
            frame->output->name);
        vela_output_schedule_frame(frame->owner);
    }
    frame->damage_unknown = !drawn_whole;
    frame->region_failures_seen = vela_region_failures;
}

void vela_output_frame_reset_damage(struct vela_output_frame *frame)
{
    // All buffers start over: the next frame redraws them whole.
    wlr_damage_ring_finish(&frame->ring);
    wlr_damage_ring_init(&frame->ring);
    frame->width = 0;
    frame->height = 0;
    vela_region_clear(&frame->scene_damage);
    vela_output_schedule_frame(frame->owner);
}

// The damage: what appeared, disappeared, changed or moved compared with the
// previous frame (surface content comes from commits). Then `current` becomes
// `last`.
// Index only a reordered/changed scene. The common case (matching element
// at the same position) needs no table and retains its allocation-free path.
// Chained buckets preserve duplicate-key semantics: use the first matching
// old position reached by the original circular search starting at i.
static unsigned diff_key_bucket(const void *key, unsigned mask)
{
    uint64_t hash = (uint64_t)(uintptr_t)key;
    hash ^= hash >> 33;
    hash *= UINT64_C(0xff51afd7ed558ccd);
    hash ^= hash >> 33;
    hash *= UINT64_C(0xc4ceb9fe1a85ec53);
    hash ^= hash >> 33;
    return (unsigned)hash & mask;
}

static int diff_build_index(struct vela_output_frame *frame)
{
    int bucket_count = 8;
    while ((size_t)bucket_count < (size_t)frame->last.count * 2) {
        if (bucket_count > INT_MAX / 2) {
            abort();
        }
        bucket_count *= 2;
    }
    frame->match_heads = vela_grow(frame->match_heads, &frame->match_heads_capacity, bucket_count,
        sizeof(*frame->match_heads));
    frame->match_next = vela_grow(frame->match_next, &frame->match_next_capacity, frame->last.count,
        sizeof(*frame->match_next));
    for (int bucket = 0; bucket < bucket_count; ++bucket) {
        frame->match_heads[bucket] = -1;
    }
    // Insert backwards so positions sharing a bucket can be scanned ascending.
    for (int j = frame->last.count - 1; j >= 0; --j) {
        unsigned bucket = diff_key_bucket(frame->last.items[j].key, (unsigned)(bucket_count - 1));
        frame->match_next[j] = frame->match_heads[bucket];
        frame->match_heads[bucket] = j;
    }
    return bucket_count;
}

static int diff_lookup_old(const struct vela_output_frame *frame, const void *key, int i, int bucket_count)
{
    int start = i % frame->last.count;
    int best = -1;
    int best_distance = frame->last.count;
    unsigned bucket = diff_key_bucket(key, (unsigned)(bucket_count - 1));
    for (int j = frame->match_heads[bucket]; j >= 0; j = frame->match_next[j]) {
        if (frame->last.items[j].key != key) {
            continue; // hash collision, not the same element
        }
        int distance = j >= start ? j - start : frame->last.count - start + j;
        if (distance < best_distance) {
            best = j;
            best_distance = distance;
            if (distance == 0) {
                break;
            }
        }
    }
    return best;
}

// The damage: what appeared, disappeared, changed or moved compared with the
// previous frame (surface content comes from commits). Then `current` becomes
// `last`.
static void diff_with_last(struct vela_output_frame *frame)
{
    struct vela_elements *current = &frame->current;
    struct vela_elements *last = &frame->last;
    struct vela_region changed;
    vela_region_init(&changed);
    frame->found = vela_grow(frame->found, &frame->found_capacity, last->count, sizeof(*frame->found));
    bool *found = frame->found;
    if (last->count > 0) {
        memset(found, 0, (size_t)last->count * sizeof(*found));
    }
    int bucket_count = 0;
    int highest_old_order = 0;
    for (int i = 0; i < current->count; ++i) {
        struct vela_element *e = &current->items[i];
        e->order = i;
        int j = -1;
        if (i < last->count && last->items[i].key == e->key) {
            j = i;
        } else if (last->count > 0) {
            if (bucket_count == 0) {
                bucket_count = diff_build_index(frame);
            }
            j = diff_lookup_old(frame, e->key, i, bucket_count);
        }
        const struct vela_element *old = NULL;
        if (j >= 0) {
            old = &last->items[j];
            found[j] = true;
        }
        if (!old) {
            union_box(&changed, &e->box);
            continue;
        }
        if (!same_look(e, old)) {
            union_box(&changed, &old->box);
            union_box(&changed, &e->box);
        } else if (old->order < highest_old_order) {
            union_box(&changed, &e->box); // it rose above other elements
        }
        if (old->order > highest_old_order) {
            highest_old_order = old->order;
        }
    }
    for (int j = 0; j < last->count; ++j) {
        if (found[j]) {
            continue;
        }
        union_box(&changed, &last->items[j].box);
        if (last->items[j].surface) {
            vela_surface_forget(last->items[j].surface, frame->output);
        }
    }
    vela_region_ok(vela_region_union(&frame->scene_damage, &frame->scene_damage, &changed));
    vela_region_fini(&changed);

    struct vela_elements swap = *last;
    *last = *current;
    *current = swap;
}

static const struct vela_element *scanout_candidate(struct vela_output_frame *frame,
    const struct vela_elements *elements, enum wl_output_transform transform);
static bool try_scanout(struct vela_output_frame *frame, const struct vela_element *e, struct wlr_output_state *state);
static void update_feedback(struct vela_output_frame *frame, const struct vela_element *candidate);

// Damage and animations can keep producing frames during an outage.
// Count every failed frame, but report each distinct step once per wake.
enum wake_step {
    WAKE_SWAPCHAIN_FAILED,
    WAKE_ACQUIRE_FAILED,
    WAKE_ACQUIRED,
    WAKE_BEGIN_FAILED,
    WAKE_SUBMIT_FAILED,
    WAKE_SUBMITTED,
    WAKE_COMMIT_FAILED,
};

static void note_wake_step(struct vela_output *output, enum wake_step step)
{
    static const char *const messages[] = {
        [WAKE_SWAPCHAIN_FAILED] = "failed to configure swapchain",
        [WAKE_ACQUIRE_FAILED] = "failed to acquire buffer",
        [WAKE_ACQUIRED] = "acquired buffer",
        [WAKE_BEGIN_FAILED] = "failed to begin Vulkan pass",
        [WAKE_SUBMIT_FAILED] = "Vulkan pass submit failed",
        [WAKE_SUBMITTED] = "Vulkan pass submitted",
        [WAKE_COMMIT_FAILED] = "not committed",
    };
    bool failed = step != WAKE_ACQUIRED && step != WAKE_SUBMITTED;
    if (failed && output->wake_failures < UINT_MAX) ++output->wake_failures;
    unsigned bit = 1u << step;
    if (output->wake_reported & bit) return;
    output->wake_reported |= bit;
    wlr_log(failed ? WLR_ERROR : WLR_INFO, "%s: wake frame %s (last seq=%u)", output->wlr->name, messages[step],
        output->wlr->commit_seq);
}

bool vela_output_frame_render(struct vela_output_frame *frame, double lx, double ly, struct wlr_output_state *pending)
{
    struct wlr_output *output = frame->output;
    struct vela_scene *scene = frame->scene;
    frame->commit_failed = false;
    if (!output->enabled) {
        return false;
    }
    // The frame's size and scale: the new ones, if the commit changes mode.
    int width = output->width;
    int height = output->height;
    float scale = output->scale;
    enum wl_output_transform transform = output->transform;
    if (pending && (pending->committed & WLR_OUTPUT_STATE_MODE)) {
        if (pending->mode_type == WLR_OUTPUT_STATE_MODE_FIXED && pending->mode) {
            width = pending->mode->width;
            height = pending->mode->height;
        } else {
            width = pending->custom_mode.width;
            height = pending->custom_mode.height;
        }
    }
    if (pending && (pending->committed & WLR_OUTPUT_STATE_SCALE)) {
        scale = pending->scale;
    }
    if (pending && (pending->committed & WLR_OUTPUT_STATE_TRANSFORM)) {
        transform = pending->transform;
    }
    if (transform & WL_OUTPUT_TRANSFORM_90) {
        int swap = width;
        width = height;
        height = swap;
    }
    const struct wlr_box whole = { 0, 0, width, height };
    // Uploads spread over several frames take their next pieces before the
    // scene is flattened, so it sees an image switched now (in its content).
    struct vela_upload_progress uploads = vela_renderer_continue_uploads(frame->renderer);
    if (uploads.completed) {
        // Other outputs may show the texture: they draw it again too.
        struct vela_output_frame *other;
        wl_list_for_each (other, &scene->frames, link) {
            vela_output_schedule_frame(other->owner);
        }
    } else if (uploads.pending) {
        vela_output_schedule_frame(frame->owner);
    }
    // Even a 90 -> 270 change with identical dimensions invalidates buffer-age
    // history: the old buffers contain pixels in a different orientation.
    if (width != frame->width || height != frame->height || scale != frame->scale
        || transform != frame->transform) {
        wlr_damage_ring_finish(&frame->ring);
        wlr_damage_ring_init(&frame->ring);
        frame->width = width;
        frame->height = height;
        frame->scale = scale;
        frame->transform = transform;
        vela_region_clear(&frame->scene_damage);
        union_box(&frame->scene_damage, &whole);
    }

    // 1. The flattened scene, in this output's pixels (with the magnifier: the
    //    zoomed area), without what is covered.
    bool magnified = frame->zoom > 1.0;
    const struct vela_build_params params = {
        .origin_x = magnified ? frame->zoom_x : lx,
        .origin_y = magnified ? frame->zoom_y : ly,
        .scale = scale * (magnified ? frame->zoom : 1.0),
        .bounds = whole,
    };
    vela_build_elements(scene, &scene->root->node, &params, &frame->current);
    cull_occluded(&frame->current);

    // 2. The damage compared with the previous frame; from here on this
    //    frame's elements are in frame->last.
    diff_with_last(frame);
    const struct vela_elements *elements = &frame->last;
    expand_damage_for_blur(elements, &frame->scene_damage);
    // Diagnostics: VELA_DEBUG_DAMAGE=1 redraws everything on every frame.
    if (vela_env_one("VELA_DEBUG_DAMAGE")
        && (vela_region_not_empty(&frame->scene_damage) || vela_wlr_region_not_empty(&frame->ring.current))) {
        wlr_damage_ring_finish(&frame->ring);
        wlr_damage_ring_init(&frame->ring);
        union_box(&frame->scene_damage, &whole);
    }
    update_surfaces(frame, elements);

    // Each check covers only the failures since the previous one.
    unsigned long checked_failures = check_damage_before_drawing(frame, &whole);

    // Color: filters, and night light when the monitor's gamma won't take it,
    // are applied while drawing (cursor included).
    prepare_night_light(frame);
    bool night_in_drawing = scene->night_active && !frame->night_in_gamma;
    bool filtered = scene->color_filtered || night_in_drawing;
    float filter[9] = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
    if (filtered) {
        const float *f = scene->color_filtered ? scene->color_filter : filter;
        float base[9];
        memcpy(base, f, sizeof(base));
        for (int row = 0; row < 3; ++row) {
            for (int column = 0; column < 3; ++column) {
                filter[row * 3 + column] = (night_in_drawing ? scene->night_gains[row] : 1.0f) * base[row * 3 + column];
            }
        }
    }
    if (filtered != frame->cursor_locked) {
        wlr_output_lock_software_cursors(output, filtered);
        frame->cursor_locked = filtered;
    }

    // A fullscreen app that can be shown as it is (not with the filter in
    // drawing).
    const struct vela_element *candidate = pending || filtered ? NULL : scanout_candidate(frame, elements, transform);
    update_feedback(frame, candidate);

    bool damaged = vela_region_not_empty(&frame->scene_damage) || vela_wlr_region_not_empty(&frame->ring.current)
        || frame->night_commit_pending;
    // While uploads wait for their pieces, frames go on (with nothing to
    // draw, one costs almost nothing), paced by the output like any other.
    if (!damaged && !output->needs_frame && !pending && !uploads.pending) {
        return false;
    }
    // A failed replacement commit must leave the last delivered state intact.
    // In particular, scanout and tearing are still active on the output.
    const struct vela_frame_delivered previous_delivery = frame->delivered;
    frame->delivered = (struct vela_frame_delivered) { 0, -1, false, false };

    // The commit's state: the caller's (mode change, drawn at once at the new
    // size) or one of ours.
    struct wlr_output_state own;
    wlr_output_state_init(&own);
    struct wlr_output_state *state = pending ? pending : &own;
    if (frame->night_commit_pending) {
        wlr_output_state_set_color_transform(state, frame->night_transform);
    }
    // A buffer is delivered even when only the hardware cursor moves (with
    // empty damage drawing costs almost nothing). With DRM a commit without a
    // buffer blocks: it would stop the compositor until this output's vblank,
    // and meanwhile the other outputs would miss theirs (with a 75 Hz next to
    // it, the 180 Hz dropped below 60 fps).

    // The protected modeset may still be showing black. Keep a failed
    // acquisition eligible for retry until a scene commit succeeds.
    const bool wake = frame->owner->wake_frame_pending;
    // Direct scanout: no drawing, the app's buffer goes on screen.
    if (candidate && try_scanout(frame, candidate, state)) {
        if (wake) vela_output_wake_frame_committed(frame->owner, true);
        // The client's own complete buffer is on screen; no region of ours
        // shaped it.
        frame->damage_unknown = false;
        frame->region_failures_seen = vela_region_failures;
        wlr_output_state_finish(&own);
        if (frame->night_commit_pending) {
            frame->night_gamma_committed = frame->night_transform != NULL;
            frame->night_clear_needed = false;
        }
        frame->night_commit_pending = false;
        // The output is up to date: the accumulated damage is no longer needed
        // (our buffers, instead, fell behind; see below).
        vela_wlr_region_clear(&frame->ring.current);
        vela_region_clear(&frame->scene_damage);
        if (!frame->scanout) {
            wlr_log(WLR_INFO, "%s: direct scanout on", output->name);
        }
        frame->scanout = true;
        frame->delivered.scanout = true;
        return true;
    }
    if (frame->scanout) {
        // Our swapchain is stale after scanout. Render a full replacement
        // but only report leaving scanout after a successful output commit.
        // On failure the damage remains pending for the next attempt.
        union_box(&frame->scene_damage, &whole);
    }

    if (!wlr_output_configure_primary_swapchain(output, state, &output->swapchain)) {
        frame->commit_failed = wake;
        if (wake) note_wake_step(frame->owner, WAKE_SWAPCHAIN_FAILED);
        frame->delivered = previous_delivery;
        wlr_output_state_finish(&own);
        return false;
    }
    struct wlr_buffer *buffer = wlr_swapchain_acquire(output->swapchain);
    if (!buffer) {
        frame->commit_failed = wake;
        if (wake) note_wake_step(frame->owner, WAKE_ACQUIRE_FAILED);
        frame->delivered = previous_delivery;
        wlr_output_state_finish(&own);
        return false;
    }

    if (wake) note_wake_step(frame->owner, WAKE_ACQUIRED);
    // This frame's damage (for the backend) and that of the buffer we're about
    // to reuse (for the buffer age: what it lacks compared with now).
    struct vela_region frame_damage, buffer_damage;
    vela_region_init(&frame_damage);
    vela_region_init(&buffer_damage);
    enum wl_output_transform to_buffer = wlr_output_transform_invert(transform);
    // The ring requires buffer coordinates, including its full damage for a
    // newly acquired buffer. Never rotate that implicit full damage as though
    // it were upright: a rectangular portrait output would lose a strip.
    transform_region(&frame->scene_damage, to_buffer, width, height);
    struct vela_wlr_damage submitted;
    vela_region_ok(vela_wlr_damage_init(&submitted, &frame->scene_damage, buffer->width, buffer->height));
    wlr_damage_ring_add(&frame->ring, &submitted.region);
    vela_wlr_damage_finish(&submitted);
    vela_region_clear(&frame->scene_damage);
    vela_region_ok(vela_region_from_wlr(&frame_damage, &frame->ring.current));
    vela_region_ok(vela_region_rotate_buffer(&buffer_damage, &frame->ring, buffer));
    // Blur dependencies live in upright scene coordinates.
    transform_region(&buffer_damage, transform, buffer->width, buffer->height);
    expand_damage_for_blur(elements, &buffer_damage);
    transform_region(&buffer_damage, to_buffer, width, height);

    // The damage ring may contain rectangles outside the output (for example
    // when a window crosses a monitor edge). Only valid buffer coordinates
    // must reach the renderer and wlroots' screencopy path.
    vela_region_ok(vela_region_intersect_rect(&buffer_damage, &buffer_damage, 0, 0, buffer->width, buffer->height));
    vela_region_ok(vela_region_intersect_rect(&frame_damage, &frame_damage, 0, 0, buffer->width, buffer->height));
    // Convert both before drawing. A broader cursor clip on its own could
    // blend a translucent cursor twice over the previous frame.
    struct vela_wlr_damage cursors;
    bool valid = vela_wlr_damage_init(&submitted, &frame_damage, buffer->width, buffer->height);
    valid &= vela_wlr_damage_init(&cursors, &buffer_damage, buffer->width, buffer->height);
    vela_region_ok(valid);

    // From here on a failure means this frame may show stale pixels.
    const unsigned long drawing_failures =
        check_damage_after_ring(frame, checked_failures, &frame_damage, &buffer_damage, buffer->width, buffer->height);

    if (drawing_failures != checked_failures) {
        vela_wlr_damage_finish(&submitted);
        vela_wlr_damage_finish(&cursors);
        vela_wlr_damage_init(&submitted, NULL, buffer->width, buffer->height);
        vela_wlr_damage_init(&cursors, NULL, buffer->width, buffer->height);
    }

    bool ok = false;
    bool color_commit_failed = false;
    struct vela_pass *pass = vela_renderer_begin_pass(frame->renderer, buffer);
    if (pass) {
        if (filtered) {
            vela_pass_set_color_filter(pass, filter);
        }
        // Black below everything (the desktop wallpaper usually covers it).
        const struct wlr_box all = { 0, 0, buffer->width, buffer->height };
        const struct wlr_render_color black = { 0.0f, 0.0f, 0.0f, 1.0f };
        vela_pass_add_rect(pass, &all, &black, &buffer_damage, false, NULL, 0.0f);
        vela_draw_elements(scene, pass, elements, &buffer_damage, transform, width, height);
        wlr_output_add_software_cursors_to_render_pass(output, vela_pass_wlr(pass), &cursors.region);
        vela_pass_set_damage(pass, &buffer_damage);
        vela_pass_measure(pass);
        struct vela_pass_result result;
        ok = vela_pass_submit(pass, &result);
        if (wake) note_wake_step(frame->owner, ok ? WAKE_SUBMITTED : WAKE_SUBMIT_FAILED);
        if (ok) {
            frame->delivered.point = result.point;
            frame->delivered.timing_slot = result.timing_slot;
            vela_add_release_points(scene, elements, frame->renderer, result.sync_point);
        }
    } else if (wake) {
        note_wake_step(frame->owner, WAKE_BEGIN_FAILED);
    }
    const bool submitted_pass = ok;
    // A failed clip can leave parts of a reused buffer showing the old
    // desktop. A future full redraw cannot undo an exposed DRM frame.
    if (ok && vela_region_failures != drawing_failures && frame->owner->drm_connector && frame->owner->server->locked) {
        ok = false;
    }
    if (ok) {
        wlr_output_state_set_buffer(state, buffer);
        vela_wlr_set_damage(state, &submitted, buffer->width, buffer->height);
        for (int i = 0; i < frame->visible_count; ++i) {
            struct wlr_surface *surface = frame->visible_surfaces[i];
            const struct vela_surface_state *info = vela_surface_state_get(surface);
            if (!info || info->pacing == output) {
                wlr_presentation_surface_textured_on_output(surface, output);
            }
        }
        // VELA_STATS=1: how long a commit with a new gamma LUT holds the
        // compositor (on amdgpu it waits for every output's flips).
        int64_t commit_start = frame->night_commit_pending ? vela_now_ns() : 0;
        // Deterministic fault injection for the GPU functional suite. The
        // opt-in marker is only honored on a headless test compositor.
        const char *fail_commit = getenv("VELA_TEST_FAIL_COMPOSE_COMMIT_FILE");
        if (wlr_output_is_headless(output) && vela_env_one("VELA_TEST_FAULTS")
            && fail_commit && *fail_commit && access(fail_commit, F_OK) == 0) {
            wlr_log(WLR_INFO, "%s: injected composed commit failure", output->name);
            ok = false;
        } else {
            if (vela_env_one("VELA_DEBUG_DMABUF")) {
                wlr_log(WLR_INFO, "DMABUF trace: before frame wlr_output_commit_state output=%s", output->name);
            }
            ok = wlr_output_commit_state(output, state);
            if (vela_env_one("VELA_DEBUG_DMABUF")) {
                wlr_log(WLR_INFO, "DMABUF trace: after frame wlr_output_commit_state output=%s ok=%d", output->name, ok);
            }
        }
        if (commit_start && vela_env_flag("VELA_STATS")) {
            wlr_log(WLR_INFO, "%s: commit with a gamma LUT: %.2f ms", output->name,
                (double)(vela_now_ns() - commit_start) / 1e6);
        }
        if (!ok && frame->night_commit_pending) {
            // A commit can fail for reasons unrelated to gamma. Try the same
            // buffer/mode without changing the color transform before deciding
            // that the LUT was rejected. Omitting the bit retains an old LUT.
            struct wlr_output_state no_color;
            wlr_output_state_init(&no_color);
            if (wlr_output_state_copy(&no_color, state)) {
                wlr_output_state_set_color_transform(&no_color, NULL);
                no_color.committed &= ~WLR_OUTPUT_STATE_COLOR_TRANSFORM;
                // A shader-tinted frame must never be delivered with an old
                // hardware LUT still installed: omitting a rejected NULL
                // clear would briefly apply both tints. In that case, test
                // the distinction without committing the unsafe buffer.
                bool would_double_tint = frame->night_gamma_committed
                    && frame->night_transform == NULL && night_in_drawing;
                if (!would_double_tint && wlr_output_commit_state(output, &no_color)) {
                    // This buffer did reach the output, but the requested LUT
                    // did not. Repaint with the shader and (if necessary)
                    // clear the previously installed LUT on the next frame.
                    ok = true;
                    color_commit_failed = true;
                    wlr_output_state_set_color_transform(state, NULL);
                    state->committed &= ~WLR_OUTPUT_STATE_COLOR_TRANSFORM;
                } else {
                    // If both commits fail, only blame gamma when testing
                    // isolates the color transform as the rejected change.
                    // A runtime failure despite valid tests is not proof.
                    color_commit_failed = !wlr_output_test_state(output, state)
                        && wlr_output_test_state(output, &no_color);
                }
            }
            wlr_output_state_finish(&no_color);
        }
    }
    if (wake) {
        if (ok) {
            vela_output_wake_frame_committed(frame->owner, false);
        } else if (submitted_pass) {
            note_wake_step(frame->owner, WAKE_COMMIT_FAILED);
        }
    }
    if (ok && frame->night_commit_pending && !color_commit_failed) {
        frame->night_gamma_committed = frame->night_transform != NULL;
        frame->night_clear_needed = false;
        frame->night_commit_pending = false;
    }
    wlr_buffer_unlock(buffer);
    wlr_output_state_finish(&own);
    if (ok && frame->scanout) {
        // The output only leaves direct scanout after a composed commit
        // succeeds (including a successful gamma-fallback retry).
        wlr_log(WLR_INFO, "%s: direct scanout off", output->name);
        frame->scanout = false;
        if (frame->tearing) {
            wlr_log(WLR_INFO, "%s: tearing off", output->name);
            frame->tearing = false;
        }
    }
    if (!ok) {
        // The frame didn't reach the output: its damage must be redrawn.
        frame->delivered = previous_delivery;
        frame->commit_failed = true;
        // The ring has already rotated. If drawing failed, also restore
        // the accumulated damage of this buffer, including a new buffer's
        // implicit full redraw. A failed commit alone kept those pixels.
        wlr_damage_ring_add(&frame->ring, submitted_pass ? &submitted.region : &cursors.region);
    }
    if (color_commit_failed) {
        // Also needed when the buffer-only retry succeeded: that success
        // does not mean the gamma LUT was applied.
        night_color_commit_failed(frame);
    }
    check_damage_after_drawing(frame, drawing_failures);
    vela_wlr_damage_finish(&cursors);
    vela_wlr_damage_finish(&submitted);
    vela_region_fini(&frame_damage);
    vela_region_fini(&buffer_damage);
    return ok;
}

// ---------------------------------------------------------- direct scanout --

// VELA_DEBUG_SCANOUT=1: why a fullscreen app doesn't go into scanout.
static void note_scanout_reason(struct vela_output_frame *frame, const char *reason)
{
    if (vela_env_one("VELA_DEBUG_SCANOUT") && reason != frame->scanout_reason) {
        wlr_log(WLR_INFO, "%s: no direct scanout: %s", frame->output->name, reason ? reason : "candidate again");
    }
    frame->scanout_reason = reason;
}

// Direct scanout (§5.3): a single opaque surface covers the output, 1:1, and
// its buffer goes on the primary plane without drawing anything.
static const struct vela_element *scanout_candidate(struct vela_output_frame *frame,
    const struct vela_elements *elements, enum wl_output_transform transform)
{
    // VELA_SCANOUT=0: always composite (diagnostics, comparisons).
    if (vela_env_off("VELA_SCANOUT")) {
        return NULL;
    }
    if (!frame->scene->allow_scanout) {
        note_scanout_reason(frame, "turned off in vela.conf (direct-scanout=no)");
        return NULL;
    }
    const char *reason = NULL;
    const struct vela_element *found = NULL;
    for (int i = 0; i < elements->count; ++i) {
        if (!elements->items[i].visible) {
            continue;
        }
        if (found) {
            reason = "something else is visible (panels, notifications, our own cursor)";
            found = NULL;
            break;
        }
        found = &elements->items[i];
    }
    if (found) {
        const struct vela_element *e = found;
        const struct wlr_box whole = { 0, 0, frame->width, frame->height };
        if (!e->surface || !e->texture) {
            reason = "not an app surface";
        } else if (e->shape_radius > 0.0f) {
            reason = "has rounded corners";
        } else if (e->opacity < 1.0f) {
            reason = "is translucent";
        } else if (!same_box(&e->box, &whole)) {
            reason = "doesn't cover the output exactly";
        } else if (e->transform != wlr_output_transform_invert(transform)) {
            reason = "is rotated relative to the output";
        } else if (e->linear) {
            reason = "is scaled (buffer size differs from the output)";
        } else {
            // Opaque: a format without alpha, or an opaque region declared
            // over everything.
            bool opaque = vela_texture_is_opaque(e->texture);
            if (!opaque) {
                struct vela_rect all = { 0, 0, e->surface->current.width, e->surface->current.height };
                struct vela_region declared = { 0 };
                opaque = vela_region_from_wlr(&declared, &e->surface->opaque_region)
                    && vela_region_contains_rectangle(&declared, &all) == VELA_REGION_IN;
                vela_region_fini(&declared);
            }
            if (!opaque) {
                reason = "has alpha and doesn't declare itself opaque";
            }
        }
        if (reason) {
            found = NULL;
        }
    }
    note_scanout_reason(frame, reason);
    return found;
}

static bool try_scanout(struct vela_output_frame *frame, const struct vela_element *e, struct wlr_output_state *state)
{
    struct wlr_output *output = frame->output;
    struct vela_scene *scene = frame->scene;
    if (!wlr_output_is_direct_scanout_allowed(output)) {
        note_scanout_reason(frame, "our own cursor, or a screen capture in progress");
        return false;
    }
    struct wlr_surface *surface = e->surface;
    struct wlr_client_buffer *client = surface->buffer;
    if (!client) {
        note_scanout_reason(frame, "no buffer");
        return false;
    }
    struct wlr_buffer *buffer = &client->base;
    if (client->source && client->source->n_locks > 0) {
        buffer = client->source;
    }
    struct wlr_dmabuf_attributes dmabuf;
    if (!wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
        // The output's plane reads only dmabufs.
        note_scanout_reason(frame, "the buffer isn't a dmabuf (shared memory)");
        return false;
    }
    if (e->src.x != 0.0 || e->src.y != 0.0 || e->src.width != (double)buffer->width
        || e->src.height != (double)buffer->height) {
        note_scanout_reason(frame, "the app shows only part of it"); // viewporter
        return false;
    }

    struct wlr_output_state attempt;
    wlr_output_state_init(&attempt);
    if (!wlr_output_state_copy(&attempt, state)) {
        return false;
    }
    wlr_output_state_set_buffer(&attempt, buffer);
    // Tearing: the app (a game) wants every frame on screen at once.
    bool tearing = scene->allow_tearing && scene->tearing_control
        && wlr_tearing_control_manager_v1_surface_hint_from_surface(scene->tearing_control, surface)
            == WP_TEARING_CONTROL_V1_PRESENTATION_HINT_ASYNC;
    attempt.tearing_page_flip = tearing;
    struct wlr_linux_drm_syncobj_surface_v1_state *sync = wlr_linux_drm_syncobj_v1_get_surface_state(surface);
    if (sync && sync->acquire_timeline) {
        if (!frame->scanout_timeline) {
            wlr_output_state_finish(&attempt);
            note_scanout_reason(frame, "the app uses explicit sync, which this output can't handle (headless)");
            return false;
        }
        wlr_output_state_set_wait_timeline(&attempt, sync->acquire_timeline, sync->acquire_point);
        wlr_output_state_set_signal_timeline(&attempt, frame->scanout_timeline, frame->scanout_point + 1);
    }
    bool ok = wlr_output_test_state(output, &attempt);
    if (!ok && !tearing) {
        note_scanout_reason(frame, "the monitor (or driver) doesn't accept the buffer on its plane");
    }
    if (!ok && tearing) {
        // The output (or driver) doesn't allow it: with the vblank, as always.
        tearing = false;
        attempt.tearing_page_flip = false;
        ok = wlr_output_test_state(output, &attempt);
    }
    if (ok) {
        const struct vela_surface_state *info = vela_surface_state_get(surface);
        if (!info || info->pacing == output) {
            wlr_presentation_surface_scanned_out_on_output(surface, output);
        }
        if (vela_env_one("VELA_DEBUG_DMABUF")) {
            wlr_log(WLR_INFO, "DMABUF trace: before scanout wlr_output_commit_state output=%s", output->name);
        }
        ok = wlr_output_commit_state(output, &attempt);
        if (vela_env_one("VELA_DEBUG_DMABUF")) {
            wlr_log(WLR_INFO, "DMABUF trace: after scanout wlr_output_commit_state output=%s ok=%d", output->name, ok);
        }
    }
    if (ok && tearing != frame->tearing) {
        wlr_log(WLR_INFO, "%s: tearing %s", output->name, tearing ? "on (the app asks for it)" : "off");
        frame->tearing = tearing;
    }
    frame->delivered.tearing = ok && tearing;
    if (ok && sync && sync->acquire_timeline) {
        // The backend signals the point when it stops showing the buffer.
        ++frame->scanout_point;
        wlr_linux_drm_syncobj_v1_state_add_release_point(sync, frame->scanout_timeline, frame->scanout_point,
            output->event_loop);
    }
    wlr_output_state_finish(&attempt);
    return ok;
}

// dmabuf feedback: the primary plane's formats to the app that is a scanout
// candidate, after a few confirming frames; then the normal ones again. Like
// wlr_scene: before changing the recommended formats we wait for a run of
// frames, because recreating buffers is costly.
static void update_feedback(struct vela_output_frame *frame, const struct vela_element *candidate)
{
    enum { DEBOUNCE_FRAMES = 30 };
    if (!frame->scene->linux_dmabuf) {
        return;
    }
    struct wlr_surface *target = candidate ? candidate->surface : NULL;
    if (target && target == frame->feedback_surface) {
        frame->feedback_debounce = DEBOUNCE_FRAMES;
        return;
    }
    if (target) {
        if (++frame->feedback_debounce < DEBOUNCE_FRAMES) {
            return;
        }
        if (frame->feedback_surface) {
            send_feedback(frame, frame->feedback_surface, false);
        }
        send_feedback(frame, target, true);
        frame->feedback_surface = target;
        frame->feedback_debounce = DEBOUNCE_FRAMES;
        return;
    }
    if (!frame->feedback_surface) {
        frame->feedback_debounce = 0;
        return;
    }
    // If the surface no longer covers the full output (un-fullscreened,
    // minimized, closed, workspace switched), revert scanout feedback
    // immediately rather than waiting for 30 frames on a static desktop.
    const struct vela_element *shown = last_element(frame, frame->feedback_surface);
    bool covers_output = shown && shown->box.x == 0 && shown->box.y == 0 && shown->box.width == frame->width
        && shown->box.height == frame->height;
    bool revert = !covers_output;
    if (!revert) {
        --frame->feedback_debounce;
        revert = frame->feedback_debounce <= 0;
    }
    if (revert) {
        send_feedback(frame, frame->feedback_surface, false);
        frame->feedback_surface = NULL;
        frame->feedback_debounce = 0;
    }
}

static void send_feedback(struct vela_output_frame *frame, struct wlr_surface *surface, bool scanout)
{
    if (!scanout) {
        wlr_linux_dmabuf_v1_set_surface_feedback(frame->scene->linux_dmabuf, surface, NULL);
        wlr_log(WLR_DEBUG, "%s: default dmabuf feedback to a surface", frame->output->name);
        return;
    }
    const struct wlr_linux_dmabuf_feedback_v1_init_options options = {
        .main_renderer = vela_renderer_wlr(frame->renderer),
        .scanout_primary_output = frame->output,
    };
    struct wlr_linux_dmabuf_feedback_v1 feedback = { 0 };
    if (!wlr_linux_dmabuf_feedback_v1_init_with_options(&feedback, &options)) {
        return; // the output doesn't say which formats the primary plane reads
    }
    wlr_linux_dmabuf_v1_set_surface_feedback(frame->scene->linux_dmabuf, surface, &feedback);
    wlr_linux_dmabuf_feedback_v1_finish(&feedback);
    wlr_log(WLR_DEBUG, "%s: dmabuf feedback with the scanout tranche to a surface", frame->output->name);
}

void vela_output_frame_send_frame_done(struct vela_output_frame *frame, const struct timespec *when)
{
    for (int i = 0; i < frame->visible_count; ++i) {
        struct wlr_surface *surface = frame->visible_surfaces[i];
        const struct vela_surface_state *state = vela_surface_state_get(surface);
        if (!state || state->pacing == frame->output) {
            wlr_surface_send_frame_done(surface, when);
        }
    }
}
