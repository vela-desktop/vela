// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// vela-slowgpu: an app whose GPU finishes late (docs/renderer.md §7.3).
//
// Every frame is a solid color, written by the CPU into a dmabuf (GBM,
// linear); then a job on a compute queue lasting about MS milliseconds stands
// in for "rendering": its fence becomes the buffer's acquire point
// (linux-drm-syncobj-v1) or, with --implicit, the dmabuf's write fence. The
// commit goes out at once, with the GPU still working, as a real app drawing
// slower than the output does.
//
// A compute-only queue is preferred, but resources can still contend. This
// fixture does not establish absence of GPU contention. If the
// compositor waited for the fence in its frame, it would miss vblanks (Vela's
// "state" counts them per output).
//
// Usage: vela-slowgpu [MS] [--implicit] [--remap] [--fullscreen] [--monolithic] (150 ms by default)
// --remap: reopen the same surface while the next frame is still rendering.
// --fullscreen: on an output of exactly 512x320, a direct scanout candidate.
// --monolithic: keep the old single long dispatch for comparative testing.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <gbm.h>
#include <inttypes.h>
#include <linux/dma-buf.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>
#include <vulkan/vulkan.h>
#include <wayland-client.h>
#include <drm_fourcc.h>
#include <xf86drm.h>

#include "linux-dmabuf-v1-client-protocol.h"
#include "linux-drm-syncobj-v1-client-protocol.h"
#include "presentation-time-client-protocol.h"
#include "xdg-shell-client-protocol.h"
#include "gpu-calibration.h"

static int WIDTH = 512; // JSON workload uses a larger window behind the neutral client.
static int HEIGHT = 320;
#define BUFFERS 3

static const uint32_t shaderCode[] = {
#include "slow.comp.spv.inc"
};

static const uint32_t contentionShaderCode[] = {
#include "contention.comp.spv.inc"
};
static int contention, desktopLoad;
static uint64_t loadGpuNs, loadSequence, loadLastSample;
static struct wl_compositor* compositor;
static struct xdg_wm_base* wmBase;
static struct zwp_linux_dmabuf_v1* dmabufManager;
static struct wp_linux_drm_syncobj_manager_v1* syncobjManager;
static struct wp_presentation *presentation;

static struct wl_surface* surface;
static struct wp_linux_drm_syncobj_surface_v1* syncobjSurface;
static struct xdg_surface* xdgSurface;
static struct xdg_toplevel* toplevel;
static int wantFullscreen;

static dev_t mainDevice;
static int haveMainDevice;
static int configured;
static int frameDue = 1;
static int running = 1;
static int implicitSync;

static int drmFd = -1;
static struct gbm_device* gbm;

struct Buffer {
    struct gbm_bo* bo;
    int fd;
    struct wl_buffer* wl;
    int busy; // implicit: until the compositor releases it
    uint64_t releasePoint; // explicit: the point to wait for before reusing it
};
static struct Buffer buffers[BUFFERS];

// Explicit: two timelines of ours, one for acquire and one for release.
static uint32_t acquireHandle, releaseHandle;
static struct wp_linux_drm_syncobj_timeline_v1* acquireTimeline;
static struct wp_linux_drm_syncobj_timeline_v1* releaseTimeline;
static uint64_t nextPoint = 1;

static VkInstance instance;
static VkPhysicalDevice physical;
static VkDevice device;
static VkQueue queue;
static VkCommandPool commandPool;
static VkCommandBuffer commandBuffer;
static VkPipelineLayout pipelineLayout;
static VkPipeline pipeline;
static VkDescriptorSet descriptorSet;
static VkFence fence;
static VkSemaphore semaphore;
static PFN_vkGetSemaphoreFdKHR getSemaphoreFd;
static PFN_vkGetFenceFdKHR getFenceFd;
static uint32_t iterations = 1 << 14;
static int jsonOutput, untilEof;
static unsigned timeoutSeconds = 110;
static volatile sig_atomic_t stopping;
static VkQueryPool timing;
static uint32_t timestampBits;
static double timestampPeriod, requestedDelay = 150;
static uint64_t submittedJobs, completedJobs, pendingFrame;
static uint64_t pendingSubmitNs;
static uint64_t producerPresented, producerDiscarded;

static void terminate(int signum)
{
    stopping = 1;
}
static void expired(int signum)
{
    static const char message[] = "vela-slowgpu: deadline expired\n";
    (void)write(STDERR_FILENO, message, sizeof(message) - 1);
    _exit(124);
}
static uint32_t dispatches = 1; // bound the duration of each compute dispatch

static void die(const char* what)
{
    fprintf(stderr, "vela-slowgpu: %s\n", what);
    exit(1);
}

static void progress(const char* step)
{
    fprintf(stderr, "vela-slowgpu: %s\n", step);
    fflush(stderr);
}

static void check(VkResult result, const char* what)
{
    if (result != VK_SUCCESS) {
        fprintf(stderr, "vela-slowgpu: %s (VkResult %d)\n", what, result);
        exit(1);
    }
}

static uint64_t nowNs(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000 + (uint64_t)ts.tv_nsec;
}

static double nowMs(void)
{
    return nowNs() / 1e6;
}

// ------------------------------------------------------------ Wayland --

static void presentationClock(void *data, struct wp_presentation *object, uint32_t clock)
{
}
static const struct wp_presentation_listener presentationListener = { presentationClock };

static void onGlobal(void* data, struct wl_registry* registry, uint32_t name, const char* interface, uint32_t version)
{
    if (!strcmp(interface, wl_compositor_interface.name)) {
        compositor = wl_registry_bind(registry, name, &wl_compositor_interface, 4);
    } else if (!strcmp(interface, xdg_wm_base_interface.name)) {
        wmBase = wl_registry_bind(registry, name, &xdg_wm_base_interface, 1);
    } else if (!strcmp(interface, zwp_linux_dmabuf_v1_interface.name) && version >= 4) {
        dmabufManager = wl_registry_bind(registry, name, &zwp_linux_dmabuf_v1_interface, 4);
    } else if (!strcmp(interface, wp_linux_drm_syncobj_manager_v1_interface.name)) {
        syncobjManager = wl_registry_bind(registry, name, &wp_linux_drm_syncobj_manager_v1_interface, 1);
    } else if (jsonOutput && !strcmp(interface, wp_presentation_interface.name)) {
        presentation = wl_registry_bind(registry, name, &wp_presentation_interface, 1);
        wp_presentation_add_listener(presentation, &presentationListener, NULL);
    }
}

