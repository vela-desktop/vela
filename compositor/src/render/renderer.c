// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The renderer: GPU submissions with a timeline, what must be destroyed once
// the GPU is done, staging memory for uploads, pipelines, blur images, GPU
// times and the wlr_renderer wlroots sees.

#include "render/render.h"
#include "alloc/alloc.h"
#include "render/wait_arrays.h"
#include "sync.h"

#include "util.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <inttypes.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <wlr/render/drm_syncobj.h>
#include <wlr/util/log.h>
#include <xf86drm.h>

static const uint32_t quad_vert[] = {
#include "quad.vert.spv.inc"
};
static const uint32_t texture_frag[] = {
#include "texture.frag.spv.inc"
};
static const uint32_t rect_frag[] = {
#include "rect.frag.spv.inc"
};
static const uint32_t shadow_frag[] = {
#include "shadow.frag.spv.inc"
};
static const uint32_t blur_down_frag[] = {
#include "blur_down.frag.spv.inc"
};
static const uint32_t blur_up_frag[] = {
#include "blur_up.frag.spv.inc"
};
static const uint32_t blur_mix_frag[] = {
#include "blur_mix.frag.spv.inc"
};

// Readback chunks: at least this large (one per capture, of its size, within
// VELA_READBACK_MAX_BYTES). Upload chunks are all VELA_UPLOAD_PIECE_BYTES.
#define STAGING_CHUNK_SIZE (8 * 1024 * 1024)
#define IDLE_STAGING_CHUNKS_KEPT 2

static const struct wlr_renderer_impl renderer_impl;
static const struct wlr_addon_interface target_addon_impl;

struct wlr_renderer *vela_renderer_wlr(struct vela_renderer *renderer)
{
    return &renderer->base;
}

int vela_renderer_render_fd(const struct vela_renderer *renderer)
{
    return renderer->vk->render_fd;
}

const struct wlr_drm_format_set *vela_renderer_render_formats(const struct vela_renderer *renderer)
{
    return &renderer->vk->render_formats;
}

const struct wlr_drm_format_set *vela_renderer_texture_formats(const struct vela_renderer *renderer)
{
    return renderer->vk->lavapipe ? &renderer->shm_formats : &renderer->vk->texture_formats;
}

struct wlr_drm_syncobj_timeline *vela_renderer_sync_timeline(const struct vela_renderer *renderer)
{
    return renderer->sync_timeline;
}

// -------------------------------------------------------------- creation --

static bool create_samplers_and_layout(struct vela_renderer *r)
{
    VkDevice device = r->vk->device;
    // Nearest for 1:1 copies (exact sharpness, §3.3); bilinear for the rest
    // (bicubic is in the shader).
    for (int linear = 0; linear < 2; ++linear) {
        const VkSamplerCreateInfo info = {
            .sType = VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO,
            .magFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
            .minFilter = linear ? VK_FILTER_LINEAR : VK_FILTER_NEAREST,
            .mipmapMode = VK_SAMPLER_MIPMAP_MODE_NEAREST,
            .addressModeU = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeV = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
            .maxLod = 0.25f,
        };
        if (!vela_vulkan_result(r->vk, vkCreateSampler(device, &info, NULL, linear ? &r->linear : &r->nearest),
                "vkCreateSampler")) {
            return false;
        }
    }

    // One texture per draw (two for the blur: the panel and the blurred
    // background), bound with push descriptors (Vulkan 1.4): no descriptor
    // pools to manage.
    const VkDescriptorSetLayoutBinding bindings[] = {
        {
            .binding = 0,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        },
        {
            .binding = 1,
            .descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,
            .descriptorCount = 1,
            .stageFlags = VK_SHADER_STAGE_FRAGMENT_BIT,
        },
    };
    const VkDescriptorSetLayoutCreateInfo set_info = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .flags = VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT,
        .bindingCount = 2,
        .pBindings = bindings,
    };
    if (!vela_vulkan_result(r->vk, vkCreateDescriptorSetLayout(device, &set_info, NULL, &r->set_layout),
            "vkCreateDescriptorSetLayout")) {
        return false;
    }
    const VkPushConstantRange push = {
        .stageFlags = VK_SHADER_STAGE_VERTEX_BIT | VK_SHADER_STAGE_FRAGMENT_BIT,
        .offset = 0,
        .size = sizeof(struct vela_quad_push),
    };
    const VkPipelineLayoutCreateInfo layout_info = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &r->set_layout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    };
    return vela_vulkan_result(r->vk, vkCreatePipelineLayout(device, &layout_info, NULL, &r->layout),
        "vkCreatePipelineLayout");
}

static bool init(struct vela_renderer *r)
{
    struct vela_vulkan *vk = r->vk;
    const VkCommandPoolCreateInfo pool_info = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = vk->queue_family,
    };
    if (!vela_vulkan_result(vk, vkCreateCommandPool(vk->device, &pool_info, NULL, &r->pool),
            "vkCreateCommandPool")) {
        return false;
    }
    const VkSemaphoreTypeCreateInfo timeline_type = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO,
        .semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE,
    };
    const VkSemaphoreCreateInfo timeline_info = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = &timeline_type,
    };
    if (!vela_vulkan_result(vk, vkCreateSemaphore(vk->device, &timeline_info, NULL, &r->timeline),
            "vkCreateSemaphore(timeline)")) {
        return false;
    }

    // Explicit sync with apps (linux-drm-syncobj-v1): it needs a kernel
    // timeline to signal release points on, and sync_files to pass fences
    // between Vulkan and the kernel.
    uint64_t syncobj_timeline = 0;
    if (vk->sync_file && drmGetCap(vk->render_fd, DRM_CAP_SYNCOBJ_TIMELINE, &syncobj_timeline) == 0
        && syncobj_timeline) {
        r->sync_timeline = wlr_drm_syncobj_timeline_create(vk->render_fd);
    }
    r->base.features.timeline = r->sync_timeline != NULL;
    if (!r->sync_timeline) {
        wlr_log(WLR_INFO, "Renderer: no syncobj timeline, no explicit sync with apps");
    }

    // GPU timestamps: two per measured drawing (start and end).
    if (vk->timestamp_period > 0.0f) {
        const VkQueryPoolCreateInfo query_info = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO,
            .queryType = VK_QUERY_TYPE_TIMESTAMP,
            .queryCount = VELA_TIMING_SLOTS * 2,
        };
        if (!vela_vulkan_result(vk, vkCreateQueryPool(vk->device, &query_info, NULL, &r->query_pool),
                "vkCreateQueryPool")) {
            r->query_pool = VK_NULL_HANDLE;
            if (vela_vulkan_unusable(vk)) return false;
        }
    }

    if (!create_samplers_and_layout(r)) {
        return false;
    }
    r->vert = vela_vulkan_shader(vk, quad_vert, sizeof(quad_vert));
    r->texture_frag = vela_vulkan_shader(vk, texture_frag, sizeof(texture_frag));
    r->rect_frag = vela_vulkan_shader(vk, rect_frag, sizeof(rect_frag));
    r->shadow_frag = vela_vulkan_shader(vk, shadow_frag, sizeof(shadow_frag));
    r->blur_down_frag = vela_vulkan_shader(vk, blur_down_frag, sizeof(blur_down_frag));
    r->blur_up_frag = vela_vulkan_shader(vk, blur_up_frag, sizeof(blur_up_frag));
    r->blur_mix_frag = vela_vulkan_shader(vk, blur_mix_frag, sizeof(blur_mix_frag));
    return r->vert && r->texture_frag && r->rect_frag && r->shadow_frag && r->blur_down_frag && r->blur_up_frag
        && r->blur_mix_frag;
}

static void destroy(struct vela_renderer *r);

struct vela_renderer *vela_renderer_create(struct vela_vulkan *vk)
{
    struct vela_renderer *r = VELA_NEW(struct vela_renderer);
    wlr_renderer_init(&r->base, &renderer_impl, vk->lavapipe ? WLR_BUFFER_CAP_DATA_PTR : WLR_BUFFER_CAP_DMABUF);
    r->vk = vk;
    wl_list_init(&r->passes_open);
    wl_list_init(&r->passes_free);
    wl_list_init(&r->targets);
    wl_list_init(&r->textures);
    wl_list_init(&r->uploads);
    for (int i = 0; i < vk->shm_format_count; ++i) {
        wlr_drm_format_set_add(&r->shm_formats, vk->shm_formats[i], DRM_FORMAT_MOD_LINEAR);
    }
    if (!init(r)) {
        destroy(r);
        return NULL;
    }
    return r;
}

static void destroy_blur_image(VkDevice device, struct vela_blur_image *image)
{
    if (image->view) {
        vkDestroyImageView(device, image->view, NULL);
    }
    if (image->image) {
        vkDestroyImage(device, image->image, NULL);
    }
    if (image->memory) {
        vkFreeMemory(device, image->memory, NULL);
    }
    memset(image, 0, sizeof(*image));
}

static void destroy_target(struct vela_target *target);
static void destroy_host_state(struct vela_renderer *r);

static void destroy_release_fences(struct vela_renderer *r)
{
    for (size_t i = 0; i < sizeof(r->release_fences) / sizeof(r->release_fences[0]); ++i) {
        struct release_fence *slot = &r->release_fences[i];
        if (slot->pending_fd) close(slot->pending_fd);
        if (slot->handle && (!r->vk->terminal_error || r->vk->loss.lost)) {
            vkDestroyFence(r->vk->device, slot->handle, NULL);
        }
    }
}

// Detach each list before unlocking. Release callbacks may recursively
// retire more imports or run collection while we are draining it.
static void drain_retired_images(struct vela_renderer *r, bool gpu_done)
{
    while (r->retired_count) {
        struct retired_image *images = r->retired;
        const int count = r->retired_count;
        r->retired = NULL;
        r->retired_count = r->retired_capacity = 0;
        for (int i = 0; i < count; ++i) {
            const struct retired_image *image = &images[i];
            if (gpu_done) {
                VkDevice device = r->vk->device;
                if (image->view) vkDestroyImageView(device, image->view, NULL);
                if (image->image) vkDestroyImage(device, image->image, NULL);
                if (image->memory) vkFreeMemory(device, image->memory, NULL);
            }
            if (image->buffer) wlr_buffer_unlock(image->buffer);
        }
        free(images);
    }
}

