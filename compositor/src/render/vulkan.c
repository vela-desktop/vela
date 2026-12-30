// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// One Vulkan device for the desktop (docs/renderer.md §7). Prefer the GPU
// driving the outputs and keep Mesa Lavapipe as a compatibility option.

#include "render/render.h"

#include "alloc/alloc.h"
#include "util.h"
#include "security_policy.h"
#include "sync.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>
#include <wlr/util/log.h>
#include <xf86drm.h>

// The minimum to exchange buffers with the kernel and with apps (§7.1).
static const char *const required_extensions[] = {
    VK_EXT_IMAGE_DRM_FORMAT_MODIFIER_EXTENSION_NAME,
    VK_KHR_EXTERNAL_MEMORY_FD_EXTENSION_NAME,
    VK_EXT_EXTERNAL_MEMORY_DMA_BUF_EXTENSION_NAME,
    VK_EXT_QUEUE_FAMILY_FOREIGN_EXTENSION_NAME,
    VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME,
    VK_EXT_PHYSICAL_DEVICE_DRM_EXTENSION_NAME,
};
#define REQUIRED_COUNT (sizeof(required_extensions) / sizeof(required_extensions[0]))

static VKAPI_ATTR VkBool32 VKAPI_CALL on_debug_message(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
    VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT *data, void *user)
{
    enum wlr_log_importance level = severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT ? WLR_ERROR
        : severity >= VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT                       ? WLR_INFO
                                                                                             : WLR_DEBUG;
    wlr_log(level, "Vulkan: %s", data->pMessage);
    return VK_FALSE;
}

// A device's extensions, in an allocated array to free.
static bool device_extensions(
    struct vela_vulkan *vk, VkPhysicalDevice physical, uint32_t *count, VkExtensionProperties **list)
{
    *count = 0;
    if (!vela_vulkan_result(vk, vkEnumerateDeviceExtensionProperties(physical, NULL, count, NULL),
            "vkEnumerateDeviceExtensionProperties"))
        return false;
    *list = VELA_NEW_N(VkExtensionProperties, *count);
    if (!vela_vulkan_result(vk, vkEnumerateDeviceExtensionProperties(physical, NULL, count, *list),
            "vkEnumerateDeviceExtensionProperties")) {
        free(*list);
        return false;
    }
    return true;
}

static bool has_extension(const VkExtensionProperties *list, uint32_t count, const char *name)
{
    for (uint32_t i = 0; i < count; ++i) {
        if (strcmp(list[i].extensionName, name) == 0) {
            return true;
        }
    }
    return false;
}

static bool create_instance(struct vela_vulkan *vk)
{
    uint32_t version = 0;
    if (vkEnumerateInstanceVersion(&version) != VK_SUCCESS || version < VK_API_VERSION_1_4) {
        wlr_log(WLR_ERROR, "Vela needs Vulkan 1.4: the system offers at most %u.%u", VK_API_VERSION_MAJOR(version),
            VK_API_VERSION_MINOR(version));
        return false;
    }

    // Validation layers on request (VELA_VULKAN_VALIDATION=1), if installed.
    const char *layers[1];
    const char *extensions[1];
    uint32_t layer_count = 0;
    if (vela_env_flag("VELA_VULKAN_VALIDATION")) {
        uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, NULL);
        VkLayerProperties *available = VELA_NEW_N(VkLayerProperties, count);
        vkEnumerateInstanceLayerProperties(&count, available);
        bool found = false;
        for (uint32_t i = 0; i < count; ++i) {
            found = found || strcmp(available[i].layerName, "VK_LAYER_KHRONOS_validation") == 0;
        }
        free(available);
        if (found) {
            layers[0] = "VK_LAYER_KHRONOS_validation";
            extensions[0] = VK_EXT_DEBUG_UTILS_EXTENSION_NAME;
            layer_count = 1;
        } else {
            wlr_log(WLR_ERROR, "VELA_VULKAN_VALIDATION: validation layers not installed "
                               "(package vulkan-validation-layers)");
        }
    }

#if !defined(VELA_VERSION_MAJOR) || !defined(VELA_VERSION_MINOR) || !defined(VELA_VERSION_PATCH)
#error "VELA_VERSION_MAJOR, VELA_VERSION_MINOR, and VELA_VERSION_PATCH must be defined"
#endif

    const uint32_t vela_version = VK_MAKE_API_VERSION(0, VELA_VERSION_MAJOR, VELA_VERSION_MINOR, VELA_VERSION_PATCH);
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "vela-compositor",
        .applicationVersion = vela_version,
        .pEngineName = "vela",
        .engineVersion = vela_version,
        .apiVersion = VK_API_VERSION_1_4,
    };
    const VkInstanceCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
        .enabledLayerCount = layer_count,
        .ppEnabledLayerNames = layers,
        .enabledExtensionCount = layer_count,
        .ppEnabledExtensionNames = extensions,
    };
    if (vkCreateInstance(&info, NULL, &vk->instance) != VK_SUCCESS) {
        wlr_log(WLR_ERROR, "Can't create the Vulkan instance");
        return false;
    }

    if (layer_count > 0) {
        const VkDebugUtilsMessengerCreateInfoEXT messenger = {
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity
            = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT
                | VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = on_debug_message,
        };
        PFN_vkCreateDebugUtilsMessengerEXT create
            = (PFN_vkCreateDebugUtilsMessengerEXT)vkGetInstanceProcAddr(vk->instance, "vkCreateDebugUtilsMessengerEXT");
        create(vk->instance, &messenger, NULL, &vk->messenger);
        wlr_log(WLR_INFO, "Vulkan validation layers enabled");
    }
    return true;
}

static bool graphics_queue(VkPhysicalDevice physical, const char *name, uint32_t *queue_family, uint32_t *valid_bits)
{
    uint32_t family_count = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, NULL);
    VkQueueFamilyProperties *families = VELA_NEW_N(VkQueueFamilyProperties, family_count);
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &family_count, families);
    bool found = false;
    for (uint32_t i = 0; i < family_count && !found; ++i) {
        if (families[i].queueFlags & VK_QUEUE_GRAPHICS_BIT) {
            *queue_family = i;
            found = true;
        }
    }
    *valid_bits = found ? families[*queue_family].timestampValidBits : 0;
    free(families);
    if (!found) {
        wlr_log(WLR_INFO, "%s: no graphics queue", name);
        return false;
    }

    // What we use from core: timeline semaphores (1.2) to know when the GPU is
    // done, dynamic rendering and synchronization2 (1.3), push descriptors
    // (1.4) to bind textures without descriptor pools.
    VkPhysicalDeviceVulkan14Features supported14 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES };
    VkPhysicalDeviceVulkan13Features supported13 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &supported14 };
    VkPhysicalDeviceVulkan12Features supported12 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &supported13 };
    VkPhysicalDeviceFeatures2 supported = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2,
        .pNext = &supported12 };
    vkGetPhysicalDeviceFeatures2(physical, &supported);
    if (!supported12.timelineSemaphore || !supported13.dynamicRendering || !supported13.synchronization2
        || !supported14.pushDescriptor) {
        wlr_log(WLR_INFO, "%s: required Vulkan 1.4 features are missing", name);
        return false;
    }
    return true;
}

