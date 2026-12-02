// The GPU devices that the cases of a test binary share. Making a device costs more than most cases. A driver may also
// not survive making many devices at once, which test binaries that run side by side do.

#pragma once

#include "pr/gpu.h"

#include "tools/harness/harness_gpu.h"
#include "tools/harness/test_main.h"

PR_ASSUME_NONNULL_BEGIN

namespace harness {

// The devices of the platform's GPU that the cases of a binary share (testShared), by whether a device has slots alone.
struct TestGpuDevices {
    bool made[2] = {};
    PrGpuDevice* PR_NULLABLE devices[2] = {};

    ~TestGpuDevices() {
        for (PrGpuDevice* PR_NULLABLE device : devices)
            prGpuDeviceDestroy(device);
    }
};

// Returns the device of the platform's GPU that the cases of the binary share. The device has the default backend and
// options, or is one of slots alone if `slotsOnly` is set (PrGpuDeviceOptions::slotsOnly). The first call makes the
// device, and the end of the run destroys it. Returns null if the platform cannot make the device. A case leaves the
// device as it found it, so it destroys what it creates on the device.
inline PrGpuDevice* PR_NULLABLE testGpuDevice(bool slotsOnly = false) {
    TestGpuDevices& shared = testShared<TestGpuDevices>();
    uint32_t tier = slotsOnly ? 1 : 0;
    if (!shared.made[tier]) {
        shared.made[tier] = true;
        PrGpuDeviceOptions options = prGpuDeviceOptionsDefault();
        options.slotsOnly = slotsOnly;
        if (gpuDeviceCreate(PrGpuBackend_Default, &options, &shared.devices[tier]) != PrStatus_Ok)
            shared.devices[tier] = nullptr;
    }
    return shared.devices[tier];
}

} // namespace harness

PR_ASSUME_NONNULL_END
