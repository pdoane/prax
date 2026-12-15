// Glyph names: the text that a font's names for its glyphs stand for, as the Adobe Glyph List Specification maps them.
//
// https://github.com/adobe-type-tools/agl-specification

#pragma once

#include "pr/base.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The glyph lists that a glyph name is read by.
enum {
    PrFontGlyphNames_Agl,               // the Adobe Glyph List
    PrFontGlyphNames_ZapfDingbats,      // the ITC Zapf Dingbats list, then the Adobe Glyph List
};
typedef uint8_t PrFontGlyphNames;

// Writes to `out` the code points that the glyph name stands for, as the Adobe Glyph List Specification maps them, and
// returns how many there are: the name up to its first period, as components separated by underscores, each a name of
// the list or of the forms uniXXXX... and uXXXX[XX]. Writes no more than `capacity`. Returns zero for a name that maps
// to nothing.
uint32_t prFontGlyphNameCodePoints(PrStringView name, PrFontGlyphNames names, uint32_t* PR_NULLABLE out, uint32_t capacity);

// Returns the name of the glyph at `index` of the standard Macintosh glyph order, the 258 glyphs that a post table of
// format 1 names and that format 2 refers to by index, or the empty view past them. Fonts of the Windows and Macintosh
// core families, such as Arial and Times New Roman, place these glyphs first in this order.
PrStringView prFontMacGlyphName(uint32_t index);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
