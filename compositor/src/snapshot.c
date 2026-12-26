// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

#include "snapshot.h"

#include "alloc/alloc.h"
#include "motion.h"
#include "render/renderer.h"
#include "scene/effects.h"
#include "scene/scene.h"
#include "scene/surface.h"
#include "server.h"
#include "util.h"
#include "view.h"
#include "workspace.h"

#include <math.h>
#include <stdlib.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_output.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

// A piece of the snapshot: a copy of a buffer or of a rectangle.
struct piece {
    struct vela_node *node; // vela_buffer_node or vela_rect_node
    double x, y; // relative to the frame's center
    double width, height;
    struct wlr_fbox crop; // an image's crop (scene.h), if it has one
};

struct vela_snapshot {
    struct vela_tree *tree;
    struct wlr_box frame;
    struct piece *pieces;
    int count;
    int capacity;
    int surfaces; // of them, the app's surfaces
    struct vela_shape shape; // the window's (corners, shadow), scaled with it
};

static void add_piece(struct vela_snapshot *snapshot, struct vela_node *node, double x, double y, double width,
    double height)
{
    snapshot->pieces = vela_grow(snapshot->pieces, &snapshot->capacity, snapshot->count + 1, sizeof(struct piece));
    snapshot->pieces[snapshot->count++] = (struct piece) { node, x, y, width, height };
}

// The surfaces of a surface node, copied as frozen buffers.
struct surface_copy {
    struct vela_snapshot *snapshot;
    struct wlr_surface *root;
    double lx, ly; // where the node is, minus the frame's center
    double density; // surface coordinates per logical unit (scene/surface.h)
};

static void add_surface_copy(struct wlr_surface *surface, int sx, int sy, void *data)
{
    struct surface_copy *context = data;
    // The surface's buffer (already uploaded to a texture): locked by the
    // node, it stays valid whatever the app does.
    struct wlr_client_buffer *buffer = surface->buffer;
    if (!buffer || !buffer->texture) {
        return;
    }
    struct wlr_fbox src = { 0 };
    wlr_surface_get_buffer_source_box(surface, &src);
    double width = surface->current.width / context->density;
    double height = surface->current.height / context->density;
    struct vela_buffer_node *copy = vela_buffer_node_create(context->snapshot->tree, &buffer->base, buffer->texture,
        &src, wlr_output_transform_invert(surface->current.transform), width, height);
    copy->surface_root = surface == context->root;
    add_piece(context->snapshot, &copy->node, context->lx + sx / context->density,
        context->ly + sy / context->density, width, height);
    ++context->snapshot->surfaces;
}

// For surfaces, whether nodes are enabled doesn't matter: on close the surface
// is already unmapped and with the window minimized the tree is off, but the
// buffers stay. A surface really hidden by the app has no buffer and stays
// out. The title bar (the compositor's rectangles and images) instead enters
// only with what is visible: no buttons that aren't highlighted, no bar when
// fullscreen (`hidden`: a disabled tree under the window).
static void collect(struct vela_snapshot *snapshot, struct vela_node *node, double lx, double ly, bool hidden)
{
    lx += node->x;
    ly += node->y;
    double cx = snapshot->frame.x + snapshot->frame.width / 2.0;
    double cy = snapshot->frame.y + snapshot->frame.height / 2.0;

    switch (node->type) {
    case VELA_NODE_TREE: {
        struct vela_tree *tree = (struct vela_tree *)node;
        struct vela_node *child;
        wl_list_for_each (child, &tree->children, link) {
            collect(snapshot, child, lx, ly, hidden || (child->type == VELA_NODE_TREE && !child->enabled));
        }
        return;
    }
    case VELA_NODE_RECT: {
        if (hidden || !node->enabled) {
            return;
        }
        const struct vela_rect_node *rect = (const struct vela_rect_node *)node;
        struct vela_rect_node *copy = vela_rect_node_create(snapshot->tree, rect->width, rect->height, &rect->color);
        add_piece(snapshot, &copy->node, lx - cx, ly - cy, rect->width, rect->height);
        return;
    }
    case VELA_NODE_BUFFER: {
        if (hidden || !node->enabled) {
            return;
        }
        const struct vela_buffer_node *image = (const struct vela_buffer_node *)node;
        struct vela_buffer_node *copy = vela_buffer_node_create(snapshot->tree, image->buffer, image->texture,
            &image->src, image->transform, image->width, image->height);
        add_piece(snapshot, &copy->node, lx - cx, ly - cy, image->width, image->height);
        if (image->cropped) {
            vela_buffer_node_set_crop(copy, &image->crop);
            snapshot->pieces[snapshot->count - 1].crop = image->crop;
        }
        return;
    }
    case VELA_NODE_SURFACE: {
        struct wlr_surface *root = ((struct vela_surface_node *)node)->surface;
        // A popup is flattened into this tree too, but never sizes the window.
        struct wlr_surface *content = node->parent && !node->parent->node.unclipped ? root : NULL;
        struct surface_copy context = { snapshot, content, lx - cx, ly - cy, vela_surface_density(root) };
        vela_for_each_surface(root, add_surface_copy, &context);
        return;
    }
    }
}

