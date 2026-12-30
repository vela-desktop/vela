// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Shared-memory uploads under the staging budget, and the image-extent cap,
// without a GPU (docs/memory-allocation-policy.md, point 6 and "Tests"): the
// production renderer.c, texture.c and pass.c on a fake Vulkan device that
// keeps images and buffers in memory and runs the recorded copies and draws
// when its timeline reaches them, as a GPU would. Every draw checks that the
// image it reads is one whole buffer a client committed, never a mix.
//
// The budget is the production code's, with smaller numbers: pieces of
// 64 KiB and 8 chunks (512 KiB), so buffers above it stay small.
#undef NDEBUG
#define VELA_UPLOAD_PIECE_BYTES (64u * 1024u)
#define VELA_UPLOAD_MAX_CHUNKS 8
#include <assert.h>
#include <dirent.h>
#include <drm_fourcc.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <wayland-server-core.h>
// Inject failures only in the renderer's retirement event sources.
static struct wl_event_source *add_watch(
    struct wl_event_loop *loop, int fd, uint32_t mask, wl_event_loop_fd_func_t func, void *data);
static int update_timer(struct wl_event_source *timer, int ms);
#define wl_event_loop_add_fd add_watch
#define wl_event_source_timer_update update_timer
static struct wl_event_source *add_timer(struct wl_event_loop *loop, wl_event_loop_timer_func_t func, void *data);
#define wl_event_loop_add_timer add_timer
#include "../src/render/renderer.c"
#undef wl_event_loop_add_fd
#undef wl_event_source_timer_update
#include "../src/render/texture.c"
#include "../src/render/pass.c"
#undef wl_event_loop_add_timer
#include "alloc_count.h"
#define VELA_TEST_CUSTOM_BARRIERS
#include "vulkan_stubs.h"

#define BUDGET (VELA_UPLOAD_MAX_CHUNKS * VELA_UPLOAD_PIECE_BYTES)
#define BPP 4

void _wlr_log(enum wlr_log_importance importance, const char *format, ...) {}

// ------------------------------------------------------ the fake device --

struct fake_memory {
    size_t size;
    uint8_t *data;
};

struct fake_buffer {
    size_t size;
    struct fake_memory *memory;
    bool destroyed;
    bool readback; // readback staging, outside the upload budget
};

struct fake_image {
    uint32_t width, height;
    struct fake_memory *memory;
    bool destroyed;
    bool target; // a render target: never checked
    bool clone_pending; // a full image copy must finish before the first damaged row
};

struct fake_view {
    struct fake_image *image;
    bool destroyed;
};

enum op_kind { OP_COPY_BUFFER, OP_COPY_IMAGE, OP_DRAW, OP_READ_IMAGE };

struct op {
    enum op_kind kind;
    struct fake_buffer *buffer;
    VkDeviceSize offset;
    struct fake_image *src, *dst;
    int32_t x, y;
    uint32_t width, height;
    struct fake_view *view;
};

struct fake_cmd {
    struct op *ops;
    int count, capacity;
};

struct submission {
    uint64_t point;
    struct op *ops;
    int count;
};

struct fake_fence {
    uint64_t point;
    bool signaled;
    bool destroyed;
};

static uint64_t completed_point;
static bool gpu_lag; // the GPU runs only when complete_gpu() says so
static bool fence_lag; // empty-batch fences stay unsignaled until signal_pending_fences()
static int queue_submissions; // vkQueueSubmit2 batches, empty ones included
static int live_fences;
static VkResult next_submit_result = VK_SUCCESS;
static VkResult next_export_result = VK_SUCCESS;
static VkResult next_wait_idle_result = VK_SUCCESS;
static bool fail_watch, fail_update;
static bool fail_view, fail_readback_buffer;
static bool fail_timers; // wl_event_loop_add_timer returns NULL
static uint64_t queued_end; // the latest point any batch queued so far ends at
// Semaphores destroyed, in order: a handle must appear at most once.
static VkSemaphore destroyed_semaphores[64];
static int destroyed_semaphore_count;
static struct fake_fence *pending_fences[64];
static int pending_fence_count;

static void signal_pending_fences(uint64_t point)
{
    if (fence_lag) return;
    int kept = 0;
    for (int i = 0; i < pending_fence_count; ++i) {
        if (pending_fences[i]->point <= point) {
            pending_fences[i]->signaled = true;
        } else {
            pending_fences[kept++] = pending_fences[i];
        }
    }
    pending_fence_count = kept;
}

// Binary semaphores signaled by a batch: the timeline point that batch ends
// at, so their sync_files (eventfds here) signal only once the GPU gets there.
static struct signaled {
    VkSemaphore semaphore;
    uint64_t point;
} signaled[64];
static int signaled_count;
static struct pending_fd {
    int fd; // our own copy: the renderer closes the one it gets
    uint64_t point;
} pending_fds[64];
static int pending_fd_count;

static void signal_pending_fds(uint64_t point)
{
    int kept = 0;
    for (int i = 0; i < pending_fd_count; ++i) {
        if (pending_fds[i].point <= point) {
            const uint64_t one = 1;
            assert(write(pending_fds[i].fd, &one, sizeof(one)) == sizeof(one));
            close(pending_fds[i].fd);
        } else {
            pending_fds[kept++] = pending_fds[i];
        }
    }
    pending_fd_count = kept;
}
static struct submission *queue;
static int queue_count, queue_capacity;

// Everything made, freed at the end (destroyed objects stay readable, so a
// late use is caught instead of crashing).
static void **made;
static int made_count, made_capacity;
static struct fake_cmd *cmds[64];
static int cmd_count;
static int live_images, live_memory; // created minus destroyed

// The largest upload staging allocated at once, the largest piece copied.
static size_t staging_bytes, staging_peak, largest_piece, upload_chunk_size;
static int images_created, imports, piece_copies;

static void *make(size_t size)
{
    void *object = calloc(1, size);
    assert(object);
    if (made_count == made_capacity) {
        made_capacity = made_capacity ? made_capacity * 2 : 64;
        void **grown = realloc(made, (size_t)made_capacity * sizeof(*made));
        assert(grown);
        made = grown;
    }
    made[made_count++] = object;
    return object;
}

// What a draw reads must be one whole buffer the test committed.
static void (*check_drawn)(const struct fake_image *image);

static void run(const struct op *op)
{
    switch (op->kind) {
    case OP_COPY_BUFFER: {
        assert(!op->buffer->destroyed && !op->dst->destroyed); // nothing used after it went
        size_t row_bytes = (size_t)op->width * BPP;
        assert(op->offset + row_bytes * op->height <= op->buffer->size);
        for (uint32_t y = 0; y < op->height; ++y) {
            memcpy(op->dst->memory->data + ((size_t)(op->y + (int32_t)y) * op->dst->width + (size_t)op->x) * BPP,
                op->buffer->memory->data + op->offset + y * row_bytes, row_bytes);
        }
        break;
    }
    case OP_COPY_IMAGE:
        assert(!op->src->destroyed && !op->dst->destroyed);
        assert(op->src->width == op->dst->width && op->src->height == op->dst->height);
        memcpy(op->dst->memory->data, op->src->memory->data, (size_t)op->src->width * op->src->height * BPP);
        break;
    case OP_DRAW:
        assert(!op->view->destroyed && !op->view->image->destroyed);
        if (check_drawn) check_drawn(op->view->image);
        break;
    case OP_READ_IMAGE: {
        assert(!op->src->destroyed && !op->buffer->destroyed);
        size_t row_bytes = (size_t)op->width * BPP;
        assert(op->offset + row_bytes * op->height <= op->buffer->size);
        for (uint32_t y = 0; y < op->height; ++y) {
            memcpy(op->buffer->memory->data + op->offset + y * row_bytes,
                op->src->memory->data + ((size_t)(op->y + (int32_t)y) * op->src->width + (size_t)op->x) * BPP,
                row_bytes);
        }
        break;
    }
    }
}

// The GPU reaches `point`: what was submitted up to it runs, in order.
static void complete_gpu(uint64_t point)
{
    int kept = 0;
    for (int i = 0; i < queue_count; ++i) {
        struct submission *s = &queue[i];
        if (s->point <= point) {
            for (int j = 0; j < s->count; ++j) run(&s->ops[j]);
            free(s->ops);
        } else {
            queue[kept++] = *s;
        }
    }
    queue_count = kept;
    if (point > completed_point) completed_point = point;
    signal_pending_fences(completed_point);
    signal_pending_fds(completed_point);
}

static void record_op(VkCommandBuffer cmd, struct op op)
{
    struct fake_cmd *fake = (struct fake_cmd *)cmd;
    if (fake->count == fake->capacity) {
        fake->capacity = fake->capacity ? fake->capacity * 2 : 16;
        fake->ops = realloc(fake->ops, (size_t)fake->capacity * sizeof(*fake->ops));
        assert(fake->ops);
    }
    fake->ops[fake->count++] = op;
}

// Render targets and imported textures: images of their own, never checked.
bool vela_vulkan_import_dmabuf(struct vela_vulkan *vk, const struct wlr_dmabuf_attributes *dmabuf,
    VkFormat format, VkImageUsageFlags usage, VkImage *image, VkDeviceMemory *memory)
{
    ++imports;
    struct fake_image *fake = make(sizeof(*fake));
    fake->width = (uint32_t)dmabuf->width;
    fake->height = (uint32_t)dmabuf->height;
    fake->target = true;
    fake->memory = make(sizeof(*fake->memory));
    *image = (VkImage)fake;
    *memory = (VkDeviceMemory)fake->memory;
    live_images += 1;
    live_memory += 1;
    return true;
}