static void onGlobalRemove(void* data, struct wl_registry* registry, uint32_t name) { }
static const struct wl_registry_listener registryListener = { onGlobal, onGlobalRemove };

// Of the dmabuf feedback only the compositor's main device is needed: buffers
// are allocated there, and the GPU work runs there.
static void onFeedbackDone(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback) { }
static void onFormatTable(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback, int32_t fd, uint32_t size)
{
    close(fd);
}
static void onMainDevice(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback, struct wl_array* device)
{
    if (device->size == sizeof(dev_t)) {
        memcpy(&mainDevice, device->data, sizeof(dev_t));
        haveMainDevice = 1;
    }
}
static void onTrancheDone(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback) { }
static void onTrancheTarget(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback, struct wl_array* device) { }
static void onTrancheFormats(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback, struct wl_array* indices) { }
static void onTrancheFlags(void* data, struct zwp_linux_dmabuf_feedback_v1* feedback, uint32_t flags) { }
static const struct zwp_linux_dmabuf_feedback_v1_listener feedbackListener = {
    onFeedbackDone, onFormatTable, onMainDevice, onTrancheDone, onTrancheTarget, onTrancheFormats, onTrancheFlags,
};

static void onBufferRelease(void* data, struct wl_buffer* wl)
{
    ((struct Buffer*)data)->busy = 0;
}
static const struct wl_buffer_listener bufferListener = { onBufferRelease };

