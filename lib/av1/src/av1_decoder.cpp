// The decoding of an AV1 temporal unit.

#include "av1/src/av1_decoder.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/min_max.h"

#include "av1/src/av1_bits.h"
#include "av1/src/av1_cdef.h"
#include "av1/src/av1_loop_filter.h"
#include "av1/src/av1_superres.h"

namespace pr_impl {

namespace {

// Walks the temporal unit to the first frame that it shows, which the decoder decodes. Each frame must be a frame
// without references within the limits: a frame that predicts from frames before its temporal unit predicts from
// others, and is not a still image's.
PrStatus readShownFrame(Av1Decoder& decoder) {
    Av1Walk& walk = decoder.walk;
    for (;;) {
        PrStatus status = av1WalkNext(walk);
        if (status == PrStatus_NotFound)
            return PrStatus_InvalidData;
        if (status == PrStatus_InvalidState)
            return PrStatus_NotSupported;
        if (status != PrStatus_Ok)
            return status;
        const PrAv1FrameHeader& header = walk.header;
        const bool intra = header.frameType == PrAv1FrameType_Key || header.frameType == PrAv1FrameType_IntraOnly;
        if (header.showExistingFrame || !intra)
            return PrStatus_NotSupported;
        const uint64_t height = header.frameHeight;
        if (uint64_t(header.frameWidth) * height > decoder.limits.pixels ||
                uint64_t(header.upscaledWidth) * height > decoder.limits.pixels)
            return PrStatus_Limit;
        if (header.showFrame)
            return PrStatus_Ok;
    }
}

// Allocates `frame` at the frame's upscaled extent, which is the extent of each stage after upscaling.
PrStatus allocateUpscaled(Av1Decoder& decoder, Av1FrameBuffer& frame) {
    return av1FrameAllocate(frame, decoder.walk.header.upscaledWidth, decoder.walk.header.frameHeight,
        av1FrameFormat(decoder.walk.sequence.color), decoder.budget);
}

// Returns the stages' scratch storage, which the decoder allocates the first time that a stage needs it. Returns null
// if the storage does not fit the budget.
Av1StageScratch* PR_NULLABLE reserveScratch(Av1Decoder& decoder) {
    if (decoder.scratch == nullptr && av1BudgetTake(decoder.budget, sizeof(Av1StageScratch)))
        decoder.scratch = alloc<Av1StageScratch>();
    return decoder.scratch;
}

// Runs the stages after tile decoding (AV1 7.4, 7.18), each on the frame that the stage before it wrote.
PrStatus filterFrame(Av1Decoder& decoder) {
    const PrAv1FrameHeader& header = decoder.walk.header;
    const PrAv1ColorConfig& color = decoder.walk.sequence.color;
    if (av1LoopFilterIsOn(header))
        av1LoopFilter(decoder.current, decoder.state, header, color);
    // Loop restoration reads the loop filtered frame at the boundaries of its stripes, which CDEF then overwrites.
    if (header.restoration.usesLr) {
        // The boundaries' chroma planes have as many rows as luma's, so they are laid out without vertical subsampling.
        Av1FrameFormat format = av1FrameFormat(color);
        format.subsamplingY = 0;
        const PrStatus status = av1FrameAllocate(decoder.boundaries, header.upscaledWidth,
            av1RestorationBoundaryRows(header), format, decoder.budget);
        if (status != PrStatus_Ok)
            return status;
        av1RestorationSaveBoundaries(decoder.boundaries, decoder.current, header, color);
    }
    Av1FrameBuffer* frame = &decoder.current;
    if (av1CdefIsOn(header, color.planeCount))
        av1Cdef(decoder.current, decoder.state, header, color);
    if (header.useSuperres) {
        const PrStatus status = allocateUpscaled(decoder, decoder.upscaled);
        if (status != PrStatus_Ok)
            return status;
        av1Superres(decoder.upscaled, *frame, header, color);
        frame = &decoder.upscaled;
    }
    if (header.restoration.usesLr) {
        Av1StageScratch* scratch = reserveScratch(decoder);
        if (scratch == nullptr)
            return PrStatus_Limit;
        av1Restoration(*frame, decoder.boundaries, decoder.state, header, color, scratch->restoration);
    }
    if (av1FilmGrainIsOn(header, color)) {
        Av1StageScratch* scratch = reserveScratch(decoder);
        if (scratch == nullptr)
            return PrStatus_Limit;
        av1FilmGrain(*frame, header, color, scratch->filmGrain);
    }
    decoder.output = frame;
    return PrStatus_Ok;
}

// Frees each store of the decoder that the frame does not need, or needs at another size, before the frame allocates
// any, so that the decoder never holds more than the storage of one frame.
void releaseUnfit(Av1Decoder& decoder) {
    const PrAv1FrameHeader& header = decoder.walk.header;
    const PrAv1ColorConfig& color = decoder.walk.sequence.color;
    const Av1FrameFormat format = av1FrameFormat(color);
    Av1FrameFormat boundaryFormat = format;
    boundaryFormat.subsamplingY = 0;
    const uint32_t superblock = decoder.walk.sequence.use128x128Superblock ? 128 : 64;
    const uint64_t current =
        av1FrameBytes(alignUp(header.frameWidth, superblock), alignUp(header.frameHeight, superblock), format);
    const uint64_t upscaled = header.useSuperres ? av1FrameBytes(header.upscaledWidth, header.frameHeight, format) : 0;
    uint64_t boundaries = 0;
    if (header.restoration.usesLr)
        boundaries = av1FrameBytes(header.upscaledWidth, av1RestorationBoundaryRows(header), boundaryFormat);
    if (av1FrameStateBytes(header, color) != decoder.state.capacity)
        av1FrameStateFree(decoder.state, decoder.budget);
    if (av1TileDecoderBytes(header) != decoder.tileDecoder.capacity)
        av1TileDecoderFree(decoder.tileDecoder, decoder.budget);
    if (current != decoder.current.capacity)
        av1FrameFree(decoder.current, decoder.budget);
    if (upscaled != decoder.upscaled.capacity)
        av1FrameFree(decoder.upscaled, decoder.budget);
    if (boundaries != decoder.boundaries.capacity)
        av1FrameFree(decoder.boundaries, decoder.budget);
    if (decoder.scratch != nullptr && !header.restoration.usesLr && !av1FilmGrainIsOn(header, color)) {
        prMemoryFree(decoder.scratch);
        av1BudgetGive(decoder.budget, sizeof(Av1StageScratch));
        decoder.scratch = nullptr;
    }
}

// Decodes the frame that the decoder's header and tiles describe.
PrStatus decodeFrame(Av1Decoder& decoder) {
    const PrAv1SequenceHeader& sequence = decoder.walk.sequence;
    const PrAv1FrameHeader& header = decoder.walk.header;
    releaseUnfit(decoder);
    PrStatus status = av1FrameStateAllocate(decoder.state, header, sequence.color, decoder.budget);
    if (status != PrStatus_Ok)
        return status;
    // Blocks extend past the frame's edge to whole superblocks, and prediction writes them whole.
    const uint32_t superblock = sequence.use128x128Superblock ? 128 : 64;
    const PrAv1ColorConfig& color = sequence.color;
    status = av1FrameAllocate(decoder.current, alignUp(header.frameWidth, superblock),
        alignUp(header.frameHeight, superblock), av1FrameFormat(color), decoder.budget);
    if (status != PrStatus_Ok)
        return status;
    status = av1TileDecoderAllocate(decoder.tileDecoder, header, decoder.budget);
    if (status != PrStatus_Ok)
        return status;
    Av1Reconstructor reconstructor = {.frame = &decoder.current, .sequence = &sequence, .header = &header};
    for (uint32_t i = 0; i < decoder.walk.tiles.count; ++i) {
        status = av1TileDecode(decoder.tileDecoder, decoder.walk.tiles.data[i], sequence, header, decoder.state,
            reconstructor);
        if (status != PrStatus_Ok)
            return status;
    }
    return filterFrame(decoder);
}

} // namespace

void av1DecoderReset(Av1Decoder& decoder) {
    av1FrameFree(decoder.current, decoder.budget);
    av1FrameFree(decoder.upscaled, decoder.budget);
    av1FrameFree(decoder.boundaries, decoder.budget);
    if (decoder.scratch != nullptr) {
        prMemoryFree(decoder.scratch);
        av1BudgetGive(decoder.budget, sizeof(Av1StageScratch));
        decoder.scratch = nullptr;
    }
    av1TileDecoderFree(decoder.tileDecoder, decoder.budget);
    av1FrameStateFree(decoder.state, decoder.budget);
    av1WalkFree(decoder.walk);
    decoder.output = nullptr;
}

uint64_t av1DecoderWorkingBytes(const PrAv1SequenceHeader& sequence) {
    // The largest frame, with every stage running, the deltas of its loop filter coded, and loop restoration in units
    // of the smallest size in every plane.
    const PrAv1ColorConfig& color = sequence.color;
    const uint32_t width = sequence.maxFrameWidth;
    const uint32_t height = sequence.maxFrameHeight;
    PrAv1FrameHeader header = {};
    header.frameWidth = width;
    header.upscaledWidth = width;
    header.frameHeight = height;
    header.miCols = 2 * ((width + 7) >> 3);
    header.miRows = 2 * ((height + 7) >> 3);
    header.delta.lfPresent = true;
    for (uint32_t plane = 0; plane < 3; ++plane) {
        header.restoration.types[plane] = PrAv1RestorationType_Wiener;
        header.restoration.unitSizes[plane] = uint16_t(uint32_t(kAv1RestorationTilesizeMax) >> 3);
    }
    header.restoration.usesLr = true;
    const uint32_t superblock = sequence.use128x128Superblock ? 128 : 64;
    const uint64_t tileCols = min((width + superblock - 1) / superblock, uint32_t(kPrAv1MaxTileCols));
    const uint64_t tileRows = min((height + superblock - 1) / superblock, uint32_t(kPrAv1MaxTileRows));
    // CurrFrame extends to whole superblocks, and the frames after upscaling have the frame's extent.
    const Av1FrameFormat format = av1FrameFormat(color);
    Av1FrameFormat boundaryFormat = format;
    boundaryFormat.subsamplingY = 0;
    const uint64_t blocks = av1FrameBytes(alignUp(width, superblock), alignUp(height, superblock), format);
    const uint64_t frame = av1FrameBytes(width, height, format);
    const uint64_t boundaries = av1FrameBytes(width, av1RestorationBoundaryRows(header), boundaryFormat);
    return sizeof(Av1Decoder) + blocks + frame + boundaries + av1FrameStateBytes(header, color) +
        av1TileDecoderBytes(header) + tileCols * tileRows * sizeof(PrAv1Tile) + sizeof(Av1StageScratch);
}

PrStatus av1DecoderDecode(Av1Decoder& decoder, PrByteView config, PrByteView obus, uint32_t operatingPoint) {
    decoder.output = nullptr;
    // A temporal unit decodes on its own, from its own sequence header and no reference frames.
    Av1Walk& walk = decoder.walk;
    walk.budget = &decoder.budget;
    walk.hasSequence = false;
    av1WalkForget(walk);
    av1WalkBegin(walk, config, obus, operatingPoint);
    const PrStatus status = readShownFrame(decoder);
    if (status != PrStatus_Ok)
        return status;
    return decodeFrame(decoder);
}

} // namespace pr_impl
