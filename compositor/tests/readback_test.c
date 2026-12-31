// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the production private helpers with deterministic Vulkan failures,
// without a Vulkan device. Unrelated renderer sections are discarded at link.
#undef NDEBUG
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/eventfd.h>
#include "../src/render/renderer.c"
#include "../src/render/texture.c"

static VkResult bind_result, map_result;
static bool null_mapping;
static int maps, destroyed, freed, command_allocations;
static uint8_t mapping[256];
static VkDeviceSize buffer_size;
static uint64_t completed_point;
static int counter_polls, end_calls, submit_calls, wait_calls, semaphore_creates, pipeline_creates;
static int imported_fds, exported_fds, semaphore_destroys, last_exported_fd = -1;
static VkResult submit_result, wait_result, end_result, semaphore_result, counter_result, pipeline_result;
static VkResult fence_create_result, fence_export_result, semaphore_export_result;
static VkFence submitted_fence;
static int fence_creates, fence_destroys, fence_exports;
static bool already_signaled;

void _wlr_log(enum wlr_log_importance importance, const char *format, ...) {}

// Production VkResult policy uses a Wayland display; the unit fixture needs
// only the same first-loss state transition, not a server/event loop.
bool vela_vulkan_result(struct vela_vulkan *vk, VkResult result, const char *operation)
{
    vela_device_loss_mark(&vk->loss, (int32_t)result, operation);
    return result == VK_SUCCESS && !vela_vulkan_unusable(vk);
}

void vela_vulkan_abort(struct vela_vulkan *vk, const char *operation)
{
    vk->terminal_error = true;
}

// Sanitizer global metadata can retain renderer vtables. These unrelated
// entry points must never be reached by this device-free test.
struct vela_pass *vela_renderer_begin_pass(struct vela_renderer *renderer, struct wlr_buffer *buffer) { abort(); }
struct wlr_render_pass *vela_pass_wlr(struct vela_pass *pass) { abort(); }
void vela_pass_signal_on_done(struct vela_pass *pass, struct wlr_drm_syncobj_timeline *timeline, uint64_t point) { abort(); }
void vela_renderer_destroy_passes(struct vela_renderer *renderer) { abort(); }
bool vela_vulkan_import_dmabuf(struct vela_vulkan *vk, const struct wlr_dmabuf_attributes *dmabuf,
    VkFormat format, VkImageUsageFlags usage, VkImage *image, VkDeviceMemory *memory) { abort(); }

