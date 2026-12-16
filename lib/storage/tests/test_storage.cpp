#include "pr/array.h"
#include "pr/blob.h"
#include "pr/file.h"
#include "pr/function.h"
#include "pr/mem.h"
#include "pr/storage_database.h"
#include "pr/storage_disk.h"
#include "pr/storage_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/task_backend.h"
#include "pr/task_builtin.h"

#include "storage/src/storage_format.h"
#include "storage/tests/storage_fixture.h"
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

extern "C" int prTestStorageCApi(void);

namespace pr_impl {

using namespace harness;

namespace {

// Returns the record at `key` as text, or "<none>" if the store has none.
String readText(PrStorage* storage, PrStringView key) {
    PrStorageRecord record{};
    if (prStorageRead(storage, key, &record) != PrStatus_Ok)
        return "<none>";
    String text(prStringFromBytes(record.bytes));
    prStorageRecordRelease(storage, &record);
    return text;
}

String directoryOf(const char* name) {
    return format("{}/{}", PR_STORAGE_TEST_DIR, name);
}

// Returns the store's keys in the order of their positions, separated by spaces.
String keysOf(PrStorage* storage) {
    String keys;
    for (uint32_t i = 0; i < prStorageCount(storage); ++i) {
        PrRawString key = prStorageKey(storage, i);
        if (!keys.isEmpty())
            keys.append(' ');
        keys.append(prRawStringView(&key));
        prRawStringReset(&key);
    }
    PrRawString past = prStorageKey(storage, prStorageCount(storage));
    CHECK(prRawStringIsNull(&past));
    return keys;
}

// The pool that writes the files of the tests' disk stores, which outlives them.
PrTaskPool* writer() {
    static struct Pool {
        PrTaskPool* pool = prTaskBuiltinCreate(2);
        ~Pool() { prTaskPoolDestroy(pool); }
    } pool;
    return pool.pool;
}

// A pool that holds the jobs posted to it until the test runs them, so that the test decides when a store commits.
struct HeldPool {
    struct Job {
        PrTaskJobFn fn;
        void* PR_NULLABLE context;
    };

    PrTaskPool base{
        .destroyFn = nullptr,
        .widthFn = [](const PrTaskPool*) -> uint32_t { return 1; },
        .runFn = [](PrTaskPool*, uint32_t count, uint32_t, PrTaskFn fn, void* PR_NULLABLE context) {
            for (uint32_t i = 0; i < count; ++i)
                fn(context, i, 0);
        },
        .postFn = [](PrTaskPool* pool, PrTaskJobFn fn, void* PR_NULLABLE context) {
            HeldPool* held = reinterpret_cast<HeldPool*>(pool);
            held->jobs.push(Job{fn, context});
            if (held->onPost)
                held->onPost();
        },
    };
    Array<Job> jobs;
    Function<void()> onPost;        // runs as each job is posted, as what another thread does meanwhile

