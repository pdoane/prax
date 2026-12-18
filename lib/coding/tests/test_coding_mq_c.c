#include "pr/coding_mq.h"

int prTestCodingMqCApi(void);

// Decodes a segment through the C API, and returns zero if the decoder stays within it.
int prTestCodingMqCApi(void) {
    static const uint8_t bytes[] = {0x84, 0xC7, 0x3B, 0xFC};
    PrCodingMqDecoder decoder;
    prCodingMqDecoderInit(&decoder, (PrByteView){bytes, sizeof(bytes)});
    PrCodingMqContext context = 0;
    uint32_t ones = 0;
    for (uint32_t i = 0; i < 64; ++i)
        ones += prCodingMqDecode(&decoder, &context);
    return decoder.next <= decoder.end && ones <= 64 ? 0 : 1;
}
