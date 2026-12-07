#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace novadesk {

struct VulkanGpuProbe {
    bool vulkan_available = false;
    int hw_device_index = -1; // Index matching FFmpeg av_hwdevice_ctx_create(..., "0", ...)
    uint32_t api_version = 0;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    std::string device_name;
    bool is_discrete = false;
    bool is_integrated = false;
    bool is_nvidia = false;
    bool is_amd = false;
    bool is_intel = false;

    bool has_encode_h264 = false;
    bool has_encode_hevc = false;
    bool has_encode_av1 = false;
    bool has_encode_intra_refresh = false;

    bool has_decode_h264 = false;
    bool has_decode_hevc = false;
    bool has_decode_av1 = false;

    bool has_dmabuf_import = false;
    bool has_drm_modifier = false;
    std::vector<uint64_t> linear_and_drm_modifiers;
    std::string detail;
};

// Runtime probe via dlopen("libvulkan.so.1") — skips llvmpipe / software rasterizers
// when selecting hw_device_index so FFmpeg targets physical GPU silicon.
VulkanGpuProbe probe_vulkan_gpu();

// Queries single-plane SAMPLED-compatible DRM format modifiers for a given DRM FourCC
// (e.g. XRGB8888 / ARGB8888 / XBGR8888 / ABGR8888), placing DRM_FORMAT_MOD_LINEAR (0) first.
std::vector<uint64_t> query_vulkan_drm_modifiers(uint32_t drm_fourcc = 0);

// Returns DRM render node path corresponding to primary GPU (default "/dev/dri/renderD128")
std::string find_primary_drm_render_node();

// Enumerates DRM render nodes under /dev/dri (honoring RAGUDESK_VAAPI_DEVICE if set)
std::vector<std::string> enumerate_vaapi_render_nodes();

} // namespace novadesk
