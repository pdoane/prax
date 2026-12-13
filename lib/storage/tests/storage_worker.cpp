// A process that commits to a database alongside others, which the test of many processes starts and kills at any
// moment (test_storage_database.cpp).
//
// Each commit adds one to the shared count `n` and to the worker's own count `w` and its id, together, and writes a
// value whose bytes follow from its key and the worker's count. Each commit checks, in the snapshot that it builds on,
// that `n` is the sum of the workers' counts, and every few commits that every value is whole. A snapshot held across
// later commits must not change. Meanwhile a second thread takes snapshots on the same handle: each must be whole, as
// the commits' snapshots are, no older than the one before it, and the same when read again later. Exits with 0 once it
// has made its commits, 2 if a check fails, and 3 if the database fails.
//
// Usage: storage_worker <directory> <worker> <workers> <seed> <commits>

#include "pr/array.h"
#include "pr/atomic.h"
#include "pr/file_select.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/print.h"
#include "pr/random.h"
#include "pr/storage_database.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/thread.h"

using namespace pr;

namespace {

// The values that each worker writes, at most, and the largest of them.
constexpr uint32_t kSlots = 20;
constexpr uint32_t kLargest = 300000;

struct Worker {
    uint32_t id;
    uint32_t workers;
    PrRandom random;
    uint32_t commits;
    bool broken;                // a check failed
    Array<uint8_t> value;
};

PrByteView bytesOf(const String& text) {
    return prStringBytes(text.view());
}

String countKey(uint32_t worker) {
    return format("w{:02}", worker);
}

String valueKey(uint32_t worker, uint32_t slot) {
    return format("v{:02}.{:02}", worker, slot);
}

uint8_t valueByte(uint32_t worker, uint64_t count, uint32_t at) {
    return uint8_t(count * 31 + at * 7 + worker);
}

// Returns whether `value`, of `worker`, is its count, little-endian, followed by the bytes that follow from it.
bool valueWhole(PrByteView value, uint32_t worker) {
    if (value.size < 8)
        return false;
    uint64_t count = prMemReadLeU64(value.data);
    for (uint32_t at = 8; at < value.size; ++at)
        if (value.data[at] != valueByte(worker, count, at))
            return false;
    return true;
}

// Reads the count at `key` into `*out`, zero if there is none. Returns the status of the read.
PrStatus readCount(const PrStorageSnapshot* snapshot, const String& key, uint64_t* out) {
    PrByteView value{};
    PrStatus status = prStorageSnapshotRead(snapshot, bytesOf(key), &value);
    *out = status == PrStatus_Ok && value.size == 8 ? prMemReadLeU64(value.data) : 0;
    return status == PrStatus_NotFound ? PrStatus_Ok : status;
}

// Checks the snapshot: that `n` is the sum of the workers' counts, and if `values`, that every value is whole. Sets
// `*total` to `n` and `*own` to the worker's count. Sets `broken` if a check fails, and returns the error of a read.
PrStatus check(Worker& worker, const PrStorageSnapshot* snapshot, bool values, uint64_t* total, uint64_t* own) {
    PrStatus status = readCount(snapshot, String("n"), total);
    uint64_t sum = 0;
    for (uint32_t i = 0; i < worker.workers && status == PrStatus_Ok; ++i) {
        uint64_t count = 0;
        status = readCount(snapshot, countKey(i), &count);
        sum += count;
        if (i == worker.id)
            *own = count;
    }
    if (status != PrStatus_Ok)
        return status;
    if (sum != *total) {
        printError("storage_worker {}: n is {}, but the counts add to {}\n", worker.id, *total, sum);
        worker.broken = true;
    }
    if (!values)
        return PrStatus_Ok;
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    prStorageCursorSeek(cursor, bytesOf(String("v")));
    PrByteView key{};
    PrByteView value{};
    while ((status = prStorageCursorNext(cursor, &key, &value)) == PrStatus_Ok && key.data[0] == 'v') {
        uint32_t owner = uint32_t(key.data[1] - '0') * 10 + uint32_t(key.data[2] - '0');
        if (!valueWhole(value, owner)) {
            printError("storage_worker {}: a value of worker {} is not whole\n", worker.id, owner);
            worker.broken = true;
        }
    }
    prStorageCursorDestroy(cursor);
    return status == PrStatus_NotFound || status == PrStatus_Ok ? PrStatus_Ok : status;
}

PrStatus step(void* PR_NULLABLE context, const PrStorageSnapshot* snapshot, PrStorageBatch* batch) {
    Worker& worker = *static_cast<Worker*>(context);
    uint64_t total = 0;
    uint64_t own = 0;
    PrStatus status = check(worker, snapshot, worker.commits % 10 == 0, &total, &own);
    if (status != PrStatus_Ok || worker.broken)
        return status != PrStatus_Ok ? status : PrStatus_InvalidState;
    uint8_t count[8];
    prMemWriteLeU64(count, total + 1);
    prStorageBatchPut(batch, bytesOf(String("n")), PrByteView{count, 8});
    prMemWriteLeU64(count, own + 1);
    prStorageBatchPut(batch, bytesOf(countKey(worker.id)), PrByteView{count, 8});
    // Mostly small values, and now and then one that takes many pages.
    uint32_t largest = prRandomU32Below(&worker.random, 10) == 0 ? kLargest : 3000;
    uint32_t size = 8 + prRandomU32Below(&worker.random, largest);
    worker.value.resize(size);
    prMemWriteLeU64(worker.value.data(), own + 1);
    for (uint32_t at = 8; at < size; ++at)
        worker.value[at] = valueByte(worker.id, own + 1, at);
    String key = valueKey(worker.id, prRandomU32Below(&worker.random, kSlots));
    prStorageBatchPut(batch, bytesOf(key), PrByteView{worker.value.data(), size});
    if (prRandomU32Below(&worker.random, 8) == 0)
        prStorageBatchRemove(batch, bytesOf(valueKey(worker.id, prRandomU32Below(&worker.random, kSlots))));
    if (prRandomU32Below(&worker.random, 8) == 0)
        prStorageBatchSetDurability(batch, PrStorageDurability_Durable);
    return PrStatus_Ok;
}

// The thread that reads snapshots on the committing thread's handle, until `done`.
struct Reader {
    PrStorageDatabase* database;
    Worker worker;              // its own, for check's report of a failed check
    Atomic<uint32_t> done;
    PrStatus status;
    uint32_t snapshots;
};

void readSnapshots(void* PR_NULLABLE context) {
    Reader& reader = *static_cast<Reader*>(context);
    uint64_t newest = 0;
    PrStorageSnapshot* held = nullptr;
    uint64_t heldTotal = 0;
    while (reader.done.load() == 0 && reader.status == PrStatus_Ok && !reader.worker.broken) {
        PrStorageSnapshot* snapshot = nullptr;
        reader.status = prStorageDatabaseSnapshot(reader.database, &snapshot);
        if (reader.status != PrStatus_Ok)
            break;
        uint64_t total = 0;
        uint64_t own = 0;
        reader.status = check(reader.worker, snapshot, reader.snapshots % 4 == 0, &total, &own);
        if (reader.status == PrStatus_Ok && total < newest) {
            printError("storage_worker {}: a snapshot read n {} after one read {}\n", reader.worker.id, total, newest);
            reader.worker.broken = true;
        }
        newest = total > newest ? total : newest;
        ++reader.snapshots;
        // Every few, the snapshot is held across the commits until the next is held, and must read the same then.
        if (reader.snapshots % 8 == 0) {
            if (held != nullptr && reader.status == PrStatus_Ok) {
                uint64_t again = 0;
                reader.status = check(reader.worker, held, true, &again, &own);
                if (reader.status == PrStatus_Ok && again != heldTotal) {
                    printError("storage_worker {}: a snapshot held by the reader changed\n", reader.worker.id);
                    reader.worker.broken = true;
                }
            }
            prStorageSnapshotRelease(held);
            held = snapshot;
            heldTotal = total;
        } else {
            prStorageSnapshotRelease(snapshot);
        }
    }
    prStorageSnapshotRelease(held);
}

} // namespace

