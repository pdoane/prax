// Disk stores (storage_disk.h): stores whose records live in a database shared by any number of processes.
//
// The database (storage_database.h) holds these keys, where K is a record's key, or the start of a key longer than
// kDirectKeyBytes followed by a hash of the whole key (databaseKeyOf):
//
// - `m` + K: the record's metadata (DiskMeta), followed by the record's key if K is not the key itself.
// - `r` + K: the record's bytes.
// - `u` + big-endian generation + K: the record's place in the order of eviction, with no value.
// - `t`: the total size of the records and their keys.
// - `g`: the current generation, and the bytes written in it (DiskGeneration).
// - `f`: the format of these keys. A store that opens a database of another format clears it.
//
// Eviction removes the records of the oldest generation first, and those of one generation in the order of their keys.
// A record joins the current generation when it is written, and when it is used while in an older one. The generation
// moves on once its writes reach a kGenerations-th of the limit, so the generations of the records span about
// kGenerations of them, and a record that is read again and again costs at most one write per generation rather than
// one per read.
//
// A store's writes and removals are queued, and a job on its pool commits them in one update, in queue order. A read's
// use of a record waits for that commit instead of making one, and the commit writes it only if the record's generation
// is no longer the current one. Uses are committed on their own only once kUsesPerCommit records wait, or when the
// store is destroyed. Generations are assigned at commit time, so they order the uses of every process. Until it
// commits, a change is private to the store: `latest` holds each key's latest pending write or removal, which reads
// check first. A store that evicts does so during the commit, against what every process has committed, so it may
// exceed its limit until then. A store that does not evict refuses a write that would not fit alongside its pending
// changes, and its commit drops a write that no longer fits because of what other processes committed meanwhile.
//
// A store that does not evict holds what its owner must not lose, so a commit of its writes, removals or clears is
// durable. Every other commit is ordered, which costs no wait for the disk: a store that evicts is a cache, and a
// commit that a power loss takes loses only what a cache may lose.
//
// A read that finds its record damaged reports it (prStorageRead). A store that evicts then removes the record, as it
// may evict any record, and a commit that meets damage clears the whole store. A store that does not evict changes
// nothing on its own: its owner decides.
//
// A commit that fails otherwise stops the store (prStorageStatus): it keeps the changes that it accepted in `latest`,
// where its reads find them, and commits nothing more. Committing them later could undo what other processes committed
// meanwhile, and the failure that stopped it is one that its owner tells the user about.

#include "pr/storage_disk.h"

#include "pr/alloc.h"
#include "pr/mem.h"
#include "pr/mutex.h"
#include "pr/sort.h"
#include "pr/storage_backend.h"
#include "pr/storage_database.h"
#include "pr/task.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/xxh64.h"

#include "storage/src/storage_index.h"

namespace pr_impl {

namespace {

// The database keys of the total size, the generation and the format.
const PrByteView kTotalKey{reinterpret_cast<const uint8_t*>("t"), 1};
const PrByteView kGenerationKey{reinterpret_cast<const uint8_t*>("g"), 1};
const PrByteView kFormatKey{reinterpret_cast<const uint8_t*>("f"), 1};

// The format of the database's keys and values. Change it whenever they change.
constexpr uint64_t kFormat = 6;

// The generations that the records of a full store span (DiskGeneration).
constexpr uint64_t kGenerations = 16;

// The longest record key that is a database key's K as it is. A longer key's K is its first kHashedKeyBytes bytes and a
// hash of the whole, so that the longest K, behind a use key's kind and generation, is a database key of the largest
// size.
constexpr size_t kDirectKeyBytes = kPrStorageKeyMaxBytes - 1 - 8;
constexpr size_t kKeyHashBytes = 16;
constexpr size_t kHashedKeyBytes = kDirectKeyBytes - kKeyHashBytes;

// The most bytes that a commit's eviction adds to its batch. What remains waits for the next commit, which the store
// makes at once.
constexpr uint64_t kCommitBudget = 8 * 1024 * 1024;

// The most bytes that the changes of one commit add to its batch, with room in the batch left for its eviction
// (kCommitBudget) and its uses. The changes past it wait for the next commit, which the store makes at once, and a
// write that alone is past it is refused.
constexpr uint64_t kChangeBudget = kPrStorageBatchMaxBytes / 2;

// The number of records whose uses wait before a commit of the uses alone.
constexpr uint32_t kUsesPerCommit = 1024;

// Marks a removed key in `latest` and in a commit's staged changes.
constexpr uint64_t kGone = ~uint64_t(0);

// The kinds of pending change. A read decides on an expiry from what it saw, which another thread or process may have
// replaced since, so the commit checks the record as it finds it before removing it.
enum {
    DiskOpKind_Put,
    DiskOpKind_Remove,
    DiskOpKind_Expire,          // removes the record if it has expired
    DiskOpKind_Use,
    DiskOpKind_Clear,
    DiskOpKind_Tidy,            // changes nothing; makes a commit, which evicts what does not fit
};
typedef uint8_t DiskOpKind;

// A pending change. A put holds its bytes and its expiry.
struct DiskOp {
    DiskOpKind kind;
    PrRawString key;
    StorageBuffer* PR_NULLABLE buffer;
    uint64_t expires;
    uint64_t change;            // the change's number, matched against `latest`
    int64_t delta;              // the change in the total size
    uint64_t clears;            // clears queued before it; a later clear discards its delta
};

PR_NO_PADDING_BEGIN
// A record's metadata in the database, which it holds as these bytes.
struct DiskMeta {
    uint64_t generation;
    uint64_t size;
    uint64_t expires;           // system time in ticks (kPrStorageNeverExpires for never)
};

// The current generation, and the bytes written in it, which the database holds as these bytes.
struct DiskGeneration {
    uint64_t generation;
    uint64_t written;
};
PR_NO_PADDING_END

// A disk store. `mutex` guards the fields after it. At most one commit job is posted at a time: queuing a change posts
// one if none is posted.
struct DiskStorage : PrStorage {
    uint64_t limit;
    PrStorageEviction eviction;
    PrTaskPool* pool;
    PrStorageDatabase* database;
    PrMutex mutex;
    PrCondition committed;      // signaled when a commit job ends
    RawArray<DiskOp> ops;
    RawArray<DiskOp> uses;      // uses of records that wait for the next commit, one per record
    StorageIndex used;          // the records of `uses`, each with its position in `uses`
    bool usesDue;               // `uses` are committed without waiting for another change
    StorageIndex latest;        // each key's latest pending write or removal: size, change number and buffer
    bool cleared;               // a clear is pending: only records in `latest` remain
    int64_t delta;              // the total size change of pending changes since the last clear
    uint64_t changes;
    uint64_t clears;
    bool committing;
    PrStatus failure;           // the commit that stopped the store, or Ok

