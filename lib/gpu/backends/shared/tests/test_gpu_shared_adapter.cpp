// The tests of which DXGI adapters the Direct3D backends pass over (gpu_shared_adapter.h), which need no device.

#include "gpu/backends/shared/src/gpu_shared_adapter.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

constexpr uint32_t kNvidia = 0x10de;
constexpr uint32_t kAmd = 0x1002;
constexpr uint32_t kIntel = 0x8086;

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("gpu shared adapter: hardware adapters are kept") {
    CHECK(!gpuSharedAdapterRendersInSoftware(0, kNvidia));
    CHECK(!gpuSharedAdapterRendersInSoftware(0, kAmd));
    CHECK(!gpuSharedAdapterRendersInSoftware(0, kIntel));
    // DXGI_ADAPTER_FLAG_REMOTE alone is not software.
    CHECK(!gpuSharedAdapterRendersInSoftware(1, kNvidia));
}

TEST_CASE("gpu shared adapter: the Basic Render Driver is passed over") {
    CHECK(gpuSharedAdapterRendersInSoftware(kGpuSharedAdapterFlagSoftware, kGpuSharedAdapterVendorMicrosoft));
    CHECK(gpuSharedAdapterRendersInSoftware(kGpuSharedAdapterFlagSoftware, 0));
}

TEST_CASE("gpu shared adapter: Microsoft adapters without the software flag are passed over") {
    // The Basic Display Adapter of a machine with no GPU driver, and the Remote Display Adapter, report no flags.
    CHECK(gpuSharedAdapterRendersInSoftware(0, kGpuSharedAdapterVendorMicrosoft));
    CHECK(gpuSharedAdapterRendersInSoftware(1, kGpuSharedAdapterVendorMicrosoft));
}