// Explicit allocator requests and hardware tests must never silently use the CPU.
static bool allow_lavapipe(void)
{
    const char *allocator = getenv("VELA_ALLOCATOR");
    return !vela_env_one("VELA_REQUIRE_GPU") && (!allocator || strcmp(allocator, "auto") == 0);
}

static VkResult check_output_support(VkPhysicalDevice physical);

static bool pick_physical_device(struct vela_vulkan *vk, int backend_drm_fd, uint32_t *valid_bits)
{
    dev_t backend_dev = 0;
    struct stat st;
    if (backend_drm_fd >= 0 && fstat(backend_drm_fd, &st) == 0) {
        backend_dev = st.st_rdev;
    }

    uint32_t count = 0;
    if (!vela_vulkan_result(vk, vkEnumeratePhysicalDevices(vk->instance, &count, NULL), "vkEnumeratePhysicalDevices"))
        return false;
    VkPhysicalDevice *devices = VELA_NEW_N(VkPhysicalDevice, count);
    if (!vela_vulkan_result(
            vk, vkEnumeratePhysicalDevices(vk->instance, &count, devices), "vkEnumeratePhysicalDevices")) {
        free(devices);
        return false;
    }

    VkPhysicalDevice best = VK_NULL_HANDLE;
    VkPhysicalDevice cpu = VK_NULL_HANDLE;
    int best_score = -1;
    for (uint32_t d = 0; d < count; ++d) {
        VkPhysicalDevice candidate = devices[d];
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(candidate, &props);

        if (props.apiVersion < VK_API_VERSION_1_4) {
            wlr_log(WLR_INFO, "%s skipped: Vulkan 1.4 not supported", props.deviceName);
            continue;
        }
        if (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_CPU) {
            VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
            VkPhysicalDeviceProperties2 info = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                .pNext = &driver };
            vkGetPhysicalDeviceProperties2(candidate, &info);
            if (driver.driverID == VK_DRIVER_ID_MESA_LLVMPIPE && allow_lavapipe()) cpu = candidate;
            continue;
        }

        uint32_t ext_count;
        VkExtensionProperties *exts;
        if (!device_extensions(vk, candidate, &ext_count, &exts)) {
            free(devices);
            return false;
        }
        const char *missing = NULL;
        for (size_t i = 0; i < REQUIRED_COUNT && !missing; ++i) {
            if (!has_extension(exts, ext_count, required_extensions[i])) {
                missing = required_extensions[i];
            }
        }
        free(exts);
        if (missing) {
            wlr_log(WLR_INFO, "GPU %s skipped: %s", props.deviceName, missing);
            continue;
        }

        VkPhysicalDeviceDrmPropertiesEXT drm = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 props2 = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drm };
        vkGetPhysicalDeviceProperties2(candidate, &props2);
        if (!drm.hasRender) {
            continue;
        }

        // The output's GPU always wins; without a hint (headless) a dedicated
        // card is preferred.
        int score = props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU ? 2
            : props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU    ? 1
                                                                            : 0;
        if (backend_dev != 0) {
            dev_t primary = makedev(drm.primaryMajor, drm.primaryMinor);
            dev_t render = makedev(drm.renderMajor, drm.renderMinor);
            if ((drm.hasPrimary && primary == backend_dev) || render == backend_dev) {
                score = 100;
            }
        }
        uint32_t family, bits;
        if (score > best_score && graphics_queue(candidate, props.deviceName, &family, &bits)) {
            VkResult support = check_output_support(candidate);
            if (support == VK_ERROR_FORMAT_NOT_SUPPORTED) {
                wlr_log(WLR_INFO, "GPU %s skipped: no importable sRGB output modifier", props.deviceName);
                continue;
            }
            if (!vela_vulkan_result(vk, support, "vkGetPhysicalDeviceImageFormatProperties2(output)")) {
                free(devices);
                return false;
            }
            vk->queue_family = family;
            *valid_bits = bits;
            best = candidate;
            best_score = score;
            vk->drm = drm;
            snprintf(vk->name, sizeof(vk->name), "%s", props.deviceName);
        }
    }
    free(devices);

    // Only missing capabilities justify a fallback. Once a device is selected,
    // a failure to initialize or a lost device stays fatal for this session.
    if (!best && cpu) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(cpu, &props);
        if (!graphics_queue(cpu, props.deviceName, &vk->queue_family, valid_bits)) return false;
        vk->physical = cpu;
        vk->lavapipe = true;
        snprintf(vk->name, sizeof(vk->name), "%s", props.deviceName);
        return true;
    }
    if (!best) {
        wlr_log(WLR_ERROR, "No compatible Vulkan 1.4 device (%s)",
            allow_lavapipe() ? "GPU with DMA-BUF or Mesa Lavapipe" : "GPU with DMA-BUF required");
        return false;
    }
    if (backend_dev != 0 && best_score < 100) {
        wlr_log(WLR_ERROR, "The output's GPU has no Vulkan 1.4: using %s", vk->name);
    }
    vk->physical = best;
    return true;
}

// The process can ask for a high-priority queue (CAP_SYS_NICE, bit 23 of
// CapEff, or root): a refused attempt would fill the log with loader errors.
static bool may_raise_priority(void)
{
    bool allowed = geteuid() == 0;
    FILE *status = fopen("/proc/self/status", "r");
    if (status) {
        char line[256];
        while (fgets(line, sizeof(line), status)) {
            unsigned long long caps = 0;
            if (sscanf(line, "CapEff: %llx", &caps) == 1) {
                allowed = allowed || (caps & (1ULL << 23));
            }
        }
        fclose(status);
    }
    return allowed;
}

static bool supports_calibrated_timestamps(struct vela_vulkan *vk)
{
    PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR get_domains
        = (PFN_vkGetPhysicalDeviceCalibrateableTimeDomainsKHR)vkGetInstanceProcAddr(vk->instance,
            "vkGetPhysicalDeviceCalibrateableTimeDomainsKHR");
    uint32_t count = 0;
    if (!get_domains || get_domains(vk->physical, &count, NULL) != VK_SUCCESS) {
        return false;
    }
    VkTimeDomainKHR *domains = VELA_NEW_N(VkTimeDomainKHR, count);
    get_domains(vk->physical, &count, domains);
    bool device = false;
    bool monotonic = false;
    for (uint32_t i = 0; i < count; ++i) {
        device = device || domains[i] == VK_TIME_DOMAIN_DEVICE_KHR;
        monotonic = monotonic || domains[i] == VK_TIME_DOMAIN_CLOCK_MONOTONIC_KHR;
    }
    free(domains);
    return device && monotonic;
}

static bool is_virtio_gpu_driver(const char *kernel_driver)
{
    return kernel_driver && strcmp(kernel_driver, "virtio_gpu") == 0;
}

