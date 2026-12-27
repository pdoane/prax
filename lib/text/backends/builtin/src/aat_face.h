// Apple's layout tables of a face: the subtables of morx or mort, which substitute glyphs, those of kerx and of kern,
// which position them, and the tables that they refer to.

#pragma once

#include "pr/base.h"
#include "pr/font.h"
#include "pr/raw_array.h"

#include "text/backends/builtin/src/aat_table.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// What a subtable of morx does.
enum {
    AatMorphKind_Rearrange = 0,
    AatMorphKind_Contextual = 1,
    AatMorphKind_Ligature = 2,
    AatMorphKind_Replace = 4,       // each glyph by itself
    AatMorphKind_Insert = 5,
};
typedef uint8_t AatMorphKind;

// A subtable of morx or mort.
struct AatMorph {
    OtTable table;                  // from the end of its header
    AatMachine machine;             // for every kind but Replace
    uint32_t chain;
    uint32_t flags;                 // it applies where the flags of its chain have any of these
    AatMorphKind kind;
    bool isExtended;
    bool isVertical;
    bool isAnyDirection;            // horizontal or vertical
    bool isBackward;                // it reads the glyphs from the last to the first
    bool isLogical;                 // of the text, rather than of the line
};

// A chain of subtables, whose flags the features change.
struct AatChain {
    OtTable features;
    uint32_t featureCount;
    uint32_t defaultFlags;
};

// How a subtable of kerx or kern positions glyphs.
enum {
    AatKernKind_Pairs = 0,          // a list of pairs
    AatKernKind_Machine = 1,
    AatKernKind_Classes = 2,        // a matrix by the classes of the two glyphs
    AatKernKind_ByteClasses = 3,    // the same, in bytes
    AatKernKind_Attach = 4,         // a machine that attaches glyphs to others
    AatKernKind_Lookups = 6,        // a matrix by the lookups of the two glyphs
};
typedef uint8_t AatKernKind;

// A subtable of kerx or kern.
struct AatKern {
    OtTable table;                  // from its header
    AatMachine machine;             // for Machine and Attach
    uint32_t headerSize;
    uint32_t tupleCount;            // the values that each has in a font with variations, or zero
    AatKernKind kind;
    bool isExtended;
    bool isVertical;
    bool isBackward;                // it reads the glyphs from the last on the line to the first
    bool isCrossStream;             // it moves glyphs across the line
};

// The tables of a face.
struct AatFace {
    RawArray<AatChain> chains;
    RawArray<AatMorph> morphs;      // of every chain, in order
    RawArray<AatKern> kerx;
    RawArray<AatKern> kern;
    OtTable anchors;                // ankr
    OtTable features;               // feat
    OtTable languages;              // ltag
    OtTable tracking;               // trak, empty for a font that does not space its glyphs by it
    uint32_t glyphCount;
    bool hasMorphs;
    bool hasKerx;
};

// Reads the tables of the face of `font` into `out`, which is zeroed, or frees what they hold.
void aatFaceOpen(const PrFont* font, AatFace* out);
void aatFaceReset(AatFace* face);

// Returns true if the subtable may do something at a glyph with nothing before it.
bool aatMorphStartsAt(const AatFace* face, const AatMorph& morph, uint16_t glyph);
bool aatKernStartsAt(const AatKern& kern, uint16_t glyph);

// Returns true for a subtable that has a value for each pair of glyphs, rather than a machine.
inline bool aatKernIsOfPairs(const AatKern& kern) {
    return kern.kind != AatKernKind_Machine && kern.kind != AatKernKind_Attach;
}

// Returns the value that a subtable of pairs gives two glyphs, `left` then `right` on the line, in font units.
int32_t aatKernPair(const AatFace* face, const AatKern& kern, uint16_t left, uint16_t right);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
