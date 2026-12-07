// Typed allocation over pr/memory.h.

#pragma once

#include "pr/base.h"
#include "pr/memory.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// Allocates uninitialized storage for one `T`. No constructor runs.
template <typename T>
T* PR_NONNULL alloc() {
    return static_cast<T*>(prMemoryAlloc(sizeof(T)));
}

// Allocates zeroed storage for one `T`.
template <typename T>
T* PR_NONNULL allocZeroed() {
    return static_cast<T*>(prMemoryAllocZeroed(sizeof(T)));
}

// Allocates uninitialized storage for `count` of `T`. No constructor runs.
template <typename T>
T* PR_NONNULL allocArray(size_t count) {
    return static_cast<T*>(prMemoryAlloc(count * sizeof(T)));
}

// Allocates zeroed storage for `count` of `T`.
template <typename T>
T* PR_NONNULL allocZeroedArray(size_t count) {
    return static_cast<T*>(prMemoryAllocZeroed(count * sizeof(T)));
}

} // namespace pr

PR_ASSUME_NONNULL_END