static bool select_buffer_allocator(
    struct vela_vulkan *vk, const VkPhysicalDeviceDriverProperties *driver, const char *kernel_driver)
{
    vk->venus = driver->driverID == VK_DRIVER_ID_MESA_VENUS;
    // Mesa <= 26.3.x radeonsi disables modifier support on virtio_gpu (Mesa
    // issue 16922, fixed on Mesa main by MR !46503), so GBM modifier allocation
    // and explicit-modifier EGL fail while RADV still advertises modifiers.
    // Remove this workaround once affected Mesa releases are no longer in use.
    vk->amd_native_context = driver->driverID == VK_DRIVER_ID_MESA_RADV && is_virtio_gpu_driver(kernel_driver);
    const char *allocator = getenv("VELA_ALLOCATOR");
    if (allocator && strcmp(allocator, "auto") && strcmp(allocator, "gbm") && strcmp(allocator, "vulkan")) {
        wlr_log(WLR_ERROR, "Invalid VELA_ALLOCATOR=%s (expected auto, gbm or vulkan)", allocator);
        return false;
    }
    vk->export_buffers = allocator && strcmp(allocator, "auto") ? strcmp(allocator, "vulkan") == 0
                                                                : (vk->venus || vk->amd_native_context);
    wlr_log(WLR_INFO, "Output buffer allocator: %s (Vulkan driver %s%s)",
        vk->export_buffers ? "Vulkan DMA-BUF export" : "GBM", driver->driverName,
        vk->amd_native_context ? ", virtio_gpu native context" : "");
    return true;
}

static bool supports_release_fences(const struct vela_vulkan *vk, const VkExtensionProperties *exts, uint32_t count)
{
    if (!vk->venus || !vk->sync_file || !has_extension(exts, count, VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME)) {
        return false;
    }
    const VkPhysicalDeviceExternalFenceInfo info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
        .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    VkExternalFenceProperties props = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES };
    vkGetPhysicalDeviceExternalFenceProperties(vk->physical, &info, &props);
    return (props.externalFenceFeatures & VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT) != 0;
}

static bool create_device(struct vela_vulkan *vk, uint32_t valid_bits, VkPhysicalDeviceDriverProperties *driver_out)
{
    VkPhysicalDeviceVulkan14Features enabled14 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_4_FEATURES,
        .pushDescriptor = VK_TRUE,
    };
    VkPhysicalDeviceVulkan13Features enabled13 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES,
        .pNext = &enabled14,
        .synchronization2 = VK_TRUE,
        .dynamicRendering = VK_TRUE,
    };
    VkPhysicalDeviceVulkan12Features enabled12 = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES,
        .pNext = &enabled13,
        .timelineSemaphore = VK_TRUE,
    };

    const VkPhysicalDeviceExternalSemaphoreInfo semaphore_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_SEMAPHORE_INFO,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    VkExternalSemaphoreProperties semaphore_props = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_PROPERTIES };
    if (!vk->lavapipe) vkGetPhysicalDeviceExternalSemaphoreProperties(vk->physical, &semaphore_info, &semaphore_props);
    const VkExternalSemaphoreFeatureFlags both =
        VK_EXTERNAL_SEMAPHORE_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_SEMAPHORE_FEATURE_IMPORTABLE_BIT;
    bool sync_supported = (semaphore_props.externalSemaphoreFeatures & both) == both;
    VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &driver,
    };
    vkGetPhysicalDeviceProperties2(vk->physical, &properties);
    vk->venus = driver.driverID == VK_DRIVER_ID_MESA_VENUS;
    if (driver_out) *driver_out = driver;
    bool nvidia = driver.driverID == VK_DRIVER_ID_NVIDIA_PROPRIETARY;
    unsigned driver_major = properties.properties.driverVersion >> 22;
    const char *override = getenv("VELA_SYNC_FILE");
    vk->sync_file = !vk->lavapipe && vela_sync_file_enabled(sync_supported, nvidia, driver_major, override);

    // The extensions: the required ones, calibrated timestamps (optional:
    // when, on our clock, the GPU finishes a frame) and the high-priority
    // queue (§4.3: the compositor's frames go ahead of the apps' work, even a
    // game keeping the GPU at 100%; the kernel grants it only to whoever has
    // CAP_SYS_NICE, like kwin_wayland).
    uint32_t ext_count = 0;
    VkExtensionProperties *exts = NULL;
    if (!vk->lavapipe && !device_extensions(vk, vk->physical, &ext_count, &exts)) return false;
    const char *extensions[REQUIRED_COUNT + 3];
    uint32_t extension_count = 0;
    for (size_t i = 0; !vk->lavapipe && i < REQUIRED_COUNT; ++i) {
        extensions[extension_count++] = required_extensions[i];
    }
    bool calibrated = has_extension(exts, ext_count, VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME)
        && supports_calibrated_timestamps(vk);
    if (calibrated) {
        extensions[extension_count++] = VK_KHR_CALIBRATED_TIMESTAMPS_EXTENSION_NAME;
    }
    bool may_raise = !vk->lavapipe && may_raise_priority();
    bool global_priority = may_raise && has_extension(exts, ext_count, VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME);
    if (global_priority) {
        extensions[extension_count++] = VK_KHR_GLOBAL_PRIORITY_EXTENSION_NAME;
    }
    bool release_fences = supports_release_fences(vk, exts, ext_count);
    if (release_fences) {
        extensions[extension_count++] = VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME;
    }
    free(exts);

    const VkDeviceQueueGlobalPriorityCreateInfoKHR high_priority = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_GLOBAL_PRIORITY_CREATE_INFO_KHR,
        .globalPriority = VK_QUEUE_GLOBAL_PRIORITY_HIGH_KHR,
    };
    const float priority = 1.0f;
    VkDeviceQueueCreateInfo queue_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .pNext = global_priority ? &high_priority : NULL,
        .queueFamilyIndex = vk->queue_family,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    const VkDeviceCreateInfo device_info = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .pNext = &enabled12,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queue_info,
        .enabledExtensionCount = extension_count,
        .ppEnabledExtensionNames = extensions,
    };
    VkResult result = vkCreateDevice(vk->physical, &device_info, NULL, &vk->device);
    if (global_priority && (result == VK_ERROR_NOT_PERMITTED_KHR || result == VK_ERROR_INITIALIZATION_FAILED)) {
        queue_info.pNext = NULL;
        result = vkCreateDevice(vk->physical, &device_info, NULL, &vk->device);
        wlr_log(WLR_INFO, "%s: normal-priority GPU queue (high priority was refused)", vk->name);
    } else if (global_priority && result == VK_SUCCESS) {
        wlr_log(WLR_INFO, "%s: high-priority GPU queue", vk->name);
    } else if (!vk->lavapipe && !may_raise) {
        wlr_log(WLR_INFO, "%s: normal-priority GPU queue (high priority needs CAP_SYS_NICE)", vk->name);
    }
    if (!vela_vulkan_result(vk, result, "vkCreateDevice")) {
        vk->device = VK_NULL_HANDLE;
        wlr_log(WLR_ERROR, "%s: can't create the Vulkan device", vk->name);
        return false;
    }
    vkGetDeviceQueue(vk->device, vk->queue_family, 0, &vk->queue);

    // Each CPU frame waits for the timeline before copying into the output.
    // The CPU duration already includes rendering. There are no external FDs.
    if (vk->lavapipe) return true;
    if (valid_bits > 0) {
        VkPhysicalDeviceProperties props;
        vkGetPhysicalDeviceProperties(vk->physical, &props);
        vk->timestamp_period = props.limits.timestampPeriod;
        vk->timestamp_mask = valid_bits >= 64 ? UINT64_MAX : (UINT64_C(1) << valid_bits) - 1;
    }
    if (calibrated) {
        vk->get_calibrated_timestamps
            = (PFN_vkGetCalibratedTimestampsKHR)vkGetDeviceProcAddr(vk->device, "vkGetCalibratedTimestampsKHR");
    }
    if (vk->timestamp_period <= 0.0f) {
        wlr_log(WLR_INFO, "%s: no GPU timestamps, frame cost is estimated from the CPU", vk->name);
    } else if (!vk->get_calibrated_timestamps) {
        wlr_log(WLR_INFO, "%s: no calibrated timestamps, only the GPU work duration is measured", vk->name);
    }

    vk->get_memory_fd_properties
        = (PFN_vkGetMemoryFdPropertiesKHR)vkGetDeviceProcAddr(vk->device, "vkGetMemoryFdPropertiesKHR");
    vk->get_semaphore_fd = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(vk->device, "vkGetSemaphoreFdKHR");
    vk->import_semaphore_fd = (PFN_vkImportSemaphoreFdKHR)vkGetDeviceProcAddr(vk->device, "vkImportSemaphoreFdKHR");
    if (release_fences) {
        vk->get_fence_fd = (PFN_vkGetFenceFdKHR)vkGetDeviceProcAddr(vk->device, "vkGetFenceFdKHR");
        if (vk->get_fence_fd) wlr_log(WLR_INFO, "Venus: using submission fences for release sync_files");
    }

    if (!vk->sync_file) {
        wlr_log(WLR_INFO, "%s: CPU synchronization (driver %s; sync_file support=%d; VELA_SYNC_FILE=%s)",
            vk->name, driver.driverInfo, sync_supported, override ? override : "auto");
        if (sync_supported && nvidia && driver_major == 580 && !override) {
            wlr_log(WLR_INFO, "NVIDIA 580 compatibility: Vulkan sync_file imports/exports and client explicit sync "
                "disabled to avoid descriptor exhaustion; VELA_SYNC_FILE=1 opts back in");
        }
    }
    return true;
}

