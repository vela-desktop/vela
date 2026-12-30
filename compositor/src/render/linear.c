// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Lavapipe keeps the same render passes and shaders as the hardware path.
// Each writable output buffer has a private, persistent Vulkan image. Only
// completed pixels travel to the buffer, never a Vulkan allocation or FD.
#include "render/render.h"

#include "region.h"
#include "security_policy.h"

#include <drm_fourcc.h>
#include <limits.h>
#include <string.h>
#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/util/log.h>

bool vela_linear_target_create(struct vela_target *target)
{
    struct vela_vulkan *vk = target->renderer->vk;
    if (!target->width || !target->height || target->width > INT_MAX || target->height > INT_MAX
        || target->width > vk->linear_max.width || target->height > vk->linear_max.height) {
        return false;
    }
    const VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = VK_FORMAT_B8G8R8A8_SRGB,
        .extent = { target->width, target->height, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_LINEAR,
        .usage = vk->linear_usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    VkImage image;
    if (!vela_vulkan_result(vk, vkCreateImage(vk->device, &image_info, NULL, &image), "vkCreateImage(linear target)"))
        return false;

    VkMemoryRequirements req;
    vkGetImageMemoryRequirements(vk->device, image, &req);
    const VkImageSubresource subresource = { .aspectMask = VK_IMAGE_ASPECT_COLOR_BIT };
    VkSubresourceLayout layout;
    vkGetImageSubresourceLayout(vk->device, image, &subresource, &layout);
    if (req.size > SIZE_MAX || layout.offset > req.size || layout.rowPitch > SIZE_MAX
        || !vela_shm_layout_valid((int)target->width, (int)target->height, (size_t)layout.rowPitch, 4)
        || (target->height - 1) * layout.rowPitch + 4ULL * target->width > req.size - layout.offset) {
        wlr_log(WLR_ERROR, "Invalid linear Vulkan target layout");
        goto fail_image;
    }
    uint32_t type = vela_vulkan_memory_type(
        vk, req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type == UINT32_MAX) {
        wlr_log(WLR_ERROR, "No host-coherent memory for a linear Vulkan target");
        goto fail_image;
    }
    const VkMemoryAllocateInfo alloc = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = req.size,
        .memoryTypeIndex = type,
    };
    VkDeviceMemory memory;
    if (!vela_vulkan_result(vk, vkAllocateMemory(vk->device, &alloc, NULL, &memory), "vkAllocateMemory(linear target)"))
        goto fail_image;
    void *base;
    if (!vela_vulkan_result(vk, vkBindImageMemory(vk->device, image, memory, 0), "vkBindImageMemory(linear target)")
        || !vela_vulkan_result(
            vk, vkMapMemory(vk->device, memory, 0, VK_WHOLE_SIZE, 0, &base), "vkMapMemory(linear target)")) {
        vkDestroyImage(vk->device, image, NULL);
        vkFreeMemory(vk->device, memory, NULL);
        return false;
    }
    // The mapping is released with the target's memory, after retirement.
    target->image = image;
    target->memory = memory;
    target->format = image_info.format;
    target->sampleable = true;
    target->dmabuf_fd = -1;
    target->pixels = (uint8_t *)base + layout.offset;
    target->stride = (size_t)layout.rowPitch;
    return true;

fail_image:
    vkDestroyImage(vk->device, image, NULL);
    return false;
}

bool vela_linear_target_copy(struct vela_target *target, struct wlr_buffer *buffer, const struct vela_region *damage)
{
    // If a write fails, the image can be ahead of its swapchain buffer.
    // Invalidate the copy until we have fully synchronized them again.
    uint32_t previous = target->drm_format;
    target->drm_format = DRM_FORMAT_INVALID;
    if (buffer->width != (int)target->width || buffer->height != (int)target->height
        || (damage && vela_region_broken(damage)))
        return false;
    // The first pass clears the image. Initialize the whole destination too,
    // even if the caller submitted a partial drawing.
    const struct vela_rect full = { 0, 0, buffer->width, buffer->height };
    int count = 1;
    const struct vela_rect *rects =
        damage && previous != DRM_FORMAT_INVALID ? vela_region_rectangles(damage, &count) : &full;
    for (int i = 0; i < count; ++i) {
        const struct vela_rect *r = &rects[i];
        if (r->x1 < 0 || r->x2 <= r->x1 || r->x2 > buffer->width || r->y1 < 0 || r->y2 <= r->y1
            || r->y2 > buffer->height)
            return false;
    }
    if (count == 0) {
        target->drm_format = previous;
        return true;
    }
    void *data;
    uint32_t format;
    size_t stride;
    if (!wlr_buffer_begin_data_ptr_access(buffer, WLR_BUFFER_DATA_PTR_ACCESS_WRITE, &data, &format, &stride)) {
        return false;
    }
    bool ok = data && (format == DRM_FORMAT_XRGB8888 || format == DRM_FORMAT_ARGB8888)
        && vela_shm_layout_valid(buffer->width, buffer->height, stride, 4);
    if (ok) {
        target->drm_format = format;
        for (int i = 0; i < count; ++i) {
            const struct vela_rect *r = &rects[i];
            size_t x = (size_t)r->x1 * 4;
            size_t bytes = (size_t)(r->x2 - r->x1) * 4;
            for (int y = r->y1; y < r->y2; ++y) {
                memcpy(
                    (uint8_t *)data + (size_t)y * stride + x, target->pixels + (size_t)y * target->stride + x, bytes);
            }
        }
    }
    wlr_buffer_end_data_ptr_access(buffer);
    return ok;
}