// Copies the buffers under `source`, even if it's disabled (as happens on
// close and when minimized). `frame` is the window's frame in global
// coordinates: transformations happen around its center.
static struct vela_snapshot *snapshot_create(struct vela_tree *parent, struct vela_node *source, struct wlr_box frame)
{
    struct vela_snapshot *snapshot = VELA_NEW(struct vela_snapshot);
    snapshot->tree = vela_tree_create(parent);
    snapshot->frame = frame;
    double lx = 0.0;
    double ly = 0.0;
    if (source->parent) {
        vela_node_coords(&source->parent->node, &lx, &ly);
    }
    collect(snapshot, source, lx, ly, false);
    // Keep the window's output restriction while its corners and shadow
    // follow it in the animation.
    if (source->type == VELA_NODE_TREE) {
        const struct vela_tree *tree = (const struct vela_tree *)source;
        snapshot->shape = tree->shape;
        snapshot->tree->output_box = tree->output_box;
    }
    if (source->parent == parent) {
        vela_node_place_above(&snapshot->tree->node, source);
    }
    wlr_log(WLR_DEBUG, "Snapshot: %d buffers", snapshot->count);
    return snapshot;
}

static void snapshot_destroy(struct vela_snapshot *snapshot)
{
    for (int i = 0; i < snapshot->count; ++i) {
        vela_node_destroy(snapshot->pieces[i].node);
    }
    free(snapshot->pieces);
    vela_node_destroy(&snapshot->tree->node);
    free(snapshot);
}

// Draws the snapshot with the frame's center at (cx, cy), scaled (in width and
// height, to maximize and restore), with corners of `radius` and faded.
static void snapshot_apply(struct vela_snapshot *snapshot, double cx, double cy, double scale_x, double scale_y,
    double radius, float opacity)
{
    for (int i = 0; i < snapshot->count; ++i) {
        const struct piece *piece = &snapshot->pieces[i];
        vela_node_set_position(piece->node, cx + piece->x * scale_x, cy + piece->y * scale_y);
        if (piece->node->type == VELA_NODE_RECT) {
            vela_rect_node_set_size((struct vela_rect_node *)piece->node, piece->width * scale_x,
                piece->height * scale_y);
        } else {
            struct vela_buffer_node *image = (struct vela_buffer_node *)piece->node;
            vela_buffer_node_set_size(image, piece->width * scale_x, piece->height * scale_y);
            if (image->cropped) {
                const struct wlr_fbox crop = { piece->crop.x * scale_x, piece->crop.y * scale_y,
                    piece->crop.width * scale_x, piece->crop.height * scale_y };
                vela_buffer_node_set_crop(image, &crop);
            }
        }
    }
    vela_node_set_opacity(&snapshot->tree->node, opacity);
    if (snapshot->shape.enabled) {
        struct vela_shape shape = snapshot->shape;
        shape.width = snapshot->frame.width * scale_x;
        shape.height = snapshot->frame.height * scale_y;
        shape.x = cx - shape.width / 2.0;
        shape.y = cy - shape.height / 2.0;
        shape.radius = radius;
        vela_tree_set_shape(snapshot->tree, &shape);
    }
}

// ------------------------------------------------------------ animations --

