// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// A drawing on a buffer: quads are collected (textures, solid colors, shadows,
// blurs), then vela_pass_submit records a single command buffer and submits it
// to the GPU, with implicit sync toward whoever uses the same buffers (kernel,
// apps, host compositor) and explicit sync with the apps that ask for it. To
// wlroots it's also a wlr_render_pass.

#include "render/render.h"

#include "alloc/alloc.h"
#include "color.h"
#include "region_wlr.h"
#include "util.h"

#include <drm_fourcc.h>
#include <inttypes.h>
#include <linux/dma-buf.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/util/log.h>

// A quad ready for the GPU: one piece per clip rectangle.
struct draw {
    enum vela_pipeline_kind kind;
    bool blend;
    bool linear;
    bool exact_xrgb; // a private, untransformed XRGB8888 texture at 1:1
    struct vela_texture *texture; // NULL: rectangle or shadow
    struct vela_quad_push push;
    VkRect2D scissor;
    int blur_op; // before drawing it, the blur blur_ops[blur_op]; -1: none
};

// A blur to compute: the output zone to read.
struct blur_op {
    struct wlr_box source;
    float strength;
};

// A point on an app's timeline to wait for before reading its buffer (explicit
// sync). The timeline reference is ours.
struct sync_wait {
    struct vela_texture *texture;
    struct wlr_drm_syncobj_timeline *timeline;
    uint64_t point;
};

// A pass belongs to its renderer for as long as the renderer lives: open
// (renderer->passes_open, from vela_renderer_begin_pass to vela_pass_submit)
// or ready for the next drawing (renderer->passes_free). Its arrays keep their
// capacity from one drawing to the next, so drawing allocates nothing once
// they are large enough (docs/memory-allocation-policy.md, point 7).
struct vela_pass {
    struct wlr_render_pass base; // first member: wlr_render_pass* <-> vela_pass*
    struct wl_list link; // renderer->passes_open or renderer->passes_free
    struct vela_renderer *renderer;
    struct vela_target *target;
    struct wlr_buffer *buffer; // locked while the pass is open
    const struct vela_region *damage; // borrowed through submission

    struct draw *draws;
    int draw_count, draw_capacity;
    struct wlr_box *covered; // Lavapipe only, one guaranteed opaque interior per draw
    int covered_capacity;
    bool clip_failed;
    struct blur_op *blur_ops;
    int blur_count, blur_capacity;
    struct sync_wait *waits;
    int wait_count, wait_capacity;

    // The submission's own arrays, filled again by every vela_pass_submit:
    // the imported textures, their ownership barriers (the target's first)
    // and the sync_files to wait for.
    struct vela_texture **foreign;
    int foreign_count, foreign_capacity;
    VkImageMemoryBarrier2 *acquire, *release;
    int acquire_capacity, release_capacity;
    int *wait_fds;
    int wait_fd_capacity;

    struct wlr_drm_syncobj_timeline *signal_timeline; // our reference
    uint64_t signal_point;
    int timing_slot;
    bool filtered;
    float filter[12];
};

static const struct wlr_render_pass_impl pass_impl;

// The wl_output_transform matrices (as in wlroots), rows [a b; d e]: the
// texture rotated/flipped in the unit square.
struct rotation {
    float a, b, d, e;
};

static struct rotation rotation_of(enum wl_output_transform transform)
{
    switch (transform) {
    case WL_OUTPUT_TRANSFORM_NORMAL: return (struct rotation) { 1, 0, 0, 1 };
    case WL_OUTPUT_TRANSFORM_90: return (struct rotation) { 0, 1, -1, 0 };
    case WL_OUTPUT_TRANSFORM_180: return (struct rotation) { -1, 0, 0, -1 };
    case WL_OUTPUT_TRANSFORM_270: return (struct rotation) { 0, -1, 1, 0 };
    case WL_OUTPUT_TRANSFORM_FLIPPED: return (struct rotation) { -1, 0, 0, 1 };
    case WL_OUTPUT_TRANSFORM_FLIPPED_90: return (struct rotation) { 0, 1, 1, 0 };
    case WL_OUTPUT_TRANSFORM_FLIPPED_180: return (struct rotation) { 1, 0, 0, -1 };
    case WL_OUTPUT_TRANSFORM_FLIPPED_270: return (struct rotation) { 0, -1, -1, 0 };
    }
    return (struct rotation) { 1, 0, 0, 1 };
}

// From premultiplied sRGB (as wlroots) to premultiplied linear.
static void linear_color(const struct wlr_render_color *color, float min_alpha, float out[4])
{
    float a = vela_clampf(color->a, min_alpha, 1.0f);
    const float channels[3] = { color->r, color->g, color->b };
    for (int i = 0; i < 3; ++i) {
        float straight = a > 0.0f ? vela_clampf(channels[i] / a, 0.0f, 1.0f) : 0.0f;
        out[i] = vela_srgb_to_linear(straight) * a;
    }
    out[3] = a;
}

static void set_box(float out[4], const struct wlr_box *box)
{
    out[0] = (float)box->x;
    out[1] = (float)box->y;
    out[2] = (float)box->width;
    out[3] = (float)box->height;
}

// ---------------------------------------------------------------- creation --

struct vela_pass *vela_renderer_begin_pass(struct vela_renderer *renderer, struct wlr_buffer *buffer)
{
    struct vela_target *target = vela_renderer_target(renderer, buffer);
    if (!target) {
        return NULL;
    }
    struct vela_pass *pass;
    if (!wl_list_empty(&renderer->passes_free)) {
        pass = wl_container_of(renderer->passes_free.next, pass, link);
        wl_list_remove(&pass->link);
        --renderer->passes_free_count;
    } else {
        pass = VELA_NEW(struct vela_pass);
    }
    // A pass from the list was emptied by pass_release: no count, no
    // reference, only the arrays' capacity.
    wl_list_insert(&renderer->passes_open, &pass->link);
    wlr_render_pass_init(&pass->base, &pass_impl);
    pass->renderer = renderer;
    pass->target = target;
    pass->buffer = wlr_buffer_lock(buffer);
    pass->timing_slot = -1;
    return pass;
}

// An array whose capacity went beyond VELA_PASS_KEEP_BYTES in one unusual
// drawing is given back instead of being kept for good.
static void trim(void **items, int *capacity, size_t size)
{
    if (*items && (size_t)*capacity > VELA_PASS_KEEP_BYTES / size) {
        free(*items);
        *items = NULL;
        *capacity = 0;
    }
}

// Drops what the pass holds (the buffer lock and the timeline references) and
// forgets the drawing; the arrays stay, with their capacity.
static void pass_empty(struct vela_pass *pass)
{
    for (int i = 0; i < pass->wait_count; ++i) {
        wlr_drm_syncobj_timeline_unref(pass->waits[i].timeline);
    }
    if (pass->signal_timeline) {
        wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
    }
    if (pass->buffer) {
        wlr_buffer_unlock(pass->buffer);
    }
    pass->target = NULL;
    pass->buffer = NULL;
    pass->damage = NULL;
    pass->draw_count = 0;
    pass->clip_failed = false;
    pass->blur_count = 0;
    pass->wait_count = 0;
    pass->foreign_count = 0;
    pass->signal_timeline = NULL;
    pass->signal_point = 0;
    pass->timing_slot = -1;
    pass->filtered = false;
}

