#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/environment.h"
#include "pr/file.h"
#include "pr/file_backend.h"
#include "pr/integer.h"
#include "pr/map.h"
#include "pr/mem.h"
#include "pr/random.h"
#include "pr/sort.h"
#include "pr/storage_database.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/xxh64.h"

#include "storage/src/storage_format.h"
#include "storage/tests/storage_fixture.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/simulated_disk.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

namespace {

struct Counter {
    uint32_t updates;
};

PrStatus increment(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    ++static_cast<Counter*>(context)->updates;
    PrByteView value{};
    PrStatus status = prStorageSnapshotRead(snapshot, bytesOf("n"), &value);
    uint64_t n = status == PrStatus_Ok ? prMemReadLeU64(value.data) : 0;
    uint8_t bytes[8];
    prMemWriteLeU64(bytes, n + 1);
    prStorageBatchPut(batch, bytesOf("n"), PrByteView{bytes, 8});
    return PrStatus_Ok;
}

// Makes a database on `disk` of 2000 small records and a large one, and damages a leaf of the small records.
void makeDamaged(SimulatedDisk* disk) {
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(disk, &database) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    for (uint32_t i = 0; i < 2000; ++i)
        prStorageBatchPut(batch, bytesOf(format("key{:05}", i).view()), bytesOf(format("value{:05}", i).view()));
    prStorageBatchPut(batch, bytesOf("large"), bytesOf(valueOf(9, 50000).view()));
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
    damage(disk, "value01000");
}

// Returns "damaged" if the database on `disk` is as makeDamaged left it, "repaired" if it holds what a repair copies of
// it, and what else it holds otherwise.
String stateOf(SimulatedDisk* disk) {
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(disk, &database) == PrStatus_Ok);
    PrStorageSnapshot* snapshot = snapshotOf(database);
    String damaged = readText(snapshot, "key01000");
    bool rest = readText(snapshot, "key00000") == "value00000" && readText(snapshot, "key01999") == "value01999" &&
        readText(snapshot, "large") == valueOf(9, 50000);
    prStorageSnapshotRelease(snapshot);
    PrStorageVerifyReport report{};
    PrStatus verified = prStorageDatabaseVerify(database, &report);
    prStorageDatabaseClose(database);
    if (rest && damaged == "<InvalidData>" && verified == PrStatus_InvalidData)
        return "damaged";
    if (rest && damaged == "<none>" && verified == PrStatus_Ok)
        return "repaired";
    return format("{} {}", damaged, prStatusName(verified));
}

// A repair's finishing update that marks the copy, as a caller's own cleanup would change it.
PrStatus putMark(void* PR_NULLABLE, const PrStorageSnapshot*, PrStorageBatch* batch) {
    prStorageBatchPut(batch, bytesOf("mark"), bytesOf("1"));
    return PrStatus_Ok;
}

// A repair's finishing update that refuses.
PrStatus refuse(void* PR_NULLABLE, const PrStorageSnapshot*, PrStorageBatch*) {
    return PrStatus_NotAllowed;
}

// Returns the mark that putMark leaves.
String markOf(SimulatedDisk* disk) {
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(disk, &database) == PrStatus_Ok);
    String mark = readLatest(database, "mark");
    prStorageDatabaseClose(database);
    return mark;
}

// Damages both copies of the root in slot `slot` of the database file at `path`: zeroes the sector of each, as a disk
// that lost it reads, or changes a byte of each.
void damageRoot(PrStringView path, uint32_t slot, bool zeroed) {
    PrFileHandle* file = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Write, &file) == PrStatus_Ok);
    const uint64_t copies[] = {0, kTestSecondRoot};
    for (uint64_t copy : copies) {
        uint64_t at = slot * kTestPageBytes + copy / 512 * 512;
        uint8_t sector[512]{};
        size_t read = 0;
        REQUIRE(prFileHandleRead(file, at, sector, sizeof sector, &read));
        REQUIRE(read == sizeof sector);
        if (zeroed)
            prMemZero(sector, sizeof sector);
        else
            sector[copy % 512 + 40] ^= 0x5a;
        REQUIRE(prFileHandleWrite(file, at, PrByteView{sector, sizeof sector}));
    }
    prFileHandleClose(file);
}

// Commits "a" as 1, then as 2 on a disk whose operation `at` of that commit fails, having written `prefix` bytes if it
// is a write, for now or for good. Opened again on a disk that works, the database holds either commit, and is not
// damaged.
void failPartWay(PrStorageBatch* batch, bool durable, uint64_t at, uint32_t prefix, bool forGood) {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    disk.failAfter = at;
    disk.failsOnce = !forGood;
    disk.failingWriteBytes = prefix;
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("a"), bytesOf("2"));
    prStorageBatchSetDurability(batch, durable ? PrStorageDurability_Durable : PrStorageDurability_Ordered);
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Io);
    prStorageDatabaseClose(database);
    disk.failed = false;
    disk.failAfter = 0;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    String value = readLatest(database, "a");
    CHECK((value == "1" || value == "2"));
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("a"), bytesOf("3"));
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    checkVerifies(database);
    prStorageDatabaseClose(database);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("storage database: puts, removes and reads records, in key order") {
    PrStorageDatabase* database = openAt(emptyDirectory("basic"));
    CHECK(contentsOf(database) == "");
    PrStorageBatch* batch = prStorageBatchCreate();
    prStorageBatchPut(batch, bytesOf("b"), bytesOf("2"));
    prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
    prStorageBatchPut(batch, bytesOf("ab"), bytesOf("3"));
    prStorageBatchPut(batch, bytesOf(""), bytesOf("empty key"));
    prStorageBatchPut(batch, bytesOf("b"), bytesOf("replaced"));
    CHECK(prStorageBatchCount(batch) == 5);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    CHECK(readLatest(database, "b") == "replaced");
    CHECK(readLatest(database, "") == "empty key");
    CHECK(readLatest(database, "c") == "<none>");

    PrStorageSnapshot* snapshot = snapshotOf(database);
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    PrByteView key{};
    PrByteView value{};
    String keys;
    while (prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok)
        keys.append(format("[{}]", textOf(key)).view());
    CHECK(keys == "[][a][ab][b]");
    CHECK(prStorageCursorNext(cursor, &key, &value) == PrStatus_NotFound);
    prStorageCursorSeek(cursor, bytesOf("aa"));
    REQUIRE(prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok);
    CHECK(textOf(key) == "ab");
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);

    prStorageBatchClear(batch);
    prStorageBatchRemove(batch, bytesOf("a"));
    prStorageBatchRemove(batch, bytesOf("missing"));
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    CHECK(readLatest(database, "a") == "<none>");
    CHECK(readLatest(database, "ab") == "3");
    checkVerifies(database);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: a snapshot does not change as later commits reuse space") {
    String directory = emptyDirectory("snapshot");
    PrStorageDatabase* reader = openAt(directory);
    PrStorageDatabase* writer = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    // 200 records, every tenth large enough to take pages of its own, written again by each round.
    Model model;
    auto writeAll = [&](uint32_t round) {
        prStorageBatchClear(batch);
        for (uint32_t i = 0; i < 200; ++i) {
            String key = format("key{:03}", i);
            String value = valueOf(round * 1000 + i, i % 10 == 0 ? 5000 : 100);
            prStorageBatchPut(batch, bytesOf(key.view()), bytesOf(value.view()));
            model.records.set(key.view(), value);
        }
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(writer, batch) == PrStatus_Ok);
    };
    writeAll(0);
    PrStorageSnapshot* held = snapshotOf(reader);
    String before = contents(held);
    CHECK(before == model.describe());
    // Each durable commit frees every page that the snapshot reads, which no later commit reuses while it is held.
    for (uint32_t round = 1; round <= 3; ++round)
        writeAll(round);
    CHECK(contents(held) == before);
    CHECK(contentsOf(reader) == model.describe());
    prStorageSnapshotRelease(held);
    checkVerifies(writer);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(reader);
    prStorageDatabaseClose(writer);
}

