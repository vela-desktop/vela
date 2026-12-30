// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Textures (render.h): dmabufs imported as they are, shared-memory buffers
// copied into an image of ours (only the changed part), and pixel readback for
// captures.

#include "render/render.h"

#include "alloc/alloc.h"
#include "region_wlr.h"
#include "security_policy.h"
#include "util.h"

#include <assert.h>
#include <drm_fourcc.h>
#include <errno.h>
#include <inttypes.h>
#include <linux/dma-buf.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/timerfd.h>
#include <unistd.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/util/log.h>

static const struct wlr_texture_impl texture_impl;
static const struct wlr_addon_interface texture_addon_impl;
static void abandon_upload(struct vela_texture *texture, const char *why);

struct vela_texture *vela_texture_from_wlr_texture(struct wlr_texture *texture)
{
    return texture && texture->impl == &texture_impl ? (struct vela_texture *)texture : NULL;
}

bool vela_texture_is_opaque(struct wlr_texture *wlr)
{
    struct vela_texture *texture = vela_texture_from_wlr_texture(wlr);
    return texture && !texture->format->alpha;
}

// The texture goes away: its Vulkan resources when the GPU is done with them,
// the struct at once.
static void retire(struct vela_texture *texture)
{
    if (!texture->renderer) {
        // The addon is detached at shutdown. Each outstanding reference
        // still owns a buffer lock, including this last one.
        if (texture->buffer) wlr_buffer_unlock(texture->buffer);
        free(texture);
        return;
    }
    struct wlr_buffer *buffer = texture->buffer;
    if (buffer) {
        wlr_addon_finish(&texture->addon);
        texture->buffer = NULL;
    }
    if (texture->upload.source) {
        abandon_upload(texture, NULL);
    }
    if (texture->image) {
        vela_renderer_retire_buffer(texture->renderer, texture->image, texture->view, texture->memory, buffer);
    } else if (buffer) {
        wlr_buffer_unlock(buffer);
    }
    wl_list_remove(&texture->link);
    free(texture);
}

static void handle_buffer_destroy(struct wlr_addon *addon)
{
    struct vela_texture *texture = wl_container_of(addon, texture, addon);
    retire(texture);
}

static const struct wlr_addon_interface texture_addon_impl = {
    .name = "vela-texture",
    .destroy = handle_buffer_destroy,
};

static void texture_destroy(struct wlr_texture *wlr)
{
    struct vela_texture *texture = (struct vela_texture *)wlr;
    --texture->refs;
    struct wlr_buffer *buffer = texture->buffer;
    if (buffer && texture->refs > 0) {
        wlr_buffer_unlock(buffer);
        return;
    }
    // A dmabuf we no longer use doesn't stay imported, even if the app will
    // reuse it. RADV puts every imported memory in all our GPU submissions,
    // and the kernel makes each submission wait for the dmabufs' write fences
    // under implicit sync: a cached buffer the app is redrawing would stall
    // every frame of ours until its GPU finished (docs/renderer.md §7.3). The
    // resources are freed when the GPU has finished reading them; unlocking
    // the buffer can destroy it, so it comes last.
    retire(texture);
}

