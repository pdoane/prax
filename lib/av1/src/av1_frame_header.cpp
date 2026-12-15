// AV1's frame header.

#include "av1/src/av1_frame_header.h"

#include "pr/mem.h"
#include "pr/min_max.h"

#include "av1/src/av1_warp.h"

namespace pr_impl {

namespace {

constexpr uint8_t kAllFrames = (1u << kPrAv1NumRefFrames) - 1;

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
void readSuperres(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, PrAv1FrameHeader& header) {
    header.useSuperres = sequence.enableSuperres && av1BitsReadFlag(reader);
    header.superresDenom = kPrAv1SuperresNum;
    if (header.useSuperres)
        header.superresDenom = uint8_t(av1BitsRead(reader, kAv1SuperresDenomBits) + kAv1SuperresDenomMin);
    header.upscaledWidth = header.frameWidth;
    const uint32_t scaled =
        (header.upscaledWidth * kPrAv1SuperresNum + header.superresDenom / 2u) / header.superresDenom;
    header.frameWidth = max(scaled, min(16u, header.upscaledWidth));
    if (header.frameWidth == header.upscaledWidth) {
        header.useSuperres = false;
        header.superresDenom = kPrAv1SuperresNum;
    }
    header.miCols = 2 * ((header.frameWidth + 7) >> 3);
    header.miRows = 2 * ((header.frameHeight + 7) >> 3);
}

// Reads frame_size() (AV1 5.9.5). Returns false for a frame larger than the sequence's largest.
bool readFrameSize(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, PrAv1FrameHeader& header) {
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
    return true;
}

// Reads render_size() (AV1 5.9.6).
void readRenderSize(Av1BitReader& reader, PrAv1FrameHeader& header) {
    header.renderAndFrameSizeDifferent = av1BitsReadFlag(reader);
    if (header.renderAndFrameSizeDifferent) {
        header.renderWidth = av1BitsRead(reader, 16) + 1;
        header.renderHeight = av1BitsRead(reader, 16) + 1;
    } else {
        header.renderWidth = header.upscaledWidth;
        header.renderHeight = header.frameHeight;
    }
}

// Reads frame_size_with_refs() (AV1 5.9.7): the extents of the first reference frame that the header names, or its own.
// Returns false for a frame larger than the sequence's largest.
bool readFrameSizeWithRefs(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const Av1References& references,
        PrAv1FrameHeader& header) {
    for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i) {
        if (!av1BitsReadFlag(reader))   // found_ref
            continue;
        const Av1ReferenceFrame& ref = references.frames[header.refFrameIdx[i]];
        header.frameWidth = ref.upscaledWidth;
        header.frameHeight = ref.frameHeight;
        header.renderWidth = ref.renderWidth;
        header.renderHeight = ref.renderHeight;
        readSuperres(reader, sequence, header);
        return header.frameWidth != 0 && header.frameHeight != 0;
    }
    if (!readFrameSize(reader, sequence, header))
        return false;
    readRenderSize(reader, header);
    return true;
}

// Reads tile_info() (AV1 5.9.15). Returns false for tiles that break the specification's bounds (AV1 6.8.14).
bool readTileInfo(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, PrAv1FrameHeader& header) {
    PrAv1TileInfo& tiles = header.tileInfo;
    const uint32_t sbShift = sequence.use128x128Superblock ? 5 : 4;
    const uint32_t sbCols = (header.miCols + (1u << sbShift) - 1) >> sbShift;
    const uint32_t sbRows = (header.miRows + (1u << sbShift) - 1) >> sbShift;
    const uint32_t sbSize = sbShift + 2;
    const uint32_t maxTileWidthSb = uint32_t(kAv1MaxTileWidth) >> sbSize;
    uint32_t maxTileAreaSb = uint32_t(kAv1MaxTileArea) >> (2 * sbSize);
    const uint32_t minLog2TileCols = tileLog2(maxTileWidthSb, sbCols);
    const uint32_t maxLog2TileCols = tileLog2(1, min(sbCols, uint32_t(kPrAv1MaxTileCols)));
    const uint32_t maxLog2TileRows = tileLog2(1, min(sbRows, uint32_t(kPrAv1MaxTileRows)));
    const uint32_t minLog2Tiles = max(minLog2TileCols, tileLog2(maxTileAreaSb, sbRows * sbCols));
    if (av1BitsReadFlag(reader)) {      // uniform_tile_spacing_flag
        tiles.colsLog2 = minLog2TileCols;
        while (tiles.colsLog2 < maxLog2TileCols && av1BitsReadFlag(reader))
            ++tiles.colsLog2;
        const uint32_t tileWidthSb = (sbCols + (1u << tiles.colsLog2) - 1) >> tiles.colsLog2;
        uint32_t i = 0;
        for (uint32_t startSb = 0; startSb < sbCols; startSb += tileWidthSb) {
            if (i == uint32_t(kPrAv1MaxTileCols))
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
            if (i == uint32_t(kPrAv1MaxTileRows))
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
            if (i == uint32_t(kPrAv1MaxTileCols))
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
            if (i == uint32_t(kPrAv1MaxTileRows))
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
void readQuantization(Av1BitReader& reader, const PrAv1ColorConfig& color, PrAv1Quantization& out) {
    out = {};
    out.baseQIdx = uint8_t(av1BitsRead(reader, 8));
    out.deltaQYDc = readDeltaQ(reader);
    if (color.planeCount > 1) {
        out.diffUvDelta = color.separateUvDeltaQ && av1BitsReadFlag(reader);
        out.deltaQUDc = readDeltaQ(reader);
        out.deltaQUAc = readDeltaQ(reader);
        if (out.diffUvDelta) {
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

// Reads segmentation_params() (AV1 5.9.14). `out` holds the features that the frame starts from: none without a primary
// reference frame (AV1 6.8.2, setup_past_independence), and otherwise that frame's, which a frame that does not update
// its data keeps.
void readSegmentation(Av1BitReader& reader, const PrAv1FrameHeader& header, PrAv1Segmentation& out) {
    out.enabled = av1BitsReadFlag(reader);
    out.updateMap = false;
    out.temporalUpdate = false;
    out.updateData = false;
    out.segIdPreSkip = false;
    out.lastActiveSegId = 0;
    if (!out.enabled) {
        prMemZero(out.featureMasks, sizeof(out.featureMasks));
        prMemZero(out.featureData, sizeof(out.featureData));
    } else {
        if (header.primaryRefFrame == kPrAv1PrimaryRefNone) {
            out.updateMap = true;
            out.updateData = true;
        } else {
            out.updateMap = av1BitsReadFlag(reader);
            if (out.updateMap)
                out.temporalUpdate = av1BitsReadFlag(reader);
            out.updateData = av1BitsReadFlag(reader);
        }
    }
    if (out.enabled && out.updateData) {
        prMemZero(out.featureMasks, sizeof(out.featureMasks));
        prMemZero(out.featureData, sizeof(out.featureData));
        for (uint32_t i = 0; i < uint32_t(kPrAv1MaxSegments); ++i) {
            for (uint32_t j = 0; j < uint32_t(kPrAv1SegLvlMax); ++j) {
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
    for (uint32_t i = 0; i < uint32_t(kPrAv1MaxSegments); ++i) {
        for (uint32_t j = 0; j < uint32_t(kPrAv1SegLvlMax); ++j) {
            if (((out.featureMasks[i] >> j) & 1) == 0)
                continue;
            out.lastActiveSegId = uint8_t(i);
            if (j >= uint32_t(kAv1SegLvlRefFrame))
                out.segIdPreSkip = true;
        }
    }
}

// Writes the loop filter deltas that setup_past_independence sets (AV1 6.8.2).
void setDefaultDeltas(PrAv1LoopFilter& out) {
    prMemZero(out.refDeltas, sizeof(out.refDeltas));
    prMemZero(out.modeDeltas, sizeof(out.modeDeltas));
    out.refDeltas[PrAv1RefFrame_Intra] = 1;
    out.refDeltas[PrAv1RefFrame_Golden] = -1;
    out.refDeltas[PrAv1RefFrame_Altref] = -1;
    out.refDeltas[PrAv1RefFrame_Altref2] = -1;
}

// Reads loop_filter_params() (AV1 5.9.11). `out` holds the deltas that the frame starts from: the defaults without a
// primary reference frame, and otherwise that frame's (load_loop_filter_params).
void readLoopFilter(Av1BitReader& reader, const PrAv1FrameHeader& header, uint32_t planeCount, PrAv1LoopFilter& out) {
    prMemZero(out.levels, sizeof(out.levels));
    out.sharpness = 0;
    out.deltaEnabled = true;
    out.deltaUpdate = false;
    out.updateRefDeltas = 0;
    out.updateModeDeltas = 0;
    if (header.codedLossless || header.allowIntrabc) {
        setDefaultDeltas(out);
        return;
    }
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
    for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i) {
        if (av1BitsReadFlag(reader)) {
            out.updateRefDeltas = uint8_t(out.updateRefDeltas | (1u << i));
            out.refDeltas[i] = int8_t(av1BitsReadSigned(reader, 7));
        }
    }
    for (uint32_t i = 0; i < 2; ++i) {
        if (av1BitsReadFlag(reader)) {
            out.updateModeDeltas = uint8_t(out.updateModeDeltas | (1u << i));
            out.modeDeltas[i] = int8_t(av1BitsReadSigned(reader, 7));
        }
    }
}

// Reads cdef_params() (AV1 5.9.19).
void readCdef(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const PrAv1FrameHeader& header, PrAv1Cdef& out) {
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
void readRestoration(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const PrAv1FrameHeader& header,
        PrAv1LoopRestoration& out) {
    out = {};
    if (header.allLossless || header.allowIntrabc || !sequence.enableRestoration)
        return;
    bool usesChromaLr = false;
    for (uint32_t i = 0; i < sequence.color.planeCount; ++i) {
        out.types[i] = kAv1RemapLrType[av1BitsRead(reader, 2)];
        if (out.types[i] != PrAv1RestorationType_None) {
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

// Reads film_grain_params() (AV1 5.9.30). A frame that does not update its grain loads the parameters of the reference
// frame that it names (load_grain_params), which must be one of its references, all but the seed. Returns false for
// parameters that break the specification (AV1 6.8.20).
bool readFilmGrain(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const Av1References& references,
        const PrAv1FrameHeader& header, PrAv1FilmGrain& out) {
    out = {};
    if (!sequence.filmGrainParamsPresent || (!header.showFrame && !header.showableFrame))
        return true;
    out.applyGrain = av1BitsReadFlag(reader);
    if (!out.applyGrain)
        return true;
    const PrAv1ColorConfig& color = sequence.color;
    out.grainSeed = uint16_t(av1BitsRead(reader, 16));
    out.updateGrain = header.frameType != PrAv1FrameType_Inter || av1BitsReadFlag(reader);
    if (!out.updateGrain) {
        const uint8_t index = uint8_t(av1BitsRead(reader, 3));
        bool named = false;
        for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i)
            named |= header.refFrameIdx[i] == index;
        const Av1ReferenceFrame& ref = references.frames[index];
        if (!named || !ref.valid)
            return false;
        const uint16_t seed = out.grainSeed;
        out = ref.filmGrain;
        out.grainSeed = seed;
        out.updateGrain = false;
        out.paramsRefIdx = index;
        return true;
    }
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

// Reads read_interpolation_filter() (AV1 5.9.10).
PrAv1InterpFilter readInterpolationFilter(Av1BitReader& reader) {
    if (av1BitsReadFlag(reader))        // is_filter_switchable
        return PrAv1InterpFilter_Switchable;
    return PrAv1InterpFilter(av1BitsRead(reader, 2));
}

// The slots that set_frame_refs() chooses from, and the order hints of their frames relative to the frame's, shifted so
// that the frame's own is curFrameHint (AV1 7.8).
struct FrameRefs {
    bool used[kPrAv1NumRefFrames];
    int32_t shiftedOrderHints[kPrAv1NumRefFrames];
    int32_t curFrameHint;
};

// Returns the unused slot of the latest frame that follows the frame (find_latest_backward), or -1.
int32_t findLatestBackward(const FrameRefs& refs) {
    int32_t ref = -1;
    int32_t latest = 0;
    for (int32_t i = 0; i < kPrAv1NumRefFrames; ++i) {
        const int32_t hint = refs.shiftedOrderHints[i];
        if (!refs.used[i] && hint >= refs.curFrameHint && (ref < 0 || hint >= latest)) {
            ref = i;
            latest = hint;
        }
    }
    return ref;
}

// Returns the unused slot of the earliest frame that follows the frame (find_earliest_backward), or -1.
int32_t findEarliestBackward(const FrameRefs& refs) {
    int32_t ref = -1;
    int32_t earliest = 0;
    for (int32_t i = 0; i < kPrAv1NumRefFrames; ++i) {
        const int32_t hint = refs.shiftedOrderHints[i];
        if (!refs.used[i] && hint >= refs.curFrameHint && (ref < 0 || hint < earliest)) {
            ref = i;
            earliest = hint;
        }
    }
    return ref;
}

// Returns the unused slot of the latest frame that precedes the frame (find_latest_forward), or -1.
int32_t findLatestForward(const FrameRefs& refs) {
    int32_t ref = -1;
    int32_t latest = 0;
    for (int32_t i = 0; i < kPrAv1NumRefFrames; ++i) {
        const int32_t hint = refs.shiftedOrderHints[i];
        if (!refs.used[i] && hint < refs.curFrameHint && (ref < 0 || hint >= latest)) {
            ref = i;
            latest = hint;
        }
    }
    return ref;
}

// Derives the slots of the references that frame_refs_short_signaling leaves out, from the order hints of the frames in
// the slots (AV1 7.8, set_frame_refs). LAST_FRAME and GOLDEN_FRAME are given.
void setFrameRefs(const PrAv1SequenceHeader& sequence, const Av1References& references, uint32_t lastFrameIdx,
        uint32_t goldFrameIdx, PrAv1FrameHeader& header) {
    int32_t indices[kPrAv1RefsPerFrame];
    for (int32_t& index : indices)
        index = -1;
    indices[PrAv1RefFrame_Last - PrAv1RefFrame_Last] = int32_t(lastFrameIdx);
    indices[PrAv1RefFrame_Golden - PrAv1RefFrame_Last] = int32_t(goldFrameIdx);
    FrameRefs refs = {};
    refs.used[lastFrameIdx] = true;
    refs.used[goldFrameIdx] = true;
    refs.curFrameHint = 1 << (sequence.orderHintBits - 1);
    for (uint32_t i = 0; i < uint32_t(kPrAv1NumRefFrames); ++i) {
        refs.shiftedOrderHints[i] =
            refs.curFrameHint + av1RelativeDistance(sequence, references.frames[i].orderHint, header.orderHint);
    }
    int32_t ref = findLatestBackward(refs);
    if (ref >= 0) {
        indices[PrAv1RefFrame_Altref - PrAv1RefFrame_Last] = ref;
        refs.used[ref] = true;
    }
    ref = findEarliestBackward(refs);
    if (ref >= 0) {
        indices[PrAv1RefFrame_Bwdref - PrAv1RefFrame_Last] = ref;
        refs.used[ref] = true;
    }
    ref = findEarliestBackward(refs);
    if (ref >= 0) {
        indices[PrAv1RefFrame_Altref2 - PrAv1RefFrame_Last] = ref;
        refs.used[ref] = true;
    }
    constexpr PrAv1RefFrame kRefFrameList[] = {
        PrAv1RefFrame_Last2, PrAv1RefFrame_Last3, PrAv1RefFrame_Bwdref, PrAv1RefFrame_Altref2, PrAv1RefFrame_Altref,
    };
    for (PrAv1RefFrame refFrame : kRefFrameList) {
        if (indices[refFrame - PrAv1RefFrame_Last] >= 0)
            continue;
        ref = findLatestForward(refs);
        if (ref >= 0) {
            indices[refFrame - PrAv1RefFrame_Last] = ref;
            refs.used[ref] = true;
        }
    }
    // The rest take the frame that is earliest in display order.
    ref = -1;
    int32_t earliest = 0;
    for (int32_t i = 0; i < kPrAv1NumRefFrames; ++i) {
        const int32_t hint = refs.shiftedOrderHints[i];
        if (ref < 0 || hint < earliest) {
            ref = i;
            earliest = hint;
        }
    }
    for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i)
        header.refFrameIdx[i] = uint8_t(indices[i] >= 0 ? indices[i] : ref);
}

// Marks the slots not valid whose frame IDs a frame of `currentFrameId` cannot follow (AV1 7.5, mark_ref_frames).
void markRefFrames(const PrAv1SequenceHeader& sequence, uint32_t currentFrameId, Av1References& references) {
    const uint32_t diffLength = sequence.deltaFrameIdLength;
    const uint32_t idLength = sequence.frameIdLength;
    for (Av1ReferenceFrame& ref : references.frames) {
        if (currentFrameId > (1u << diffLength)) {
            if (ref.frameId > currentFrameId || ref.frameId < currentFrameId - (1u << diffLength))
                ref.valid = false;
        } else if (ref.frameId > currentFrameId && ref.frameId < (1u << idLength) + currentFrameId - (1u << diffLength)) {
            ref.valid = false;
        }
    }
}

// Reads skip_mode_params() (AV1 5.9.22): whether blocks may skip with the two nearest references in display order, one
// before the frame and one after it or the two before it.
void readSkipMode(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const Av1References& references,
        PrAv1FrameHeader& header) {
    header.skipModePresent = false;
    const bool intra = header.frameType == PrAv1FrameType_Key || header.frameType == PrAv1FrameType_IntraOnly;
    if (intra || !header.referenceSelect || !sequence.enableOrderHint)
        return;
    int32_t forwardIdx = -1;
    int32_t backwardIdx = -1;
    uint32_t forwardHint = 0;
    uint32_t backwardHint = 0;
    for (int32_t i = 0; i < kPrAv1RefsPerFrame; ++i) {
        const uint32_t refHint = references.frames[header.refFrameIdx[i]].orderHint;
        if (av1RelativeDistance(sequence, refHint, header.orderHint) < 0) {
            if (forwardIdx < 0 || av1RelativeDistance(sequence, refHint, forwardHint) > 0) {
                forwardIdx = i;
                forwardHint = refHint;
            }
        } else if (av1RelativeDistance(sequence, refHint, header.orderHint) > 0) {
            if (backwardIdx < 0 || av1RelativeDistance(sequence, refHint, backwardHint) < 0) {
                backwardIdx = i;
                backwardHint = refHint;
            }
        }
    }
    int32_t second = backwardIdx;
    if (forwardIdx < 0)
        return;
    if (backwardIdx < 0) {
        uint32_t secondHint = 0;
        for (int32_t i = 0; i < kPrAv1RefsPerFrame; ++i) {
            const uint32_t refHint = references.frames[header.refFrameIdx[i]].orderHint;
            if (av1RelativeDistance(sequence, refHint, forwardHint) < 0 &&
                    (second < 0 || av1RelativeDistance(sequence, refHint, secondHint) > 0)) {
                second = i;
                secondHint = refHint;
            }
        }
        if (second < 0)
            return;
    }
    header.skipModeFrames[0] = uint8_t(PrAv1RefFrame_Last + min(forwardIdx, second));
    header.skipModeFrames[1] = uint8_t(PrAv1RefFrame_Last + max(forwardIdx, second));
    header.skipModePresent = av1BitsReadFlag(reader);
}

// Reads decode_subexp() (AV1 5.9.27): a number below `numSyms` in a subexponential code.
uint32_t readSubexp(Av1BitReader& reader, uint32_t numSyms) {
    uint32_t i = 0;
    uint32_t mk = 0;
    const uint32_t k = 3;
    for (;;) {
        const uint32_t b2 = i != 0 ? k + i - 1 : k;
        const uint32_t a = 1u << b2;
        if (numSyms <= mk + 3 * a)
            return av1BitsReadNonSymmetric(reader, numSyms - mk) + mk;
        if (!av1BitsReadFlag(reader))   // subexp_more_bits
            return av1BitsRead(reader, b2) + mk;
        ++i;
        mk += a;
        // A conforming code ends long before its bits run out.
        if (reader.overrun || i > 31)
            return 0;
    }
}

// Returns inverse_recenter() (AV1 5.9.28).
uint32_t inverseRecenter(uint32_t r, uint32_t v) {
    if (v > 2 * r)
        return v;
    if ((v & 1) != 0)
        return r - ((v + 1) >> 1);
    return r + (v >> 1);
}

// Reads decode_signed_subexp_with_ref() (AV1 5.9.26): a number from `low` to below `high`, coded relative to `r`.
int32_t readSignedSubexpWithRef(Av1BitReader& reader, int32_t low, int32_t high, int32_t r) {
    const uint32_t mx = uint32_t(high - low);
    const uint32_t ref = uint32_t(r - low);
    const uint32_t v = readSubexp(reader, mx);
    uint32_t x = 0;
    if ((ref << 1) <= mx)
        x = inverseRecenter(ref, v);
    else
        x = mx - 1 - inverseRecenter(mx - 1 - ref, v);
    return int32_t(x) + low;
}

// Writes the identity warp to `out`.
void setIdentity(PrAv1GlobalMotion& out) {
    out = {};
    out.type = PrAv1Warp_Identity;
    out.valid = true;
    out.params[2] = 1 << kPrAv1WarpedmodelPrecBits;
    out.params[5] = 1 << kPrAv1WarpedmodelPrecBits;
}

// Reads read_global_param() (AV1 5.9.25): parameter `index` of a warp of `type`, coded relative to the same parameter
// of the warp before it, `previous`.
int32_t readGlobalParam(Av1BitReader& reader, const PrAv1FrameHeader& header, uint32_t type, uint32_t index,
        const PrAv1GlobalMotion& previous) {
    int32_t absBits = kAv1GmAbsAlphaBits;
    int32_t precBits = kAv1GmAlphaPrecBits;
    if (index < 2) {
        if (type == uint32_t(PrAv1Warp_Translation)) {
            const int32_t lowPrecision = header.allowHighPrecisionMv ? 0 : 1;
            absBits = kAv1GmAbsTransOnlyBits - lowPrecision;
            precBits = kAv1GmTransOnlyPrecBits - lowPrecision;
        } else {
            absBits = kAv1GmAbsTransBits;
            precBits = kAv1GmTransPrecBits;
        }
    }
    const int32_t precDiff = kPrAv1WarpedmodelPrecBits - precBits;
    const int32_t round = index % 3 == 2 ? 1 << kPrAv1WarpedmodelPrecBits : 0;
    const int32_t sub = index % 3 == 2 ? 1 << precBits : 0;
    const int32_t mx = 1 << absBits;
    const int32_t r = (previous.params[index] >> precDiff) - sub;
    return (readSignedSubexpWithRef(reader, -mx, mx + 1, r) * (1 << precDiff)) + round;
}

// Reads global_motion_params() (AV1 5.9.24) of an inter frame, relative to `previous`, the warps that the frame starts
// from (PrevGmParams).
void readGlobalMotion(Av1BitReader& reader, const PrAv1FrameHeader& header, const PrAv1GlobalMotion* previous,
        PrAv1GlobalMotion* out) {
    for (uint32_t ref = 0; ref < uint32_t(kPrAv1TotalRefsPerFrame); ++ref)
        setIdentity(out[ref]);
    for (uint32_t ref = PrAv1RefFrame_Last; ref <= uint32_t(PrAv1RefFrame_Altref); ++ref) {
        uint32_t type = uint32_t(PrAv1Warp_Identity);
        if (av1BitsReadFlag(reader)) {          // is_global
            if (av1BitsReadFlag(reader))        // is_rot_zoom
                type = uint32_t(PrAv1Warp_Rotzoom);
            else
                type = av1BitsReadFlag(reader) ? uint32_t(PrAv1Warp_Translation) : uint32_t(PrAv1Warp_Affine);
        }
        PrAv1GlobalMotion& gm = out[ref];
        gm.type = uint8_t(type);
        if (type >= uint32_t(PrAv1Warp_Rotzoom)) {
            gm.params[2] = readGlobalParam(reader, header, type, 2, previous[ref]);
            gm.params[3] = readGlobalParam(reader, header, type, 3, previous[ref]);
            if (type == uint32_t(PrAv1Warp_Affine)) {
                gm.params[4] = readGlobalParam(reader, header, type, 4, previous[ref]);
                gm.params[5] = readGlobalParam(reader, header, type, 5, previous[ref]);
            } else {
                gm.params[4] = -gm.params[3];
                gm.params[5] = gm.params[2];
            }
        }
        if (type >= uint32_t(PrAv1Warp_Translation)) {
            gm.params[0] = readGlobalParam(reader, header, type, 0, previous[ref]);
            gm.params[1] = readGlobalParam(reader, header, type, 1, previous[ref]);
        }
        gm.valid = av1SetupShear(gm.params).valid;
    }
}

// Reads temporal_point_info() (AV1 5.9.31) if the frame has one.
void skipTemporalPointInfo(Av1BitReader& reader, const PrAv1SequenceHeader& sequence) {
    if (sequence.decoderModelInfoPresent && !sequence.equalPictureInterval)
        av1BitsRead(reader, sequence.framePresentationTimeLength);
}

// Returns true if the blocks of `segmentId` code losslessly (AV1 5.9.2, LosslessArray).
bool segmentLossless(const PrAv1FrameHeader& header, uint32_t segmentId) {
    const PrAv1Quantization& q = header.quantization;
    return av1QIndex(header, segmentId, q.baseQIdx, true) == 0 && q.deltaQYDc == 0 && q.deltaQUAc == 0 &&
        q.deltaQUDc == 0 && q.deltaQVAc == 0 && q.deltaQVDc == 0;
}

// Derives whether every segment is lossless, and the frame after superres too (AV1 5.9.2).
void deriveLossless(PrAv1FrameHeader& header) {
    header.codedLossless = true;
    for (uint32_t segmentId = 0; segmentId < uint32_t(kPrAv1MaxSegments); ++segmentId)
        header.codedLossless &= segmentLossless(header, segmentId);
    header.allLossless = header.codedLossless && header.frameWidth == header.upscaledWidth;
}

} // namespace

int32_t av1RelativeDistance(const PrAv1SequenceHeader& sequence, uint32_t a, uint32_t b) {
    if (!sequence.enableOrderHint)
        return 0;
    const int32_t m = 1 << (sequence.orderHintBits - 1);
    const int32_t diff = int32_t(a) - int32_t(b);
    return (diff & (m - 1)) - (diff & m);
}

PrStatus av1FrameHeaderRead(Av1BitReader& reader, const PrAv1SequenceHeader& sequence, const Av1ObuHeader& obu,
        Av1References& references, PrAv1FrameHeader* out) {
    PrAv1FrameHeader header = {};
    header.primaryRefFrame = kPrAv1PrimaryRefNone;
    header.interpolationFilter = PrAv1InterpFilter_Eighttap;
    for (PrAv1GlobalMotion& gm : header.globalMotion)
        setIdentity(gm);
    if (sequence.reducedStillPictureHeader) {
        header.frameType = PrAv1FrameType_Key;
        header.showFrame = true;
        header.errorResilientMode = true;
    } else {
        header.showExistingFrame = av1BitsReadFlag(reader);
        if (header.showExistingFrame) {
            // The frame shows the frame of a slot, and its grain (load_grain_params), and is otherwise empty.
            header.frameToShowMapIdx = uint8_t(av1BitsRead(reader, 3));
            skipTemporalPointInfo(reader, sequence);
            if (sequence.frameIdNumbersPresent)
                av1BitsRead(reader, sequence.frameIdLength);    // display_frame_id
            const Av1ReferenceFrame& shown = references.frames[header.frameToShowMapIdx];
            if (reader.overrun)
                return PrStatus_InvalidData;
            if (!shown.valid)
                return PrStatus_InvalidState;
            header.frameType = shown.frameType;
            header.showFrame = true;
            header.refreshFrameFlags = header.frameType == PrAv1FrameType_Key ? kAllFrames : 0;
            header.orderHint = shown.orderHint;
            header.upscaledWidth = shown.upscaledWidth;
            header.frameWidth = shown.frameWidth;
            header.frameHeight = shown.frameHeight;
            header.renderWidth = shown.renderWidth;
            header.renderHeight = shown.renderHeight;
            header.miCols = shown.miCols;
            header.miRows = shown.miRows;
            if (sequence.filmGrainParamsPresent)
                header.filmGrain = shown.filmGrain;
            *out = header;
            return PrStatus_Ok;
        }
        header.frameType = PrAv1FrameType(av1BitsRead(reader, 2));
        header.showFrame = av1BitsReadFlag(reader);
        if (header.showFrame)
            skipTemporalPointInfo(reader, sequence);
        if (header.showFrame)
            header.showableFrame = header.frameType != PrAv1FrameType_Key;
        else
            header.showableFrame = av1BitsReadFlag(reader);
        if (header.frameType == PrAv1FrameType_Switch || (header.frameType == PrAv1FrameType_Key && header.showFrame))
            header.errorResilientMode = true;
        else
            header.errorResilientMode = av1BitsReadFlag(reader);
    }
    const bool intra = header.frameType == PrAv1FrameType_Key || header.frameType == PrAv1FrameType_IntraOnly;
    // A key frame that shows starts the sequence's references again.
    if (header.frameType == PrAv1FrameType_Key && header.showFrame) {
        for (Av1ReferenceFrame& ref : references.frames) {
            ref.valid = false;
            ref.orderHint = 0;
        }
    }
    header.disableCdfUpdate = av1BitsReadFlag(reader);
    if (sequence.forceScreenContentTools == kPrAv1SelectScreenContentTools)
        header.allowScreenContentTools = av1BitsReadFlag(reader);
    else
        header.allowScreenContentTools = sequence.forceScreenContentTools != 0;
    if (header.allowScreenContentTools) {
        if (sequence.forceIntegerMv == kPrAv1SelectIntegerMv)
            header.forceIntegerMv = av1BitsReadFlag(reader);
        else
            header.forceIntegerMv = sequence.forceIntegerMv != 0;
    }
    if (intra)
        header.forceIntegerMv = true;
    if (sequence.frameIdNumbersPresent) {
        header.currentFrameId = av1BitsRead(reader, sequence.frameIdLength);
        markRefFrames(sequence, header.currentFrameId, references);
    }
    if (header.frameType == PrAv1FrameType_Switch)
        header.frameSizeOverride = true;
    else if (!sequence.reducedStillPictureHeader)
        header.frameSizeOverride = av1BitsReadFlag(reader);
    header.orderHint = av1BitsRead(reader, sequence.orderHintBits);
    if (!intra && !header.errorResilientMode)
        header.primaryRefFrame = uint8_t(av1BitsRead(reader, 3));
    if (sequence.decoderModelInfoPresent) {
        header.bufferRemovalTimePresent = av1BitsReadFlag(reader);
        for (uint32_t i = 0; header.bufferRemovalTimePresent && i < sequence.operatingPointCount; ++i) {
            const PrAv1OperatingPoint& point = sequence.operatingPoints[i];
            if (!point.hasDecoderModel)
                continue;
            const bool inTemporalLayer = ((point.idc >> obu.temporalId) & 1) != 0;
            const bool inSpatialLayer = ((point.idc >> (obu.spatialId + 8)) & 1) != 0;
            if (point.idc == 0 || (inTemporalLayer && inSpatialLayer))
                av1BitsRead(reader, sequence.bufferRemovalTimeLength);
        }
    }
    if (header.frameType == PrAv1FrameType_Switch || (header.frameType == PrAv1FrameType_Key && header.showFrame))
        header.refreshFrameFlags = kAllFrames;
    else
        header.refreshFrameFlags = uint8_t(av1BitsRead(reader, 8));
    // An intra-only frame refreshes some reference but not all (AV1 6.8.2).
    if (header.frameType == PrAv1FrameType_IntraOnly && header.refreshFrameFlags == kAllFrames)
        return PrStatus_InvalidData;
    if ((!intra || header.refreshFrameFlags != kAllFrames) && header.errorResilientMode && sequence.enableOrderHint) {
        // A slot whose frame is not the one that the frame expects there is not valid, and holds that order hint.
        for (Av1ReferenceFrame& ref : references.frames) {
            const uint8_t expected = uint8_t(av1BitsRead(reader, sequence.orderHintBits));     // ref_order_hint
            if (expected != ref.orderHint) {
                ref.valid = false;
                ref.orderHint = expected;
            }
        }
    }
    if (intra) {
        if (!readFrameSize(reader, sequence, header))
            return PrStatus_InvalidData;
        readRenderSize(reader, header);
        if (header.allowScreenContentTools && header.upscaledWidth == header.frameWidth)
            header.allowIntrabc = av1BitsReadFlag(reader);
    } else {
        if (sequence.enableOrderHint)
            header.frameRefsShortSignaling = av1BitsReadFlag(reader);
        if (header.frameRefsShortSignaling) {
            const uint32_t lastFrameIdx = av1BitsRead(reader, 3);
            const uint32_t goldFrameIdx = av1BitsRead(reader, 3);
            setFrameRefs(sequence, references, lastFrameIdx, goldFrameIdx, header);
        }
        for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i) {
            if (!header.frameRefsShortSignaling)
                header.refFrameIdx[i] = uint8_t(av1BitsRead(reader, 3));
            if (sequence.frameIdNumbersPresent) {
                const uint32_t delta = av1BitsRead(reader, sequence.deltaFrameIdLength) + 1;
                const uint32_t span = 1u << sequence.frameIdLength;
                header.expectedFrameIds[i] = (header.currentFrameId + span - delta) % span;
            }
            // An inter frame predicts from frames that its slots hold (AV1 6.8.2).
            if (!references.frames[header.refFrameIdx[i]].valid)
                return reader.overrun ? PrStatus_InvalidData : PrStatus_InvalidState;
        }
        if (header.frameSizeOverride && !header.errorResilientMode) {
            if (!readFrameSizeWithRefs(reader, sequence, references, header))
                return PrStatus_InvalidData;
        } else {
            if (!readFrameSize(reader, sequence, header))
                return PrStatus_InvalidData;
            readRenderSize(reader, header);
        }
        header.allowHighPrecisionMv = header.forceIntegerMv ? false : av1BitsReadFlag(reader);
        header.interpolationFilter = readInterpolationFilter(reader);
        header.isMotionModeSwitchable = av1BitsReadFlag(reader);
        if (!header.errorResilientMode && sequence.enableRefFrameMvs)
            header.useRefFrameMvs = av1BitsReadFlag(reader);
        for (uint32_t i = 0; i < uint32_t(kPrAv1RefsPerFrame); ++i) {
            const uint32_t refFrame = PrAv1RefFrame_Last + i;
            const uint8_t hint = references.frames[header.refFrameIdx[i]].orderHint;
            header.orderHints[refFrame] = hint;
            header.refFrameSignBias[refFrame] = av1RelativeDistance(sequence, hint, header.orderHint) > 0;
        }
    }
    if (sequence.reducedStillPictureHeader || header.disableCdfUpdate)
        header.disableFrameEndUpdateCdf = true;
    else
        header.disableFrameEndUpdateCdf = av1BitsReadFlag(reader);

    // The state that the frame starts from: none without a primary reference frame (setup_past_independence), and
    // otherwise that frame's (load_previous).
    PrAv1GlobalMotion previousMotion[kPrAv1TotalRefsPerFrame];
    if (header.primaryRefFrame == kPrAv1PrimaryRefNone) {
        for (PrAv1GlobalMotion& gm : previousMotion)
            setIdentity(gm);
        setDefaultDeltas(header.loopFilter);
    } else {
        if (header.primaryRefFrame >= uint32_t(kPrAv1RefsPerFrame))
            return PrStatus_InvalidData;
        const Av1ReferenceFrame& previous = references.frames[header.refFrameIdx[header.primaryRefFrame]];
        if (!previous.valid)
            return PrStatus_InvalidState;
        for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i)
            previousMotion[i] = previous.globalMotion[i];
        prMemCopy(header.loopFilter.refDeltas, previous.loopFilterRefDeltas, sizeof(header.loopFilter.refDeltas));
        prMemCopy(header.loopFilter.modeDeltas, previous.loopFilterModeDeltas, sizeof(header.loopFilter.modeDeltas));
        prMemCopy(header.segmentation.featureMasks, previous.segmentationFeatureMasks,
            sizeof(header.segmentation.featureMasks));
        prMemCopy(header.segmentation.featureData, previous.segmentationFeatureData,
            sizeof(header.segmentation.featureData));
    }
    if (!readTileInfo(reader, sequence, header))
        return PrStatus_InvalidData;
    readQuantization(reader, sequence.color, header.quantization);
    readSegmentation(reader, header, header.segmentation);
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
    deriveLossless(header);
    // A lossless frame keeps its quantizer index (AV1 6.8.2).
    if (header.codedLossless && header.delta.qPresent)
        return PrStatus_InvalidData;
    readLoopFilter(reader, header, sequence.color.planeCount, header.loopFilter);
    readCdef(reader, sequence, header, header.cdef);
    readRestoration(reader, sequence, header, header.restoration);
    // read_tx_mode() (AV1 5.9.21).
    if (header.codedLossless)
        header.txMode = PrAv1TxMode_Only4x4;
    else
        header.txMode = av1BitsReadFlag(reader) ? PrAv1TxMode_Select : PrAv1TxMode_Largest;
    // frame_reference_mode() (AV1 5.9.23).
    header.referenceSelect = intra ? false : av1BitsReadFlag(reader);
    readSkipMode(reader, sequence, references, header);
    if (!intra && !header.errorResilientMode && sequence.enableWarpedMotion)
        header.allowWarpedMotion = av1BitsReadFlag(reader);
    header.reducedTxSet = av1BitsReadFlag(reader);
    if (!intra)
        readGlobalMotion(reader, header, previousMotion, header.globalMotion);
    if (!readFilmGrain(reader, sequence, references, header, header.filmGrain) || reader.overrun)
        return PrStatus_InvalidData;
    *out = header;
    return PrStatus_Ok;
}

void av1ReferencesUpdate(Av1References& references, const PrAv1SequenceHeader& sequence, const PrAv1FrameHeader& header) {
    if (header.showExistingFrame) {
        // A key frame that shows again refreshes every slot with itself (AV1 7.21), and any other changes none.
        if (header.frameType == PrAv1FrameType_Key) {
            const Av1ReferenceFrame shown = references.frames[header.frameToShowMapIdx];
            for (Av1ReferenceFrame& ref : references.frames)
                ref = shown;
        }
        return;
    }
    Av1ReferenceFrame saved = {};
    saved.valid = true;
    saved.frameId = header.currentFrameId;
    saved.frameType = header.frameType;
    saved.showableFrame = header.showableFrame;
    saved.upscaledWidth = header.upscaledWidth;
    saved.frameWidth = header.frameWidth;
    saved.frameHeight = header.frameHeight;
    saved.renderWidth = header.renderWidth;
    saved.renderHeight = header.renderHeight;
    saved.miCols = header.miCols;
    saved.miRows = header.miRows;
    saved.bitDepth = sequence.color.bitDepth;
    saved.subsamplingX = sequence.color.subsamplingX;
    saved.subsamplingY = sequence.color.subsamplingY;
    saved.orderHint = uint8_t(header.orderHint);
    for (uint32_t i = 0; i < uint32_t(kPrAv1TotalRefsPerFrame); ++i) {
        saved.savedOrderHints[i] = header.orderHints[i];
        saved.savedSignBias[i] = header.refFrameSignBias[i];
        saved.globalMotion[i] = header.globalMotion[i];
    }
    saved.disableFrameEndUpdateCdf = header.disableFrameEndUpdateCdf;
    saved.segmentationEnabled = header.segmentation.enabled;
    prMemCopy(saved.loopFilterRefDeltas, header.loopFilter.refDeltas, sizeof(saved.loopFilterRefDeltas));
    prMemCopy(saved.loopFilterModeDeltas, header.loopFilter.modeDeltas, sizeof(saved.loopFilterModeDeltas));
    prMemCopy(saved.segmentationFeatureMasks, header.segmentation.featureMasks, sizeof(saved.segmentationFeatureMasks));
    prMemCopy(saved.segmentationFeatureData, header.segmentation.featureData, sizeof(saved.segmentationFeatureData));
    saved.filmGrain = header.filmGrain;
    for (uint32_t i = 0; i < uint32_t(kPrAv1NumRefFrames); ++i) {
        if (((header.refreshFrameFlags >> i) & 1) != 0)
            references.frames[i] = saved;
    }
}

uint32_t av1QIndex(const PrAv1FrameHeader& header, uint32_t segmentId, uint32_t currentQIndex, bool ignoreDeltaQ) {
    const bool useDeltaQ = !ignoreDeltaQ && header.delta.qPresent;
    if (av1SegmentFeatureActive(header, segmentId, kAv1SegLvlAltQ)) {
        const int32_t data = header.segmentation.featureData[segmentId][kAv1SegLvlAltQ];
        const int32_t base = useDeltaQ ? int32_t(currentQIndex) : int32_t(header.quantization.baseQIdx);
        return uint32_t(clamp(base + data, 0, 255));
    }
    return useDeltaQ ? currentQIndex : header.quantization.baseQIdx;
}

void av1SegmentsDerive(const PrAv1SequenceHeader& sequence, const PrAv1FrameHeader& header, Av1Segments* out) {
    const PrAv1Quantization& q = header.quantization;
    *out = {};
    for (uint32_t segmentId = 0; segmentId < uint32_t(kPrAv1MaxSegments); ++segmentId) {
        const bool lossless = segmentLossless(header, segmentId);
        out->lossless[segmentId] = lossless;
        if (q.usingQmatrix) {
            out->qmLevels[0][segmentId] = lossless ? 15 : q.qmY;
            out->qmLevels[1][segmentId] = lossless ? 15 : q.qmU;
            out->qmLevels[2][segmentId] = lossless ? 15 : q.qmV;
        }
        out->dequantizers[segmentId] = av1Dequantizer(header, sequence.color.bitDepth, segmentId, q.baseQIdx);
    }
}

uint16_t av1DcQ(uint32_t bitDepth, int32_t index) {
    return kAv1DcQlookup[(bitDepth - 8) >> 1][clamp(index, 0, 255)];
}

uint16_t av1AcQ(uint32_t bitDepth, int32_t index) {
    return kAv1AcQlookup[(bitDepth - 8) >> 1][clamp(index, 0, 255)];
}

Av1Dequantizer av1Dequantizer(const PrAv1FrameHeader& header, uint32_t bitDepth, uint32_t segmentId,
        uint32_t currentQIndex) {
    const PrAv1Quantization& q = header.quantization;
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