TEST_CASE("storage database: removes ranges of keys, of any extent") {
    PrStorageDatabase* database = openAt(emptyDirectory("ranges"));
    PrStorageBatch* batch = prStorageBatchCreate();
    // Ranges over 1200 records of keys key00000 to key01199, every seventh value large enough to take pages of its own:
    // every key, from a key to the last, single records at each end and in the middle, a span over many leaves, ranges
    // that start before the first key or end past the last, ranges between keys or past every key, which remove
    // nothing, and an empty range.
    struct Range {
        const char* first;
        const char* end;
    };
    const Range ranges[] = {
        {"", ""}, {"key00600", ""}, {"key00000", "key00001"}, {"key00600", "key00601"}, {"key01199", "key01200"},
        {"key00300", "key00900"}, {"a", "key00010"}, {"key01190", "z"}, {"key00100x", "key00101"}, {"key01300", ""},
        {"key00500", "key00500"},
    };
    for (const Range& range : ranges) {
        CAPTURE(range.first);
        CAPTURE(range.end);
        Model model;
        prStorageBatchClear(batch);
        prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
        for (uint32_t i = 0; i < 1200; ++i) {
            String key = format("key{:05}", i);
            String value = valueOf(i, i % 7 == 0 ? 2000 : 20);
            prStorageBatchPut(batch, bytesOf(key.view()), bytesOf(value.view()));
            model.records.set(key.view(), value);
        }
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        prStorageBatchClear(batch);
        prStorageBatchRemoveRange(batch, bytesOf(range.first), bytesOf(range.end));
        model.removeRange(range.first, range.end);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        CHECK(contentsOf(database) == model.describe());
    }
    checkVerifies(database);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: once every record is gone, durable commits give the space back to the disk") {
    String directory = emptyDirectory("give back");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    // 400 records, every fourth of 100,000 bytes and the rest of 400.
    for (uint32_t i = 0; i < 400; ++i) {
        String value = valueOf(i, i % 4 == 0 ? 100000 : 400);
        prStorageBatchPut(batch, bytesOf(format("k{:04}", i).view()), bytesOf(value.view()));
    }
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    prStorageBatchClear(batch);
    prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    // Freed pages wait for two durable commits, since the durable root before the newest still reaches them.
    for (uint32_t i = 0; i < 4; ++i) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("small"), bytesOf("value"));
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    }
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    PrFileInfo info{};
    REQUIRE(prFileInfo(systemFiles(), format("{}/data", directory), &info));
    CHECK(report.filePages < 256 + 16);
    CHECK(report.freeRuns <= 4);
    CHECK(info.size == report.filePages * 4096);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: keeps values of every size, and reuses the space of those it replaces") {
    String directory = emptyDirectory("large");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    const uint32_t sizes[] = {0, 1, 1000, 1017, 1018, 4096, 4097, 1u << 20, (3u << 20) + 5};
    for (uint32_t size : sizes) {
        CAPTURE(size);
        String value = valueOf(size, size);
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("v"), bytesOf(value.view()));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        CHECK(readLatest(database, "v") == value);
    }
    prStorageDatabaseClose(database);
    database = openAt(directory);
    CHECK(readLatest(database, "v").count() == (3u << 20) + 5);
    checkVerifies(database);
    // Replacing a large value again and again, durably, keeps the file near the size of two of them.
    String value = valueOf(1, 2u << 20);
    for (uint32_t i = 0; i < 20; ++i) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("v"), bytesOf(value.view()));
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    }
    PrFileInfo info{};
    REQUIRE(prFileInfo(systemFiles(), format("{}/data", directory), &info));
    CHECK(info.size < (12u << 20));
    checkVerifies(database);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: a snapshot says which commit a power loss keeps") {
    String directory = emptyDirectory("durable-commit");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    // Commits a write as `durability` says, and returns the commit and the durable commit that a new snapshot reads.
    auto commit = [&](PrStorageDurability durability) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("k"), bytesOf("v"));
        prStorageBatchSetDurability(batch, durability);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        PrStorageSnapshot* snapshot = snapshotOf(database);
        Array<uint64_t> commits;
        commits.push(prStorageSnapshotCommit(snapshot));
        commits.push(prStorageSnapshotDurableCommit(snapshot));
        prStorageSnapshotRelease(snapshot);
        return commits;
    };
    Array<uint64_t> durable = commit(PrStorageDurability_Durable);
    CHECK(durable[1] == durable[0]);
    // An ordered commit after it is not durable, and a durable one makes it so.
    Array<uint64_t> ordered = commit(PrStorageDurability_Ordered);
    CHECK(ordered[0] > durable[0]);
    CHECK(ordered[1] == durable[0]);
    Array<uint64_t> again = commit(PrStorageDurability_Durable);
    CHECK(again[1] == again[0]);
    // Another handle, as another process's, reads the same.
    PrStorageDatabase* other = openAt(directory);
    PrStorageSnapshot* snapshot = snapshotOf(other);
    CHECK(prStorageSnapshotDurableCommit(snapshot) == again[0]);
    prStorageSnapshotRelease(snapshot);
    prStorageDatabaseClose(other);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: ordered commits become durable once their freed space is large") {
    String directory = emptyDirectory("ordered-space");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    String value = valueOf(2, 1u << 20);
    for (uint32_t i = 0; i < 60; ++i) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("v"), bytesOf(value.view()));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    }
    PrFileInfo info{};
    REQUIRE(prFileInfo(systemFiles(), format("{}/data", directory), &info));
    CHECK(info.size < (24u << 20));
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: pages that only ordered commits wrote are reused once no snapshot reads them") {
    String directory = emptyDirectory("young-pages");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    auto put = [&](uint32_t i, PrStorageDurability durability) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("k"), bytesOf(valueOf(i, 100).view()));
        prStorageBatchSetDurability(batch, durability);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    };
    put(0, PrStorageDurability_Durable);
    // A snapshot of an ordered commit keeps what it reads through the ordered commits after it.
    put(1, PrStorageDurability_Ordered);
    PrStorageSnapshot* held = snapshotOf(database);
    for (uint32_t i = 2; i < 200; ++i)
        put(i, PrStorageDurability_Ordered);
    CHECK(readText(held, "k") == valueOf(1, 100));
    prStorageSnapshotRelease(held);
    // Once it is released, ordered commits that rewrite one record reuse the pages that the ones before wrote, so the
    // file does not grow with them, as it would if their pages waited for durable commits.
    for (uint32_t i = 200; i < 1000; ++i)
        put(i, PrStorageDurability_Ordered);
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    CHECK(report.filePages < 64);
    // After a durable commit, the young pages before it wait as any freed pages do, and the database stays whole.
    put(1000, PrStorageDurability_Durable);
    for (uint32_t i = 1001; i < 1100; ++i)
        put(i, i % 10 == 0 ? PrStorageDurability_Durable : PrStorageDurability_Ordered);
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    CHECK(report.filePages < 64);
    CHECK(readLatest(database, "k") == valueOf(1099, 100));
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: ordered commits become durable once the pages they wrote are many") {
    String directory = emptyDirectory("ordered-written");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    // Records added write pages that the newest root reaches, and free few.
    uint64_t durable = 0;
    for (uint32_t i = 0; i < 8000 && durable == 0; ++i) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf(format("key{:05}", i).view()), bytesOf(valueOf(i, 1800).view()));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        PrStorageSnapshot* snapshot = snapshotOf(database);
        durable = prStorageSnapshotDurableCommit(snapshot);
        prStorageSnapshotRelease(snapshot);
    }
    CHECK(durable != 0);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: the last database to close makes its ordered commits durable, and no other does") {
    String directory = emptyDirectory("close-settles");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    auto settled = [&](PrStorageDatabase* opened) {
        PrStorageSnapshot* snapshot = snapshotOf(opened);
        bool whole = prStorageSnapshotDurableCommit(snapshot) == prStorageSnapshotCommit(snapshot);
        prStorageSnapshotRelease(snapshot);
        return whole;
    };
    // Another database open on the directory keeps the commit ordered as this one closes.
    PrStorageDatabase* other = openAt(directory);
    prStorageDatabaseClose(database);
    CHECK_FALSE(settled(other));
    // The last to close makes it durable, as the same commit.
    PrStorageSnapshot* before = snapshotOf(other);
    uint64_t commit = prStorageSnapshotCommit(before);
    prStorageSnapshotRelease(before);
    prStorageDatabaseClose(other);
    database = openAt(directory);
    CHECK(settled(database));
    PrStorageSnapshot* after = snapshotOf(database);
    CHECK(prStorageSnapshotCommit(after) == commit);
    prStorageSnapshotRelease(after);
    CHECK(readLatest(database, "a") == "1");
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: a power loss that keeps ordered roots without their pages opens at the newest root whose "
        "pages it kept, which commits go on from") {
    // The ordered commits' writes are each one's pages and then its root, with no barrier among them, so a power loss
    // may keep any of them. These cases keep both roots, and the pages of none, or of the first commit only.
    bool firstPages = false;
    SUBCASE("the pages of neither") {}
    SUBCASE("the pages of the first") {
        firstPages = true;
    }
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    auto put = [&](PrStringView key, PrStringView value, PrStorageDurability durability) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf(key), bytesOf(value));
        prStorageBatchSetDurability(batch, durability);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    };
    put("a", "1", PrStorageDurability_Durable);
    put("b", "2", PrStorageDurability_Ordered);
    put("c", "3", PrStorageDurability_Ordered);
    // The power goes as the database closes, before the close makes the commits durable.
    disk.failAfter = 1;
    disk.lossOnFail = true;
    prStorageDatabaseClose(database);
    REQUIRE(disk.failed);
    // The loss keeps what was flushed, the two ordered roots, and the first commit's pages if the case keeps them.
    SimulatedFile* data = simulatedDiskFile(&disk, "/db/data");
    REQUIRE(data != nullptr);
    Array<uint8_t> kept = data->durable;
    uint32_t roots = 0;
    for (const SimulatedWrite& write : data->pending) {
        bool root = write.offset < 4 * 4096;
        if (write.resize || (!root && (roots > 0 || !firstPages)))
            continue;
        roots += root ? 1 : 0;
        if (kept.count() < write.offset + write.bytes.count())
            kept.resize(uint32_t(write.offset + write.bytes.count()));
        prMemCopy(kept.data() + write.offset, write.bytes.data(), write.bytes.count());
    }
    REQUIRE(roots == 2);
    const uint32_t* index = disk.lost.get("/db/data");
    REQUIRE(index != nullptr);
    disk.lostFiles[*index].current = kept;
    disk.lostFiles[*index].durable = kept;
    disk.lostFiles[*index].pending.clear();
    simulatedDiskRestoreLoss(&disk);
    // The database opens at the newest root whose pages are whole, not as damaged.
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    CHECK(readLatest(database, "a") == "1");
    CHECK(readLatest(database, "b") == (firstPages ? "2" : "<none>"));
    CHECK(readLatest(database, "c") == "<none>");
    checkVerifies(database);
    // Commits go on from there, and the next opening finds them.
    put("d", "4", PrStorageDurability_Ordered);
    prStorageDatabaseClose(database);
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    CHECK(readLatest(database, "c") == "<none>");
    CHECK(readLatest(database, "d") == "4");
    checkVerifies(database);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: an update commits writes that depend on what it read") {
    String directory = emptyDirectory("update");
    PrStorageDatabase* one = openAt(directory);
    PrStorageDatabase* two = openAt(directory);
    Counter counter{};
    for (uint32_t i = 0; i < 50; ++i)
        REQUIRE(prStorageDatabaseUpdate(i % 2 == 0 ? one : two, increment, &counter) == PrStatus_Ok);
    PrStorageSnapshot* snapshot = snapshotOf(one);
    PrByteView value{};
    REQUIRE(prStorageSnapshotRead(snapshot, bytesOf("n"), &value) == PrStatus_Ok);
    CHECK(prMemReadLeU64(value.data) == 50);
    prStorageSnapshotRelease(snapshot);
    prStorageDatabaseClose(one);
    prStorageDatabaseClose(two);
}