    // The commit that the store's job is making, once its update has run, and its part of `delta`. A snapshot that
    // holds the commit counts that part in `t` already, until the job takes it from `delta`.
    Atomic<uint64_t> landing;
    int64_t landingDelta;
};

// A record read from a store, backed by a pending change's buffer or by a database snapshot.
struct DiskRecord {
    StorageBuffer* PR_NULLABLE buffer;
    PrStorageSnapshot* PR_NULLABLE snapshot;
};

// ---------------------------------------------------------------------------------------------------------------------
// Keys

PrByteView viewOf(const RawArray<uint8_t>& bytes) {
    return PrByteView{bytes.data, bytes.count};
}

PrByteView bytesOf(PrStringView text) {
    return PrByteView{reinterpret_cast<const uint8_t*>(text.data), text.size};
}

PrByteView u64View(const uint64_t& value) {
    return PrByteView{reinterpret_cast<const uint8_t*>(&value), sizeof value};
}

uint64_t u64Of(PrByteView bytes) {
    uint64_t value = 0;
    if (bytes.size == sizeof value)
        prMemCopy(&value, bytes.data, sizeof value);
    return value;
}

// Appends the K of the record key `key` to `out`.
void appendDatabaseKey(PrStringView key, RawArray<uint8_t>* out) {
    if (key.size <= kDirectKeyBytes) {
        out->append(reinterpret_cast<const uint8_t*>(key.data), uint32_t(key.size));
        return;
    }
    out->append(reinterpret_cast<const uint8_t*>(key.data), uint32_t(kHashedKeyBytes));
    uint8_t hash[kKeyHashBytes];
    prMemWriteBeU64(hash, prXxh64(bytesOf(key), 0));
    prMemWriteBeU64(hash + 8, prXxh64(bytesOf(key), 1));
    out->append(hash, kKeyHashBytes);
}

// Sets `out` to the database key of `kind` for the record's `key`.
void keyOf(char kind, PrStringView key, RawArray<uint8_t>* out) {
    out->clear();
    out->push(uint8_t(kind));
    appendDatabaseKey(key, out);
}

// Sets `out` to the key of a record's place in the order of eviction: its big-endian generation, then its K.
void useKeyOf(uint64_t generation, PrStringView key, RawArray<uint8_t>* out) {
    out->clear();
    out->push('u');
    uint8_t bytes[8];
    prMemWriteBeU64(bytes, generation);
    out->append(bytes, 8);
    appendDatabaseKey(key, out);
}

// Reads the metadata value `bytes` of the record whose K is `databaseKey` into `*meta` and `*key`. Returns false if it
// is malformed.
bool decodeMeta(PrByteView bytes, PrByteView databaseKey, DiskMeta* meta, PrStringView* key) {
    if (bytes.size < sizeof(DiskMeta))
        return false;
    prMemCopy(meta, bytes.data, sizeof(DiskMeta));
    if (bytes.size == sizeof(DiskMeta)) {
        *key = PrStringView{reinterpret_cast<const char*>(databaseKey.data), databaseKey.size};
        return databaseKey.size <= kDirectKeyBytes;
    }
    *key = PrStringView{reinterpret_cast<const char*>(bytes.data + sizeof(DiskMeta)), bytes.size - sizeof(DiskMeta)};
    return key->size > kDirectKeyBytes;
}

// Reads the metadata of the record at `key` in `snapshot`. Returns Ok, NotFound, or the error of the read. A key whose
// K another key's hash shares is not found.
PrStatus readMeta(const PrStorageSnapshot* snapshot, PrStringView key, RawArray<uint8_t>* scratch, DiskMeta* out) {
    keyOf('m', key, scratch);
    PrByteView bytes{};
    PrStatus status = prStorageSnapshotRead(snapshot, viewOf(*scratch), &bytes);
    if (status != PrStatus_Ok)
        return status;
    PrStringView held{};
    PrByteView databaseKey{scratch->data + 1, scratch->count - 1};
    if (!decodeMeta(bytes, databaseKey, out, &held))
        return PrStatus_InvalidData;
    return held == key ? PrStatus_Ok : PrStatus_NotFound;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pending changes

void freeOp(DiskOp& op) {
    prRawStringReset(&op.key);
    storageBufferRelease(op.buffer);
}

// Records a change of `key` in `latest`: its size, and its buffer and expiry, or kGone. Called with the mutex held.
void noteLatest(DiskStorage* storage, PrStringView key, uint64_t size, StorageBuffer* PR_NULLABLE buffer,
        uint64_t expires, uint64_t mark, uint64_t change) {
    uint32_t position = storageIndexFind(&storage->latest, key);
    if (position == kHashMissing) {
        position = storageIndexInsert(&storage->latest, key, size, change);
    } else {
        storageBufferRelease(storage->latest.entries.data[position].buffer);
        storageIndexResize(&storage->latest, position, size);
        storage->latest.entries.data[position].used = change;
    }
    StorageEntry& entry = storage->latest.entries.data[position];
    entry.buffer = buffer;
    entry.expires = expires;
    entry.file = mark;
    if (buffer != nullptr)
        storageBufferRetain(buffer);
}

// Queues a change that adds `delta` to the total size, and returns its number. A put's record expires at `expires`. A
// store that has stopped counts the change but commits nothing. Called with the mutex held.
uint64_t queue(DiskStorage* storage, DiskOpKind kind, PrStringView key, StorageBuffer* PR_NULLABLE buffer, int64_t delta,
        uint64_t expires = kPrStorageNeverExpires.ticks) {
    storage->delta += delta;
    if (storage->failure != PrStatus_Ok)
        return ++storage->changes;
    DiskOp op{
        .kind = kind,
        .key = prRawStringCopy(key),
        .buffer = buffer,
        .expires = expires,
        .change = ++storage->changes,
        .delta = delta,
        .clears = storage->clears,
    };
    if (buffer != nullptr)
        storageBufferRetain(buffer);
    storage->ops.push(op);
    return op.change;
}

// Queues the removal of the record at `key`, of `size` bytes with its key, which the store sees as gone at once. Called
// with the mutex held.
void queueRemoval(DiskStorage* storage, DiskOpKind kind, PrStringView key, uint64_t size) {
    uint64_t change = queue(storage, kind, key, nullptr, -int64_t(size));
    noteLatest(storage, key, 0, nullptr, 0, kGone, change);
}

// Notes a read's use of the record at `key`, which the next commit records. Called with the mutex held.
void noteUse(DiskStorage* storage, PrStringView key) {
    if (storage->eviction != PrStorageEviction_LeastRecentlyUsed || storage->failure != PrStatus_Ok)
        return;
    // A record used again takes its place as of this use.
    uint32_t position = storageIndexFind(&storage->used, key);
    if (position != kHashMissing) {
        storage->uses.data[storage->used.entries.data[position].used].change = ++storage->changes;
        return;
    }
    storageIndexInsert(&storage->used, key, 0, storage->uses.count);
    storage->uses.push(DiskOp{
        .kind = DiskOpKind_Use,
        .key = prRawStringCopy(key),
        .buffer = nullptr,
        .expires = 0,
        .change = ++storage->changes,
        .delta = 0,
        .clears = storage->clears,
    });
    storage->usesDue = storage->usesDue || storage->uses.count >= kUsesPerCommit;
}

// Returns the size of the record at `key`, including the key, as the store sees it with its pending changes, or zero if
// there is none or it cannot be read. Called with the mutex held.
uint64_t currentSize(DiskStorage* storage, const PrStorageSnapshot* PR_NULLABLE snapshot, PrStringView key,
        RawArray<uint8_t>* scratch) {
    uint32_t position = storageIndexFind(&storage->latest, key);
    if (position != kHashMissing) {
        const StorageEntry& entry = storage->latest.entries.data[position];
        return entry.file == kGone ? 0 : key.size + entry.size;
    }
    DiskMeta meta{};
    if (storage->cleared || snapshot == nullptr || readMeta(snapshot, key, scratch, &meta) != PrStatus_Ok)
        return 0;
    return key.size + meta.size;
}

// Returns the total size as the store sees it: the database's total, or zero if a clear is pending, plus the pending
// changes. Called with the mutex held.
uint64_t currentTotal(DiskStorage* storage, const PrStorageSnapshot* PR_NULLABLE snapshot) {
    PrByteView bytes{};
    bool read = !storage->cleared && snapshot != nullptr &&
        prStorageSnapshotRead(snapshot, kTotalKey, &bytes) == PrStatus_Ok;
    int64_t seen = int64_t(read ? u64Of(bytes) : 0) + storage->delta;
    uint64_t landing = storage->landing.load();
    if (read && landing != 0 && prStorageSnapshotCommit(snapshot) >= landing)
        seen -= storage->landingDelta;
    return seen > 0 ? uint64_t(seen) : 0;
}

// Takes a snapshot of the store's database, or returns null if it cannot be read.
PrStorageSnapshot* PR_NULLABLE snapshotOf(DiskStorage* storage) {
    PrStorageSnapshot* snapshot = nullptr;
    prStorageDatabaseSnapshot(storage->database, &snapshot);
    return snapshot;
}

// ---------------------------------------------------------------------------------------------------------------------
// The commit

// A commit's own changes, which it reads back as it goes: the records that its earlier changes wrote or removed, which
// the database does not yet hold.
struct DiskUpdate {
    DiskStorage* storage;
    RawArray<DiskOp>* ops;
    StorageIndex staged;            // each key that the commit changed: size, generation, and expiry, or kGone
    uint64_t total;
    DiskGeneration generation;
    bool more;                      // eviction stopped at kCommitBudget, for another commit
    PrStatus status;                // a read that failed, which ends the update
};

// Reads the record at `key` as the commit has left it so far. Returns Ok, NotFound or the error of the read.
PrStatus stagedMeta(DiskUpdate& update, const PrStorageSnapshot* snapshot, PrStringView key,
        RawArray<uint8_t>* scratch, DiskMeta* out) {
    uint32_t position = storageIndexFind(&update.staged, key);
    if (position != kHashMissing) {
        const StorageEntry& entry = update.staged.entries.data[position];
        if (entry.file == kGone)
            return PrStatus_NotFound;
        *out = DiskMeta{.generation = entry.used, .size = entry.size, .expires = entry.expires};
        return PrStatus_Ok;
    }
    return readMeta(snapshot, key, scratch, out);
}

// Records the state in which the commit leaves `key`: `meta`, or removed if `meta` is null.
void stage(DiskUpdate& update, PrStringView key, const DiskMeta* PR_NULLABLE meta) {
    DiskMeta held = meta != nullptr ? *meta : DiskMeta{};
    uint32_t position = storageIndexFind(&update.staged, key);
    if (position == kHashMissing) {
        position = storageIndexInsert(&update.staged, key, held.size, held.generation);
    } else {
        storageIndexResize(&update.staged, position, held.size);
        update.staged.entries.data[position].used = held.generation;
    }
    update.staged.entries.data[position].expires = held.expires;
    update.staged.entries.data[position].file = meta != nullptr ? 0 : kGone;
}

// Adds the removal of the record at `key`, whose metadata is `meta`, to the batch.
void removeRecord(DiskUpdate& update, PrStorageBatch* batch, PrStringView key, const DiskMeta& meta, RawArray<uint8_t>* scratch) {
    keyOf('m', key, scratch);
    prStorageBatchRemove(batch, viewOf(*scratch));
    keyOf('r', key, scratch);
    prStorageBatchRemove(batch, viewOf(*scratch));
    useKeyOf(meta.generation, key, scratch);
    prStorageBatchRemove(batch, viewOf(*scratch));
    uint64_t size = key.size + meta.size;
    update.total = update.total > size ? update.total - size : 0;
    stage(update, key, nullptr);
}

void writeMeta(PrStorageBatch* batch, PrStringView key, const DiskMeta& meta, RawArray<uint8_t>* scratch) {
    RawArray<uint8_t> value;
    value.append(reinterpret_cast<const uint8_t*>(&meta), sizeof meta);
    if (key.size > kDirectKeyBytes)
        value.append(reinterpret_cast<const uint8_t*>(key.data), uint32_t(key.size));
    keyOf('m', key, scratch);
    prStorageBatchPut(batch, viewOf(*scratch), viewOf(value));
    value.reset();
    useKeyOf(meta.generation, key, scratch);
    prStorageBatchPut(batch, viewOf(*scratch), PrByteView{});
}

// Adds the removal of every record to the batch, and marks the format.
void clearAll(PrStorageBatch* batch) {
    prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
    uint64_t format = kFormat;
    prStorageBatchPut(batch, kFormatKey, u64View(format));
}

// Evicts records in the order of eviction (useKeyOf) until the total fits: first the database's, removing up to
// kCommitBudget of them, and then, once none is left, those that this commit wrote, by generation. A walk that the
// budget cuts short goes on in the next commit (DiskOpKind_Tidy), before any of the new records goes.
void evict(DiskUpdate& update, const PrStorageSnapshot* snapshot, PrStorageBatch* batch, RawArray<uint8_t>* scratch) {
    DiskStorage* storage = update.storage;
    uint64_t budgeted = prStorageBatchSize(batch);
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    const uint8_t prefix = 'u';
    prStorageCursorSeek(cursor, PrByteView{&prefix, 1});
    PrByteView useKey{};
    PrByteView value{};
    RawArray<uint8_t> metaKey;
    while (update.total > storage->limit && update.status == PrStatus_Ok) {
        PrStatus status = prStorageCursorNext(cursor, &useKey, &value);
        if (status != PrStatus_Ok) {
            update.status = status == PrStatus_NotFound ? PrStatus_Ok : status;
            break;
        }
        if (useKey.size < 9 || useKey.data[0] != 'u')
            break;
        if (prStorageBatchSize(batch) - budgeted >= kCommitBudget) {
            update.more = true;
            break;
        }
        PrByteView databaseKey{useKey.data + 9, useKey.size - 9};
        metaKey.clear();
        metaKey.push('m');
        metaKey.append(databaseKey.data, uint32_t(databaseKey.size));
        PrByteView bytes{};
        status = prStorageSnapshotRead(snapshot, viewOf(metaKey), &bytes);
        DiskMeta meta{};
        PrStringView key{};
        if (status == PrStatus_Ok && !decodeMeta(bytes, databaseKey, &meta, &key))
            status = PrStatus_InvalidData;
        if (status == PrStatus_NotFound)
            continue;
        if (status != PrStatus_Ok) {
            update.status = status;
            break;
        }
        if (storageIndexFind(&update.staged, key) == kHashMissing)
            removeRecord(update, batch, key, meta, scratch);
    }
    metaKey.reset();
    prStorageCursorDestroy(cursor);
    while (update.total > storage->limit && !update.more && update.status == PrStatus_Ok) {
        uint32_t oldest = kHashMissing;
        for (uint32_t i = 0; i < update.staged.entries.count; ++i) {
            const StorageEntry& entry = update.staged.entries.data[i];
            if (entry.file != kGone && (oldest == kHashMissing || entry.used < update.staged.entries.data[oldest].used))
                oldest = i;
        }
        if (oldest == kHashMissing)
            break;
        const StorageEntry& entry = update.staged.entries.data[oldest];
        DiskMeta meta{.generation = entry.used, .size = entry.size, .expires = entry.expires};
        PrRawString key = prRawStringCopy(prRawStringView(&entry.key));
        removeRecord(update, batch, prRawStringView(&key), meta, scratch);
        prRawStringReset(&key);
    }
}

PrStatus applyOps(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    DiskUpdate& update = *static_cast<DiskUpdate*>(context);
    DiskStorage* storage = update.storage;
    PrByteView bytes{};
    PrStatus status = prStorageSnapshotRead(snapshot, kTotalKey, &bytes);
    update.total = status == PrStatus_Ok ? u64Of(bytes) : 0;
    uint64_t total = update.total;
    if (status == PrStatus_Ok || status == PrStatus_NotFound)
        status = prStorageSnapshotRead(snapshot, kGenerationKey, &bytes);
    update.generation = DiskGeneration{};
    if (status == PrStatus_Ok && bytes.size == sizeof(DiskGeneration))
        prMemCopy(&update.generation, bytes.data, sizeof(DiskGeneration));
    DiskGeneration generation = update.generation;
    uint64_t quantum = storage->limit / kGenerations != 0 ? storage->limit / kGenerations : 1;
    update.status = status == PrStatus_NotFound ? PrStatus_Ok : status;
    update.more = false;
    storage->landing.store(prStorageSnapshotCommit(snapshot) + 1);
    storageIndexReset(&update.staged);
    update.staged = StorageIndex{};
    bool durable = false;
    RawArray<uint8_t> scratch;
    for (DiskOp& op : *update.ops) {
        if (update.status != PrStatus_Ok)
            break;
        PrStringView key = prRawStringView(&op.key);
        DiskMeta meta{};
        PrStatus found = PrStatus_NotFound;
        if (op.kind != DiskOpKind_Clear && op.kind != DiskOpKind_Tidy)
            found = stagedMeta(update, snapshot, key, &scratch, &meta);
        if (found != PrStatus_Ok && found != PrStatus_NotFound) {
            update.status = found;
            break;
        }
        switch (op.kind) {
            case DiskOpKind_Clear:
                clearAll(batch);
                storageIndexReset(&update.staged);
                update.staged = StorageIndex{};
                update.total = 0;
                durable = true;
                break;
            case DiskOpKind_Remove:
                if (found == PrStatus_Ok)
                    removeRecord(update, batch, key, meta, &scratch);
                durable = true;
                break;
            case DiskOpKind_Expire:
                if (found == PrStatus_Ok && storageExpired(storage, meta.expires))
                    removeRecord(update, batch, key, meta, &scratch);
                break;
            case DiskOpKind_Use:
                if (found == PrStatus_Ok && meta.generation < update.generation.generation) {
                    useKeyOf(meta.generation, key, &scratch);
                    prStorageBatchRemove(batch, viewOf(scratch));
                    meta.generation = update.generation.generation;
                    writeMeta(batch, key, meta, &scratch);
                    stage(update, key, &meta);
                }
                break;
            case DiskOpKind_Put: {
                size_t size = op.buffer->size;
                uint64_t replaced = found == PrStatus_Ok ? key.size + meta.size : 0;
            // A store that does not evict keeps a record only if it fits alongside what other processes committed. One
            // that does not leaves the store unchanged, the record that it would replace included.
                uint64_t kept = update.total > replaced ? update.total - replaced : 0;
                if (storage->eviction == PrStorageEviction_None && kept + key.size + size > storage->limit)
                    break;
                if (found == PrStatus_Ok) {
                    useKeyOf(meta.generation, key, &scratch);
                    prStorageBatchRemove(batch, viewOf(scratch));
                }
                DiskMeta written{.generation = update.generation.generation, .size = size, .expires = op.expires};
                update.generation.written += key.size + size;
                if (update.generation.written >= quantum)
                    update.generation = DiskGeneration{.generation = update.generation.generation + 1, .written = 0};
                writeMeta(batch, key, written, &scratch);
                keyOf('r', key, &scratch);
                prStorageBatchPut(batch, viewOf(scratch), PrByteView{op.buffer->bytes(), size});
                update.total = kept + key.size + size;
                stage(update, key, &written);
                durable = true;
                break;
            }
            default:
                break;
        }
    }
    if (update.status == PrStatus_Ok && storage->eviction == PrStorageEviction_LeastRecentlyUsed &&
            update.total > storage->limit)
        evict(update, snapshot, batch, &scratch);
    scratch.reset();
    if (update.status != PrStatus_Ok)
        return update.status;
    if (update.total != total)
        prStorageBatchPut(batch, kTotalKey, u64View(update.total));
    if (update.generation.generation != generation.generation || update.generation.written != generation.written) {
        prStorageBatchPut(batch, kGenerationKey,
            PrByteView{reinterpret_cast<const uint8_t*>(&update.generation), sizeof(DiskGeneration)});
    }
    // Uses of records in the current generation change nothing, and make no commit.
    if (prStorageBatchCount(batch) == 0)
        storage->landing.store(0);
    if (durable && storage->eviction == PrStorageEviction_None)
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    return PrStatus_Ok;
}

PrStatus clearDatabase(void* PR_NULLABLE, const PrStorageSnapshot*, PrStorageBatch* batch) {
    clearAll(batch);
    return PrStatus_Ok;
}

// Returns at least the bytes that a change of kind `kind` to `key`, with a value of `size` bytes, adds to a batch: the
// record, its metadata and its use, each with what a batch keeps of a write, and the removals of the record it
// replaces.
uint64_t changeBytes(DiskOpKind kind, uint64_t keySize, uint64_t size) {
    uint64_t keyed = 6 * (keySize + 1 + sizeof(uint64_t) + 16) + sizeof(DiskMeta);
    return kind == DiskOpKind_Put ? keyed + size : keyed;
}

// Commits pending changes on a thread of the store's pool, until none are left.
void commit(void* PR_NULLABLE context) {
    DiskStorage* storage = static_cast<DiskStorage*>(context);
    prMutexLock(&storage->mutex);
    while (storage->ops.count != 0 || storage->usesDue) {
        // The uses and the changes merge in the order in which they were made, and the changes go as far as one batch
        // holds. The uses after the last change that goes go too, after it: a use only makes its record the newest
        // used, and any later change of the record sets its own generation, so they need not wait for the changes
        // between.
        sortItems(storage->uses.span(), [](const DiskOp& a, const DiskOp& b) { return a.change < b.change; });
        RawArray<DiskOp> ops;
        uint64_t bytes = 0;
        uint32_t u = 0, o = 0;
        while (u < storage->uses.count || o < storage->ops.count) {
            bool use = o == storage->ops.count ||
                (u < storage->uses.count && storage->uses.data[u].change < storage->ops.data[o].change);
            if (!use) {
                const DiskOp& op = storage->ops.data[o];
                uint64_t size = op.buffer != nullptr ? op.buffer->size : 0;
                uint64_t added = changeBytes(op.kind, prRawStringView(&op.key).size, size);
                if (bytes != 0 && bytes + added > kChangeBudget)
                    break;
                bytes += added;
            }
            ops.push(use ? storage->uses.data[u++] : storage->ops.data[o++]);
        }
        // Each change before the first that waits is committed, and none from it on.
        uint64_t last = 0;
        if (o < storage->ops.count)
            last = storage->ops.data[o].change - 1;
        else if (ops.count != 0)
            last = ops.data[ops.count - 1].change;
        while (u < storage->uses.count)
            ops.push(storage->uses.data[u++]);
        storage->ops.erase(0, o);
        storage->uses.reset();
        storageIndexReset(&storage->used);
        storage->used = StorageIndex{};
        storage->usesDue = false;
        storage->landingDelta = 0;
        for (const DiskOp& op : ops) {
            if (op.clears == storage->clears)
                storage->landingDelta += op.delta;
        }
        prMutexUnlock(&storage->mutex);
        DiskUpdate update{
            .storage = storage,
            .ops = &ops,
            .staged = {},
            .total = 0,
            .generation = {},
            .more = false,
            .status = PrStatus_Ok,
        };
        PrStatus status = prStorageDatabaseUpdate(storage->database, applyOps, &update);
        bool more = status == PrStatus_Ok && update.more;
        // A store that evicts may lose any record, so damage that stops its commits clears it.
        if (status == PrStatus_InvalidData && storage->eviction == PrStorageEviction_LeastRecentlyUsed)
            status = prStorageDatabaseUpdate(storage->database, clearDatabase, nullptr);
        storageIndexReset(&update.staged);
        bool clearCommitted = false;
        prMutexLock(&storage->mutex);
        storage->landing.store(0);
        storage->landingDelta = 0;
        if (status != PrStatus_Ok) {
            // The store stops, and keeps what it accepted in `latest`, `delta` and `cleared`, where the changes that
            // still wait are too.
            storage->failure = status;
            for (DiskOp& op : ops)
                freeOp(op);
            ops.reset();
            for (DiskOp& op : storage->ops)
                freeOp(op);
            storage->ops.reset();
            for (DiskOp& op : storage->uses)
                freeOp(op);
            storage->uses.reset();
            storageIndexReset(&storage->used);
            storage->used = StorageIndex{};
            storage->usesDue = false;
            break;
        }
        // The committed changes are now in the database, so `latest` keeps only those still pending.
        for (DiskOp& op : ops) {
            clearCommitted = clearCommitted || op.kind == DiskOpKind_Clear;
            if (op.clears == storage->clears)
                storage->delta -= op.delta;
            freeOp(op);
        }
        ops.reset();
        for (uint32_t i = 0; i < storage->latest.entries.count;) {
            StorageEntry& entry = storage->latest.entries.data[i];
            if (entry.used > last) {
                ++i;
                continue;
            }
            storageBufferRelease(entry.buffer);
            storageIndexRemove(&storage->latest, i);
        }
        if (clearCommitted) {
            bool clearWaits = false;
            for (const DiskOp& op : storage->ops)
                clearWaits = clearWaits || op.kind == DiskOpKind_Clear;
            storage->cleared = clearWaits;
        }
        // Eviction that stopped at the budget goes on in another commit.
        if (more)
            queue(storage, DiskOpKind_Tidy, PrStringView{}, nullptr, 0);
    }
    storage->committing = false;
    prConditionBroadcast(&storage->committed);
    prMutexUnlock(&storage->mutex);
}

// Unlocks the store's mutex, and posts a commit job if changes are pending and none is posted.
void unlockAndCommit(DiskStorage* storage) {
    bool post = !storage->committing && (storage->ops.count != 0 || storage->usesDue);
    storage->committing = storage->committing || post;
    prMutexUnlock(&storage->mutex);
    if (post)
        prTaskPoolPost(storage->pool, commit, storage);
}

// Waits until no changes are pending. Called with the mutex held.
void flush(DiskStorage* storage) {
    while (storage->committing || storage->ops.count != 0 || storage->usesDue) {
        if (!storage->committing) {
            unlockAndCommit(storage);
            prMutexLock(&storage->mutex);
            continue;
        }
        prConditionWait(&storage->committed, &storage->mutex);
    }
}

// Readies the database for a store that opens it, whose eviction `context` points to. A database with no records is
// new, and takes the format. A store that evicts may lose any record, so it clears one of another format, or one that
// lost its format's record. One that does not evict holds what only it holds: it returns NotSupported for another
// format, and InvalidData for records with no format, and clears neither.
PrStatus matchFormat(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    bool evicts = *static_cast<const PrStorageEviction*>(context) == PrStorageEviction_LeastRecentlyUsed;
    PrByteView bytes{};
    PrStatus status = prStorageSnapshotRead(snapshot, kFormatKey, &bytes);
    if (status == PrStatus_Ok && u64Of(bytes) == kFormat)
        return PrStatus_Ok;
    if (status != PrStatus_Ok && status != PrStatus_NotFound)
        return status;
    if (!evicts && status == PrStatus_Ok)
        return PrStatus_NotSupported;
    if (!evicts) {
        PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
        PrByteView key{}, value{};
        PrStatus first = prStorageCursorNext(cursor, &key, &value);
        prStorageCursorDestroy(cursor);
        if (first == PrStatus_Ok)
            return PrStatus_InvalidData;
        if (first != PrStatus_NotFound)
            return first;
    }
    clearAll(batch);
    return PrStatus_Ok;
}

// Notes nothing of what a repair of a store that evicts lost, which the store may lose in any case.
void ignoreLost(void* PR_NULLABLE, PrByteView, PrByteView) {}

// ---------------------------------------------------------------------------------------------------------------------
// Store functions

void destroyStorage(PrStorage* base) {
    DiskStorage* storage = static_cast<DiskStorage*>(base);
    prMutexLock(&storage->mutex);
    storage->usesDue = storage->uses.count != 0;
    flush(storage);
    prMutexUnlock(&storage->mutex);
    storageIndexReset(&storage->used);
    storage->uses.reset();
    for (uint32_t i = 0; i < storage->latest.entries.count; ++i)
        storageBufferRelease(storage->latest.entries.data[i].buffer);
    storageIndexReset(&storage->latest);
    storage->ops.reset();
    prStorageDatabaseClose(storage->database);
    prConditionReset(&storage->committed);
    prMutexReset(&storage->mutex);
    prMemoryFree(storage);
}

// Reads the bytes of the record at `key`, whose metadata in `snapshot` is `meta`, into `*out`. Takes over `snapshot`.
PrStatus readBytes(PrStorageSnapshot* snapshot, PrStringView key, const DiskMeta& meta, RawArray<uint8_t>* scratch,
        PrStorageRecord* out) {
    keyOf('r', key, scratch);
    PrByteView bytes{};
    PrStatus status = prStorageSnapshotRead(snapshot, viewOf(*scratch), &bytes);
    if (status == PrStatus_NotFound || (status == PrStatus_Ok && bytes.size != meta.size))
        status = PrStatus_InvalidData;
    if (status != PrStatus_Ok) {
        prStorageSnapshotRelease(snapshot);
        return status;
    }
    DiskRecord* record = allocZeroed<DiskRecord>();
    record->snapshot = snapshot;
    *out = PrStorageRecord{bytes, record};
    return PrStatus_Ok;
}

PrStatus readStorage(PrStorage* base, PrStringView key, PrStorageRecord* out) {
    *out = PrStorageRecord{};
    DiskStorage* storage = static_cast<DiskStorage*>(base);
    prMutexLock(&storage->mutex);
    uint32_t position = storageIndexFind(&storage->latest, key);
    if (position != kHashMissing) {
        StorageEntry& entry = storage->latest.entries.data[position];
        if (entry.file == kGone) {
            prMutexUnlock(&storage->mutex);
            return PrStatus_NotFound;
        }
        if (storageExpired(storage, entry.expires)) {
            queueRemoval(storage, DiskOpKind_Expire, key, key.size + entry.size);
            unlockAndCommit(storage);
            return PrStatus_NotFound;
        }
        DiskRecord* record = allocZeroed<DiskRecord>();
        record->buffer = entry.buffer;
        storageBufferRetain(entry.buffer);
        noteUse(storage, key);
        unlockAndCommit(storage);
        *out = PrStorageRecord{PrByteView{record->buffer->bytes(), record->buffer->size}, record};
        return PrStatus_Ok;
    }
    if (storage->cleared) {
        prMutexUnlock(&storage->mutex);
        return PrStatus_NotFound;
    }
    // The record comes from the database.
    PrStorageSnapshot* snapshot = nullptr;
    PrStatus status = prStorageDatabaseSnapshot(storage->database, &snapshot);
    RawArray<uint8_t> scratch;
    DiskMeta meta{};
    if (status == PrStatus_Ok)
        status = readMeta(snapshot, key, &scratch, &meta);
    uint64_t size = status == PrStatus_Ok ? key.size + meta.size : 0;
    if (status == PrStatus_Ok && storageExpired(storage, meta.expires)) {
        queueRemoval(storage, DiskOpKind_Expire, key, key.size + meta.size);
        unlockAndCommit(storage);
        prStorageSnapshotRelease(snapshot);
        scratch.reset();
        return PrStatus_NotFound;
    }
    if (status == PrStatus_Ok) {
        noteUse(storage, key);
        prMutexUnlock(&storage->mutex);
        status = readBytes(snapshot, key, meta, &scratch, out);
        snapshot = nullptr;
        prMutexLock(&storage->mutex);
    }
    // A store that evicts removes a record that is damaged, unless a change of its own replaced it meanwhile. One that
    // fails to read for now stays.
    bool damaged = status == PrStatus_InvalidData;
    if (damaged && storage->eviction == PrStorageEviction_LeastRecentlyUsed && !storage->cleared &&
            storageIndexFind(&storage->latest, key) == kHashMissing)
        queueRemoval(storage, DiskOpKind_Remove, key, size);
    unlockAndCommit(storage);
    prStorageSnapshotRelease(snapshot);
    scratch.reset();
    return status;
}

void releaseRecord(PrStorage*, PrStorageRecord* record) {
    DiskRecord* disk = static_cast<DiskRecord*>(record->handle);
    storageBufferRelease(disk->buffer);
    prStorageSnapshotRelease(disk->snapshot);
    prMemoryFree(disk);
}

bool writeStorage(PrStorage* base, PrStringView key, PrByteView bytes, PrTimeSystem expires) {
    DiskStorage* storage = static_cast<DiskStorage*>(base);
    uint64_t size = key.size + bytes.size;
    bool fitsBatch = changeBytes(DiskOpKind_Put, key.size, bytes.size) <= kChangeBudget;
    StorageBuffer* buffer = size <= storage->limit && fitsBatch ? storageBufferCreate(bytes) : nullptr;
    prMutexLock(&storage->mutex);
    // A store that has stopped refuses writes.
    if (storage->failure != PrStatus_Ok) {
        storageBufferRelease(buffer);
        buffer = nullptr;
    }
    PrStorageSnapshot* snapshot = snapshotOf(storage);
    RawArray<uint8_t> scratch;
    uint64_t replaced = currentSize(storage, snapshot, key, &scratch);
    // A store that does not evict refuses a write that it cannot check against its limit.
    bool fits = buffer != nullptr && (storage->eviction == PrStorageEviction_LeastRecentlyUsed ||
        (snapshot != nullptr && currentTotal(storage, snapshot) - replaced + size <= storage->limit));
    if (!fits) {
        // A store that evicts removes the record that the write replaces.
        if (storage->eviction == PrStorageEviction_LeastRecentlyUsed && replaced != 0)
            queueRemoval(storage, DiskOpKind_Remove, key, replaced);
        unlockAndCommit(storage);
        prStorageSnapshotRelease(snapshot);
        scratch.reset();
        storageBufferRelease(buffer);
        return false;
    }
    uint64_t change = queue(storage, DiskOpKind_Put, key, buffer, int64_t(size) - int64_t(replaced), expires.ticks);
    noteLatest(storage, key, bytes.size, buffer, expires.ticks, 0, change);
    storageBufferRelease(buffer);
    unlockAndCommit(storage);
    prStorageSnapshotRelease(snapshot);
    scratch.reset();
    return true;
}

void removeStorage(PrStorage* base, PrStringView key) {
    DiskStorage* storage = static_cast<DiskStorage*>(base);
    prMutexLock(&storage->mutex);
    PrStorageSnapshot* snapshot = snapshotOf(storage);
    RawArray<uint8_t> scratch;
    uint64_t size = currentSize(storage, snapshot, key, &scratch);
    // A record whose metadata cannot be read is removed too.
    bool unreadable = false;
    if (size == 0 && !storage->cleared && storageIndexFind(&storage->latest, key) == kHashMissing) {
        DiskMeta meta{};
        PrStatus status = snapshot != nullptr ? readMeta(snapshot, key, &scratch, &meta) : PrStatus_Io;
        unreadable = status != PrStatus_Ok && status != PrStatus_NotFound;
    }
    if (size != 0 || unreadable)
        queueRemoval(storage, DiskOpKind_Remove, key, size);
    unlockAndCommit(storage);
    prStorageSnapshotRelease(snapshot);
    scratch.reset();
}

void clearStorage(PrStorage* base) {
    DiskStorage* storage = static_cast<DiskStorage*>(base);
    prMutexLock(&storage->mutex);
    // Discard the changes pending before the clear. Until the clear commits, this store treats the database's records
    // as gone.
    ++storage->clears;
    storage->delta = 0;
    queue(storage, DiskOpKind_Clear, PrStringView{}, nullptr, 0);
    for (uint32_t i = 0; i < storage->latest.entries.count; ++i)
        storageBufferRelease(storage->latest.entries.data[i].buffer);
    storageIndexReset(&storage->latest);
    storage->latest = StorageIndex{};
    storage->cleared = true;
    unlockAndCommit(storage);
}

// The store's size, count and keys reflect what every process has committed, after this store's pending changes commit.
uint64_t sizeStorage(const PrStorage* base) {
    DiskStorage* storage = const_cast<DiskStorage*>(static_cast<const DiskStorage*>(base));
    prMutexLock(&storage->mutex);
    flush(storage);
    PrStorageSnapshot* snapshot = snapshotOf(storage);
    uint64_t total = currentTotal(storage, snapshot);
    prMutexUnlock(&storage->mutex);
    prStorageSnapshotRelease(snapshot);
    return total;
}

// Calls `fn` with the key of each record, in key order, until it returns false.
template <typename Fn>
void eachKey(DiskStorage* storage, const Fn& fn) {
    prMutexLock(&storage->mutex);
    flush(storage);
    prMutexUnlock(&storage->mutex);
    PrStorageSnapshot* snapshot = snapshotOf(storage);
    if (snapshot == nullptr)
        return;
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    const uint8_t prefix = 'm';
    prStorageCursorSeek(cursor, PrByteView{&prefix, 1});
    PrByteView key{};
    PrByteView value{};
    while (prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok && key.size != 0 && key.data[0] == 'm') {
        DiskMeta meta{};
        PrStringView held{};
        if (decodeMeta(value, PrByteView{key.data + 1, key.size - 1}, &meta, &held) && !fn(held))
            break;
    }
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);
}

uint32_t countStorage(const PrStorage* base) {
    uint32_t count = 0;
    eachKey(const_cast<DiskStorage*>(static_cast<const DiskStorage*>(base)), [&count](PrStringView) {
        ++count;
        return true;
    });
    return count;
}

PrRawString keyStorage(const PrStorage* base, uint32_t position) {
    PrRawString found = prRawStringNull();
    uint32_t at = 0;
    eachKey(const_cast<DiskStorage*>(static_cast<const DiskStorage*>(base)), [&](PrStringView key) {
        if (at++ != position)
            return true;
        found = prRawStringCopy(key);
        return false;
    });
    return found;
}

PrStatus statusStorage(const PrStorage* base) {
    DiskStorage* storage = const_cast<DiskStorage*>(static_cast<const DiskStorage*>(base));
    prMutexLock(&storage->mutex);
    PrStatus failure = storage->failure;
    prMutexUnlock(&storage->mutex);
    return failure;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prStorageDiskCreate(const PrStorageDiskDesc* desc, PrStorage* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrTextBuffer path{};
    prTextBufferAppend(&path, desc->directory);
    prTextBufferAppend(&path, "/database");
    PrStorageDatabase* database = nullptr;
    bool evicts = desc->eviction == PrStorageEviction_LeastRecentlyUsed;
    PrStatus status = prStorageDatabaseOpen(desc->fs, prTextBufferView(&path), nullptr, &database);
    // A store that evicts may lose any record, so one whose database does not open for damage is repaired, keeping what
    // can be read, or starts empty if a repair reads nothing; one whose database is of a file format that this build
    // does not read, or whose records cannot be read, starts empty too.
    if ((status == PrStatus_InvalidData || status == PrStatus_NotSupported) && evicts) {
        PrStringView at = prTextBufferView(&path);
        if (status == PrStatus_InvalidData)
            status = prStorageDatabaseRepair(desc->fs, at, nullptr, ignoreLost, nullptr, nullptr, nullptr);
        if (status == PrStatus_InvalidData || status == PrStatus_NotSupported)
            status = prStorageDatabaseReset(desc->fs, at);
        if (status == PrStatus_Ok)
            status = prStorageDatabaseOpen(desc->fs, at, nullptr, &database);
    }
    prTextBufferReset(&path);
    PrStorageEviction eviction = desc->eviction;
    if (status == PrStatus_Ok)
        status = prStorageDatabaseUpdate(database, matchFormat, &eviction);
    if (status == PrStatus_InvalidData && database != nullptr && evicts)
        status = prStorageDatabaseUpdate(database, clearDatabase, nullptr);
    if (status != PrStatus_Ok) {
        prStorageDatabaseClose(database);
        return status;
    }
    DiskStorage* storage = allocZeroed<DiskStorage>();
    storage->destroyFn = destroyStorage;
    storage->readFn = readStorage;
    storage->releaseFn = releaseRecord;
    storage->writeFn = writeStorage;
    storage->removeFn = removeStorage;
    storage->clearFn = clearStorage;
    storage->sizeFn = sizeStorage;
    storage->countFn = countStorage;
    storage->keyFn = keyStorage;
    storage->statusFn = statusStorage;
    storage->limit = desc->limitBytes;
    storage->eviction = desc->eviction;
    storage->pool = desc->pool;
    storage->clock = desc->clock;
    storage->database = database;
    prMutexInit(&storage->mutex);
    prConditionInit(&storage->committed);
    // If the limit is below the records' size, a store that evicts removes what no longer fits at its first commit. A
    // store that does not evict keeps its records, and refuses writes until enough are removed.
    if (storage->eviction == PrStorageEviction_LeastRecentlyUsed) {
        prMutexLock(&storage->mutex);
        queue(storage, DiskOpKind_Tidy, PrStringView{}, nullptr, 0);
        unlockAndCommit(storage);
    }
    *out = storage;
    return PrStatus_Ok;
}
