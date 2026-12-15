// AV1's tile decoding.

#include "av1/src/av1_tile_decoder.h"

#include "pr/align.h"
#include "pr/assert.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/min_max.h"
#include "pr/simd.h"

#include "av1/src/av1_intra.h"
#include "av1/src/av1_symbol.h"

namespace pr_impl {

namespace {

// The entries of the context arrays past MiCols or MiRows, which cover the blocks that extend past the frame's edge to
// a whole superblock.
constexpr uint32_t kContextPadding = 32;

// The alignment of each context array within the tile decoder's storage, in bytes.
constexpr uint64_t kArrayAlignment = 64;

// The stride of the color maps of a palette, in indices.
constexpr uint32_t kColorMapStride = 64;

// The size of the motion vector stack (MAX_REF_MV_STACK_SIZE).
constexpr uint32_t kMvStackSize = kAv1MaxRefMvStackSize;

// The decoding of one tile: its symbols, its bounds, and the variables of the syntax that persist from one block to the
// next.
struct Tile {
    Av1TileDecoder& decoder;
    Av1SymbolDecoder symbols;
    const PrAv1SequenceHeader& sequence;
    const PrAv1FrameHeader& header;
    const Av1Segments& segments;
    Av1FrameState& state;
    Av1Reconstructor& reconstructor;

    // The mode info rows [miRowStart, miRowEnd) and columns [miColStart, miColEnd) that the tile covers.
    int32_t miRowStart;
    int32_t miRowEnd;
    int32_t miColStart;
    int32_t miColEnd;

    uint32_t planeCount;                    // NumPlanes
    uint32_t subsamplingX;
    uint32_t subsamplingY;
    uint32_t bitDepth;
    Av1BlockSize sbSize;                    // the superblock's size: 64x64 or 128x128
    uint32_t sbSize4;                       // the superblock's size in 4x4 blocks
    uint32_t sbMask;                        // the mask of a mode info position within its superblock

    // The mode info position of the superblock being decoded.
    uint32_t sbRow;
    uint32_t sbCol;

    uint32_t currentQIndex;                 // CurrentQIndex
    int8_t deltaLf[kAv1FrameLfCount];       // DeltaLF
    bool readDeltas;                        // ReadDeltas

    // The loop restoration coefficients that the next unit of each plane codes its own against (RefLrWiener and
    // RefSgrXqd).
    int8_t refLrWiener[3][2][kAv1WienerCoeffs];
    int16_t refSgrXqd[3][2];
};

// The syntax of the block being decoded (AV1 5.11.5), named as the specification names it.
struct Block {
    uint32_t miRow;
    uint32_t miCol;
    Av1BlockSize size;                      // MiSize
    uint32_t bw4;
    uint32_t bh4;
    bool hasChroma;
    bool availU;
    bool availL;
    bool availUChroma;
    bool availLChroma;

    uint8_t segmentId;
    bool lossless;
    bool skip;
    bool useIntrabc;
    bool isInter;                           // the block copies from its own frame
    Av1PredictionMode yMode;
    Av1PredictionMode uvMode;
    int8_t angleDeltaY;
    int8_t angleDeltaUv;
    bool useFilterIntra;
    Av1FilterIntraMode filterIntraMode;
    int8_t cflAlphaU;
    int8_t cflAlphaV;

    // PaletteSizeY and PaletteSizeUV, and the colors of luma, U and V (palette_colors_y, palette_colors_u and
    // palette_colors_v).
    uint8_t paletteSizeY;
    uint8_t paletteSizeUv;
    uint16_t paletteColors[3][kAv1PaletteColors];

    Av1TxSize txSize;
    Av1Mv mv;                               // Mv[ 0 ]: the motion vector of intra block copy

    // The extent of the luma samples that the block's luma transform blocks have predicted (MaxLumaW and MaxLumaH).
    uint32_t maxLumaWidth;
    uint32_t maxLumaHeight;