int main(int argc, char** argv) {
    if (argc != 6) {
        printError("usage: storage_worker <directory> <worker> <workers> <seed> <commits>\n");
        return 3;
    }
    uint64_t numbers[4] = {};
    for (uint32_t i = 0; i < 4; ++i) {
        PrStringView text(argv[2 + i]);
        if (!prU64Parse(text.data, text.size, &numbers[i], 10)) {
            printError("storage_worker: {} is not a number\n", text);
            return 3;
        }
    }
    Worker worker{};
    worker.id = uint32_t(numbers[0]);
    worker.workers = uint32_t(numbers[1]);
    worker.random.state = numbers[2];
    uint64_t commits = numbers[3];
    PrFileSystem* fs = prFileSystemCreate(PrFileBackend_Default);
    if (fs == nullptr) {
        printError("storage_worker: the build has no file system\n");
        return 3;
    }
    PrStorageDatabase* database = nullptr;
    PrStatus status = prStorageDatabaseOpen(fs, PrStringView(argv[1]), nullptr, &database);
    if (status != PrStatus_Ok) {
        printError("storage_worker {}: open: {}\n", worker.id, prStatusName(status));
        prFileSystemDestroy(fs);
        return 3;
    }
    Reader reader{.database = database, .worker = {.id = worker.id, .workers = worker.workers}};
    PrThread thread{};
    prThreadStart(&thread, readSnapshots, &reader);
    // A snapshot held across some commits, which must read the same when it is released as when it was taken.
    PrStorageSnapshot* held = nullptr;
    uint64_t heldTotal = 0;
    for (worker.commits = 0; worker.commits < commits && status == PrStatus_Ok; ++worker.commits) {
        if (worker.commits % 16 == 0) {
            if (held != nullptr) {
                uint64_t total = 0;
                uint64_t own = 0;
                status = check(worker, held, true, &total, &own);
                if (status == PrStatus_Ok && total != heldTotal) {
                    printError("storage_worker {}: a held snapshot changed\n", worker.id);
                    worker.broken = true;
                }
                prStorageSnapshotRelease(held);
                held = nullptr;
            }
            if (status == PrStatus_Ok)
                status = prStorageDatabaseSnapshot(database, &held);
            uint64_t own = 0;
            if (status == PrStatus_Ok)
                status = check(worker, held, false, &heldTotal, &own);
        }
        if (status == PrStatus_Ok && !worker.broken)
            status = prStorageDatabaseUpdate(database, step, &worker);
        if (worker.broken)
            break;
    }
    prStorageSnapshotRelease(held);
    reader.done.store(1);
    prThreadJoin(&thread);
    prStorageDatabaseClose(database);
    prFileSystemDestroy(fs);
    worker.value.clear();
    if (worker.broken || reader.worker.broken)
        return 2;
    if (status != PrStatus_Ok) {
        printError("storage_worker {}: commit: {}\n", worker.id, prStatusName(status));
        return 3;
    }
    if (reader.status != PrStatus_Ok) {
        printError("storage_worker {}: snapshot: {}\n", worker.id, prStatusName(reader.status));
        return 3;
    }
    return 0;
}