static void onPing(void* data, struct xdg_wm_base* base, uint32_t serial)
{
    xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener wmBaseListener = { onPing };

static void onSurfaceConfigure(void* data, struct xdg_surface* xdg, uint32_t serial)
{
    xdg_surface_ack_configure(xdg, serial);
    configured = 1;
}
static const struct xdg_surface_listener surfaceListener = { onSurfaceConfigure };

static void onToplevelConfigure(void* data, struct xdg_toplevel* t, int32_t w, int32_t h, struct wl_array* states) { }
static void onToplevelClose(void* data, struct xdg_toplevel* t)
{
    running = 0;
}
static void onConfigureBounds(void* data, struct xdg_toplevel* t, int32_t w, int32_t h) { }
static void onWmCapabilities(void* data, struct xdg_toplevel* t, struct wl_array* capabilities) { }
static const struct xdg_toplevel_listener toplevelListener = {
    onToplevelConfigure, onToplevelClose, onConfigureBounds, onWmCapabilities,
};

static void onFrame(void* data, struct wl_callback* callback, uint32_t time)
{
    wl_callback_destroy(callback);
    frameDue = 1;
}
static const struct wl_callback_listener frameListener = { onFrame };

// ------------------------------------------------------------- Vulkan --

static void setupVulkan(void)
{
    const VkApplicationInfo app = {
        .sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
        .pApplicationName = "vela-slowgpu",
        .apiVersion = VK_API_VERSION_1_3,
    };
    const VkInstanceCreateInfo instanceInfo = {
        .sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
        .pApplicationInfo = &app,
    };
    check(vkCreateInstance(&instanceInfo, NULL, &instance), "vkCreateInstance");

    // The compositor's device (same DRM node), with
    // VK_EXT_physical_device_drm.
    uint32_t count = 0;
    vkEnumeratePhysicalDevices(instance, &count, NULL);
    VkPhysicalDevice devices[16];
    if (count > 16) {
        count = 16;
    }
    vkEnumeratePhysicalDevices(instance, &count, devices);
    struct stat node;
    if (fstat(drmFd, &node) != 0) {
        die("fstat of the DRM node");
    }
    for (uint32_t i = 0; i < count && !physical; ++i) {
        VkPhysicalDeviceDrmPropertiesEXT drm = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRM_PROPERTIES_EXT };
        VkPhysicalDeviceProperties2 properties = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &drm };
        vkGetPhysicalDeviceProperties2(devices[i], &properties);
        if (drm.hasRender && makedev(drm.renderMajor, drm.renderMinor) == node.st_rdev) {
            physical = devices[i];
        }
    }
    if (!physical) {
        die("no Vulkan device for the compositor's DRM node");
    }

    // Delayed producers prefer a compute-only queue. The separate contention
    // workload deliberately selects a graphics-capable compute queue.
    uint32_t families = 0;
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, NULL);
    VkQueueFamilyProperties family[16];
    if (families > 16) {
        families = 16;
    }
    vkGetPhysicalDeviceQueueFamilyProperties(physical, &families, family);
    int chosen = -1;
    for (uint32_t i = 0; i < families; ++i) {
        const VkQueueFlags flags = family[i].queueFlags;
        if (!(flags & VK_QUEUE_COMPUTE_BIT) || (jsonOutput && !family[i].timestampValidBits)) continue;
        const bool graphics = (flags & VK_QUEUE_GRAPHICS_BIT) != 0;
        if (graphics == (bool)contention) {
            chosen = (int)i;
            break;
        }
        if (!contention && chosen < 0) chosen = (int)i;
    }
    if (chosen < 0) {
        die("no required compute/graphics queue");
    }
    timestampBits = family[chosen].timestampValidBits;
    VkPhysicalDeviceDriverProperties driver = { .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES };
    VkPhysicalDeviceProperties2 properties = {
        .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
        .pNext = &driver,
    };
    vkGetPhysicalDeviceProperties2(physical, &properties);
    const VkPhysicalDeviceProperties identity = properties.properties;
    timestampPeriod = identity.limits.timestampPeriod;
    if (contention
        && (identity.limits.maxComputeWorkGroupCount[0] < 256 || identity.limits.maxComputeWorkGroupInvocations < 64))
        die("GPU contention geometry unsupported");
    if (jsonOutput && (!isfinite(timestampPeriod) || timestampPeriod <= 0)) {
        die("GPU queue timestamps unsupported");
    }

    const float priority = 0.0f;
    const VkDeviceQueueCreateInfo queueInfo = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO,
        .queueFamilyIndex = (uint32_t)chosen,
        .queueCount = 1,
        .pQueuePriorities = &priority,
    };
    // On Venus, exporting the semaphore can wait for the entire compute job.
    // The submission fence exports the same completion point asynchronously.
    const bool exportSubmission = !contention && driver.driverID == VK_DRIVER_ID_MESA_VENUS;
    if (exportSubmission) {
        const VkPhysicalDeviceExternalFenceInfo query = {
            .sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_EXTERNAL_FENCE_INFO,
            .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
        };
        VkExternalFenceProperties caps = { .sType = VK_STRUCTURE_TYPE_EXTERNAL_FENCE_PROPERTIES };
        vkGetPhysicalDeviceExternalFenceProperties(physical, &query, &caps);
        if (!(caps.externalFenceFeatures & VK_EXTERNAL_FENCE_FEATURE_EXPORTABLE_BIT))
            die("Venus lacks exportable SYNC_FD submission fences");
    }
    const char *extensions[] = { exportSubmission ? VK_KHR_EXTERNAL_FENCE_FD_EXTENSION_NAME
                                                  : VK_KHR_EXTERNAL_SEMAPHORE_FD_EXTENSION_NAME };
    const VkDeviceCreateInfo deviceInfo = {
        .sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO,
        .queueCreateInfoCount = 1,
        .pQueueCreateInfos = &queueInfo,
        .enabledExtensionCount = contention ? 0 : 1,
        .ppEnabledExtensionNames = extensions,
    };
    check(vkCreateDevice(physical, &deviceInfo, NULL, &device), "vkCreateDevice");
    vkGetDeviceQueue(device, (uint32_t)chosen, 0, &queue);
    if (jsonOutput) {
        const VkQueryPoolCreateInfo query = {
            .sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO, .queryType = VK_QUERY_TYPE_TIMESTAMP, .queryCount = 2
        };
        check(vkCreateQueryPool(device, &query, NULL, &timing), "GPU timestamp queries");
        if (contention) {
            printf(
                "{\"event\":\"gpu-load\",\"schema\":1,\"method\":\"graphics-compute-contention-v1\",\"clock\":\"CLOCK_"
                "MONOTONIC\","
                "\"uid\":%u,\"pid\":%d,\"vendor_id\":%u,\"device_id\":%u,\"drm_major\":%u,\"drm_minor\":%u,"
                "\"driver_id\":%u,\"driver_version\":%u,\"api_version\":%u,"
                "\"queue_family\":%d,\"graphics_queue\":true,\"workgroups\":256,\"local_size\":64,\"target_job_ms\":5,"
                "\"timestamp_valid_bits\":%u,\"timestamp_period_ns\":%.9g,\"sample_period_ns\":500000000}\n",
                getuid(), getpid(), identity.vendorID, identity.deviceID, major(node.st_rdev), minor(node.st_rdev),
                (uint32_t)driver.driverID, identity.driverVersion, identity.apiVersion, chosen, timestampBits,
                timestampPeriod);
        } else
            printf("{\"event\":\"producer\",\"schema\":1,\"method\":\"delayed-gpu-acquire-v1\","
                   "\"uid\":%u,\"pid\":%d,\"desktop_static\":%s,\"acquire_evidence\":\"pending-after-client-flush-v1\","
                   "\"sync\":\"%s\",\"requested_delay_ms\":%.3f,\"vendor_"
                   "id\":%u,\"device_id\":%u,"
                   "\"driver_id\":%u,\"driver_version\":%u,\"api_version\":%u,\"sync_fd_source\":\"%s\","
                   "\"drm_major\":%u,\"drm_minor\":%u,\"queue_family\":%d,\"compute_only_queue\":%s,"
                   "\"contention_excluded\":false,\"timestamp_valid_bits\":%u,\"timestamp_period_ns\":%.9g,\"buffer_"
                   "width\":%d,\"buffer_height\":%d}\n",
                getuid(), getpid(), desktopLoad ? "true" : "false", implicitSync ? "implicit" : "explicit",
                requestedDelay, identity.vendorID, identity.deviceID, (uint32_t)driver.driverID, identity.driverVersion,
                identity.apiVersion, exportSubmission ? "submission-fence" : "semaphore", major(node.st_rdev),
                minor(node.st_rdev), chosen, family[chosen].queueFlags & VK_QUEUE_GRAPHICS_BIT ? "false" : "true",
                timestampBits, timestampPeriod, WIDTH, HEIGHT);
    }
    if (exportSubmission) {
        getFenceFd = (PFN_vkGetFenceFdKHR)vkGetDeviceProcAddr(device, "vkGetFenceFdKHR");
        if (!getFenceFd) die("vkGetFenceFdKHR is unavailable");
        progress("Venus: exporting the submission fence as a sync_file");
    } else if (!contention) {
        getSemaphoreFd = (PFN_vkGetSemaphoreFdKHR)vkGetDeviceProcAddr(device, "vkGetSemaphoreFdKHR");
        if (!getSemaphoreFd) die("vkGetSemaphoreFdKHR is unavailable");
    }

    // Per-invocation results keep the computation observable to the compiler.
    const VkBufferCreateInfo bufferInfo = {
        .sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO,
        .size = (contention ? 256 : 1) * 64 * sizeof(float),
        .usage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT,
    };
    VkBuffer result;
    check(vkCreateBuffer(device, &bufferInfo, NULL, &result), "vkCreateBuffer");
    VkMemoryRequirements requirements;
    vkGetBufferMemoryRequirements(device, result, &requirements);
    VkPhysicalDeviceMemoryProperties memory;
    vkGetPhysicalDeviceMemoryProperties(physical, &memory);
    uint32_t type = 0;
    while (type < memory.memoryTypeCount && !(requirements.memoryTypeBits & (1u << type))) {
        ++type;
    }
    const VkMemoryAllocateInfo allocateInfo = {
        .sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO,
        .allocationSize = requirements.size,
        .memoryTypeIndex = type,
    };
    VkDeviceMemory resultMemory;
    check(vkAllocateMemory(device, &allocateInfo, NULL, &resultMemory), "vkAllocateMemory");
    vkBindBufferMemory(device, result, resultMemory, 0);

    const VkDescriptorSetLayoutBinding binding = {
        .binding = 0,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .descriptorCount = 1,
        .stageFlags = VK_SHADER_STAGE_COMPUTE_BIT,
    };
    const VkDescriptorSetLayoutCreateInfo setLayoutInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO,
        .bindingCount = 1,
        .pBindings = &binding,
    };
    VkDescriptorSetLayout setLayout;
    check(vkCreateDescriptorSetLayout(device, &setLayoutInfo, NULL, &setLayout), "vkCreateDescriptorSetLayout");
    const VkPushConstantRange push = { VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(uint32_t) };
    const VkPipelineLayoutCreateInfo layoutInfo = {
        .sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO,
        .setLayoutCount = 1,
        .pSetLayouts = &setLayout,
        .pushConstantRangeCount = 1,
        .pPushConstantRanges = &push,
    };
    check(vkCreatePipelineLayout(device, &layoutInfo, NULL, &pipelineLayout), "vkCreatePipelineLayout");

    const VkDescriptorPoolSize poolSize = { VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1 };
    const VkDescriptorPoolCreateInfo poolInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO,
        .maxSets = 1,
        .poolSizeCount = 1,
        .pPoolSizes = &poolSize,
    };
    VkDescriptorPool pool;
    check(vkCreateDescriptorPool(device, &poolInfo, NULL, &pool), "vkCreateDescriptorPool");
    const VkDescriptorSetAllocateInfo setInfo = {
        .sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO,
        .descriptorPool = pool,
        .descriptorSetCount = 1,
        .pSetLayouts = &setLayout,
    };
    check(vkAllocateDescriptorSets(device, &setInfo, &descriptorSet), "vkAllocateDescriptorSets");
    const VkDescriptorBufferInfo resultInfo = { result, 0, VK_WHOLE_SIZE };
    const VkWriteDescriptorSet write = {
        .sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET,
        .dstSet = descriptorSet,
        .descriptorCount = 1,
        .descriptorType = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,
        .pBufferInfo = &resultInfo,
    };
    vkUpdateDescriptorSets(device, 1, &write, 0, NULL);

    const VkShaderModuleCreateInfo moduleInfo = {
        .sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO,
        .codeSize = contention ? sizeof(contentionShaderCode) : sizeof(shaderCode),
        .pCode = contention ? contentionShaderCode : shaderCode,
    };
    VkShaderModule module;
    check(vkCreateShaderModule(device, &moduleInfo, NULL, &module), "vkCreateShaderModule");
    const VkComputePipelineCreateInfo pipelineInfo = {
        .sType = VK_STRUCTURE_TYPE_COMPUTE_PIPELINE_CREATE_INFO,
        .stage = {
            .sType = VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO,
            .stage = VK_SHADER_STAGE_COMPUTE_BIT,
            .module = module,
            .pName = "main",
        },
        .layout = pipelineLayout,
    };
    check(vkCreateComputePipelines(device, VK_NULL_HANDLE, 1, &pipelineInfo, NULL, &pipeline), "vkCreateComputePipelines");

    const VkCommandPoolCreateInfo commandPoolInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO,
        .flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT,
        .queueFamilyIndex = (uint32_t)chosen,
    };
    check(vkCreateCommandPool(device, &commandPoolInfo, NULL, &commandPool), "vkCreateCommandPool");
    const VkCommandBufferAllocateInfo commandInfo = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO,
        .commandPool = commandPool,
        .level = VK_COMMAND_BUFFER_LEVEL_PRIMARY,
        .commandBufferCount = 1,
    };
    check(vkAllocateCommandBuffers(device, &commandInfo, &commandBuffer), "vkAllocateCommandBuffers");
    const VkExportFenceCreateInfo exportInfoFence = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_FENCE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    const VkFenceCreateInfo fenceInfo = {
        .sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO,
        .pNext = getFenceFd ? &exportInfoFence : NULL,
        .flags = VK_FENCE_CREATE_SIGNALED_BIT,
    };
    check(vkCreateFence(device, &fenceInfo, NULL, &fence), "vkCreateFence");
    if (getFenceFd || contention) return;

    // A semaphore exportable as a sync_file: the "rendering" fence.
    const VkExportSemaphoreCreateInfo exportInfo = {
        .sType = VK_STRUCTURE_TYPE_EXPORT_SEMAPHORE_CREATE_INFO,
        .handleTypes = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    const VkSemaphoreCreateInfo semaphoreInfo = { .sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO, .pNext = &exportInfo };
    check(vkCreateSemaphore(device, &semaphoreInfo, NULL, &semaphore), "vkCreateSemaphore");
}

