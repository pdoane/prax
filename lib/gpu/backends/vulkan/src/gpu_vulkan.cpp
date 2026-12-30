// The Vulkan GPU backend: creating a device over the backend's own instance or the application's device, and the
// functions of pr/gpu_vulkan.h. The other sources of the backend implement the device's operations.

#include "pr/gpu_vulkan.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/count_of.h"
#include "pr/mem.h"
#include "pr/min_max.h"

#include "gpu/backends/vulkan/src/vulkan_commands.h"
#include "gpu/backends/vulkan/src/vulkan_memory.h"
#include "gpu/backends/vulkan/src/vulkan_pipeline.h"
#include "gpu/backends/vulkan/src/vulkan_pipeline_cache.h"
#include "gpu/backends/vulkan/src/vulkan_platform.h"
#include "gpu/backends/vulkan/src/vulkan_resources.h"
#include "gpu/backends/vulkan/src/vulkan_swap_chain.h"
#include "gpu/backends/vulkan/src/vulkan_video.h"

namespace pr_impl {

namespace {

const char* const kValidationLayer = "VK_LAYER_KHRONOS_validation";

// The SPIR-V targets that the build compiles shaders for (PR_SHADER_TARGETS). A device reads its target as an input
// attachment if it has dynamic rendering local read and the build compiles the local-read target. Otherwise it reads a
// copy of the target, which needs the baseline target. A build without the baseline needs local read on every device.
#if defined(PR_GPU_HAS_SPIRV)
constexpr bool kHasSpirv = true;
#else
constexpr bool kHasSpirv = false;
#endif
#if defined(PR_GPU_HAS_SPIRV_LOCAL_READ)
constexpr bool kHasSpirvLocalRead = true;
#else
constexpr bool kHasSpirvLocalRead = false;
#endif

// The PCI vendor id of NVIDIA's adapters.
constexpr uint32_t kNvidiaVendor = 0x10de;

// The device extensions that the backend needs, and those that it enables where the adapter has them. The extensions
// that an application's device has for the backend, whose bindless set and pipeline layout the backend takes over. A
// device of the backend's own needs neither: it goes without PrGpuFeatureFlag_Bindless, and binds slots with descriptor
// sets that it allocates.
constexpr VulkanExtensionFlags kApplicationExtensions = vulkanExtensionFlag(VulkanExtension_EXT_mutable_descriptor_type) |
    vulkanExtensionFlag(VulkanExtension_KHR_push_descriptor);
constexpr VulkanExtensionFlags kOptionalExtensions = vulkanExtensionFlag(VulkanExtension_KHR_swapchain) |
    vulkanExtensionFlag(VulkanExtension_KHR_push_descriptor);

// The extension of each codec that a device decodes, and its operation. A device decodes video where it has a codec's
// extension, with those that it depends on, and a queue family that decodes the codec.
struct VideoCodecExtension {
    VulkanExtension extension;
    VkVideoCodecOperationFlagBitsKHR operation;
};
constexpr VideoCodecExtension kVideoCodecExtensions[] = {
    {VulkanExtension_KHR_video_decode_h264, VK_VIDEO_CODEC_OPERATION_DECODE_H264_BIT_KHR},
    {VulkanExtension_KHR_video_decode_h265, VK_VIDEO_CODEC_OPERATION_DECODE_H265_BIT_KHR},
    {VulkanExtension_KHR_video_decode_av1, VK_VIDEO_CODEC_OPERATION_DECODE_AV1_BIT_KHR},
};

// Sets the features that the backend needs in `features`.
void require(VulkanFeatures& features) {
    VkPhysicalDeviceFeatures& core = features.features.features;
    core.samplerAnisotropy = VK_TRUE;
    core.independentBlend = VK_TRUE;
    core.drawIndirectFirstInstance = VK_TRUE;
    core.depthBiasClamp = VK_TRUE;
    core.fragmentStoresAndAtomics = VK_TRUE;
    // A shader may read a buffer at an index that a branch guards, and a driver's compiler may make the read before the
    // branch, as Arm's does. Without this, such a read at an index past the buffer's end can lose the device.
    core.robustBufferAccess = VK_TRUE;
    core.shaderStorageImageReadWithoutFormat = VK_TRUE;
    core.shaderStorageImageWriteWithoutFormat = VK_TRUE;
    features.vulkan11.shaderDrawParameters = VK_TRUE;
    features.vulkan11.multiview = VK_TRUE;
    VkPhysicalDeviceVulkan12Features& v12 = features.vulkan12;
    v12.timelineSemaphore = VK_TRUE;
    v12.scalarBlockLayout = VK_TRUE;
    features.vulkan13.dynamicRendering = VK_TRUE;
    features.vulkan13.synchronization2 = VK_TRUE;
    features.vulkan13.maintenance4 = VK_TRUE;
    // A fragment shader that discards its fragment demotes it to a helper invocation in SPIR-V.
    features.vulkan13.shaderDemoteToHelperInvocation = VK_TRUE;
}

// Sets the features that the backend enables each on its own where the adapter has it.
void optional(VulkanFeatures& features) {
    VkPhysicalDeviceFeatures& core = features.features.features;
    core.fillModeNonSolid = VK_TRUE;
    core.multiDrawIndirect = VK_TRUE;
    core.dualSrcBlend = VK_TRUE;
    core.textureCompressionBC = VK_TRUE;
    core.textureCompressionETC2 = VK_TRUE;
    core.textureCompressionASTC_LDR = VK_TRUE;
    core.shaderInt64 = VK_TRUE;
    core.shaderInt16 = VK_TRUE;
    features.vulkan12.shaderFloat16 = VK_TRUE;
    features.vulkan12.vulkanMemoryModel = VK_TRUE;
    features.vulkan12.vulkanMemoryModelDeviceScope = VK_TRUE;
    features.vulkan13.textureCompressionASTC_HDR = VK_TRUE;
}

// A feature of the interface that a device has where it enables a group of extensions and features, which the backend
// enables all together where the adapter has them all. A group that the build cannot use is never enabled.
struct FeatureGroup {
    PrGpuFeatureFlags flag;
    VulkanExtensionFlags extensions;
    void (*want)(VulkanFeatures& features);
    bool built;
};

// Draws read their target as an input attachment, with the SPIR-V of the local-read target.
constexpr FeatureGroup kTargetReads = {
    .flag = PrGpuFeatureFlag_TargetReads,
    .extensions = vulkanExtensionFlag(VulkanExtension_KHR_dynamic_rendering_local_read),
    .want = [](VulkanFeatures& features) { features.localRead.dynamicRenderingLocalRead = VK_TRUE; },
    .built = kHasSpirvLocalRead,
};

// Shaders read acceleration structures by their addresses, and builds read their geometry and instances by theirs.
constexpr FeatureGroup kRayQuery = {
    .flag = PrGpuFeatureFlag_RayQuery,
    .extensions = vulkanExtensionFlag(VulkanExtension_KHR_ray_query),
    .want = [](VulkanFeatures& features) {
        features.accelerationStructure.accelerationStructure = VK_TRUE;
        features.rayQuery.rayQuery = VK_TRUE;
        features.vulkan12.bufferDeviceAddress = VK_TRUE;
    },
    .built = true,
};

// Shaders reach every resource by its handle, through one set of mutable descriptors that is written while it is bound.
constexpr FeatureGroup kBindless = {
    .flag = PrGpuFeatureFlag_Bindless,
    .extensions = vulkanExtensionFlag(VulkanExtension_EXT_mutable_descriptor_type),
    .want = [](VulkanFeatures& features) {
        VkPhysicalDeviceVulkan12Features& v12 = features.vulkan12;
        v12.descriptorIndexing = VK_TRUE;
        v12.runtimeDescriptorArray = VK_TRUE;
        v12.descriptorBindingPartiallyBound = VK_TRUE;
        v12.descriptorBindingUpdateUnusedWhilePending = VK_TRUE;
        v12.descriptorBindingSampledImageUpdateAfterBind = VK_TRUE;
        v12.descriptorBindingStorageImageUpdateAfterBind = VK_TRUE;
        v12.descriptorBindingStorageBufferUpdateAfterBind = VK_TRUE;
        v12.shaderSampledImageArrayNonUniformIndexing = VK_TRUE;
        v12.shaderStorageImageArrayNonUniformIndexing = VK_TRUE;
        v12.shaderStorageBufferArrayNonUniformIndexing = VK_TRUE;
        features.mutableDescriptors.mutableDescriptorType = VK_TRUE;
    },
    .built = true,
};

constexpr const FeatureGroup* kFeatureGroups[] = {&kTargetReads, &kRayQuery, &kBindless};

// Returns the features of a group.
VulkanFeatures featuresOf(const FeatureGroup& group) {
    VulkanFeatures features{};
    group.want(features);
    return features;
}

// Returns true if a device of `extensions` and `features` has the whole of `group`.
bool hasGroup(const FeatureGroup& group, VulkanExtensionFlags extensions, const VulkanFeatures& features) {
    return group.built && vulkanExtensionsEnabled(group.extensions, extensions) != 0 &&
        vulkanFeaturesCover(features, featuresOf(group));
}

// Returns the flags of the groups whose extensions and features are all among those given.
PrGpuFeatureFlags groupsOf(VulkanExtensionFlags extensions, const VulkanFeatures& features) {
    PrGpuFeatureFlags groups = 0;
    for (const FeatureGroup* group : kFeatureGroups) {
        if (hasGroup(*group, extensions, features))
            groups |= group->flag;
    }
    return groups;
}

// Returns the extensions among `properties` that the backend knows.
VulkanExtensionFlags extensionsOf(const RawArray<VkExtensionProperties>& properties) {
    VulkanExtensionFlags extensions = 0;
    for (uint32_t i = 0; i < properties.count; ++i) {
        PrStringView name(properties.data[i].extensionName);
        extensions |= vulkanExtensionsNamed(&name, 1);
    }
    return extensions;
}

// The extensions that an adapter and the device's instance have of those that the backend knows, and the adapter's
// features of the structures that they allow.
struct Adapter {
    VulkanExtensionFlags extensions;
    VulkanFeatures features;
};

Adapter adapterOf(VulkanDevice* d, VkPhysicalDevice physical) {
    Adapter adapter{};
    uint32_t count = 0;
    d->vk.EnumerateDeviceExtensionProperties(physical, nullptr, &count, nullptr);
    RawArray<VkExtensionProperties> properties;
    properties.resize(count);
    d->vk.EnumerateDeviceExtensionProperties(physical, nullptr, &count, properties.data);
    adapter.extensions = (d->instanceExtensions | extensionsOf(properties)) & ~d->withheldExtensions;
    properties.reset();
    vulkanFeaturesLink(adapter.features, adapter.extensions);
    d->vk.GetPhysicalDeviceFeatures2(physical, &adapter.features.features);
    return adapter;
}

bool sameName(const char* a, const char* b) {
    size_t i = 0;
    while (a[i] == b[i] && a[i] != '\0')
        ++i;
    return a[i] == b[i];
}

VKAPI_ATTR VkBool32 VKAPI_CALL validationMessage(VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT types, const VkDebugUtilsMessengerCallbackDataEXT* data, void* context) {
    (void)types;
    VulkanDevice* d = static_cast<VulkanDevice*>(context);
    if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) != 0) {
        d->validationErrors.fetchAdd(1);
        vulkanLog("vulkan error: ", data->pMessage);
    } else if ((severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) != 0) {
        vulkanLog("vulkan warning: ", data->pMessage);
    }
    return VK_FALSE;
}

