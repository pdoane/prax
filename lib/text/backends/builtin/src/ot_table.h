// The structures that OpenType layout tables share: a bounds-checked reader, coverage tables and class definitions
// (https://learn.microsoft.com/typography/opentype/spec/chapter2).
//
// The bytes of a font are untrusted. A read past the end of a table gives zero, which the callers treat as the absent
// value of whatever they read.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Bytes of a font, from the start of a table or of a structure within one to the end of the table.
struct OtTable {
    const uint8_t* PR_NULLABLE data;
    uint32_t size;

    // Returns the big-endian value at byte `at`, or zero if any of its bytes is past the end. Offsets are 64 bits, so
    // that a product of counts from the font cannot wrap.
    uint8_t uint8At(uint64_t at) const { return at < size ? data[at] : uint8_t(0); }
    uint16_t uint16At(uint64_t at) const {
        return at + 2 <= size ? uint16_t(data[at] << 8 | data[at + 1]) : uint16_t(0);
    }
    int16_t int16At(uint64_t at) const { return int16_t(uint16At(at)); }
    uint32_t uint32At(uint64_t at) const {
        return at + 4 <= size ? uint32_t(uint16At(at)) << 16 | uint16At(at + 2) : 0;
    }

    // Returns how many of the `count` records of `stride` bytes that start at byte `at` are within the bytes.
    uint32_t recordsAt(uint64_t at, uint32_t count, uint32_t stride) const {
        uint32_t held = at < size ? (size - uint32_t(at)) / stride : 0;
        return count < held ? count : held;
    }

    // Returns the bytes from `at` on, or an empty table if `at` is past the end.
    OtTable from(uint64_t at) const { return at < size ? OtTable{data + at, size - uint32_t(at)} : OtTable{}; }

    // Returns the structure that the 16-bit or 32-bit offset at byte `at` leads to, or an empty table for a null
    // offset.
    OtTable follow16(uint64_t at) const {
        uint16_t offset = uint16At(at);
        return offset != 0 ? from(offset) : OtTable{};
    }
    OtTable follow32(uint64_t at) const {
        uint32_t offset = uint32At(at);
        return offset != 0 ? from(offset) : OtTable{};
    }
};

// Returns a table of the bytes.
inline OtTable otTable(PrByteView bytes) {
    return OtTable{bytes.data, uint32_t(bytes.size)};
}

// The index that otCoverageIndex returns for a glyph that a coverage table does not cover.
constexpr uint32_t kOtCoverageMissing = UINT32_MAX;

// Returns the index that the coverage table gives `glyph`, or kOtCoverageMissing.
uint32_t otCoverageIndex(OtTable coverage, uint16_t glyph);

// Returns true if the coverage table covers `glyph`.
inline bool otCovers(OtTable coverage, uint16_t glyph) {
    return otCoverageIndex(coverage, glyph) != kOtCoverageMissing;
}

// Returns the class that the class definition gives `glyph`: zero for a glyph that it does not list.
uint16_t otClass(OtTable classes, uint16_t glyph);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