struct animation {
    struct wl_list link; // vela_server.snapshot_animations
    enum vela_snapshot_kind kind;
    struct vela_view *owner; // the window, while it exists (not for closing)
    bool sticky_close; // the window was pinned to all desktops when it closed
    struct vela_snapshot *snapshot;
    struct vela_tween tween;
    double from_x, from_y, to_x, to_y; // center
    double from_scale, to_scale;
    double from_scale_y, to_scale_y; // morph: the height scales on its own
    double from_radius, to_radius; // morph: the corners go to the new frame's
    float from_opacity, to_opacity;
    double opaque_until; // the part of the time before what goes out fades
    // Morph: the real window under the snapshot, stretched to the same place.
    double crossfade_x; // when the old image began to fade; < 0: not yet
    bool image_shown; // whether the old image takes part (vela_snapshot_morph)
    bool window_opaque; // then: the new image hides what is behind it
    bool from_shadow, from_active; // the old frame's shadow
    // Last presentation fraction applied to the shared scene. Repeated
    // clamped endpoints on consecutive output ticks cannot change a pixel.
    double last_sample_x;
    bool has_sample;
};

static double lerp(double a, double b, double t)
{
    return a + (b - a) * t;
}

static void animation_destroy(struct animation *animation)
{
    wl_list_remove(&animation->link);
    snapshot_destroy(animation->snapshot);
    free(animation);
}

void vela_snapshots_init(struct vela_server *server)
{
    wl_list_init(&server->snapshot_animations);
}

void vela_snapshots_finish(struct vela_server *server)
{
    struct animation *animation, *next;
    wl_list_for_each_safe (animation, next, &server->snapshot_animations, link) {
        animation_destroy(animation);
    }
}

// The end of a morph: the real window as it is.
static void show_window(struct vela_view *view)
{
    vela_node_set_opacity(&view->tree->node, 1.0f);
    vela_tree_set_stretch(view->tree, NULL);
}

static void cancel_animation(struct animation *animation)
{
    struct vela_view *owner = animation->owner;
    const enum vela_snapshot_kind kind = animation->kind;
    animation_destroy(animation);
    if (owner && kind == VELA_SNAPSHOT_MORPH) {
        show_window(owner);
    } else if (owner && kind == VELA_SNAPSHOT_RESTORE) {
        vela_view_finish_restore(owner); // hidden until now
    }
}

void vela_snapshot_cancel(struct vela_server *server, struct vela_view *view)
{
    struct animation *animation, *next;
    wl_list_for_each_safe (animation, next, &server->snapshot_animations, link) {
        if (animation->owner == view) {
            cancel_animation(animation);
        }
    }
}

void vela_snapshots_cancel_hidden(struct vela_server *server)
{
    struct animation *animation, *next;
    wl_list_for_each_safe(animation, next, &server->snapshot_animations, link)
    {
        // A close has no live owner. It started on the desktop we just
        // left, so only a window pinned to all desktops can keep fading.
        bool visible = animation->owner ? vela_view_on_current_workspace(animation->owner) : animation->sticky_close;
        if (!visible) {
            cancel_animation(animation);
        }
    }
}

static struct animation *animation_create(struct vela_view *view, enum vela_snapshot_kind kind, struct wlr_box frame)
{
    struct vela_tree *tree = view->tree;
    struct animation *animation = VELA_NEW(struct animation);
    animation->kind = kind;
    animation->owner = kind == VELA_SNAPSHOT_CLOSE ? NULL : view;
    animation->sticky_close = kind == VELA_SNAPSHOT_CLOSE && view->sticky;
    animation->snapshot = snapshot_create(tree->node.parent, &tree->node, frame);
    animation->from_x = frame.x + frame.width / 2.0;
    animation->from_y = frame.y + frame.height / 2.0;
    animation->to_x = animation->from_x;
    animation->to_y = animation->from_y;
    animation->from_scale = 1.0;
    animation->to_scale = 1.0;
    animation->from_scale_y = 1.0;
    animation->to_scale_y = 1.0;
    animation->from_opacity = 1.0f;
    animation->to_opacity = 0.0f;
    animation->crossfade_x = -1.0;
    return animation;
}