static void destroy(struct vela_renderer *r)
{
    r->destroying = true;
    if (r->retire_timer) {
        wl_event_source_remove(r->retire_timer);
        r->retire_timer = NULL;
    }
    if (r->retire_watch) {
        wl_event_source_remove(r->retire_watch);
        close(r->retire_watch_fd);
        r->retire_watch = NULL;
    }
    // Host memory and buffer locks only: first, while every buffer they
    // lock still exists.
    vela_renderer_destroy_passes(r);
    vela_renderer_cancel_readbacks(r);
    VkDevice device = r->vk->device;
    // Device loss makes timeline progress unknowable. Destroy/free calls remain
    // legal, but vkDeviceWaitIdle, command pool reset and retirement are unsafe.
    bool gpu_idle = false;
    // Without device loss, destruction needs proof that queued work is done.
    // If the idle wait fails (out of memory), the GPU may still be using
    // every object below: leave them to process exit, as the server does
    // after a terminal failure, and stop the device being destroyed.
    bool leave_to_exit = r->vk->terminal_error && !r->vk->loss.lost;
    if (device && !vela_vulkan_unusable(r->vk)) {
        gpu_idle = vela_vulkan_result(r->vk, vkDeviceWaitIdle(device), "vkDeviceWaitIdle(shutdown)");
        if (!gpu_idle && !r->vk->loss.lost) {
            leave_to_exit = true;
            vela_vulkan_abort(r->vk, "vkDeviceWaitIdle(shutdown)");
        }
        if (gpu_idle && r->pool) {
            // Discard recorded, unsubmitted SHM uploads before freeing images.
            gpu_idle = vela_vulkan_result(r->vk,
                vkResetCommandPool(device, r->pool, 0), "vkResetCommandPool(shutdown)");
            if (gpu_idle) r->upload = VK_NULL_HANDLE;
        }
    }
    if (gpu_idle && r->timeline) vela_renderer_collect(r);

    // Detach any lingering targets before releasing renderer resources.
    // The backend outputs and their buffer listeners are already destroyed.
    struct vela_target *target, *target_tmp;
    wl_list_for_each_safe (target, target_tmp, &r->targets, link) {
        destroy_target(target);
    }
    // Textures still alive lose their Vulkan resources; those wlroots no
    // longer uses vanish entirely, wlroots will destroy the others.
    // A pending upload's release callback may also remove the next texture.
    struct wl_list *head = &r->textures;
    while (head->next != head) {
        struct wl_list *link = head->next;
        head->next = link->next;
        head->next->prev = head;
        wl_list_init(link);
        struct vela_texture *texture = wl_container_of(link, texture, link);
        vela_texture_release(texture, !leave_to_exit);
    }
    if (gpu_idle && r->timeline && !vela_vulkan_unusable(r->vk)) vela_renderer_collect(r);

    // No more submissions can retire images of unsubmitted SHM uploads
    // at last_point + 1. Always drop the locks, even on a failed idle wait.
    drain_retired_images(r, !leave_to_exit);
    if (leave_to_exit) {
        wlr_log(WLR_ERROR, "Renderer shutdown: GPU completion unknown; leaving Vulkan objects to process exit");
        destroy_host_state(r);
        return;
    }
    for (int i = 0; i < r->used_semaphore_count; ++i) {
        if (r->used_semaphores[i].fence) vkDestroyFence(device, r->used_semaphores[i].fence, NULL);
        vkDestroySemaphore(device, r->used_semaphores[i].semaphore, NULL);
    }
    r->used_semaphore_count = 0;

    for (int i = 0; i < r->staging_count; ++i) {
        vkDestroyBuffer(device, r->staging[i].buffer, NULL);
        vkFreeMemory(device, r->staging[i].memory, NULL);
    }
    for (int i = 0; i < r->free_wait_count; ++i) {
        vkDestroySemaphore(device, r->free_waits[i], NULL);
    }
    for (int i = 0; i < r->free_release_count; ++i) {
        vkDestroySemaphore(device, r->free_releases[i], NULL);
    }
    for (int i = 0; i < r->pipeline_count; ++i) {
        vkDestroyPipeline(device, r->pipelines[i].pipeline, NULL);
    }
    VkShaderModule shaders[] = { r->vert, r->texture_frag, r->rect_frag, r->shadow_frag, r->blur_down_frag,
        r->blur_up_frag, r->blur_mix_frag };
    for (size_t i = 0; i < sizeof(shaders) / sizeof(shaders[0]); ++i) {
        vkDestroyShaderModule(device, shaders[i], NULL);
    }
    for (int level = 0; level < VELA_BLUR_LEVELS; ++level) {
        destroy_blur_image(device, &r->blur[level]);
    }
    vkDestroyPipelineLayout(device, r->layout, NULL);
    vkDestroyDescriptorSetLayout(device, r->set_layout, NULL);
    vkDestroySampler(device, r->nearest, NULL);
    vkDestroySampler(device, r->linear, NULL);
    vkDestroySemaphore(device, r->timeline, NULL);
    if (r->query_pool) {
        vkDestroyQueryPool(device, r->query_pool, NULL);
    }
    vkDestroyCommandPool(device, r->pool, NULL);
    destroy_host_state(r);
}

// What the renderer owns outside the device: buffer locks, file descriptors,
// host memory. Last: submissions above may replace the completion fd.
static void destroy_host_state(struct vela_renderer *r)
{
    if (r->sync_timeline) {
        // Nobody must be left waiting for one of our points.
        wlr_drm_syncobj_timeline_signal(r->sync_timeline, UINT64_MAX);
        wlr_drm_syncobj_timeline_unref(r->sync_timeline);
    }
    destroy_release_fences(r);
    if (r->completion_point) close(r->completion_fd);
    wlr_drm_format_set_finish(&r->shm_formats);
    free(r->commands);
    free(r->free_waits);
    free(r->free_releases);
    free(r->used_semaphores);
    free(r->retired);
    free(r->staging);
    free(r->wait_infos);
    free(r->wait_semaphores);
    free(r->pipelines);
    free(r);
}

// ------------------------------------------------------- explicit sync --

uint64_t vela_renderer_signal_sync_point(struct vela_renderer *r, int sync_file)
{
    if (!r->sync_timeline || vela_vulkan_unusable(r->vk)) {
        return 0;
    }
    uint64_t point = ++r->sync_point;
    bool ok = sync_file >= 0 ? wlr_drm_syncobj_timeline_import_sync_file(r->sync_timeline, point, sync_file)
                             : wlr_drm_syncobj_timeline_signal(r->sync_timeline, point);
    if (!ok) {
        // Better an early release than an app blocked forever: the CPU waits
        // for the GPU and the point signals at once.
        if (!vela_renderer_wait(r, r->last_point)) return 0;
        if (!wlr_drm_syncobj_timeline_signal(r->sync_timeline, point)) {
            vela_vulkan_abort(r->vk, "syncobj timeline signal");
            return 0;
        }
    }
    return point;
}

// ---------------------------------------------------------- GPU times --

int vela_renderer_timing_slot(struct vela_renderer *r)
{
    if (!r->query_pool) {
        return -1;
    }
    uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return -1;
    for (int i = 0; i < VELA_TIMING_SLOTS; ++i) {
        int slot = (r->next_timing + i) % VELA_TIMING_SLOTS;
        if (r->timing[slot] <= done) {
            r->timing[slot] = UINT64_MAX; // recording
            r->next_timing = (slot + 1) % VELA_TIMING_SLOTS;
            return slot;
        }
    }
    return -1;
}

void vela_renderer_write_timestamp(struct vela_renderer *r, VkCommandBuffer cmd, int slot, bool end)
{
    if (slot < 0) {
        return;
    }
    if (!end) {
        vkCmdResetQueryPool(cmd, r->query_pool, (uint32_t)(slot * 2), 2);
    }
    vkCmdWriteTimestamp2(cmd, end ? VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_2_TOP_OF_PIPE_BIT,
        r->query_pool, (uint32_t)(slot * 2 + (end ? 1 : 0)));
}

void vela_renderer_timing_submitted(struct vela_renderer *r, int slot, uint64_t point)
{
    if (slot >= 0) {
        r->timing[slot] = point; // 0: submission failed, the slot is free again
    }
}

// From GPU ticks to CLOCK_MONOTONIC. The two clocks drift a little:
// calibration is redone every second. Returns false if no calibration has
// ever succeeded so callers fall back to duration-only timing.
static bool gpu_to_monotonic(struct vela_renderer *r, uint64_t ticks, int64_t *out_ns)
{
    struct vela_vulkan *vk = r->vk;
    uint64_t mask = vk->timestamp_mask;
    int64_t now = vela_now_ns();
    if (r->calibration_tried_at == 0 || now - r->calibration_tried_at > VELA_NS_PER_SEC) {
        r->calibration_tried_at = now;
        const VkCalibratedTimestampInfoKHR infos[2] = {
            { .sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR, .timeDomain = VK_TIME_DOMAIN_DEVICE_KHR },
            { .sType = VK_STRUCTURE_TYPE_CALIBRATED_TIMESTAMP_INFO_KHR,
                .timeDomain = VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR },
        };
        uint64_t values[2] = { 0 };
        uint64_t deviation = 0;
        if (vela_vulkan_result(vk,
                vk->get_calibrated_timestamps(vk->device, 2, infos, values, &deviation),
                "vkGetCalibratedTimestampsKHR")) {
            r->calibration_ticks = values[0] & mask;
            r->calibration_ns = (int64_t)values[1];
            r->calibrated_at = now;
        }
    }
    if (r->calibrated_at == 0) {
        return false;
    }
    // Signed difference, even when the counter has fewer than 64 bits.
    uint64_t diff = (ticks - r->calibration_ticks) & mask;
    int64_t signed_diff = (int64_t)diff;
    if (mask != UINT64_MAX && diff > mask / 2) {
        signed_diff = (int64_t)diff - (int64_t)mask - 1;
    }
    *out_ns = r->calibration_ns + (int64_t)((double)signed_diff * vk->timestamp_period);
    return true;
}