static bool open_render_node(struct vela_vulkan *vk)
{
    drmDevice *dev = NULL;
    if (drmGetDeviceFromDevId(makedev(vk->drm.renderMajor, vk->drm.renderMinor), 0, &dev) != 0) {
        wlr_log(WLR_ERROR, "%s: render node %ld:%ld not found", vk->name, (long)vk->drm.renderMajor,
            (long)vk->drm.renderMinor);
        return false;
    }
    char path[256] = "";
    if (dev->available_nodes & (1 << DRM_NODE_RENDER)) {
        snprintf(path, sizeof(path), "%s", dev->nodes[DRM_NODE_RENDER]);
    }
    drmFreeDevice(&dev);
    if (!path[0] || (vk->render_fd = open(path, O_RDWR | O_CLOEXEC)) < 0) {
        wlr_log_errno(WLR_ERROR, "%s: can't open the render node %s", vk->name, path);
        return false;
    }
    wlr_log(WLR_INFO, "Vela renderer: %s (%s)", vk->name, path);
    return true;
}

// Whether a dmabuf of that format and modifier can be imported for that use,
// and the largest one (max, if not NULL).
static VkResult probe_dmabuf(VkPhysicalDevice physical, VkFormat format, uint64_t modifier, VkImageUsageFlags usage,
    VkExternalMemoryFeatureFlags required, VkExtent3D *max)
{
    const VkPhysicalDeviceImageDrmFormatModifierInfoEXT modifier_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_DRM_FORMAT_MODIFIER_INFO_EXT,
        .drmFormatModifier = modifier,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
    };
    const VkPhysicalDeviceExternalImageFormatInfo external_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_IMAGE_FORMAT_INFO,
        .pNext = &modifier_info,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
    };
    const VkPhysicalDeviceImageFormatInfo2 image_info = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2,
        .pNext = &external_info,
        .format = format,
        .type = VK_IMAGE_TYPE_2D,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        .usage = usage,
    };
    VkExternalImageFormatProperties external_props = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_IMAGE_FORMAT_PROPERTIES };
    VkImageFormatProperties2 image_props
        = { .sType = VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2, .pNext = &external_props };
    const bool trace = vela_env_one("VELA_DEBUG_DMABUF");
    if (trace) {
        wlr_log(WLR_INFO, "DMABUF trace: before vkGetPhysicalDeviceImageFormatProperties2 format=%d modifier=0x%llx usage=0x%x",
            (int)format, (unsigned long long)modifier, (unsigned)usage);
    }
    VkResult result = vkGetPhysicalDeviceImageFormatProperties2(physical, &image_info, &image_props);
    VkExternalMemoryFeatureFlags features = result == VK_SUCCESS
        ? external_props.externalMemoryProperties.externalMemoryFeatures : 0;
    if (trace) {
        wlr_log(WLR_INFO, "DMABUF trace: after vkGetPhysicalDeviceImageFormatProperties2 result=%d externalFeatures=0x%x",
            (int)result, (unsigned)features);
    }
    if (result != VK_SUCCESS) return result;
    if ((features & required) != required) return VK_ERROR_FORMAT_NOT_SUPPORTED;
    if (max) *max = image_props.imageFormatProperties.maxExtent;
    return VK_SUCCESS;
}

bool vela_vulkan_supports_dmabuf(const struct vela_vulkan *vk, VkFormat format, uint64_t modifier,
    VkImageUsageFlags usage)
{
    return probe_dmabuf(vk->physical, format, modifier, usage, VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT, NULL)
        == VK_SUCCESS;
}

bool vela_vulkan_can_export_dmabuf_extent(
    const struct vela_vulkan *vk, VkFormat format, uint64_t modifier, VkImageUsageFlags usage, struct vela_extent *max)
{
    VkExtent3D format_max = { 0 };
    // The renderer imports the exported buffer through its usual target cache.
    if (probe_dmabuf(vk->physical, format, modifier, usage,
            VK_EXTERNAL_MEMORY_FEATURE_EXPORTABLE_BIT | VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT,
            max ? &format_max : NULL)
        != VK_SUCCESS) {
        return false;
    }
    if (max) {
        VkPhysicalDeviceProperties device;
        vkGetPhysicalDeviceProperties(vk->physical, &device);
        uint32_t limit = device.limits.maxImageDimension2D;
        max->width = format_max.width < limit ? format_max.width : limit;
        max->height = format_max.height < limit ? format_max.height : limit;
    }
    return true;
}