// Launches the slow job. With exportFence, returns its sync_file (not signaled
// yet); without, waits for it to finish.
static double gpuDurationMs(void)
{
    uint64_t values[2];
    check(vkGetQueryPoolResults(device, timing, 0, 2, sizeof(values), values, sizeof(uint64_t), VK_QUERY_RESULT_64_BIT),
        "GPU timestamp results");
    const uint64_t mask = timestampBits == 64 ? UINT64_MAX : (1ull << timestampBits) - 1;
    return ((values[1] - values[0]) & mask) * timestampPeriod / 1e6;
}

static void finishJob(void)
{
    // Exporting SYNC_FD resets the fence. Wait for the previous submission
    // before reusing its command buffer and reading its timestamps.
    if (getFenceFd)
        check(vkQueueWaitIdle(queue), "wait for exported GPU job");
    else
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "wait GPU fence");
    if (jsonOutput && pendingFrame) {
        const double duration = gpuDurationMs();
        if (contention)
            loadGpuNs += (uint64_t)(duration * 1e6 + .5);
        else
            printf("{\"event\":\"gpu-complete\",\"frame\":%" PRIu64 ",\"gpu_duration_ms\":%.6f,"
                   "\"submitted_monotonic_ns\":%" PRIu64 ",\"observed_monotonic_ns\":%.0f}\n",
                pendingFrame, duration, pendingSubmitNs, nowMs() * 1e6);
        ++completedJobs;
        pendingFrame = 0;
    }
}

