// The MQ decoder: the adaptive binary arithmetic decoder of JBIG2 (ITU-T T.88, Annex E) and JPEG 2000 (ITU-T T.800,
// Annex C), which define the same coder. A decoder reads one coded segment, and a context of the caller's adapts its
// probability as it decodes. The decoding is inline, because a decoder makes one call for each binary decision.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The state of a context: its index in the probability estimation table (T.800, Table C.2), times two, plus its more
// probable symbol. Zero is the initial state of every context, index 0 with a more probable symbol of 0.
typedef uint8_t PrCodingMqContext;

// The state that a context sets with its index and its more probable symbol, as JPEG 2000's uniform and run-length
// contexts start (T.800, Table D.7).
static inline PrCodingMqContext prCodingMqContextMake(uint32_t index, uint32_t mps) {
    return (PrCodingMqContext)(index * 2 + mps);
}

// A row of the probability estimation table, for a context in one state: the probability of the less probable symbol,
// Qe, and the states that the context takes after it decodes each symbol, the switch of the more probable symbol folded
// in.
typedef struct PrCodingMqState {
    uint16_t qe;
    PrCodingMqContext nextMps;
    PrCodingMqContext nextLps;
} PrCodingMqState;

// The probability estimation table (T.800, Table C.2), by context state.
PR_CONSTANT PrCodingMqState kPrCodingMqStates[94] = {
    {0x5601, 2, 3}, {0x5601, 3, 2}, {0x3401, 4, 12}, {0x3401, 5, 13}, {0x1801, 6, 18}, {0x1801, 7, 19},
    {0x0AC1, 8, 24}, {0x0AC1, 9, 25}, {0x0521, 10, 58}, {0x0521, 11, 59}, {0x0221, 76, 66}, {0x0221, 77, 67},
    {0x5601, 14, 13}, {0x5601, 15, 12}, {0x5401, 16, 28}, {0x5401, 17, 29}, {0x4801, 18, 28}, {0x4801, 19, 29},
    {0x3801, 20, 28}, {0x3801, 21, 29}, {0x3001, 22, 34}, {0x3001, 23, 35}, {0x2401, 24, 36}, {0x2401, 25, 37},
    {0x1C01, 26, 40}, {0x1C01, 27, 41}, {0x1601, 58, 42}, {0x1601, 59, 43}, {0x5601, 30, 29}, {0x5601, 31, 28},
    {0x5401, 32, 28}, {0x5401, 33, 29}, {0x5101, 34, 30}, {0x5101, 35, 31}, {0x4801, 36, 32}, {0x4801, 37, 33},
    {0x3801, 38, 34}, {0x3801, 39, 35}, {0x3401, 40, 36}, {0x3401, 41, 37}, {0x3001, 42, 38}, {0x3001, 43, 39},
    {0x2801, 44, 38}, {0x2801, 45, 39}, {0x2401, 46, 40}, {0x2401, 47, 41}, {0x2201, 48, 42}, {0x2201, 49, 43},
    {0x1C01, 50, 44}, {0x1C01, 51, 45}, {0x1801, 52, 46}, {0x1801, 53, 47}, {0x1601, 54, 48}, {0x1601, 55, 49},
    {0x1401, 56, 50}, {0x1401, 57, 51}, {0x1201, 58, 52}, {0x1201, 59, 53}, {0x1101, 60, 54}, {0x1101, 61, 55},
    {0x0AC1, 62, 56}, {0x0AC1, 63, 57}, {0x09C1, 64, 58}, {0x09C1, 65, 59}, {0x08A1, 66, 60}, {0x08A1, 67, 61},
    {0x0521, 68, 62}, {0x0521, 69, 63}, {0x0441, 70, 64}, {0x0441, 71, 65}, {0x02A1, 72, 66}, {0x02A1, 73, 67},
    {0x0221, 74, 68}, {0x0221, 75, 69}, {0x0141, 76, 70}, {0x0141, 77, 71}, {0x0111, 78, 72}, {0x0111, 79, 73},
    {0x0085, 80, 74}, {0x0085, 81, 75}, {0x0049, 82, 76}, {0x0049, 83, 77}, {0x0025, 84, 78}, {0x0025, 85, 79},
    {0x0015, 86, 80}, {0x0015, 87, 81}, {0x0009, 88, 82}, {0x0009, 89, 83}, {0x0005, 90, 84}, {0x0005, 91, 85},
    {0x0001, 90, 86}, {0x0001, 91, 87}, {0x5601, 92, 92}, {0x5601, 93, 93},
};

