// AV1's frame header.

#include "av1/src/av1_frame_header.h"

#include "pr/min_max.h"

namespace pr_impl {

namespace {

constexpr uint8_t kAllFrames = (1u << kAv1NumRefFrames) - 1;

// Returns the smallest k such that `blockSize` << k is at least `target` (AV1 5.9.16, tile_log2).
uint32_t tileLog2(uint32_t blockSize, uint32_t target) {
    uint32_t k = 0;
    while ((uint64_t(blockSize) << k) < target)
        ++k;
    return k;
}

// Reads superres_params() and computes the frame's extent in mode info units (AV1 5.9.8, 5.9.9).
//
// The coded width is at least 16 samples, or the upscaled width if that is narrower, as the encoders that write
// superres frames code them: a narrow frame that the specification's division would narrow further keeps more of its
// width. A frame that this leaves at its upscaled width is not upscaled, and decodes as a frame without superres, as
// those encoders code it.
void readSuperres(Av1BitReader& reader, const Av1SequenceHeader& sequence, Av1FrameHeader& header) {
    header.useSuperres = sequence.enableSuperres && av1BitsReadFlag(reader);
    header.superresDenom = kAv1SuperresNum;
    if (header.useSuperres)
        header.superresDenom = uint8_t(av1BitsRead(reader, kAv1SuperresDenomBits) + kAv1SuperresDenomMin);
    header.upscaledWidth = header.frameWidth;
    const uint32_t scaled = (header.upscaledWidth * kAv1SuperresNum + header.superresDenom / 2u) / header.superresDenom;
    header.frameWidth = max(scaled, min(16u, header.upscaledWidth));
    if (header.frameWidth == header.upscaledWidth) {
        header.useSuperres = false;
        header.superresDenom = kAv1SuperresNum;
    }
    header.miCols = 2 * ((header.frameWidth + 7) >> 3);
    header.miRows = 2 * ((header.frameHeight + 7) >> 3);
}

// Reads frame_size() and render_size() (AV1 5.9.5, 5.9.6). Returns false for a frame larger than the sequence's
// largest.
bool readFrameSize(Av1BitReader& reader, const Av1SequenceHeader& sequence, Av1FrameHeader& header) {
    if (header.frameSizeOverride) {
        header.frameWidth = av1BitsRead(reader, sequence.frameWidthBits) + 1;
        header.frameHeight = av1BitsRead(reader, sequence.frameHeightBits) + 1;
        if (header.frameWidth > sequence.maxFrameWidth || header.frameHeight > sequence.maxFrameHeight)
            return false;
    } else {
        header.frameWidth = sequence.maxFrameWidth;
        header.frameHeight = sequence.maxFrameHeight;
    }
    readSuperres(reader, sequence, header);
    if (av1BitsReadFlag(reader)) {      // render_and_frame_size_different
        header.renderWidth = av1BitsRead(reader, 16) + 1;
        header.renderHeight = av1BitsRead(reader, 16) + 1;
    } else {
        header.renderWidth = header.upscaledWidth;
        header.renderHeight = header.frameHeight;
    }
    return true;
}

// Reads tile_info() (AV1 5.9.15). Returns false for tiles that break the specification's bounds (AV1 6.8.14).
bool readTileInfo(Av1BitReader& reader, const Av1SequenceHeader& sequence, Av1FrameHeader& header) {
    Av1TileInfo& tiles = header.tileInfo;
    const uint32_t sbShift = sequence.use128x128Superblock ? 5 : 4;
    const uint32_t sbCols = (header.miCols + (1u << sbShift) - 1) >> sbShift;
    const uint32_t sbRows = (header.miRows + (1u << sbShift) - 1) >> sbShift;
    const uint32_t sbSize = sbShift + 2;
    const uint32_t maxTileWidthSb = uint32_t(kAv1MaxTileWidth) >> sbSize;
    uint32_t maxTileAreaSb = uint32_t(kAv1MaxTileArea) >> (2 * sbSize);
    const uint32_t minLog2TileCols = tileLog2(maxTileWidthSb, sbCols);
    const uint32_t maxLog2TileCols = tileLog2(1, min(sbCols, uint32_t(kAv1MaxTileCols)));
    const uint32_t maxLog2TileRows = tileLog2(1, min(sbRows, uint32_t(kAv1MaxTileRows)));
    const uint32_t minLog2Tiles = max(minLog2TileCols, tileLog2(maxTileAreaSb, sbRows * sbCols));
    if (av1BitsReadFlag(reader)) {      // uniform_tile_spacing_flag
        tiles.colsLog2 = minLog2TileCols;
        while (tiles.colsLog2 < maxLog2TileCols && av1BitsReadFlag(reader))
            ++tiles.colsLog2;
        const uint32_t tileWidthSb = (sbCols + (1u << tiles.colsLog2) - 1) >> tiles.colsLog2;
        uint32_t i = 0;
        for (uint32_t startSb = 0; startSb < sbCols; startSb += tileWidthSb) {
            if (i == uint32_t(kAv1MaxTileCols))
                return false;
            tiles.miColStarts[i++] = startSb << sbShift;
        }
        tiles.miColStarts[i] = header.miCols;
        tiles.cols = i;
        const uint32_t minLog2TileRows = minLog2Tiles > tiles.colsLog2 ? minLog2Tiles - tiles.colsLog2 : 0;
        tiles.rowsLog2 = minLog2TileRows;
        while (tiles.rowsLog2 < maxLog2TileRows && av1BitsReadFlag(reader))
            ++tiles.rowsLog2;
        const uint32_t tileHeightSb = (sbRows + (1u << tiles.rowsLog2) - 1) >> tiles.rowsLog2;
        i = 0;
        for (uint32_t startSb = 0; startSb < sbRows; startSb += tileHeightSb) {
            if (i == uint32_t(kAv1MaxTileRows))
                return false;
            tiles.miRowStarts[i++] = startSb << sbShift;
        }
        tiles.miRowStarts[i] = header.miRows;
        tiles.rows = i;
        if (tileWidthSb > maxTileWidthSb || uint64_t(tileWidthSb) * tileHeightSb > maxTileAreaSb)
            return false;
    } else {
        uint32_t widestTileSb = 0;
        uint32_t startSb = 0;
        uint32_t i = 0;
        for (; startSb < sbCols; ++i) {
            if (i == uint32_t(kAv1MaxTileCols))
                return false;
            tiles.miColStarts[i] = startSb << sbShift;
            const uint32_t maxWidth = min(sbCols - startSb, maxTileWidthSb);
            const uint32_t sizeSb = av1BitsReadNonSymmetric(reader, maxWidth) + 1;
            widestTileSb = max(sizeSb, widestTileSb);
            startSb += sizeSb;
        }
        tiles.miColStarts[i] = header.miCols;
        tiles.cols = i;
        tiles.colsLog2 = tileLog2(1, tiles.cols);
        if (minLog2Tiles > 0)
            maxTileAreaSb = (sbRows * sbCols) >> (minLog2Tiles + 1);
        else
            maxTileAreaSb = sbRows * sbCols;
        const uint32_t maxTileHeightSb = max(maxTileAreaSb / widestTileSb, 1u);
        startSb = 0;
        for (i = 0; startSb < sbRows; ++i) {
            if (i == uint32_t(kAv1MaxTileRows))
                return false;
            tiles.miRowStarts[i] = startSb << sbShift;
            const uint32_t maxHeight = min(sbRows - startSb, maxTileHeightSb);
            startSb += av1BitsReadNonSymmetric(reader, maxHeight) + 1;
        }
        tiles.miRowStarts[i] = header.miRows;
        tiles.rows = i;
        tiles.rowsLog2 = tileLog2(1, tiles.rows);
    }
    tiles.contextUpdateTileId = 0;
    tiles.tileSizeBytes = 4;
    if (tiles.colsLog2 > 0 || tiles.rowsLog2 > 0) {
        tiles.contextUpdateTileId = av1BitsRead(reader, tiles.rowsLog2 + tiles.colsLog2);
        tiles.tileSizeBytes = uint8_t(av1BitsRead(reader, 2) + 1);
    }
    return tiles.contextUpdateTileId < tiles.cols * tiles.rows;
}

// Reads read_delta_q() (AV1 5.9.13).
int8_t readDeltaQ(Av1BitReader& reader) {
    return av1BitsReadFlag(reader) ? int8_t(av1BitsReadSigned(reader, 7)) : 0;
}

// Reads quantization_params() (AV1 5.9.12).
void readQuantization(Av1BitReader& reader, const Av1ColorConfig& color, Av1QuantizationParams& out) {
    out.baseQIdx = uint8_t(av1BitsRead(reader, 8));
    out.deltaQYDc = readDeltaQ(reader);
    if (color.planeCount > 1) {
        const bool diffUvDelta = color.separateUvDeltaQ && av1BitsReadFlag(reader);
        out.deltaQUDc = readDeltaQ(reader);
        out.deltaQUAc = readDeltaQ(reader);
        if (diffUvDelta) {
            out.deltaQVDc = readDeltaQ(reader);
            out.deltaQVAc = readDeltaQ(reader);
        } else {
            out.deltaQVDc = out.deltaQUDc;
            out.deltaQVAc = out.deltaQUAc;
        }
    }
    out.usingQmatrix = av1BitsReadFlag(reader);
    if (out.usingQmatrix) {
        out.qmY = uint8_t(av1BitsRead(reader, 4));
        out.qmU = uint8_t(av1BitsRead(reader, 4));
        out.qmV = color.separateUvDeltaQ ? uint8_t(av1BitsRead(reader, 4)) : out.qmU;
    }
}

// Reads segmentation_params() (AV1 5.9.14) of a frame whose primary_ref_frame is PRIMARY_REF_NONE, which starts from no
// features (AV1 6.8.2, setup_past_independence).
void readSegmentation(Av1BitReader& reader, Av1SegmentationParams& out) {
    out = {};
    out.enabled = av1BitsReadFlag(reader);
    if (out.enabled) {
        out.updateMap = true;
        out.updateData = true;
        for (uint32_t i = 0; i < uint32_t(kAv1MaxSegments); ++i) {
            for (uint32_t j = 0; j < uint32_t(kAv1SegLvlMax); ++j) {
                if (!av1BitsReadFlag(reader))       // feature_enabled
                    continue;
                out.featureMasks[i] = uint8_t(out.featureMasks[i] | (1u << j));
                const uint32_t bits = kAv1SegmentationFeatureBits[j];
                const int32_t limit = kAv1SegmentationFeatureMax[j];
                if (kAv1SegmentationFeatureSigned[j] != 0) {
                    const int32_t value = av1BitsReadSigned(reader, 1 + bits);
                    out.featureData[i][j] = int16_t(clamp(value, -limit, limit));
                } else {
                    const int32_t value = int32_t(av1BitsRead(reader, bits));
                    out.featureData[i][j] = int16_t(clamp(value, 0, limit));
                }
            }
        }
    }
    for (uint32_t i = 0; i < uint32_t(kAv1MaxSegments); ++i) {
        for (uint32_t j = 0; j < uint32_t(kAv1SegLvlMax); ++j) {
            if (((out.featureMasks[i] >> j) & 1) == 0)
                continue;
            out.lastActiveSegId = uint8_t(i);
            if (j >= uint32_t(kAv1SegLvlRefFrame))
                out.segIdPreSkip = true;
        }
    }
}

// Reads loop_filter_params() (AV1 5.9.11), from the deltas that setup_past_independence sets (AV1 6.8.2).
void readLoopFilter(Av1BitReader& reader, const Av1FrameHeader& header, uint32_t planeCount, Av1LoopFilterParams& out) {
    out = {};
    out.deltaEnabled = true;
    out.refDeltas[Av1RefFrame_Intra] = 1;
    out.refDeltas[Av1RefFrame_Golden] = -1;
    out.refDeltas[Av1RefFrame_Altref] = -1;
    out.refDeltas[Av1RefFrame_Altref2] = -1;
    if (header.codedLossless || header.allowIntrabc)
        return;
    out.levels[0] = uint8_t(av1BitsRead(reader, 6));
    out.levels[1] = uint8_t(av1BitsRead(reader, 6));
    if (planeCount > 1 && (out.levels[0] != 0 || out.levels[1] != 0)) {
        out.levels[2] = uint8_t(av1BitsRead(reader, 6));
        out.levels[3] = uint8_t(av1BitsRead(reader, 6));
    }
    out.sharpness = uint8_t(av1BitsRead(reader, 3));
    out.deltaEnabled = av1BitsReadFlag(reader);
    if (!out.deltaEnabled)
        return;
    out.deltaUpdate = av1BitsReadFlag(reader);
    if (!out.deltaUpdate)
        return;
    for (uint32_t i = 0; i < uint32_t(kAv1TotalRefsPerFrame); ++i) {
        if (av1BitsReadFlag(reader))
            out.refDeltas[i] = int8_t(av1BitsReadSigned(reader, 7));
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (av1BitsReadFlag(reader))
            out.modeDeltas[i] = int8_t(av1BitsReadSigned(reader, 7));
    }
}

// Reads cdef_params() (AV1 5.9.19).
void readCdef(Av1BitReader& reader, const Av1SequenceHeader& sequence, const Av1FrameHeader& header, Av1CdefParams& out) {
    out = {};
    out.damping = 3;
    if (header.codedLossless || header.allowIntrabc || !sequence.enableCdef)
        return;
    out.damping = uint8_t(av1BitsRead(reader, 2) + 3);
    out.bits = uint8_t(av1BitsRead(reader, 2));
    for (uint32_t i = 0; i < (1u << out.bits); ++i) {
        out.yPrimaryStrengths[i] = uint8_t(av1BitsRead(reader, 4));
        out.ySecondaryStrengths[i] = uint8_t(av1BitsRead(reader, 2));
        if (out.ySecondaryStrengths[i] == 3)
            out.ySecondaryStrengths[i] = 4;
        if (sequence.color.planeCount > 1) {
            out.uvPrimaryStrengths[i] = uint8_t(av1BitsRead(reader, 4));
            out.uvSecondaryStrengths[i] = uint8_t(av1BitsRead(reader, 2));
            if (out.uvSecondaryStrengths[i] == 3)
                out.uvSecondaryStrengths[i] = 4;
        }
    }
}

// Reads lr_params() (AV1 5.9.20).
void readRestoration(Av1BitReader& reader, const Av1SequenceHeader& sequence, const Av1FrameHeader& header,
        Av1RestorationParams& out) {
    out = {};
    if (header.allLossless || header.allowIntrabc || !sequence.enableRestoration)
        return;
    bool usesChromaLr = false;
    for (uint32_t i = 0; i < sequence.color.planeCount; ++i) {
        out.types[i] = kAv1RemapLrType[av1BitsRead(reader, 2)];
        if (out.types[i] != Av1RestorationType_None) {
            out.usesLr = true;
            usesChromaLr |= i > 0;
        }
    }
    if (!out.usesLr)
        return;
    uint32_t shift = av1BitsRead(reader, 1);
    if (sequence.use128x128Superblock)
        ++shift;
    else if (shift != 0)
        shift += av1BitsRead(reader, 1);
    out.unitSizes[0] = uint16_t(uint32_t(kAv1RestorationTilesizeMax) >> (2 - shift));
    uint32_t uvShift = 0;
    if (sequence.color.subsamplingX != 0 && sequence.color.subsamplingY != 0 && usesChromaLr)
        uvShift = av1BitsRead(reader, 1);
    out.unitSizes[1] = uint16_t(out.unitSizes[0] >> uvShift);
    out.unitSizes[2] = uint16_t(out.unitSizes[0] >> uvShift);
}

// Returns true if each of `count` points' values exceeds the one before it (AV1 6.8.20).
bool increasing(const uint8_t* values, uint32_t count) {
    for (uint32_t i = 1; i < count; ++i) {
        if (values[i] <= values[i - 1])
            return false;
    }
    return true;
}

// Reads the points of a piecewise linear scaling function: `count` values, each with its scaling.
void readPoints(Av1BitReader& reader, uint32_t count, uint8_t* values, uint8_t* scalings) {
    for (uint32_t i = 0; i < count; ++i) {
        values[i] = uint8_t(av1BitsRead(reader, 8));
        scalings[i] = uint8_t(av1BitsRead(reader, 8));
    }
}

void readCoefficients(Av1BitReader& reader, uint32_t count, int8_t* out) {
    for (uint32_t i = 0; i < count; ++i)
        out[i] = int8_t(int32_t(av1BitsRead(reader, 8)) - 128);
}

// Reads film_grain_params() (AV1 5.9.30) of a frame that is not an inter frame, and so updates its grain. Returns false
// for parameters that break the specification (AV1 6.8.20).
bool readFilmGrain(Av1BitReader& reader, const Av1SequenceHeader& sequence, const Av1FrameHeader& header,
        Av1FilmGrainParams& out) {
    out = {};
    if (!sequence.filmGrainParamsPresent || (!header.showFrame && !header.showableFrame))
        return true;
    out.applyGrain = av1BitsReadFlag(reader);
    if (!out.applyGrain)
        return true;
    const Av1ColorConfig& color = sequence.color;
    out.grainSeed = uint16_t(av1BitsRead(reader, 16));
    out.yPointCount = uint8_t(av1BitsRead(reader, 4));
    if (out.yPointCount > 14)
        return false;
    readPoints(reader, out.yPointCount, out.yPointValues, out.yPointScalings);
    out.chromaScalingFromLuma = color.monochrome ? false : av1BitsReadFlag(reader);
    const bool subsampled = color.subsamplingX == 1 && color.subsamplingY == 1;
    if (!color.monochrome && !out.chromaScalingFromLuma && !(subsampled && out.yPointCount == 0)) {
        out.cbPointCount = uint8_t(av1BitsRead(reader, 4));
        if (out.cbPointCount > 10)
            return false;
        readPoints(reader, out.cbPointCount, out.cbPointValues, out.cbPointScalings);
        out.crPointCount = uint8_t(av1BitsRead(reader, 4));
        if (out.crPointCount > 10)
            return false;
        readPoints(reader, out.crPointCount, out.crPointValues, out.crPointScalings);
        // 4:2:0 applies grain to both chroma planes or to neither.
        if (subsampled && (out.cbPointCount == 0) != (out.crPointCount == 0))
            return false;
    }
    if (!increasing(out.yPointValues, out.yPointCount) || !increasing(out.cbPointValues, out.cbPointCount) ||
            !increasing(out.crPointValues, out.crPointCount))
        return false;
    out.grainScalingMinus8 = uint8_t(av1BitsRead(reader, 2));
    out.arCoeffLag = uint8_t(av1BitsRead(reader, 2));
    const uint32_t lumaPositions = 2 * out.arCoeffLag * (out.arCoeffLag + 1u);
    uint32_t chromaPositions = lumaPositions;
    if (out.yPointCount != 0) {
        chromaPositions = lumaPositions + 1;
        readCoefficients(reader, lumaPositions, out.arCoeffsY);
    }
    if (out.chromaScalingFromLuma || out.cbPointCount != 0)
        readCoefficients(reader, chromaPositions, out.arCoeffsCb);
    if (out.chromaScalingFromLuma || out.crPointCount != 0)
        readCoefficients(reader, chromaPositions, out.arCoeffsCr);
    out.arCoeffShiftMinus6 = uint8_t(av1BitsRead(reader, 2));
    out.grainScaleShift = uint8_t(av1BitsRead(reader, 2));
    if (out.cbPointCount != 0) {
        out.cbMult = uint8_t(av1BitsRead(reader, 8));
        out.cbLumaMult = uint8_t(av1BitsRead(reader, 8));
        out.cbOffset = uint16_t(av1BitsRead(reader, 9));
    }
    if (out.crPointCount != 0) {
        out.crMult = uint8_t(av1BitsRead(reader, 8));
        out.crLumaMult = uint8_t(av1BitsRead(reader, 8));
        out.crOffset = uint16_t(av1BitsRead(reader, 9));
    }
    out.overlap = av1BitsReadFlag(reader);
    out.clipToRestrictedRange = av1BitsReadFlag(reader);
    return true;
}

// Reads temporal_point_info() (AV1 5.9.31) if the frame has one.
void skipTemporalPointInfo(Av1BitReader& reader, const Av1SequenceHeader& sequence) {
    if (sequence.decoderModelInfoPresent && !sequence.equalPictureInterval)
        av1BitsRead(reader, sequence.framePresentationTimeLength);
}

// Derives the lossless segments, their quantizer matrix levels and their quantizers (AV1 5.9.2).
void deriveSegments(const Av1SequenceHeader& sequence, Av1FrameHeader& header) {
    const Av1QuantizationParams& q = header.quantization;
    header.codedLossless = true;
    for (uint32_t segmentId = 0; segmentId < uint32_t(kAv1MaxSegments); ++segmentId) {
        const uint32_t qindex = av1QIndex(header, segmentId, q.baseQIdx, true);
        const bool lossless = qindex == 0 && q.deltaQYDc == 0 && q.deltaQUAc == 0 && q.deltaQUDc == 0 &&
            q.deltaQVAc == 0 && q.deltaQVDc == 0;
        header.lossless[segmentId] = lossless;
        header.codedLossless &= lossless;
        if (q.usingQmatrix) {
            header.segQmLevels[0][segmentId] = lossless ? 15 : q.qmY;
            header.segQmLevels[1][segmentId] = lossless ? 15 : q.qmU;
            header.segQmLevels[2][segmentId] = lossless ? 15 : q.qmV;
        }
        header.dequantizers[segmentId] = av1Dequantizer(header, sequence.color.bitDepth, segmentId, q.baseQIdx);
    }
    header.allLossless = header.codedLossless && header.frameWidth == header.upscaledWidth;
}

} // namespace

PrStatus av1FrameHeaderRead(Av1BitReader& reader, const Av1SequenceHeader& sequence, const Av1ObuHeader& obu,
        Av1FrameHeader* out) {
    Av1FrameHeader header = {};
    if (sequence.reducedStillPictureHeader) {
        header.frameType = Av1FrameType_Key;
        header.showFrame = true;
        header.errorResilientMode = true;
    } else {
        if (av1BitsReadFlag(reader))    // show_existing_frame
            return PrStatus_NotSupported;
        header.frameType = Av1FrameType(av1BitsRead(reader, 2));
        if (header.frameType != Av1FrameType_Key && header.frameType != Av1FrameType_IntraOnly)
            return PrStatus_NotSupported;
        header.showFrame = av1BitsReadFlag(reader);
        if (header.showFrame)
            skipTemporalPointInfo(reader, sequence);
        if (header.showFrame)
            header.showableFrame = header.frameType != Av1FrameType_Key;
        else
            header.showableFrame = av1BitsReadFlag(reader);
        if (header.frameType == Av1FrameType_Key && header.showFrame)
            header.errorResilientMode = true;
        else
            header.errorResilientMode = av1BitsReadFlag(reader);
    }
    header.disableCdfUpdate = av1BitsReadFlag(reader);
    if (sequence.forceScreenContentTools == kAv1SelectScreenContentTools)
        header.allowScreenContentTools = av1BitsReadFlag(reader);
    else
        header.allowScreenContentTools = sequence.forceScreenContentTools != 0;
    if (header.allowScreenContentTools && sequence.forceIntegerMv == kAv1SelectIntegerMv)
        av1BitsReadFlag(reader);        // force_integer_mv, which an intra frame sets
    header.forceIntegerMv = true;
    if (sequence.frameIdNumbersPresent)
        header.currentFrameId = av1BitsRead(reader, sequence.frameIdLength);
    header.frameSizeOverride = sequence.reducedStillPictureHeader ? false : av1BitsReadFlag(reader);
    header.orderHint = av1BitsRead(reader, sequence.orderHintBits);
    header.primaryRefFrame = kAv1PrimaryRefNone;
    if (sequence.decoderModelInfoPresent && av1BitsReadFlag(reader)) {     // buffer_removal_time_present_flag
        for (uint32_t i = 0; i < sequence.operatingPointCount; ++i) {
            const Av1OperatingPoint& point = sequence.operatingPoints[i];
            if (!point.hasDecoderModel)
                continue;
            const bool inTemporalLayer = ((point.idc >> obu.temporalId) & 1) != 0;
            const bool inSpatialLayer = ((point.idc >> (obu.spatialId + 8)) & 1) != 0;
            if (point.idc == 0 || (inTemporalLayer && inSpatialLayer))
                av1BitsRead(reader, sequence.bufferRemovalTimeLength);
        }
    }
    if (header.frameType == Av1FrameType_Key && header.showFrame)
        header.refreshFrameFlags = kAllFrames;
    else
        header.refreshFrameFlags = uint8_t(av1BitsRead(reader, 8));
    // An intra-only frame refreshes some reference but not all (AV1 6.8.2).
    if (header.frameType == Av1FrameType_IntraOnly && header.refreshFrameFlags == kAllFrames)
        return PrStatus_InvalidData;
    if (header.refreshFrameFlags != kAllFrames && header.errorResilientMode && sequence.enableOrderHint) {
        for (uint32_t i = 0; i < uint32_t(kAv1NumRefFrames); ++i)
            av1BitsRead(reader, sequence.orderHintBits);    // ref_order_hint
    }
    if (!readFrameSize(reader, sequence, header))
        return PrStatus_InvalidData;
    if (header.allowScreenContentTools && header.upscaledWidth == header.frameWidth)
        header.allowIntrabc = av1BitsReadFlag(reader);
    if (sequence.reducedStillPictureHeader || header.disableCdfUpdate)
        header.disableFrameEndUpdateCdf = true;
    else
        header.disableFrameEndUpdateCdf = av1BitsReadFlag(reader);
    if (!readTileInfo(reader, sequence, header))
        return PrStatus_InvalidData;
    readQuantization(reader, sequence.color, header.quantization);
    readSegmentation(reader, header.segmentation);
    // delta_q_params() and delta_lf_params() (AV1 5.9.17, 5.9.18).
    if (header.quantization.baseQIdx > 0)
        header.delta.qPresent = av1BitsReadFlag(reader);
    if (header.delta.qPresent) {
        header.delta.qRes = uint8_t(av1BitsRead(reader, 2));
        if (!header.allowIntrabc)
            header.delta.lfPresent = av1BitsReadFlag(reader);
        if (header.delta.lfPresent) {
            header.delta.lfRes = uint8_t(av1BitsRead(reader, 2));
            header.delta.lfMulti = av1BitsReadFlag(reader);
        }
    }
    deriveSegments(sequence, header);
    // A lossless frame keeps its quantizer index (AV1 6.8.2).
    if (header.codedLossless && header.delta.qPresent)
        return PrStatus_InvalidData;
    readLoopFilter(reader, header, sequence.color.planeCount, header.loopFilter);
    readCdef(reader, sequence, header, header.cdef);
    readRestoration(reader, sequence, header, header.restoration);
    // read_tx_mode() (AV1 5.9.21). An intra frame has no reference mode, skip mode, warped motion or global motion.
    if (header.codedLossless)
        header.txMode = Av1TxMode_Only4x4;
    else
        header.txMode = av1BitsReadFlag(reader) ? Av1TxMode_Select : Av1TxMode_Largest;
    header.reducedTxSet = av1BitsReadFlag(reader);
    if (!readFilmGrain(reader, sequence, header, header.filmGrain) || reader.overrun)
        return PrStatus_InvalidData;
    *out = header;
    return PrStatus_Ok;
}

uint32_t av1QIndex(const Av1FrameHeader& header, uint32_t segmentId, uint32_t currentQIndex, bool ignoreDeltaQ) {
    const bool useDeltaQ = !ignoreDeltaQ && header.delta.qPresent;
    if (av1SegmentFeatureActive(header, segmentId, kAv1SegLvlAltQ)) {
        const int32_t data = header.segmentation.featureData[segmentId][kAv1SegLvlAltQ];
        const int32_t base = useDeltaQ ? int32_t(currentQIndex) : int32_t(header.quantization.baseQIdx);
        return uint32_t(clamp(base + data, 0, 255));
    }
    return useDeltaQ ? currentQIndex : header.quantization.baseQIdx;
}

uint16_t av1DcQ(uint32_t bitDepth, int32_t index) {
    return kAv1DcQlookup[(bitDepth - 8) >> 1][clamp(index, 0, 255)];
}

uint16_t av1AcQ(uint32_t bitDepth, int32_t index) {
    return kAv1AcQlookup[(bitDepth - 8) >> 1][clamp(index, 0, 255)];
}

Av1Dequantizer av1Dequantizer(const Av1FrameHeader& header, uint32_t bitDepth, uint32_t segmentId,
        uint32_t currentQIndex) {
    const Av1QuantizationParams& q = header.quantization;
    const int32_t qindex = int32_t(av1QIndex(header, segmentId, currentQIndex, false));
    return Av1Dequantizer{
        .dc = {
            av1DcQ(bitDepth, qindex + q.deltaQYDc), av1DcQ(bitDepth, qindex + q.deltaQUDc),
            av1DcQ(bitDepth, qindex + q.deltaQVDc),
        },
        .ac =
            {av1AcQ(bitDepth, qindex), av1AcQ(bitDepth, qindex + q.deltaQUAc), av1AcQ(bitDepth, qindex + q.deltaQVAc)},
    };
}

} // namespace pr_impl