static int runJob(bool exportFence, bool measured)
{
    finishJob();
    vkResetFences(device, 1, &fence);
    vkResetCommandBuffer(commandBuffer, 0);
    const VkCommandBufferBeginInfo begin = {
        .sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO,
        .flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT,
    };
    vkBeginCommandBuffer(commandBuffer, &begin);
    if (jsonOutput) {
        vkCmdResetQueryPool(commandBuffer, timing, 0, 2);
        vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, timing, 0);
    }
    vkCmdBindPipeline(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipeline);
    vkCmdBindDescriptorSets(commandBuffer, VK_PIPELINE_BIND_POINT_COMPUTE, pipelineLayout, 0, 1, &descriptorSet, 0, NULL);
    // A single 150 ms compute dispatch can starve a separate compositor
    // graphics queue on drivers without fine-grained preemption. Splitting
    // the same calibrated work into short dispatches leaves scheduling points
    // for the compositor without signaling the final acquire fence early.
    // A barrier orders repeated writes to the result buffer.
    uint32_t per_dispatch = iterations / dispatches;
    uint32_t remainder = iterations % dispatches;
    for (uint32_t i = 0; i < dispatches; ++i) {
        uint32_t count = per_dispatch + (i < remainder ? 1 : 0);
        vkCmdPushConstants(commandBuffer, pipelineLayout, VK_SHADER_STAGE_COMPUTE_BIT, 0, sizeof(count), &count);
        vkCmdDispatch(commandBuffer, contention ? 256 : 1, 1, 1);
        if (i + 1 < dispatches) {
            const VkMemoryBarrier barrier = {
                .sType = VK_STRUCTURE_TYPE_MEMORY_BARRIER,
                .srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
                .dstAccessMask = VK_ACCESS_SHADER_WRITE_BIT,
            };
            vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                                 VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 1, &barrier, 0, NULL, 0, NULL);
        }
    }
    if (jsonOutput) vkCmdWriteTimestamp(commandBuffer, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, timing, 1);
    vkEndCommandBuffer(commandBuffer);
    const VkSubmitInfo submit = {
        .sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
        .commandBufferCount = 1,
        .pCommandBuffers = &commandBuffer,
        .signalSemaphoreCount = exportFence && !getFenceFd ? 1 : 0,
        .pSignalSemaphores = &semaphore,
    };
    const uint64_t submitted = measured ? nowNs() : 0;
    check(vkQueueSubmit(queue, 1, &submit, fence), "vkQueueSubmit");
    if (measured) {
        pendingFrame = ++submittedJobs;
        pendingSubmitNs = submitted;
    }
    if (!exportFence) {
        check(vkWaitForFences(device, 1, &fence, VK_TRUE, UINT64_MAX), "wait calibration fence");
        return -1;
    }
    int fd = -1;
    if (getFenceFd) {
        const VkFenceGetFdInfoKHR info = {
            .sType = VK_STRUCTURE_TYPE_FENCE_GET_FD_INFO_KHR,
            .fence = fence,
            .handleType = VK_EXTERNAL_FENCE_HANDLE_TYPE_SYNC_FD_BIT,
        };
        check(getFenceFd(device, &info, &fd), "vkGetFenceFdKHR");
        return fd;
    }
    const VkSemaphoreGetFdInfoKHR getFd = {
        .sType = VK_STRUCTURE_TYPE_SEMAPHORE_GET_FD_INFO_KHR,
        .semaphore = semaphore,
        .handleType = VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_SYNC_FD_BIT,
    };
    check(getSemaphoreFd(device, &getFd, &fd), "vkGetSemaphoreFdKHR");
    return fd;
}

static double calibrationWallMs;

static double calibrationSample(uint32_t count, void *context)
{
    (void)context;
    iterations = count;
    const double start = nowMs();
    runJob(false, false);
    calibrationWallMs = nowMs() - start;
    // Match the audit's clock domain: host scheduling, submission and fence
    // wake-up costs must not replace the requested GPU work.
    return jsonOutput ? gpuDurationMs() : calibrationWallMs;
}

// Freeze the work before creating the measured surface; never tune it from
// foreground results or adapt it during a measurement window.
static void calibrate(double targetMs)
{
    struct GpuCalibration result;
    if (!gpu_calibrate(targetMs, dispatches, calibrationSample, NULL, &result))
        die("GPU delay calibration did not converge within the supported sample/iteration limits");
    iterations = result.iterations;
    if (jsonOutput)
        printf("{\"event\":\"calibrated\",\"iterations\":%u,\"dispatches\":%u,\"wall_duration_ms\":%.6f,"
               "\"gpu_duration_ms\":%.6f,\"clock\":\"gpu-timestamps\",\"samples\":%u}\n",
            iterations, dispatches, calibrationWallMs, result.duration_ms, result.samples);
    else
        printf("GPU job: %u iterations over %u dispatches, %.0f ms\n", iterations, dispatches, result.duration_ms);
    fflush(stdout);
}

// -------------------------------------------------------------- buffers --

static void setupBuffers(void)
{
    // CPU-painted DMA-BUFs are never Vulkan render targets. Requiring
    // GBM_BO_USE_RENDERING as well as LINEAR needlessly rejects formats on
    // drivers that cannot render to linear buffers (notably NVIDIA).
    const uint32_t usage = GBM_BO_USE_LINEAR;
    const char* backend = gbm_device_get_backend_name(gbm);
    fprintf(stderr, "vela-slowgpu: GBM backend=%s, usage=0x%x (LINEAR only)\n",
            backend ? backend : "unknown", usage);
    for (int i = 0; i < BUFFERS; ++i) {
        struct Buffer* b = &buffers[i];
        errno = 0;
        b->bo = gbm_bo_create(gbm, WIDTH, HEIGHT, GBM_FORMAT_XRGB8888, usage);
        if (!b->bo) {
            fprintf(stderr, "vela-slowgpu: gbm_bo_create buffer %d failed: %s (errno=%d)\n",
                    i, strerror(errno), errno);
            die("gbm_bo_create");
        }
        b->fd = gbm_bo_get_fd(b->bo);
        // With GBM_BO_USE_LINEAR the layout is linear even when GBM doesn't
        // say so (an implicit modifier, which Vela doesn't accept).
        uint64_t linear = gbm_bo_get_modifier(b->bo);
        if (linear == DRM_FORMAT_MOD_INVALID) {
            linear = DRM_FORMAT_MOD_LINEAR;
        }
        struct zwp_linux_buffer_params_v1* params = zwp_linux_dmabuf_v1_create_params(dmabufManager);
        zwp_linux_buffer_params_v1_add(params, b->fd, 0, gbm_bo_get_offset(b->bo, 0), gbm_bo_get_stride(b->bo),
                                       (uint32_t)(linear >> 32), (uint32_t)linear);
        b->wl = zwp_linux_buffer_params_v1_create_immed(params, WIDTH, HEIGHT, GBM_FORMAT_XRGB8888, 0);
        zwp_linux_buffer_params_v1_destroy(params);
        wl_buffer_add_listener(b->wl, &bufferListener, b);
    }
}