VKAPI_ATTR VkResult VKAPI_CALL vkCreateBuffer(VkDevice device, const VkBufferCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkBuffer *buffer)
{
    *buffer = (VkBuffer)(uintptr_t)1;
    buffer_size = info->size;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetBufferMemoryRequirements(VkDevice device, VkBuffer buffer,
    VkMemoryRequirements *requirements)
{
    *requirements = (VkMemoryRequirements) { .size = buffer_size, .alignment = 16, .memoryTypeBits = 1 };
}

uint32_t vela_vulkan_memory_type(const struct vela_vulkan *vk, uint32_t bits, VkMemoryPropertyFlags flags)
{
    return bits ? 0 : UINT32_MAX;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateMemory(VkDevice device, const VkMemoryAllocateInfo *info,
    const VkAllocationCallbacks *allocator, VkDeviceMemory *memory)
{
    *memory = (VkDeviceMemory)(uintptr_t)2;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceMemoryProperties(VkPhysicalDevice device,
    VkPhysicalDeviceMemoryProperties *properties)
{
    *properties = (VkPhysicalDeviceMemoryProperties) {
        .memoryTypeCount = 1,
        .memoryTypes = { { .propertyFlags = VK_MEMORY_PROPERTY_HOST_CACHED_BIT } },
    };
}

VKAPI_ATTR VkResult VKAPI_CALL vkBindBufferMemory(VkDevice device, VkBuffer buffer,
    VkDeviceMemory memory, VkDeviceSize offset)
{
    return bind_result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkMapMemory(VkDevice device, VkDeviceMemory memory, VkDeviceSize offset,
    VkDeviceSize size, VkMemoryMapFlags flags, void **data)
{
    ++maps;
    *data = null_mapping ? NULL : mapping;
    return map_result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyBuffer(VkDevice device, VkBuffer buffer, const VkAllocationCallbacks *allocator)
{
    ++destroyed;
}

VKAPI_ATTR void VKAPI_CALL vkFreeMemory(VkDevice device, VkDeviceMemory memory, const VkAllocationCallbacks *allocator)
{
    assert(destroyed > freed); // bound buffers must be destroyed before their memory
    ++freed;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetSemaphoreCounterValue(VkDevice device, VkSemaphore semaphore, uint64_t *value)
{
    ++counter_polls;
    *value = completed_point;
    return counter_result;
}

// Queue/timeline faults are injected at Vulkan entry points, not by faking
// loss *after* a successful GPU operation.
VKAPI_ATTR VkResult VKAPI_CALL vkEndCommandBuffer(VkCommandBuffer cmd)
{
    ++end_calls;
    return end_result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateSemaphore(VkDevice device, const VkSemaphoreCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkSemaphore *semaphore)
{
    ++semaphore_creates;
    *semaphore = semaphore_result == VK_SUCCESS ? (VkSemaphore)(uintptr_t)(42 + semaphore_creates) : VK_NULL_HANDLE;
    return semaphore_result;
}

VKAPI_ATTR void VKAPI_CALL vkDestroySemaphore(VkDevice device, VkSemaphore semaphore,
    const VkAllocationCallbacks *allocator)
{
    ++semaphore_destroys;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateFence(
    VkDevice device, const VkFenceCreateInfo *info, const VkAllocationCallbacks *allocator, VkFence *fence)
{
    const VkExportFenceCreateInfo *external = info->pNext;
    assert(!info->flags);
    if (external) {
        assert(external->sType == VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO);
        assert(external->handleTypes == VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT);
    } else {
        // The extra fence after a failed semaphore export also hits the OOM.
        assert(fence_create_result == VK_ERROR_OUT_OF_HOST_MEMORY);
    }
    if (fence_create_result == VK_SUCCESS) *fence = (VkFence)(uintptr_t)++fence_creates;
    return fence_create_result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetFenceStatus(VkDevice device, VkFence fence)
{
    abort(); // No pending local fence was created in this fixture.
}

VKAPI_ATTR void VKAPI_CALL vkDestroyFence(VkDevice device, VkFence fence, const VkAllocationCallbacks *allocator)
{
    if (fence) ++fence_destroys;
}

static VkResult VKAPI_PTR export_fence_fd(VkDevice device, const VkFenceGetFdInfoKHR *info, int *fd)
{
    assert(info->fence && info->fence == submitted_fence);
    assert(info->handleType == VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT);
    ++fence_exports;
    if (fence_export_result != VK_SUCCESS) return fence_export_result;
    *fd = already_signaled ? -1 : eventfd(0, EFD_CLOEXEC);
    assert(already_signaled || *fd >= 0);
    last_exported_fd = *fd;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateGraphicsPipelines(VkDevice device, VkPipelineCache cache,
    uint32_t count, const VkGraphicsPipelineCreateInfo *infos, const VkAllocationCallbacks *allocator,
    VkPipeline *pipelines)
{
    ++pipeline_creates;
    *pipelines = VK_NULL_HANDLE;
    return pipeline_result;
}

// Return a real descriptor, so a failure after export can be checked for leaks.
static VkResult VKAPI_PTR valid_export_fd(VkDevice device, const VkSemaphoreGetFdInfoKHR *info, int *fd)
{
    int ends[2];
    assert(pipe(ends) == 0);
    close(ends[1]);
    *fd = ends[0];
    last_exported_fd = *fd;
    ++exported_fds;
    return VK_SUCCESS;
}

static VkResult VKAPI_PTR fault_import_fd(VkDevice device, const VkImportSemaphoreFdInfoKHR *info)
{
    ++imported_fds;
    return VK_ERROR_DEVICE_LOST;
}

static VkResult VKAPI_PTR fault_export_fd(VkDevice device, const VkSemaphoreGetFdInfoKHR *info, int *fd)
{
    ++exported_fds;
    *fd = -1;
    return semaphore_export_result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkQueueSubmit2(VkQueue queue, uint32_t count,
    const VkSubmitInfo2 *submissions, VkFence fence)
{
    submitted_fence = fence;
    if (fence) {
        assert(count == 1 && submissions->signalSemaphoreInfoCount == 1);
        assert(submissions->pSignalSemaphoreInfos[0].value > 0); // Keep the timeline signal.
    }
    ++submit_calls;
    return submit_result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkWaitSemaphores(VkDevice device, const VkSemaphoreWaitInfo *info,
    uint64_t timeout)
{
    ++wait_calls;
    return wait_result;
}

VKAPI_ATTR VkResult VKAPI_CALL vkAllocateCommandBuffers(VkDevice device, const VkCommandBufferAllocateInfo *info,
    VkCommandBuffer *commands)
{
    ++command_allocations;
    return VK_ERROR_OUT_OF_HOST_MEMORY;
}

static void staging_failures(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk };
    for (int failure = 0; failure < 4; ++failure) {
        maps = destroyed = freed = 0;
        bind_result = failure == 0 ? VK_ERROR_OUT_OF_DEVICE_MEMORY : VK_SUCCESS;
        map_result = failure == 1 ? VK_ERROR_MEMORY_MAP_FAILED : VK_SUCCESS;
        null_mapping = failure == 2;
        struct staging_chunk *chunk = new_staging_chunk(&renderer, sizeof(mapping), true);
        if (failure < 3) {
            assert(!chunk && renderer.staging_count == 0);
            assert(destroyed == 1 && freed == 1);
            assert(maps == (failure == 0 ? 0 : 1));
        } else {
            assert(chunk && chunk->data == mapping && renderer.staging_count == 1);
            assert(!destroyed && !freed && maps == 1);
        }
    }
    free(renderer.staging);
}

static void device_loss_stops_reuse(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .last_point = 3 };
    struct vela_staging staging;
    maps = destroyed = freed = command_allocations = counter_polls = 0;
    bind_result = VK_ERROR_DEVICE_LOST;
    map_result = VK_SUCCESS;
    null_mapping = false;
    assert(!vela_renderer_stage_readback(&renderer, sizeof(mapping), &staging));
    assert(vk.loss.lost);
    assert(strcmp(vk.loss.first_operation, "vkBindBufferMemory(staging)") == 0);
    assert(destroyed == 1 && freed == 1);
    // The first staging request legitimately polls *before* vkBindBufferMemory
    // reports loss; only new polling after the loss must be forbidden.
    const int polls_before_loss = counter_polls;
    assert(!vela_renderer_stage_readback(&renderer, sizeof(mapping), &staging));
    assert(!vela_renderer_begin_commands(&renderer));
    assert(!vela_renderer_wait(&renderer, 3));
    assert(vela_renderer_completed(&renderer) == 0);
    vela_renderer_collect(&renderer);
    assert(counter_polls == polls_before_loss && command_allocations == 0 && maps == 0);
    bind_result = VK_SUCCESS;
}

static void map_loss_stops_new_allocations(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk };
    struct vela_staging staging;
    bind_result = VK_SUCCESS;
    map_result = VK_ERROR_DEVICE_LOST;
    maps = destroyed = freed = 0;
    assert(!vela_renderer_stage_readback(&renderer, sizeof(mapping), &staging));
    assert(vk.loss.lost);
    assert(strcmp(vk.loss.first_operation, "vkMapMemory(staging)") == 0);
    assert(maps == 1 && destroyed == 1 && freed == 1);
    assert(!vela_renderer_stage_readback(&renderer, sizeof(mapping), &staging));
    assert(maps == 1);
    map_result = VK_SUCCESS;
}

static void semaphore_creation_loss(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk };
    semaphore_creates = 0;
    semaphore_result = VK_ERROR_DEVICE_LOST;
    assert(!take_semaphore(&renderer, false));
    assert(vk.loss.lost);
    assert(strcmp(vk.loss.first_operation, "vkCreateSemaphore(sync)") == 0);
    assert(!take_semaphore(&renderer, false));
    assert(semaphore_creates == 1);
    semaphore_result = VK_SUCCESS;
}

// The resources a submit retains; a real renderer frees them in its teardown.
static void free_submit_arrays(struct vela_renderer *renderer)
{
    destroy_release_fences(renderer);
    if (renderer->completion_point) close(renderer->completion_fd);
    free(renderer->wait_infos);
    free(renderer->wait_semaphores);
    free(renderer->used_semaphores);
    free(renderer->free_releases);
}

static void submission_loss_stops_new_gpu_work(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    end_calls = submit_calls = wait_calls = 0;
    submit_result = VK_ERROR_DEVICE_LOST;
    assert(!vela_renderer_submit(&renderer, (VkCommandBuffer)(uintptr_t)1, NULL, 0, NULL));
    assert(vk.loss.lost && vk.loss.first_result == VK_ERROR_DEVICE_LOST);
    assert(strcmp(vk.loss.first_operation, "vkQueueSubmit2") == 0);
    assert(renderer.last_point == 0 && end_calls == 1 && submit_calls == 1);
    assert(!vela_renderer_submit(&renderer, (VkCommandBuffer)(uintptr_t)1, NULL, 0, NULL));
    assert(end_calls == 1 && submit_calls == 1); // no new Vulkan work
    free_submit_arrays(&renderer);
}

static void failed_end_releases_command_reservations(void)
{
    struct vela_vulkan vk = { 0 };
    const VkCommandBuffer draw = (VkCommandBuffer)(uintptr_t)1;
    const VkCommandBuffer upload = (VkCommandBuffer)(uintptr_t)2;
    struct command_slot slots[2] = { { .cmd = draw, .busy = true }, { .cmd = upload, .busy = true } };
    struct staging_chunk chunk = { .point = UINT64_MAX };
    struct vela_renderer renderer = { .vk = &vk, .commands = slots, .command_count = 2,
        .upload = upload, .staging = &chunk, .staging_count = 1, .last_point = 7 };
    end_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    end_calls = submit_calls = 0;
    assert(!vela_renderer_submit(&renderer, draw, NULL, 0, NULL));
    assert(!vk.loss.lost && vk.terminal_error && renderer.upload == VK_NULL_HANDLE);
    assert(!slots[0].busy && !slots[1].busy);
    assert(slots[0].point == 0 && slots[1].point == 0 && chunk.point == 7);
    assert(end_calls == 1 && submit_calls == 0);
    end_result = VK_SUCCESS;
}

static void pipeline_loss_blocks_new_pipeline_work(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk };
    pipeline_creates = 0;
    pipeline_result = VK_ERROR_DEVICE_LOST;
    assert(!vela_renderer_pipeline(&renderer, VK_FORMAT_R8G8B8A8_UNORM, VELA_PIPELINE_RECT, false));
    assert(vk.loss.lost && pipeline_creates == 1);
    assert(!vela_renderer_pipeline(&renderer, VK_FORMAT_R8G8B8A8_UNORM, VELA_PIPELINE_RECT, false));
    assert(pipeline_creates == 1);
    pipeline_result = VK_SUCCESS;
}

static void semaphore_fd_export_loss(void)
{
    struct vela_vulkan vk = { .sync_file = true, .get_semaphore_fd = fault_export_fd };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    exported_fds = submit_calls = end_calls = 0;
    semaphore_result = submit_result = end_result = VK_SUCCESS;
    semaphore_export_result = VK_ERROR_DEVICE_LOST;
    int fd = -1;
    assert(!vela_renderer_submit(&renderer, (VkCommandBuffer)(uintptr_t)1, NULL, 0, &fd));
    assert(vk.loss.lost && fd == -1 && exported_fds == 1 && submit_calls == 1);
    assert(strcmp(vk.loss.first_operation, "vkGetSemaphoreFdKHR") == 0);
    free_submit_arrays(&renderer);
}

static void failed_export_never_recycles_signaled_semaphore(void)
{
    struct vela_vulkan vk = {
        .venus = true, .sync_file = true, .get_fence_fd = export_fence_fd, .get_semaphore_fd = fault_export_fd
    };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    const VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)1;
    semaphore_creates = semaphore_destroys = wait_calls = 0;
    fence_create_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    semaphore_export_result = VK_ERROR_TOO_MANY_OBJECTS;
    completed_point = 1;
    int fd;
    assert(vela_renderer_submit(&renderer, cmd, NULL, 0, &fd) == 1);
    assert(renderer.release_fences_disabled && fd == -1 && wait_calls == 1);

    // The timeline wait covers the draw, but the sibling binary signal
    // may still be pending. Neither destruction nor reuse is safe here.
    vela_renderer_collect(&renderer);
    assert(!semaphore_destroys && !renderer.free_release_count && renderer.used_semaphore_count == 1);
    VkSemaphore failed = renderer.used_semaphores[0].semaphore;
    vk.get_semaphore_fd = valid_export_fd;
    assert(vela_renderer_submit(&renderer, cmd, NULL, 0, &fd) == 2 && fd >= 0);
    close(fd);
    assert(semaphore_creates == 2 && wait_calls == 1);
    completed_point = 2;
    vela_renderer_collect(&renderer);
    // The failed export has no completion fence. A later timeline point
    // cannot substitute for it, so retain that semaphore until shutdown.
    assert(!semaphore_destroys && renderer.used_semaphore_count == 1);
    assert(renderer.used_semaphores[0].semaphore == failed);
    assert(renderer.used_semaphores[0].action == DISCARD_RELEASE && !renderer.used_semaphores[0].fence);
    assert(renderer.used_semaphores[0].point == UINT64_MAX);
    assert(renderer.free_release_count == 1 && renderer.free_releases[0] != failed);
    free_submit_arrays(&renderer);
    fence_create_result = VK_SUCCESS;
    completed_point = 0;
}

static void release_fence_lifetime(void)
{
    struct vela_vulkan vk = {
        .venus = true, .sync_file = true, .get_fence_fd = export_fence_fd, .get_semaphore_fd = valid_export_fd
    };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    const VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)1;
    enum { SLOTS = sizeof(renderer.release_fences) / sizeof(renderer.release_fences[0]) };
    int pending[SLOTS], first_fd = -1, fd;
    fence_creates = fence_exports = fence_destroys = wait_calls = exported_fds = 0;
    assert(vela_renderer_submit_readback(&renderer, cmd) == 1 && !submitted_fence && !fence_creates);

    // Completing a timeline point alone must not recycle a pending submission fence.
    for (int i = 0; i < SLOTS; ++i) {
        assert(vela_renderer_submit(&renderer, cmd, NULL, 0, &fd) == (uint64_t)i + 2);
        assert(fence_creates == i + 1 && submitted_fence == renderer.release_fences[i].handle);
        pending[i] = renderer.release_fences[i].pending_fd;
        assert(pending[i] >= 3 && pending[i] != fd && fcntl(pending[i], F_GETFD) == FD_CLOEXEC);
        if (i == 0)
            first_fd = fd;
        else
            close(fd);
        completed_point = renderer.last_point;
        vela_renderer_collect(&renderer);
    }
    // Saturation falls back to the binary semaphore without a CPU wait.
    assert(vela_renderer_submit(&renderer, cmd, NULL, 0, &fd) && fd >= 0);
    assert(!submitted_fence && exported_fds == 1 && fence_exports == SLOTS && !wait_calls);
    close(fd);

    VkFence first = renderer.release_fences[0].handle;
    assert(eventfd_write(first_fd, 1) == 0);
    close(first_fd);
    assert(vela_renderer_submit(&renderer, cmd, NULL, 0, &fd) && fd >= 0);
    assert(submitted_fence == first && fence_creates == SLOTS && fence_exports == SLOTS + 1 && !wait_calls);
    pending[0] = renderer.release_fences[0].pending_fd;
    close(fd);
    free_submit_arrays(&renderer);
    assert(fence_destroys == SLOTS);
    for (int i = 0; i < SLOTS; ++i) assert(fcntl(pending[i], F_GETFD) == -1 && errno == EBADF);
    completed_point = 0;
}

static void release_fence_fallbacks(void)
{
    const VkCommandBuffer cmd = (VkCommandBuffer)(uintptr_t)1;
    enum { DISABLED, CREATE_ERROR, EXPORT_ERROR, SIGNALED, CREATE_LOSS, EXPORT_LOSS };
    for (int mode = DISABLED; mode <= EXPORT_LOSS; ++mode) {
        struct vela_vulkan vk = { .venus = true,
            .sync_file = mode != DISABLED,
            .get_fence_fd = export_fence_fd,
            .get_semaphore_fd = valid_export_fd };
        struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
        fence_creates = fence_exports = fence_destroys = wait_calls = submit_calls = exported_fds = 0;
        fence_create_result = mode == CREATE_LOSS ? VK_ERROR_DEVICE_LOST
            : mode == CREATE_ERROR                ? VK_ERROR_OUT_OF_HOST_MEMORY
                                                  : VK_SUCCESS;
        fence_export_result = mode == EXPORT_LOSS ? VK_ERROR_DEVICE_LOST
            : mode == EXPORT_ERROR                ? VK_ERROR_TOO_MANY_OBJECTS
                                                  : VK_SUCCESS;
        already_signaled = mode == SIGNALED;
        completed_point = 1;
        int fd = -1;
        uint64_t point = vela_renderer_submit(&renderer, cmd, NULL, 0, &fd);
        assert(submit_calls == (mode != CREATE_LOSS));
        if (mode == CREATE_LOSS || mode == EXPORT_LOSS) {
            assert(!point && vk.loss.lost && !wait_calls && fd == -1 && !exported_fds);
            assert(fence_exports == (mode == EXPORT_LOSS));
        } else if (mode == CREATE_ERROR) {
            assert(point == 1 && !submitted_fence && exported_fds == 1 && !wait_calls && fd >= 0);
            close(fd);
        } else {
            assert(point == 1 && fd == -1 && wait_calls == 1 && !exported_fds);
            assert(fence_exports == (mode != DISABLED));
            if (mode == EXPORT_ERROR) {
                assert(renderer.release_fences_disabled);
                assert(vela_renderer_submit(&renderer, cmd, NULL, 0, &fd) == 2 && fd >= 0);
                assert(!submitted_fence && exported_fds == 1 && fence_exports == 1);
                close(fd);
            }
        }
        free_submit_arrays(&renderer);
        assert(fence_creates == fence_destroys);
    }
    fence_create_result = fence_export_result = VK_SUCCESS;
    already_signaled = false;
    completed_point = 0;
}

static void debug_sync_failed_wait_closes_exported_fd(bool fence)
{
    struct vela_vulkan vk = { .sync_file = true,
        .get_semaphore_fd = valid_export_fd,
        .venus = fence,
        .get_fence_fd = fence ? export_fence_fd : NULL };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    assert(setenv("VELA_DEBUG_SYNC", "1", 1) == 0);
    fence_exports = exported_fds = submit_calls = wait_calls = 0;
    last_exported_fd = -1;
    completed_point = 0;
    counter_result = semaphore_result = submit_result = end_result = VK_SUCCESS;
    wait_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;

    int release_fd = -1;
    assert(!vela_renderer_submit(&renderer, (VkCommandBuffer)(uintptr_t)1, NULL, 0, &release_fd));
    assert(!vk.loss.lost && vk.terminal_error);
    assert(fence_exports == fence && exported_fds == !fence && submit_calls == 1 && wait_calls == 1);
    assert(last_exported_fd >= 0 && release_fd == -1);
    errno = 0;
    assert(fcntl(last_exported_fd, F_GETFD) == -1 && errno == EBADF);
    assert(unsetenv("VELA_DEBUG_SYNC") == 0);
    wait_result = VK_SUCCESS;
    free_submit_arrays(&renderer);
}

static void semaphore_fd_import_loss(void)
{
    struct vela_vulkan vk = { .sync_file = true, .import_semaphore_fd = fault_import_fd };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    int fds[2];
    assert(pipe(fds) == 0);
    imported_fds = submit_calls = end_calls = semaphore_destroys = 0;
    semaphore_result = submit_result = end_result = VK_SUCCESS;
    assert(!vela_renderer_submit(&renderer, (VkCommandBuffer)(uintptr_t)1, fds, 1, NULL));
    close(fds[1]);
    // A semaphore from a failed import must be destroyed, never pooled: the
    // previous CodeRabbit review described the pre-fix pool behavior.
    assert(vk.loss.lost && imported_fds == 1 && submit_calls == 0 && semaphore_destroys == 1);
    assert(renderer.free_wait_count == 0);
    assert(strcmp(vk.loss.first_operation, "vkImportSemaphoreFdKHR") == 0);
    free(renderer.wait_infos);
    free(renderer.wait_semaphores);
    free(renderer.free_waits);
}

static void counter_query_loss_stops_polling(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk };
    counter_polls = 0;
    counter_result = VK_ERROR_DEVICE_LOST;
    assert(vela_renderer_completed(&renderer) == 0);
    assert(vk.loss.lost && counter_polls == 1);
    assert(strcmp(vk.loss.first_operation, "vkGetSemaphoreCounterValue") == 0);
    assert(vela_renderer_completed(&renderer) == 0);
    assert(counter_polls == 1);
    counter_result = VK_SUCCESS;
}

static void timeline_wait_nonterminal_error_is_fatal(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    wait_calls = counter_polls = 0;
    wait_result = VK_ERROR_OUT_OF_DEVICE_MEMORY;
    assert(!vela_renderer_wait(&renderer, 5));
    assert(!vk.loss.lost && vk.terminal_error && wait_calls == 1);
    assert(!vela_renderer_wait(&renderer, 5));
    assert(vela_renderer_completed(&renderer) == 0);
    assert(wait_calls == 1 && counter_polls == 0);
    wait_result = VK_SUCCESS;
}

static void timeline_wait_loss_stops_polling(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .timeline = (VkSemaphore)(uintptr_t)1 };
    wait_calls = counter_polls = 0;
    wait_result = VK_ERROR_DEVICE_LOST;
    assert(!vela_renderer_wait(&renderer, 5));
    assert(vk.loss.lost && strcmp(vk.loss.first_operation, "vkWaitSemaphores") == 0);
    assert(wait_calls == 1 && counter_polls == 0);
    assert(!vela_renderer_wait(&renderer, 5));
    assert(!vela_renderer_begin_commands(&renderer));
    assert(vela_renderer_completed(&renderer) == 0);
    assert(wait_calls == 1 && counter_polls == 0);
}

static void command_allocation_failure(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .last_point = 7 };
    struct vela_texture texture = { .renderer = &renderer };
    const struct wlr_box box = { 0, 0, 1, 1 };
    struct vela_staging staging;
    maps = destroyed = freed = command_allocations = 0;
    bind_result = map_result = VK_SUCCESS;
    null_mapping = false;
    assert(vela_renderer_stage_readback(&renderer, sizeof(mapping), &staging));
    assert(!record_readback(&texture, &box, &staging, 4));
    assert(command_allocations == 1);
    discard_readback_staging(&renderer, &staging);
    assert(renderer.staging_count == 1);
    assert(renderer.staging[0].point == renderer.last_point);
    assert(renderer.staging[0].readers == 0);
    free(renderer.staging);
}

static void packed_pixels(uint32_t source, uint32_t destination, uint32_t expected_mask)
{
    const struct vela_pixel_format *src = vela_pixel_format_from_drm(source);
    const struct vela_pixel_format *dst = vela_pixel_format_from_drm(destination);
    const uint32_t colors[] = { 0x12345678, 0x3fffffff, 0x80c1d2e3 };
    uint8_t raw[sizeof(colors)];
    memcpy(raw, colors, sizeof(raw));
    uint8_t pixels[sizeof(colors) + 3];
    memset(pixels, 0x5a, sizeof(pixels));
    copy_row(pixels + 1, raw, sizeof(raw), opaque_alpha_for(src, dst));
    assert(pixels[0] == 0x5a && pixels[sizeof(pixels) - 2] == 0x5a && pixels[sizeof(pixels) - 1] == 0x5a);
    for (size_t i = 0; i < sizeof(colors) / sizeof(colors[0]); ++i) {
        uint32_t pixel;
        memcpy(&pixel, pixels + 1 + i * sizeof(pixel), sizeof(pixel));
        assert(pixel == (colors[i] | expected_mask));
    }
}

static void copy_rows_all_alignments(void)
{
    // Long enough to exercise vector loops and their scalar tails. Source
    // and destination can have different unaligned strides in real SHM.
    enum { PIXELS = 257, GUARD = 8, BYTES = PIXELS * 8 };
    uint8_t source[BYTES + 2 * GUARD], saved[BYTES + 2 * GUARD], destination[BYTES + 2 * GUARD];
    for (size_t i = 0; i < sizeof(source); ++i) source[i] = (uint8_t)(i * 37 + 13);
    memcpy(saved, source, sizeof(source));
    for (size_t src_offset = 0; src_offset < 8; ++src_offset) {
        for (size_t dst_offset = 0; dst_offset < 8; ++dst_offset) {
            for (enum readback_alpha alpha = READBACK_ALPHA_NONE; alpha <= READBACK_ALPHA_HALF; ++alpha) {
                const size_t pixel_bytes = alpha == READBACK_ALPHA_HALF ? 8 : 4;
                const size_t bytes = PIXELS * pixel_bytes;
                const uint8_t *src = source + src_offset;
                uint8_t *dst = destination + dst_offset;
                memset(destination, 0x5a, sizeof(destination));
                copy_row(dst, src, bytes, alpha);
                for (size_t i = 0; i < dst_offset; ++i) assert(destination[i] == 0x5a);
                for (size_t i = dst_offset + bytes; i < sizeof(destination); ++i) assert(destination[i] == 0x5a);
                for (size_t i = 0; i < bytes; i += pixel_bytes) {
                    if (alpha == READBACK_ALPHA_HALF) {
                        assert(memcmp(dst + i, src + i, 6) == 0);
                        uint16_t a;
                        memcpy(&a, dst + i + 6, sizeof(a));
                        assert(a == 0x3c00);
                    } else {
                        uint32_t input, output;
                        memcpy(&input, src + i, sizeof(input));
                        memcpy(&output, dst + i, sizeof(output));
                        uint32_t mask = alpha == READBACK_ALPHA_8 ? UINT32_C(0xff000000)
                            : alpha == READBACK_ALPHA_2 ? UINT32_C(0xc0000000) : 0;
                        assert(output == (input | mask));
                    }
                }
                assert(memcmp(source, saved, sizeof(source)) == 0);
            }
        }
    }
}

static void copy_rows_partial_pixels(void)
{
    // Exact-size sources let ASan detect even a read past the last byte.
    // Short rows exercise every possible partial 4/8-byte pixel; the helper
    // must preserve that tail without trying to convert an incomplete pixel.
    for (size_t bytes = 0; bytes <= 33; ++bytes) {
        uint8_t *source = malloc(bytes ? bytes : 1);
        uint8_t *destination = malloc(bytes + 2);
        assert(source && destination);
        for (size_t i = 0; i < bytes; ++i) source[i] = (uint8_t)(i * 37 + 13);
        for (enum readback_alpha alpha = READBACK_ALPHA_NONE; alpha <= READBACK_ALPHA_HALF; ++alpha) {
            memset(destination, 0x5a, bytes + 2);
            copy_row(destination + 1, source, bytes, alpha);
            assert(destination[0] == 0x5a && destination[bytes + 1] == 0x5a);
            const size_t pixel_bytes = alpha == READBACK_ALPHA_HALF ? 8 : 4;
            const size_t complete = bytes / pixel_bytes * pixel_bytes;
            for (size_t i = 0; i < complete; i += pixel_bytes) {
                if (alpha == READBACK_ALPHA_HALF) {
                    assert(memcmp(destination + 1 + i, source + i, 6) == 0);
                    uint16_t a;
                    memcpy(&a, destination + 1 + i + 6, sizeof(a));
                    assert(a == 0x3c00);
                } else {
                    uint32_t input, output;
                    memcpy(&input, source + i, sizeof(input));
                    memcpy(&output, destination + 1 + i, sizeof(output));
                    const uint32_t mask = alpha == READBACK_ALPHA_8 ? UINT32_C(0xff000000)
                        : alpha == READBACK_ALPHA_2 ? UINT32_C(0xc0000000) : 0;
                    assert(output == (input | mask));
                }
            }
            assert(memcmp(destination + 1 + complete, source + complete, bytes - complete) == 0);
        }
        free(destination);
        free(source);
    }
}

static void cancelled_gpu_allocations_still_count(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .staging_count = 5, .staging_capacity = 5 };
    renderer.staging = calloc(5, sizeof(*renderer.staging));
    assert(renderer.staging);
    for (int i = 0; i < 4; ++i) {
        renderer.staging[i] = (struct staging_chunk) {
            .buffer = (VkBuffer)(uintptr_t)(100 + i), .data = mapping,
            .size = VELA_READBACK_MAX_BYTES / 4, .allocation_size = VELA_READBACK_MAX_BYTES / 4,
            .point = 12, .readback = true,
        };
    }
    renderer.staging[4].allocation_size = VELA_READBACK_MAX_BYTES; // upload memory has a separate pool
    // No protocol requests or CPU pins remain, but the GPU still owns 128 MiB.
    completed_point = 11;
    maps = destroyed = freed = 0;
    struct vela_staging staging;
    assert(!vela_renderer_stage_readback(&renderer, 16, &staging));
    assert(renderer.readback_rejected == 1 && renderer.staging_count == 5);
    assert(maps == 0 && destroyed == 1 && freed == 0); // only the unbound new buffer

    // Completion makes the same storage reusable without another allocation.
    completed_point = 12;
    maps = destroyed = freed = 0;
    assert(vela_renderer_stage_readback(&renderer, 16, &staging));
    assert(renderer.staging_count == 5 && maps == 0 && destroyed == 0 && freed == 0);
    renderer.staging[0].readers = 1;
    renderer.staging[0].point = 12;

    // Pressure may evict idle chunks, but never storage a CPU copy still uses.
    assert(!make_readback_room(&renderer, VELA_READBACK_MAX_BYTES));
    assert(renderer.staging_count == 2 && renderer.staging[0].readers == 1 && !renderer.staging[1].readback);
    assert(destroyed == 3 && freed == 3);
    free(renderer.staging);
    completed_point = 0;
}

static void shared_staging_retains_other_consumers(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .staging_count = 1, .staging_capacity = 1 };
    renderer.staging = calloc(1, sizeof(*renderer.staging));
    assert(renderer.staging);
    const VkBuffer buffer = (VkBuffer)(uintptr_t)88;
    renderer.staging[0] = (struct staging_chunk) {
        .buffer = buffer, .data = mapping, .size = 1024, .allocation_size = 1024,
        .point = 12, .readback = true,
    };
    pin_staging(&renderer, buffer, true);
    pin_staging(&renderer, buffer, true);
    completed_point = 12;
    maps = destroyed = freed = 0;
    // GPU completion and one consumer's cancellation must not expose the
    // shared bytes to eviction/reuse while another destination is unfinished.
    pin_staging(&renderer, buffer, false);
    assert(!make_readback_room(&renderer, VELA_READBACK_MAX_BYTES));
    assert(renderer.staging_count == 1 && renderer.staging[0].readers == 1);
    assert(destroyed == 0 && freed == 0);
    pin_staging(&renderer, buffer, false);
    assert(make_readback_room(&renderer, VELA_READBACK_MAX_BYTES));
    assert(renderer.staging_count == 0 && destroyed == 1 && freed == 1);
    free(renderer.staging);
    completed_point = 0;
}

