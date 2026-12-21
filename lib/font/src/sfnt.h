// OpenType tables
//
// A reader over the bytes of a font file: the table directory of the face, and the tables that lib/font reads itself
// instead of through FreeType. Every read is bounds checked. A read past the end of a table returns zero.

#pragma once

#include "pr/base.h"
#include "pr/font.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The bytes of a table. Empty if the face has no such table.
struct SfntTable {
    const uint8_t* PR_NULLABLE data;
    uint32_t size;

    // Returns the big-endian value at byte `at`, or zero if any of its bytes is past the end.
    uint8_t uint8At(uint32_t at) const;
    uint16_t uint16At(uint32_t at) const;
    int16_t int16At(uint32_t at) const;
    uint32_t uint24At(uint32_t at) const;
    uint32_t uint32At(uint32_t at) const;

    // Returns a Fixed (16.16) or F2DOT14 as a float.
    float fixed(uint32_t at) const;
    float f2dot14(uint32_t at) const;

    // Returns the part from `at` on, or an empty table if `at` is past the end.
    SfntTable from(uint32_t at) const;
};

// A face of a font file: the file, and the position of the table directory of the face.
struct Sfnt {
    const uint8_t* file;
    size_t size;
    uint32_t directory;
};

// Returns the number of faces in the file: the number of faces in a collection, one for a single font, and zero for
// bytes that are neither.
uint32_t sfntFaceCount(const uint8_t* file, size_t size);

// Opens the face `index` of the file, a collection or a single font. Returns false for bytes that are neither.
bool sfntOpen(const uint8_t* file, size_t size, uint32_t index, Sfnt* out);

// Returns the table `tag` of the face, or an empty table if the face has none.
SfntTable sfntTable(const Sfnt& sfnt, uint32_t tag);

// The normalized coordinates of a variation, with avar applied, one per font axis. A `count` of zero means the default
// instance.
struct SfntCoords {
    const float* PR_NULLABLE values;
    uint32_t count;
};

// Returns the delta that an ItemVariationStore gives for an outer and inner index at the coordinates.
float sfntVariationDelta(SfntTable store, uint16_t outer, uint16_t inner, SfntCoords coords);

// Gets the outer and inner indices that a DeltaSetIndexMap gives `index`. An index past the end of the map takes its
// last entry. Without a map, or with one of no entries, the outer index is 0 and the inner index is `index`.
void sfntDeltaSetIndex(SfntTable map, uint32_t index, uint16_t* outer, uint16_t* inner);

// Writes to `out` the scalar at the coordinates of each region that the ItemVariationData `outer` of the store lists,
// in its order, and returns how many regions it lists. Writes no more than `capacity`.
uint32_t sfntVariationScalars(SfntTable store, uint16_t outer, SfntCoords coords, float* PR_NULLABLE out, uint32_t capacity);

// Returns the scalar of one axis of a region at a coordinate: 1 at its peak, falling to 0 at its start and end. An axis
// whose peak is 0, or whose region is invalid, takes no part and gives 1.
float sfntRegionAxisScalar(float start, float peak, float end, float coord);

// Returns the number of the face's variation axes (fvar), or one of them, in design units.
uint32_t sfntAxisCount(const Sfnt& sfnt);
PrFontAxis sfntAxis(const Sfnt& sfnt, uint32_t index);

// Normalizes the design value of each axis, one per axis, to a coordinate in [-1, 1] with the default at 0, and maps it
// through avar. Each coordinate is rounded to a multiple of 1/16384, before avar and after, as F2DOT14 holds it.
void sfntNormalize(const Sfnt& sfnt, const float* design, uint32_t count, float* out);

// Returns the MVAR delta of a metric tag, in font units, or zero if the table has none.
float sfntMetricDelta(const Sfnt& sfnt, uint32_t tag, SfntCoords coords);

// Returns a name from the name table by id, as UTF-8, preferring a Windows Unicode English record. Returns the null
// string if there is none.
PrRawString sfntName(const Sfnt& sfnt, uint16_t id);

