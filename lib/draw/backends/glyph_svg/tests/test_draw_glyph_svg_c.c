#include "pr/draw_glyph_svg.h"

int prTestDrawGlyphSvgCApi(void);

// Tests that the public header compiles as C. A decoder without codecs is created and destroyed.
int prTestDrawGlyphSvgCApi(void) {
    PrDrawGlyphDecoder* decoder = prDrawGlyphSvgCreate(NULL, NULL);
    int result = decoder == NULL;
    prDrawGlyphDecoderDestroy(decoder);
    return result;
}