TEST_CASE("storage database: a database of another format is not opened, wherever that format keeps its checksum") {
    // Another format's roots, in every slot, either checksummed where this format would, or where that format does,
    // which this format cannot check.
    bool checksummedHere = false;
    SUBCASE("checksummed where this format would") {
        checksummedHere = true;
    }
    SUBCASE("checksummed elsewhere") {}
    String directory = emptyDirectory(checksummedHere ? "format-here" : "format-elsewhere");
    prStorageDatabaseClose(openAt(directory));
    writeFormat(format("{}/data", directory), 3, checksummedHere);
    PrStorageDatabase* database = nullptr;
    CHECK(prStorageDatabaseOpen(systemFiles(), directory, nullptr, &database) == PrStatus_NotSupported);
    CHECK(database == nullptr);
}

TEST_CASE("storage database: a root of another format beside whole roots of this one is damage") {
    String directory = emptyDirectory("format-damage");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
    PrFileHandle* file = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), format("{}/data", directory), PrFileAccess_Write, &file) == PrStatus_Ok);
    // The ordered slots' roots read as another format's, as a changed byte of the format would leave them.
    uint8_t page[4096];
    for (uint64_t slot = 2; slot < 4; ++slot) {
        size_t read = 0;
        REQUIRE(prFileHandleRead(file, slot * sizeof page, page, sizeof page, &read));
        prMemWriteLeU32(page + 8, 3);
        prMemWriteLeU32(page + kTestSecondRoot + 8, 3);
        REQUIRE(prFileHandleWrite(file, slot * sizeof page, PrByteView{page, sizeof page}));
    }
    prFileHandleClose(file);
    // It is not the database of another format, but one whose slots are damaged, which a repair restores.
    database = nullptr;
    CHECK(prStorageDatabaseOpen(systemFiles(), directory, nullptr, &database) == PrStatus_InvalidData);
    Lost lost;
    REQUIRE(prStorageDatabaseRepair(systemFiles(), directory, nullptr, noteLost, nullptr, &lost, nullptr) ==
        PrStatus_Ok);
    CHECK(lost.ranges.isEmpty());
    database = openAt(directory);
    CHECK(readLatest(database, "a") == "1");
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: damage to the newest durable root is reported, and a repair goes back to the one before, "
        "from which commits go on") {
    // The damage changes a byte of the root, or reads back as zeros, as a sector that a disk lost reads, which a power
    // loss never leaves where a root was once written.
    bool zeroed = false;
    SUBCASE("a byte changes") {}
    SUBCASE("the sector reads as zeros") {
        zeroed = true;
    }
    String directory = emptyDirectory(zeroed ? "root-zeroed" : "root-damage");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    auto put = [&](PrStringView key, PrStringView value, PrStorageDurability durability) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf(key), bytesOf(value));
        prStorageBatchSetDurability(batch, durability);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    };
    // The second durable commit replaces the first's record, freeing its pages, and ordered commits follow it.
    put("a", "1", PrStorageDurability_Durable);
    put("a", "2", PrStorageDurability_Durable);
    put("c", "3", PrStorageDurability_Ordered);
    put("d", "4", PrStorageDurability_Ordered);
    // The database is not the last to close, so its ordered commits stay ordered, as a process that is killed leaves
    // them.
    PrStorageDatabase* holder = openAt(directory);
    prStorageDatabaseClose(database);
    // The newest durable root, in the first slot, goes bad: both of its copies.
    damageRoot(format("{}/data", directory), 0, zeroed);
    prStorageDatabaseClose(holder);
    // A root that is neither whole nor nothing is damaged, as no power loss leaves one: it may have held the latest
    // commit, so the database does not open at an older one as if it were.
    database = nullptr;
    CHECK(prStorageDatabaseOpen(systemFiles(), directory, nullptr, &database) == PrStatus_InvalidData);
    CHECK(database == nullptr);
    // A repair copies the first durable commit, whose pages the commits after it left as they were, and says that the
    // commits after it are lost.
    Lost lost;
    bool older = false;
    REQUIRE(prStorageDatabaseRepair(systemFiles(), directory, nullptr, noteLost, nullptr, &lost, &older) ==
        PrStatus_Ok);
    CHECK(older);
    CHECK(lost.ranges.isEmpty());
    database = openAt(directory);
    CHECK(readLatest(database, "a") == "1");
    CHECK(readLatest(database, "c") == "<none>");
    // Commits go on from there, ordered and durable.
    put("e", "5", PrStorageDurability_Ordered);
    CHECK(readLatest(database, "e") == "5");
    put("f", "6", PrStorageDurability_Ordered);
    CHECK(readLatest(database, "f") == "6");
    put("g", "7", PrStorageDurability_Durable);
    CHECK(readLatest(database, "g") == "7");
    CHECK(readLatest(database, "a") == "1");
    CHECK(readLatest(database, "d") == "<none>");
    prStorageDatabaseClose(database);
    database = openAt(directory);
    CHECK(readLatest(database, "e") == "5");
    CHECK(readLatest(database, "g") == "7");
    CHECK(readLatest(database, "c") == "<none>");
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: a database whose newest durable root the disk lost after the commit returned is damaged, "
        "and a repair goes back to the one before, from which the ordered roots that followed the one lost never return") {
    String directory = emptyDirectory("left-history");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    auto put = [&](PrStringView key, PrStringView value, PrStorageDurability durability) {
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf(key), bytesOf(value));
        prStorageBatchSetDurability(batch, durability);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    };
    constexpr size_t kSlotBytes = 4096;
    auto readSlots = [&](uint8_t* out) {
        PrFileHandle* file = nullptr;
        REQUIRE(prFileHandleOpen(systemFiles(), format("{}/data", directory), PrFileAccess_Read, &file) == PrStatus_Ok);
        size_t read = 0;
        REQUIRE(prFileHandleRead(file, 0, out, 4 * kSlotBytes, &read));
        REQUIRE(read == 4 * kSlotBytes);
        prFileHandleClose(file);
    };
    put("a", "1", PrStorageDurability_Durable);
    prStorageDatabaseClose(database);
    Array<uint8_t> before(4 * kSlotBytes);
    readSlots(before.data());
    // A second durable commit, and ordered commits that follow it.
    database = openAt(directory);
    put("b", "2", PrStorageDurability_Durable);
    put("c", "3", PrStorageDurability_Ordered);
    put("d", "4", PrStorageDurability_Ordered);
    // The database is not the last to close, so its ordered commits stay ordered, as a process that is killed leaves
    // them.
    PrStorageDatabase* holder = openAt(directory);
    prStorageDatabaseClose(database);
    // The disk loses the second durable commit's root, its slot holding again the whole root that it held before. The
    // ordered roots after it, which name it, show that it was flushed.
    Array<uint8_t> after(4 * kSlotBytes);
    readSlots(after.data());
    uint32_t written = 2;
    for (uint32_t slot = 0; slot < 2; ++slot) {
        if (!prMemEquals(before.data() + slot * kSlotBytes, after.data() + slot * kSlotBytes, kSlotBytes))
            written = slot;
    }
    REQUIRE(written < 2);
    PrFileHandle* file = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), format("{}/data", directory), PrFileAccess_Write, &file) == PrStatus_Ok);
    PrByteView slotBefore{before.data() + written * kSlotBytes, kSlotBytes};
    REQUIRE(prFileHandleWrite(file, written * kSlotBytes, slotBefore));
    prFileHandleClose(file);
    prStorageDatabaseClose(holder);
    // The database does not open at the first as if it were the latest.
    database = nullptr;
    CHECK(prStorageDatabaseOpen(systemFiles(), directory, nullptr, &database) == PrStatus_InvalidData);
    CHECK(database == nullptr);
    // A repair goes back to it, and says so.
    Lost lost;
    bool older = false;
    REQUIRE(prStorageDatabaseRepair(systemFiles(), directory, nullptr, noteLost, nullptr, &lost, &older) ==
        PrStatus_Ok);
    CHECK(older);
    database = openAt(directory);
    CHECK(readLatest(database, "a") == "1");
    CHECK(readLatest(database, "b") == "<none>");
    CHECK(readLatest(database, "d") == "<none>");
    // Commits go on from there, and neither the next nor any after it, open or opened again, reads an ordered root that
    // followed the root gone: a durable commit is numbered past every root, so that none of those names it.
    put("e", "5", PrStorageDurability_Durable);
    CHECK(readLatest(database, "e") == "5");
    CHECK(readLatest(database, "d") == "<none>");
    put("f", "6", PrStorageDurability_Ordered);
    prStorageDatabaseClose(database);
    database = openAt(directory);
    CHECK(readLatest(database, "e") == "5");
    CHECK(readLatest(database, "f") == "6");
    CHECK(readLatest(database, "c") == "<none>");
    CHECK(readLatest(database, "d") == "<none>");
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: an open database whose newest root is damaged reports it to commits, and its snapshots "
        "read the newest commit, which the shared memory holds") {
    String directory = emptyDirectory("root-damage-open");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    for (uint32_t i = 1; i <= 2; ++i) {
        prStorageBatchClear(batch);
        String value = format("{}", i);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf(value.view()));
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    }
    CHECK(readLatest(database, "a") == "2");
    // The newest root, in the first slot, goes bad while the database is open: both of its copies.
    damageRoot(format("{}/data", directory), 0, false);
    // A snapshot reads the newest commit, as the damaged root held it, and a commit, which reads the roots, reports the
    // damage: neither reads the commit before as if it were the latest.
    CHECK(readLatest(database, "a") == "2");
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("b"), bytesOf("3"));
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_InvalidData);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: any root slot that reads as nothing is damage, whichever commit it held") {
    // Zeroes the sectors of both roots of slot `slot` of the database at `directory`, as a disk that lost them reads.
    auto lose = [](const String& directory, uint32_t slot) { damageRoot(format("{}/data", directory), slot, true); };
    // Commits `count` puts of "a", the first durable and the rest ordered, to a new database, and returns its
    // directory.
    auto made = [](const char* name, uint32_t count) {
        String directory = emptyDirectory(name);
        PrStorageDatabase* database = openAt(directory);
        PrStorageBatch* batch = prStorageBatchCreate();
        for (uint32_t i = 1; i <= count; ++i) {
            prStorageBatchClear(batch);
            String value = format("{}", i);
            prStorageBatchPut(batch, bytesOf("a"), bytesOf(value.view()));
            prStorageBatchSetDurability(batch, i == 1 ? PrStorageDurability_Durable : PrStorageDurability_Ordered);
            REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        }
        prStorageBatchDestroy(batch);
        prStorageDatabaseClose(database);
        return directory;
    };
    PrStorageDatabase* database = nullptr;
    // The only durable commit goes to the second durable slot, while the first holds the creation's: losing it does not
    // open the database empty.
    String durable = made("root-lost-durable", 1);
    lose(durable, 1);
    CHECK(prStorageDatabaseOpen(systemFiles(), durable, nullptr, &database) == PrStatus_InvalidData);
    // Ordered commits go to the third slot and then the fourth: losing the fourth does not open at the third.
    String ordered = made("root-lost-ordered", 3);
    lose(ordered, 3);
    CHECK(prStorageDatabaseOpen(systemFiles(), ordered, nullptr, &database) == PrStatus_InvalidData);
    // A slot that no commit wrote yet still holds the root that creation wrote there: the database opens.
    String fresh = made("root-unused", 1);
    database = openAt(fresh);
    CHECK(readLatest(database, "a") == "1");
    prStorageDatabaseClose(database);
    lose(fresh, 2);
    CHECK(prStorageDatabaseOpen(systemFiles(), fresh, nullptr, &database) == PrStatus_InvalidData);
    CHECK(database == nullptr);
}

