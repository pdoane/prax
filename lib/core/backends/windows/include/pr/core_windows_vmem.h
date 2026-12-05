// The Windows backend of address space, which it reserves and commits with VirtualAlloc. It serves Windows, and it is
// the default binding of address space there.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Reserves `size` bytes of address space, or returns null if the host refuses. `size` is not zero.
void* PR_NULLABLE prCoreWindowsVmemReserve(size_t size);

// Commits `size` bytes at `base`, within a reservation and at a page boundary, and returns false if the host refuses.
// Memory that was never committed, or was decommitted since, reads as zero.
bool prCoreWindowsVmemCommit(void* base, size_t size);

// Gives the memory of `size` bytes at `base`, within a reservation and at a page boundary, back to the host, and leaves
// the range reserved.
void prCoreWindowsVmemDecommit(void* base, size_t size);

// Releases the reservation at `base` of `size` bytes.
void prCoreWindowsVmemFree(void* base, size_t size);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
