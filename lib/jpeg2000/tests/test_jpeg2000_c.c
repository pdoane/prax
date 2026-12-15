#include "pr/jpeg2000.h"

int prTestJpeg2000CApi(void);

// Opens bytes that are neither a codestream nor a file through the C API, and returns zero if it declines them.
int prTestJpeg2000CApi(void) {
    static const uint8_t bytes[] = {0xFF, 0xD8, 0xFF, 0xE0};
    PrJpeg2000Decoder* decoder = NULL;
    const PrStatus status = prJpeg2000DecoderCreate((PrByteView){bytes, sizeof(bytes)}, NULL, &decoder);
    return status == PrStatus_NotSupported && decoder == NULL && !prJpeg2000HasSignature((PrByteView){bytes, 4}) ? 0 : 1;
}
