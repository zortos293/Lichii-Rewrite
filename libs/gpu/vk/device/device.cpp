#include "gpu/vk/device/device.hpp"

#include "base/log.hpp"
#include "gpu/vk/device/check.hpp"
#include "gpu/vk/device/surface.hpp"

#include <algorithm>
#include <array>
#include <mutex>

namespace lichii::gpu::vk {
namespace {

constexpr auto kPortability = "VK_KHR_portability_subset";

Capabilities Probe(const VolkInstanceTable& loader, VkPhysicalDevice physical) {
    Capabilities caps;
    caps.driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_PROPERTIES;
    caps.subgroup.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_PROPERTIES;
    caps.subgroup.pNext = &caps.driver;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &caps.subgroup;
    loader.vkGetPhysicalDeviceProperties2(physical, &properties);
    caps.properties = properties.properties;
    caps.subgroup.pNext = nullptr;

    caps.v13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    caps.v12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    caps.v12.pNext = &caps.v13;
    caps.v11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_1_FEATURES;
    caps.v11.pNext = &caps.v12;
    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &caps.v11;
    loader.vkGetPhysicalDeviceFeatures2(physical, &features);
    caps.features = features.features;
    caps.v11.pNext = caps.v12.pNext = nullptr;
    return caps;
}

void ProbeCustomBorderColors(const VolkInstanceTable& loader, VkPhysicalDevice physical, Capabilities& caps) {
    caps.custom_border_colors.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &caps.custom_border_colors;
    loader.vkGetPhysicalDeviceFeatures2(physical, &features);
    VkPhysicalDeviceCustomBorderColorPropertiesEXT border{};
    border.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_CUSTOM_BORDER_COLOR_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 properties{};
    properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    properties.pNext = &border;
    loader.vkGetPhysicalDeviceProperties2(physical, &properties);
    caps.max_custom_border_color_samplers = border.maxCustomBorderColorSamplers;
}

void ProbeFeedback(const VolkInstanceTable& loader, VkPhysicalDevice physical, Capabilities& caps) {
    VkPhysicalDeviceTransformFeedbackFeaturesEXT feedback{};
    feedback.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT;
    VkPhysicalDeviceFeatures2 features{};
    features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features.pNext = &feedback;
    loader.vkGetPhysicalDeviceFeatures2(physical, &features);
    if (feedback.transformFeedback) {
        caps.feedback.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &caps.feedback;
        loader.vkGetPhysicalDeviceProperties2(physical, &properties);
    }
}

std::optional<Queues> FindQueues(const VolkInstanceTable& loader, VkPhysicalDevice physical,
                                 VkSurfaceKHR surface) {
    u32 count{};
    loader.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    std::vector<VkQueueFamilyProperties> families(count);
    loader.vkGetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data());
    std::vector<VkBool32> support(count, VK_TRUE);
    for (u32 i = 0; surface && i < count; ++i) {
        Check(loader.vkGetPhysicalDeviceSurfaceSupportKHR(physical, i, surface, &support[i]),
              "surface support");
    }
    return SelectQueues(families, support);
}

} // namespace

std::expected<std::unique_ptr<Device>, Error> Device::Open(const host::NativeSurface& window,
                                                           Overrides ignore) {
    const auto native = Describe(window);
    if (!native.create) {
        return std::unexpected(Error{"native surface", VK_ERROR_INITIALIZATION_FAILED});
    }
    return Create(native, ignore);
}

std::expected<std::unique_ptr<Device>, Error> Device::OpenHeadless(Overrides ignore) {
    return Create({}, ignore);
}

std::expected<std::unique_ptr<Device>, Error> Device::Create(const Surface& native, Overrides ignore) try {
    static const auto init = volkInitialize();
    Check(init, "Vulkan loader");
    if (volkGetInstanceVersion() < VK_API_VERSION_1_3) {
        return std::unexpected(Error{"Vulkan 1.3 loader", VK_ERROR_INCOMPATIBLE_DRIVER});
    }
    std::unique_ptr<Device> owner{new Device};
    auto& self = *owner;
    const std::array extensions{VK_KHR_SURFACE_EXTENSION_NAME, native.extension};
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "Lichii";
    app.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    info.enabledExtensionCount = native.create ? extensions.size() : 0;
    info.ppEnabledExtensionNames = extensions.data();
    self.instance = CreateHandle<VkInstance>("create instance", vkCreateInstance, &info, nullptr);
    // volkLoadInstanceTable sets the global vkGetDeviceProcAddr used by volkLoadDeviceTable.
    static std::mutex tables;
    const std::lock_guard lock{tables};
    volkLoadInstanceTable(&self.loader, self.instance);
    if (native.create) {
        if (!self.loader.vkDestroySurfaceKHR || !self.loader.vkGetPhysicalDeviceSurfaceSupportKHR ||
            !self.loader.vkGetPhysicalDeviceSurfaceFormatsKHR ||
            !self.loader.vkGetPhysicalDeviceSurfaceCapabilitiesKHR) {
            throw Error{"surface entry points", VK_ERROR_EXTENSION_NOT_PRESENT};
        }
        self.surface =
            CreateHandle<VkSurfaceKHR>("create surface", native.create, self.instance, vkGetInstanceProcAddr);
    }
    self.Select(ignore);
    self.CreateDevice();
    return owner;
} catch (const Error& error) {
    return std::unexpected(error);
}

