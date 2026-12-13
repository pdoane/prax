// Databases (storage_database.h): a copy-on-write B-tree in one file.
//
// The database's directory holds:
//
// - `data`: the database, as pages of kPageBytes.
// - `lock`: locked by each commit throughout, so that the commits of every process form one order.
// - `readers/`: a file for each open database, in any process, which is locked while the database is open, and so
//   says whether the database that owns a slot of the shared memory is open still.
// - `shared`: the memory that the open databases share (Shared): the newest root, and each database's pin, the oldest
//   commit that its snapshots read.
// - `repair/`: the database that a repair copies what it can read into, whose `data` then replaces this one's.
//
// Pages 0 to 3 of `data` are roots (Meta), each the whole state of the database as of one commit: the root of the
// records' tree, the root of the free tree, and the pages in use. Slots 0 and 1 hold durable commits, and slots 2 and 3
// ordered ones. A commit writes the slot of its kind that does not hold the newest root of that kind, so the newest
// root of each kind is never being overwritten. Opening the database and committing read the four slots and take the
// newest root that is whole, which a commit then shares; a snapshot reads the shared root. An ordered root counts only
// if it builds on the newest durable root, which no power loss can undo. Creation writes every slot: commit 0 to both
// durable slots, and to the ordered ones a root that marks them unused. A root fits in a slot's first sector, which a
// power loss leaves written or not, so a slot that holds no whole root, read where no commit writes it, is damaged,
// whether it reads as nothing, as a sector that a disk lost does, or as anything else: it may have held the newest
// root, and the database reports the damage rather than read an older one as the latest.
//
// The records' tree holds records in key order. A branch holds the first key of each child after its first, and a leaf
// holds keys and values. A value too large to keep in its leaf (kInlineEntryBytes) is kept in extents of pages, which a
// tree of index pages lists. Every pointer to a page holds the checksum of the page and the commit that wrote it, and
// each read checks them, so a page that is damaged, misplaced or stale is never read as the page that its pointer
// means.
//
// A commit never writes a page that a root or a snapshot can reach. It copies each page that it changes, in memory,
// writes the copies to free pages, and writes its root. A durable commit orders its pages ahead of its root
// (prFileHandleBarrier), and then flushes the file. An ordered commit waits for neither, so a power loss may keep its
// root without its pages: the first database opened on the directory after a session that did not close checks the
// pages that the ordered commits since the durable root wrote, and goes back to the newest root whose pages the disk
// kept (recoverOrdered). The last database to close makes its ordered commits durable, so that a database closed
// cleanly has none to check, and damage to their pages is reported rather than taken for a power loss. The free tree
// records the pages that each commit stopped using, under the commit's number, as pending. They become reusable once no
// root that a power loss or damage to the newest root could return to, and no snapshot in any process, can reach them:
// once their commit is no later than the durable commit before the newest one and than every process's pin (the
// horizon). Pages that only ordered commits since the newest durable commit wrote, which no durable root reaches, are
// young: they wait only for the pins, so that ordered commits that rewrite the same pages reuse them rather than spread
// over the file. A commit makes them reusable as it starts, merging each run of pages with the reusable runs that it
// touches, so that freed space does not fragment over time. It allocates from the lowest reusable pages, which packs
// the database toward the start of the file, and once a large enough run of reusable pages ends the file, it gives them
// back to the disk by shrinking the file.

#include "pr/storage_database.h"

#include "pr/alloc.h"
#include "pr/arena.h"
#include "pr/atomic.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/mutex.h"
#include "pr/random.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/sort.h"
#include "pr/text_buffer.h"

#include "storage/src/storage_format.h"

namespace pr_impl {

// The bytes of a page.
constexpr uint32_t kPageBytes = 4096;

// The pages that hold roots, at the start of the file, and so the first page of a tree.
constexpr uint32_t kRootSlots = 4;
constexpr uint64_t kFirstPage = kRootSlots;

// A page that a tree uses starts with a header: its kind, its level (index pages), its count of entries, its page
// number and the commit that wrote it. A node's entries follow, as a table of offsets and then the entries that they
// locate, each a key and a payload.
constexpr uint32_t kHeaderBytes = 24;
constexpr uint32_t kNodeBytes = kPageBytes - kHeaderBytes;
constexpr uint32_t kEntryOverhead = 6;              // an entry's offset, key size and payload size

// The most bytes of an entry whose value is in its leaf. Larger values are kept in extents.
constexpr uint32_t kInlineEntryBytes = kPageBytes / 4;

// A pointer to a page: its number, the commit that wrote it, and its checksum.
constexpr uint32_t kPointerBytes = 24;

// The payload of a leaf entry: its kind, then the value's bytes, or the value's size and a pointer to its index.
constexpr uint32_t kLargePayloadBytes = 1 + 8 + kPointerBytes;

// The most pages of an extent of a large value, and the entries of an index page: a page number, a page count, a byte
// count and a checksum.
constexpr uint32_t kExtentPages = 256;
constexpr uint32_t kIndexEntryBytes = 24;
constexpr uint32_t kIndexCapacity = kNodeBytes / kIndexEntryBytes;
constexpr uint8_t kIndexMaxLevel = 4;

// A tree deeper than this is damaged.
constexpr uint32_t kMaxDepth = 32;

// Pages freed since the last durable commit, past which an ordered commit is made durable, so that the pages become
// reusable.
constexpr uint64_t kPendingFreeLimit = 2048;

// Pages written since the last durable commit, past which an ordered commit is made durable, so that what a database
// opened after a power loss checks of its ordered commits (recoverOrdered) stays small.
constexpr uint64_t kWrittenLimit = 2048;

// The free tree's entries. A pending entry's key is kPendingFree, the commit that freed its pages and its first page,
// each big-endian. A reusable entry's key is kReusableFree and the page after its last, big-endian, so that a seek for
// a page finds the run that holds or follows it. No two reusable runs touch. A young entry holds pages that only
// ordered commits since the newest durable commit wrote: its key is kYoungFree, that durable commit, the commit that
// freed the pages and the first page, each big-endian. Each payload is the count of pages.
constexpr uint8_t kPendingFree = 'p';
constexpr uint8_t kReusableFree = 'r';
constexpr uint8_t kYoungFree = 'y';
constexpr uint32_t kPendingKeyBytes = 17;
constexpr uint32_t kYoungKeyBytes = 25;
constexpr uint32_t kReusableKeyBytes = 9;

// The pending entries that a commit makes reusable at most, so that the commit after a large removal stays short.
constexpr uint32_t kPromoteLimit = 1024;

// The reusable runs that an allocation looks through for one that holds it whole, before it takes what the first run
// has.
constexpr uint32_t kFitSearch = 64;

// The reusable pages at the end of the file from which a commit shrinks the file. Fewer stay for reuse.
constexpr uint64_t kShrinkPages = 256;

// The most pages that a commit writes in one write, as a run of contiguous pages.
constexpr uint32_t kWriteRunPages = 256;

// The bytes that salvage copies in each commit.
constexpr uint64_t kSalvageBatchBytes = 64 << 20;

constexpr uint64_t kDefaultCacheLimit = 8 << 20;

// The pin of a database that has no snapshot.
constexpr uint64_t kNoPin = UINT64_MAX;

// The start of a root, and the version of the format that this file reads and writes.
constexpr uint8_t kMagic[8] = {'P', 'R', 'S', 'T', 'O', 'R', 'D', 'B'};
constexpr uint32_t kFormat = 4;
constexpr uint32_t kMetaChecked = 104;              // the bytes of a root that its checksum covers
constexpr uint32_t kMetaBytes = kMetaChecked + 8;   // a root and its checksum

// A root slot holds its root twice, in its first sector and in its last, so that no write of it that fails part way,
// which writes a prefix (prFileHandleWrite), leaves it without a whole root: one that tears the first copy left the
// second as it was, and one that reached the second wrote the first whole. A power loss keeps either sector or neither,
// and damage to one leaves the other.
constexpr uint32_t kSecondRoot = kPageBytes - kMetaBytes;

// The memory that the databases open on a directory share, mapped from its `shared` file, which the first database
// opened on the directory makes anew: the newest root, twice, and a slot for each open database, which holds its owner,
// the name of its reader's file, and its pin, the oldest commit that its snapshots read. Only a holder of the lock
// file's lock writes a root, into the copy that does not hold the newest whole root, so a reader always finds one
// whole, which the root's checksum tells from one being written. A slot is its database's own to write.
constexpr uint64_t kSharedMagic = 0x3152485354535250;   // "PRSTSHR1"
constexpr uint32_t kSharedRootWords = kMetaBytes / 8;
constexpr uint32_t kSharedSlots = 1024;
static_assert(kMetaBytes % 8 == 0, "a root is whole words");

// The commits of a database between the sweeps that clear the slots of databases that are gone (sweepSlots).
constexpr uint32_t kSweepCommits = 256;

static_assert(kEntryOverhead + kPrStorageKeyMaxBytes + kLargePayloadBytes <= kNodeBytes / 3,
    "a node that one entry overfills splits into two that fit");
static_assert(kEntryOverhead + kPrStorageKeyMaxBytes + kPointerBytes <= kNodeBytes / 3,
    "a branch that one entry overfills splits into two that fit");

// The kinds of page.
enum {
    PageKind_RecordLeaf = 1,
    PageKind_RecordBranch,
    PageKind_FreeLeaf,
    PageKind_FreeBranch,
    PageKind_Index,
};
typedef uint8_t PageKind;

// The kinds of value in a record leaf.
enum {
    ValueKind_Inline,
    ValueKind_Large,
};
typedef uint8_t ValueKind;

// The kinds of write in a batch.
enum {
    BatchOpKind_Put,
    BatchOpKind_Remove,
    BatchOpKind_RemoveRange,
};
typedef uint8_t BatchOpKind;

struct PagePointer {
    uint64_t page;                  // zero for an empty tree
    uint64_t commit;
    uint64_t checksum;
};

// A root: the state of the database as of commit `commit`. `durable` is the newest durable commit, which is `commit`
// itself in a durable root. `pendingFree` counts the pages that commits after `durable` freed, and `written` the pages
// that they wrote.
struct Meta {
    uint64_t commit;
    uint64_t durable;
    PagePointer records;
    PagePointer free;
    uint64_t pages;
    uint64_t pendingFree;
    uint64_t written;
};

struct SharedRoot {
    Atomic<uint64_t> words[kSharedRootWords];
};

struct SharedSlot {
    Atomic<uint64_t> owner;         // zero for a slot that no database holds
    Atomic<uint64_t> pin;
};

struct Shared {
    Atomic<uint64_t> magic;         // kSharedMagic once the first database opened on the directory has made the rest
    SharedRoot roots[2];
    SharedSlot slots[kSharedSlots];
};

// A page in a database's cache: its bytes, checked against the pointer that it was read by. A page that no one holds
// stays in the cache, least recently used first, while the cache has room.
struct CachedPage {
    CachedPage* PR_NULLABLE older;
    CachedPage* PR_NULLABLE newer;
    uint64_t page;
    uint64_t checksum;
    uint32_t references;
    uint32_t slot;                  // its position in the cache's pages, or kHashMissing if the cache does not file it
    alignas(8) uint8_t bytes[kPageBytes];
};

// A position in a tree, from its root to a leaf, holding the page of each level.
struct TreeLevel {
    CachedPage* page;
    uint32_t index;                 // the next entry to visit
};

struct TreeCursor {
    struct StorageDatabase* database;
    uint8_t leafKind;
    uint8_t branchKind;
    uint32_t depth;
    PrStatus status;                // NotFound past the last entry, sticky until a seek
    TreeLevel levels[kMaxDepth];
};

// A write in a batch: offsets into the batch's bytes of a key, and of a value or the end of a range.
struct BatchOp {
    BatchOpKind kind;
    uint32_t key;
    uint32_t keySize;
    uint32_t value;
    uint32_t valueSize;
};

// A database. A commit in this process holds `committing` throughout, and holds the lock file's lock while it reads and
// writes the roots. The lock belongs to the handle, which every thread shares, not to the thread that took it, so it is
// taken and released only with `committing` held: another thread would take it at once, and release it under a commit.
// `pinning` guards the pins of this database's snapshots, and `publishing` the writes of the oldest of them to the
// reader's file: a commit reads the pins under `pinning` alone, so that a slow write of the file holds up no commit.
// `caching` guards the cache.
struct StorageDatabase {
    PrFileSystem* fs;
    PrRawString directory;
    PrFileHandle* PR_NULLABLE data;
    PrFileHandle* PR_NULLABLE lock;
    PrFileHandle* PR_NULLABLE reader;
    PrRawString readerPath;
    uint64_t owner;                 // the name of the reader's file, which owns its slot
    PrFileHandle* PR_NULLABLE sharing;
    Shared* PR_NULLABLE shared;     // the memory of the `shared` file
    uint32_t slot;                  // the database's slot, once `slotted`
    bool slotted;
    uint32_t commitsSinceSweep;     // guarded by `committing`

    PrMutex committing;
    bool poisoned;                  // a barrier, root or flush failed, so the file's state is unknown

    PrMutex pinning;
    RawArray<uint64_t> pins;        // the commit that each snapshot pinned, whose oldest its slot holds
    uint64_t seen;                  // the newest commit that this database has read or made, guarded by `pinning`