bool vela_vulkan_can_export_dmabuf(const struct vela_vulkan *vk, VkFormat format, uint64_t modifier,
    VkImageUsageFlags usage)
{
    return vela_vulkan_can_export_dmabuf_extent(vk, format, modifier, usage, NULL);
}

bool vela_vulkan_exports_buffers(const struct vela_vulkan *vk)
{
    return vk->export_buffers;
}

bool vela_vulkan_configure_clients(const struct vela_vulkan *vk)
{
    // VirGL GBM resources are not necessarily registered in the host's Venus
    // context (importing one can abort *inside* vkGetMemoryFdPropertiesKHR),
    // and Mesa <= 26.3.x radeonsi disables modifiers on virtio_gpu (Mesa
    // issue 16922, fixed on Mesa main by MR !46503), so explicit-modifier EGL
    // fails on AMD DRM native context. Zink uses Vulkan for OpenGL allocation
    // as well as drawing. Keep explicit overrides (even empty ones) available
    // for controlled driver comparisons.
    if ((!vk->venus && !vk->amd_native_context) || getenv("MESA_LOADER_DRIVER_OVERRIDE")) return true;
    const char *context = vk->venus ? "Venus" : "AMD native context";
    if (setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 0) != 0) {
        wlr_log_errno(WLR_ERROR, "%s: cannot configure the OpenGL client driver", context);
        return false;
    }
    wlr_log(WLR_INFO, "%s: OpenGL clients use Zink on Vulkan (MESA_LOADER_DRIVER_OVERRIDE=zink)", context);
    return true;
}

// The limit of an image: the format's, never above the device's.
static struct vela_extent limit_extent(VkExtent3D format_max, uint32_t device_max)
{
    return (struct vela_extent) {
        format_max.width < device_max ? format_max.width : device_max,
        format_max.height < device_max ? format_max.height : device_max,
    };
}

// A format's modifiers with their properties, in an allocated array.
static VkDrmFormatModifierPropertiesEXT *format_modifiers(
    VkPhysicalDevice physical, VkFormat format, uint32_t *count, VkFormatFeatureFlags *optimal_features)
{
    VkDrmFormatModifierPropertiesListEXT list = { .sType = VK_STRUCTURE_TYPE_DRM_FORMAT_MODIFIER_PROPERTIES_LIST_EXT };
    VkFormatProperties2 props = { .sType = VK_STRUCTURE_TYPE_FORMAT_PROPERTIES_2, .pNext = &list };
    vkGetPhysicalDeviceFormatProperties2(physical, format, &props);
    *count = list.drmFormatModifierCount;
    VkDrmFormatModifierPropertiesEXT *modifiers = VELA_NEW_N(VkDrmFormatModifierPropertiesEXT, *count);
    list.pDrmFormatModifierProperties = modifiers;
    vkGetPhysicalDeviceFormatProperties2(physical, format, &props);
    *count = list.drmFormatModifierCount;
    if (optimal_features) {
        *optimal_features = props.formatProperties.optimalTilingFeatures;
    }
    return modifiers;
}

// Even the Vulkan export allocator must import its output. Check this
// common minimum before choosing a GPU. Stop at the first usable modifier,
// and keep operational errors distinct from absent format support.
static VkResult check_output_support(VkPhysicalDevice physical)
{
    VkFormat previous = VK_FORMAT_UNDEFINED;
    for (int f = 0; f < vela_pixel_format_count; ++f) {
        VkFormat format = vela_pixel_formats[f].srgb;
        if (format == VK_FORMAT_UNDEFINED || format == previous) continue;
        previous = format;
        uint32_t count;
        VkDrmFormatModifierPropertiesEXT *modifiers = format_modifiers(physical, format, &count, NULL);
        VkResult result = VK_ERROR_FORMAT_NOT_SUPPORTED;
        for (uint32_t i = 0; i < count && result == VK_ERROR_FORMAT_NOT_SUPPORTED; ++i) {
            if (!(modifiers[i].drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT))
                continue;
            result = probe_dmabuf(physical, format, modifiers[i].drmFormatModifier, VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT,
                VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT, NULL);
        }
        free(modifiers);
        if (result != VK_ERROR_FORMAT_NOT_SUPPORTED) return result;
    }
    return VK_ERROR_FORMAT_NOT_SUPPORTED;
}

// The Vulkan image stays private. wlroots negotiates the format of the
// writable destination, e.g. a KMS dumb buffer, separately from Vulkan.
static bool linear_formats(struct vela_vulkan *vk, uint32_t device_max)
{
    VkFormatProperties format;
    vkGetPhysicalDeviceFormatProperties(vk->physical, VK_FORMAT_B8G8R8A8_SRGB, &format);
    const VkFormatFeatureFlags needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT
        | VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
        | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if ((format.linearTilingFeatures & needed) != needed) return false;
    const VkImageUsageFlags required = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
    vk->linear_usage = required;
    if (format.linearTilingFeatures & VK_FORMAT_FEATURE_TRANSFER_DST_BIT)
        vk->linear_usage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    VkImageFormatProperties props;
    VkResult result = vkGetPhysicalDeviceImageFormatProperties(
        vk->physical, VK_FORMAT_B8G8R8A8_SRGB, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, vk->linear_usage, 0, &props);
    if (result == VK_ERROR_FORMAT_NOT_SUPPORTED && vk->linear_usage != required) {
        vk->linear_usage = required;
        result = vkGetPhysicalDeviceImageFormatProperties(
            vk->physical, VK_FORMAT_B8G8R8A8_SRGB, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_LINEAR, required, 0, &props);
    }
    if (!vela_vulkan_result(vk, result, "vkGetPhysicalDeviceImageFormatProperties(linear)")) return false;
    vk->linear_max = limit_extent(props.maxExtent, device_max);
    uint32_t formats[] = { DRM_FORMAT_XRGB8888, DRM_FORMAT_ARGB8888 };
    for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); ++i) {
        struct vela_extent shm = vela_vulkan_shm_max_extent(vk, formats[i]);
        if (!shm.width || !shm.height || !wlr_drm_format_set_add(&vk->render_formats, formats[i], DRM_FORMAT_MOD_LINEAR)
            || !wlr_drm_format_set_add(&vk->render_formats, formats[i], DRM_FORMAT_MOD_INVALID))
            return false;
    }
    return vk->linear_max.width && vk->linear_max.height;
}