    // Runs the jobs posted so far, and those that they post.
    void run() {
        while (!jobs.isEmpty()) {
            Job job = jobs[0];
            jobs.erase(0);
            job.fn(job.context);
        }
    }
};

// Empties store `name`'s directory, which an earlier run may have left behind, so that a test starts clean.
void emptyStore(const char* name) {
    removeWithin(directoryOf(name));
}

// Opens the disk store in the directory of its own that `name` names, as it was left.
PrStorage* openDisk(const char* name, uint64_t limit, PrStorageEviction eviction = PrStorageEviction_LeastRecentlyUsed) {
    String directory = directoryOf(name);
    PrStorageDiskDesc desc{
        .directory = directory,
        .limitBytes = limit,
        .eviction = eviction,
        .pool = writer(),
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    PrStorage* storage = nullptr;
    REQUIRE(prStorageDiskCreate(&desc, &storage) == PrStatus_Ok);
    return storage;
}

// Opens the disk store `name` in a directory emptied first.
PrStorage* openEmptyDisk(const char* name, uint64_t limit,
        PrStorageEviction eviction = PrStorageEviction_LeastRecentlyUsed) {
    emptyStore(name);
    return openDisk(name, limit, eviction);
}

// Returns the system time `milliseconds` from now on the tests' clock.
PrTimeSystem fromNow(double milliseconds) {
    return prTimeSystemAdd(prClockSystemNow(manualClock()), milliseconds);
}

// Checks the expiry behavior shared by every store, with a limit of a hundred bytes: an expired record is not returned
// and the read removes it, while a record that expires later, or never, is returned.
void checkExpiry(PrStorage* storage) {
    CHECK(prStorageWrite(storage, "past", bytesOf("1111"), fromNow(-1000)));
    CHECK(prStorageWrite(storage, "later", bytesOf("2222"), fromNow(3600000)));
    CHECK(prStorageWrite(storage, "never", bytesOf("3333"), kPrStorageNeverExpires));
    // The store keeps an expired record until a read encounters it.
    CHECK(prStorageCount(storage) == 3);
    CHECK(readText(storage, "past") == "<none>");
    CHECK(prStorageCount(storage) == 2);
    CHECK(prStorageSize(storage) == 18);
    CHECK(readText(storage, "later") == "2222");
    CHECK(readText(storage, "never") == "3333");
    // A write that replaces an expired record gives it a new expiry.
    CHECK(prStorageWrite(storage, "later", bytesOf("4444"), fromNow(-1000)));
    CHECK(readText(storage, "later") == "<none>");
    CHECK(prStorageWrite(storage, "later", bytesOf("5555"), kPrStorageNeverExpires));
    CHECK(readText(storage, "later") == "5555");
    // The earliest time is a time like any other, long past.
    CHECK(prStorageWrite(storage, "earliest", bytesOf("6666"), PrTimeSystem{}));
    CHECK(readText(storage, "earliest") == "<none>");
}

// The behavior that every store that evicts shares, at a limit of ten bytes.
void checkStore(PrStorage* storage) {
    CHECK(readText(storage, "a") == "<none>");
    CHECK(prStorageWrite(storage, "a", bytesOf("1234"), kPrStorageNeverExpires));
    CHECK(readText(storage, "a") == "1234");
    CHECK(prStorageSize(storage) == 5);

    // A record that is held keeps its bytes while the store replaces it.
    PrStorageRecord held{};
    REQUIRE(prStorageRead(storage, "a", &held) == PrStatus_Ok);
    CHECK(prStorageWrite(storage, "a", bytesOf("5678"), kPrStorageNeverExpires));
    CHECK(prStringFromBytes(held.bytes) == "1234");
    prStorageRecordRelease(storage, &held);
    CHECK(readText(storage, "a") == "5678");

    // At the limit, the least recently used record is evicted first, by the time the store reports its size.
    CHECK(prStorageWrite(storage, "b", bytesOf("bbbb"), kPrStorageNeverExpires));
    CHECK(readText(storage, "a") == "5678");
    CHECK(prStorageWrite(storage, "c", bytesOf("cccc"), kPrStorageNeverExpires));
    CHECK(prStorageSize(storage) == 10);
    CHECK(prStorageCount(storage) == 2);
    CHECK(readText(storage, "b") == "<none>");
    CHECK(readText(storage, "a") == "5678");
    CHECK(readText(storage, "c") == "cccc");

    // A record larger than the limit is not kept, and the record it would replace goes.
    CHECK_FALSE(prStorageWrite(storage, "c", bytesOf("much too large"), kPrStorageNeverExpires));
    CHECK(readText(storage, "c") == "<none>");

    CHECK(prStorageWrite(storage, "empty", bytesOf(""), kPrStorageNeverExpires));
    CHECK(readText(storage, "empty") == "");
    prStorageRemove(storage, "a");
    CHECK(readText(storage, "a") == "<none>");
    prStorageClear(storage);
    CHECK(prStorageSize(storage) == 0);
    CHECK(prStorageCount(storage) == 0);
    CHECK(readText(storage, "empty") == "<none>");
}

// The behavior that every store that does not evict shares, at a limit of ten bytes.
void checkKeepingStore(PrStorage* storage) {
    CHECK(prStorageWrite(storage, "a", bytesOf("1111"), kPrStorageNeverExpires));
    CHECK(prStorageWrite(storage, "b", bytesOf("2222"), kPrStorageNeverExpires));
    CHECK(keysOf(storage) == "a b");

    // A write that would pass the limit is refused, and the record it would replace stays.
    CHECK_FALSE(prStorageWrite(storage, "c", bytesOf("3"), kPrStorageNeverExpires));
    CHECK_FALSE(prStorageWrite(storage, "a", bytesOf("11111"), kPrStorageNeverExpires));
    CHECK(readText(storage, "a") == "1111");
    CHECK(prStorageSize(storage) == 10);

    // A record that replaces another keeps its position.
    CHECK(prStorageWrite(storage, "a", bytesOf("9"), kPrStorageNeverExpires));
    CHECK(keysOf(storage) == "a b");
    CHECK(readText(storage, "a") == "9");
    CHECK(prStorageSize(storage) == 7);
    CHECK(prStorageWrite(storage, "c", bytesOf("3"), kPrStorageNeverExpires));
    CHECK(keysOf(storage) == "a b c");
    prStorageClear(storage);
}

// Flips a byte of the first copy of `pattern` in the database file of store `name`.
void damageDatabase(const char* name, PrStringView pattern) {
    String path = format("{}/database/data", directoryOf(name));
    const PrBlob* blob = prFileOpen(systemFiles(), path);
    REQUIRE(blob != nullptr);
    PrByteView bytes = prBlobBytes(blob);
    uint64_t at = UINT64_MAX;
    for (size_t i = 0; i + pattern.size <= bytes.size && at == UINT64_MAX; ++i)
        if (prMemEquals(bytes.data + i, pattern.data, pattern.size))
            at = i;
    prBlobRelease(blob);
    REQUIRE(at != UINT64_MAX);
    PrFileHandle* file = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Write, &file) == PrStatus_Ok);
    uint8_t byte = uint8_t(pattern.data[0] ^ 0xff);
    REQUIRE(prFileHandleWrite(file, at, PrByteView{&byte, 1}));
    prFileHandleClose(file);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("storage: the public headers compile as C") {
    CHECK(prTestStorageCApi() == 0);
}

TEST_CASE("storage: a store in memory reads, replaces, evicts and removes its records") {
    PrStorage* storage = prStorageMemoryCreate(10, PrStorageEviction_LeastRecentlyUsed, manualClock());
    checkStore(storage);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store in memory that does not evict refuses what does not fit") {
    PrStorage* storage = prStorageMemoryCreate(10, PrStorageEviction_None, manualClock());
    checkKeepingStore(storage);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk reads, replaces, evicts and removes its records") {
    PrStorage* storage = openEmptyDisk("shared", 10);
    checkStore(storage);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk that does not evict refuses what does not fit") {
    PrStorage* storage = openEmptyDisk("keeping", 10, PrStorageEviction_None);
    checkKeepingStore(storage);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store in memory does not read a record once it expires") {
    PrStorage* storage = prStorageMemoryCreate(100, PrStorageEviction_LeastRecentlyUsed, manualClock());
    checkExpiry(storage);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk does not read a record once it expires, before or after it commits") {
    PrStorage* storage = openEmptyDisk("expiry", 100);
    checkExpiry(storage);
    prStorageDestroy(storage);

    // A committed record's expiry is read back from the database.
    storage = openEmptyDisk("expiry", 100);
    prStorageWrite(storage, "past", bytesOf("1111"), fromNow(-1000));
    prStorageWrite(storage, "later", bytesOf("2222"), fromNow(3600000));
    prStorageDestroy(storage);
    storage = openDisk("expiry", 100);
    CHECK(prStorageCount(storage) == 2);
    CHECK(readText(storage, "past") == "<none>");
    CHECK(readText(storage, "later") == "2222");
    CHECK(prStorageCount(storage) == 1);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk clears a database of another format when it opens it") {
    PrStorage* storage = openEmptyDisk("format", 100);
    prStorageWrite(storage, "kept", bytesOf("1111"), kPrStorageNeverExpires);
    prStorageDestroy(storage);
    // The database as a store with an earlier format would have left it.
    PrStorageDatabase* database = nullptr;
    String path = format("{}/database", directoryOf("format"));
    REQUIRE(prStorageDatabaseOpen(systemFiles(), path, nullptr, &database) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    const uint64_t earlier = 1;
    prStorageBatchPut(batch, bytesOf("f"), PrByteView{reinterpret_cast<const uint8_t*>(&earlier), sizeof earlier});
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);

    storage = openDisk("format", 100);
    CHECK(prStorageCount(storage) == 0);
    CHECK(prStorageSize(storage) == 0);
    CHECK(readText(storage, "kept") == "<none>");
    CHECK(prStorageWrite(storage, "new", bytesOf("2222"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
    storage = openDisk("format", 100);
    CHECK(readText(storage, "new") == "2222");
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk reports a damaged record, and one that evicts removes it") {
    String value;
    for (uint32_t i = 0; i < 300; ++i)
        value.append(format("damaged{:03}", i));
    const PrStorageEviction evictions[] = {PrStorageEviction_LeastRecentlyUsed, PrStorageEviction_None};
    for (PrStorageEviction eviction : evictions) {
        CAPTURE(eviction);
        PrStorage* storage = openEmptyDisk("damaged", 100000, eviction);
        REQUIRE(prStorageWrite(storage, "kept", bytesOf("1111"), kPrStorageNeverExpires));
        REQUIRE(prStorageWrite(storage, "damaged", bytesOf(value), kPrStorageNeverExpires));
        prStorageDestroy(storage);
        damageDatabase("damaged", value);

        storage = openDisk("damaged", 100000, eviction);
        PrStorageRecord record{};
        CHECK(prStorageRead(storage, "damaged", &record) == PrStatus_InvalidData);
        CHECK(record.bytes.data == nullptr);
        CHECK(readText(storage, "kept") == "1111");
        if (eviction == PrStorageEviction_LeastRecentlyUsed) {
            CHECK(prStorageRead(storage, "damaged", &record) == PrStatus_NotFound);
            CHECK(prStorageCount(storage) == 1);
            CHECK(prStorageSize(storage) == 8);
        } else {
            // The owner of a store that does not evict decides: here, to remove the record.
            CHECK(prStorageRead(storage, "damaged", &record) == PrStatus_InvalidData);
            CHECK(prStorageCount(storage) == 2);
            prStorageRemove(storage, "damaged");
            CHECK(prStorageRead(storage, "damaged", &record) == PrStatus_NotFound);
            CHECK(prStorageSize(storage) == 8);
        }
        prStorageDestroy(storage);
    }
}

TEST_CASE("storage: a store on disk that evicts starts empty from a database whose records cannot be read") {
    PrStorage* storage = openEmptyDisk("unreadable", 100000);
    REQUIRE(prStorageWrite(storage, "kept", bytesOf("leafvalue1234"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
    // The value is in the leaf that holds every record, the store's own included, so no record can be read.
    damageDatabase("unreadable", "leafvalue1234");
    storage = openDisk("unreadable", 100000);
    REQUIRE(storage != nullptr);
    PrStorageRecord record{};
    CHECK(prStorageRead(storage, "kept", &record) == PrStatus_NotFound);
    CHECK(prStorageCount(storage) == 0);
    REQUIRE(prStorageWrite(storage, "after", bytesOf("2222"), kPrStorageNeverExpires));
    CHECK(readText(storage, "after") == "2222");
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk that evicts opens again from a database whose root is damaged") {
    PrStorage* storage = openEmptyDisk("root-damaged", 100000);
    REQUIRE(prStorageWrite(storage, "kept", bytesOf("1111"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
    // The first root slot reads as zeros, which keeps the database from opening.
    PrFileHandle* file = nullptr;
    String data = format("{}/database/data", directoryOf("root-damaged"));
    REQUIRE(prFileHandleOpen(systemFiles(), data, PrFileAccess_Write, &file) == PrStatus_Ok);
    uint8_t slot[4096]{};
    REQUIRE(prFileHandleWrite(file, 0, PrByteView{slot, sizeof slot}));
    prFileHandleClose(file);
    // The store opens, and takes writes; what it held, it may have lost.
    storage = openDisk("root-damaged", 100000);
    REQUIRE(prStorageWrite(storage, "after", bytesOf("2222"), kPrStorageNeverExpires));
    CHECK(readText(storage, "after") == "2222");
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk that evicts starts empty from a database file of another format") {
    PrStorage* storage = openEmptyDisk("file format", 100000);
    REQUIRE(prStorageWrite(storage, "lost", bytesOf("1111"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
    // The roots as a later build writes them.
    writeFormat(format("{}/database/data", directoryOf("file format")), 1000, false);
    // A store that does not evict leaves it as it is.
    String directory = directoryOf("file format");
    PrStorageDiskDesc kept{
        .directory = directory,
        .limitBytes = 100000,
        .eviction = PrStorageEviction_None,
        .pool = writer(),
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    CHECK(prStorageDiskCreate(&kept, &storage) == PrStatus_NotSupported);
    CHECK(storage == nullptr);
    storage = openDisk("file format", 100000);
    CHECK(prStorageCount(storage) == 0);
    CHECK(prStorageWrite(storage, "new", bytesOf("2222"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
}

TEST_CASE("storage: a store on disk that does not evict clears nothing whose format it cannot tell") {
    PrStorage* storage = openEmptyDisk("formatless", 100000, PrStorageEviction_None);
    REQUIRE(prStorageWrite(storage, "kept", bytesOf("1111"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
    String path = format("{}/database", directoryOf("formatless"));
    auto setFormat = [&](PrByteView value) {
        PrStorageDatabase* database = nullptr;
        REQUIRE(prStorageDatabaseOpen(systemFiles(), path, nullptr, &database) == PrStatus_Ok);
        PrStorageBatch* batch = prStorageBatchCreate();
        if (value.data != nullptr)
            prStorageBatchPut(batch, bytesOf("f"), value);
        else
            prStorageBatchRemove(batch, bytesOf("f"));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        prStorageBatchDestroy(batch);
        prStorageDatabaseClose(database);
    };
    String directory = directoryOf("formatless");
    PrStorageDiskDesc desc{
        .directory = directory,
        .limitBytes = 100000,
        .eviction = PrStorageEviction_None,
        .pool = writer(),
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    // The record of the format is lost, as damage that a repair dropped loses it: the records are not taken for none.
    setFormat(PrByteView{});
    storage = nullptr;
    CHECK(prStorageDiskCreate(&desc, &storage) == PrStatus_InvalidData);
    CHECK(storage == nullptr);
    // Another format is not cleared either.
    setFormat(bytesOf("12345678"));
    CHECK(prStorageDiskCreate(&desc, &storage) == PrStatus_NotSupported);
    CHECK(storage == nullptr);
    // The records are as they were.
    PrStorageDatabase* database = nullptr;
    REQUIRE(prStorageDatabaseOpen(systemFiles(), path, nullptr, &database) == PrStatus_Ok);
    PrStorageSnapshot* snapshot = nullptr;
    REQUIRE(prStorageDatabaseSnapshot(database, &snapshot) == PrStatus_Ok);
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    uint32_t records = 0;
    PrByteView key{}, value{};
    while (prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok)
        ++records;
    CHECK(records > 1);
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage: a clear on disk removes every record in one commit") {
    PrStorage* storage = openEmptyDisk("cleared", 100000);
    String large;
    for (int i = 0; i < 20000; ++i)
        large.append("x");
    prStorageWrite(storage, "large", bytesOf(large), kPrStorageNeverExpires);
    prStorageWrite(storage, "small", bytesOf("1111"), kPrStorageNeverExpires);
    CHECK(prStorageCount(storage) == 2);
    prStorageClear(storage);
    prStorageWrite(storage, "after", bytesOf("2222"), kPrStorageNeverExpires);
    CHECK(prStorageCount(storage) == 1);
    CHECK(prStorageSize(storage) == 9);
    prStorageDestroy(storage);
    // The database holds its own three keys and the record written after the clear, whose metadata, bytes and position
    // in order of use take three keys.
    PrStorageDatabase* database = nullptr;
    String path = format("{}/database", directoryOf("cleared"));
    REQUIRE(prStorageDatabaseOpen(systemFiles(), path, nullptr, &database) == PrStatus_Ok);
    PrStorageSnapshot* snapshot = nullptr;
    REQUIRE(prStorageDatabaseSnapshot(database, &snapshot) == PrStatus_Ok);
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    PrByteView key{};
    PrByteView value{};
    uint32_t keys = 0;
    while (prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok)
        ++keys;
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    prStorageDatabaseClose(database);
    CHECK(keys == 3 + 3);
}

TEST_CASE("storage: a store on disk keeps its records and their order of use when it is opened again") {
    PrStorage* storage = openEmptyDisk("reopened", 20);
    prStorageWrite(storage, "first", bytesOf("1111"), kPrStorageNeverExpires);
    prStorageWrite(storage, "second", bytesOf("2222"), kPrStorageNeverExpires);
    CHECK(readText(storage, "first") == "1111");
    prStorageDestroy(storage);

    // At this limit, each write ends a generation. "first" was used in the generation after the one that "second" was
    // written in, so "second" goes first.
    storage = openDisk("reopened", 20);
    CHECK(keysOf(storage) == "first second");
    CHECK(prStorageSize(storage) == 19);
    prStorageWrite(storage, "third", bytesOf("3333"), kPrStorageNeverExpires);
    CHECK(prStorageSize(storage) == 18);
    CHECK(readText(storage, "second") == "<none>");
    CHECK(readText(storage, "first") == "1111");
    prStorageDestroy(storage);

    // A lower limit leaves a store that does not evict as it was, and refuses its writes.
    storage = openDisk("reopened", 9, PrStorageEviction_None);
    CHECK(prStorageSize(storage) == 18);
    CHECK_FALSE(prStorageWrite(storage, "first", bytesOf("1"), kPrStorageNeverExpires));
    CHECK(readText(storage, "first") == "1111");
    prStorageDestroy(storage);

    // It evicts what no longer fits when a store that evicts opens.
    storage = openDisk("reopened", 9);
    CHECK(prStorageSize(storage) <= 9);
    prStorageClear(storage);
    prStorageDestroy(storage);
}

TEST_CASE("storage: a read removes an expired record only if another store has not replaced it since") {
    emptyStore("stale");
    String directory = directoryOf("stale");
    // The reader's commits wait until the test runs them, while the writer commits as it writes.
    HeldPool held;
    PrTaskPool* inline_ = prTaskBuiltinCreate(0);
    PrStorageDiskDesc readerDesc{
        .directory = directory,
        .limitBytes = 100000,
        .pool = &held.base,
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    PrStorageDiskDesc writerDesc{
        .directory = directory,
        .limitBytes = 100000,
        .pool = inline_,
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    PrStorage* reader = nullptr;
    PrStorage* writer = nullptr;
    REQUIRE(prStorageDiskCreate(&readerDesc, &reader) == PrStatus_Ok);
    REQUIRE(prStorageDiskCreate(&writerDesc, &writer) == PrStatus_Ok);

    // The reader finds the record expired; before it commits the removal, the writer writes it again.
    REQUIRE(prStorageWrite(writer, "expired", bytesOf("old"), fromNow(-1000)));
    CHECK(readText(reader, "expired") == "<none>");
    REQUIRE(prStorageWrite(writer, "expired", bytesOf("new"), kPrStorageNeverExpires));
    held.run();
    CHECK(readText(writer, "expired") == "new");

    // A removal that nothing overtook still happens.
    REQUIRE(prStorageWrite(writer, "lapsed", bytesOf("old"), fromNow(-1000)));
    CHECK(readText(reader, "lapsed") == "<none>");
    held.run();
    CHECK(prStorageCount(writer) == 1);

    prStorageDestroy(reader);
    prStorageDestroy(writer);
    prTaskPoolDestroy(inline_);
}

TEST_CASE("storage: stores on disk that share a directory share its records and its limit") {
    emptyStore("together");
    PrStorage* one = openDisk("together", 20);
    PrStorage* two = openDisk("together", 20);
    CHECK(prStorageWrite(one, "a", bytesOf("1111"), kPrStorageNeverExpires));
    CHECK(prStorageSize(one) == 5);
    // The other store reads what the first one committed.
    CHECK(readText(two, "a") == "1111");
    CHECK(prStorageWrite(two, "b", bytesOf("2222"), kPrStorageNeverExpires));
    CHECK(prStorageWrite(one, "c", bytesOf("3333"), kPrStorageNeverExpires));
    // Each store's size includes its own pending changes; the other store's changes may or may not have committed yet.
    CHECK(prStorageSize(two) >= 10);
    CHECK(prStorageSize(one) == 15);
    // A use in one store affects the other's eviction order once that store's next commit carries it: "a" was read
    // after "b" and "c" were written.
    CHECK(readText(one, "a") == "1111");
    CHECK(prStorageWrite(one, "e", bytesOf("5"), kPrStorageNeverExpires));
    CHECK(prStorageSize(one) == 17);
    // Eleven more bytes exceed the limit, so the two least recently used records are evicted.
    CHECK(prStorageWrite(two, "d", bytesOf("4444444444"), kPrStorageNeverExpires));
    CHECK(prStorageSize(two) == 18);
    CHECK(readText(one, "b") == "<none>");
    CHECK(readText(one, "c") == "<none>");
    CHECK(readText(one, "a") == "1111");
    CHECK(readText(two, "d") == "4444444444");
    // A removal in one store is a removal in the other.
    prStorageRemove(two, "a");
    CHECK(prStorageSize(two) == 13);
    CHECK(readText(one, "a") == "<none>");
    prStorageDestroy(one);
    prStorageDestroy(two);
}

TEST_CASE("storage: a replacing write that no longer fits when it commits leaves the record it would replace") {
    emptyStore("replace-refused");
    String directory = directoryOf("replace-refused");
    HeldPool onePool;
    HeldPool twoPool;
    PrStorageDiskDesc oneDesc{
        .directory = directory,
        .limitBytes = 20,
        .eviction = PrStorageEviction_None,
        .pool = &onePool.base,
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    PrStorageDiskDesc twoDesc{
        .directory = directory,
        .limitBytes = 20,
        .eviction = PrStorageEviction_None,
        .pool = &twoPool.base,
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    PrStorage* one = nullptr;
    PrStorage* two = nullptr;
    REQUIRE(prStorageDiskCreate(&oneDesc, &one) == PrStatus_Ok);
    REQUIRE(prStorageDiskCreate(&twoDesc, &two) == PrStatus_Ok);
    CHECK(prStorageWrite(one, "a", bytesOf("1111111111"), kPrStorageNeverExpires));
    onePool.run();
    // The first store replaces its record with a larger one, which fits in what it has seen. Before it commits, the
    // other store fills what is left.
    CHECK(prStorageWrite(one, "a", bytesOf("22222222222"), kPrStorageNeverExpires));
    CHECK(prStorageWrite(two, "b", bytesOf("33333333"), kPrStorageNeverExpires));
    twoPool.run();
    onePool.run();
    // The replacement no longer fits, so it is refused, and the record that it would replace stays.
    CHECK(readText(two, "a") == "1111111111");
    CHECK(readText(two, "b") == "33333333");
    onePool.onPost = [&] { onePool.run(); };
    twoPool.onPost = [&] { twoPool.run(); };
    prStorageDestroy(one);
    prStorageDestroy(two);
}

TEST_CASE("storage: a commit whose writes pass its budget evicts the oldest records, not the ones it wrote") {
    emptyStore("evict-budget");
    HeldPool pool;
    String directory = directoryOf("evict-budget");
    PrStorageDiskDesc desc{
        .directory = directory,
        .limitBytes = 12u << 20,
        .pool = &pool.base,
        .fs = systemFiles(),
        .clock = manualClock(),
    };
    PrStorage* storage = nullptr;
    REQUIRE(prStorageDiskCreate(&desc, &storage) == PrStatus_Ok);
    // Records stored in the database, then, in one commit, more new ones than its budget of removals (kCommitBudget, 8
    // MiB), which take the store past its limit.
    String value;
    for (uint32_t i = 0; i < 16000; ++i)
        value.append("v");
    for (uint32_t i = 0; i < 600; ++i)
        REQUIRE(prStorageWrite(storage, format("old{}", i), bytesOf(value), kPrStorageNeverExpires));
    pool.run();
    for (uint32_t i = 0; i < 600; ++i)
        REQUIRE(prStorageWrite(storage, format("new{}", i), bytesOf(value), kPrStorageNeverExpires));
    pool.run();
    // The new records stay; the old ones go, least recently used first.
    for (uint32_t i = 0; i < 600; ++i)
        CHECK(readText(storage, format("new{}", i)).count() == value.count());
    CHECK(readText(storage, "old0") == "<none>");
    CHECK(prStorageSize(storage) <= (12u << 20));
    pool.onPost = [&] { pool.run(); };
    prStorageDestroy(storage);
}

TEST_CASE("storage: reads on disk commit nothing, and only uses of records of an older generation commit later") {
    // Returns the number of the database's latest commit.
    String path = format("{}/database", directoryOf("reads"));
    auto latestCommit = [&] {
        PrStorageDatabase* database = nullptr;
        REQUIRE(prStorageDatabaseOpen(systemFiles(), path, nullptr, &database) == PrStatus_Ok);
        PrStorageSnapshot* snapshot = nullptr;
        REQUIRE(prStorageDatabaseSnapshot(database, &snapshot) == PrStatus_Ok);
        uint64_t commit = prStorageSnapshotCommit(snapshot);
        prStorageSnapshotRelease(snapshot);
        prStorageDatabaseClose(database);
        return commit;
    };
    // A write of a sixteenth of the limit ends the generation of `a` and `b`, and `d` is of the next.
    PrStorage* storage = openEmptyDisk("reads", 1000);
    REQUIRE(prStorageWrite(storage, "a", bytesOf("1111"), kPrStorageNeverExpires));
    REQUIRE(prStorageWrite(storage, "b", bytesOf("2222"), kPrStorageNeverExpires));
    String filler;
    for (uint32_t i = 0; i < 70; ++i)
        filler.append("c");
    REQUIRE(prStorageWrite(storage, "c", bytesOf(filler), kPrStorageNeverExpires));
    REQUIRE(prStorageWrite(storage, "d", bytesOf("4444"), kPrStorageNeverExpires));
    CHECK(prStorageSize(storage) == 86);
    uint64_t before = latestCommit();
    // Uses of a record of the current generation write nothing, now or when the store is destroyed.
    for (int i = 0; i < 100; ++i)
        CHECK(readText(storage, "d") == "4444");
    CHECK(prStorageSize(storage) == 86);
    prStorageDestroy(storage);
    CHECK(latestCommit() == before);
    // Uses of a record of an older generation wait for a commit, here the one that destroying the store makes. The
    // commit that opening the store makes goes first, as the uses would go with it.
    storage = openDisk("reads", 1000);
    CHECK(prStorageSize(storage) == 86);
    for (int i = 0; i < 100; ++i)
        CHECK(readText(storage, i % 2 == 0 ? "a" : "b") == (i % 2 == 0 ? "1111" : "2222"));
    CHECK(prStorageSize(storage) == 86);
    CHECK(latestCommit() == before);
    prStorageDestroy(storage);
    CHECK(latestCommit() > before);
}

TEST_CASE("storage: a store on disk keeps records whose keys are longer than a database key") {
    PrStorage* storage = openEmptyDisk("long-keys", 1u << 20);
    String base;
    for (uint32_t i = 0; i < 1100; ++i)
        base.append('k');
    String one = format("{}1", base);
    String two = format("{}2", base);
    CHECK(prStorageWrite(storage, one, bytesOf("one"), kPrStorageNeverExpires));
    CHECK(prStorageWrite(storage, two, bytesOf("two"), kPrStorageNeverExpires));
    CHECK(prStorageWrite(storage, "short", bytesOf("three"), kPrStorageNeverExpires));
    prStorageDestroy(storage);
    storage = openDisk("long-keys", 1u << 20);
    CHECK(readText(storage, one) == "one");
    CHECK(readText(storage, two) == "two");
    CHECK(readText(storage, base) == "<none>");
    CHECK(prStorageCount(storage) == 3);
    CHECK(prStorageSize(storage) == one.count() + two.count() + 5 + 3 + 3 + 5);
    Array<String> keys;
    for (uint32_t i = 0; i < prStorageCount(storage); ++i) {
        PrRawString key = prStorageKey(storage, i);
        keys.push(String(prRawStringView(&key)));
        prRawStringReset(&key);
    }
    CHECK(keys.contains(one));
    CHECK(keys.contains(two));
    prStorageRemove(storage, one);
    CHECK(readText(storage, one) == "<none>");
    CHECK(readText(storage, two) == "two");
    prStorageDestroy(storage);
}

TEST_CASE("storage: stores on disk that share a pool each keep their records") {
    const uint32_t threadCounts[] = {0u, 1u};
    for (uint32_t threads : threadCounts) {
        PrTaskPool* pool = prTaskBuiltinCreate(threads);
        const char* names[] = {"shared-a", "shared-b", "shared-c"};
        PrStorage* stores[3];
        for (uint32_t i = 0; i < 3; ++i) {
            emptyStore(names[i]);
            String directory = directoryOf(names[i]);
            PrStorageDiskDesc desc{
                .directory = directory,
                .limitBytes = 100,
                .pool = pool,
                .fs = systemFiles(),
                .clock = manualClock(),
            };
            REQUIRE(prStorageDiskCreate(&desc, &stores[i]) == PrStatus_Ok);
            for (uint32_t j = 0; j < 20; ++j)
                prStorageWrite(stores[i], "key", bytesOf(format("{}{}", names[i], j)), kPrStorageNeverExpires);
        }
        for (PrStorage* store : stores)
            prStorageDestroy(store);
        for (uint32_t i = 0; i < 3; ++i) {
            String directory = directoryOf(names[i]);
            PrStorageDiskDesc desc{
                .directory = directory,
                .limitBytes = 100,
                .pool = pool,
                .fs = systemFiles(),
                .clock = manualClock(),
            };
            REQUIRE(prStorageDiskCreate(&desc, &stores[i]) == PrStatus_Ok);
            CHECK(readText(stores[i], "key") == format("{}19", names[i]));
            CHECK(prStorageCount(stores[i]) == 1);
            prStorageDestroy(stores[i]);
        }
        prTaskPoolDestroy(pool);
    }
}

TEST_CASE("storage: a store on disk whose commit fails stops, keeps what it accepted, and refuses writes") {
    const PrStorageEviction evictions[] = {PrStorageEviction_LeastRecentlyUsed, PrStorageEviction_None};
    for (PrStorageEviction eviction : evictions) {
        CAPTURE(int(eviction));
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        HeldPool held;
        PrStorageDiskDesc desc{
            .directory = "/store",
            .limitBytes = 1000,
            .eviction = eviction,
            .pool = &held.base,
            .fs = &disk,
        };
        PrStorage* storage = nullptr;
        REQUIRE(prStorageDiskCreate(&desc, &storage) == PrStatus_Ok);
        REQUIRE(prStorageWrite(storage, "a", bytesOf("1"), kPrStorageNeverExpires));
        held.run();
        CHECK(prStorageStatus(storage) == PrStatus_Ok);

        // The disk fails the commit of `b`, which stops the store.
        CHECK(prStorageWrite(storage, "b", bytesOf("2"), kPrStorageNeverExpires));
        disk.failAfter = 1;
        held.run();
        disk.failed = false;
        CHECK(prStorageStatus(storage) == PrStatus_Io);
        CHECK(prStorageSize(storage) == 4);

        // It reads what it accepted, refuses writes, and its removals and clears change what it reads.
        CHECK(readText(storage, "a") == "1");
        CHECK(readText(storage, "b") == "2");
        CHECK_FALSE(prStorageWrite(storage, "c", bytesOf("3"), kPrStorageNeverExpires));
        CHECK(readText(storage, "c") == "<none>");
        prStorageRemove(storage, "a");
        CHECK(readText(storage, "a") == "<none>");
        CHECK(prStorageSize(storage) == 2);
        prStorageClear(storage);
        CHECK(readText(storage, "b") == "<none>");
        CHECK(prStorageSize(storage) == 0);
        CHECK(prStorageStatus(storage) == PrStatus_Io);
        prStorageDestroy(storage);

        // Nothing after the failure reached the disk.
        REQUIRE(prStorageDiskCreate(&desc, &storage) == PrStatus_Ok);
        held.run();
        CHECK(prStorageStatus(storage) == PrStatus_Ok);
        CHECK(readText(storage, "a") == "1");
        CHECK(readText(storage, "b") == "<none>");
        CHECK(prStorageWrite(storage, "c", bytesOf("3"), kPrStorageNeverExpires));
        held.run();
        CHECK(prStorageSize(storage) == 4);
        CHECK(prStorageStatus(storage) == PrStatus_Ok);
        prStorageDestroy(storage);
    }
}
