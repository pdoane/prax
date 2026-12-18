// PostScript outlines: the Type 2 charstrings of CFF and CFF2, with the variations that CFF2 blends into them.

#pragma once

#include "pr/base.h"
#include "pr/geom.h"
#include "pr/raw_array.h"
#include "pr/string_view.h"

#include "font/src/outline.h"
#include "font/src/sfnt.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An INDEX of CFF: a count of items and the offsets of their data.
struct CffIndex {
    SfntTable table;                // the bytes from the INDEX's start
    uint32_t count;
    uint32_t offsetSize;
    uint32_t offsets;               // where the offsets start
    uint32_t data;                  // where the data starts, less one, as offsets count from 1
    uint32_t end;                   // the byte after the INDEX
};

// The private data of a font dictionary: its local subroutines, the variation data that its glyphs blend by, its widths
// and, in a CIDFont, its FontMatrix.
struct CffPrivate {
    CffIndex subrs;
    uint32_t vsindex;
    float defaultWidth;             // of a charstring that gives no width
    float nominalWidth;             // that a charstring's width is given against
    PrAffine2 fontMatrix;
    bool hasFontMatrix;
};

// The outline tables of a face: CFF, or CFF2 with variations.
struct CffFace {
    SfntTable table;
    bool cff2;
    CffIndex charStrings;
    CffIndex globalSubrs;
    RawArray<CffPrivate> privates;  // one for each font dictionary
    SfntTable fdSelect;             // empty if every glyph takes the first font dictionary
    uint32_t fdSelectCount;         // the glyphs that fdSelect maps
    SfntTable variations;           // the ItemVariationStore of CFF2, or empty
    SfntTable charset;              // CFF's charset, or empty for a predefined one
    SfntTable encoding;             // CFF's encoding, or empty for a predefined one
    CffIndex strings;               // CFF's String INDEX
    SfntTable name;                 // the name of the font, from the Name INDEX
    PrAffine2 fontMatrix;           // the FontMatrix of the top DICT, from font units to ems
    PrRect fontBBox;                // in font units with y up: top is the least y, bottom the greatest
    uint8_t charsetId;              // the predefined charset: 0 ISOAdobe, 1 Expert, 2 ExpertSubset
    uint8_t encodingId;             // the predefined encoding: 0 Standard, 1 Expert
    bool cid;                       // CFF's glyphs are named by CID, so seac does not apply
};

// Opens the CFF or CFF2 table of the face. Returns false if the face has neither, or its table does not parse.
bool cffOpen(const Sfnt& sfnt, CffFace* out);

// Opens a CFF or CFF2 table that is not in a face: a bare CFF font. Returns false if the table does not parse.
bool cffOpenTable(SfntTable table, bool cff2, CffFace* out);

// Frees what the face holds.
void cffReset(CffFace& face);

// Returns the number of glyphs of the face.
uint32_t cffGlyphCount(const CffFace& face);

// Returns the advance of the glyph in font units, as its charstring or its font dictionary gives it. Returns zero for
// CFF2, whose charstrings hold no widths.
float cffGlyphWidth(const CffFace& face, uint32_t glyph);

// Returns the FontMatrix of the glyph: the top DICT's, or in a CIDFont, that of the glyph's font dictionary.
PrAffine2 cffGlyphMatrix(const CffFace& face, uint32_t glyph);

// Returns the string of the SID: a standard string or one of the String INDEX. Returns the null view for none.
PrStringView cffString(const CffFace& face, uint32_t sid);

// Returns the SID that the charset gives the glyph, or in a CIDFont its CID. Returns 0 for glyph 0 and a glyph past the
// end.
uint32_t cffGlyphSid(const CffFace& face, uint32_t glyph);

// Returns the name of the glyph in a font whose glyphs are named, or the null view in a CIDFont or CFF2.
PrStringView cffGlyphName(const CffFace& face, uint32_t glyph);

// Returns the glyph that the font's encoding gives `code`, or 0 for none. A CIDFont and CFF2 have no encoding.
uint32_t cffEncodingGlyph(const CffFace& face, uint32_t code);

// Returns one more than the largest CID of a CIDFont, or 0 for a font whose glyphs are named.
uint32_t cffCidCount(const CffFace& face);

// Loads the outline of the glyph at the coordinates into `out`, which it replaces, in font units with y up. Returns
// false for a glyph past the end; a charstring that does not run to its end loads what it drew.
bool cffLoad(const CffFace& face, SfntCoords coords, uint32_t glyph, FontGlyphOutline* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