    Av1Dequantizer dequantizer;             // the block's quantizer steps, at CurrentQIndex
};

// A scan order of a transform's coefficients (AV1 5.11.41): the position of each, in a table of bytes or of 16-bit
// positions.
struct Scan {
    const uint8_t* PR_NULLABLE narrow;
    const uint16_t* PR_NULLABLE wide;
};

// The candidate motion vectors of intra block copy (AV1 7.10.2), with the weights that order them.
struct MvStack {
    uint32_t count;                         // NumMvFound
    Av1Mv mvs[kMvStackSize];                // RefStackMv[ idx ][ 0 ]
    uint32_t weights[kMvStackSize];         // WeightStack
};

// Returns the mode info of the 4x4 block at `row` and `col`, which lie within the frame.
Av1ModeInfo& modeInfo(const Tile& t, uint32_t row, uint32_t col) {
    PR_ASSERT(row < t.state.miRows && col < t.state.miCols);
    return t.state.modeInfo[size_t(row) * t.state.miCols + col];
}

// Returns true if the position lies within the tile (AV1 5.11.51, is_inside).
bool isInside(const Tile& t, int32_t row, int32_t col) {
    return col >= t.miColStart && col < t.miColEnd && row >= t.miRowStart && row < t.miRowEnd;
}

// Returns get_plane_residual_size( size, plane ) (AV1 5.11.38).
Av1BlockSize planeResidualSize(const Tile& t, Av1BlockSize size, uint32_t plane) {
    const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
    const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
    return kAv1SubsampledSize[size][subX][subY];
}

// Returns the transform size that `width` by `height` samples have (AV1 5.11.36, find_tx_size).
Av1TxSize findTxSize(uint32_t width, uint32_t height) {
    for (uint32_t txSize = 0; txSize < uint32_t(kAv1TxSizesAll); ++txSize) {
        if (kAv1TxWidth[txSize] == width && kAv1TxHeight[txSize] == height)
            return Av1TxSize(txSize);
    }
    PR_ASSERT(false);
    return Av1TxSize_4x4;
}

// Returns CeilLog2( x ) (AV1 4.7).
uint32_t ceilLog2(uint32_t x) {
    return x < 2 ? 0 : prU64HighestBit(x - 1) + 1;
}

// ---------------------------------------------------------------------------------------------------------------------
// Symbols

PR_FORCE_INLINE uint32_t readLiteral(Tile& t, uint32_t bits) {
    return av1SymbolReadLiteral(t.symbols, bits);
}

PR_FORCE_INLINE bool readBool(Tile& t) {
    return av1SymbolReadBool(t.symbols);
}

template <size_t N>
PR_FORCE_INLINE uint32_t readSymbol(Tile& t, uint16_t (&cdf)[N]) {
    return av1SymbolRead(t.symbols, cdf);
}

// ---------------------------------------------------------------------------------------------------------------------
// Contexts

// Clears the contexts of the tile's columns (AV1 6.10.2, clear_above_context).
void clearAboveContext(Tile& t) {
    Av1TileDecoder& d = t.decoder;
    for (uint32_t plane = 0; plane < t.planeCount; ++plane) {
        prMemZero(d.aboveLevels[plane], d.columns);
        prMemZero(d.aboveDcs[plane], d.columns);
    }
}

// Clears the contexts of the rows of the superblock row at `row` (AV1 6.10.2, clear_left_context). Only the blocks of
// that superblock row read them.
void clearLeftContext(Tile& t, uint32_t row) {
    Av1TileDecoder& d = t.decoder;
    for (uint32_t plane = 0; plane < t.planeCount; ++plane) {
        const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
        const uint32_t start = row >> subY;
        const uint32_t count = min(t.sbSize4 >> subY, d.rows - start);
        prMemZero(d.leftLevels[plane] + start, count);
        prMemZero(d.leftDcs[plane] + start, count);
    }
}

// Clears the CDEF presets of the superblock at `row` and `col` (AV1 5.11.55, clear_cdef).
void clearCdef(Tile& t, uint32_t row, uint32_t col) {
    Av1FrameState& s = t.state;
    const uint32_t blocks = t.sbSize == Av1BlockSize_128x128 ? 2 : 1;
    for (uint32_t i = 0; i < blocks; ++i) {
        for (uint32_t j = 0; j < blocks; ++j)
            s.cdefIndices[size_t((row >> 4) + i) * s.cdefCols + (col >> 4) + j] = -1;
    }
}

// Marks the 4x4 blocks along the top and left of the superblock at `row` and `col` decoded, and those within it not
// (AV1 5.11.3, clear_block_decoded_flags).
void clearBlockDecodedFlags(Tile& t, uint32_t row, uint32_t col) {
    for (uint32_t plane = 0; plane < t.planeCount; ++plane) {
        const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
        const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
        const int32_t sbWidth4 = (t.miColEnd - int32_t(col)) >> subX;
        const int32_t sbHeight4 = (t.miRowEnd - int32_t(row)) >> subY;
        const int32_t rows = int32_t(t.sbSize4 >> subY);
        const int32_t cols = int32_t(t.sbSize4 >> subX);
        // The row above is decoded up to the superblock's width within the tile, and each row within it only at its
        // left, above the superblock's height within the tile; the row below it is not.
        bool (*flags)[kAv1MaxSbSize / 4 + 3] = t.decoder.blockDecoded[plane];
        const size_t width = size_t(cols) + 2;
        const size_t above = size_t(clamp(sbWidth4 + 1, 0, cols + 2));
        prMemFill(flags[0], 1, above);
        prMemFill(flags[0] + above, 0, width - above);
        for (int32_t y = 0; y <= rows; ++y) {
            flags[y + 1][0] = y < sbHeight4 && y < rows;
            prMemFill(flags[y + 1] + 1, 0, width - 1);
        }
    }
}

// Returns BlockDecoded[ plane ][ row ][ col ], at a row and column within the superblock that may be -1.
bool blockDecoded(const Tile& t, uint32_t plane, int32_t row, int32_t col) {
    return t.decoder.blockDecoded[plane][row + 1][col + 1];
}

// ---------------------------------------------------------------------------------------------------------------------
// Loop restoration (AV1 5.11.57, 5.11.58)

// Reads decode_subexp_bool( numSyms, k ).
uint32_t decodeSubexpBool(Tile& t, uint32_t numSyms, uint32_t k) {
    uint32_t i = 0;
    uint32_t mk = 0;
    for (;;) {
        const uint32_t b2 = i > 0 ? k + i - 1 : k;
        const uint32_t a = 1u << b2;
        if (numSyms <= mk + 3 * a)
            return av1SymbolReadNonSymmetric(t.symbols, numSyms - mk) + mk;
        if (!readBool(t))
            return readLiteral(t, b2) + mk;
        ++i;
        mk += a;
    }
}

int32_t inverseRecenter(int32_t r, int32_t v) {
    if (v > 2 * r)
        return v;
    if ((v & 1) != 0)
        return r - ((v + 1) >> 1);
    return r + (v >> 1);
}

// Reads decode_signed_subexp_with_ref_bool( low, high, k, r ).
int32_t decodeSignedSubexpWithRefBool(Tile& t, int32_t low, int32_t high, uint32_t k, int32_t r) {
    const int32_t mx = high - low;
    const int32_t ref = r - low;
    const int32_t v = int32_t(decodeSubexpBool(t, uint32_t(mx), k));
    const int32_t x = (ref << 1) <= mx ? inverseRecenter(ref, v) : mx - 1 - inverseRecenter(mx - 1 - ref, v);
    return x + low;
}

// Reads read_lr_unit( plane, unitRow, unitCol ).
void readLrUnit(Tile& t, uint32_t plane, uint32_t unitRow, uint32_t unitCol) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const PrAv1RestorationType frameType = t.header.restoration.types[plane];
    PrAv1RestorationType type = PrAv1RestorationType_None;
    if (frameType == PrAv1RestorationType_Wiener)
        type = readSymbol(t, cdfs.useWiener) != 0 ? PrAv1RestorationType_Wiener : PrAv1RestorationType_None;
    else if (frameType == PrAv1RestorationType_Sgrproj)
        type = readSymbol(t, cdfs.useSgrproj) != 0 ? PrAv1RestorationType_Sgrproj : PrAv1RestorationType_None;
    else
        type = PrAv1RestorationType(readSymbol(t, cdfs.restorationType));
    Av1RestorationUnit& unit = t.state.restorationUnits[plane][size_t(unitRow) * t.state.restorationCols[plane] + unitCol];
    unit = Av1RestorationUnit{.type = type};
    if (type == PrAv1RestorationType_Wiener) {
        for (uint32_t pass = 0; pass < 2; ++pass) {
            const uint32_t firstCoeff = plane > 0 ? 1 : 0;
            for (uint32_t j = firstCoeff; j < uint32_t(kAv1WienerCoeffs); ++j) {
                const int32_t v = decodeSignedSubexpWithRefBool(t, kAv1WienerTapsMin[j], kAv1WienerTapsMax[j] + 1,
                    kAv1WienerTapsK[j], t.refLrWiener[plane][pass][j]);
                unit.wiener[pass][j] = int8_t(v);
                t.refLrWiener[plane][pass][j] = int8_t(v);
            }
        }
    } else if (type == PrAv1RestorationType_Sgrproj) {
        const uint32_t set = readLiteral(t, kAv1SgrprojParamsBits);
        unit.sgrSet = uint8_t(set);
        for (uint32_t i = 0; i < 2; ++i) {
            const uint32_t radius = kAv1SgrParams[set][i * 2];
            const int32_t low = kAv1SgrprojXqdMin[i];
            const int32_t high = kAv1SgrprojXqdMax[i];
            int32_t v = 0;
            if (radius != 0)
                v = decodeSignedSubexpWithRefBool(t, low, high + 1, kAv1SgrprojPrjSubexpK, t.refSgrXqd[plane][i]);
            else if (i == 1)
                v = clamp((1 << kAv1SgrprojPrjBits) - t.refSgrXqd[plane][0], low, high);
            unit.sgrXqd[i] = int16_t(v);
            t.refSgrXqd[plane][i] = int16_t(v);
        }
    }
}

// Reads read_lr( r, c, bSize ): the loop restoration units whose top-left sample lies in the superblock.
void readLr(Tile& t, uint32_t row, uint32_t col, Av1BlockSize size) {
    const PrAv1FrameHeader& h = t.header;
    if (h.allowIntrabc)
        return;
    const uint32_t w = kAv1Num4x4BlocksWide[size];
    const uint32_t hgt = kAv1Num4x4BlocksHigh[size];
    for (uint32_t plane = 0; plane < t.planeCount; ++plane) {
        if (h.restoration.types[plane] == PrAv1RestorationType_None)
            continue;
        const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
        const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
        const uint32_t unitSize = h.restoration.unitSizes[plane];
        const uint32_t unitRows = t.state.restorationRows[plane];
        const uint32_t unitCols = t.state.restorationCols[plane];
        const uint32_t unitRowStart = (row * (uint32_t(kAv1MiSize) >> subY) + unitSize - 1) / unitSize;
        const uint32_t unitRowEnd = min(unitRows, ((row + hgt) * (uint32_t(kAv1MiSize) >> subY) + unitSize - 1) / unitSize);
        uint32_t numerator = uint32_t(kAv1MiSize) >> subX;
        uint32_t denominator = unitSize;
        if (h.useSuperres) {
            numerator = (uint32_t(kAv1MiSize) >> subX) * h.superresDenom;
            denominator = unitSize * uint32_t(kPrAv1SuperresNum);
        }
        const uint32_t unitColStart = (col * numerator + denominator - 1) / denominator;
        const uint32_t unitColEnd = min(unitCols, ((col + w) * numerator + denominator - 1) / denominator);
        for (uint32_t unitRow = unitRowStart; unitRow < unitRowEnd; ++unitRow) {
            for (uint32_t unitCol = unitColStart; unitCol < unitColEnd; ++unitCol)
                readLrUnit(t, plane, unitRow, unitCol);
        }
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Mode info (AV1 5.11.7 to 5.11.18)

// Returns neg_deinterleave( diff, ref, max ) (AV1 5.11.9).
int32_t negDeinterleave(int32_t diff, int32_t ref, int32_t max) {
    if (ref == 0)
        return diff;
    if (ref >= max - 1)
        return max - diff - 1;
    if (2 * ref < max) {
        if (diff <= 2 * ref) {
            if ((diff & 1) != 0)
                return ref + ((diff + 1) >> 1);
            return ref - (diff >> 1);
        }
        return diff;
    }
    if (diff <= 2 * (max - ref - 1)) {
        if ((diff & 1) != 0)
            return ref + ((diff + 1) >> 1);
        return ref - (diff >> 1);
    }
    return max - (diff + 1);
}

// Reads intra_segment_id( ) (AV1 5.11.8, 5.11.9). Returns false for a segment past LastActiveSegId.
bool readIntraSegmentId(Tile& t, Block& b) {
    const PrAv1Segmentation& seg = t.header.segmentation;
    b.segmentId = 0;
    if (seg.enabled) {
        const int32_t prevUL = b.availU && b.availL ? modeInfo(t, b.miRow - 1, b.miCol - 1).segmentId : -1;
        const int32_t prevU = b.availU ? modeInfo(t, b.miRow - 1, b.miCol).segmentId : -1;
        const int32_t prevL = b.availL ? modeInfo(t, b.miRow, b.miCol - 1).segmentId : -1;
        int32_t pred = 0;
        if (prevU == -1)
            pred = prevL == -1 ? 0 : prevL;
        else if (prevL == -1)
            pred = prevU;
        else
            pred = prevUL == prevU ? prevU : prevL;
        int32_t segmentId = pred;
        if (!b.skip) {
            uint32_t ctx = 0;
            if (prevUL < 0)
                ctx = 0;
            else if (prevUL == prevU && prevUL == prevL)
                ctx = 2;
            else if (prevUL == prevU || prevUL == prevL || prevU == prevL)
                ctx = 1;
            const int32_t coded = int32_t(readSymbol(t, t.decoder.cdfs.segmentId[ctx]));
            segmentId = negDeinterleave(coded, pred, int32_t(seg.lastActiveSegId) + 1);
        }
        if (segmentId < 0 || segmentId > int32_t(seg.lastActiveSegId))
            return false;
        b.segmentId = uint8_t(segmentId);
    }
    b.lossless = t.segments.lossless[b.segmentId];
    return true;
}

// Reads read_skip( ) (AV1 5.11.11).
void readSkip(Tile& t, Block& b) {
    if (t.header.segmentation.segIdPreSkip && av1SegmentFeatureActive(t.header, b.segmentId, kAv1SegLvlSkip)) {
        b.skip = true;
        return;
    }
    uint32_t ctx = 0;
    if (b.availU)
        ctx += modeInfo(t, b.miRow - 1, b.miCol).skip ? 1 : 0;
    if (b.availL)
        ctx += modeInfo(t, b.miRow, b.miCol - 1).skip ? 1 : 0;
    b.skip = readSymbol(t, t.decoder.cdfs.skip[ctx]) != 0;
}

// Reads read_cdef( ) (AV1 5.11.56): the CDEF preset of the 64x64 block that the block starts, which covers each 64x64
// block of a larger one.
void readCdef(Tile& t, const Block& b) {
    const PrAv1FrameHeader& h = t.header;
    if (b.skip || h.codedLossless || !t.sequence.enableCdef || h.allowIntrabc)
        return;
    Av1FrameState& s = t.state;
    const uint32_t row = b.miRow >> 4;
    const uint32_t col = b.miCol >> 4;
    int8_t& index = s.cdefIndices[size_t(row) * s.cdefCols + col];
    if (index != -1)
        return;
    index = int8_t(readLiteral(t, h.cdef.bits));
    const uint32_t rows = max(b.bh4 >> 4, 1u);
    const uint32_t cols = max(b.bw4 >> 4, 1u);
    for (uint32_t i = 0; i < rows; ++i) {
        for (uint32_t j = 0; j < cols; ++j)
            s.cdefIndices[size_t(row + i) * s.cdefCols + col + j] = index;
    }
}

// Reads a delta's absolute value: the symbol, or past it a count of bits and the bits (AV1 5.11.12, 5.11.13).
uint32_t readDeltaAbs(Tile& t, uint16_t (&cdf)[kAv1DeltaQSmall + 2]) {
    uint32_t value = readSymbol(t, cdf);
    if (value == uint32_t(kAv1DeltaQSmall)) {
        const uint32_t remBits = readLiteral(t, 3) + 1;
        value = readLiteral(t, remBits) + (1u << remBits) + 1;
    }
    return value;
}

// Reads read_delta_qindex( ) (AV1 5.11.12).
void readDeltaQIndex(Tile& t, const Block& b) {
    if ((b.size == t.sbSize && b.skip) || !t.readDeltas)
        return;
    const int32_t deltaAbs = int32_t(readDeltaAbs(t, t.decoder.cdfs.deltaQ));
    if (deltaAbs == 0)
        return;
    const int32_t reduced = readLiteral(t, 1) != 0 ? -deltaAbs : deltaAbs;
    t.currentQIndex = uint32_t(clamp(int32_t(t.currentQIndex) + reduced * (1 << t.header.delta.qRes), 1, 255));
}

// Reads read_delta_lf( ) (AV1 5.11.13).
void readDeltaLf(Tile& t, const Block& b) {
    const PrAv1Delta& delta = t.header.delta;
    if ((b.size == t.sbSize && b.skip) || !t.readDeltas || !delta.lfPresent)
        return;
    uint32_t frameLfCount = 1;
    if (delta.lfMulti)
        frameLfCount = t.planeCount > 1 ? uint32_t(kAv1FrameLfCount) : uint32_t(kAv1FrameLfCount) - 2;
    for (uint32_t i = 0; i < frameLfCount; ++i) {
        Av1Cdfs& cdfs = t.decoder.cdfs;
        const int32_t deltaAbs = int32_t(readDeltaAbs(t, delta.lfMulti ? cdfs.deltaLfMulti[i] : cdfs.deltaLf));
        if (deltaAbs == 0)
            continue;
        const int32_t reduced = readLiteral(t, 1) != 0 ? -deltaAbs : deltaAbs;
        t.deltaLf[i] =
            int8_t(clamp(t.deltaLf[i] + reduced * (1 << delta.lfRes), -kAv1MaxLoopFilter, kAv1MaxLoopFilter));
    }
}

// Reads intra_angle_info_y( ) or intra_angle_info_uv( ) (AV1 5.11.42, 5.11.43) for `mode`.
int8_t readAngleDelta(Tile& t, const Block& b, Av1PredictionMode mode) {
    if (b.size < Av1BlockSize_8x8 || !av1IsDirectionalMode(mode))
        return 0;
    return int8_t(int32_t(readSymbol(t, t.decoder.cdfs.angleDelta[mode - Av1PredictionMode_V])) - kAv1MaxAngleDelta);
}

// Reads read_cfl_alphas( ) (AV1 5.11.45).
void readCflAlphas(Tile& t, Block& b) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const uint32_t signs = readSymbol(t, cdfs.cflSign);
    const uint32_t signU = (signs + 1) / 3;
    const uint32_t signV = (signs + 1) % 3;
    b.cflAlphaU = 0;
    b.cflAlphaV = 0;
    if (signU != Av1CflSign_Zero) {
        const int32_t alpha = 1 + int32_t(readSymbol(t, cdfs.cflAlpha[(signU - 1) * 3 + signV]));
        b.cflAlphaU = int8_t(signU == Av1CflSign_Neg ? -alpha : alpha);
    }
    if (signV != Av1CflSign_Zero) {
        const int32_t alpha = 1 + int32_t(readSymbol(t, cdfs.cflAlpha[(signV - 1) * 3 + signU]));
        b.cflAlphaV = int8_t(signV == Av1CflSign_Neg ? -alpha : alpha);
    }
}

// Returns the palette cache of `plane`'s type (AV1 5.11.46, get_palette_cache): the colors of the palettes above and to
// the left, sorted, without duplicates.
uint32_t paletteCache(const Tile& t, const Block& b, uint32_t plane, uint16_t* cache) {
    uint32_t aboveN = 0;
    if (((b.miRow * uint32_t(kAv1MiSize)) % 64) != 0)
        aboveN = modeInfo(t, b.miRow - 1, b.miCol).paletteSizes[plane];
    uint32_t leftN = 0;
    if (b.availL)
        leftN = modeInfo(t, b.miRow, b.miCol - 1).paletteSizes[plane];
    const uint16_t* above = t.decoder.abovePalettes[b.miCol].colors[plane];
    const uint16_t* left = t.decoder.leftPalettes[b.miRow].colors[plane];
    uint32_t aboveIdx = 0;
    uint32_t leftIdx = 0;
    uint32_t n = 0;
    while (aboveIdx < aboveN && leftIdx < leftN) {
        const uint16_t aboveC = above[aboveIdx];
        const uint16_t leftC = left[leftIdx];
        if (leftC < aboveC) {
            if (n == 0 || leftC != cache[n - 1])
                cache[n++] = leftC;
            ++leftIdx;
        } else {
            if (n == 0 || aboveC != cache[n - 1])
                cache[n++] = aboveC;
            ++aboveIdx;
            if (leftC == aboveC)
                ++leftIdx;
        }
    }
    for (; aboveIdx < aboveN; ++aboveIdx) {
        if (n == 0 || above[aboveIdx] != cache[n - 1])
            cache[n++] = above[aboveIdx];
    }
    for (; leftIdx < leftN; ++leftIdx) {
        if (n == 0 || left[leftIdx] != cache[n - 1])
            cache[n++] = left[leftIdx];
    }
    return n;
}

void sortColors(uint16_t* colors, uint32_t count) {
    for (uint32_t i = 1; i < count; ++i) {
        const uint16_t value = colors[i];
        uint32_t j = i;
        for (; j > 0 && colors[j - 1] > value; --j)
            colors[j] = colors[j - 1];
        colors[j] = value;
    }
}

// Reads the colors of the luma or U palette of `size` colors (AV1 5.11.46): some from the cache, then the first of the
// rest, and the others as increasing deltas, the luma's at least one.
void readPaletteColors(Tile& t, const Block& b, uint32_t plane, uint32_t size, uint16_t* colors) {
    uint16_t cache[2 * kAv1PaletteColors];
    const uint32_t cacheN = paletteCache(t, b, plane, cache);
    uint32_t idx = 0;
    for (uint32_t i = 0; i < cacheN && idx < size; ++i) {
        if (readLiteral(t, 1) != 0)
            colors[idx++] = cache[i];
    }
    if (idx < size)
        colors[idx++] = uint16_t(readLiteral(t, t.bitDepth));
    uint32_t paletteBits = 0;
    if (idx < size)
        paletteBits = t.bitDepth - 3 + readLiteral(t, 2);
    const uint32_t maxValue = (1u << t.bitDepth) - 1;
    // Luma's deltas are at least one, and its range excludes the previous color.
    const uint32_t minDelta = plane == 0 ? 1 : 0;
    for (; idx < size; ++idx) {
        const uint32_t delta = readLiteral(t, paletteBits) + minDelta;
        colors[idx] = uint16_t(min(colors[idx - 1] + delta, maxValue));
        const uint32_t range = (1u << t.bitDepth) - colors[idx] - minDelta;
        paletteBits = min(paletteBits, ceilLog2(range));
    }
    sortColors(colors, size);
}

// Reads palette_mode_info( ) (AV1 5.11.46).
void readPaletteModeInfo(Tile& t, Block& b) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const uint32_t bsizeCtx = uint32_t(kAv1MiWidthLog2[b.size] + kAv1MiHeightLog2[b.size]) - 2;
    if (b.yMode == Av1PredictionMode_Dc) {
        uint32_t ctx = 0;
        if (b.availU && modeInfo(t, b.miRow - 1, b.miCol).paletteSizes[0] > 0)
            ++ctx;
        if (b.availL && modeInfo(t, b.miRow, b.miCol - 1).paletteSizes[0] > 0)
            ++ctx;
        if (readSymbol(t, cdfs.paletteYMode[bsizeCtx][ctx]) != 0) {
            b.paletteSizeY = uint8_t(readSymbol(t, cdfs.paletteYSize[bsizeCtx]) + 2);
            readPaletteColors(t, b, 0, b.paletteSizeY, b.paletteColors[0]);
        }
    }
    if (!b.hasChroma || b.uvMode != Av1PredictionMode_Dc)
        return;
    if (readSymbol(t, cdfs.paletteUvMode[b.paletteSizeY > 0 ? 1 : 0]) == 0)
        return;
    b.paletteSizeUv = uint8_t(readSymbol(t, cdfs.paletteUvSize[bsizeCtx]) + 2);
    readPaletteColors(t, b, 1, b.paletteSizeUv, b.paletteColors[1]);
    uint16_t* colorsV = b.paletteColors[2];
    if (readLiteral(t, 1) != 0) {
        // delta_encode_palette_colors_v: signed deltas from the previous color, which wrap around the sample range.
        const int32_t maxVal = 1 << t.bitDepth;
        const uint32_t paletteBits = t.bitDepth - 4 + readLiteral(t, 2);
        colorsV[0] = uint16_t(readLiteral(t, t.bitDepth));
        for (uint32_t idx = 1; idx < b.paletteSizeUv; ++idx) {
            int32_t delta = int32_t(readLiteral(t, paletteBits));
            if (delta != 0 && readLiteral(t, 1) != 0)
                delta = -delta;
            int32_t val = int32_t(colorsV[idx - 1]) + delta;
            if (val < 0)
                val += maxVal;
            if (val >= maxVal)
                val -= maxVal;
            colorsV[idx] = uint16_t(clamp(val, 0, maxVal - 1));
        }
    } else {
        for (uint32_t idx = 0; idx < b.paletteSizeUv; ++idx)
            colorsV[idx] = uint16_t(readLiteral(t, t.bitDepth));
    }
}

// Reads filter_intra_mode_info( ) (AV1 5.11.24).
void readFilterIntraModeInfo(Tile& t, Block& b) {
    b.useFilterIntra = false;
    if (!t.sequence.enableFilterIntra || b.yMode != Av1PredictionMode_Dc || b.paletteSizeY != 0 ||
            max(kAv1BlockWidth[b.size], kAv1BlockHeight[b.size]) > 32)
        return;
    Av1Cdfs& cdfs = t.decoder.cdfs;
    b.useFilterIntra = readSymbol(t, cdfs.filterIntra[b.size]) != 0;
    if (b.useFilterIntra)
        b.filterIntraMode = Av1FilterIntraMode(readSymbol(t, cdfs.filterIntraMode));
}

// ---------------------------------------------------------------------------------------------------------------------
// Intra block copy's motion vector (AV1 5.11.26, 5.11.31, 5.11.32, 7.10.2)

// Rounds a candidate to whole samples, as an intra frame forces integer motion vectors (AV1 7.10.2.10,
// lower_mv_precision).
int32_t lowerMvPrecision(int32_t value) {
    const int32_t aInt = (abs(value) + 3) >> 3;
    return value > 0 ? aInt << 3 : -(aInt << 3);
}

// Adds the motion vector of the candidate at `row` and `col` to the stack, if it copies from the frame as the block
// does (AV1 7.10.2.7, 7.10.2.8). A block of a frame without references has no second reference, so only the first
// list's vector is a candidate.
void addRefMvCandidate(const Tile& t, MvStack& stack, uint32_t row, uint32_t col, uint32_t weight) {
    const Av1ModeInfo& candidate = modeInfo(t, row, col);
    if (candidate.isInter) {
        const Av1Mv candidateMv = t.state.blockCopyMvs[size_t(row) * t.state.miCols + col];
        const Av1Mv mv = {
            .row = int16_t(lowerMvPrecision(candidateMv.row)),
            .col = int16_t(lowerMvPrecision(candidateMv.col)),
        };
        uint32_t idx = 0;
        while (idx < stack.count && (stack.mvs[idx].row != mv.row || stack.mvs[idx].col != mv.col))
            ++idx;
        if (idx < stack.count) {
            stack.weights[idx] += weight;
        } else if (stack.count < kMvStackSize) {
            stack.mvs[stack.count] = mv;
            stack.weights[stack.count] = weight;
            ++stack.count;
        }
    }
}

// Scans the row `deltaRow` above the block (AV1 7.10.2.2).
void scanRow(const Tile& t, const Block& b, MvStack& stack, int32_t deltaRow) {
    const uint32_t end4 = min(min(b.bw4, t.state.miCols - b.miCol), 16u);
    int32_t deltaCol = 0;
    const bool useStep16 = b.bw4 >= 16;
    if (abs(deltaRow) > 1) {
        deltaRow += int32_t(b.miRow & 1);
        deltaCol = 1 - int32_t(b.miCol & 1);
    }
    for (uint32_t i = 0; i < end4;) {
        const int32_t mvRow = int32_t(b.miRow) + deltaRow;
        const int32_t mvCol = int32_t(b.miCol) + deltaCol + int32_t(i);
        if (!isInside(t, mvRow, mvCol))
            break;
        uint32_t len =
            min(b.bw4, uint32_t(kAv1Num4x4BlocksWide[modeInfo(t, uint32_t(mvRow), uint32_t(mvCol)).blockSize]));
        if (abs(deltaRow) > 1)
            len = max(2u, len);
        if (useStep16)
            len = max(4u, len);
        addRefMvCandidate(t, stack, uint32_t(mvRow), uint32_t(mvCol), len * 2);
        i += len;
    }
}

// Scans the column `deltaCol` to the left of the block (AV1 7.10.2.3).
void scanCol(const Tile& t, const Block& b, MvStack& stack, int32_t deltaCol) {
    const uint32_t end4 = min(min(b.bh4, t.state.miRows - b.miRow), 16u);
    int32_t deltaRow = 0;
    const bool useStep16 = b.bh4 >= 16;
    if (abs(deltaCol) > 1) {
        deltaRow = 1 - int32_t(b.miRow & 1);
        deltaCol += int32_t(b.miCol & 1);
    }
    for (uint32_t i = 0; i < end4;) {
        const int32_t mvRow = int32_t(b.miRow) + deltaRow + int32_t(i);
        const int32_t mvCol = int32_t(b.miCol) + deltaCol;
        if (!isInside(t, mvRow, mvCol))
            break;
        uint32_t len =
            min(b.bh4, uint32_t(kAv1Num4x4BlocksHigh[modeInfo(t, uint32_t(mvRow), uint32_t(mvCol)).blockSize]));
        if (abs(deltaCol) > 1)
            len = max(2u, len);
        if (useStep16)
            len = max(4u, len);
        addRefMvCandidate(t, stack, uint32_t(mvRow), uint32_t(mvCol), len * 2);
        i += len;
    }
}

// Scans one position, if a block of the frame has been decoded there (AV1 7.10.2.4). The position is above the block,
// within the superblock's span or one past it, where BlockDecoded says whether a block of the tile was decoded there.
void scanPoint(const Tile& t, const Block& b, MvStack& stack, int32_t deltaRow, int32_t deltaCol) {
    const int32_t mvRow = int32_t(b.miRow) + deltaRow;
    const int32_t mvCol = int32_t(b.miCol) + deltaCol;
    if (isInside(t, mvRow, mvCol) && blockDecoded(t, 0, mvRow - int32_t(t.sbRow), mvCol - int32_t(t.sbCol)))
        addRefMvCandidate(t, stack, uint32_t(mvRow), uint32_t(mvCol), 4);
}

// Sorts the stack's entries [start, end) by decreasing weight, keeping the order of equal weights (AV1 7.10.2.11).
void sortStack(MvStack& stack, uint32_t start, uint32_t end) {
    while (end > start) {
        uint32_t newEnd = start;
        for (uint32_t idx = start + 1; idx < end; ++idx) {
            if (stack.weights[idx - 1] < stack.weights[idx]) {
                const uint32_t weight = stack.weights[idx - 1];
                stack.weights[idx - 1] = stack.weights[idx];
                stack.weights[idx] = weight;
                const Av1Mv mv = stack.mvs[idx - 1];
                stack.mvs[idx - 1] = stack.mvs[idx];
                stack.mvs[idx] = mv;
                newEnd = idx;
            }
        }
        end = newEnd;
    }
}

// Builds the stack of a block that copies from its own frame (AV1 7.10.2, find_mv_stack( 0 )). The block's reference is
// INTRA_FRAME, whose global motion is zero, and an intra frame has no temporal candidates. The search fills RefStackMv[
// 0 ] and RefStackMv[ 1 ], the only entries that intra block copy reads.
void findMvStack(const Tile& t, const Block& b, MvStack& stack) {
    stack = {};
    scanRow(t, b, stack, -1);
    scanCol(t, b, stack, -1);
    if (max(b.bw4, b.bh4) <= 16)
        scanPoint(t, b, stack, -1, int32_t(b.bw4));
    const uint32_t numNearest = stack.count;
    for (uint32_t idx = 0; idx < numNearest; ++idx)
        stack.weights[idx] += uint32_t(kAv1RefCatLevel);
    scanPoint(t, b, stack, -1, -1);
    scanRow(t, b, stack, -3);
    scanCol(t, b, stack, -3);
    if (b.bh4 > 1)
        scanRow(t, b, stack, -5);
    if (b.bw4 > 1)
        scanCol(t, b, stack, -5);
    sortStack(stack, 0, numNearest);
    sortStack(stack, numNearest, stack.count);
    // The extra search finds no candidate of another reference in an intra frame, and fills the stack with global
    // motion, which is zero (AV1 7.10.2.12).
    for (uint32_t idx = stack.count; idx < 2; ++idx)
        stack.mvs[idx] = {};
    // Context and clamping (AV1 7.10.2.14): the contexts are those of inter modes, which an intra frame does not read.
    const int32_t bw = kAv1BlockWidth[b.size];
    const int32_t bh = kAv1BlockHeight[b.size];
    const int32_t mbToTopEdge = -(int32_t(b.miRow) * kAv1MiSize * 8);
    const int32_t mbToBottomEdge = (int32_t(t.state.miRows) - int32_t(b.bh4) - int32_t(b.miRow)) * kAv1MiSize * 8;
    const int32_t mbToLeftEdge = -(int32_t(b.miCol) * kAv1MiSize * 8);
    const int32_t mbToRightEdge = (int32_t(t.state.miCols) - int32_t(b.bw4) - int32_t(b.miCol)) * kAv1MiSize * 8;
    for (uint32_t idx = 0; idx < stack.count; ++idx) {
        const int32_t borderRow = kAv1MvBorder + bh * 8;
        const int32_t borderCol = kAv1MvBorder + bw * 8;
        stack.mvs[idx].row =
            int16_t(clamp(int32_t(stack.mvs[idx].row), mbToTopEdge - borderRow, mbToBottomEdge + borderRow));
        stack.mvs[idx].col =
            int16_t(clamp(int32_t(stack.mvs[idx].col), mbToLeftEdge - borderCol, mbToRightEdge + borderCol));
    }
}

// Reads read_mv_component( comp ) (AV1 5.11.32) in intra block copy's context. An intra frame forces integer motion
// vectors, so the fractional bits are all ones and no high precision bit is coded.
int32_t readMvComponent(Tile& t, uint32_t comp) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const bool sign = readSymbol(t, cdfs.mvSign[comp]) != 0;
    const uint32_t mvClass = readSymbol(t, cdfs.mvClass[comp]);
    const uint32_t fr = 3;
    const uint32_t hp = 1;
    uint32_t mag = 0;
    if (mvClass == Av1MvClass_0) {
        const uint32_t class0Bit = readSymbol(t, cdfs.mvClass0Bit[comp]);
        mag = ((class0Bit << 3) | (fr << 1) | hp) + 1;
    } else {
        uint32_t d = 0;
        for (uint32_t i = 0; i < mvClass; ++i)
            d |= readSymbol(t, cdfs.mvBit[comp][i]) << i;
        mag = uint32_t(kAv1Class0Size) << (mvClass + 2);
        mag += ((d << 3) | (fr << 1) | hp) + 1;
    }
    return sign ? -int32_t(mag) : int32_t(mag);
}

