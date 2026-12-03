// The decoding of an AV1 temporal unit.

#include "av1/src/av1_decoder.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/memory.h"
#include "pr/min_max.h"

#include "av1/src/av1_bits.h"
#include "av1/src/av1_cdef.h"
#include "av1/src/av1_loop_filter.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_superres.h"

namespace pr_impl {

namespace {

// The progress of a walk over OBUs: the frame whose header it has read, and the tiles of that frame that it has.
struct Walk {
    uint32_t operatingPoint;
    bool seenFrameHeader;   // SeenFrameHeader: a frame header has been read, and not all of the frame's tiles
    uint32_t nextTile;      // the number of the next tile of the frame
    bool shown;             // the frame whose tiles are complete is the one that the temporal unit shows
};

// Sizes the decoder's tiles to the frame's count, which the decoder's budget counts.
PrStatus reserveTiles(Av1Decoder& decoder, uint32_t count) {
    const uint64_t held = decoder.tiles.capacityBytes();
    const uint64_t wanted = uint64_t(count) * sizeof(Av1Tile);
    if (wanted > held && !av1BudgetTake(decoder.budget, wanted - held))
        return PrStatus_Limit;
    if (wanted < held)
        av1BudgetGive(decoder.budget, held - wanted);
    decoder.tiles.clear();
    decoder.tiles.reserveExact(count);
    decoder.tiles.resize(count);
    return PrStatus_Ok;
}

// Reads a frame header from `reader`, of an OBU whose header is `obu`, and readies the decoder for its tiles.
PrStatus readFrameHeader(Av1Decoder& decoder, Av1BitReader& reader, const Av1ObuHeader& obu, Walk& walk) {
    const PrStatus status = av1FrameHeaderRead(reader, decoder.sequence, obu, &decoder.header);
    if (status != PrStatus_Ok)
        return status;
    const Av1FrameHeader& header = decoder.header;
    const uint64_t height = header.frameHeight;
    if (uint64_t(header.frameWidth) * height > decoder.limits.pixels ||
            uint64_t(header.upscaledWidth) * height > decoder.limits.pixels)
        return PrStatus_Limit;
    walk.seenFrameHeader = true;
    walk.nextTile = 0;
    decoder.spatialId = obu.spatialId;
    return reserveTiles(decoder, header.tileInfo.cols * header.tileInfo.rows);
}

// Reads a tile group from `payload`. When it completes the frame, records whether the frame shows.
PrStatus readTileGroup(Av1Decoder& decoder, PrByteView payload, bool inFrameObu, Walk& walk) {
    const Av1TileInfo& tileInfo = decoder.header.tileInfo;
    const PrStatus status = av1TileGroupRead(payload, tileInfo, inFrameObu, &walk.nextTile, decoder.tiles.data);
    if (status != PrStatus_Ok)
        return status;
    if (walk.nextTile == tileInfo.cols * tileInfo.rows) {
        walk.seenFrameHeader = false;
        walk.shown = decoder.header.showFrame;
    }
    return PrStatus_Ok;
}

// Reads one OBU of the temporal unit. Configuration OBUs come from a container, and hold no frame. AV1-ISOBMFF 2.3.4
// allows a sequence header and metadata there, and the decoder takes a temporal delimiter too, which writers put there
// and which carries nothing.
PrStatus readObu(Av1Decoder& decoder, const Av1Obu& obu, bool configuration, Walk& walk) {
    const Av1ObuType type = obu.header.type;
    if (configuration && type != Av1ObuType_SequenceHeader && type != Av1ObuType_Metadata &&
            type != Av1ObuType_Padding && type != Av1ObuType_TemporalDelimiter)
        return PrStatus_InvalidData;
    if (type == Av1ObuType_SequenceHeader) {
        const PrStatus status = av1SequenceHeaderRead(obu.payload, &decoder.sequence);
        if (status != PrStatus_Ok)
            return status;
        // The decoder decodes the operating point that its caller chooses (AV1 6.4.1, choose_operating_point).
        if (walk.operatingPoint >= decoder.sequence.operatingPointCount)
            return PrStatus_InvalidData;
        decoder.hasSequence = true;
        decoder.operatingPointIdc = decoder.sequence.operatingPoints[walk.operatingPoint].idc;
        return PrStatus_Ok;
    }
    if (type == Av1ObuType_TemporalDelimiter) {
        walk.seenFrameHeader = false;
        return PrStatus_Ok;
    }
    const bool frameObu = type == Av1ObuType_FrameHeader || type == Av1ObuType_RedundantFrameHeader ||
        type == Av1ObuType_Frame || type == Av1ObuType_TileGroup;
    if (!frameObu)
        return PrStatus_Ok;
    // A frame follows its sequence header (AV1 6.8.1).
    if (!decoder.hasSequence)
        return PrStatus_InvalidData;
    if (!av1ObuInOperatingPoint(obu.header, decoder.operatingPointIdc))
        return PrStatus_Ok;
    Av1BitReader reader = av1BitReaderCreate(obu.payload);
    switch (type) {
        case Av1ObuType_RedundantFrameHeader:
            // A copy of the frame header that was read (AV1 6.8.1, frame_header_copy).
            return walk.seenFrameHeader ? PrStatus_Ok : PrStatus_InvalidData;
        case Av1ObuType_FrameHeader: {
            if (walk.seenFrameHeader)
                return PrStatus_InvalidData;
            const PrStatus status = readFrameHeader(decoder, reader, obu.header, walk);
            if (status != PrStatus_Ok)
                return status;
            return obu.payload.size == 0 || av1BitsTrailing(reader) ? PrStatus_Ok : PrStatus_InvalidData;
        }
        case Av1ObuType_Frame: {
            if (walk.seenFrameHeader)
                return PrStatus_InvalidData;
            const PrStatus status = readFrameHeader(decoder, reader, obu.header, walk);
            if (status != PrStatus_Ok)
                return status;
            if (!av1BitsByteAlign(reader) || reader.overrun)
                return PrStatus_InvalidData;
            return readTileGroup(decoder, av1BitsRest(reader), true, walk);
        }
        case Av1ObuType_TileGroup:
            if (!walk.seenFrameHeader)
                return PrStatus_InvalidData;
            return readTileGroup(decoder, obu.payload, false, walk);
        default:
            return PrStatus_Ok;
    }
}

// Reads the OBUs of `bytes` until a frame that shows is complete.
PrStatus readObus(Av1Decoder& decoder, PrByteView bytes, bool configuration, Walk& walk) {
    Av1ObuReader reader = {.bytes = bytes};
    while (!walk.shown) {
        Av1Obu obu = {};
        const PrStatus read = av1ObuRead(reader, &obu);
        if (read == PrStatus_NotFound)
            return PrStatus_Ok;
        if (read != PrStatus_Ok)
            return read;
        const PrStatus status = readObu(decoder, obu, configuration, walk);
        if (status != PrStatus_Ok)
            return status;
    }
    return PrStatus_Ok;
}

// Allocates `frame` at the frame's upscaled extent, which is the extent of each stage after upscaling.
PrStatus allocateUpscaled(Av1Decoder& decoder, Av1Frame& frame) {
    return av1FrameAllocate(frame, decoder.header.upscaledWidth, decoder.header.frameHeight,
        av1FrameFormat(decoder.sequence.color), decoder.budget);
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
    const Av1FrameHeader& header = decoder.header;
    const Av1ColorConfig& color = decoder.sequence.color;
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
    Av1Frame* frame = &decoder.current;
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
    const Av1FrameHeader& header = decoder.header;
    const Av1ColorConfig& color = decoder.sequence.color;
    const Av1FrameFormat format = av1FrameFormat(color);
    Av1FrameFormat boundaryFormat = format;
    boundaryFormat.subsamplingY = 0;
    const uint32_t superblock = decoder.sequence.use128x128Superblock ? 128 : 64;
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
    const Av1SequenceHeader& sequence = decoder.sequence;
    const Av1FrameHeader& header = decoder.header;
    releaseUnfit(decoder);
    PrStatus status = av1FrameStateAllocate(decoder.state, header, sequence.color, decoder.budget);
    if (status != PrStatus_Ok)
        return status;
    // Blocks extend past the frame's edge to whole superblocks, and prediction writes them whole.
    const uint32_t superblock = sequence.use128x128Superblock ? 128 : 64;
    const Av1ColorConfig& color = sequence.color;
    status = av1FrameAllocate(decoder.current, alignUp(header.frameWidth, superblock),
        alignUp(header.frameHeight, superblock), av1FrameFormat(color), decoder.budget);
    if (status != PrStatus_Ok)
        return status;
    status = av1TileDecoderAllocate(decoder.tileDecoder, header, decoder.budget);
    if (status != PrStatus_Ok)
        return status;
    Av1Reconstructor reconstructor = {.frame = &decoder.current, .sequence = &sequence, .header = &header};
    for (uint32_t i = 0; i < decoder.tiles.count; ++i) {
        status = av1TileDecode(decoder.tileDecoder, decoder.tiles.data[i], sequence, header, decoder.state,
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
    av1BudgetGive(decoder.budget, decoder.tiles.capacityBytes());
    decoder.tiles.reset();
    decoder.output = nullptr;
}

uint64_t av1DecoderWorkingBytes(const Av1SequenceHeader& sequence) {
    // The largest frame, with every stage running, the deltas of its loop filter coded, and loop restoration in units
    // of the smallest size in every plane.
    const Av1ColorConfig& color = sequence.color;
    const uint32_t width = sequence.maxFrameWidth;
    const uint32_t height = sequence.maxFrameHeight;
    Av1FrameHeader header = {};
    header.frameWidth = width;
    header.upscaledWidth = width;
    header.frameHeight = height;
    header.miCols = 2 * ((width + 7) >> 3);
    header.miRows = 2 * ((height + 7) >> 3);
    header.delta.lfPresent = true;
    for (uint32_t plane = 0; plane < 3; ++plane) {
        header.restoration.types[plane] = Av1RestorationType_Wiener;
        header.restoration.unitSizes[plane] = uint16_t(uint32_t(kAv1RestorationTilesizeMax) >> 3);
    }
    header.restoration.usesLr = true;
    const uint32_t superblock = sequence.use128x128Superblock ? 128 : 64;
    const uint64_t tileCols = min((width + superblock - 1) / superblock, uint32_t(kAv1MaxTileCols));
    const uint64_t tileRows = min((height + superblock - 1) / superblock, uint32_t(kAv1MaxTileRows));
    // CurrFrame extends to whole superblocks, and the frames after upscaling have the frame's extent.
    const Av1FrameFormat format = av1FrameFormat(color);
    Av1FrameFormat boundaryFormat = format;
    boundaryFormat.subsamplingY = 0;
    const uint64_t blocks = av1FrameBytes(alignUp(width, superblock), alignUp(height, superblock), format);
    const uint64_t frame = av1FrameBytes(width, height, format);
    const uint64_t boundaries = av1FrameBytes(width, av1RestorationBoundaryRows(header), boundaryFormat);
    return sizeof(Av1Decoder) + blocks + frame + boundaries + av1FrameStateBytes(header, color) +
        av1TileDecoderBytes(header) + tileCols * tileRows * sizeof(Av1Tile) + sizeof(Av1StageScratch);
}

PrStatus av1DecoderDecode(Av1Decoder& decoder, PrByteView config, PrByteView obus, uint32_t operatingPoint) {
    decoder.output = nullptr;
    decoder.hasSequence = false;
    Walk walk = {.operatingPoint = operatingPoint};
    PrStatus status = readObus(decoder, config, true, walk);
    if (status == PrStatus_Ok)
        status = readObus(decoder, obus, false, walk);
    if (status != PrStatus_Ok)
        return status;
    if (!walk.shown)
        return walk.seenFrameHeader ? PrStatus_Truncated : PrStatus_InvalidData;
    return decodeFrame(decoder);
}

} // namespace pr_impl