static bool create_view(struct vela_vulkan *vk, const struct vela_pixel_format *format, VkImage image,
    VkImageView *view)
{
    const VkImageViewCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = format->unorm,
        // X... formats have an undefined fourth channel: it counts as 1.
        .components = {
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            VK_COMPONENT_SWIZZLE_IDENTITY,
            format->alpha ? VK_COMPONENT_SWIZZLE_IDENTITY : VK_COMPONENT_SWIZZLE_ONE,
        },
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (!vela_vulkan_result(vk, vkCreateImageView(vk->device, &info, NULL, view), "vkCreateImageView(texture)")) {
        *view = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

static struct vela_texture *new_texture(struct vela_renderer *renderer, const struct vela_pixel_format *format,
    int width, int height)
{
    struct vela_texture *texture = VELA_NEW(struct vela_texture);
    wlr_texture_init(&texture->base, vela_renderer_wlr(renderer), &texture_impl, (uint32_t)width, (uint32_t)height);
    texture->renderer = renderer;
    texture->format = format;
    texture->dmabuf_fd = -1;
    texture->refs = 1;
    wl_list_init(&texture->upload.link);
    wl_list_insert(&renderer->textures, &texture->link);
    return texture;
}

// --------------------------------------------------------- image extent --

// A client buffer the device can't make an image of is refused here, before
// vkCreateImage, where it would be invalid usage rather than an error
// (docs/memory-allocation-policy.md, point 6). The surface keeps what it
// showed: wlroots keeps its previous buffer when no texture comes.
static bool extent_allowed(struct vela_renderer *renderer, const struct wlr_buffer *buffer, int width, int height,
    struct vela_extent max, bool dmabuf)
{
    if (width > 0 && height > 0 && (uint32_t)width <= max.width && (uint32_t)height <= max.height) {
        return true;
    }
    renderer->extent_rejected = (struct vela_extent_rejection) { buffer, width, height, max.width, max.height,
        dmabuf };
    ++renderer->upload_stats.rejected;
    wlr_log(WLR_DEBUG, "Texture: %s %dx%d refused, above %ux%u", dmabuf ? "dmabuf" : "buffer", width, height,
        max.width, max.height);
    return false;
}

// --------------------------------------------------------------- dmabuf --

static struct wlr_texture *import_dmabuf(struct vela_renderer *renderer, struct wlr_buffer *buffer,
    const struct wlr_dmabuf_attributes *dmabuf)
{
    // Already imported and still in use (the same buffer in several places).
    struct wlr_addon *addon = wlr_addon_find(&buffer->addons, renderer, &texture_addon_impl);
    if (addon) {
        struct vela_texture *texture = wl_container_of(addon, texture, addon);
        ++texture->refs;
        wlr_buffer_lock(buffer);
        return &texture->base;
    }

    struct vela_vulkan *vk = renderer->vk;
    if (vela_env_one("VELA_DEBUG_DMABUF")) {
        wlr_log(WLR_INFO, "DMABUF trace: client texture %dx%d drm=0x%08x modifier=0x%" PRIx64 " fd0=%d",
            dmabuf->width, dmabuf->height, dmabuf->format, dmabuf->modifier, dmabuf->fd[0]);
    }
    const struct vela_pixel_format *format = vela_pixel_format_from_drm(dmabuf->format);
    if (!format || !wlr_drm_format_set_has(&vk->texture_formats, dmabuf->format, dmabuf->modifier)) {
        wlr_log(WLR_DEBUG, "Texture: dmabuf 0x%08x (modifier 0x%" PRIx64 ") not supported", dmabuf->format,
            dmabuf->modifier);
        return NULL;
    }
    if (!extent_allowed(renderer, buffer, dmabuf->width, dmabuf->height,
            vela_vulkan_dmabuf_max_extent(vk, dmabuf->format, dmabuf->modifier), true)) {
        return NULL;
    }
    VkImage image;
    VkDeviceMemory memory;
    if (!vela_vulkan_import_dmabuf(
            vk, dmabuf, format->unorm, VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, &image, &memory)) {
        wlr_log(WLR_ERROR, "Texture: can't import the dmabuf");
        return NULL;
    }
    VkImageView view;
    if (!create_view(vk, format, image, &view)) {
        // Never submitted. Do not retain an unlocked import behind an unrelated SHM upload.
        vkDestroyImage(vk->device, image, NULL);
        vkFreeMemory(vk->device, memory, NULL);
        return NULL;
    }
    struct vela_texture *texture = new_texture(renderer, format, dmabuf->width, dmabuf->height);
    texture->image = image;
    texture->memory = memory;
    texture->view = view;
    texture->foreign = true;
    texture->dmabuf_fd = dmabuf->fd[0];
    texture->buffer = wlr_buffer_lock(buffer);
    wlr_addon_init(&texture->addon, &buffer->addons, renderer, &texture_addon_impl);
    return &texture->base;
}

// ----------------------------------------------------- shared memory --

static void image_barrier(VkCommandBuffer cmd, VkImage image, VkImageLayout from, VkImageLayout to,
    VkPipelineStageFlags2 src_stage, VkAccessFlags2 src_access, VkPipelineStageFlags2 dst_stage,
    VkAccessFlags2 dst_access)
{
    const VkImageMemoryBarrier2 barrier = {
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
        .pImageMemoryBarriers = &barrier,
    };
    vkCmdPipelineBarrier2(cmd, &dependency);
}

// What drawing and readback do with a texture image, and what a copy into it
// does: the two ends of every barrier around an upload.
#define SHOWN_STAGES (VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT | VK_PIPELINE_STAGE_2_COPY_BIT)
#define SHOWN_ACCESS (VK_ACCESS_2_SHADER_SAMPLED_READ_BIT | VK_ACCESS_2_TRANSFER_READ_BIT)

static void to_copy_destination(VkCommandBuffer cmd, VkImage image, bool has_content)
{
    image_barrier(cmd, image, has_content ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_UNDEFINED,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, SHOWN_STAGES, SHOWN_ACCESS, VK_PIPELINE_STAGE_2_COPY_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT);
}

static void to_shown(VkCommandBuffer cmd, VkImage image)
{
    image_barrier(cmd, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, SHOWN_STAGES, SHOWN_ACCESS);
}

enum readback_alpha { READBACK_ALPHA_NONE, READBACK_ALPHA_8, READBACK_ALPHA_2, READBACK_ALPHA_HALF };

static void copy_row(uint8_t *restrict dst, const uint8_t *restrict src, size_t bytes, enum readback_alpha alpha);

// Copies the rows of `rect` from `row` on into `image`, in pieces staged by
// the renderer (vela_renderer_stage_rows), until the rectangle is done or the
// upload budget is used up. Returns the next row to copy.
static int32_t copy_pieces(struct vela_texture *texture, VkCommandBuffer cmd, VkImage image, const uint8_t *data,
    size_t stride, const struct vela_rect *rect, int32_t row, bool *zero)
{
    struct vela_renderer *renderer = texture->renderer;
    uint32_t bpp = texture->format->bytes_per_pixel;
    // A Vulkan image copy bypasses the view's XRGB alpha swizzle. Set it
    // while staging the private copy, including for deferred updates.
    bool opaque = renderer->vk->lavapipe && texture->format->drm == DRM_FORMAT_XRGB8888;
    enum readback_alpha alpha = opaque ? READBACK_ALPHA_8 : READBACK_ALPHA_NONE;
    uint32_t width = (uint32_t)(rect->x2 - rect->x1);
    size_t row_bytes = (size_t)width * bpp;
    while (width > 0 && row < rect->y2) {
        uint32_t rows = 0;
        struct vela_staging staging;
        if (!vela_renderer_stage_rows(renderer, row_bytes, (uint32_t)(rect->y2 - row), &rows, &staging)) {
            break;
        }
        const uint8_t *src = data + (size_t)row * stride + (size_t)rect->x1 * bpp;
        if (stride == row_bytes) {
            copy_row(staging.data, src, row_bytes * rows, alpha);
        } else {
            for (uint32_t y = 0; y < rows; ++y) {
                copy_row(staging.data + y * row_bytes, src + y * stride, row_bytes, alpha);
            }
        }
        // An opening panel can start with transparent black. Inspect only
        // our own snapshot, never re-read a mutable client's SHM mapping.
        if (zero && *zero) {
            *zero = staging.data[0] == 0 && memcmp(staging.data, staging.data + 1, row_bytes * rows - 1) == 0;
        }
        const VkBufferImageCopy copy = {
            .bufferOffset = staging.offset,
            .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .imageOffset = { rect->x1, row, 0 },
            .imageExtent = { width, rows, 1 },
        };
        vkCmdCopyBufferToImage(cmd, staging.buffer, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &copy);
        row += (int32_t)rows;
    }
    return row;
}

static bool covers(const struct vela_rect *rects, int count, int width, int height)
{
    return count == 1 && rects[0].x1 <= 0 && rects[0].y1 <= 0 && rects[0].x2 >= width && rects[0].y2 >= height;
}

// Copies the `rects` zones of the `data` pixels into the image, now: the
// caller has reserved the staging (vela_renderer_reserve_upload).
static bool upload(
    struct vela_texture *texture, const uint8_t *data, size_t stride, const struct vela_rect *rects, int count)
{
    struct vela_renderer *renderer = texture->renderer;
    VkCommandBuffer cmd = vela_renderer_upload_commands(renderer);
    if (!cmd) return false;

    to_copy_destination(cmd, texture->image, texture->uploaded);
    bool zero = renderer->vk->lavapipe && texture->format->alpha
        && (texture->transparent_black || covers(rects, count, (int)texture->base.width, (int)texture->base.height));
    bool ok = true;
    for (int i = 0; i < count && ok; ++i) {
        ok = copy_pieces(texture, cmd, texture->image, data, stride, &rects[i], rects[i].y1, &zero) >= rects[i].y2;
    }
    if (vela_vulkan_unusable(renderer->vk)) return false;
    to_shown(cmd, texture->image);
    texture->uploaded = true;
    texture->transparent_black = ok && zero;
    ++renderer->upload_stats.in_place;
    return ok;
}

// An image of ours for a texture: device memory, with its view.
static bool create_image(struct vela_renderer *renderer, const struct vela_pixel_format *format, uint32_t width,
    uint32_t height, VkImage *image, VkDeviceMemory *memory, VkImageView *view)
{
    struct vela_vulkan *vk = renderer->vk;
    *image = VK_NULL_HANDLE;
    *memory = VK_NULL_HANDLE;
    *view = VK_NULL_HANDLE;
    const VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format->unorm,
        .extent = { width, height, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_OPTIMAL,
        .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (!vela_vulkan_result(vk, vkCreateImage(vk->device, &image_info, NULL, image), "vkCreateImage(texture)")) {
        *image = VK_NULL_HANDLE;
        return false;
    }
    VkMemoryRequirements requirements;
    vkGetImageMemoryRequirements(vk->device, *image, &requirements);
    const VkMemoryAllocateInfo alloc_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = vela_vulkan_memory_type(vk, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
    };
    bool ok = alloc_info.memoryTypeIndex != UINT32_MAX
        && vela_vulkan_result(vk, vkAllocateMemory(vk->device, &alloc_info, NULL, memory),
            "vkAllocateMemory(texture)");
    if (!ok) *memory = VK_NULL_HANDLE;
    ok = ok
        && vela_vulkan_result(vk, vkBindImageMemory(vk->device, *image, *memory, 0), "vkBindImageMemory(texture)")
        && create_view(vk, format, *image, view);
    if (!ok) {
        // Nothing of it has reached the GPU yet.
        vkDestroyImage(vk->device, *image, NULL);
        if (*memory) vkFreeMemory(vk->device, *memory, NULL);
        *image = VK_NULL_HANDLE;
        *memory = VK_NULL_HANDLE;
        *view = VK_NULL_HANDLE;
    }
    return ok;
}

// ------------------------------------------------- deferred uploads --
//
// docs/memory-allocation-policy.md, point 6. An upload that doesn't fit in
// what is left of the upload budget when its buffer is committed, or that
// comes while older ones are waiting, is not copied then: the texture locks
// the client's buffer and copies it over the next frames, oldest upload
// first, as far as the budget goes each time. It never shows half of it: the
// pieces go into an image of their own (made for the upload, starting as a
// copy of the image shown when the damage is partial), and the texture
// switches to it only after the last piece. A texture with no content yet
// fills its own image and is not drawn until then.

static void finish_upload(struct vela_texture *texture)
{
    struct vela_upload *upload = &texture->upload;
    wl_list_remove(&upload->link);
    wl_list_init(&upload->link);
    struct wlr_buffer *source = upload->source;
    upload->source = NULL;
    // Last: unlocking may release the buffer to its client.
    wlr_buffer_unlock(source);
}

// An upload that won't be finished: its image goes, the texture keeps what it
// shows.
static void abandon_upload(struct vela_texture *texture, const char *why)
{
    struct vela_upload *upload = &texture->upload;
    struct vela_renderer *renderer = texture->renderer;
    if (why) {
        wlr_log(WLR_ERROR, "Texture: %dx%d upload abandoned: %s", texture->base.width, texture->base.height, why);
    }
    if (upload->image) {
        // Recorded pieces may still be waiting for their submission.
        vela_renderer_retire_image(renderer, upload->image, upload->view, upload->memory);
        upload->image = VK_NULL_HANDLE;
        upload->view = VK_NULL_HANDLE;
        upload->memory = VK_NULL_HANDLE;
    }
    ++renderer->upload_stats.abandoned;
    finish_upload(texture);
}

// The rectangles of `region`, at most VELA_UPLOAD_MAX_RECTS of them.
static int upload_rects(const struct vela_region *region, struct vela_rect *out)
{
    int count = 0;
    const struct vela_rect *rects = vela_region_rectangles(region, &count);
    // Too many little pieces: better a single copy of the rectangle
    // containing them.
    if (count > VELA_UPLOAD_MAX_RECTS) {
        rects = vela_region_extents(region);
        count = 1;
    }
    int kept = 0;
    for (int i = 0; i < count; ++i) {
        if (rects[i].x2 > rects[i].x1 && rects[i].y2 > rects[i].y1) {
            out[kept++] = rects[i];
        }
    }
    return kept;
}

// `buffer` (data, of the texture's format and size) brings `rects` to copy,
// and they don't fit now: it becomes the texture's pending upload, at the end
// of the queue. A pending upload it replaces had a buffer the client sent
// before: that one is released unseen, and what it had left to copy is
// copied from the new buffer instead.
static bool defer_upload(
    struct vela_texture *texture, struct wlr_buffer *buffer, const struct vela_rect *rects, int count)
{
    struct vela_renderer *renderer = texture->renderer;
    struct vela_upload *upload = &texture->upload;
    int width = (int)texture->base.width;
    int height = (int)texture->base.height;
    if (upload->source) {
        // What the shown image lacks: everything the replaced uploads
        // brought, and the new damage.
        struct vela_region region;
        vela_region_init(&region);
        // upload_rects preserves band order or returns a single rectangle.
        struct vela_rect *prior = vela_region_set_size(&region, upload->rect_count);
        bool valid = prior != NULL;
        if (valid) {
            memcpy(prior, upload->rects, (size_t)upload->rect_count * sizeof(*prior));
            vela_region_update_extents(&region);
        }
        for (int i = 0; valid && i < count; ++i) {
            valid = vela_region_union_rect(&region, &region, rects[i].x1, rects[i].y1,
                (unsigned)(rects[i].x2 - rects[i].x1), (unsigned)(rects[i].y2 - rects[i].y1));
        }
        if (!vela_region_ok(valid)) {
            // No memory for the union: the whole buffer is what it lacks.
            vela_region_fini(&region);
            vela_region_init_rect(&region, 0, 0, (unsigned)width, (unsigned)height);
        }
        upload->rect_count = upload_rects(&region, upload->rects);
        vela_region_fini(&region);
        struct wlr_buffer *replaced = upload->source;
        upload->source = wlr_buffer_lock(buffer);
        wl_list_remove(&upload->link);
        wlr_buffer_unlock(replaced);
        ++renderer->upload_stats.replaced;
    } else {
        upload->copy_shown = false;
        if (texture->uploaded) {
            if (!create_image(renderer, texture->format, (uint32_t)width, (uint32_t)height, &upload->image,
                    &upload->memory, &upload->view)) {
                return false;
            }
            upload->copy_shown = !covers(rects, count, width, height);
        }
        memcpy(upload->rects, rects, (size_t)count * sizeof(*rects));
        upload->rect_count = count;
        upload->started = false;
        upload->frames = 0;
        upload->source = wlr_buffer_lock(buffer);
        ++renderer->upload_stats.deferred;
    }
    upload->rect = 0;
    upload->row = upload->rect_count > 0 ? upload->rects[0].y1 : 0;
    wl_list_insert(renderer->uploads.prev, &upload->link);
    return true;
}

void vela_texture_copy(
    VkCommandBuffer cmd, const struct vela_texture *texture, VkImage dst, const VkImageCopy *regions, uint32_t count)
{
    image_barrier(cmd, texture->image, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        SHOWN_STAGES, SHOWN_ACCESS, VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT);
    vkCmdCopyImage(cmd, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        count, regions);
    image_barrier(cmd, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_READ_BIT, SHOWN_STAGES, SHOWN_ACCESS);
}

// The first commands of an upload, or of its next frame: the image it fills
// becomes a copy destination.
static void start_pieces(struct vela_texture *texture, VkCommandBuffer cmd)
{
    struct vela_upload *upload = &texture->upload;
    VkImage dst = upload->image ? upload->image : texture->image;
    if (!upload->started) {
        upload->started = true;
        to_copy_destination(cmd, dst, false);
        if (!upload->copy_shown) return;
        // What the damage leaves out is what is shown now.
        const VkImageCopy copy = {
            .srcSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .dstSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
            .extent = { texture->base.width, texture->base.height, 1 },
        };
        vela_texture_copy(cmd, texture, dst, &copy, 1);
    }
    // Both the initial full copy and pieces from a previous submission
    // can overlap the damaged rows that follow. Order writes on the destination.
    image_barrier(cmd, dst, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        VK_PIPELINE_STAGE_2_COPY_BIT, VK_ACCESS_2_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_2_COPY_BIT,
        VK_ACCESS_2_TRANSFER_WRITE_BIT);
}

// The last piece is recorded: the texture shows the new image from the next
// drawing on, the old one goes when the GPU is done with it.
static void switch_image(struct vela_texture *texture, VkCommandBuffer cmd)
{
    struct vela_renderer *renderer = texture->renderer;
    struct vela_upload *upload = &texture->upload;
    if (upload->image) {
        to_shown(cmd, upload->image);
        vela_renderer_retire_image(renderer, texture->image, texture->view, texture->memory);
        texture->image = upload->image;
        texture->view = upload->view;
        texture->memory = upload->memory;
        upload->image = VK_NULL_HANDLE;
        upload->view = VK_NULL_HANDLE;
        upload->memory = VK_NULL_HANDLE;
    } else {
        to_shown(cmd, texture->image);
    }
    texture->uploaded = true;
    texture->transparent_black = false; // no assumption about a deferred image
    texture->content = ++renderer->upload_content;
    ++renderer->upload_stats.completed;
    wlr_log(WLR_DEBUG, "Texture: %ux%u upload done over %u frame(s)", texture->base.width, texture->base.height,
        upload->frames);
    finish_upload(texture);
}

struct vela_upload_progress vela_renderer_continue_uploads(struct vela_renderer *renderer)
{
    struct vela_upload_progress progress = { 0 };
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    struct vela_texture *texture, *tmp;
    wl_list_for_each_safe (texture, tmp, &renderer->uploads, upload.link) {
        if (vela_vulkan_unusable(renderer->vk)) break;
        struct vela_upload *upload = &texture->upload;
        uint32_t bpp = texture->format->bytes_per_pixel;
        if (upload->rect < upload->rect_count) {
            // Not even its next row fits: the oldest waits, and the newer
            // ones wait behind it.
            const struct vela_rect *rect = &upload->rects[upload->rect];
            const struct vela_rect next = { rect->x1, upload->row, rect->x2, upload->row + 1 };
            if (!vela_renderer_reserve_upload(renderer, &next, 1, bpp)) break;
        }
        if (!cmd && !(cmd = vela_renderer_upload_commands(renderer))) break;
        void *data = NULL;
        uint32_t drm_format = 0;
        size_t stride = 0;
        if (!wlr_buffer_begin_data_ptr_access(upload->source, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &drm_format,
                &stride)) {
            abandon_upload(texture, "the buffer can't be read any more");
            continue;
        }
        if (drm_format != texture->format->drm) {
            wlr_buffer_end_data_ptr_access(upload->source);
            abandon_upload(texture, "the buffer changed format");
            continue;
        }
        if (upload->source->width != (int)texture->base.width || upload->source->height != (int)texture->base.height
            || !vela_shm_layout_valid(upload->source->width, upload->source->height, stride, bpp)) {
            wlr_buffer_end_data_ptr_access(upload->source);
            abandon_upload(texture, "the buffer's rows don't hold its pixels");
            continue;
        }
        start_pieces(texture, cmd);
        VkImage image = upload->image ? upload->image : texture->image;
        while (upload->rect < upload->rect_count) {
            const struct vela_rect *rect = &upload->rects[upload->rect];
            upload->row = copy_pieces(texture, cmd, image, data, stride, rect, upload->row, NULL);
            if (upload->row < rect->y2) break; // the budget is used up
            if (++upload->rect < upload->rect_count) upload->row = upload->rects[upload->rect].y1;
        }
        wlr_buffer_end_data_ptr_access(upload->source);
        ++upload->frames;
        if (upload->rect < upload->rect_count) break; // the oldest waits: the newer ones wait behind it
        switch_image(texture, cmd);
        ++progress.completed;
    }
    // Submit even when this call recorded nothing: earlier in-place uploads
    // may still have commands waiting, including during direct scanout.
    // Their staging chunks only become reusable after submission.
    if (!vela_renderer_flush_uploads(renderer)) {
        wlr_log(WLR_ERROR, "Texture: can't submit the uploads");
    }
    progress.pending = wl_list_length(&renderer->uploads);
    return progress;
}

static bool shm_format_supported(const struct vela_vulkan *vk, uint32_t drm)
{
    for (int i = 0; i < vk->shm_format_count; ++i) {
        if (vk->shm_formats[i] == drm) {
            return true;
        }
    }
    return false;
}

static struct wlr_texture *upload_buffer(struct vela_renderer *renderer, struct wlr_buffer *buffer)
{
    void *data = NULL;
    uint32_t drm_format = 0;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &drm_format, &stride)) {
        return NULL;
    }
    struct vela_vulkan *vk = renderer->vk;
    const struct vela_pixel_format *format = vela_pixel_format_from_drm(drm_format);
    if (!format || !shm_format_supported(vk, drm_format)) {
        wlr_buffer_end_data_ptr_access(buffer);
        wlr_log(WLR_DEBUG, "Texture: format 0x%08x not supported", drm_format);
        return NULL;
    }
    // Every copy below reads rows of width * bpp bytes, stride apart.
    if (!vela_shm_layout_valid(buffer->width, buffer->height, stride, format->bytes_per_pixel)) {
        wlr_buffer_end_data_ptr_access(buffer);
        wlr_log(WLR_ERROR, "Texture: %dx%d buffer with stride %zu refused", buffer->width, buffer->height, stride);
        return NULL;
    }
    struct vela_extent max = vela_vulkan_shm_max_extent(vk, drm_format);
    // A row must fit in one upload piece: at the limits drivers report (up
    // to 32768 pixels of 8 bytes, 256 KiB) it always does.
    uint32_t piece_width = VELA_UPLOAD_PIECE_BYTES / format->bytes_per_pixel;
    if (max.width > piece_width) max.width = piece_width;
    if (!extent_allowed(renderer, buffer, buffer->width, buffer->height, max, false)) {
        wlr_buffer_end_data_ptr_access(buffer);
        return NULL;
    }

    struct vela_texture *texture = new_texture(renderer, format, buffer->width, buffer->height);
    bool ok = create_image(renderer, format, (uint32_t)buffer->width, (uint32_t)buffer->height, &texture->image,
        &texture->memory, &texture->view);
    if (ok) {
        const struct vela_rect whole = { 0, 0, buffer->width, buffer->height };
        if (wl_list_empty(&renderer->uploads)
            && vela_renderer_reserve_upload(renderer, &whole, 1, format->bytes_per_pixel)) {
            ok = upload(texture, data, stride, &whole, 1);
        } else {
            ok = !vela_vulkan_unusable(vk) && defer_upload(texture, buffer, &whole, 1);
        }
    }
    wlr_buffer_end_data_ptr_access(buffer);
    if (!ok) {
        wlr_log(WLR_ERROR, "Texture: can't upload a %dx%d buffer", buffer->width, buffer->height);
        retire(texture);
        return NULL;
    }
    return &texture->base;
}

// The app drew again (in this buffer or another of the same format and size):
// only the changed part is copied again.
static bool update_from_buffer(struct wlr_texture *wlr, struct wlr_buffer *buffer, const pixman_region32_t *damage)
{
    struct vela_texture *texture = (struct vela_texture *)wlr;
    struct vela_renderer *renderer = texture->renderer;
    if (!renderer || vela_vulkan_unusable(renderer->vk) || texture->foreign || buffer->width != (int)wlr->width
        || buffer->height != (int)wlr->height) {
        return false;
    }
    void *data = NULL;
    uint32_t drm_format = 0;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_READ, &data, &drm_format, &stride)) {
        return false;
    }
    bool ok = drm_format == texture->format->drm
        && vela_shm_layout_valid(buffer->width, buffer->height, stride, texture->format->bytes_per_pixel);
    if (ok) {
        struct vela_region region;
        vela_region_init(&region);
        if ((!texture->uploaded && !texture->upload.source) || !damage
            || !vela_region_ok(vela_region_from_wlr(&region, damage)
                && vela_region_intersect_rect(
                    &region, &region, 0, 0, (unsigned)buffer->width, (unsigned)buffer->height))) {
            // First upload abandoned or damage unavailable: copy the whole buffer.
            vela_region_fini(&region);
            vela_region_init_rect(&region, 0, 0, (unsigned)buffer->width, (unsigned)buffer->height);
        }
        struct vela_rect rects[VELA_UPLOAD_MAX_RECTS];
        int count = upload_rects(&region, rects);
        vela_region_fini(&region);
        if (texture->upload.source) {
            ok = defer_upload(texture, buffer, rects, count); // replaces the pending one
        } else if (count > 0) {
            // Oldest first: while uploads wait, a new one waits behind them.
            if (wl_list_empty(&renderer->uploads)
                && vela_renderer_reserve_upload(renderer, rects, count, texture->format->bytes_per_pixel)) {
                ok = upload(texture, data, stride, rects, count);
            } else {
                ok = !vela_vulkan_unusable(renderer->vk) && defer_upload(texture, buffer, rects, count);
            }
        }
    }
    wlr_buffer_end_data_ptr_access(buffer);
    return ok;
}

