// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the real Vulkan creation path and its out-parameter without a GPU.
// Faults are injected at Vulkan API boundaries; no display or driver is opened.
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../src/render/vulkan.c"

#define GPU ((VkPhysicalDevice)(uintptr_t)2)
#define CPU ((VkPhysicalDevice)(uintptr_t)3)
static VkPhysicalDevice devices[2] = { GPU };
static VkPhysicalDevice last_created;
static VkDriverId cpu_driver = VK_DRIVER_ID_MESA_LLVMPIPE;
static uint32_t cpu_version = VK_API_VERSION_1_4;
static bool missing_extension, missing_render_node;
static VkPhysicalDevice no_queue, no_features;
static VkResult enumerate_result, extensions_result;
static bool devices_changed, extensions_changed;
static VkResult device_creation_result;
static int device_creations, instance_destroys;
static VkResult format_result, linear_result, shm_result;
static bool missing_blend, missing_modifiers, missing_transfer, refuse_transfer;
static int transfer_queries;
static int format_queries, device_destroys;
static VkExternalMemoryFeatureFlags external_features;
static VkExternalFenceFeatureFlags fence_features;
static VkApplicationInfo captured_app_info;
static char captured_app_name[64];
static char captured_engine_name[64];

void _wlr_log(enum wlr_log_importance importance, const char *format, ...) {}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateInstanceVersion(uint32_t *version)
{
    *version = VK_API_VERSION_1_4;
    return VK_SUCCESS;
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateInstance(const VkInstanceCreateInfo *info,
    const VkAllocationCallbacks *allocator, VkInstance *instance)
{
    assert(info && info->pApplicationInfo);
    captured_app_info = *info->pApplicationInfo;
    snprintf(captured_app_name, sizeof(captured_app_name), "%s",
        info->pApplicationInfo->pApplicationName ? info->pApplicationInfo->pApplicationName : "");
    snprintf(captured_engine_name, sizeof(captured_engine_name), "%s",
        info->pApplicationInfo->pEngineName ? info->pApplicationInfo->pEngineName : "");
    *instance = (VkInstance)(uintptr_t)1;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyInstance(VkInstance instance, const VkAllocationCallbacks *allocator)
{
    ++instance_destroys;
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(
    VkInstance instance, uint32_t *count, VkPhysicalDevice *output)
{
    if (enumerate_result != VK_SUCCESS) return enumerate_result;
    if (output && devices_changed) return VK_INCOMPLETE;
    *count = devices[1] ? 2 : 1;
    if (output) memcpy(output, devices, *count * sizeof(*output));
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice physical,
    VkPhysicalDeviceProperties *properties)
{
    *properties = (VkPhysicalDeviceProperties) {
        .apiVersion = physical == CPU ? cpu_version : VK_API_VERSION_1_4,
        .deviceType = physical == CPU ? VK_PHYSICAL_DEVICE_TYPE_CPU : VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
        .limits.maxImageDimension2D = 8192,
    };
    strcpy(properties->deviceName, "Vela Vulkan fault-injection GPU");
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice physical,
    VkPhysicalDeviceProperties2 *properties)
{
    VkBaseOutStructure *next = properties->pNext;
    if (next && next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT) {
        VkPhysicalDeviceDrmPropertiesEXT *drm = (void *)next;
        assert(physical == GPU);
        drm->hasRender = !missing_render_node;
    } else if (next && next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) {
        VkPhysicalDeviceDriverProperties *driver = (void *)next;
        driver->driverID = physical == CPU ? cpu_driver : VK_DRIVER_ID_MESA_RADV;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physical,
    const char *layer, uint32_t *count, VkExtensionProperties *properties)
{
    assert(physical == GPU);
    if (extensions_result != VK_SUCCESS) return extensions_result;
    if (properties && extensions_changed) return VK_INCOMPLETE;
    // device_extensions starts with a zero count, then must supply storage
    // for the extensions reported by the first call.
    if (properties) {
        assert(*count == REQUIRED_COUNT - missing_extension);
        for (size_t i = 0; i < *count; ++i) {
            snprintf(properties[i].extensionName, sizeof(properties[i].extensionName),
                "%s", required_extensions[i]);
        }
    } else {
        assert(*count == 0);
    }
    *count = REQUIRED_COUNT - missing_extension;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physical,
    uint32_t *count, VkQueueFamilyProperties *families)
{
    *count = 1;
    if (families)
        families[0] = (VkQueueFamilyProperties) { .queueFlags = physical == no_queue ? VK_QUEUE_TRANSFER_BIT
                                                                                     : VK_QUEUE_GRAPHICS_BIT };
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFeatures2(VkPhysicalDevice physical,
    VkPhysicalDeviceFeatures2 *features)
{
    VkPhysicalDeviceVulkan12Features *v12 = features->pNext;
    VkPhysicalDeviceVulkan13Features *v13 = v12->pNext;
    VkPhysicalDeviceVulkan14Features *v14 = v13->pNext;
    v12->timelineSemaphore = VK_TRUE;
    v13->dynamicRendering = VK_TRUE;
    v13->synchronization2 = VK_TRUE;
    v14->pushDescriptor = physical != no_features;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalSemaphoreInfo *info, VkExternalSemaphoreProperties *props)
{
    assert(physical == GPU);
    assert(info->handleType == VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT);
    props->externalSemaphoreFeatures =
        VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalFenceProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalFenceInfo *info, VkExternalFenceProperties *props)
{
    assert(info->handleType == VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT);
    props->externalFenceFeatures = fence_features;
}

static void release_fence_selection(void)
{
    struct vela_vulkan vk = { .venus = true, .sync_file = true };
    const VkExtensionProperties ext = { .extensionName = VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME };
    fence_features = VK_EXTERNAL_FENCE_FEATURE_IMPORTABLE_BIT;
    assert(!supports_release_fences(&vk, &ext, 1));
    fence_features = VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT;
    assert(supports_release_fences(&vk, &ext, 1));
    assert(!supports_release_fences(&vk, NULL, 0));
    vk.sync_file = false;
    assert(!supports_release_fences(&vk, &ext, 1));
    vk.sync_file = true;
    vk.venus = false;
    vk.amd_native_context = true;
    assert(!supports_release_fences(&vk, &ext, 1));
    vk.amd_native_context = false;
    assert(!supports_release_fences(&vk, &ext, 1));
}

VKAPI_ATTR VkResult VKAPI_CALL vkCreateDevice(VkPhysicalDevice physical,
    const VkDeviceCreateInfo *info, const VkAllocationCallbacks *allocator, VkDevice *device)
{
    last_created = physical;
    if (physical == CPU) {
        assert(info->enabledExtensionCount == 0);
        assert(info->pQueueCreateInfos->pNext == NULL);
    } else {
        assert(info->enabledExtensionCount >= REQUIRED_COUNT);
    }
    ++device_creations;
    *device = device_creation_result == VK_SUCCESS ? (VkDevice)(uintptr_t)4 : VK_NULL_HANDLE;
    return device_creation_result;
}

VKAPI_ATTR void VKAPI_CALL vkGetDeviceQueue(VkDevice device, uint32_t family, uint32_t index, VkQueue *queue)
{
    assert(device && !family && !index);
    *queue = (VkQueue)(uintptr_t)5;
}

VKAPI_ATTR void VKAPI_CALL vkDestroyDevice(VkDevice device, const VkAllocationCallbacks *allocator)
{
    assert(device);
    ++device_destroys;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties(
    VkPhysicalDevice physical, VkFormat format, VkFormatProperties *props)
{
    assert(physical == CPU);
    VkFormatFeatureFlags sampled =
        VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    *props = (VkFormatProperties) {
        .optimalTilingFeatures = sampled | VK_FORMAT_FEATURE_TRANSFER_DST_BIT | VK_FORMAT_FEATURE_TRANSFER_SRC_BIT,
        .linearTilingFeatures = sampled | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
            | (missing_blend ? 0 : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)
            | (missing_transfer ? 0 : VK_FORMAT_FEATURE_TRANSFER_DST_BIT),
    };
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties(VkPhysicalDevice physical, VkFormat format,
    VkImageType type, VkImageTiling tiling, VkImageUsageFlags usage, VkImageCreateFlags flags,
    VkImageFormatProperties *props)
{
    assert(physical == CPU && type == VK_IMAGE_TYPE_2D);
    ++format_queries;
    *props = (VkImageFormatProperties) { .maxExtent = { 16384, 4096, 1 } };
    if (tiling == VK_IMAGE_TILING_LINEAR) {
        assert(format == VK_FORMAT_B8G8R8A8_SRGB);
        const VkImageUsageFlags required = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        if (usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT) {
            assert(!missing_transfer && usage == (required | VK_IMAGE_USAGE_TRANSFER_DST_BIT));
            ++transfer_queries;
            if (refuse_transfer) return VK_ERROR_FORMAT_NOT_SUPPORTED;
        } else {
            assert((missing_transfer || refuse_transfer || linear_result == VK_ERROR_FORMAT_NOT_SUPPORTED)
                && usage == required);
        }
        return linear_result;
    }
    assert(tiling == VK_IMAGE_TILING_OPTIMAL);
    return shm_result;
}

static void failed_device_creation(VkResult fault, bool expected_loss)
{
    device_creation_result = fault;
    device_creations = instance_destroys = 0;

    // No real GPU, render node or Wayland session is created.
    bool device_lost = !expected_loss;
    assert(vela_vulkan_create(-1, &device_lost) == NULL);
    assert(device_lost == expected_loss);
    assert(device_creations == 1 && instance_destroys == 1);

    // The API must be safe even when the caller does not request the reason.
    assert(vela_vulkan_create(-1, NULL) == NULL);
    assert(device_creations == 2 && instance_destroys == 2);
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceFormatProperties2(
    VkPhysicalDevice physical, VkFormat format, VkFormatProperties2 *properties)
{
    assert(physical == GPU);
    VkDrmFormatModifierPropertiesListEXT *list = properties->pNext;
    assert(list->sType == VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT);
    list->drmFormatModifierCount = missing_modifiers ? 0 : 1;
    if (list->pDrmFormatModifierProperties && list->drmFormatModifierCount) {
        list->pDrmFormatModifierProperties[0] = (VkDrmFormatModifierPropertiesEXT) {
            .drmFormatModifier = DRM_FORMAT_MOD_LINEAR,
            .drmFormatModifierPlaneCount = 1,
            .drmFormatModifierTilingFeatures = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
                | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT
                | (missing_blend ? 0 : VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT),
        };
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice physical,
    const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *properties)
{
    VkExternalImageFormatProperties *external = properties->pNext;
    external->externalMemoryProperties.externalMemoryFeatures = external_features;
    properties->imageFormatProperties.maxExtent = (VkExtent3D) { 16384, 4096, 1 };
    return format_result;
}

static void allocator_selection(void)
{
    const struct {
        VkDriverId driver_id;
        const char *kernel_driver;
        bool expected_venus;
        bool expected_amd_native;
    } cases[] = {
        { VK_DRIVER_ID_MESA_VENUS, "virtio_gpu", true, false },
        { VK_DRIVER_ID_MESA_VENUS, NULL, true, false },
        { VK_DRIVER_ID_MESA_RADV, "virtio_gpu", false, true },
        { VK_DRIVER_ID_MESA_RADV, "amdgpu", false, false },
        { VK_DRIVER_ID_MESA_RADV, NULL, false, false },
        { VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, "virtio_gpu", false, false },
        { VK_DRIVER_ID_INTEL_OPEN_SOURCE_MESA, "i915", false, false },
        { VK_DRIVER_ID_NVIDIA_PROPRIETARY, "nvidia-drm", false, false },
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        VkPhysicalDeviceDriverProperties driver = { .driverID = cases[i].driver_id };
        const bool expected_export = cases[i].expected_venus || cases[i].expected_amd_native;
        struct vela_vulkan vk = { .render_fd = -1 };
        unsetenv("VELA_ALLOCATOR");
        assert(select_buffer_allocator(&vk, &driver, cases[i].kernel_driver));
        assert(vk.export_buffers == expected_export);
        assert(vk.venus == cases[i].expected_venus);
        assert(vk.amd_native_context == cases[i].expected_amd_native);
        setenv("VELA_ALLOCATOR", "auto", 1);
        assert(select_buffer_allocator(&vk, &driver, cases[i].kernel_driver));
        assert(vk.export_buffers == expected_export);
        setenv("VELA_ALLOCATOR", "vulkan", 1);
        assert(select_buffer_allocator(&vk, &driver, cases[i].kernel_driver) && vk.export_buffers);
        setenv("VELA_ALLOCATOR", "gbm", 1);
        assert(select_buffer_allocator(&vk, &driver, cases[i].kernel_driver) && !vk.export_buffers);
        setenv("VELA_ALLOCATOR", "typo", 1);
        assert(!select_buffer_allocator(&vk, &driver, cases[i].kernel_driver));
    }
    unsetenv("VELA_ALLOCATOR");
}

// Whether the variable is set to exactly this value.
static bool env_is(const char *name, const char *value)
{
    const char *set = getenv(name);
    return set && strcmp(set, value) == 0;
}

static void client_environment(void)
{
    struct vela_vulkan vk = { .render_fd = -1 };
    unsetenv("MESA_LOADER_DRIVER_OVERRIDE");
    assert(vela_vulkan_configure_clients(&vk));
    assert(getenv("MESA_LOADER_DRIVER_OVERRIDE") == NULL);
    vk.venus = true;
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_LOADER_DRIVER_OVERRIDE", "zink"));
    setenv("MESA_LOADER_DRIVER_OVERRIDE", "virgl", 1);
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_LOADER_DRIVER_OVERRIDE", "virgl"));
    setenv("MESA_LOADER_DRIVER_OVERRIDE", "", 1);
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_LOADER_DRIVER_OVERRIDE", ""));
    unsetenv("MESA_LOADER_DRIVER_OVERRIDE");

    vk.venus = false;
    vk.amd_native_context = true;
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_LOADER_DRIVER_OVERRIDE", "zink"));
    setenv("MESA_LOADER_DRIVER_OVERRIDE", "radeonsi", 1);
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_LOADER_DRIVER_OVERRIDE", "radeonsi"));
    setenv("MESA_LOADER_DRIVER_OVERRIDE", "", 1);
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_LOADER_DRIVER_OVERRIDE", ""));
    unsetenv("MESA_LOADER_DRIVER_OVERRIDE");
}

static void export_capabilities(void)
{
    struct vela_vulkan vk = { 0 };
    for (unsigned flags = 0; flags < 8; ++flags) {
        external_features = flags;
        format_result = VK_SUCCESS;
        bool can_import = (flags & VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT) != 0;
        bool can_export = can_import && (flags & VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT);
        assert(vela_vulkan_supports_dmabuf(&vk, VK_FORMAT_B8G8R8A8_SRGB, 0,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == can_import);
        assert(vela_vulkan_can_export_dmabuf(&vk, VK_FORMAT_B8G8R8A8_SRGB, 0,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == can_export);
        format_result = VK_ERROR_FORMAT_NOT_SUPPORTED;
        assert(!vela_vulkan_can_export_dmabuf(&vk, VK_FORMAT_B8G8R8A8_SRGB, 0,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT));
    }
}

static void expect_device(VkPhysicalDevice expected)
{
    struct vela_vulkan vk = { .render_fd = -1 };
    uint32_t bits = 0;
    assert(pick_physical_device(&vk, -1, &bits) == (expected != VK_NULL_HANDLE));
    assert(vk.physical == expected);
    assert(vela_vulkan_is_lavapipe(&vk) == (expected == CPU));
    if (expected == CPU) {
        assert(vela_vulkan_render_fd(&vk) == -1);
        assert(!vela_vulkan_exports_buffers(&vk));
        assert(vela_vulkan_configure_clients(&vk));
        assert(!getenv("MESA_LOADER_DRIVER_OVERRIDE"));
    }
}

// After selection the hardware path must keep both import and render
// modifiers and their per-format limits. Lavapipe advertises neither.
static void hardware_formats(void)
{
    struct vela_vulkan *vk = VELA_NEW(struct vela_vulkan);
    vk->physical = GPU;
    vk->render_fd = -1;
    assert(query_formats(vk));
    assert(wlr_drm_format_set_has(&vk->render_formats, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR));
    assert(wlr_drm_format_set_has(&vk->texture_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR));
    struct vela_extent limit = vela_vulkan_dmabuf_max_extent(vk, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_LINEAR);
    assert(limit.width == 8192 && limit.height == 4096);
    assert(!vk->linear_usage);
    vela_vulkan_destroy(vk);
}

static void software_formats(void)
{
    bool lost = true;
    device_creation_result = VK_SUCCESS;
    device_creations = device_destroys = 0;
    struct vela_vulkan *vk = vela_vulkan_create(-1, &lost);
    assert(vk && !lost && vk->lavapipe && vk->queue && !vk->sync_file && vk->render_fd == -1);
    assert(!vk->texture_formats.len && !vk->texture_extent_count);
    struct wlr_dmabuf_attributes attributes = { .n_planes = 1, .format = DRM_FORMAT_ARGB8888 };
    VkImage image = (VkImage)(uintptr_t)1;
    VkDeviceMemory memory = (VkDeviceMemory)(uintptr_t)1;
    assert(!vela_vulkan_import_dmabuf(
        vk, &attributes, VK_FORMAT_B8G8R8A8_UNORM, VK_IMAGE_USAGE_SAMPLED_BIT, &image, &memory));
    assert(!image && !memory);
    assert(vk->linear_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT);
    assert(vk->linear_max.width == 8192 && vk->linear_max.height == 4096);
    assert(wlr_drm_format_set_has(&vk->render_formats, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR));
    assert(wlr_drm_format_set_has(&vk->render_formats, DRM_FORMAT_ARGB8888, DRM_FORMAT_MOD_INVALID));
    vela_vulkan_destroy(vk);

    // A transfer is an optimization. Keep shader drawing available when
    // either the format or the combination of uses rules out a copy.
    assert(transfer_queries == 1);
    missing_transfer = true;
    vk = vela_vulkan_create(-1, &lost);
    assert(vk && !lost && transfer_queries == 1);
    vela_vulkan_destroy(vk);
    missing_transfer = false;
    refuse_transfer = true;
    vk = vela_vulkan_create(-1, &lost);
    assert(vk && !lost && transfer_queries == 2 && !(vk->linear_usage & VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    vela_vulkan_destroy(vk);
    refuse_transfer = false;

    missing_blend = true;
    assert(!vela_vulkan_create(-1, &lost) && !lost);
    missing_blend = false;
    linear_result = VK_ERROR_FORMAT_NOT_SUPPORTED;
    assert(!vela_vulkan_create(-1, &lost) && !lost);
    linear_result = VK_ERROR_DEVICE_LOST;
    assert(!vela_vulkan_create(-1, &lost) && lost);
    linear_result = VK_SUCCESS;
    shm_result = VK_ERROR_FORMAT_NOT_SUPPORTED;
    assert(!vela_vulkan_create(-1, &lost) && !lost);
    shm_result = VK_ERROR_DEVICE_LOST;
    format_queries = 0;
    assert(!vela_vulkan_create(-1, &lost) && lost && format_queries == 1);
    shm_result = VK_SUCCESS;
    assert(device_creations == device_destroys);
}

static void software_selection(void)
{
    unsetenv("VELA_REQUIRE_GPU");
    unsetenv("VELA_ALLOCATOR");
    format_result = VK_SUCCESS;
    external_features = VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    unsetenv("MESA_LOADER_DRIVER_OVERRIDE");
    devices[0] = CPU;
    devices[1] = GPU;
    expect_device(GPU);
    hardware_formats();
    // Both enumeration calls must succeed, even when Lavapipe was listed
    // first. A truncated device or extension list cannot prove GPU absence.
    devices_changed = true;
    expect_device(VK_NULL_HANDLE);
    devices_changed = false;
    extensions_changed = true;
    expect_device(VK_NULL_HANDLE);
    extensions_changed = false;
    devices[0] = GPU;
    devices[1] = CPU;
    expect_device(GPU);
    // Fallback is decided before device creation, never in response to
    // operational failures, including a GPU disappearing under the session.
    failed_device_creation(VK_ERROR_DEVICE_LOST, true);
    assert(last_created == GPU);
    failed_device_creation(VK_ERROR_OUT_OF_DEVICE_MEMORY, false);
    assert(last_created == GPU);
    enumerate_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    expect_device(VK_NULL_HANDLE);
    enumerate_result = VK_SUCCESS;
    extensions_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    expect_device(VK_NULL_HANDLE);
    extensions_result = VK_SUCCESS;
    missing_extension = true;
    expect_device(CPU);
    missing_extension = false;
    missing_render_node = true;
    expect_device(CPU);
    missing_render_node = false;
    missing_modifiers = true;
    expect_device(CPU);
    missing_modifiers = false;
    missing_blend = true;
    expect_device(CPU);
    missing_blend = false;
    format_result = VK_ERROR_FORMAT_NOT_SUPPORTED;
    expect_device(CPU);
    format_result = VK_ERROR_OUT_OF_HOST_MEMORY;
    expect_device(VK_NULL_HANDLE);
    format_result = VK_ERROR_DEVICE_LOST;
    bool lost = false;
    assert(!vela_vulkan_create(-1, &lost) && lost);
    format_result = VK_SUCCESS;
    external_features = VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT;
    expect_device(CPU);
    external_features = VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    no_queue = GPU;
    expect_device(CPU);
    no_queue = VK_NULL_HANDLE;
    no_features = GPU;
    expect_device(CPU);
    no_features = VK_NULL_HANDLE;

    devices[0] = CPU;
    devices[1] = VK_NULL_HANDLE;
    expect_device(CPU);
    setenv("VELA_ALLOCATOR", "auto", 1);
    setenv("VELA_SYNC_FILE", "1", 1);
    failed_device_creation(VK_ERROR_DEVICE_LOST, true);
    assert(last_created == CPU);
    software_formats();
    unsetenv("VELA_SYNC_FILE");
    setenv("VELA_REQUIRE_GPU", "1", 1);
    expect_device(VK_NULL_HANDLE);
    unsetenv("VELA_REQUIRE_GPU");
    setenv("VELA_ALLOCATOR", "gbm", 1);
    expect_device(VK_NULL_HANDLE);
    setenv("VELA_ALLOCATOR", "vulkan", 1);
    expect_device(VK_NULL_HANDLE);
    setenv("VELA_ALLOCATOR", "invalid", 1);
    expect_device(VK_NULL_HANDLE);
    unsetenv("VELA_ALLOCATOR");
    cpu_driver = VK_DRIVER_ID_GOOGLE_SWIFTSHADER;
    expect_device(VK_NULL_HANDLE);
    cpu_driver = VK_DRIVER_ID_MESA_LLVMPIPE;
    cpu_version = VK_API_VERSION_1_3;
    expect_device(VK_NULL_HANDLE);
    cpu_version = VK_API_VERSION_1_4;
    no_queue = CPU;
    expect_device(VK_NULL_HANDLE);
    no_queue = VK_NULL_HANDLE;
    no_features = CPU;
    expect_device(VK_NULL_HANDLE);
    no_features = VK_NULL_HANDLE;
    devices[0] = GPU;
}

static void application_info(void)
{
    const uint32_t expected = VK_MAKE_API_VERSION(0, VELA_VERSION_MAJOR, VELA_VERSION_MINOR, VELA_VERSION_PATCH);
    assert(strcmp(captured_app_name, "vela-compositor") == 0);
    assert(strcmp(captured_engine_name, "vela") == 0);
    assert(captured_app_info.applicationVersion == expected);
    assert(captured_app_info.engineVersion == expected);
    assert(VK_API_VERSION_VARIANT(captured_app_info.applicationVersion) == 0);
    assert(VK_API_VERSION_MAJOR(captured_app_info.applicationVersion) == VELA_VERSION_MAJOR);
    assert(VK_API_VERSION_MINOR(captured_app_info.applicationVersion) == VELA_VERSION_MINOR);
    assert(VK_API_VERSION_PATCH(captured_app_info.applicationVersion) == VELA_VERSION_PATCH);
    assert(captured_app_info.apiVersion == VK_API_VERSION_1_4);
}

int main(void)
{
    // The test owns a fake VkInstance. Never pass it to the real loader
    // to look up validation callbacks, even in a validation-enabled suite.
    unsetenv("VELA_VULKAN_VALIDATION");
    external_features = VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT;
    failed_device_creation(VK_ERROR_DEVICE_LOST, true);
    application_info();
    failed_device_creation(VK_ERROR_OUT_OF_HOST_MEMORY, false);
    failed_device_creation(VK_ERROR_OUT_OF_DEVICE_MEMORY, false);
    failed_device_creation(VK_ERROR_INITIALIZATION_FAILED, false);
    release_fence_selection();
    allocator_selection();
    export_capabilities();
    client_environment();
    software_selection();
    return 0;
}
