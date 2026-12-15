// The encodings of simple fonts (ISO 32000-2, 9.6.5 and Annex D): the names of the glyphs that each code selects.

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The encodings of Annex D, and Symbol's and ZapfDingbats' built-in ones, which their fonts' programs give.
enum {
    PdfEncoding_Standard,
    PdfEncoding_MacRoman,
    PdfEncoding_WinAnsi,
    PdfEncoding_MacExpert,
    PdfEncoding_Symbol,
    PdfEncoding_ZapfDingbats,
    PdfEncoding_Count,
};
typedef uint8_t PdfEncoding;

// Returns the encoding that a name of /Encoding or /BaseEncoding names: StandardEncoding is not among them, as a font
// names it only by having no encoding. Returns PdfEncoding_Count for another name.
PdfEncoding pdfEncodingFromName(PrStringView name);

// Returns the name of the glyph that the encoding gives the code, or the null view for none.
PrStringView pdfEncodingGlyphName(PdfEncoding encoding, uint32_t code);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
