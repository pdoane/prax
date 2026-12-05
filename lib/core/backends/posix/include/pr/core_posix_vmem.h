// The POSIX backend of address space, which it reserves with mmap and commits with mprotect. It serves the Unix-like
// targets, and it is the default binding of address space on them.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Reserves `size` bytes of address space, or returns null if the host refuses. `size` is not zero.
void* PR_NULLABLE prCorePosixVmemReserve(size_t size);

// Commits `size` bytes at `base`, within a reservation and at a page boundary, and returns false if the host refuses.
// Memory that was never committed, or was decommitted since, reads as zero.
bool prCorePosixVmemCommit(void* base, size_t size);

// Gives the memory of `size` bytes at `base`, within a reservation and at a page boundary, back to the host, and leaves
// the range reserved.
void prCorePosixVmemDecommit(void* base, size_t size);

// Releases the reservation at `base` of `size` bytes.
void prCorePosixVmemFree(void* base, size_t size);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