// Returns is_mv_valid( 0 ) for intra block copy's motion vector (AV1 6.10.25): a whole number of samples, from an area
// of the tile that has been decoded and is far enough from the block for a pipelined decoder.
bool isMvValid(const Tile& t, const Block& b, int32_t mvRow, int32_t mvCol) {
    if (abs(mvRow) >= (1 << 14) || abs(mvCol) >= (1 << 14))
        return false;
    if ((mvRow & 7) != 0 || (mvCol & 7) != 0)
        return false;
    const int32_t bw = kAv1BlockWidth[b.size];
    const int32_t bh = kAv1BlockHeight[b.size];
    const int32_t deltaRow = mvRow >> 3;
    const int32_t deltaCol = mvCol >> 3;
    int32_t srcTopEdge = int32_t(b.miRow) * kAv1MiSize + deltaRow;
    int32_t srcLeftEdge = int32_t(b.miCol) * kAv1MiSize + deltaCol;
    const int32_t srcBottomEdge = srcTopEdge + bh;
    const int32_t srcRightEdge = srcLeftEdge + bw;
    if (b.hasChroma) {
        if (bw < 8 && t.subsamplingX != 0)
            srcLeftEdge -= 4;
        if (bh < 8 && t.subsamplingY != 0)
            srcTopEdge -= 4;
    }
    if (srcTopEdge < t.miRowStart * kAv1MiSize || srcLeftEdge < t.miColStart * kAv1MiSize ||
            srcBottomEdge > t.miRowEnd * kAv1MiSize || srcRightEdge > t.miColEnd * kAv1MiSize)
        return false;
    const int32_t sbH = kAv1BlockHeight[t.sbSize];
    const int32_t activeSbRow = (int32_t(b.miRow) * kAv1MiSize) / sbH;
    const int32_t activeSb64Col = (int32_t(b.miCol) * kAv1MiSize) >> 6;
    const int32_t srcSbRow = (srcBottomEdge - 1) / sbH;
    const int32_t srcSb64Col = (srcRightEdge - 1) >> 6;
    const int32_t totalSb64PerRow = ((t.miColEnd - t.miColStart - 1) >> 4) + 1;
    const int32_t activeSb64 = activeSbRow * totalSb64PerRow + activeSb64Col;
    const int32_t srcSb64 = srcSbRow * totalSb64PerRow + srcSb64Col;
    if (srcSb64 >= activeSb64 - kAv1IntrabcDelaySb64)
        return false;
    const int32_t gradient = 1 + kAv1IntrabcDelaySb64 + (t.sbSize == Av1BlockSize_128x128 ? 1 : 0);
    const int32_t wfOffset = gradient * (activeSbRow - srcSbRow);
    if (srcSbRow > activeSbRow || srcSb64Col >= activeSb64Col - kAv1IntrabcDelaySb64 + wfOffset)
        return false;
    return true;
}

// Reads the motion vector of intra block copy (AV1 5.11.26, assign_mv( 0 ), and 5.11.31, read_mv( 0 )), predicted from
// the stack, or from a superblock above or to the left if the stack has none. Returns false for a vector that is not
// valid.
bool assignMv(Tile& t, Block& b) {
    MvStack stack;
    findMvStack(t, b, stack);
    Av1Mv pred = stack.mvs[0];
    if (pred.row == 0 && pred.col == 0)
        pred = stack.mvs[1];
    if (pred.row == 0 && pred.col == 0) {
        const int32_t sbSize4 = kAv1Num4x4BlocksHigh[t.sbSize];
        if (int32_t(b.miRow) - sbSize4 < t.miRowStart) {
            pred.row = 0;
            pred.col = int16_t(-(sbSize4 * kAv1MiSize + kAv1IntrabcDelayPixels) * 8);
        } else {
            pred.row = int16_t(-(sbSize4 * kAv1MiSize * 8));
            pred.col = 0;
        }
    }
    const uint32_t joint = readSymbol(t, t.decoder.cdfs.mvJoint);
    int32_t diffRow = 0;
    int32_t diffCol = 0;
    if (joint == Av1MvJoint_Hzvnz || joint == Av1MvJoint_Hnzvnz)
        diffRow = readMvComponent(t, 0);
    if (joint == Av1MvJoint_Hnzvz || joint == Av1MvJoint_Hnzvnz)
        diffCol = readMvComponent(t, 1);
    const int32_t mvRow = pred.row + diffRow;
    const int32_t mvCol = pred.col + diffCol;
    if (!isMvValid(t, b, mvRow, mvCol))
        return false;
    b.mv = Av1Mv{.row = int16_t(mvRow), .col = int16_t(mvCol)};
    return true;
}

