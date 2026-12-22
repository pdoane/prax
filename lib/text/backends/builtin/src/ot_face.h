// A face of a font file as the shaper reads it: its character map with the properties of the characters, its GDEF
// table, the lookups of its GSUB and GPOS tables, and Apple's layout tables.
//
// Everything but the tables themselves is read on first use, so a face costs what its text needs of it.

#pragma once

#include "pr/base.h"
#include "pr/font.h"
#include "pr/raw_array.h"

#include "text/backends/builtin/src/aat_face.h"
#include "text/backends/builtin/src/ot_table.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Characters

// What shaping needs to know about a character, or about a glyph for the character it came from.
enum {
    // A default ignorable code point, whose glyph is not shown and which lookups skip. A substitution of its glyph
    // clears the flag, because the font then means the glyph to be seen.
    OtTrait_Ignorable = 1u << 0,
    OtTrait_Hidden = 1u << 1,           // an ignorable that substitution matches all the same, as a selector or a tag
    OtTrait_ZeroWidthNonJoiner = 1u << 2,
    OtTrait_ZeroWidthJoiner = 1u << 3,
    OtTrait_Mark = 1u << 4,             // general category M
    OtTrait_NonspacingMark = 1u << 5,   // general category Mn
    OtTrait_Letter = 1u << 6,           // general category L
    OtTrait_Digit = 1u << 7,            // general category Nd
    OtTrait_VariationSelector = 1u << 8,
    OtTrait_RegionalIndicator = 1u << 9,
    OtTrait_FractionSlash = 1u << 10,   // U+2044

    // The character's glyph depends on normalization: it is a mark, or the font lacks it and may have its parts.
    OtTrait_Normalizes = 1u << 11,

    OtTrait_SpaceFallback = 1u << 12,   // a space that the font lacks, shown as U+0020 with a width of its own
    OtTrait_Decomposes = 1u << 13,      // it has a canonical decomposition
    OtTrait_Mirrors = 1u << 14,         // right-to-left text shows its mirror image, which is another character
    OtTrait_Known = 1u << 15,           // set on every character that has been looked up
};
typedef uint16_t OtTraits;

// A character's glyph in the face, zero for none, and its traits.
struct OtCharacter {
    uint16_t glyph;
    OtTraits traits;
};

// ---------------------------------------------------------------------------------------------------------------------
// Lookups

// The layout tables that hold lookups.
enum {
    OtLayout_Substitution,      // GSUB
    OtLayout_Positioning,       // GPOS
    OtLayout_Count,
};
typedef uint8_t OtLayout;

// What a lookup does. The contextual types are the same in both tables, and extension lookups are resolved to the type
// that they extend.
enum {
    OtLookupType_None,          // a type that the specification does not define, which does nothing
    OtLookupType_Single,
    OtLookupType_Multiple,
    OtLookupType_Alternate,
    OtLookupType_Ligature,
    OtLookupType_ReverseChain,
    OtLookupType_Context,
    OtLookupType_ChainedContext,
    OtLookupType_Adjustment,
    OtLookupType_Pair,
    OtLookupType_Cursive,
    OtLookupType_MarkToBase,
    OtLookupType_MarkToLigature,
    OtLookupType_MarkToMark,
};
typedef uint8_t OtLookupType;

// The bits of a lookup's flag. The high byte is the one mark attachment class that the lookup sees, or zero for all.
enum {
    OtLookupFlag_RightToLeft = 1u << 0,
    OtLookupFlag_IgnoreBases = 1u << 1,
    OtLookupFlag_IgnoreLigatures = 1u << 2,
    OtLookupFlag_IgnoreMarks = 1u << 3,
    OtLookupFlag_IgnoreAll = 0x0e,
    OtLookupFlag_MarkFilteringSet = 1u << 4,
    OtLookupFlag_MarkAttachmentClass = 0xff00,
};
typedef uint16_t OtLookupFlags;

// What is known of a glyph that lookups test. The classes have the values of the lookup flags that ignore them, and the
// high byte is the glyph's mark attachment class.
enum {
    OtGlyphFlag_Base = OtLookupFlag_IgnoreBases,
    OtGlyphFlag_Ligature = OtLookupFlag_IgnoreLigatures,
    OtGlyphFlag_Mark = OtLookupFlag_IgnoreMarks,

