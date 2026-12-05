// The POSIX backend of address space.

#include "pr/core_posix_vmem.h"

#include "pr/mem.h"

#include <sys/mman.h>

void* PR_NULLABLE prCorePosixVmemReserve(size_t size) {
    void* base = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0);
    return base != MAP_FAILED ? base : nullptr;
}

bool prCorePosixVmemCommit(void* base, size_t size) {
    return mprotect(base, size, PROT_READ | PROT_WRITE) == 0;
}

// Mapping fresh pages over the range, without access, frees its memory and leaves it reserved. A host that cannot map
// over a range, as Emscripten's emulation cannot, keeps the memory, which is cleared so that it reads as zero when it
// is committed again.
void prCorePosixVmemDecommit(void* base, size_t size) {
    if (mmap(base, size, PROT_NONE, MAP_PRIVATE | MAP_ANON | MAP_FIXED, -1, 0) == MAP_FAILED)
        prMemZero(base, size);
}

void prCorePosixVmemFree(void* base, size_t size) {
    munmap(base, size);
}