static void fill(struct Buffer* b, uint32_t color)
{
    uint32_t stride = 0;
    void* mapping = NULL;
    errno = 0;
    uint32_t* pixels = gbm_bo_map(b->bo, 0, 0, WIDTH, HEIGHT, GBM_BO_TRANSFER_WRITE, &stride, &mapping);
    if (!pixels) {
        fprintf(stderr, "vela-slowgpu: gbm_bo_map failed: %s (errno=%d)\n", strerror(errno), errno);
        die("gbm_bo_map");
    }
    for (int y = 0; y < HEIGHT; ++y) {
        uint32_t* row = (uint32_t*)((uint8_t*)pixels + (size_t)y * stride);
        for (int x = 0; x < WIDTH; ++x) {
            row[x] = color;
        }
    }
    gbm_bo_unmap(b->bo, mapping);
}

static struct Buffer* freeBuffer(unsigned frame)
{
    if (implicitSync) {
        for (;;) {
            for (int i = 0; i < BUFFERS; ++i) {
                if (!buffers[i].busy) {
                    return &buffers[i];
                }
            }
            if (wl_display_dispatch(wl_proxy_get_display((struct wl_proxy*)surface)) < 0) {
                die("connection lost");
            }
        }
    }
    // Explicit: taking turns, waiting for the release (the compositor signals
    // it when it has finished reading and has a newer buffer).
    struct Buffer* b = &buffers[frame % BUFFERS];
    if (b->releasePoint) {
        uint64_t point = b->releasePoint;
        const int64_t deadline = (int64_t)(nowMs() * 1e6) + 5 * 1000000000LL;
        if (drmSyncobjTimelineWait(drmFd, &releaseHandle, &point, 1, deadline, DRM_SYNCOBJ_WAIT_FLAGS_WAIT_FOR_SUBMIT,
                                   NULL)) {
            die("the compositor doesn't release the buffer");
        }
    }
    return b;
}

static void presentedOutput(void *data, struct wp_presentation_feedback *feedback, struct wl_output *output)
{
}
static void producerPresent(void *data, struct wp_presentation_feedback *feedback, uint32_t hi, uint32_t lo,
    uint32_t ns, uint32_t refresh, uint32_t seqHi, uint32_t seqLo, uint32_t flags)
{
    uint64_t *frame = data;
    ++producerPresented;
    printf("{\"event\":\"producer-presented\",\"frame\":%" PRIu64 ",\"received_monotonic_ns\":%.0f,\"flags\":%u}\n",
        *frame, nowMs() * 1e6, flags);
    wp_presentation_feedback_destroy(feedback);
    free(frame);
}
static void producerDiscard(void *data, struct wp_presentation_feedback *feedback)
{
    uint64_t *frame = data;
    ++producerDiscarded;
    printf("{\"event\":\"producer-discarded\",\"frame\":%" PRIu64 ",\"received_monotonic_ns\":%.0f}\n", *frame,
        nowMs() * 1e6);
    wp_presentation_feedback_destroy(feedback);
    free(frame);
}
static const struct wp_presentation_feedback_listener producerFeedback = { presentedOutput, producerPresent,
    producerDiscard };

static void requirePendingAcquire(int fd)
{
    // Vulkan may export -1 for an already signaled semaphore payload.
    if (fd < 0) die("GPU acquire was already ready");
    struct pollfd acquire = { fd, POLLIN, 0 };
    int result;
    do {
        result = poll(&acquire, 1, 0);
    } while (result < 0 && errno == EINTR);
    if (result != 0) die("GPU acquire is ready or could not be verified");
}

static void flushPendingCommit(struct wl_display *display, int syncFile)
{
    while (wl_display_flush(display) < 0) {
        if (errno != EAGAIN) die("Wayland commit flush failed");
        struct pollfd fds[] = { { wl_display_get_fd(display), POLLOUT, 0 }, { syncFile, POLLIN, 0 } };
        int ready = poll(fds, 2, -1); // The process watchdog also bounds this wait.
        if (ready < 0 && errno == EINTR) continue;
        if (ready < 0 || (fds[0].revents & (POLLERR | POLLHUP | POLLNVAL)))
            die("Wayland connection lost while flushing commit");
        if (fds[1].revents) die("GPU acquire became ready before the Wayland commit flushed");
    }
    // This proves the acquire was pending at the client-side flush. The time
    // when the compositor processes the request is outside this observation.
    requirePendingAcquire(syncFile);
}

static void draw(struct wl_display *display, int *pendingFence)
{
    static const uint32_t colors[] = { 0xffd04040, 0xff40b040, 0xff4060d0, 0xffd0b040 };
    static unsigned frame;
    struct Buffer* b = freeBuffer(frame);
    fill(b, colors[desktopLoad ? 0 : frame % 4]);
    ++frame;

    const int syncFile = runJob(true, jsonOutput);
    if (jsonOutput) requirePendingAcquire(syncFile);
    if (implicitSync) {
        struct dma_buf_import_sync_file request = { .flags = DMA_BUF_SYNC_WRITE, .fd = syncFile };
        if (ioctl(b->fd, DMA_BUF_IOCTL_IMPORT_SYNC_FILE, &request) != 0) {
            die("DMA_BUF_IOCTL_IMPORT_SYNC_FILE");
        }
        b->busy = 1;
    } else {
        const uint64_t acquire = nextPoint++;
        uint32_t temporary = 0;
        if (drmSyncobjCreate(drmFd, 0, &temporary) || drmSyncobjImportSyncFile(drmFd, temporary, syncFile)
            || drmSyncobjTransfer(drmFd, acquireHandle, acquire, temporary, 0, 0)) {
            die("fence into the timeline");
        }
        drmSyncobjDestroy(drmFd, temporary);
        b->releasePoint = nextPoint++;
        wp_linux_drm_syncobj_surface_v1_set_acquire_point(syncobjSurface, acquireTimeline, (uint32_t)(acquire >> 32),
                                                          (uint32_t)acquire);
        wp_linux_drm_syncobj_surface_v1_set_release_point(syncobjSurface, releaseTimeline,
                                                          (uint32_t)(b->releasePoint >> 32), (uint32_t)b->releasePoint);
    }
    wl_surface_attach(surface, b->wl, 0, 0);
    wl_surface_damage_buffer(surface, 0, 0, WIDTH, HEIGHT);
    wl_callback_add_listener(wl_surface_frame(surface), &frameListener, NULL);
    if (jsonOutput) {
        uint64_t *id = malloc(sizeof(*id));
        if (!id) die("feedback allocation");
        *id = pendingFrame;
        wp_presentation_feedback_add_listener(wp_presentation_feedback(presentation, surface), &producerFeedback, id);
        requirePendingAcquire(syncFile);
    }
    wl_surface_commit(surface);
    if (jsonOutput) {
        flushPendingCommit(display, syncFile);
        printf("{\"event\":\"producer-commit\",\"frame\":%" PRIu64 ",\"monotonic_ns\":%" PRIu64
               ",\"fence_pending\":true}\n",
            pendingFrame, nowNs());
    }
    if (pendingFence) {
        *pendingFence = syncFile;
    } else {
        close(syncFile);
    }
    frameDue = 0;
}

