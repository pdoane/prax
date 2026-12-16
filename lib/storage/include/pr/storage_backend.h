// The interface that storage backends implement. Callers use the functions of pr/storage.h, which call these. Only
// backends include this header.

#pragma once

#include "pr/base.h"
#include "pr/storage.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The functions of a store's backend, at the start of its state. Each implements the function of pr/storage.h that it
// is named for. `clock` is the clock whose system time the store judges its records' expiry by, or null for a store
// whose records never expire.
struct PrStorage {
    void (*destroyFn)(PrStorage* storage);
    PrStatus (*readFn)(PrStorage* storage, PrStringView key, PrStorageRecord* out);
    void (*releaseFn)(PrStorage* storage, PrStorageRecord* record);
    bool (*writeFn)(PrStorage* storage, PrStringView key, PrByteView bytes, PrTimeSystem expires);
    void (*removeFn)(PrStorage* storage, PrStringView key);
    void (*clearFn)(PrStorage* storage);
    uint64_t (*sizeFn)(const PrStorage* storage);
    uint32_t (*countFn)(const PrStorage* storage);
    PrRawString (*keyFn)(const PrStorage* storage, uint32_t position);
    PrStatus (*statusFn)(const PrStorage* storage);
    const PrClock* PR_NULLABLE clock;
};

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
