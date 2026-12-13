#include "pr/av1.h"

int prTestAv1CApi(void);

// The public header compiled as C. An av1C record is read, the limits have their defaults, and a temporal unit with no
// frame is refused.
int prTestAv1CApi(void) {
    static const uint8_t record[] = {0x81, 0x05, 0x4C, 0x00};
    PrByteView payload = {record, sizeof(record)};
    PrAv1Config config;
    int result = !prAv1ConfigRead(payload, &config);
    result |= config.level != 5 || config.bitDepth != 10 || config.subsampling.x != 1 || config.subsampling.y != 1;
    PrAv1Limits limits = prAv1LimitsDefault();
    result |= limits.pixels == 0;
    PrAv1Decoder* decoder = prAv1DecoderCreate(&limits);
    static const uint8_t delimiter[] = {0x12, 0x00};
    PrByteView obus = {delimiter, sizeof(delimiter)};
    PrAv1Picture picture;
    result |= prAv1DecoderDecode(decoder, config.obus, obus, 0, &picture) != PrStatus_InvalidData;
    prAv1DecoderDestroy(decoder);
    return result;
}