static struct wp_linux_drm_syncobj_timeline_v1* newTimeline(uint32_t* handle)
{
    int fd = -1;
    if (drmSyncobjCreate(drmFd, 0, handle) || drmSyncobjHandleToFD(drmFd, *handle, &fd)) {
        die("timeline syncobj");
    }
    struct wp_linux_drm_syncobj_timeline_v1* timeline = wp_linux_drm_syncobj_manager_v1_import_timeline(syncobjManager, fd);
    close(fd);
    return timeline;
}

static void loadSample(void)
{
    uint64_t now = (uint64_t)(nowMs() * 1e6);
    printf("{\"event\":\"gpu-load-sample\",\"sequence\":%" PRIu64 ",\"jobs\":%" PRIu64 ",\"gpu_time_ns\":%" PRIu64
           ",\"last_submit_ns\":%" PRIu64 ",\"monotonic_ns\":%" PRIu64 "}\n",
        ++loadSequence, completedJobs, loadGpuNs, pendingSubmitNs, now);
    loadLastSample = now;
}
static void runContention(struct wl_display *display)
{
    while (!stopping) {
        runJob(false, true);
        finishJob();
        uint64_t now = (uint64_t)(nowMs() * 1e6);
        if (!loadSequence || now - loadLastSample >= 500000000ull) loadSample();
        while (wl_display_prepare_read(display) != 0)
            if (wl_display_dispatch_pending(display) < 0) die("Wayland connection lost");
        if (wl_display_flush(display) < 0 && errno != EAGAIN) {
            wl_display_cancel_read(display);
            die("Wayland connection lost");
        }
        struct pollfd fds[2] = { { STDIN_FILENO, POLLIN, 0 }, { wl_display_get_fd(display), POLLIN, 0 } };
        int polled = poll(fds, 2, 0);
        if (polled < 0) {
            wl_display_cancel_read(display);
            if (errno == EINTR) continue;
            die("contention poll");
        }
        if (fds[1].revents & (POLLHUP | POLLERR | POLLNVAL)) {
            wl_display_cancel_read(display);
            die("Wayland connection lost");
        }
        if (fds[1].revents & POLLIN) {
            if (wl_display_read_events(display) < 0) die("Wayland connection lost");
        } else
            wl_display_cancel_read(display);
        if (wl_display_dispatch_pending(display) < 0 || wl_display_get_error(display)) die("Wayland connection lost");
        if (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            char byte;
            if (read(0, &byte, 1) == 0) break;
            die("stdin accepts EOF only");
        }
    }
    loadSample();
    printf("{\"event\":\"gpu-load-summary\",\"complete\":%s,\"submitted\":%" PRIu64 ",\"completed\":%" PRIu64
           ",\"monotonic_ns\":%.0f}\n",
        stopping ? "false" : "true", submittedJobs, completedJobs, nowMs() * 1e6);
    vkDeviceWaitIdle(device);
}

static void configureWindow(struct wl_display *display, const char *title)
{
    configured = 0;
    xdgSurface = xdg_wm_base_get_xdg_surface(wmBase, surface);
    xdg_surface_add_listener(xdgSurface, &surfaceListener, NULL);
    toplevel = xdg_surface_get_toplevel(xdgSurface);
    xdg_toplevel_add_listener(toplevel, &toplevelListener, NULL);
    xdg_toplevel_set_title(toplevel, title);
    xdg_toplevel_set_app_id(toplevel, "vela.slowgpu");
    if (wantFullscreen) {
        xdg_toplevel_set_fullscreen(toplevel, NULL);
    }
    wl_surface_commit(surface);
    while (!configured) {
        if (wl_display_dispatch(display) < 0) die("Wayland connection lost during configure");
    }
}

