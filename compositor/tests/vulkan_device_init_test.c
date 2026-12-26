// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// Exercise the real Vulkan creation path and its out-parameter without a GPU.
// Faults are injected at Vulkan API boundaries; no display or driver is opened.
#undef NDEBUG
#include <assert.h>
#include <string.h>
#include "../src/render/vulkan.c"

static VkResult device_creation_result;
static const char *omitted_extension;
static VkDriverId test_driver_id;
static bool drm_extension_requested;
static int device_creations, instance_destroys;
static VkResult format_result;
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

VKAPI_ATTR VkResult VKAPI_CALL vkEnumeratePhysicalDevices(VkInstance instance, uint32_t *count,
    VkPhysicalDevice *devices)
{
    *count = 1;
    if (devices) devices[0] = (VkPhysicalDevice)(uintptr_t)2;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties(VkPhysicalDevice physical,
    VkPhysicalDeviceProperties *properties)
{
    *properties = (VkPhysicalDeviceProperties) {
        .apiVersion = VK_API_VERSION_1_4,
        .deviceType = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU,
    };
    strcpy(properties->deviceName, "Vela Vulkan fault-injection GPU");
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceProperties2(VkPhysicalDevice physical,
    VkPhysicalDeviceProperties2 *properties)
{
    VkBaseOutStructure *next = properties->pNext;
    if (next && next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT) {
        VkPhysicalDeviceDrmPropertiesEXT *drm = (void *)next;
        drm->hasRender = VK_TRUE;
    } else if (next && next->sType == VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES) {
        VkPhysicalDeviceDriverProperties *driver = (void *)next;
        driver->driverID = test_driver_id;
    }
}

VKAPI_ATTR VkResult VKAPI_CALL vkEnumerateDeviceExtensionProperties(VkPhysicalDevice physical,
    const char *layer, uint32_t *count, VkExtensionProperties *properties)
{
    uint32_t written = 0;
    for (size_t i = 0; i < REQUIRED_COUNT; ++i) {
        if (omitted_extension && strcmp(omitted_extension, required_extensions[i]) == 0) {
            continue;
        }
        if (properties) {
            snprintf(properties[written].extensionName, sizeof(properties[written].extensionName),
                "%s", required_extensions[i]);
        }
        ++written;
    }
    *count = written;
    return VK_SUCCESS;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceQueueFamilyProperties(VkPhysicalDevice physical,
    uint32_t *count, VkQueueFamilyProperties *families)
{
    *count = 1;
    if (families) families[0] = (VkQueueFamilyProperties) { .queueFlags = VK_QUEUE_GRAPHICS_BIT };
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
    v14->pushDescriptor = VK_TRUE;
}

VKAPI_ATTR void VKAPI_CALL vkGetPhysicalDeviceExternalSemaphoreProperties(
    VkPhysicalDevice physical, const VkPhysicalDeviceExternalSemaphoreInfo *info, VkExternalSemaphoreProperties *props)
{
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
    ++device_creations;
    drm_extension_requested = false;
    for (uint32_t i = 0; i < info->enabledExtensionCount; ++i) {
        if (strcmp(info->ppEnabledExtensionNames[i], VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME) == 0) {
            drm_extension_requested = true;
        }
    }
    *device = VK_NULL_HANDLE;
    return device_creation_result;
}

static void failed_device_creation(VkResult fault, bool expected_loss)
{
    device_creation_result = fault;
    device_creations = instance_destroys = 0;

    // No real GPU, render node or Wayland session is created.
    bool device_lost = !expected_loss;
    assert(vela_vulkan_create(-1, false, &device_lost) == NULL);
    assert(device_lost == expected_loss);
    assert(device_creations == 1 && instance_destroys == 1);
    assert(drm_extension_requested);

    // The API must be safe even when the caller does not request the reason.
    assert(vela_vulkan_create(-1, false, NULL) == NULL);
    assert(device_creations == 2 && instance_destroys == 2);
}

static void kgsl_device_selection(void)
{
    device_creation_result = VK_ERROR_INITIALIZATION_FAILED;
    test_driver_id = VK_DRIVER_ID_MESA_TURNIP;
    omitted_extension = VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME;
    device_creations = 0;
    assert(vela_vulkan_create(-1, false, NULL) == NULL);
    assert(device_creations == 0); // default mode still requires DRM
    assert(vela_vulkan_create(-1, true, NULL) == NULL);
    assert(device_creations == 1 && !drm_extension_requested); // reaches injected vkCreateDevice fault

    // A real DRM backend is forbidden, non-Turnip devices and missing
    // DMA-BUF capabilities are still refused.
    assert(vela_vulkan_create(0, true, NULL) == NULL);
    test_driver_id = VK_DRIVER_ID_MESA_RADV;
    assert(vela_vulkan_create(-1, true, NULL) == NULL);
    test_driver_id = VK_DRIVER_ID_MESA_TURNIP;
    omitted_extension = VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME;
    assert(vela_vulkan_create(-1, true, NULL) == NULL);
    assert(device_creations == 1);
    omitted_extension = NULL;
    test_driver_id = 0;
}

VKAPI_ATTR VkResult VKAPI_CALL vkGetPhysicalDeviceImageFormatProperties2(VkPhysicalDevice physical,
    const VkPhysicalDeviceImageFormatInfo2 *info, VkImageFormatProperties2 *properties)
{
    VkExternalImageFormatProperties *external = properties->pNext;
    external->externalMemoryProperties.externalMemoryFeatures = external_features;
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

static void kgsl_allocator(void)
{
    struct vela_vulkan vk = { .kgsl = true, .render_fd = -1 };
    VkPhysicalDeviceDriverProperties driver = { .driverID = VK_DRIVER_ID_MESA_TURNIP };
    unsetenv("VELA_ALLOCATOR");
    assert(select_buffer_allocator(&vk, &driver, NULL) && vk.export_buffers);
    setenv("VELA_ALLOCATOR", "auto", 1);
    assert(select_buffer_allocator(&vk, &driver, NULL) && vk.export_buffers);
    setenv("VELA_ALLOCATOR", "vulkan", 1);
    assert(select_buffer_allocator(&vk, &driver, NULL) && vk.export_buffers);
    setenv("VELA_ALLOCATOR", "gbm", 1);
    assert(!select_buffer_allocator(&vk, &driver, NULL));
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

static void kgsl_client_environment(void)
{
    struct vela_vulkan vk = { .render_fd = -1 };
    unsetenv("MESA_VK_WSI_DEBUG");
    assert(vela_vulkan_configure_clients(&vk));
    assert(getenv("MESA_VK_WSI_DEBUG") == NULL);
    vk.kgsl = true;
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_VK_WSI_DEBUG", "sw"));
    setenv("MESA_VK_WSI_DEBUG", "linear", 1);
    assert(vela_vulkan_configure_clients(&vk));
    assert(env_is("MESA_VK_WSI_DEBUG", "linear"));
    unsetenv("MESA_VK_WSI_DEBUG");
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
    failed_device_creation(VK_ERROR_DEVICE_LOST, true);
    application_info();
    failed_device_creation(VK_ERROR_OUT_OF_HOST_MEMORY, false);
    failed_device_creation(VK_ERROR_OUT_OF_DEVICE_MEMORY, false);
    failed_device_creation(VK_ERROR_INITIALIZATION_FAILED, false);
    kgsl_device_selection();
    release_fence_selection();
    allocator_selection();
    kgsl_allocator();
    export_capabilities();
    client_environment();
    kgsl_client_environment();
    return 0;
}