static bool query_formats(struct vela_vulkan *vk)
{
    const VkFormatFeatureFlags sampled = VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT
        | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    VkPhysicalDeviceProperties device;
    vkGetPhysicalDeviceProperties(vk->physical, &device);
    const uint32_t device_max = device.limits.maxImageDimension2D;
    for (int f = 0; f < vela_pixel_format_count; ++f) {
        const struct vela_pixel_format *format = &vela_pixel_formats[f];
        // dmabuf: for each modifier, whether it can be read (app textures) and
        // drawn on (outputs, captures, cursors).
        uint32_t count = 0;
        VkFormatFeatureFlags optimal = 0;
        VkDrmFormatModifierPropertiesEXT *modifiers = NULL;
        if (vk->lavapipe) {
            VkFormatProperties props;
            vkGetPhysicalDeviceFormatProperties(vk->physical, format->unorm, &props);
            optimal = props.optimalTilingFeatures;
        } else {
            modifiers = format_modifiers(vk->physical, format->unorm, &count, &optimal);
        }
        for (uint32_t i = 0; i < count; ++i) {
            // The uses of import_dmabuf in texture.c.
            VkExtent3D max = { 0 };
            if ((modifiers[i].drmFormatModifierTilingFeatures & sampled) == sampled
                && probe_dmabuf(vk->physical, format->unorm, modifiers[i].drmFormatModifier,
                       VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT,
                       VK_EXTERNAL_MEMORY_FEATURE_IMPORTABLE_BIT, &max)
                    == VK_SUCCESS) {
                wlr_drm_format_set_add(&vk->texture_formats, format->drm, modifiers[i].drmFormatModifier);
                vk->texture_extents = vela_grow(vk->texture_extents, &vk->texture_extent_capacity,
                    vk->texture_extent_count + 1, sizeof(*vk->texture_extents));
                vk->texture_extents[vk->texture_extent_count++] =
                    (struct vela_dmabuf_extent) { format->drm, modifiers[i].drmFormatModifier,
                        limit_extent(max, device_max), modifiers[i].drmFormatModifierPlaneCount };
            }
        }
        free(modifiers);

        if (!vk->lavapipe && format->srgb != VK_FORMAT_UNDEFINED) {
            modifiers = format_modifiers(vk->physical, format->srgb, &count, NULL);
            for (uint32_t i = 0; i < count; ++i) {
                uint64_t modifier = modifiers[i].drmFormatModifier;
                VkImageUsageFlags usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
                if (vk->export_buffers && vela_vulkan_can_export_dmabuf(vk, format->srgb, modifier,
                        usage | VK_IMAGE_USAGE_SAMPLED_BIT)) {
                    usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
                }
                if ((modifiers[i].drmFormatModifierTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BLEND_BIT)
                    && (vk->export_buffers ? vela_vulkan_can_export_dmabuf(vk, format->srgb, modifier, usage)
                        : vela_vulkan_supports_dmabuf(vk, format->srgb, modifier, usage))) {
                    wlr_drm_format_set_add(&vk->render_formats, format->drm, modifier);
                    vk->render_extents = vela_grow(vk->render_extents, &vk->render_extent_capacity,
                        vk->render_extent_count + 1, sizeof(*vk->render_extents));
                    vk->render_extents[vk->render_extent_count++] = (struct vela_dmabuf_extent) { format->drm, modifier,
                        { device_max, device_max }, modifiers[i].drmFormatModifierPlaneCount };
                }
            }
            free(modifiers);
        }

        // Shared memory: we copy it into an image of ours.
        // The uses of the image upload_buffer creates in texture.c.
        const VkFormatFeatureFlags shm_needs = sampled | VK_FORMAT_FEATURE_TRANSFER_DST_BIT;
        VkImageFormatProperties shm_props = { 0 };
        if ((optimal & shm_needs) != shm_needs || vk->shm_format_count >= VELA_MAX_SHM_FORMATS) continue;
        VkResult result = vkGetPhysicalDeviceImageFormatProperties(vk->physical, format->unorm, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL,
            VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, 0,
            &shm_props);
        if (result == VK_ERROR_FORMAT_NOT_SUPPORTED) continue;
        if (!vela_vulkan_result(vk, result, "vkGetPhysicalDeviceImageFormatProperties(shm)")) return false;
        vk->shm_max_extent[vk->shm_format_count] = limit_extent(shm_props.maxExtent, device_max);
        vk->shm_formats[vk->shm_format_count++] = format->drm;
    }
    struct vela_extent shm_max = vela_vulkan_shm_max_extent(vk, DRM_FORMAT_XRGB8888);
    if (vk->lavapipe) {
        if (!linear_formats(vk, device_max)) return false;
        wlr_log(WLR_INFO, "Vela renderer: %s (Mesa Lavapipe, CPU, shared-memory clients up to %ux%u)", vk->name,
            shm_max.width, shm_max.height);
        return true;
    }
    struct vela_extent dmabuf_max = vela_vulkan_dmabuf_max_extent(vk, DRM_FORMAT_XRGB8888, DRM_FORMAT_MOD_LINEAR);
    wlr_log(WLR_INFO, "%s: client buffers up to %ux%u in shared memory, %ux%u as linear dmabufs (XRGB8888; "
        "maxImageDimension2D %u)", vk->name, shm_max.width, shm_max.height, dmabuf_max.width, dmabuf_max.height,
        device_max);
    return vk->render_formats.len > 0;
}

static bool setup_gpu(struct vela_vulkan *vk, const VkPhysicalDeviceDriverProperties *driver)
{
    if (!open_render_node(vk)) return false;
    drmVersionPtr version = drmGetVersion(vk->render_fd);
    if (!version) {
        wlr_log(WLR_INFO, "%s: cannot query DRM driver name on render node", vk->name);
    }
    // Must run before query_formats(), which checks vk->export_buffers.
    bool ok = select_buffer_allocator(vk, driver, version ? version->name : NULL);
    if (version) drmFreeVersion(version);
    return ok;
}

struct vela_vulkan *vela_vulkan_create(int backend_drm_fd, bool *device_lost)
{
    if (device_lost) *device_lost = false;
    struct vela_vulkan *vk = VELA_NEW(struct vela_vulkan);
    vk->render_fd = -1;
    VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    uint32_t valid_bits = 0;
    if (!create_instance(vk) || !pick_physical_device(vk, backend_drm_fd, &valid_bits)
        || !create_device(vk, valid_bits, &driver) || (!vk->lavapipe && !setup_gpu(vk, &driver))) {
        // The Vulkan context is destroyed before returning NULL; preserve the
        // reason so the caller does not mistake device loss for missing features.
        if (device_lost) *device_lost = vk->loss.lost;
        vela_vulkan_destroy(vk);
        return NULL;
    }
    if (!query_formats(vk)) {
        if (device_lost) *device_lost = vk->loss.lost;
        wlr_log(WLR_ERROR, "%s: no format usable for drawing to outputs", vk->name);
        vela_vulkan_destroy(vk);
        return NULL;
    }
    return vk;
}

void vela_vulkan_set_display(struct vela_vulkan *vk, struct wl_display *display)
{
    vk->loss_display = display;
}

bool vela_vulkan_device_lost(const struct vela_vulkan *vk)
{
    return vk && vk->loss.lost;
}

bool vela_vulkan_terminal_failure(const struct vela_vulkan *vk)
{
    return vk && vela_vulkan_unusable(vk);
}