bool vela_texture_shown(struct wlr_texture *wlr)
{
    struct vela_texture *texture = vela_texture_from_wlr_texture(wlr);
    return !texture || texture->foreign || texture->uploaded;
}

uint64_t vela_texture_content(struct wlr_texture *wlr)
{
    struct vela_texture *texture = vela_texture_from_wlr_texture(wlr);
    return texture ? texture->content : 0;
}

// ------------------------------------------------------- pixel readback --

// Record the identical image/host barriers for synchronous and deferred reads.
static VkCommandBuffer record_readback(struct vela_texture *texture, const struct wlr_box *box,
    const struct vela_staging *staging, size_t row_bytes)
{
    struct vela_renderer *renderer = texture->renderer;
    struct vela_vulkan *vk = renderer->vk;
    VkCommandBuffer cmd = vela_renderer_begin_commands(renderer);
    if (!cmd) {
        return VK_NULL_HANDLE;
    }
    VkImageLayout rest_layout = texture->foreign ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    uint32_t foreign_family = texture->foreign ? VK_QUEUE_FAMILY_FOREIGN_EXT : VK_QUEUE_FAMILY_IGNORED;
    uint32_t own_family = texture->foreign ? vk->queue_family : VK_QUEUE_FAMILY_IGNORED;
    const VkImageMemoryBarrier2 before = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = texture->foreign ? VK_PIPELINE_STAGE_2_NONE
                                         : (VK_PIPELINE_STAGE_2_COPY_BIT | VK_PIPELINE_STAGE_2_FRAGMENT_SHADER_BIT),
        .srcAccessMask = texture->foreign ? VK_ACCESS_2_NONE : VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .dstAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .oldLayout = rest_layout,
        .newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .srcQueueFamilyIndex = foreign_family,
        .dstQueueFamilyIndex = own_family,
        .image = texture->image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    const VkDependencyInfo before_dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &before,
    };
    vkCmdPipelineBarrier2(cmd, &before_dependency);
    const VkBufferImageCopy copy = {
        .bufferOffset = staging->offset,
        .imageSubresource = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 },
        .imageOffset = { box->x, box->y, 0 },
        .imageExtent = { (uint32_t)box->width, (uint32_t)box->height, 1 },
    };
    vkCmdCopyImageToBuffer(cmd, texture->image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, staging->buffer, 1, &copy);
    const VkImageMemoryBarrier2 after = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_READ_BIT,
        .dstStageMask = texture->foreign ? VK_PIPELINE_STAGE_2_NONE : SHOWN_STAGES,
        .dstAccessMask = texture->foreign ? VK_ACCESS_2_NONE : SHOWN_ACCESS,
        .oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        .newLayout = rest_layout,
        .srcQueueFamilyIndex = own_family,
        .dstQueueFamilyIndex = foreign_family,
        .image = texture->image,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    // The copy into the buffer must be visible to the CPU.
    const VkBufferMemoryBarrier2 host_barrier = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2,
        .srcStageMask = VK_PIPELINE_STAGE_2_COPY_BIT,
        .srcAccessMask = VK_ACCESS_2_TRANSFER_WRITE_BIT,
        .dstStageMask = VK_PIPELINE_STAGE_2_HOST_BIT,
        .dstAccessMask = VK_ACCESS_2_HOST_READ_BIT,
        .srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED,
        .buffer = staging->buffer,
        .offset = staging->offset,
        .size = row_bytes * (size_t)box->height,
    };
    const VkDependencyInfo after_dependency = {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = 1,
        .pBufferMemoryBarriers = &host_barrier,
        .imageMemoryBarrierCount = 1,
        .pImageMemoryBarriers = &after,
    };
    vkCmdPipelineBarrier2(cmd, &after_dependency);

    return cmd;
}