static void pass_destroy(struct vela_pass *pass)
{
    wl_list_remove(&pass->link);
    free(pass->draws);
    free(pass->covered);
    free(pass->blur_ops);
    free(pass->waits);
    free(pass->foreign);
    free(pass->acquire);
    free(pass->release);
    free(pass->wait_fds);
    free(pass);
}

// The end of every pass, submitted or not: back on the renderer's list, or
// freed when the list already holds VELA_PASS_FREE_MAX.
static void pass_release(struct vela_pass *pass)
{
    struct vela_renderer *renderer = pass->renderer;
    pass_empty(pass);
    if (renderer->passes_free_count >= VELA_PASS_FREE_MAX) {
        pass_destroy(pass);
        return;
    }
    trim((void **)&pass->draws, &pass->draw_capacity, sizeof(*pass->draws));
    trim((void **)&pass->covered, &pass->covered_capacity, sizeof(*pass->covered));
    trim((void **)&pass->blur_ops, &pass->blur_capacity, sizeof(*pass->blur_ops));
    trim((void **)&pass->waits, &pass->wait_capacity, sizeof(*pass->waits));
    trim((void **)&pass->foreign, &pass->foreign_capacity, sizeof(*pass->foreign));
    trim((void **)&pass->acquire, &pass->acquire_capacity, sizeof(*pass->acquire));
    trim((void **)&pass->release, &pass->release_capacity, sizeof(*pass->release));
    trim((void **)&pass->wait_fds, &pass->wait_fd_capacity, sizeof(*pass->wait_fds));
    wl_list_remove(&pass->link);
    wl_list_insert(&renderer->passes_free, &pass->link);
    ++renderer->passes_free_count;
}

void vela_renderer_destroy_passes(struct vela_renderer *renderer)
{
    struct vela_pass *pass, *tmp;
    wl_list_for_each_safe (pass, tmp, &renderer->passes_open, link) {
        // Every caller submits the pass it began before returning to the
        // event loop, so none should be open here. One that is would be
        // used after this, wherever it is: drop its references and free it
        // once, like the others.
        wlr_log(WLR_ERROR, "Renderer destroyed with a pass still open");
        pass_empty(pass);
        pass_destroy(pass);
    }
    wl_list_for_each_safe (pass, tmp, &renderer->passes_free, link) {
        pass_destroy(pass);
    }
    renderer->passes_free_count = 0;
}

struct wlr_render_pass *vela_pass_wlr(struct vela_pass *pass)
{
    return &pass->base;
}

void vela_pass_measure(struct vela_pass *pass)
{
    if (pass->timing_slot < 0) {
        pass->timing_slot = vela_renderer_timing_slot(pass->renderer);
    }
}

void vela_pass_signal_on_done(struct vela_pass *pass, struct wlr_drm_syncobj_timeline *timeline, uint64_t point)
{
    if (pass->signal_timeline) {
        wlr_drm_syncobj_timeline_unref(pass->signal_timeline);
    }
    pass->signal_timeline = wlr_drm_syncobj_timeline_ref(timeline);
    pass->signal_point = point;
}

void vela_pass_set_color_filter(struct vela_pass *pass, const float *matrix)
{
    pass->filtered = matrix != NULL;
    if (!matrix) {
        return;
    }
    for (int row = 0; row < 3; ++row) {
        for (int column = 0; column < 3; ++column) {
            pass->filter[row * 4 + column] = matrix[row * 3 + column];
        }
        pass->filter[row * 4 + 3] = 0.0f;
    }
}

// ---------------------------------------------------------------- quads --

// After clipping, adjacent bands can have identical spans. Keep a single
// row of draws for them. Return the start of the last nonempty band.
static int finish_band(struct vela_pass *pass, int previous, int start)
{
    int count = pass->draw_count - start;
    if (!count) return previous;
    if (start - previous != count) return start;
    struct draw *above = pass->draws + previous;
    const struct draw *here = pass->draws + start;
    if (above->scissor.offset.y + (int)above->scissor.extent.height != here->scissor.offset.y) return start;
    for (int i = 0; i < count; ++i) {
        if (above[i].scissor.offset.x != here[i].scissor.offset.x
            || above[i].scissor.extent.width != here[i].scissor.extent.width) {
            return start;
        }
    }
    for (int i = 0; i < count; ++i) {
        above[i].scissor.extent.height += here->scissor.extent.height;
    }
    pass->draw_count = start;
    return previous;
}

// The clip rectangles are disjoint. Clamping each to the quad and target
// keeps them disjoint, without building a temporary region for every quad.
static void add_draw(
    struct vela_pass *pass, const struct draw *draw, const struct wlr_box *dst, const struct vela_region *clip)
{
    if (clip && !vela_region_not_empty(clip)) {
        pass->clip_failed |= vela_region_broken(clip);
        return;
    }
    const int64_t right = (int64_t)dst->x + dst->width;
    const int64_t bottom = (int64_t)dst->y + dst->height;
    const struct vela_rect bounds = {
        vela_max(0, dst->x),
        vela_max(0, dst->y),
        (int)(right < pass->target->width ? right : pass->target->width),
        (int)(bottom < pass->target->height ? bottom : pass->target->height),
    };
    if (bounds.x1 >= bounds.x2 || bounds.y1 >= bounds.y2) {
        return;
    }
    int count = 1;
    const struct vela_rect *rects = clip ? vela_region_rectangles(clip, &count) : &bounds;
    int previous = pass->draw_count, start = previous;
    for (int i = 0; i < count; ++i) {
        if (rects[i].y1 >= bounds.y2) break;
        if (rects[i].y2 <= bounds.y1) continue;
        if (i && rects[i].y1 != rects[i - 1].y1) {
            previous = finish_band(pass, previous, start);
            start = pass->draw_count;
        }
        int x1 = vela_max(bounds.x1, rects[i].x1), x2 = vela_min(bounds.x2, rects[i].x2);
        if (x1 >= x2) continue;
        int y1 = vela_max(bounds.y1, rects[i].y1), y2 = vela_min(bounds.y2, rects[i].y2);
        if (pass->draw_count == pass->draw_capacity) {
            pass->draws =
                vela_grow(pass->draws, &pass->draw_capacity, (int64_t)pass->draw_count + 1, sizeof(*pass->draws));
        }
        struct draw *piece = &pass->draws[pass->draw_count++];
        *piece = *draw;
        piece->scissor = (VkRect2D) { { x1, y1 }, { (uint32_t)(x2 - x1), (uint32_t)(y2 - y1) } };
    }
    if (start > previous) finish_band(pass, previous, start);
}

