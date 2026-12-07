#include "vulkan_dmabuf.hpp"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <dlfcn.h>
#include <filesystem>
#include <vector>

namespace novadesk {

namespace {

// Minimal binary-compatible Vulkan 1.x ABI types so runtime probing builds cleanly
// even in minimal Linux chroots without libvulkan-dev installed.
using VkResult = int32_t;
using VkFlags = uint32_t;
using VkInstance = void*;
using VkPhysicalDevice = void*;

constexpr uint32_t kVkStructureTypeApplicationInfo = 0;
constexpr uint32_t kVkStructureTypeInstanceCreateInfo = 1;
constexpr uint32_t kVkStructureTypeFormatProperties2 = 1000059001u;
constexpr uint32_t kVkStructureTypeDrmFormatModifierPropertiesListEXT = 1000158000u;
constexpr uint32_t kVkFormatR8G8B8A8Unorm = 37;
constexpr uint32_t kVkFormatB8G8R8A8Unorm = 44;
constexpr uint32_t kVkFormatFeatureSampledImageBit = 0x00000001u;
constexpr uint32_t kVkPhysicalDeviceTypeIntegratedGpu = 1;
constexpr uint32_t kVkPhysicalDeviceTypeDiscreteGpu = 2;
constexpr uint32_t kVkPhysicalDeviceTypeVirtualGpu = 3;
constexpr uint32_t kVkPhysicalDeviceTypeCpu = 4;

struct VkApplicationInfo {
    uint32_t sType;
    const void* pNext;
    const char* pApplicationName;
    uint32_t applicationVersion;
    const char* pEngineName;
    uint32_t engineVersion;
    uint32_t apiVersion;
};

struct VkInstanceCreateInfo {
    uint32_t sType;
    const void* pNext;
    VkFlags flags;
    const VkApplicationInfo* pApplicationInfo;
    uint32_t enabledLayerCount;
    const char* const* ppEnabledLayerNames;
    uint32_t enabledExtensionCount;
    const char* const* ppEnabledExtensionNames;
};

struct VkPhysicalDeviceLimits {
    uint8_t opaque[504];
};

struct VkPhysicalDeviceSparseProperties {
    uint32_t residencyStandard2DBlockShape;
    uint32_t residencyStandard2DMultisampleBlockShape;
    uint32_t residencyStandard3DBlockShape;
    uint32_t residencyAlignedMipSize;
    uint32_t residencyNonResidentStrict;
};

struct VkPhysicalDeviceProperties {
    uint32_t apiVersion;
    uint32_t driverVersion;
    uint32_t vendorID;
    uint32_t deviceID;
    uint32_t deviceType;
    char deviceName[256];
    uint8_t pipelineCacheUUID[16];
    VkPhysicalDeviceLimits limits;
    VkPhysicalDeviceSparseProperties sparseProperties;
};

struct VkExtensionProperties {
    char extensionName[256];
    uint32_t specVersion;
};

struct VkFormatProperties {
    uint32_t linearTilingFeatures;
    uint32_t optimalTilingFeatures;
    uint32_t bufferFeatures;
};

struct VkFormatProperties2 {
    uint32_t sType;
    const void* pNext;
    VkFormatProperties formatProperties;
};

struct VkDrmFormatModifierPropertiesEXT {
    uint64_t drmFormatModifier;
    uint32_t drmFormatModifierPlaneCount;
    uint32_t drmFormatModifierTilingFeatures;
};

struct VkDrmFormatModifierPropertiesListEXT {
    uint32_t sType;
    void* pNext;
    uint32_t drmFormatModifierCount;
    VkDrmFormatModifierPropertiesEXT* pDrmFormatModifierProperties;
};

using PfnGetInstanceProcAddr = void* (*)(VkInstance, const char*);
using PfnCreateInstance = VkResult (*)(const VkInstanceCreateInfo*, const void*, VkInstance*);
using PfnDestroyInstance = void (*)(VkInstance, const void*);
using PfnEnumeratePhysicalDevices = VkResult (*)(VkInstance, uint32_t*, VkPhysicalDevice*);
using PfnGetPhysicalDeviceProperties = void (*)(VkPhysicalDevice, VkPhysicalDeviceProperties*);
using PfnEnumerateDeviceExtensionProperties = VkResult (*)(VkPhysicalDevice, const char*, uint32_t*, VkExtensionProperties*);
using PfnGetPhysicalDeviceFormatProperties2 = void (*)(VkPhysicalDevice, uint32_t, VkFormatProperties2*);

uint32_t drm_fourcc_to_vk_format(uint32_t drm_fourcc) {
    // DRM_FORMAT_ABGR8888 ('AB24') or DRM_FORMAT_XBGR8888 ('XB24') -> RGBA8888
    constexpr uint32_t kXbgr8888 = 0x34324258u;
    constexpr uint32_t kAbgr8888 = 0x34324241u;
    if (drm_fourcc == kXbgr8888 || drm_fourcc == kAbgr8888) {
        return kVkFormatR8G8B8A8Unorm;
    }
    return kVkFormatB8G8R8A8Unorm;
}

std::vector<uint64_t> query_device_drm_modifiers(PfnGetPhysicalDeviceFormatProperties2 fn,
                                                 VkPhysicalDevice dev,
                                                 uint32_t vk_fmt) {
    std::vector<uint64_t> mods;
    if (!fn || !dev) return mods;

    VkDrmFormatModifierPropertiesListEXT mod_list{};
    mod_list.sType = kVkStructureTypeDrmFormatModifierPropertiesListEXT;
    VkFormatProperties2 fp2{};
    fp2.sType = kVkStructureTypeFormatProperties2;
    fp2.pNext = &mod_list;
    fn(dev, vk_fmt, &fp2);

    if (mod_list.drmFormatModifierCount == 0 || mod_list.drmFormatModifierCount > 512) {
        return mods;
    }

    std::vector<VkDrmFormatModifierPropertiesEXT> props(mod_list.drmFormatModifierCount);
    mod_list.pDrmFormatModifierProperties = props.data();
    fn(dev, vk_fmt, &fp2);

    bool has_linear = false;
    std::vector<uint64_t> single_plane;
    for (const auto& p : props) {
        if ((p.drmFormatModifierTilingFeatures & kVkFormatFeatureSampledImageBit) == 0) continue;
        if (p.drmFormatModifierPlaneCount != 1) continue;
        if (p.drmFormatModifier == 0ULL) {
            has_linear = true;
        } else if (std::find(single_plane.begin(), single_plane.end(), p.drmFormatModifier) == single_plane.end()) {
            single_plane.push_back(p.drmFormatModifier);
        }
    }
    if (has_linear) {
        mods.push_back(0ULL);
    }
    mods.insert(mods.end(), single_plane.begin(), single_plane.end());
    return mods;
}

} // namespace

VulkanGpuProbe probe_vulkan_gpu() {
    VulkanGpuProbe out;

    void* vk_lib = ::dlopen("libvulkan.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!vk_lib) {
        out.detail = "libvulkan.so.1 not installed";
        return out;
    }

    auto get_proc = reinterpret_cast<PfnGetInstanceProcAddr>(::dlsym(vk_lib, "vkGetInstanceProcAddr"));
    if (!get_proc) {
        out.detail = "vkGetInstanceProcAddr missing";
        ::dlclose(vk_lib);
        return out;
    }

    auto vk_create_instance = reinterpret_cast<PfnCreateInstance>(get_proc(nullptr, "vkCreateInstance"));
    if (!vk_create_instance) {
        out.detail = "vkCreateInstance missing";
        ::dlclose(vk_lib);
        return out;
    }

    VkApplicationInfo app{};
    app.sType = kVkStructureTypeApplicationInfo;
    app.pApplicationName = "RaguDesk";
    app.applicationVersion = 0x00020000;
    app.pEngineName = "RaguDesk";
    app.engineVersion = 0x00020000;
    app.apiVersion = (1u << 22) | (3u << 12); // Vulkan 1.3

    VkInstanceCreateInfo ici{};
    ici.sType = kVkStructureTypeInstanceCreateInfo;
    ici.pApplicationInfo = &app;

    VkInstance inst = nullptr;
    if (vk_create_instance(&ici, nullptr, &inst) != 0 || !inst) {
        app.apiVersion = (1u << 22) | (1u << 12); // fallback 1.1
        if (vk_create_instance(&ici, nullptr, &inst) != 0 || !inst) {
            out.detail = "vkCreateInstance failed (no Vulkan ICD)";
            ::dlclose(vk_lib);
            return out;
        }
    }

    auto vk_destroy_instance = reinterpret_cast<PfnDestroyInstance>(get_proc(inst, "vkDestroyInstance"));
    auto vk_enum_devs = reinterpret_cast<PfnEnumeratePhysicalDevices>(get_proc(inst, "vkEnumeratePhysicalDevices"));
    auto vk_get_props = reinterpret_cast<PfnGetPhysicalDeviceProperties>(get_proc(inst, "vkGetPhysicalDeviceProperties"));
    auto vk_enum_exts = reinterpret_cast<PfnEnumerateDeviceExtensionProperties>(get_proc(inst, "vkEnumerateDeviceExtensionProperties"));

    if (!vk_enum_devs || !vk_get_props || !vk_enum_exts) {
        if (vk_destroy_instance) vk_destroy_instance(inst, nullptr);
        ::dlclose(vk_lib);
        out.detail = "Vulkan physical device functions unavailable";
        return out;
    }

    uint32_t dev_count = 0;
    if (vk_enum_devs(inst, &dev_count, nullptr) != 0 || dev_count == 0) {
        if (vk_destroy_instance) vk_destroy_instance(inst, nullptr);
        ::dlclose(vk_lib);
        out.detail = "no Vulkan physical devices found";
        return out;
    }

    std::vector<VkPhysicalDevice> devs(dev_count, nullptr);
    vk_enum_devs(inst, &dev_count, devs.data());

    int best_idx = -1;
    int best_score = -1;
    VkPhysicalDeviceProperties best_props{};

    for (uint32_t i = 0; i < dev_count; ++i) {
        VkPhysicalDeviceProperties props{};
        vk_get_props(devs[i], &props);

        int score = 0;
        if (props.deviceType == kVkPhysicalDeviceTypeDiscreteGpu) score = 100;
        else if (props.deviceType == kVkPhysicalDeviceTypeIntegratedGpu) score = 80;
        else if (props.deviceType == kVkPhysicalDeviceTypeVirtualGpu) score = 40;
        else if (props.deviceType == kVkPhysicalDeviceTypeCpu) score = 1;
        else score = 10;

        uint32_t ec = 0;
        if (vk_enum_exts(devs[i], nullptr, &ec, nullptr) == 0 && ec > 0) {
            std::vector<VkExtensionProperties> exts(ec);
            if (vk_enum_exts(devs[i], nullptr, &ec, exts.data()) == 0) {
                for (uint32_t e = 0; e < ec; ++e) {
                    if (std::strcmp(exts[e].extensionName, "VK_KHR_video_encode_queue") == 0) score += 20;
                    if (std::strcmp(exts[e].extensionName, "VK_KHR_video_decode_queue") == 0) score += 10;
                }
            }
        }

        if (score > best_score) {
            best_score = score;
            best_idx = static_cast<int>(i);
            best_props = props;
        }
    }

    if (best_idx >= 0) {
        out.vulkan_available = true;
        out.hw_device_index = best_idx;
        out.api_version = best_props.apiVersion;
        out.vendor_id = best_props.vendorID;
        out.device_id = best_props.deviceID;
        out.device_name = best_props.deviceName;
        out.is_discrete = (best_props.deviceType == kVkPhysicalDeviceTypeDiscreteGpu);
        out.is_integrated = (best_props.deviceType == kVkPhysicalDeviceTypeIntegratedGpu);
        out.is_nvidia = (best_props.vendorID == 0x10DEu);
        out.is_amd = (best_props.vendorID == 0x1002u);
        out.is_intel = (best_props.vendorID == 0x8086u);

        uint32_t ec = 0;
        if (vk_enum_exts(devs[best_idx], nullptr, &ec, nullptr) == 0 && ec > 0) {
            std::vector<VkExtensionProperties> exts(ec);
            if (vk_enum_exts(devs[best_idx], nullptr, &ec, exts.data()) == 0) {
                for (uint32_t e = 0; e < ec; ++e) {
                    const char* n = exts[e].extensionName;
                    if (std::strcmp(n, "VK_KHR_video_encode_h264") == 0) out.has_encode_h264 = true;
                    else if (std::strcmp(n, "VK_KHR_video_encode_h265") == 0) out.has_encode_hevc = true;
                    else if (std::strcmp(n, "VK_KHR_video_encode_av1") == 0) out.has_encode_av1 = true;
                    else if (std::strcmp(n, "VK_KHR_video_encode_intra_refresh") == 0) out.has_encode_intra_refresh = true;
                    else if (std::strcmp(n, "VK_KHR_video_decode_h264") == 0) out.has_decode_h264 = true;
                    else if (std::strcmp(n, "VK_KHR_video_decode_h265") == 0) out.has_decode_hevc = true;
                    else if (std::strcmp(n, "VK_KHR_video_decode_av1") == 0) out.has_decode_av1 = true;
                    else if (std::strcmp(n, "VK_EXT_external_memory_dma_buf") == 0) out.has_dmabuf_import = true;
                    else if (std::strcmp(n, "VK_EXT_image_drm_format_modifier") == 0) out.has_drm_modifier = true;
                }
            }
        }
        out.detail = (best_props.deviceType == kVkPhysicalDeviceTypeCpu)
                         ? "only software llvmpipe Vulkan available"
                         : "ok";
        if (best_props.deviceType == kVkPhysicalDeviceTypeCpu) {
            out.hw_device_index = -1;
        } else if (out.has_drm_modifier) {
            auto vk_get_fmt2 = reinterpret_cast<PfnGetPhysicalDeviceFormatProperties2>(
                get_proc(inst, "vkGetPhysicalDeviceFormatProperties2"));
            if (!vk_get_fmt2) {
                vk_get_fmt2 = reinterpret_cast<PfnGetPhysicalDeviceFormatProperties2>(
                    get_proc(inst, "vkGetPhysicalDeviceFormatProperties2KHR"));
            }
            out.linear_and_drm_modifiers = query_device_drm_modifiers(vk_get_fmt2, devs[best_idx], kVkFormatB8G8R8A8Unorm);
        }
    }

    if (vk_destroy_instance) vk_destroy_instance(inst, nullptr);
    ::dlclose(vk_lib);
    return out;
}

std::vector<uint64_t> query_vulkan_drm_modifiers(uint32_t drm_fourcc) {
    VulkanGpuProbe probe = probe_vulkan_gpu();
    std::vector<uint64_t> out;
    if (drm_fourcc == 0) {
        out = probe.linear_and_drm_modifiers;
    } else if (probe.vulkan_available && probe.hw_device_index >= 0 && probe.has_drm_modifier) {
        void* vk_lib = ::dlopen("libvulkan.so.1", RTLD_LAZY | RTLD_LOCAL);
        if (vk_lib) {
            auto get_proc = reinterpret_cast<PfnGetInstanceProcAddr>(::dlsym(vk_lib, "vkGetInstanceProcAddr"));
            auto vk_create = get_proc ? reinterpret_cast<PfnCreateInstance>(get_proc(nullptr, "vkCreateInstance")) : nullptr;
            if (vk_create) {
                VkApplicationInfo app{};
                app.sType = kVkStructureTypeApplicationInfo;
                app.pApplicationName = "RaguDesk";
                app.apiVersion = (1u << 22) | (3u << 12);
                VkInstanceCreateInfo ici{};
                ici.sType = kVkStructureTypeInstanceCreateInfo;
                ici.pApplicationInfo = &app;
                VkInstance inst = nullptr;
                if (vk_create(&ici, nullptr, &inst) != 0 || !inst) {
                    app.apiVersion = (1u << 22) | (1u << 12);
                    (void)vk_create(&ici, nullptr, &inst);
                }
                if (inst) {
                    auto vk_destroy = reinterpret_cast<PfnDestroyInstance>(get_proc(inst, "vkDestroyInstance"));
                    auto vk_enum = reinterpret_cast<PfnEnumeratePhysicalDevices>(get_proc(inst, "vkEnumeratePhysicalDevices"));
                    auto vk_fmt2 = reinterpret_cast<PfnGetPhysicalDeviceFormatProperties2>(
                        get_proc(inst, "vkGetPhysicalDeviceFormatProperties2"));
                    uint32_t cnt = 0;
                    if (vk_enum && vk_fmt2 && vk_enum(inst, &cnt, nullptr) == 0 &&
                        cnt > static_cast<uint32_t>(probe.hw_device_index)) {
                        std::vector<VkPhysicalDevice> devs(cnt, nullptr);
                        if (vk_enum(inst, &cnt, devs.data()) == 0) {
                            out = query_device_drm_modifiers(
                                vk_fmt2, devs[probe.hw_device_index], drm_fourcc_to_vk_format(drm_fourcc));
                        }
                    }
                    if (vk_destroy) vk_destroy(inst, nullptr);
                }
            }
            ::dlclose(vk_lib);
        }
    }
    if (out.empty()) {
        out.push_back(0ULL);
    }
    return out;
}

std::vector<std::string> enumerate_vaapi_render_nodes() {
    std::vector<std::string> nodes;
    const char* env_dev = std::getenv("RAGUDESK_VAAPI_DEVICE");
    if (env_dev && *env_dev) {
        nodes.emplace_back(env_dev);
    }

    std::vector<std::string> scanned;
    std::error_code ec;
    const std::filesystem::path dri_dir("/dev/dri");
    if (std::filesystem::exists(dri_dir, ec) && std::filesystem::is_directory(dri_dir, ec)) {
        for (const auto& entry : std::filesystem::directory_iterator(dri_dir, ec)) {
            if (ec) break;
            std::string fname = entry.path().filename().string();
            if (fname.rfind("renderD", 0) == 0) {
                scanned.push_back(entry.path().string());
            }
        }
    }
    std::sort(scanned.begin(), scanned.end());
    for (const auto& p : scanned) {
        if (std::find(nodes.begin(), nodes.end(), p) == nodes.end()) {
            nodes.push_back(p);
        }
    }
    if (nodes.empty()) {
        nodes.emplace_back("/dev/dri/renderD128");
    }
    return nodes;
}

std::string find_primary_drm_render_node() {
    auto nodes = enumerate_vaapi_render_nodes();
    return nodes.empty() ? std::string("/dev/dri/renderD128") : nodes.front();
}

} // namespace novadesk