// Reads intra_frame_mode_info( ) (AV1 5.11.7).
bool readIntraFrameModeInfo(Tile& t, Block& b) {
    const PrAv1FrameHeader& h = t.header;
    Av1Cdfs& cdfs = t.decoder.cdfs;
    b.skip = false;
    if (h.segmentation.segIdPreSkip && !readIntraSegmentId(t, b))
        return false;
    readSkip(t, b);
    if (!h.segmentation.segIdPreSkip && !readIntraSegmentId(t, b))
        return false;
    readCdef(t, b);
    readDeltaQIndex(t, b);
    readDeltaLf(t, b);
    t.readDeltas = false;
    b.useIntrabc = h.allowIntrabc && readSymbol(t, cdfs.intrabc) != 0;
    if (b.useIntrabc) {
        b.isInter = true;
        b.yMode = Av1PredictionMode_Dc;
        b.uvMode = Av1PredictionMode_Dc;
        return assignMv(t, b);
    }
    b.isInter = false;
    const uint32_t aboveMode = b.availU ? modeInfo(t, b.miRow - 1, b.miCol).yMode : Av1PredictionMode_Dc;
    const uint32_t leftMode = b.availL ? modeInfo(t, b.miRow, b.miCol - 1).yMode : Av1PredictionMode_Dc;
    b.yMode = Av1PredictionMode(
        readSymbol(t, cdfs.intraFrameYMode[kAv1IntraModeContext[aboveMode]][kAv1IntraModeContext[leftMode]]));
    b.angleDeltaY = readAngleDelta(t, b, b.yMode);
    if (b.hasChroma) {
        // Chroma's prediction from luma is allowed for a lossless block whose chroma is 4x4, and for a lossy block of
        // at most 32x32 samples.
        bool cflAllowed = false;
        if (b.lossless && planeResidualSize(t, b.size, 1) == Av1BlockSize_4x4)
            cflAllowed = true;
        else if (!b.lossless && max(kAv1BlockWidth[b.size], kAv1BlockHeight[b.size]) <= 32)
            cflAllowed = true;
        if (cflAllowed)
            b.uvMode = Av1PredictionMode(readSymbol(t, cdfs.uvModeCflAllowed[b.yMode]));
        else
            b.uvMode = Av1PredictionMode(readSymbol(t, cdfs.uvModeCflNotAllowed[b.yMode]));
        if (b.uvMode == Av1PredictionMode_UvCfl)
            readCflAlphas(t, b);
        b.angleDeltaUv = readAngleDelta(t, b, b.uvMode);
    }
    if (b.size >= Av1BlockSize_8x8 && kAv1BlockWidth[b.size] <= 64 && kAv1BlockHeight[b.size] <= 64 &&
            h.allowScreenContentTools)
        readPaletteModeInfo(t, b);
    readFilterIntraModeInfo(t, b);
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Palette tokens (AV1 5.11.49, 5.11.50)

// Returns the CDF of palette_color_idx_y, or of palette_color_idx_uv if not `luma`, for a palette of `n` colors.
uint16_t* paletteColorCdf(Av1Cdfs& cdfs, bool luma, uint32_t n, uint32_t ctx) {
    switch (n) {
        case 2:
            return luma ? cdfs.paletteSize2YColor[ctx] : cdfs.paletteSize2UvColor[ctx];
        case 3:
            return luma ? cdfs.paletteSize3YColor[ctx] : cdfs.paletteSize3UvColor[ctx];
        case 4:
            return luma ? cdfs.paletteSize4YColor[ctx] : cdfs.paletteSize4UvColor[ctx];
        case 5:
            return luma ? cdfs.paletteSize5YColor[ctx] : cdfs.paletteSize5UvColor[ctx];
        case 6:
            return luma ? cdfs.paletteSize6YColor[ctx] : cdfs.paletteSize6UvColor[ctx];
        case 7:
            return luma ? cdfs.paletteSize7YColor[ctx] : cdfs.paletteSize7UvColor[ctx];
        default:
            PR_ASSERT(n == 8);
            return luma ? cdfs.paletteSize8YColor[ctx] : cdfs.paletteSize8UvColor[ctx];
    }
}

// Reads one plane type's color map of `n` colors, over the block's `onscreenWidth` by `onscreenHeight` indices within
// the frame, and extends it to the block's `blockWidth` by `blockHeight`.
void readColorMap(Tile& t, uint32_t plane, uint32_t n, uint32_t blockWidth, uint32_t blockHeight,
        uint32_t onscreenWidth, uint32_t onscreenHeight) {
    uint8_t* map = t.decoder.colorMaps[plane > 0 ? 1 : 0];
    map[0] = uint8_t(av1SymbolReadNonSymmetric(t.symbols, n));
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const int32_t width = int32_t(onscreenWidth);
    const int32_t height = int32_t(onscreenHeight);
    // The indices are coded by anti-diagonals, each from its top right.
    for (int32_t i = 1; i < height + width - 1; ++i) {
        for (int32_t j = min(i, width - 1); j >= max(0, i - height + 1); --j) {
            const uint32_t r = uint32_t(i - j);
            const uint32_t c = uint32_t(j);
            // get_palette_color_context( ): orders the colors by their score among the neighbors above and to the left,
            // and hashes the scores.
            uint32_t scores[kAv1PaletteColors] = {};
            uint8_t colorOrder[kAv1PaletteColors];
            for (uint32_t k = 0; k < uint32_t(kAv1PaletteColors); ++k)
                colorOrder[k] = uint8_t(k);
            if (c > 0)
                scores[map[r * kColorMapStride + c - 1]] += 2;
            if (r > 0 && c > 0)
                scores[map[(r - 1) * kColorMapStride + c - 1]] += 1;
            if (r > 0)
                scores[map[(r - 1) * kColorMapStride + c]] += 2;
            for (uint32_t k = 0; k < uint32_t(kAv1PaletteNumNeighbors); ++k) {
                uint32_t maxScore = scores[k];
                uint32_t maxIdx = k;
                for (uint32_t l = k + 1; l < n; ++l) {
                    if (scores[l] > maxScore) {
                        maxScore = scores[l];
                        maxIdx = l;
                    }
                }
                if (maxIdx != k) {
                    const uint8_t maxColorOrder = colorOrder[maxIdx];
                    for (uint32_t l = maxIdx; l > k; --l) {
                        scores[l] = scores[l - 1];
                        colorOrder[l] = colorOrder[l - 1];
                    }
                    scores[k] = maxScore;
                    colorOrder[k] = maxColorOrder;
                }
            }
            uint32_t hash = 0;
            for (uint32_t k = 0; k < uint32_t(kAv1PaletteNumNeighbors); ++k)
                hash += scores[k] * kAv1PaletteColorHashMultipliers[k];
            PR_ASSERT(hash <= uint32_t(kAv1PaletteMaxColorContextHash) && kAv1PaletteColorContext[hash] >= 0);
            const uint32_t ctx = uint32_t(kAv1PaletteColorContext[hash]);
            const uint32_t index = av1SymbolRead(t.symbols, paletteColorCdf(cdfs, plane == 0, n, ctx), n);
            map[r * kColorMapStride + c] = colorOrder[index];
        }
    }
    for (uint32_t i = 0; i < onscreenHeight; ++i) {
        for (uint32_t j = onscreenWidth; j < blockWidth; ++j)
            map[i * kColorMapStride + j] = map[i * kColorMapStride + onscreenWidth - 1];
    }
    for (uint32_t i = onscreenHeight; i < blockHeight; ++i)
        prMemCopy(map + i * kColorMapStride, map + (onscreenHeight - 1) * kColorMapStride, blockWidth);
}

// Reads palette_tokens( ) (AV1 5.11.49).
void readPaletteTokens(Tile& t, const Block& b) {
    uint32_t blockHeight = kAv1BlockHeight[b.size];
    uint32_t blockWidth = kAv1BlockWidth[b.size];
    uint32_t onscreenHeight = min(blockHeight, (t.state.miRows - b.miRow) * uint32_t(kAv1MiSize));
    uint32_t onscreenWidth = min(blockWidth, (t.state.miCols - b.miCol) * uint32_t(kAv1MiSize));
    if (b.paletteSizeY != 0)
        readColorMap(t, 0, b.paletteSizeY, blockWidth, blockHeight, onscreenWidth, onscreenHeight);
    if (b.paletteSizeUv == 0)
        return;
    blockHeight >>= t.subsamplingY;
    blockWidth >>= t.subsamplingX;
    onscreenHeight >>= t.subsamplingY;
    onscreenWidth >>= t.subsamplingX;
    if (blockWidth < 4) {
        blockWidth += 2;
        onscreenWidth += 2;
    }
    if (blockHeight < 4) {
        blockHeight += 2;
        onscreenHeight += 2;
    }
    readColorMap(t, 1, b.paletteSizeUv, blockWidth, blockHeight, onscreenWidth, onscreenHeight);
}

// ---------------------------------------------------------------------------------------------------------------------
// Transform sizes (AV1 5.11.15 to 5.11.17)

// Returns get_above_tx_width( row, col ) (AV1 8.3.2).
uint32_t aboveTxWidth(const Tile& t, const Block& b, uint32_t row, uint32_t col) {
    if (row == b.miRow) {
        if (!b.availU)
            return 64;
        const Av1ModeInfo& above = modeInfo(t, row - 1, col);
        if (above.skip && above.isInter)
            return kAv1BlockWidth[above.blockSize];
    }
    return kAv1TxWidth[modeInfo(t, row - 1, col).interTxSize];
}

// Returns get_left_tx_height( row, col ) (AV1 8.3.2).
uint32_t leftTxHeight(const Tile& t, const Block& b, uint32_t row, uint32_t col) {
    if (col == b.miCol) {
        if (!b.availL)
            return 64;
        const Av1ModeInfo& left = modeInfo(t, row, col - 1);
        if (left.skip && left.isInter)
            return kAv1BlockHeight[left.blockSize];
    }
    return kAv1TxHeight[modeInfo(t, row, col - 1).interTxSize];
}

// Sets InterTxSizes over a transform of `txSize` at `row` and `col`, within the frame.
void setInterTxSizes(const Tile& t, uint32_t row, uint32_t col, uint32_t rows, uint32_t cols, Av1TxSize txSize) {
    const uint32_t rowEnd = min(row + rows, t.state.miRows);
    const uint32_t colEnd = min(col + cols, t.state.miCols);
    for (uint32_t r = row; r < rowEnd; ++r) {
        for (uint32_t c = col; c < colEnd; ++c)
            modeInfo(t, r, c).interTxSize = txSize;
    }
}

// Reads read_tx_size( allowSelect ) (AV1 5.11.15).
void readTxSize(Tile& t, Block& b, bool allowSelect) {
    if (b.lossless) {
        b.txSize = Av1TxSize_4x4;
        return;
    }
    const Av1TxSize maxRectTxSize = kAv1MaxTxSizeRect[b.size];
    const uint32_t maxTxDepth = kAv1BlockMaxTxDepth[b.size];
    b.txSize = maxRectTxSize;
    if (b.size == Av1BlockSize_4x4 || !allowSelect || t.header.txMode != PrAv1TxMode_Select)
        return;
    const uint32_t maxTxWidth = kAv1TxWidth[maxRectTxSize];
    const uint32_t maxTxHeight = kAv1TxHeight[maxRectTxSize];
    uint32_t aboveW = 0;
    if (b.availU) {
        const Av1ModeInfo& above = modeInfo(t, b.miRow - 1, b.miCol);
        aboveW = above.isInter ? kAv1BlockWidth[above.blockSize] : aboveTxWidth(t, b, b.miRow, b.miCol);
    }
    uint32_t leftH = 0;
    if (b.availL) {
        const Av1ModeInfo& left = modeInfo(t, b.miRow, b.miCol - 1);
        leftH = left.isInter ? kAv1BlockHeight[left.blockSize] : leftTxHeight(t, b, b.miRow, b.miCol);
    }
    const uint32_t ctx = uint32_t(aboveW >= maxTxWidth) + uint32_t(leftH >= maxTxHeight);
    Av1Cdfs& cdfs = t.decoder.cdfs;
    uint32_t txDepth = 0;
    if (maxTxDepth == 4)
        txDepth = readSymbol(t, cdfs.tx64x64[ctx]);
    else if (maxTxDepth == 3)
        txDepth = readSymbol(t, cdfs.tx32x32[ctx]);
    else if (maxTxDepth == 2)
        txDepth = readSymbol(t, cdfs.tx16x16[ctx]);
    else
        txDepth = readSymbol(t, cdfs.tx8x8[ctx]);
    for (uint32_t i = 0; i < txDepth; ++i)
        b.txSize = kAv1SplitTxSize[b.txSize];
}

// Reads read_var_tx_size( row, col, txSz, depth ) (AV1 5.11.17).
void readVarTxSize(Tile& t, Block& b, uint32_t row, uint32_t col, Av1TxSize txSize, uint32_t depth) {
    if (row >= t.state.miRows || col >= t.state.miCols)
        return;
    bool split = false;
    if (txSize != Av1TxSize_4x4 && depth != uint32_t(kAv1MaxVartxDepth)) {
        const uint32_t above = uint32_t(aboveTxWidth(t, b, row, col) < kAv1TxWidth[txSize]);
        const uint32_t left = uint32_t(leftTxHeight(t, b, row, col) < kAv1TxHeight[txSize]);
        const uint32_t size = min(64u, uint32_t(max(kAv1BlockWidth[b.size], kAv1BlockHeight[b.size])));
        const uint32_t maxTxSz = findTxSize(size, size);
        const uint32_t txSzSqrUp = kAv1TxSizeSqrUp[txSize];
        const uint32_t ctx = uint32_t(txSzSqrUp != maxTxSz) * 3 + (uint32_t(kAv1TxSizes) - 1 - maxTxSz) * 6 + above + left;
        PR_ASSERT(ctx < uint32_t(kAv1TxfmPartitionContexts));
        split = readSymbol(t, t.decoder.cdfs.txfmSplit[ctx]) != 0;
    }
    const uint32_t w4 = kAv1TxWidth[txSize] / uint32_t(kAv1MiSize);
    const uint32_t h4 = kAv1TxHeight[txSize] / uint32_t(kAv1MiSize);
    if (split) {
        const Av1TxSize subTxSize = kAv1SplitTxSize[txSize];
        const uint32_t stepW = kAv1TxWidth[subTxSize] / uint32_t(kAv1MiSize);
        const uint32_t stepH = kAv1TxHeight[subTxSize] / uint32_t(kAv1MiSize);
        for (uint32_t i = 0; i < h4; i += stepH) {
            for (uint32_t j = 0; j < w4; j += stepW)
                readVarTxSize(t, b, row + i, col + j, subTxSize, depth + 1);
        }
    } else {
        setInterTxSizes(t, row, col, h4, w4, txSize);
        b.txSize = txSize;
    }
}

// Reads read_block_tx_size( ) (AV1 5.11.16).
void readBlockTxSize(Tile& t, Block& b) {
    if (t.header.txMode == PrAv1TxMode_Select && b.size > Av1BlockSize_4x4 && b.isInter && !b.skip && !b.lossless) {
        const Av1TxSize maxTxSize = kAv1MaxTxSizeRect[b.size];
        const uint32_t txW4 = kAv1TxWidth[maxTxSize] / uint32_t(kAv1MiSize);
        const uint32_t txH4 = kAv1TxHeight[maxTxSize] / uint32_t(kAv1MiSize);
        for (uint32_t row = b.miRow; row < b.miRow + b.bh4; row += txH4) {
            for (uint32_t col = b.miCol; col < b.miCol + b.bw4; col += txW4)
                readVarTxSize(t, b, row, col, maxTxSize, 0);
        }
        return;
    }
    readTxSize(t, b, !b.skip || !b.isInter);
    // A block that does not copy stores its transform size as each of its InterTxSizes with the rest of its mode info.
    if (b.isInter)
        setInterTxSizes(t, b.miRow, b.miCol, b.bh4, b.bw4, b.txSize);
}

// ---------------------------------------------------------------------------------------------------------------------
// Transform types and coefficients (AV1 5.11.39 to 5.11.48, 8.3.2)

// Returns get_tx_set( txSz ) (AV1 5.11.48).
Av1TxSet txSet(const Tile& t, const Block& b, Av1TxSize txSize) {
    const Av1TxSize txSzSqr = kAv1TxSizeSqr[txSize];
    const Av1TxSize txSzSqrUp = kAv1TxSizeSqrUp[txSize];
    if (txSzSqrUp > Av1TxSize_32x32)
        return Av1TxSet_Dctonly;
    if (b.isInter) {
        if (t.header.reducedTxSet || txSzSqrUp == Av1TxSize_32x32)
            return Av1TxSet_Inter3;
        if (txSzSqr == Av1TxSize_16x16)
            return Av1TxSet_Inter2;
        return Av1TxSet_Inter1;
    }
    if (txSzSqrUp == Av1TxSize_32x32)
        return Av1TxSet_Dctonly;
    if (t.header.reducedTxSet || txSzSqr == Av1TxSize_16x16)
        return Av1TxSet_Intra2;
    return Av1TxSet_Intra1;
}

bool isTxTypeInSet(const Block& b, Av1TxSet set, Av1TxType txType) {
    return (b.isInter ? kAv1TxTypeInSetInter[set][txType] : kAv1TxTypeInSetIntra[set][txType]) != 0;
}

// Fills `count` bytes at `out`, at most 16, with `value`: a power of two of them, as a transform's 4x4 blocks along a
// side are, in one store, and any other count, as at the frame's edge, one at a time.
PR_FORCE_INLINE void fillRun(void* out, uint8_t value, uint32_t count) {
    PR_ASSERT(count <= 16);
    const uint64_t bytes = 0x0101010101010101ull * value;
    switch (count) {
        case 16:
            U8x16::splat(value).store(static_cast<uint8_t*>(out));
            break;
        case 8:
            prMemCopy(out, &bytes, 8);
            break;
        case 4:
            prMemCopy(out, &bytes, 4);
            break;
        case 2:
            prMemCopy(out, &bytes, 2);
            break;
        default:
            for (uint32_t i = 0; i < count; ++i)
                static_cast<uint8_t*>(out)[i] = value;
            break;
    }
}

// Returns TxTypes at the 4x4 luma block at `row` and `col` of the superblock being decoded.
Av1TxType& txTypeAt(Tile& t, uint32_t row, uint32_t col) {
    PR_ASSERT(row - t.sbRow < t.sbSize4 && col - t.sbCol < t.sbSize4);
    return t.decoder.txTypes[row - t.sbRow][col - t.sbCol];
}

// Sets TxTypes over a luma transform of `txSize` at `x4` and `y4`, a run of each row at a time.
void setTxTypes(Tile& t, uint32_t x4, uint32_t y4, Av1TxSize txSize, Av1TxType txType) {
    static_assert(sizeof(Av1TxType) == 1, "a row's transform types fill as bytes");
    const uint32_t w4 = uint32_t(kAv1TxWidth[txSize] >> 2);
    PR_ASSERT(x4 - t.sbCol + w4 <= t.sbSize4);
    for (uint32_t j = 0; j < uint32_t(kAv1TxHeight[txSize] >> 2); ++j)
        fillRun(&txTypeAt(t, y4 + j, x4), txType, w4);
}

// Reads transform_type( x4, y4, txSz ) (AV1 5.11.47).
void readTransformType(Tile& t, const Block& b, uint32_t x4, uint32_t y4, Av1TxSize txSize) {
    const Av1TxSet set = txSet(t, b, txSize);
    const PrAv1FrameHeader& h = t.header;
    uint32_t qindex = h.quantization.baseQIdx;
    if (h.segmentation.enabled)
        qindex = av1QIndex(h, b.segmentId, t.currentQIndex, true);
    Av1TxType txType = Av1TxType_DctDct;
    if (set > 0 && qindex > 0) {
        Av1Cdfs& cdfs = t.decoder.cdfs;
        const Av1TxSize txSzSqr = kAv1TxSizeSqr[txSize];
        if (b.isInter) {
            if (set == Av1TxSet_Inter1)
                txType = kAv1TxTypeInterInvSet1[readSymbol(t, cdfs.interTxTypeSet1[txSzSqr])];
            else if (set == Av1TxSet_Inter2)
                txType = kAv1TxTypeInterInvSet2[readSymbol(t, cdfs.interTxTypeSet2)];
            else
                txType = kAv1TxTypeInterInvSet3[readSymbol(t, cdfs.interTxTypeSet3[txSzSqr])];
        } else {
            const uint32_t intraDir = b.useFilterIntra ? kAv1FilterIntraModeToIntraDir[b.filterIntraMode] : b.yMode;
            if (set == Av1TxSet_Intra1)
                txType = kAv1TxTypeIntraInvSet1[readSymbol(t, cdfs.intraTxTypeSet1[txSzSqr][intraDir])];
            else
                txType = kAv1TxTypeIntraInvSet2[readSymbol(t, cdfs.intraTxTypeSet2[txSzSqr][intraDir])];
        }
    }
    setTxTypes(t, x4, y4, txSize, txType);
}

// Returns compute_tx_type( plane, txSz, blockX, blockY ) (AV1 5.11.40).
Av1TxType computeTxType(Tile& t, const Block& b, uint32_t plane, Av1TxSize txSize, uint32_t blockX, uint32_t blockY) {
    if (b.lossless || kAv1TxSizeSqrUp[txSize] > Av1TxSize_32x32)
        return Av1TxType_DctDct;
    const Av1TxSet set = txSet(t, b, txSize);
    if (plane == 0)
        return txTypeAt(t, blockY, blockX);
    Av1TxType txType = Av1TxType_DctDct;
    if (b.isInter) {
        const uint32_t x4 = max(b.miCol, blockX << t.subsamplingX);
        const uint32_t y4 = max(b.miRow, blockY << t.subsamplingY);
        txType = txTypeAt(t, y4, x4);
    } else {
        txType = kAv1ModeToTxfm[b.uvMode];
    }
    return isTxTypeInSet(b, set, txType) ? txType : Av1TxType_DctDct;
}

// Returns get_tx_class( txType ) (AV1 8.3.2).
Av1TxClass txClass(Av1TxType txType) {
    switch (txType) {
        case Av1TxType_VDct:
        case Av1TxType_VAdst:
        case Av1TxType_VFlipadst:
            return Av1TxClass_Vert;
        case Av1TxType_HDct:
        case Av1TxType_HAdst:
        case Av1TxType_HFlipadst:
            return Av1TxClass_Horiz;
        default:
            return Av1TxClass_2d;
    }
}

// Returns the default, row or column scan of `txSize` (AV1 5.11.41, get_default_scan, get_mrow_scan and get_mcol_scan),
// for the sizes that have the latter two.
Scan defaultScan(Av1TxSize txSize) {
    switch (txSize) {
        case Av1TxSize_4x4:
            return Scan{.narrow = kAv1DefaultScan4x4};
        case Av1TxSize_4x8:
            return Scan{.narrow = kAv1DefaultScan4x8};
        case Av1TxSize_8x4:
            return Scan{.narrow = kAv1DefaultScan8x4};
        case Av1TxSize_8x8:
            return Scan{.narrow = kAv1DefaultScan8x8};
        case Av1TxSize_8x16:
            return Scan{.narrow = kAv1DefaultScan8x16};
        case Av1TxSize_16x8:
            return Scan{.narrow = kAv1DefaultScan16x8};
        case Av1TxSize_16x16:
            return Scan{.narrow = kAv1DefaultScan16x16};
        case Av1TxSize_16x32:
            return Scan{.wide = kAv1DefaultScan16x32};
        case Av1TxSize_32x16:
            return Scan{.wide = kAv1DefaultScan32x16};
        case Av1TxSize_4x16:
            return Scan{.narrow = kAv1DefaultScan4x16};
        case Av1TxSize_16x4:
            return Scan{.narrow = kAv1DefaultScan16x4};
        case Av1TxSize_8x32:
            return Scan{.narrow = kAv1DefaultScan8x32};
        case Av1TxSize_32x8:
            return Scan{.narrow = kAv1DefaultScan32x8};
        default:
            return Scan{.wide = kAv1DefaultScan32x32};
    }
}

Scan mrowScan(Av1TxSize txSize) {
    switch (txSize) {
        case Av1TxSize_4x4:
            return Scan{.narrow = kAv1MrowScan4x4};
        case Av1TxSize_4x8:
            return Scan{.narrow = kAv1MrowScan4x8};
        case Av1TxSize_8x4:
            return Scan{.narrow = kAv1MrowScan8x4};
        case Av1TxSize_8x8:
            return Scan{.narrow = kAv1MrowScan8x8};
        case Av1TxSize_8x16:
            return Scan{.narrow = kAv1MrowScan8x16};
        case Av1TxSize_16x8:
            return Scan{.narrow = kAv1MrowScan16x8};
        case Av1TxSize_16x16:
            return Scan{.narrow = kAv1MrowScan16x16};
        case Av1TxSize_4x16:
            return Scan{.narrow = kAv1MrowScan4x16};
        default:
            return Scan{.narrow = kAv1MrowScan16x4};
    }
}

Scan mcolScan(Av1TxSize txSize) {
    switch (txSize) {
        case Av1TxSize_4x4:
            return Scan{.narrow = kAv1McolScan4x4};
        case Av1TxSize_4x8:
            return Scan{.narrow = kAv1McolScan4x8};
        case Av1TxSize_8x4:
            return Scan{.narrow = kAv1McolScan8x4};
        case Av1TxSize_8x8:
            return Scan{.narrow = kAv1McolScan8x8};
        case Av1TxSize_8x16:
            return Scan{.narrow = kAv1McolScan8x16};
        case Av1TxSize_16x8:
            return Scan{.narrow = kAv1McolScan16x8};
        case Av1TxSize_16x16:
            return Scan{.narrow = kAv1McolScan16x16};
        case Av1TxSize_4x16:
            return Scan{.narrow = kAv1McolScan4x16};
        default:
            return Scan{.narrow = kAv1McolScan16x4};
    }
}

// Returns get_scan( txSz ) (AV1 5.11.41) for the transform type `planeTxType`.
Scan scanOf(Av1TxSize txSize, Av1TxType planeTxType) {
    if (txSize == Av1TxSize_16x64)
        return Scan{.wide = kAv1DefaultScan16x32};
    if (txSize == Av1TxSize_64x16)
        return Scan{.wide = kAv1DefaultScan32x16};
    if (kAv1TxSizeSqrUp[txSize] == Av1TxSize_64x64)
        return Scan{.wide = kAv1DefaultScan32x32};
    if (planeTxType == Av1TxType_Idtx)
        return defaultScan(txSize);
    const Av1TxClass tc = txClass(planeTxType);
    if (tc == Av1TxClass_Vert)
        return mrowScan(txSize);
    if (tc == Av1TxClass_Horiz)
        return mcolScan(txSize);
    return defaultScan(txSize);
}

// The levels of a transform block's coefficients as its contexts read them (AV1 8.3.2), in rows of kLevelStride: the
// widest adjusted width and kLevelPadding more, whatever the block's width, so that a context's neighbors lie at
// constant offsets. Every position that a context reads lies to the right of the coefficient or below it, by at most
// kLevelPadding, so the padding of zeros stands for the positions past the block's edge.
//
// Each level is packed as its contexts count it: Min(level, 3) in the top two bits, which coeff_base's context sums,
// and Min(level, 15) in the low six, which coeff_br's context sums. A sum of the bytes of a context's neighbors then
// holds both sums, the first spilling into the second only where the context caps it.
constexpr uint32_t kLevelPadding = 4;
constexpr uint32_t kLevelStride = 32 + kLevelPadding;
constexpr uint32_t kLevelMax = kAv1CoeffBaseRange + kAv1NumBaseLevels + 1;

struct Levels {
    uint8_t values[(32 + kLevelPadding) * kLevelStride];
};

uint8_t packLevel(uint32_t level) {
    return uint8_t((min(level, 3u) << 6) | min(level, kLevelMax));
}

// The sums of the packed levels of the neighbors that a coefficient's contexts read: `near` of the three that coeff_br
// reads, and `all` of those and the two more that coeff_base reads.
struct LevelSums {
    uint32_t near;
    uint32_t all;
};

// Returns the sums of the packed levels about `at`, for a transform of class Tc. coeff_br's neighbors are the first
// three of coeff_base's, for every class.
template <Av1TxClass Tc>
PR_FORCE_INLINE LevelSums levelSums(const uint8_t* at) {
    static_assert(kAv1SigRefDiffOffsetNum == 5);
    const auto level = [&](uint32_t idx) {
        return uint32_t(at[kAv1SigRefDiffOffset[Tc][idx][0] * kLevelStride + kAv1SigRefDiffOffset[Tc][idx][1]]);
    };
    const uint32_t near = level(0) + level(1) + level(2);
    return {.near = near, .all = near + level(3) + level(4)};
}

// A coefficient of a transform's scan (AV1 5.11.41), with what reading its level needs that its place decides: its
// position in Quant, the index of its packed level in Levels, and the offsets of its contexts (AV1 8.3.2). coeff_base's
// context is the offset plus the magnitude of the neighbors' levels, except at DC in a transform of class 2D, where it
// is 0; coeff_br's is the offset plus the magnitude of its own neighbors, and its offset is 0 at DC.
struct CoeffScanEntry {
    uint32_t position : 10;
    uint32_t levelIndex : 11;
    uint32_t baseOffset : 6;
    uint32_t brOffset : 4;
};
static_assert(sizeof(CoeffScanEntry) == 4, "an entry packs in a word");

// The scans of every transform size, by class, as entries: each size's of class 2D, and of the 1D classes those of the
// sizes whose transform sets have them, up to 16x16. A transform of 64 samples on a side scans the coefficients of its
// adjusted size, its top left 32x32 at most, with its own contexts. A scan is found by the index of its first entry,
// not a pointer, so that the table is a value that copies whole.
constexpr uint32_t kCoeffScanEntries = 9008;
constexpr uint16_t kNoCoeffScan = UINT16_MAX;

struct CoeffScans {
    CoeffScanEntry entries[kCoeffScanEntries];
    uint16_t starts[kAv1TxSizesAll][3];                             // by size and class, or kNoCoeffScan
};

CoeffScans buildCoeffScans() {
    CoeffScans out = {};
    static_assert(kNoCoeffScan == 0xFFFF, "a start of all ones is no scan");
    prMemFill(out.starts, 0xFF, sizeof(out.starts));
    uint32_t used = 0;
    // A transform type of each class, which chooses the class's scan.
    const Av1TxType types[3] = {Av1TxType_DctDct, Av1TxType_HDct, Av1TxType_VDct};
    for (uint32_t size = 0; size < uint32_t(kAv1TxSizesAll); ++size) {
        const Av1TxSize txSize = Av1TxSize(size);
        const Av1TxSize adjusted = Av1TxSize(kAv1AdjustedTxSize[txSize]);
        const uint32_t bwl = kAv1TxWidthLog2[adjusted];
        const uint32_t area = uint32_t(kAv1TxWidth[adjusted]) * kAv1TxHeight[adjusted];
        for (uint32_t tc = 0; tc < 3; ++tc) {
            if (tc != Av1TxClass_2d && kAv1TxSizeSqrUp[txSize] > Av1TxSize_16x16)
                continue;
            const Scan scan = scanOf(txSize, types[tc]);
            PR_ASSERT(txClass(types[tc]) == Av1TxClass(tc) && used + area <= kCoeffScanEntries);
            CoeffScanEntry* entries = out.entries + used;
            for (uint32_t c = 0; c < area; ++c) {
                const uint32_t pos = scan.narrow != nullptr ? scan.narrow[c] : scan.wide[c];
                const uint32_t row = pos >> bwl;
                const uint32_t col = pos - (row << bwl);
                uint32_t baseOffset = 0;
                uint32_t far = 0;
                if (tc == Av1TxClass_2d) {
                    baseOffset = kAv1CoeffBaseCtxOffset[txSize][min(row, 4u)][min(col, 4u)];
                    far = (row | col) >= 2;
                } else {
                    const uint32_t idx = tc == Av1TxClass_Vert ? row : col;
                    baseOffset = kAv1CoeffBasePosCtxOffset[min(idx, 2u)];
                    far = idx != 0;
                }
                entries[c] = CoeffScanEntry{
                    .position = pos,
                    .levelIndex = row * kLevelStride + col,
                    .baseOffset = baseOffset,
                    .brOffset = pos == 0 ? 0 : 7 + 7 * far,
                };
            }
            out.starts[size][tc] = uint16_t(used);
            used += area;
        }
    }
    PR_ASSERT(used == kCoeffScanEntries);
    return out;
}

// Returns the scan of a transform of `txSize` and `txType`, as entries.
const CoeffScanEntry* coeffScan(Av1TxSize txSize, Av1TxType txType) {
    static const CoeffScans scans = buildCoeffScans();
    const uint16_t start = scans.starts[txSize][txClass(txType)];
    PR_ASSERT(start != kNoCoeffScan);
    return scans.entries + start;
}

// Returns the magnitude of coeff_base's context (AV1 8.3.2) from the sum of its neighbors' packed levels: Min((mag + 1)
// >> 1, 4) of the sum of the neighbors' levels, each at most 3, which sit 64 apart in `all`. It reaches 4 where `all`
// passes 512, and below that the low bits sum to less than 64, too few to round the magnitude up.
PR_FORCE_INLINE uint32_t baseMagnitude(uint32_t all) {
    return all > 512 ? 4 : (all + 64) >> 7;
}

// Returns the magnitude of coeff_br's context (AV1 8.3.2) from the sum of its three neighbors' packed levels, whose low
// bits sum to at most 45.
PR_FORCE_INLINE uint32_t brMagnitude(uint32_t near) {
    return min(((near & 63) + 1) >> 1, 6u);
}

// The parameters of a transform block's coefficients that reading their levels needs.
struct CoeffBlock {
    Av1TxSize txSize;
    uint32_t txSzCtx;
    uint32_t ptype;
    uint32_t eob;
    uint32_t bwl;                   // of the adjusted transform size
    uint32_t height;                // of the adjusted transform size
};

// Reads coeff_br for a coefficient whose base level is past kAv1NumBaseLevels, with the context of `entry` and of its
// neighbors' sum `near`, and returns its level.
template <Av1CdfUpdate Update>
PR_FORCE_INLINE uint32_t readBr(Av1SymbolDecoder& symbols, uint16_t (*brCdfs)[kAv1BrCdfSize + 1], uint32_t level,
        uint32_t near, CoeffScanEntry entry) {
    uint16_t* brCdf = brCdfs[brMagnitude(near) + entry.brOffset];
    for (uint32_t idx = 0; idx < uint32_t(kAv1CoeffBaseRange / (kAv1BrCdfSize - 1)); ++idx) {
        const uint32_t br = av1SymbolReadOf<kAv1BrCdfSize, Update>(symbols, brCdf);
        level += br;
        if (br < uint32_t(kAv1BrCdfSize - 1))
            break;
    }
    return level;
}

// Reads the levels of a block's coefficients, from the last in its scan to the first (AV1 5.11.39), into `quant` and
// `levels`, for a transform of class Tc. Writes the places in the scan of the coefficients whose levels are not zero to
// `nonzero`, from the last to the first, without a branch, and returns their count. The symbol decoder runs on a copy,
// whose state its reads, inlined, keep in registers, and its reads adapt their CDFs as Update says, which the decoder's
// disable_cdf_update chooses once for the block. Every scan starts at DC, which reads last, after the loop over the
// rest, whose contexts need no test of it.
template <Av1TxClass Tc, Av1CdfUpdate Update>
uint32_t readLevels(Tile& t, const CoeffBlock& block, const CoeffScanEntry* scan, int32_t* quant, Levels& levels,
        uint16_t* nonzero) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const uint32_t eob = block.eob;
    uint16_t (*baseCdfs)[5] = cdfs.coeffBase[block.txSzCtx][block.ptype];
    uint16_t (*brCdfs)[kAv1BrCdfSize + 1] = cdfs.coeffBr[min(block.txSzCtx, uint32_t(Av1TxSize_32x32))][block.ptype];
    Av1SymbolDecoder symbols = t.symbols;
    // The last coefficient is not zero, its context depends only on its place in the scan, and its neighbors, later in
    // the scan, are zero.
    uint32_t c = eob - 1;
    {
        const uint32_t area = block.height << block.bwl;
        const uint32_t ctx = c == 0 ? 0 : (c <= area / 8 ? 1 : (c <= area / 4 ? 2 : 3));
        const CoeffScanEntry entry = scan[c];
        uint32_t level = av1SymbolReadOf<3, Update>(symbols, cdfs.coeffBaseEob[block.txSzCtx][block.ptype][ctx]) + 1;
        if (level > uint32_t(kAv1NumBaseLevels))
            level = readBr<Update>(symbols, brCdfs, level, 0, entry);
        quant[entry.position] = int32_t(level);
        levels.values[entry.levelIndex] = packLevel(level);
        nonzero[0] = uint16_t(c);
    }
    uint32_t count = 1;
    const auto read = [&]<bool Dc>(uint32_t c) PR_FORCE_INLINE_LAMBDA {
        const CoeffScanEntry entry = scan[c];
        uint8_t* at = levels.values + entry.levelIndex;
        const LevelSums sums = levelSums<Tc>(at);
        const uint32_t ctx = Dc && Tc == Av1TxClass_2d ? 0 : baseMagnitude(sums.all) + entry.baseOffset;
        uint32_t level = av1SymbolReadOf<4, Update>(symbols, baseCdfs[ctx]);
        if (level > uint32_t(kAv1NumBaseLevels))
            level = readBr<Update>(symbols, brCdfs, level, sums.near, entry);
        quant[entry.position] = int32_t(level);
        *at = packLevel(level);
        nonzero[count] = uint16_t(c);
        count += uint32_t(level != 0);
    };
    if (c > 0) {
        while (--c > 0)
            read.template operator()<false>(c);
        read.template operator()<true>(0);
    }
    t.symbols = symbols;
    return count;
}

