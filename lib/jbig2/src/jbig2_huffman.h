// JBIG2's Huffman tables (T.88, Annex B): the standard tables, the tables of table segments, and decoding with them,
// and what the decoding procedures share.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/raw_array.h"
#include "pr/status.h"

#include "jbig2/src/jbig2_bitmap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The kinds of the lines of a table: a range of values, the values below or above every range, or the out-of-band
// value.
enum {
    Jbig2LineKind_Range,
    Jbig2LineKind_Lower,
    Jbig2LineKind_Upper,
    Jbig2LineKind_OutOfBand,
};
typedef uint8_t Jbig2LineKind;

// A line of a table: the length of its prefix, which is zero for a line that has none, and the value of its first code,
// from which its range takes `rangeLength` bits of offset.
struct Jbig2HuffmanLine {
    int32_t rangeLow;
    uint8_t prefixLength;
    uint8_t rangeLength;
    Jbig2LineKind kind;
    uint8_t _pad;
};

// A table, with the canonical prefix codes of its lines (T.88, B.3). The codes of each length are consecutive from
// `first`, and `lines` lists the lines of each length in the order of their codes.
struct Jbig2HuffmanTable {
    RawArray<Jbig2HuffmanLine> lines;
    RawArray<uint32_t> ordered;     // indices of `lines`, by length and then by code
    uint32_t first[33];             // by prefix length: the first code of the length
    uint32_t count[33];             // by prefix length: the lines of the length
    uint32_t start[33];             // by prefix length: the first index of `ordered` of the length
};

// The standard tables B.1 to B.15, by number less one.
constexpr uint32_t kJbig2StandardTables = 15;

// Builds the table of `lines` in `*out`. Returns false if their prefix lengths make no prefix code.
bool jbig2HuffmanTableBuild(const Jbig2HuffmanLine* lines, uint32_t count, Jbig2HuffmanTable* out);

// Builds standard table B.`number` (T.88, B.5) in `*out`.
void jbig2HuffmanTableStandard(uint32_t number, Jbig2HuffmanTable* out);

// Reads a table segment's data (T.88, 7.4.13) into `*out`. Returns false if it is damaged.
bool jbig2HuffmanTableRead(PrByteView data, Jbig2HuffmanTable* out);

// Frees the table.
void jbig2HuffmanTableReset(Jbig2HuffmanTable& table);

// Decodes a value with `table` (T.88, B.4). Returns Ok, NotFound for the out-of-band value, and InvalidData for bits
// that begin no code.
PrStatus jbig2HuffmanDecode(const Jbig2HuffmanTable& table, Jbig2Bits& bits, int32_t* value);

// What the decoding procedures share: the budget, and the standard Huffman tables, built when first used.
struct Jbig2Context {
    Jbig2Budget budget;
    Jbig2HuffmanTable standard[kJbig2StandardTables];
    bool built[kJbig2StandardTables];
};

// Returns standard table B.`number`.
const Jbig2HuffmanTable& jbig2StandardTable(Jbig2Context& context, uint32_t number);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