static enum readback_alpha opaque_alpha_for(const struct vela_pixel_format *src, const struct vela_pixel_format *dst)
{
    if (src->alpha || !dst->alpha) return READBACK_ALPHA_NONE;
    switch (dst->unorm) {
    case VK_FORMAT_B8G8R8A8_UNORM:
    case VK_FORMAT_R8G8B8A8_UNORM:
        return READBACK_ALPHA_8;
    case VK_FORMAT_A2R10G10B10_UNORM_PACK32:
    case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
        return READBACK_ALPHA_2;
    case VK_FORMAT_R16G16B16A16_SFLOAT:
        return READBACK_ALPHA_HALF;
    default:
        return READBACK_ALPHA_NONE;
    }
}

static void copy_row(uint8_t *restrict dst, const uint8_t *restrict src, size_t bytes, enum readback_alpha alpha)
{
    size_t copied;
    if (alpha == READBACK_ALPHA_NONE) {
        memcpy(dst, src, bytes);
        return;
    } else if (alpha == READBACK_ALPHA_HALF) {
        const uint16_t one = 0x3c00; // IEEE 754 binary16 1.0
        const size_t pixels = bytes / 8;
        for (size_t i = 0; i < pixels; ++i) {
            const size_t x = i * 8;
            memcpy(dst + x, src + x, 6);
            memcpy(dst + x + 6, &one, sizeof(one));
        }
        copied = pixels * 8;
    } else {
        const uint32_t mask = alpha == READBACK_ALPHA_8 ? UINT32_C(0xff000000) : UINT32_C(0xc0000000);
        // Copy and make opaque in one pass. A memcpy followed by in-place
        // alpha fixup reads/writes the whole destination a second time.
        // Staging and client mappings are disjoint; memcpy word accesses keep
        // unaligned rows and strict aliasing valid and allow vectorization.
        // Packed 10-bit pixels share the last byte with a color channel.
        // Use native pixel words and preserve every RGB bit, including on an
        // unaligned client row.
        const size_t pixels = bytes / sizeof(mask);
        for (size_t i = 0; i < pixels; ++i) {
            const size_t x = i * sizeof(mask);
            uint32_t pixel;
            memcpy(&pixel, src + x, sizeof(pixel));
            pixel |= mask;
            memcpy(dst + x, &pixel, sizeof(pixel));
        }
        copied = pixels * sizeof(mask);
    }
    // Callers use whole-pixel rows. Still bound every conversion by the
    // complete pixel count, preserving any partial final pixel verbatim.
    if (copied < bytes) {
        memcpy(dst + copied, src + copied, bytes - copied);
    }
}

