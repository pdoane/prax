#include "storage/tests/storage_fixture.h"

#include "pr/file.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/xxh64.h"

#include "storage/src/storage_format.h"
#include "tools/harness/harness_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

using namespace harness;

PrByteView bytesOf(PrStringView text) {
    return prStringBytes(text);
}

String textOf(PrByteView bytes) {
    return String(prStringFromBytes(bytes));
}

// Removes the contents of the directory at `path`, including subdirectories.
void removeWithin(const String& path) {
    struct Found {
        Array<String> files;
        Array<String> directories;
    } found;
    prFileDirectoryEachEntry(systemFiles(), path, [](void* context, const PrFileDirectoryEntry* entry) {
        Found& f = *static_cast<Found*>(context);
        (entry->info.kind == PrFileKind_Directory ? f.directories : f.files).push(String(entry->name));
    }, &found);
    for (const String& file : found.files)
        REQUIRE(prFileRemove(systemFiles(), format("{}/{}", path, file)));
    for (const String& directory : found.directories) {
        removeWithin(format("{}/{}", path, directory));
        REQUIRE(prFileRemove(systemFiles(), format("{}/{}", path, directory)));
    }
}

// Returns the path of a directory of the test's own, emptied.
String emptyDirectory(const char* name) {
    String directory = format("{}/database-{}", PR_STORAGE_TEST_DIR, name);
    removeWithin(directory);
    return directory;
}

PrStorageDatabase* openAt(const String& path) {
    PrStorageDatabase* database = nullptr;
    REQUIRE(prStorageDatabaseOpen(systemFiles(), path, nullptr, &database) == PrStatus_Ok);
    return database;
}

PrStorageSnapshot* snapshotOf(PrStorageDatabase* database) {
    PrStorageSnapshot* snapshot = nullptr;
    REQUIRE(prStorageDatabaseSnapshot(database, &snapshot) == PrStatus_Ok);
    return snapshot;
}

// Returns the value at `key` as text, "<none>" if there is none, or the status's name if the read fails.
String readText(const PrStorageSnapshot* snapshot, PrStringView key) {
    PrByteView value{};
    PrStatus status = prStorageSnapshotRead(snapshot, bytesOf(key), &value);
    if (status == PrStatus_NotFound)
        return "<none>";
    if (status != PrStatus_Ok)
        return format("<{}>", prStatusName(status));
    return textOf(value);
}

String readLatest(PrStorageDatabase* database, PrStringView key) {
    PrStorageSnapshot* snapshot = snapshotOf(database);
    String text = readText(snapshot, key);
    prStorageSnapshotRelease(snapshot);
    return text;
}

// Describes a record for comparison: its key and the hash and size of its value.
String describeRecord(PrByteView key, PrByteView value) {
    return format("{}:{}:{}\n", textOf(key), prXxh64(value, 0), value.size);
}

// Describes every record of the snapshot, in key order, or the status that ended the walk.
String contents(const PrStorageSnapshot* snapshot) {
    String described;
    PrStorageCursor* cursor = prStorageCursorCreate(snapshot);
    PrByteView key{};
    PrByteView value{};
    PrStatus status;
    while ((status = prStorageCursorNext(cursor, &key, &value)) == PrStatus_Ok)
        described.append(describeRecord(key, value).view());
    prStorageCursorDestroy(cursor);
    if (status != PrStatus_NotFound)
        described.append(format("<{}>", prStatusName(status)).view());
    return described;
}

String contentsOf(PrStorageDatabase* database) {
    PrStorageSnapshot* snapshot = snapshotOf(database);
    String described = contents(snapshot);
    prStorageSnapshotRelease(snapshot);
    return described;
}

String Model::describe() const {
    Array<String> keys;
    keys.append(records.keys());
    sortItems(keys.span(), [](const String& a, const String& b) {
        return storageCompare(bytesOf(a.view()), bytesOf(b.view())) < 0;
    });
    String described;
    for (const String& key : keys)
        described.append(describeRecord(bytesOf(key.view()), bytesOf(records.get(key.view())->view())).view());
    return described;
}

void Model::removeRange(PrStringView first, PrStringView end) {
    Array<String> gone;
    for (const String& key : records.keys()) {
        bool after = storageCompare(bytesOf(key.view()), bytesOf(first)) >= 0;
        bool before = end.size == 0 || storageCompare(bytesOf(key.view()), bytesOf(end)) < 0;
        if (after && before)
            gone.push(key);
    }
    for (const String& key : gone)
        records.erase(key.view());
}

// Returns a value of `size` bytes that `seed` decides.
String valueOf(uint64_t seed, uint32_t size) {
    String value;
    PrRandom random{seed};
    for (uint32_t i = 0; i < size; ++i)
        value.append(char('a' + prRandomU32Below(&random, 26)));
    return value;
}

void checkVerifies(PrStorageDatabase* database) {
    PrStorageVerifyReport report{};
    CHECK(prStorageDatabaseVerify(database, &report) == PrStatus_Ok);
    CHECK(report.damaged == 0);
    CHECK(report.unaccounted == 0);
}

// Opens a database on the simulated disk.
PrStatus openSimulated(SimulatedDisk* disk, PrStorageDatabase* PR_NULLABLE* PR_NONNULL out) {
    return prStorageDatabaseOpen(disk, "/db", nullptr, out);
}

// Flips a byte of the first copy of `pattern` in the simulated database's data file.
void writeFormat(PrStringView path, uint32_t format, bool checksummedHere) {
    PrFileHandle* file = nullptr;
    REQUIRE(prFileHandleOpen(systemFiles(), path, PrFileAccess_Write, &file) == PrStatus_Ok);
    uint8_t page[kTestPageBytes];
    const uint64_t roots[] = {0, kTestSecondRoot};
    for (uint64_t slot = 0; slot < 4; ++slot) {
        size_t read = 0;
        REQUIRE(prFileHandleRead(file, slot * sizeof page, page, sizeof page, &read));
        for (uint64_t root : roots) {
            prMemWriteLeU32(page + root + 8, format);
            prMemWriteLeU64(page + root + 104, checksummedHere ? storageChecksum(PrByteView{page + root, 104}) : 0);
        }
        REQUIRE(prFileHandleWrite(file, slot * sizeof page, PrByteView{page, sizeof page}));
    }
    prFileHandleClose(file);
}

void damage(SimulatedDisk* disk, PrStringView pattern) {
    SimulatedFile* file = simulatedDiskFile(disk, "/db/data");
    REQUIRE(file != nullptr);
    for (uint32_t i = 0; i + pattern.size <= file->current.count(); ++i) {
        if (prMemEquals(file->current.data() + i, pattern.data, pattern.size)) {
            file->current[i] ^= 0xff;
            file->durable = file->current;
            return;
        }
    }
    FAIL("the pattern is not in the file");
}

void noteLost(void* PR_NULLABLE context, PrByteView first, PrByteView end) {
    static_cast<Lost*>(context)->ranges.push(format("[{},{})", textOf(first), textOf(end)));
}

} // namespace pr_impl
