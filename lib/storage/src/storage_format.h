// The encoding of a database's files (storage_database.h): little-endian integers and varints, key ordering, and the
// checksums that protect each part of a file.

#pragma once

#include "pr/byte_view.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The kinds of write.
enum {
    StorageKind_Remove,
    StorageKind_Put,
};
typedef uint8_t StorageKind;

// Append `size` bytes at `data`, a little-endian integer, or an unsigned LEB128 varint to `out`.
void storageAppend(RawArray<uint8_t>& out, const void* PR_NULLABLE data, size_t size);
void storageAppendU32(RawArray<uint8_t>& out, uint32_t value);
void storageAppendU64(RawArray<uint8_t>& out, uint64_t value);
void storageAppendVarint(RawArray<uint8_t>& out, uint64_t value);

// Reads bytes in order, from `at` up to `end`. A read past `end` or of a malformed varint fails, and so does every
// later read.
struct StorageReader {
    const uint8_t* PR_NULLABLE at;
    const uint8_t* PR_NULLABLE end;
    bool failed;
};

// Returns a reader over `bytes`.
StorageReader storageReader(PrByteView bytes);

// Read a little-endian integer, a varint, or `size` bytes as a view into the reader's bytes. Each returns false, and
// marks the reader failed, if the bytes run out or are malformed.
bool storageReadU32(StorageReader& reader, uint32_t* out);
bool storageReadU64(StorageReader& reader, uint64_t* out);
bool storageReadVarint(StorageReader& reader, uint64_t* out);
bool storageReadBytes(StorageReader& reader, uint64_t size, PrByteView* out);

// Compares keys `a` and `b`, returning a negative, zero or positive result. Keys are ordered by unsigned bytes, and a
// key sorts before any longer key that it is a prefix of.
int storageCompare(PrByteView a, PrByteView b);

// Returns the checksum of `bytes`. Each part of a file carries one, to detect torn or corrupted writes.
uint64_t storageChecksum(PrByteView bytes);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