bool vela_renderer_read_timing(struct vela_renderer *r, int slot, uint64_t point, struct vela_gpu_timing *out)
{
    // The slot may already have been reused by a later drawing.
    if (vela_vulkan_unusable(r->vk)) return false;
    if (slot < 0 || point == 0 || r->timing[slot] != point
        || point > vela_renderer_completed(r)) return false;
    // Polling the completed point can discover device loss. Re-check after it.
    if (vela_vulkan_unusable(r->vk)) return false;
    uint64_t ticks[2] = { 0 };
    if (!vela_vulkan_result(r->vk, vkGetQueryPoolResults(r->vk->device, r->query_pool,
            (uint32_t)(slot * 2), 2, sizeof(ticks), ticks, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT),
            "vkGetQueryPoolResults")) {
        return false;
    }
    uint64_t mask = r->vk->timestamp_mask;
    int64_t start_ns = 0;
    int64_t end_ns = 0;
    bool calibrated = false;
    if (r->vk->get_calibrated_timestamps && gpu_to_monotonic(r, ticks[0] & mask, &start_ns)
        && !vela_vulkan_unusable(r->vk)) {
        calibrated = gpu_to_monotonic(r, ticks[1] & mask, &end_ns) && !vela_vulkan_unusable(r->vk);
    }
    if (calibrated) {
        out->start_ns = start_ns;
        out->end_ns = end_ns;
        out->absolute = true;
    } else if (vela_vulkan_unusable(r->vk)) {
        return false;
    } else {
        out->start_ns = 0;
        out->end_ns = (int64_t)((double)((ticks[1] - ticks[0]) & mask) * r->vk->timestamp_period);
        out->absolute = false;
    }
    return true;
}

// ------------------------------------------------------------- targets --

static void destroy_target(struct vela_target *target)
{
    struct vela_renderer *r = target->renderer;
    wl_list_remove(&target->link);
    wlr_addon_finish(&target->addon);
    // The GPU may still be drawing on it.
    vela_renderer_retire_image(r, target->image, target->view, target->memory);
    free(target);
}

static void handle_target_buffer_destroy(struct wlr_addon *addon)
{
    struct vela_target *target = wl_container_of(addon, target, addon);
    destroy_target(target);
}

static const struct wlr_addon_interface target_addon_impl = {
    .name = "vela-render-target",
    .destroy = handle_target_buffer_destroy,
};

struct vela_target *vela_renderer_find_target(struct vela_renderer *r, struct wlr_buffer *buffer)
{
    if (vela_vulkan_unusable(r->vk)) return NULL;
    struct wlr_addon *addon = wlr_addon_find(&buffer->addons, r, &target_addon_impl);
    if (addon) {
        struct vela_target *target = wl_container_of(addon, target, addon);
        return target;
    }

    return NULL;
}

static bool import_target(struct vela_target *target, struct wlr_buffer *buffer)
{
    struct vela_renderer *r = target->renderer;
    struct wlr_dmabuf_attributes dmabuf;
    if (!wlr_buffer_get_dmabuf(buffer, &dmabuf)) {
        wlr_log(WLR_ERROR, "Renderer: can only render to dmabuf buffers");
        return false;
    }
    const struct vela_pixel_format *format = vela_pixel_format_from_drm(dmabuf.format);
    if (!format || format->srgb == VK_FORMAT_UNDEFINED
        || !wlr_drm_format_set_has(&r->vk->render_formats, dmabuf.format, dmabuf.modifier)) {
        wlr_log(WLR_ERROR, "Renderer: format 0x%08x (modifier 0x%" PRIx64 ") not renderable", dmabuf.format,
            dmabuf.modifier);
        return false;
    }

    target->format = format->srgb;
    target->dmabuf_fd = dmabuf.fd[0];
    target->width = (uint32_t)dmabuf.width;
    target->height = (uint32_t)dmabuf.height;
    // Readable too, if the format allows it: the blur reads what is already
    // drawn under a zone (§8.3).
    VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (vela_vulkan_supports_dmabuf(r->vk, format->srgb, dmabuf.modifier, usage | VK_IMAGE_USAGE_SAMPLED_BIT)) {
        usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
        target->sampleable = true;
    }
    if (!vela_vulkan_import_dmabuf(r->vk, &dmabuf, format->srgb, usage, &target->image, &target->memory)) {
        wlr_log(WLR_ERROR, "Renderer: can't import the target buffer");
        return false;
    }
    return true;
}

struct vela_target *vela_renderer_target(struct vela_renderer *r, struct wlr_buffer *buffer)
{
    if (vela_vulkan_unusable(r->vk)) return NULL;
    struct vela_target *target = vela_renderer_find_target(r, buffer);
    if (target) return target;

    target = VELA_NEW(struct vela_target);
    target->renderer = r;
    target->width = (uint32_t)buffer->width;
    target->height = (uint32_t)buffer->height;
    if (!(r->vk->lavapipe ? vela_linear_target_create(target) : import_target(target, buffer))) {
        free(target);
        return NULL;
    }
    const VkImageViewCreateInfo view_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
        .image = target->image,
        .viewType = VK_IMAGE_VIEW_TYPE_2D,
        .format = target->format,
        .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
    };
    if (vela_env_one("VELA_DEBUG_DMABUF")) wlr_log(WLR_INFO, "DMABUF trace: before vkCreateImageView (render target)");
    VkResult view_result = vkCreateImageView(r->vk->device, &view_info, NULL, &target->view);
    if (vela_env_one("VELA_DEBUG_DMABUF")) wlr_log(WLR_INFO, "DMABUF trace: after vkCreateImageView result=%d", (int)view_result);
    if (view_result != VK_SUCCESS) {
        vela_vulkan_result(r->vk, view_result, "vkCreateImageView(target)");
        vkDestroyImage(r->vk->device, target->image, NULL);
        vkFreeMemory(r->vk->device, target->memory, NULL);
        free(target);
        return NULL;
    }

    wlr_addon_init(&target->addon, &buffer->addons, r, &target_addon_impl);
    wl_list_insert(&r->targets, &target->link);
    if (vela_env_one("VELA_DEBUG_DMABUF")) wlr_log(WLR_INFO, "DMABUF trace: render target ready");
    return target;
}

// A successful GBM allocation alone is not proof that Vela can render into
// the BO. This runs the same import path used by the first Vulkan render pass.
bool vela_renderer_validate_target(struct vela_renderer *renderer, struct wlr_buffer *buffer)
{
    return renderer && !vela_vulkan_unusable(renderer->vk) && buffer && vela_renderer_target(renderer, buffer) != NULL;
}

// ----------------------------------------------------- command buffers --

VkCommandBuffer vela_renderer_begin_commands(struct vela_renderer *r)
{
    if (vela_vulkan_unusable(r->vk)) return VK_NULL_HANDLE;
    uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return VK_NULL_HANDLE;
    struct command_slot *slot = NULL;
    for (int i = 0; i < r->command_count && !slot; ++i) {
        if (!r->commands[i].busy && r->commands[i].point <= done) {
            slot = &r->commands[i];
        }
    }
    if (!slot) {
        const VkCommandBufferAllocateInfo info = {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
            .commandPool = r->pool,
            .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
            .commandBufferCount = 1,
        };
        VkCommandBuffer cmd = VK_NULL_HANDLE;
        if (!vela_vulkan_result(r->vk, vkAllocateCommandBuffers(r->vk->device, &info, &cmd),
                "vkAllocateCommandBuffers")) {
            return VK_NULL_HANDLE;
        }
        r->commands = vela_grow(r->commands, &r->command_capacity, r->command_count + 1, sizeof(*r->commands));
        slot = &r->commands[r->command_count++];
        slot->cmd = cmd;
    }
    slot->busy = true;
    slot->point = 0;
    if (!vela_vulkan_result(r->vk, vkResetCommandBuffer(slot->cmd, 0),
            "vkResetCommandBuffer")) {
        slot->busy = false;
        return VK_NULL_HANDLE;
    }
    const VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    if (!vela_vulkan_result(r->vk, vkBeginCommandBuffer(slot->cmd, &begin),
            "vkBeginCommandBuffer")) {
        slot->busy = false;
        return VK_NULL_HANDLE;
    }
    return slot->cmd;
}

VkCommandBuffer vela_renderer_upload_commands(struct vela_renderer *r)
{
    if (vela_vulkan_unusable(r->vk)) return VK_NULL_HANDLE;
    if (!r->upload) {
        r->upload = vela_renderer_begin_commands(r);
    }
    return r->upload;
}

static uint64_t submit(struct vela_renderer *r, VkCommandBuffer cmd, const int *wait_fds, int wait_count,
    int *release_fd, uint64_t wait_point);

bool vela_renderer_flush_uploads(struct vela_renderer *r)
{
    if (!r->upload) return true;
    VkCommandBuffer cmd = r->upload;
    r->upload = VK_NULL_HANDLE;
    return submit(r, cmd, NULL, 0, NULL, r->readback_point) != 0;
}

// ------------------------------------------------------------- staging --

static bool make_readback_room(struct vela_renderer *r, VkDeviceSize size)
{
    if (size > VELA_READBACK_MAX_BYTES) return false;
    VkDeviceSize allocated = 0;
    for (int i = 0; i < r->staging_count; ++i) {
        if (r->staging[i].readback) allocated += r->staging[i].allocation_size;
    }
    const uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return false;
    for (int i = 0; i < r->staging_count && allocated > VELA_READBACK_MAX_BYTES - size;) {
        struct staging_chunk *chunk = &r->staging[i];
        // Cancellation can release the CPU pin before the GPU finishes. Its
        // allocation still counts, and its submission point still protects it.
        if (chunk->readback && !chunk->readers && chunk->point != UINT64_MAX && chunk->point <= done) {
            allocated -= chunk->allocation_size;
            vkDestroyBuffer(r->vk->device, chunk->buffer, NULL);
            vkFreeMemory(r->vk->device, chunk->memory, NULL);
            memmove(chunk, chunk + 1, (size_t)(r->staging_count - i - 1) * sizeof(*chunk));
            --r->staging_count;
        } else {
            ++i;
        }
    }
    return allocated <= VELA_READBACK_MAX_BYTES - size;
}