#define PR_VULKAN_LOAD_GLOBAL(name) \
    d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.GetInstanceProcAddr(nullptr, "vk" #name));
#define PR_VULKAN_LOAD_INSTANCE(name) \
    d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.GetInstanceProcAddr(d->instance, "vk" #name));
#define PR_VULKAN_LOAD_DEVICE(name) \
    d->vk.name = reinterpret_cast<PFN_vk##name>(d->vk.GetDeviceProcAddr(d->device, "vk" #name));
#define PR_VULKAN_LOAD_DEVICE_EXTENSION(extension, name) \
    if ((d->extensions & vulkanExtensionFlag(VulkanExtension_##extension)) != 0) \
        PR_VULKAN_LOAD_DEVICE(name)

void loadGlobal(VulkanDevice* d) {
    PR_VULKAN_GLOBAL_FUNCTIONS(PR_VULKAN_LOAD_GLOBAL)
}

void loadInstance(VulkanDevice* d) {
    PR_VULKAN_INSTANCE_FUNCTIONS(PR_VULKAN_LOAD_INSTANCE)
}

// Loads the device's functions, and those of the extensions that it enables.
void loadDevice(VulkanDevice* d) {
    PR_VULKAN_DEVICE_FUNCTIONS(PR_VULKAN_LOAD_DEVICE)
    PR_VULKAN_DEVICE_EXTENSION_FUNCTIONS(PR_VULKAN_LOAD_DEVICE_EXTENSION)
}

#undef PR_VULKAN_LOAD_GLOBAL
#undef PR_VULKAN_LOAD_INSTANCE
#undef PR_VULKAN_LOAD_DEVICE
#undef PR_VULKAN_LOAD_DEVICE_EXTENSION

// Creates the backend's own instance, with validation if `validation` and the layer is installed.
PrStatus createInstance(VulkanDevice* d, bool validation) {
    uint32_t version = VK_API_VERSION_1_0;
    if (d->vk.EnumerateInstanceVersion != nullptr)
        d->vk.EnumerateInstanceVersion(&version);
    if (version < VK_API_VERSION_1_3)
        return PrStatus_NotSupported;
    uint32_t count = 0;
    d->vk.EnumerateInstanceExtensionProperties(nullptr, &count, nullptr);
    RawArray<VkExtensionProperties> available;
    available.resize(count);
    d->vk.EnumerateInstanceExtensionProperties(nullptr, &count, available.data);
    VulkanExtensionFlags wanted = vulkanSurfaceExtensions() | vulkanExtensionFlag(VulkanExtension_EXT_debug_utils) |
        vulkanExtensionFlag(VulkanExtension_EXT_swapchain_colorspace);
    d->instanceExtensions = vulkanExtensionsEnabled(wanted, extensionsOf(available));
    available.reset();
    const char* names[VulkanExtension_Count];
    uint32_t nameCount = vulkanExtensionNames(d->instanceExtensions, VulkanExtensionLevel_Instance, names);

    RawArray<const char*> layers;
    if (validation) {
        d->vk.EnumerateInstanceLayerProperties(&count, nullptr);
        RawArray<VkLayerProperties> found;
        found.resize(count);
        d->vk.EnumerateInstanceLayerProperties(&count, found.data);
        for (uint32_t i = 0; i < found.count; ++i) {
            if (sameName(found.data[i].layerName, kValidationLayer))
                layers.push(kValidationLayer);
        }
        found.reset();
    }

    VkApplicationInfo application{};
    application.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    application.pEngineName = "Prax";
    application.apiVersion = VK_API_VERSION_1_3;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &application;
    info.enabledExtensionCount = nameCount;
    info.ppEnabledExtensionNames = names;
    info.enabledLayerCount = layers.count;
    info.ppEnabledLayerNames = layers.data;
    VkResult result = d->vk.CreateInstance(&info, nullptr, &d->instance);
    bool validated = layers.count != 0;
    layers.reset();
    if (result != VK_SUCCESS)
        return PrStatus_NotSupported;
    d->ownsInstance = true;
    loadInstance(d);
    if (validated && d->vk.CreateDebugUtilsMessengerEXT != nullptr) {
        VkDebugUtilsMessengerCreateInfoEXT messenger{};
        messenger.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
        messenger.messageSeverity =
            VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
        messenger.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
            VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
        messenger.pfnUserCallback = validationMessage;
        messenger.pUserData = d;
        d->vk.CreateDebugUtilsMessengerEXT(d->instance, &messenger, nullptr, &d->messenger);
    }
    return PrStatus_Ok;
}

// Returns the queue family of a device that draws and computes, or UINT32_MAX if it has none.
uint32_t queueFamilyOf(VulkanDevice* d, VkPhysicalDevice physical) {
    uint32_t count = 0;
    d->vk.GetPhysicalDeviceQueueFamilyProperties(physical, &count, nullptr);
    RawArray<VkQueueFamilyProperties> families;
    families.resize(count);
    d->vk.GetPhysicalDeviceQueueFamilyProperties(physical, &count, families.data);
    uint32_t found = UINT32_MAX;
    for (uint32_t i = 0; i < count && found == UINT32_MAX; ++i) {
        VkQueueFlags flags = families.data[i].queueFlags;
        if ((flags & VK_QUEUE_GRAPHICS_BIT) != 0 && (flags & VK_QUEUE_COMPUTE_BIT) != 0)
            found = i;
    }
    families.reset();
    return found;
}

// Returns true if `physical` has what the backend needs, which includes the features of target reads in a build without
// the baseline SPIR-V target.
bool suitable(VulkanDevice* d, VkPhysicalDevice physical) {
    VkPhysicalDeviceProperties properties;
    d->vk.GetPhysicalDeviceProperties(physical, &properties);
    if (properties.apiVersion < VK_API_VERSION_1_3 || queueFamilyOf(d, physical) == UINT32_MAX)
        return false;
    Adapter adapter = adapterOf(d, physical);
    VulkanFeatures required{};
    require(required);
    return vulkanFeaturesCover(adapter.features, required) &&
        (kHasSpirv || hasGroup(kTargetReads, adapter.extensions, adapter.features));
}

// Picks the adapter: the one at `index` if it is not negative, and otherwise the first suitable one of the kind that
// `preference` asks for, or the first suitable one.
PrStatus pickAdapter(VulkanDevice* d, int32_t index, PrGpuPreference preference) {
    VkPhysicalDeviceType preferred = VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU;
    if (preference == PrGpuPreference_LowPower)
        preferred = VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU;
    uint32_t count = 0;
    d->vk.EnumeratePhysicalDevices(d->instance, &count, nullptr);
    if (count == 0)
        return PrStatus_NotFound;
    RawArray<VkPhysicalDevice> adapters;
    adapters.resize(count);
    d->vk.EnumeratePhysicalDevices(d->instance, &count, adapters.data);
    VkPhysicalDevice chosen = VK_NULL_HANDLE;
    if (index >= 0) {
        if (uint32_t(index) < count && suitable(d, adapters.data[index]))
            chosen = adapters.data[index];
    } else {
        for (uint32_t i = 0; i < count; ++i) {
            if (!suitable(d, adapters.data[i]))
                continue;
            VkPhysicalDeviceProperties properties;
            d->vk.GetPhysicalDeviceProperties(adapters.data[i], &properties);
            if (chosen == VK_NULL_HANDLE || properties.deviceType == preferred)
                chosen = adapters.data[i];
            if (properties.deviceType == preferred)
                break;
        }
    }
    adapters.reset();
    if (chosen == VK_NULL_HANDLE)
        return PrStatus_NotSupported;
    d->physical = chosen;
    return PrStatus_Ok;
}

// Where a device decodes video: the queue family, the index of its queue, and the codec operations that it decodes
// whose extensions the adapter has. No operations means that the device decodes no video.
struct VideoDecodeQueue {
    uint32_t family;
    uint32_t index;
    VkVideoCodecOperationFlagsKHR operations;
};

// Picks the queue family that decodes video on the device's adapter, where `available` are its extensions and the
// instance's: the first that decodes a codec whose extension the adapter has. A family that also draws gives its second
// queue, and decodes no video if it has one queue, which the device's own work takes.
VideoDecodeQueue videoDecodeQueueOf(VulkanDevice* d, VulkanExtensionFlags available) {
    VkVideoCodecOperationFlagsKHR codecs = 0;
    for (const VideoCodecExtension& codec : kVideoCodecExtensions) {
        if (vulkanExtensionsEnabled(vulkanExtensionFlag(codec.extension), available) != 0)
            codecs |= codec.operation;
    }
    VideoDecodeQueue found{};
    if (codecs == 0)
        return found;
    uint32_t count = 0;
    d->vk.GetPhysicalDeviceQueueFamilyProperties2(d->physical, &count, nullptr);
    RawArray<VkQueueFamilyProperties2> families;
    RawArray<VkQueueFamilyVideoPropertiesKHR> videos;
    families.resize(count);
    videos.resize(count);
    for (uint32_t i = 0; i < count; ++i) {
        videos.data[i] = VkQueueFamilyVideoPropertiesKHR{.sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_VIDEO_PROPERTIES_KHR};
        families.data[i] = VkQueueFamilyProperties2{
            .sType = VK_STRUCTURE_TYPE_QUEUE_FAMILY_PROPERTIES_2,
            .pNext = &videos.data[i],
        };
    }
    d->vk.GetPhysicalDeviceQueueFamilyProperties2(d->physical, &count, families.data);
    for (uint32_t i = 0; i < count && found.operations == 0; ++i) {
        const VkQueueFamilyProperties& family = families.data[i].queueFamilyProperties;
        VkVideoCodecOperationFlagsKHR operations = videos.data[i].videoCodecOperations & codecs;
        bool shared = i == d->queueFamily;
        if ((family.queueFlags & VK_QUEUE_VIDEO_DECODE_BIT_KHR) == 0 || operations == 0 || (shared && family.queueCount < 2))
            continue;
        found = VideoDecodeQueue{.family = i, .index = shared ? 1u : 0u, .operations = operations};
    }
    families.reset();
    videos.reset();
    return found;
}

// Creates the backend's own device on the adapter that it picked, with the extensions and features that it needs, the
// optional ones that the adapter has, each group of features that the adapter has whole, and a queue that decodes video
// where the adapter has one.
PrStatus createDevice(VulkanDevice* d) {
    d->queueFamily = queueFamilyOf(d, d->physical);
    Adapter adapter = adapterOf(d, d->physical);
    VulkanExtensionFlags wanted = kOptionalExtensions | vulkanSharedMemoryExtensions();
    VulkanFeatures& enabled = d->enabled;
    optional(enabled);
    vulkanFeaturesKeep(enabled, adapter.features);
    VulkanFeatures required{};
    require(required);
    vulkanFeaturesAdd(enabled, required);
    PrGpuFeatureFlags groups = gpuSharedFeatures(groupsOf(adapter.extensions, adapter.features), d->withheld);
    for (const FeatureGroup* group : kFeatureGroups) {
        if ((groups & group->flag) != 0) {
            wanted |= group->extensions;
            vulkanFeaturesAdd(enabled, featuresOf(*group));
        }
    }
    VideoDecodeQueue video = videoDecodeQueueOf(d, adapter.extensions);
    for (const VideoCodecExtension& codec : kVideoCodecExtensions) {
        if ((video.operations & codec.operation) != 0)
            wanted |= vulkanExtensionFlag(codec.extension);
    }
    d->extensions = vulkanExtensionsEnabled(wanted, adapter.extensions);
    vulkanFeaturesLink(enabled, d->extensions);
    const char* names[VulkanExtension_Count];
    uint32_t nameCount = vulkanExtensionNames(d->extensions, VulkanExtensionLevel_Device, names);
    // The device's queue, and the queue that decodes video: the second of the same family, or the first of its own.
    float priorities[2] = {1, 1};
    VkDeviceQueueCreateInfo queues[2]{};
    queues[0].sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    queues[0].queueFamilyIndex = d->queueFamily;
    queues[0].queueCount = 1;
    queues[0].pQueuePriorities = priorities;
    uint32_t queueCount = 1;
    if (video.operations != 0 && video.family == d->queueFamily) {
        queues[0].queueCount = 2;
    } else if (video.operations != 0) {
        queues[1] = queues[0];
        queues[1].queueFamilyIndex = video.family;
        queues[1].queueCount = 1;
        queueCount = 2;
    }
    VkDeviceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    info.pNext = &enabled.features;
    info.queueCreateInfoCount = queueCount;
    info.pQueueCreateInfos = queues;
    info.enabledExtensionCount = nameCount;
    info.ppEnabledExtensionNames = names;
    if (d->vk.CreateDevice(d->physical, &info, nullptr, &d->device) != VK_SUCCESS)
        return PrStatus_NotSupported;
    d->ownsDevice = true;
    loadDevice(d);
    // NVIDIA's drivers import a planar texture that Direct3D shares with its second plane elsewhere than Direct3D
    // placed it, although they report its format as importable.
    VkPhysicalDeviceProperties properties;
    d->vk.GetPhysicalDeviceProperties(d->physical, &properties);
    bool importsShared = (d->extensions & vulkanSharedMemoryExtensions()) != 0;
    d->importsShared = importsShared;
    d->importsSharedPlanar = importsShared && properties.vendorID != kNvidiaVendor;
    if (importsShared)
        d->adoptedTextures |= 1u << PrGpuNativeTextureKind_Win32Handle;
    d->vk.GetDeviceQueue(d->device, d->queueFamily, 0, &d->queue);
    if (video.operations != 0) {
        d->vk.GetDeviceQueue(d->device, video.family, video.index, &d->decodeQueue);
        d->decodeQueueFamily = video.family;
        d->decodeOperations = video.operations;
    }
    return PrStatus_Ok;
}

// Returns the interface's features of the device's extensions and features. Every view places the channels that it is
// sampled with.
PrGpuFeatureFlags featureFlagsOf(const VulkanDevice* d) {
    const VkPhysicalDeviceFeatures& core = d->enabled.features.features;
    PrGpuFeatureFlags features = PrGpuFeatureFlag_TextureSwizzle;
    if (core.textureCompressionBC)
        features |= PrGpuFeatureFlag_TextureCompressionBc;
    if (core.textureCompressionETC2)
        features |= PrGpuFeatureFlag_TextureCompressionEtc2;
    if (core.textureCompressionASTC_LDR)
        features |= PrGpuFeatureFlag_TextureCompressionAstc;
    if (d->enabled.vulkan13.textureCompressionASTC_HDR)
        features |= PrGpuFeatureFlag_TextureCompressionAstcHdr;
    return features | groupsOf(d->extensions, d->enabled);
}

// Creates a descriptor set layout of `bindings`, extended as `next` says.
bool createSetLayout(VulkanDevice* d, const VkDescriptorSetLayoutBinding* PR_NULLABLE bindings, uint32_t count,
        VkDescriptorSetLayoutCreateFlags flags, const void* PR_NULLABLE next, VkDescriptorSetLayout* out) {
    VkDescriptorSetLayoutCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO;
    info.pNext = next;
    info.flags = flags;
    info.bindingCount = count;
    info.pBindings = bindings;
    return vulkanCheck(d, d->vk.CreateDescriptorSetLayout(d->device, &info, nullptr, out));
}

// Creates the device's own bindless set, with room for `resources` and `samplers`, and its layout.
PrStatus createBindlessSet(VulkanDevice* d, uint32_t resources, uint32_t samplers) {
    const VkDescriptorType mutableTypes[] = {
        VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,
        VK_DESCRIPTOR_TYPE_STORAGE_BUFFER
    };
    VkMutableDescriptorTypeListEXT lists[2] = {};
    lists[1].descriptorTypeCount = countOf(mutableTypes);
    lists[1].pDescriptorTypes = mutableTypes;
    VkMutableDescriptorTypeCreateInfoEXT mutableInfo{};
    mutableInfo.sType = VK_STRUCTURE_TYPE_MUTABLE_DESCRIPTOR_TYPE_CREATE_INFO_EXT;
    mutableInfo.mutableDescriptorTypeListCount = 2;
    mutableInfo.pMutableDescriptorTypeLists = lists;

    VkDescriptorBindingFlags bindingFlags[2] = {};
    for (VkDescriptorBindingFlags& flags : bindingFlags)
        flags = VK_DESCRIPTOR_BINDING_PARTIALLY_BOUND_BIT | VK_DESCRIPTOR_BINDING_UPDATE_AFTER_BIND_BIT |
            VK_DESCRIPTOR_BINDING_UPDATE_UNUSED_WHILE_PENDING_BIT;
    VkDescriptorSetLayoutBindingFlagsCreateInfo flagsInfo{};
    flagsInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_BINDING_FLAGS_CREATE_INFO;
    flagsInfo.pNext = &mutableInfo;
    flagsInfo.bindingCount = 2;
    flagsInfo.pBindingFlags = bindingFlags;
    const VkDescriptorSetLayoutBinding bindings[2] = {
        {VulkanBinding_Samplers, VK_DESCRIPTOR_TYPE_SAMPLER, samplers, VK_SHADER_STAGE_ALL, nullptr},
        {VulkanBinding_Resources, VK_DESCRIPTOR_TYPE_MUTABLE_EXT, resources, VK_SHADER_STAGE_ALL, nullptr},
    };
    if (!createSetLayout(d, bindings, 2, VK_DESCRIPTOR_SET_LAYOUT_CREATE_UPDATE_AFTER_BIND_POOL_BIT, &flagsInfo,
            &d->setLayout))
        return PrStatus_NotSupported;

    VkDescriptorPoolSize sizes[2] = {
        {VK_DESCRIPTOR_TYPE_SAMPLER, samplers},
        {VK_DESCRIPTOR_TYPE_MUTABLE_EXT, resources},
    };
    VkDescriptorPoolCreateInfo poolInfo{};
    poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
    poolInfo.pNext = &mutableInfo;
    poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
    poolInfo.maxSets = 1;
    poolInfo.poolSizeCount = 2;
    poolInfo.pPoolSizes = sizes;
    if (!vulkanCheck(d, d->vk.CreateDescriptorPool(d->device, &poolInfo, nullptr, &d->descriptorPool)))
        return PrStatus_NotSupported;
    VkDescriptorSetAllocateInfo allocateInfo{};
    allocateInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
    allocateInfo.descriptorPool = d->descriptorPool;
    allocateInfo.descriptorSetCount = 1;
    allocateInfo.pSetLayouts = &d->setLayout;
    if (!vulkanCheck(d, d->vk.AllocateDescriptorSets(d->device, &allocateInfo, &d->set)))
        return PrStatus_NotSupported;
    return PrStatus_Ok;
}

// Creates the device's own bindless set, if it has PrGpuFeatureFlag_Bindless, the layout of the slots' set, and the
// pipeline layout over them. Without the bindless set, its place in the pipeline layout is empty.
PrStatus createDescriptors(VulkanDevice* d, uint32_t resources, uint32_t samplers) {
    d->ownsDescriptors = true;
    if (d->bindless) {
        resources = min(resources, d->limits.maxPerStageDescriptorSampledImages);
        samplers = min(samplers, d->limits.maxPerStageDescriptorSamplers);
        PrStatus status = createBindlessSet(d, resources, samplers);
        if (status != PrStatus_Ok)
            return status;
    }
    d->firstResource = 0;
    d->resourceCount = resources;
    d->firstSampler = 0;
    d->samplerCount = samplers;

    VkDescriptorSetLayoutBinding slots[VulkanPushBinding_Count] = {
        {VulkanPushBinding_Uniforms, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr},
        {VulkanPushBinding_Target, VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT, 1, VK_SHADER_STAGE_FRAGMENT_BIT, nullptr},
    };
    for (uint32_t i = VulkanPushBinding_Buffers; i < VulkanPushBinding_Textures; ++i)
        slots[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, 1, VK_SHADER_STAGE_ALL, nullptr};
    for (uint32_t i = VulkanPushBinding_Textures; i < VulkanPushBinding_RwTextures; i += 2) {
        slots[i] = {i, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, 1, VK_SHADER_STAGE_ALL, nullptr};
        slots[i + 1] = {i + 1, VK_DESCRIPTOR_TYPE_SAMPLER, 1, VK_SHADER_STAGE_ALL, nullptr};
    }
    for (uint32_t i = VulkanPushBinding_RwTextures; i < VulkanPushBinding_Count; ++i)
        slots[i] = {i, VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1, VK_SHADER_STAGE_ALL, nullptr};
    bool pushes = (d->extensions & vulkanExtensionFlag(VulkanExtension_KHR_push_descriptor)) != 0;
    if (!createSetLayout(d, slots, VulkanPushBinding_Count,
            pushes ? VK_DESCRIPTOR_SET_LAYOUT_CREATE_PUSH_DESCRIPTOR_BIT_KHR : 0, nullptr, &d->pushLayout) ||
            !createSetLayout(d, nullptr, 0, 0, nullptr, &d->emptyLayout))
        return PrStatus_NotSupported;

    VkDescriptorSetLayout layouts[VulkanSet_Count] = {
        d->emptyLayout, d->pushLayout, d->bindless ? d->setLayout : d->emptyLayout,
    };
    VkPushConstantRange push{VK_SHADER_STAGE_ALL, 0, kPrGpuMaxPushBytes};
    VkPipelineLayoutCreateInfo layoutInfo{};
    layoutInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO;
    layoutInfo.setLayoutCount = VulkanSet_Count;
    layoutInfo.pSetLayouts = layouts;
    layoutInfo.pushConstantRangeCount = 1;
    layoutInfo.pPushConstantRanges = &push;
    if (!vulkanCheck(d, d->vk.CreatePipelineLayout(d->device, &layoutInfo, nullptr, &d->layout)))
        return PrStatus_NotSupported;
    return PrStatus_Ok;
}

PrStatus createTimelines(VulkanDevice* d) {
    VkSemaphoreTypeCreateInfo type{};
    type.sType = VK_STRUCTURE_TYPE_SEMAPHORE_TYPE_CREATE_INFO;
    type.semaphoreType = VK_SEMAPHORE_TYPE_TIMELINE;
    VkSemaphoreCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    info.pNext = &type;
    if (!vulkanCheck(d, d->vk.CreateSemaphore(d->device, &info, nullptr, &d->timeline)))
        return PrStatus_NotSupported;
    if (d->decodeQueue != VK_NULL_HANDLE &&
            !vulkanCheck(d, d->vk.CreateSemaphore(d->device, &info, nullptr, &d->decodeTimeline)))
        return PrStatus_NotSupported;
    return PrStatus_Ok;
}

bool removed(const GpuSharedDevice* device) {
    return static_cast<const VulkanDevice*>(device)->lost.load();
}

// Vulkan has no call that removes a device, so the device only reports that it is lost and refuses new work. The work
// that it already has still runs, and the call waits for it, because the device's teardown takes a lost device's work
// to be over.
void simulateLoss(PrGpuDevice* device) {
    VulkanDevice* d = vulkanDevice(device);
    d->lost.store(true);
    prMutexLock(&d->mutex);
    d->vk.DeviceWaitIdle(d->device);
    prMutexUnlock(&d->mutex);
}

// Frees the device after its initialization succeeded or failed. What the initialization did not make is null.
void destroy(GpuSharedDevice* device) {
    VulkanDevice* d = static_cast<VulkanDevice*>(device);
    if (d->running) {
        if (d->ownsDevice)
            d->vk.DeviceWaitIdle(d->device);
        else
            d->waitIdleFn(d);
    }
    gpuSharedDeviceReset(d);
    if (d->running) {
        prMutexLock(&d->doneMutex);
        d->stopping = true;
        prConditionSignal(&d->pendingSignal);
        prMutexUnlock(&d->doneMutex);
        prThreadJoin(&d->completion);
    }
    if (d->device != VK_NULL_HANDLE) {
        prMutexLock(&d->mutex);
        vulkanCommandsReset(d);
        vulkanResourcesReset(d);
        prMutexUnlock(&d->mutex);
        vulkanMemoryReset(d);
        vulkanPipelineCacheReset(d);
        d->vk.DestroySemaphore(d->device, d->timeline, nullptr);
        if (d->decodeTimeline != VK_NULL_HANDLE)
            d->vk.DestroySemaphore(d->device, d->decodeTimeline, nullptr);
        if (d->ownsDescriptors) {
            d->vk.DestroyPipelineLayout(d->device, d->layout, nullptr);
            d->vk.DestroyDescriptorPool(d->device, d->descriptorPool, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->device, d->setLayout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->device, d->pushLayout, nullptr);
            d->vk.DestroyDescriptorSetLayout(d->device, d->emptyLayout, nullptr);
        }
        if (d->ownsDevice)
            d->vk.DestroyDevice(d->device, nullptr);
    }
    if (d->messenger != VK_NULL_HANDLE)
        d->vk.DestroyDebugUtilsMessengerEXT(d->instance, d->messenger, nullptr);
    if (d->ownsInstance)
        d->vk.DestroyInstance(d->instance, nullptr);
    vulkanLoaderClose(d->loader);
    d->resources.reset();
    d->samplers.reset();
    d->pipelines.reset();
    d->openSerials.reset();
    d->pending.reset();
    prRawStringReset(&d->pipelineCache.path);
    prConditionReset(&d->pipelineCache.signal);
    prMutexReset(&d->pipelineCache.mutex);
    prConditionReset(&d->pendingSignal);
    prConditionReset(&d->reachedSignal);
    prMutexReset(&d->doneMutex);
    prMutexReset(&d->memoryMutex);
    prMutexReset(&d->decodeLock);
    prMutexReset(&d->mutex);
    prMemoryFree(d);
}

// Loads Vulkan, makes the device's objects over the application's objects if the options name them, and starts the
// completion thread. Returns NotSupported if the system has no Vulkan loader or no adapter, or if the adapter lacks a
// feature that the backend needs.
PrStatus initialize(GpuSharedDevice* device) {
    VulkanDevice* d = static_cast<VulkanDevice*>(device);
    const PrGpuVulkanOptions& o = d->options;
    const PrGpuDeviceLimits limits = gpuSharedDeviceLimits(o.limits);
    d->loader = vulkanLoaderOpen(&d->vk.GetInstanceProcAddr);
    if (d->loader == nullptr)
        return PrStatus_NotSupported;
    loadGlobal(d);

    PrStatus status = PrStatus_Ok;
    if (o.instance != nullptr) {
        d->instance = static_cast<VkInstance>(o.instance);
        loadInstance(d);
        // The application enabled what its instance has, and an instance gives the functions of only that.
        if (d->vk.DestroySurfaceKHR != nullptr)
            d->instanceExtensions = vulkanExtensionFlag(VulkanExtension_KHR_surface);
    } else {
        status = createInstance(d, o.validation);
    }
    if (status == PrStatus_Ok && o.physicalDevice != nullptr)
        d->physical = static_cast<VkPhysicalDevice>(o.physicalDevice);
    else if (status == PrStatus_Ok)
        status = pickAdapter(d, o.adapter, o.preference);
    if (status == PrStatus_Ok) {
        // The adapter's LUID, where the driver gives one, as on Windows.
        VkPhysicalDeviceIDProperties ids{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ID_PROPERTIES};
        VkPhysicalDeviceProperties2 properties2{.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2, .pNext = &ids};
        d->vk.GetPhysicalDeviceProperties2(d->physical, &properties2);
        if (ids.deviceLUIDValid) {
            uint64_t luid = 0;
            prMemCopy(&luid, ids.deviceLUID, sizeof(luid));
            d->info.adapterLuid = luid;
        }
        VkPhysicalDeviceProperties properties;
        d->vk.GetPhysicalDeviceProperties(d->physical, &properties);
        d->limits = properties.limits;
        d->vk.GetPhysicalDeviceMemoryProperties(d->physical, &d->memoryProperties);
        prMemCopy(d->adapter, properties.deviceName, sizeof(d->adapter));
        d->adapter[sizeof(d->adapter) - 1] = '\0';
    }
    if (status == PrStatus_Ok && o.device != nullptr) {
        d->device = static_cast<VkDevice>(o.device);
        d->queue = static_cast<VkQueue>(o.queue);
        d->queueFamily = o.queueFamily;
        loadDevice(d);
    } else if (status == PrStatus_Ok) {
        status = createDevice(d);
    }
    PrGpuFeatureFlags features = gpuSharedFeatures(featureFlagsOf(d), d->withheld);
    d->bindless = (features & PrGpuFeatureFlag_Bindless) != 0;
    d->rayQuery = (features & PrGpuFeatureFlag_RayQuery) != 0;
    if (status == PrStatus_Ok && o.descriptors != nullptr) {
        const PrGpuVulkanDescriptors& given = *o.descriptors;
        d->set = reinterpret_cast<VkDescriptorSet>(given.set);
        d->layout = reinterpret_cast<VkPipelineLayout>(given.pipelineLayout);
        d->firstResource = given.firstResource;
        d->resourceCount = given.resourceCount;
        d->firstSampler = given.firstSampler;
        d->samplerCount = given.samplerCount;
    } else if (status == PrStatus_Ok) {
        // The set's first slot of each array is never a handle.
        status = createDescriptors(d, limits.resources + 1, limits.samplers + 1);
    }
    if (status == PrStatus_Ok)
        status = createTimelines(d);
    if (status != PrStatus_Ok)
        return status == PrStatus_NotFound ? PrStatus_NotSupported : status;

    d->allocate = o.allocate;
    d->free = o.free;
    d->memoryContext = o.memoryContext;
    // A range's first slot is never a handle, and the device takes no more of a range than its limits allow.
    d->resources.init(d->firstResource + 1, min(d->resourceCount - 1, limits.resources));
    d->samplers.init(d->firstSampler + 1, min(d->samplerCount - 1, limits.samplers));
    d->pipelines.init(1, limits.pipelines);
    d->nextSerial = 1;

    d->info.adapter = PrStringView{d->adapter, 0};
    while (d->adapter[d->info.adapter.size] != '\0')
        ++d->info.adapter.size;
    if (d->limits.timestampComputeAndGraphics)
        d->info.features |= PrGpuFeatureFlag_Timestamps | PrGpuFeatureFlag_SpanTimestamps;
    d->localRead = (features & PrGpuFeatureFlag_TargetReads) != 0;
    if (d->rayQuery) {
        VkPhysicalDeviceAccelerationStructurePropertiesKHR structures{};
        structures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;
        VkPhysicalDeviceProperties2 properties{};
        properties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties.pNext = &structures;
        d->vk.GetPhysicalDeviceProperties2(d->physical, &properties);
        d->scratchAlignment = structures.minAccelerationStructureScratchOffsetAlignment;
    }
    d->info.features |= features | PrGpuFeatureFlag_Indirect | PrGpuFeatureFlag_BorderAddress;
    d->info.maxTextureSize = d->limits.maxImageDimension2D;
    // Vulkan's flags for sample counts are the counts themselves. A float color format has the counts of the color
    // limit, and a depth format those of the depth limit.
    d->info.sampleCounts = 1 | (d->limits.framebufferColorSampleCounts & d->limits.framebufferDepthSampleCounts &
        (VK_SAMPLE_COUNT_2_BIT | VK_SAMPLE_COUNT_4_BIT | VK_SAMPLE_COUNT_8_BIT | VK_SAMPLE_COUNT_16_BIT));
    d->info.storageOffsetAlignment = uint32_t(d->limits.minStorageBufferOffsetAlignment);
    if (d->info.storageOffsetAlignment < 16)
        d->info.storageOffsetAlignment = 16;
    // Vulkan 1.1 has multiview, of at least six views.
    d->info.maxViews = kPrGpuMaxViews;
    d->info.limits = PrGpuDeviceLimits{
        .resources = d->resources.count,
        .samplers = d->samplers.count,
        .pipelines = d->pipelines.count,
    };
    d->shaderTarget = d->localRead ? PrGpuShaderTarget_SpirvLocalRead : PrGpuShaderTarget_Spirv;

    vulkanPipelineCacheStart(d);
    prThreadStart(&d->completion, vulkanCompletionRun, d);
    d->running = true;
    return PrStatus_Ok;
}

// The device's own native objects.
PrGpuNativeDevice deviceNative(const PrGpuDevice* device) {
    const VulkanDevice* d = vulkanDevice(device);
    return PrGpuNativeDevice{
        .kind = PrGpuNativeDeviceKind_Vulkan,
        .vulkan = {
            .instance = d->instance,
            .physicalDevice = d->physical,
            .device = d->device,
            .queue = d->queue,
            .queueFamily = d->queueFamily,
            .getInstanceProcAddr = reinterpret_cast<void*>(d->vk.GetInstanceProcAddr),
        },
    };
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrGpuVulkanOptions prGpuVulkanOptionsDefault(void) {
    PrGpuVulkanOptions options{};
    options.adapter = vulkanEnvironment("PR_VULKAN_ADAPTER", -1);
    options.validation = vulkanEnvironment("PR_VULKAN_DEBUG", 0) != 0;
    return options;
}

PrGpuDevice* prGpuVulkanCreate(const PrGpuVulkanOptions* PR_NULLABLE options) {
    VulkanDevice* d = allocZeroed<VulkanDevice>();
    gpuSharedDeviceInit(d);
    d->options = options != nullptr ? *options : prGpuVulkanOptionsDefault();
    PR_ASSERT((d->options.device == nullptr) == (d->options.descriptors == nullptr));
    PR_ASSERT((d->options.allocate == nullptr) == (d->options.free == nullptr));
    d->withheldExtensions = vulkanExtensionsNamed(d->options.withheldExtensions, d->options.withheldExtensionCount) |
        vulkanEnvironmentExtensions("PR_VULKAN_WITHHELD_EXTENSIONS");
    d->options.withheldExtensions = nullptr;
    d->options.withheldExtensionCount = 0;
    if (d->options.descriptors != nullptr) {
        d->descriptors = *d->options.descriptors;
        d->options.descriptors = &d->descriptors;
    }
    // The application's extensions and features are read now, since the device may be created after the call returns.
    if (d->options.device != nullptr) {
        PR_ASSERT(d->options.features != nullptr);
        d->extensions = vulkanExtensionsNamed(d->options.extensions, d->options.extensionCount);
        PR_ASSERT((d->extensions & kApplicationExtensions) == kApplicationExtensions);
        vulkanFeaturesLink(d->enabled, d->extensions);
        vulkanFeaturesRead(d->enabled, d->options.features);
        d->options.extensions = nullptr;
        d->options.extensionCount = 0;
        d->options.features = nullptr;
    }
    d->pipelineCache.path = vulkanPipelineCachePath(d->options.pipelineCache);
    d->options.pipelineCache = {};
    prMutexInit(&d->pipelineCache.mutex);
    prConditionInit(&d->pipelineCache.signal);
    prMutexInit(&d->mutex);
    prMutexInit(&d->decodeLock);
    prMutexInit(&d->memoryMutex);
    prMutexInit(&d->doneMutex);
    prConditionInit(&d->pendingSignal);
    prConditionInit(&d->reachedSignal);
    d->initialize = initialize;
    d->removed = removed;
    d->destroy = destroy;
    d->simulateLossFn = simulateLoss;
    vulkanResourceFunctions(d);
    vulkanPipelineFunctions(d);
    vulkanCommandsFunctions(d);
    vulkanSwapChainFunctions(d);
    vulkanVideoFunctions(d);
    d->info.backend = "Vulkan";
    d->nativeFn = deviceNative;
    d->nativeTargets = 1u << PrGpuNativeTargetKind_Vulkan;
    d->nativeTextures = 1u << PrGpuNativeTextureKind_Vulkan;
    d->adoptedTextures = 1u << PrGpuNativeTextureKind_Vulkan;
    d->nativeBuffers = 1u << PrGpuNativeBufferKind_Vulkan;
    d->info.maxBufferSlots = kVulkanBufferSlots;
    d->info.maxRwBufferSlots = kVulkanRwBufferSlots;
    d->info.maxTextureSlots = kVulkanTextureSlots;
    d->info.maxRwTextureSlots = kVulkanRwTextureSlots;
    gpuSharedDeviceStart(d, d->options.withheldFeatures, d->options.pool, d->options.ready, d->options.readyContext);
    return d;
}

PrGpuVulkanMemoryInfo prGpuVulkanMemoryInfo(const PrGpuDevice* device) {
    VulkanDevice* d = const_cast<VulkanDevice*>(vulkanDevice(device));
    prMutexLock(&d->memoryMutex);
    PrGpuVulkanMemoryInfo info = d->memoryInfo;
    prMutexUnlock(&d->memoryMutex);
    return info;
}

uint32_t prGpuVulkanDeviceExtensions(const PrStringView* PR_NULLABLE* PR_NONNULL out) {
    static PrStringView names[VulkanExtension_Count];
    static const uint32_t count = [] {
        const char* terminated[VulkanExtension_Count];
        uint32_t found = vulkanExtensionNames(vulkanExtensionsEnabled(kApplicationExtensions, ~VulkanExtensionFlags(0)),
            VulkanExtensionLevel_Device, terminated);
        for (uint32_t i = 0; i < found; ++i)
            names[i] = PrStringView(terminated[i]);
        return found;
    }();
    *out = names;
    return count;
}

const void* prGpuVulkanDeviceFeatures(void) {
    static VulkanFeatures features = [] {
        VulkanFeatures f{};
        require(f);
        kBindless.want(f);
        vulkanFeaturesLink(f, kApplicationExtensions);
        return f;
    }();
    return &features.features;
}

uint32_t prGpuVulkanLayout(PrGpuAccessFlags access) {
    return uint32_t(vulkanLayoutFromAccess(access));
}
