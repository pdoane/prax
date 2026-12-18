// Writing font files: the structures of sfnt and CFF that subsets and conversions build.
//
// OpenType - https://learn.microsoft.com/typography/opentype/spec/
//
// CFF - Adobe Technical Note #5176, The Compact Font Format Specification
//
// Type 2 charstrings - Adobe Technical Note #5177, The Type 2 Charstring Format

#pragma once

#include "pr/base.h"
#include "pr/path.h"
#include "pr/raw_array.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Appends a big-endian value, or writes one at `at`.
void fontPut16(RawArray<uint8_t>& out, uint32_t value);
void fontPut32(RawArray<uint8_t>& out, uint32_t value);
void fontSet16(uint8_t* at, uint32_t value);
void fontSet32(uint8_t* at, uint32_t value);

// A table of an sfnt being written, by its tag.
struct FontWriteTable {
    uint32_t tag;
    RawArray<uint8_t> bytes;
};

// Appends to `out` an sfnt of the tables, whose version is `version`: 0x00010000 for TrueType outlines, or 'OTTO' for
// CFF. The records are sorted by tag, each table is padded to four bytes, and the checksums and head's checksum
// adjustment are filled in. Frees the tables' bytes.
void fontWriteSfnt(RawArray<FontWriteTable>& tables, uint32_t version, RawArray<uint8_t>& out);

// The operators of CFF's DICTs that conversions and subsets write. A two-byte operator is 1200 plus its second byte.
enum {
    CffDictOp_Version = 0,
    CffDictOp_FullName = 2,
    CffDictOp_FamilyName = 3,
    CffDictOp_Weight = 4,
    CffDictOp_FontBBox = 5,
    CffDictOp_Charset = 15,
    CffDictOp_Encoding = 16,
    CffDictOp_CharStrings = 17,
    CffDictOp_Private = 18,
    CffDictOp_Subrs = 19,
    CffDictOp_DefaultWidthX = 20,
    CffDictOp_NominalWidthX = 21,
    CffDictOp_IsFixedPitch = 1201,
    CffDictOp_ItalicAngle = 1202,
    CffDictOp_UnderlinePosition = 1203,
    CffDictOp_UnderlineThickness = 1204,
    CffDictOp_FontMatrix = 1207,
    CffDictOp_Ros = 1230,
    CffDictOp_CidCount = 1234,
    CffDictOp_FdArray = 1236,
    CffDictOp_FdSelect = 1237,
};
typedef uint16_t CffDictOp;

// Appends an INDEX whose items are the bytes of `data`, item i ending at `ends[i]`.
void cffWriteIndex(RawArray<uint8_t>& out, const RawArray<uint8_t>& data, const RawArray<uint32_t>& ends);

// Appends an integer operand of a DICT in its five-byte form, which keeps the size of a DICT fixed while the offsets
// that it holds change.
void cffWriteOffset(RawArray<uint8_t>& out, int32_t value);

// Appends a number operand of a DICT in its shortest form: an integer if it is one, and otherwise a real.
void cffWriteNumber(RawArray<uint8_t>& out, double value);

// Appends the operator of a DICT.
void cffWriteOperator(RawArray<uint8_t>& out, CffDictOp op);

// How a charstring writes its coordinates.
enum {
    CffCoordinates_Whole,           // rounded to whole units, each move from the rounded point before it
    CffCoordinates_Exact,           // as given, to 1/65536 of a unit
};
typedef uint8_t CffCoordinates;

// Appends the Type 2 charstring of `path`, in font units with y up: the width if `width` is not null, then each contour
// as a move, lines and curves, with quadratic curves raised to the cubic ones that draw the same curve, and the
// endchar. A Private DICT whose nominalWidthX is zero gives the width as written.
void cffWriteCharString(RawArray<uint8_t>& out, const PrPath* path, const float* PR_NULLABLE width,
    CffCoordinates coordinates);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
