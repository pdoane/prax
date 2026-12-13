// Database file encoding (storage_format.h).

#include "storage/src/storage_format.h"

#include "pr/mem.h"
#include "pr/xxh64.h"

namespace pr_impl {

void storageAppend(RawArray<uint8_t>& out, const void* PR_NULLABLE data, size_t size) {
    PR_ASSERT(size <= 0xffffffffu - out.count);
    if (size != 0)
        out.append(static_cast<const uint8_t*>(data), uint32_t(size));
}

void storageAppendU32(RawArray<uint8_t>& out, uint32_t value) {
    uint8_t bytes[4];
    prMemWriteLeU32(bytes, value);
    storageAppend(out, bytes, sizeof(bytes));
}

void storageAppendU64(RawArray<uint8_t>& out, uint64_t value) {
    uint8_t bytes[8];
    prMemWriteLeU64(bytes, value);
    storageAppend(out, bytes, sizeof(bytes));
}

void storageAppendVarint(RawArray<uint8_t>& out, uint64_t value) {
    while (value >= 0x80) {
        out.push(uint8_t(value | 0x80));
        value >>= 7;
    }
    out.push(uint8_t(value));
}

StorageReader storageReader(PrByteView bytes) {
    return StorageReader{.at = bytes.data, .end = bytes.data + bytes.size, .failed = false};
}

namespace {

// Returns the number of bytes left to read.
size_t left(const StorageReader& reader) {
    return reader.failed ? 0 : size_t(reader.end - reader.at);
}

} // namespace

bool storageReadU32(StorageReader& reader, uint32_t* out) {
    *out = 0;
    if (left(reader) < 4) {
        reader.failed = true;
        return false;
    }
    *out = prMemReadLeU32(reader.at);
    reader.at += 4;
    return true;
}

bool storageReadU64(StorageReader& reader, uint64_t* out) {
    *out = 0;
    if (left(reader) < 8) {
        reader.failed = true;
        return false;
    }
    *out = prMemReadLeU64(reader.at);
    reader.at += 8;
    return true;
}

bool storageReadVarint(StorageReader& reader, uint64_t* out) {
    *out = 0;
    uint64_t value = 0;
    for (uint32_t shift = 0; shift < 64; shift += 7) {
        if (left(reader) == 0)
            break;
        uint8_t byte = *reader.at++;
        value |= uint64_t(byte & 0x7f) << shift;
        if ((byte & 0x80) == 0) {
            *out = value;
            return true;
        }
    }
    reader.failed = true;
    return false;
}

bool storageReadBytes(StorageReader& reader, uint64_t size, PrByteView* out) {
    *out = PrByteView{};
    if (left(reader) < size) {
        reader.failed = true;
        return false;
    }
    *out = PrByteView{reader.at, size_t(size)};
    reader.at += size;
    return true;
}

int storageCompare(PrByteView a, PrByteView b) {
    size_t common = a.size < b.size ? a.size : b.size;
    int order = common != 0 ? prMemCompare(a.data, b.data, common) : 0;
    if (order != 0)
        return order;
    return a.size < b.size ? -1 : a.size > b.size ? 1 : 0;
}

uint64_t storageChecksum(PrByteView bytes) {
    return prXxh64(bytes, 0x50525354u);
}

} // namespace pr_impl