int main(int argc, char* argv[])
{
    double targetMs = 150.0;
    int monolithic = 0;
    bool remap = false;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--contention")) {
            contention = 1;
        } else if (!strcmp(argv[i], "--implicit")) {
            implicitSync = 1;
        } else if (!strcmp(argv[i], "--remap")) {
            remap = true;
        } else if (!strcmp(argv[i], "--fullscreen")) {
            wantFullscreen = 1;
        } else if (!strcmp(argv[i], "--monolithic")) {
            monolithic = 1;
        } else if (!strcmp(argv[i], "--json")) {
            jsonOutput = 1;
        } else if (!strcmp(argv[i], "--until-stdin-eof")) {
            untilEof = 1;
        } else if (!strcmp(argv[i], "--timeout")) {
            if (++i == argc) return 2;
            char *end = NULL;
            errno = 0;
            unsigned long value = strtoul(argv[i], &end, 10);
            if (errno || !*argv[i] || *end || value < 1 || value > 240) return 2;
            timeoutSeconds = (unsigned)value;
        } else if (!strcmp(argv[i], "--desktop-load")) {
            desktopLoad = 1;
        } else if (!strcmp(argv[i], "--help")) {
            puts("Usage: vela-slowgpu [MS] [--implicit] [--remap] [--fullscreen] [--monolithic] [--json "
                 "--until-stdin-eof "
                 "[--timeout 1..240]] [--contention] [--desktop-load]\n"
                 "JSON mode: bounded startup/runtime, GPU timestamps and fixed synchronization evidence.\n"
                 "Calibration: gpu-timestamp-calibration-v1 (bounded convergence before measurement).\n"
                 "Acquire evidence: pending-after-client-flush-v1. Device metadata: vulkan-driver-identity-v1.");
            return 0;
        } else {
            char *end = NULL;
            errno = 0;
            double value = strtod(argv[i], &end);
            if (errno || !*argv[i] || *end || !isfinite(value) || value < 1 || value > 1000) {
                fprintf(stderr,
                    "usage: vela-slowgpu [MS] [--implicit] [--remap] [--fullscreen] [--monolithic] [--json "
                    "--until-stdin-eof]\n");
                return 2;
            }
            targetMs = value;
        }
    }
    if (!isfinite(targetMs) || targetMs < 1 || targetMs > 1000 || jsonOutput != untilEof) return 2;
    if (remap && jsonOutput) return 2;
    if (desktopLoad && (!jsonOutput || contention || wantFullscreen || monolithic)) return 2;
    if (contention) {
        if (!jsonOutput || implicitSync || wantFullscreen || monolithic || targetMs != 150.) return 2;
        targetMs = 5.;
    }
    requestedDelay = targetMs;
    if (jsonOutput) {
        WIDTH = 1024;
        HEIGHT = 640;
        setvbuf(stdout, NULL, _IOLBF, 0);
        signal(SIGTERM, terminate);
        signal(SIGINT, terminate);
        signal(SIGALRM, expired);
        alarm(timeoutSeconds);
    }

    struct wl_display* display = wl_display_connect(NULL);
    if (!display) {
        die("no Wayland compositor");
    }
    wl_registry_add_listener(wl_display_get_registry(display), &registryListener, NULL);
    wl_display_roundtrip(display);
    if (!compositor || !wmBase || !dmabufManager) {
        die("mancano wl_compositor, xdg_wm_base o linux-dmabuf v4");
    }
    if (!contention && !implicitSync && !syncobjManager) {
        die("the compositor doesn't offer linux-drm-syncobj-v1");
    }
    if (jsonOutput && !contention && !presentation) die("presentation-time is required for visible producer evidence");
    struct zwp_linux_dmabuf_feedback_v1* feedback = zwp_linux_dmabuf_v1_get_default_feedback(dmabufManager);
    zwp_linux_dmabuf_feedback_v1_add_listener(feedback, &feedbackListener, NULL);
    wl_display_roundtrip(display);
    zwp_linux_dmabuf_feedback_v1_destroy(feedback);
    if (!haveMainDevice) {
        die("the dmabuf feedback doesn't name the device");
    }
    drmDevice* drm = NULL;
    if (drmGetDeviceFromDevId(mainDevice, 0, &drm) || !(drm->available_nodes & (1 << DRM_NODE_RENDER))) {
        die("the compositor's render node wasn't found");
    }
    drmFd = open(drm->nodes[DRM_NODE_RENDER], O_RDWR | O_CLOEXEC);
    drmFreeDevice(&drm);
    if (drmFd < 0) {
        die("opening the render node");
    }
    progress("initializing Vulkan");
    setupVulkan();
    // A VirGL buffer can abort Venus on import. Match Vela's client default
    // even when a test runner launches this process outside the desktop.
    if (getFenceFd && setenv("MESA_LOADER_DRIVER_OVERRIDE", "zink", 0) != 0) die("setting the Venus GBM driver");
    if (!contention) {
        gbm = gbm_create_device(drmFd);
        if (!gbm) die("gbm_create_device");
    }
    // Leave <= 20 ms jobs as-is (resource and scanout suites); only slow
    // producer tests need a cooperative schedule. The calibration measures
    // the actual multi-dispatch workload, including barriers and overhead.
    if (!monolithic && targetMs > 20.0) {
        uint32_t wanted = (uint32_t)(targetMs / 3.0 + 0.5);
        dispatches = wanted > 64 ? 64 : wanted;
    }
    progress("calibrating compute workload");
    calibrate(targetMs);
    if (contention) {
        runContention(display);
        return 0;
    }
    progress("allocating linear DMA-BUFs");
    setupBuffers();
    progress("creating Wayland toplevel");

    xdg_wm_base_add_listener(wmBase, &wmBaseListener, NULL);
    surface = wl_compositor_create_surface(compositor);
    if (!implicitSync) {
        syncobjSurface = wp_linux_drm_syncobj_manager_v1_get_surface(syncobjManager, surface);
        acquireTimeline = newTimeline(&acquireHandle);
        releaseTimeline = newTimeline(&releaseHandle);
    }
    configureWindow(display, "vela-slowgpu");
    if (remap) {
        // Map the first role, then hide with one more frame in flight.
        draw(display, NULL);
        while (!frameDue) {
            if (wl_display_dispatch(display) < 0) die("Wayland connection lost before remap");
        }
        int pendingFence;
        draw(display, &pendingFence);
        xdg_toplevel_destroy(toplevel);
        xdg_surface_destroy(xdgSurface);
        wl_surface_attach(surface, NULL, 0, 0);
        wl_surface_commit(surface);
        configureWindow(display, "vela-slowgpu reopened");
        // The second role has received its configure, so the compositor
        // handled the detach while the previous frame was still in flight.
        requirePendingAcquire(pendingFence);
        close(pendingFence);
        frameDue = 1;
    }
    progress("Wayland toplevel configured; submitting first frame");

    while (running && !stopping) {
        if (frameDue) {
            draw(display, NULL);
        }
        if (!jsonOutput) {
            if (wl_display_dispatch(display) < 0) break;
        } else {
            if (wl_display_dispatch_pending(display) < 0) die("Wayland dispatch failed");
            if (wl_display_flush(display) < 0 && errno != EAGAIN) die("Wayland flush failed");
            struct pollfd fds[] = { { wl_display_get_fd(display), POLLIN, 0 }, { STDIN_FILENO, POLLIN, 0 } };
            int result = poll(fds, 2, 50);
            if (result < 0) {
                if (errno == EINTR) continue;
                die("poll failed");
            }
            if (fds[0].revents & (POLLHUP | POLLERR | POLLNVAL)) die("Wayland connection lost");
            if ((fds[0].revents & POLLIN) && wl_display_dispatch(display) < 0) die("Wayland connection lost");
            if (fds[1].revents & (POLLERR | POLLNVAL)) die("stdin poll failed");
            if (fds[1].revents & (POLLHUP | POLLIN)) {
                char byte;
                ssize_t count = read(STDIN_FILENO, &byte, 1);
                if (count == 0) break;
                if (count < 0 && errno == EINTR) continue;
                if (count < 0) die("stdin read failed");
                die("stdin accepts EOF only");
            }
        }
    }
    if (jsonOutput) {
        finishJob();
        printf("{\"event\":\"producer-summary\",\"complete\":%s,\"submitted\":%" PRIu64 ",\"completed\":%" PRIu64
               ",\"presented\":%" PRIu64 ",\"discarded\":%" PRIu64 ",\"monotonic_ns\":%.0f}\n",
            !stopping && running ? "true" : "false", submittedJobs, completedJobs, producerPresented, producerDiscarded,
            nowMs() * 1e6);
    }
    vkDeviceWaitIdle(device);
    return 0;
}
