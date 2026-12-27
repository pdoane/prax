#include "pr/text_backend.h"

#include "pr/unicode.h"
#include "pr/utf8.h"

#include "text/src/text.h"

using namespace pr_impl;

void prTextGlyphBufferDropIgnorables(PrTextGlyphBuffer* buffer, uint32_t first, const PrTextRun* run) {
    RawArray<PrTextGlyph>& glyphs = buffer->glyphs;
    uint32_t kept = first;
    for (uint32_t i = first; i < glyphs.count; ++i) {
        const PrTextGlyph& glyph = glyphs.data[i];
        uint32_t codePoint = 0;
        if (glyph.advance.x == 0 && glyph.advance.y == 0 && glyph.cluster < run->text.size)
            prWtf8Decode(run->text, glyph.cluster, &codePoint);
        if ((prUnicodeFlags(codePoint) & PrUnicodeFlag_DefaultIgnorable) == 0)
            glyphs.data[kept++] = glyph;
    }
    glyphs.count = kept;
}
