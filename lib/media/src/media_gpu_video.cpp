// The choice of a GPU's own video API, by the device's.

#include "pr/media_gpu_video.h"

#if defined(PR_MEDIA_D3D12_VIDEO)
#include "media/src/media_d3d12_video.h"
#endif
#if defined(PR_MEDIA_VULKAN_VIDEO)
#include "media/src/media_vulkan_video.h"
#endif

using namespace pr_impl;

PrStatus prMediaGpuVideoDecoderCreate(const PrMediaTrackInfo* track, PrGpuDevice* device,
        PrMediaSampleDecoder* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (track->kind != PrMediaTrackKind_Video)
        return PrStatus_NotSupported;
    switch (prGpuDeviceNative(device).kind) {
#if defined(PR_MEDIA_VULKAN_VIDEO)
        case PrGpuNativeDeviceKind_Vulkan:
            return mediaVulkanVideoDecoderCreate(track, device, out);
#endif
#if defined(PR_MEDIA_D3D12_VIDEO)
        case PrGpuNativeDeviceKind_D3d12:
            return mediaD3d12VideoDecoderCreate(track, device, out);
#endif
        default:
            return PrStatus_NotSupported;
    }
}