// Returns the context of all_zero (AV1 8.3.2).
uint32_t allZeroCtx(const Tile& t, const Block& b, uint32_t plane, Av1TxSize txSize, uint32_t x4, uint32_t y4,
        uint32_t w4, uint32_t h4) {
    const Av1TileDecoder& d = t.decoder;
    uint32_t maxX4 = t.state.miCols;
    uint32_t maxY4 = t.state.miRows;
    if (plane > 0) {
        maxX4 >>= t.subsamplingX;
        maxY4 >>= t.subsamplingY;
    }
    const uint32_t w = kAv1TxWidth[txSize];
    const uint32_t h = kAv1TxHeight[txSize];
    const Av1BlockSize bsize = planeResidualSize(t, b.size, plane);
    const uint32_t bw = kAv1BlockWidth[bsize];
    const uint32_t bh = kAv1BlockHeight[bsize];
    if (plane == 0) {
        uint32_t top = 0;
        uint32_t left = 0;
        for (uint32_t k = 0; k < w4 && x4 + k < maxX4; ++k)
            top = max(top, uint32_t(d.aboveLevels[plane][x4 + k]));
        for (uint32_t k = 0; k < h4 && y4 + k < maxY4; ++k)
            left = max(left, uint32_t(d.leftLevels[plane][y4 + k]));
        top = min(top, 255u);
        left = min(left, 255u);
        if (bw == w && bh == h)
            return 0;
        if (top == 0 && left == 0)
            return 1;
        if (top == 0 || left == 0)
            return 2 + uint32_t(max(top, left) > 3);
        if (max(top, left) <= 3)
            return 4;
        if (min(top, left) <= 3)
            return 5;
        return 6;
    }
    uint32_t above = 0;
    uint32_t left = 0;
    for (uint32_t i = 0; i < w4 && x4 + i < maxX4; ++i)
        above |= uint32_t(d.aboveLevels[plane][x4 + i]) | d.aboveDcs[plane][x4 + i];
    for (uint32_t i = 0; i < h4 && y4 + i < maxY4; ++i)
        left |= uint32_t(d.leftLevels[plane][y4 + i]) | d.leftDcs[plane][y4 + i];
    uint32_t ctx = uint32_t(above != 0) + uint32_t(left != 0) + 7;
    if (bw * bh > w * h)
        ctx += 3;
    return ctx;
}

