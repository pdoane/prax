// Fonts (ISO 32000-2, 9.5 to 9.10): a font dictionary read into what showing text needs of it. Each code of a string is
// a character whose glyph, width and text the font gives.
//
// A simple font (Type1, MMType1, TrueType) selects glyphs by its encoding and the rules of its program's kind, and a
// composite font (Type0) by its CMap and its CIDFont's CID-to-glyph map. A Type 3 font names the glyph procedure of
// each code. A font whose program is not embedded, or does not load, is drawn in a substitute from the document's font
// set, chosen by its name and its descriptor, and each glyph is scaled to the width that the font gives it. A
// character's text is found as 9.10.2 orders it: its ToUnicode entry; for a simple font, the Unicode of its glyph name
// by the Adobe Glyph List; for a composite font, the Unicode of its CID by its character collection's CMap to Unicode,
// the collection that its CMap declares, or else its CIDFont.

#pragma once

#include "pr/base.h"
#include "pr/font.h"
#include "pr/font_set.h"
#include "pr/geom.h"
#include "pr/pdf.h"
#include "pr/pdf_file.h"
#include "pr/raw_array.h"

#include "pdf/src/pdf_cmap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

struct PdfDocument;

// The kinds of font.
enum {
    PdfFontKind_Simple,
    PdfFontKind_Type3,
    PdfFontKind_Composite,
};
typedef uint8_t PdfFontKind;

// A character of a string: its code, and what the font draws for it. Displacements and positions are in text space at a
// font size of one, before the horizontal scaling.
struct PdfFontChar {
    uint32_t code;
    uint32_t bytes;                     // of the code in the string
    uint32_t cid;                       // the CID that a composite font's encoding maps the code to
    uint16_t glyph;                     // the program's glyph, 0 for none
    bool wordSpace;                     // a single-byte code 32, to which word spacing applies (9.3.3)
    PrVec2 displacement;                // w0 and w1 (9.2.4): horizontal for horizontal writing, vertical otherwise
    PrVec2 origin;                      // vertical writing: the position vector v, from the vertical origin

    // A substitute's glyph fitted to the width that the font gives: compressed horizontally if it is wider, and moved
    // right to center it if it is narrower. Text space at a font size of one, before the horizontal scaling.
    float scaleX;
    float offsetX;
    uint32_t text[kPdfCMapMaxCodePoints];
    uint32_t textCount;
};

// A font, which any number of threads may read at once.
struct PdfFont {
    PdfFontKind kind;
    const PrFont* PR_NULLABLE program;  // what the glyphs are drawn from; null for Type 3, or when none could be found
    bool substituted;                   // the program substitutes for one that is not embedded or does not load
    bool vertical;                      // a composite font of vertical writing (WMode 1)
    PrAffine2 matrix;                   // Type 3: glyph space to text space

    // Type 3: the dictionary of glyph procedures and the resources that they are interpreted with.
    PrPdfValue charProcs;
    PrPdfValue resources;

    // Simple and Type 3 fonts, by code: the glyph, the name that the encoding gives, whether a width is given, and the
    // width in text space.
    uint16_t glyphs[256];
    PrStringView names[256];            // static, or the file's own, which outlives the font
    float widths[256];
    float scales[256];                  // of a substitute's glyphs to `widths`, as PdfFontChar::scaleX
    float offsets[256];                 // as PdfFontChar::offsetX

    // Composite fonts.
    PdfCMap encoding;
    RawArray<uint16_t> cidToGid;        // a CIDFontType2's map, or empty for the identity
    bool cidIdentity;
    struct Widths {
        uint32_t first;
        uint32_t last;
        float value[3];                 // w, or w1y, vx and vy for vertical widths
    };
    RawArray<Widths> horizontal;        // sorted by first
    RawArray<Widths> verticalWidths;
    float defaultWidth;                 // DW, in text space
    float defaultVertical[2];           // DW2: the position vector's y and w1, in text space

    bool hasToUnicode;
    PdfCMap toUnicode;
    PdfCMap collection;                 // the CMap from the CIDs of the character collection to Unicode, if read
                                        // (<registry>-<ordering>-UCS2)
    bool hasCollection;

    // A substitute for a CIDFontType2 of no character collection, whose CIDs select glyphs of the font that it names: a
    // glyph of the standard Macintosh order stands for that order's character, since the TrueType fonts that such
    // CIDFonts name (Arial, Times New Roman, Verdana, Tahoma, Gill Sans and the like) begin with its 258 glyphs.
    bool macGlyphOrder;

    bool zapfDingbats;                  // names map by the Zapf Dingbats list
};

// Reads the font of `dictionary`, resolved, and draws substitutes from `fonts`. Diagnoses what is damaged or missing
// about `object`, and reads what it can. Returns null for a dictionary that is no font.
PdfFont* PR_NULLABLE pdfFontCreate(PrPdfFile* file, const PrPdfValue& dictionary, uint32_t object,
    PrFontSet* PR_NULLABLE fonts, PrPdfDiagnostics* PR_NULLABLE diagnostics);
void pdfFontDestroy(PdfFont* PR_NULLABLE font);

// Reads the character at the start of the `size` bytes at `data`, and returns its bytes, at least one if `size` is not
// zero.
uint32_t pdfFontNext(const PdfFont& font, const uint8_t* data, size_t size, PdfFontChar* out);

// Returns the glyph procedure of a Type 3 font's code, resolved, and its object, or null if it has none.
PrPdfValue pdfFontCharProc(PrPdfFile* file, const PdfFont& font, uint32_t code, uint32_t* object);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