// A texture's quad, before the clip pieces. false if there is nothing to draw.
static bool prepare_texture(struct vela_pass *pass, const struct vela_texture_draw *in, struct draw *draw)
{
    struct vela_texture *texture = vela_texture_from_wlr_texture(in->texture);
    // An image still being uploaded for the first time has nothing to show.
    if (!texture || !texture->view || (!texture->foreign && !texture->uploaded) || in->dst.width <= 0
        || in->dst.height <= 0 || in->alpha <= 0.0f) {
        return false;
    }
    // Transparent black contributes neither color nor blur coverage. A
    // replacement draw (e.g. clearing a cursor) must still write its zeros.
    if (in->blend && texture->transparent_black) return false;
    if (in->wait_timeline) {
        bool known = false;
        for (int i = 0; i < pass->wait_count && !known; ++i) {
            const struct sync_wait *wait = &pass->waits[i];
            known = wait->texture == texture && wait->timeline == in->wait_timeline && wait->point == in->wait_point;
        }
        if (!known) {
            pass->waits = vela_grow(pass->waits, &pass->wait_capacity, pass->wait_count + 1, sizeof(*pass->waits));
            pass->waits[pass->wait_count++]
                = (struct sync_wait) { texture, wlr_drm_syncobj_timeline_ref(in->wait_timeline), in->wait_point };
        }
    }
    float tex_width = (float)texture->base.width;
    float tex_height = (float)texture->base.height;
    struct wlr_fbox src = in->src;
    if (wlr_fbox_empty(&src)) {
        src = (struct wlr_fbox) { 0, 0, tex_width, tex_height };
    }

    memset(draw, 0, sizeof(*draw));
    draw->kind = VELA_PIPELINE_TEXTURE;
    draw->texture = texture;
    draw->linear = in->linear;
    // Test the original source rectangle before reducing it to float UVs.
    draw->exact_xrgb = pass->target->pixels && !texture->foreign && texture->format->drm == DRM_FORMAT_XRGB8888
        && !in->linear && in->alpha == 1.0f && in->transform == WL_OUTPUT_TRANSFORM_NORMAL && src.x == 0 && src.y == 0
        && src.width == tex_width && src.height == tex_height && in->dst.width == tex_width
        && in->dst.height == tex_height;
    draw->blur_op = -1;
    struct vela_quad_push *p = &draw->push;
    // A real magnification (neither a 1:1 copy nor a reduction): bicubic
    // filter instead of bilinear, which softens.
    bool swapped = in->transform & WL_OUTPUT_TRANSFORM_90;
    double shown_width = swapped ? in->dst.height : in->dst.width;
    double shown_height = swapped ? in->dst.width : in->dst.height;
    if (in->linear && shown_width > src.width * 1.01 && shown_height > src.height * 1.01) {
        p->flags |= 1u;
    }
    // An opaque quad doesn't need blending with what is below (clipped at the
    // corners it does).
    bool shaped = in->shape_radius > 0.0f && !wlr_box_empty(&in->shape_rect);
    draw->blend = in->blend && (texture->format->alpha || in->alpha < 1.0f || shaped);
    if (shaped) {
        p->flags |= 2u;
        set_box(p->shape_rect, &in->shape_rect);
        p->shape[0] = in->shape_radius;
    }
    set_box(p->dst, &in->dst);
    p->target[0] = (float)pass->target->width;
    p->target[1] = (float)pass->target->height;
    p->alpha = in->alpha;

    // From the quad's corner (u, v in [0,1]) to texture coordinates: undo the
    // transformation in the unit square (an orthogonal matrix: the inverse is
    // the transpose), then go into the src zone.
    struct rotation r = rotation_of(in->transform);
    float corners[3][2] = { { 0, 0 }, { 1, 0 }, { 0, 1 } }; // origin, right, down
    float uv[3][2];
    for (int i = 0; i < 3; ++i) {
        float px = 2.0f * corners[i][0] - 1.0f;
        float py = 2.0f * corners[i][1] - 1.0f;
        float qx = r.a * px + r.d * py;
        float qy = r.b * px + r.e * py;
        float s = (qx + 1.0f) / 2.0f;
        float t = (qy + 1.0f) / 2.0f;
        uv[i][0] = (float)((src.x + s * src.width) / tex_width);
        uv[i][1] = (float)((src.y + t * src.height) / tex_height);
    }
    p->uv_origin[0] = uv[0][0];
    p->uv_origin[1] = uv[0][1];
    p->uv_x[0] = uv[1][0] - uv[0][0];
    p->uv_x[1] = uv[1][1] - uv[0][1];
    p->uv_y[0] = uv[2][0] - uv[0][0];
    p->uv_y[1] = uv[2][1] - uv[0][1];
    return true;
}

// Keep the quad and texture coordinates unchanged. Only its disjoint
// scissors change. A translucent edge must never be blended twice.
static int uncovered_scissors(const VkRect2D *s, const struct wlr_box *cover, VkRect2D pieces[4])
{
    int left = s->offset.x, top = s->offset.y;
    int right = left + (int)s->extent.width, bottom = top + (int)s->extent.height;
    int x1 = vela_max(left, cover->x), y1 = vela_max(top, cover->y);
    int x2 = vela_min(right, cover->x + cover->width), y2 = vela_min(bottom, cover->y + cover->height);
    if (x1 >= x2 || y1 >= y2) {
        pieces[0] = *s;
        return 1;
    }
    int n = 0;
    uint32_t height = (uint32_t)(y2 - y1);
    if (top < y1) pieces[n++] = (VkRect2D) { { left, top }, { s->extent.width, (uint32_t)(y1 - top) } };
    if (left < x1) pieces[n++] = (VkRect2D) { { left, y1 }, { (uint32_t)(x1 - left), height } };
    if (x2 < right) pieces[n++] = (VkRect2D) { { x2, y1 }, { (uint32_t)(right - x2), height } };
    if (y2 < bottom) pieces[n++] = (VkRect2D) { { left, y2 }, { s->extent.width, (uint32_t)(bottom - y2) } };
    return n;
}

static struct wlr_box scissor_box(const VkRect2D *s)
{
    return (struct wlr_box) { s->offset.x, s->offset.y, (int)s->extent.width, (int)s->extent.height };
}

// Keep the optimization within the range of exact subpixel arithmetic in
// the vertex and rounded coverage shaders, even for off-screen clients.
static bool precise_box(const float box[4])
{
    const float limit = 1048576.0f;
    return fabsf(box[0]) <= limit && fabsf(box[1]) <= limit && box[2] <= limit && box[3] <= limit;
}

// Only nearest XRGB textures. The view forces alpha to one. Never trust a
// client's opaque region for this optimization.
static bool opaque_quad(const struct draw *draw)
{
    return draw->kind == VELA_PIPELINE_TEXTURE && !draw->linear && !draw->texture->format->alpha
        && draw->push.alpha == 1.0f && precise_box(draw->push.dst);
}

