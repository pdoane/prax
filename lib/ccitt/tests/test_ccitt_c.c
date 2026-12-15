#include "pr/ccitt.h"

int prTestCcittCApi(void);

// Decodes a row of T.6 through the C API, a vertical mode against the white row above, and returns zero if it is white.
int prTestCcittCApi(void) {
    static const uint8_t bytes[] = {0x80};
    PrCcittOptions options = prCcittOptionsDefault();
    options.coding = PrCcittCoding_TwoDimensional;
    options.columns = 8;
    PrCcittDecoder* decoder = NULL;
    if (prCcittDecoderCreate((PrByteView){bytes, sizeof(bytes)}, &options, &decoder) != PrStatus_Ok)
        return 1;
    uint8_t row = 0;
    PrStatus status = prCcittDecoderReadRow(decoder, &row);
    prCcittDecoderDestroy(decoder);
    return status == PrStatus_Ok && row == 0xFF ? 0 : 1;
}
