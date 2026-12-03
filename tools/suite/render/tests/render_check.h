// The checks of the prax-render suite (tools/suite/prax/render.py): lib/render, its frame renderers and the libraries
// over it, drawn on the GPU and read back. Each check is a doctest case that judges what it drew by itself, against a
// closed form, a convergence, or what another technique or binding tier draws. The checks run on the default backend's
// devices (TestDevices), which validate, and a check fails for what a frame's graph or a device's validation reported
// while it ran.

#pragma once

#include "pr/array.h"
#include "pr/environment.h"
#include "pr/gpu.h"
#include "pr/gpu_select.h"
#include "pr/string.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/render_fixture.h"
#include "tools/harness/test_main.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// A device that the checks share.
struct TestDevice {
    PrStringView backend;  // the backend's name (PrGpuDeviceInfo::backend)
    bool slotsOnly = false;
    PrGpuDevice* PR_NULLABLE device = nullptr;
};

// The devices that the checks run on: the default backend's, which PR_BACKEND_GPU chooses (pr/gpu_select.h), with
// handles and, where the backend makes one, with slots only, the renderer's two binding tiers. They validate. The
// binary's checks share them (testShared), and the run's end destroys them, before main returns, because a validation
// layer is gone by the time a binary's statics are destroyed.
struct TestDevices {
    static constexpr bool kSlotModes[] = {false, true};

    Array<TestDevice> devices;

    TestDevices() {
        gpuValidation();
        for (bool slotsOnly : kSlotModes) {
            PrGpuDeviceOptions options{.validation = true, .slotsOnly = slotsOnly};
            PrGpuDevice* device = nullptr;
            if (gpuDeviceCreate(PrGpuBackend_Default, &options, &device) != PrStatus_Ok)
                continue;
            // A backend that has no device of slots alone leaves the tier to the next backend, which the checks of the
            // two tiers would compare with it, so the tier is left out.
            TestDevice made{prGpuDeviceInfo(device).backend, slotsOnly, device};
            if (devices.count() > 0 && made.backend != devices[0].backend) {
                prGpuDeviceDestroy(device);
                continue;
            }
            devices.push(made);
        }
    }

    ~TestDevices() {
        for (const TestDevice& device : devices)
            prGpuDeviceDestroy(device.device);
    }
};

// Returns the shared devices, which the first call creates. A check fails if the system has no device: it would
// otherwise pass without drawing anything.
inline Array<TestDevice>& testDevices() {
    Array<TestDevice>& devices = testShared<TestDevices>().devices;
    REQUIRE_MESSAGE(devices.count() > 0, "no GPU device for the render checks");
    return devices;
}

// A fixture on a shared device, which fails the check for each error that its frames' graphs reported and for the
// validation errors that its device reported while it lived.
struct GpuFixture : Fixture {
    TestDevice shared;
    uint32_t validated = 0;

    explicit GpuFixture(const TestDevice& device, FrameShaders shaders = {},
            Span<const PrRenderTableSource> tables = {}, PrRenderRayTracing rayTracing = PrRenderRayTracing_None) :
            Fixture(device.device, shaders, tables, rayTracing), shared(device),
            validated(prGpuDeviceValidationErrors(device.device)) {}

    ~GpuFixture() {
        for (const String& error : errors)
            FAIL_CHECK(error);
        prGpuDeviceWaitIdle(device);
        CHECK(prGpuDeviceValidationErrors(device) == validated);
    }
};

// Runs `test` on a fixture of its own for each of the shared devices. Each fixture's renderer draws with the set that
// `shaders` are compiled with, or with the library's own set if they are none, and fills the set's own tables from
// `tables`.
template <typename Test>
void onEachDevice(Test test, FrameShaders shaders = {}, Span<const PrRenderTableSource> tables = {}) {
    for (const TestDevice& device : testDevices()) {
        CAPTURE(device.backend);
        CAPTURE(device.slotsOnly);
        GpuFixture f(device, shaders, tables);
        test(f);
    }
}

} // namespace harness

PR_ASSUME_NONNULL_END