bool vela_snapshot_animate(struct vela_server *server, struct vela_view *view, enum vela_snapshot_kind kind)
{
    // A client can minimize or close after losing focus on a desktop
    // switch. A copy of its disabled tree would still draw here.
    if (!vela_view_on_current_workspace(view)) {
        return false;
    }
    struct wlr_box frame = vela_view_frame_box(view);
    if (frame.width <= 0 || frame.height <= 0) {
        return false;
    }
    vela_snapshot_cancel(server, view);
    if (kind == VELA_SNAPSHOT_MORPH) {
        return false; // vela_snapshot_morph
    }
    struct animation *a = animation_create(view, kind, frame);
    if (kind == VELA_SNAPSHOT_CLOSE) {
        vela_tween_start(&a->tween, "close", vela_motion_ms(VELA_WINDOW_CLOSE_MS), &vela_decelerate);
        a->to_scale = vela_motion_effects() ? VELA_WINDOW_CLOSE_SCALE : 1.0;
    } else {
        vela_tween_start(&a->tween, kind == VELA_SNAPSHOT_RESTORE ? "restore" : "minimize",
            vela_motion_ms(VELA_WINDOW_MINIMIZE_MS), &vela_decelerate);
        // Without animation effects it fades where it is.
        if (vela_motion_effects()) {
            struct wlr_box target = vela_view_minimize_target(view);
            a->to_x = target.x + target.width / 2.0;
            a->to_y = target.y + target.height / 2.0;
            a->to_scale = VELA_WINDOW_MINIMIZE_SCALE;
            a->opaque_until = VELA_WINDOW_MINIMIZE_OPAQUE;
        }
        if (kind == VELA_SNAPSHOT_RESTORE) {
            // The same flight, reversed.
            double x = a->from_x, y = a->from_y, scale = a->from_scale;
            float opacity = a->from_opacity;
            a->from_x = a->to_x;
            a->from_y = a->to_y;
            a->from_scale = a->to_scale;
            a->from_opacity = a->to_opacity;
            a->to_x = x;
            a->to_y = y;
            a->to_scale = scale;
            a->to_opacity = opacity;
        }
    }
    a->from_scale_y = a->from_scale;
    a->to_scale_y = a->to_scale;
    snapshot_apply(a->snapshot, a->from_x, a->from_y, a->from_scale, a->from_scale,
        a->snapshot->shape.radius * a->from_scale, a->from_opacity);
    wl_list_insert(server->snapshot_animations.prev, &a->link);
    vela_server_schedule_frames(server);
    return true;
}

static struct wlr_fbox to_fbox(struct wlr_box box)
{
    return (struct wlr_fbox) { box.x, box.y, box.width, box.height };
}

// The area an app declares opaque, or draws with an opaque buffer, relative to
// the root surface.
static void add_opaque_area(struct wlr_surface *surface, int sx, int sy, void *data)
{
    pixman_region32_t *area = data;
    if (surface->buffer && surface->buffer->texture && vela_texture_is_opaque(surface->buffer->texture)) {
        vela_region_ok(pixman_region32_union_rect(
            area, area, sx, sy, (unsigned)surface->current.width, (unsigned)surface->current.height));
        return;
    }
    pixman_region32_t own;
    pixman_region32_init(&own);
    vela_region_ok(pixman_region32_copy(&own, &surface->opaque_region));
    pixman_region32_translate(&own, sx, sy);
    vela_region_ok(pixman_region32_union(area, area, &own));
    pixman_region32_fini(&own);
}

// Whether the app's image hides what is behind the window (its corners aside,
// which many apps round). See-through terminals and glass windows don't.
static bool image_opaque(const struct vela_view *view)
{
    enum { CORNER = 24 };
    if (!view->surface_node) {
        return false;
    }
    struct wlr_surface *root = view->surface_node->surface;
    const struct wlr_box frame = vela_view_geometry(view);
    const int bar = vela_view_title_bar_height(view);
    const double density = vela_surface_density(root);
    const pixman_box32_t inside = {
        (int)ceil((frame.x + CORNER) * density),
        (int)ceil((frame.y + bar + CORNER) * density),
        (int)floor((frame.x + frame.width - CORNER) * density),
        (int)floor((frame.y + frame.height - CORNER) * density),
    };
    if (inside.x2 <= inside.x1 || inside.y2 <= inside.y1) {
        return false;
    }
    pixman_region32_t area;
    pixman_region32_init(&area);
    vela_for_each_surface(root, add_opaque_area, &area);
    bool opaque = pixman_region32_contains_rectangle(&area, &inside) == PIXMAN_REGION_IN;
    pixman_region32_fini(&area);
    return opaque;
}

