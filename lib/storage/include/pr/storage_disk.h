// Disk stores: stores whose records persist in a directory across runs of the program. Any number of stores, in this
// process or in others, may share a directory.

#pragma once

#include "pr/base.h"
#include "pr/clock.h"
#include "pr/file.h"
#include "pr/status.h"
#include "pr/storage.h"
#include "pr/string_view.h"
#include "pr/task.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The directory of a disk store, its size limit and eviction, and the pool that commits its changes. Stores that share
// a directory share its records and its limit, and must be given the same limit and eviction.
typedef struct PrStorageDiskDesc {
    PrStringView directory;     // the UTF-8 path of the store's directory, which is made if it is missing
    uint64_t limitBytes;
    PrStorageEviction eviction;

    // The pool whose threads commit the store's changes as jobs (prTaskPoolPost). Any number of stores may share a
    // pool, which must outlive them.
    PrTaskPool* pool;

    PrFileSystem* fs;           // the file system that the directory is on, which must outlive the store

    // The clock whose system time the records' expiry is judged by, which must outlive the store, or null for a store
    // whose records never expire (kPrStorageNeverExpires).
    const PrClock* PR_NULLABLE clock;
} PrStorageDiskDesc;

// Opens the store in the directory of `desc` and writes it to `*out`. The store holds the records that the directory's
// stores have committed, in a database (pr/storage_database.h). A store that does not evict commits its changes
// durably; a store that evicts is a cache, whose latest changes a power loss may take.
//
// Writes and removals are queued, and a job on the store's pool commits them together, in order. The store's own reads
// see its writes immediately; the directory's other stores see them once they commit. A store that evicts tracks the
// use of its records in generations, each of which ends once its writes reach a sixteenth of the limit, and evicts the
// records of the oldest generation first. A read records its use of a record with the store's next commit rather than
// making one, and only if the record's generation is not the current one, so reads of the records in use cost few
// writes, and the order of eviction, which covers the uses that every store has committed, may lag the reads.
//
// A store that evicts does so as its changes commit, so it may exceed its limit until then. A store that does not evict
// refuses a write that would not fit alongside its own pending changes. When it commits, it also drops a write that no
// longer fits because of what other stores committed meanwhile. A store's size, count and keys reflect what the
// directory's stores have committed, after the store's own pending changes commit. A commit that fails stops the store
// (prStorageStatus), except one that meets damage in a store that evicts, which clears it instead. Returns the status
// of opening the database (prStorageDatabaseOpen), or of reading or clearing it. A store that evicts repairs a database
// that does not open for damage, and starts empty from one whose records cannot be read, or whose file or records are
// of another format. A store that does not evict clears nothing that it opens: it returns NotSupported for a database
// whose file or records are of another format, and InvalidData for one that holds records but lost the record of its
// format. On failure, `*out` is null.
PrStatus prStorageDiskCreate(const PrStorageDiskDesc* desc, PrStorage* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
