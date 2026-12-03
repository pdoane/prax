// The checks of the prax-render suite (tools/suite/prax/render.py): lib/render, its frame renderers and the libraries
// over it, drawn on the GPU and read back. Each check is a doctest case that judges what it drew by itself, against a
// closed form, a convergence, or what another technique, tier or backend draws. The checks run on every device that the
// build and the system have, which validate, and a check fails for what a frame's graph or a device's validation
// reported while it ran.

#pragma once

#include "pr/array.h"
#include "pr/environment.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/string.h"

#if defined(PR_RENDER_CHECK_VULKAN)
#include "pr/gpu_vulkan.h"
#endif
#if defined(PR_RENDER_CHECK_WEBGPU)
#include "pr/gpu_webgpu.h"
#endif

#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"
#include "tools/harness/test_main.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// A device that the checks share.
struct TestDevice {
    PrGpuBackend backend = PrGpuBackend_Default;
    bool slotsOnly = false;
    PrGpuDevice* PR_NULLABLE device = nullptr;
};

// The devices that the checks run on: Metal, Metal 4, Vulkan and Direct3D 12, each with handles and with slots only,
// and WebGPU, which has slots alone, where the build has the backend and the system a device for it. They validate. The
// binary's checks share them (testShared), and the run's end destroys them, before main returns, because a validation
// layer is gone by the time a binary's statics are destroyed. PR_TEST_GPU_BACKENDS narrows them to the backends that it
// names, by name and separated by commas.
struct TestDevices {
    Array<TestDevice> devices;

    TestDevices() {
        gpuValidation();
        const PrGpuBackend backends[] =
            {PrGpuBackend_Metal, PrGpuBackend_Metal4, PrGpuBackend_Vulkan, PrGpuBackend_D3d12, PrGpuBackend_Webgpu};
        const bool slotModes[] = {false, true};
        PrRawString only = prEnvironmentVariable("PR_TEST_GPU_BACKENDS");
        PrStringView names = prRawStringView(&only);
        for (PrGpuBackend backend : backends) {
            if (names.size != 0 && !named(names, prBackendName(prGpuSelectInterface(), backend)))
                continue;
            for (bool slotsOnly : slotModes) {
                // A device of WebGPU is of slots alone with either option, so it is made once.
                if (backend == PrGpuBackend_Webgpu && slotsOnly)
                    continue;
                PrGpuDeviceOptions options{.validation = true, .slotsOnly = slotsOnly};
                PrGpuDevice* device = nullptr;
                if (gpuDeviceCreate(backend, &options, &device) == PrStatus_Ok)
                    devices.push(TestDevice{backend, slotsOnly, device});
            }
        }
        prRawStringReset(&only);
    }

    ~TestDevices() {
        for (const TestDevice& device : devices)
            prGpuDeviceDestroy(device.device);
    }

    // Returns true if `names`, separated by commas, has `name`.
    static bool named(PrStringView names, PrStringView name) {
        size_t start = 0;
        for (size_t i = 0; i <= names.size; ++i) {
            if (i == names.size || names.data[i] == ',') {
                if (PrStringView{names.data + start, i - start} == name)
                    return true;
                start = i + 1;
            }
        }
        return false;
    }
};

// Returns the shared devices, which the first call creates. A check fails if the system has no device: it would
// otherwise pass without drawing anything.
inline Array<TestDevice>& testDevices() {
    Array<TestDevice>& devices = testShared<TestDevices>().devices;
    REQUIRE_MESSAGE(devices.count() > 0, "no GPU device for the render checks");
    return devices;
}

// Returns the number of validation errors that a device has reported, where the device counts them. Metal's validation
// ends the process instead.
inline uint32_t validationErrors(const TestDevice& device) {
#if defined(PR_RENDER_CHECK_VULKAN)
    if (device.backend == PrGpuBackend_Vulkan)
        return prGpuVulkanValidationErrors(device.device);
#endif
#if defined(PR_RENDER_CHECK_WEBGPU)
    if (device.backend == PrGpuBackend_Webgpu)
        return prGpuWebgpuValidationErrors(device.device);
#endif
    (void)device;
    return 0;
}

// A fixture on a shared device, which fails the check for each error that its frames' graphs reported and for the
// validation errors that its device reported while it lived.
struct GpuFixture : Fixture {
    TestDevice shared;
    uint32_t validated = 0;

    explicit GpuFixture(const TestDevice& device, FrameShaders shaders = {},
            Span<const PrRenderTableSource> tables = {}, PrRenderRayTracing rayTracing = PrRenderRayTracing_None) :
            Fixture(device.device, shaders, tables, rayTracing), shared(device), validated(validationErrors(device)) {}

    ~GpuFixture() {
        for (const String& error : errors)
            FAIL_CHECK(error);
        prGpuDeviceWaitIdle(device);
        CHECK(validationErrors(shared) == validated);
    }
};

// Runs `test` on a fixture of its own for each of the shared devices. Each fixture's renderer draws with the set that
// `shaders` are compiled with, or with the library's own set if they are none, and fills the set's own tables from
// `tables`.
template <typename Test>
void onEachDevice(Test test, FrameShaders shaders = {}, Span<const PrRenderTableSource> tables = {}) {
    for (const TestDevice& device : testDevices()) {
        PrStringView backend = prBackendName(prGpuSelectInterface(), device.backend);
        CAPTURE(backend);
        CAPTURE(device.slotsOnly);
        GpuFixture f(device, shaders, tables);
        test(f);
    }
}

} // namespace harness

PR_ASSUME_NONNULL_END
