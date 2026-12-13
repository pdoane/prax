// What lib/storage's unit tests (test_storage_database.cpp) and its stress test (stress_storage_database.cpp) share:
// databases in a directory of the program's own or on a simulated disk, what they hold, described for comparison, and a
// model of the records that they should hold.

#pragma once

#include "pr/map.h"
#include "pr/storage_database.h"
#include "pr/string.h"

#include "tools/harness/simulated_disk.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;

// The bytes of a database page, which a root slot fills.
constexpr uint64_t kTestPageBytes = 4096;

// Where, in a root slot, the database keeps the second copy of its root, which it reads when the first is not whole.
constexpr uint64_t kTestSecondRoot = kTestPageBytes - 112;

// The bytes of `text`, as a key or a value.
PrByteView bytesOf(PrStringView text);

// The text of `bytes`, a key or a value.
String textOf(PrByteView bytes);

// Removes the contents of the directory at `path`, including subdirectories.
void removeWithin(const String& path);

// Returns the path of a directory of the test's own, emptied.
String emptyDirectory(const char* name);

// Opens the database in the directory at `path` of the system's file system.
PrStorageDatabase* openAt(const String& path);

// A snapshot of the database's latest commit.
PrStorageSnapshot* snapshotOf(PrStorageDatabase* database);

// Returns the value at `key` as text, "<none>" if there is none, or the status's name if the read fails.
String readText(const PrStorageSnapshot* snapshot, PrStringView key);

// The value at `key` in the database's latest commit, as readText gives it.
String readLatest(PrStorageDatabase* database, PrStringView key);

// Describes a record for comparison: its key and the hash and size of its value.
String describeRecord(PrByteView key, PrByteView value);

// Describes every record of the snapshot, in key order, or the status that ended the walk.
String contents(const PrStorageSnapshot* snapshot);

// Describes every record of the database's latest commit, as contents does.
String contentsOf(PrStorageDatabase* database);

// The records that a database should hold.
struct Model {
    Map<String, String> records;

    // Describes the records in key order, as contents describes a snapshot's.
    String describe() const;

    // Removes the records from `first` up to `end`, or to the last if `end` is empty.
    void removeRange(PrStringView first, PrStringView end);
};

// Returns a value of `size` bytes that `seed` decides.
String valueOf(uint64_t seed, uint32_t size);

// Checks that the database verifies, with no page damaged and none unaccounted for.
void checkVerifies(PrStorageDatabase* database);

// Opens a database on the simulated disk.
PrStatus openSimulated(SimulatedDisk* disk, PrStorageDatabase* PR_NULLABLE* PR_NONNULL out);

// Rewrites both roots of each root slot of the database file at `path` as a build of `format` writes them: whole, with
// their checksum where this format keeps it if `checksummedHere`, and otherwise where this format cannot check it.
void writeFormat(PrStringView path, uint32_t format, bool checksummedHere);

// Flips a byte of the first copy of `pattern` in the simulated database's data file.
void damage(SimulatedDisk* disk, PrStringView pattern);

// The ranges of keys that a repair reports lost (noteLost).
struct Lost {
    Array<String> ranges;
};

// A repair's report of a range of keys that it lost, which it adds to the Lost that `context` is.
void noteLost(void* PR_NULLABLE context, PrByteView first, PrByteView end);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
