// Storage: records stored by key in memory or on disk, such as the entries of an HTTP cache or the items of a page's
// local storage.
//
// A store keeps the total size of its records, keys included, under a limit. A store that evicts makes room for a write
// by removing the records used least recently, as closely as the store tracks their use. It evicts at once, or, in a
// store whose changes commit later, when they commit (pr/storage_disk.h). A store that does not evict refuses a write
// that would not fit. A store may be used from any number of threads at once.
//
// A record may have an expiry time, as a cache entry does. Once it has expired, reads do not find it, and the read that
// finds it expired removes it. Until then the record stays in the store and counts toward its size, count and keys.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/clock.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"
#include "pr/time.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A store of records. Each backend provides its own constructor.
typedef struct PrStorage PrStorage;

// How a store stays under its limit.
enum {
    PrStorageEviction_LeastRecentlyUsed,    // a write removes the records used least recently until it fits, as closely
                                            // as the store tracks their use
    PrStorageEviction_None,                 // a write that does not fit is refused, and the store is unchanged
};
typedef uint8_t PrStorageEviction;

// A record read from a store. Its bytes stay valid until it is released, even if the store replaces or removes the
// record meanwhile. `handle` is the backend's.
typedef struct PrStorageRecord {
    PrByteView bytes;
    void* PR_NULLABLE handle;
} PrStorageRecord;

// Finishes the store's work, such as the writes that a disk store has queued, and frees it. Its records must be
// released first.
void prStorageDestroy(PrStorage* PR_NULLABLE storage);

// Reads the record at `key` into `*out`. Returns Ok, NotFound if there is no unexpired record, InvalidData if the
// record is damaged, and Io if it cannot be read. Reads see writes that are still queued. In a store that evicts,
// reading a record makes it the most recently used, and a damaged record is removed, as the store may evict any record.
// Unless the call returns Ok, `*out` is empty.
PrStatus prStorageRead(PrStorage* storage, PrStringView key, PrStorageRecord* out);

// Releases a record that prStorageRead read, and empties it. An empty record is left as it is.
void prStorageRecordRelease(PrStorage* storage, PrStorageRecord* record);

// The expiry of a record that never expires: the latest system time.
PR_CONSTANT PrTimeSystem kPrStorageNeverExpires = {UINT64_MAX};

// Writes a copy of `bytes` as the record at `key`, makes it the most recently used, and returns true. The record
// expires at `expires`, which is kPrStorageNeverExpires for a record that never does. A record that replaces another
// keeps its position (prStorageKey). Returns false if the record is not stored: if it is larger than the store's limit,
// or if the store does not evict and the record would take it past its limit. In that case a store that evicts removes
// the old record at `key`, and a store that does not evict is unchanged.
bool prStorageWrite(PrStorage* storage, PrStringView key, PrByteView bytes, PrTimeSystem expires);

// Removes the record at `key`, if there is one.
void prStorageRemove(PrStorage* storage, PrStringView key);

// Removes every record.
void prStorageClear(PrStorage* storage);

// Returns the number of bytes that the store's records hold, their keys included.
uint64_t prStorageSize(const PrStorage* storage);

// Returns the number of records that the store holds.
uint32_t prStorageCount(const PrStorage* storage);

// Returns a copy of the key of the record at `position`, below prStorageCount, or the null string past the end. Each
// record keeps its position until a record is added or removed.
PrRawString prStorageKey(const PrStorage* storage, uint32_t position);

// Returns Ok while the store keeps what it is given, or the error that stopped it: a store whose changes commit later
// (pr/storage_disk.h) stops at the first commit that fails. A store that has stopped refuses writes. Its reads still
// see every change that it accepted, and its removals and clears still change what it reads, but nothing more reaches
// where it keeps its records. Its owner tells the user, as what they do in it from then on is lost when it is
// destroyed.
PrStatus prStorageStatus(const PrStorage* storage);

// Returns the clock whose system time the store judges its records' expiry by, which a writer reads the time of to set
// an expiry from now, or null for a store whose records never expire.
const PrClock* PR_NULLABLE prStorageClock(const PrStorage* storage);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