static struct staging_chunk *new_staging_chunk(struct vela_renderer *r, VkDeviceSize size, bool readback)
{
    if (vela_vulkan_unusable(r->vk)) return NULL;
    VkDevice device = r->vk->device;
    struct staging_chunk chunk = { .size = size, .readback = readback };
    const VkBufferCreateInfo buffer_info = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = chunk.size,
        .usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    if (!vela_vulkan_result(r->vk, vkCreateBuffer(device, &buffer_info, NULL, &chunk.buffer),
            "vkCreateBuffer(staging)")) {
        return NULL;
    }
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, chunk.buffer, &requirements);
    chunk.allocation_size = requirements.size;
    if (readback && !make_readback_room(r, chunk.allocation_size)) {
        ++r->readback_rejected;
        vkDestroyBuffer(device, chunk.buffer, NULL);
        return NULL;
    }
    const VkMemoryPropertyFlags host = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Reading uncached memory goes at a fraction of the speed: a 1440p
    // capture took longer than a frame at 180 Hz, and the output missed
    // frames for as long as anyone recorded it.
    uint32_t cached = readback
        ? vela_vulkan_memory_type(r->vk, requirements.memoryTypeBits, host | VK_MEMORY_PROPERTY_HOST_CACHED_BIT)
        : UINT32_MAX;
    uint32_t type = cached;
    VkMemoryAllocateInfo alloc_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = type,
    };
    bool allocated = type != UINT32_MAX
        && vela_vulkan_result(r->vk, vkAllocateMemory(device, &alloc_info, NULL, &chunk.memory),
            "vkAllocateMemory(staging cached)");
    if (!allocated && !vela_vulkan_unusable(r->vk)) {
        // A compatible cached type can still fail to allocate (e.g. heap
        // pressure). Try a different host-visible type before giving up.
        uint32_t fallback_bits = requirements.memoryTypeBits;
        if (cached != UINT32_MAX) {
            fallback_bits &= ~(1u << cached);
        }
        type = vela_vulkan_memory_type(r->vk, fallback_bits, host);
        if (type != UINT32_MAX) {
            alloc_info.memoryTypeIndex = type;
            allocated = vela_vulkan_result(r->vk, vkAllocateMemory(device, &alloc_info, NULL, &chunk.memory),
                "vkAllocateMemory(staging fallback)");
        }
    }
    if (!allocated) {
        vkDestroyBuffer(device, chunk.buffer, NULL);
        return NULL;
    }
    if (readback) {
        VkPhysicalDeviceMemoryProperties props;
        vkGetPhysicalDeviceMemoryProperties(r->vk->physical, &props);
        if (!(props.memoryTypes[type].propertyFlags & VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            wlr_log(WLR_INFO, "Vulkan readback staging: uncached fallback (capture performance may be reduced)");
        }
    }
    if (!vela_vulkan_result(r->vk, vkBindBufferMemory(device, chunk.buffer, chunk.memory, 0),
            "vkBindBufferMemory(staging)")) {
        vkDestroyBuffer(device, chunk.buffer, NULL);
        vkFreeMemory(device, chunk.memory, NULL);
        return NULL;
    }
    void *mapped = NULL;
    if (!vela_vulkan_result(r->vk,
            vkMapMemory(device, chunk.memory, 0, VK_WHOLE_SIZE, 0, &mapped),
            "vkMapMemory(staging)") || !mapped) {
        vkDestroyBuffer(device, chunk.buffer, NULL);
        vkFreeMemory(device, chunk.memory, NULL);
        return NULL;
    }
    chunk.data = mapped;
    r->staging = vela_grow(r->staging, &r->staging_capacity, r->staging_count + 1, sizeof(*r->staging));
    r->staging[r->staging_count] = chunk;
    return &r->staging[r->staging_count++];
}

// Readback staging: a slice of the chunk being filled, of one the GPU and the
// CPU have finished with, or of a new one within VELA_READBACK_MAX_BYTES.
static bool stage_readback(struct vela_renderer *r, VkDeviceSize size, struct vela_staging *out)
{
    const bool readback = true;
    if (vela_vulkan_unusable(r->vk)) return false;
    size = (size + 15) & ~(VkDeviceSize)15;
    uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return false;
    struct staging_chunk *chosen = NULL;
    // First the block we are already filling, then one the GPU has finished
    // reading, otherwise a new one.
    for (int i = 0; i < r->staging_count && !chosen; ++i) {
        struct staging_chunk *chunk = &r->staging[i];
        if (chunk->readback == readback && chunk->point == UINT64_MAX && chunk->size - chunk->used >= size) {
            chosen = chunk;
        }
    }
    for (int i = 0; i < r->staging_count && !chosen; ++i) {
        struct staging_chunk *chunk = &r->staging[i];
        if (chunk->readback == readback && !chunk->readers && chunk->point != UINT64_MAX && chunk->point <= done && chunk->size >= size) {
            chunk->used = 0;
            chosen = chunk;
        }
    }
    if (!chosen) {
        chosen = new_staging_chunk(r, size > STAGING_CHUNK_SIZE ? size : STAGING_CHUNK_SIZE, readback);
        if (!chosen) {
            return false;
        }
    }
    chosen->point = UINT64_MAX; // in use by commands not submitted yet
    out->buffer = chosen->buffer;
    out->offset = chosen->used;
    out->data = chosen->data + chosen->used;
    chosen->used += size;
    return true;
}

bool vela_renderer_stage_readback(struct vela_renderer *r, VkDeviceSize size, struct vela_staging *out)
{
    return stage_readback(r, size, out);
}

// Upload staging (render.h, VELA_UPLOAD_PIECE_BYTES). One chunk is filled at
// a time, r->upload_chunk: a piece that doesn't fit in what is left of it
// goes into a fresh chunk, and the rest of the old one waits for the
// submission unused. Both the pieces and the planning in
// vela_renderer_reserve_upload follow that one rule, so a plan that fits is
// a copy that fits.

static VkDeviceSize align_piece(VkDeviceSize offset)
{
    return (offset + 15) & ~(VkDeviceSize)15; // bufferOffset: texel size and 4
}

static bool upload_chunk_idle(const struct staging_chunk *chunk, uint64_t done)
{
    return !chunk->readback && !chunk->readers && chunk->point != UINT64_MAX && chunk->point <= done;
}

static int upload_chunk_count(const struct vela_renderer *r)
{
    int count = 0;
    for (int i = 0; i < r->staging_count; ++i) {
        count += !r->staging[i].readback;
    }
    return count;
}

static struct staging_chunk *current_upload_chunk(struct vela_renderer *r)
{
    for (int i = 0; i < r->staging_count && r->upload_chunk; ++i) {
        struct staging_chunk *chunk = &r->staging[i];
        if (chunk->buffer == r->upload_chunk) {
            return !chunk->readback && chunk->point == UINT64_MAX ? chunk : NULL;
        }
    }
    return NULL;
}

// An idle upload chunk, or a new one if the budget allows it.
static struct staging_chunk *fresh_upload_chunk(struct vela_renderer *r)
{
    uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return NULL;
    for (int i = 0; i < r->staging_count; ++i) {
        if (upload_chunk_idle(&r->staging[i], done)) return &r->staging[i];
    }
    int count = upload_chunk_count(r);
    if (count >= VELA_UPLOAD_MAX_CHUNKS) return NULL;
    struct staging_chunk *chunk = new_staging_chunk(r, VELA_UPLOAD_PIECE_BYTES, false);
    if (chunk && count + 1 > r->upload_stats.chunks_peak) r->upload_stats.chunks_peak = count + 1;
    return chunk;
}

bool vela_renderer_stage_rows(struct vela_renderer *r, size_t row_bytes, uint32_t rows, uint32_t *staged,
    struct vela_staging *out)
{
    *staged = 0;
    if (vela_vulkan_unusable(r->vk) || rows == 0 || row_bytes == 0 || row_bytes > VELA_UPLOAD_PIECE_BYTES) {
        return false;
    }
    struct staging_chunk *chunk = current_upload_chunk(r);
    if (!chunk || chunk->size - chunk->used < row_bytes) {
        chunk = fresh_upload_chunk(r);
        if (!chunk) return false;
        chunk->used = 0;
        chunk->point = UINT64_MAX; // in use by commands not submitted yet
        r->upload_chunk = chunk->buffer;
    }
    chunk->staged_at = vela_now_ns();
    VkDeviceSize fit = (chunk->size - chunk->used) / row_bytes;
    *staged = fit < rows ? (uint32_t)fit : rows;
    out->buffer = chunk->buffer;
    out->offset = chunk->used;
    out->data = chunk->data + chunk->used;
    VkDeviceSize end = align_piece(chunk->used + (VkDeviceSize)*staged * row_bytes);
    chunk->used = end < chunk->size ? end : chunk->size;
    ++r->upload_stats.pieces;
    return true;
}

bool vela_renderer_reserve_upload(
    struct vela_renderer *r, const struct vela_rect *rects, int count, uint32_t bytes_per_pixel)
{
    if (vela_vulkan_unusable(r->vk)) return false;
    uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return false;
    const struct staging_chunk *current = current_upload_chunk(r);
    VkDeviceSize tail = current ? current->size - current->used : 0;
    int idle = 0;
    for (int i = 0; i < r->staging_count; ++i) {
        idle += upload_chunk_idle(&r->staging[i], done);
    }
    const int available = idle + VELA_UPLOAD_MAX_CHUNKS - upload_chunk_count(r);
    int fresh = 0; // chunks this copy starts
    for (int i = 0; i < count; ++i) {
        size_t row_bytes = (size_t)(rects[i].x2 - rects[i].x1) * bytes_per_pixel;
        int64_t rows = rects[i].y2 - rects[i].y1;
        if (row_bytes == 0 || rows <= 0) continue;
        if (row_bytes > VELA_UPLOAD_PIECE_BYTES) return false;
        while (rows > 0) {
            if (tail < row_bytes) {
                if (fresh == available) return false;
                ++fresh;
                tail = VELA_UPLOAD_PIECE_BYTES;
            }
            VkDeviceSize fit = tail / row_bytes;
            VkDeviceSize take = fit < (VkDeviceSize)rows ? fit : (VkDeviceSize)rows;
            VkDeviceSize used = align_piece(take * row_bytes);
            tail = used < tail ? tail - used : 0;
            rows -= (int64_t)take;
        }
    }
    // The chunks it needs exist before the first piece: a failed allocation
    // can't leave the copy half done.
    for (int missing = fresh - idle; missing > 0; --missing) {
        struct staging_chunk *chunk = new_staging_chunk(r, VELA_UPLOAD_PIECE_BYTES, false);
        if (!chunk) return false; // a new chunk's point is 0: idle, the GPU has nothing of it
        int chunks = upload_chunk_count(r);
        if (chunks > r->upload_stats.chunks_peak) r->upload_stats.chunks_peak = chunks;
    }
    return true;
}

struct vela_upload_stats vela_renderer_upload_stats(const struct vela_renderer *r)
{
    struct vela_upload_stats stats = r->upload_stats;
    stats.chunks = upload_chunk_count(r);
    stats.chunks_max = VELA_UPLOAD_MAX_CHUNKS;
    return stats;
}

bool vela_renderer_take_extent_rejection(struct wlr_renderer *wlr, const struct wlr_buffer *buffer,
    struct vela_extent_rejection *out)
{
    // The compositor's only wlr_renderer is ours (vela_renderer_create).
    if (!wlr || !buffer) return false;
    struct vela_renderer *r = (struct vela_renderer *)wlr;
    if (r->extent_rejected.buffer != buffer) return false;
    *out = r->extent_rejected;
    r->extent_rejected = (struct vela_extent_rejection) { 0 };
    return true;
}