    PrMutex caching;
    RawArray<CachedPage*> pages;    // the pages that the cache files, by page number in `index`
    KeyIndex index;
    CachedPage* PR_NULLABLE oldest;
    CachedPage* PR_NULLABLE newest;
    uint64_t idleBytes;
    uint64_t cacheLimit;
};

// A snapshot: a root and the pin that keeps its pages from reuse. `mutex` guards the values that reads return.
struct StorageSnapshot {
    StorageDatabase* database;
    Atomic<uint32_t> references;
    Meta meta;
    uint64_t pin;                   // kNoPin for a snapshot that holds no pin
    PrMutex mutex;
    Arena values;
    RawArray<uint8_t*> large;
};

struct StorageBatch {
    RawArray<uint8_t> bytes;
    RawArray<BatchOp> ops;
    uint64_t size;
    PrStorageDurability durability;
};

namespace {

PagePointer readPointer(const uint8_t* bytes) {
    return PagePointer{prMemReadLeU64(bytes), prMemReadLeU64(bytes + 8), prMemReadLeU64(bytes + 16)};
}

void writePointer(uint8_t* bytes, PagePointer pointer) {
    prMemWriteLeU64(bytes, pointer.page);
    prMemWriteLeU64(bytes + 8, pointer.commit);
    prMemWriteLeU64(bytes + 16, pointer.checksum);
}

// What a root slot holds.
enum : uint8_t {
    SlotState_Torn,                 // no whole root
    SlotState_Whole,
    SlotState_Unused,               // the root that creation writes to an ordered slot, which no ordered commit wrote
    SlotState_Foreign,              // a root of another format, whose layout, checksum included, is that format's
};
typedef uint8_t SlotState;

void encodeRoot(const Meta& meta, uint8_t* page) {
    prMemCopy(page, kMagic, sizeof(kMagic));
    prMemWriteLeU32(page + 8, kFormat);
    prMemWriteLeU32(page + 12, kPageBytes);
    prMemWriteLeU64(page + 16, meta.commit);
    prMemWriteLeU64(page + 24, meta.durable);
    writePointer(page + 32, meta.records);
    writePointer(page + 56, meta.free);
    prMemWriteLeU64(page + 80, meta.pages);
    prMemWriteLeU64(page + 88, meta.pendingFree);
    prMemWriteLeU64(page + 96, meta.written);
    prMemWriteLeU64(page + kMetaChecked, storageChecksum(PrByteView{page, kMetaChecked}));
}

// Encodes the root slot of `meta`, which holds it twice (kSecondRoot).
void encodeMeta(const Meta& meta, uint8_t* page) {
    prMemZero(page, kPageBytes);
    encodeRoot(meta, page);
    encodeRoot(meta, page + kSecondRoot);
}

// Decodes a root. Its format, which every format keeps after the magic, decides the rest of its layout, so a root of
// another format is told apart before its checksum, which only this format's layout locates.
SlotState decodeRoot(const uint8_t* page, bool durableSlot, Meta* out) {
    if (!prMemEquals(page, kMagic, sizeof(kMagic)))
        return SlotState_Torn;
    if (prMemReadLeU32(page + 8) != kFormat || prMemReadLeU32(page + 12) != kPageBytes)
        return SlotState_Foreign;
    if (prMemReadLeU64(page + kMetaChecked) != storageChecksum(PrByteView{page, kMetaChecked}))
        return SlotState_Torn;
    Meta meta{
        .commit = prMemReadLeU64(page + 16),
        .durable = prMemReadLeU64(page + 24),
        .records = readPointer(page + 32),
        .free = readPointer(page + 56),
        .pages = prMemReadLeU64(page + 80),
        .pendingFree = prMemReadLeU64(page + 88),
        .written = prMemReadLeU64(page + 96),
    };
    bool consistent = meta.pages >= kFirstPage && meta.records.page < meta.pages && meta.free.page < meta.pages &&
        (meta.records.page == 0 || meta.records.page >= kFirstPage) &&
        (meta.free.page == 0 || meta.free.page >= kFirstPage) &&
        (durableSlot ? meta.durable == meta.commit : meta.durable < meta.commit || meta.commit == 0);
    if (!consistent)
        return SlotState_Torn;
    *out = meta;
    return durableSlot || meta.commit != 0 ? SlotState_Whole : SlotState_Unused;
}

// Decodes a root slot: its first root if that is of this format and whole, and otherwise its second (kSecondRoot). A
// slot is of another format if neither is whole and either is of another format.
SlotState decodeMeta(const uint8_t* page, bool durableSlot, Meta* out) {
    SlotState first = decodeRoot(page, durableSlot, out);
    if (first == SlotState_Whole || first == SlotState_Unused)
        return first;
    SlotState second = decodeRoot(page + kSecondRoot, durableSlot, out);
    if (second == SlotState_Whole || second == SlotState_Unused)
        return second;
    return first == SlotState_Foreign || second == SlotState_Foreign ? SlotState_Foreign : SlotState_Torn;
}

// The roots that the slots hold: the newest whole root, and the slots that the next commit of each kind writes.
struct Roots {
    Meta newest;
    Meta durableRoot;               // the newest whole durable root
    Meta earlier;                   // the ordered root before the newest, if the newest is ordered and that one follows
                                    // the same durable root, or commit 0
    uint64_t fallback;              // the commit of the older whole durable root, or of the newest if there is none
    uint64_t highest;               // the highest commit of any whole root, which the next commit numbers past
    uint8_t durableSlot;
    uint8_t orderedSlot;
    bool damaged;                   // a slot holds neither a whole root nor nothing: damage, unless a commit writes it
};

// An entry of a node: a key, and a payload that is a value or a pointer to a child.
struct Entry {
    PrByteView key;
    PrByteView payload;
};

// ---------------------------------------------------------------------------------------------------------------------
// Paths and files

void appendPath(const StorageDatabase* database, PrStringView name, PrTextBuffer* out) {
    prTextBufferClear(out);
    prTextBufferAppend(out, prRawStringView(&database->directory));
    prTextBufferAppendChar(out, '/');
    prTextBufferAppend(out, name);
}

// Returns true if `path` names anything on `fs`.
bool fileExists(PrFileSystem* fs, PrStringView path) {
    PrFileInfo info;
    return prFileInfo(fs, path, &info);
}

// Reads `size` bytes at `offset` of `file`. Returns Io if the read fails, and InvalidData if the file ends first.
PrStatus readExact(PrFileHandle* file, uint64_t offset, void* out, size_t size) {
    size_t read = 0;
    if (!prFileHandleRead(file, offset, out, size, &read))
        return PrStatus_Io;
    return read == size ? PrStatus_Ok : PrStatus_InvalidData;
}

// Reads the root slots of `file` into `*out`. Returns NotSupported if no durable root of this format is whole and a
// slot holds a root of another format, as a build of another format wrote it, and InvalidData if no durable root is
// whole otherwise. Beside whole roots of this format, a root of another format is damage.
PrStatus readRoots(PrFileHandle* file, Roots* out) {
    uint8_t* slots = static_cast<uint8_t*>(prMemoryAlloc(size_t(kPageBytes) * kRootSlots));
    PrStatus status = readExact(file, 0, slots, size_t(kPageBytes) * kRootSlots);
    Meta metas[kRootSlots]{};
    SlotState states[kRootSlots]{};
    out->damaged = false;
    bool foreign = false;
    for (uint32_t slot = 0; slot < kRootSlots && status == PrStatus_Ok; ++slot) {
        states[slot] = decodeMeta(slots + size_t(slot) * kPageBytes, slot < 2, &metas[slot]);
        foreign = foreign || states[slot] == SlotState_Foreign;
        // Every slot was written as the database was made, so one without a whole root lost it.
        out->damaged = out->damaged || states[slot] == SlotState_Torn || states[slot] == SlotState_Foreign;
    }
    prMemoryFree(slots);
    if (status != PrStatus_Ok)
        return status;
    int32_t durable = -1;
    for (uint32_t slot = 0; slot < 2; ++slot)
        if (states[slot] == SlotState_Whole && (durable < 0 || metas[slot].commit > metas[durable].commit))
            durable = int32_t(slot);
    if (durable < 0)
        return foreign ? PrStatus_NotSupported : PrStatus_InvalidData;
    // An ordered root counts only if it follows the durable root. One that followed a durable root that has since
    // failed its checks belongs to a history that the database left, and the next ordered commit may write over it.
    int32_t ordered = -1;
    for (uint32_t slot = 2; slot < kRootSlots; ++slot) {
        bool follows = states[slot] == SlotState_Whole && metas[slot].durable == metas[durable].commit;
        if (follows && (ordered < 0 || metas[slot].commit > metas[ordered].commit))
            ordered = int32_t(slot);
    }
    out->newest = ordered >= 0 ? metas[ordered] : metas[durable];
    out->durableRoot = metas[durable];
    out->earlier = Meta{};
    uint32_t otherOrdered = ordered == 2 ? 3 : 2;
    if (ordered >= 0 && states[otherOrdered] == SlotState_Whole && metas[otherOrdered].durable == metas[durable].commit)
        out->earlier = metas[otherOrdered];
    uint32_t other = uint32_t(1 - durable);
    out->fallback = metas[durable].commit;
    if (states[other] == SlotState_Whole && metas[other].commit < out->fallback)
        out->fallback = metas[other].commit;
    // The next commit is numbered past every whole root, so that no root of a left history can ever name it as its
    // durable commit.
    out->highest = 0;
    for (uint32_t slot = 0; slot < kRootSlots; ++slot)
        if (states[slot] == SlotState_Whole && metas[slot].commit > out->highest)
            out->highest = metas[slot].commit;
    // Without damage, no whole root is newer than the newest: an ordered root names a durable root only once that is
    // flushed, and a repair numbers its commit past every root. One that is newer followed a durable root that the disk
    // lost after it was flushed, so the newest is not the latest commit: damage, never an older commit taken for it.
    out->damaged = out->damaged || out->highest > out->newest.commit;
    out->durableSlot = uint8_t(other);
    out->orderedSlot = ordered == 2 ? 3 : 2;
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Pages

uint32_t pageCount(const uint8_t* page) {
    return prMemReadLeU16(page + 2);
}

uint64_t pageNumber(const uint8_t* page) {
    return prMemReadLeU64(page + 8);
}

uint64_t pageCommit(const uint8_t* page) {
    return prMemReadLeU64(page + 16);
}

Entry pageEntry(const uint8_t* page, uint32_t index) {
    const uint8_t* entry = page + prMemReadLeU16(page + kHeaderBytes + 2 * index);
    uint16_t keySize = prMemReadLeU16(entry);
    uint16_t payloadSize = prMemReadLeU16(entry + 2);
    return Entry{PrByteView{entry + 4, keySize}, PrByteView{entry + 4 + keySize, payloadSize}};
}

bool isLeaf(uint8_t kind) {
    return kind == PageKind_RecordLeaf || kind == PageKind_FreeLeaf;
}

// Returns true if the node page `page` is well formed: entries in bounds, in increasing key order, with payloads of its
// kind.
bool nodeWellFormed(const uint8_t* page) {
    uint8_t kind = page[0];
    uint32_t count = pageCount(page);
    if (count == 0 || kHeaderBytes + 2 * count > kPageBytes)
        return false;
    PrByteView previous{};
    for (uint32_t i = 0; i < count; ++i) {
        uint32_t offset = prMemReadLeU16(page + kHeaderBytes + 2 * i);
        if (offset < kHeaderBytes + 2 * count || offset + 4 > kPageBytes)
            return false;
        uint32_t keySize = prMemReadLeU16(page + offset);
        uint32_t payloadSize = prMemReadLeU16(page + offset + 2);
        if (keySize > kPrStorageKeyMaxBytes || offset + 4 + keySize + payloadSize > kPageBytes)
            return false;
        Entry entry = pageEntry(page, i);
        if (i == 0 ? !isLeaf(kind) && keySize != 0 : storageCompare(previous, entry.key) >= 0)
            return false;
        previous = entry.key;
        switch (kind) {
            case PageKind_RecordBranch:
            case PageKind_FreeBranch:
                if (payloadSize != kPointerBytes || readPointer(entry.payload.data).page < kFirstPage)
                    return false;
                break;
            case PageKind_RecordLeaf:
                if (payloadSize == 0 || entry.payload.data[0] > ValueKind_Large)
                    return false;
                if (entry.payload.data[0] == ValueKind_Large &&
                        (payloadSize != kLargePayloadBytes || prMemReadLeU64(entry.payload.data + 1) == 0 ||
                            readPointer(entry.payload.data + 9).page < kFirstPage))
                    return false;
                break;
            case PageKind_FreeLeaf: {
                bool pending = keySize == kPendingKeyBytes && entry.key.data[0] == kPendingFree;
                bool reusable = keySize == kReusableKeyBytes && entry.key.data[0] == kReusableFree;
                bool young = keySize == kYoungKeyBytes && entry.key.data[0] == kYoungFree;
                if (!(pending || reusable || young) || payloadSize != 8 || prMemReadLeU64(entry.payload.data) == 0)
                    return false;
                break;
            }
            default:
                return false;
        }
    }
    return true;
}

// Returns true if the index page `page` is well formed.
bool indexWellFormed(const uint8_t* page) {
    uint32_t count = pageCount(page);
    uint8_t level = page[1];
    if (count == 0 || count > kIndexCapacity || level > kIndexMaxLevel)
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        const uint8_t* entry = page + kHeaderBytes + i * kIndexEntryBytes;
        uint64_t number = prMemReadLeU64(entry);
        uint32_t pages = prMemReadLeU32(entry + 8);
        uint32_t bytes = prMemReadLeU32(entry + 12);
        if (number < kFirstPage)
            return false;
        // An extent fills each of its pages but the last, which it does not leave empty. An inner level's entry is an
        // index page.
        bool extent = pages != 0 && pages <= kExtentPages && bytes > uint64_t(pages - 1) * kPageBytes &&
            bytes <= uint64_t(pages) * kPageBytes;
        if (level == 0 ? !extent : pages != 1)
            return false;
    }
    return true;
}

// Removes `page` from the cache's pages and their index.
void unfile(StorageDatabase* database, CachedPage* page) {
    uint32_t slot = page->slot;
    uint32_t last = database->pages.count - 1;
    database->index.index.erase(KeyIndex::hashOf(page->page), slot);
    if (slot != last) {
        CachedPage* moved = database->pages.data[last];
        database->index.index.relocate(KeyIndex::hashOf(moved->page), last, slot);
        database->pages.data[slot] = moved;
        moved->slot = slot;
    }
    database->pages.pop();
    page->slot = kHashMissing;
}

// Returns the page that the cache files for page number `number`, or null.
CachedPage* PR_NULLABLE filed(StorageDatabase* database, uint64_t number) {
    uint32_t at = database->index.find(number, [database](uint32_t i) { return database->pages.data[i]->page; });
    return at == kHashMissing ? nullptr : database->pages.data[at];
}

// Unlinks `page` from the cache's list of unreferenced pages.
void unlinkIdle(StorageDatabase* database, CachedPage* page) {
    if (page->older != nullptr)
        page->older->newer = page->newer;
    else
        database->oldest = page->newer;
    if (page->newer != nullptr)
        page->newer->older = page->older;
    else
        database->newest = page->older;
    page->older = page->newer = nullptr;
    database->idleBytes -= kPageBytes;
}

// Drops a reference to `page`. A page that no one holds stays in the cache while it has room.
void releasePage(StorageDatabase* database, CachedPage* PR_NULLABLE page) {
    if (page == nullptr)
        return;
    prMutexLock(&database->caching);
    if (--page->references != 0) {
        prMutexUnlock(&database->caching);
        return;
    }
    if (page->slot == kHashMissing) {
        prMutexUnlock(&database->caching);
        prMemoryFree(page);
        return;
    }
    page->older = database->newest;
    if (database->newest != nullptr)
        database->newest->newer = page;
    else
        database->oldest = page;
    database->newest = page;
    database->idleBytes += kPageBytes;
    while (database->idleBytes > database->cacheLimit) {
        CachedPage* evicted = database->oldest;
        unlinkIdle(database, evicted);
        unfile(database, evicted);
        prMemoryFree(evicted);
    }
    prMutexUnlock(&database->caching);
}

// Files `page`, which its caller holds, in the cache in place of what the cache filed for its page number, with
// `caching` held. A page that it replaces and that someone holds is freed once they release it.
void fileCached(StorageDatabase* database, CachedPage* page) {
    CachedPage* replaced = filed(database, page->page);
    if (replaced != nullptr) {
        unfile(database, replaced);
        if (replaced->references == 0) {
            unlinkIdle(database, replaced);
            prMemoryFree(replaced);
        }
    }
    page->slot = database->pages.count;
    database->pages.push(page);
    database->index.insert(page->page, page->slot);
}

// Reads the page that `pointer` points to, checks it, and sets `*out` to it, held for the caller (releasePage). The
// page must be of kind `kindA` or `kindB`. Returns Io if it cannot be read, and InvalidData if it is not the page that
// the pointer means.
PrStatus readPage(StorageDatabase* database, PagePointer pointer, uint8_t kindA, uint8_t kindB, CachedPage** out) {
    *out = nullptr;
    if (pointer.page < kFirstPage)
        return PrStatus_InvalidData;
    prMutexLock(&database->caching);
    CachedPage* found = filed(database, pointer.page);
    if (found != nullptr && found->checksum == pointer.checksum) {
        if (found->references++ == 0)
            unlinkIdle(database, found);
        *out = found;
    }
    prMutexUnlock(&database->caching);
    if (*out == nullptr) {
        CachedPage* page = static_cast<CachedPage*>(prMemoryAlloc(sizeof(CachedPage)));
        PrStatus status = readExact(database->data, pointer.page * kPageBytes, page->bytes, kPageBytes);
        if (status == PrStatus_Ok) {
            bool matches = storageChecksum(PrByteView{page->bytes, kPageBytes}) == pointer.checksum &&
                pageNumber(page->bytes) == pointer.page && pageCommit(page->bytes) == pointer.commit &&
                (page->bytes[0] == PageKind_Index ? indexWellFormed(page->bytes) : nodeWellFormed(page->bytes));
            status = matches ? PrStatus_Ok : PrStatus_InvalidData;
        }
        if (status != PrStatus_Ok) {
            prMemoryFree(page);
            return status;
        }
        page->older = page->newer = nullptr;
        page->page = pointer.page;
        page->checksum = pointer.checksum;
        page->references = 1;
        prMutexLock(&database->caching);
        fileCached(database, page);
        prMutexUnlock(&database->caching);
        *out = page;
    }
    uint8_t kind = (*out)->bytes[0];
    if (kind != kindA && kind != kindB) {
        releasePage(database, *out);
        *out = nullptr;
        return PrStatus_InvalidData;
    }
    return PrStatus_Ok;
}

// Returns the index of the first entry of a node, a page or a node of a commit, whose key is at or after `key`.
template <typename Node>
uint32_t lowerBound(const Node& node, uint32_t count, PrByteView key) {
    uint32_t low = 0, high = count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (storageCompare(node(middle), key) < 0)
            low = middle + 1;
        else
            high = middle;
    }
    return low;
}

// Returns the index of the child of a branch whose keys may include `key`: the last whose first key is at or before it.
template <typename Node>
uint32_t childIndex(const Node& node, uint32_t count, PrByteView key) {
    uint32_t low = 1, high = count;
    while (low < high) {
        uint32_t middle = low + (high - low) / 2;
        if (storageCompare(node(middle), key) <= 0)
            low = middle + 1;
        else
            high = middle;
    }
    return low - 1;
}

uint32_t pageLowerBound(const uint8_t* page, PrByteView key) {
    return lowerBound([page](uint32_t i) { return pageEntry(page, i).key; }, pageCount(page), key);
}

uint32_t pageChildIndex(const uint8_t* page, PrByteView key) {
    return childIndex([page](uint32_t i) { return pageEntry(page, i).key; }, pageCount(page), key);
}

// Returns the bytes that the entries of the node page `page` take.
uint32_t pageUsedBytes(const uint8_t* page) {
    uint32_t bytes = 0;
    for (uint32_t i = 0; i < pageCount(page); ++i) {
        Entry entry = pageEntry(page, i);
        bytes += kEntryOverhead + uint32_t(entry.key.size + entry.payload.size);
    }
    return bytes;
}

// ---------------------------------------------------------------------------------------------------------------------
// Tree cursors

TreeCursor treeCursor(StorageDatabase* database, uint8_t leafKind, uint8_t branchKind) {
    TreeCursor cursor{};
    cursor.database = database;
    cursor.leafKind = leafKind;
    cursor.branchKind = branchKind;
    cursor.status = PrStatus_NotFound;
    return cursor;
}

void treeCursorClear(TreeCursor& cursor) {
    while (cursor.depth > 0)
        releasePage(cursor.database, cursor.levels[--cursor.depth].page);
}

// Pushes the page that `pointer` points to. Sets the cursor's status and returns false if it cannot be read.
bool treeCursorPush(TreeCursor& cursor, PagePointer pointer) {
    CachedPage* page = nullptr;
    PrStatus status = PrStatus_InvalidData;
    if (cursor.depth < kMaxDepth)
        status = readPage(cursor.database, pointer, cursor.leafKind, cursor.branchKind, &page);
    if (status != PrStatus_Ok) {
        treeCursorClear(cursor);
        cursor.status = status;
        return false;
    }
    cursor.levels[cursor.depth++] = TreeLevel{page, 0};
    return true;
}

// Moves the cursor to before the first entry of the tree at `root` whose key is at or after `key`.
void treeCursorSeek(TreeCursor& cursor, PagePointer root, PrByteView key) {
    treeCursorClear(cursor);
    cursor.status = PrStatus_Ok;
    if (root.page == 0)
        return;
    PagePointer pointer = root;
    while (treeCursorPush(cursor, pointer)) {
        TreeLevel& level = cursor.levels[cursor.depth - 1];
        const uint8_t* page = level.page->bytes;
        if (isLeaf(page[0])) {
            level.index = pageLowerBound(page, key);
            return;
        }
        uint32_t child = pageChildIndex(page, key);
        level.index = child + 1;
        pointer = readPointer(pageEntry(page, child).payload.data);
    }
}

// Reads the next entry into `*out`, valid until the next call. Returns Ok, NotFound past the last entry, or the error
// that ended the cursor.
PrStatus treeCursorNext(TreeCursor& cursor, Entry* out) {
    while (cursor.status == PrStatus_Ok) {
        if (cursor.depth == 0) {
            cursor.status = PrStatus_NotFound;
            break;
        }
        TreeLevel& level = cursor.levels[cursor.depth - 1];
        const uint8_t* page = level.page->bytes;
        if (level.index >= pageCount(page)) {
            releasePage(cursor.database, level.page);
            --cursor.depth;
        } else if (isLeaf(page[0])) {
            *out = pageEntry(page, level.index++);
            return PrStatus_Ok;
        } else {
            treeCursorPush(cursor, readPointer(pageEntry(page, level.index++).payload.data));
        }
    }
    *out = Entry{};
    return cursor.status;
}

// ---------------------------------------------------------------------------------------------------------------------
// Large values

struct LargeValue {
    uint64_t size;
    PagePointer index;
};

LargeValue largeValueOf(PrByteView payload) {
    return LargeValue{prMemReadLeU64(payload.data + 1), readPointer(payload.data + 9)};
}

struct IndexEntry {
    uint64_t page;
    uint32_t pages;
    uint32_t bytes;
    uint64_t checksum;
};

IndexEntry indexEntry(const uint8_t* page, uint32_t index) {
    const uint8_t* entry = page + kHeaderBytes + index * kIndexEntryBytes;
    return IndexEntry{
        prMemReadLeU64(entry), prMemReadLeU32(entry + 8), prMemReadLeU32(entry + 12),
        prMemReadLeU64(entry + 16),
    };
}

// Reads the extents that the index page at `pointer` lists into `out`, from `*at`, which it advances. `extent` is
// called with the page and page count of each page and extent that the value takes, if it is not null.
template <typename ExtentFn>
PrStatus readIndex(StorageDatabase* database, PagePointer pointer, uint8_t* PR_NULLABLE out, uint64_t size,
        uint64_t* at, uint32_t depth, const ExtentFn& extent) {
    CachedPage* page = nullptr;
    PrStatus status = PrStatus_InvalidData;
    if (depth <= kIndexMaxLevel)
        status = readPage(database, pointer, PageKind_Index, PageKind_Index, &page);
    if (status != PrStatus_Ok)
        return status;
    extent(pointer.page, 1);
    uint8_t level = page->bytes[1];
    for (uint32_t i = 0; i < pageCount(page->bytes) && status == PrStatus_Ok; ++i) {
        IndexEntry entry = indexEntry(page->bytes, i);
        if (level != 0) {
            PagePointer child{entry.page, pointer.commit, entry.checksum};
            status = readIndex(database, child, out, size, at, depth + 1, extent);
            continue;
        }
        extent(entry.page, entry.pages);
        if (entry.bytes > size - *at) {
            status = PrStatus_InvalidData;
        } else if (out != nullptr) {
            status = readExact(database->data, entry.page * kPageBytes, out + *at, entry.bytes);
            if (status == PrStatus_Ok && storageChecksum(PrByteView{out + *at, entry.bytes}) != entry.checksum)
                status = PrStatus_InvalidData;
        }
        *at += entry.bytes;
    }
    releasePage(database, page);
    return status;
}

// Reads the large value `value` into `out`, which holds its size.
PrStatus readLarge(StorageDatabase* database, LargeValue value, uint8_t* out) {
    uint64_t at = 0;
    PrStatus status = readIndex(database, value.index, out, value.size, &at, 0, [](uint64_t, uint64_t) {});
    return status == PrStatus_Ok && at != value.size ? PrStatus_InvalidData : status;
}

// ---------------------------------------------------------------------------------------------------------------------
// Shared memory

void collectName(void* PR_NULLABLE context, const PrFileDirectoryEntry* entry) {
    static_cast<RawArray<PrRawString>*>(context)->push(prRawStringCopy(entry->name));
}

// Returns the owner that a reader's file's name names, the number that it is in hexadecimal, or zero for another name.
uint64_t readerOwner(PrStringView name) {
    if (name.size == 0 || name.size > 16)
        return 0;
    uint64_t owner = 0;
    for (char c : name) {
        uint32_t digit = 16;
        if (c >= '0' && c <= '9')
            digit = uint32_t(c - '0');
        else if (c >= 'a' && c <= 'f')
            digit = uint32_t(c - 'a' + 10);
        if (digit == 16)
            return 0;
        owner = owner * 16 + digit;
    }
    return owner;
}

// Sets `*out` to the root that the shared memory's copy `copy` holds, and returns true, or returns false if it holds
// none whole.
bool readSharedCopy(const SharedRoot& copy, Meta* out) {
    alignas(8) uint8_t bytes[kSharedRootWords * 8];
    for (uint32_t i = 0; i < kSharedRootWords; ++i)
        prMemWriteLeU64(bytes + i * 8, copy.words[i].loadRelaxed());
    return decodeRoot(bytes, true, out) == SlotState_Whole || decodeRoot(bytes, false, out) == SlotState_Whole;
}

// Puts `meta`'s root into the copy of the shared memory's root that does not hold the newest whole root, with the lock
// file's lock held, since only its holder writes them, so that a reader that meets the write takes the other copy. A
// fence after it orders it ahead of what the lock's next holder reads of the pins (oldestPin).
void shareRoot(StorageDatabase* database, const Meta& meta) {
    Meta held[2]{};
    bool whole[2] = {
        readSharedCopy(database->shared->roots[0], &held[0]),
        readSharedCopy(database->shared->roots[1], &held[1]),
    };
    uint32_t newest = whole[1] && (!whole[0] || held[1].commit > held[0].commit) ? 1 : 0;
    uint32_t into = whole[newest] ? 1 - newest : 0;
    alignas(8) uint8_t bytes[kSharedRootWords * 8]{};
    encodeRoot(meta, bytes);
    for (uint32_t i = 0; i < kSharedRootWords; ++i)
        database->shared->roots[into].words[i].storeRelaxed(prMemReadLeU64(bytes + i * 8));
    atomicFence();
}

// Shares the newest root that the file holds, with the lock file's lock held, after a commit whose root or flush
// failed: its root may be in the file, where every later opening and commit finds it, so snapshots read it too. A file
// whose roots cannot be read shares nothing, and snapshots refresh once they find the shared root older than one seen.
void shareWritten(StorageDatabase* database) {
    Roots roots{};
    if (readRoots(database->data, &roots) == PrStatus_Ok && !roots.damaged)
        shareRoot(database, roots.newest);
}

// Sets `*out` to the newest whole root that the shared memory holds, and returns true, or returns false if it holds
// none, as after a process died writing one copy while the other held no root.
bool readSharedRoot(StorageDatabase* database, Meta* out) {
    Meta held[2]{};
    bool whole[2] = {
        readSharedCopy(database->shared->roots[0], &held[0]),
        readSharedCopy(database->shared->roots[1], &held[1]),
    };
    if (!whole[0] && !whole[1])
        return false;
    *out = whole[1] && (!whole[0] || held[1].commit > held[0].commit) ? held[1] : held[0];
    return true;
}

// Writes the oldest pin of the database's snapshots to its slot, with `pinning` held, so that no publish of an older
// count of the pins lands after a newer one.
void publishPin(StorageDatabase* database) {
    uint64_t pin = kNoPin;
    for (uint64_t each : database->pins)
        pin = each < pin ? each : pin;
    database->shared->slots[database->slot].pin.store(pin);
}

// Clears the slots of databases that are gone, with the lock file's lock held, as opening and commits do now and then:
// a reader's file that no process holds belongs to a database that is gone, and is removed, and a slot whose owner has
// no reader's file that a process holds is cleared, so that its pin keeps no pages. Opening and the sweep hold the
// lock, so no slot is claimed meanwhile by a database whose reader's file is not made yet.
void sweepSlots(StorageDatabase* database) {
    PrFileSystem* fs = database->fs;
    PrTextBuffer path{};
    appendPath(database, "readers", &path);
    RawArray<PrRawString> names{};
    bool listed = prFileDirectoryEachEntry(fs, prTextBufferView(&path), collectName, &names);
    RawArray<uint64_t> live{};
    for (PrRawString& name : names) {
        uint64_t owner = readerOwner(prRawStringView(&name));
        appendPath(database, "readers/", &path);
        prTextBufferAppend(&path, prRawStringView(&name));
        if (owner == database->owner) {
            live.push(owner);
            continue;
        }
        PrFileHandle* file = nullptr;
        PrStatus status = prFileHandleOpen(fs, prTextBufferView(&path), PrFileAccess_Write, &file);
        if (status == PrStatus_Ok && prFileHandleLock(file, PrFileLock_Exclusive, false) == PrStatus_Ok)
            prFileRemove(fs, prTextBufferView(&path));
        else if (status != PrStatus_NotFound)
            live.push(owner);
        prFileHandleClose(file);
    }
    for (PrRawString& name : names)
        prRawStringReset(&name);
    names.reset();
    prTextBufferReset(&path);
    // A directory that cannot be listed says nothing of who is gone.
    if (listed) {
        for (SharedSlot& slot : database->shared->slots) {
            uint64_t owner = slot.owner.load();
            bool alive = false;
            for (uint64_t each : live)
                alive = alive || each == owner;
            if (owner != 0 && !alive) {
                slot.pin.store(kNoPin);
                slot.owner.store(0);
            }
        }
    }
    live.reset();
}

// Claims a slot for the database, with the lock file's lock held, sweeping the slots of databases that are gone if none
// is free. Returns Limit if every slot is held.
PrStatus claimSlot(StorageDatabase* database) {
    for (uint32_t round = 0; round < 2; ++round) {
        for (uint32_t i = 0; i < kSharedSlots; ++i) {
            SharedSlot& slot = database->shared->slots[i];
            if (slot.owner.load() != 0)
                continue;
            slot.pin.store(kNoPin);
            slot.owner.store(database->owner);
            database->slot = i;
            return PrStatus_Ok;
        }
        sweepSlots(database);
    }
    return PrStatus_Limit;
}

// Returns the oldest pin of every database open on the directory, including `database`, with the lock file's lock held.
// A slot whose database is gone keeps its pin until a sweep clears it, which a commit makes every kSweepCommits.
uint64_t oldestPin(StorageDatabase* database) {
    if (++database->commitsSinceSweep >= kSweepCommits) {
        database->commitsSinceSweep = 0;
        sweepSlots(database);
    }
    atomicFence();
    uint64_t oldest = kNoPin;
    for (const SharedSlot& slot : database->shared->slots) {
        uint64_t pin = slot.pin.load();
        if (slot.owner.load() != 0 && pin < oldest)
            oldest = pin;
    }
    return oldest;
}

// Maps the shared memory of the database's directory.
PrStatus mapShared(StorageDatabase* database) {
    PrTextBuffer path{};
    appendPath(database, "shared", &path);
    PrStatus status = prFileHandleOpen(database->fs, prTextBufferView(&path), PrFileAccess_Create, &database->sharing);
    prTextBufferReset(&path);
    void* memory = nullptr;
    if (status == PrStatus_Ok)
        status = prFileHandleMap(database->sharing, sizeof(Shared), &memory);
    if (status != PrStatus_Ok)
        return status == PrStatus_NotSupported ? status : PrStatus_Io;
    database->shared = static_cast<Shared*>(memory);
    return PrStatus_Ok;
}

// Makes the shared memory anew, as the first database opened on the directory does, with the lock file's lock held:
// what it held was of databases that are gone, and after a power loss, of none.
void makeShared(StorageDatabase* database, const Meta& newest) {
    Shared* shared = database->shared;
    shared->magic.store(0);
    for (SharedRoot& copy : shared->roots) {
        for (Atomic<uint64_t>& word : copy.words)
            word.storeRelaxed(0);
    }
    for (SharedSlot& slot : shared->slots) {
        slot.owner.storeRelaxed(0);
        slot.pin.storeRelaxed(kNoPin);
    }
    shareRoot(database, newest);
    shared->magic.store(kSharedMagic);
}

// ---------------------------------------------------------------------------------------------------------------------
// Commits

struct MutNode;

// An entry of a node that a commit changes. A branch's entry points to a node of the commit (`child`) or to a page
// (`payload`).
struct MutEntry {
    PrByteView key;
    PrByteView payload;
    MutNode* PR_NULLABLE child;
};

// A node that a commit writes.
struct MutNode {
    PageKind kind;
    bool discarded;
    uint32_t bytes;                 // the bytes of its entries, as kNodeBytes counts them
    uint64_t page;                  // the page it is written to, once assigned
    RawArray<MutEntry> entries;
};

uint32_t entryBytes(const MutEntry& entry) {
    uint32_t payload = entry.child != nullptr ? kPointerBytes : uint32_t(entry.payload.size);
    return kEntryOverhead + uint32_t(entry.key.size) + payload;
}

// A tree that a commit changes: its committed root, until the commit changes it, and then its root node.
struct Tree {
    PagePointer root;
    MutNode* PR_NULLABLE node;
    uint8_t leafKind;
    uint8_t branchKind;
};

struct Extent {
    uint64_t page;
    uint64_t count;
};

// A run of reusable pages that a commit may use, of which it takes pages from the start. Its entry in the free tree
// keeps its key, the page after its last, as the commit takes them.
struct PoolExtent {
    uint64_t page;
    uint64_t count;
    uint64_t taken;
    uint64_t filed;                 // the pages taken that the free tree shows
};

// A large value that the commit writes: its index page, and its pages, in `freshPages`.
struct FreshValue {
    uint64_t index;
    uint32_t first;
    uint32_t count;
};

struct PageWrite {
    uint64_t page;
    PrByteView bytes;
    bool node;                      // a node's page, which the cache files once the commit is the latest
    uint64_t checksum;              // a node's checksum, which its pointer holds
};

struct Commit {
    StorageDatabase* database;
    Meta base;
    uint64_t number;
    uint64_t horizon;               // pages freed by commits up to this one may be reused
    uint64_t pinned;                // the oldest pin of any database: young pages freed by commits up to this one may
                                    // be reused
    uint64_t pages;                 // the pages in use, which grows as allocation extends the file
    Arena arena;
    RawArray<CachedPage*> held;     // pages whose bytes the commit's entries view
    RawArray<MutNode*> nodes;
    RawArray<PageWrite> writes;
    RawArray<Extent> freed;         // the pages that the commit stops using, which it files as pending
    uint32_t freedFiled;            // the start of `freed` that the free tree holds
    uint64_t freedPages;
    uint64_t youngPages;            // the young pages that it frees that commits before it wrote
    RawArray<Extent> young;         // the pages that it stops using that no durable root reaches, which it files as
    uint32_t youngFiled;            // young
    RawArray<PoolExtent> pool;      // the reusable runs, in page order, that the commit has looked at
    uint32_t poolAt;                // the first run of `pool` that has pages left
    uint64_t poolNext;              // the free tree's next run ends at or after this page
    bool poolEnd;                   // the free tree has no more reusable runs
    bool shrunk;                    // the commit gave the reusable pages at the end of the file back
    RawArray<FreshValue> fresh;
    RawArray<Extent> freshPages;
    Tree records;
    Tree free;
    PrStatus unfreed;               // the first failure to read a page that the commit frees, which fails the commit
};

void commitReset(Commit& commit) {
    for (CachedPage* page : commit.held)
        releasePage(commit.database, page);
    for (MutNode* node : commit.nodes) {
        node->entries.reset();
        prMemoryFree(node);
    }
    commit.arena.reset();
    commit.held.reset();
    commit.nodes.reset();
    commit.writes.reset();
    commit.freed.reset();
    commit.young.reset();
    commit.pool.reset();
    commit.fresh.reset();
    commit.freshPages.reset();
}

uint8_t* arenaBytes(Commit& commit, size_t size) {
    return static_cast<uint8_t*>(commit.arena.allocBytes(size, 8));
}

// Frees `count` pages at `page`, which commit `writer` wrote. Pages that a commit after the newest durable commit wrote
// are young: no durable root reaches them, only ordered roots and snapshots, so they wait only for the pins (S8).
void freePages(Commit& commit, uint64_t page, uint64_t count, uint64_t writer) {
    if (writer > commit.base.durable) {
        commit.young.push(Extent{page, count});
        commit.youngPages += writer != commit.number ? count : 0;
        return;
    }
    commit.freed.push(Extent{page, count});
    commit.freedPages += count;
}

MutNode* newNode(Commit& commit, PageKind kind) {
    MutNode* node = allocZeroed<MutNode>();
    node->kind = kind;
    commit.nodes.push(node);
    return node;
}

void discardNode(Commit& commit, MutNode* node) {
    node->discarded = true;
    if (node->page != 0)
        freePages(commit, node->page, 1, commit.number);
    node->page = 0;
}

// Makes a node of the commit from the page that `pointer` points to, and frees the page.
PrStatus dirtyNode(Commit& commit, const Tree& tree, PagePointer pointer, MutNode** out) {
    CachedPage* page = nullptr;
    PrStatus status = readPage(commit.database, pointer, tree.leafKind, tree.branchKind, &page);
    if (status != PrStatus_Ok)
        return status;
    commit.held.push(page);
    MutNode* node = newNode(commit, page->bytes[0]);
    for (uint32_t i = 0; i < pageCount(page->bytes); ++i) {
        Entry entry = pageEntry(page->bytes, i);
        node->entries.push(MutEntry{entry.key, entry.payload, nullptr});
        node->bytes += entryBytes(node->entries.last());
    }
    freePages(commit, pointer.page, 1, pointer.commit);
    *out = node;
    return PrStatus_Ok;
}

// Sets `*out` to the commit's node for the child `index` of `node`, making it from its page if the commit has not.
PrStatus childNode(Commit& commit, const Tree& tree, MutNode* node, uint32_t index, MutNode** out) {
    MutEntry& entry = node->entries.data[index];
    if (entry.child == nullptr) {
        MutNode* child = nullptr;
        PrStatus status = dirtyNode(commit, tree, readPointer(entry.payload.data), &child);
        if (status != PrStatus_Ok)
            return status;
        node->bytes -= entryBytes(node->entries.data[index]);
        node->entries.data[index].child = child;
        node->bytes += entryBytes(node->entries.data[index]);
    }
    *out = node->entries.data[index].child;
    return PrStatus_Ok;
}

// Makes the tree's root a node of the commit. An empty tree gets an empty leaf.
PrStatus rootNode(Commit& commit, Tree& tree) {
    if (tree.node != nullptr)
        return PrStatus_Ok;
    if (tree.root.page == 0) {
        tree.node = newNode(commit, tree.leafKind);
        return PrStatus_Ok;
    }
    return dirtyNode(commit, tree, tree.root, &tree.node);
}

void insertEntry(MutNode* node, uint32_t index, MutEntry entry) {
    node->bytes += entryBytes(entry);
    node->entries.insert(index, entry);
}

void eraseEntry(MutNode* node, uint32_t index) {
    node->bytes -= entryBytes(node->entries.data[index]);
    node->entries.erase(index);
}

void setKey(MutNode* node, uint32_t index, PrByteView key) {
    node->bytes -= entryBytes(node->entries.data[index]);
    node->entries.data[index].key = key;
    node->bytes += entryBytes(node->entries.data[index]);
}

void setPayload(MutNode* node, uint32_t index, PrByteView payload) {
    node->bytes -= entryBytes(node->entries.data[index]);
    node->entries.data[index].payload = payload;
    node->bytes += entryBytes(node->entries.data[index]);
}

uint32_t nodeLowerBound(const MutNode* node, PrByteView key) {
    return lowerBound([node](uint32_t i) { return node->entries.data[i].key; }, node->entries.count, key);
}

uint32_t nodeChildIndex(const MutNode* node, PrByteView key) {
    return childIndex([node](uint32_t i) { return node->entries.data[i].key; }, node->entries.count, key);
}

// Splits `node`, which is too large, in two, and returns the right half. Sets `*separator` to the first key of the
// right half, which a branch's right half no longer holds. A node that an entry added at its end overfilled, as keys
// added in order do, keeps all that fits, so that such keys fill their nodes; any other splits in two halves by bytes.
MutNode* splitNode(Commit& commit, MutNode* node, PrByteView* separator, bool appended) {
    uint32_t keep = appended ? kNodeBytes : node->bytes / 2, left = 0, at = 0;
    while (at + 1 < node->entries.count && left + entryBytes(node->entries.data[at]) <= keep)
        left += entryBytes(node->entries.data[at++]);
    if (at == 0)
        left += entryBytes(node->entries.data[at++]);
    MutNode* right = newNode(commit, node->kind);
    for (uint32_t i = at; i < node->entries.count; ++i)
        insertEntry(right, right->entries.count, node->entries.data[i]);
    node->entries.resize(at);
    node->bytes = left;
    *separator = right->entries.data[0].key;
    if (!isLeaf(node->kind))
        setKey(right, 0, PrByteView{});
    PR_ASSERT(node->bytes <= kNodeBytes && right->bytes <= kNodeBytes);
    return right;
}

// Puts `payload` at `key` in the subtree of `node`, splitting the nodes that it overfills. Sets `*appended` if it added
// an entry at the end of `node`, as the last key of a leaf, or a branch's last child.
PrStatus putInto(Commit& commit, const Tree& tree, MutNode* node, PrByteView key, PrByteView payload,
        PrByteView* replaced, bool* appended, uint32_t depth) {
    *appended = false;
    if (depth >= kMaxDepth)
        return PrStatus_InvalidData;
    if (isLeaf(node->kind)) {
        uint32_t index = nodeLowerBound(node, key);
        if (index < node->entries.count && storageCompare(node->entries.data[index].key, key) == 0) {
            *replaced = node->entries.data[index].payload;
            setPayload(node, index, payload);
        } else {
            insertEntry(node, index, MutEntry{key, payload, nullptr});
            *appended = index + 1 == node->entries.count;
        }
        return PrStatus_Ok;
    }
    uint32_t index = nodeChildIndex(node, key);
    MutNode* child = nullptr;
    bool childAppended = false;
    PrStatus status = childNode(commit, tree, node, index, &child);
    if (status == PrStatus_Ok)
        status = putInto(commit, tree, child, key, payload, replaced, &childAppended, depth + 1);
    if (status == PrStatus_Ok && child->bytes > kNodeBytes) {
        PrByteView separator{};
        MutNode* right = splitNode(commit, child, &separator, childAppended);
        insertEntry(node, index + 1, MutEntry{separator, PrByteView{}, right});
        *appended = childAppended && index + 2 == node->entries.count;
    }
    return status;
}

// Sets the record at `key` to `payload`. Sets `*replaced` to the payload that it replaced, if any.
PrStatus treePut(Commit& commit, Tree& tree, PrByteView key, PrByteView payload, PrByteView* replaced) {
    *replaced = PrByteView{};
    PrStatus status = rootNode(commit, tree);
    bool appended = false;
    if (status == PrStatus_Ok)
        status = putInto(commit, tree, tree.node, key, payload, replaced, &appended, 0);
    if (status == PrStatus_Ok && tree.node->bytes > kNodeBytes) {
        PrByteView separator{};
        MutNode* left = tree.node;
        MutNode* right = splitNode(commit, left, &separator, appended);
        tree.node = newNode(commit, tree.branchKind);
        insertEntry(tree.node, 0, MutEntry{PrByteView{}, PrByteView{}, left});
        insertEntry(tree.node, 1, MutEntry{separator, PrByteView{}, right});
    }
    return status;
}

// Sets `*out` to the payload at `key` in the tree as the commit has changed it so far. Returns Ok, NotFound or an
// error.
PrStatus treeLookup(Commit& commit, const Tree& tree, PrByteView key, PrByteView* out) {
    MutNode* node = tree.node;
    PagePointer pointer = tree.root;
    for (uint32_t depth = 0; depth < kMaxDepth; ++depth) {
        if (node != nullptr) {
            if (isLeaf(node->kind)) {
                uint32_t index = nodeLowerBound(node, key);
                if (index == node->entries.count || storageCompare(node->entries.data[index].key, key) != 0)
                    return PrStatus_NotFound;
                *out = node->entries.data[index].payload;
                return PrStatus_Ok;
            }
            const MutEntry& entry = node->entries.data[nodeChildIndex(node, key)];
            node = entry.child;
            if (node == nullptr)
                pointer = readPointer(entry.payload.data);
            continue;
        }
        if (pointer.page == 0)
            return PrStatus_NotFound;
        CachedPage* page = nullptr;
        PrStatus status = readPage(commit.database, pointer, tree.leafKind, tree.branchKind, &page);
        if (status != PrStatus_Ok)
            return status;
        commit.held.push(page);
        if (isLeaf(page->bytes[0])) {
            uint32_t index = pageLowerBound(page->bytes, key);
            if (index == pageCount(page->bytes) || storageCompare(pageEntry(page->bytes, index).key, key) != 0)
                return PrStatus_NotFound;
            *out = pageEntry(page->bytes, index).payload;
            return PrStatus_Ok;
        }
        pointer = readPointer(pageEntry(page->bytes, pageChildIndex(page->bytes, key)).payload.data);
    }
    return PrStatus_InvalidData;
}

// Merges the child `index` of `parent`, which the commit changed, into a sibling if it is empty or small and the two
// fit in one node. Sets `*changed` if `parent` lost an entry.
PrStatus rebalance(Commit& commit, const Tree& tree, MutNode* parent, uint32_t index, bool* changed) {
    *changed = false;
    MutNode* child = parent->entries.data[index].child;
    if (child == nullptr)
        return PrStatus_Ok;
    if (child->entries.count == 0) {
        discardNode(commit, child);
        eraseEntry(parent, index);
        if (index == 0 && parent->entries.count != 0)
            setKey(parent, 0, PrByteView{});
        *changed = true;
        return PrStatus_Ok;
    }
    if (child->bytes >= kNodeBytes / 4 || parent->entries.count < 2)
        return PrStatus_Ok;
    uint32_t left = index > 0 ? index - 1 : index;
    uint32_t right = left + 1;
    uint32_t sizes[2];
    for (uint32_t side = 0; side < 2; ++side) {
        const MutEntry& entry = parent->entries.data[left + side];
        if (entry.child != nullptr) {
            sizes[side] = entry.child->bytes;
            continue;
        }
        CachedPage* page = nullptr;
        PrStatus status = readPage(commit.database, readPointer(entry.payload.data), tree.leafKind, tree.branchKind, &page);
        if (status != PrStatus_Ok)
            return status;
        commit.held.push(page);
        sizes[side] = pageUsedBytes(page->bytes);
    }
    PrByteView separator = parent->entries.data[right].key;
    uint32_t merged = sizes[0] + sizes[1] + (isLeaf(child->kind) ? 0 : uint32_t(separator.size));
    if (merged > kNodeBytes)
        return PrStatus_Ok;
    MutNode* leftNode = nullptr;
    MutNode* rightNode = nullptr;
    PrStatus status = childNode(commit, tree, parent, left, &leftNode);
    if (status == PrStatus_Ok)
        status = childNode(commit, tree, parent, right, &rightNode);
    if (status != PrStatus_Ok)
        return status;
    if (!isLeaf(rightNode->kind))
        setKey(rightNode, 0, separator);
    for (const MutEntry& entry : rightNode->entries)
        insertEntry(leftNode, leftNode->entries.count, entry);
    discardNode(commit, rightNode);
    eraseEntry(parent, right);
    *changed = true;
    return PrStatus_Ok;
}

// Rebalances each child of `parent` that the commit changed and left empty or small.
PrStatus rebalanceAll(Commit& commit, const Tree& tree, MutNode* parent) {
    for (uint32_t index = 0; index < parent->entries.count;) {
        MutNode* child = parent->entries.data[index].child;
        if (child != nullptr && (child->entries.count == 0 || child->bytes < kNodeBytes / 4)) {
            bool changed = false;
            PrStatus status = rebalance(commit, tree, parent, index, &changed);
            if (status != PrStatus_Ok)
                return status;
            if (changed) {
                index = index > 0 ? index - 1 : 0;
                continue;
            }
        }
        ++index;
    }
    return PrStatus_Ok;
}

// Replaces a root that is empty, or a branch with one child, with what it holds.
void fixRoot(Commit& commit, Tree& tree) {
    while (tree.node != nullptr) {
        MutNode* node = tree.node;
        if (node->entries.count == 0) {
            discardNode(commit, node);
            tree.node = nullptr;
            tree.root = PagePointer{};
        } else if (!isLeaf(node->kind) && node->entries.count == 1) {
            MutEntry only = node->entries.data[0];
            discardNode(commit, node);
            tree.node = only.child;
            if (only.child == nullptr)
                tree.root = readPointer(only.payload.data);
        } else {
            return;
        }
    }
}

PrStatus removeFrom(Commit& commit, const Tree& tree, MutNode* node, PrByteView key, PrByteView* removed, uint32_t depth) {
    if (depth >= kMaxDepth)
        return PrStatus_InvalidData;
    if (isLeaf(node->kind)) {
        uint32_t index = nodeLowerBound(node, key);
        if (index < node->entries.count && storageCompare(node->entries.data[index].key, key) == 0) {
            *removed = node->entries.data[index].payload;
            eraseEntry(node, index);
        }
        return PrStatus_Ok;
    }
    uint32_t index = nodeChildIndex(node, key);
    MutNode* child = nullptr;
    PrStatus status = childNode(commit, tree, node, index, &child);
    if (status == PrStatus_Ok)
        status = removeFrom(commit, tree, child, key, removed, depth + 1);
    bool changed = false;
    return status == PrStatus_Ok ? rebalance(commit, tree, node, index, &changed) : status;
}

// Removes the record at `key`, if there is one, and sets `*removed` to its payload.
PrStatus treeRemove(Commit& commit, Tree& tree, PrByteView key, PrByteView* removed) {
    *removed = PrByteView{};
    PrByteView found{};
    PrStatus status = treeLookup(commit, tree, key, &found);
    if (status == PrStatus_NotFound)
        return PrStatus_Ok;
    if (status == PrStatus_Ok)
        status = rootNode(commit, tree);
    if (status == PrStatus_Ok)
        status = removeFrom(commit, tree, tree.node, key, removed, 0);
    if (status == PrStatus_Ok)
        fixRoot(commit, tree);
    return status;
}

// Sets `*out` to the first entry at or after `key` in the subtree of `node`, or of the page at `pointer` if `node` is
// null, as the commit has changed it so far. Returns Ok, NotFound if there is none, or an error.
PrStatus seekIn(Commit& commit, const Tree& tree, MutNode* PR_NULLABLE node, PagePointer pointer, PrByteView key,
        MutEntry* out, uint32_t depth) {
    if (depth >= kMaxDepth)
        return PrStatus_InvalidData;
    if (node != nullptr) {
        if (isLeaf(node->kind)) {
            uint32_t index = nodeLowerBound(node, key);
            if (index == node->entries.count)
                return PrStatus_NotFound;
            *out = node->entries.data[index];
            return PrStatus_Ok;
        }
        for (uint32_t i = nodeChildIndex(node, key); i < node->entries.count; ++i) {
            const MutEntry& entry = node->entries.data[i];
            PagePointer child = entry.child == nullptr ? readPointer(entry.payload.data) : PagePointer{};
            PrStatus status = seekIn(commit, tree, entry.child, child, key, out, depth + 1);
            if (status != PrStatus_NotFound)
                return status;
        }
        return PrStatus_NotFound;
    }
    if (pointer.page == 0)
        return PrStatus_NotFound;
    CachedPage* page = nullptr;
    PrStatus status = readPage(commit.database, pointer, tree.leafKind, tree.branchKind, &page);
    if (status != PrStatus_Ok)
        return status;
    commit.held.push(page);
    if (isLeaf(page->bytes[0])) {
        uint32_t index = pageLowerBound(page->bytes, key);
        if (index == pageCount(page->bytes))
            return PrStatus_NotFound;
        Entry entry = pageEntry(page->bytes, index);
        *out = MutEntry{entry.key, entry.payload, nullptr};
        return PrStatus_Ok;
    }
    for (uint32_t i = pageChildIndex(page->bytes, key); i < pageCount(page->bytes); ++i) {
        PagePointer child = readPointer(pageEntry(page->bytes, i).payload.data);
        status = seekIn(commit, tree, nullptr, child, key, out, depth + 1);
        if (status != PrStatus_NotFound)
            return status;
    }
    return PrStatus_NotFound;
}

// Sets `*out` to the first entry at or after `key` in the tree as the commit has changed it so far. Returns Ok,
// NotFound if there is none, or an error.
PrStatus treeSeek(Commit& commit, const Tree& tree, PrByteView key, MutEntry* out) {
    return seekIn(commit, tree, tree.node, tree.root, key, out, 0);
}

// ---------------------------------------------------------------------------------------------------------------------
// Free space

PrByteView pendingKey(Commit& commit, uint64_t freedBy, uint64_t page) {
    uint8_t* key = arenaBytes(commit, kPendingKeyBytes);
    key[0] = kPendingFree;
    prMemWriteBeU64(key + 1, freedBy);
    prMemWriteBeU64(key + 9, page);
    return PrByteView{key, kPendingKeyBytes};
}

PrByteView youngKey(Commit& commit, uint64_t durable, uint64_t freedBy, uint64_t page) {
    uint8_t* key = arenaBytes(commit, kYoungKeyBytes);
    key[0] = kYoungFree;
    prMemWriteBeU64(key + 1, durable);
    prMemWriteBeU64(key + 9, freedBy);
    prMemWriteBeU64(key + 17, page);
    return PrByteView{key, kYoungKeyBytes};
}

PrByteView reusableKey(Commit& commit, uint64_t end) {
    uint8_t* key = arenaBytes(commit, kReusableKeyBytes);
    key[0] = kReusableFree;
    prMemWriteBeU64(key + 1, end);
    return PrByteView{key, kReusableKeyBytes};
}

PrByteView freeCount(Commit& commit, uint64_t count) {
    uint8_t* bytes = arenaBytes(commit, 8);
    prMemWriteLeU64(bytes, count);
    return PrByteView{bytes, 8};
}

// Sets `*out` to the first reusable run that ends at or after `page`, in the free tree as the commit has changed it so
// far. Returns Ok, NotFound if there is none, or an error.
PrStatus seekReusable(Commit& commit, uint64_t page, Extent* out) {
    MutEntry entry{};
    PrStatus status = treeSeek(commit, commit.free, reusableKey(commit, page), &entry);
    if (status != PrStatus_Ok)
        return status;
    if (entry.key.data[0] != kReusableFree)
        return PrStatus_NotFound;
    uint64_t end = prMemReadBeU64(entry.key.data + 1);
    uint64_t count = prMemReadLeU64(entry.payload.data);
    if (end < kFirstPage || end > commit.pages || count > end - kFirstPage)
        return PrStatus_InvalidData;
    *out = Extent{end - count, count};
    return PrStatus_Ok;
}

// Adds the run of `count` pages at `page` to the reusable runs, merged with those that it touches.
PrStatus addReusable(Commit& commit, uint64_t page, uint64_t count) {
    uint64_t start = page;
    uint64_t end = page + count;
    Extent next{};
    PrStatus status = seekReusable(commit, page, &next);
    if (status == PrStatus_Ok && next.page + next.count == page) {
        start = next.page;
        PrByteView removed{};
        status = treeRemove(commit, commit.free, reusableKey(commit, page), &removed);
        if (status == PrStatus_Ok)
            status = seekReusable(commit, page + 1, &next);
    }
    if (status == PrStatus_Ok) {
        // A run that overlaps this one is damage: a page free twice.
        if (next.page < end)
            return PrStatus_InvalidData;
        if (next.page == end)
            end = next.page + next.count;
    } else if (status != PrStatus_NotFound) {
        return status;
    }
    PrByteView previous{};
    return treePut(commit, commit.free, reusableKey(commit, end), freeCount(commit, end - start), &previous);
}

// Moves the young runs that may be reused to `runs`, removing their entries, up to kPromoteLimit of them: those of the
// newest durable commit that commits no later than every pin freed. The young runs of a durable commit before the
// newest become pending, as a durable root may reach them now: they were young only while no durable commit followed
// the ones that wrote them.
PrStatus promoteYoung(Commit& commit, RawArray<Extent>* runs) {
    TreeCursor cursor = treeCursor(commit.database, PageKind_FreeLeaf, PageKind_FreeBranch);
    const uint8_t prefix = kYoungFree;
    treeCursorSeek(cursor, commit.base.free, PrByteView{&prefix, 1});
    PrStatus status = PrStatus_Ok;
    for (uint32_t n = 0; n < kPromoteLimit && status == PrStatus_Ok; ++n) {
        Entry entry{};
        status = treeCursorNext(cursor, &entry);
        if (status != PrStatus_Ok || entry.key.data[0] != kYoungFree)
            break;
        uint64_t durable = prMemReadBeU64(entry.key.data + 1);
        uint64_t freedBy = prMemReadBeU64(entry.key.data + 9);
        uint64_t page = prMemReadBeU64(entry.key.data + 17);
        uint64_t count = prMemReadLeU64(entry.payload.data);
        if (page < kFirstPage || page > commit.base.pages || count > commit.base.pages - page ||
                durable > commit.base.durable) {
            status = PrStatus_InvalidData;
            break;
        }
        if (durable == commit.base.durable && freedBy > commit.pinned)
            break;
        PrByteView removed{};
        status = treeRemove(commit, commit.free, youngKey(commit, durable, freedBy, page), &removed);
        if (status == PrStatus_Ok && durable < commit.base.durable) {
            PrByteView previous{};
            status = treePut(commit, commit.free, pendingKey(commit, freedBy, page), freeCount(commit, count),
                &previous);
        } else if (status == PrStatus_Ok) {
            runs->push(Extent{page, count});
        }
    }
    treeCursorClear(cursor);
    return status == PrStatus_NotFound ? PrStatus_Ok : status;
}

// Makes reusable the young runs that may be reused (promoteYoung) and the pending runs of the commits no later than the
// horizon, up to kPromoteLimit of each. Then, if a large enough reusable run ends the file, gives it back. Called
// before the commit allocates.
PrStatus prepareFreeSpace(Commit& commit) {
    TreeCursor cursor = treeCursor(commit.database, PageKind_FreeLeaf, PageKind_FreeBranch);
    RawArray<Extent> runs;
    PrStatus status = promoteYoung(commit, &runs);
    const uint8_t prefix = kPendingFree;
    treeCursorSeek(cursor, commit.base.free, PrByteView{&prefix, 1});
    for (uint32_t n = 0; n < kPromoteLimit && status == PrStatus_Ok; ++n) {
        Entry entry{};
        status = treeCursorNext(cursor, &entry);
        if (status != PrStatus_Ok || entry.key.data[0] != kPendingFree ||
                prMemReadBeU64(entry.key.data + 1) > commit.horizon)
            break;
        uint64_t page = prMemReadBeU64(entry.key.data + 9);
        uint64_t count = prMemReadLeU64(entry.payload.data);
        if (page < kFirstPage || page > commit.base.pages || count > commit.base.pages - page) {
            status = PrStatus_InvalidData;
            break;
        }
        runs.push(Extent{page, count});
        PrByteView removed{};
        status = treeRemove(commit, commit.free, pendingKey(commit, prMemReadBeU64(entry.key.data + 1), page), &removed);
    }
    treeCursorClear(cursor);
    if (status == PrStatus_NotFound)
        status = PrStatus_Ok;
    // The runs merge with each other first, in page order, and then with the reusable runs.
    sortItems(runs.span(), [](const Extent& a, const Extent& b) { return a.page < b.page; });
    for (uint32_t i = 0; i < runs.count && status == PrStatus_Ok;) {
        Extent run = runs.data[i++];
        while (i < runs.count && runs.data[i].page == run.page + run.count)
            run.count += runs.data[i++].count;
        status = addReusable(commit, run.page, run.count);
    }
    runs.reset();
    PrByteView tail{};
    if (status == PrStatus_Ok)
        status = treeLookup(commit, commit.free, reusableKey(commit, commit.pages), &tail);
    if (status == PrStatus_NotFound)
        return PrStatus_Ok;
    if (status != PrStatus_Ok)
        return status;
    uint64_t count = prMemReadLeU64(tail.data);
    if (count < kShrinkPages || count > commit.pages - kFirstPage)
        return PrStatus_Ok;
    PrByteView removed{};
    status = treeRemove(commit, commit.free, reusableKey(commit, commit.pages), &removed);
    commit.pages -= count;
    commit.shrunk = true;
    return status;
}

// Adds the next reusable run to the pool, or sets `poolEnd` if there is none.
PrStatus loadPool(Commit& commit) {
    Extent run{};
    PrStatus status = seekReusable(commit, commit.poolNext, &run);
    if (status == PrStatus_NotFound) {
        commit.poolEnd = true;
        return PrStatus_Ok;
    }
    if (status != PrStatus_Ok)
        return status;
    commit.pool.push(PoolExtent{.page = run.page, .count = run.count, .taken = 0, .filed = 0});
    commit.poolNext = run.page + run.count + 1;
    return PrStatus_Ok;
}

// Allocates up to `want` contiguous pages, and sets `*page` to the first and `*got` to how many, at least one. Takes
// the first of the lowest reusable runs that holds them whole, or else what the lowest run has, and extends the file
// once no run is left.
PrStatus allocate(Commit& commit, uint64_t want, uint64_t* page, uint64_t* got) {
    uint32_t first = UINT32_MAX;
    uint32_t chosen = UINT32_MAX;
    for (uint32_t i = commit.poolAt; chosen == UINT32_MAX; ++i) {
        if (i == commit.pool.count) {
            if (commit.poolEnd || i - commit.poolAt >= kFitSearch)
                break;
            PrStatus status = loadPool(commit);
            if (status != PrStatus_Ok)
                return status;
            if (i == commit.pool.count)
                break;
        }
        uint64_t left = commit.pool.data[i].count - commit.pool.data[i].taken;
        if (left == 0) {
            commit.poolAt += i == commit.poolAt ? 1 : 0;
            continue;
        }
        first = first == UINT32_MAX ? i : first;
        if (left >= want)
            chosen = i;
    }
    chosen = chosen == UINT32_MAX ? first : chosen;
    if (chosen == UINT32_MAX) {
        *page = commit.pages;
        *got = want;
        commit.pages += want;
        return PrStatus_Ok;
    }
    PoolExtent& run = commit.pool.data[chosen];
    uint64_t left = run.count - run.taken;
    *page = run.page + run.taken;
    *got = left < want ? left : want;
    run.taken += *got;
    return PrStatus_Ok;
}

// Files the runs of `runs` past `*filed` in the free tree, merged where they touch, under the commit's number, as young
// runs if `young`, and otherwise as pending ones, and sets `*changed` if there were any.
PrStatus fileRuns(Commit& commit, RawArray<Extent>* runs, uint32_t* filed, bool young, bool* changed) {
    if (*filed == runs->count)
        return PrStatus_Ok;
    *changed = true;
    Extent* unfiled = runs->data + *filed;
    uint32_t count = runs->count - *filed;
    sortItems(Span<Extent>(unfiled, count), [](const Extent& a, const Extent& b) { return a.page < b.page; });
    uint32_t merged = 0;
    for (uint32_t i = 0; i < count; ++i) {
        if (merged != 0 && unfiled[merged - 1].page + unfiled[merged - 1].count == unfiled[i].page)
            unfiled[merged - 1].count += unfiled[i].count;
        else
            unfiled[merged++] = unfiled[i];
    }
    // Filing may free pages of the free tree, which go after these, for the next round.
    runs->resize(*filed + merged);
    for (uint32_t end = runs->count; *filed < end; ++*filed) {
        Extent run = runs->data[*filed];
        PrByteView key{};
        if (young)
            key = youngKey(commit, commit.base.durable, commit.number, run.page);
        else
            key = pendingKey(commit, commit.number, run.page);
        PrByteView previous{};
        PrStatus status = treePut(commit, commit.free, key, freeCount(commit, run.count), &previous);
        if (status != PrStatus_Ok)
            return status;
        PR_ASSERT(previous.data == nullptr);
    }
    return PrStatus_Ok;
}

// Brings the free tree up to date with what the commit took from the pool and the pages that it freed, which it files
// as pending or young under its own number, merged where they touch. Sets `*changed` if there was anything to do.
PrStatus fileFreeSpace(Commit& commit, bool* changed) {
    for (PoolExtent& run : commit.pool) {
        if (run.filed == run.taken)
            continue;
        run.filed = run.taken;
        *changed = true;
        PrByteView key = reusableKey(commit, run.page + run.count);
        PrByteView previous{};
        PrStatus status;
        if (run.taken == run.count)
            status = treeRemove(commit, commit.free, key, &previous);
        else
            status = treePut(commit, commit.free, key, freeCount(commit, run.count - run.taken), &previous);
        if (status != PrStatus_Ok)
            return status;
    }
    PrStatus status = fileRuns(commit, &commit.freed, &commit.freedFiled, false, changed);
    if (status == PrStatus_Ok)
        status = fileRuns(commit, &commit.young, &commit.youngFiled, true, changed);
    fixRoot(commit, commit.free);
    return status;
}

// Frees the pages of the large value or the extents whose leaf payload is `payload`. An index that cannot be read, as
// one that is damaged, fails the commit (Commit::unfreed), which would otherwise leave the value's pages unused for
// good.
void freeValue(Commit& commit, PrByteView payload) {
    if (payload.data[0] != ValueKind_Large)
        return;
    LargeValue value = largeValueOf(payload);
    if (value.index.commit == commit.number) {
        for (const FreshValue& fresh : commit.fresh)
            if (fresh.index == value.index.page)
                for (uint32_t i = 0; i < fresh.count; ++i)
                    freePages(commit, commit.freshPages.data[fresh.first + i].page,
                        commit.freshPages.data[fresh.first + i].count, commit.number);
        return;
    }
    RawArray<Extent> extents{};
    uint64_t at = 0;
    PrStatus status = readIndex(commit.database, value.index, nullptr, value.size, &at, 0,
        [&extents](uint64_t page, uint64_t count) { extents.push(Extent{page, count}); });
    // An index whose extents do not hold the value is damaged, as a read of the value finds it (readLarge).
    if (status == PrStatus_Ok && at != value.size)
        status = PrStatus_InvalidData;
    if (status == PrStatus_Ok) {
        for (const Extent& extent : extents)
            freePages(commit, extent.page, extent.count, value.index.commit);
    } else if (commit.unfreed == PrStatus_Ok) {
        commit.unfreed = status;
    }
    extents.reset();
}

void freeEntry(Commit& commit, const Tree& tree, const MutEntry& entry, uint8_t kind, uint32_t depth);

// Frees the committed subtree at `pointer`. A page that cannot be read, as one that is damaged, fails the commit
// (Commit::unfreed), which would otherwise leave what it points to unused for good.
void freeSubtree(Commit& commit, const Tree& tree, PagePointer pointer, uint32_t depth) {
    freePages(commit, pointer.page, 1, pointer.commit);
    CachedPage* page = nullptr;
    PrStatus status = PrStatus_InvalidData;
    if (depth < kMaxDepth)
        status = readPage(commit.database, pointer, tree.leafKind, tree.branchKind, &page);
    if (status != PrStatus_Ok) {
        if (commit.unfreed == PrStatus_Ok)
            commit.unfreed = status;
        return;
    }
    for (uint32_t i = 0; i < pageCount(page->bytes); ++i) {
        Entry entry = pageEntry(page->bytes, i);
        freeEntry(commit, tree, MutEntry{entry.key, entry.payload, nullptr}, page->bytes[0], depth);
    }
    releasePage(commit.database, page);
}

// Frees what `entry`, of a node of kind `kind`, holds: a value, or a child and what it holds.
void freeEntry(Commit& commit, const Tree& tree, const MutEntry& entry, uint8_t kind, uint32_t depth) {
    if (kind == PageKind_RecordLeaf) {
        freeValue(commit, entry.payload);
    } else if (!isLeaf(kind)) {
        if (entry.child == nullptr) {
            freeSubtree(commit, tree, readPointer(entry.payload.data), depth + 1);
        } else {
            for (const MutEntry& each : entry.child->entries)
                freeEntry(commit, tree, each, entry.child->kind, depth + 1);
            discardNode(commit, entry.child);
        }
    }
}

// An upper bound of a range of keys.
struct Bound {
    PrByteView key;
    bool unbounded;
};

bool before(PrByteView key, Bound bound) {
    return bound.unbounded || storageCompare(key, bound.key) < 0;
}

PrStatus removeRangeFrom(Commit& commit, const Tree& tree, MutNode* node, PrByteView first, Bound end,
        PrByteView lower, Bound upper, uint32_t depth) {
    if (depth >= kMaxDepth)
        return PrStatus_InvalidData;
    if (isLeaf(node->kind)) {
        uint32_t from = nodeLowerBound(node, first);
        uint32_t to = end.unbounded ? node->entries.count : nodeLowerBound(node, end.key);
        for (uint32_t i = from; i < to; ++i)
            freeEntry(commit, tree, node->entries.data[i], node->kind, depth);
        while (to > from)
            eraseEntry(node, --to);
        return PrStatus_Ok;
    }
    uint32_t index = nodeChildIndex(node, first);
    PrByteView low = index == 0 ? lower : node->entries.data[index].key;
    while (index < node->entries.count && before(low, end)) {
        bool last = index + 1 == node->entries.count;
        Bound high = last ? upper : Bound{node->entries.data[index + 1].key, false};
        bool covered = storageCompare(first, low) <= 0 &&
            (end.unbounded || (!high.unbounded && storageCompare(high.key, end.key) <= 0));
        if (covered) {
            freeEntry(commit, tree, node->entries.data[index], node->kind, depth);
            eraseEntry(node, index);
            if (index == 0 && node->entries.count != 0)
                setKey(node, 0, PrByteView{});
        } else {
            MutNode* child = nullptr;
            PrStatus status = childNode(commit, tree, node, index, &child);
            if (status == PrStatus_Ok)
                status = removeRangeFrom(commit, tree, child, first, end, low, high, depth + 1);
            if (status != PrStatus_Ok)
                return status;
            ++index;
        }
        if (high.unbounded)
            break;
        low = high.key;
    }
    return rebalanceAll(commit, tree, node);
}

// Removes the records at or after `first` and before `end`.
PrStatus treeRemoveRange(Commit& commit, Tree& tree, PrByteView first, Bound end) {
    if ((!end.unbounded && storageCompare(first, end.key) >= 0) || (tree.node == nullptr && tree.root.page == 0))
        return PrStatus_Ok;
    PrStatus status = rootNode(commit, tree);
    if (status == PrStatus_Ok)
        status = removeRangeFrom(commit, tree, tree.node, first, end, PrByteView{}, Bound{PrByteView{}, true}, 0);
    if (status == PrStatus_Ok)
        fixRoot(commit, tree);
    return status;
}

// Writes `value` to extents and index pages, and sets `*payload` to the leaf payload that points to it.
PrStatus writeLarge(Commit& commit, PrByteView value, PrByteView* payload) {
    PR_ASSERT(value.size != 0);
    FreshValue fresh{0, commit.freshPages.count, 0};
    RawArray<IndexEntry> level{};
    RawArray<IndexEntry> next{};
    PrStatus status = PrStatus_Ok;
    for (uint64_t at = 0; at < value.size && status == PrStatus_Ok;) {
        uint64_t want = (value.size - at + kPageBytes - 1) / kPageBytes;
        uint64_t page = 0, got = 0;
        status = allocate(commit, want < kExtentPages ? want : kExtentPages, &page, &got);
        if (status != PrStatus_Ok)
            break;
        uint64_t bytes = value.size - at < got * kPageBytes ? value.size - at : got * kPageBytes;
        PrByteView extent{value.data + at, size_t(bytes)};
        commit.writes.push(PageWrite{.page = page, .bytes = extent});
        commit.freshPages.push(Extent{page, got});
        level.push(IndexEntry{page, uint32_t(got), uint32_t(bytes), storageChecksum(extent)});
        at += bytes;
    }
    for (uint8_t depth = 0; status == PrStatus_Ok; ++depth) {
        next.clear();
        for (uint32_t first = 0; first < level.count && status == PrStatus_Ok; first += kIndexCapacity) {
            uint32_t count = level.count - first < kIndexCapacity ? level.count - first : kIndexCapacity;
            uint64_t page = 0, got = 0;
            status = allocate(commit, 1, &page, &got);
            if (status != PrStatus_Ok)
                break;
            commit.freshPages.push(Extent{page, 1});
            uint8_t* bytes = arenaBytes(commit, kPageBytes);
            prMemZero(bytes, kPageBytes);
            bytes[0] = PageKind_Index;
            bytes[1] = depth;
            prMemWriteLeU16(bytes + 2, uint16_t(count));
            prMemWriteLeU64(bytes + 8, page);
            prMemWriteLeU64(bytes + 16, commit.number);
            uint64_t covered = 0;
            for (uint32_t i = 0; i < count; ++i) {
                const IndexEntry& entry = level.data[first + i];
                uint8_t* at = bytes + kHeaderBytes + i * kIndexEntryBytes;
                prMemWriteLeU64(at, entry.page);
                prMemWriteLeU32(at + 8, entry.pages);
                prMemWriteLeU32(at + 12, entry.bytes);
                prMemWriteLeU64(at + 16, entry.checksum);
                covered += entry.bytes;
            }
            uint64_t checksum = storageChecksum(PrByteView{bytes, kPageBytes});
            commit.writes.push(PageWrite{.page = page, .bytes = PrByteView{bytes, kPageBytes}});
            next.push(IndexEntry{page, 1, uint32_t(covered < UINT32_MAX ? covered : UINT32_MAX), checksum});
        }
        if (status == PrStatus_Ok && next.count == 1) {
            uint8_t* bytes = arenaBytes(commit, kLargePayloadBytes);
            bytes[0] = ValueKind_Large;
            prMemWriteLeU64(bytes + 1, value.size);
            writePointer(bytes + 9, PagePointer{next.data[0].page, commit.number, next.data[0].checksum});
            *payload = PrByteView{bytes, kLargePayloadBytes};
            fresh.index = next.data[0].page;
            fresh.count = commit.freshPages.count - fresh.first;
            commit.fresh.push(fresh);
            break;
        }
        RawArray<IndexEntry> swapped = level;
        level = next;
        next = swapped;
    }
    level.reset();
    next.reset();
    return status;
}

// Assigns a page to each node of the tree at `node` that has none. Sets `*assigned` if it assigned any.
PrStatus assignPages(Commit& commit, MutNode* PR_NULLABLE node, bool* assigned) {
    if (node == nullptr)
        return PrStatus_Ok;
    if (node->page == 0) {
        uint64_t got = 0;
        PrStatus status = allocate(commit, 1, &node->page, &got);
        if (status != PrStatus_Ok)
            return status;
        *assigned = true;
    }
    for (const MutEntry& entry : node->entries) {
        PrStatus status = assignPages(commit, entry.child, assigned);
        if (status != PrStatus_Ok)
            return status;
    }
    return PrStatus_Ok;
}

// Encodes the tree at `node`, children first, and queues its pages to be written. Returns the pointer to `node`.
PagePointer encodeNode(Commit& commit, MutNode* node) {
    uint32_t count = node->entries.count;
    for (uint32_t i = 0; i < count; ++i) {
        MutEntry& entry = node->entries.data[i];
        if (entry.child == nullptr)
            continue;
        PagePointer child = encodeNode(commit, entry.child);
        uint8_t* payload = arenaBytes(commit, kPointerBytes);
        writePointer(payload, child);
        entry.payload = PrByteView{payload, kPointerBytes};
    }
    uint8_t* page = arenaBytes(commit, kPageBytes);
    prMemZero(page, kPageBytes);
    page[0] = node->kind;
    prMemWriteLeU16(page + 2, uint16_t(count));
    prMemWriteLeU64(page + 8, node->page);
    prMemWriteLeU64(page + 16, commit.number);
    uint32_t at = kHeaderBytes + 2 * count;
    for (uint32_t i = 0; i < count; ++i) {
        const MutEntry& entry = node->entries.data[i];
        prMemWriteLeU16(page + kHeaderBytes + 2 * i, uint16_t(at));
        prMemWriteLeU16(page + at, uint16_t(entry.key.size));
        prMemWriteLeU16(page + at + 2, uint16_t(entry.payload.size));
        prMemCopy(page + at + 4, entry.key.data, entry.key.size);
        prMemCopy(page + at + 4 + entry.key.size, entry.payload.data, entry.payload.size);
        at += 4 + uint32_t(entry.key.size + entry.payload.size);
    }
    PR_ASSERT(at <= kPageBytes);
    uint64_t checksum = storageChecksum(PrByteView{page, kPageBytes});
    commit.writes.push(PageWrite{
        .page = node->page,
        .bytes = PrByteView{page, kPageBytes},
        .node = true,
        .checksum = checksum,
    });
    return PagePointer{node->page, commit.number, checksum};
}

PrByteView batchBytes(const StorageBatch* batch, uint32_t at, uint32_t size) {
    return PrByteView{batch->bytes.data + at, size};
}

// Applies the writes of `batch` to the commit's trees.
PrStatus applyBatch(Commit& commit, const StorageBatch* batch) {
    for (const BatchOp& op : batch->ops) {
        PrByteView key = batchBytes(batch, op.key, op.keySize);
        PrByteView value = batchBytes(batch, op.value, op.valueSize);
        PrByteView previous{};
        PrStatus status = PrStatus_Ok;
        switch (op.kind) {
            case BatchOpKind_Put: {
                PrByteView payload{};
            // A value no larger than a pointer to a large value stays in its leaf, whatever its key, so that a large
            // value is never empty.
                if (1 + value.size <= kLargePayloadBytes ||
                        kEntryOverhead + key.size + 1 + value.size <= kInlineEntryBytes) {
                    uint8_t* bytes = arenaBytes(commit, 1 + value.size);
                    bytes[0] = ValueKind_Inline;
                    prMemCopy(bytes + 1, value.data, value.size);
                    payload = PrByteView{bytes, 1 + value.size};
                } else {
                    status = writeLarge(commit, value, &payload);
                }
                if (status == PrStatus_Ok)
                    status = treePut(commit, commit.records, key, payload, &previous);
                break;
            }
            case BatchOpKind_Remove:
                status = treeRemove(commit, commit.records, key, &previous);
                break;
            case BatchOpKind_RemoveRange:
                status = treeRemoveRange(commit, commit.records, key, Bound{value, value.size == 0});
                break;
        }
        if (status != PrStatus_Ok)
            return status;
        if (previous.data != nullptr)
            freeValue(commit, previous);
    }
    fixRoot(commit, commit.records);
    return PrStatus_Ok;
}

// Notes that the newest root is of commit `newest`, with `pinning` held. A commit writes the slot that holds no newest
// root of its kind, so the newest commit never goes back, unless the root that held it was damaged: returns InvalidData
// if it is older than one seen before.
PrStatus noteNewest(StorageDatabase* database, uint64_t newest) {
    if (newest < database->seen)
        return PrStatus_InvalidData;
    database->seen = newest;
    return PrStatus_Ok;
}

// Writes the commit's pages, each run of contiguous pages, up to kWriteRunPages, in one write. Returns false if one
// fails.
bool writePages(Commit& commit) {
    const RawArray<PageWrite>& writes = commit.writes;
    for (uint32_t i = 0; i < writes.count;) {
        uint64_t start = writes.data[i].page;
        uint64_t bytes = writes.data[i].bytes.size;
        uint32_t end = i + 1;
        while (end < writes.count && writes.data[end].page * kPageBytes == start * kPageBytes + bytes &&
                bytes + writes.data[end].bytes.size <= uint64_t(kWriteRunPages) * kPageBytes)
            bytes += writes.data[end++].bytes.size;
        PrByteView run = writes.data[i].bytes;
        if (end - i > 1) {
            uint8_t* joined = arenaBytes(commit, size_t(bytes));
            uint64_t at = 0;
            for (uint32_t j = i; j < end; ++j) {
                prMemCopy(joined + at, writes.data[j].bytes.data, writes.data[j].bytes.size);
                at += writes.data[j].bytes.size;
            }
            run = PrByteView{joined, size_t(bytes)};
        }
        if (!prFileHandleWrite(commit.database->data, start * kPageBytes, run))
            return false;
        i = end;
    }
    return true;
}

// Files the node pages that the commit wrote in the cache, as the pages that the newest root reaches, so that the
// commits and snapshots after it do not read them back.
void cacheWritten(Commit& commit) {
    StorageDatabase* database = commit.database;
    for (const PageWrite& write : commit.writes) {
        if (!write.node)
            continue;
        CachedPage* page = static_cast<CachedPage*>(prMemoryAlloc(sizeof(CachedPage)));
        prMemCopy(page->bytes, write.bytes.data, kPageBytes);
        page->older = page->newer = nullptr;
        page->page = write.page;
        page->checksum = write.checksum;
        page->references = 1;
        prMutexLock(&database->caching);
        fileCached(database, page);
        prMutexUnlock(&database->caching);
        releasePage(database, page);
    }
}

// Commits `batch` on the roots `roots`, which the caller read while holding the lock file's lock and `committing`.
PrStatus commitLocked(StorageDatabase* database, const StorageBatch* batch, const Roots& roots) {
    if (database->poisoned)
        return PrStatus_InvalidState;
    Commit commit{};
    commit.database = database;
    commit.base = roots.newest;
    commit.number = roots.highest + 1;
    commit.pages = roots.newest.pages;
    // The pages that the durable root before the newest reaches stay, so that damage to the newest durable root, which
    // opens the database at that one, finds them as it left them.
    uint64_t pin = oldestPin(database);
    commit.horizon = roots.fallback < pin ? roots.fallback : pin;
    commit.pinned = pin;
    // A batch that begins by removing every record starts from no records, and frees every page of the file as pending,
    // reading neither tree: it clears even a database whose trees are damaged. Its pages wait for the horizon, as any
    // freed pages do, since roots and snapshots may still reach them.
    const BatchOp* first = batch->ops.count != 0 ? &batch->ops.data[0] : nullptr;
    bool clears = first != nullptr && first->kind == BatchOpKind_RemoveRange && first->keySize == 0 && first->valueSize == 0;
    if (clears) {
        commit.base.records = PagePointer{};
        commit.base.free = PagePointer{};
        if (commit.base.pages > kFirstPage)
            freePages(commit, kFirstPage, commit.base.pages - kFirstPage, 0);
    }
    commit.records = Tree{commit.base.records, nullptr, PageKind_RecordLeaf, PageKind_RecordBranch};
    commit.free = Tree{commit.base.free, nullptr, PageKind_FreeLeaf, PageKind_FreeBranch};

    bool assigned = false;
    PrStatus status = prepareFreeSpace(commit);
    if (status == PrStatus_Ok)
        status = applyBatch(commit, batch);
    if (status == PrStatus_Ok)
        status = assignPages(commit, commit.records.node, &assigned);
    for (uint32_t round = 0; status == PrStatus_Ok; ++round) {
        PR_ASSERT(round < 1000);
        bool changed = false;
        assigned = false;
        status = fileFreeSpace(commit, &changed);
        if (status == PrStatus_Ok)
            status = assignPages(commit, commit.free.node, &assigned);
        if (!changed && !assigned)
            break;
    }
    if (status == PrStatus_Ok)
        status = commit.unfreed;
    if (status != PrStatus_Ok) {
        commitReset(commit);
        return status;
    }

    Meta meta{
        .commit = commit.number,
        .durable = roots.newest.durable,
        .records = commit.records.node != nullptr ? encodeNode(commit, commit.records.node) : commit.records.root,
        .free = commit.free.node != nullptr ? encodeNode(commit, commit.free.node) : commit.free.root,
        .pages = commit.pages,
        .pendingFree = roots.newest.pendingFree + commit.freedPages,
        .written = roots.newest.written,
    };
    // What a power loss could leave a root without, and recovery reads (recoverOrdered): the pages that ordered commits
    // since the durable root wrote and that the newest root still reaches.
    for (const PageWrite& write : commit.writes)
        meta.written += (write.bytes.size + kPageBytes - 1) / kPageBytes;
    meta.written -= commit.youngPages < meta.written ? commit.youngPages : meta.written;
    bool durable = batch->durability == PrStorageDurability_Durable ||
        meta.pendingFree >= kPendingFreeLimit + meta.pages / 16 || meta.written >= kWrittenLimit;
    if (durable) {
        meta.durable = meta.commit;
        meta.pendingFree = 0;
        meta.written = 0;
    }

    sortItems(commit.writes.span(), [](const PageWrite& a, const PageWrite& b) { return a.page < b.page; });
    // A page that fails to write is one that no root reaches, so the database stays as it was, and a later commit, once
    // the disk has room again, may succeed. A barrier, root or flush that fails leaves the file's state unknown.
    bool written = writePages(commit);
    if (!written) {
        commitReset(commit);
        return PrStatus_Io;
    }
    uint8_t* page = arenaBytes(commit, kPageBytes);
    encodeMeta(meta, page);
    uint8_t slot = durable ? roots.durableSlot : roots.orderedSlot;
    // A root write that fails part way leaves the slot's old root or the new one (kSecondRoot), either of which the
    // commit's unknown outcome allows. A durable root follows its pages on the disk, so that one whose pages the disk
    // lacks is damage. An ordered root waits for nothing: a power loss may keep it without its pages, which the first
    // opening after it finds (recoverOrdered).
    bool rooted = (!durable || prFileHandleBarrier(database->data)) &&
        prFileHandleWrite(database->data, uint64_t(slot) * kPageBytes, PrByteView{page, kPageBytes}) &&
        (!durable || prFileHandleFlush(database->data));
    // No root that a power loss could return to, and no snapshot, reaches the pages that a shrink gives back, so the
    // file may lose them in any order with the root, or keep them if the resize fails.
    bool shrunk = commit.shrunk;
    if (rooted)
        cacheWritten(commit);
    commitReset(commit);
    if (!rooted) {
        database->poisoned = true;
        shareWritten(database);
        return PrStatus_Io;
    }
    shareRoot(database, meta);
    if (shrunk)
        prFileHandleResize(database->data, meta.pages * kPageBytes);
    prMutexLock(&database->pinning);
    noteNewest(database, meta.commit);
    prMutexUnlock(&database->pinning);
    return PrStatus_Ok;
}

// Takes the lock file's lock, and reads the roots, which no commit writes meanwhile. Returns Io if the lock cannot be
// taken, and InvalidData if a slot is damaged, or the newest root is older than one seen before.
PrStatus lockRoots(StorageDatabase* database, Roots* roots) {
    if (prFileHandleLock(database->lock, PrFileLock_Exclusive, true) != PrStatus_Ok)
        return PrStatus_Io;
    PrStatus status = readRoots(database->data, roots);
    if (status == PrStatus_Ok && roots->damaged)
        status = PrStatus_InvalidData;
    if (status == PrStatus_Ok) {
        prMutexLock(&database->pinning);
        status = noteNewest(database, roots->newest.commit);
        prMutexUnlock(&database->pinning);
    }
    if (status != PrStatus_Ok)
        prFileHandleUnlock(database->lock);
    return status;
}

void unlockRoots(StorageDatabase* database) {
    prFileHandleUnlock(database->lock);
}

// Reads the roots under the lock file's lock, where no commit writes them, and shares the newest, as a snapshot does
// that finds the shared root torn, or older than one it has seen: a process that died writing the shared root, or
// between writing a root and sharing it, leaves it so. Returns InvalidData only if the roots are damaged, or older than
// those seen before.
PrStatus refreshShared(StorageDatabase* database) {
    prMutexLock(&database->committing);
    Roots roots{};
    PrStatus status = lockRoots(database, &roots);
    if (status == PrStatus_Ok) {
        shareRoot(database, roots.newest);
        unlockRoots(database);
    }
    prMutexUnlock(&database->committing);
    return status;
}

// ---------------------------------------------------------------------------------------------------------------------
// Opening

// Makes an empty database at `path` by writing it beside and moving it into place, so that `data` is never partly
// written, replacing what `path` holds if `replace` is set.
PrStatus createData(StorageDatabase* database, PrStringView path, bool replace) {
    PrFileSystem* fs = database->fs;
    PrTextBuffer temporary{};
    appendPath(database, "data.new", &temporary);
    PrFileHandle* file = nullptr;
    PrStatus status = prFileHandleOpen(fs, prTextBufferView(&temporary), PrFileAccess_Create, &file);
    if (status == PrStatus_Ok) {
        // Every slot holds a root from the start, so that a slot that holds none lost it: commit 0 in each durable
        // slot, and the ordered slots' unused root, which is commit 0's.
        uint8_t* pages = static_cast<uint8_t*>(prMemoryAllocZeroed(size_t(kPageBytes) * kRootSlots));
        for (uint32_t slot = 0; slot < kRootSlots; ++slot)
            encodeMeta(Meta{.pages = kFirstPage}, pages + size_t(slot) * kPageBytes);
        bool written = prFileHandleWrite(file, 0, PrByteView{pages, size_t(kPageBytes) * kRootSlots}) &&
            prFileHandleFlush(file);
        prMemoryFree(pages);
        prFileHandleClose(file);
        if (!written)
            status = PrStatus_Io;
        else if (replace)
            status = prFileReplace(fs, prTextBufferView(&temporary), path);
        else
            status = prFileMove(fs, prTextBufferView(&temporary), path);
    }
    if (status == PrStatus_Ok && !prFileDirectorySync(fs, prRawStringView(&database->directory)))
        status = PrStatus_Io;
    prTextBufferReset(&temporary);
    return status == PrStatus_Ok ? status : PrStatus_Io;
}

// Makes this database's reader file. It is locked before it takes its name, so that no commit takes it for the file of
// a database that is gone.
PrStatus createReader(StorageDatabase* database) {
    PrFileSystem* fs = database->fs;
    PrTextBuffer temporary{};
    PrTextBuffer path{};
    PrStatus status = PrStatus_Io;
    for (uint32_t attempt = 0; attempt < 8 && status != PrStatus_Ok; ++attempt) {
        uint64_t name = 0;
        prRandomBytes(&name, sizeof(name));
        appendPath(database, "readers/", &path);
        prTextBufferAppendU64(&path, name, 16);
        prTextBufferClear(&temporary);
        prTextBufferAppend(&temporary, prTextBufferView(&path));
        prTextBufferAppend(&temporary, ".new");
        PrFileHandle* file = nullptr;
        if (prFileHandleOpen(fs, prTextBufferView(&temporary), PrFileAccess_Create, &file) != PrStatus_Ok)
            break;
        if (name != 0 && prFileHandleLock(file, PrFileLock_Exclusive, false) == PrStatus_Ok &&
                prFileMove(fs, prTextBufferView(&temporary), prTextBufferView(&path)) == PrStatus_Ok) {
            database->reader = file;
            database->readerPath = prTextBufferCopy(&path);
            database->owner = name;
            status = PrStatus_Ok;
        } else {
            prFileRemove(fs, prTextBufferView(&temporary));
            prFileHandleClose(file);
        }
    }
    prTextBufferReset(&temporary);
    prTextBufferReset(&path);
    return status;
}

void closeDatabase(StorageDatabase* database) {
    PrFileSystem* fs = database->fs;
    if (database->slotted) {
        SharedSlot& slot = database->shared->slots[database->slot];
        slot.pin.store(kNoPin);
        slot.owner.store(0);
    }
    if (database->shared != nullptr)
        prFileHandleUnmap(database->sharing, database->shared, sizeof(Shared));
    prFileHandleClose(database->sharing);
    if (database->reader != nullptr) {
        prFileRemove(fs, prRawStringView(&database->readerPath));
        prFileHandleClose(database->reader);
    }
    if (database->data != nullptr)
        prFileHandleClose(database->data);
    if (database->lock != nullptr)
        prFileHandleClose(database->lock);
    for (CachedPage* page : database->pages) {
        PR_ASSERT(page->references == 0);
        prMemoryFree(page);
    }
    database->pages.reset();
    database->index.reset();
    database->pins.reset();
    prRawStringReset(&database->directory);
    prRawStringReset(&database->readerPath);
    prMutexReset(&database->committing);
    prMutexReset(&database->pinning);
    prMutexReset(&database->caching);
}

// Opens `data` in the database's directory, and its lock file, without registering a reader.
PrStatus openFiles(StorageDatabase* database, PrFileSystem* fs, PrStringView path, bool create,
        uint64_t cacheLimit, bool* locked) {
    database->fs = fs;
    database->directory = prRawStringCopy(path);
    database->cacheLimit = cacheLimit;
    prMutexInit(&database->committing);
    prMutexInit(&database->pinning);
    prMutexInit(&database->caching);
    PrTextBuffer file{};
    appendPath(database, "lock", &file);
    PrFileAccess access = create ? PrFileAccess_Create : PrFileAccess_Write;
    PrStatus status = prFileHandleOpen(fs, prTextBufferView(&file), access, &database->lock);
    *locked = status == PrStatus_Ok && prFileHandleLock(database->lock, PrFileLock_Exclusive, true) == PrStatus_Ok;
    if (status == PrStatus_Ok && !*locked)
        status = PrStatus_Io;
    appendPath(database, "data", &file);
    if (status == PrStatus_Ok && create && !fileExists(fs, prTextBufferView(&file)))
        status = createData(database, prTextBufferView(&file), false);
    if (status == PrStatus_Ok)
        status = prFileHandleOpen(fs, prTextBufferView(&file), create ? PrFileAccess_Write : PrFileAccess_Read,
            &database->data);
    prTextBufferReset(&file);
    return status == PrStatus_Ok || status == PrStatus_NotFound ? status : PrStatus_Io;
}

// Returns InvalidState if a database is open on `database`'s directory, other than `database` itself, which holds its
// lock, Io if its readers cannot be listed, and Ok otherwise. A reader's file that no process holds belongs to a
// database that is gone, and is removed.
PrStatus checkNoReaders(StorageDatabase* database) {
    PrFileSystem* fs = database->fs;
    PrTextBuffer path{};
    appendPath(database, "readers", &path);
    RawArray<PrRawString> names{};
    PrStatus status = PrStatus_Ok;
    if (!prFileDirectoryEachEntry(fs, prTextBufferView(&path), collectName, &names))
        status = PrStatus_Io;
    for (PrRawString& name : names) {
        appendPath(database, "readers/", &path);
        prTextBufferAppend(&path, prRawStringView(&name));
        PrFileHandle* file = nullptr;
        PrStatus opened = prFileHandleOpen(fs, prTextBufferView(&path), PrFileAccess_Write, &file);
        if (opened == PrStatus_NotFound)
            continue;
        if (opened != PrStatus_Ok) {
            status = status == PrStatus_Ok ? PrStatus_Io : status;
            continue;
        }
        if (prFileHandleLock(file, PrFileLock_Exclusive, false) == PrStatus_Ok)
            prFileRemove(fs, prTextBufferView(&path));
        else
            status = PrStatus_InvalidState;
        prFileHandleClose(file);
    }
    for (PrRawString& name : names)
        prRawStringReset(&name);
    names.reset();
    prTextBufferReset(&path);
    return status;
}

// Returns Ok if every page of the tree at `pointer` that a commit after `since` wrote reads as its pointer means, as do
// the large values that such pages hold. Returns InvalidData for one that does not, and Io if one cannot be read.
PrStatus wholeSince(StorageDatabase* database, PagePointer pointer, uint8_t leafKind, uint8_t branchKind, uint64_t since,
        uint32_t depth) {
    if (pointer.page == 0 || pointer.commit <= since)
        return PrStatus_Ok;
    CachedPage* page = nullptr;
    PrStatus status = PrStatus_InvalidData;
    if (depth < kMaxDepth)
        status = readPage(database, pointer, leafKind, branchKind, &page);
    for (uint32_t i = 0; status == PrStatus_Ok && i < pageCount(page->bytes); ++i) {
        Entry entry = pageEntry(page->bytes, i);
        if (page->bytes[0] == branchKind) {
            status = wholeSince(database, readPointer(entry.payload.data), leafKind, branchKind, since, depth + 1);
        } else if (leafKind == PageKind_RecordLeaf && entry.payload.data[0] == ValueKind_Large) {
            LargeValue value = largeValueOf(entry.payload);
            if (value.index.commit <= since)
                continue;
            if (value.size > kPrStorageBatchMaxBytes) {
                status = PrStatus_InvalidData;
                break;
            }
            uint8_t* bytes = static_cast<uint8_t*>(prMemoryAlloc(size_t(value.size)));
            status = readLarge(database, value, bytes);
            prMemoryFree(bytes);
        }
    }
    if (page != nullptr)
        releasePage(database, page);
    return status;
}

// Makes the root `base` durable, with the lock file's lock held, and reads the roots again into `*roots`. The newest
// root keeps its number, as the same commit made durable. Any other becomes a commit numbered past every root, so that
// the roots after it, which it leaves, never count again. Returns Io, and refuses later commits (S7), if its root may
// not have reached the disk.
PrStatus commitDurably(StorageDatabase* database, Roots* roots, const Meta& base) {
    Meta meta = base;
    meta.commit = base.commit == roots->highest ? base.commit : roots->highest + 1;
    meta.durable = meta.commit;
    meta.pendingFree = 0;
    meta.written = 0;
    uint8_t* page = static_cast<uint8_t*>(prMemoryAlloc(kPageBytes));
    encodeMeta(meta, page);
    bool rooted = prFileHandleBarrier(database->data) &&
        prFileHandleWrite(database->data, uint64_t(roots->durableSlot) * kPageBytes, PrByteView{page, kPageBytes}) &&
        prFileHandleFlush(database->data);
    prMemoryFree(page);
    if (!rooted) {
        database->poisoned = true;
        shareWritten(database);
        return PrStatus_Io;
    }
    shareRoot(database, meta);
    PrStatus status = readRoots(database->data, roots);
    return status == PrStatus_Ok && roots->damaged ? PrStatus_InvalidData : status;
}

// Settles the ordered commits of a database that no process holds open, whose newest root is ordered, with the lock
// file's lock held. An ordered root reaches the disk with no barrier ahead of it, so a power loss may have kept it
// without the pages of the ordered commits since the durable root. The newest root whose pages the disk holds whole,
// the newest ordered root, the one before it or else the durable root, becomes a durable commit, so that no opening
// after this one takes a root without its pages for the latest, and the commits after it are lost, as a power loss may
// lose ordered commits (S2). Only pages that those ordered commits wrote are read, which kWrittenLimit bounds.
PrStatus recoverOrdered(StorageDatabase* database, Roots* roots) {
    const Meta candidates[] = {roots->newest, roots->earlier};
    Meta kept = roots->durableRoot;
    uint64_t since = roots->durableRoot.commit;
    for (const Meta& candidate : candidates) {
        if (candidate.commit == 0 || candidate.durable == candidate.commit)
            continue;
        PrStatus status = wholeSince(database, candidate.records, PageKind_RecordLeaf, PageKind_RecordBranch, since, 0);
        if (status == PrStatus_Ok)
            status = wholeSince(database, candidate.free, PageKind_FreeLeaf, PageKind_FreeBranch, since, 0);
        if (status == PrStatus_Io)
            return status;
        if (status == PrStatus_Ok) {
            kept = candidate;
            break;
        }
    }
    return commitDurably(database, roots, kept);
}

// Makes the newest commit durable if it is ordered and no other database is open on the directory, as the last to close
// does, so that the next opening has nothing to check (recoverOrdered), and damage to what the ordered commits wrote is
// reported (S5) rather than taken for a power loss. Removes the database's reader's file first, under the lock file's
// lock, so that it does not count. A step that fails leaves the check to the next opening.
void settleOnClose(StorageDatabase* database) {
    if (database->poisoned || database->reader == nullptr)
        return;
    prMutexLock(&database->committing);
    if (prFileHandleLock(database->lock, PrFileLock_Exclusive, true) == PrStatus_Ok) {
        prFileRemove(database->fs, prRawStringView(&database->readerPath));
        prFileHandleClose(database->reader);
        database->reader = nullptr;
        Roots roots{};
        if (checkNoReaders(database) == PrStatus_Ok && readRoots(database->data, &roots) == PrStatus_Ok &&
                !roots.damaged && roots.newest.durable != roots.newest.commit)
            commitDurably(database, &roots, roots.newest);
        prFileHandleUnlock(database->lock);
    }
    prMutexUnlock(&database->committing);
}

// ---------------------------------------------------------------------------------------------------------------------
// Snapshots

PrByteView snapshotCopy(StorageSnapshot* snapshot, PrByteView bytes) {
    prMutexLock(&snapshot->mutex);
    uint8_t* copy = static_cast<uint8_t*>(snapshot->values.allocBytes(bytes.size, 1));
    prMutexUnlock(&snapshot->mutex);
    prMemCopy(copy, bytes.data, bytes.size);
    return PrByteView{copy, bytes.size};
}

// Makes a snapshot of `database` at the root `meta`, which holds the pin `pin`, or kNoPin.
StorageSnapshot* newSnapshot(StorageDatabase* database, const Meta& meta, uint64_t pin) {
    StorageSnapshot* snapshot = allocZeroed<StorageSnapshot>();
    snapshot->database = database;
    snapshot->references.store(1);
    snapshot->meta = meta;
    snapshot->pin = pin;
    prMutexInit(&snapshot->mutex);
    return snapshot;
}

// Returns what a write of `key` and `value` adds to its batch's size (prStorageBatchSize).
uint64_t opBytes(PrByteView key, PrByteView value) {
    return key.size + value.size + 16;
}

// The writes of a batch.
void addOp(StorageBatch* batch, BatchOpKind kind, PrByteView key, PrByteView value) {
    if (key.size > kPrStorageKeyMaxBytes)
        PR_FATAL("a storage key is longer than kPrStorageKeyMaxBytes");
    uint64_t size = opBytes(key, value);
    if (size > kPrStorageBatchMaxBytes - batch->size)
        PR_FATAL("a storage batch takes more than kPrStorageBatchMaxBytes");
    batch->size += size;
    uint32_t at = batch->bytes.count;
    batch->bytes.append(key.data, uint32_t(key.size));
    batch->bytes.append(value.data, uint32_t(value.size));
    batch->ops.push(BatchOp{kind, at, uint32_t(key.size), at + uint32_t(key.size), uint32_t(value.size)});
}

// Reads the value whose leaf payload is `payload`. A large value is read into `*large`, which the caller frees.
PrStatus readValue(StorageDatabase* database, PrByteView payload, uint8_t* PR_NULLABLE* PR_NONNULL large, PrByteView* out) {
    *large = nullptr;
    if (payload.data[0] == ValueKind_Inline) {
        *out = PrByteView{payload.data + 1, payload.size - 1};
        return PrStatus_Ok;
    }
    LargeValue value = largeValueOf(payload);
    if (value.size > kPrStorageBatchMaxBytes)
        return PrStatus_InvalidData;
    uint8_t* bytes = static_cast<uint8_t*>(prMemoryAlloc(size_t(value.size)));
    PrStatus status = readLarge(database, value, bytes);
    if (status != PrStatus_Ok) {
        prMemoryFree(bytes);
        return status;
    }
    *large = bytes;
    *out = PrByteView{bytes, size_t(value.size)};
    return PrStatus_Ok;
}

// ---------------------------------------------------------------------------------------------------------------------
// Verifying

struct Verify {
    StorageDatabase* database;
    PrStorageVerifyReport* report;
    RawArray<uint8_t> marks;        // the times each page is used, up to two
    PrStatus unread;                // Io if a page could not be read, which says nothing of damage
};

void markPages(Verify& verify, uint64_t page, uint64_t count) {
    for (uint64_t i = 0; i < count; ++i) {
        if (page + i >= verify.marks.count || page + i < kFirstPage) {
            ++verify.report->damaged;
            return;
        }
        uint8_t& mark = verify.marks.data[uint32_t(page + i)];
        mark = mark < 2 ? mark + 1 : mark;
    }
}

void verifyTree(Verify& verify, PagePointer pointer, uint8_t leafKind, uint8_t branchKind, uint32_t depth) {
    markPages(verify, pointer.page, 1);
    CachedPage* page = nullptr;
    PrStatus read = PrStatus_InvalidData;
    if (depth < kMaxDepth)
        read = readPage(verify.database, pointer, leafKind, branchKind, &page);
    if (read == PrStatus_Io) {
        verify.unread = read;
        return;
    }
    if (read != PrStatus_Ok) {
        ++verify.report->damaged;
        return;
    }
    ++verify.report->pages;
    for (uint32_t i = 0; i < pageCount(page->bytes); ++i) {
        Entry entry = pageEntry(page->bytes, i);
        if (page->bytes[0] == branchKind) {
            verifyTree(verify, readPointer(entry.payload.data), leafKind, branchKind, depth + 1);
        } else if (leafKind == PageKind_FreeLeaf) {
            uint64_t count = prMemReadLeU64(entry.payload.data);
            verify.report->freePages += count;
            ++verify.report->freeRuns;
            if (entry.key.data[0] == kPendingFree)
                markPages(verify, prMemReadBeU64(entry.key.data + 9), count);
            else if (entry.key.data[0] == kYoungFree)
                markPages(verify, prMemReadBeU64(entry.key.data + 17), count);
            else if (count <= prMemReadBeU64(entry.key.data + 1))
                markPages(verify, prMemReadBeU64(entry.key.data + 1) - count, count);
            else
                ++verify.report->damaged;
        } else {
            ++verify.report->records;
            if (entry.payload.data[0] != ValueKind_Large)
                continue;
            LargeValue value = largeValueOf(entry.payload);
            uint8_t* bytes = nullptr;
            uint64_t at = 0;
            PrStatus status = PrStatus_InvalidData;
            if (value.size <= kPrStorageBatchMaxBytes) {
                bytes = static_cast<uint8_t*>(prMemoryAlloc(size_t(value.size)));
                status = readIndex(verify.database, value.index, bytes, value.size, &at, 0,
                    [&verify](uint64_t first, uint64_t count) {
                        markPages(verify, first, count);
                        verify.report->pages += count;
                    });
            }
            if (status == PrStatus_Io)
                verify.unread = status;
            else if (status != PrStatus_Ok || at != value.size)
                ++verify.report->damaged;
            prMemoryFree(bytes);
        }
    }
    releasePage(verify.database, page);
}

// ---------------------------------------------------------------------------------------------------------------------
// Salvage

struct Salvage {
    StorageDatabase* source;
    PrStorageDatabase* destination;
    PrStorageBatch* batch;
    PrStorageLostFn lost;
    void* PR_NULLABLE context;
    PrStatus status;
};

void salvageFlush(Salvage& salvage, PrStorageDurability durability) {
    prStorageBatchSetDurability(salvage.batch, durability);
    if (salvage.status == PrStatus_Ok)
        salvage.status = prStorageDatabaseCommit(salvage.destination, salvage.batch);
    prStorageBatchClear(salvage.batch);
}

void salvageTree(Salvage& salvage, PagePointer pointer, PrByteView lower, Bound upper, uint32_t depth) {
    CachedPage* page = nullptr;
    PrStatus status = PrStatus_InvalidData;
    if (depth < kMaxDepth)
        status = readPage(salvage.source, pointer, PageKind_RecordLeaf, PageKind_RecordBranch, &page);
    // A page that the disk cannot read now may be read later: the salvage fails, rather than lose what it holds.
    if (status == PrStatus_Io) {
        salvage.status = status;
        return;
    }
    if (status != PrStatus_Ok) {
        salvage.lost(salvage.context, lower, upper.unbounded ? PrByteView{} : upper.key);
        return;
    }
    uint32_t count = pageCount(page->bytes);
    for (uint32_t i = 0; i < count && salvage.status == PrStatus_Ok; ++i) {
        Entry entry = pageEntry(page->bytes, i);
        if (page->bytes[0] == PageKind_RecordBranch) {
            Bound high = i + 1 < count ? Bound{pageEntry(page->bytes, i + 1).key, false} : upper;
            salvageTree(salvage, readPointer(entry.payload.data), i == 0 ? lower : entry.key, high, depth + 1);
            continue;
        }
        uint8_t* large = nullptr;
        PrByteView value{};
        PrStatus read = readValue(salvage.source, entry.payload, &large, &value);
        if (read == PrStatus_Io) {
            salvage.status = read;
            break;
        }
        if (read != PrStatus_Ok) {
            uint8_t* successor = static_cast<uint8_t*>(prMemoryAllocZeroed(entry.key.size + 1));
            prMemCopy(successor, entry.key.data, entry.key.size);
            salvage.lost(salvage.context, entry.key, PrByteView{successor, entry.key.size + 1});
            prMemoryFree(successor);
            continue;
        }
        // A full batch, or one that the record would take past the most that a batch holds, goes out before the record,
        // not after it, so that the last batch, which salvageInto commits durably, holds at least the last record and
        // is never empty: an empty commit would make nothing durable.
        uint64_t size = prStorageBatchSize(salvage.batch);
        if (size >= kSalvageBatchBytes || opBytes(entry.key, value) > kPrStorageBatchMaxBytes - size)
            salvageFlush(salvage, PrStorageDurability_Ordered);
        prStorageBatchPut(salvage.batch, entry.key, value);
        prMemoryFree(large);
    }
    releasePage(salvage.source, page);
}

// Copies what can be read of `source`'s commit `roots` into a new database at `destination`, durably, and calls `lost`
// for each range of keys that cannot be read. Returns the status of opening or writing the copy. A repair's update of
// its copy (prStorageDatabaseRepair's `finish`), whose commit is durable.
struct Finishing {
    PrStorageUpdateFn finish;
    void* PR_NULLABLE context;
};

PrStatus finishDurably(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    const Finishing& finishing = *static_cast<const Finishing*>(context);
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    return finishing.finish(finishing.context, snapshot, batch);
}

// Copies what can be read of `source`'s roots into a new database at `destination`, and then, if `finish` is not null,
// updates the copy with it.
PrStatus salvageInto(StorageDatabase* source, const Roots& roots, PrStringView destination,
        const PrStorageDatabaseOptions* options, PrStorageLostFn lost, PrStorageUpdateFn PR_NULLABLE finish,
        void* PR_NULLABLE context) {
    PrStorageDatabase* written = nullptr;
    PrStatus status = prStorageDatabaseOpen(source->fs, destination, options, &written);
    if (status != PrStatus_Ok)
        return status;
    Salvage salvage{source, written, prStorageBatchCreate(), lost, context, PrStatus_Ok};
    if (roots.newest.records.page != 0)
        salvageTree(salvage, roots.newest.records, PrByteView{}, Bound{PrByteView{}, true}, 0);
    salvageFlush(salvage, PrStorageDurability_Durable);
    prStorageBatchDestroy(salvage.batch);
    if (salvage.status == PrStatus_Ok && finish != nullptr) {
        Finishing finishing{.finish = finish, .context = context};
        salvage.status = prStorageDatabaseUpdate(written, finishDurably, &finishing);
    }
    prStorageDatabaseClose(written);
    return salvage.status;
}

// Returns the options that a null `options` stands for.
PrStorageDatabaseOptions optionsOf(const PrStorageDatabaseOptions* PR_NULLABLE options) {
    return options != nullptr ? *options : prStorageDatabaseOptionsDefault();
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

struct PrStorageDatabase : StorageDatabase {};
struct PrStorageSnapshot : StorageSnapshot {};
struct PrStorageBatch : StorageBatch {};

struct PrStorageCursor {
    const PrStorageSnapshot* snapshot;
    TreeCursor tree;
    uint8_t* PR_NULLABLE large;     // the last large value read
};

PrStorageDatabaseOptions prStorageDatabaseOptionsDefault(void) {
    return PrStorageDatabaseOptions{.cacheLimit = kDefaultCacheLimit};
}

PrStatus prStorageDatabaseOpen(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
        PrStorageDatabase* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    PrStorageDatabaseOptions chosen = optionsOf(options);
    if (path.isEmpty() || !prFileDirectoryCreateWithSync(fs, path, PrFileDirectoryMode_Private))
        return PrStatus_Io;
    PrTextBuffer readers{};
    prTextBufferAppend(&readers, path);
    prTextBufferAppend(&readers, "/readers");
    bool made = prFileDirectoryCreateWithSync(fs, prTextBufferView(&readers), PrFileDirectoryMode_Private);
    prTextBufferReset(&readers);
    if (!made)
        return PrStatus_Io;
    StorageDatabase* database = allocZeroed<StorageDatabase>();
    // The lock, held until the reader's file is made, keeps a repair from replacing `data` meanwhile, and a repair that
    // has begun finishes first.
    bool locked = false;
    PrStatus status = openFiles(database, fs, path, true, chosen.cacheLimit, &locked);
    Roots roots{};
    if (status == PrStatus_Ok)
        status = readRoots(database->data, &roots);
    if (status == PrStatus_Ok && roots.damaged)
        status = PrStatus_InvalidData;
    if (status == PrStatus_Ok)
        status = mapShared(database);
    // The first database open on the directory makes the shared memory anew, and checks the ordered commits that a
    // power loss may have cut short. One that is not first opens while another is open, which no power loss has stopped
    // since it checked, and shares a root that a process which died between writing it and sharing it left.
    bool first = status == PrStatus_Ok && checkNoReaders(database) == PrStatus_Ok;
    if (first)
        makeShared(database, roots.newest);
    else if (status == PrStatus_Ok && database->shared->magic.load() != kSharedMagic)
        status = PrStatus_NotSupported;
    if (first && roots.newest.durable != roots.newest.commit)
        status = recoverOrdered(database, &roots);
    Meta shared{};
    if (status == PrStatus_Ok && (!readSharedRoot(database, &shared) || shared.commit < roots.newest.commit))
        shareRoot(database, roots.newest);
    database->seen = roots.newest.commit;
    if (status == PrStatus_Ok)
        status = createReader(database);
    // The slots of databases that are gone keep no pages from reuse past an opening.
    if (status == PrStatus_Ok && !first)
        sweepSlots(database);
    if (status == PrStatus_Ok)
        status = claimSlot(database);
    database->slotted = status == PrStatus_Ok;
    if (locked)
        prFileHandleUnlock(database->lock);
    if (status != PrStatus_Ok) {
        closeDatabase(database);
        prMemoryFree(database);
        return status;
    }
    *out = reinterpret_cast<PrStorageDatabase*>(database);
    return PrStatus_Ok;
}

void prStorageDatabaseClose(PrStorageDatabase* PR_NULLABLE database) {
    if (database == nullptr)
        return;
    PR_ASSERT(database->pins.count == 0);
    settleOnClose(database);
    closeDatabase(database);
    prMemoryFree(database);
}

PrStatus prStorageDatabaseSnapshot(PrStorageDatabase* database, PrStorageSnapshot* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    for (;;) {
        // The pin is published before the root that the snapshot reads is read, with a fence between them. A commit
        // that read the pins before the pin was published reuses only pages that no commit since its start can reach,
        // and a later commit sees the pin.
        Meta root{};
        prMutexLock(&database->pinning);
        bool whole = readSharedRoot(database, &root);
        // A shared root that is torn, or older than one seen before, was left by a process that died sharing a root.
        if (!whole || root.commit < database->seen) {
            prMutexUnlock(&database->pinning);
            PrStatus status = refreshShared(database);
            if (status != PrStatus_Ok)
                return status;
            continue;
        }
        uint64_t pin = root.commit;
        noteNewest(database, pin);
        database->pins.push(pin);
        publishPin(database);
        prMutexUnlock(&database->pinning);
        atomicFence();
        Meta newest{};
        if (readSharedRoot(database, &newest) && newest.commit >= pin) {
            *out = reinterpret_cast<PrStorageSnapshot*>(newSnapshot(database, newest, pin));
            return PrStatus_Ok;
        }
        prMutexLock(&database->pinning);
        database->pins.removeFirst(pin);
        publishPin(database);
        prMutexUnlock(&database->pinning);
    }
}

PrStatus prStorageDatabaseCommit(PrStorageDatabase* database, const PrStorageBatch* batch) {
    if (batch->ops.count == 0)
        return PrStatus_Ok;
    prMutexLock(&database->committing);
    Roots roots{};
    PrStatus status = database->poisoned ? PrStatus_InvalidState : lockRoots(database, &roots);
    if (status == PrStatus_Ok) {
        status = commitLocked(database, batch, roots);
        unlockRoots(database);
    }
    prMutexUnlock(&database->committing);
    return status;
}

PrStatus prStorageDatabaseUpdate(PrStorageDatabase* database, PrStorageUpdateFn fn, void* PR_NULLABLE context) {
    prMutexLock(&database->committing);
    Roots roots{};
    PrStatus status = database->poisoned ? PrStatus_InvalidState : lockRoots(database, &roots);
    if (status != PrStatus_Ok) {
        prMutexUnlock(&database->committing);
        return status;
    }
    // No commit can reuse a page while this one holds the lock, so the snapshot needs no pin.
    PrStorageSnapshot* snapshot = reinterpret_cast<PrStorageSnapshot*>(newSnapshot(database, roots.newest, kNoPin));
    PrStorageBatch* batch = prStorageBatchCreate();
    status = fn(context, snapshot, batch);
    if (status == PrStatus_Ok && batch->ops.count != 0)
        status = commitLocked(database, batch, roots);
    unlockRoots(database);
    prMutexUnlock(&database->committing);
    prStorageBatchDestroy(batch);
    PR_ASSERT(snapshot->references.load() == 1);
    prStorageSnapshotRelease(snapshot);
    return status;
}

PrStatus prStorageDatabaseVerify(PrStorageDatabase* database, PrStorageVerifyReport* report) {
    *report = PrStorageVerifyReport{};
    prMutexLock(&database->committing);
    Roots roots{};
    PrStatus status = lockRoots(database, &roots);
    if (status != PrStatus_Ok) {
        prMutexUnlock(&database->committing);
        return status;
    }
    if (roots.newest.pages > UINT32_MAX) {
        unlockRoots(database);
        prMutexUnlock(&database->committing);
        return PrStatus_NotSupported;
    }
    Verify verify{database, report, RawArray<uint8_t>{}, PrStatus_Ok};
    report->filePages = roots.newest.pages;
    verify.marks.resizeZeroed(uint32_t(roots.newest.pages));
    if (roots.newest.records.page != 0)
        verifyTree(verify, roots.newest.records, PageKind_RecordLeaf, PageKind_RecordBranch, 0);
    if (roots.newest.free.page != 0)
        verifyTree(verify, roots.newest.free, PageKind_FreeLeaf, PageKind_FreeBranch, 0);
    unlockRoots(database);
    prMutexUnlock(&database->committing);
    // Pages that a page that could not be read points to are not marked, and are not counted as unaccounted.
    if (verify.unread != PrStatus_Ok) {
        verify.marks.reset();
        return verify.unread;
    }
    for (uint64_t page = kFirstPage; page < roots.newest.pages; ++page)
        if (verify.marks.data[uint32_t(page)] != 1)
            ++report->unaccounted;
    verify.marks.reset();
    return report->damaged != 0 || report->unaccounted != 0 ? PrStatus_InvalidData : PrStatus_Ok;
}

PrStatus prStorageDatabaseSalvage(PrFileSystem* fs, PrStringView source, PrStringView destination,
        const PrStorageDatabaseOptions* PR_NULLABLE options, PrStorageLostFn lost, void* PR_NULLABLE context,
        bool* PR_NULLABLE older) {
    if (older != nullptr)
        *older = false;
    PrStorageDatabaseOptions chosen = optionsOf(options);
    PrTextBuffer data{};
    prTextBufferAppend(&data, destination);
    prTextBufferAppend(&data, "/data");
    bool taken = fileExists(fs, prTextBufferView(&data));
    prTextBufferReset(&data);
    if (taken)
        return PrStatus_NotAllowed;
    StorageDatabase* reading = allocZeroed<StorageDatabase>();
    bool locked = false;
    PrStatus status = openFiles(reading, fs, source, false, chosen.cacheLimit, &locked);
    Roots roots{};
    if (status == PrStatus_Ok)
        status = readRoots(reading->data, &roots);
    if (status == PrStatus_Ok && older != nullptr)
        *older = roots.damaged;
    if (status == PrStatus_Ok)
        status = salvageInto(reading, roots, destination, &chosen, lost, nullptr, context);
    if (locked)
        prFileHandleUnlock(reading->lock);
    closeDatabase(reading);
    prMemoryFree(reading);
    return status == PrStatus_NotFound ? PrStatus_Io : status;
}

PrStatus prStorageDatabaseRepair(PrFileSystem* fs, PrStringView path, const PrStorageDatabaseOptions* PR_NULLABLE options,
        PrStorageLostFn lost, PrStorageUpdateFn PR_NULLABLE finish, void* PR_NULLABLE context, bool* PR_NULLABLE older) {
    if (older != nullptr)
        *older = false;
    PrStorageDatabaseOptions chosen = optionsOf(options);
    StorageDatabase* reading = allocZeroed<StorageDatabase>();
    // The lock, held throughout, keeps every other database from opening, as each takes it to open (openFiles).
    bool locked = false;
    PrStatus status = openFiles(reading, fs, path, false, chosen.cacheLimit, &locked);
    if (status == PrStatus_Ok)
        status = checkNoReaders(reading);
    Roots roots{};
    if (status == PrStatus_Ok)
        status = readRoots(reading->data, &roots);
    if (status == PrStatus_Ok && older != nullptr)
        *older = roots.damaged;
    PrTextBuffer repair{};
    PrTextBuffer copy{};
    appendPath(reading, "repair", &repair);
    appendPath(reading, "repair/data", &copy);
    // A repair that ended early left its copy, which this one makes again.
    if (status == PrStatus_Ok && fileExists(fs, prTextBufferView(&copy)) && !prFileRemove(fs, prTextBufferView(&copy)))
        status = PrStatus_Io;
    if (status == PrStatus_Ok)
        status = salvageInto(reading, roots, prTextBufferView(&repair), &chosen, lost, finish, context);
    // The copy, which is on the disk, takes the place of `data` in one rename, which a power loss leaves done or not.
    if (status == PrStatus_Ok) {
        prFileHandleClose(reading->data);
        reading->data = nullptr;
        PrTextBuffer data{};
        appendPath(reading, "data", &data);
        status = prFileReplace(fs, prTextBufferView(&copy), prTextBufferView(&data));
        prTextBufferReset(&data);
        if (status == PrStatus_Ok && !prFileDirectorySync(fs, path))
            status = PrStatus_Io;
    }
    prTextBufferReset(&repair);
    prTextBufferReset(&copy);
    if (locked)
        prFileHandleUnlock(reading->lock);
    closeDatabase(reading);
    prMemoryFree(reading);
    return status == PrStatus_NotFound ? PrStatus_Io : status;
}

PrStatus prStorageDatabaseReset(PrFileSystem* fs, PrStringView path) {
    StorageDatabase* reading = allocZeroed<StorageDatabase>();
    // The lock, held throughout, keeps every other database from opening, as each takes it to open (openFiles).
    bool locked = false;
    PrStatus status = openFiles(reading, fs, path, false, 0, &locked);
    if (status == PrStatus_Ok)
        status = checkNoReaders(reading);
    if (status == PrStatus_Ok) {
        prFileHandleClose(reading->data);
        reading->data = nullptr;
        PrTextBuffer data{};
        appendPath(reading, "data", &data);
        status = createData(reading, prTextBufferView(&data), true);
        prTextBufferReset(&data);
    }
    if (locked)
        prFileHandleUnlock(reading->lock);
    closeDatabase(reading);
    prMemoryFree(reading);
    return status == PrStatus_NotFound ? PrStatus_Io : status;
}

void prStorageSnapshotRetain(PrStorageSnapshot* snapshot) {
    snapshot->references.fetchAdd(1);
}

void prStorageSnapshotRelease(PrStorageSnapshot* PR_NULLABLE snapshot) {
    if (snapshot == nullptr || snapshot->references.fetchSub(1) != 1)
        return;
    if (snapshot->pin != kNoPin) {
        StorageDatabase* database = snapshot->database;
        prMutexLock(&database->pinning);
        database->pins.removeFirst(snapshot->pin);
        publishPin(database);
        prMutexUnlock(&database->pinning);
    }
    for (uint8_t* bytes : snapshot->large)
        prMemoryFree(bytes);
    snapshot->large.reset();
    snapshot->values.reset();
    prMutexReset(&snapshot->mutex);
    prMemoryFree(snapshot);
}

uint64_t prStorageSnapshotCommit(const PrStorageSnapshot* snapshot) {
    return snapshot->meta.commit;
}

uint64_t prStorageSnapshotDurableCommit(const PrStorageSnapshot* snapshot) {
    return snapshot->meta.durable;
}

PrStatus prStorageSnapshotRead(const PrStorageSnapshot* snapshot, PrByteView key, PrByteView* out) {
    *out = PrByteView{};
    if (key.size > kPrStorageKeyMaxBytes)
        return PrStatus_NotFound;
    PrStorageSnapshot* reading = const_cast<PrStorageSnapshot*>(snapshot);
    TreeCursor cursor = treeCursor(reading->database, PageKind_RecordLeaf, PageKind_RecordBranch);
    treeCursorSeek(cursor, snapshot->meta.records, key);
    Entry entry;
    PrStatus status = treeCursorNext(cursor, &entry);
    if (status == PrStatus_Ok && storageCompare(entry.key, key) != 0)
        status = PrStatus_NotFound;
    if (status == PrStatus_Ok) {
        uint8_t* large = nullptr;
        PrByteView value{};
        status = readValue(reading->database, entry.payload, &large, &value);
        if (status == PrStatus_Ok && large != nullptr) {
            prMutexLock(&reading->mutex);
            reading->large.push(large);
            prMutexUnlock(&reading->mutex);
            *out = value;
        } else if (status == PrStatus_Ok) {
            *out = snapshotCopy(reading, value);
        }
    }
    treeCursorClear(cursor);
    return status;
}

PrStorageCursor* prStorageCursorCreate(const PrStorageSnapshot* snapshot) {
    PrStorageCursor* cursor = allocZeroed<PrStorageCursor>();
    cursor->snapshot = snapshot;
    cursor->tree = treeCursor(snapshot->database, PageKind_RecordLeaf, PageKind_RecordBranch);
    treeCursorSeek(cursor->tree, snapshot->meta.records, PrByteView{});
    return cursor;
}

void prStorageCursorDestroy(PrStorageCursor* PR_NULLABLE cursor) {
    if (cursor == nullptr)
        return;
    treeCursorClear(cursor->tree);
    prMemoryFree(cursor->large);
    prMemoryFree(cursor);
}

void prStorageCursorSeek(PrStorageCursor* cursor, PrByteView key) {
    treeCursorSeek(cursor->tree, cursor->snapshot->meta.records, key);
}

PrStatus prStorageCursorNext(PrStorageCursor* cursor, PrByteView* key, PrByteView* value) {
    *key = *value = PrByteView{};
    prMemoryFree(cursor->large);
    cursor->large = nullptr;
    Entry entry;
    PrStatus status = treeCursorNext(cursor->tree, &entry);
    if (status == PrStatus_Ok)
        status = readValue(cursor->snapshot->database, entry.payload, &cursor->large, value);
    if (status != PrStatus_Ok) {
        if (status != PrStatus_NotFound) {
            treeCursorClear(cursor->tree);
            cursor->tree.status = status;
        }
        *value = PrByteView{};
        return status;
    }
    *key = entry.key;
    return PrStatus_Ok;
}

PrStorageBatch* prStorageBatchCreate(void) {
    return allocZeroed<PrStorageBatch>();
}

void prStorageBatchDestroy(PrStorageBatch* PR_NULLABLE batch) {
    if (batch == nullptr)
        return;
    batch->bytes.reset();
    batch->ops.reset();
    prMemoryFree(batch);
}

void prStorageBatchPut(PrStorageBatch* batch, PrByteView key, PrByteView value) {
    addOp(batch, BatchOpKind_Put, key, value);
}

void prStorageBatchRemove(PrStorageBatch* batch, PrByteView key) {
    addOp(batch, BatchOpKind_Remove, key, PrByteView{});
}

void prStorageBatchRemoveRange(PrStorageBatch* batch, PrByteView first, PrByteView end) {
    if (end.size > kPrStorageKeyMaxBytes)
        PR_FATAL("a storage key is longer than kPrStorageKeyMaxBytes");
    addOp(batch, BatchOpKind_RemoveRange, first, end);
}

void prStorageBatchClear(PrStorageBatch* batch) {
    batch->bytes.clear();
    batch->ops.clear();
    batch->size = 0;
    batch->durability = PrStorageDurability_Ordered;
}

uint32_t prStorageBatchCount(const PrStorageBatch* batch) {
    return batch->ops.count;
}

uint64_t prStorageBatchSize(const PrStorageBatch* batch) {
    return batch->size;
}

void prStorageBatchSetDurability(PrStorageBatch* batch, PrStorageDurability durability) {
    batch->durability = durability;
}