void vela_vulkan_abort(struct vela_vulkan *vk, const char *operation)
{
    if (vela_vulkan_unusable(vk)) return;
    vk->terminal_error = true;
    wlr_log(WLR_ERROR, "Vulkan: unrecoverable render/synchronization failure at %s; ending compositor",
        operation);
    if (vk->loss_display) wl_display_terminate(vk->loss_display);
}

bool vela_vulkan_result(struct vela_vulkan *vk, VkResult result, const char *operation)
{
    _Static_assert(VK_ERROR_DEVICE_LOST == VELA_VK_DEVICE_LOST_RESULT,
        "unexpected Vulkan device-loss code");
    if (vela_device_loss_mark(&vk->loss, (int32_t)result, operation)) {
        wlr_log(WLR_ERROR, "Vulkan: GPU DEVICE LOST at %s (VkResult=%d); ending compositor",
            operation, (int)result);
        if (vk->loss_display) wl_display_terminate(vk->loss_display);
    } else if (result != VK_SUCCESS && result != VK_NOT_READY && result != VK_TIMEOUT
        && result != VK_INCOMPLETE && !vela_vulkan_unusable(vk)) {
        wlr_log(WLR_ERROR, "Vulkan: %s failed (VkResult=%d)", operation, (int)result);
    }
    return result == VK_SUCCESS && !vela_vulkan_unusable(vk);
}

void vela_vulkan_destroy(struct vela_vulkan *vk)
{
    if (!vk) {
        return;
    }
    wlr_drm_format_set_finish(&vk->render_formats);
    wlr_drm_format_set_finish(&vk->texture_formats);
    free(vk->texture_extents);
    free(vk->render_extents);
    if (vk->render_fd >= 0) {
        close(vk->render_fd);
    }
    if (vk->device) {
        vkDestroyDevice(vk->device, NULL);
    }
    if (vk->messenger) {
        PFN_vkDestroyDebugUtilsMessengerEXT destroy = (PFN_vkDestroyDebugUtilsMessengerEXT)vkGetInstanceProcAddr(
            vk->instance, "vkDestroyDebugUtilsMessengerEXT");
        destroy(vk->instance, vk->messenger, NULL);
    }
    if (vk->instance) {
        vkDestroyInstance(vk->instance, NULL);
    }
    free(vk);
}

bool vela_vulkan_is_lavapipe(const struct vela_vulkan *vk)
{
    return vk->lavapipe;
}

int vela_vulkan_render_fd(const struct vela_vulkan *vk)
{
    return vk->render_fd;
}

uint32_t vela_vulkan_memory_type(const struct vela_vulkan *vk, uint32_t type_bits, VkMemoryPropertyFlags flags)
{
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(vk->physical, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & flags) == flags) {
            return i;
        }
    }
    return UINT32_MAX;
}

static uint32_t expected_dmabuf_planes(
    const struct vela_vulkan *vk, VkFormat vk_format, uint32_t drm_format, uint64_t modifier)
{
    for (int i = 0; i < vk->texture_extent_count; ++i) {
        if (vk->texture_extents[i].format == drm_format && vk->texture_extents[i].modifier == modifier
            && vk->texture_extents[i].planes > 0) {
            return vk->texture_extents[i].planes;
        }
    }
    for (int i = 0; i < vk->render_extent_count; ++i) {
        if (vk->render_extents[i].format == drm_format && vk->render_extents[i].modifier == modifier
            && vk->render_extents[i].planes > 0) {
            return vk->render_extents[i].planes;
        }
    }
    uint32_t count = 0;
    VkDrmFormatModifierPropertiesEXT *modifiers = format_modifiers(vk->physical, vk_format, &count, NULL);
    uint32_t planes = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (modifiers[i].drmFormatModifier == modifier) {
            planes = modifiers[i].drmFormatModifierPlaneCount;
            break;
        }
    }
    free(modifiers);
    return planes;
}

