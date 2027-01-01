// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// The frame path's drawing, without a GPU (docs/memory-allocation-policy.md,
// "Frame path"): the production pass.c, renderer.c and texture.c, with the
// Vulkan entry points replaced by stubs that do nothing and succeed. Every
// frame draws an output and a capture, both passes open at once, with
// rectangles, shadows, a blur, a shared-memory texture and an imported one
// read with explicit sync. Once warmed, those frames must make no allocation
// through Vela's helpers (alloc_count.c, linked with -Wl,--wrap), and every
// buffer lock and timeline reference a pass took must be back.
//
// The same fixture covers the passes' lifetime: one ended by a lost device,
// the cap on the free list, an array trimmed after one huge drawing, and the
// renderer destroyed with passes kept and one still open (each freed once;
// ASan reports any leak or double free).
#undef NDEBUG
#include <assert.h>
#include <drm_fourcc.h>
#include <stdio.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include "../src/render/renderer.c"
#include "../src/render/texture.c"
#include "../src/render/pass.c"
#include "alloc_count.h"
#define VELA_TEST_CUSTOM_PUSH_CONSTANTS
#define VELA_TEST_CUSTOM_QUERY_RESULTS
#include "vulkan_stubs.h"

// upload_test.c counts destructions; nothing here looks at them.
VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(
    VkDevice device, VkSemaphore semaphore, const VkAllocationCallbacks *allocator)
{
}

#define WARM_FRAMES 4
#define FRAMES 240

void _wlr_log(enum wlr_log_importance importance, const char *format, ...) {}

// ---------------------------------------------------- Vulkan, stubbed --

static uint64_t completed_point; // what the "GPU" has finished
static uintptr_t next_handle = 0x1000;
static int open_handles; // created minus destroyed images, views and memory
static bool fail_create_image, fail_import;
static bool fail_allocation, fail_binding;
static uint32_t image_memory_types = 1;
static VkResult map_result = VK_SUCCESS, wait_result = VK_SUCCESS;
static uint8_t linear_memory[4096];
static VkSubresourceLayout linear_layout = { .offset = 32, .rowPitch = 128, .size = 4064 };
static struct vela_quad_push last_blur_mix_pushes[8];
static int blur_mix_push_count;
static uint32_t last_descriptor_count;
static VkResult calibrated_timestamps_result = VK_SUCCESS;

#define HANDLE(type) ((type)(next_handle++))

bool vela_vulkan_import_dmabuf(struct vela_vulkan *vk, const struct wlr_dmabuf_attributes *dmabuf,
    VkFormat format, VkImageUsageFlags usage, VkImage *image, VkDeviceMemory *memory)
{
    if (fail_import) return false;
    *image = HANDLE(VkImage);
    *memory = HANDLE(VkDeviceMemory);
    open_handles += 2;
    return true;
}