// Recording failed before submission: release this readback-only chunk's
// reservation. Other pending CPU readers still prevent reuse of its storage.
static void discard_readback_staging(struct vela_renderer *renderer, const struct vela_staging *staging)
{
    for (int i = 0; i < renderer->staging_count; ++i) {
        struct staging_chunk *chunk = &renderer->staging[i];
        if (chunk->buffer == staging->buffer) {
            assert(chunk->readback && chunk->point == UINT64_MAX);
            chunk->point = renderer->last_point;
            return;
        }
    }
    abort();
}

// Both the upload queue and a pending readback hold a lock on the source
// buffer. A target with a failed copy has no readable destination format.
static const struct vela_target *readable_target(struct vela_renderer *renderer, struct wlr_buffer *src)
{
    const struct vela_target *target = vela_renderer_find_target(renderer, src);
    if (!target || !target->initialized || !target->pixels || target->drm_format == DRM_FORMAT_INVALID
        || target->width != (uint32_t)src->width || target->height != (uint32_t)src->height)
        return NULL;
    return target;
}

// wlroots can read a cursor or legacy capture immediately while uploads
// are queued. Only a completed internal target has pixels to offer.
static bool read_pending_target(struct vela_texture *texture, const struct wlr_texture_read_pixels_options *options,
    const struct vela_pixel_format *wanted, const struct wlr_box *box)
{
    if (!texture->renderer->vk->lavapipe || !texture->upload.source) return false;
    const struct vela_target *target = readable_target(texture->renderer, texture->upload.source);
    size_t bpp = texture->format->bytes_per_pixel;
    if (!target || target->drm_format != texture->format->drm || box->x < 0 || box->y < 0
        || (int64_t)box->x + box->width > target->width || (int64_t)box->y + box->height > target->height
        || !options->data || !options->stride || (uint64_t)options->dst_x + box->width > options->stride / bpp
        || (uint64_t)options->dst_y + box->height > SIZE_MAX / options->stride)
        return false;
    uint8_t *dst = wlr_texture_read_pixel_options_get_data(options);
    const uint8_t *src = target->pixels + (size_t)box->y * target->stride + (size_t)box->x * bpp;
    for (int y = 0; y < box->height; ++y) {
        copy_row(dst + (size_t)y * options->stride, src + (size_t)y * target->stride, (size_t)box->width * bpp,
            opaque_alpha_for(texture->format, wanted));
    }
    return true;
}

