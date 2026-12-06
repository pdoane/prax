// A device's device work (prGpuCommandsBeginDeviceWork), which lib/gpu keeps for every backend.

#pragma once

#include "pr/base.h"
#include "pr/gpu_backend.h"
#include "pr/mutex.h"
#include "pr/raw_array.h"
#include "pr/thread.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// A command buffer of device work, and the thread that records into it.
struct GpuWorkBuffer {
    PrGpuCommands* commands;
    const void* PR_NULLABLE holder;     // the address that stands for the holding thread, or null
    uint32_t depth;                     // the holder's nested blocks
    bool ended;                         // a block in it has ended
};

// A device's device work: its command buffers, in the order that their work runs. A thread that begins a block while
// none holds the last buffer reopens it, and otherwise begins one of its own after it, so that a block runs after every
// block that ended before it began, and no thread waits for another to record. A submission submits the buffers that no
// thread holds, ahead of itself. A buffer that holds an ended block and that a thread reopened cannot be split, so the
// submission waits for that thread to let go of it. `mutex` guards the state, and is held only briefly.
struct GpuDeviceWork {
    PrMutex mutex;
    PrCondition released;               // signalled as a thread lets go of a buffer
    RawArray<GpuWorkBuffer> buffers;
};

} // namespace pr_impl

// C opaque types
struct PrGpuDeviceWork : pr_impl::GpuDeviceWork {};

PR_ASSUME_NONNULL_END