// On a CPU, avoid a rounded distance calculation and a read/modify/write
// of the sRGB target for every pixel of a large opaque window. Its border
// still blends normally. All five pieces use the original quad and UVs.
static bool add_opaque_interior(struct vela_pass *pass, const struct vela_texture_draw *in, struct draw *draw)
{
    if (!(draw->push.flags & 2u) || !opaque_quad(draw) || !precise_box(draw->push.shape_rect)
        || !(in->shape_radius < 1048576.0f))
        return false;
    // At a corner of the inset box each axis is at most 2r/3 from
    // the arc's center. Even the diagonal fits inside r. Keep one
    // more pixel for antialiasing and floating point rounding.
    int inset = (int)ceilf(in->shape_radius / 3.0f) + 1;
    struct wlr_box inner = in->shape_rect;
    if (inner.width <= 2 * inset || inner.height <= 2 * inset) return false;
    inner.x += inset;
    inner.y += inset;
    inner.width -= 2 * inset;
    inner.height -= 2 * inset;
    struct wlr_box center;
    if (!wlr_box_intersection(&center, &inner, &in->dst)) return false;

    const VkRect2D whole = { { in->dst.x, in->dst.y }, { (uint32_t)in->dst.width, (uint32_t)in->dst.height } };
    VkRect2D border[4];
    int count = uncovered_scissors(&whole, &center, border);
    for (int i = 0; i < count; ++i) {
        struct wlr_box piece = scissor_box(&border[i]);
        add_draw(pass, draw, &piece, in->clip);
    }
    draw->push.flags &= ~2u;
    draw->blend = false;
    add_draw(pass, draw, &center, in->clip);
    return true;
}

void vela_pass_add_texture(struct vela_pass *pass, const struct vela_texture_draw *in)
{
    struct draw draw;
    if (!prepare_texture(pass, in, &draw)) return;
    if (pass->target->pixels && add_opaque_interior(pass, in, &draw)) return;
    add_draw(pass, &draw, &in->dst, in->clip);
}

void vela_pass_add_rect(struct vela_pass *pass, const struct wlr_box *box, const struct wlr_render_color *color,
    const struct vela_region *clip, bool blend, const struct wlr_box *shape_rect, float shape_radius)
{
    if (box->width <= 0 || box->height <= 0) {
        return;
    }
    struct draw draw = { .kind = VELA_PIPELINE_RECT, .blur_op = -1 };
    bool shaped = shape_radius > 0.0f && shape_rect && !wlr_box_empty(shape_rect);
    draw.blend = blend && (color->a < 1.0f || shaped);
    struct vela_quad_push *p = &draw.push;
    if (shaped) {
        p->flags |= 2u;
        set_box(p->shape_rect, shape_rect);
        p->shape[0] = shape_radius;
    }
    set_box(p->dst, box);
    p->target[0] = (float)pass->target->width;
    p->target[1] = (float)pass->target->height;
    p->alpha = 1.0f;
    linear_color(color, 0.0f, p->color);
    add_draw(pass, &draw, box, clip);
}

void vela_pass_add_shadow(struct vela_pass *pass, const struct wlr_box *box, const struct wlr_box *caster,
    const struct wlr_box *window, float radius, float sigma, const struct wlr_render_color *color,
    const struct vela_region *clip)
{
    if (box->width <= 0 || box->height <= 0 || color->a <= 0.0f) {
        return;
    }
    struct draw draw = { .kind = VELA_PIPELINE_SHADOW, .blend = true, .blur_op = -1 };
    struct vela_quad_push *p = &draw.push;
    set_box(p->dst, box);
    p->target[0] = (float)pass->target->width;
    p->target[1] = (float)pass->target->height;
    p->alpha = 1.0f;
    linear_color(color, 0.0f, p->color);
    set_box(p->shape_rect, caster);
    p->shape[0] = radius;
    p->shape[1] = sigma;
    // The window, where the shadow doesn't go: in the texture fields, unused
    // here.
    p->uv_origin[0] = (float)window->x;
    p->uv_origin[1] = (float)window->y;
    p->uv_x[0] = (float)window->width;
    p->uv_x[1] = (float)window->height;
    add_draw(pass, &draw, box, clip);
}

// ----------------------------------------------------------------- blur --

int vela_blur_reach(float strength)
{
    // Each level widens the reach by about two of its pixels, which are
    // 2^level output pixels: the sum, with some margin.
    return (int)ceilf(strength * 3.0f * (float)(1 << VELA_BLUR_LEVELS)) + 2;
}

void vela_pass_add_blur(struct vela_pass *pass, const struct vela_texture_draw *panel, const struct vela_region *region,
    float strength, const struct wlr_render_color *tint, float saturation, bool glass)
{
    if (!pass->target->sampleable || !region) {
        return;
    }
    if (!vela_region_not_empty(region)) {
        pass->clip_failed |= vela_region_broken(region);
        return;
    }
    const struct vela_rect *extents = vela_region_extents(region);
    int reach = vela_blur_reach(strength);
    struct wlr_box source = {
        extents->x1 - reach,
        extents->y1 - reach,
        extents->x2 - extents->x1 + 2 * reach,
        extents->y2 - extents->y1 + 2 * reach,
    };
    const struct wlr_box whole = { 0, 0, (int)pass->target->width, (int)pass->target->height };
    if (!wlr_box_intersection(&source, &source, &whole)
        || !vela_renderer_prepare_blur(pass->renderer, (uint32_t)source.width, (uint32_t)source.height)) {
        return;
    }

    struct draw draw;
    if (!prepare_texture(pass, panel, &draw)) {
        return;
    }
    draw.kind = VELA_PIPELINE_BLUR_MIX;
    draw.blend = true;
    draw.linear = true;
    draw.push.flags &= ~1u; // the panel is read only for its alpha
    if (tint) {
        draw.push.flags |= 8u; // Vela's acrylic: more saturation, and the tint
    }
    draw.push.shape[1] = tint ? saturation : 1.0f; // blur_mix.frag
    if (glass) {
        draw.push.flags |= 16u; // a styled panel: glass from 4% alpha
    }
    draw.blur_op = pass->blur_count;
    pass->blur_ops = vela_grow(pass->blur_ops, &pass->blur_capacity, pass->blur_count + 1, sizeof(*pass->blur_ops));
    pass->blur_ops[pass->blur_count++] = (struct blur_op) { source, strength };
    // From the output pixel to level 0 (half resolution) of the work images.
    const struct vela_blur_image *level0 = &pass->renderer->blur[0];
    draw.push.pad[0] = (float)source.x;
    draw.push.pad[1] = (float)source.y;
    draw.push.shape[2] = 0.5f / (float)level0->width;
    draw.push.shape[3] = 0.5f / (float)level0->height;
    const struct wlr_render_color none = { 0 };
    linear_color(tint ? tint : &none, tint ? 0.001f : 0.0f, draw.push.color);
    add_draw(pass, &draw, &panel->dst, region);
}

static void barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
    VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
    VkAccessFlags2 dst_access)
{
    const VkImageMemoryBarrier2 b = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = src_stage,
        .srcAccessMask = src_access,
        .dstStageMask = dst_stage,
        .dstAccessMask = dst_access,
        .oldLayout = from,
        .newLayout = to,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .image = image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    const VkDependencyInfo dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &b,
    };
    vkCmdPipelineBarrier2(cmd, &dependency);
}

