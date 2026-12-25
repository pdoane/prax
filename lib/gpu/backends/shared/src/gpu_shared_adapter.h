// Which DXGI adapters the Direct3D backends create a device on. No API is called here, so it is tested everywhere.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// DXGI_ADAPTER_FLAG_SOFTWARE, and the vendor id of Microsoft's own adapters (dxgi.h; checked against the header where
// the DXGI code includes it).
constexpr uint32_t kGpuSharedAdapterFlagSoftware = 2;
constexpr uint32_t kGpuSharedAdapterVendorMicrosoft = 0x1414;

// True for an adapter whose Direct3D runs on the CPU (WARP): the Basic Render Driver, which DXGI flags as software, and
// Microsoft's other adapters, which render through WARP without the flag: the Basic Display Adapter of a machine whose
// GPU has no display driver (or that has no GPU), and the Remote Display Adapter. A device on one of them presents
// frames that may draw nothing, so the backends pass over them, and a machine with nothing else gets no device: an
// error the application can report, not a blank window.
constexpr bool gpuSharedAdapterRendersInSoftware(uint32_t flags, uint32_t vendorId) {
    return (flags & kGpuSharedAdapterFlagSoftware) != 0 || vendorId == kGpuSharedAdapterVendorMicrosoft;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
