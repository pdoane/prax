// Databases: records ordered by key, stored durably in a directory that any number of processes and threads may read
// and write at once.
//
// A record is a key and a value, each a byte string. Keys are ordered by their bytes, and a key sorts before any longer
// key that it is a prefix of. Writes are committed in batches. Each batch is atomic: a reader sees all of its writes or
// none of them, even after a power loss. Commits from all processes that have the database open form a single order.
//
// Readers read snapshots. A snapshot holds the records as of the latest commit from any process when it was taken, and
// does not change as later commits are made. Readers take no lock, and never wait for a commit.
//
// Damage to the database's file, from a disk fault or a bug, is reported as InvalidData by the read, the cursor or the
// commit that meets it. Damage never reads as another value or as a missing record, and nothing is repaired on its own:
// prStorageDatabaseVerify checks a whole database, prStorageDatabaseSalvage copies what can be read out of a damaged
// one, and prStorageDatabaseRepair puts such a copy in its place.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/file.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A database opened by this process. It may be used from any number of threads at once.
typedef struct PrStorageDatabase PrStorageDatabase;

// A snapshot: the records of a database as of one commit. It may be read from any number of threads at once.
typedef struct PrStorageSnapshot PrStorageSnapshot;

// Writes to commit together: records to put, keys to remove and ranges of keys to remove, in order. A later write to a
// key in the batch replaces an earlier one. Use a batch from one thread at a time.
typedef struct PrStorageBatch PrStorageBatch;

// The most bytes that a key may have.
enum { kPrStorageKeyMaxBytes = 1024 };

// The most bytes that a batch takes: its keys and values, and a few bytes for each write that say what it is.
enum { kPrStorageBatchMaxBytes = 1 << 30 };

// How a commit reaches the disk. A durable commit waits for the disk to flush, which is slow, so a caller asks for it
// only for what it must not lose.
enum {
    PrStorageDurability_Ordered,    // the commit follows the commits before it and waits for no disk; a power loss may
                                    // lose it, and those after it, until a durable commit makes it durable too
    PrStorageDurability_Durable,    // the commit is on the disk when the call returns, which takes a millisecond or
                                    // more
};
typedef uint8_t PrStorageDurability;

// A position among the records of a snapshot, which moves forward in key order. Use a cursor from one thread at a time.
typedef struct PrStorageCursor PrStorageCursor;

// Options for a database.
typedef struct PrStorageDatabaseOptions {
    // The bytes of the database's pages that a process keeps in memory once no snapshot holds them, so that reading
    // them again does not read the disk.
    uint64_t cacheLimit;
} PrStorageDatabaseOptions;

// A cache limit of 8 MiB.
PrStorageDatabaseOptions prStorageDatabaseOptionsDefault(void);

// Opens the database in the directory at the UTF-8 `path` of `fs`, which must outlive it, creating an empty one if
// there is none, and sets `*out` to it. A null `options` means the defaults. Returns Io if the directory cannot be read
// or written, InvalidData if its database is damaged so that its latest commit may not be read, which a repair
// (prStorageDatabaseRepair) mends, and NotSupported if its database has a format that this build does not read. On
// failure, `*out` is null.
PrStatus prStorageDatabaseOpen(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
    PrStorageDatabase* PR_NULLABLE* PR_NONNULL out);

// Closes the database. Release its snapshots, and destroy their cursors, first.
void prStorageDatabaseClose(PrStorageDatabase* PR_NULLABLE database);

// Sets `*out` to a snapshot as of the latest commit from any process, which the caller releases. Returns Io if the
// database cannot be read, or InvalidData if the latest commit's root is damaged. On failure, `*out` is null.
PrStatus prStorageDatabaseSnapshot(PrStorageDatabase* database, PrStorageSnapshot* PR_NULLABLE* PR_NONNULL out);

// Commits the writes in `batch`, which is left unchanged. When the call returns Ok, every later snapshot sees the
// commit, and it is as durable as the batch asks (prStorageBatchSetDurability). An empty batch commits nothing.
//
// Returns InvalidData if the commit needs a damaged part of the database, and commits nothing. Returns Io if the disk
// fails. A disk that fails to take the commit's new pages, as a full one does, leaves the database as it was, and a
// later commit may succeed. A disk that fails once the commit is being made the latest leaves it unknown whether the
// commit is on the disk, so the database refuses every later commit, with InvalidState, until it is opened again.
//
// The space that a commit frees is reused once no snapshot and no commit that a power loss could return to needs it,
// and the database gives space that it no longer needs back to the disk. Ordered commits free space that only a durable
// commit can make reusable. Once enough of it waits, the database makes an ordered commit durable on its own, so that a
// database written only by ordered commits does not grow without end.
PrStatus prStorageDatabaseCommit(PrStorageDatabase* database, const PrStorageBatch* batch);