// ---------------------------------------------------------- submission --

// On Venus, exporting a semaphore can block the compositor until the GPU
// finishes. A submission fence can export a still-pending sync_file instead.
static struct release_fence *take_release_fence(struct vela_renderer *r)
{
    if (!r->vk->get_fence_fd || r->release_fences_disabled) return NULL;
    for (size_t i = 0; i < sizeof(r->release_fences) / sizeof(r->release_fences[0]); ++i) {
        struct release_fence *slot = &r->release_fences[i];
        if (slot->pending_fd) {
            // SYNC_FD export resets the payload. Check the original submission
            // before reusing the handle: the timeline can signal before its fence.
            struct pollfd fd = { .fd = slot->pending_fd, .events = POLLIN };
            if (poll(&fd, 1, 0) != 1 || fd.revents != POLLIN) continue;
            close(slot->pending_fd);
            slot->pending_fd = 0;
        }
        if (!slot->handle) {
            const VkExportFenceCreateInfo external = {
                .sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO,
                .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
            };
            const VkFenceCreateInfo info = {
                .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
                .pNext = &external,
            };
            VkFence fence = VK_NULL_HANDLE;
            if (!vela_vulkan_result(r->vk, vkCreateFence(r->vk->device, &info, NULL, &fence), "vkCreateFence")) {
                r->release_fences_disabled = true;
                return NULL;
            }
            slot->handle = fence;
        }
        return slot;
    }
    return NULL; // all pending, use the normal semaphore path for this submission
}

static int export_release_fence(struct vela_renderer *r, struct release_fence *slot)
{
    const VkFenceGetFdInfoKHR info = {
        .sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR,
        .fence = slot->handle,
        .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    int fd;
    if (!vela_vulkan_result(r->vk, r->vk->get_fence_fd(r->vk->device, &info, &fd), "vkGetFenceFdKHR")) {
        // Already submitted. Keep the fence until shutdown and wait for the
        // timeline below, just as when semaphore export is unavailable.
        r->release_fences_disabled = true;
        return -1;
    }
    if (fd >= 0) {
        int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
        if (copy < 0) {
            // The caller still owns a valid sync_file. Never reuse an untracked fence.
            wlr_log_errno(WLR_ERROR, "Venus: cannot retain release sync_file, reverting to semaphores");
            r->release_fences_disabled = true;
        } else {
            slot->pending_fd = copy;
        }
    }
    return fd; // Vulkan may return -1 for an already signaled fence
}

static VkSemaphore take_semaphore(struct vela_renderer *r, bool release)
{
    if (vela_vulkan_unusable(r->vk)) return VK_NULL_HANDLE;
    if (release && r->free_release_count > 0) {
        return r->free_releases[--r->free_release_count];
    }
    if (!release && r->free_wait_count > 0) {
        return r->free_waits[--r->free_wait_count];
    }
    const VkExportSemaphoreCreateInfo export_info = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    const VkSemaphoreCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO,
        .pNext = release ? &export_info : NULL,
    };
    VkSemaphore semaphore = VK_NULL_HANDLE;
    if (!vela_vulkan_result(r->vk, vkCreateSemaphore(r->vk->device, &info, NULL, &semaphore),
            "vkCreateSemaphore(sync)")) return VK_NULL_HANDLE;
    return semaphore;
}

static void give_back_semaphore(struct vela_renderer *r, VkSemaphore semaphore, bool release)
{
    if (release) {
        r->free_releases
            = vela_grow(r->free_releases, &r->free_release_capacity, r->free_release_count + 1, sizeof(VkSemaphore));
        r->free_releases[r->free_release_count++] = semaphore;
    } else {
        r->free_waits = vela_grow(r->free_waits, &r->free_wait_capacity, r->free_wait_count + 1, sizeof(VkSemaphore));
        r->free_waits[r->free_wait_count++] = semaphore;
    }
}

static void track_used_semaphore(
    struct vela_renderer *r, uint64_t point, VkSemaphore semaphore, VkFence fence, enum semaphore_retirement action)
{
    r->used_semaphores = vela_grow(r->used_semaphores, &r->used_semaphore_capacity, r->used_semaphore_count + 1,
        sizeof(*r->used_semaphores));
    r->used_semaphores[r->used_semaphore_count++] = (struct used_semaphore) { point, semaphore, action, fence };
}

static void arm_retirement(struct vela_renderer *r);

// A release semaphore whose export failed after its batch was queued. The
// timeline point of that batch is no proof that the binary signal has
// completed (the two signals are not ordered), so wait for a fence queued
// behind everything submitted so far: with no batches, it signals when all
// earlier work on the queue has completed.
static void track_failed_export(struct vela_renderer *r, VkSemaphore semaphore)
{
    struct vela_vulkan *vk = r->vk;
    if (vk->loss.lost) {
        vkDestroySemaphore(vk->device, semaphore, NULL); // legal after device loss
        return;
    }
    if (vela_vulkan_unusable(vk)) {
        // Completion unknown and nothing more will be submitted: shutdown
        // decides (process exit, after a terminal failure).
        track_used_semaphore(r, UINT64_MAX, semaphore, VK_NULL_HANDLE, DISCARD_RELEASE);
        return;
    }
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    if (vela_vulkan_result(vk, vkCreateFence(vk->device, &fence_info, NULL, &fence), "vkCreateFence(failed export)")) {
        VkResult queued = vkQueueSubmit2(vk->queue, 0, NULL, fence);
        if (vela_vulkan_result(vk, queued, "vkQueueSubmit2(failed export)")) {
            track_used_semaphore(r, 0, semaphore, fence, DISCARD_RELEASE);
            arm_retirement(r);
            return;
        }
        vkDestroyFence(vk->device, fence, NULL);
        if (queued != VK_ERROR_OUT_OF_HOST_MEMORY && queued != VK_ERROR_OUT_OF_DEVICE_MEMORY
            && !vela_vulkan_unusable(vk)) {
            vela_vulkan_abort(vk, "vkQueueSubmit2(failed export)");
        }
    }
    // No completion proof: keep it until shutdown waits for the device.
    track_used_semaphore(r, UINT64_MAX, semaphore, VK_NULL_HANDLE, DISCARD_RELEASE);
}

// Keeps a copy of a submission's exported end: retired imports up to `point`
// wait on it (arm_retirement) without another submission.
static void remember_completion(struct vela_renderer *r, int fd, uint64_t point)
{
    if (fd < 0) return;
    const int copy = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    if (copy < 0) return; // the next retirement makes its own sync_file
    if (r->completion_point) close(r->completion_fd);
    r->completion_fd = copy;
    r->completion_point = point;
}

// A command that never reached the queue must not hold a slot or staging
// reservation indefinitely. It is safe to reset/reuse it on a later frame.
static void abandon_unsubmitted(struct vela_renderer *r, VkCommandBuffer cmd)
{
    VkCommandBuffer upload = r->upload;
    r->upload = VK_NULL_HANDLE;
    for (int i = 0; i < r->command_count; ++i) {
        if (r->commands[i].cmd == cmd || r->commands[i].cmd == upload) {
            r->commands[i].busy = false;
            r->commands[i].point = 0;
        }
    }
    for (int i = 0; i < r->staging_count; ++i) {
        if (r->staging[i].point == UINT64_MAX) r->staging[i].point = r->last_point;
    }
}