VkShaderModule vela_vulkan_shader(struct vela_vulkan *vk, const uint32_t *code, size_t bytes)
{
    return HANDLE(VkShaderModule);
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateImage(VkDevice device, const VkImageCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkImage *image)
{
    if (fail_create_image) {
        *image = VK_NULL_HANDLE;
        return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    }
    *image = HANDLE(VkImage);
    ++open_handles;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImage(VkDevice device, VkImage image, const VkAllocationCallbacks *allocator)
{
    if (image) --open_handles;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateImageView(VkDevice device, const VkImageViewCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkImageView *view)
{
    *view = HANDLE(VkImageView);
    ++open_handles;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyImageView(VkDevice device, VkImageView view,
    const VkAllocationCallbacks *allocator)
{
    if (view) --open_handles;
}
VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
    const VkAllocationCallbacks *allocator, VkDeviceMemory *memory)
{
    if (fail_allocation) return VK_ERROR_OUT_OF_DEVICE_MEMORY;
    *memory = HANDLE(VkDeviceMemory);
    ++open_handles;
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
    if (memory) --open_handles;
}
VKAPI_ATTR void VKAPI_CALL vkGetImageMemoryRequirements(VkDevice device, VkImage image,
    VkMemoryRequirements *requirements)
{
    *requirements = (VkMemoryRequirements) { .size = 4096, .alignment = 16, .memoryTypeBits = image_memory_types };
}
VKAPI_ATTR void VKAPI_CALL vkGetImageSubresourceLayout(
    VkDevice device, VkImage image, const VkImageSubresource *subresource, VkSubresourceLayout *layout)
{
    assert(subresource->aspectMask == VK_IMAGE_ASPECT_COLOR_BIT);
    *layout = linear_layout;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBindImageMemory(VkDevice device, VkImage image, VkDeviceMemory memory,
    VkDeviceSize offset)
{
    return fail_binding ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator) {}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache, uint32_t count,
    const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *allocator, VkPipeline *pipelines)
{
    for (uint32_t i = 0; i < count; ++i) pipelines[i] = HANDLE(VkPipeline);
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
    VkCommandBuffer *commands)
{
    *commands = HANDLE(VkCommandBuffer);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkResetCommandBuffer(VkCommandBuffer cmd, VkCommandBufferResetFlags flags)
{
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkBeginCommandBuffer(VkCommandBuffer cmd, const VkCommandBufferBeginInfo *info)
{
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t count, const VkSubmitInfo2 *submissions,
    VkFence fence)
{
    // The work is done at once: the timeline reaches every signaled point.
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = 0; j < submissions[i].signalSemaphoreInfoCount; ++j) {
            uint64_t value = submissions[i].pSignalSemaphoreInfos[j].value;
            if (value > completed_point) completed_point = value;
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
    return wait_result;
}
VKAPI_ATTR VkResult VKAPI_CALL vkDeviceWaitIdle(VkDevice device)
{
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkSemaphore *semaphore)
{
    *semaphore = HANDLE(VkSemaphore);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(
    VkDevice device, const VkFenceCreateInfo *info, const VkAllocationCallbacks *allocator, VkFence *fence)
{
    *fence = HANDLE(VkFence);
    return VK_SUCCESS;
}
VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice device, VkFence fence)
{
    return VK_SUCCESS;
}
VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *allocator)
{
}

// Uploads and readbacks: outside what this test draws, so never reached.
VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice device, VkBuffer buffer, VkDeviceMemory memory,
    VkDeviceSize offset) { abort(); }
VKAPI_ATTR void VKAPI_CALL vkCmdCopyBufferToImage(VkCommandBuffer cmd, VkBuffer buffer, VkImage image,
    VkImageLayout layout, uint32_t count, const VkBufferImageCopy *regions) { abort(); }
static int direct_copies;
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImage(VkCommandBuffer cmd, VkImage src, VkImageLayout src_layout, VkImage dst,
    VkImageLayout dst_layout, uint32_t count, const VkImageCopy *regions)
{
    assert(src && dst && src != dst && src_layout == VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL
        && dst_layout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    assert(count == (direct_copies ? 1 : 4));
    uint32_t area = 0;
    for (uint32_t i = 0; i < count; ++i) {
        const VkImageCopy *r = &regions[i];
        assert(r->srcOffset.x == r->dstOffset.x + 30 && r->srcOffset.y == r->dstOffset.y + 40);
        assert(r->dstOffset.x >= 0 && r->dstOffset.y >= 0 && r->extent.depth == 1);
        assert((uint32_t)r->dstOffset.x + r->extent.width <= 7 && (uint32_t)r->dstOffset.y + r->extent.height <= 5);
        area += r->extent.width * r->extent.height;
    }
    assert(area == (direct_copies ? 6 : 29));
    ++direct_copies;
}
VKAPI_ATTR void VKAPI_CALL vkCmdCopyImageToBuffer(VkCommandBuffer cmd, VkImage image, VkImageLayout layout,
    VkBuffer buffer, uint32_t count, const VkBufferImageCopy *regions)
{
    abort();
}
VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(
    VkDevice device, const VkBufferCreateInfo *info, const VkAllocationCallbacks *allocator, VkBuffer *buffer)
{
    abort();
}
VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer,
    VkMemoryRequirements *requirements) { abort(); }
VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(
    VkPhysicalDevice device, VkPhysicalDeviceMemoryProperties *properties)
{
    abort();
}
VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(
    VkDevice device, VkDeviceMemory memory, VkDeviceSize offset, VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
    assert(offset == 0 && size == VK_WHOLE_SIZE);
    *data = linear_memory;
    return map_result;
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushDescriptorSet(VkCommandBuffer cmd, VkPipelineBindPoint point,
    VkPipelineLayout layout, uint32_t set, uint32_t count, const VkWriteDescriptorSet *writes)
{
    last_descriptor_count = count;
}

VKAPI_ATTR void VKAPI_CALL vkCmdPushConstants(VkCommandBuffer cmd, VkPipelineLayout layout, VkShaderStageFlags stages,
    uint32_t offset, uint32_t size, const void *values)
{
    if (last_descriptor_count == 2 && size == sizeof(struct vela_quad_push) && blur_mix_push_count < 8) {
        memcpy(&last_blur_mix_pushes[blur_mix_push_count++], values, sizeof(struct vela_quad_push));
    }
    last_descriptor_count = 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetQueryPoolResults(VkDevice device, VkQueryPool pool, uint32_t first, uint32_t count,
    size_t size, void *data, VkDeviceSize stride, VkQueryResultFlags flags)
{
    uint64_t *ticks = data;
    assert(count == 2 && size >= 2 * sizeof(uint64_t));
    ticks[0] = 100;
    ticks[1] = 250;
    return VK_SUCCESS;
}

// --------------------------------------------- explicit sync, faked --

// A timeline with its own reference count; no DRM device needed.
struct fake_timeline {
    struct wlr_drm_syncobj_timeline base;
    int refs;
};

struct wlr_drm_syncobj_timeline *wlr_drm_syncobj_timeline_ref(struct wlr_drm_syncobj_timeline *timeline)
{
    ++((struct fake_timeline *)timeline)->refs;
    return timeline;
}

void wlr_drm_syncobj_timeline_unref(struct wlr_drm_syncobj_timeline *timeline)
{
    if (timeline) {
        struct fake_timeline *fake = (struct fake_timeline *)timeline;
        assert(fake->refs > 0);
        --fake->refs;
    }
}

int wlr_drm_syncobj_timeline_export_sync_file(struct wlr_drm_syncobj_timeline *timeline, uint64_t src_point)
{
    // An already signaled fence: the submission closes it without waiting.
    return eventfd(1, EFD_CLOEXEC);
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

// ---------------------------------------------------- dmabuf buffers --

// A buffer that says it is a dmabuf; its descriptor is a memfd, on which the
// implicit-sync ioctls fail as for a buffer without fences.
struct fake_buffer {
    struct wlr_buffer base;
    int fd;
};

static void fake_buffer_destroy(struct wlr_buffer *buffer)
{
    struct fake_buffer *fake = wl_container_of(buffer, fake, base);
    close(fake->fd);
    free(fake);
}

static bool fake_buffer_dmabuf(struct wlr_buffer *buffer, struct wlr_dmabuf_attributes *attributes)
{
    struct fake_buffer *fake = wl_container_of(buffer, fake, base);
    *attributes = (struct wlr_dmabuf_attributes) {
        .width = buffer->width,
        .height = buffer->height,
        .format = DRM_FORMAT_ARGB8888,
        .modifier = DRM_FORMAT_MOD_LINEAR,
        .n_planes = 1,
        .fd = { fake->fd },
        .stride = { (uint32_t)buffer->width * 4 },
    };
    return true;
}

static const struct wlr_buffer_impl fake_buffer_impl = {
    .destroy = fake_buffer_destroy,
    .get_dmabuf = fake_buffer_dmabuf,
};

static struct wlr_buffer *new_buffer(int width, int height)
{
    struct fake_buffer *fake = calloc(1, sizeof(*fake));
    assert(fake);
    wlr_buffer_init(&fake->base, &fake_buffer_impl, width, height);
    fake->fd = memfd_create("vela-frame-path-test", MFD_CLOEXEC);
    assert(fake->fd >= 0);
    return wlr_buffer_lock(&fake->base); // the test's own lock
}

// ------------------------------------------------------------ fixture --

struct fixture {
    struct vela_vulkan vk;
    struct vela_renderer *renderer;
    struct wlr_buffer *output, *capture; // render targets
    struct vela_texture *shm, *imported;
    struct fake_timeline acquire, done;
    struct vela_region damage;
};

static void fixture_init(struct fixture *f)
{
    memset(f, 0, sizeof(*f));
    f->vk.device = (VkDevice)HANDLE(VkDevice);
    f->vk.queue = (VkQueue)HANDLE(VkQueue);
    wlr_drm_format_set_add(&f->vk.render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    // Like vela_renderer_create, without init(): no shaders or layouts to make.
    struct vela_renderer *r = calloc(1, sizeof(*r));
    assert(r);
    r->vk = &f->vk;
    r->timeline = (VkSemaphore)HANDLE(VkSemaphore);
    wl_list_init(&r->passes_open);
    wl_list_init(&r->passes_free);
    wl_list_init(&r->targets);
    wl_list_init(&r->textures);
    wl_list_init(&r->uploads);
    f->renderer = r;
    f->output = new_buffer(1920, 1080);
    f->capture = new_buffer(640, 480);
    const struct vela_pixel_format *format = vela_pixel_format_from_drm(DRM_FORMAT_ARGB8888);
    f->shm = new_texture(r, format, 400, 300);
    f->shm->image = HANDLE(VkImage);
    f->shm->view = HANDLE(VkImageView);
    f->shm->memory = HANDLE(VkDeviceMemory);
    f->shm->uploaded = true; // as if its buffer had been copied: drawn
    f->imported = new_texture(r, format, 300, 200);
    f->imported->image = HANDLE(VkImage);
    f->imported->view = HANDLE(VkImageView);
    f->imported->memory = HANDLE(VkDeviceMemory);
    f->imported->foreign = true;
    f->imported->dmabuf_fd = memfd_create("vela-frame-path-texture", MFD_CLOEXEC);
    open_handles += 6;
    f->acquire.refs = 1;
    f->done.refs = 1;
    // Damage in three pieces: every quad is drawn in several clip pieces.
    vela_region_init_rect(&f->damage, 0, 0, 600, 400);
    assert(vela_region_union_rect(&f->damage, &f->damage, 800, 100, 300, 300));
    assert(vela_region_union_rect(&f->damage, &f->damage, 100, 700, 900, 200));
}

static void fixture_finish(struct fixture *f)
{
    // The real teardown: renderer.c's destroy, through wlroots.
    destroy(f->renderer);
    // vela_texture_release left the textures to wlroots: they are ours here.
    close(f->imported->dmabuf_fd);
    free(f->shm);
    free(f->imported);
    // The targets went with the renderer: nothing is attached to the buffers.
    wlr_buffer_unlock(f->output);
    wlr_buffer_unlock(f->capture);
    wlr_buffer_drop(f->output);
    wlr_buffer_drop(f->capture);
    vela_region_fini(&f->damage);
    wlr_drm_format_set_finish(&f->vk.render_formats);
    assert(f->acquire.refs == 1 && f->done.refs == 1);
    assert(open_handles == 0); // every image, view and memory destroyed
}

// What a frame of an output with a window and a blurred panel draws.
static void draw_scene(struct fixture *f, struct vela_pass *pass, int width, int height)
{
    const struct wlr_box all = { 0, 0, width, height };
    const struct wlr_render_color black = { 0.0f, 0.0f, 0.0f, 1.0f };
    const struct wlr_render_color shadow = { 0.0f, 0.0f, 0.0f, 0.3f };
    vela_pass_add_rect(pass, &all, &black, &f->damage, false, NULL, 0.0f);
    const struct wlr_box window = { 100, 100, 400, 300 };
    const struct wlr_box around = { 60, 60, 480, 380 };
    vela_pass_add_shadow(pass, &around, &window, &window, 8.0f, 12.0f, &shadow, &f->damage);
    struct vela_texture_draw texture = {
        .texture = &f->shm->base,
        .dst = window,
        .alpha = 1.0f,
        .linear = true,
        .blend = true,
        .clip = &f->damage,
        .shape_rect = window,
        .shape_radius = 8.0f,
    };
    vela_pass_add_texture(pass, &texture);
    texture.texture = &f->imported->base;
    texture.dst = (struct wlr_box) { 700, 150, 300, 200 };
    texture.wait_timeline = &f->acquire.base;
    texture.wait_point = 7;
    vela_pass_add_texture(pass, &texture);
    // A translucent panel with Vela's acrylic behind it.
    const struct wlr_render_color tint = { 0.1f, 0.1f, 0.1f, 0.5f };
    struct vela_texture_draw panel = {
        .texture = &f->shm->base,
        .dst = { 0, height - 48, width, 48 },
        .alpha = 0.9f,
        .blend = true,
    };
    struct vela_region behind;
    vela_region_init_rect(&behind, 0, height - 48, (unsigned)width, 48);
    vela_pass_add_blur(pass, &panel, &behind, 2.0f, &tint, 1.25f, false);
    vela_region_fini(&behind);
    vela_pass_add_texture(pass, &panel);
}

// One frame: the output's pass and a capture's, open at the same time, the
// capture's begun after the output's and submitted first (or the other way
// round on odd frames).
static void frame(struct fixture *f, int number)
{
    struct vela_pass *output = vela_renderer_begin_pass(f->renderer, f->output);
    assert(output);
    vela_pass_measure(output);
    draw_scene(f, output, 1920, 1080);
    // Several clip pieces, the blur, the explicit-sync wait: every array.
    assert(output->draw_count > 8 && output->blur_count == 1 && output->wait_count == 1);
    struct vela_pass *capture = vela_renderer_begin_pass(f->renderer, f->capture);
    assert(capture && capture != output);
    vela_pass_signal_on_done(capture, &f->done.base, (uint64_t)number + 1);
    draw_scene(f, capture, 640, 480);
    struct vela_pass_result result;
    if (number % 2) {
        assert(vela_pass_submit(capture, &result));
        assert(vela_pass_submit(output, &result));
    } else {
        assert(vela_pass_submit(output, &result));
        assert(vela_pass_submit(capture, &result));
    }
    // Nothing a pass held survives it.
    assert(f->output->n_locks == 1 && f->capture->n_locks == 1);
    assert(f->acquire.refs == 1 && f->done.refs == 1);
    assert(wl_list_empty(&f->renderer->passes_open));
}

static void steady_frames_allocate_nothing(void)
{
    struct fixture f;
    fixture_init(&f);
    for (int i = 0; i < WARM_FRAMES; ++i) {
        frame(&f, i);
    }
    struct vela_alloc_count before = vela_alloc_count_get();
    for (int i = 0; i < FRAMES; ++i) {
        frame(&f, WARM_FRAMES + i);
    }
    struct vela_alloc_count after = vela_alloc_count_get();
    printf("frame path: %llu allocation(s) and %llu grow check(s) in %d frames of two passes\n",
        (unsigned long long)(after.allocations - before.allocations),
        (unsigned long long)(after.checks - before.checks), FRAMES);
    fflush(stdout);
    assert(after.allocations == before.allocations);
    assert(after.checks > before.checks); // the counter does see the frame's calls
    // Both passes are kept for the next frame.
    assert(f.renderer->passes_free_count == 2);
    fixture_finish(&f);
}

static void check_scissor(const struct draw *piece, int x, int y, uint32_t width, uint32_t height)
{
    assert(piece->scissor.offset.x == x && piece->scissor.offset.y == y);
    assert(piece->scissor.extent.width == width && piece->scissor.extent.height == height);
}

static void clips_respect_target_and_quad(void)
{
    struct fixture f;
    fixture_init(&f);
    struct vela_pass *pass = vela_renderer_begin_pass(f.renderer, f.capture); // 640 x 480
    const struct wlr_render_color gray = { 0.5f, 0.5f, 0.5f, 1.0f };
    const struct wlr_box over = { 620, -10, INT32_MAX, 500 };
    vela_pass_add_rect(pass, &over, &gray, NULL, false, NULL, 0.0f);
    assert(pass->draw_count == 1);
    check_scissor(&pass->draws[0], 620, 0, 20, 480);

    // An empty clip skips all pieces but keeps the texture's acquire wait.
    struct vela_region clip;
    vela_region_init(&clip);
    struct vela_wlr_damage tmp;
    assert(vela_wlr_damage_init(&tmp, &clip, 640, 480));
    struct wlr_render_texture_options texture = {
        .texture = &f.imported->base,
        .dst_box = { -5, 4, 635, 500 },
        .clip = &tmp.region,
        .wait_timeline = &f.acquire.base,
        .wait_point = 7,
    };
    wlr_pass_add_texture(vela_pass_wlr(pass), &texture);
    assert(pass->draw_count == 1 && pass->wait_count == 1 && f.acquire.refs == 2);
    vela_wlr_damage_finish(&tmp);

    assert(vela_region_union_rect(&clip, &clip, -20, -20, 50, 40));
    assert(vela_region_union_rect(&clip, &clip, 615, -20, 100, 40));
    assert(vela_region_union_rect(&clip, &clip, 10, 500, 300, 10));
    assert(vela_wlr_damage_init(&tmp, &clip, 640, 480));
    wlr_pass_add_texture(vela_pass_wlr(pass), &texture);
    assert(pass->draw_count == 3 && pass->wait_count == 1);
    check_scissor(&pass->draws[1], 0, 4, 30, 16);
    check_scissor(&pass->draws[2], 615, 4, 15, 16);
    const struct wlr_render_rect_options rect = { .color = gray, .clip = &tmp.region };
    wlr_pass_add_rect(vela_pass_wlr(pass), &rect);
    assert(pass->draw_count == 5);
    check_scissor(&pass->draws[3], 0, 0, 30, 20);
    check_scissor(&pass->draws[4], 615, 0, 25, 20);
    vela_wlr_damage_finish(&tmp);
    vela_region_fini(&clip);

    // The extra piece at x=800 splits the damage into bands. It falls
    // outside this target, so the two matching spans need one draw each.
    vela_region_init_rect(&clip, 5, 0, 20, 40);
    assert(vela_region_union_rect(&clip, &clip, 30, 0, 20, 40));
    assert(vela_region_union_rect(&clip, &clip, 800, 10, 10, 20));
    const struct wlr_box quad = { 10, 4, 850, 32 };
    vela_pass_add_rect(pass, &quad, &gray, &clip, false, NULL, 0.0f);
    assert(pass->draw_count == 7);
    check_scissor(&pass->draws[5], 10, 4, 15, 32);
    check_scissor(&pass->draws[6], 30, 4, 20, 32);
    vela_region_fini(&clip);
    assert(vela_pass_submit(pass, NULL));
    fixture_finish(&f);
}

static void lost_clip_releases_the_pass(void)
{
    struct fixture f;
    fixture_init(&f);
    struct vela_pass *pass = vela_renderer_begin_pass(f.renderer, f.output);
    vela_pass_signal_on_done(pass, &f.done.base, 1);
    draw_scene(&f, pass, 1920, 1080);
    struct vela_region broken;
    vela_region_init(&broken);
    assert(!vela_region_set_size(&broken, -1));
    const struct wlr_box all = { 0, 0, 1920, 1080 };
    const struct wlr_render_color gray = { 0.5f, 0.5f, 0.5f, 1.0f };
    unsigned long failures = vela_region_failures;
    vela_pass_add_rect(pass, &all, &gray, &broken, false, NULL, 0.0f);
    vela_region_fini(&broken);
    assert(!vela_pass_submit(pass, NULL));
    assert(vela_region_failures == failures + 1);
    assert(f.output->n_locks == 1 && f.acquire.refs == 1 && f.done.refs == 1);
    frame(&f, 0); // A later frame can reuse this pass.
    fixture_finish(&f);
}

// A pass ended by a lost device is never recorded, and still goes back to the
// list with what it held dropped. The renderer then frees it once.
static void lost_device_releases_the_pass(void)
{
    struct fixture f;
    fixture_init(&f);
    frame(&f, 0);
    struct vela_pass *pass = vela_renderer_begin_pass(f.renderer, f.output);
    vela_pass_signal_on_done(pass, &f.done.base, 1);
    draw_scene(&f, pass, 1920, 1080);
    assert(f.output->n_locks == 2 && f.acquire.refs == 2 && f.done.refs == 2);
    f.vk.loss.lost = true;
    assert(!vela_pass_submit(pass, NULL));
    assert(f.output->n_locks == 1 && f.acquire.refs == 1 && f.done.refs == 1);
    assert(wl_list_empty(&f.renderer->passes_open) && f.renderer->passes_free_count == 2);
    // No new pass on a lost device.
    assert(!vela_renderer_begin_pass(f.renderer, f.output));
    fixture_finish(&f);
}

// Six passes open at once: the list keeps VELA_PASS_FREE_MAX of them.
static void free_list_is_capped(void)
{
    struct fixture f;
    fixture_init(&f);
    struct vela_pass *passes[VELA_PASS_FREE_MAX + 2];
    for (int i = 0; i < VELA_PASS_FREE_MAX + 2; ++i) {
        passes[i] = vela_renderer_begin_pass(f.renderer, i % 2 ? f.capture : f.output);
        draw_scene(&f, passes[i], 640, 480);
    }
    assert(f.output->n_locks == 1 + (VELA_PASS_FREE_MAX + 3) / 2);
    for (int i = 0; i < VELA_PASS_FREE_MAX + 2; ++i) {
        assert(vela_pass_submit(passes[i], NULL));
    }
    assert(f.renderer->passes_free_count == VELA_PASS_FREE_MAX);
    assert(wl_list_length(&f.renderer->passes_free) == VELA_PASS_FREE_MAX);
    assert(f.output->n_locks == 1 && f.capture->n_locks == 1 && f.acquire.refs == 1);
    fixture_finish(&f);
}

// One drawing of 6000 clip pieces grows draws past VELA_PASS_KEEP_BYTES: the
// pass gives that array back when it ends, and the next ordinary drawing
// grows a small one again.
static void huge_drawing_is_not_kept(void)
{
    struct fixture f;
    fixture_init(&f);
    struct vela_region pieces;
    vela_region_init(&pieces);
    struct vela_rect *rects = vela_region_set_size(&pieces, 6000);
    assert(rects);
    for (int y = 0; y < 60; ++y) {
        for (int x = 0; x < 100; ++x) {
            rects[y * 100 + x] = (struct vela_rect) { x * 16, y * 16, x * 16 + 8, y * 16 + 8 };
        }
    }
    vela_region_update_extents(&pieces);
    assert(vela_region_n_rects(&pieces) == 6000);
    struct vela_pass *pass = vela_renderer_begin_pass(f.renderer, f.output);
    const struct wlr_box all = { 0, 0, 1920, 1080 };
    const struct wlr_render_color gray = { 0.5f, 0.5f, 0.5f, 1.0f };
    vela_pass_add_rect(pass, &all, &gray, &pieces, false, NULL, 0.0f);
    assert(pass->draw_count == 6000);
    assert((size_t)pass->draw_capacity * sizeof(*pass->draws) > VELA_PASS_KEEP_BYTES);
    assert(vela_pass_submit(pass, NULL));
    assert(f.renderer->passes_free_count == 1);
    assert(!pass->draws && pass->draw_capacity == 0); // the same object, kept
    frame(&f, 0);
    assert(pass->draws && (size_t)pass->draw_capacity * sizeof(*pass->draws) <= VELA_PASS_KEEP_BYTES);
    vela_region_fini(&pieces);
    fixture_finish(&f);
}

// The renderer destroyed with two passes kept and one still open: all three
// are freed once, and the open one's lock and references are dropped.
static void destroy_frees_every_pass_once(void)
{
    struct fixture f;
    fixture_init(&f);
    frame(&f, 0);
    struct vela_pass *open = vela_renderer_begin_pass(f.renderer, f.output);
    vela_pass_signal_on_done(open, &f.done.base, 1);
    draw_scene(&f, open, 1920, 1080);
    assert(f.renderer->passes_free_count == 1 && f.output->n_locks == 2 && f.done.refs == 2);
    vela_renderer_destroy_passes(f.renderer);
    assert(wl_list_empty(&f.renderer->passes_open) && wl_list_empty(&f.renderer->passes_free));
    assert(f.renderer->passes_free_count == 0);
    assert(f.output->n_locks == 1 && f.acquire.refs == 1 && f.done.refs == 1);
    // destroy() calls it again: nothing is left to free twice.
    fixture_finish(&f);
}

static VKAPI_ATTR VkResult VKAPI_CALL stub_get_calibrated_timestamps(VkDevice device, uint32_t count,
    const VkCalibratedTimestampInfoKHR *infos, uint64_t *timestamps, uint64_t *max_deviation)
{
    (void)device;
    (void)infos;
    if (calibrated_timestamps_result != VK_SUCCESS) {
        return calibrated_timestamps_result;
    }
    for (uint32_t i = 0; i < count; ++i) {
        timestamps[i] = 1000;
    }
    *max_deviation = 0;
    return VK_SUCCESS;
}

static void blur_growth_updates_earlier_draw_scale_and_survives_oom(void)
{
    struct fixture f;
    fixture_init(&f);
    struct vela_pass *pass = vela_renderer_begin_pass(f.renderer, f.output);
    assert(pass);
    const struct wlr_render_color tint = { 0.1f, 0.1f, 0.1f, 0.5f };
    // Small blur first (taskbar), then larger blur (Start menu) in the same pass.
    struct vela_texture_draw small_panel = {
        .texture = &f.shm->base,
        .dst = { 0, 1032, 600, 48 },
        .alpha = 0.9f,
        .blend = true,
    };
    struct vela_region r1;
    vela_region_init_rect(&r1, 0, 1032, 600, 48);
    vela_pass_add_blur(pass, &small_panel, &r1, 2.0f, &tint, 1.25f, false);
    vela_region_fini(&r1);

    struct vela_texture_draw big_panel = {
        .texture = &f.shm->base,
        .dst = { 0, 200, 1200, 800 },
        .alpha = 0.9f,
        .blend = true,
    };
    struct vela_region r2;
    vela_region_init_rect(&r2, 0, 200, 1200, 800);
    vela_pass_add_blur(pass, &big_panel, &r2, 2.0f, &tint, 1.25f, false);
    vela_region_fini(&r2);

    blur_mix_push_count = 0;
    assert(vela_pass_submit(pass, NULL));
    assert(blur_mix_push_count == 2);
    const float expected_sx = 0.5f / (float)f.renderer->blur[0].width;
    const float expected_sy = 0.5f / (float)f.renderer->blur[0].height;
    assert(last_blur_mix_pushes[0].shape[2] == expected_sx);
    assert(last_blur_mix_pushes[0].shape[3] == expected_sy);
    assert(last_blur_mix_pushes[1].shape[2] == expected_sx);
    assert(last_blur_mix_pushes[1].shape[3] == expected_sy);

    // OOM while growing blur[0] must keep the previous image intact for earlier draws.
    VkImage prev_img = f.renderer->blur[0].image;
    assert(prev_img != VK_NULL_HANDLE);
    fail_create_image = true;
    assert(!vela_renderer_prepare_blur(f.renderer, 4000, 4000));
    fail_create_image = false;
    assert(f.renderer->blur[0].image == prev_img);
    assert(f.renderer->blur[0].view != VK_NULL_HANDLE);
    fixture_finish(&f);
}

static void uncalibrated_timestamps_report_relative_duration(void)
{
    struct fixture f;
    fixture_init(&f);
    f.vk.get_calibrated_timestamps = stub_get_calibrated_timestamps;
    f.vk.timestamp_period = 10.0f;
    f.vk.timestamp_mask = UINT64_MAX;
    calibrated_timestamps_result = VK_ERROR_UNKNOWN;
    f.renderer->timing[0] = 1;
    completed_point = 1;
    struct vela_gpu_timing timing = { .absolute = true };
    assert(vela_renderer_read_timing(f.renderer, 0, 1, &timing));
    assert(!timing.absolute && timing.start_ns == 0 && timing.end_ns == 1500);
    calibrated_timestamps_result = VK_SUCCESS;
    fixture_finish(&f);
}

// A writable swapchain buffer with different row padding from the Vulkan
// image. Check the end of every access, including rejected layouts.
struct mapped_buffer {
    struct wlr_buffer base;
    uint8_t data[5 * 36];
    uint32_t format;
    size_t stride;
    int writes;
    bool busy, refuse;
};

static void mapped_destroy(struct wlr_buffer *buffer)
{
    struct mapped_buffer *mapped = wl_container_of(buffer, mapped, base);
    assert(!mapped->busy);
}

static bool mapped_begin(struct wlr_buffer *buffer, uint32_t flags, void **data, uint32_t *format, size_t *stride)
{
    struct mapped_buffer *mapped = wl_container_of(buffer, mapped, base);
    assert(!mapped->busy && (flags == WLR_BUFFER_DATA_PTR_ACCESS_WRITE || flags == WLR_BUFFER_DATA_PTR_ACCESS_READ));
    if (mapped->refuse) return false;
    mapped->busy = true;
    *data = mapped->data;
    *format = mapped->format;
    *stride = mapped->stride;
    return true;
}

static void mapped_end(struct wlr_buffer *buffer)
{
    struct mapped_buffer *mapped = wl_container_of(buffer, mapped, base);
    assert(mapped->busy);
    mapped->busy = false;
    ++mapped->writes;
}

static const struct wlr_buffer_impl mapped_impl = {
    .destroy = mapped_destroy,
    .begin_data_ptr_access = mapped_begin,
    .end_data_ptr_access = mapped_end,
};

static bool mapped_pass(struct fixture *f, struct mapped_buffer *buffer, const struct vela_region *damage)
{
    struct vela_pass *pass = vela_renderer_begin_pass(f->renderer, &buffer->base);
    assert(pass && pass->target->pixels == linear_memory + 32 && pass->target->stride == 128);
    assert(pass->target->sampleable && pass->target->dmabuf_fd == -1);
    if (damage) vela_pass_set_damage(pass, damage);
    struct vela_pass_result result;
    bool ok = vela_pass_submit(pass, &result);
    assert(ok == (result.point > 0) && !buffer->busy && !buffer->base.n_locks);
    return ok;
}

// wlroots reads a cursor or legacy screencopy texture immediately, even
// when another client's upload has exhausted this frame's staging budget.
static void mapped_screencopy(struct fixture *f, struct mapped_buffer *buffer)
{
    f->vk.shm_formats[0] = DRM_FORMAT_XRGB8888;
    f->vk.shm_max_extent[0] = (struct vela_extent) { 7, 5 };
    f->vk.shm_format_count = 1;
    struct wl_list pending;
    wl_list_insert(&f->renderer->uploads, &pending);
    struct wlr_texture *wlr = vela_texture_create(f->renderer, &buffer->base);
    wl_list_remove(&pending);
    assert(wlr && !vela_texture_shown(wlr) && buffer->base.n_locks == 1);
    uint8_t bytes[3 * 20];
    memset(bytes, 0x55, sizeof(bytes));
    const struct wlr_texture_read_pixels_options options = {
        .format = DRM_FORMAT_ARGB8888,
        .src_box = { 2, 1, 3, 2 },
        .dst_x = 1,
        .dst_y = 1,
        .stride = 20,
        .data = bytes,
    };
    const struct wlr_texture_read_pixels_options short_row = {
        .format = DRM_FORMAT_ARGB8888,
        .stride = 11,
        .data = bytes,
        .src_box = { 2, 1, 3, 2 },
    };
    assert(!read_pixels(wlr, &short_row));
    const struct wlr_texture_read_pixels_options outside = {
        .format = DRM_FORMAT_ARGB8888,
        .stride = 20,
        .data = bytes,
        .src_box = { 6, 1, 3, 2 },
    };
    assert(!read_pixels(wlr, &outside));
    assert(wlr_texture_read_pixels(wlr, &options));
    for (int i = 0; i < 60; ++i) {
        int row = i / 20, x = i % 20;
        bool pixel = row > 0 && x >= 4 && x < 16;
        assert(bytes[i] == (!pixel ? 0x55 : x % 4 == 3 ? 0xff : 10 + row));
    }
    wlr_texture_destroy(wlr);
    assert(!buffer->base.n_locks && wl_list_empty(&f->renderer->uploads));
}

// Clip a partially off-screen 1:1 image around a second opaque draw.
// A crop, transform, filter or alpha operation always needs the shader.
static void mapped_copies(struct fixture *f, struct mapped_buffer *buffer, const struct vela_region *clip)
{
    const struct vela_pixel_format *argb = f->shm->format;
    const struct vela_pixel_format *xrgb = vela_pixel_format_from_drm(DRM_FORMAT_XRGB8888);
    VkImageUsageFlags usage = f->vk.linear_usage;
    for (int i = 0; i < 10; ++i) {
        struct vela_pass *pass = vela_renderer_begin_pass(f->renderer, &buffer->base);
        assert(pass);
        struct vela_texture_draw input = {
            .texture = &f->shm->base,
            .dst = { -30, -40, 400, 300 },
            .alpha = 1.0f,
            .blend = true,
        };
        f->shm->format = i == 1 ? argb : xrgb;
        if (i == 2) input.linear = true;
        if (i == 3) input.alpha = 0.9f;
        if (i == 4) input.dst.height++;
        if (i == 5) input.src = (struct wlr_fbox) { 0.25, 0, 400, 300 };
        if (i == 6) input.transform = WL_OUTPUT_TRANSFORM_FLIPPED;
        if (i == 7) {
            input.shape_rect = (struct wlr_box) { 0, 0, 7, 5 };
            input.shape_radius = 4;
        }
        if (i == 8) f->vk.linear_usage &= ~VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        vela_pass_add_texture(pass, &input);
        if (!i) {
            input.clip = clip;
            vela_pass_add_texture(pass, &input);
        }
        if (i == 9) vela_pass_set_color_filter(pass, (const float[9]) { 1, 0, 0, 0, 1, 0, 0, 0, 1 });
        direct_copies = 0;
        assert(vela_pass_submit(pass, NULL));
        assert(direct_copies == (i ? 0 : 2));
        f->vk.linear_usage = usage;
    }
    f->shm->format = argb;
}

static void capture_result(void *data, bool ok)
{
    int *result = data;
    assert(!*result);
    *result = ok ? 1 : -1;
}

// Two readers hold the same completed output. Cancelling one must leave
// the other's source and timer intact. The padded destination needs opaque
// alpha even when a direct image copy can bypass the texture view.
static void mapped_readback(struct vela_renderer *renderer, struct mapped_buffer *buffer)
{
    struct wl_event_loop *loop = wl_event_loop_create();
    assert(loop);
    struct mapped_buffer dst = { .format = DRM_FORMAT_ABGR8888, .stride = 36 };
    wlr_buffer_init(&dst.base, &mapped_impl, 7, 5);
    memset(dst.data, 0x55, sizeof(dst.data));
    int result = 0;
    assert(!vela_renderer_readback(renderer, loop, &buffer->base, &dst.base, capture_result, &result));
    assert(!buffer->base.n_locks && !dst.base.n_locks && !renderer->readback_timer);
    dst.format = DRM_FORMAT_ARGB8888;
    struct vela_readback *first =
        vela_renderer_readback(renderer, loop, &buffer->base, &dst.base, capture_result, &result);
    assert(first && vela_renderer_readback(renderer, loop, &buffer->base, &dst.base, capture_result, &result));
    assert(buffer->base.n_locks == 2 && dst.base.n_locks == 2);
    vela_readback_cancel(first);
    assert(!result && buffer->base.n_locks == 1 && dst.base.n_locks == 1);
    for (int i = 0; i < 10 && !result; ++i) wl_event_loop_dispatch(loop, 100);
    assert(result == 1 && !buffer->base.n_locks && !dst.base.n_locks);
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 36; ++x) {
            assert(dst.data[36 * y + x] == (x >= 28 ? 0x55 : x % 4 == 3 ? 0xff : 10 + y));
        }
    }

    // A client changing the row layout after the request must fail cleanly.
    result = 0;
    assert(vela_renderer_readback(renderer, loop, &buffer->base, &dst.base, capture_result, &result));
    dst.stride = 28;
    for (int i = 0; i < 10 && !result; ++i) wl_event_loop_dispatch(loop, 100);
    assert(result == -1 && !buffer->base.n_locks && !dst.base.n_locks);
    struct vela_readback_stats stats = vela_renderer_readback_stats(renderer);
    assert(stats.completed == 1 && stats.cancelled == 1 && stats.failed == 1);
    assert(!stats.pending && !stats.submitted && !stats.bytes && !renderer->readback_timer);
    wlr_buffer_drop(&dst.base);
    wl_event_loop_destroy(loop);
}

// A failed hardware import must not register an addon or switch a live
// renderer to the CPU path. The next valid DMA-BUF still imports normally.
static void hardware_targets(void)
{
    struct fixture f;
    fixture_init(&f);
    struct mapped_buffer shm = { .format = DRM_FORMAT_XRGB8888, .stride = 36 };
    wlr_buffer_init(&shm.base, &mapped_impl, 7, 5);
    int baseline = open_handles;
    assert(get_texture_formats(&f.renderer->base, WLR_BUFFER_CAP_DMABUF) == &f.vk.texture_formats);
    assert(!vela_renderer_validate_target(f.renderer, &shm.base));
    wlr_drm_format_set_finish(&f.vk.render_formats);
    assert(!vela_renderer_validate_target(f.renderer, f.output));
    assert(wlr_drm_format_set_add(&f.vk.render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    fail_import = true;
    assert(!vela_renderer_validate_target(f.renderer, f.output));
    fail_import = false;
    assert(open_handles == baseline && wl_list_empty(&f.renderer->targets));
    assert(vela_renderer_validate_target(f.renderer, f.output));
    const struct vela_target *target = vela_renderer_find_target(f.renderer, f.output);
    assert(target && !target->pixels && target->dmabuf_fd >= 0);
    wlr_buffer_drop(&shm.base);
    fixture_finish(&f);
}

static void mapped_targets(void)
{
    completed_point = 0;
    struct fixture f;
    fixture_init(&f);
    f.vk.lavapipe = true;
    assert(!get_texture_formats(&f.renderer->base, WLR_BUFFER_CAP_DMABUF));
    assert(get_texture_formats(&f.renderer->base, WLR_BUFFER_CAP_DATA_PTR) == &f.renderer->shm_formats);
    f.vk.linear_max = (struct vela_extent) { 7, 5 };
    f.vk.linear_usage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    struct mapped_buffer buffer = { .format = DRM_FORMAT_XRGB8888, .stride = 36 };
    wlr_buffer_init(&buffer.base, &mapped_impl, 7, 5);
    int baseline = open_handles;
    assert(!vela_renderer_target(f.renderer, f.output)); // exceeds linear capabilities
    fail_create_image = true;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    fail_create_image = false;
    image_memory_types = 0;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    image_memory_types = 1;
    fail_allocation = true;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    fail_allocation = false;
    fail_binding = true;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    fail_binding = false;
    linear_layout.offset = 4096;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    linear_layout.offset = 32;
    linear_layout.rowPitch = UINT64_MAX;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    linear_layout.rowPitch = 128;
    map_result = VK_ERROR_MEMORY_MAP_FAILED;
    assert(!vela_renderer_target(f.renderer, &buffer.base));
    assert(open_handles == baseline && wl_list_empty(&f.renderer->targets));
    map_result = VK_SUCCESS;

    struct vela_region damage;
    vela_region_init_rect(&damage, 2, 1, 3, 2);
    memset(buffer.data, 0x55, sizeof(buffer.data));
    memset(linear_memory, 0, sizeof(linear_memory));
    for (int y = 0; y < 5; ++y) memset(linear_memory + 32 + y * 128, 10 + y, 28);
    // A refused first copy leaves the completed image intact. Its layout
    // is GENERAL and the retry must load it, even for a small update.
    buffer.refuse = true;
    assert(!mapped_pass(&f, &buffer, &damage));
    const struct vela_target *target = vela_renderer_find_target(f.renderer, &buffer.base);
    assert(target && target->initialized && target->drm_format == DRM_FORMAT_INVALID);
    assert(!readable_target(f.renderer, &buffer.base));
    assert(!buffer.writes && buffer.data[0] == 0x55);
    buffer.refuse = false;
    // The first successful copy writes the whole image. Then only three
    // pixels of two rows change, though our stub writes every mapped byte.
    assert(mapped_pass(&f, &buffer, &damage));
    struct vela_region empty;
    vela_region_init(&empty);
    assert(mapped_pass(&f, &buffer, &empty));
    assert(buffer.writes == 1 && readable_target(f.renderer, &buffer.base) == target);
    vela_region_fini(&empty);
    mapped_screencopy(&f, &buffer);
    mapped_readback(f.renderer, &buffer);
    mapped_copies(&f, &buffer, &damage);
    memset(linear_memory, 0x99, sizeof(linear_memory));
    assert(mapped_pass(&f, &buffer, &damage));
    for (int y = 0; y < 5; ++y) {
        for (int x = 0; x < 36; ++x) {
            bool changed = y >= 1 && y < 3 && x >= 8 && x < 20;
            assert(buffer.data[y * 36 + x] == (x >= 28 ? 0x55 : changed ? 0x99 : 10 + y));
        }
    }
    // A reused pass must not retain an earlier caller's borrowed damage.
    assert(mapped_pass(&f, &buffer, NULL));
    assert(buffer.data[0] == 0x99 && buffer.data[171] == 0x99);
    struct vela_alloc_count before = vela_alloc_count_get();
    for (int i = 0; i < FRAMES; ++i) assert(mapped_pass(&f, &buffer, &damage));
    assert(vela_alloc_count_get().allocations == before.allocations);
    vela_region_fini(&damage);
    vela_region_init_rect(&damage, 6, 4, 2, 1);
    assert(!mapped_pass(&f, &buffer, &damage)); // out of bounds
    vela_region_fini(&damage);
    buffer.format = DRM_FORMAT_RGB565;
    assert(!mapped_pass(&f, &buffer, NULL));
    buffer.format = DRM_FORMAT_ARGB8888;
    buffer.stride = 27;
    assert(!mapped_pass(&f, &buffer, NULL));
    buffer.stride = 36;
    buffer.refuse = true;
    assert(!mapped_pass(&f, &buffer, NULL));
    buffer.refuse = false;
    // The failed passes have advanced the image but not the destination.
    // The next small update must also repair the missed pixels.
    memset(linear_memory, 0x66, sizeof(linear_memory));
    vela_region_init_rect(&damage, 2, 1, 1, 1);
    assert(mapped_pass(&f, &buffer, &damage));
    assert(buffer.data[0] == 0x66 && buffer.data[171] == 0x66);
    vela_region_fini(&damage);

    // No destination access when completion cannot be proved.
    int writes = buffer.writes;
    wait_result = VK_ERROR_DEVICE_LOST;
    assert(!mapped_pass(&f, &buffer, NULL));
    assert(f.vk.loss.lost && buffer.writes == writes);
    wait_result = VK_SUCCESS;
    wlr_buffer_drop(&buffer.base);
    fixture_finish(&f);
}

// At an output pixel center the blur shader reads two adjacent texels
// per axis, clamped to the image. Both must be in the final upsample.
static void blur_texels(int first, int end, int origin, int size, int offset, int count)
{
    assert(offset >= 0 && count > 0 && offset + count <= size);
    for (int p = first; p < end; ++p) {
        double texel = (p + 0.5 - origin) / 2.0 - 0.5;
        int left = (int)floor(texel);
        assert(vela_max(0, left) >= offset && vela_min(size - 1, left + 1) < offset + count);
    }
}

static void blur_clips(void)
{
    const struct wlr_box output = { 0, 0, 537, 504 };
    struct vela_target target = { .width = 537, .height = 504 };
    const struct wlr_box panels[] = {
        { 0, 0, 1, 2 },
        { 0, 455, 537, 49 },
        { 14, 158, 480, 200 },
        { 201, 202, 97, 88 },
        { 505, 5, 32, 499 },
    };
    for (unsigned i = 0; i < sizeof(panels) / sizeof(*panels); ++i) {
        const struct wlr_box p = panels[i];
        // Exercise both odd and even filter margins, including fractional strengths.
        for (int step = 5; step <= 80; ++step) {
            struct blur_op op = { .strength = (float)step / 20.0f };
            int pad = vela_blur_reach(op.strength);
            struct wlr_box zone = { p.x - pad, p.y - pad, p.width + 2 * pad, p.height + 2 * pad };
            assert(wlr_box_intersection(&op.source, &zone, &output));
            for (int extra = 0; extra <= 1; ++extra) {
                int w = (op.source.width + 1) / 2 + extra;
                int h = (op.source.height + 1) / 2 + extra;
                VkExtent2D extent = { (uint32_t)w, (uint32_t)h };
                target.pixels = NULL;
                VkRect2D full = final_blur_clip(&target, &op, extent);
                assert(!full.offset.x && !full.offset.y && full.extent.width == extent.width
                    && full.extent.height == extent.height);
                target.pixels = linear_memory;
                VkRect2D clip = final_blur_clip(&target, &op, extent);
                blur_texels(p.x, p.x + p.width, op.source.x, w, clip.offset.x, (int)clip.extent.width);
                blur_texels(p.y, p.y + p.height, op.source.y, h, clip.offset.y, (int)clip.extent.height);
                if (op.source.x > 0) assert(clip.offset.x > 0);
                if (op.source.y > 0) assert(clip.offset.y > 0);
            }
        }
    }
}

static void covered_draws(void)
{
    // Every visible pixel must be shaded exactly once for all combinations
    // of partial overlap, full cover, touching edges and disjoint boxes.
    const VkRect2D whole = { { 1, 2 }, { 7, 5 } };
    for (int x = 0; x <= 8; ++x) {
        for (int y = 0; y <= 7; ++y) {
            for (int size = 0; size <= 9; ++size) {
                struct wlr_box cover = { x, y, size, size };
                VkRect2D parts[4];
                int count = uncovered_scissors(&whole, &cover, parts);
                assert(count >= 0 && count <= 4);
                unsigned visits[7][8] = { 0 };
                for (int i = 0; i < count; ++i) {
                    VkRect2D p = parts[i];
                    int x2 = p.offset.x + (int)p.extent.width, y2 = p.offset.y + (int)p.extent.height;
                    assert(p.offset.x >= 1 && x2 <= 8 && p.offset.y >= 2 && y2 <= 7);
                    assert(p.extent.width > 0 && p.extent.height > 0);
                    for (int row = p.offset.y; row < y2; ++row) {
                        for (int col = p.offset.x; col < x2; ++col) ++visits[row][col];
                    }
                }
                for (int row = 2; row < 7; ++row) {
                    for (int col = 1; col < 8; ++col) {
                        bool visible = row < y || row >= y + size || col < x || col >= x + size;
                        assert(visits[row][col] == (unsigned)visible);
                    }
                }
            }
        }
    }

    struct vela_target target = { .width = 80, .height = 60, .pixels = linear_memory };
    struct vela_texture texture = {
        .base = { .impl = &texture_impl, .width = 50, .height = 40 },
        .format = vela_pixel_format_from_drm(DRM_FORMAT_XRGB8888),
        .view = HANDLE(VkImageView),
        .uploaded = true,
    };
    struct vela_texture_draw input = {
        .texture = &texture.base,
        .dst = { 10, 5, 50, 40 },
        .shape_rect = { 10, 5, 50, 40 },
        .shape_radius = 4.5f,
        .alpha = 1.0f,
        .blend = true,
    };
    struct vela_pass pass = { .target = &target };
    const struct draw rect = { .kind = VELA_PIPELINE_RECT, .blur_op = -1 };
    const struct draw blur = { .kind = VELA_PIPELINE_BLUR_MIX, .blur_op = 0 };
    add_draw(&pass, &rect, &input.dst, NULL);
    add_draw(&pass, &blur, &input.dst, NULL);
    add_draw(&pass, &rect, &input.dst, NULL);
    vela_pass_add_texture(&pass, &input);
    assert(pass.draw_count == 8);
    for (int i = 3; i < 8; ++i) {
        const struct draw *draw = &pass.draws[i];
        assert(draw->blend == (i != 7) && !!(draw->push.flags & 2u) == draw->blend);
        assert(draw->push.dst[0] == 10 && draw->push.dst[1] == 5);
        assert(draw->push.dst[2] == 50 && draw->push.dst[3] == 40);
        assert(draw->push.uv_x[0] == 1.0f && draw->push.uv_y[1] == 1.0f);
    }
    find_coverage(&pass);
    assert(wlr_box_empty(&pass.covered[0]) && wlr_box_empty(&pass.covered[1]));
    assert(pass.covered[2].x == 13 && pass.covered[2].y == 8);
    assert(pass.covered[2].width == 44 && pass.covered[2].height == 34);
    assert(wlr_box_empty(&pass.covered[7]));

    // Check the nearest pixel center to a rounded corner against the
    // antialiasing edge in shape.glsl. Larger radii clamp to half the height.
    for (int step = 1; step <= 256; ++step) {
        pass.draw_count = 3;
        input.shape_radius = (float)step / 8.0f;
        vela_pass_add_texture(&pass, &input);
        assert(pass.draw_count == 8 && !pass.draws[7].blend);
        struct wlr_box inner = scissor_box(&pass.draws[7].scissor);
        double r = fmin(input.shape_radius, 0.5 * input.shape_rect.height);
        double x = inner.x - input.shape_rect.x + 0.5;
        double y = inner.y - input.shape_rect.y + 0.5;
        if (x < r || y < r) assert(hypot(fmax(0, r - x), fmax(0, r - y)) <= r - 0.5);
    }

    // No split on the hardware path or if opacity is uncertain.
    for (int i = 0; i < 5; ++i) {
        pass.draw_count = 3;
        target.pixels = i == 0 ? NULL : linear_memory;
        input.alpha = i == 1 ? 0.9f : 1.0f;
        input.linear = i == 2;
        input.shape_radius = i == 3 ? 100.0f : 4.5f;
        if (i == 4) texture.format = vela_pixel_format_from_drm(DRM_FORMAT_ARGB8888);
        vela_pass_add_texture(&pass, &input);
        assert(pass.draw_count == 4 && pass.draws[3].blend);
        find_coverage(&pass);
        assert(wlr_box_empty(&pass.covered[2]));
    }
    free(pass.draws);
    free(pass.covered);
}

int main(void)
{
    blur_clips();
    covered_draws();
    hardware_targets();
    mapped_targets();
    steady_frames_allocate_nothing();
    clips_respect_target_and_quad();
    lost_clip_releases_the_pass();
    lost_device_releases_the_pass();
    free_list_is_capped();
    huge_drawing_is_not_kept();
    destroy_frees_every_pass_once();
    blur_growth_updates_earlier_draw_scale_and_survives_oom();
    uncalibrated_timestamps_report_relative_duration();
    printf("frame path: all passed\n");
    return 0;
}