// wlroots' texture API remains synchronous for legacy screencopy and other
// consumers. Never return from it while the caller's pixels are unfinished.
static bool read_pixels(struct wlr_texture *wlr, const struct wlr_texture_read_pixels_options *options)
{
    struct vela_texture *texture = (struct vela_texture *)wlr;
    struct vela_renderer *renderer = texture->renderer;
    if (!renderer || vela_vulkan_unusable(renderer->vk)) return false;
    const struct vela_pixel_format *wanted = vela_pixel_format_from_drm(options->format);
    if (!wanted || wanted->unorm != texture->format->unorm) {
        return false;
    }
    struct wlr_box box;
    wlr_texture_read_pixels_options_get_src_box(options, wlr, &box);
    if (box.width <= 0 || box.height <= 0) return false;
    if (!vela_texture_shown(wlr)) return read_pending_target(texture, options, wanted, &box);
    size_t row_bytes = (size_t)box.width * texture->format->bytes_per_pixel;
    struct vela_staging staging;
    if (!vela_renderer_stage_readback(renderer, row_bytes * (size_t)box.height, &staging)) {
        return false;
    }
    VkCommandBuffer cmd = record_readback(texture, &box, &staging, row_bytes);
    if (!cmd) {
        discard_readback_staging(renderer, &staging);
        return false;
    }

    // A dmabuf: first wait for whoever is writing it; afterwards, whoever
    // wants to write it will wait for our read.
    int waits[1] = { -1 };
    int wait_count = 0;
    if (texture->foreign) {
        struct dma_buf_export_sync_file request = { .flags = DMA_BUF_SYNC_READ, .fd = -1 };
        if (ioctl(texture->dmabuf_fd, DMA_BUF_IOCTL_EXPORT_SYNC_FILE, &request) == 0 && request.fd >= 0) {
            waits[wait_count++] = request.fd;
        }
    }
    int release_fd = -1;
    uint64_t point = vela_renderer_submit(renderer, cmd, waits, wait_count, texture->foreign ? &release_fd : NULL);
    if (point == 0) {
        return false;
    }
    if (release_fd >= 0) {
        struct dma_buf_import_sync_file request = { .flags = DMA_BUF_SYNC_READ, .fd = release_fd };
        ioctl(texture->dmabuf_fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request);
        close(release_fd);
    }
    if (!vela_renderer_wait(renderer, point)) return false;

    uint8_t *dst = wlr_texture_read_pixel_options_get_data(options);
    for (int y = 0; y < box.height; ++y) {
        copy_row(dst + (size_t)y * options->stride, staging.data + (size_t)y * row_bytes,
            row_bytes, opaque_alpha_for(texture->format, wanted));
    }
    return true;
}

// One aggregate CPU time budget across all clients. A one-shot timerfd yields
// through epoll after each slice, without imposing a 1 ms sleep per 512 KiB.
// Idle callbacks instead drain in one dispatch and recreate the original stall.
#define READBACK_SLICE_NS 500000
#define READBACK_YIELD_NS 50000
#define READBACK_POLL_NS 200000
#define READBACK_TIMEOUT_NS (5LL * VELA_NS_PER_SEC)

struct vela_readback {
    struct vela_renderer *renderer;
    struct wlr_texture *texture;
    struct wlr_buffer *src;
    struct wlr_buffer *dst;
    struct vela_staging staging;
    uint64_t point;
    const uint8_t *src_pixels;
    size_t row_bytes, bytes, stride, src_stride;
    uint32_t format;
    int row;
    enum readback_alpha alpha;
    int64_t started;
    void (*done)(void *data, bool ok);
    void *data;
};

static void pin_staging(struct vela_renderer *renderer, VkBuffer buffer, bool pin)
{
    for (int i = 0; i < renderer->staging_count; ++i) {
        struct staging_chunk *chunk = &renderer->staging[i];
        if (chunk->buffer == buffer) {
            if (pin) {
                ++chunk->readers;
            } else {
                assert(chunk->readers > 0);
                --chunk->readers;
            }
            return;
        }
    }
    abort(); // a reserved slice must never have been collected
}

static void remove_readback_timer(struct vela_renderer *renderer)
{
    if (renderer->readback_timer) {
        wl_event_source_remove(renderer->readback_timer);
        renderer->readback_timer = NULL;
        close(renderer->readback_fd);
        renderer->readback_fd = -1;
    }
}

static bool arm_readback_timer(struct vela_renderer *renderer, long delay_ns)
{
    const struct itimerspec when = { .it_value = { .tv_nsec = delay_ns } };
    return timerfd_settime(renderer->readback_fd, 0, &when, NULL) == 0;
}