static int readbacks_done;

static void count_done(void *data, bool ok)
{
    ++readbacks_done;
}

// Two outputs captured at once: the second request re-arms the timer after
// epoll reported it expired, so its read finds no expirations. That is a
// pending dispatch, not a timer failure that drops every queued capture.
static void rearmed_timer_keeps_queued_readbacks(void)
{
    struct vela_vulkan vk = { 0 };
    struct vela_renderer renderer = { .vk = &vk, .staging_count = 1, .staging_capacity = 1 };
    renderer.staging = calloc(1, sizeof(*renderer.staging));
    assert(renderer.staging);
    const VkBuffer buffer = (VkBuffer)(uintptr_t)77;
    renderer.staging[0] = (struct staging_chunk) {
        .buffer = buffer, .data = mapping, .size = 1024, .allocation_size = 1024, .readback = true,
    };
    struct vela_readback *readback = calloc(1, sizeof(*readback));
    assert(readback);
    *readback = (struct vela_readback) {
        .renderer = &renderer,
        .staging = { .buffer = buffer, .data = mapping },
        .point = 5,
        .started = vela_now_ns(),
        .done = count_done,
    };
    pin_staging(&renderer, buffer, true);
    renderer.readbacks[renderer.readback_count++] = readback;
    renderer.readback_fd = timerfd_create(CLOCK_MONOTONIC, TFD_CLOEXEC | TFD_NONBLOCK);
    assert(renderer.readback_fd >= 0);
    assert(arm_readback_timer(&renderer, READBACK_YIELD_NS));
    struct pollfd expired = { .fd = renderer.readback_fd, .events = POLLIN };
    assert(poll(&expired, 1, 1000) == 1);
    assert(arm_readback_timer(&renderer, READBACK_YIELD_NS)); // the other output's request

    readbacks_done = 0;
    dispatch_readback(renderer.readback_fd, WL_EVENT_READABLE, &renderer);
    assert(readbacks_done == 0 && renderer.readback_failed == 0 && renderer.readback_count == 1);
    struct itimerspec armed;
    assert(timerfd_gettime(renderer.readback_fd, &armed) == 0);
    assert(armed.it_value.tv_sec || armed.it_value.tv_nsec || poll(&expired, 1, 0) == 1);

    vela_readback_cancel(readback);
    assert(renderer.readback_count == 0 && renderer.staging[0].readers == 0);
    close(renderer.readback_fd);
    free(renderer.staging);
}