TEST_CASE("storage database: a database whose newest root another handle wrote, and which is damaged, reads the newest "
        "commit that the shared memory holds, and reports the damage to its commits") {
    String directory = emptyDirectory("root-damage-other");
    PrStorageDatabase* writer = openAt(directory);
    PrStorageDatabase* reader = openAt(directory);
    CHECK(readLatest(reader, "a") == "<none>");
    PrStorageBatch* batch = prStorageBatchCreate();
    for (uint32_t i = 1; i <= 2; ++i) {
        prStorageBatchClear(batch);
        String value = format("{}", i);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf(value.view()));
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(writer, batch) == PrStatus_Ok);
    }
    // The root of the second commit, in the first slot, goes bad before the reader sees it: both of its copies.
    damageRoot(format("{}/data", directory), 0, false);
    CHECK(readLatest(reader, "a") == "2");
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("b"), bytesOf("3"));
    CHECK(prStorageDatabaseCommit(reader, batch) == PrStatus_InvalidData);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(reader);
    prStorageDatabaseClose(writer);
}

TEST_CASE("storage database: damage is reported where it is met, never repaired, and salvage copies the rest") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    for (uint32_t i = 0; i < 2000; ++i)
        prStorageBatchPut(batch, bytesOf(format("key{:05}", i).view()), bytesOf(format("value{:05}", i).view()));
    String large = valueOf(9, 50000);
    prStorageBatchPut(batch, bytesOf("large"), bytesOf(large.view()));
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    prStorageDatabaseClose(database);

    // A leaf of small records, and the bytes of a large value.
    damage(&disk, "value01000");
    damage(&disk, PrStringView{large.view().data + 20000, 32});
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    PrStorageSnapshot* snapshot = snapshotOf(database);
    CHECK(readText(snapshot, "key01000") == "<InvalidData>");
    CHECK(readText(snapshot, "large") == "<InvalidData>");
    CHECK(readText(snapshot, "key00000") == "value00000");
    CHECK(readText(snapshot, "key01999") == "value01999");
    // A cursor stops at the damage, and goes on after a seek past it.
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    PrByteView key{};
    PrByteView value{};
    PrStatus status;
    uint32_t before = 0;
    while ((status = prStorageCursorNext(cursor, &key, &value)) == PrStatus_Ok)
        ++before;
    CHECK(status == PrStatus_InvalidData);
    CHECK(prStorageCursorNext(cursor, &key, &value) == PrStatus_InvalidData);
    CHECK(before < 1000);
    prStorageCursorSeek(cursor, bytesOf("key01500"));
    CHECK(prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok);
    prStorageCursorDestroy(cursor);
    prStorageSnapshotRelease(snapshot);

    // Reading changes nothing: the damage is still there.
    CHECK(readLatest(database, "key01000") == "<InvalidData>");
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_InvalidData);
    CHECK(report.damaged == 2);

    // A commit that needs the damaged leaf commits nothing; others go on.
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("key01000"), bytesOf("new"));
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_InvalidData);
    // So does one that removes a range around it, which could not free what the damaged leaf points to: the records
    // around it stay.
    prStorageBatchClear(batch);
    prStorageBatchRemoveRange(batch, bytesOf("key00500"), bytesOf("key01500"));
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_InvalidData);
    CHECK(readLatest(database, "key00600") == "value00600");
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("key00001"), bytesOf("new"));
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    CHECK(readLatest(database, "key00001") == "new");
    prStorageDatabaseClose(database);

    // Salvage copies every record that it can read, and names the ranges that it cannot.
    Lost lost;
    REQUIRE(prStorageDatabaseSalvage(&disk, "/db", "/copy", nullptr, noteLost, &lost, nullptr) == PrStatus_Ok);
    CHECK(lost.ranges.count() == 2);
    CHECK(lost.ranges.contains(String(PrStringView{"[large,large\0)", 14})));
    CHECK(prStorageDatabaseSalvage(&disk, "/db", "/copy", nullptr, noteLost, &lost, nullptr) == PrStatus_NotAllowed);
    REQUIRE(prStorageDatabaseOpen(&disk, "/copy", nullptr, &database) == PrStatus_Ok);
    checkVerifies(database);
    snapshot = snapshotOf(database);
    CHECK(readText(snapshot, "key00001") == "new");
    CHECK(readText(snapshot, "key01000") == "<none>");
    CHECK(readText(snapshot, "large") == "<none>");
    uint32_t kept = 0;
    cursor = prStorageCursorCreate(snapshot);
    while (prStorageCursorNext(cursor, &key, &value) == PrStatus_Ok)
        ++kept;
    prStorageCursorDestroy(cursor);
    // Only the records of the damaged leaf are lost: at most a page of them, of some 25 bytes each.
    CHECK(kept > 2000 - 4096 / 25);
    CHECK(kept < 2000);
    prStorageSnapshotRelease(snapshot);
    prStorageDatabaseClose(database);
    prStorageBatchDestroy(batch);
}