// Returns the context of dc_sign (AV1 8.3.2).
uint32_t dcSignCtx(const Tile& t, uint32_t plane, uint32_t x4, uint32_t y4, uint32_t w4, uint32_t h4) {
    const Av1TileDecoder& d = t.decoder;
    uint32_t maxX4 = t.state.miCols;
    uint32_t maxY4 = t.state.miRows;
    if (plane > 0) {
        maxX4 >>= t.subsamplingX;
        maxY4 >>= t.subsamplingY;
    }
    int32_t dcSign = 0;
    for (uint32_t k = 0; k < w4 && x4 + k < maxX4; ++k) {
        const uint8_t sign = d.aboveDcs[plane][x4 + k];
        dcSign += sign == 1 ? -1 : (sign == 2 ? 1 : 0);
    }
    for (uint32_t k = 0; k < h4 && y4 + k < maxY4; ++k) {
        const uint8_t sign = d.leftDcs[plane][y4 + k];
        dcSign += sign == 1 ? -1 : (sign == 2 ? 1 : 0);
    }
    if (dcSign < 0)
        return 1;
    return dcSign > 0 ? 2 : 0;
}

// Reads eob_pt_16 to eob_pt_1024, whichever the transform's area codes its end of block with, and returns eobPt.
uint32_t readEobPt(Tile& t, Av1TxSize txSize, uint32_t ptype, uint32_t ctx) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    const uint32_t eobMultisize = min(uint32_t(kAv1TxWidthLog2[txSize]), 5u) + min(uint32_t(kAv1TxHeightLog2[txSize]), 5u) - 4;
    switch (eobMultisize) {
        case 0:
            return readSymbol(t, cdfs.eobPt16[ptype][ctx]) + 1;
        case 1:
            return readSymbol(t, cdfs.eobPt32[ptype][ctx]) + 1;
        case 2:
            return readSymbol(t, cdfs.eobPt64[ptype][ctx]) + 1;
        case 3:
            return readSymbol(t, cdfs.eobPt128[ptype][ctx]) + 1;
        case 4:
            return readSymbol(t, cdfs.eobPt256[ptype][ctx]) + 1;
        case 5:
            return readSymbol(t, cdfs.eobPt512[ptype]) + 1;
        default:
            return readSymbol(t, cdfs.eobPt1024[ptype]) + 1;
    }
}

// Reads coeffs( plane, startX, startY, txSz ) (AV1 5.11.39) into the decoder's Quant, and writes its end of block and
// the transform type that its plane uses (PlaneTxType). Returns false for a Golomb code longer than 20 bits. Sets the
// coefficients that a transform block wrote, the first `eob` of `scan`, back to zero, so that Quant holds only zeros
// between transform blocks.
void clearCoeffs(int32_t* quant, const CoeffScanEntry* scan, uint32_t eob) {
    for (uint32_t c = 0; c < eob; ++c)
        quant[scan[c].position] = 0;
}