void vela_readback_cancel(struct vela_readback *readback)
{
    if (!readback) {
        return;
    }
    struct vela_renderer *renderer = readback->renderer;
    const size_t count = renderer->readback_count;
    if (count == 0 || count > VELA_READBACK_MAX_JOBS) {
        abort(); // the queue must contain this live request
    }
    size_t index = 0;
    while (index < count && renderer->readbacks[index] != readback) ++index;
    if (index == count) abort();
    for (size_t i = index + 1; i < count; ++i) {
        renderer->readbacks[i - 1] = renderer->readbacks[i];
    }
    renderer->readbacks[count - 1] = NULL;
    renderer->readback_count = count - 1;
    if (index < renderer->readback_next) --renderer->readback_next;
    if (renderer->readback_next >= renderer->readback_count) renderer->readback_next = 0;
    if (readback->done) ++renderer->readback_cancelled;
    renderer->readback_bytes -= readback->bytes;
    if (readback->staging.buffer) pin_staging(renderer, readback->staging.buffer, false);
    // GPU lifetime still follows the submission point, even on cancellation.
    wlr_texture_destroy(readback->texture);
    wlr_buffer_unlock(readback->src);
    wlr_buffer_unlock(readback->dst);
    free(readback);
    if (!renderer->readback_count) remove_readback_timer(renderer);
}

// failure: NULL when the pixels are in place, otherwise why they aren't
// (in the log: a capture that fails says nothing else to its client).
static void finish_readback(struct vela_readback *readback, enum wlr_log_importance level, const char *failure)
{
    assert(readback->dst);
    void (*done)(void *, bool) = readback->done;
    void *data = readback->data;
    const bool ok = !failure;
    if (ok) {
        ++readback->renderer->readback_completed;
    } else {
        ++readback->renderer->readback_failed;
        wlr_log(level, "Readback %dx%d failed after %.1f ms (row %d): %s", readback->dst->width,
            readback->dst->height, (double)(vela_now_ns() - readback->started) / 1e6, readback->row, failure);
    }
    readback->done = NULL;
    vela_readback_cancel(readback);
    done(data, ok);
}

static void fail_readbacks(struct vela_renderer *renderer, enum wlr_log_importance level, const char *failure)
{
    while (renderer->readback_count > 0) {
        finish_readback(renderer->readbacks[renderer->readback_count - 1], level, failure);
    }
}

void vela_renderer_cancel_readbacks(struct vela_renderer *renderer)
{
    fail_readbacks(renderer, WLR_INFO, "cancelled (screen locked or renderer destroyed)");
}

struct vela_readback_stats vela_renderer_readback_stats(const struct vela_renderer *renderer)
{
    return (struct vela_readback_stats) { renderer->readback_count, renderer->readback_bytes,
        renderer->readback_completed, renderer->readback_cancelled, renderer->readback_failed,
        renderer->readback_rejected, renderer->readback_submitted };
}

static struct vela_readback *shared_readback(struct vela_renderer *renderer,
    struct wlr_buffer *src, size_t row_bytes)
{
    for (size_t i = 0; i < renderer->readback_count; ++i) {
        struct vela_readback *readback = renderer->readbacks[i];
        if (readback->src == src && readback->row_bytes == row_bytes) return readback;
    }
    return NULL;
}

static int dispatch_readback(int fd, uint32_t mask, void *data)
{
    struct vela_renderer *renderer = data;
    uint64_t expirations;
    if (!(mask & WL_EVENT_READABLE) || read(fd, &expirations, sizeof(expirations)) != sizeof(expirations)) {
        // A new request in the same epoll batch (two outputs captured at
        // once) re-armed the timer after epoll saw it expire: timerfd_settime
        // resets the count and the read finds nothing. The new expiry
        // dispatches again; failing here dropped every queued capture.
        if ((mask & WL_EVENT_READABLE) && (errno == EAGAIN || errno == EINTR)) {
            return 0;
        }
        fail_readbacks(renderer, WLR_ERROR, "timer error");
        return 0;
    }
    uint64_t completed = 0;
    if (vela_vulkan_unusable(renderer->vk)
        || (!renderer->vk->lavapipe
            && !vela_vulkan_result(renderer->vk,
                vkGetSemaphoreCounterValue(renderer->vk->device, renderer->timeline, &completed),
                "vkGetSemaphoreCounterValue(readback)"))) {
        fail_readbacks(renderer, WLR_ERROR, "GPU timeline unavailable");
        return 0;
    }
    long delay = READBACK_POLL_NS;
    // Find a GPU-ready job rather than making ready clients wait behind one
    // still executing. At most one CPU slice is copied in this dispatch.
    for (size_t i = 0; i < renderer->readback_count; ++i) {
        struct vela_readback *readback = renderer->readbacks[renderer->readback_next];
        renderer->readback_next = (renderer->readback_next + 1) % renderer->readback_count;
        if (vela_now_ns() - readback->started > READBACK_TIMEOUT_NS) {
            finish_readback(readback, WLR_ERROR,
                completed < readback->point ? "GPU copy timed out" : "CPU copy timed out");
            break;
        }
        if (completed < readback->point) continue;
        assert(readback->dst);
        delay = READBACK_YIELD_NS;
        int64_t start = vela_now_ns();
        void *pixels = NULL;
        uint32_t format = 0;
        size_t stride = 0;
        const char *failure = NULL;
        if (!wlr_buffer_begin_data_ptr_access(readback->dst, WLR_BUFFER_DATA_PTR_ACCESS_WRITE,
                &pixels, &format, &stride)) {
            failure = "destination buffer not accessible";
        } else {
            if (!pixels || format != readback->format || stride != readback->stride) {
                failure = "destination format or stride changed";
            } else {
                do {
                    copy_row((uint8_t *)pixels + (size_t)readback->row * stride,
                        readback->src_pixels + (size_t)readback->row * readback->src_stride, readback->row_bytes,
                        readback->alpha);
                    ++readback->row;
                } while (readback->row < readback->dst->height && vela_now_ns() - start < READBACK_SLICE_NS);
            }
            // Every wl_shm access (including SIGBUS protection) stays on this
            // thread. No worker dereferences a Wayland client's mapping.
            wlr_buffer_end_data_ptr_access(readback->dst);
        }
        if (failure || readback->row == readback->dst->height) {
            finish_readback(readback, WLR_ERROR, failure);
        }
        break;
    }
    // Terminal callbacks can remove the timer when the queue becomes empty.
    // Do not inspect the retired request or arm a removed event source.
    if (renderer->readback_count && !arm_readback_timer(renderer, delay)) {
        fail_readbacks(renderer, WLR_ERROR, "timer error");
    }
    return 0;
}