static void morph_towards(struct animation *a, struct wlr_box to)
{
    const struct wlr_box *from = &a->snapshot->frame;
    a->to_x = to.x + to.width / 2.0;
    a->to_y = to.y + to.height / 2.0;
    a->to_scale = (double)to.width / from->width;
    a->to_scale_y = (double)to.height / from->height;
}

// Heads for another frame from what is on screen, the motion at `p`.
static void morph_retarget(struct animation *a, struct wlr_box to, double p)
{
    const double x = a->to_x, y = a->to_y, scale_x = a->to_scale, scale_y = a->to_scale_y;
    morph_towards(a, to);
    // The start that puts the window where it is now, on the way to `to`. Near
    // the end there is no way left to bend: the start would be so far off that
    // an output a frame behind would show the window elsewhere.
    p = fmin(p, 0.95);
    const double rest = p / (1.0 - p);
    a->from_x += (x - a->to_x) * rest;
    a->from_y += (y - a->to_y) * rest;
    a->from_scale += (scale_x - a->to_scale) * rest;
    a->from_scale_y += (scale_y - a->to_scale_y) * rest;
}

// Whether the real window shows what the app drew for its new frame, after a
// fraction `x` of the time. Many apps answer with an image of the old size and
// redraw later: only after a while does that mean that they keep it.
static bool morph_redrawn(const struct animation *a, struct wlr_box frame, double x)
{
    const struct wlr_box *old = &a->snapshot->frame;
    const bool resized = frame.width != old->width || frame.height != old->height;
    const bool same_size =
        fabs(old->width * a->to_scale - old->width) < 1.0 && fabs(old->height * a->to_scale_y - old->height) < 1.0;
    return !a->owner->size_pending && vela_view_image_fits(a->owner)
        && (resized || same_size || x >= VELA_WINDOW_MAXIMIZE_KEPT);
}