int main(void)
{
    assert(unsetenv("VELA_DEBUG_SYNC") == 0);
    staging_failures();
    device_loss_stops_reuse();
    map_loss_stops_new_allocations();
    semaphore_creation_loss();
    failed_end_releases_command_reservations();
    pipeline_loss_blocks_new_pipeline_work();
    semaphore_fd_export_loss();
    failed_export_never_recycles_signaled_semaphore();
    release_fence_lifetime();
    release_fence_fallbacks();
    debug_sync_failed_wait_closes_exported_fd(false);
    debug_sync_failed_wait_closes_exported_fd(true);
    semaphore_fd_import_loss();
    counter_query_loss_stops_polling();
    timeline_wait_nonterminal_error_is_fatal();
    submission_loss_stops_new_gpu_work();
    timeline_wait_loss_stops_polling();
    command_allocation_failure();
    cancelled_gpu_allocations_still_count();
    shared_staging_retains_other_consumers();
    rearmed_timer_keeps_queued_readbacks();
    copy_rows_all_alignments();
    copy_rows_partial_pixels();
    packed_pixels(DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888, 0xff000000);
    packed_pixels(DRM_FORMAT_XBGR8888, DRM_FORMAT_ABGR8888, 0xff000000);
    packed_pixels(DRM_FORMAT_XRGB2101010, DRM_FORMAT_ARGB2101010, 0xc0000000);
    packed_pixels(DRM_FORMAT_XBGR2101010, DRM_FORMAT_ABGR2101010, 0xc0000000);
    packed_pixels(DRM_FORMAT_ARGB2101010, DRM_FORMAT_ARGB2101010, 0);
    packed_pixels(DRM_FORMAT_XRGB2101010, DRM_FORMAT_XRGB2101010, 0);
    const uint16_t halves[] = { 0x1234, 0xabcd, 0x5678, 0xffff, 0x3c00, 0x0000, 0x8000, 0x0000 };
    uint16_t pixels[8];
    copy_row((uint8_t *)pixels, (const uint8_t *)halves, sizeof(halves),
        opaque_alpha_for(vela_pixel_format_from_drm(DRM_FORMAT_XBGR16161616F),
            vela_pixel_format_from_drm(DRM_FORMAT_ABGR16161616F)));
    for (int i = 0; i < 8; ++i) assert(pixels[i] == (i % 4 == 3 ? 0x3c00 : halves[i]));
    return 0;
}
