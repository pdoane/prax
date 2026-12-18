#include "pr/jbig2.h"

int prTestJbig2CApi(void);

// Decodes an embedded page of 8 × 1 with no regions, which is white, through the C API, and returns zero if it is.
int prTestJbig2CApi(void) {
    static const uint8_t segments[] = {
        0, 0, 0, 1, 48, 0, 1, 0, 0, 0, 19,
        0, 0, 0, 8, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    };
    PrJbig2Decoder* decoder = NULL;
    if (prJbig2DecoderCreateEmbedded((PrByteView){NULL, 0}, (PrByteView){segments, sizeof(segments)}, NULL,
            &decoder) != PrStatus_Ok)
        return 1;
    PrJbig2PageBitmap page = {0};
    const PrStatus status = prJbig2DecoderReadPage(decoder, 0, &page);
    const int white = status == PrStatus_Ok && page.extent.x == 8 && page.extent.y == 1 && page.bytes[0] == 0;
    prJbig2DecoderDestroy(decoder);
    return white ? 0 : 1;
}