// The morph after a fraction `x` of its time, the motion at `p`. The window
// and its old image cover each other exactly, so there is one window on
// screen, whose content changes on the way.
static void apply_morph(struct animation *a, double x, double p)
{
    struct vela_view *view = a->owner;
    const struct wlr_box frame = vela_view_frame_box(view);
    const bool fits = vela_view_image_fits(view);
    const bool redrawn = morph_redrawn(a, frame, x);
    if (redrawn) {
        // Where the window really is: an app can take another size than the
        // one asked (a terminal's whole cells).
        morph_retarget(a, frame, p);
        // So with its corners: only now does an app that draws its own shadow,
        // but not while maximized, show it, and it isn't clipped.
        a->to_radius = view->tree->shape.enabled ? view->tree->shape.radius : 0.0;
    }
    // An app slower than that is stretched as it is: its old image over
    // itself, and the new one when it comes.
    const double latest = 1.0 - VELA_WINDOW_MAXIMIZE_CROSSFADE;
    if (a->crossfade_x < 0.0 && (redrawn || (fits && x >= latest))) {
        a->crossfade_x = fmin(x, latest);
        a->window_opaque = image_opaque(view);
    }
    const bool fading = a->crossfade_x >= 0.0;
    const double crossfade =
        fading ? vela_clampd((x - a->crossfade_x) / VELA_WINDOW_MAXIMIZE_CROSSFADE, 0.0, 1.0) : 0.0;
    // Until the app redraws, the stretched window is its own old image, and an
    // image over it would only darken a see-through one. Except on X11, whose
    // frame has already changed around the old image.
    const bool image = a->image_shown && (fading || !fits);
    // Never quite opaque: a window entirely covered gets no frame callbacks,
    // and an app that waits for one wouldn't redraw (scene/surface.h). For the
    // same reason the window is never quite transparent.
    const double image_opacity = image ? fmin(1.0 - crossfade, 0.99) : 0.0;
    const double window_opacity = !image || !fading || a->window_opaque ? 1.0 : fmax(crossfade, 0.01);

    const double scale_x = lerp(a->from_scale, a->to_scale, p);
    const double scale_y = lerp(a->from_scale_y, a->to_scale_y, p);
    const double cx = lerp(a->from_x, a->to_x, p);
    const double cy = lerp(a->from_y, a->to_y, p);
    const double radius = lerp(a->from_radius, a->to_radius, p);
    const double width = a->snapshot->frame.width * scale_x;
    const double height = a->snapshot->frame.height * scale_y;
    snapshot_apply(a->snapshot, cx, cy, scale_x, scale_y, radius, (float)image_opacity);

    // One shadow as well: the old frame's goes with the old image, the new
    // one's comes with the new. Without an image the window has both.
    const struct vela_shape *shape = &view->tree->shape;
    const bool to_shadow = shape->enabled && shape->shadow;
    const double old_shadow = !image && a->from_shadow ? 1.0 - crossfade : 0.0;
    const double new_shadow = to_shadow ? crossfade / window_opacity : 0.0;
    const struct vela_stretch stretch = {
        .enabled = frame.width > 0 && frame.height > 0,
        .from = to_fbox(frame),
        .to = { cx - width / 2.0, cy - height / 2.0, width, height },
        .radius = radius,
        .shadow = (float)(old_shadow + new_shadow),
        .active = new_shadow > 0.0 ? shape->active : a->from_active,
    };
    vela_tree_set_stretch(view->tree, &stretch);
    vela_node_set_opacity(&view->tree->node, (float)window_opacity);
    if (vela_motion_logger) {
        wlr_log(WLR_INFO, "animation: morph #%u geometry %.3f %.3f %.4f %.4f opacity %.3f pieces %d surfaces %d",
            a->tween.serial, cx, cy, scale_x, scale_y, image_opacity, a->snapshot->count, a->snapshot->surfaces);
        wlr_log(WLR_INFO, "animation: morph #%u window %.3f %.3f %.3f %.3f opacity %.3f crossfade %.3f%s",
            a->tween.serial, stretch.to.x, stretch.to.y, width, height, window_opacity, crossfade,
            redrawn ? " redrawn" : "");
        if (a->snapshot->shape.enabled) {
            wlr_log(WLR_INFO, "animation: morph #%u radius %.3f", a->tween.serial, radius);
        }
    }
}

bool vela_snapshot_morph(struct vela_server *server, struct vela_view *view, struct wlr_box to, double to_radius)
{
    struct wlr_box from = vela_view_frame_box(view);
    if (from.width <= 0 || from.height <= 0 || to.width <= 0 || to.height <= 0) {
        return false;
    }
    // Turning back halfway starts from what is on screen, not from the frame
    // the window was going to.
    const struct vela_stretch running = view->tree->stretch;
    const struct wlr_fbox shown = running.enabled ? running.to : to_fbox(from);
    vela_snapshot_cancel(server, view);
    if (!vela_motion_effects()) {
        return false; // the window takes its new frame at once
    }
    struct animation *a = animation_create(view, VELA_SNAPSHOT_MORPH, from);
    vela_tween_start(&a->tween, "morph", vela_motion_ms(VELA_WINDOW_MAXIMIZE_MS), &vela_decelerate);
    a->from_x = shown.x + shown.width / 2.0;
    a->from_y = shown.y + shown.height / 2.0;
    a->from_scale = shown.width / from.width;
    a->from_scale_y = shown.height / from.height;
    morph_towards(a, to);
    // A window without corners (maximized) gets a shape too, with none: they
    // grow during the morph.
    struct vela_shape *shape = &a->snapshot->shape;
    a->from_radius = running.enabled ? running.radius : shape->enabled ? shape->radius : 0.0;
    a->to_radius = to_radius;
    // An image the app had not finished (X11, turning back at once) shows the
    // wrong size. Over a blurred window it would hide the blur, which images
    // don't have: there the content changes at once, inside the same motion.
    a->image_shown =
        vela_view_image_fits(view) && !(view->surface_node && vela_blur_region(view->surface_node->surface));
    a->from_shadow = shape->enabled && shape->shadow;
    a->from_active = shape->active;
    shape->enabled = shape->enabled || to_radius > 0.0;
    // The caller changes the window's state next, and the first frame shows
    // both (apply_morph): until then the image waits, unseen.
    snapshot_apply(a->snapshot, a->from_x, a->from_y, a->from_scale, a->from_scale_y, a->from_radius, 0.0f);
    wl_list_insert(server->snapshot_animations.prev, &a->link);
    vela_server_schedule_frames(server);
    return true;
}