TEST_CASE("storage database: a write that fails part way, at any write of a commit, leaves no damage once reopened") {
    PrStorageBatch* batch = prStorageBatchCreate();
    for (uint32_t pass = 0; pass < 2; ++pass) {
        bool durable = pass == 1;
        uint64_t operations = 0;
        {
            SimulatedDisk disk;
            simulatedDiskInit(&disk, 1);
            PrStorageDatabase* database = nullptr;
            REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
            prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
            REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
            uint64_t before = disk.operations;
            prStorageBatchClear(batch);
            prStorageBatchPut(batch, bytesOf("a"), bytesOf("2"));
            prStorageBatchSetDurability(batch, durable ? PrStorageDurability_Durable : PrStorageDurability_Ordered);
            REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
            operations = disk.operations - before;
            prStorageDatabaseClose(database);
        }
        // A write that fails writes a prefix of its bytes, which may end in either root of a root slot, or between
        // them.
        const uint32_t prefixes[] = {0, 50, 100, 103, 104, 2000, uint32_t(kTestSecondRoot) + 50, 4095};
        for (uint64_t at = 1; at <= operations; ++at) {
            for (uint32_t prefix : prefixes) {
                for (uint32_t forGood = 0; forGood < 2; ++forGood) {
                    CAPTURE(durable);
                    CAPTURE(at);
                    CAPTURE(prefix);
                    CAPTURE(forGood);
                    failPartWay(batch, durable, at, prefix, forGood == 1);
                }
            }
        }
    }
    prStorageBatchDestroy(batch);
}