static uint64_t submit(struct vela_renderer *r, VkCommandBuffer cmd, const int *wait_fds, int wait_count,
    int *release_fd, uint64_t wait_point)
{
    struct vela_vulkan *vk = r->vk;
    if (release_fd) *release_fd = -1;
    if (vela_vulkan_unusable(vk) || !vela_vulkan_result(vk, vkEndCommandBuffer(cmd), "vkEndCommandBuffer")) {
        for (int i = 0; i < wait_count; ++i) if (wait_fds[i] >= 0) close(wait_fds[i]);
        abandon_unsubmitted(r, cmd);
        if (!vela_vulkan_unusable(vk)) vela_vulkan_abort(vk, "vkEndCommandBuffer");
        return 0;
    }

    VkCommandBufferSubmitInfo cmds[2];
    uint32_t cmd_count = 0;
    if (r->upload) {
        if (!vela_vulkan_result(vk, vkEndCommandBuffer(r->upload), "vkEndCommandBuffer(upload)")) {
            for (int i = 0; i < wait_count; ++i) if (wait_fds[i] >= 0) close(wait_fds[i]);
            abandon_unsubmitted(r, cmd);
            if (!vela_vulkan_unusable(vk)) vela_vulkan_abort(vk, "vkEndCommandBuffer(upload)");
            return 0;
        }
        cmds[cmd_count++] = (VkCommandBufferSubmitInfo) {
            .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
            .commandBuffer = r->upload,
        };
    }
    cmds[cmd_count++] = (VkCommandBufferSubmitInfo) {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_SUBMIT_INFO,
        .commandBuffer = cmd,
    };

    // Keep the device dependency even after a host poll observed completion:
    // the semaphore wait also supplies visibility for aliased image imports.
    // Kernel fences (sync_files) become semaphores the GPU waits for.
    // Both buffers grow independently; on OOM vela_grow fails fast.
    vela_wait_arrays_reserve(&r->wait_infos, &r->wait_infos_capacity,
        &r->wait_semaphores, &r->wait_semaphores_capacity, wait_count + (wait_point > 0));
    uint32_t waits = 0;
    bool inputs_ready = true;
    for (int i = 0; i < wait_count; ++i) {
        int fd = wait_fds[i];
        if (vela_vulkan_unusable(vk)) { if (fd >= 0) close(fd); inputs_ready = false; continue; }
        // Most app commits have already been held until ready by scene/ready.
        // Avoid importing a completed fence into the driver for every draw.
        if (vela_sync_ready(fd)) {
            close(fd);
            continue;
        }
        if (!vk->sync_file) {
            inputs_ready = vela_sync_wait_close(fd) && inputs_ready;
            continue;
        }
        VkSemaphore semaphore = take_semaphore(r, false);
        const VkImportSemaphoreFdInfoKHR import_info = {
            .sType = VK_STRUCTURE_TYPE_IMPORT_SEMAPHORE_FD_INFO_KHR,
            .semaphore = semaphore,
            .flags = VK_SEMAPHORE_IMPORT_TEMPORARY_BIT,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
            .fd = fd,
        };
        VkResult imported = semaphore
            ? vk->import_semaphore_fd(vk->device, &import_info) : VK_ERROR_OUT_OF_HOST_MEMORY;
        if (!semaphore || !vela_vulkan_result(vk, imported, "vkImportSemaphoreFdKHR")) {
            // Never wait on a producer fence when Vulkan has already failed.
            if (vela_vulkan_unusable(vk)) { close(fd); inputs_ready = false; }
            else inputs_ready = vela_sync_wait_close(fd) && inputs_ready;
            if (semaphore) {
                // A semaphore involved in device loss must never re-enter a
                // reuse pool. Destruction is legal after VK_ERROR_DEVICE_LOST.
                if (vela_vulkan_unusable(vk)) vkDestroySemaphore(vk->device, semaphore, NULL);
                else give_back_semaphore(r, semaphore, false);
            }
            continue;
        }
        r->wait_semaphores[waits] = semaphore;
        r->wait_infos[waits] = (VkSemaphoreSubmitInfo) {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = semaphore,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        };
        ++waits;
    }

    if (wait_point) {
        // Not a pooled binary semaphore: don't include it in the input-fence
        // retirement loops. The wait covers every stage, including ownership
        // and layout transitions for aliased imports of our output buffers.
        r->wait_infos[waits] = (VkSemaphoreSubmitInfo) {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = r->timeline,
            .value = wait_point,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        };
    }

    uint64_t point = r->last_point + 1;
    VkSemaphoreSubmitInfo signals[2] = {
        {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
            .semaphore = r->timeline,
            .value = point,
            .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
        },
    };
    uint32_t signal_count = 1;
    VkSemaphore release = VK_NULL_HANDLE;
    bool export_sync = release_fd && vk->sync_file && inputs_ready && !vela_vulkan_unusable(vk);
    struct release_fence *fence = export_sync ? take_release_fence(r) : NULL;
    if (export_sync && !fence) {
        release = take_semaphore(r, true);
        if (release) {
            signals[signal_count++] = (VkSemaphoreSubmitInfo) {
                .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
                .semaphore = release,
                .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
            };
        }
    }

    const VkSubmitInfo2 submit_info = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = waits + (wait_point > 0),
        .pWaitSemaphoreInfos = r->wait_infos,
        .commandBufferInfoCount = cmd_count,
        .pCommandBufferInfos = cmds,
        .signalSemaphoreInfoCount = signal_count,
        .pSignalSemaphoreInfos = signals,
    };
    VkResult submitted = inputs_ready && !vela_vulkan_unusable(vk)
        ? vkQueueSubmit2(vk->queue, 1, &submit_info, fence ? fence->handle : VK_NULL_HANDLE)
        : VK_ERROR_INITIALIZATION_FAILED;
    bool ok = inputs_ready && vela_vulkan_result(vk, submitted, "vkQueueSubmit2");

    // Command buffers become available again once the GPU has executed them.
    VkCommandBuffer upload = r->upload;
    r->upload = VK_NULL_HANDLE;
    for (int i = 0; i < r->command_count; ++i) {
        if (r->commands[i].cmd == cmd || r->commands[i].cmd == upload) {
            r->commands[i].busy = false;
            r->commands[i].point = ok ? point : 0;
        }
    }

    if (!ok) {
        wlr_log(WLR_ERROR, "Renderer: GPU submission failed");
        // Recorded SHM texture uploads cannot safely be replayed after this
        // error; restart rather than presenting their uncommitted contents.
        if (!vela_vulkan_unusable(vk)) vela_vulkan_abort(vk, "vkQueueSubmit2");
        // Semaphores in an uncertain state: better throw them away.
        for (uint32_t i = 0; i < waits; ++i) {
            vkDestroySemaphore(vk->device, r->wait_semaphores[i], NULL);
        }
        if (release) {
            vkDestroySemaphore(vk->device, release, NULL);
        }
        for (int i = 0; i < r->staging_count; ++i) {
            if (r->staging[i].point == UINT64_MAX) {
                r->staging[i].point = r->last_point;
            }
        }
        return 0;
    }

    r->last_point = point;
    for (int i = 0; i < r->staging_count; ++i) {
        if (r->staging[i].point == UINT64_MAX) {
            r->staging[i].point = point;
        }
    }
    for (uint32_t i = 0; i < waits; ++i) {
        track_used_semaphore(r, point, r->wait_semaphores[i], VK_NULL_HANDLE, RECYCLE_WAIT);
    }
    if (fence) {
        *release_fd = export_release_fence(r, fence);
        if (fence->pending_fd) fence->point = point;
    } else if (release) {
        const VkSemaphoreGetFdInfoKHR get_info = {
            .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
            .semaphore = release,
            .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
        };
        bool exported =
            vela_vulkan_result(vk, vk->get_semaphore_fd(vk->device, &get_info, release_fd), "vkGetSemaphoreFdKHR");
        if (!exported) {
            *release_fd = -1;
            // The semaphore may remain signaled: destroy it rather than
            // returning it to the reuse pool, once the whole batch is done.
            track_failed_export(r, release);
        } else {
            remember_completion(r, *release_fd, point);
            track_used_semaphore(r, point, release, VK_NULL_HANDLE, RECYCLE_RELEASE);
        }
    }
    // Diagnostics: VELA_DEBUG_SYNC=1 makes the CPU wait for the GPU at every
    // submission, so whoever reads our buffers surely finds them finished.
    // Without sync_files the CPU waits anyway.
    if ((release_fd && *release_fd < 0) || vela_env_one("VELA_DEBUG_SYNC")) {
        if (!vela_renderer_wait(r, point)) {
            // A debug-sync wait can fail after successfully exporting a fence.
            // A zero return means callers cannot take ownership of that FD.
            if (release_fd && *release_fd >= 0) {
                close(*release_fd);
                *release_fd = -1;
            }
            return 0;
        }
    }
    return vela_vulkan_unusable(vk) ? 0 : point;
}

uint64_t vela_renderer_submit(struct vela_renderer *r, VkCommandBuffer cmd, const int *wait_fds, int wait_count,
    int *release_fd)
{
    return submit(r, cmd, wait_fds, wait_count, release_fd, r->readback_point);
}

uint64_t vela_renderer_submit_readback(struct vela_renderer *r, VkCommandBuffer cmd)
{
    // Explicit GPU dependencies in both directions. In particular, a cancelled
    // source may return to the swapchain before the copy has finished reading it.
    uint64_t point = submit(r, cmd, NULL, 0, NULL, r->last_point);
    if (point) r->readback_point = point;
    return point;
}

uint64_t vela_renderer_completed(struct vela_renderer *r)
{
    if (vela_vulkan_unusable(r->vk)) return r->completed;
    uint64_t value = 0;
    if (vela_vulkan_result(r->vk, vkGetSemaphoreCounterValue(r->vk->device, r->timeline, &value),
            "vkGetSemaphoreCounterValue")) {
        r->completed = value;
    }
    return r->completed;
}

bool vela_renderer_wait(struct vela_renderer *r, uint64_t point)
{
    if (vela_vulkan_unusable(r->vk)) return false;
    if (point == 0 || point <= r->completed) return true;
    const VkSemaphoreWaitInfo info = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO,
        .semaphoreCount = 1,
        .pSemaphores = &r->timeline,
        .pValues = &point,
    };
    // Bounded: a submission can wait on a client's fence, and a fence that
    // never signals must not freeze the event loop for good. Past the
    // drivers' own hang detection the GPU is not coming back: end the
    // compositor (the supervisor restarts it, locked if it was).
    VkResult waited = vkWaitSemaphores(r->vk->device, &info, VELA_RENDERER_WAIT_TIMEOUT_NS);
    if (waited == VK_TIMEOUT) {
        wlr_log(WLR_ERROR, "Renderer: the GPU did not finish within %llu s",
            (unsigned long long)(VELA_RENDERER_WAIT_TIMEOUT_NS / VELA_NS_PER_SEC));
    }
    if (!vela_vulkan_result(r->vk, waited, "vkWaitSemaphores")) {
        if (!r->vk->loss.lost) vela_vulkan_abort(r->vk, waited == VK_TIMEOUT ? "vkWaitSemaphores(timeout)"
                                                                              : "vkWaitSemaphores");
        return false;
    }
    bool completed = vela_renderer_completed(r) >= point && !vela_vulkan_unusable(r->vk);
    if (!completed && !vela_vulkan_unusable(r->vk)) {
        vela_vulkan_abort(r->vk, "vkGetSemaphoreCounterValue(after wait)");
    }
    return completed;
}

// The latest point an imported buffer still waits for, 0 if none.
static uint64_t pending_buffer_point(const struct vela_renderer *r)
{
    uint64_t point = 0;
    for (int i = 0; i < r->retired_count; ++i) {
        if (r->retired[i].buffer && r->retired[i].point > point) point = r->retired[i].point;
    }
    return point;
}

// A sync_file signaled once the GPU has reached `point`, -1 if there is none.
// A submission that already exported its end at or after `point` covers it
// (render passes do, for implicit sync); otherwise an empty batch waits for
// the timeline and exports its own end.
static int completion_sync_file(struct vela_renderer *r, uint64_t point)
{
    if (r->completion_point >= point) {
        return fcntl(r->completion_fd, F_DUPFD_CLOEXEC, 3);
    }
    struct vela_vulkan *vk = r->vk;
    if (!vk->sync_file || vela_vulkan_unusable(vk)) return -1;
    // On Venus, watch the duplicate already held to protect fence reuse.
    // The slot can be recycled before the event loop dispatches the watch,
    // so the watch needs its own descriptor. Never export an extra binary
    // semaphore on Venus: the export itself can block until the GPU is idle.
    if (vk->venus) {
        for (size_t i = 0; i < sizeof(r->release_fences) / sizeof(r->release_fences[0]); ++i) {
            const struct release_fence *slot = &r->release_fences[i];
            if (slot->pending_fd && slot->point >= point) return fcntl(slot->pending_fd, F_DUPFD_CLOEXEC, 3);
        }
        return -1;
    }
    VkSemaphore end = take_semaphore(r, true);
    if (!end) return -1;
    const VkFenceCreateInfo fence_info = { .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO };
    VkFence fence = VK_NULL_HANDLE;
    if (!vela_vulkan_result(vk, vkCreateFence(vk->device, &fence_info, NULL, &fence), "vkCreateFence(retirement)")) {
        if (vela_vulkan_unusable(vk))
            vkDestroySemaphore(vk->device, end, NULL);
        else
            give_back_semaphore(r, end, true);
        return -1;
    }
    const VkSemaphoreSubmitInfo wait = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = r->timeline,
        .value = point,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    const VkSemaphoreSubmitInfo signal = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_SUBMIT_INFO,
        .semaphore = end,
        .stageMask = VK_PIPELINE_STAGE_2_ALL_COMMANDS_BIT,
    };
    const VkSubmitInfo2 info = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO_2,
        .waitSemaphoreInfoCount = 1,
        .pWaitSemaphoreInfos = &wait,
        .signalSemaphoreInfoCount = 1,
        .pSignalSemaphoreInfos = &signal,
    };
    VkResult submitted = vkQueueSubmit2(vk->queue, 1, &info, fence);
    if (!vela_vulkan_result(vk, submitted, "vkQueueSubmit2(retirement)")) {
        vkDestroyFence(vk->device, fence, NULL);
        vkDestroySemaphore(vk->device, end, NULL); // in an uncertain state
        // Out-of-memory leaves referenced state unchanged: let the timer
        // fallback run instead of terminating the compositor.
        if (submitted != VK_ERROR_OUT_OF_HOST_MEMORY && submitted != VK_ERROR_OUT_OF_DEVICE_MEMORY
            && !vela_vulkan_unusable(vk)) {
            vela_vulkan_abort(vk, "vkQueueSubmit2(retirement)");
        }
        return -1;
    }
    const VkSemaphoreGetFdInfoKHR get_info = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
        .semaphore = end,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    int fd = -1;
    bool exported =
        vela_vulkan_result(vk, vk->get_semaphore_fd(vk->device, &get_info, &fd), "vkGetSemaphoreFdKHR(retirement)");
    if (!exported) {
        fd = -1;
    }
    // The empty batch does not advance r->timeline: track its own fence so
    // `end` is retired only after the batch actually completes, and never
    // reuse a semaphore whose export failed (it may remain signaled).
    track_used_semaphore(r, 0, end, fence, exported ? RECYCLE_RELEASE : DISCARD_RELEASE);
    return fd;
}