bool vela_snapshots_tick(struct vela_server *server, double now_ms, double wall_ms)
{
    struct animation *a, *next;
    wl_list_for_each_safe (a, next, &server->snapshot_animations, link) {
        // An already-expired animation must be retired before sampling the
        // next output's predicted presentation time. Sampling first adds a
        // redundant terminal (x=1) frame after the wall clock has reached the
        // end, which can exceed the 180 Hz restore frame budget.
        if (vela_tween_retired(&a->tween, wall_ms)) {
            struct vela_view *owner = a->owner;
            bool restored = a->kind == VELA_SNAPSHOT_RESTORE;
            if (a->kind == VELA_SNAPSHOT_MORPH) {
                show_window(owner);
                if (vela_motion_logger) {
                    const struct vela_shape *shape = &owner->tree->shape;
                    wlr_log(WLR_INFO, "animation: morph #%u window radius %.3f", a->tween.serial,
                        shape->enabled ? shape->radius : 0.0);
                }
            }
            animation_destroy(a);
            if (restored && owner) {
                vela_view_finish_restore(owner);
            }
            continue;
        }
        // The 75 Hz and 180 Hz outputs have independent presentation
        // clocks. Their predicted times can straddle the first tick, causing
        // several consecutive x=0 samples on the faster output; NVIDIA also
        // predicts beyond x=1 before the wall clock permits retirement.
        // Those repeats redraw no different animation state and must not
        // count as extra sampled frames. Still resample on *any* change,
        // including when a different output's earlier timestamp moves x
        // backwards, to preserve per-output predicted-presentation accuracy.
        double fraction = a->tween.start_ms < 0.0 ? 0.0
            : a->tween.duration_ms > 0.0
                ? vela_clampd((now_ms - a->tween.start_ms) / a->tween.duration_ms, 0.0, 1.0)
                : 1.0;
        // A morph's window can still change size at its end.
        if (a->kind != VELA_SNAPSHOT_MORPH && a->has_sample && (fraction == 0.0 || fraction == 1.0)
            && fraction == a->last_sample_x) {
            continue;
        }
        double p = vela_tween_progress(&a->tween, now_ms);
        a->last_sample_x = fraction;
        a->has_sample = true;
        if (a->kind == VELA_SNAPSHOT_MORPH) {
            apply_morph(a, fraction, p);
            continue;
        }
        // What comes in is readable at once, its opacity ahead of its motion.
        // What goes out fades with time, or it would be gone long before it
        // arrives.
        double fade = a->kind == VELA_SNAPSHOT_RESTORE
            ? fmin(1.0, p * 1.4)
            : vela_clampd((fraction - a->opaque_until) / (1.0 - a->opaque_until), 0.0, 1.0);
        double scale_x = lerp(a->from_scale, a->to_scale, p);
        double scale_y = lerp(a->from_scale_y, a->to_scale_y, p);
        // A window closing or flying to the taskbar is an image of itself, its
        // corners scaled with it.
        double radius = a->snapshot->shape.radius * fmin(scale_x, scale_y);
        double x = lerp(a->from_x, a->to_x, p);
        double y = lerp(a->from_y, a->to_y, p);
        float opacity = (float)lerp(a->from_opacity, a->to_opacity, fade);
        snapshot_apply(a->snapshot, x, y, scale_x, scale_y, radius, opacity);
        if (vela_motion_logger) {
            // The snapshot's center and scale, and how many images it has
            // (of them, the app's surfaces).
            wlr_log(WLR_INFO, "animation: %s #%u geometry %.3f %.3f %.4f %.4f opacity %.3f pieces %d surfaces %d",
                a->tween.name, a->tween.serial, x, y, scale_x, scale_y, opacity, a->snapshot->count,
                a->snapshot->surfaces);
            if (a->snapshot->shape.enabled) {
                wlr_log(WLR_INFO, "animation: %s #%u radius %.3f", a->tween.name, a->tween.serial, radius);
            }
        }
    }
    return !wl_list_empty(&server->snapshot_animations);
}