// Reads the coefficients of a transform block into Quant, which holds only zeros before it, and sets `*scanOut` to the
// block's scan, whose first `*eobOut` positions the block may have written; clearCoeffs sets them back to zero once the
// block is reconstructed. Sets `*rowsOut` to the rows of Quant up to the last that holds a coefficient that is not
// zero. On failure Quant holds only zeros.
bool readCoeffs(Tile& t, const Block& b, uint32_t plane, uint32_t startX, uint32_t startY, Av1TxSize txSize,
        uint32_t* eobOut, uint32_t* rowsOut, Av1TxType* planeTxTypeOut, const CoeffScanEntry** scanOut) {
    Av1TileDecoder& d = t.decoder;
    Av1Cdfs& cdfs = d.cdfs;
    const uint32_t x4 = startX >> 2;
    const uint32_t y4 = startY >> 2;
    const uint32_t w4 = kAv1TxWidth[txSize] >> 2;
    const uint32_t h4 = kAv1TxHeight[txSize] >> 2;
    const uint32_t txSzCtx = (uint32_t(kAv1TxSizeSqr[txSize]) + kAv1TxSizeSqrUp[txSize] + 1) >> 1;
    const uint32_t ptype = plane > 0 ? 1 : 0;
    uint32_t segEob = min(1024u, uint32_t(kAv1TxWidth[txSize]) * kAv1TxHeight[txSize]);
    if (txSize == Av1TxSize_16x64 || txSize == Av1TxSize_64x16)
        segEob = 512;
    int32_t* quant = d.quant;
    uint32_t eob = 0;
    uint32_t rows = 0;
    const CoeffScanEntry* scan = nullptr;
    uint32_t culLevel = 0;
    uint8_t dcCategory = 0;
    Av1TxType planeTxType = Av1TxType_DctDct;
    const bool allZero = readSymbol(t, cdfs.txbSkip[txSzCtx][allZeroCtx(t, b, plane, txSize, x4, y4, w4, h4)]) != 0;
    if (allZero) {
        if (plane == 0)
            setTxTypes(t, x4, y4, txSize, Av1TxType_DctDct);
    } else {
        if (plane == 0)
            readTransformType(t, b, x4, y4, txSize);
        planeTxType = computeTxType(t, b, plane, txSize, x4, y4);
        const Av1TxClass tc = txClass(planeTxType);
        const uint8_t qmLevel = t.header.quantization.usingQmatrix ? t.segments.qmLevels[plane][b.segmentId] : 15;
        const Av1Dequantization dequantization = av1Dequantization(txSize, planeTxType, plane,
            b.dequantizer.dc[plane], b.dequantizer.ac[plane], qmLevel, t.bitDepth);
        scan = coeffScan(txSize, planeTxType);
        const uint32_t eobPt = readEobPt(t, txSize, ptype, tc == Av1TxClass_2d ? 0 : 1);
        eob = eobPt < 2 ? eobPt : (1u << (eobPt - 2)) + 1;
        if (eobPt >= 3) {
            if (readSymbol(t, cdfs.eobExtra[txSzCtx][ptype][eobPt - 3]) != 0)
                eob += 1u << (eobPt - 3);
            for (uint32_t i = 1; i < eobPt - 2; ++i) {
                if (readLiteral(t, 1) != 0)
                    eob += 1u << (eobPt - 3 - i);
            }
        }
        PR_ASSERT(eob <= segEob);
        const Av1TxSize adjusted = kAv1AdjustedTxSize[txSize];
        // Quant is in rows of Min(32, width).
        const uint32_t columnsLog2 = min(5u, uint32_t(kAv1TxWidthLog2[txSize]));
        const CoeffBlock block = {
            .txSize = txSize,
            .txSzCtx = txSzCtx,
            .ptype = ptype,
            .eob = eob,
            .bwl = kAv1TxWidthLog2[adjusted],
            .height = kAv1TxHeight[adjusted],
        };
        Levels levels;
        prMemZero(levels.values, (block.height + kLevelPadding) * kLevelStride);
        uint16_t nonzero[1024];
        uint32_t count = 0;
        const auto read = [&]<Av1CdfUpdate Update>() PR_FORCE_INLINE_LAMBDA {
            if (tc == Av1TxClass_2d)
                return readLevels<Av1TxClass_2d, Update>(t, block, scan, quant, levels, nonzero);
            if (tc == Av1TxClass_Horiz)
                return readLevels<Av1TxClass_Horiz, Update>(t, block, scan, quant, levels, nonzero);
            return readLevels<Av1TxClass_Vert, Update>(t, block, scan, quant, levels, nonzero);
        };
        if (t.symbols.disableCdfUpdate)
            count = read.template operator()<Av1CdfUpdate_Never>();
        else
            count = read.template operator()<Av1CdfUpdate_Always>();
        // The signs and the Golomb codes of the coefficients that are not zero, in the scan's order; the rest stay
        // zero. The symbol decoder runs on a copy, whose state its reads, inlined, keep in registers.
        Av1SymbolDecoder symbols = t.symbols;
        for (uint32_t k = count; k-- > 0;) {
            const uint32_t c = nonzero[k];
            const uint32_t pos = scan[c].position;
            bool sign = false;
            if (c == 0)
                sign = av1SymbolReadOf<2>(symbols, cdfs.dcSign[ptype][dcSignCtx(t, plane, x4, y4, w4, h4)]) != 0;
            else
                sign = av1SymbolReadBool(symbols);
            uint32_t value = uint32_t(quant[pos]);
            if (value > uint32_t(kAv1NumBaseLevels + kAv1CoeffBaseRange)) {
                uint32_t length = 0;
                bool bit = false;
                do {
                    ++length;
                    bit = av1SymbolReadBool(symbols);
                    if (!bit && length == 20) {
                        t.symbols = symbols;
                        clearCoeffs(quant, scan, eob);
                        return false;
                    }
                } while (!bit);
                uint32_t x = 1;
                for (uint32_t i = length - 1; i-- > 0;)
                    x = (x << 1) | uint32_t(av1SymbolReadBool(symbols));
                value = x + uint32_t(kAv1CoeffBaseRange + kAv1NumBaseLevels);
            }
            if (pos == 0)
                dcCategory = sign ? 1 : 2;
            value &= 0xFFFFF;
            culLevel += value;
            quant[pos] = av1Dequantize(dequantization, pos, value, sign);
            if (value != 0)
                rows = max(rows, (pos >> columnsLog2) + 1);
        }
        t.symbols = symbols;
        culLevel = min(63u, culLevel);
    }
    for (uint32_t i = 0; i < w4; ++i) {
        d.aboveLevels[plane][x4 + i] = uint8_t(culLevel);
        d.aboveDcs[plane][x4 + i] = dcCategory;
    }
    for (uint32_t i = 0; i < h4; ++i) {
        d.leftLevels[plane][y4 + i] = uint8_t(culLevel);
        d.leftDcs[plane][y4 + i] = dcCategory;
    }
    *eobOut = eob;
    *rowsOut = rows;
    *planeTxTypeOut = planeTxType;
    *scanOut = scan;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Prediction and residual (AV1 5.11.33 to 5.11.38)

// Returns get_tx_size( plane, txSz ) (AV1 5.11.37).
Av1TxSize planeTxSize(const Tile& t, const Block& b, uint32_t plane) {
    if (plane == 0)
        return b.txSize;
    const Av1TxSize uvTx = kAv1MaxTxSizeRect[planeResidualSize(t, b.size, plane)];
    if (kAv1TxWidth[uvTx] == 64 || kAv1TxHeight[uvTx] == 64) {
        if (kAv1TxWidth[uvTx] == 16)
            return Av1TxSize_16x32;
        if (kAv1TxHeight[uvTx] == 16)
            return Av1TxSize_32x16;
        return Av1TxSize_32x32;
    }
    return uvTx;
}

// Returns the intra filter type of a plane's prediction (AV1 7.11.2.8, get_filter_type): whether the block above or to
// the left uses a smooth mode.
bool smoothNeighbor(const Tile& t, const Block& b, uint32_t plane) {
    const auto isSmooth = [&](uint32_t row, uint32_t col) {
        const Av1ModeInfo& m = modeInfo(t, row, col);
        const Av1PredictionMode mode = plane > 0 ? m.uvMode : m.yMode;
        return mode == Av1PredictionMode_Smooth || mode == Av1PredictionMode_SmoothV ||
            mode == Av1PredictionMode_SmoothH;
    };
    bool aboveSmooth = false;
    bool leftSmooth = false;
    if (plane == 0 ? b.availU : b.availUChroma) {
        uint32_t r = b.miRow - 1;
        uint32_t c = b.miCol;
        if (plane > 0) {
            if (t.subsamplingX != 0 && (b.miCol & 1) == 0)
                ++c;
            if (t.subsamplingY != 0 && (b.miRow & 1) != 0)
                --r;
        }
        aboveSmooth = isSmooth(r, c);
    }
    if (plane == 0 ? b.availL : b.availLChroma) {
        uint32_t r = b.miRow;
        uint32_t c = b.miCol - 1;
        if (plane > 0) {
            if (t.subsamplingX != 0 && (b.miCol & 1) != 0)
                --c;
            if (t.subsamplingY != 0 && (b.miRow & 1) == 0)
                ++r;
        }
        leftSmooth = isSmooth(r, c);
    }
    return aboveSmooth || leftSmooth;
}

// Reads and reconstructs transform_block( plane, baseX, baseY, txSz, x, y ) (AV1 5.11.35).
bool transformBlock(Tile& t, Block& b, uint32_t plane, uint32_t baseX, uint32_t baseY, Av1TxSize txSize, uint32_t x,
        uint32_t y) {
    const uint32_t startX = baseX + 4 * x;
    const uint32_t startY = baseY + 4 * y;
    const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
    const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
    const uint32_t row = (startY << subY) >> kAv1MiSizeLog2;
    const uint32_t col = (startX << subX) >> kAv1MiSizeLog2;
    const int32_t subBlockMiRow = int32_t((row & t.sbMask) >> subY);
    const int32_t subBlockMiCol = int32_t((col & t.sbMask) >> subX);
    const uint32_t stepX = kAv1TxWidth[txSize] >> kAv1MiSizeLog2;
    const uint32_t stepY = kAv1TxHeight[txSize] >> kAv1MiSizeLog2;
    const uint32_t maxX = (t.state.miCols * uint32_t(kAv1MiSize)) >> subX;
    const uint32_t maxY = (t.state.miRows * uint32_t(kAv1MiSize)) >> subY;
    if (startX >= maxX || startY >= maxY)
        return true;
    if (!b.isInter) {
        const uint32_t paletteSize = plane == 0 ? b.paletteSizeY : b.paletteSizeUv;
        if (paletteSize != 0) {
            const Av1PalettePrediction prediction = {
                .plane = uint8_t(plane),
                .x = startX,
                .y = startY,
                .txSize = txSize,
                .colors = b.paletteColors[plane],
                .indices = t.decoder.colorMaps[plane > 0 ? 1 : 0] + (y * 4) * kColorMapStride + x * 4,
                .stride = kColorMapStride,
            };
            av1PredictPalette(t.reconstructor, prediction);
        } else {
            const bool isCfl = plane > 0 && b.uvMode == Av1PredictionMode_UvCfl;
            Av1PredictionMode mode = b.yMode;
            if (plane > 0)
                mode = isCfl ? Av1PredictionMode_Dc : b.uvMode;
            const Av1IntraPrediction prediction = {
                .plane = uint8_t(plane),
                .x = startX,
                .y = startY,
                .log2Width = kAv1TxWidthLog2[txSize],
                .log2Height = kAv1TxHeightLog2[txSize],
                .mode = mode,
                .angleDelta = plane == 0 ? b.angleDeltaY : b.angleDeltaUv,
                .useFilterIntra = plane == 0 && b.useFilterIntra,
                .filterIntraMode = b.filterIntraMode,
                .haveLeft = (plane == 0 ? b.availL : b.availLChroma) || x > 0,
                .haveAbove = (plane == 0 ? b.availU : b.availUChroma) || y > 0,
                .haveAboveRight = blockDecoded(t, plane, subBlockMiRow - 1, subBlockMiCol + int32_t(stepX)),
                .haveBelowLeft = blockDecoded(t, plane, subBlockMiRow + int32_t(stepY), subBlockMiCol - 1),
                .smoothNeighbor = smoothNeighbor(t, b, plane),
            };
            av1PredictIntra(t.reconstructor, prediction);
            if (isCfl) {
                const Av1CflPrediction cfl = {
                    .plane = uint8_t(plane),
                    .x = startX,
                    .y = startY,
                    .txSize = txSize,
                    .alpha = plane == 1 ? b.cflAlphaU : b.cflAlphaV,
                    .maxLumaWidth = b.maxLumaWidth,
                    .maxLumaHeight = b.maxLumaHeight,
                };
                av1PredictChromaFromLuma(t.reconstructor, cfl);
            }
        }
        if (plane == 0) {
            b.maxLumaWidth = startX + stepX * 4;
            b.maxLumaHeight = startY + stepY * 4;
        }
    }
    if (!b.skip) {
        uint32_t eob = 0;
        uint32_t rows = 0;
        Av1TxType planeTxType = Av1TxType_DctDct;
        const CoeffScanEntry* scan = nullptr;
        if (!readCoeffs(t, b, plane, startX, startY, txSize, &eob, &rows, &planeTxType, &scan))
            return false;
        if (eob > 0) {
            const Av1TransformBlock block = {
                .plane = uint8_t(plane),
                .x = startX,
                .y = startY,
                .txSize = txSize,
                .txType = planeTxType,
                .lossless = b.lossless,
                .coefficients = t.decoder.quant,
                .eob = eob,
                .rows = rows,
            };
            av1Reconstruct(t.reconstructor, block);
            clearCoeffs(t.decoder.quant, scan, eob);
        }
    }
    // LoopfilterTxSizes covers the plane's 4x4 blocks within the frame, in rows of MiCols.
    uint8_t* loopFilterTxExtents = t.state.loopFilterTxExtents[plane];
    const uint32_t lfRows = (t.state.miRows + (1u << subY) - 1) >> subY;
    const uint32_t lfCols = (t.state.miCols + (1u << subX) - 1) >> subX;
    // Each row's run of the transform's 4x4 blocks fills at once, as bytes.
    static_assert(sizeof(bool) == 1, "a row's flags fill as bytes");
    const uint32_t lfRow = row >> subY;
    const uint32_t lfCol = col >> subX;
    const uint32_t lfRowEnd = min(lfRow + stepY, lfRows);
    const uint32_t lfWidth = min(lfCol + stepX, lfCols) - min(lfCol, lfCols);
    for (uint32_t r = lfRow; r < lfRowEnd; ++r)
        fillRun(loopFilterTxExtents + size_t(r) * t.state.miCols + lfCol, av1LoopFilterTxExtents(txSize), lfWidth);
    for (uint32_t i = 0; i < stepY; ++i)
        fillRun(&t.decoder.blockDecoded[plane][subBlockMiRow + int32_t(i) + 1][subBlockMiCol + 1], 1, stepX);
    return true;
}

// Reads transform_tree( startX, startY, w, h ) (AV1 5.11.36): the luma transform blocks of a block that copies from its
// own frame.
bool transformTree(Tile& t, Block& b, uint32_t startX, uint32_t startY, uint32_t w, uint32_t h) {
    const uint32_t maxX = t.state.miCols * uint32_t(kAv1MiSize);
    const uint32_t maxY = t.state.miRows * uint32_t(kAv1MiSize);
    if (startX >= maxX || startY >= maxY)
        return true;
    const Av1TxSize lumaTxSize = modeInfo(t, startY >> kAv1MiSizeLog2, startX >> kAv1MiSizeLog2).interTxSize;
    if (w <= kAv1TxWidth[lumaTxSize] && h <= kAv1TxHeight[lumaTxSize])
        return transformBlock(t, b, 0, startX, startY, findTxSize(w, h), 0, 0);
    if (w > h) {
        return transformTree(t, b, startX, startY, w / 2, h) && transformTree(t, b, startX + w / 2, startY, w / 2, h);
    }
    if (w < h) {
        return transformTree(t, b, startX, startY, w, h / 2) && transformTree(t, b, startX, startY + h / 2, w, h / 2);
    }
    return transformTree(t, b, startX, startY, w / 2, h / 2) && transformTree(t, b, startX + w / 2, startY, w / 2, h / 2) &&
        transformTree(t, b, startX, startY + h / 2, w / 2, h / 2) &&
        transformTree(t, b, startX + w / 2, startY + h / 2, w / 2, h / 2);
}

// Predicts a block that copies from its own frame (AV1 5.11.33, compute_prediction). Every block of an intra frame
// predicts from INTRA_FRAME, so a chroma block that covers several luma blocks predicts whole, with the motion vector
// of the block that it belongs to.
void computePrediction(Tile& t, const Block& b) {
    if (!b.isInter)
        return;
    for (uint32_t plane = 0; plane < (b.hasChroma ? 3u : 1u); ++plane) {
        const Av1BlockSize planeSize = planeResidualSize(t, b.size, plane);
        const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
        const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
        const Av1BlockCopy copy = {
            .plane = uint8_t(plane),
            .x = (b.miCol >> subX) * uint32_t(kAv1MiSize),
            .y = (b.miRow >> subY) * uint32_t(kAv1MiSize),
            .width = uint32_t(kAv1Num4x4BlocksWide[planeSize]) * 4,
            .height = uint32_t(kAv1Num4x4BlocksHigh[planeSize]) * 4,
            .mv = b.mv,
        };
        av1PredictBlockCopy(t.reconstructor, copy);
    }
}

// Reads and reconstructs residual( ) (AV1 5.11.34): the transform blocks of each 64x64 chunk of the block, plane by
// plane.
bool readResidual(Tile& t, Block& b) {
    const uint32_t widthChunks = max(1u, uint32_t(kAv1BlockWidth[b.size]) >> 6);
    const uint32_t heightChunks = max(1u, uint32_t(kAv1BlockHeight[b.size]) >> 6);
    const Av1BlockSize miSizeChunk = widthChunks > 1 || heightChunks > 1 ? Av1BlockSize_64x64 : b.size;
    for (uint32_t chunkY = 0; chunkY < heightChunks; ++chunkY) {
        for (uint32_t chunkX = 0; chunkX < widthChunks; ++chunkX) {
            const uint32_t miRowChunk = b.miRow + (chunkY << 4);
            const uint32_t miColChunk = b.miCol + (chunkX << 4);
            for (uint32_t plane = 0; plane < (b.hasChroma ? 3u : 1u); ++plane) {
                const Av1TxSize txSize = b.lossless ? Av1TxSize_4x4 : planeTxSize(t, b, plane);
                const uint32_t stepX = kAv1TxWidth[txSize] >> 2;
                const uint32_t stepY = kAv1TxHeight[txSize] >> 2;
                const Av1BlockSize planeSize = planeResidualSize(t, miSizeChunk, plane);
                const uint32_t num4x4W = kAv1Num4x4BlocksWide[planeSize];
                const uint32_t num4x4H = kAv1Num4x4BlocksHigh[planeSize];
                const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
                const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
                if (b.isInter && !b.lossless && plane == 0) {
                    const uint32_t baseX = (miColChunk >> subX) * uint32_t(kAv1MiSize);
                    const uint32_t baseY = (miRowChunk >> subY) * uint32_t(kAv1MiSize);
                    if (!transformTree(t, b, baseX, baseY, num4x4W * 4, num4x4H * 4))
                        return false;
                    continue;
                }
                const uint32_t baseXBlock = (b.miCol >> subX) * uint32_t(kAv1MiSize);
                const uint32_t baseYBlock = (b.miRow >> subY) * uint32_t(kAv1MiSize);
                for (uint32_t y = 0; y < num4x4H; y += stepY) {
                    for (uint32_t x = 0; x < num4x4W; x += stepX) {
                        if (!transformBlock(t, b, plane, baseXBlock, baseYBlock, txSize, x + ((chunkX << 4) >> subX),
                                y + ((chunkY << 4) >> subY)))
                            return false;
                    }
                }
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Blocks and partitions (AV1 5.11.4, 5.11.5)

// Clears the coefficient contexts that a skipped block covers (AV1 5.11.5, reset_block_context).
void resetBlockContext(Tile& t, const Block& b) {
    Av1TileDecoder& d = t.decoder;
    for (uint32_t plane = 0; plane < (b.hasChroma ? 3u : 1u); ++plane) {
        const uint32_t subX = plane > 0 ? t.subsamplingX : 0;
        const uint32_t subY = plane > 0 ? t.subsamplingY : 0;
        const uint32_t colStart = b.miCol >> subX;
        const uint32_t colEnd = (b.miCol + b.bw4) >> subX;
        const uint32_t rowStart = b.miRow >> subY;
        const uint32_t rowEnd = (b.miRow + b.bh4) >> subY;
        prMemZero(d.aboveLevels[plane] + colStart, colEnd - colStart);
        prMemZero(d.aboveDcs[plane] + colStart, colEnd - colStart);
        prMemZero(d.leftLevels[plane] + rowStart, rowEnd - rowStart);
        prMemZero(d.leftDcs[plane] + rowStart, rowEnd - rowStart);
    }
}

// Reads and reconstructs decode_block( r, c, subSize ) (AV1 5.11.5).
bool decodeBlock(Tile& t, uint32_t row, uint32_t col, Av1BlockSize size) {
    Block b = {
        .miRow = row,
        .miCol = col,
        .size = size,
        .bw4 = kAv1Num4x4BlocksWide[size],
        .bh4 = kAv1Num4x4BlocksHigh[size],
    };
    if (b.bh4 == 1 && t.subsamplingY != 0 && (row & 1) == 0)
        b.hasChroma = false;
    else if (b.bw4 == 1 && t.subsamplingX != 0 && (col & 1) == 0)
        b.hasChroma = false;
    else
        b.hasChroma = t.planeCount > 1;
    b.availU = isInside(t, int32_t(row) - 1, int32_t(col));
    b.availL = isInside(t, int32_t(row), int32_t(col) - 1);
    b.availUChroma = b.availU;
    b.availLChroma = b.availL;
    if (b.hasChroma) {
        if (t.subsamplingY != 0 && b.bh4 == 1)
            b.availUChroma = isInside(t, int32_t(row) - 2, int32_t(col));
        if (t.subsamplingX != 0 && b.bw4 == 1)
            b.availLChroma = isInside(t, int32_t(row), int32_t(col) - 2);
    } else {
        b.availUChroma = false;
        b.availLChroma = false;
    }
    if (!readIntraFrameModeInfo(t, b))
        return false;
    readPaletteTokens(t, b);
    readBlockTxSize(t, b);
    if (b.skip)
        resetBlockContext(t, b);
    const PrAv1FrameHeader& h = t.header;
    if (h.delta.qPresent)
        b.dequantizer = av1Dequantizer(h, t.bitDepth, b.segmentId, t.currentQIndex);
    else
        b.dequantizer = t.segments.dequantizers[b.segmentId];

    // The mode info within the frame. A block past the frame's edge stores none past it, where nothing reads it. The
    // block's prediction and residual read only its modes and references of what it stores, and only the blocks after
    // it read the rest. Each 4x4 block of a block that copies keeps its own transform size (InterTxSizes), which other
    // blocks set to their own, and its chroma mode if the block has no chroma; otherwise every 4x4 block's is the same.
    const uint32_t rowEnd = min(row + b.bh4, t.state.miRows);
    const uint32_t colEnd = min(col + b.bw4, t.state.miCols);
    Av1ModeInfo info = {
        .blockSize = b.size,
        .yMode = b.yMode,
        .uvMode = b.uvMode,
        .txSize = b.txSize,
        .interTxSize = b.txSize,
        .segmentId = b.segmentId,
        .skip = b.skip,
        .isInter = b.isInter,
        .paletteSizes = {b.paletteSizeY, b.paletteSizeUv},
    };
    if (t.state.deltaLfs != nullptr) {
        for (uint32_t r = row; r < rowEnd; ++r) {
            int8_t (*deltaLfs)[kAv1FrameLfCount] = t.state.deltaLfs + size_t(r) * t.state.miCols;
            for (uint32_t c = col; c < colEnd; ++c)
                prMemCopy(deltaLfs[c], t.deltaLf, sizeof(t.deltaLf));
        }
    }
    const bool uniform = !b.isInter && b.hasChroma;
    // A uniform row stores two entries to a vector.
    static_assert(2 * sizeof(Av1ModeInfo) == 16, "two entries fill a vector of bytes");
    const Av1ModeInfo pair[2] = {info, info};
    const U8x16 pairBytes = U8x16::load(reinterpret_cast<const uint8_t*>(pair));
    for (uint32_t r = row; r < rowEnd; ++r) {
        Av1ModeInfo* entries = &modeInfo(t, r, 0);
        if (uniform) {
            uint32_t c = col;
            for (; c + 2 <= colEnd; c += 2)
                pairBytes.store(reinterpret_cast<uint8_t*>(entries + c));
            if (c < colEnd)
                entries[c] = info;
            continue;
        }
        Av1Mv* mvs = t.state.blockCopyMvs + size_t(r) * t.state.miCols;
        for (uint32_t c = col; c < colEnd; ++c) {
            if (b.isInter) {
                info.interTxSize = entries[c].interTxSize;
                mvs[c] = b.mv;
            }
            if (!b.hasChroma)
                info.uvMode = entries[c].uvMode;
            entries[c] = info;
        }
    }
    computePrediction(t, b);
    if (!readResidual(t, b))
        return false;
    // The palettes, for the caches of the blocks below and to the right.
    if (b.paletteSizeY != 0 || b.paletteSizeUv != 0) {
        Av1Palettes palettes = {};
        prMemCopy(palettes.colors, b.paletteColors, sizeof(palettes.colors));
        for (uint32_t c = col; c < col + b.bw4; ++c)
            t.decoder.abovePalettes[c] = palettes;
        for (uint32_t r = row; r < row + b.bh4; ++r)
            t.decoder.leftPalettes[r] = palettes;
    }
    return true;
}

// Returns the CDF of partition for a block of `bsl`, Mi_Width_Log2 of its size, and its symbol count.
uint16_t* partitionCdf(Tile& t, uint32_t bsl, uint32_t ctx, uint32_t* symbolCount) {
    Av1Cdfs& cdfs = t.decoder.cdfs;
    switch (bsl) {
        case 1:
            *symbolCount = 4;
            return cdfs.partitionW8[ctx];
        case 2:
            *symbolCount = 10;
            return cdfs.partitionW16[ctx];
        case 3:
            *symbolCount = 10;
            return cdfs.partitionW32[ctx];
        case 4:
            *symbolCount = 10;
            return cdfs.partitionW64[ctx];
        default:
            *symbolCount = 8;
            return cdfs.partitionW128[ctx];
    }
}

// Returns the probability, in 1/32768ths, of `partition` in `cdf`.
uint32_t partitionProbability(const uint16_t* cdf, Av1Partition partition) {
    return uint32_t(cdf[partition]) - cdf[partition - 1];
}

// Reads decode_partition( r, c, bSize ) (AV1 5.11.4).
bool decodePartition(Tile& t, uint32_t row, uint32_t col, Av1BlockSize size) {
    if (row >= t.state.miRows || col >= t.state.miCols)
        return true;
    const bool availU = isInside(t, int32_t(row) - 1, int32_t(col));
    const bool availL = isInside(t, int32_t(row), int32_t(col) - 1);
    const uint32_t num4x4 = kAv1Num4x4BlocksWide[size];
    const uint32_t halfBlock4x4 = num4x4 >> 1;
    const uint32_t quarterBlock4x4 = halfBlock4x4 >> 1;
    const bool hasRows = row + halfBlock4x4 < t.state.miRows;
    const bool hasCols = col + halfBlock4x4 < t.state.miCols;
    Av1Partition partition = Av1Partition_Split;
    if (size < Av1BlockSize_8x8) {
        partition = Av1Partition_None;
    } else if (hasRows || hasCols) {
        const uint32_t bsl = kAv1MiWidthLog2[size];
        const uint32_t above = uint32_t(availU && kAv1MiWidthLog2[modeInfo(t, row - 1, col).blockSize] < bsl);
        const uint32_t left = uint32_t(availL && kAv1MiHeightLog2[modeInfo(t, row, col - 1).blockSize] < bsl);
        const uint32_t ctx = left * 2 + above;
        uint32_t symbolCount = 0;
        uint16_t* cdf = partitionCdf(t, bsl, ctx, &symbolCount);
        if (hasRows && hasCols) {
            // A partition CDF codes 4 values at 8x8, 8 at 128x128, and 10 between.
            if (symbolCount == 4)
                partition = Av1Partition(av1SymbolReadOf<4>(t.symbols, cdf));
            else if (symbolCount == 10)
                partition = Av1Partition(av1SymbolReadOf<10>(t.symbols, cdf));
            else
                partition = Av1Partition(av1SymbolReadOf<8>(t.symbols, cdf));
        } else {
            // split_or_horz or split_or_vert: a choice of two from the partitions that the CDF of partition codes, with
            // the probability of splitting the sum of those that split in the direction that does not fit. The CDF is
            // built for the symbol, which does not adapt the CDF of partition.
            uint32_t psum = 0;
            if (hasCols) {
                psum = partitionProbability(cdf, Av1Partition_Vert) + partitionProbability(cdf, Av1Partition_Split) +
                    partitionProbability(cdf, Av1Partition_HorzA) + partitionProbability(cdf, Av1Partition_VertA) +
                    partitionProbability(cdf, Av1Partition_VertB);
                if (size != Av1BlockSize_128x128)
                    psum += partitionProbability(cdf, Av1Partition_Vert4);
            } else {
                psum = partitionProbability(cdf, Av1Partition_Horz) + partitionProbability(cdf, Av1Partition_Split) +
                    partitionProbability(cdf, Av1Partition_HorzA) + partitionProbability(cdf, Av1Partition_HorzB) +
                    partitionProbability(cdf, Av1Partition_VertA);
                if (size != Av1BlockSize_128x128)
                    psum += partitionProbability(cdf, Av1Partition_Horz4);
            }
            uint16_t splitCdf[3] = {uint16_t((1u << 15) - psum), uint16_t(1u << 15), 0};
            const bool split = av1SymbolRead(t.symbols, splitCdf, 2) != 0;
            if (split)
                partition = Av1Partition_Split;
            else
                partition = hasCols ? Av1Partition_Horz : Av1Partition_Vert;
        }
    }
    const Av1BlockSize subSize = kAv1PartitionSubsize[partition][size];
    const Av1BlockSize splitSize = kAv1PartitionSubsize[Av1Partition_Split][size];
    // Chroma's blocks are no more than four times as long as they are wide (AV1 6.10.4).
    if (subSize == Av1BlockSize_Invalid || planeResidualSize(t, subSize, 1) == Av1BlockSize_Invalid)
        return false;
    switch (partition) {
        case Av1Partition_None:
            return decodeBlock(t, row, col, subSize);
        case Av1Partition_Horz:
            if (!decodeBlock(t, row, col, subSize))
                return false;
            return !hasRows || decodeBlock(t, row + halfBlock4x4, col, subSize);
        case Av1Partition_Vert:
            if (!decodeBlock(t, row, col, subSize))
                return false;
            return !hasCols || decodeBlock(t, row, col + halfBlock4x4, subSize);
        case Av1Partition_Split:
            return decodePartition(t, row, col, subSize) && decodePartition(t, row, col + halfBlock4x4, subSize) &&
                decodePartition(t, row + halfBlock4x4, col, subSize) &&
                decodePartition(t, row + halfBlock4x4, col + halfBlock4x4, subSize);
        case Av1Partition_HorzA:
            return decodeBlock(t, row, col, splitSize) && decodeBlock(t, row, col + halfBlock4x4, splitSize) &&
                decodeBlock(t, row + halfBlock4x4, col, subSize);
        case Av1Partition_HorzB:
            return decodeBlock(t, row, col, subSize) && decodeBlock(t, row + halfBlock4x4, col, splitSize) &&
                decodeBlock(t, row + halfBlock4x4, col + halfBlock4x4, splitSize);
        case Av1Partition_VertA:
            return decodeBlock(t, row, col, splitSize) && decodeBlock(t, row + halfBlock4x4, col, splitSize) &&
                decodeBlock(t, row, col + halfBlock4x4, subSize);
        case Av1Partition_VertB:
            return decodeBlock(t, row, col, subSize) && decodeBlock(t, row, col + halfBlock4x4, splitSize) &&
                decodeBlock(t, row + halfBlock4x4, col + halfBlock4x4, splitSize);
        case Av1Partition_Horz4:
            for (uint32_t i = 0; i < 4; ++i) {
                const uint32_t r = row + quarterBlock4x4 * i;
                if (i == 3 && r >= t.state.miRows)
                    break;
                if (!decodeBlock(t, r, col, subSize))
                    return false;
            }
            return true;
        default:
            for (uint32_t i = 0; i < 4; ++i) {
                const uint32_t c = col + quarterBlock4x4 * i;
                if (i == 3 && c >= t.state.miCols)
                    break;
                if (!decodeBlock(t, row, c, subSize))
                    return false;
            }
            return true;
    }
}

// Reads decode_tile( ) (AV1 5.11.2).
bool decodeTile(Tile& t) {
    clearAboveContext(t);
    for (uint32_t i = 0; i < uint32_t(kAv1FrameLfCount); ++i)
        t.deltaLf[i] = 0;
    for (uint32_t plane = 0; plane < t.planeCount; ++plane) {
        for (uint32_t pass = 0; pass < 2; ++pass) {
            t.refSgrXqd[plane][pass] = kAv1SgrprojXqdMid[pass];
            for (uint32_t i = 0; i < uint32_t(kAv1WienerCoeffs); ++i)
                t.refLrWiener[plane][pass][i] = kAv1WienerTapsMid[i];
        }
    }
    for (uint32_t row = uint32_t(t.miRowStart); row < uint32_t(t.miRowEnd); row += t.sbSize4) {
        clearLeftContext(t, row);
        for (uint32_t col = uint32_t(t.miColStart); col < uint32_t(t.miColEnd); col += t.sbSize4) {
            t.sbRow = row;
            t.sbCol = col;
            t.readDeltas = t.header.delta.qPresent;
            clearCdef(t, row, col);
            clearBlockDecodedFlags(t, row, col);
            readLr(t, row, col, t.sbSize);
            if (!decodePartition(t, row, col, t.sbSize))
                return false;
        }
    }
    return true;
}

} // namespace

uint64_t av1TileDecoderBytes(const PrAv1FrameHeader& header) {
    const uint32_t columns = header.miCols + kContextPadding;
    const uint32_t rows = header.miRows + kContextPadding;
    const uint64_t contextBytes = alignUp(uint64_t(columns), kArrayAlignment) * 6 +
        alignUp(uint64_t(rows), kArrayAlignment) * 6;
    const uint64_t paletteBytes = alignUp(uint64_t(columns) * sizeof(Av1Palettes), kArrayAlignment) +
        alignUp(uint64_t(rows) * sizeof(Av1Palettes), kArrayAlignment);
    return contextBytes + paletteBytes;
}

PrStatus av1TileDecoderAllocate(Av1TileDecoder& decoder, const PrAv1FrameHeader& header, Av1Budget& budget) {
    const uint32_t columns = header.miCols + kContextPadding;
    const uint32_t rows = header.miRows + kContextPadding;
    const uint64_t total = av1TileDecoderBytes(header);
    if (total > decoder.capacity) {
        av1TileDecoderFree(decoder, budget);
        if (total > SIZE_MAX || !av1BudgetTake(budget, total))
            return PrStatus_Limit;
        decoder.storage = prMemoryAlloc(size_t(total));
        decoder.capacity = total;
    }
    uint8_t* at = static_cast<uint8_t*>(decoder.storage);
    const size_t columnStride = size_t(alignUp(uint64_t(columns), kArrayAlignment));
    const size_t rowStride = size_t(alignUp(uint64_t(rows), kArrayAlignment));
    for (uint32_t plane = 0; plane < 3; ++plane) {
        decoder.aboveLevels[plane] = at;
        at += columnStride;
        decoder.aboveDcs[plane] = at;
        at += columnStride;
        decoder.leftLevels[plane] = at;
        at += rowStride;
        decoder.leftDcs[plane] = at;
        at += rowStride;
    }
    decoder.abovePalettes = reinterpret_cast<Av1Palettes*>(at);
    at += alignUp(uint64_t(columns) * sizeof(Av1Palettes), kArrayAlignment);
    decoder.leftPalettes = reinterpret_cast<Av1Palettes*>(at);
    decoder.columns = columns;
    decoder.rows = rows;
    return PrStatus_Ok;
}

void av1TileDecoderFree(Av1TileDecoder& decoder, Av1Budget& budget) {
    prMemoryFree(decoder.storage);
    av1BudgetGive(budget, decoder.capacity);
    decoder.storage = nullptr;
    decoder.capacity = 0;
    for (uint32_t plane = 0; plane < 3; ++plane) {
        decoder.aboveLevels[plane] = nullptr;
        decoder.aboveDcs[plane] = nullptr;
        decoder.leftLevels[plane] = nullptr;
        decoder.leftDcs[plane] = nullptr;
    }
    decoder.abovePalettes = nullptr;
    decoder.leftPalettes = nullptr;
    decoder.columns = 0;
    decoder.rows = 0;
}

PrStatus av1TileDecode(Av1TileDecoder& decoder, const PrAv1Tile& tile, const PrAv1SequenceHeader& sequence,
        const PrAv1FrameHeader& header, Av1FrameState& state, Av1Reconstructor& reconstructor) {
    PR_ASSERT(decoder.columns >= header.miCols + kContextPadding && decoder.rows >= header.miRows + kContextPadding);
    const PrAv1ColorConfig& color = sequence.color;
    const bool use128 = sequence.use128x128Superblock;
    Av1Segments segments = {};
    av1SegmentsDerive(sequence, header, &segments);
    Tile t = {
        .decoder = decoder,
        .symbols = av1SymbolDecoderCreate(tile.data, header.disableCdfUpdate),
        .sequence = sequence,
        .header = header,
        .segments = segments,
        .state = state,
        .reconstructor = reconstructor,
        .miRowStart = int32_t(tile.miRowStart),
        .miRowEnd = int32_t(tile.miRowEnd),
        .miColStart = int32_t(tile.miColStart),
        .miColEnd = int32_t(tile.miColEnd),
        .planeCount = color.planeCount,
        .subsamplingX = color.subsamplingX,
        .subsamplingY = color.subsamplingY,
        .bitDepth = color.bitDepth,
        .sbSize = Av1BlockSize(use128 ? Av1BlockSize_128x128 : Av1BlockSize_64x64),
        .sbSize4 = use128 ? 32u : 16u,
        .sbMask = use128 ? 31u : 15u,
        .currentQIndex = header.quantization.baseQIdx,
    };
    av1CdfsInit(decoder.cdfs, header.quantization.baseQIdx);
    if (!decodeTile(t) || !av1SymbolDecoderExit(t.symbols))
        return av1SymbolDecoderIsPastEnd(t.symbols) ? PrStatus_Truncated : PrStatus_InvalidData;
    return PrStatus_Ok;
}

} // namespace pr_impl