// Gets a baseline of the horizontal axis of the BASE table, in font units above the origin, at the coordinates. It is
// the value of the script if the script has one, and otherwise the value of the first script that does. Returns false
// if no script has the tag.
bool sfntBaseline(const Sfnt& sfnt, uint32_t baselineTag, uint32_t scriptTag, SfntCoords coords, float* out);

// Writes up to `capacity` tags to `out` and returns the total, each tag once: the script tags that the GSUB and GPOS
// tables declare, except DFLT. If `out` holds fewer than the total, only the count can be wrong, because a tag past
// `capacity` is not compared with those before it.
uint32_t sfntScriptTags(const Sfnt& sfnt, uint32_t* PR_NULLABLE out, uint32_t capacity);

// Reads the weight, width and slope of the face from OS/2 and post, and the ranges that its fvar axes give them.
void sfntDescribe(const Sfnt& sfnt, PrFontInfo* out);

// Writes to `out`, which is empty, the name that the post table gives each glyph, by glyph: a name of the standard
// Macintosh order (versions 1 and 2) or one of the table's own (version 2), or the null view for none. Writes nothing
// for a version that names no glyphs. The table's own names are found in one pass over them, which a lookup of one
// glyph's name would walk again.
void sfntPostGlyphNames(const Sfnt& sfnt, uint32_t glyphCount, RawArray<PrStringView>& out);

// Returns the family name that matching reads: the typographic family if the name table has one.
PrRawString sfntFamily(const Sfnt& sfnt);

// The codes that a cmap subtable maps, which a code point is converted to.
enum {
    SfntCmapEncoding_Direct,        // Unicode, or codes that the caller has
    SfntCmapEncoding_Symbol,        // Microsoft's symbols: 8-bit codes, at U+F000
    SfntCmapEncoding_MacRoman,
    SfntCmapEncoding_MacTurkish,    // Mac Roman but for the letters of Turkish
};
typedef uint8_t SfntCmapEncoding;

// A subtable of the cmap table, which maps code points to glyphs. Reading one changes nothing, so any number of threads
// may read it at once.
struct SfntCmap {
    SfntTable subtable;             // empty for none, which maps nothing
    uint16_t format;
    SfntCmapEncoding encoding;
};

// Opens the subtable that maps Unicode code points: the last subtable of a 32-bit Unicode encoding, or else the last of
// any Unicode encoding, among those of a format that maps characters, as FreeType chooses. An old font may have none,
// and then its subtable of Microsoft's symbols or of a Macintosh script maps those code points that the encoding has.
// Returns false and opens none if there is no such subtable, or if the subtable chosen is not of a format that
// sfntCmapGlyph reads.
bool sfntCmapUnicode(const Sfnt& sfnt, SfntCmap* out);

// Opens the first subtable of the platform and encoding, to look up its own codes. Returns false and opens none if
// there is no such subtable, or if it is not of a format that sfntCmapGlyph reads.
bool sfntCmapOpen(const Sfnt& sfnt, uint16_t platform, uint16_t encoding, SfntCmap* out);

// Returns the glyph that the subtable maps the code point, or its own code, to, or 0 for none.
uint32_t sfntCmapGlyph(const SfntCmap& cmap, uint32_t codePoint);

// Calls `fn` with each code point that the subtable maps to a glyph other than 0, and that glyph, in increasing order
// of code point, until `fn` returns false. Each is the glyph that sfntCmapGlyph returns for the code point.
void sfntCmapEach(const SfntCmap& cmap, bool (*fn)(void* PR_NULLABLE context, uint32_t codePoint, uint32_t glyph),
    void* PR_NULLABLE context);

// The Unicode Variation Sequences subtable of the cmap table (format 14), which maps a base character and a variation
// selector to a glyph. The subtable was checked whole when it was opened, so a lookup reads only sorted, bounded
// records. Reading one changes nothing, so any number of threads may read it at once.
struct SfntCmapSequences {
    SfntTable subtable;             // empty for none, which maps no sequence
    uint32_t selectorCount;
};

