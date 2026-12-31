// Tests of the file that a Vulkan device keeps its pipelines in.

#include "pr/environment.h"
#include "pr/file.h"
#include "pr/format.h"
#include "pr/gpu_vulkan.h"
#include "pr/raw_string.h"
#include "pr/string.h"
#include "pr/thread.h"

#include "gpu/tests/kTestGpuNativeShaders.h"
#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

// Creates a device that keeps its pipelines at `path`, or returns null where there is no Vulkan.
PrGpuDevice* PR_NULLABLE deviceCreate(PrStringView path) {
    PrGpuVulkanOptions options = prGpuVulkanOptionsDefault();
    options.validation = true;
    options.pipelineCache = path;
    PrGpuDevice* device = prGpuVulkanCreate(&options);
    if (prGpuDeviceLostStatus(device) == PrStatus_Ok)
        return device;
    MESSAGE("no Vulkan device with the features that the backend needs");
    prGpuDeviceDestroy(device);
    return nullptr;
}

// Creates a pipeline on the device, which has to work whatever the file holds.
void pipelineCreate(PrGpuDevice* device) {
    PrGpuShaderLibrary* library = nullptr;
    REQUIRE(prGpuShaderLibraryCreate(device, kTestGpuNativeShaders, sizeof(kTestGpuNativeShaders), &library) ==
        PrStatus_Ok);
    PrGpuPipeline pipeline{};
    CHECK(prGpuPipelineCreateCompute(device, library, "slotFill", "slotFill", &pipeline) == PrStatus_Ok);
    prGpuPipelineRelease(device, pipeline);
    prGpuShaderLibraryDestroy(library);
}

void deviceDestroy(PrGpuDevice* device) {
    CHECK(prGpuDeviceValidationErrors(device) == 0);
    prGpuDeviceDestroy(device);
}

uint64_t sizeOf(PrStringView path) {
    PrFileInfo info{};
    return prFileInfo(systemFiles(), path, &info) ? info.size : 0;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("vulkan keeps the pipelines that the driver compiled in a file, and replaces one that is damaged") {
    PrRawString path = prFileLocationPath(systemFiles(), PrFileLocation_Temporary);
    // Each process has its own file, since the tests may run in several at once.
    String name = format("/pr_gpu_vulkan_pipelines/{}", prEnvironmentProcessId());
    prRawStringAppend(&path, name);
    PrStringView view = prRawStringView(&path);
    prFileRemove(systemFiles(), view);

    PrGpuDevice* device = deviceCreate(view);
    if (device == nullptr) {
        prRawStringReset(&path);
        return;
    }
    CHECK(sizeOf(view) == 0);
    pipelineCreate(device);
    // The file is written while the device lives, since the system may end the program without a word.
    for (uint32_t i = 0; i < 500 && sizeOf(view) == 0; ++i)
        prThreadSleep(20);
    uint64_t size = sizeOf(view);
    CHECK(size != 0);
    deviceDestroy(device);

    // A device that starts from the file, and one that finds it cut short.
    device = deviceCreate(view);
    REQUIRE(device != nullptr);
    pipelineCreate(device);
    deviceDestroy(device);
    CHECK(sizeOf(view) >= size);
    const uint8_t damaged[] = {'P', 'R', 'V', 'P', 'L', 'C', '0', '1', 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    REQUIRE(prFileWrite(systemFiles(), view, PrByteView{damaged, sizeof(damaged)}));
    device = deviceCreate(view);
    REQUIRE(device != nullptr);
    pipelineCreate(device);
    deviceDestroy(device);
    CHECK(sizeOf(view) >= size);

    prFileRemove(systemFiles(), view);
    prRawStringReset(&path);
}
