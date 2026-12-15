// AV1 sequences, the parser of frames, and pictures.

#include "pr/av1.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/memory.h"

#include "av1/src/av1_decoder.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_walk.h"

namespace pr_impl {

namespace {

// Finds the first sequence header OBU of `bytes` and reads it into `*out`. Returns NotFound if `bytes` has none.
PrStatus findSequenceHeader(PrByteView bytes, PrAv1SequenceHeader* out) {
    Av1ObuReader reader = {.bytes = bytes};
    for (;;) {
        Av1Obu obu = {};
        const PrStatus read = av1ObuRead(reader, &obu);
        if (read != PrStatus_Ok)
            return read;
        if (obu.header.type == Av1ObuType_SequenceHeader)
            return av1SequenceHeaderRead(obu.payload, out);
    }
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

// C opaque types
struct PrAv1Parser : Av1Walk {};
struct PrAv1Decoder : Av1Decoder {};

bool prAv1ConfigRead(PrByteView payload, PrAv1Config* out) {
    // The marker and version, then the fields of the sequence header's first operating point and color config.
    if (payload.size < 4 || payload.data[0] != 0x81)
        return false;
    const uint8_t* p = payload.data;
    const bool highBitdepth = (p[2] & 0x40) != 0;
    const bool twelveBit = (p[2] & 0x20) != 0;
    *out = PrAv1Config{
        .profile = uint8_t(p[1] >> 5),
        .level = uint8_t(p[1] & 0x1F),
        .tier = uint8_t(p[2] >> 7),
        .bitDepth = uint8_t(!highBitdepth ? 8 : twelveBit ? 12 : 10),
        .monochrome = (p[2] & 0x10) != 0,
        .subsampling = {uint32_t(p[2] >> 3) & 1, uint32_t(p[2] >> 2) & 1},
        .chromaSamplePosition = uint8_t(p[2] & 3),
        .initialPresentationDelay = uint8_t((p[3] & 0x10) != 0 ? (p[3] & 0xF) + 1 : 0),
        .obus = {p + 4, payload.size - 4},
    };
    return true;
}

PrStatus prAv1SequenceHeaderRead(PrByteView config, PrByteView obus, PrAv1SequenceHeader* out) {
    *out = {};
    const PrStatus status = findSequenceHeader(config, out);
    if (status != PrStatus_NotFound)
        return status;
    return findSequenceHeader(obus, out);
}

PrAv1Parser* prAv1ParserCreate(void) {
    return allocZeroed<PrAv1Parser>();
}

void prAv1ParserDestroy(PrAv1Parser* PR_NULLABLE parser) {
    if (parser == nullptr)
        return;
    av1WalkFree(*parser);
    prMemoryFree(parser);
}

void prAv1ParserForget(PrAv1Parser* parser) {
    av1WalkForget(*parser);
}

void prAv1ParserBegin(PrAv1Parser* parser, PrByteView config, PrByteView obus, uint32_t operatingPoint) {
    av1WalkBegin(*parser, config, obus, operatingPoint);
}

PrStatus prAv1ParserNext(PrAv1Parser* parser, PrAv1Frame* out) {
    *out = {};
    const PrStatus status = av1WalkNext(*parser);
    if (status != PrStatus_Ok)
        return status;
    *out = PrAv1Frame{
        .sequence = &parser->sequence,
        .header = &parser->header,
        .headerOffset = parser->headerOffset,
        .temporalId = parser->headerObu.temporalId,
        .spatialId = parser->headerObu.spatialId,
        .tiles = parser->tiles.count != 0 ? parser->tiles.data : nullptr,
        .tileCount = parser->tiles.count,
    };
    for (uint32_t i = 0; i < uint32_t(kPrAv1NumRefFrames); ++i)
        out->references[i] = &parser->references.frames[i];
    return PrStatus_Ok;
}

PrAv1Limits prAv1LimitsDefault(void) {
    return PrAv1Limits{.pixels = 64u * 1024u * 1024u, .workingBytes = 1024u * 1024u * 1024u};
}

uint64_t prAv1DecoderWorkingBytes(const PrAv1SequenceHeader* sequence) {
    return av1DecoderWorkingBytes(*sequence);
}

PrAv1Decoder* prAv1DecoderCreate(const PrAv1Limits* PR_NULLABLE limits) {
    PrAv1Decoder* decoder = allocZeroed<PrAv1Decoder>();
    decoder->limits = limits != nullptr ? *limits : prAv1LimitsDefault();
    decoder->budget.limit = decoder->limits.workingBytes;
    return decoder;
}

void prAv1DecoderDestroy(PrAv1Decoder* PR_NULLABLE decoder) {
    if (decoder == nullptr)
        return;
    av1DecoderReset(*decoder);
    prMemoryFree(decoder);
}

PrStatus prAv1DecoderDecode(PrAv1Decoder* decoder, PrByteView config, PrByteView obus, uint32_t operatingPoint,
        PrAv1Picture* out) {
    *out = {};
    const PrStatus status = av1DecoderDecode(*decoder, config, obus, operatingPoint);
    if (status != PrStatus_Ok)
        return status;
    const PrAv1SequenceHeader& sequence = decoder->walk.sequence;
    const PrAv1ColorConfig& color = sequence.color;
    const PrAv1FrameHeader& header = decoder->walk.header;
    PR_ASSERT(decoder->output != nullptr);
    const Av1FrameBuffer& frame = *decoder->output;
    *out = PrAv1Picture{
        .extent = {header.upscaledWidth, header.frameHeight},
        .renderExtent = {header.renderWidth, header.renderHeight},
        .color = color,
        .spatialId = decoder->walk.headerObu.spatialId,
        .sampleBytes = uint8_t(frame.format.sampleBytes),
    };
    for (uint32_t plane = 0; plane < color.planeCount; ++plane) {
        const uint32_t subX = plane == 0 ? 0 : color.subsamplingX;
        const uint32_t subY = plane == 0 ? 0 : color.subsamplingY;
        out->planes[plane] = PrAv1Plane{
            .bytes = frame.planes[plane].bytes,
            .stride = size_t(frame.planes[plane].stride) * frame.format.sampleBytes,
            .extent = {(header.upscaledWidth + subX) >> subX, (header.frameHeight + subY) >> subY},
        };
    }
    return PrStatus_Ok;
}