    // What substitution did to the glyph.
    OtGlyphFlag_Substituted = 1u << 4,
    OtGlyphFlag_Ligated = 1u << 5,
    OtGlyphFlag_Multiplied = 1u << 6,
    OtGlyphFlag_History = OtGlyphFlag_Substituted | OtGlyphFlag_Ligated | OtGlyphFlag_Multiplied,
};
typedef uint16_t OtGlyphFlags;

// The fields of a GPOS value record that its format lists, in their order.
enum {
    OtValueFormat_XPlacement = 1u << 0,
    OtValueFormat_YPlacement = 1u << 1,
    OtValueFormat_XAdvance = 1u << 2,
    OtValueFormat_YAdvance = 1u << 3,
    OtValueFormat_XPlacementDevice = 1u << 4,
    OtValueFormat_YPlacementDevice = 1u << 5,
    OtValueFormat_XAdvanceDevice = 1u << 6,
    OtValueFormat_YAdvanceDevice = 1u << 7,
};
typedef uint16_t OtValueFormat;

// A subtable of a lookup.
struct OtSubtable {
    OtTable table;
    OtTable coverage;           // the glyphs that the subtable can apply at
    uint16_t format;
    OtLookupType type;
};

// Where a lookup starts at a glyph, of all its subtables or of those from one on: the first of them that covers the
// glyph, or the lookup's count of subtables for none, and the glyph's index in the subtable's coverage.
struct OtLookupStart {
    uint32_t key;               // otStartKey, or zero for an entry that holds none
    uint16_t subtable;
    uint16_t index;
};

// The fewest and the most entries of a lookup's cache of starts. A lookup of many subtables, which cover few glyphs
// each, has two for each subtable.
constexpr uint32_t kOtMinStarts = 128;
constexpr uint32_t kOtMaxStarts = 4096;

// A lookup of a face.
struct OtLookup {
    OtSubtable* PR_NULLABLE subtables;
    OtLookupStart* PR_NULLABLE starts; // the cache of starts, made as the lookup is read
    uint32_t startMask;                // one less than its count of entries, a power of two
    OtTable markSet;                   // the marks that the lookup sees, if it has a filtering set
    uint16_t subtableCount;
    OtLookupFlags flags;
    OtLookupType type;
    uint16_t number;                   // of the lookup among those of its table, from one
    bool isRead;

    // The lookup only kerns: it is of pair adjustments that change nothing but the first glyph's horizontal advance and
    // offset. Right to left, a font changes both to move the first glyph on the line, which is the second of the text.
    bool isKerning;
};

// The bits of a set of the lookups of a table, which a font with more lookups shares among them.
constexpr uint32_t kOtLookupBits = 64;

// The entries of a layout table's cache of places that its lookups do not match at.
constexpr uint32_t kOtUnmatchedBits = 11;
constexpr uint32_t kOtUnmatchedCount = 1u << kOtUnmatchedBits;

// Returns true if a lookup of the type matches glyphs after or around the one that it starts at. Such a lookup covers
// many glyphs and applies at few of them, so its table caches the places that it does not match at.
inline bool otMatchesNeighbours(OtLookupType type) {
    return type == OtLookupType_Ligature || type == OtLookupType_Context || type == OtLookupType_ChainedContext;
}

// A GSUB or GPOS table.
struct OtLayoutTable {
    OtTable table;
    OtTable scripts;
    OtTable features;
    OtTable lookupList;
    OtTable variations;
    RawArray<OtLookup> lookups;         // by lookup index

    // By a hash of its fields: the number of a lookup that matches neighbours, and the glyph before, the glyph at and
    // the glyph after a place where no rule or ligature of the lookup matches all three (kOtUnmatchedCount entries).
    // Zero is an entry that holds none. Made as the first such lookup is read.
    uint64_t* PR_NULLABLE unmatched;
};

// ---------------------------------------------------------------------------------------------------------------------
// Faces