bool vela_vulkan_import_dmabuf(struct vela_vulkan *vk, const struct wlr_dmabuf_attributes *dmabuf,
    VkFormat format, VkImageUsageFlags usage, VkImage *image, VkDeviceMemory *memory)
{
    *image = VK_NULL_HANDLE;
    *memory = VK_NULL_HANDLE;
    const bool trace = vela_env_one("VELA_DEBUG_DMABUF");
    if (vk->lavapipe) return false;
    if (dmabuf->n_planes < 1 || dmabuf->n_planes > WLR_DMABUF_MAX_PLANES) {
        wlr_log(WLR_ERROR, "DMABUF import: invalid plane count %d", dmabuf->n_planes);
        return false;
    }
    uint32_t required_planes = expected_dmabuf_planes(vk, format, dmabuf->format, dmabuf->modifier);
    if (required_planes == 0 || (uint32_t)dmabuf->n_planes != required_planes) {
        wlr_log(WLR_ERROR, "DMABUF import: plane count %d does not match modifier 0x%llx requirement %u",
            dmabuf->n_planes, (unsigned long long)dmabuf->modifier, required_planes);
        return false;
    }
    // No "disjoint" images: RGB formats don't need them.
    struct stat first;
    if (fstat(dmabuf->fd[0], &first) < 0) {
        wlr_log_errno(WLR_ERROR, "DMABUF import: fstat plane 0 fd=%d", dmabuf->fd[0]);
        return false;
    }
    if (trace) {
        wlr_log(WLR_INFO, "DMABUF trace: import dev=%llu ino=%llu %dx%d format=%d modifier=0x%llx planes=%d fd=%d",
            (unsigned long long)first.st_dev, (unsigned long long)first.st_ino,
            dmabuf->width, dmabuf->height, (int)format, (unsigned long long)dmabuf->modifier,
            dmabuf->n_planes, dmabuf->fd[0]);
    }
    for (int i = 1; i < dmabuf->n_planes; ++i) {
        struct stat other;
        if (fstat(dmabuf->fd[i], &other) < 0) {
            wlr_log_errno(WLR_ERROR, "DMABUF import: fstat plane %d fd=%d", i, dmabuf->fd[i]);
            return false;
        }
        if (other.st_dev != first.st_dev || other.st_ino != first.st_ino) {
            wlr_log(WLR_ERROR, "DMABUF import: planes in different buffers (plane %d): not supported", i);
            return false;
        }
    }

    // The layout comes from a client. Vulkan does not validate explicit plane
    // layouts: an offset or stride past the end of the dma-buf would make the
    // GPU read (textures) or write (screencopy targets) outside it.
    off_t end = lseek(dmabuf->fd[0], 0, SEEK_END);
    uint64_t dmabuf_size = end > 0 ? (uint64_t)end : 0;
    const struct vela_pixel_format *pixel = vela_pixel_format_from_drm(dmabuf->format);
    if (!pixel || !vela_dmabuf_layout_valid(dmabuf->width, dmabuf->height, dmabuf->n_planes, dmabuf->offset,
            dmabuf->stride, pixel->bytes_per_pixel, dmabuf_size)) {
        wlr_log(WLR_ERROR, "DMABUF import: plane layout outside the buffer (%dx%d, %d planes, %llu bytes)",
            dmabuf->width, dmabuf->height, dmabuf->n_planes, (unsigned long long)dmabuf_size);
        return false;
    }

    VkSubresourceLayout planes[WLR_DMABUF_MAX_PLANES] = { 0 };
    for (int i = 0; i < dmabuf->n_planes; ++i) {
        planes[i].offset = dmabuf->offset[i];
        planes[i].rowPitch = dmabuf->stride[i];
    }
    const VkImageDrmFormatModifierExplicitCreateInfoEXT modifier_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_DRM_FORMAT_MODIFIER_EXPLICIT_CREATE_INFO_EXT,
        .drmFormatModifier = dmabuf->modifier,
        .drmFormatModifierPlaneCount = (uint32_t)dmabuf->n_planes,
        .pPlaneLayouts = planes,
    };
    const VkExternalMemoryImageCreateInfo external_info = {
        .sType = VK_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMAGE_CREATE_INFO,
        .pNext = &modifier_info,
        .handleTypes = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
    };
    const VkImageCreateInfo image_info = {
        .sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO,
        .pNext = &external_info,
        .imageType = VK_IMAGE_TYPE_2D,
        .format = format,
        .extent = { (uint32_t)dmabuf->width, (uint32_t)dmabuf->height, 1 },
        .mipLevels = 1,
        .arrayLayers = 1,
        .samples = VK_SAMPLE_COUNT_1_BIT,
        .tiling = VK_IMAGE_TILING_DRM_FORMAT_MODIFIER_EXT,
        .usage = usage,
        .sharingMode = VK_SHARING_MODE_EXCLUSIVE,
        .initialLayout = VK_IMAGE_LAYOUT_UNDEFINED,
    };
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: before vkCreateImage (import)");
    VkResult image_result = vkCreateImage(vk->device, &image_info, NULL, image);
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: after vkCreateImage result=%d", (int)image_result);
    if (image_result != VK_SUCCESS) {
        vela_vulkan_result(vk, image_result, "vkCreateImage(dmabuf)");
        *image = VK_NULL_HANDLE;
        return false;
    }

    VkMemoryRequirements requirements;
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: before vkGetImageMemoryRequirements");
    vkGetImageMemoryRequirements(vk->device, *image, &requirements);
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: after vkGetImageMemoryRequirements size=%llu memoryTypeBits=0x%x",
        (unsigned long long)requirements.size, requirements.memoryTypeBits);
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: before vkGetMemoryFdPropertiesKHR fd=%d", dmabuf->fd[0]);
    VkMemoryFdPropertiesKHR fd_props = { .sType = VK_STRUCTURE_TYPE_MEMORY_FD_PROPERTIES_KHR };
    VkResult fd_result = vk->get_memory_fd_properties(
        vk->device, VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT, dmabuf->fd[0], &fd_props);
    if (trace) {
        wlr_log(WLR_INFO, "DMABUF trace: after vkGetMemoryFdPropertiesKHR result=%d memoryTypeBits=0x%x imageBits=0x%x",
            (int)fd_result, fd_props.memoryTypeBits, requirements.memoryTypeBits);
    }
    if (fd_result != VK_SUCCESS) {
        vela_vulkan_result(vk, fd_result, "vkGetMemoryFdPropertiesKHR");
        vkDestroyImage(vk->device, *image, NULL);
        *image = VK_NULL_HANDLE;
        return false;
    }
    if (dmabuf_size > 0 && requirements.size > dmabuf_size) {
        wlr_log(WLR_ERROR, "DMABUF import: the image needs %llu bytes, the buffer has %llu",
            (unsigned long long)requirements.size, (unsigned long long)dmabuf_size);
        vkDestroyImage(vk->device, *image, NULL);
        *image = VK_NULL_HANDLE;
        return false;
    }
    uint32_t allowed_types = requirements.memoryTypeBits & fd_props.memoryTypeBits;
    uint32_t memory_type = vela_vulkan_memory_type(vk, allowed_types, 0);
    if (memory_type == UINT32_MAX) {
        wlr_log(WLR_ERROR, "DMABUF import: no compatible Vulkan memory type (mask=0x%x)", allowed_types);
        vkDestroyImage(vk->device, *image, NULL);
        *image = VK_NULL_HANDLE;
        return false;
    }

    // Vulkan takes ownership of the descriptor on successful import, so give it a copy.
    int fd = fcntl(dmabuf->fd[0], F_DUPFD_CLOEXEC, 0);
    if (fd < 0) {
        wlr_log_errno(WLR_ERROR, "DMABUF import: cannot duplicate fd=%d", dmabuf->fd[0]);
        vkDestroyImage(vk->device, *image, NULL);
        *image = VK_NULL_HANDLE;
        return false;
    }
    const VkMemoryDedicatedAllocateInfo dedicated = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO,
        .image = *image,
    };
    const VkImportMemoryFdInfoKHR import_info = {
        .sType = VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
        .pNext = &dedicated,
        .handleType = VK_EXTERNAL_MEMORY_HANDLE_TYPE_DMA_BUF_BIT_EXT,
        .fd = fd,
    };
    const VkMemoryAllocateInfo alloc_info = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .pNext = &import_info,
        .allocationSize = requirements.size,
        .memoryTypeIndex = memory_type,
    };
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: before vkAllocateMemory (import)");
    VkResult allocate_result = vkAllocateMemory(vk->device, &alloc_info, NULL, memory);
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: after vkAllocateMemory result=%d", (int)allocate_result);
    if (allocate_result != VK_SUCCESS) {
        vela_vulkan_result(vk, allocate_result, "vkAllocateMemory(dmabuf)");
        // Vulkan consumes the duplicated FD only if the import succeeds.
        close(fd);
        vkDestroyImage(vk->device, *image, NULL);
        *image = VK_NULL_HANDLE;
        *memory = VK_NULL_HANDLE;
        return false;
    }
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: before vkBindImageMemory (import)");
    VkResult bind_result = vkBindImageMemory(vk->device, *image, *memory, 0);
    if (trace) wlr_log(WLR_INFO, "DMABUF trace: after vkBindImageMemory result=%d", (int)bind_result);
    if (bind_result != VK_SUCCESS) {
        vela_vulkan_result(vk, bind_result, "vkBindImageMemory(dmabuf)");
        vkDestroyImage(vk->device, *image, NULL);
        vkFreeMemory(vk->device, *memory, NULL);
        *image = VK_NULL_HANDLE;
        *memory = VK_NULL_HANDLE;
        return false;
    }
    return true;
}

VkShaderModule vela_vulkan_shader(struct vela_vulkan *vk, const uint32_t *code, size_t bytes)
{
    if (vela_vulkan_unusable(vk)) return VK_NULL_HANDLE;
    const VkShaderModuleCreateInfo info = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = bytes,
        .pCode = code,
    };
    VkShaderModule module = VK_NULL_HANDLE;
    vela_vulkan_result(vk, vkCreateShaderModule(vk->device, &info, NULL, &module), "vkCreateShaderModule");
    return module;
}