TEST_CASE("storage database: a disk that fails a commit's pages leaves it as it was; one that fails after ends commits") {
    PrStorageBatch* batch = prStorageBatchCreate();
    // An ordered commit is its pages' writes and the root's write, in that order.
    uint64_t operations = 0;
    {
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        PrStorageDatabase* database = nullptr;
        REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        uint64_t before = disk.operations;
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf("2"));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        operations = disk.operations - before;
        prStorageDatabaseClose(database);
    }
    REQUIRE(operations >= 2);
    for (uint64_t at = 1; at <= operations; ++at) {
        CAPTURE(at);
        SimulatedDisk disk;
        simulatedDiskInit(&disk, 1);
        PrStorageDatabase* database = nullptr;
        REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf("1"));
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        disk.failAfter = at;
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf("2"));
        CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Io);
        disk.failed = false;
        CHECK(readLatest(database, "a") == "1");
        prStorageBatchClear(batch);
        prStorageBatchPut(batch, bytesOf("a"), bytesOf("3"));
        bool pages = at < operations;
        CHECK(prStorageDatabaseCommit(database, batch) == (pages ? PrStatus_Ok : PrStatus_InvalidState));
        CHECK(readLatest(database, "a") == (pages ? "3" : "1"));
        checkVerifies(database);
        prStorageDatabaseClose(database);
        REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
        CHECK(readLatest(database, "a") == (pages ? "3" : "1"));
        CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        CHECK(readLatest(database, "a") == "3");
        checkVerifies(database);
        prStorageDatabaseClose(database);
    }
    prStorageBatchDestroy(batch);
}