static int retirement_timer(void *data);

// A wakeup in a millisecond; the timer source is created on first use, so
// that failing to create it costs only polling, never the sync_file watch.
static bool start_retirement_timer(struct vela_renderer *r)
{
    if (r->retire_timer_armed) return true;
    if (!r->retire_timer) {
        struct wl_event_loop *loop = wl_display_get_event_loop(r->vk->loss_display);
        r->retire_timer = wl_event_loop_add_timer(loop, retirement_timer, r);
        if (!r->retire_timer) return false;
    }
    r->retire_timer_armed = wl_event_source_timer_update(r->retire_timer, 1) == 0;
    return r->retire_timer_armed;
}

static bool arm_retirement_timer(struct vela_renderer *r, uint64_t point)
{
    if (start_retirement_timer(r)) {
        if (point > r->retire_poll_point) r->retire_poll_point = point;
        return true;
    }
    // Without a timer wakeup an idle desktop cannot retire the import later:
    // wait synchronously for the GPU to reach `point`, then collect.
    wlr_log(WLR_ERROR, "Renderer: failed to arm buffer-retirement timer; waiting synchronously");
    if (vela_renderer_wait(r, point)) {
        vela_renderer_collect(r);
    }
    return false;
}

static int retirement_ready(int fd, uint32_t mask, void *data)
{
    (void)mask;
    struct vela_renderer *r = data;
    // Keep the watch active through callbacks, so recursive retirement
    // can't replace it before we check the timeline value sampled by collect.
    vela_renderer_collect(r);
    wl_event_source_remove(r->retire_watch);
    r->retire_watch = NULL;
    close(fd);
    // A sync_file may signal before the timeline counter advances. Poll
    // briefly instead of watching an already readable descriptor again.
    if (!vela_vulkan_unusable(r->vk) && r->completed < r->retire_watch_point
        && arm_retirement_timer(r, r->retire_watch_point)) {
        return 0;
    }
    arm_retirement(r);
    return 0;
}

static int retirement_timer(void *data)
{
    struct vela_renderer *r = data;
    r->retire_timer_armed = false;
    vela_renderer_collect(r);
    arm_retirement(r);
    return 0;
}

// Whether a semaphore waits for a fence (an empty retirement batch, a failed
// export) that has not signaled yet.
static bool fence_pending(const struct vela_renderer *r)
{
    for (int i = 0; i < r->used_semaphore_count; ++i) {
        if (r->used_semaphores[i].fence) return true;
    }
    return false;
}

// Collects imported buffers as soon as the GPU is done with them, even on an
// idle desktop: one watch at a time, for the latest point they wait for.
static void arm_retirement(struct vela_renderer *r)
{
    if (r->retire_watch || r->retire_timer_armed || r->destroying || !r->vk->loss_display
        || vela_vulkan_unusable(r->vk)) {
        return;
    }
    const uint64_t point = pending_buffer_point(r);
    if (!point) {
        r->retire_poll_point = 0;
        // No buffer waits any more, but a retirement fence can signal after
        // the timeline: free its semaphore without waiting for a frame. If
        // the timer cannot run, the next collection frees it.
        if (fence_pending(r)) start_retirement_timer(r);
        return;
    }
    struct wl_event_loop *loop = wl_display_get_event_loop(r->vk->loss_display);
    // Once sync_file export or watch registration fell back to timer polling
    // for `point` (or a fence signaled ahead of the timeline counter), keep
    // polling until `point` completes instead of resubmitting empty batches.
    if (r->retire_poll_point < point) {
        const int fd = completion_sync_file(r, point);
        if (fd >= 0) {
            r->retire_watch = wl_event_loop_add_fd(loop, fd, WL_EVENT_READABLE, retirement_ready, r);
            if (r->retire_watch) {
                r->retire_watch_fd = fd;
                r->retire_watch_point = point;
                return;
            }
            close(fd);
        }
        if (vela_vulkan_unusable(r->vk)) return;
    }
    // Without sync_files (or after fallback): look again every millisecond
    // until the GPU is done.
    arm_retirement_timer(r, point);
}

void vela_renderer_retire_buffer(
    struct vela_renderer *r, VkImage image, VkImageView view, VkDeviceMemory memory, struct wlr_buffer *buffer)
{
    // Recorded SHM uploads still need the next submission. They never touch
    // an imported dmabuf, whose client may be waiting for release while idle.
    uint64_t point = r->upload && !buffer ? r->last_point + 1 : r->last_point;
    bool can_destroy_now = false;
    if (!vela_vulkan_unusable(r->vk)) {
        can_destroy_now = point <= vela_renderer_completed(r);
        // A failed Vulkan counter query can make the device unusable.
        if (vela_vulkan_unusable(r->vk)) can_destroy_now = false;
    }
    if (can_destroy_now) {
        VkDevice device = r->vk->device;
        if (view) {
            vkDestroyImageView(device, view, NULL);
        }
        vkDestroyImage(device, image, NULL);
        if (memory) {
            vkFreeMemory(device, memory, NULL);
        }
        if (buffer) wlr_buffer_unlock(buffer);
        return;
    }
    r->retired = vela_grow(r->retired, &r->retired_capacity, r->retired_count + 1, sizeof(*r->retired));
    r->retired[r->retired_count++] = (struct retired_image) { point, image, view, memory, buffer };
    // A client may wait for wl_buffer.release before drawing again. Collect
    // even on an idle desktop, without waiting for another output frame.
    if (buffer) arm_retirement(r);
}

void vela_renderer_retire_image(struct vela_renderer *r, VkImage image, VkImageView view, VkDeviceMemory memory)
{
    vela_renderer_retire_buffer(r, image, view, memory, NULL);
}

void vela_renderer_collect(struct vela_renderer *r)
{
    if (vela_vulkan_unusable(r->vk)) return;
    VkDevice device = r->vk->device;
    uint64_t done = vela_renderer_completed(r);
    if (vela_vulkan_unusable(r->vk)) return;

    int kept = 0;
    for (int i = 0; i < r->used_semaphore_count; ++i) {
        struct used_semaphore used = r->used_semaphores[i];
        bool finished = false;
        if (used.fence) {
            if (!vela_vulkan_unusable(r->vk)) {
                VkResult status = vkGetFenceStatus(device, used.fence);
                if (status == VK_SUCCESS) {
                    finished = true;
                } else if (status != VK_NOT_READY) {
                    vela_vulkan_result(r->vk, status, "vkGetFenceStatus(retirement)");
                }
            }
        } else {
            finished = used.point <= done;
        }
        if (finished) {
            if (used.fence) vkDestroyFence(device, used.fence, NULL);
            if (used.action == DISCARD_RELEASE)
                vkDestroySemaphore(device, used.semaphore, NULL);
            else
                give_back_semaphore(r, used.semaphore, used.action == RECYCLE_RELEASE);
        } else {
            r->used_semaphores[kept++] = used;
        }
    }
    r->used_semaphore_count = kept;
    if (done >= r->retire_poll_point) r->retire_poll_point = 0;

    // Compact r->retired before unlocking buffers: dropping the last lock on a
    // buffer can run destroy callbacks that retire further textures.
    for (;;) {
        struct wlr_buffer *unlocks[16];
        int unlock_count = 0;
        kept = 0;
        for (int i = 0; i < r->retired_count; ++i) {
            struct retired_image retired = r->retired[i];
            if (retired.point > done || (retired.buffer && unlock_count == 16)) {
                r->retired[kept++] = retired;
                continue;
            }
            if (retired.view) {
                vkDestroyImageView(device, retired.view, NULL);
            }
            vkDestroyImage(device, retired.image, NULL);
            if (retired.memory) {
                vkFreeMemory(device, retired.memory, NULL);
            }
            if (retired.buffer) unlocks[unlock_count++] = retired.buffer;
        }
        r->retired_count = kept;
        for (int i = 0; i < unlock_count; ++i) wlr_buffer_unlock(unlocks[i]);
        if (unlock_count < 16 || vela_vulkan_unusable(r->vk)) break;
    }

    // Keep a few idle chunks of each kind, so uploads can't evict readback
    // buffers. Upload chunks beyond those go once they have rested a while
    // (VELA_UPLOAD_IDLE_NS): all of them are within the upload budget.
    int idle[2] = { 0 };
    kept = 0;
    const int64_t now = vela_now_ns();
    for (int i = 0; i < r->staging_count; ++i) {
        struct staging_chunk chunk = r->staging[i];
        bool unused = !chunk.readers && chunk.point != UINT64_MAX && chunk.point <= done;
        bool resting = chunk.readback || now - chunk.staged_at > VELA_UPLOAD_IDLE_NS;
        if (unused && ++idle[chunk.readback] > IDLE_STAGING_CHUNKS_KEPT && resting) {
            if (chunk.buffer == r->upload_chunk) r->upload_chunk = VK_NULL_HANDLE;
            vkDestroyBuffer(device, chunk.buffer, NULL);
            vkFreeMemory(device, chunk.memory, NULL);
            continue;
        }
        r->staging[kept++] = chunk;
    }
    r->staging_count = kept;
}