#define DRAW_STAGES (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT)
#define DRAW_ACCESS (VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT)

// Only blur_mix samples the final upsample. Its input has a margin on
// each side for the earlier filter steps. At half resolution keep one
// extra texel for bilinear sampling. Where the source touches the output
// edge the margin may be incomplete, so keep that side in full.
static VkRect2D final_blur_clip(const struct vela_target *target, const struct blur_op *op, VkExtent2D extent)
{
    const VkRect2D full = { { 0, 0 }, extent };
    if (!target->pixels) return full;
    const struct wlr_box *src = &op->source;
    uint32_t inset = (uint32_t)vela_max(0, vela_blur_reach(op->strength) / 2 - 1);
    uint32_t left = src->x > 0 ? inset : 0;
    uint32_t top = src->y > 0 ? inset : 0;
    uint32_t right = src->x + src->width < (int)target->width ? inset : 0;
    uint32_t bottom = src->y + src->height < (int)target->height ? inset : 0;
    if (left + right >= extent.width || top + bottom >= extent.height) return full;
    return (VkRect2D) {
        .offset = { (int32_t)left, (int32_t)top },
        .extent = { extent.width - left - right, extent.height - top - bottom },
    };
}

// One blur pass: from `source` (zone `src` in a texture of src_width x
// src_height) to level `level`, used for used_width x used_height. When
// `pad_edge` is true (final up step to level 0), replicate one extra texel on
// the right/bottom edges so blur_mix bilinear filtering never samples unwritten
// DONT_CARE texels on even output edges.
static bool blur_step(struct vela_pass *pass, VkCommandBuffer cmd, enum vela_pipeline_kind kind, VkImageView source,
    const struct wlr_box *src, uint32_t src_width, uint32_t src_height, int level, uint32_t used_width,
    uint32_t used_height, const struct blur_op *op)
{
    struct vela_renderer *renderer = pass->renderer;
    VkPipeline pipeline = vela_renderer_pipeline(renderer, VELA_BLUR_FORMAT, kind, false);
    if (!pipeline) {
        if (!vela_vulkan_unusable(renderer->vk)) vela_vulkan_abort(renderer->vk, "blur pipeline creation");
        return false;
    }
    const struct vela_blur_image *dst = &renderer->blur[level];
    const bool pad_edge = kind == VELA_PIPELINE_BLUR_UP && level == 0;
    const uint32_t render_w = pad_edge && used_width < dst->width ? used_width + 1 : used_width;
    const uint32_t render_h = pad_edge && used_height < dst->height ? used_height + 1 : used_height;
    VkPipelineLayout layout = renderer->layout;
    barrier(cmd, dst->image, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, DRAW_STAGES,
        DRAW_ACCESS, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    const VkRenderingAttachmentInfo attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = dst->view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = VK_ATTACHMENT_LOAD_OP_DONT_CARE,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = { { 0, 0 }, { render_w, render_h } },
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    };
    vkCmdBeginRendering(cmd, &rendering);
    const VkViewport viewport = { 0.0f, 0.0f, (float)dst->width, (float)dst->height, 0.0f, 1.0f };
    vkCmdSetViewport(cmd, 0, 1, &viewport);
    VkRect2D scissor = rendering.renderArea;
    if (pad_edge) scissor = final_blur_clip(pass->target, op, scissor.extent);
    vkCmdSetScissor(cmd, 0, 1, &scissor);
    vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    const VkDescriptorImageInfo image = {
        .sampler = renderer->linear,
        .imageView = source,
        .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
    };
    const VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstBinding = 0,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
        .pImageInfo = &image,
    };
    vkCmdPushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, 1, &write);
    struct vela_quad_push p = { 0 };
    p.dst[2] = (float)render_w;
    p.dst[3] = (float)render_h;
    p.target[0] = (float)dst->width;
    p.target[1] = (float)dst->height;
    p.alpha = 1.0f;
    p.uv_origin[0] = (float)src->x / (float)src_width;
    p.uv_origin[1] = (float)src->y / (float)src_height;
    p.uv_x[0] = ((float)src->width / (float)src_width) * ((float)render_w / (float)used_width);
    p.uv_y[1] = ((float)src->height / (float)src_height) * ((float)render_h / (float)used_height);
    // Half a source texel, for the reach; and where it can read.
    p.shape[0] = 0.5f / (float)src_width * op->strength;
    p.shape[1] = 0.5f / (float)src_height * op->strength;
    p.shape_rect[0] = ((float)src->x + 0.5f) / (float)src_width;
    p.shape_rect[1] = ((float)src->y + 0.5f) / (float)src_height;
    p.shape_rect[2] = ((float)(src->x + src->width) - 0.5f) / (float)src_width;
    p.shape_rect[3] = ((float)(src->y + src->height) - 0.5f) / (float)src_height;
    vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(p), &p);
    vkCmdDraw(cmd, 4, 1, 0, 0);
    vkCmdEndRendering(cmd);
    barrier(cmd, dst->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);
    return true;
}

static bool run_blur(struct vela_pass *pass, VkCommandBuffer cmd, const struct blur_op *op)
{
    struct vela_target *target = pass->target;
    // The output drawn so far becomes readable.
    vkCmdEndRendering(cmd);
    barrier(cmd, target->image, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT);

    // The used size of each level.
    uint32_t used_width[VELA_BLUR_LEVELS];
    uint32_t used_height[VELA_BLUR_LEVELS];
    for (int level = 0; level < VELA_BLUR_LEVELS; ++level) {
        used_width[level] = ((uint32_t)op->source.width + (2u << level) - 1) >> (level + 1);
        used_height[level] = ((uint32_t)op->source.height + (2u << level) - 1) >> (level + 1);
        used_width[level] = used_width[level] ? used_width[level] : 1;
        used_height[level] = used_height[level] ? used_height[level] : 1;
    }
    // Down: from the output to level 0, then each level from the previous one.
    if (!blur_step(pass, cmd, VELA_PIPELINE_BLUR_DOWN, target->view, &op->source, target->width, target->height, 0,
            used_width[0], used_height[0], op))
        return false;
    for (int level = 1; level < VELA_BLUR_LEVELS; ++level) {
        const struct vela_blur_image *from = &pass->renderer->blur[level - 1];
        const struct wlr_box zone = { 0, 0, (int)used_width[level - 1], (int)used_height[level - 1] };
        if (!blur_step(pass, cmd, VELA_PIPELINE_BLUR_DOWN, from->view, &zone, from->width, from->height, level,
                used_width[level], used_height[level], op))
            return false;
    }
    // Up: back to level 0.
    for (int level = VELA_BLUR_LEVELS - 2; level >= 0; --level) {
        const struct vela_blur_image *from = &pass->renderer->blur[level + 1];
        const struct wlr_box zone = { 0, 0, (int)used_width[level + 1], (int)used_height[level + 1] };
        if (!blur_step(pass, cmd, VELA_PIPELINE_BLUR_UP, from->view, &zone, from->width, from->height, level,
                used_width[level], used_height[level], op))
            return false;
    }

    // Back to drawing on the output.
    barrier(cmd, target->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT);
    return true;
}