TEST_CASE("storage database: a repair puts what can be read in place of a damaged database, once none is open") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    makeDamaged(&disk);
    Lost lost;
    // A database that is open, in this process or another, keeps it from being repaired.
    PrStorageDatabase* open = nullptr;
    REQUIRE(openSimulated(&disk, &open) == PrStatus_Ok);
    CHECK(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, nullptr, &lost, nullptr) == PrStatus_InvalidState);
    CHECK(lost.ranges.isEmpty());
    prStorageDatabaseClose(open);
    CHECK(stateOf(&disk) == "damaged");
    REQUIRE(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, nullptr, &lost, nullptr) == PrStatus_Ok);
    CHECK(lost.ranges.count() == 1);
    CHECK(stateOf(&disk) == "repaired");
    // A repair of a database with nothing damaged loses nothing.
    lost.ranges.clear();
    REQUIRE(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, nullptr, &lost, nullptr) == PrStatus_Ok);
    CHECK(lost.ranges.isEmpty());
    CHECK(stateOf(&disk) == "repaired");
}

TEST_CASE("storage database: a commit that cannot read what it frees fails, rather than leave it unused for good") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    // A large value, whose pages come first, and records written after it, whose pages come after it.
    String large = valueOf(7, 70000);
    prStorageBatchPut(batch, bytesOf("large"), bytesOf(large.view()));
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    uint64_t end = simulatedDiskFile(&disk, "/db/data")->current.count();
    prStorageBatchClear(batch);
    for (uint32_t i = 0; i < 50; ++i)
        prStorageBatchPut(batch, bytesOf(format("key{:05}", i).view()), bytesOf("value"));
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    // The large value's pages cannot be read for now. Its removal finds its record, and cannot read what it frees.
    disk.unreadableFrom = 4 * 4096;
    disk.unreadableTo = end;
    prStorageBatchClear(batch);
    prStorageBatchRemove(batch, bytesOf("large"));
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Io);
    disk.unreadableFrom = 0;
    disk.unreadableTo = 0;
    // Once the disk reads again, the removal frees every page of the value.
    CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    CHECK(readLatest(database, "large") == "<none>");
    checkVerifies(database);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: a disk that cannot be read for now fails a repair and a verify, and loses nothing") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    PrStorageDatabase* database = nullptr;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    PrStorageBatch* batch = prStorageBatchCreate();
    for (uint32_t i = 0; i < 500; ++i)
        prStorageBatchPut(batch, bytesOf(format("key{:05}", i).view()), bytesOf(format("value{:05}", i).view()));
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
    // The disk reads the roots, and nothing past them.
    disk.unreadableFrom = 4 * 4096;
    Lost lost;
    bool older = false;
    CHECK(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, nullptr, &lost, &older) == PrStatus_Io);
    CHECK(lost.ranges.isEmpty());
    // Verify says that the disk cannot be read, not that the database is damaged.
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Io);
    CHECK(report.damaged == 0);
    prStorageDatabaseClose(database);
    // Once the disk reads again, every record is there, and a repair loses none.
    disk.unreadableFrom = 0;
    REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
    CHECK(readLatest(database, "key00001") == "value00001");
    CHECK(readLatest(database, "key00499") == "value00499");
    prStorageDatabaseClose(database);
    REQUIRE(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, nullptr, &lost, &older) == PrStatus_Ok);
    CHECK(lost.ranges.isEmpty());
    CHECK(!older);
}

TEST_CASE("storage database: a repair's own update of its copy takes the database's place with it, or neither does") {
    SimulatedDisk disk;
    simulatedDiskInit(&disk, 1);
    makeDamaged(&disk);
    Lost lost;
    CHECK(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, refuse, &lost, nullptr) == PrStatus_NotAllowed);
    CHECK(stateOf(&disk) == "damaged");
    lost.ranges.clear();
    REQUIRE(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, putMark, &lost, nullptr) == PrStatus_Ok);
    CHECK(lost.ranges.count() == 1);
    CHECK(stateOf(&disk) == "repaired");
    CHECK(markOf(&disk) == "1");
}

TEST_CASE("storage database: a power loss at any moment of a repair leaves the database as it was, or repaired") {
    SimulatedDisk counting;
    simulatedDiskInit(&counting, 0);
    makeDamaged(&counting);
    Lost lost;
    uint64_t before = counting.operations;
    REQUIRE(prStorageDatabaseRepair(&counting, "/db", nullptr, noteLost, putMark, &lost, nullptr) == PrStatus_Ok);
    uint64_t operations = counting.operations - before;
    REQUIRE(operations > 5);
    for (uint64_t at = 1; at <= operations; ++at) {
        CAPTURE(at);
        SimulatedDisk disk;
        simulatedDiskInit(&disk, at);
        makeDamaged(&disk);
        disk.failAfter = at;
        disk.lossOnFail = true;
        CHECK(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, putMark, &lost, nullptr) != PrStatus_Ok);
        REQUIRE(disk.failed);
        simulatedDiskRestoreLoss(&disk);
        // The repair's own update is there exactly when the repair is.
        String state = stateOf(&disk);
        CHECK((state == "damaged" || state == "repaired"));
        CHECK(markOf(&disk) == (state == "repaired" ? "1" : "<none>"));
        // A repair after the loss finishes.
        REQUIRE(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, putMark, &lost, nullptr) == PrStatus_Ok);
        CHECK(stateOf(&disk) == "repaired");
        CHECK(markOf(&disk) == "1");
    }
}

