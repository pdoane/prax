// The unit tests' render fixture: a renderer on a memory device, which makes every object that a GPU's renderer makes
// and runs no shaders. A test checks what the renderer keeps and decides on the CPU, such as its ids, its updates, its
// records, its pipelines and its graph, and never the texels of a view, which the prax-render suite checks on the GPU
// (tools/suite/prax/render_check.cpp).

#pragma once

#include "pr/gpu_memory.h"

#include "tools/harness/render_fixture.h"
#include "tools/harness/test_main.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// How a device's shaders reach resources: by handle, with every frame renderer, or through slots alone, with the
// forward renderer alone (PrGpuDeviceOptions::slotsOnly).
enum {
    Tier_Handles,
    Tier_Slots,
    Tier_Count,
};
typedef uint8_t Tier;

// The memory devices that the binary's tests share (testShared), by tier.
struct MemoryDevices {
    PrGpuDevice* PR_NULLABLE devices[Tier_Count] = {};

    ~MemoryDevices() {
        for (PrGpuDevice* PR_NULLABLE device : devices)
            prGpuDeviceDestroy(device);
    }
};

// Returns the memory device of a tier that the binary's tests share, which the first call creates and the run's end
// destroys.
inline PrGpuDevice* memoryDevice(Tier tier = Tier_Handles) {
    PrGpuDevice* PR_NULLABLE& device = testShared<MemoryDevices>().devices[tier];
    if (device == nullptr) {
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.slotsOnly = tier == Tier_Slots;
        device = prGpuMemoryCreate(&options);
    }
    return device;
}

// A fixture on a shared memory device, which fails the test for each error that its frames' graphs reported.
struct RenderTest : Fixture {
    explicit RenderTest(FrameShaders shaders = {}, Span<const PrRenderTableSource> tables = {},
            Tier tier = Tier_Handles, PrRenderRayTracing rayTracing = PrRenderRayTracing_None) :
            Fixture(memoryDevice(tier), shaders, tables, rayTracing) {}

    ~RenderTest() {
        for (const String& error : errors)
            FAIL_CHECK(error);
    }
};

// Runs `test` on a fixture of its own on each tier's device.
template <typename Test>
void onEachTier(Test test, FrameShaders shaders = {}, Span<const PrRenderTableSource> tables = {}) {
    for (Tier tier = 0; tier < Tier_Count; ++tier) {
        CAPTURE(tier);
        RenderTest f(shaders, tables, tier);
        test(f);
    }
}

} // namespace harness

PR_ASSUME_NONNULL_END