// Called by prStorageDatabaseUpdate with a snapshot of the latest commit and an empty batch to fill. Returns Ok to
// commit the batch, which commits nothing if it is empty. Any other status commits nothing, and the update returns it:
// a read that fails, or the caller's own reason not to commit.
typedef PrStatus (*PrStorageUpdateFn)(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch);

// Commits writes that depend on the database's contents. No commit from any process can come between the snapshot that
// `fn` reads and the commit of the writes that it makes. `fn` sees the status of each of its reads, and decides itself
// whether to commit. Other commits wait while `fn` runs, so `fn` returns promptly. The snapshot is valid only during
// the call. Returns InvalidData if the latest commit's root is damaged, what `fn` returns if that is not Ok, and
// otherwise the status of the commit, as prStorageDatabaseCommit.
PrStatus prStorageDatabaseUpdate(PrStorageDatabase* database, PrStorageUpdateFn fn, void* PR_NULLABLE context);

// What prStorageDatabaseVerify found.
typedef struct PrStorageVerifyReport {
    uint64_t records;           // the records read
    uint64_t pages;             // the pages that the records and their values take
    uint64_t freePages;         // the pages that are free, in use by no record
    uint64_t freeRuns;          // the runs of contiguous pages that the free pages make, as the database records them
    uint64_t filePages;         // the pages of the database's file
    uint64_t damaged;           // the pages and values that failed their checks
    uint64_t unaccounted;       // the pages that are neither in use nor free, or are both, or are used twice
} PrStorageVerifyReport;

// Reads every page and value of the database's latest commit and checks it, and checks that the pages in use and the
// pages that are free account for the whole file, each once. Other commits wait meanwhile. Writes what it found to
// `*report`. Returns Ok if nothing is wrong, InvalidData if something is, and Io if the database cannot be read. A
// commit that removes a damaged value cannot free its pages, which leaves them unaccounted for.
PrStatus prStorageDatabaseVerify(PrStorageDatabase* database, PrStorageVerifyReport* report);

// Called by prStorageDatabaseSalvage for each range of keys whose records it could not read: the keys at or after
// `first` and before `end`. An empty `end` means the end of the keys. The keys are valid only during the call.
typedef void (*PrStorageLostFn)(void* PR_NULLABLE context, PrByteView first, PrByteView end);

// Copies every record that can be read from the latest commit of the database in the directory at `source` of `fs` into
// a new database in the directory at `destination` of `fs`, which must not hold one, and calls `lost` for each range of
// keys that could not be read. Both are opened with `options`, as prStorageDatabaseOpen opens them. If the root of the
// latest commit may be damaged, it copies the latest commit that can be read, and sets `*older`, if not null, to true:
// the commits after that one are lost. The source is only read, and no commit is made to it meanwhile. Its owner
// decides what to do with the copy, such as using it in place of the source. Returns Ok once the copy is complete,
// NotAllowed if `destination` holds a database, InvalidData if no commit of the source can be read, and Io if either
// cannot be read or written.
PrStatus prStorageDatabaseSalvage(PrFileSystem* fs, PrStringView source, PrStringView destination,
    const PrStorageDatabaseOptions* PR_NULLABLE options, PrStorageLostFn lost, void* PR_NULLABLE context,
    bool* PR_NULLABLE older);

// Replaces the database in the directory at `path` of `fs` with a copy of what can be read of its latest commit, as
// prStorageDatabaseSalvage makes one, sets `*older` as it does, and calls `lost` for each range of keys that could not
// be read. If `finish` is not null, it then updates the copy, as prStorageDatabaseUpdate does, durably, before the copy
// takes the database's place, as to remove what the lost records leave inconsistent. Both get `context`. It is opened
// with `options`. No database may be open on the directory, in any process: one that opens meanwhile waits until the
// repair is done. A failure or a power loss at any moment leaves the database as it was or as repaired, `finish`'s
// update included. Returns Ok once it is repaired, InvalidState if a database is open on the directory, InvalidData if
// no commit of it can be read, what `finish` returns if that is not Ok, and Io if it cannot be read or written.
PrStatus prStorageDatabaseRepair(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
    PrStorageLostFn lost, PrStorageUpdateFn PR_NULLABLE finish, void* PR_NULLABLE context, bool* PR_NULLABLE older);