// The characters or glyphs of a page, and the pages of Unicode's characters.
constexpr uint32_t kOtPageSize = 256;
constexpr uint32_t kOtCharacterPageCount = 0x110000 / kOtPageSize;

// The lookups that stand for those of Arabic letters in a font without them (OtArabicLookup). Their numbers follow
// those of the lookups of GSUB.
constexpr uint32_t kOtArabicLookupCount = 6;

// The most lookups of a table that are read. The 16-bit offsets of a lookup list reach far fewer that do not overlap.
constexpr uint32_t kOtMaxLookups = 0xffff - kOtArabicLookupCount;

// A face. Its `font` is any font of the face, which outlives it.
struct OtFace {
    const PrFont* font;
    OtLayoutTable layouts[OtLayout_Count];
    OtTable glyphClasses;               // the glyph classes of GDEF, empty for none
    OtTable attachmentClasses;          // GDEF's mark attachment classes
    OtTable markSets;                   // GDEF's mark glyph sets
    OtTable variationStore;             // the store of GDEF, which the variation indices of GPOS lead to
    AatFace apple;                      // Apple's layout tables, and the kern table that OpenType shares
    uint32_t unitsPerEm;

    // The pages of characters, each made on the first use of one of its characters.
    OtCharacter* PR_NULLABLE characters[kOtCharacterPageCount];

    OtLookup arabicLookups[kOtArabicLookupCount];
    RawArray<uint8_t> arabicBytes;      // the bytes of their tables
};

// Opens the face of `font` into `out`, which is zeroed, or frees what a face holds.
void otFaceOpen(const PrFont* font, OtFace* out);
void otFaceReset(OtFace* face);

// Looks up a character for the first time.
OtCharacter otFaceReadCharacter(OtFace* face, uint32_t codePoint);

// Returns the glyph and traits of a character.
inline OtCharacter otFaceCharacter(OtFace* face, uint32_t codePoint) {
    uint32_t at = codePoint / kOtPageSize;
    const OtCharacter* page = at < kOtCharacterPageCount ? face->characters[at] : nullptr;
    if (page != nullptr && (page[codePoint % kOtPageSize].traits & OtTrait_Known) != 0)
        return page[codePoint % kOtPageSize];
    return otFaceReadCharacter(face, codePoint);
}

// Returns the glyph of a character, or zero for none.
inline uint16_t otFaceGlyph(OtFace* face, uint32_t codePoint) {
    return otFaceCharacter(face, codePoint).glyph;
}

// Returns the class and the mark attachment class that GDEF gives a glyph, with no history.
OtGlyphFlags otFaceGlyphFlags(const OtFace* face, uint16_t glyph);

// Returns the lookup `index` of a layout table, or null for an index past the table's lookups. The lookup stays at its
// address while the face lives.
OtLookup* PR_NULLABLE otFaceLookup(OtFace* face, OtLayout layout, uint32_t index);

// Reads the lookup at the start of `table`, of the types of `layout`, into `out`, which is zeroed. `number` differs
// from the numbers of the table's other lookups, and is not zero.
void otFaceReadLookup(OtFace* face, OtLayout layout, OtTable table, uint16_t number, OtLookup* out);

// Returns true if the lookup can apply at `glyph`: one of its subtables covers it.
bool otLookupCovers(const OtLookup* lookup, uint16_t glyph);

// Returns the key of the start at `glyph` of the subtables from `firstSubtable` on. It is the complement of the two, so
// that none is zero.
inline uint32_t otStartKey(uint16_t glyph, uint32_t firstSubtable) {
    return ~(uint32_t(glyph) << 16 | firstSubtable);
}

// Returns the start of the lookup at `glyph` of its subtables from `firstSubtable` on, without the cache or with it.
OtLookupStart otLookupFindStart(const OtLookup* lookup, uint16_t glyph, uint32_t firstSubtable);
inline OtLookupStart otLookupStart(const OtLookup* lookup, uint16_t glyph, uint32_t firstSubtable) {
    OtLookupStart& cached = lookup->starts[(glyph + firstSubtable * 37) & lookup->startMask];
    if (cached.key != otStartKey(glyph, firstSubtable))
        cached = otLookupFindStart(lookup, glyph, firstSubtable);
    return cached;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
