// The substitute for a font whose program is not embedded or does not load (ISO 32000-2, 9.6.2.2, 9.8): the design that
// its name and its font descriptor describe, drawn in the font set that the host gives the document.
//
// The name says most: a standard font by its name or by the name of a font of the same metrics (Arial for Helvetica),
// the family that its first part names, and the weight, slope and width that its style words name. The descriptor says
// the rest: FontWeight, or for a name that says only Medium StemV, as PDFium estimates a weight from it; ItalicAngle;
// FontStretch; FontFamily; and the flags FixedPitch, Serif, Script, Italic and ForceBold. The words and families that
// are recognized are informed by pdf.js's standard_fonts.js (getStdFontMap, getNonStdFontMap, getSerifFonts) and
// PDFium's font mapper (core/fxge/cfx_fontmapper.cpp).

#pragma once

#include "pr/base.h"
#include "pr/font.h"
#include "pr/font_set.h"
#include "pr/string_view.h"

#include "pdf/src/pdf_standard_fonts.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The flags of a font descriptor (Table 121).
constexpr uint32_t kPdfFontFixedPitch = 1u << 0;
constexpr uint32_t kPdfFontSerif = 1u << 1;
constexpr uint32_t kPdfFontSymbolic = 1u << 2;
constexpr uint32_t kPdfFontScript = 1u << 3;
constexpr uint32_t kPdfFontItalic = 1u << 6;
constexpr uint32_t kPdfFontForceBold = 1u << 18;

// What a font says of its design. A value that the font does not give is zero.
struct PdfFontRequest {
    PrStringView name;                  // BaseFont, without a subset's tag
    PrStringView family;                // the descriptor's FontFamily
    uint32_t flags;
    float weight;                       // FontWeight
    float stemV;
    float italicAngle;
    float width;                        // FontStretch, as a percent of the normal width
};

// The kinds of design that a substitute is drawn from, each of which a standard family stands for.
enum {
    PdfFontClass_Sans,                  // Helvetica
    PdfFontClass_Serif,                 // Times
    PdfFontClass_Mono,                  // Courier
    PdfFontClass_Symbol,                // Symbol
    PdfFontClass_Dingbats,              // ZapfDingbats
};
typedef uint8_t PdfFontClass;

// The design that a request describes.
struct PdfFontDesign {
    PdfFontClass fontClass;

    // The standard font that the name stands for, by its own name or that of a font of its metrics, whose metrics and
    // encoding stand for the font's where it does not give them; null for another.
    const PdfStandardFont* PR_NULLABLE standard;

    // The family that the name names, without its style words, for a host that has it: words separated by spaces, as a
    // family's name is.
    char family[64];

    float weight;
    bool italic;
    float width;                        // percent
};

// Returns the design that the request describes.
PdfFontDesign pdfFontDesign(const PdfFontRequest& request);

// Returns the font of `fonts` that draws the design of the request, with a reference that the caller owns, or null if
// the set has none: unless the name stands for a standard font, the family that the name or FontFamily names if the set
// has it; for a CIDFont of a CJK character collection, whose `script` is not Zzzz, the family that the set falls back
// to for that script's text, since the families that stand for the standard fonts have none of its glyphs; else the
// standard family of its class.
const PrFont* PR_NULLABLE pdfFontSubstitute(PrFontSet* fonts, const PdfFontRequest& request,
    const PdfFontDesign& design, PrScript script);

// Returns the font of `fonts` that is the font the request names, with a reference that the caller owns, or null if the
// set has none: a face of the family that the name names whose PostScript name is the name, a comma for a hyphen, or
// whose family is that family. A family that stands for it under another name (an alias, a fallback) is not the font,
// whose glyph indices are its own.
const PrFont* PR_NULLABLE pdfFontNamed(PrFontSet* fonts, const PdfFontRequest& request, const PdfFontDesign& design);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