// Replaces the database at `path` with an empty one, once none is open, as for a database whose records its owner may
// lose, and of which a repair can read nothing. A power loss leaves it replaced or as it was. Returns Ok once it is
// empty, InvalidState if a database is open on the directory, and Io if it cannot be read or written.
PrStatus prStorageDatabaseReset(PrFileSystem* fs, PrStringView path);

// Adds a reference to the snapshot, which prStorageSnapshotRelease drops. A snapshot starts with one reference.
void prStorageSnapshotRetain(PrStorageSnapshot* snapshot);

// Drops a reference to the snapshot. Destroy its cursors before dropping the last reference, after which the bytes read
// from it are invalid. A snapshot keeps the space of what it can read from being reused until it is released.
void prStorageSnapshotRelease(PrStorageSnapshot* PR_NULLABLE snapshot);

// Returns the number of the commit that the snapshot holds. Each commit has a number greater than the one before it.
uint64_t prStorageSnapshotCommit(const PrStorageSnapshot* snapshot);

// Returns the number of the latest commit, at or before the snapshot's, that was durable when the snapshot was taken: a
// power loss keeps it, and every commit before it.
uint64_t prStorageSnapshotDurableCommit(const PrStorageSnapshot* snapshot);

// Reads the value of the record at `key` into `*out`. Returns Ok, NotFound if there is no such record, InvalidData if
// the record is in a damaged part of the database, and Io if it cannot be read. The value remains valid until the
// snapshot is released. Unless the call returns Ok, `*out` is empty.
PrStatus prStorageSnapshotRead(const PrStorageSnapshot* snapshot, PrByteView key, PrByteView* out);

// Returns a cursor before the first record of the snapshot. The snapshot must outlive it.
PrStorageCursor* prStorageCursorCreate(const PrStorageSnapshot* snapshot);

// Destroys the cursor.
void prStorageCursorDestroy(PrStorageCursor* PR_NULLABLE cursor);

// Moves the cursor to before the first record whose key is at or after `key`.
void prStorageCursorSeek(PrStorageCursor* cursor, PrByteView key);

// Reads the next record into `*key` and `*value`, and moves the cursor past it. Returns Ok, NotFound after the last
// record, InvalidData at a damaged part of the database, and Io if the database cannot be read. Once it returns
// anything but Ok, it returns the same until the cursor seeks. The bytes remain valid until the next call on the
// cursor, so a cursor that visits any number of records holds memory for one. Unless the call returns Ok, both are
// empty.
PrStatus prStorageCursorNext(PrStorageCursor* cursor, PrByteView* key, PrByteView* value);

// Returns an empty, ordered batch, which the caller destroys.
PrStorageBatch* prStorageBatchCreate(void);

// Destroys the batch.
void prStorageBatchDestroy(PrStorageBatch* PR_NULLABLE batch);

// Adds a write that sets the record at `key` to `value`, replacing any existing record. A key longer than
// kPrStorageKeyMaxBytes, or a batch that would take more than kPrStorageBatchMaxBytes, is a fatal error.
void prStorageBatchPut(PrStorageBatch* batch, PrByteView key, PrByteView value);

// Adds a removal of the record at `key`, if there is one. A key longer than kPrStorageKeyMaxBytes, or a batch that
// would take more than kPrStorageBatchMaxBytes, is a fatal error.
void prStorageBatchRemove(PrStorageBatch* batch, PrByteView key);

// Adds a removal of every record whose key is at or after `first` and before `end`. An empty `end` means the end of the
// keys. A batch whose first write removes every record, with both empty, reads nothing of the database's records or
// free space, so its commit succeeds even where they are damaged; the space it frees is reused later than other freed
// space. Keys longer than kPrStorageKeyMaxBytes, or a batch that would take more than kPrStorageBatchMaxBytes, is a
// fatal error.
void prStorageBatchRemoveRange(PrStorageBatch* batch, PrByteView first, PrByteView end);

// Removes all writes from the batch, and makes it ordered.
void prStorageBatchClear(PrStorageBatch* batch);

// Returns the number of writes that the batch holds.
uint32_t prStorageBatchCount(const PrStorageBatch* batch);

// Returns the bytes that the batch takes toward kPrStorageBatchMaxBytes.
uint64_t prStorageBatchSize(const PrStorageBatch* batch);

// Sets how the batch's commit reaches the disk. A batch is ordered until this makes it durable. Make a batch durable
// only if losing its commit would lose something that the user would miss and could not get back.
void prStorageBatchSetDurability(PrStorageBatch* batch, PrStorageDurability durability);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