void Device::Select(Overrides ignore) {
    bool custom_border_colors{}, feedback{}, provoking{};
    const auto devices =
        Enumerate<VkPhysicalDevice>("physical devices", [&](u32* count, VkPhysicalDevice* data) {
            return loader.vkEnumeratePhysicalDevices(instance, count, data);
        });
    for (auto candidate : devices) {
        VkPhysicalDeviceProperties props{};
        loader.vkGetPhysicalDeviceProperties(candidate, &props);
        if (props.apiVersion < VK_API_VERSION_1_3 ||
            (physical && Preference(props.deviceType) <= Preference(caps.properties.deviceType))) {
            continue;
        }
        auto probe = Probe(loader, candidate);
        if (!probe.MeetsFloor()) {
            continue;
        }
        const auto extensions = Enumerate<VkExtensionProperties>(
            "device extensions", [&](u32* count, VkExtensionProperties* data) {
                return loader.vkEnumerateDeviceExtensionProperties(candidate, nullptr, count, data);
            });
        const auto has = [&](std::string_view name) {
            return std::ranges::any_of(extensions,
                                       [&](const auto& ext) { return ext.extensionName == name; });
        };
        const auto queues = FindQueues(loader, candidate, surface);
        if (!queues) {
            continue;
        }
        if (surface) {
            if (!has(VK_KHR_SWAPCHAIN_EXTENSION_NAME) || !SurfaceFormat(loader, candidate, surface)) {
                continue;
            }
            VkSurfaceCapabilitiesKHR support{};
            Check(loader.vkGetPhysicalDeviceSurfaceCapabilitiesKHR(candidate, surface, &support),
                  "surface capabilities");
            if (!(support.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
                continue;
            }
        }
        physical = candidate;
        caps = probe;
        families = *queues;
        portability = has(kPortability);
        custom_border_colors = has(VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME);
        feedback = has(VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME);
        provoking = has(VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME);
        for (const auto* extension :
             {VK_EXT_INDEX_TYPE_UINT8_EXTENSION_NAME, VK_KHR_INDEX_TYPE_UINT8_EXTENSION_NAME}) {
            if (has(extension)) {
                caps.index_type_uint8 = extension;
                break;
            }
        }
    }
    if (!physical) {
        throw Error{surface ? "no Vulkan 1.3 graphics/compute device with presentation and required features"
                            : "no Vulkan 1.3 graphics/compute device with required features",
                    VK_ERROR_FEATURE_NOT_PRESENT};
    }
    const auto& props = caps.properties;
    Log(LogLevel::Info, "Vulkan", "{}: {} ({})", props.deviceName, caps.driver.driverName,
        caps.driver.driverInfo);
    quirks = Quirks({caps.driver.driverID, props.driverVersion, props.deviceID, HostSystem()}, ignore);
    quirks.Report(props.deviceName);
    if (custom_border_colors) {
        ProbeCustomBorderColors(loader, physical, caps);
    }
    if (feedback) {
        ProbeFeedback(loader, physical, caps);
    }
    if (provoking) {
        caps.provoking.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_FEATURES_EXT;
        VkPhysicalDeviceFeatures2 features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &caps.provoking;
        loader.vkGetPhysicalDeviceFeatures2(physical, &features);
        VkPhysicalDeviceProvokingVertexPropertiesEXT modes{};
        modes.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROVOKING_VERTEX_PROPERTIES_EXT;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &modes;
        loader.vkGetPhysicalDeviceProperties2(physical, &properties);
        caps.feedback_preserves_fan = modes.transformFeedbackPreservesTriangleFanProvokingVertex;
    }
    if (caps.index_type_uint8) {
        VkPhysicalDeviceIndexTypeUint8FeaturesKHR indices{};
        indices.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_KHR;
        VkPhysicalDeviceFeatures2 features{};
        features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features.pNext = &indices;
        loader.vkGetPhysicalDeviceFeatures2(physical, &features);
        if (!indices.indexTypeUint8) {
            caps.index_type_uint8 = nullptr;
        }
    }
    caps.Apply(quirks);
}

void Device::CreateDevice() {
    const float priority = 1.0f;
    const auto queue = [&](u32 family) {
        VkDeviceQueueCreateInfo spec{};
        spec.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
        spec.queueFamilyIndex = family;
        spec.queueCount = 1;
        spec.pQueuePriorities = &priority;
        return spec;
    };
    const std::array queues{queue(families.graphics), queue(families.present)};
    VkPhysicalDeviceVulkan13Features v13{};
    v13.sType = caps.v13.sType;
    v13.synchronization2 = VK_TRUE;
    v13.dynamicRendering = VK_TRUE;
    v13.shaderDemoteToHelperInvocation = caps.v13.shaderDemoteToHelperInvocation;
    VkPhysicalDeviceVulkan12Features v12{};
    v12.sType = caps.v12.sType;
    v12.pNext = &v13;
    v12.shaderFloat16 = caps.v12.shaderFloat16;
    v12.timelineSemaphore = VK_TRUE;
    v12.bufferDeviceAddress = VK_TRUE;
    v12.shaderOutputLayer = caps.v12.shaderOutputLayer;
    VkPhysicalDeviceVulkan11Features v11{};
    v11.sType = caps.v11.sType;
    v11.pNext = &v12;
    v11.shaderDrawParameters = caps.v11.shaderDrawParameters;
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &v11;
    info.queueCreateInfoCount = families.graphics == families.present ? 1u : 2u;
    info.pQueueCreateInfos = queues.data();
    std::array<const char*, 6> extensions{};
    if (surface) {
        extensions[info.enabledExtensionCount++] = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    }
    if (portability) {
        extensions[info.enabledExtensionCount++] = kPortability;
    }
    if (caps.custom_border_colors.customBorderColors) {
        extensions[info.enabledExtensionCount++] = VK_EXT_CUSTOM_BORDER_COLOR_EXTENSION_NAME;
        v13.pNext = &caps.custom_border_colors;
    }
    VkPhysicalDeviceIndexTypeUint8FeaturesKHR indices{};
    if (caps.index_type_uint8) {
        extensions[info.enabledExtensionCount++] = caps.index_type_uint8;
        indices.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_INDEX_TYPE_UINT8_FEATURES_KHR;
        indices.indexTypeUint8 = VK_TRUE;
        indices.pNext = v13.pNext;
        v13.pNext = &indices;
    }
    VkPhysicalDeviceTransformFeedbackFeaturesEXT feedback{};
    if (caps.FeedbackStride()) {
        extensions[info.enabledExtensionCount++] = VK_EXT_TRANSFORM_FEEDBACK_EXTENSION_NAME;
        feedback.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_TRANSFORM_FEEDBACK_FEATURES_EXT;
        feedback.transformFeedback = VK_TRUE;
        feedback.pNext = v13.pNext;
        v13.pNext = &feedback;
    }
    auto provoking = caps.provoking;
    if (provoking.provokingVertexLast) {
        extensions[info.enabledExtensionCount++] = VK_EXT_PROVOKING_VERTEX_EXTENSION_NAME;
        provoking.pNext = v13.pNext;
        v13.pNext = &provoking;
    }
    info.ppEnabledExtensionNames = extensions.data();
    info.pEnabledFeatures = &caps.features;
    device = CreateHandle<VkDevice>("create device", loader.vkCreateDevice, physical, &info, nullptr);
    v11.pNext = v12.pNext = v13.pNext = nullptr;
    caps.v11 = v11;
    caps.v12 = v12;
    caps.v13 = v13;
    volkLoadDeviceTable(&api, device);
    if (!api.vkCmdBindTransformFeedbackBuffersEXT || !api.vkCmdBeginTransformFeedbackEXT ||
        !api.vkCmdEndTransformFeedbackEXT) {
        caps.feedback = {};
    }
    api.vkGetDeviceQueue(device, families.graphics, 0, &graphics);
    if (!surface) {
        return;
    }
    if (!api.vkCreateSwapchainKHR || !api.vkDestroySwapchainKHR || !api.vkGetSwapchainImagesKHR ||
        !api.vkAcquireNextImageKHR || !api.vkQueuePresentKHR) {
        throw Error{"swapchain entry points", VK_ERROR_EXTENSION_NOT_PRESENT};
    }
    api.vkGetDeviceQueue(device, families.present, 0, &present);
    VkCommandPoolCreateInfo pool_info{};
    pool_info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    pool_info.queueFamilyIndex = families.graphics;
    pool = CreateHandle<VkCommandPool>("create command pool", api.vkCreateCommandPool, device, &pool_info,
                                       nullptr);
    VkCommandBufferAllocateInfo allocate{};
    allocate.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocate.commandPool = pool;
    allocate.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocate.commandBufferCount = 1;
    Check(api.vkAllocateCommandBuffers(device, &allocate, &commands), "allocate commands");
    VkSemaphoreCreateInfo semaphore{};
    semaphore.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    acquired =
        CreateHandle<VkSemaphore>("acquire semaphore", api.vkCreateSemaphore, device, &semaphore, nullptr);
    VkFenceCreateInfo fence{};
    fence.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fence.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    submitted = CreateHandle<VkFence>("submission fence", api.vkCreateFence, device, &fence, nullptr);
}

Device::~Device() {
    if (device) {
        api.vkDeviceWaitIdle(device);
        ReleaseSwapchain();
        api.vkDestroyFence(device, submitted, nullptr);
        api.vkDestroySemaphore(device, acquired, nullptr);
        api.vkDestroyCommandPool(device, pool, nullptr);
        api.vkDestroyDevice(device, nullptr);
    }
    if (surface) {
        loader.vkDestroySurfaceKHR(instance, surface, nullptr);
    }
    if (instance) {
        loader.vkDestroyInstance(instance, nullptr);
    }
}

} // namespace lichii::gpu::vk