VkShaderModule vela_vulkan_shader(struct vela_vulkan *vk, const uint32_t *code, size_t bytes)
{
    return (VkShaderModule)make(1);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkImage *image)
{
    ++images_created;
    struct fake_image *fake = make(sizeof(*fake));
    fake->width = info->extent.width;
    fake->height = info->extent.height;
    *image = (VkImage)fake;
    ++live_images;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *allocator)
{
    if (!image) return;
    struct fake_image *fake = (struct fake_image *)image;
    assert(!fake->destroyed);
    fake->destroyed = true;
    --live_images;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkImageView *view)
{
    if (fail_view) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    struct fake_view *fake = make(sizeof(*fake));
    fake->image = (struct fake_image *)info->image;
    *view = (VkImageView)fake;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice device, VkImageView view,
    const VkAllocationCallbacks *allocator)
{
    if (view) ((struct fake_view *)view)->destroyed = true;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
    const VkAllocationCallbacks *allocator, VkDeviceMemory *memory)
{
    struct fake_memory *fake = make(sizeof(*fake));
    fake->size = info->allocationSize;
    fake->data = calloc(1, fake->size);
    assert(fake->data);
    *memory = (VkDeviceMemory)fake;
    ++live_memory;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
    if (!memory) return;
    struct fake_memory *fake = (struct fake_memory *)memory;
    free(fake->data);
    fake->data = NULL;
    --live_memory;
}
VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice device, VkImage image,
    VkMemoryRequirements *requirements)
{
    const struct fake_image *fake = (const struct fake_image *)image;
    *requirements = (VkMemoryRequirements) {
        .size = (VkDeviceSize)fake->width * fake->height * BPP, .alignment = 16, .memoryTypeBits = 1 };
}
VKAPI_ATTR void VKAPI_CALL vkGetImageSubresourceLayout(
    VkDevice device, VkImage image, const VkImageSubresource *subresource, VkSubresourceLayout *layout)
{
    const struct fake_image *fake = (const struct fake_image *)image;
    *layout = (VkSubresourceLayout) { .rowPitch = (VkDeviceSize)fake->width * BPP,
        .size = (VkDeviceSize)fake->width * fake->height * BPP };
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory,
    VkDeviceSize offset)
{
    ((struct fake_image *)image)->memory = (struct fake_memory *)memory;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkBuffer *buffer)
{
    if (fail_readback_buffer && (info->usage & VK_BUFFER_USAGE_TRANSFER_DST_BIT)) return VK_ERROR_OUT_OF_HOST_MEMORY;
    struct fake_buffer *fake = make(sizeof(*fake));
    fake->size = info->size;
    *buffer = (VkBuffer)fake;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator)
{
    if (!buffer) return;
    struct fake_buffer *fake = (struct fake_buffer *)buffer;
    assert(!fake->destroyed);
    fake->destroyed = true;
    if (fake->memory && !fake->readback) staging_bytes -= fake->size;
}
VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer,
    VkMemoryRequirements *requirements)
{
    *requirements = (VkMemoryRequirements) {
        .size = ((struct fake_buffer *)buffer)->size, .alignment = 16, .memoryTypeBits = 1 };
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory,
    VkDeviceSize offset)
{
    struct fake_buffer *fake = (struct fake_buffer *)buffer;
    fake->memory = (struct fake_memory *)memory;
    // Readbacks stage whole chunks; uploads, pieces within their budget.
    fake->readback = fake->size == STAGING_CHUNK_SIZE;
    if (fake->readback) return VK_SUCCESS;
    staging_bytes += fake->size;
    if (staging_bytes > staging_peak) staging_peak = staging_bytes;
    if (!upload_chunk_size) upload_chunk_size = fake->size;
    assert(fake->size == upload_chunk_size); // every upload chunk is one piece
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
    VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
    *data = ((struct fake_memory *)memory)->data;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *allocator, VkPipeline *pipelines)
{
    for (uint32_t i = 0; i < count; ++i) pipelines[i] = (VkPipeline)make(1);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
    VkCommandBuffer *commands)
{
    struct fake_cmd *cmd = make(sizeof(struct fake_cmd));
    assert(cmd_count < 64);
    cmds[cmd_count++] = cmd;
    *commands = (VkCommandBuffer)cmd;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer cmd, VkCommandBufferResetFlags flags)
{
    ((struct fake_cmd *)cmd)->count = 0;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info)
{
    ((struct fake_cmd *)cmd)->count = 0;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue q, uint32_t count, const VkSubmitInfo2 *submissions,
    VkFence fence)
{
    if (next_submit_result != VK_SUCCESS) {
        VkResult err = next_submit_result;
        next_submit_result = VK_SUCCESS;
        return err;
    }
    uint64_t batch_end = 0;
    for (uint32_t i = 0; i < count; ++i) {
        ++queue_submissions;
        uint64_t point = 0;
        for (uint32_t j = 0; j < submissions[i].signalSemaphoreInfoCount; ++j) {
            if (submissions[i].pSignalSemaphoreInfos[j].value > point) point = submissions[i].pSignalSemaphoreInfos[j].value;
        }
        // A batch that signals no timeline point (it only waits for one) ends
        // when the GPU reaches what it waits for.
        uint64_t end = point;
        for (uint32_t j = 0; j < submissions[i].waitSemaphoreInfoCount; ++j) {
            if (submissions[i].pWaitSemaphoreInfos[j].value > end) end = submissions[i].pWaitSemaphoreInfos[j].value;
        }
        if (end > batch_end) batch_end = end;
        if (end > queued_end) queued_end = end;
        for (uint32_t j = 0; j < submissions[i].signalSemaphoreInfoCount; ++j) {
            if (submissions[i].pSignalSemaphoreInfos[j].value == 0) {
                assert(signaled_count < (int)(sizeof(signaled) / sizeof(signaled[0])));
                signaled[signaled_count++] =
                    (struct signaled) { submissions[i].pSignalSemaphoreInfos[j].semaphore, end };
            }
        }
        if (!point) continue;
        // The command buffers in their order, copied: they may be reset
        // and recorded again before the GPU runs them only if the renderer
        // is wrong, which the copies then don't hide.
        struct submission s = { .point = point };
        for (uint32_t j = 0; j < submissions[i].commandBufferInfoCount; ++j) {
            const struct fake_cmd *cmd = (const struct fake_cmd *)submissions[i].pCommandBufferInfos[j].commandBuffer;
            if (!cmd->count) continue; // an empty buffer may have no ops array to copy from
            s.ops = realloc(s.ops, (size_t)(s.count + cmd->count + 1) * sizeof(*s.ops));
            assert(s.ops);
            memcpy(s.ops + s.count, cmd->ops, (size_t)cmd->count * sizeof(*s.ops));
            s.count += cmd->count;
        }
        if (queue_count == queue_capacity) {
            queue_capacity = queue_capacity ? queue_capacity * 2 : 16;
            struct submission *grown = realloc(queue, (size_t)queue_capacity * sizeof(*queue));
            assert(grown);
            queue = grown;
        }
        queue[queue_count++] = s;
        if (!gpu_lag) complete_gpu(point);
    }
    // A fence submitted with no batches signals once everything queued
    // before it has completed.
    if (!count) batch_end = queued_end;
    if (fence) {
        struct fake_fence *ff = (struct fake_fence *)fence;
        ff->point = batch_end;
        if (!fence_lag && batch_end <= completed_point) {
            ff->signaled = true;
        } else {
            assert(pending_fence_count < (int)(sizeof(pending_fences) / sizeof(pending_fences[0])));
            pending_fences[pending_fence_count++] = ff;
        }
    }
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
    *value = completed_point;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *info, uint64_t timeout)
{
    complete_gpu(info->pValues[0]);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device)
{
    if (next_wait_idle_result != VK_SUCCESS) {
        VkResult err = next_wait_idle_result;
        next_wait_idle_result = VK_SUCCESS;
        return err;
    }
    complete_gpu(UINT64_MAX - 1);
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkCmdPipelineBarrier2(VkCommandBuffer cmd, const VkDependencyInfo *dependency)
{
    for (uint32_t i = 0; i < dependency->imageMemoryBarrierCount; ++i) {
        const VkImageMemoryBarrier2 *b = &dependency->pImageMemoryBarriers[i];
        if (b->oldLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL
            || b->newLayout != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL)
            continue;
        assert(b->srcStageMask & b->dstStageMask & VK_PIPELINE_STAGE_2_COPY_BIT);
        assert(b->srcAccessMask & b->dstAccessMask & VK_ACCESS_2_TRANSFER_WRITE_BIT);
        ((struct fake_image *)b->image)->clone_pending = false;
    }
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer cmd, VkBuffer buffer, VkImage image,
    VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions)
{
    assert(!((struct fake_image *)image)->clone_pending);
    for (uint32_t i = 0; i < count; ++i) {
        const VkBufferImageCopy *r = &regions[i];
        assert(r->bufferRowLength == 0 && r->bufferImageHeight == 0); // tightly packed rows
        size_t bytes = (size_t)r->imageExtent.width * r->imageExtent.height * BPP;
        assert(bytes <= VELA_UPLOAD_PIECE_BYTES); // no piece larger than one
        assert(r->bufferOffset % 16 == 0);
        if (bytes > largest_piece) largest_piece = bytes;
        ++piece_copies;
        record_op(cmd, (struct op) { OP_COPY_BUFFER, (struct fake_buffer *)buffer, r->bufferOffset, NULL,
            (struct fake_image *)image, r->imageOffset.x, r->imageOffset.y, r->imageExtent.width,
            r->imageExtent.height, NULL });
    }
}
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst,
    VkImageLayout dst_layout, uint32_t count, const VkImageCopy *regions)
{
    assert(count == 1);
    ((struct fake_image *)dst)->clone_pending = true;
    record_op(cmd, (struct op) { OP_COPY_IMAGE, NULL, 0, (struct fake_image *)src, (struct fake_image *)dst, 0, 0,
        regions[0].extent.width, regions[0].extent.height, NULL });
}
VKAPI_ATTR void VKAPI_CALL vkCmdPushDescriptorSet(VkCommandBuffer cmd, VkPipelineBindPoint point,
    VkPipelineLayout layout, uint32_t set, uint32_t count, const VkWriteDescriptorSet *writes)
{
    for (uint32_t i = 0; i < count; ++i) {
        record_op(cmd, (struct op) { .kind = OP_DRAW, .view = (struct fake_view *)writes[i].pImageInfo->imageView });
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkSemaphore *semaphore)
{
    *semaphore = (VkSemaphore)make(1);
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(
    VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *allocator)
{
    if (!semaphore) return;
    for (int i = 0; i < destroyed_semaphore_count; ++i) assert(destroyed_semaphores[i] != semaphore);
    if (destroyed_semaphore_count < (int)(sizeof(destroyed_semaphores) / sizeof(destroyed_semaphores[0]))) {
        destroyed_semaphores[destroyed_semaphore_count++] = semaphore;
    }
}
static bool semaphore_destroyed(VkSemaphore semaphore)
{
    for (int i = 0; i < destroyed_semaphore_count; ++i) {
        if (destroyed_semaphores[i] == semaphore) return true;
    }
    return false;
}

static struct wl_event_source *add_watch(
    struct wl_event_loop *loop, int fd, uint32_t mask, wl_event_loop_fd_func_t func, void *data)
{
    return fail_watch ? NULL : wl_event_loop_add_fd(loop, fd, mask, func, data);
}

static int update_timer(struct wl_event_source *timer, int ms)
{
    return fail_update ? -1 : wl_event_source_timer_update(timer, ms);
}

static struct wl_event_source *add_timer(struct wl_event_loop *loop, wl_event_loop_timer_func_t func, void *data)
{
    return fail_timers ? NULL : wl_event_loop_add_timer(loop, func, data);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(
    VkDevice device, const VkFenceCreateInfo *info, const VkAllocationCallbacks *allocator, VkFence *fence)
{
    struct fake_fence *ff = make(sizeof(*ff));
    ++live_fences;
    *fence = (VkFence)ff;
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice device, VkFence fence)
{
    struct fake_fence *ff = (struct fake_fence *)fence;
    assert(!ff->destroyed);
    return ff->signaled ? VK_SUCCESS : VK_NOT_READY;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *allocator)
{
    if (!fence) return;
    struct fake_fence *ff = (struct fake_fence *)fence;
    assert(!ff->destroyed);
    ff->destroyed = true;
    --live_fences;
}
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device,
    VkPhysicalDeviceMemoryProperties *properties)
{
    *properties = (VkPhysicalDeviceMemoryProperties) { .memoryTypeCount = 1 };
}

VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer cmd, VkImage image, VkImageLayout layout,
    VkBuffer buffer, uint32_t count, const VkBufferImageCopy *regions)
{
    assert(count == 1 && regions[0].bufferRowLength == 0 && regions[0].bufferImageHeight == 0);
    record_op(cmd,
        (struct op) {
            .kind = OP_READ_IMAGE,
            .buffer = (struct fake_buffer *)buffer,
            .offset = regions[0].bufferOffset,
            .src = (struct fake_image *)image,
            .x = regions[0].imageOffset.x,
            .y = regions[0].imageOffset.y,
            .width = regions[0].imageExtent.width,
            .height = regions[0].imageExtent.height,
        });
}

struct wlr_drm_syncobj_timeline *wlr_drm_syncobj_timeline_ref(struct wlr_drm_syncobj_timeline *timeline)
{
    return timeline;
}
void wlr_drm_syncobj_timeline_unref(struct wlr_drm_syncobj_timeline *timeline) {}
int wlr_drm_syncobj_timeline_export_sync_file(struct wlr_drm_syncobj_timeline *timeline, uint64_t src_point)
{
    abort();
}
bool wlr_drm_syncobj_timeline_signal(struct wlr_drm_syncobj_timeline *timeline, uint64_t point)
{
    return true;
}
bool wlr_drm_syncobj_timeline_import_sync_file(struct wlr_drm_syncobj_timeline *timeline, uint64_t dst_point,
    int sync_file_fd)
{
    return true;
}

// Each exported sync_file signals when the GPU reaches its batch.
static VkResult export_completion(uint64_t point, int *fd)
{
    *fd = eventfd(point <= completed_point, EFD_CLOEXEC | EFD_NONBLOCK);
    if (*fd < 0) return VK_ERROR_OUT_OF_HOST_MEMORY;
    if (point > completed_point) {
        assert(pending_fd_count < (int)(sizeof(pending_fds) / sizeof(pending_fds[0])));
        pending_fds[pending_fd_count++] = (struct pending_fd) { fcntl(*fd, F_DUPFD_CLOEXEC, 0), point };
        assert(pending_fds[pending_fd_count - 1].fd >= 0);
    }
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR export_fence_fd(VkDevice device, const VkFenceGetFdInfoKHR *info, int *fd)
{
    const struct fake_fence *fence = (const struct fake_fence *)info->fence;
    assert(!fence->destroyed && info->handleType == VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT);
    return export_completion(fence->point, fd);
}

static VkResult VKAPI_PTR export_fd(VkDevice device, const VkSemaphoreGetFdInfoKHR *info, int *fd)
{
    if (next_export_result != VK_SUCCESS) {
        VkResult err = next_export_result;
        next_export_result = VK_SUCCESS;
        return err;
    }
    uint64_t point = 0;
    for (int i = signaled_count - 1; i >= 0; --i) {
        if (signaled[i].semaphore == info->semaphore) {
            point = signaled[i].point;
            signaled[i] = signaled[--signaled_count]; // exporting takes the payload
            break;
        }
    }
    assert(point);
    return export_completion(point, fd);
}

// ---------------------------------------------------- client buffers --

// A wl_shm buffer as wlroots shows it: pixels the renderer reads through
// data-pointer access.
struct shm_buffer {
    struct wlr_buffer base;
    uint32_t *pixels;
    bool xrgb;
    int accessing;
};

static void shm_destroy(struct wlr_buffer *buffer)
{
    struct shm_buffer *shm = wl_container_of(buffer, shm, base);
    assert(shm->accessing == 0);
    free(shm->pixels);
    free(shm);
}

static bool shm_begin(struct wlr_buffer *buffer, uint32_t flags, void **data, uint32_t *format, size_t *stride)
{
    struct shm_buffer *shm = wl_container_of(buffer, shm, base);
    ++shm->accessing;
    *data = shm->pixels;
    *format = shm->xrgb ? DRM_FORMAT_XRGB8888 : DRM_FORMAT_ARGB8888;
    *stride = (size_t)buffer->width * BPP;
    return true;
}

static void shm_end(struct wlr_buffer *buffer)
{
    struct shm_buffer *shm = wl_container_of(buffer, shm, base);
    assert(shm->accessing > 0);
    --shm->accessing;
}

static const struct wlr_buffer_impl shm_impl = {
    .destroy = shm_destroy,
    .begin_data_ptr_access = shm_begin,
    .end_data_ptr_access = shm_end,
};

// The test's own lock is the only one left: the renderer released it.
static bool released(const struct shm_buffer *shm)
{
    return shm->base.n_locks == 1;
}

// Pixel (x, y) of version `version`: every version differs in every pixel,
// so a mix of two is always seen.
static uint32_t pixel(uint32_t version, int x, int y)
{
    return (version << 24) ^ ((uint32_t)y << 12) ^ (uint32_t)x ^ 0x00a5a5a5u;
}

static struct shm_buffer *new_shm(int width, int height, uint32_t version)
{
    struct shm_buffer *shm = calloc(1, sizeof(*shm));
    assert(shm);
    shm->pixels = malloc((size_t)width * height * BPP);
    assert(shm->pixels);
    wlr_buffer_init(&shm->base, &shm_impl, width, height);
    for (int y = 0; y < height; ++y) {
        for (int x = 0; x < width; ++x) shm->pixels[(size_t)y * width + x] = pixel(version, x, y);
    }
    wlr_buffer_lock(&shm->base);
    return shm;
}

static void drop_shm(struct shm_buffer *shm)
{
    wlr_buffer_unlock(&shm->base);
    wlr_buffer_drop(&shm->base);
}

// A render target: a "dmabuf" whose descriptor is a memfd.
struct target_buffer {
    struct wlr_buffer base;
    int fd;
};

static void target_destroy(struct wlr_buffer *buffer)
{
    struct target_buffer *target = wl_container_of(buffer, target, base);
    close(target->fd);
    free(target);
}

static bool target_dmabuf(struct wlr_buffer *buffer, struct wlr_dmabuf_attributes *attributes)
{
    struct target_buffer *target = wl_container_of(buffer, target, base);
    *attributes = (struct wlr_dmabuf_attributes) {
        .width = buffer->width,
        .height = buffer->height,
        .format = DRM_FORMAT_ARGB8888,
        .modifier = DRM_FORMAT_MOD_LINEAR,
        .n_planes = 1,
        .fd = { target->fd },
        .stride = { (uint32_t)buffer->width * BPP },
    };
    return true;
}

static const struct wlr_buffer_impl target_impl = {
    .destroy = target_destroy,
    .get_dmabuf = target_dmabuf,
};

static struct wlr_buffer *new_target(int width, int height)
{
    struct target_buffer *target = calloc(1, sizeof(*target));
    assert(target);
    wlr_buffer_init(&target->base, &target_impl, width, height);
    target->fd = memfd_create("vela-upload-test", MFD_CLOEXEC);
    assert(target->fd >= 0);
    return wlr_buffer_lock(&target->base);
}

// ------------------------------------------------------------ fixture --

#define MAX_SURFACES 4
#define MAX_VERSIONS 8

// A surface of the test: its texture and what it may show, the image of each
// buffer committed, in order.
struct surface {
    struct wlr_texture *texture;
    int width, height;
    uint32_t *versions[MAX_VERSIONS];
    int version_count;
    int shown[MAX_VERSIONS]; // draws that read version i
};

struct fixture {
    struct vela_vulkan vk;
    struct vela_dmabuf_extent limit;
    struct vela_renderer *renderer;
    struct wlr_buffer *output;
    struct surface surfaces[MAX_SURFACES];
    int surface_count;
    int frames;
};

static struct fixture *current;

// Every draw of a surface reads one whole committed buffer.
static void check(const struct fake_image *image)
{
    if (image->target) return;
    size_t bytes = (size_t)image->width * image->height * BPP;
    for (int i = 0; i < current->surface_count; ++i) {
        struct surface *s = &current->surfaces[i];
        if ((uint32_t)s->width != image->width || (uint32_t)s->height != image->height) continue;
        for (int v = 0; v < s->version_count; ++v) {
            if (memcmp(image->memory->data, s->versions[v], bytes) == 0) {
                ++s->shown[v];
                return;
            }
        }
    }
    fprintf(stderr, "a draw read an image that is no committed buffer (half an upload?)\n");
    abort();
}

static void fixture_init(struct fixture *f)
{
    memset(f, 0, sizeof(*f));
    current = f;
    check_drawn = check;
    gpu_lag = false;
    fence_lag = false;
    next_submit_result = VK_SUCCESS;
    next_export_result = VK_SUCCESS;
    next_wait_idle_result = VK_SUCCESS;
    fail_timers = fail_watch = fail_update = false;
    queued_end = 0;
    destroyed_semaphore_count = 0;
    pending_fence_count = 0;
    live_fences = 0;
    f->vk.device = (VkDevice)make(1);
    f->vk.queue = (VkQueue)make(1);
    f->vk.sync_file = true;
    f->vk.get_semaphore_fd = export_fd;
    wlr_drm_format_set_add(&f->vk.render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    f->vk.shm_formats[0] = DRM_FORMAT_ARGB8888;
    f->vk.shm_max_extent[0] = (struct vela_extent) { 4096, 4096 };
    f->vk.shm_format_count = 1;
    // Like vela_renderer_create, without init(): no shaders or layouts.
    struct vela_renderer *r = calloc(1, sizeof(*r));
    assert(r);
    wlr_renderer_init(&r->base, &renderer_impl, WLR_BUFFER_CAP_DMABUF);
    r->vk = &f->vk;
    r->timeline = (VkSemaphore)make(1);
    wl_list_init(&r->passes_open);
    wl_list_init(&r->passes_free);
    wl_list_init(&r->targets);
    wl_list_init(&r->textures);
    wl_list_init(&r->uploads);
    f->renderer = r;
    f->output = new_target(1920, 1080);
    staging_bytes = staging_peak = largest_piece = upload_chunk_size = 0;
    images_created = imports = piece_copies = 0;
}

static void fixture_finish(struct fixture *f)
{
    for (int i = 0; i < f->surface_count; ++i) {
        if (f->surfaces[i].texture) wlr_texture_destroy(f->surfaces[i].texture);
        for (int v = 0; v < f->surfaces[i].version_count; ++v) free(f->surfaces[i].versions[v]);
    }
    // The real teardown, as wlroots would (unless the test did it already).
    if (f->renderer) destroy(f->renderer);
    wlr_buffer_unlock(f->output);
    wlr_buffer_drop(f->output);
    wlr_drm_format_set_finish(&f->vk.render_formats);
    fence_lag = false;
    complete_gpu(UINT64_MAX - 1);
    assert(queue_count == 0);
    assert(live_images == 0 && live_memory == 0 && live_fences == 0); // every image, allocation and fence freed
    assert(staging_bytes == 0);
    for (int i = 0; i < cmd_count; ++i) free(cmds[i]->ops);
    cmd_count = 0;
    for (int i = 0; i < made_count; ++i) free(made[i]);
    free(made);
    made = NULL;
    made_count = made_capacity = 0;
    free(queue);
    queue = NULL;
    queue_count = queue_capacity = 0;
    completed_point = 0;
    signal_pending_fds(UINT64_MAX);
    signaled_count = 0;
    queue_submissions = 0;
    current = NULL;
}

// The image buffer `shm` holds, as the surface's next acceptable content.
static void remember(struct surface *s, const struct shm_buffer *shm)
{
    assert(s->version_count < MAX_VERSIONS);
    size_t bytes = (size_t)s->width * s->height * BPP;
    s->versions[s->version_count] = malloc(bytes);
    assert(s->versions[s->version_count]);
    memcpy(s->versions[s->version_count], shm->pixels, bytes);
    ++s->version_count;
}

// A client's first buffer on a new surface.
static struct surface *attach(struct fixture *f, struct shm_buffer *shm)
{
    struct surface *s = &f->surfaces[f->surface_count++];
    s->width = shm->base.width;
    s->height = shm->base.height;
    remember(s, shm);
    s->texture = texture_from_buffer(&f->renderer->base, &shm->base);
    assert(s->texture);
    return s;
}

static bool update_texture(struct wlr_texture *texture, struct wlr_buffer *buffer, const struct vela_region *damage)
{
    struct vela_wlr_damage tmp;
    assert(vela_wlr_damage_init(&tmp, damage, buffer->width, buffer->height));
    bool ok = wlr_texture_update_from_buffer(texture, buffer, &tmp.region);
    vela_wlr_damage_finish(&tmp);
    return ok;
}

// The same surface commits another buffer, with this damage (NULL: whole).
static void commit(struct surface *s, struct shm_buffer *shm, const struct vela_rect *damage)
{
    remember(s, shm);
    struct vela_region region;
    if (damage) {
        vela_region_init_rect(
            &region, damage->x1, damage->y1, (unsigned)(damage->x2 - damage->x1), (unsigned)(damage->y2 - damage->y1));
    } else {
        vela_region_init_rect(&region, 0, 0, (unsigned)s->width, (unsigned)s->height);
    }
    assert(update_texture(s->texture, &shm->base, &region));
    vela_region_fini(&region);
}

// One output frame: the uploads continue, then every surface is drawn.
static struct vela_upload_progress frame(struct fixture *f)
{
    struct vela_upload_progress progress = vela_renderer_continue_uploads(f->renderer);
    // Never more upload staging than the budget, in flight included.
    assert(upload_chunk_count(f->renderer) <= VELA_UPLOAD_MAX_CHUNKS);
    assert(staging_bytes <= BUDGET);
    struct vela_pass *pass = vela_renderer_begin_pass(f->renderer, f->output);
    assert(pass);
    for (int i = 0; i < f->surface_count; ++i) {
        struct surface *s = &f->surfaces[i];
        if (!s->texture) continue;
        struct vela_texture_draw draw = {
            .texture = s->texture,
            .dst = { 10 * i, 10 * i, 300, 200 },
            .alpha = 1.0f,
            .linear = true,
        };
        vela_pass_add_texture(pass, &draw);
    }
    assert(vela_pass_submit(pass, NULL));
    ++f->frames;
    return progress;
}

static struct vela_texture *own(struct surface *s)
{
    return vela_texture_from_wlr_texture(s->texture);
}

// ------------------------------------------------------------ tests --

// A buffer at the device's limit is uploaded; one pixel more, in either
// direction, is refused before vkCreateImage, and the refusal is reported
// once for the commit that brought it.
static void extent_cap_shm(void)
{
    struct fixture f;
    fixture_init(&f);
    f.vk.shm_max_extent[0] = (struct vela_extent) { 300, 200 };
    struct shm_buffer *wide = new_shm(301, 10, 1);
    struct shm_buffer *tall = new_shm(10, 201, 1);
    struct shm_buffer *fits = new_shm(300, 200, 1);
    struct wlr_renderer *wlr = &f.renderer->base;
    assert(!texture_from_buffer(wlr, &wide->base));
    assert(images_created == 0);
    struct vela_extent_rejection rejection;
    assert(vela_renderer_take_extent_rejection(wlr, &wide->base, &rejection));
    assert(rejection.width == 301 && rejection.height == 10 && rejection.max_width == 300
        && rejection.max_height == 200 && !rejection.dmabuf);
    assert(!vela_renderer_take_extent_rejection(wlr, &wide->base, &rejection)); // once
    assert(!texture_from_buffer(wlr, &tall->base));
    assert(images_created == 0);
    assert(!vela_renderer_take_extent_rejection(wlr, &wide->base, &rejection)); // another buffer's
    assert(vela_renderer_take_extent_rejection(wlr, &tall->base, &rejection));
    struct wlr_texture *texture = texture_from_buffer(wlr, &fits->base);
    assert(texture && images_created == 1);
    assert(!vela_renderer_take_extent_rejection(wlr, &fits->base, &rejection));
    assert(f.renderer->upload_stats.rejected == 2);
    assert(released(wide) && released(tall));
    wlr_texture_destroy(texture);
    drop_shm(wide);
    drop_shm(tall);
    drop_shm(fits);
    fixture_finish(&f);
}

// A dmabuf above its format and modifier's maxExtent is refused before the
// import (where vkCreateImage is); one at the limit is imported. A modifier
// the probe never saw has no limit to pass.
static void extent_cap_dmabuf(void)
{
    struct fixture f;
    fixture_init(&f);
    wlr_drm_format_set_add(&f.vk.texture_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    struct vela_dmabuf_extent limit = { DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR, { 640, 480 } };
    f.vk.texture_extents = &limit;
    f.vk.texture_extent_count = 1;
    struct wlr_renderer *wlr = &f.renderer->base;
    struct wlr_buffer *above = new_target(641, 480);
    struct wlr_buffer *taller = new_target(640, 481);
    struct wlr_buffer *at = new_target(640, 480);
    assert(!texture_from_buffer(wlr, above) && imports == 0);
    struct vela_extent_rejection rejection;
    assert(vela_renderer_take_extent_rejection(wlr, above, &rejection) && rejection.dmabuf
        && rejection.max_width == 640);
    assert(!texture_from_buffer(wlr, taller) && imports == 0);
    struct wlr_texture *texture = texture_from_buffer(wlr, at);
    assert(texture && imports == 1);
    limit.modifier = 1234; // texture_formats still lists linear, the probe didn't
    assert(!texture_from_buffer(wlr, above) && imports == 1);
    wlr_texture_destroy(texture);
    f.vk.texture_extents = NULL;
    f.vk.texture_extent_count = 0;
    wlr_drm_format_set_finish(&f.vk.texture_formats);
    struct wlr_buffer *targets[] = { above, taller, at };
    for (int i = 0; i < 3; ++i) {
        wlr_buffer_unlock(targets[i]);
        wlr_buffer_drop(targets[i]);
    }
    fixture_finish(&f);
}

static void fixture_init_dmabuf(struct fixture *f)
{
    fixture_init(f);
    f->vk.loss_display = wl_display_create();
    assert(f->vk.loss_display);
    wlr_drm_format_set_add(&f->vk.texture_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    f->limit = (struct vela_dmabuf_extent) { DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR, { 640, 480 } };
    f->vk.texture_extents = &f->limit;
    f->vk.texture_extent_count = 1;
}

static void fixture_finish_dmabuf(struct fixture *f)
{
    wlr_drm_format_set_finish(&f->vk.texture_formats);
    struct wl_display *display = f->vk.loss_display;
    fixture_finish(f);
    wl_display_destroy(display);
}

static struct fake_image *imported_image(struct wlr_texture *texture)
{
    return (struct fake_image *)vela_texture_from_wlr_texture(texture)->image;
}

// Open descriptors of this process: retirement must not leak sync_files.
static int open_fds(void)
{
    int count = 0;
    DIR *dir = opendir("/proc/self/fd");
    assert(dir);
    while (readdir(dir)) ++count;
    closedir(dir);
    return count;
}

enum release_wait {
    WAIT_EMPTY_BATCH, // no submission exported its end: one batch waits for the timeline
    WAIT_SUBMISSION_END, // the last submission exported its end
    WAIT_VENUS_FENCE, // a covering Venus fence is already available
    WAIT_VENUS_STALE, // a later readback is not covered by that fence
    WAIT_VENUS_NO_FENCE, // no external fence support
    WAIT_NO_SYNC_FILE, // a device without sync_files: a timer looks again
};

// What the client sees when its buffer is released: whether the import was
// already gone.
struct release_check {
    struct wl_listener release;
    const struct fake_image *image;
    bool fired, image_gone;
};

static void check_import_gone_on_release(struct wl_listener *listener, void *data)
{
    (void)data;
    struct release_check *check = wl_container_of(listener, check, release);
    wl_list_remove(&check->release.link);
    check->fired = true;
    check->image_gone = check->image->destroyed;
}

// A released dmabuf can immediately receive another implicit write fence.
// Its import must already be gone when the client gets that permission,
// including when no subsequent output frame is scheduled.
static void dmabuf_release_follows_import_retirement(enum release_wait how, bool shutdown, bool lost)
{
    const int fds = open_fds();
    struct fixture f;
    fixture_init_dmabuf(&f);
    f.vk.sync_file = how != WAIT_NO_SYNC_FILE;
    f.vk.venus = how == WAIT_VENUS_FENCE || how == WAIT_VENUS_STALE || how == WAIT_VENUS_NO_FENCE;
    if (f.vk.venus && how != WAIT_VENUS_NO_FENCE) f.vk.get_fence_fd = export_fence_fd;
    struct wl_event_loop *loop = wl_display_get_event_loop(f.vk.loss_display);
    struct wlr_buffer *buffer = new_target(64, 64);
    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    assert(texture && buffer->n_locks == 2);
    struct fake_image *image = imported_image(texture);
    if (how == WAIT_SUBMISSION_END || f.vk.get_fence_fd) {
        // A drawing still running, which exported its end.
        gpu_lag = true;
        int release_fd = -1;
        VkCommandBuffer cmd = vela_renderer_begin_commands(f.renderer);
        assert(cmd);
        const uint64_t point = vela_renderer_submit(f.renderer, cmd, NULL, 0, &release_fd);
        assert(point && point == f.renderer->last_point);
        assert(release_fd >= 0);
        if (f.vk.venus)
            assert(f.renderer->release_fences[0].pending_fd && !f.renderer->completion_point);
        else
            assert(f.renderer->completion_point == point);
        close(release_fd);
        if (how == WAIT_VENUS_STALE) {
            cmd = vela_renderer_begin_commands(f.renderer);
            assert(cmd && vela_renderer_submit_readback(f.renderer, cmd) == point + 1);
        }
    } else {
        // Read by work still on the GPU that exported no end (an upload, a
        // readback; without sync_files drawings make the CPU wait instead).
        f.renderer->last_point = completed_point + 1;
    }
    const int batches = queue_submissions;
    wlr_texture_destroy(texture);
    assert(buffer->n_locks == 2 && !image->destroyed);
    switch (how) {
    case WAIT_EMPTY_BATCH: assert(f.renderer->retire_watch && queue_submissions == batches + 1); break;
    case WAIT_VENUS_FENCE:
    case WAIT_SUBMISSION_END: assert(f.renderer->retire_watch && queue_submissions == batches); break;
    case WAIT_VENUS_STALE:
    case WAIT_VENUS_NO_FENCE:
    case WAIT_NO_SYNC_FILE:
        assert(!f.renderer->retire_watch && f.renderer->retire_timer_armed && queue_submissions == batches);
        break;
    }
    // Completing a stale Venus fence cannot release the readback's buffer.
    if (how == WAIT_VENUS_STALE) complete_gpu(f.renderer->last_point - 1);
    assert(wl_event_loop_dispatch(loop, 5) == 0);
    assert(buffer->n_locks == 2 && !image->destroyed);
    if (how == WAIT_EMPTY_BATCH || how == WAIT_SUBMISSION_END || how == WAIT_VENUS_FENCE) {
        assert(f.renderer->retire_watch && !f.renderer->retire_timer_armed);
    }
    // From here the retirement holds the only lock: the release it sends must
    // find the import already freed. Released too early, it would not.
    struct release_check check = { .image = image };
    check.release.notify = check_import_gone_on_release;
    wl_signal_add(&buffer->events.release, &check.release);
    wlr_buffer_unlock(buffer);
    assert(!check.fired);
    if (shutdown) {
        f.vk.loss.lost = lost;
        destroy(f.renderer);
        f.renderer = NULL;
        wl_event_loop_dispatch(loop, 0); // the watch and the timer were removed
    } else {
        complete_gpu(f.renderer->last_point);
        wl_event_loop_dispatch(loop, 5);
        assert(f.renderer->retired_count == 0 && !f.renderer->retire_watch && !f.renderer->retire_timer_armed);
    }
    assert(image->destroyed && buffer->n_locks == 0 && check.fired && check.image_gone);
    gpu_lag = false;
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
    assert(open_fds() == fds);
}

// The sync_file can signal before the timeline's counter reads its point:
// the renderer then looks again on a timer instead of spinning on the fd.
static void dmabuf_release_survives_sync_file_ahead_of_counter(void)
{
    struct fixture f;
    fixture_init_dmabuf(&f);
    struct wl_event_loop *loop = wl_display_get_event_loop(f.vk.loss_display);
    struct wlr_buffer *buffer = new_target(64, 64);
    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    struct fake_image *image = imported_image(texture);
    f.renderer->last_point = completed_point + 1;
    wlr_texture_destroy(texture);
    assert(f.renderer->retire_watch && pending_fd_count == 1);
    const uint64_t one = 1;
    assert(write(pending_fds[0].fd, &one, sizeof(one)) == sizeof(one)); // the fence, not yet the counter
    wl_event_loop_dispatch(loop, 0);
    assert(!f.renderer->retire_watch && f.renderer->retire_timer_armed);
    assert(buffer->n_locks == 2 && !image->destroyed);
    complete_gpu(f.renderer->last_point);
    wl_event_loop_dispatch(loop, 5);
    assert(image->destroyed && buffer->n_locks == 1 && !f.renderer->retire_timer_armed);
    wlr_buffer_unlock(buffer);
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
}

// Optional retirement submit OOM falls back to the timer without aborting
// Vulkan, and stays in polling mode without resubmitting on later ticks;
// device loss stays terminal.
static void dmabuf_retirement_submit_oom_and_device_loss(void)
{
    for (int i = 0; i < 2; ++i) {
        struct fixture f;
        fixture_init_dmabuf(&f);
        struct wl_event_loop *loop = wl_display_get_event_loop(f.vk.loss_display);
        struct wlr_buffer *buffer = new_target(64, 64);
        struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
        struct fake_image *image = imported_image(texture);
        f.renderer->last_point = completed_point + 1;
        next_submit_result = i == 0 ? VK_ERROR_OUT_OF_HOST_MEMORY : VK_ERROR_OUT_OF_DEVICE_MEMORY;
        wlr_texture_destroy(texture);
        assert(!vela_vulkan_unusable(&f.vk));
        assert(!f.renderer->retire_watch && f.renderer->retire_timer_armed);
        assert(live_fences == 0);
        const int batches = queue_submissions;
        // Timer ticks before completion must poll without resubmitting batches.
        assert(wl_event_loop_dispatch(loop, 5) == 0);
        assert(wl_event_loop_dispatch(loop, 5) == 0);
        assert(queue_submissions == batches && f.renderer->retire_timer_armed);
        assert(buffer->n_locks == 2 && !image->destroyed);
        complete_gpu(f.renderer->last_point);
        assert(wl_event_loop_dispatch(loop, 5) == 0);
        assert(image->destroyed && buffer->n_locks == 1 && !f.renderer->retire_timer_armed);
        wlr_buffer_unlock(buffer);
        wlr_buffer_drop(buffer);
        fixture_finish_dmabuf(&f);
    }

    struct fixture f;
    fixture_init_dmabuf(&f);
    struct wlr_buffer *buffer = new_target(64, 64);
    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    f.renderer->last_point = completed_point + 1;
    next_submit_result = VK_ERROR_DEVICE_LOST;
    wlr_texture_destroy(texture);
    assert(vela_vulkan_unusable(&f.vk) && f.vk.loss.lost);
    assert(!f.renderer->retire_watch && !f.renderer->retire_timer_armed);
    wlr_buffer_unlock(buffer);
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
}

// When vkGetSemaphoreFdKHR fails after the empty retirement batch succeeds,
// the semaphore stays out of free_releases and is destroyed only after the
// empty batch's own fence signals (not merely when the waited point finishes).
static void dmabuf_retirement_failed_export_tracks_batch_fence(void)
{
    struct fixture f;
    fixture_init_dmabuf(&f);
    struct wl_event_loop *loop = wl_display_get_event_loop(f.vk.loss_display);
    struct wlr_buffer *buffer = new_target(64, 64);
    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    struct fake_image *image = imported_image(texture);
    f.renderer->last_point = completed_point + 1;
    fence_lag = true;
    next_export_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    wlr_texture_destroy(texture);
    assert(!vela_vulkan_unusable(&f.vk));
    assert(!f.renderer->retire_watch && f.renderer->retire_timer_armed);
    assert(f.renderer->used_semaphore_count == 1 && f.renderer->used_semaphores[0].action == DISCARD_RELEASE);
    assert(f.renderer->free_release_count == 0 && live_fences == 1);
    const VkSemaphore end = f.renderer->used_semaphores[0].semaphore;
    const int batches = queue_submissions;
    // Subsequent timer ticks before completion keep polling without resubmitting.
    assert(wl_event_loop_dispatch(loop, 5) == 0);
    assert(queue_submissions == batches);
    // Reaching the waited point releases the image, but the empty batch's
    // fence is still unsignaled: keep tracking the semaphore until it signals,
    // with a wakeup of its own (no further collection will come).
    complete_gpu(f.renderer->last_point);
    assert(wl_event_loop_dispatch(loop, 5) == 0);
    assert(image->destroyed && buffer->n_locks == 1);
    assert(f.renderer->used_semaphore_count == 1 && f.renderer->free_release_count == 0 && live_fences == 1);
    assert(!semaphore_destroyed(end) && f.renderer->retire_timer_armed);
    // Once the empty batch's fence finishes, the timer destroys both
    // semaphore and fence without returning the semaphore to the pool.
    fence_lag = false;
    signal_pending_fences(completed_point);
    assert(wl_event_loop_dispatch(loop, 5) == 0);
    assert(f.renderer->used_semaphore_count == 0 && f.renderer->free_release_count == 0 && live_fences == 0);
    assert(semaphore_destroyed(end) && destroyed_semaphore_count == 1 && !f.renderer->retire_timer_armed);
    wlr_buffer_unlock(buffer);
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
}

// A drawing whose release semaphore fails to export: the CPU waits for its
// timeline point, but the binary signal of the same batch is not ordered
// with it. The semaphore goes only after a fence queued behind the batch.
static void failed_draw_export_waits_for_the_whole_batch(void)
{
    struct fixture f;
    fixture_init_dmabuf(&f);
    fence_lag = true;
    next_export_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    int release_fd = -1;
    VkCommandBuffer cmd = vela_renderer_begin_commands(f.renderer);
    assert(cmd);
    const uint64_t point = vela_renderer_submit(f.renderer, cmd, NULL, 0, &release_fd);
    assert(point && release_fd < 0 && !vela_vulkan_unusable(&f.vk));
    assert(completed_point >= point); // the CPU waited for the point
    assert(f.renderer->used_semaphore_count == 1 && live_fences == 1);
    const struct used_semaphore used = f.renderer->used_semaphores[0];
    assert(used.action == DISCARD_RELEASE && used.fence && ((struct fake_fence *)used.fence)->point == point);
    assert(f.renderer->retire_timer_armed);
    assert(wl_event_loop_dispatch(wl_display_get_event_loop(f.vk.loss_display), 20) == 0);
    assert(f.renderer->used_semaphore_count == 1 && !semaphore_destroyed(used.semaphore));
    fence_lag = false;
    signal_pending_fences(completed_point);
    assert(f.renderer->retire_timer_armed);
    assert(wl_event_loop_dispatch(wl_display_get_event_loop(f.vk.loss_display), 20) == 0);
    assert(f.renderer->used_semaphore_count == 0 && live_fences == 0 && f.renderer->free_release_count == 0);
    assert(semaphore_destroyed(used.semaphore) && destroyed_semaphore_count == 1);
    fixture_finish_dmabuf(&f);
}

// Without a timer source, retirement still watches a sync_file; without
// sync_files either, it waits for the GPU at once. Neither ends the session.
static void retirement_survives_timer_failure(void)
{
    for (int sync_file = 1; sync_file >= 0; --sync_file) {
        struct fixture f;
        fixture_init_dmabuf(&f);
        f.vk.sync_file = sync_file;
        fail_timers = true;
        struct wl_event_loop *loop = wl_display_get_event_loop(f.vk.loss_display);
        struct wlr_buffer *buffer = new_target(64, 64);
        struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
        struct fake_image *image = imported_image(texture);
        f.renderer->last_point = completed_point + 1;
        wlr_texture_destroy(texture);
        assert(!vela_vulkan_unusable(&f.vk) && !f.renderer->retire_timer);
        if (sync_file) {
            assert(f.renderer->retire_watch && !image->destroyed);
            complete_gpu(f.renderer->last_point);
            assert(wl_event_loop_dispatch(loop, 5) == 0);
        }
        assert(image->destroyed && buffer->n_locks == 1 && !f.renderer->retire_watch);
        assert(!vela_vulkan_unusable(&f.vk));
        wlr_buffer_unlock(buffer);
        wlr_buffer_drop(buffer);
        fixture_finish_dmabuf(&f);
    }
}

// If epoll registration fails the exported fd is closed. Even if arming
// the fallback timer also fails, the idle client gets its buffer back.
static void retirement_survives_watch_failure(void)
{
    const int fds = open_fds();
    for (int update = 0; update <= 1; ++update) {
        struct fixture f;
        fixture_init_dmabuf(&f);
        fail_watch = true;
        fail_update = update;
        struct wlr_buffer *buffer = new_target(64, 64);
        struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
        struct fake_image *image = imported_image(texture);
        f.renderer->last_point = completed_point + 1;
        const int submissions = queue_submissions;
        wlr_texture_destroy(texture);
        assert(!f.renderer->retire_watch && f.renderer->retire_timer);
        assert(queue_submissions == submissions + 1);
        if (!fail_update) {
            assert(f.renderer->retire_timer_armed && !image->destroyed);
            complete_gpu(f.renderer->last_point);
            assert(wl_event_loop_dispatch(wl_display_get_event_loop(f.vk.loss_display), 20) == 0);
        }
        assert(!f.renderer->retire_timer_armed && image->destroyed && buffer->n_locks == 1);
        assert(!vela_vulkan_unusable(&f.vk));
        wlr_buffer_unlock(buffer);
        wlr_buffer_drop(buffer);
        fixture_finish_dmabuf(&f);
        assert(open_fds() == fds);
    }
}

// Shutdown whose idle wait fails without device loss: queued work may still
// use every object, so none is destroyed (process exit reclaims them), and
// the device is marked so the server does not destroy it either.
static void shutdown_without_idle_wait_destroys_nothing(void)
{
    struct fixture f;
    fixture_init_dmabuf(&f);
    struct wlr_buffer *buffer = new_target(64, 64);
    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    struct fake_image *image = imported_image(texture);
    f.renderer->last_point = completed_point + 1;
    fence_lag = true;
    next_export_result = VK_ERROR_OUT_OF_HOST_MEMORY; // an empty batch with a fence
    wlr_texture_destroy(texture);
    assert(f.renderer->used_semaphore_count == 1 && live_fences == 1);
    const int images = live_images, memory = live_memory;
    next_wait_idle_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    destroy(f.renderer);
    f.renderer = NULL;
    assert(f.vk.terminal_error && !f.vk.loss.lost);
    assert(live_fences == 1 && destroyed_semaphore_count == 0 && !image->destroyed);
    assert(live_images == images && live_memory == memory);
    assert(buffer->n_locks == 1); // the client still gets its buffer back
    // Process exit, for the fixture's bookkeeping.
    live_fences = live_images = live_memory = 0;
    pending_fence_count = 0;
    wlr_buffer_unlock(buffer);
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
}

// Two wlroots users can outlive the renderer. Each owns one lock even after
// the import has been detached, on both ordinary and failed teardown.
static void shutdown_with_live_venus_references(void)
{
    enum { IDLE, LOST, FAILED_WAIT, TERMINAL };
    for (int mode = IDLE; mode <= TERMINAL; ++mode) {
        const int fds = open_fds();
        struct fixture f;
        fixture_init_dmabuf(&f);
        f.vk.venus = true;
        f.vk.get_fence_fd = export_fence_fd;
        struct wlr_buffer *buffer = new_target(64, 64);
        struct wlr_texture *first = texture_from_buffer(&f.renderer->base, buffer);
        struct wlr_texture *second = texture_from_buffer(&f.renderer->base, buffer);
        assert(first && first == second && buffer->n_locks == 3);
        struct fake_image *image = imported_image(first);
        gpu_lag = true;
        VkCommandBuffer cmd = vela_renderer_begin_commands(f.renderer);
        int fd = -1;
        assert(cmd && vela_renderer_submit(f.renderer, cmd, NULL, 0, &fd));
        assert(fd >= 0 && live_fences == 1 && f.renderer->release_fences[0].pending_fd);
        close(fd);
        if (mode == FAILED_WAIT) next_wait_idle_result = VK_ERROR_OUT_OF_HOST_MEMORY;
        if (mode == LOST) next_wait_idle_result = VK_ERROR_DEVICE_LOST;
        if (mode == TERMINAL) f.vk.terminal_error = true;
        destroy(f.renderer);
        f.renderer = NULL;
        const bool uncertain = mode == FAILED_WAIT || mode == TERMINAL;
        assert(f.vk.terminal_error == uncertain && f.vk.loss.lost == (mode == LOST));
        assert(image->destroyed == !uncertain && live_fences == (int)uncertain);
        assert(buffer->n_locks == 3);
        wlr_texture_destroy(first);
        assert(buffer->n_locks == 2);
        wlr_texture_destroy(second);
        assert(buffer->n_locks == 1);
        wlr_buffer_unlock(buffer);
        wlr_buffer_drop(buffer);
        if (uncertain) {
            // These Vulkan resources are reclaimed by process exit.
            live_fences = live_images = live_memory = pending_fence_count = 0;
        }
        fixture_finish_dmabuf(&f);
        assert(open_fds() == fds);
    }
}

struct reentrant_retire_context {
    struct wl_listener release;
    struct vela_renderer *renderer;
    struct wlr_texture *nested_texture;
    bool fired;
};

static void reentrant_retire_on_release(struct wl_listener *listener, void *data)
{
    (void)data;
    struct reentrant_retire_context *ctx = wl_container_of(listener, ctx, release);
    wl_list_remove(&ctx->release.link);
    ctx->fired = true;
    // Advance last_point so the nested retirement stays queued in r->retired.
    ++ctx->renderer->last_point;
    wlr_texture_destroy(ctx->nested_texture);
    // And collect again from inside collect(): it must find a consistent
    // list, without the entries the outer call is already freeing.
    vela_renderer_collect(ctx->renderer);
}

static void dmabuf_retirement_handles_reentrant_collect(void)
{
    struct fixture f;
    fixture_init_dmabuf(&f);

    // Unlocking a buffer inside collect() can retire another texture and
    // collect again: the nested retirement stays queued, and nothing the
    // outer call frees is freed (or unlocked) twice.
    struct wlr_buffer *outer = new_target(64, 64);
    struct wlr_buffer *sibling = new_target(64, 64);
    struct wlr_buffer *inner = new_target(64, 64);
    struct wlr_texture *outer_tex = texture_from_buffer(&f.renderer->base, outer);
    struct wlr_texture *sibling_tex = texture_from_buffer(&f.renderer->base, sibling);
    struct wlr_texture *inner_tex = texture_from_buffer(&f.renderer->base, inner);
    assert(outer_tex && sibling_tex && inner_tex);
    struct fake_image *sibling_img = imported_image(sibling_tex);
    struct fake_image *inner_img = imported_image(inner_tex);
    struct reentrant_retire_context ctx = {
        .release = { .notify = reentrant_retire_on_release },
        .renderer = f.renderer,
        .nested_texture = inner_tex,
    };
    wl_signal_add(&outer->events.release, &ctx.release);
    // Drop our own lock so wlr_buffer_unlock() inside collect() emits release.
    wlr_buffer_unlock(outer);
    const uint64_t outer_point = completed_point + 1;
    f.renderer->last_point = outer_point;
    wlr_texture_destroy(outer_tex);
    wlr_texture_destroy(sibling_tex);
    assert(f.renderer->retired_count == 2 && !ctx.fired);
    complete_gpu(outer_point);
    vela_renderer_collect(f.renderer);
    assert(ctx.fired && f.renderer->retired_count == 1 && !inner_img->destroyed && inner->n_locks == 2);
    assert(sibling_img->destroyed && sibling->n_locks == 1);
    complete_gpu(f.renderer->last_point);
    vela_renderer_collect(f.renderer);
    assert(f.renderer->retired_count == 0 && inner_img->destroyed && inner->n_locks == 1);
    wlr_buffer_drop(outer);
    wlr_buffer_unlock(sibling);
    wlr_buffer_drop(sibling);
    wlr_buffer_unlock(inner);
    wlr_buffer_drop(inner);
    fixture_finish_dmabuf(&f);
}

// No new output frame may arrive to submit an unrelated SHM upload. Only
// the SHM image needs that submission, even when both textures go away.
static void dmabuf_release_with_pending_upload(bool in_flight)
{
    struct fixture f;
    fixture_init_dmabuf(&f);
    struct wlr_buffer *buffer = new_target(64, 64);
    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    assert(texture && buffer->n_locks == 2);
    struct fake_image *imported = imported_image(texture);
    if (in_flight) f.renderer->last_point = completed_point + 1;

    struct shm_buffer *shm = new_shm(64, 64, 1);
    struct surface *other = attach(&f, shm);
    struct fake_image *upload = (struct fake_image *)own(other)->image;
    assert(f.renderer->upload && released(shm));
    wlr_texture_destroy(other->texture);
    other->texture = NULL;
    wlr_texture_destroy(texture);
    if (in_flight) {
        assert(!imported->destroyed && buffer->n_locks == 2);
        complete_gpu(f.renderer->last_point);
        wl_event_loop_dispatch(wl_display_get_event_loop(f.vk.loss_display), 5);
    }
    assert(imported->destroyed && buffer->n_locks == 1 && !f.renderer->retire_watch);
    assert(f.renderer->upload && !upload->destroyed);
    assert(vela_renderer_flush_uploads(f.renderer));
    vela_renderer_collect(f.renderer);
    assert(upload->destroyed && f.renderer->retired_count == 0);

    drop_shm(shm);
    wlr_buffer_unlock(buffer);
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
}

// The producer may reuse a rejected buffer immediately. No frame is
// guaranteed to submit the outstanding upload and collect a stale import.
static void dmabuf_failed_view_drops_import(void)
{
    struct fixture f;
    fixture_init_dmabuf(&f);
    struct shm_buffer *shm = new_shm(64, 64, 1);
    struct surface *other = attach(&f, shm);
    assert(f.renderer->upload && released(shm));
    struct wlr_buffer *buffer = new_target(64, 64);
    const int images = live_images, memory = live_memory, before = imports;
    fail_view = true;
    assert(!texture_from_buffer(&f.renderer->base, buffer));
    fail_view = false;
    assert(imports == before + 1 && buffer->n_locks == 1);
    assert(live_images == images && live_memory == memory);
    assert(!f.renderer->retired_count && f.renderer->upload);

    struct wlr_texture *texture = texture_from_buffer(&f.renderer->base, buffer);
    assert(texture && buffer->n_locks == 2 && imports == before + 2);
    wlr_texture_destroy(texture);
    assert(buffer->n_locks == 1);
    frame(&f);
    assert(other->shown[0] == 1);
    drop_shm(shm);
    wlr_buffer_unlock(buffer);
    wlr_buffer_drop(buffer);
    fixture_finish_dmabuf(&f);
}

// An image copy bypasses the swizzle that forces XRGB opaque on sampling.
// Normalize the private snapshot even for multi-frame and partial uploads.
static void opaque_upload(void)
{
    for (int deferred = 0; deferred <= 1; ++deferred) {
        struct fixture f;
        fixture_init(&f);
        f.vk.lavapipe = true;
        f.vk.shm_formats[0] = DRM_FORMAT_XRGB8888;
        const int width = 256, height = deferred ? 600 : 96;
        struct shm_buffer *buffer = new_shm(width, height, 1);
        buffer->xrgb = true;
        struct surface *s = attach(&f, buffer);
        assert(!!own(s)->upload.source == deferred);
        for (int i = 0; i < 4 && own(s)->upload.source; ++i) {
            vela_renderer_continue_uploads(f.renderer);
            assert(vela_renderer_flush_uploads(f.renderer));
        }
        assert(vela_renderer_flush_uploads(f.renderer) && own(s)->uploaded && released(buffer));
        struct fake_image *image = (struct fake_image *)own(s)->image;
        const uint32_t *stored = (const uint32_t *)image->memory->data;
        for (int i = 0; i < width * height; ++i) {
            assert(buffer->pixels[i] == pixel(1, i % width, i / width));
            assert(stored[i] == (buffer->pixels[i] | 0xff000000u));
        }
        buffer->pixels[width + 1] = 0x00123456;
        commit(s, buffer, &(struct vela_rect) { 1, 1, 2, 2 });
        assert(vela_renderer_flush_uploads(f.renderer));
        assert(stored[width + 1] == 0xff123456 && buffer->pixels[width + 1] == 0x00123456);
        if (deferred) {
            // The replacement starts as a full copy. The first changed row
            // overlaps it and must win, even across a staging budget boundary.
            buffer->pixels[width] = 0x00778899;
            commit(s, buffer, &(struct vela_rect) { 0, 1, width, height });
            assert(own(s)->upload.copy_shown);
            while (vela_renderer_continue_uploads(f.renderer).pending) { }
            assert(vela_renderer_flush_uploads(f.renderer));
            image = (struct fake_image *)own(s)->image;
            stored = (const uint32_t *)image->memory->data;
            assert(stored[0] == (buffer->pixels[0] | 0xff000000u) && stored[width] == 0xff778899);
        }
        drop_shm(buffer);
        fixture_finish(&f);
    }
}

// A caller must be able to stop before inspecting any bytes when the
// staging budget runs out, even with a transparent panel to check.
static void whole_rows_or_none(void)
{
    struct fixture f;
    fixture_init(&f);
    struct vela_staging stage;
    assert(!vela_renderer_stage_rows(f.renderer, 0, 1, &stage));
    assert(!vela_renderer_stage_rows(f.renderer, BPP, 0, &stage));
    assert(!vela_renderer_stage_rows(f.renderer, VELA_UPLOAD_PIECE_BYTES + 1, 1, &stage));
    assert(!f.renderer->staging_count);
    for (int i = 0; i < VELA_UPLOAD_MAX_CHUNKS; ++i) {
        assert(vela_renderer_stage_rows(f.renderer, VELA_UPLOAD_PIECE_BYTES, 2, &stage) == 1);
        assert(stage.data && stage.offset == 0);
    }
    assert(!vela_renderer_stage_rows(f.renderer, BPP, 1, &stage));
    fixture_finish(&f);
}

static void transparent_panel_upload(void)
{
    struct fixture f;
    fixture_init(&f);
    f.vk.lavapipe = true;
    struct shm_buffer *buffer = new_shm(256, 96, 1); // crosses a staging chunk boundary
    memset(buffer->pixels, 0, 256 * 96 * BPP);
    struct surface *s = attach(&f, buffer);
    assert(own(s)->transparent_black);
    struct vela_target target = { .width = 256, .height = 96 };
    struct vela_pass pass = { .renderer = f.renderer, .target = &target };
    struct vela_texture_draw panel = {
        .texture = s->texture,
        .dst = { 0, 0, 256, 96 },
        .alpha = 1.0f,
        .blend = true,
    };
    struct draw piece;
    assert(!prepare_texture(&pass, &panel, &piece));
    panel.blend = false;
    assert(prepare_texture(&pass, &panel, &piece)); // replacement still clears
    panel.blend = true;

    // Even a single additive pixel with zero alpha must be drawn.
    buffer->pixels[256 * 96 - 1] = 1;
    commit(s, buffer, NULL);
    assert(!own(s)->transparent_black && prepare_texture(&pass, &panel, &piece));
    struct vela_rect first = { 0, 0, 1, 1 };
    commit(s, buffer, &first); // unchanged transparent patch, additive pixel elsewhere
    assert(!own(s)->transparent_black);
    buffer->pixels[256 * 96 - 1] = 0;
    commit(s, buffer, NULL);
    assert(own(s)->transparent_black);
    buffer->pixels[0] = 0xff000000;
    commit(s, buffer, &first);
    assert(!own(s)->transparent_black);
    drop_shm(buffer);
    fixture_finish(&f);
}

// A small buffer is copied when it comes (in place), in one frame's budget.
static void small_upload_is_in_place(void)
{
    struct fixture f;
    fixture_init(&f);
    struct shm_buffer *first = new_shm(256, 64, 1); // 64 KiB: one piece
    struct surface *s = attach(&f, first);
    assert(own(s)->uploaded && !own(s)->upload.source && released(first));
    frame(&f);
    assert(s->shown[0] == 1);
    struct shm_buffer *second = new_shm(256, 64, 2);
    commit(s, second, NULL);
    assert(released(second) && f.renderer->upload_stats.deferred == 0);
    frame(&f);
    assert(s->shown[1] == 1);
    assert(f.renderer->upload_stats.in_place == 2);
    drop_shm(first);
    drop_shm(second);
    fixture_finish(&f);
}

// Two disjoint changes stay separate. More pieces than the upload holds
// become one copy of their bounds, with the same final pixels.
static void fragmented_damage_preserves_pixels(void)
{
    for (int collapse = 0; collapse < 2; ++collapse) {
        struct fixture f;
        fixture_init(&f);
        const int count = collapse ? VELA_UPLOAD_MAX_RECTS + 1 : 2;
        const int width = 3 * count;
        struct shm_buffer *first = new_shm(width, 32, 1);
        struct surface *s = attach(&f, first);
        frame(&f);
        struct shm_buffer *next = new_shm(width, 32, 1);
        struct vela_region damage;
        vela_region_init(&damage);
        for (int x = 0; x < width; x += 3) {
            assert(vela_region_union_rect(&damage, &damage, x, 2, 1, 16));
            for (int y = 2; y < 18; ++y) {
                next->pixels[y * width + x] = pixel(2, x, y);
            }
        }
        remember(s, next);
        int copies = piece_copies;
        assert(update_texture(s->texture, &next->base, &damage));
        vela_region_fini(&damage);
        frame(&f);
        assert(s->shown[1] == 1);
        assert(piece_copies - copies == (collapse ? 1 : count));
        drop_shm(first);
        drop_shm(next);
        fixture_finish(&f);
    }
}

// One buffer of three budgets: copied over several frames, never more upload
// staging than the budget, no piece above one, the client's buffer locked
// until the last piece, nothing drawn before it (a first buffer has nothing
// older to show), then all of it.
static void oversized_buffer_stays_within_budget(void)
{
    struct fixture f;
    fixture_init(&f);
    const int height = 3 * BUDGET / (256 * BPP) + 7;
    struct shm_buffer *big = new_shm(256, height, 1);
    struct surface *s = attach(&f, big);
    assert(!own(s)->uploaded && own(s)->upload.source && !released(big));
    assert(f.renderer->upload_stats.deferred == 1 && piece_copies == 0);
    int frames = 0;
    struct vela_upload_progress progress;
    do {
        progress = frame(&f);
        ++frames;
        assert(frames <= 8);
        if (progress.pending) {
            assert(!released(big) && s->shown[0] == 0);
        }
    } while (progress.pending);
    assert(frames == 4); // three full budgets and a bit
    assert(released(big) && own(s)->uploaded);
    assert(staging_peak <= BUDGET && f.renderer->upload_stats.chunks_peak <= VELA_UPLOAD_MAX_CHUNKS);
    assert(largest_piece <= VELA_UPLOAD_PIECE_BYTES && upload_chunk_size == VELA_UPLOAD_PIECE_BYTES);
    frame(&f);
    assert(s->shown[0] >= 1); // all of it, from the frame it completed on
    printf("upload: %d rows of 1 KiB in %d frames, staging peak %zu KiB of %u\n", height, frames,
        staging_peak / 1024, BUDGET / 1024);
    // Its chunks stay for the next copy while recent, then all but two go.
    assert(upload_chunk_count(f.renderer) == VELA_UPLOAD_MAX_CHUNKS);
    for (int i = 0; i < f.renderer->staging_count; ++i) f.renderer->staging[i].staged_at -= 2 * VELA_UPLOAD_IDLE_NS;
    frame(&f);
    assert(upload_chunk_count(f.renderer) == 2 && staging_bytes == 2 * VELA_UPLOAD_PIECE_BYTES);
    drop_shm(big);
    fixture_finish(&f);
}

// Four surfaces commit buffers of half a budget each in the same frame: two
// are copied at once, the others wait for the next frames, and staging
// never goes above the budget. Every surface ends up showing its whole
// buffer.
static void several_surfaces_share_the_budget(void)
{
    struct fixture f;
    fixture_init(&f);
    const int height = BUDGET / 2 / (256 * BPP);
    struct shm_buffer *buffers[4];
    struct surface *surfaces[4];
    for (int i = 0; i < 4; ++i) {
        buffers[i] = new_shm(256, height + i, (uint32_t)i + 1); // sizes differ: each its own versions
        surfaces[i] = attach(&f, buffers[i]);
    }
    assert(own(surfaces[0])->uploaded && !own(surfaces[3])->uploaded);
    assert(staging_peak <= BUDGET);
    for (int i = 0; i < 6 && !wl_list_empty(&f.renderer->uploads); ++i) frame(&f);
    assert(wl_list_empty(&f.renderer->uploads));
    frame(&f);
    for (int i = 0; i < 4; ++i) {
        assert(own(surfaces[i])->uploaded && released(buffers[i]));
        assert(surfaces[i]->shown[0] >= 1);
    }
    assert(staging_peak <= BUDGET && f.renderer->upload_stats.chunks_peak <= VELA_UPLOAD_MAX_CHUNKS);
    for (int i = 0; i < 4; ++i) drop_shm(buffers[i]);
    fixture_finish(&f);
}

// A surface that shows a buffer commits one above the budget: every frame
// until the last piece draws the old one, whole; the frame after draws the
// new one, whole. Then the same with a partial damage, where the new image
// starts as a copy of the shown one.
static void deferred_update_switches_atomically(void)
{
    for (int partial = 0; partial < 2; ++partial) {
        struct fixture f;
        fixture_init(&f);
        const int height = 2 * BUDGET / (256 * BPP) + 30; // three frames of pieces
        struct shm_buffer *old = new_shm(256, height, 1);
        struct surface *s = attach(&f, old); // version 0
        while (frame(&f).pending) {
        }
        assert(own(s)->uploaded && released(old));
        uint64_t content = own(s)->content;
        struct shm_buffer *next = new_shm(256, height, 2);
        struct vela_rect damage = { 0, 3, 256, height - 3 };
        if (partial) {
            // The undamaged rows are the old buffer's, as a client's would be.
            memcpy(next->pixels, old->pixels, (size_t)3 * 256 * BPP);
            memcpy(next->pixels + (size_t)(height - 3) * 256, old->pixels + (size_t)(height - 3) * 256,
                (size_t)3 * 256 * BPP);
        }
        commit(s, next, partial ? &damage : NULL); // version 1
        assert(own(s)->upload.source && own(s)->upload.image && own(s)->upload.copy_shown == (bool)partial);
        VkImage shown = own(s)->image;
        int old_draws = s->shown[0];
        int frames = 0;
        struct vela_upload_progress progress;
        do {
            progress = frame(&f);
            ++frames;
            if (progress.pending) {
                assert(own(s)->image == shown && !released(next));
                assert(s->shown[0] == old_draws + frames && s->shown[1] == 0); // the old one, whole
            }
        } while (progress.pending);
        assert(frames == 3 && progress.completed == 1);
        // Switched in the frame of the last piece: its draw reads the new one.
        assert(own(s)->image != shown && own(s)->content != content && released(next));
        assert(s->shown[1] == 1 && s->shown[0] == old_draws + frames - 1);
        frame(&f);
        assert(s->shown[1] == 2);
        assert(((struct fake_image *)shown)->destroyed); // the old image went, after its last use
        drop_shm(old);
        drop_shm(next);
        fixture_finish(&f);
    }
}

// A surface commits a new buffer while its previous upload is pending: the
// older buffer is released unseen, the pending upload continues from the
// newest, which is what ends up shown; nothing of the older one is ever
// drawn.
static void new_commit_replaces_pending_upload(void)
{
    struct fixture f;
    fixture_init(&f);
    const int height = 2 * BUDGET / (256 * BPP) + 30;
    struct shm_buffer *v1 = new_shm(256, height, 1);
    struct surface *s = attach(&f, v1);
    while (frame(&f).pending) {
    }
    struct shm_buffer *v2 = new_shm(256, height, 2);
    struct shm_buffer *v3 = new_shm(256, height, 3);
    commit(s, v2, NULL);
    frame(&f); // a piece of v2 is copied
    assert(!released(v2));
    // v3 damages only a few rows, but v2's rows aren't on screen either:
    // everything v2 brought is copied from v3.
    struct vela_rect small = { 0, 0, 256, 2 };
    commit(s, v3, &small);
    assert(released(v2) && !released(v3) && f.renderer->upload_stats.replaced == 1);
    while (frame(&f).pending) {
    }
    frame(&f);
    assert(released(v3));
    assert(s->shown[1] == 0 && s->shown[2] > 0); // v2 (version 1) never drawn, v3 (version 2) drawn
    drop_shm(v1);
    drop_shm(v2);
    drop_shm(v3);
    fixture_finish(&f);
}

// One client commits a buffer above the budget every frame; another
// surface's upload, also above it, still completes within a bounded number of
// frames: the replaced upload goes behind it.
static void competing_uploads_do_not_starve(void)
{
    struct fixture f;
    fixture_init(&f);
    const int big_height = 2 * BUDGET / (256 * BPP) + 30;
    const int other_height = BUDGET / (128 * BPP) + 20;
    struct shm_buffer *greedy[MAX_VERSIONS];
    int greedy_count = 0;
    greedy[greedy_count++] = new_shm(256, big_height, 1);
    struct surface *a = attach(&f, greedy[0]);
    struct shm_buffer *other = new_shm(128, other_height, 9);
    struct surface *b = attach(&f, other);
    int frames = 0;
    while (!own(b)->uploaded) {
        frame(&f);
        ++frames;
        assert(frames <= 6);
        if (greedy_count < MAX_VERSIONS) {
            greedy[greedy_count] = new_shm(256, big_height, (uint32_t)greedy_count + 1);
            commit(a, greedy[greedy_count], NULL);
            ++greedy_count;
        } else {
            // The versions are all used: keep committing the last one.
            assert(update_texture(a->texture, &greedy[greedy_count - 1]->base, NULL));
        }
    }
    printf("upload: the other surface completed in %d frames under a competing client\n", frames);
    assert(released(other));
    frame(&f);
    assert(b->shown[0] >= 1);
    for (int i = 0; i < greedy_count; ++i) drop_shm(greedy[i]);
    drop_shm(other);
    fixture_finish(&f);
}

// A frame with no rendering (e.g. direct scanout) must still submit uploads
// recorded by previous buffer commits, even if a deferred upload cannot
// reserve a staging chunk and records no commands of its own.
static void blocked_deferred_upload_flushes_prior_commands(void)
{
    struct fixture f;
    fixture_init(&f);
    const int height = BUDGET / (256 * BPP);
    struct shm_buffer *first = new_shm(256, height, 1);
    struct surface *a = attach(&f, first);
    assert(own(a)->uploaded && f.renderer->upload);
    assert(upload_chunk_count(f.renderer) == VELA_UPLOAD_MAX_CHUNKS);

    struct shm_buffer *second = new_shm(256, 64, 2);
    struct surface *b = attach(&f, second);
    assert(!own(b)->uploaded && own(b)->upload.source && !released(second));

    uint64_t before = f.renderer->last_point;
    struct vela_upload_progress progress = vela_renderer_continue_uploads(f.renderer);
    assert(progress.pending == 1 && progress.completed == 0);
    assert(!f.renderer->upload && f.renderer->last_point > before);

    // The previous staging is now submitted, so the pending buffer can be
    // copied on the next call without a render pass in between.
    progress = vela_renderer_continue_uploads(f.renderer);
    assert(progress.pending == 0 && progress.completed == 1 && released(second));
    frame(&f);
    assert(a->shown[0] == 1 && b->shown[0] == 1);
    drop_shm(first);
    drop_shm(second);
    fixture_finish(&f);
}

// With the GPU behind, staging still in flight counts: a frame copies no
// more than the budget, the next one nothing until the GPU is done, and what
// the GPU copies is what the CPU staged (no chunk refilled before its
// submission ran).
static void in_flight_staging_counts(void)
{
    struct fixture f;
    fixture_init(&f);
    // No drawing while the GPU is behind: a drawing on this fake target
    // makes the CPU wait for it (its implicit-sync import fails).
    gpu_lag = true;
    const int height = 3 * BUDGET / (256 * BPP);
    struct shm_buffer *big = new_shm(256, height, 1);
    struct surface *s = attach(&f, big);
    vela_renderer_continue_uploads(f.renderer);
    int pieces = piece_copies;
    assert(pieces > 0 && staging_bytes == BUDGET);
    assert(vela_renderer_continue_uploads(f.renderer).pending == 1); // nothing came back: no new piece
    assert(piece_copies == pieces && upload_chunk_count(f.renderer) == VELA_UPLOAD_MAX_CHUNKS);
    int rounds = 0;
    while (own(s)->upload.source) {
        assert(++rounds <= 4 && staging_bytes <= BUDGET);
        complete_gpu(f.renderer->last_point);
        vela_renderer_continue_uploads(f.renderer);
    }
    assert(rounds == 2);
    gpu_lag = false;
    complete_gpu(f.renderer->last_point);
    frame(&f);
    assert(s->shown[0] == 1); // the GPU's copy matches the buffer exactly
    drop_shm(big);
    fixture_finish(&f);
}

struct shutdown_release {
    struct wl_listener release;
    struct surface *owner, *sibling;
};

static void drop_textures_on_shm_release(struct wl_listener *listener, void *data)
{
    (void)data;
    struct shutdown_release *ctx = wl_container_of(listener, ctx, release);
    wl_list_remove(&ctx->release.link);
    // The final source unlock must be safe even if it destroys both the
    // texture being detached and the next one in the renderer's list.
    struct vela_texture *owner = own(ctx->owner);
    struct vela_texture *sibling = own(ctx->sibling);
    assert(!owner->renderer && !owner->upload.source);
    assert(owner->link.next == &owner->link && owner->link.prev == &owner->link);
    assert(sibling->link.prev == &sibling->renderer->textures);
    assert(sibling->renderer->textures.next == &sibling->link);
    wlr_texture_destroy(ctx->owner->texture);
    ctx->owner->texture = NULL;
    wlr_texture_destroy(ctx->sibling->texture);
    ctx->sibling->texture = NULL;
}

static void shutdown_allows_reentrant_shm_release(void)
{
    struct fixture f;
    fixture_init(&f);
    struct shm_buffer *large = new_shm(256, BUDGET / (256 * BPP) + 1, 1);
    struct shm_buffer *small = new_shm(64, 32, 2);
    struct surface *sibling = attach(&f, large);
    struct surface *owner = attach(&f, small); // queued behind large, first in the texture list
    assert(own(owner)->upload.source == &small->base && own(sibling)->upload.source == &large->base);
    struct shutdown_release ctx = {
        .release = { .notify = drop_textures_on_shm_release },
        .owner = owner,
        .sibling = sibling,
    };
    wl_signal_add(&small->base.events.release, &ctx.release);
    wlr_buffer_unlock(&small->base); // leave only the pending upload's lock
    assert(small->base.n_locks == 1);
    destroy(f.renderer);
    f.renderer = NULL;
    assert(!owner->texture && !sibling->texture && !small->base.n_locks && released(large));
    wlr_buffer_drop(&small->base);
    drop_shm(large);
    fixture_finish(&f);
}

// A lost device stops the pending uploads. The renderer's teardown (here
// before the textures, which wlroots destroys later) then releases the
// clients' buffers and frees the images being filled, once; so does
// destroying a texture whose upload is pending (fixture_finish, the other
// order, in the other tests).
static void device_loss_releases_pending_uploads(void)
{
    struct fixture f;
    fixture_init(&f);
    const int height = 2 * BUDGET / (256 * BPP) + 30;
    struct shm_buffer *v1 = new_shm(256, height, 1);
    struct surface *s = attach(&f, v1);
    while (frame(&f).pending) {
    }
    struct shm_buffer *v2 = new_shm(256, height, 2);
    struct shm_buffer *v3 = new_shm(128, height, 3);
    struct surface *t = attach(&f, v3); // new and pending: into its own image
    commit(s, v2, NULL); // pending: into an image of its own
    frame(&f);
    f.vk.loss.lost = true;
    int pieces = piece_copies;
    struct vela_upload_progress progress = vela_renderer_continue_uploads(f.renderer);
    assert(progress.pending == 2 && piece_copies == pieces);
    assert(!texture_from_buffer(&f.renderer->base, &v1->base));
    struct vela_region one;
    vela_region_init_rect(&one, 0, 0, 1, 1);
    assert(!update_texture(s->texture, &v1->base, &one));
    vela_region_fini(&one);
    assert(!released(v2) && !released(v3));
    destroy(f.renderer);
    f.renderer = NULL;
    assert(released(v2) && released(v3));
    (void)t;
    drop_shm(v1);
    drop_shm(v2);
    drop_shm(v3);
    fixture_finish(&f);
}

// Once warmed, frames that upload in place, and frames that continue a
// deferred upload a client replaces every frame (with a small one waiting
// behind it), make no allocation through Vela's helpers.
static void uploads_allocate_nothing_once_warm(void)
{
    struct fixture f;
    fixture_init(&f);
    const int big_height = 2 * BUDGET / (256 * BPP) + 30;
    struct shm_buffer *small[2] = { new_shm(64, 32, 1), new_shm(64, 32, 2) };
    struct shm_buffer *big[2] = { new_shm(256, big_height, 1), new_shm(256, big_height, 2) };
    struct surface *a = attach(&f, small[0]);
    struct surface *b = attach(&f, big[0]);
    remember(a, small[1]); // the buffers they alternate, both acceptable
    remember(b, big[1]);
    while (frame(&f).pending) {
    }
    struct vela_region whole_small, whole_big;
    vela_region_init_rect(&whole_small, 0, 0, 64, 32);
    vela_region_init_rect(&whole_big, 0, 0, 256, (unsigned)big_height);
    for (int phase = 0; phase < 2; ++phase) {
        struct vela_alloc_count before = { 0 };
        uint64_t in_place = f.renderer->upload_stats.in_place;
        for (int i = 0; i < 40; ++i) {
            if (i == 8) before = vela_alloc_count_get();
            assert(update_texture(a->texture, &small[(i + 1) % 2]->base, &whole_small));
            if (phase) assert(update_texture(b->texture, &big[(i + 1) % 2]->base, &whole_big));
            frame(&f);
        }
        struct vela_alloc_count after = vela_alloc_count_get();
        printf("upload: %llu allocation(s) in 32 frames %s\n",
            (unsigned long long)(after.allocations - before.allocations),
            phase ? "of deferred uploads replaced every frame" : "of uploads in place");
        assert(after.allocations == before.allocations);
        assert(after.checks > before.checks);
        // Phase 0 copies in place; phase 1 defers both (oldest first).
        assert((f.renderer->upload_stats.in_place - in_place == 40) == !phase);
    }
    vela_region_fini(&whole_small);
    vela_region_fini(&whole_big);
    for (int i = 0; i < 2; ++i) {
        drop_shm(small[i]);
        drop_shm(big[i]);
    }
    fixture_finish(&f);
}

// wlroots' synchronous read of a shown texture, and the deferred capture
// (vela_renderer_readback), bring back what the client committed; a capture
// cancelled by the lock reports a failure, once.
static int captures_done, captures_failed;

static void capture_done(void *data, bool ok)
{
    ++captures_done;
    captures_failed += !ok;
}

// Exercise the GPU path alongside the mapped readback in frame_path_test.
// A failed request never takes ownership of a callback or pins its staging.
static void failed_readbacks_release_buffers(void)
{
    struct fixture f;
    fixture_init(&f);
    struct wl_event_loop *loop = wl_event_loop_create();
    assert(loop);
    struct shm_buffer *src = new_shm(64, 32, 3);
    struct shm_buffer *dst = new_shm(64, 32, 0);
    captures_done = captures_failed = 0;
    for (int i = 0; i < 3; ++i) {
        fail_view = i == 0;
        fail_readback_buffer = i == 1;
        if (i == 2) next_submit_result = VK_ERROR_DEVICE_LOST;
        assert(!vela_renderer_readback(f.renderer, loop, &src->base, &dst->base, capture_done, NULL));
        assert(f.vk.loss.lost == (i == 2));
        assert(released(src) && released(dst) && !captures_done);
        assert(!f.renderer->readback_timer && !f.renderer->readback_count && !f.renderer->readback_bytes);
        for (int j = 0; j < f.renderer->staging_count; ++j) assert(!f.renderer->staging[j].readers);
    }
    assert(next_submit_result == VK_SUCCESS);
    wl_event_loop_destroy(loop);
    drop_shm(dst);
    drop_shm(src);
    fixture_finish(&f);
}

static void readbacks_return_the_committed_pixels(void)
{
    struct fixture f;
    fixture_init(&f);
    struct shm_buffer *shm = new_shm(64, 32, 3);
    struct surface *s = attach(&f, shm);
    frame(&f);
    assert(vela_texture_shown(s->texture));

    uint32_t part[8 * 16];
    const struct wlr_texture_read_pixels_options options = {
        .data = part,
        .format = DRM_FORMAT_ARGB8888,
        .stride = 16 * BPP,
        .src_box = { 8, 4, 16, 8 },
    };
    assert(wlr_texture_read_pixels(s->texture, &options));
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 16; ++x) assert(part[y * 16 + x] == pixel(3, 8 + x, 4 + y));
    }

    struct wl_event_loop *loop = wl_event_loop_create();
    assert(loop);
    struct shm_buffer *copy = new_shm(64, 32, 0);
    captures_done = captures_failed = 0;
    // Two simultaneous requests share one submission. Cancelling the
    // original must leave the other reader's staging and timer alive.
    struct shm_buffer *first = new_shm(64, 32, 1);
    struct vela_readback *request =
        vela_renderer_readback(f.renderer, loop, &shm->base, &first->base, capture_done, NULL);
    assert(request && vela_renderer_readback(f.renderer, loop, &shm->base, &copy->base, capture_done, NULL));
    assert(f.renderer->readback_submitted == 1 && f.renderer->readback_count == 2);
    vela_readback_cancel(request);
    assert(released(first) && !released(copy) && !captures_done);
    drop_shm(first);
    for (int i = 0; i < 100 && !captures_done; ++i) wl_event_loop_dispatch(loop, 100);
    assert(captures_done == 1 && captures_failed == 0);
    assert(memcmp(copy->pixels, shm->pixels, (size_t)64 * 32 * BPP) == 0);

    assert(vela_renderer_readback(f.renderer, loop, &shm->base, &copy->base, capture_done, NULL));
    vela_renderer_cancel_readbacks(f.renderer);
    assert(captures_done == 2 && captures_failed == 1);
    const struct vela_readback_stats stats = vela_renderer_readback_stats(f.renderer);
    assert(stats.completed == 1 && stats.failed == 1 && stats.pending == 0);
    assert(stats.submitted == 2 && stats.cancelled == 1 && !stats.bytes && released(copy));

    wl_event_loop_destroy(loop);
    drop_shm(copy);
    drop_shm(shm);
    fixture_finish(&f);
}

int main(void)
{
    extent_cap_shm();
    extent_cap_dmabuf();
    for (enum release_wait how = WAIT_EMPTY_BATCH; how <= WAIT_NO_SYNC_FILE; ++how) {
        dmabuf_release_follows_import_retirement(how, false, false);
        dmabuf_release_follows_import_retirement(how, true, false);
        dmabuf_release_follows_import_retirement(how, true, true);
    }
    dmabuf_release_survives_sync_file_ahead_of_counter();
    dmabuf_retirement_submit_oom_and_device_loss();
    dmabuf_retirement_failed_export_tracks_batch_fence();
    failed_draw_export_waits_for_the_whole_batch();
    retirement_survives_timer_failure();
    retirement_survives_watch_failure();
    shutdown_without_idle_wait_destroys_nothing();
    shutdown_with_live_venus_references();
    dmabuf_retirement_handles_reentrant_collect();
    dmabuf_release_with_pending_upload(true);
    dmabuf_release_with_pending_upload(false);
    dmabuf_failed_view_drops_import();
    opaque_upload();
    whole_rows_or_none();
    transparent_panel_upload();
    small_upload_is_in_place();
    fragmented_damage_preserves_pixels();
    oversized_buffer_stays_within_budget();
    several_surfaces_share_the_budget();
    deferred_update_switches_atomically();
    new_commit_replaces_pending_upload();
    competing_uploads_do_not_starve();
    blocked_deferred_upload_flushes_prior_commands();
    in_flight_staging_counts();
    shutdown_allows_reentrant_shm_release();
    device_loss_releases_pending_uploads();
    uploads_allocate_nothing_once_warm();
    failed_readbacks_release_buffers();
    readbacks_return_the_committed_pixels();
    printf("upload: all passed\n");
    return 0;
}
