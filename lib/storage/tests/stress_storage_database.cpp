// lib/storage's stress test of its database (./dev.sh stress storage): random batches, a power loss or damage at every
// write of a workload, through several handles, and processes that are killed at random for as long as --minutes asks
// (tools/harness/stress.h).

#include "pr/array.h"
#include "pr/atomic.h"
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
#include "tools/harness/harness_clock.h"
#include "tools/harness/harness_files.h"
#include "tools/harness/simulated_disk.h"
#include "tools/harness/stress.h"

#include "tools/harness/test.h"

#if defined(PR_STORAGE_WORKER)
#include "pr/process.h"
#include "pr/process_select.h"
#endif

namespace pr_impl {

using namespace harness;

namespace {

// Adds random writes to `batch`, and applies them to `model`: puts of values of every kind of size, removals, and now
// and then a range.
void randomBatch(PrRandom* random, PrStorageBatch* batch, Model& model, uint32_t keys, uint32_t writes) {
    for (uint32_t i = 0; i < writes; ++i) {
        String key = format("key{:05}", prRandomU32Below(random, keys));
        uint32_t kind = prRandomU32Below(random, 20);
        if (kind < 12) {
            static const uint32_t kSizes[] = {0, 1, 10, 100, 900, 1100, 4096, 5000, 70000, 300000};
            uint32_t size = kSizes[prRandomU32Below(random, kind < 9 ? 5 : 10)];
            String value = valueOf(prRandomU64(random), size);
            prStorageBatchPut(batch, bytesOf(key.view()), bytesOf(value.view()));
            model.records.set(key.view(), value);
        } else if (kind < 19) {
            prStorageBatchRemove(batch, bytesOf(key.view()));
            model.records.erase(key.view());
        } else {
            String end = format("key{:05}", prRandomU32Below(random, keys));
            prStorageBatchRemoveRange(batch, bytesOf(key.view()), bytesOf(end.view()));
            model.removeRange(key.view(), end.view());
        }
    }
}

// A run of commits on the simulated disk: what the database held after each, and which had to be durable.
struct Run {
    Array<String> states;           // the model after each commit, the empty database first
    uint32_t durable;               // the last commit that was asked to be durable and returned Ok
    uint32_t attempted;             // the commits that were begun
    bool ended;                     // an operation failed
};

// Runs a workload of commits with seed `seed` on `disk` until it ends or an operation fails. A second database in the
// same directory holds a snapshot across some commits, as another process's reader would.
Run runWorkload(SimulatedDisk* disk, uint64_t seed, uint32_t commits) {
    Run run{};
    Model model;
    run.states.push(model.describe());
    PrStorageDatabase* database = nullptr;
    PrStorageDatabase* reader = nullptr;
    if (openSimulated(disk, &database) != PrStatus_Ok || openSimulated(disk, &reader) != PrStatus_Ok) {
        prStorageDatabaseClose(database);
        run.ended = true;
        return run;
    }
    PrRandom random{seed};
    PrStorageBatch* batch = prStorageBatchCreate();
    PrStorageSnapshot* held = nullptr;
    String heldContents;
    for (uint32_t i = 0; i < commits && !run.ended; ++i) {
        if (i % 4 == 1 && held == nullptr) {
            if (prStorageDatabaseSnapshot(reader, &held) != PrStatus_Ok) {
                run.ended = true;
                break;
            }
            heldContents = contents(held);
        }
        prStorageBatchClear(batch);
        randomBatch(&random, batch, model, 300, 1 + prRandomU32Below(&random, 60));
        bool durable = prRandomU32Below(&random, 3) == 0;
        if (durable)
            prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        ++run.attempted;
        PrStatus status = prStorageDatabaseCommit(database, batch);
        if (status != PrStatus_Ok) {
            REQUIRE(status == PrStatus_Io);
            run.ended = true;
            break;
        }
        run.states.push(model.describe());
        if (durable)
            run.durable = run.attempted;
        if (held != nullptr && i % 4 == 3) {
            CHECK(contents(held) == heldContents);
            prStorageSnapshotRelease(held);
            held = nullptr;
        }
    }
    prStorageSnapshotRelease(held);
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(reader);
    prStorageDatabaseClose(database);
    return run;
}

// Returns every record line (describeRecord) of any of `states`.
Map<String, bool> linesOf(const Array<String>& states) {
    Map<String, bool> lines;
    for (const String& state : states) {
        PrStringView rest = state.view();
        while (rest.size != 0) {
            size_t end = prStringFindByte(rest, '\n');
            lines.set(prStringSlice(rest, 0, end + 1), true);
            rest = prStringFrom(rest, end + 1);
        }
    }
    return lines;
}

// Returns true if each record line of `found`, up to a status that ended its walk, is one of `lines`: what it read is
// what some commit wrote, and no damage read as another value.
bool readsOnly(PrStringView found, const Map<String, bool>& lines) {
    while (found.size != 0 && found.data[0] != '<') {
        size_t end = prStringFindByte(found, '\n');
        if (end == found.size || lines.get(prStringSlice(found, 0, end + 1)) == nullptr)
            return false;
        found = prStringFrom(found, end + 1);
    }
    return true;
}

// Damages the simulated database's data file as `random` chooses: a byte that changes, or a sector that reads as zeros,
// in a root slot as often as anywhere else. Damage to a root slot reaches one of its two roots, or both.
void damageAnywhere(SimulatedDisk* disk, PrRandom* random) {
    SimulatedFile* file = simulatedDiskFile(disk, "/db/data");
    REQUIRE(file != nullptr);
    uint64_t size = file->current.count();
    REQUIRE(size >= 4 * 4096);
    uint64_t at = prRandomU64(random) % size;
    bool root = prRandomU32Below(random, 2) == 0;
    if (root)
        at = uint64_t(prRandomU32Below(random, 4)) * 4096 + prRandomU32Below(random, 64);
    bool zeroed = prRandomU32Below(random, 2) == 0;
    uint8_t change = uint8_t(1 + prRandomU32Below(random, 255));
    uint32_t copies = root ? 1 + prRandomU32Below(random, 2) : 1;
    for (uint32_t copy = 0; copy < copies; ++copy) {
        uint64_t each = at + copy * kTestSecondRoot;
        if (!zeroed) {
            file->current[uint32_t(each)] ^= change;
        } else {
            uint64_t sector = each / 512 * 512;
            for (uint64_t i = sector; i < sector + 512 && i < size; ++i)
                file->current[uint32_t(i)] = 0;
        }
    }
    file->durable = file->current;
}

// An update that adds one to the count at "n", and the writes of a random batch, which it applies to its model once it
// runs, as the update's commit does.
struct Counted {
    Model* model;
    PrRandom* random;
    bool durable;
};

PrStatus countAndWrite(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    Counted& counted = *static_cast<Counted*>(context);
    PrByteView value{};
    PrStatus status = prStorageSnapshotRead(snapshot, bytesOf("n"), &value);
    if (status != PrStatus_Ok && status != PrStatus_NotFound)
        return status;
    uint64_t n = status == PrStatus_Ok ? prMemReadLeU64(value.data) : 0;
    uint8_t bytes[8];
    prMemWriteLeU64(bytes, n + 1);
    randomBatch(counted.random, batch, *counted.model, 300, 1 + prRandomU32Below(counted.random, 20));
    prStorageBatchPut(batch, bytesOf("n"), PrByteView{bytes, 8});
    counted.model->records.set("n", String(prStringFromBytes(PrByteView{bytes, 8})));
    if (counted.durable)
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    return PrStatus_Ok;
}

// Runs a workload of commits with seed `seed` on `disk` through several handles on one directory, as processes that
// share a database would, until it ends or an operation fails: each commit, a batch or an update that reads what the
// others committed, goes through a handle chosen at random, and a snapshot of any handle then holds what the model
// holds. A snapshot that a handle holds across others' commits does not change.
Run runHandles(SimulatedDisk* disk, uint64_t seed, uint32_t commits) {
    constexpr uint32_t kHandles = 3;
    Run run{};
    Model model;
    run.states.push(model.describe());
    PrStorageDatabase* handles[kHandles]{};
    for (PrStorageDatabase*& handle : handles) {
        if (openSimulated(disk, &handle) != PrStatus_Ok) {
            run.ended = true;
            break;
        }
    }
    PrRandom random{seed};
    PrStorageBatch* batch = prStorageBatchCreate();
    PrStorageSnapshot* held = nullptr;
    String heldContents;
    for (uint32_t i = 0; i < commits && !run.ended; ++i) {
        PrStorageDatabase* handle = handles[prRandomU32Below(&random, kHandles)];
        if (held == nullptr && prRandomU32Below(&random, 4) == 0) {
            if (prStorageDatabaseSnapshot(handles[prRandomU32Below(&random, kHandles)], &held) != PrStatus_Ok) {
                run.ended = true;
                break;
            }
            heldContents = contents(held);
        }
        bool durable = prRandomU32Below(&random, 3) == 0;
        // The model changes only once the commit returns Ok: one that fails may or may not have reached the disk, which
        // the states before and after it both allow for.
        Model next = model;
        PrStatus status = PrStatus_Ok;
        ++run.attempted;
        if (prRandomU32Below(&random, 2) == 0) {
            Counted counted{.model = &next, .random = &random, .durable = durable};
            status = prStorageDatabaseUpdate(handle, countAndWrite, &counted);
        } else {
            prStorageBatchClear(batch);
            randomBatch(&random, batch, next, 300, 1 + prRandomU32Below(&random, 40));
            if (durable)
                prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
            status = prStorageDatabaseCommit(handle, batch);
        }
        if (status != PrStatus_Ok) {
            REQUIRE(status == PrStatus_Io);
            run.ended = true;
            break;
        }
        model = next;
        run.states.push(model.describe());
        if (durable)
            run.durable = run.attempted;
        // Every handle sees the latest commit, whichever made it.
        PrStorageSnapshot* snapshot = nullptr;
        if (prStorageDatabaseSnapshot(handles[prRandomU32Below(&random, kHandles)], &snapshot) != PrStatus_Ok) {
            run.ended = true;
            break;
        }
        CHECK(contents(snapshot) == run.states.last());
        prStorageSnapshotRelease(snapshot);
        if (held != nullptr && prRandomU32Below(&random, 3) == 0) {
            CHECK(contents(held) == heldContents);
            prStorageSnapshotRelease(held);
            held = nullptr;
        }
    }
    prStorageSnapshotRelease(held);
    prStorageBatchDestroy(batch);
    for (PrStorageDatabase* handle : handles)
        prStorageDatabaseClose(handle);
    return run;
}

// A run of large commits that free pages enough that ordered commits become durable on their own, and then give the
// file pages back as it shrinks: the model after each commit, the empty database first, each commit's number, the
// operations of the disk at the end of each, and the last that a snapshot read as durable.
struct LargeRun {
    Array<String> states;
    Array<uint64_t> commits;
    Array<uint64_t> ends;
    uint32_t durable;               // the last commit, by index in `states`, that a snapshot read as durable
    uint32_t attempted;
    uint32_t promoted;              // the ordered commits that a snapshot read as durable as they ended
    uint64_t largest;               // the largest size of the data file, and its size at the end
    uint64_t last;
};

// Returns the large value of `seed`, of 1 MiB, which each run of runLarge writes the same.
const String& largeValue(uint64_t seed) {
    static Map<uint64_t, String> values;
    if (const String* found = values.get(seed))
        return *found;
    values.set(seed, valueOf(seed, 1u << 20));
    return *values.get(seed);
}

LargeRun runLarge(SimulatedDisk* disk) {
    LargeRun run{};
    Model model;
    run.states.push(model.describe());
    run.commits.push(0);
    run.ends.push(disk->operations);
    PrStorageDatabase* database = nullptr;
    if (openSimulated(disk, &database) != PrStatus_Ok)
        return run;
    PrStorageBatch* batch = prStorageBatchCreate();
    // Commits what `fill` puts in the batch, as `durability` says. Returns false if the commit fails.
    auto commit = [&](PrStorageDurability durability, auto&& fill) {
        prStorageBatchClear(batch);
        fill();
        prStorageBatchSetDurability(batch, durability);
        ++run.attempted;
        if (prStorageDatabaseCommit(database, batch) != PrStatus_Ok)
            return false;
        run.states.push(model.describe());
        // What the process sees once the power failed is nothing that it could act on.
        PrStorageSnapshot* snapshot = nullptr;
        if (disk->failed || prStorageDatabaseSnapshot(database, &snapshot) != PrStatus_Ok)
            return false;
        uint64_t number = prStorageSnapshotCommit(snapshot);
        uint64_t durable = prStorageSnapshotDurableCommit(snapshot);
        prStorageSnapshotRelease(snapshot);
        run.commits.push(number);
        run.ends.push(disk->operations);
        for (uint32_t i = 0; i < run.commits.count(); ++i) {
            if (run.commits[i] <= durable)
                run.durable = i;
        }
        if (durability == PrStorageDurability_Ordered && durable == number)
            ++run.promoted;
        SimulatedFile* file = simulatedDiskFile(disk, "/db/data");
        uint64_t size = file != nullptr ? file->current.count() : 0;
        run.largest = size > run.largest ? size : run.largest;
        run.last = size;
        return true;
    };
    auto put = [&](PrStringView key, const String& value) {
        prStorageBatchPut(batch, bytesOf(key), bytesOf(value.view()));
        model.records.set(key, value);
    };
    constexpr uint32_t kLarge = 10;
    bool going = commit(PrStorageDurability_Durable, [&] {
        for (uint32_t i = 0; i < kLarge; ++i)
            put(format("big{}", i).view(), largeValue(1 + i));
    });
    // Each overwrite frees the pages of a value that a durable commit wrote, which become reusable only once a commit
    // is durable.
    for (uint32_t i = 0; i < kLarge && going; ++i) {
        going = commit(PrStorageDurability_Ordered, [&] {
            put(format("big{}", i).view(), largeValue(1 + kLarge + i));
            put(format("small{}", i).view(), valueOf(100 + i, 100));
        });
    }
    // The values go, and the pages at the end of the file become reusable, which the file gives back.
    if (going) {
        going = commit(PrStorageDurability_Durable, [&] {
            for (uint32_t i = 0; i < kLarge; ++i) {
                String key = format("big{}", i);
                prStorageBatchRemove(batch, bytesOf(key.view()));
                model.records.erase(key);
            }
        });
    }
    for (uint32_t i = 0; i < 4 && going; ++i)
        going = commit(PrStorageDurability_Durable, [&] { put(format("after{}", i).view(), valueOf(200 + i, 100)); });
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
    return run;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("storage database: matches a model through random batches, across reopening") {
    String directory = emptyDirectory("model");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    Model model;
    PrRandom random{11};
    for (uint32_t round = 0; round < 60; ++round) {
        CAPTURE(round);
        prStorageBatchClear(batch);
        randomBatch(&random, batch, model, 2000, 1 + prRandomU32Below(&random, 300));
        if (prRandomU32Below(&random, 3) == 0)
            prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        if (round % 10 == 9) {
            prStorageDatabaseClose(database);
            database = openAt(directory);
            checkVerifies(database);
        }
        REQUIRE(contentsOf(database) == model.describe());
    }
    prStorageBatchDestroy(batch);
    prStorageDatabaseClose(database);
}

TEST_CASE("storage database: freed space merges, is reused from the file's start, and goes back to the disk") {
    String directory = emptyDirectory("churn");
    PrStorageDatabase* database = openAt(directory);
    PrStorageBatch* batch = prStorageBatchCreate();
    PrRandom random{11};
    const uint32_t kKeys = 400;
    const uint32_t kLargest = 100000;
    Array<uint8_t> bytes;
    bytes.resize(kLargest);
    for (uint32_t i = 0; i < kLargest; ++i)
        bytes[i] = uint8_t(i * 7);
    // Values of mixed sizes, mostly small, that commits replace and remove at random, a few of them durably.
    for (uint32_t round = 0; round < 400; ++round) {
        prStorageBatchClear(batch);
        for (uint32_t j = 0; j < 20; ++j) {
            uint32_t k = prRandomU32Below(&random, kKeys);
            String key = format("k{:04}", k);
            if (prRandomU32Below(&random, 5) == 0) {
                prStorageBatchRemove(batch, bytesOf(key.view()));
                continue;
            }
            uint32_t largest = prRandomU32Below(&random, 4) == 0 ? kLargest : 400;
            uint32_t size = 1 + prRandomU32Below(&random, largest);
            prStorageBatchPut(batch, bytesOf(key.view()), PrByteView{bytes.data(), size});
        }
        if (round % 10 == 9)
            prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
        REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
        if (round % 100 != 99)
            continue;
        // The file stays within a small multiple of what the records take, and its free pages in few runs. Freed pages
        // wait for two durable commits, since the durable root before the newest still reaches them, and they merge
        // only once they are reusable.
        PrStorageVerifyReport report{};
        CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
        CHECK(report.filePages <= 2 * report.pages + 1024);
        CHECK(report.freeRuns <= report.pages / 2);
    }
    // Once every record is gone, commits give the space back.
    prStorageBatchClear(batch);
    prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
    prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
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

TEST_CASE("storage database: a power loss at any write, barrier or flush keeps the commits up to some point") {
    const uint32_t kCommits = 16;
    SimulatedDisk counting;
    simulatedDiskInit(&counting, 0);
    Run whole = runWorkload(&counting, 5, kCommits);
    REQUIRE(!whole.ended);
    uint64_t operations = counting.operations;
    REQUIRE(operations > 50);
    for (uint64_t at = 1; at <= operations; ++at) {
        for (uint64_t seed = 0; seed < 2; ++seed) {
            CAPTURE(at);
            CAPTURE(seed);
            SimulatedDisk disk;
            simulatedDiskInit(&disk, at * 2 + seed);
            disk.failAfter = at;
            disk.lossOnFail = true;
            // A loss in what follows the last commit, such as a snapshot's release, ends nothing.
            Run run = runWorkload(&disk, 5, kCommits);
            REQUIRE(disk.failed);
            simulatedDiskRestoreLoss(&disk);
            PrStorageDatabase* database = nullptr;
            REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
            String found = contentsOf(database);
            // The database holds the state after some commit, no earlier than the last durable one that returned, and
            // no later than the one that was under way. The workload is the same as the whole run's up to the loss.
            int64_t matched = -1;
            for (uint32_t i = run.durable; i <= run.attempted && i < whole.states.count(); ++i)
                if (found == whole.states[i])
                    matched = int64_t(i);
            CHECK(matched >= 0);
            checkVerifies(database);
            // It goes on committing, and reuses space correctly.
            PrStorageBatch* batch = prStorageBatchCreate();
            PrRandom random{at};
            Model model;
            for (uint32_t i = 0; i < 4; ++i) {
                prStorageBatchClear(batch);
                prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
                model.records.clear();
                randomBatch(&random, batch, model, 100, 30);
                prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
                REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
                CHECK(contentsOf(database) == model.describe());
            }
            checkVerifies(database);
            prStorageBatchDestroy(batch);
            prStorageDatabaseClose(database);
        }
    }
}

TEST_CASE("storage database: handles on one directory each see every commit, and a power loss at any write keeps the "
        "commits up to some point") {
    const uint32_t kCommits = 24;
    SimulatedDisk counting;
    simulatedDiskInit(&counting, 0);
    Run whole = runHandles(&counting, 11, kCommits);
    REQUIRE(!whole.ended);
    REQUIRE(whole.attempted == kCommits);
    uint64_t operations = counting.operations;
    for (uint64_t at = 1; at <= operations; ++at) {
        for (uint64_t seed = 0; seed < 2; ++seed) {
            CAPTURE(at);
            CAPTURE(seed);
            SimulatedDisk disk;
            simulatedDiskInit(&disk, at * 2 + seed);
            disk.failAfter = at;
            disk.lossOnFail = true;
            Run run = runHandles(&disk, 11, kCommits);
            REQUIRE(disk.failed);
            simulatedDiskRestoreLoss(&disk);
            // Whichever handle made it, the commit that a loss keeps is one of those that may survive it.
            PrStorageDatabase* database = nullptr;
            REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
            String found = contentsOf(database);
            bool matched = false;
            for (uint32_t i = run.durable; i <= run.attempted && i < whole.states.count(); ++i)
                matched = matched || found == whole.states[i];
            CHECK(matched);
            checkVerifies(database);
            // Handles opened again go on, each seeing the others' commits.
            PrStorageDatabase* other = nullptr;
            REQUIRE(openSimulated(&disk, &other) == PrStatus_Ok);
            PrStorageBatch* batch = prStorageBatchCreate();
            for (uint32_t i = 0; i < 4; ++i) {
                prStorageBatchClear(batch);
                String value = format("{}", i);
                prStorageBatchPut(batch, bytesOf("after"), bytesOf(value.view()));
                prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
                REQUIRE(prStorageDatabaseCommit(i % 2 == 0 ? database : other, batch) == PrStatus_Ok);
                CHECK(readLatest(i % 2 == 0 ? other : database, "after") == value);
            }
            checkVerifies(other);
            prStorageBatchDestroy(batch);
            prStorageDatabaseClose(other);
            prStorageDatabaseClose(database);
        }
    }
}

TEST_CASE("storage database: damage after a power loss at any write never reads as another commit, and a repair keeps "
        "what can be read") {
    const uint32_t kCommits = 12;
    SimulatedDisk counting;
    simulatedDiskInit(&counting, 0);
    Run whole = runWorkload(&counting, 7, kCommits);
    REQUIRE(!whole.ended);
    Map<String, bool> lines = linesOf(whole.states);
    uint64_t operations = counting.operations;
    uint32_t damaged = 0, repairedOlder = 0, repairedLost = 0;
    for (uint64_t at = 1; at <= operations; ++at) {
        for (uint64_t seed = 0; seed < 3; ++seed) {
            CAPTURE(at);
            CAPTURE(seed);
            SimulatedDisk disk;
            simulatedDiskInit(&disk, at * 3 + seed);
            disk.failAfter = at;
            disk.lossOnFail = true;
            Run run = runWorkload(&disk, 7, kCommits);
            REQUIRE(disk.failed);
            simulatedDiskRestoreLoss(&disk);
            if (simulatedDiskFile(&disk, "/db/data") == nullptr ||
                    simulatedDiskFile(&disk, "/db/data")->current.count() < 4 * 4096)
                continue;
            PrRandom random{at * 3 + seed};
            damageAnywhere(&disk, &random);
            // The database opens at a commit that the loss may keep, or says that it is damaged. What it reads is what
            // that commit wrote, up to damage that it reports; read whole, and verified, it is that commit.
            PrStorageDatabase* database = nullptr;
            PrStatus opened = openSimulated(&disk, &database);
            REQUIRE((opened == PrStatus_Ok || opened == PrStatus_InvalidData));
            if (opened == PrStatus_Ok) {
                PrStorageSnapshot* snapshot = nullptr;
                PrStatus taken = prStorageDatabaseSnapshot(database, &snapshot);
                CHECK((taken == PrStatus_Ok || taken == PrStatus_InvalidData));
                if (taken == PrStatus_Ok) {
                    String found = contents(snapshot);
                    prStorageSnapshotRelease(snapshot);
                    CHECK(readsOnly(found.view(), lines));
                    PrStorageVerifyReport report{};
                    PrStatus verified = prStorageDatabaseVerify(database, &report);
                    if (verified == PrStatus_Ok && !prStringContains(found.view(), "<")) {
                        bool matched = false;
                        for (uint32_t i = run.durable; i <= run.attempted && i < whole.states.count(); ++i)
                            matched = matched || found == whole.states[i];
                        CHECK(matched);
                    } else {
                        ++damaged;
                    }
                } else {
                    ++damaged;
                }
                prStorageDatabaseClose(database);
            } else {
                ++damaged;
            }
            // A repair leaves a whole database of what some commit wrote: that commit, if nothing was lost.
            Lost lost;
            bool older = false;
            REQUIRE(prStorageDatabaseRepair(&disk, "/db", nullptr, noteLost, nullptr, &lost, &older) == PrStatus_Ok);
            repairedOlder += older ? 1 : 0;
            repairedLost += lost.ranges.isEmpty() ? 0 : 1;
            REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
            checkVerifies(database);
            String repaired = contentsOf(database);
            CHECK(readsOnly(repaired.view(), lines));
            CHECK(!prStringContains(repaired.view(), "<"));
            if (lost.ranges.isEmpty()) {
                bool matched = false;
                uint32_t first = older ? 0 : run.durable;
                for (uint32_t i = first; i <= run.attempted && i < whole.states.count(); ++i)
                    matched = matched || repaired == whole.states[i];
                CHECK(matched);
            }
            // It goes on committing.
            PrStorageBatch* batch = prStorageBatchCreate();
            PrRandom more{at};
            Model model;
            prStorageBatchRemoveRange(batch, PrByteView{}, PrByteView{});
            randomBatch(&more, batch, model, 100, 30);
            prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
            REQUIRE(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
            CHECK(contentsOf(database) == model.describe());
            checkVerifies(database);
            prStorageBatchDestroy(batch);
            prStorageDatabaseClose(database);
        }
    }
    // The damage reached what each kind of repair mends.
    CHECK(damaged > 0);
    CHECK(repairedOlder > 0);
    CHECK(repairedLost > 0);
}

TEST_CASE("storage database: a power loss as ordered commits become durable on their own, or as the file shrinks, keeps "
        "the commits up to some point") {
    SimulatedDisk counting;
    simulatedDiskInit(&counting, 0);
    LargeRun whole = runLarge(&counting);
    REQUIRE(whole.attempted == whole.states.count() - 1);
    // The workload reaches both: an ordered commit that a snapshot reads as durable, and a file that shrank.
    REQUIRE(whole.promoted != 0);
    REQUIRE(whole.last < whole.largest);
    for (uint64_t at = 1; at <= whole.ends.last(); ++at) {
        for (uint64_t seed = 0; seed < 2; ++seed) {
            CAPTURE(at);
            CAPTURE(seed);
            SimulatedDisk disk;
            simulatedDiskInit(&disk, at * 2 + seed);
            disk.failAfter = at;
            disk.lossOnFail = true;
            LargeRun run = runLarge(&disk);
            REQUIRE(disk.failed);
            simulatedDiskRestoreLoss(&disk);
            PrStorageDatabase* database = nullptr;
            REQUIRE(openSimulated(&disk, &database) == PrStatus_Ok);
            // The database holds the state after some commit, no earlier than the last that a snapshot read as durable
            // before the loss, and no later than the one under way.
            String found = contentsOf(database);
            int64_t matched = -1;
            for (uint32_t i = run.durable; i <= run.attempted && i < whole.states.count(); ++i) {
                if (found == whole.states[i])
                    matched = int64_t(i);
            }
            CHECK(matched >= 0);
            checkVerifies(database);
            // It goes on committing, reusing what the loss freed.
            PrStorageBatch* batch = prStorageBatchCreate();
            prStorageBatchPut(batch, bytesOf("big"), bytesOf(largeValue(99).view()));
            prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
            CHECK(prStorageDatabaseCommit(database, batch) == PrStatus_Ok);
            checkVerifies(database);
            prStorageBatchDestroy(batch);
            prStorageDatabaseClose(database);
        }
    }
}

#if defined(PR_STORAGE_WORKER)

TEST_CASE("storage database: processes that commit at once and are killed at any moment leave it whole") {
    // Workers (storage_worker.cpp) commit at once, checking every commit and snapshot as they go. The first three are
    // killed at random and started again; the last makes all of its commits, and is started again once it has. They go
    // on for at least as long as the run asks (stressMilliseconds).
    String directory = emptyDirectory("processes");
    const uint32_t kWorkers = 4;
    PrProcessLauncher* launcher = prProcessLauncherCreate(PrProcessBackend_Default);
    REQUIRE(launcher != nullptr);
    PrProcess* workers[kWorkers]{};
    uint32_t started = 0;
    auto launch = [&](uint32_t worker) {
        String id = format("{}", worker);
        String count = format("{}", kWorkers);
        String seed = format("{}", ++started);
        PrStringView arguments[] = {directory.view(), id.view(), count.view(), seed.view(), "300"};
        PrProcessDesc desc{
            .program = PR_STORAGE_WORKER,
            .arguments = arguments,
            .argumentCount = 5,
            .streams = PrProcessStreams_Pipes,
            .errors = PrProcessErrors_Inherit,
        };
        REQUIRE(prProcessLaunch(launcher, &desc, &workers[worker]) == PrStatus_Ok);
    };
    for (uint32_t worker = 0; worker < kWorkers; ++worker)
        launch(worker);
    PrRandom random{3};
    uint32_t killed = 0;
    uint32_t finished = 0;
    PrClockTime start = prClockNow(systemClock());
    PrClockTime timed = start + stressMilliseconds();
    PrClockTime deadline = timed + 60000;
    while (killed < 40 || finished < 2 || prClockNow(systemClock()) < timed) {
        REQUIRE(prClockNow(systemClock()) < deadline);
        prThreadSleep(double(5 + prRandomU32Below(&random, 40)));
        // A worker that ended on its own made all of its commits, and every check passed.
        for (uint32_t worker = 0; worker < kWorkers; ++worker) {
            PrProcessState state = prProcessState(workers[worker]);
            if (!state.exited)
                continue;
            CHECK(!state.signaled);
            CHECK(state.code == 0);
            finished += 1;
            prProcessDestroy(workers[worker]);
            launch(worker);
        }
        uint32_t victim = prRandomU32Below(&random, kWorkers - 1);
        prProcessKill(workers[victim]);
        prProcessDestroy(workers[victim]);
        killed += 1;
        launch(victim);
    }
    for (PrProcess* worker : workers)
        prProcessDestroy(worker);
    prProcessLauncherDestroy(launcher);

    // The database is whole, and its count is the sum of the workers'.
    PrStorageDatabase* database = openAt(directory);
    checkVerifies(database);
    PrStorageSnapshot* snapshot = snapshotOf(database);
    PrByteView value{};
    REQUIRE(prStorageSnapshotRead(snapshot, bytesOf("n"), &value) == PrStatus_Ok);
    uint64_t total = prMemReadLeU64(value.data);
    uint64_t sum = 0;
    for (uint32_t worker = 0; worker < kWorkers; ++worker) {
        if (prStorageSnapshotRead(snapshot, bytesOf(format("w{:02}", worker).view()), &value) == PrStatus_Ok)
            sum += prMemReadLeU64(value.data);
    }
    CHECK(total == sum);
    CHECK(total >= 600);
    prStorageSnapshotRelease(snapshot);
    prStorageDatabaseClose(database);
}
#endif
