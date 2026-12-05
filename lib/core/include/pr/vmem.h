// Virtual memory, through the platform: address space that is reserved first and committed as it is used. A reservation
// is a contiguous range of virtual address space, and committing makes its memory available for use. A range of a
// reservation is decommitted to give its memory back to the system while the address space stays reserved.

#pragma once

#include "pr/base.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Reserves `size` bytes of address space, rounded up to a page, and returns its base. Nothing may be read or written
// until it is committed. `size` is not zero. Running out of address space ends the process.
void* prVmemReserve(size_t size);

// Reserves as prVmemReserve does, or returns null if the process has no address space for it, for a reservation that a
// program asks for, which it may refuse.
void* PR_NULLABLE prVmemTryReserve(size_t size);

// Makes `size` bytes at `base`, within a reservation and at a page boundary, readable and writable, until they are
// decommitted or the reservation is freed. Memory that was never committed, or was decommitted since, reads as zero.
// Running out of memory ends the process.
void prVmemCommit(void* base, size_t size);

// Gives the memory of `size` bytes at `base`, within a reservation and at a page boundary, back to the system. The
// range stays reserved, and nothing may read or write it until it is committed again.
void prVmemDecommit(void* base, size_t size);

// Releases the reservation at `base`. `size` is the size that was reserved. Null is a no-op.
void prVmemFree(void* PR_NULLABLE base, size_t size);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
