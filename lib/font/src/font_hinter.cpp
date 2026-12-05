// Font hinters: the backends that fit glyph outlines to the pixel grid of the size at which they are drawn.

#include "pr/font_hinter.h"

#include "pr/assert.h"
#include "pr/font_hinter_backend.h"

void prFontHinterDestroy(PrFontHinter* PR_NULLABLE hinter) {
    if (hinter != nullptr && hinter->destroyFn != nullptr)
        hinter->destroyFn(hinter);
}

bool prFontHinterOutline(PrFontHinter* hinter, const PrFont* font, uint16_t glyph, float pixelsPerEm,
        PrFontHinting hinting, float embolden, PrPath* out) {
    PR_ASSERT(hinting != PrFontHinting_None && pixelsPerEm > 0);
    return hinter->outlineFn(hinter, font, glyph, pixelsPerEm, hinting, embolden, out);
}

bool prFontHinterAdvance(PrFontHinter* hinter, const PrFont* font, uint16_t glyph, float pixelsPerEm,
        PrFontHinting hinting, float* out) {
    PR_ASSERT(hinting != PrFontHinting_None && pixelsPerEm > 0);
    return hinter->advanceFn(hinter, font, glyph, pixelsPerEm, hinting, out);
}

void prFontHinterForget(PrFontHinter* hinter, uint64_t fontId) {
    if (hinter->forgetFn != nullptr)
        hinter->forgetFn(hinter, fontId);
}