// Opens the Unicode Variation Sequences subtable that the Unicode platform lists. Returns false and opens none if the
// face has no such subtable, or if the subtable is malformed, such as by a length or a count that runs past the table,
// records that are out of order or overlap, or a code point past U+10FFFF.
bool sfntCmapSequencesOpen(const Sfnt& sfnt, SfntCmapSequences* out);

// Returns how the subtable maps the sequence of `codePoint` and `selector`. For PrFontSequenceMapping_Variant, `glyph`
// is the glyph of the sequence. For the others, `glyph` is 0, and the Unicode subtable gives the base character's
// glyph.
PrFontSequenceGlyph sfntCmapSequenceGlyph(const SfntCmapSequences& sequences, uint32_t codePoint, uint32_t selector);

// The encodings that a color bitmap strike holds.
enum {
    SfntImageType_Png,
    SfntImageType_Jpeg,
    SfntImageType_Tiff,
    SfntImageType_Emjc,     // Apple's format of the images of Apple Color Emoji on iOS
};
typedef uint8_t SfntImageType;

// The image of a glyph from a color bitmap strike (sbix, or CBDT and CBLC).
struct SfntImage {
    const uint8_t* data;            // the encoded image, within the file
    uint32_t size;
    uint32_t width;                 // in pixels
    uint32_t height;
    float pixelsPerEm;              // the pixels per em of the strike

    // The corner of the top left pixel, in pixels from the origin of the glyph, with y down.
    float left;
    float top;

    // How `data` is encoded.
    SfntImageType type;

    // True if the glyph draws the image mirrored left to right, within the same place.
    bool mirrored;
};

// Gets the image of the glyph from the best strike for `pixelsPerEm`, among the strikes with an image of the glyph. The
// best is the smallest strike at least that large, or else the largest. Returns false if no strike has an image.
bool sfntGlyphImage(const Sfnt& sfnt, uint32_t glyph, float pixelsPerEm, SfntImage* out);

// Gets the SVG document that holds the glyph (OpenType SVG), and its index among the documents of the font. Returns
// false if no document holds it.
bool sfntGlyphSvg(const Sfnt& sfnt, uint32_t glyph, SfntTable* document, uint32_t* index);

// The result of sfntCoverageIndex for a glyph that the coverage does not list.
constexpr uint32_t kSfntCoverageMissing = 0xFFFFFFFFu;

// Returns the index of the glyph in an OpenType Coverage table, which indexes the records of the table that refers to
// it, or kSfntCoverageMissing. The caller checks the index against the number of records.
uint32_t sfntCoverageIndex(SfntTable coverage, uint32_t glyph);

// A subtable of a GSUB lookup that substitutes one glyph for one glyph: a single substitution (LookupType 1) or an
// alternate substitution (LookupType 3), reached through an extension lookup's subtable if it is one.
struct SfntSubstitution {
    SfntTable subtable;
    uint16_t type;
};

// The subtables that substitute one glyph for one glyph in the lookups of each GSUB feature, under every script and
// language system, in the order of the feature records and of their lookups. A face builds them once, so that finding a
// feature's glyph does not walk the feature list.
struct SfntFeatureSubstitutions {
    RawArray<uint32_t> tags;                // the features' tags, in increasing order
    RawArray<uint32_t> starts;              // by feature, its first subtable, and the number of subtables at the end
    RawArray<SfntSubstitution> subtables;
};

// Builds the substitutions of the face's GSUB features into `out`, which is empty.
void sfntFeatureSubstitutionsBuild(const Sfnt& sfnt, SfntFeatureSubstitutions* out);

// Frees the substitutions.
void sfntFeatureSubstitutionsReset(SfntFeatureSubstitutions* substitutions);

// Returns the glyph that the GSUB feature `feature` substitutes for the glyph by a single substitution, or the first
// alternate of an alternate substitution, in the first of its subtables that substitutes it, or the glyph itself if
// none does.
uint32_t sfntFeatureGlyph(const SfntFeatureSubstitutions& substitutions, uint32_t feature, uint32_t glyph);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