// ----------------------------------------------------------- pipelines --

VkPipeline vela_renderer_pipeline(struct vela_renderer *r, VkFormat target, enum vela_pipeline_kind kind, bool blend)
{
    if (vela_vulkan_unusable(r->vk)) return VK_NULL_HANDLE;
    for (int i = 0; i < r->pipeline_count; ++i) {
        const struct pipeline_entry *entry = &r->pipelines[i];
        if (entry->format == target && entry->kind == kind && entry->blend == blend) {
            return entry->pipeline;
        }
    }

    VkShaderModule fragment = r->rect_frag;
    switch (kind) {
    case VELA_PIPELINE_TEXTURE: fragment = r->texture_frag; break;
    case VELA_PIPELINE_RECT: break; // already the default shader
    case VELA_PIPELINE_SHADOW: fragment = r->shadow_frag; break;
    case VELA_PIPELINE_BLUR_DOWN: fragment = r->blur_down_frag; break;
    case VELA_PIPELINE_BLUR_UP: fragment = r->blur_up_frag; break;
    case VELA_PIPELINE_BLUR_MIX: fragment = r->blur_mix_frag; break;
    }
    const VkPipelineShaderStageCreateInfo stages[] = {
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_VERTEX_BIT,
            .module = r->vert,
            .pName = "main" },
        { .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_FRAGMENT_BIT,
            .module = fragment,
            .pName = "main" },
    };
    const VkPipelineVertexInputStateCreateInfo vertex_input = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO,
    };
    const VkPipelineInputAssemblyStateCreateInfo assembly = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO,
        .topology = VK_PRIMITIVE_TOPOLOGY_TRIANGLE_STRIP,
    };
    const VkPipelineViewportStateCreateInfo viewport = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO,
        .viewportCount = 1,
        .scissorCount = 1,
    };
    const VkPipelineRasterizationStateCreateInfo raster = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO,
        .polygonMode = VK_POLYGON_MODE_FILL,
        .cullMode = VK_CULL_MODE_NONE,
        .frontFace = VK_FRONT_FACE_COUNTER_CLOCKWISE,
        .lineWidth = 1.0f,
    };
    const VkPipelineMultisampleStateCreateInfo multisample = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO,
        .rasterizationSamples = VK_SAMPLE_COUNT_1_BIT,
    };
    // Premultiplied alpha, blended in linear space (the view is _SRGB).
    const VkPipelineColorBlendAttachmentState blend_attachment = {
        .blendEnable = blend ? VK_TRUE : VK_FALSE,
        .srcColorBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstColorBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .colorBlendOp = VK_BLEND_OP_ADD,
        .srcAlphaBlendFactor = VK_BLEND_FACTOR_ONE,
        .dstAlphaBlendFactor = VK_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
        .alphaBlendOp = VK_BLEND_OP_ADD,
        .colorWriteMask
        = VK_COLOR_COMPONENT_R_BIT | VK_COLOR_COMPONENT_G_BIT | VK_COLOR_COMPONENT_B_BIT | VK_COLOR_COMPONENT_A_BIT,
    };
    const VkPipelineColorBlendStateCreateInfo blend_state = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO,
        .attachmentCount = 1,
        .pAttachments = &blend_attachment,
    };
    const VkDynamicState dynamic_states[] = { VK_DYNAMIC_STATE_VIEWPORT, VK_DYNAMIC_STATE_SCISSOR };
    const VkPipelineDynamicStateCreateInfo dynamic = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO,
        .dynamicStateCount = 2,
        .pDynamicStates = dynamic_states,
    };
    const VkPipelineRenderingCreateInfo rendering = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_RENDERING_CREATE_INFO,
        .colorAttachmentCount = 1,
        .pColorAttachmentFormats = &target,
    };
    const VkGraphicsPipelineCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO,
        .pNext = &rendering,
        .stageCount = 2,
        .pStages = stages,
        .pVertexInputState = &vertex_input,
        .pInputAssemblyState = &assembly,
        .pViewportState = &viewport,
        .pRasterizationState = &raster,
        .pMultisampleState = &multisample,
        .pColorBlendState = &blend_state,
        .pDynamicState = &dynamic,
        .layout = r->layout,
    };
    VkPipeline pipeline = VK_NULL_HANDLE;
    if (!vela_vulkan_result(r->vk,
            vkCreateGraphicsPipelines(r->vk->device, VK_NULL_HANDLE, 1, &info, NULL, &pipeline),
            "vkCreateGraphicsPipelines")) {
        wlr_log(WLR_ERROR, "Renderer: can't create a pipeline");
        return VK_NULL_HANDLE;
    }
    r->pipelines = vela_grow(r->pipelines, &r->pipeline_capacity, r->pipeline_count + 1, sizeof(*r->pipelines));
    r->pipelines[r->pipeline_count++] = (struct pipeline_entry) { target, kind, blend, pipeline };
    return pipeline;
}

// ---------------------------------------------------------------- blur --

bool vela_renderer_prepare_blur(struct vela_renderer *r, uint32_t width, uint32_t height)
{
    if (vela_vulkan_unusable(r->vk)) return false;
    VkDevice device = r->vk->device;
    for (int level = 0; level < VELA_BLUR_LEVELS; ++level) {
        uint32_t need_width = (width + (2u << level) - 1) >> (level + 1);
        uint32_t need_height = (height + (2u << level) - 1) >> (level + 1);
        need_width = need_width ? need_width : 1;
        need_height = need_height ? need_height : 1;
        struct vela_blur_image *current = &r->blur[level];
        if (current->image && current->width >= need_width && current->height >= need_height) {
            continue;
        }
        // Larger than needed, so it isn't redone for every slightly larger
        // zone. Allocate the replacement before retiring the existing image so
        // an earlier queued blur never ends up with VK_NULL_HANDLE on OOM.
        uint32_t alloc_width = (need_width > current->width ? need_width : current->width) + 64;
        uint32_t alloc_height = (need_height > current->height ? need_height : current->height) + 64;
        const VkImageCreateInfo image_info = {
            .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
            .imageType = VK_IMAGE_TYPE_2D,
            .format = VELA_BLUR_FORMAT,
            .extent = { alloc_width, alloc_height, 1 },
            .mipLevels = 1,
            .arrayLayers = 1,
            .samples = VK_SAMPLE_COUNT_1_BIT,
            .tiling = VK_IMAGE_TILING_OPTIMAL,
            .usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
            .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
            .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
        };
        struct vela_blur_image image = { .width = alloc_width, .height = alloc_height };
        bool ok = vela_vulkan_result(r->vk,
            vkCreateImage(device, &image_info, NULL, &image.image), "vkCreateImage(blur)");
        if (ok) {
            VkMemoryRequirements requirements;
            vkGetImageMemoryRequirements(device, image.image, &requirements);
            const VkMemoryAllocateInfo alloc_info = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
                .allocationSize = requirements.size,
                .memoryTypeIndex
                = vela_vulkan_memory_type(r->vk, requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT),
            };
            ok = alloc_info.memoryTypeIndex != UINT32_MAX
                && vela_vulkan_result(r->vk, vkAllocateMemory(device, &alloc_info, NULL, &image.memory),
                    "vkAllocateMemory(blur)")
                && vela_vulkan_result(r->vk, vkBindImageMemory(device, image.image, image.memory, 0),
                    "vkBindImageMemory(blur)");
        }
        if (ok) {
            const VkImageViewCreateInfo view_info = {
                .sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO,
                .image = image.image,
                .viewType = VK_IMAGE_VIEW_TYPE_2D,
                .format = VELA_BLUR_FORMAT,
                .subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 },
            };
            ok = vela_vulkan_result(r->vk, vkCreateImageView(device, &view_info, NULL, &image.view),
                "vkCreateImageView(blur)");
        }
        if (!ok) {
            wlr_log(WLR_ERROR, "Renderer: blur image unavailable (%ux%u)", alloc_width, alloc_height);
            destroy_blur_image(device, &image);
            return false;
        }
        if (current->image) {
            vela_renderer_retire_image(r, current->image, current->view, current->memory);
            if (vela_vulkan_unusable(r->vk)) {
                destroy_blur_image(device, &image);
                memset(current, 0, sizeof(*current));
                return false;
            }
        }
        *current = image;
    }
    return true;
}

// -------------------------------------------------------- wlr_renderer --

static const struct wlr_drm_format_set *get_texture_formats(struct wlr_renderer *wlr, uint32_t caps)
{
    struct vela_renderer *r = (struct vela_renderer *)wlr;
    if (caps == WLR_BUFFER_CAP_DMABUF) {
        return r->vk->lavapipe ? NULL : &r->vk->texture_formats;
    }
    if (caps == WLR_BUFFER_CAP_DATA_PTR) {
        return &r->shm_formats;
    }
    return NULL;
}

static const struct wlr_drm_format_set *get_render_formats(struct wlr_renderer *wlr)
{
    return &((struct vela_renderer *)wlr)->vk->render_formats;
}

static void renderer_destroy(struct wlr_renderer *wlr)
{
    destroy((struct vela_renderer *)wlr);
}

static int get_drm_fd(struct wlr_renderer *wlr)
{
    return ((struct vela_renderer *)wlr)->vk->render_fd;
}

static struct wlr_texture *texture_from_buffer(struct wlr_renderer *wlr, struct wlr_buffer *buffer)
{
    return vela_texture_create((struct vela_renderer *)wlr, buffer);
}

static struct wlr_render_pass *begin_buffer_pass(struct wlr_renderer *wlr, struct wlr_buffer *buffer,
    const struct wlr_buffer_pass_options *options)
{
    struct vela_pass *pass = vela_renderer_begin_pass((struct vela_renderer *)wlr, buffer);
    if (!pass) {
        return NULL;
    }
    if (options && options->signal_timeline) {
        vela_pass_signal_on_done(pass, options->signal_timeline, options->signal_point);
    }
    return vela_pass_wlr(pass);
}

static const struct wlr_renderer_impl renderer_impl = {
    .get_texture_formats = get_texture_formats,
    .get_render_formats = get_render_formats,
    .destroy = renderer_destroy,
    .get_drm_fd = get_drm_fd,
    .texture_from_buffer = texture_from_buffer,
    .begin_buffer_pass = begin_buffer_pass,
};
