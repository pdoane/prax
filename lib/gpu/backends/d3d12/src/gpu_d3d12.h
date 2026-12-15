// What the Direct3D 12 backend's device gives the rest of the backend: its adapter's vendor, its video queues, and the
// command lists of its command buffers.

#pragma once

#include "pr/gpu_backend.h"
#include "pr/mutex.h"

struct ID3D12CommandQueue;
struct ID3D12Fence;
struct ID3D12GraphicsCommandList7;

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns the PCI vendor ID of the device's adapter, as DXGI_ADAPTER_DESC1 gives it, or zero where it is not known.
uint32_t d3d12Vendor(PrGpuDevice* device);

// The video queues of a device, which its decoders share: the queue that decodes, and the copy queue that copies
// pictures out of a decoded picture buffer, where the hardware decodes into it. Each submission to a queue holds `lock`
// and signals the queue's fence with the next value of its count, so that the values rise in the order of the
// submissions.
struct D3d12VideoQueues {
    PrMutex lock;
    ID3D12CommandQueue* decode;         // held
    ID3D12Fence* decoded;               // held
    uint64_t decodeIssued;
    ID3D12CommandQueue* copy;           // held
    ID3D12Fence* copied;                // held
    uint64_t copyIssued;
};

// Returns the device's video queues, which the first call makes, or null if they cannot be made.
D3d12VideoQueues* PR_NULLABLE d3d12VideoQueues(PrGpuDevice* device);

// Makes the device's next submission wait, on the GPU, until `fence`, one of the video queues' fences, reaches `value`,
// so that its work, beginning with the device work that a decoder records, reads what the video queues wrote.
void d3d12WaitForVideo(PrGpuDevice* device, ID3D12Fence* fence, uint64_t value);

// Returns the command list that a command buffer records into, such as a block of device work.
ID3D12GraphicsCommandList7* d3d12CommandList(PrGpuCommands* commands);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