// ----------------------------------------------------------- submission --

// The texture is read with explicit sync (a point to wait for).
static bool explicit_sync(const struct vela_pass *pass, const struct vela_texture *texture)
{
    for (int i = 0; i < pass->wait_count; ++i) {
        if (pass->waits[i].texture == texture) {
            return true;
        }
    }
    return false;
}

// The imported textures (dmabuf) of this drawing, once each, in
// pass->foreign.
static void collect_foreign(struct vela_pass *pass)
{
    pass->foreign_count = 0;
    for (int i = 0; i < pass->draw_count; ++i) {
        struct vela_texture *texture = pass->draws[i].texture;
        if (!texture || !texture->foreign) {
            continue;
        }
        bool seen = false;
        for (int j = 0; j < pass->foreign_count && !seen; ++j) {
            seen = pass->foreign[j] == texture;
        }
        if (!seen) {
            pass->foreign = vela_grow(pass->foreign, &pass->foreign_capacity, pass->foreign_count + 1,
                sizeof(*pass->foreign));
            pass->foreign[pass->foreign_count++] = texture;
        }
    }
}

// Acquire and release of an image the "foreign" queue (kernel, other GPUs,
// other processes) shares with us.
static VkImageMemoryBarrier2 ownership(VkImage image, uint32_t queue_family, bool acquire, VkImageLayout layout,
    VkPipelineStageFlags2 stage, VkAccessFlags2 access, VkImageLayout rest)
{
    return (VkImageMemoryBarrier2) {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = acquire ? VK_PIPELINE_STAGE_2_NONE : stage,
        .srcAccessMask = acquire ? VK_ACCESS_2_NONE : access,
        .dstStageMask = acquire ? stage : VK_PIPELINE_STAGE_2_NONE,
        .dstAccessMask = acquire ? access : VK_ACCESS_2_NONE,
        .oldLayout = acquire ? rest : layout,
        .newLayout = acquire ? layout : VK_IMAGE_LAYOUT_GENERAL,
        .srcQueueFamilyIndex = acquire ? VK_QUEUE_FAMILY_FOREIGN_EXT : queue_family,
        .dstQueueFamilyIndex = acquire ? queue_family : VK_QUEUE_FAMILY_FOREIGN_EXT,
        .image = image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
}

// On a CPU, shading two obscured windows underneath a menu can cost a
// refresh. Walking backwards, remember just the largest opaque rectangle
// above each piece. This bounds the work even with fragmented client damage.
// A blur samples earlier layers, so never carry coverage across one.
static void find_coverage(struct vela_pass *pass)
{
    if (!pass->draw_count) return;
    pass->covered = vela_grow(pass->covered, &pass->covered_capacity, pass->draw_count, sizeof(*pass->covered));
    struct wlr_box cover = { 0 };
    for (int i = pass->draw_count - 1; i >= 0; --i) {
        const struct draw *draw = &pass->draws[i];
        if (draw->blur_op >= 0) cover = (struct wlr_box) { 0 };
        pass->covered[i] = cover;
        if (!opaque_quad(draw) || (draw->push.flags & 2u)) continue;
        struct wlr_box opaque = scissor_box(&draw->scissor);
        if ((int64_t)opaque.width * opaque.height > (int64_t)cover.width * cover.height) cover = opaque;
    }
}

// App RGB is already sRGB-encoded. A clipped, opaque 1:1 transfer
// preserves those bytes and avoids decoding and encoding every channel.
// Corners, blending, color filters and all sampling still use the shaders.
static void copy_opaque(VkCommandBuffer cmd, VkImage target, const struct draw *draw, const VkRect2D *pieces, int count)
{
    VkImageCopy regions[4] = { 0 };
    for (int i = 0; i < count; ++i) {
        VkOffset2D at = pieces[i].offset;
        regions[i] = (VkImageCopy) {
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .srcOffset = { at.x - (int)draw->push.dst[0], at.y - (int)draw->push.dst[1], 0 },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstOffset = { at.x, at.y, 0 },
            .extent = { pieces[i].extent.width, pieces[i].extent.height, 1 },
        };
    }
    const VkAccessFlags2 color = VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT;
    barrier(cmd, target, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, color, VK_PIPELINE_STAGE_2_COPY_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT);
    vela_texture_copy(cmd, draw->texture, target, regions, (uint32_t)count);
    barrier(cmd, target, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        color);
}

// The drawing's commands, from the first barrier to the last.
static bool record(struct vela_pass *pass, VkCommandBuffer cmd)
{
    struct vela_renderer *renderer = pass->renderer;
    struct vela_target *target = pass->target;
    uint32_t family = renderer->vk->queue_family;
    VkPipelineLayout layout = renderer->layout;
    struct vela_texture **foreign = pass->foreign;
    const int foreign_count = pass->foreign_count;

    pass->acquire = vela_grow(pass->acquire, &pass->acquire_capacity, (long long)foreign_count + 1,
        sizeof(*pass->acquire));
    pass->release = vela_grow(pass->release, &pass->release_capacity, (long long)foreign_count + 1,
        sizeof(*pass->release));
    VkImageMemoryBarrier2 *acquire = pass->acquire;
    VkImageMemoryBarrier2 *release = pass->release;
    // The target's content is kept: only what changed is redrawn.
    acquire[0] = ownership(target->image, family, true, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT,
        VK_ACCESS_2_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        target->initialized ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_UNDEFINED);
    release[0] = ownership(target->image, family, false, VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        VK_PIPELINE_STAGE_2_COLOR_ATTACHMENT_OUTPUT_BIT, VK_ACCESS_2_COLOR_ATTACHMENT_WRITE_BIT,
        VK_IMAGE_LAYOUT_GENERAL);
    if (target->pixels) {
        // A private image never crosses queue families. Make its writes
        // visible to the host before the timeline wait and mapped copy.
        acquire[0].srcQueueFamilyIndex = acquire[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        acquire[0].srcStageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT;
        acquire[0].srcAccessMask = VK_ACCESS_2_MEMORY_WRITE_BIT;
        release[0].srcQueueFamilyIndex = release[0].dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        release[0].srcStageMask |= VK_PIPELINE_STAGE_2_COPY_BIT;
        release[0].srcAccessMask |= VK_ACCESS_2_TRANSFER_WRITE_BIT;
        release[0].dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT;
        release[0].dstAccessMask = VK_ACCESS_2_HOST_READ_BIT;
    }
    for (int i = 0; i < foreign_count; ++i) {
        acquire[i + 1] = ownership(foreign[i]->image, family, true, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_SHADER_SAMPLED_READ_BIT, VK_IMAGE_LAYOUT_GENERAL);
        release[i + 1] = ownership(foreign[i]->image, family, false, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT, VK_ACCESS_2_NONE, VK_IMAGE_LAYOUT_GENERAL);
    }
    const VkDependencyInfo acquire_dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = (uint32_t)foreign_count + 1,
        .pImageMemoryBarriers = acquire,
    };
    vkCmdPipelineBarrier2(cmd, &acquire_dependency);

    VkRenderingAttachmentInfo attachment = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_ATTACHMENT_INFO,
        .imageView = target->view,
        .imageLayout = VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL,
        .loadOp = target->pixels && !target->initialized ? VK_ATTACHMENT_LOAD_OP_CLEAR : VK_ATTACHMENT_LOAD_OP_LOAD,
        .storeOp = VK_ATTACHMENT_STORE_OP_STORE,
    };
    const VkRenderingInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_RENDERING_INFO,
        .renderArea = { { 0, 0 }, { target->width, target->height } },
        .layerCount = 1,
        .colorAttachmentCount = 1,
        .pColorAttachments = &attachment,
    };
    vkCmdBeginRendering(cmd, &rendering);
    const VkViewport viewport = { 0.0f, 0.0f, (float)target->width, (float)target->height, 0.0f, 1.0f };
    vkCmdSetViewport(cmd, 0, 1, &viewport);

    if (target->pixels) find_coverage(pass);
    VkPipeline bound = VK_NULL_HANDLE;
    int blur_done = -1;
    for (int i = 0; i < pass->draw_count; ++i) {
        const struct draw *draw = &pass->draws[i];
        // A blur: what is behind is read before its pieces.
        if (draw->blur_op >= 0 && draw->blur_op != blur_done) {
            if (!run_blur(pass, cmd, &pass->blur_ops[draw->blur_op])) {
                return false;
            }
            blur_done = draw->blur_op;
            attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
            vkCmdBeginRendering(cmd, &rendering);
            vkCmdSetViewport(cmd, 0, 1, &viewport);
            bound = VK_NULL_HANDLE;
        }
        VkRect2D pieces[4];
        const VkRect2D *scissors = &draw->scissor;
        int piece_count = 1;
        if (target->pixels) {
            piece_count = uncovered_scissors(&draw->scissor, &pass->covered[i], pieces);
            if (!piece_count) continue;
            if (draw->exact_xrgb && !draw->blend && !draw->push.flags && !pass->filtered
                && (renderer->vk->linear_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
                vkCmdEndRendering(cmd);
                copy_opaque(cmd, target->image, draw, pieces, piece_count);
                attachment.loadOp = VK_ATTACHMENT_LOAD_OP_LOAD;
                vkCmdBeginRendering(cmd, &rendering);
                continue;
            }
            scissors = pieces;
        }
        VkPipeline pipeline = vela_renderer_pipeline(renderer, target->format, draw->kind, draw->blend);
        if (!pipeline) {
            // A missing opaque draw could leave its covered pixels stale.
            if (target->pixels || vela_vulkan_unusable(renderer->vk)) {
                return false;
            }
            continue;
        }
        if (pipeline != bound) {
            vkCmdBindPipeline(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
            bound = pipeline;
        }
        if (draw->texture) {
            const VkDescriptorImageInfo image = {
                .sampler = draw->linear ? renderer->linear : renderer->nearest,
                .imageView = draw->texture->view,
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            const VkDescriptorImageInfo blurred = {
                .sampler = renderer->linear,
                .imageView = renderer->blur[0].view,
                .imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
            };
            const VkWriteDescriptorSet writes[] = {
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstBinding = 0,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    .pImageInfo = &image,
                },
                {
                    .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
                    .dstBinding = 1,
                    .descriptorCount = 1,
                    .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
                    .pImageInfo = &blurred,
                },
            };
            // The blur composition also reads the blurred background.
            uint32_t count = draw->kind == VELA_PIPELINE_BLUR_MIX ? 2 : 1;
            vkCmdPushDescriptorSet(cmd, VK_PIPELINE_BIND_POINT_GRAPHICS, layout, 0, count, writes);
        }
        struct vela_quad_push push = draw->push;
        // Fill blur[0] scale at record time: a later blur in the same pass may
        // have grown renderer->blur[0] after this draw was queued.
        if (draw->kind == VELA_PIPELINE_BLUR_MIX) {
            push.shape[2] = 0.5f / (float)renderer->blur[0].width;
            push.shape[3] = 0.5f / (float)renderer->blur[0].height;
        }
        if (pass->filtered) {
            push.flags |= 4u;
            memcpy(push.filter, pass->filter, sizeof(push.filter));
        }
        vkCmdPushConstants(cmd, layout, VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT, 0, sizeof(push),
            &push);
        for (int j = 0; j < piece_count; ++j) {
            vkCmdSetScissor(cmd, 0, 1, &scissors[j]);
            vkCmdDraw(cmd, 4, 1, 0, 0);
        }
    }
    vkCmdEndRendering(cmd);

    const VkDependencyInfo release_dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = (uint32_t)foreign_count + 1,
        .pImageMemoryBarriers = release,
    };
    vkCmdPipelineBarrier2(cmd, &release_dependency);
    return true;
}

