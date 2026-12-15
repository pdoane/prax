// A walk over the frames of AV1 temporal units.

#include "av1/src/av1_walk.h"

#include "av1/src/av1_bits.h"

namespace pr_impl {

namespace {

// Sizes the walk's tiles to the frame's count, which the walk's budget counts.
PrStatus reserveTiles(Av1Walk& walk, uint32_t count) {
    const uint64_t held = walk.tiles.capacityBytes();
    const uint64_t wanted = uint64_t(count) * sizeof(PrAv1Tile);
    if (walk.budget != nullptr) {
        if (wanted > held && !av1BudgetTake(*walk.budget, wanted - held))
            return PrStatus_Limit;
        if (wanted < held)
            av1BudgetGive(*walk.budget, held - wanted);
    }
    walk.tiles.clear();
    walk.tiles.reserveExact(count);
    walk.tiles.resize(count);
    return PrStatus_Ok;
}

// Reads a frame header from `reader`, of an OBU whose header is `obu` and which starts at `offset`. A header that shows
// an existing frame completes its frame, which `*complete` tells.
PrStatus readFrameHeader(Av1Walk& walk, Av1BitReader& reader, const Av1ObuHeader& obu, size_t offset, bool* complete) {
    const PrStatus status = av1FrameHeaderRead(reader, walk.sequence, obu, walk.references, &walk.header);
    if (status != PrStatus_Ok)
        return status;
    walk.headerObu = obu;
    walk.headerOffset = offset;
    if (walk.header.showExistingFrame) {
        walk.tiles.clear();
        walk.pendingUpdate = true;
        *complete = true;
        return PrStatus_Ok;
    }
    walk.seenFrameHeader = true;
    walk.nextTile = 0;
    return reserveTiles(walk, walk.header.tileInfo.cols * walk.header.tileInfo.rows);
}

// Reads a tile group from `payload`. A group that holds the frame's last tile completes the frame.
PrStatus readTileGroup(Av1Walk& walk, PrByteView payload, bool inFrameObu, bool* complete) {
    const PrAv1TileInfo& tileInfo = walk.header.tileInfo;
    const PrStatus status = av1TileGroupRead(payload, tileInfo, inFrameObu, &walk.nextTile, walk.tiles.data);
    if (status != PrStatus_Ok)
        return status;
    if (walk.nextTile == tileInfo.cols * tileInfo.rows) {
        walk.seenFrameHeader = false;
        walk.pendingUpdate = true;
        *complete = true;
    }
    return PrStatus_Ok;
}

// Reads one OBU, which starts at `offset` in its bytes. Configuration OBUs come from a container, and hold no frame.
// AV1-ISOBMFF 2.3.4 allows a sequence header and metadata there, and the walk takes a temporal delimiter too, which
// writers put there and which carries nothing.
PrStatus readObu(Av1Walk& walk, const Av1Obu& obu, size_t offset, bool configuration, bool* complete) {
    const Av1ObuType type = obu.header.type;
    if (configuration && type != Av1ObuType_SequenceHeader && type != Av1ObuType_Metadata &&
            type != Av1ObuType_Padding && type != Av1ObuType_TemporalDelimiter)
        return PrStatus_InvalidData;
    if (type == Av1ObuType_SequenceHeader) {
        const PrStatus status = av1SequenceHeaderRead(obu.payload, &walk.sequence);
        if (status != PrStatus_Ok)
            return status;
        // The walk takes the operating point that its caller chooses (AV1 6.4.1, choose_operating_point).
        if (walk.operatingPoint >= walk.sequence.operatingPointCount)
            return PrStatus_InvalidData;
        walk.hasSequence = true;
        walk.operatingPointIdc = walk.sequence.operatingPoints[walk.operatingPoint].idc;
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
    if (!walk.hasSequence)
        return PrStatus_InvalidData;
    if (!av1ObuInOperatingPoint(obu.header, walk.operatingPointIdc))
        return PrStatus_Ok;
    Av1BitReader reader = av1BitReaderCreate(obu.payload);
    switch (type) {
        case Av1ObuType_RedundantFrameHeader:
            // A copy of the frame header that was read (AV1 6.8.1, frame_header_copy).
            return walk.seenFrameHeader ? PrStatus_Ok : PrStatus_InvalidData;
        case Av1ObuType_FrameHeader: {
            if (walk.seenFrameHeader)
                return PrStatus_InvalidData;
            const PrStatus status = readFrameHeader(walk, reader, obu.header, offset, complete);
            if (status != PrStatus_Ok)
                return status;
            return obu.payload.size == 0 || av1BitsTrailing(reader) ? PrStatus_Ok : PrStatus_InvalidData;
        }
        case Av1ObuType_Frame: {
            if (walk.seenFrameHeader)
                return PrStatus_InvalidData;
            const PrStatus status = readFrameHeader(walk, reader, obu.header, offset, complete);
            if (status != PrStatus_Ok)
                return status;
            // A frame OBU's header does not show an existing frame (AV1 6.8.2).
            if (walk.header.showExistingFrame || !av1BitsByteAlign(reader) || reader.overrun)
                return PrStatus_InvalidData;
            return readTileGroup(walk, av1BitsRest(reader), true, complete);
        }
        case Av1ObuType_TileGroup:
            if (!walk.seenFrameHeader)
                return PrStatus_InvalidData;
            return readTileGroup(walk, obu.payload, false, complete);
        default:
            return PrStatus_Ok;
    }
}

} // namespace

void av1WalkBegin(Av1Walk& walk, PrByteView config, PrByteView obus, uint32_t operatingPoint) {
    if (walk.pendingUpdate)
        av1ReferencesUpdate(walk.references, walk.sequence, walk.header);
    walk.pendingUpdate = false;
    walk.operatingPoint = operatingPoint;
    if (walk.hasSequence) {
        if (operatingPoint < walk.sequence.operatingPointCount)
            walk.operatingPointIdc = walk.sequence.operatingPoints[operatingPoint].idc;
        else
            walk.hasSequence = false;
    }
    // The configuration's sequence header stands in for the bitstream's until the walk holds one: a container may carry
    // one that its bitstream's own headers then differ from, and those govern the frames after them (AV1 7.5).
    walk.config = {.bytes = walk.hasSequence ? PrByteView{} : config};
    walk.obus = {.bytes = obus};
    walk.seenFrameHeader = false;
    walk.nextTile = 0;
}

PrStatus av1WalkNext(Av1Walk& walk) {
    // The frame that the walk gave last is decoded once its caller asks for the next.
    if (walk.pendingUpdate)
        av1ReferencesUpdate(walk.references, walk.sequence, walk.header);
    walk.pendingUpdate = false;
    for (;;) {
        bool configuration = true;
        Av1Obu obu = {};
        PrStatus status = av1ObuRead(walk.config, &obu);
        size_t offset = 0;
        if (status == PrStatus_NotFound) {
            configuration = false;
            offset = walk.obus.at;
            status = av1ObuRead(walk.obus, &obu);
            if (status == PrStatus_NotFound)
                return walk.seenFrameHeader ? PrStatus_Truncated : PrStatus_NotFound;
        }
        if (status != PrStatus_Ok)
            return status;
        bool complete = false;
        status = readObu(walk, obu, offset, configuration, &complete);
        if (status != PrStatus_Ok)
            return status;
        if (complete)
            return PrStatus_Ok;
    }
}

void av1WalkForget(Av1Walk& walk) {
    walk.references = {};
    walk.pendingUpdate = false;
    walk.seenFrameHeader = false;
}

void av1WalkFree(Av1Walk& walk) {
    if (walk.budget != nullptr)
        av1BudgetGive(*walk.budget, walk.tiles.capacityBytes());
    walk.tiles.reset();
}

} // namespace pr_impl
