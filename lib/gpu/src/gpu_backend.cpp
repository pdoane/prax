// What pr/gpu_backend.h gives backends: the state that lib/gpu keeps in each device.

#include "pr/gpu_backend.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/memory.h"

#include "gpu/src/gpu_device_work.h"

using namespace pr_impl;

void prGpuDeviceWorkInit(PrGpuDevice* device) {
    PrGpuDeviceWork* w = allocZeroed<PrGpuDeviceWork>();
    prMutexInit(&w->mutex);
    prConditionInit(&w->released);
    device->work = w;
}

void prGpuDeviceWorkReset(PrGpuDevice* device) {
    PrGpuDeviceWork* w = device->work;
    if (w == nullptr)
        return;
    PR_ASSERT(w->buffers.count == 0);
    w->buffers.reset();
    prConditionReset(&w->released);
    prMutexReset(&w->mutex);
    prMemoryFree(w);
    device->work = nullptr;
}