// A dmabuf's implicit fence (sync_file), to add to the waits.
static void export_fence(int dmabuf_fd, uint32_t flags, int *fds, int *count)
{
    struct dma_buf_export_sync_file request = { .flags = flags, .fd = -1 };
    if (ioctl(dmabuf_fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) == 0 && request.fd >= 0) {
        fds[(*count)++] = request.fd;
    }
}

static bool import_fence(int dmabuf_fd, uint32_t flags, int sync_file)
{
    struct dma_buf_import_sync_file request = { .flags = flags, .fd = sync_file };
    return ioctl(dmabuf_fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request) == 0;
}

void vela_pass_set_damage(struct vela_pass *pass, const struct vela_region *damage)
{
    pass->damage = damage;
}

bool vela_pass_submit(struct vela_pass *pass, struct vela_pass_result *result)
{
    struct vela_renderer *renderer = pass->renderer;
    if (result) *result = (struct vela_pass_result) { 0, -1, 0 };
    if (vela_vulkan_unusable(renderer->vk)) {
        pass_release(pass);
        return false;
    }
    struct vela_target *target = pass->target;
    vela_renderer_collect(renderer);

    // A lost clip could expose old or unintended pixels in an output or
    // capture. Fail before recording and release the pass as on begin failure.
    VkCommandBuffer cmd = vela_region_ok(!pass->clip_failed) ? vela_renderer_begin_commands(renderer) : VK_NULL_HANDLE;
    if (!cmd) {
        if (pass->signal_timeline && !vela_vulkan_unusable(renderer->vk)) {
            // Whoever waits for this point must not stay blocked.
            wlr_drm_syncobj_timeline_signal(pass->signal_timeline, pass->signal_point);
        }
        vela_renderer_timing_submitted(renderer, pass->timing_slot, 0);
        pass_release(pass);
        return false;
    }
    collect_foreign(pass);
    struct vela_texture **foreign = pass->foreign;
    const int foreign_count = pass->foreign_count;
    vela_renderer_write_timestamp(renderer, cmd, pass->timing_slot, false);
    if (!record(pass, cmd)) {
        // The command buffer was never submitted: release its reservations
        // without making another Vulkan call on a failed device.
        if (!vela_vulkan_unusable(renderer->vk)) vela_vulkan_abort(renderer->vk, "record render pass");
        vela_renderer_submit(renderer, cmd, NULL, 0, NULL);
        vela_renderer_timing_submitted(renderer, pass->timing_slot, 0);
        pass_release(pass);
        return false;
    }
    vela_renderer_write_timestamp(renderer, cmd, pass->timing_slot, true);

    // The waits: one per explicit sync point, one for the target and one per
    // imported texture.
    pass->wait_fds = vela_grow(pass->wait_fds, &pass->wait_fd_capacity,
        (long long)pass->wait_count + foreign_count + 1, sizeof(*pass->wait_fds));
    int *waits = pass->wait_fds;
    int wait_count = 0;
    // Explicit sync: apps with linux-drm-syncobj-v1 say themselves which point
    // to wait for before reading the buffer.
    for (int i = 0; i < pass->wait_count; ++i) {
        int fd = wlr_drm_syncobj_timeline_export_sync_file(pass->waits[i].timeline, pass->waits[i].point);
        if (fd >= 0) {
            waits[wait_count++] = fd;
        } else {
            wlr_log(WLR_ERROR, "Pass: can't wait for point %" PRIu64 " of an app", pass->waits[i].point);
        }
    }
    // Implicit sync: wait for whoever still uses the target (the output
    // showing it) and whoever is still writing the textures (the apps); at the
    // end our fence goes into the same dmabufs.
    // CPU synchronization still needs the producers' fences. Only the Vulkan
    // import/export is disabled; ignoring implicit fences would race clients.
    if (!target->pixels) export_fence(target->dmabuf_fd, DMA_BUF_SYNC_WRITE, waits, &wait_count);
    for (int i = 0; i < foreign_count; ++i) {
        if (!explicit_sync(pass, foreign[i])) {
            export_fence(foreign[i]->dmabuf_fd, DMA_BUF_SYNC_READ, waits, &wait_count);
        }
    }

    int release_fd = -1;
    uint64_t point = vela_renderer_submit(renderer, cmd, waits, wait_count, &release_fd);
    vela_renderer_timing_submitted(renderer, pass->timing_slot, point);
    if (point == 0) {
        if (pass->signal_timeline && !vela_vulkan_unusable(renderer->vk)) {
            wlr_drm_syncobj_timeline_signal(pass->signal_timeline, pass->signal_point);
        }
        pass_release(pass);
        return false;
    }
    // Submission advances the image layout even if writing the separate
    // output buffer fails. A retry must load the image's previous pixels.
    target->initialized = true;
    // Lavapipe never exports a sync_file. submit has waited for this point.
    if (target->pixels && !vela_linear_target_copy(target, pass->buffer, pass->damage)) {
        wlr_log(WLR_ERROR, "Renderer: cannot write the Lavapipe target to the output buffer");
        pass_release(pass);
        return false;
    }
    bool sync_ok = true;
    if (release_fd >= 0) {
        bool ok = import_fence(target->dmabuf_fd, DMA_BUF_SYNC_WRITE, release_fd);
        for (int i = 0; i < foreign_count; ++i) {
            if (!explicit_sync(pass, foreign[i])) {
                ok = import_fence(foreign[i]->dmabuf_fd, DMA_BUF_SYNC_READ, release_fd) && ok;
            }
        }
        if (!ok && !vela_renderer_wait(renderer, point)) {
            sync_ok = false; // do not announce release before GPU completion
        }
    }
    // End of work on the syncobj timelines too: ours (release of app buffers)
    // and the one wlroots asked for. release_fd -1: the CPU has already
    // waited, the points signal at once.
    uint64_t sync_point = sync_ok && !vela_vulkan_unusable(renderer->vk)
        ? vela_renderer_signal_sync_point(renderer, release_fd) : 0;
    if (sync_ok && !vela_vulkan_unusable(renderer->vk) && pass->signal_timeline) {
        bool signalled = release_fd >= 0
            ? wlr_drm_syncobj_timeline_import_sync_file(pass->signal_timeline, pass->signal_point, release_fd)
            : wlr_drm_syncobj_timeline_signal(pass->signal_timeline, pass->signal_point);
        if (!signalled) {
            if (!vela_renderer_wait(renderer, point)
                || !wlr_drm_syncobj_timeline_signal(pass->signal_timeline, pass->signal_point)) {
                if (!vela_vulkan_unusable(renderer->vk)) {
                    vela_vulkan_abort(renderer->vk, "render pass explicit-sync release");
                }
                sync_ok = false;
            }
        }
    }
    if (release_fd >= 0) {
        close(release_fd);
    }
    if (!sync_ok || vela_vulkan_unusable(renderer->vk)) {
        pass_release(pass);
        return false;
    }
    if (result) {
        *result = (struct vela_pass_result) { point, pass->timing_slot, sync_point };
    }
    pass_release(pass);
    return true;
}