// A decoder of one coded segment. Its registers are those of T.800, C.3: the code register C, the interval A, and the
// count of bits that C holds before it reads another byte. Past the segment's end, it reads 0xFF bytes, as the decoder
// of either standard reads a marker.
typedef struct PrCodingMqDecoder {
    const uint8_t* PR_NULLABLE next;   // the byte that the decoder reads next
    const uint8_t* PR_NULLABLE end;
    uint32_t c;
    uint32_t a;
    int32_t ct;
} PrCodingMqDecoder;

// Returns the byte at `at` of the decoder's segment, or 0xFF past its end.
static inline uint32_t prCodingMqDecoderByte(const PrCodingMqDecoder* decoder, const uint8_t* PR_NULLABLE at) {
    return at < decoder->end ? *at : 0xFFu;
}

// Reads the next byte into C (T.800, C.3.4, BYTEIN). A 0xFF followed by a byte above 0x8F is a marker, which the
// decoder does not pass: it feeds 1 bits from there on.
static inline void prCodingMqDecoderReadByte(PrCodingMqDecoder* decoder) {
    if (prCodingMqDecoderByte(decoder, decoder->next) == 0xFF) {
        uint32_t following = prCodingMqDecoderByte(decoder, decoder->next + 1);
        if (following > 0x8F) {
            decoder->c += 0xFF00;
            decoder->ct = 8;
        } else {
            ++decoder->next;
            decoder->c += following << 9;
            decoder->ct = 7;
        }
    } else {
        ++decoder->next;
        decoder->c += prCodingMqDecoderByte(decoder, decoder->next) << 8;
        decoder->ct = 8;
    }
}

// Starts decoding the segment in `bytes`, which must stay valid while the decoder reads it (T.800, C.3.5, INITDEC).
static inline void prCodingMqDecoderInit(PrCodingMqDecoder* decoder, PrByteView bytes) {
    decoder->next = bytes.data;
    decoder->end = bytes.data + bytes.size;
    decoder->c = prCodingMqDecoderByte(decoder, decoder->next) << 16;
    prCodingMqDecoderReadByte(decoder);
    decoder->c <<= 7;
    decoder->ct -= 7;
    decoder->a = 0x8000;
}

// Decodes one binary decision in `*context`, and moves the context to its next state (T.800, C.3.2, DECODE, with C.3.3,
// RENORMD).
static inline uint32_t prCodingMqDecode(PrCodingMqDecoder* decoder, PrCodingMqContext* context) {
    const PrCodingMqState state = kPrCodingMqStates[*context];
    const uint32_t qe = state.qe;
    const uint32_t mps = *context & 1u;
    uint32_t bit;
    decoder->a -= qe;
    if ((decoder->c >> 16) < qe) {
        // The less probable symbol's subinterval, which conditional exchange may give to the more probable one.
        if (decoder->a < qe) {
            bit = mps;
            *context = state.nextMps;
        } else {
            bit = mps ^ 1u;
            *context = state.nextLps;
        }
        decoder->a = qe;
    } else {
        decoder->c -= qe << 16;
        if ((decoder->a & 0x8000) != 0)
            return mps;
        if (decoder->a < qe) {
            bit = mps ^ 1u;
            *context = state.nextLps;
        } else {
            bit = mps;
            *context = state.nextMps;
        }
    }
    do {
        if (decoder->ct == 0)
            prCodingMqDecoderReadByte(decoder);
        decoder->a <<= 1;
        decoder->c <<= 1;
        --decoder->ct;
    } while ((decoder->a & 0x8000) == 0);
    return bit;
}

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