// A locked swapchain buffer keeps both the image and its contents alive.
// On Lavapipe the host already waited for rendering at submission. Read the
// mapped rows directly in the normal bounded slices, without another upload.
static bool prepare_readback(struct vela_readback *readback, const struct vela_pixel_format *wanted)
{
    struct vela_renderer *renderer = readback->renderer;
    struct wlr_buffer *src = readback->src;
    if (renderer->vk->lavapipe) {
        const struct vela_target *target = readable_target(renderer, src);
        if (!target) return false;
        const struct vela_pixel_format *source = vela_pixel_format_from_drm(target->drm_format);
        if (!source || wanted->unorm != source->unorm) return false;
        readback->src_pixels = target->pixels;
        readback->src_stride = target->stride;
        readback->alpha = opaque_alpha_for(source, wanted);
        return true;
    }

    struct wlr_texture *wlr = wlr_texture_from_buffer(&renderer->base, src);
    struct vela_texture *texture = vela_texture_from_wlr_texture(wlr);
    if (!texture || wanted->unorm != texture->format->unorm) {
        if (wlr) wlr_texture_destroy(wlr);
        return false;
    }
    size_t row_bytes = readback->row_bytes;
    struct vela_readback *shared = shared_readback(renderer, src, row_bytes);
    if (shared) {
        readback->staging = shared->staging;
    } else if (!vela_renderer_stage_readback(renderer, readback->bytes, &readback->staging)) {
        wlr_texture_destroy(wlr);
        return false;
    }
    // Unlike the synchronous pool's GPU reservation, this CPU reservation
    // survives GPU completion, collection, and further renderer submissions.
    pin_staging(renderer, readback->staging.buffer, true);
    // Contract: src was drawn by THIS renderer (output/cursor/window swapchain),
    // never a directly scanned-out client buffer. Its producer and this copy
    // have explicit GPU timeline dependencies in both directions. Keeping the
    // texture locked prevents normal reuse; the dependency on this copy also
    // protects reuse after cancellation. No CPU or external fence wait is used.
    uint64_t point = shared ? shared->point : 0;
    if (!shared) {
        const struct wlr_box box = { 0, 0, src->width, src->height };
        VkCommandBuffer cmd = record_readback(texture, &box, &readback->staging, row_bytes);
        if (!cmd) discard_readback_staging(renderer, &readback->staging);
        point = cmd ? vela_renderer_submit_readback(renderer, cmd) : 0;
        if (point) ++renderer->readback_submitted;
    }
    if (!point) {
        pin_staging(renderer, readback->staging.buffer, false);
        wlr_texture_destroy(wlr);
        return false;
    }
    readback->texture = wlr;
    readback->point = point;
    readback->src_pixels = readback->staging.data;
    readback->src_stride = row_bytes;
    readback->alpha = opaque_alpha_for(texture->format, wanted);
    return true;
}

struct vela_readback *vela_renderer_readback(struct vela_renderer *renderer, struct wl_event_loop *loop,
    struct wlr_buffer *src, struct wlr_buffer *dst, void (*done)(void *, bool), void *data)
{
    if (vela_vulkan_unusable(renderer->vk)) return NULL;
    if (src->width != dst->width || src->height != dst->height || src->width <= 0 || src->height <= 0) {
        return NULL;
    }
    if (renderer->readback_count >= VELA_READBACK_MAX_JOBS) {
        ++renderer->readback_rejected;
        return NULL;
    }
    void *pixels = NULL;
    uint32_t format = 0;
    size_t stride = 0;
    if (!wlr_buffer_begin_data_ptr_access(dst, WLR_BUFFER_DATA_PTR_ACCESS_WRITE, &pixels, &format, &stride)) {
        return NULL;
    }
    wlr_buffer_end_data_ptr_access(dst);
    const struct vela_pixel_format *wanted = vela_pixel_format_from_drm(format);
    if (!wanted || !vela_shm_layout_valid(src->width, src->height, stride, wanted->bytes_per_pixel)) {
        return NULL;
    }
    size_t row_bytes = (size_t)src->width * wanted->bytes_per_pixel;
    if ((size_t)src->height > VELA_READBACK_MAX_BYTES / row_bytes) {
        return NULL;
    }
    size_t bytes = row_bytes * (size_t)src->height;
    if (bytes > VELA_READBACK_MAX_BYTES - renderer->readback_bytes) {
        ++renderer->readback_rejected;
        return NULL;
    }
    struct vela_readback *readback = VELA_NEW(struct vela_readback);
    if (!renderer->readback_timer) {
        renderer->readback_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
        if (renderer->readback_fd >= 0) {
            renderer->readback_timer = wl_event_loop_add_fd(loop, renderer->readback_fd,
                WL_EVENT_READABLE, dispatch_readback, renderer);
            if (!renderer->readback_timer) {
                close(renderer->readback_fd);
                renderer->readback_fd = -1;
            }
        }
    }
    readback->renderer = renderer;
    readback->src = wlr_buffer_lock(src);
    readback->dst = wlr_buffer_lock(dst);
    readback->row_bytes = row_bytes;
    readback->bytes = bytes;
    readback->stride = stride;
    readback->format = format;
    if (!renderer->readback_timer || !prepare_readback(readback, wanted)) {
        if (renderer->readback_timer && !renderer->readback_count) remove_readback_timer(renderer);
        wlr_buffer_unlock(readback->src);
        wlr_buffer_unlock(readback->dst);
        free(readback);
        return NULL;
    }
    readback->started = vela_now_ns();
    readback->done = done;
    readback->data = data;
    renderer->readbacks[renderer->readback_count++] = readback;
    renderer->readback_bytes += bytes;
    if (!arm_readback_timer(renderer, READBACK_YIELD_NS)) {
        readback->done = NULL;
        ++renderer->readback_failed;
        vela_readback_cancel(readback);
        return NULL;
    }
    return readback;
}

static uint32_t preferred_read_format(struct wlr_texture *wlr)
{
    return ((struct vela_texture *)wlr)->format->drm;
}

static const struct wlr_texture_impl texture_impl = {
    .update_from_buffer = update_from_buffer,
    .read_pixels = read_pixels,
    .preferred_read_format = preferred_read_format,
    .destroy = texture_destroy,
};

struct wlr_texture *vela_texture_create(struct vela_renderer *renderer, struct wlr_buffer *buffer)
{
    if (vela_vulkan_unusable(renderer->vk)) return NULL;
    struct wlr_dmabuf_attributes dmabuf;
    if (!renderer->vk->lavapipe && wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
        return import_dmabuf(renderer, buffer, &dmabuf);
    }
    return upload_buffer(renderer, buffer);
}

void vela_texture_release(struct vela_texture *texture, bool gpu_done)
{
    VkDevice device = texture->renderer->vk->device;
    struct vela_upload *upload = &texture->upload;
    if (!gpu_done) {
        // The GPU may still read them: process exit reclaims them.
        upload->image = texture->image = VK_NULL_HANDLE;
    }
    if (upload->image) {
        vkDestroyImageView(device, upload->view, NULL);
        vkDestroyImage(device, upload->image, NULL);
        vkFreeMemory(device, upload->memory, NULL);
        upload->image = VK_NULL_HANDLE;
        upload->view = VK_NULL_HANDLE;
        upload->memory = VK_NULL_HANDLE;
    }
    if (texture->image) {
        vkDestroyImageView(device, texture->view, NULL);
        vkDestroyImage(device, texture->image, NULL);
        vkFreeMemory(device, texture->memory, NULL);
        texture->view = VK_NULL_HANDLE;
        texture->image = VK_NULL_HANDLE;
        texture->memory = VK_NULL_HANDLE;
    }
    if (texture->buffer) {
        wlr_addon_finish(&texture->addon);
    }
    texture->renderer = NULL;
    // Last: releasing the source can destroy this texture synchronously.
    if (upload->source) finish_upload(texture);
}