// ------------------------------------------------------ wlr_render_pass --

static bool wlr_pass_submit(struct wlr_render_pass *wlr)
{
    return vela_pass_submit((struct vela_pass *)wlr, NULL); // wlroots won't use it anymore
}

static void wlr_pass_add_texture(struct wlr_render_pass *wlr, const struct wlr_render_texture_options *options)
{
    struct vela_texture_draw draw = { .texture = options->texture };
    wlr_render_texture_options_get_src_box(options, &draw.src);
    wlr_render_texture_options_get_dst_box(options, &draw.dst);
    draw.transform = options->transform;
    draw.alpha = wlr_render_texture_options_get_alpha(options);
    draw.linear = options->filter_mode == WLR_SCALE_FILTER_BILINEAR;
    draw.blend = options->blend_mode == WLR_RENDER_BLEND_MODE_PREMULTIPLIED;
    struct vela_region clip;
    vela_region_init(&clip);
    if (options->clip) {
        if (!vela_region_from_wlr(&clip, options->clip)) {
            ((struct vela_pass *)wlr)->clip_failed = true;
        }
        draw.clip = &clip;
    }
    draw.wait_timeline = options->wait_timeline;
    draw.wait_point = options->wait_point;
    vela_pass_add_texture((struct vela_pass *)wlr, &draw);
    vela_region_fini(&clip);
}

static void wlr_pass_add_rect(struct wlr_render_pass *wlr, const struct wlr_render_rect_options *options)
{
    struct vela_pass *pass = (struct vela_pass *)wlr;
    struct wlr_box box = options->box;
    if (wlr_box_empty(&box)) {
        box = (struct wlr_box) { 0, 0, (int)pass->target->width, (int)pass->target->height };
    }
    struct vela_region clip;
    vela_region_init(&clip);
    if (options->clip && !vela_region_from_wlr(&clip, options->clip)) {
        pass->clip_failed = true;
    }
    vela_pass_add_rect(pass, &box, &options->color, options->clip ? &clip : NULL,
        options->blend_mode == WLR_RENDER_BLEND_MODE_PREMULTIPLIED, NULL, 0.0f);
    vela_region_fini(&clip);
}

static const struct wlr_render_pass_impl pass_impl = {
    .submit = wlr_pass_submit,
    .add_texture = wlr_pass_add_texture,
    .add_rect = wlr_pass_add_rect,
};