TEST_CASE("storage database: a reset empties a database once none is open, and a power loss leaves it reset or as it was") {
    SimulatedDisk counting;
    simulatedDiskInit(&counting, 0);
    makeDamaged(&counting);
    // A database that is open keeps it from being reset.
    PrStorageDatabase* open = nullptr;
    REQUIRE(openSimulated(&counting, &open) == PrStatus_Ok);
    CHECK(prStorageDatabaseReset(&counting, "/db") == PrStatus_InvalidState);
    prStorageDatabaseClose(open);
    CHECK(stateOf(&counting) == "damaged");
    uint64_t before = counting.operations;
    REQUIRE(prStorageDatabaseReset(&counting, "/db") == PrStatus_Ok);
    uint64_t operations = counting.operations - before;
    // It is empty, whole, and takes commits.
    auto checkEmpty = [](SimulatedDisk* disk) {
        PrStorageDatabase* database = nullptr;
        REQUIRE(openSimulated(disk, &database) == PrStatus_Ok);
        CHECK(contentsOf(database) == "");
        checkVerifies(database);
        PrStorageBatch* batch = prStorageBatchCreate();
        prStorageBatchPut(batch, bytesOf("after"), bytesOf("1"));
        CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        CHECK(readLatest(database, "after") == "1");
        prStorageBatchDestroy(batch);
        prStorageDatabaseClose(database);
    };
    checkEmpty(&counting);
    REQUIRE(operations > 1);
    for (uint64_t at = 1; at <= operations; ++at) {
        CAPTURE(at);
        SimulatedDisk disk;
        simulatedDiskInit(&disk, at);
        makeDamaged(&disk);
        disk.failAfter = at;
        disk.lossOnFail = true;
        CHECK(prStorageDatabaseReset(&disk, "/db") != PrStatus_Ok);
        REQUIRE(disk.failed);
        simulatedDiskRestoreLoss(&disk);
        PrStorageDatabase* database = nullptr;
        REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
        String contents = contentsOf(database);
        prStorageDatabaseClose(database);
        if (contents != "")
            CHECK(stateOf(&disk) == "damaged");
        REQUIRE(prStorageDatabaseReset(&disk, "/db") == PrStatus_Ok);
        checkEmpty(&disk);
    }
}

// The memory that the databases open on `directory` share, mapped for a test to change as a process that died leaves
// it: the bytes of the newest root's two copies, from kTestSharedRoots, and the slots, from kTestSharedSlots.
struct SharedMemory {
    PrFileHandle* file = nullptr;
    uint8_t* bytes = nullptr;

    explicit SharedMemory(const String& directory) {
        REQUIRE(prFileHandleOpen(systemFiles(), format("{}/shared", directory), PrFileAccess_Write, &file) ==
            PrStatus_Ok);
        void* memory = nullptr;
        REQUIRE(prFileHandleMap(file, kTestSharedBytes, &memory) == PrStatus_Ok);
        bytes = static_cast<uint8_t*>(memory);
    }

    ~SharedMemory() {
        prFileHandleUnmap(file, bytes, kTestSharedBytes);
        prFileHandleClose(file);
    }

    static constexpr size_t kTestSharedRoots = 8;
    static constexpr size_t kTestSharedRootsBytes = 2 * 112;
    static constexpr size_t kTestSharedSlots = kTestSharedRoots + kTestSharedRootsBytes;
    static constexpr size_t kTestSharedBytes = 4096;
};

TEST_CASE("storage database: a shared root that a process which died left torn, or older than the data's, is read "
        "again from the roots") {
    bool torn = false;
    SUBCASE("older") {}
    SUBCASE("torn") {
        torn = true;
    }
    String directory = emptyDirectory(torn ? "shared-torn" : "shared-stale");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    prStorageBatchPut(batch, bytesOf("k"), bytesOf("old"));
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    SharedMemory shared(directory);
    uint8_t before[SharedMemory::kTestSharedRootsBytes];
    prMemCopy(before, shared.bytes + SharedMemory::kTestSharedRoots, sizeof before);
    prStorageBatchClear(batch);
    prStorageBatchPut(batch, bytesOf("k"), bytesOf("new"));
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
    // A process that wrote its commit's root and died before sharing it leaves the shared root behind; one that died
    // writing it leaves a copy torn, here both, as two such deaths may.
    if (torn)
        prMemFill(shared.bytes + SharedMemory::kTestSharedRoots, 0x5a, sizeof before);
    else
        prMemCopy(shared.bytes + SharedMemory::kTestSharedRoots, before, sizeof before);
    // A database that has seen the newer commit, and one opened now, both read it.
    CHECK(readLatest(database, "k") == "new");
    if (!torn)
        prMemCopy(shared.bytes + SharedMemory::kTestSharedRoots, before, sizeof before);
    PrStorageDatabase* other = openAt(directory);
    CHECK(readLatest(other, "k") == "new");
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(other);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: the slot of a database that is gone is cleared as another opens, and shared memory of "
        "another layout keeps a database from opening beside one that uses it") {
    String directory = emptyDirectory("shared-slots");
    PrStorageDatabase* database = openAt(directory);
    {
        SharedMemory shared(directory);
        // A slot that a database of a process that died held, with no reader's file that a process holds.
        uint8_t* slot = shared.bytes + SharedMemory::kTestSharedSlots + 16 * 100;
        prMemWriteLeU64(slot, 0x1234);
        prMemWriteLeU64(slot + 8, 1);
        PrStorageDatabase* other = openAt(directory);
        CHECK(prMemReadLeU64(slot) == 0);
        prStorageDatabaseClose(other);
        // Memory that another build laid out otherwise is not this one's to share.
        prMemWriteLeU64(shared.bytes, 0x0102030405060708);
        other = nullptr;
        CHECK(prStorageDatabaseOpen(systemFiles(), directory, nullptr, &other) == PrStatus_NotSupported);
        CHECK(other == nullptr);
    }
    prStorageDatabaseClose(database);
    // Once none is open, the first to open makes the memory anew.
    database = openAt(directory);
    CHECK(readLatest(database, "k") == "<none>");
    prStorageDatabaseClose(database);
}
