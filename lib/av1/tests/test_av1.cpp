// AV1 decoding over bitstreams that the tests build and that aomenc wrote (av1_vectors.h): the bit reader's
// descriptors, av1C records, the walk over OBUs, the sequence and frame headers, the tile groups, and the pictures of
// aomenc's frames, which dav1d decodes to the same samples.

#include "pr/array.h"
#include "pr/av1.h"
#include "pr/checksum.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/span.h"

#include "av1/src/av1_bits.h"
#include "av1/src/av1_cdef.h"
#include "av1/src/av1_cdf.h"
#include "av1/src/av1_decoder.h"
#include "av1/src/av1_frame_header.h"
#include "av1/src/av1_obu.h"
#include "av1/src/av1_sequence.h"
#include "av1/src/av1_symbol.h"
#include "av1/src/av1_tables.h"
#include "av1/src/av1_tile_group.h"
#include "tools/harness/av1_vectors.h"

#include "tools/harness/test.h"

extern "C" int prTestAv1CApi(void);

namespace pr_impl {

namespace {

using Bytes = Array<uint8_t>;

PrByteView view(const Bytes& bytes) {
    return PrByteView{bytes.data(), bytes.count()};
}

template <size_t N>
PrByteView view(const uint8_t (&bytes)[N]) {
    return PrByteView{bytes, N};
}

// A writer of the specification's descriptors, the inverse of the bit reader.
struct Bits {
    Bytes bytes;
    uint64_t position = 0;

    void put(uint64_t value, uint32_t bits) {
        for (uint32_t i = bits; i-- > 0;) {
            if ((position & 7) == 0)
                bytes.push(0);
            if (((value >> i) & 1) != 0)
                bytes[bytes.count() - 1] = uint8_t(bytes[bytes.count() - 1] | (0x80u >> (position & 7)));
            ++position;
        }
    }

    void flag(bool value) {
        put(value ? 1 : 0, 1);
    }

    void putSigned(int32_t value, uint32_t bits) {
        put(uint64_t(uint32_t(value)) & ((uint64_t(1) << bits) - 1), bits);
    }

    void uvlc(uint32_t value) {
        const uint64_t coded = uint64_t(value) + 1;
        uint32_t leadingZeros = 0;
        while ((coded >> (leadingZeros + 1)) != 0)
            ++leadingZeros;
        put(0, leadingZeros);
        put(1, 1);
        put(coded - (uint64_t(1) << leadingZeros), leadingZeros);
    }

    // ns(count): the smaller values in one bit fewer.
    void nonSymmetric(uint32_t value, uint32_t count) {
        uint32_t w = 0;
        for (uint32_t x = count; x != 0; x >>= 1)
            ++w;
        const uint32_t m = (1u << w) - count;
        if (value < m) {
            put(value, w - 1);
        } else {
            put(m + ((value - m) >> 1), w - 1);
            put((value - m) & 1, 1);
        }
    }

    void align() {
        while ((position & 7) != 0)
            put(0, 1);
    }

    void trailing() {
        put(1, 1);
        align();
    }
};

// Adapts `cdf`, of `symbolCount` values, to a symbol of `value` (AV1 8.2.6), as the symbol decoder does.
void adaptCdf(uint16_t* cdf, uint32_t symbolCount, uint32_t value) {
    const uint32_t count = cdf[symbolCount];
    uint32_t log2 = 0;
    while ((2u << log2) <= symbolCount)
        ++log2;
    const uint32_t rate = 3 + (count > 15 ? 1 : 0) + (count > 31 ? 1 : 0) + min(log2, 2u);
    uint32_t target = 0;
    for (uint32_t i = 0; i + 1 < symbolCount; ++i) {
        if (i == value)
            target = 1u << 15;
        if (target < cdf[i])
            cdf[i] = uint16_t(cdf[i] - ((cdf[i] - target) >> rate));
        else
            cdf[i] = uint16_t(cdf[i] + ((target - cdf[i]) >> rate));
    }
    cdf[symbolCount] = uint16_t(count + (count < 32 ? 1 : 0));
}

// An arithmetic encoder of symbols, the inverse of the symbol decoder (AV1 8.2). The coded value is the complement of
// the bitstream's bits, and each symbol narrows the interval [low, low + range) of it that the decoder accepts. `low`
// is kept as its bits, most significant first, and grows by the bits that each symbol's renormalization adds.
struct SymbolWriter {
    Array<uint8_t> low;
    uint32_t range = 1u << 15;

    SymbolWriter() {
        for (uint32_t i = 0; i < 15; ++i)
            low.push(0);
    }

    // Adds `value` to the low end of `low`, carrying into its higher bits.
    void add(uint32_t value) {
        uint32_t carry = value;
        for (uint32_t i = low.count(); i-- > 0 && carry != 0;) {
            carry += low[i];
            low[i] = uint8_t(carry & 1);
            carry >>= 1;
        }
        REQUIRE(carry == 0);
    }

    // The decoder's bound for `symbol` of `symbolCount` values: the values at or above it decode to `symbol` or less.
    uint32_t bound(const uint16_t* cdf, uint32_t symbolCount, int32_t symbol) const {
        if (symbol < 0)
            return range;
        const uint32_t f = (1u << 15) - cdf[symbol];
        return (((range >> 8) * (f >> 6)) >> 1) + 4 * (symbolCount - uint32_t(symbol) - 1);
    }

    // Writes `value` with `cdf`, and adapts the CDF as the decoder does, unless `adapt` is false.
    void symbol(uint32_t value, uint16_t* cdf, uint32_t symbolCount, bool adapt = true) {
        const uint32_t cur = bound(cdf, symbolCount, int32_t(value));
        const uint32_t prev = bound(cdf, symbolCount, int32_t(value) - 1);
        add(cur);
        range = prev - cur;
        while (range < (1u << 15)) {
            range <<= 1;
            low.push(0);
        }
        if (adapt)
            adaptCdf(cdf, symbolCount, value);
    }

    template <size_t N>
    void symbol(uint32_t value, uint16_t (&cdf)[N]) {
        symbol(value, cdf, uint32_t(N - 1));
    }

    void boolean(bool value) {
        uint16_t cdf[3] = {1u << 14, 1u << 15, 0};
        symbol(value ? 1 : 0, cdf, 2, false);
    }

    void literal(uint32_t value, uint32_t bits) {
        for (uint32_t i = bits; i-- > 0;)
            boolean(((value >> i) & 1) != 0);
    }

    // Ends the symbols (AV1 8.2.4): picks the value within the interval whose bitstream is a one bit 15 bits before its
    // end and zeros after it, and writes the bitstream to that one bit, padded with zeros to a byte.
    Bytes finish() {
        uint32_t low15 = 0;
        for (uint32_t i = low.count() - 15; i < low.count(); ++i)
            low15 = (low15 << 1) | low[i];
        add((0x3FFFu - low15) & 0x7FFFu);
        Bits out;
        for (uint32_t i = 0; i + 14 < low.count(); ++i)
            out.put(low[i] ^ 1u, 1);
        for (uint32_t i = low.count() - 14; i < low.count(); ++i)
            REQUIRE(low[i] == 1);
        out.align();
        return out.bytes;
    }
};

void putLeb128(Bytes& out, uint64_t value) {
    do {
        const uint8_t low = uint8_t(value & 0x7F);
        value >>= 7;
        out.push(uint8_t(low | (value != 0 ? 0x80 : 0)));
    } while (value != 0);
}

// An OBU of `type` around `payload`, with an extension of `temporalId` and `spatialId` if `temporalId` is not negative.
Bytes obu(uint32_t type, const Bytes& payload, int32_t temporalId = -1, uint32_t spatialId = 0, bool sized = true) {
    Bytes out;
    out.push(uint8_t((type << 3) | (temporalId >= 0 ? 0x04 : 0) | (sized ? 0x02 : 0)));
    if (temporalId >= 0)
        out.push(uint8_t((uint32_t(temporalId) << 5) | (spatialId << 3)));
    if (sized)
        putLeb128(out, payload.count());
    out.append(payload.span());
    return out;
}

Bytes cat(Span<const Bytes> parts) {
    Bytes out;
    for (const Bytes& part : parts)
        out.append(part.span());
    return out;
}

// The features of a sequence header that the tests vary. A full header gives every operating point a level of `level`,
// the second the tier 1, and with `timing`, a decoder model.
struct Sequence {
    uint32_t profile = 0;
    bool reduced = true;
    uint32_t level = 8;
    bool timing = false;
    bool equalPictureInterval = false;
    uint32_t operatingPointCount = 1;
    uint16_t idcs[3] = {};
    uint32_t widthBits = 8;
    uint32_t heightBits = 8;
    uint32_t width = 64;
    uint32_t height = 48;
    bool frameIds = false;              // with frame IDs of 10 bits
    bool use128 = false;
    uint32_t screenContent = 2;         // seq_force_screen_content_tools of a full header, where 2 selects
    bool orderHint = false;             // with order hints of 7 bits
    bool superres = false;
    bool cdef = true;
    bool restoration = true;
    uint32_t bitDepth = 8;
    bool mono = false;
    uint32_t subsamplingX = 1;
    uint32_t subsamplingY = 1;
    bool description = false;
    uint32_t primaries = 2;
    uint32_t transfer = 2;
    uint32_t matrix = 2;
    bool fullRange = false;
    uint32_t chromaSamplePosition = 0;
    bool separateUvDeltaQ = false;
    bool filmGrain = false;
};

// Writes sequence_header_obu() (AV1 5.5) with its trailing bits.
Bytes sequenceHeader(const Sequence& s) {
    Bits b;
    b.put(s.profile, 3);
    b.flag(s.reduced);      // still_picture
    b.flag(s.reduced);
    if (s.reduced) {
        b.put(s.level, 5);
    } else {
        b.flag(s.timing);
        if (s.timing) {
            b.put(1, 32);
            b.put(30, 32);
            b.flag(s.equalPictureInterval);
            if (s.equalPictureInterval)
                b.uvlc(0);
            b.flag(true);   // decoder_model_info_present_flag
            b.put(9, 5);    // buffer delays of 10 bits
            b.put(1, 32);
            b.put(4, 5);    // buffer removal times of 5 bits
            b.put(6, 5);    // presentation times of 7 bits
        }
        b.flag(true);       // initial_display_delay_present_flag
        b.put(s.operatingPointCount - 1, 5);
        for (uint32_t i = 0; i < s.operatingPointCount; ++i) {
            b.put(s.idcs[i], 12);
            b.put(s.level, 5);
            if (s.level > 7)
                b.flag(i == 1);
            if (s.timing) {
                b.flag(true);
                b.put(100, 10);
                b.put(200, 10);
                b.flag(false);
            }
            b.flag(i == 0);
            if (i == 0)
                b.put(3, 4);
        }
    }
    b.put(s.widthBits - 1, 4);
    b.put(s.heightBits - 1, 4);
    b.put(s.width - 1, s.widthBits);
    b.put(s.height - 1, s.heightBits);
    if (!s.reduced) {
        b.flag(s.frameIds);
        if (s.frameIds) {
            b.put(5, 4);
            b.put(2, 3);
        }
    }
    b.flag(s.use128);
    b.flag(true);
    b.flag(true);
    if (!s.reduced) {
        b.put(0, 4);
        b.flag(s.orderHint);
        if (s.orderHint)
            b.put(0, 2);
        b.flag(s.screenContent == 2);
        if (s.screenContent != 2)
            b.put(s.screenContent, 1);
        if (s.screenContent > 0)
            b.flag(true);   // seq_choose_integer_mv
        if (s.orderHint)
            b.put(6, 3);
    }
    b.flag(s.superres);
    b.flag(s.cdef);
    b.flag(s.restoration);
    b.flag(s.bitDepth > 8);
    if (s.profile == 2 && s.bitDepth > 8)
        b.flag(s.bitDepth == 12);
    if (s.profile != 1)
        b.flag(s.mono);
    b.flag(s.description);
    if (s.description) {
        b.put(s.primaries, 8);
        b.put(s.transfer, 8);
        b.put(s.matrix, 8);
    }
    if (s.mono) {
        b.flag(s.fullRange);
    } else if (!(s.description && s.primaries == 1 && s.transfer == 13 && s.matrix == 0)) {
        b.flag(s.fullRange);
        if (s.profile == 2 && s.bitDepth == 12) {
            b.put(s.subsamplingX, 1);
            if (s.subsamplingX != 0)
                b.put(s.subsamplingY, 1);
        }
        if (s.subsamplingX != 0 && s.subsamplingY != 0)
            b.put(s.chromaSamplePosition, 2);
    }
    if (!s.mono)
        b.flag(s.separateUvDeltaQ);
    b.flag(s.filmGrain);
    b.trailing();
    return b.bytes;
}

// The features of an intra frame's header that the tests vary.
struct Frame {
    uint32_t type = PrAv1FrameType_Key;
    bool show = true;
    bool showable = false;
    bool errorResilient = false;
    bool disableCdfUpdate = false;
    bool screenContent = false;
    bool sizeOverride = false;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t superresDenom = 0;         // SuperresDenom, or zero without superres
    uint32_t renderWidth = 0;           // or zero for the upscaled width and the height
    uint32_t renderHeight = 0;
    bool intrabc = false;
    uint32_t refresh = 0xFF;
    bool disableFrameEndUpdateCdf = false;

    // Uniform tiles add the increments to the smallest log2 of the tile columns and rows. Otherwise the tiles have the
    // widths and heights given, in superblocks.
    bool uniform = true;
    uint32_t colIncrements = 0;
    uint32_t rowIncrements = 0;
    uint32_t widthCount = 0;
    uint32_t widthsSb[8] = {};
    uint32_t heightCount = 0;
    uint32_t heightsSb[8] = {};
    uint32_t contextUpdateTileId = 0;
    uint32_t tileSizeBytes = 4;

    uint32_t baseQIdx = 100;
    int32_t deltaQYDc = 0;
    int32_t deltaQUDc = 0;
    int32_t deltaQUAc = 0;
    bool diffUv = false;
    int32_t deltaQVDc = 0;
    int32_t deltaQVAc = 0;
    bool qm = false;
    uint32_t qmY = 0;
    uint32_t qmU = 0;
    uint32_t qmV = 0;

    bool segmentation = false;
    uint8_t featureMasks[8] = {};
    int32_t featureData[8][8] = {};

    bool deltaQ = false;
    uint32_t qRes = 0;
    bool deltaLf = false;
    uint32_t lfRes = 0;
    bool lfMulti = false;

    // The loop filter, which updates the delta of LAST2_FRAME to -5 and of the first mode to 3 if lfDeltaUpdate.
    uint32_t lfLevels[4] = {10, 12, 3, 4};
    uint32_t sharpness = 2;
    bool lfDeltaEnabled = true;
    bool lfDeltaUpdate = false;

    uint32_t cdefDamping = 5;
    uint32_t cdefBits = 1;
    uint32_t cdefY[2][2] = {{7, 3}, {2, 1}};    // by preset: the primary strength, then the secondary as coded
    uint32_t cdefUv[2][2] = {{4, 2}, {0, 0}};

    uint32_t lrTypes[3] = {};           // lr_type, by plane
    uint32_t lrShift = 0;
    uint32_t lrExtraShift = 0;
    uint32_t lrUvShift = 0;

    bool txSelect = true;
    bool reducedTxSet = false;
    bool grain = false;                 // apply_grain, with the parameters that putGrain writes
};

uint32_t tileLog2(uint32_t blockSize, uint32_t target) {
    uint32_t k = 0;
    while ((blockSize << k) < target)
        ++k;
    return k;
}

void putDeltaQ(Bits& b, int32_t value) {
    b.flag(value != 0);
    if (value != 0)
        b.putSigned(value, 7);
}

// Writes film grain parameters of 2 luma points, a point for each chroma plane, and a lag of 1.
void putGrain(Bits& b) {
    b.put(1234, 16);
    b.put(2, 4);
    b.put(0, 8);
    b.put(20, 8);
    b.put(255, 8);
    b.put(40, 8);
    b.flag(false);          // chroma_scaling_from_luma
    b.put(1, 4);
    b.put(128, 8);
    b.put(30, 8);
    b.put(1, 4);
    b.put(64, 8);
    b.put(50, 8);
    b.put(1, 2);            // grain_scaling_minus_8
    b.put(1, 2);            // ar_coeff_lag
    for (uint32_t i = 0; i < 4; ++i)
        b.put(128 + i, 8);
    for (uint32_t i = 0; i < 5; ++i)
        b.put(120, 8);
    for (uint32_t i = 0; i < 5; ++i)
        b.put(130, 8);
    b.put(2, 2);
    b.put(1, 2);
    b.put(200, 8);
    b.put(100, 8);
    b.put(300, 9);
    b.put(210, 8);
    b.put(110, 8);
    b.put(310, 9);
    b.flag(true);
    b.flag(false);
}

// Writes uncompressed_header() (AV1 5.9.2) of an intra frame of `s`. Returns the number of tiles.
uint32_t frameHeader(Bits& b, const Sequence& s, const Frame& f) {
    if (!s.reduced) {
        b.flag(false);
        b.put(f.type, 2);
        b.flag(f.show);
        if (f.show && s.timing && !s.equalPictureInterval)
            b.put(0, 7);
        if (!f.show)
            b.flag(f.showable);
        if (f.type != PrAv1FrameType_Key || !f.show)
            b.flag(f.errorResilient);
    }
    b.flag(f.disableCdfUpdate);
    const bool selectScreen = s.reduced || s.screenContent == 2;
    const bool screen = selectScreen ? f.screenContent : s.screenContent == 1;
    if (selectScreen)
        b.flag(f.screenContent);
    if (screen)
        b.flag(false);
    if (s.frameIds)
        b.put(77, 10);
    if (!s.reduced)
        b.flag(f.sizeOverride);
    if (s.orderHint)
        b.put(0, 7);
    if (s.timing)
        b.flag(false);
    const bool keyShown = f.type == PrAv1FrameType_Key && f.show;
    const uint32_t refresh = keyShown ? 0xFF : f.refresh;
    if (!keyShown)
        b.put(refresh, 8);
    if (refresh != 0xFF && f.errorResilient && s.orderHint)
        b.put(0, 7 * 8);
    const uint32_t upscaledWidth = f.sizeOverride ? f.width : s.width;
    const uint32_t height = f.sizeOverride ? f.height : s.height;
    if (f.sizeOverride) {
        b.put(f.width - 1, s.widthBits);
        b.put(f.height - 1, s.heightBits);
    }
    uint32_t width = upscaledWidth;
    if (s.superres) {
        b.flag(f.superresDenom != 0);
        if (f.superresDenom != 0) {
            b.put(f.superresDenom - 9, 3);
            width = max((upscaledWidth * 8 + f.superresDenom / 2) / f.superresDenom, min(16u, upscaledWidth));
        }
    }
    b.flag(f.renderWidth != 0);
    if (f.renderWidth != 0) {
        b.put(f.renderWidth - 1, 16);
        b.put(f.renderHeight - 1, 16);
    }
    if (screen && width == upscaledWidth)
        b.flag(f.intrabc);
    if (!s.reduced && !f.disableCdfUpdate)
        b.flag(f.disableFrameEndUpdateCdf);

    const uint32_t miCols = 2 * ((width + 7) >> 3);
    const uint32_t miRows = 2 * ((height + 7) >> 3);
    const uint32_t sbShift = s.use128 ? 5 : 4;
    const uint32_t sbCols = (miCols + (1u << sbShift) - 1) >> sbShift;
    const uint32_t sbRows = (miRows + (1u << sbShift) - 1) >> sbShift;
    const uint32_t maxTileWidthSb = 4096u >> (sbShift + 2);
    const uint32_t maxLog2TileCols = tileLog2(1, min(sbCols, 64u));
    const uint32_t maxLog2TileRows = tileLog2(1, min(sbRows, 64u));
    const uint32_t minLog2TileCols = tileLog2(maxTileWidthSb, sbCols);
    const uint32_t minLog2Tiles = max(minLog2TileCols, tileLog2((4096u * 2304u) >> (2 * (sbShift + 2)), sbRows * sbCols));
    uint32_t colsLog2 = 0;
    uint32_t rowsLog2 = 0;
    uint32_t tiles = 0;
    b.flag(f.uniform);
    if (f.uniform) {
        colsLog2 = minLog2TileCols + f.colIncrements;
        rowsLog2 = (minLog2Tiles > colsLog2 ? minLog2Tiles - colsLog2 : 0) + f.rowIncrements;
        for (uint32_t i = 0; i < f.colIncrements; ++i)
            b.flag(true);
        if (colsLog2 < maxLog2TileCols)
            b.flag(false);
        for (uint32_t i = 0; i < f.rowIncrements; ++i)
            b.flag(true);
        if (rowsLog2 < maxLog2TileRows)
            b.flag(false);
        const uint32_t tileWidthSb = (sbCols + (1u << colsLog2) - 1) >> colsLog2;
        const uint32_t tileHeightSb = (sbRows + (1u << rowsLog2) - 1) >> rowsLog2;
        tiles = ((sbCols + tileWidthSb - 1) / tileWidthSb) * ((sbRows + tileHeightSb - 1) / tileHeightSb);
    } else {
        uint32_t start = 0;
        uint32_t widest = 0;
        for (uint32_t i = 0; i < f.widthCount; ++i) {
            b.nonSymmetric(f.widthsSb[i] - 1, min(sbCols - start, maxTileWidthSb));
            start += f.widthsSb[i];
            widest = max(widest, f.widthsSb[i]);
        }
        const uint32_t area = minLog2Tiles > 0 ? (sbRows * sbCols) >> (minLog2Tiles + 1) : sbRows * sbCols;
        const uint32_t maxTileHeightSb = max(area / widest, 1u);
        start = 0;
        for (uint32_t i = 0; i < f.heightCount; ++i) {
            b.nonSymmetric(f.heightsSb[i] - 1, min(sbRows - start, maxTileHeightSb));
            start += f.heightsSb[i];
        }
        colsLog2 = tileLog2(1, f.widthCount);
        rowsLog2 = tileLog2(1, f.heightCount);
        tiles = f.widthCount * f.heightCount;
    }
    if (colsLog2 + rowsLog2 > 0) {
        b.put(f.contextUpdateTileId, colsLog2 + rowsLog2);
        b.put(f.tileSizeBytes - 1, 2);
    }

    b.put(f.baseQIdx, 8);
    putDeltaQ(b, f.deltaQYDc);
    if (!s.mono) {
        if (s.separateUvDeltaQ)
            b.flag(f.diffUv);
        putDeltaQ(b, f.deltaQUDc);
        putDeltaQ(b, f.deltaQUAc);
        if (f.diffUv) {
            putDeltaQ(b, f.deltaQVDc);
            putDeltaQ(b, f.deltaQVAc);
        }
    }
    b.flag(f.qm);
    if (f.qm) {
        b.put(f.qmY, 4);
        b.put(f.qmU, 4);
        if (s.separateUvDeltaQ)
            b.put(f.qmV, 4);
    }
    b.flag(f.segmentation);
    bool codedLossless = true;
    for (uint32_t i = 0; i < 8; ++i) {
        for (uint32_t j = 0; f.segmentation && j < 8; ++j) {
            const bool enabled = ((f.featureMasks[i] >> j) & 1) != 0;
            b.flag(enabled);
            if (!enabled)
                continue;
            const uint32_t bits = kAv1SegmentationFeatureBits[j];
            if (kAv1SegmentationFeatureSigned[j] != 0)
                b.putSigned(f.featureData[i][j], 1 + bits);
            else
                b.put(uint32_t(f.featureData[i][j]), bits);
        }
        int32_t qindex = int32_t(f.baseQIdx);
        if (f.segmentation && (f.featureMasks[i] & 1) != 0)
            qindex = clamp(qindex + f.featureData[i][0], 0, 255);
        codedLossless &= qindex == 0 && f.deltaQYDc == 0 && f.deltaQUDc == 0 && f.deltaQUAc == 0;
    }
    if (f.baseQIdx > 0)
        b.flag(f.deltaQ);
    if (f.deltaQ) {
        b.put(f.qRes, 2);
        if (!f.intrabc)
            b.flag(f.deltaLf);
        if (f.deltaLf) {
            b.put(f.lfRes, 2);
            b.flag(f.lfMulti);
        }
    }
    const bool allLossless = codedLossless && width == upscaledWidth;
    if (!codedLossless && !f.intrabc) {
        b.put(f.lfLevels[0], 6);
        b.put(f.lfLevels[1], 6);
        if (!s.mono && (f.lfLevels[0] != 0 || f.lfLevels[1] != 0)) {
            b.put(f.lfLevels[2], 6);
            b.put(f.lfLevels[3], 6);
        }
        b.put(f.sharpness, 3);
        b.flag(f.lfDeltaEnabled);
        if (f.lfDeltaEnabled) {
            b.flag(f.lfDeltaUpdate);
            if (f.lfDeltaUpdate) {
                for (uint32_t i = 0; i < 8; ++i) {
                    b.flag(i == PrAv1RefFrame_Last2);
                    if (i == PrAv1RefFrame_Last2)
                        b.putSigned(-5, 7);
                }
                b.flag(true);
                b.putSigned(3, 7);
                b.flag(false);
            }
        }
    }
    if (!codedLossless && !f.intrabc && s.cdef) {
        b.put(f.cdefDamping - 3, 2);
        b.put(f.cdefBits, 2);
        for (uint32_t i = 0; i < (1u << f.cdefBits); ++i) {
            b.put(f.cdefY[i][0], 4);
            b.put(f.cdefY[i][1], 2);
            if (!s.mono) {
                b.put(f.cdefUv[i][0], 4);
                b.put(f.cdefUv[i][1], 2);
            }
        }
    }
    if (!allLossless && !f.intrabc && s.restoration) {
        bool uses = false;
        bool chroma = false;
        for (uint32_t i = 0; i < (s.mono ? 1u : 3u); ++i) {
            b.put(f.lrTypes[i], 2);
            uses |= f.lrTypes[i] != 0;
            chroma |= f.lrTypes[i] != 0 && i > 0;
        }
        if (uses) {
            b.put(f.lrShift, 1);
            if (!s.use128 && f.lrShift != 0)
                b.put(f.lrExtraShift, 1);
            if (s.subsamplingX != 0 && s.subsamplingY != 0 && chroma)
                b.put(f.lrUvShift, 1);
        }
    }
    if (!codedLossless)
        b.flag(f.txSelect);
    b.flag(f.reducedTxSet);
    if (s.filmGrain && (f.show || f.showable)) {
        b.flag(f.grain);
        if (f.grain)
            putGrain(b);
    }
    return tiles;
}

// Writes the tile data of a tile group of `tiles` tiles, the i-th of which is `i + 1` bytes of i, after its header.
void putTiles(Bits& b, uint32_t first, uint32_t last, uint32_t tileSizeBytes) {
    for (uint32_t tile = first; tile <= last; ++tile) {
        if (tile != last) {
            for (uint32_t i = 0; i < tileSizeBytes; ++i)
                b.put(i == 0 ? tile : 0, 8);
        }
        for (uint32_t i = 0; i <= tile; ++i)
            b.put(tile, 8);
    }
}

PrAv1SequenceHeader readSequence(const Sequence& s) {
    PrAv1SequenceHeader header = {};
    REQUIRE(av1SequenceHeaderRead(view(sequenceHeader(s)), &header) == PrStatus_Ok);
    return header;
}

// Reads the header of the frame that `f` describes, of the sequence that `s` describes, and checks that the header ends
// where the writer ended it.
PrStatus readFrame(const Sequence& s, const Frame& f, PrAv1FrameHeader* out) {
    const PrAv1SequenceHeader sequence = readSequence(s);
    Bits b;
    frameHeader(b, s, f);
    b.trailing();
    Av1BitReader reader = av1BitReaderCreate(view(b.bytes));
    Av1References references = {};
    const PrStatus status = av1FrameHeaderRead(reader, sequence, Av1ObuHeader{}, references, out);
    if (status == PrStatus_Ok)
        CHECK(av1BitsTrailing(reader));
    return status;
}

// Writes the tiles of the frame that `s` and `f` describe, as tile data that decodes (AV1 5.11): each superblock is a
// 64x64 block that predicts DC and codes no residual, whose neighbors of the same kind give the contexts that the
// writer assumes. Every superblock lies within the frame or crosses its edge past its middle, so that each codes its
// partition. Returns the tiles in tile number order.
Array<Bytes> skipTiles(const Sequence& s, const Frame& f) {
    REQUIRE_FALSE(s.use128);
    REQUIRE_FALSE(f.screenContent);
    REQUIRE_FALSE(f.segmentation);
    REQUIRE_FALSE(f.deltaQ);
    for (uint32_t plane = 0; plane < 3; ++plane)
        REQUIRE(f.lrTypes[plane] == 0);
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    const PrAv1TileInfo& info = header.tileInfo;
    Array<Bytes> tiles;
    for (uint32_t tileRow = 0; tileRow < info.rows; ++tileRow) {
        for (uint32_t tileCol = 0; tileCol < info.cols; ++tileCol) {
            Av1Cdfs cdfs = {};
            av1CdfsInit(cdfs, header.quantization.baseQIdx);
            SymbolWriter w;
            const uint32_t rowStart = info.miRowStarts[tileRow];
            const uint32_t colStart = info.miColStarts[tileCol];
            for (uint32_t row = rowStart; row < info.miRowStarts[tileRow + 1]; row += 16) {
                for (uint32_t col = colStart; col < info.miColStarts[tileCol + 1]; col += 16) {
                    REQUIRE(row + 8 < header.miRows);
                    REQUIRE(col + 8 < header.miCols);
                    const uint32_t neighbors = (row > rowStart ? 1 : 0) + (col > colStart ? 1 : 0);
                    w.symbol(Av1Partition_None, cdfs.partitionW64[0]);
                    w.symbol(1, cdfs.skip[neighbors]);
                    w.symbol(Av1PredictionMode_Dc, cdfs.intraFrameYMode[0][0]);
                    if (!s.mono)
                        w.symbol(Av1PredictionMode_Dc, cdfs.uvModeCflNotAllowed[Av1PredictionMode_Dc]);
                    if (header.txMode == PrAv1TxMode_Select)
                        w.symbol(0, cdfs.tx64x64[neighbors]);
                }
            }
            tiles.push(w.finish());
        }
    }
    return tiles;
}

// Writes the tiles from `first` to `last` of a tile group, each but the last after its size in `tileSizeBytes` bytes.
void putTileData(Bits& b, const Array<Bytes>& tiles, uint32_t first, uint32_t last, uint32_t tileSizeBytes) {
    for (uint32_t tile = first; tile <= last; ++tile) {
        const Bytes& data = tiles[tile];
        if (tile != last) {
            for (uint32_t i = 0; i < tileSizeBytes; ++i)
                b.put(((data.count() - 1) >> (8 * i)) & 0xFF, 8);
        }
        for (uint8_t byte : data)
            b.put(byte, 8);
    }
}

// A frame OBU's payload: the frame's header, then one tile group of `tiles`, or of the tiles that skipTiles writes.
Bytes framePayload(const Sequence& s, const Frame& f, const Array<Bytes>* tiles = nullptr) {
    Bits b;
    const uint32_t tileCount = frameHeader(b, s, f);
    b.align();
    if (tileCount > 1)
        b.flag(false);
    b.align();
    putTileData(b, tiles != nullptr ? *tiles : skipTiles(s, f), 0, tileCount - 1, f.tileSizeBytes);
    return b.bytes;
}

// A temporal unit of a temporal delimiter, a sequence header and a frame OBU of `tiles`, or of the tiles that skipTiles
// writes.
Bytes temporalUnit(const Sequence& s, const Frame& f, const Array<Bytes>* tiles = nullptr) {
    const Bytes parts[] = {
        obu(Av1ObuType_TemporalDelimiter, Bytes()), obu(Av1ObuType_SequenceHeader,
            sequenceHeader(s)), obu(Av1ObuType_Frame, framePayload(s, f, tiles)),
    };
    return cat(parts);
}

// A decoder whose headers and tiles the tests read after a decode.
struct TestDecoder {
    Av1Decoder decoder = {};

    TestDecoder() {
        decoder.limits = prAv1LimitsDefault();
        decoder.budget.limit = decoder.limits.workingBytes;
    }

    ~TestDecoder() {
        av1DecoderReset(decoder);
    }

    PrStatus decode(PrByteView obus, PrByteView config = {}, uint32_t operatingPoint = 0) {
        return av1DecoderDecode(decoder, config, obus, operatingPoint);
    }
};

// The luma extent of a 4:2:0 picture, and the CRC-32 of each plane's samples, row by row, as 16-bit little-endian
// values.
struct PictureCrcs {
    PrUVec2 extent;
    uint32_t crcs[3];
};

// Checks that the picture of `obus` is `expected`.
void checkPicture(PrByteView obus, const PictureCrcs& expected) {
    PrAv1Decoder* decoder = prAv1DecoderCreate(nullptr);
    PrAv1Picture picture = {};
    REQUIRE(prAv1DecoderDecode(decoder, {}, obus, 0, &picture) == PrStatus_Ok);
    CHECK(picture.extent.x == expected.extent.x);
    CHECK(picture.extent.y == expected.extent.y);
    for (uint32_t plane = 0; plane < 3; ++plane) {
        const PrAv1Plane& samples = picture.planes[plane];
        // The CRC is of the samples as 16-bit values, whatever their size in the picture.
        uint32_t crc = 0;
        Array<uint16_t> wide(samples.extent.x);
        for (uint32_t y = 0; y < samples.extent.y; ++y) {
            const uint8_t* row = samples.bytes + y * samples.stride;
            for (uint32_t x = 0; x < samples.extent.x; ++x) {
                if (picture.sampleBytes == 1)
                    wide[x] = row[x];
                else
                    prMemCopy(&wide[x], row + x * sizeof(uint16_t), sizeof(uint16_t));
            }
            crc = prCrc32Update(crc,
                {reinterpret_cast<const uint8_t*>(wide.data()), samples.extent.x * sizeof(uint16_t)});
        }
        CHECK(crc == expected.crcs[plane]);
    }
    prAv1DecoderDestroy(decoder);
}

// Returns the byte at which the second temporal unit of `obus` begins: its temporal delimiter.
size_t secondTemporalUnit(PrByteView obus) {
    Av1ObuReader reader = {.bytes = obus};
    Av1Obu obu = {};
    uint32_t delimiters = 0;
    for (;;) {
        const size_t at = reader.at;
        REQUIRE(av1ObuRead(reader, &obu) == PrStatus_Ok);
        if (obu.header.type == Av1ObuType_TemporalDelimiter && ++delimiters == 2)
            return at;
    }
}

} // namespace

} // namespace pr_impl

using namespace harness;
using namespace pr_impl;

TEST_CASE("the bit reader reads each of the specification's descriptors") {
    Bits bits;
    bits.put(5, 3);
    bits.uvlc(0);
    bits.uvlc(6);
    bits.putSigned(-3, 4);
    bits.nonSymmetric(1, 5);
    bits.nonSymmetric(4, 5);
    bits.align();
    bits.put(0x1234, 16);
    bits.put(0xE5, 8);
    bits.put(0x8E, 8);
    bits.put(0x26, 8);
    bits.put(1, 1);
    bits.align();
    Av1BitReader reader = av1BitReaderCreate(view(bits.bytes));
    CHECK(av1BitsRead(reader, 3) == 5);
    CHECK(av1BitsReadUvlc(reader) == 0);
    CHECK(av1BitsReadUvlc(reader) == 6);
    CHECK(av1BitsReadSigned(reader, 4) == -3);
    CHECK(av1BitsReadNonSymmetric(reader, 5) == 1);
    CHECK(av1BitsReadNonSymmetric(reader, 5) == 4);
    CHECK(av1BitsByteAlign(reader));
    CHECK(av1BitsReadLe(reader, 2) == 0x3412);
    // 0xE5 0x8E 0x26 is 624485 in leb128.
    CHECK(av1BitsReadLeb128(reader) == 624485);
    CHECK(av1BitsTrailing(reader));
    CHECK_FALSE(reader.overrun);
}

TEST_CASE("the bit reader reads zeros past its end, and marks that it did") {
    const uint8_t bytes[] = {0xFF};
    Av1BitReader reader = av1BitReaderCreate(view(bytes));
    CHECK(av1BitsRead(reader, 4) == 0xF);
    CHECK_FALSE(reader.overrun);
    CHECK(av1BitsRead(reader, 8) == 0xF0);
    CHECK(reader.overrun);
    Av1BitReader zeros = av1BitReaderCreate(view(bytes));
    av1BitsRead(zeros, 8);
    CHECK(av1BitsReadUvlc(zeros) == 0);
    CHECK(zeros.overrun);
    // Trailing bits are a one and then zeros to the end.
    const uint8_t trailing[] = {0xA0, 0x00};
    Av1BitReader good = av1BitReaderCreate(view(trailing));
    av1BitsRead(good, 2);
    CHECK(av1BitsTrailing(good));
    Av1BitReader bad = av1BitReaderCreate(view(trailing));
    av1BitsRead(bad, 1);
    CHECK_FALSE(av1BitsTrailing(bad));
    // 32 leading zeros read as 2^32 - 1.
    const uint8_t longest[] = {0, 0, 0, 0, 0x80, 0, 0, 0, 0};
    Av1BitReader uvlc = av1BitReaderCreate(view(longest));
    CHECK(av1BitsReadUvlc(uvlc) == 0xFFFFFFFFu);
}

TEST_CASE("an av1C record gives its fields and its configuration OBUs") {
    const uint8_t record[] = {0x81, 0x48, 0xF5, 0x14, 0x0A, 0x00};
    PrAv1Config config = {};
    REQUIRE(prAv1ConfigRead(view(record), &config));
    CHECK(config.profile == 2);
    CHECK(config.level == 8);
    CHECK(config.tier == 1);
    CHECK(config.bitDepth == 12);
    CHECK(config.monochrome);
    CHECK(config.subsampling == PrUVec2{0, 1});
    CHECK(config.chromaSamplePosition == 1);
    CHECK(config.initialPresentationDelay == 5);
    CHECK(config.obus.size == 2);
    CHECK(config.obus.data == record + 4);
    const uint8_t version2[] = {0x82, 0, 0, 0};
    CHECK_FALSE(prAv1ConfigRead(view(version2), &config));
    const uint8_t noMarker[] = {0x01, 0, 0, 0};
    CHECK_FALSE(prAv1ConfigRead(view(noMarker), &config));
    CHECK_FALSE(prAv1ConfigRead(PrByteView{record, 3}, &config));
}

TEST_CASE("OBUs are read with their headers, extensions and sizes") {
    Bytes payload;
    payload.push(0xAB);
    const Bytes parts[] = {
        obu(Av1ObuType_Metadata, payload), obu(Av1ObuType_TileGroup, payload, 5, 2),
        obu(Av1ObuType_Padding, payload, -1, 0, false),
    };
    const Bytes bytes = cat(parts);
    Av1ObuReader reader = {.bytes = view(bytes)};
    Av1Obu obu = {};
    REQUIRE(av1ObuRead(reader, &obu) == PrStatus_Ok);
    CHECK(obu.header.type == Av1ObuType_Metadata);
    CHECK_FALSE(obu.header.hasExtension);
    CHECK(obu.payload.size == 1);
    REQUIRE(av1ObuRead(reader, &obu) == PrStatus_Ok);
    CHECK(obu.header.type == Av1ObuType_TileGroup);
    CHECK(obu.header.hasExtension);
    CHECK(obu.header.temporalId == 5);
    CHECK(obu.header.spatialId == 2);
    CHECK(obu.payload.data[0] == 0xAB);
    // An OBU without its size extends to the end of its bytes.
    REQUIRE(av1ObuRead(reader, &obu) == PrStatus_Ok);
    CHECK(obu.header.type == Av1ObuType_Padding);
    CHECK(obu.payload.size == 1);
    CHECK(av1ObuRead(reader, &obu) == PrStatus_NotFound);

    // A size past the end is truncated, as is a size that ends early.
    const uint8_t past[] = {0x2A, 0x05, 0x00};
    Av1ObuReader truncated = {.bytes = view(past)};
    CHECK(av1ObuRead(truncated, &obu) == PrStatus_Truncated);
    const uint8_t unfinished[] = {0x2A, 0x85};
    Av1ObuReader early = {.bytes = view(unfinished)};
    CHECK(av1ObuRead(early, &obu) == PrStatus_Truncated);
    // The forbidden bit, a size of more than 8 bytes, and a size past 32 bits are invalid.
    const uint8_t forbidden[] = {0xAA, 0x00};
    Av1ObuReader one = {.bytes = view(forbidden)};
    CHECK(av1ObuRead(one, &obu) == PrStatus_InvalidData);
    const uint8_t nineBytes[] = {0x2A, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x00};
    Av1ObuReader two = {.bytes = view(nineBytes)};
    CHECK(av1ObuRead(two, &obu) == PrStatus_InvalidData);
    const uint8_t huge[] = {0x2A, 0x80, 0x80, 0x80, 0x80, 0x10};
    Av1ObuReader three = {.bytes = view(huge)};
    CHECK(av1ObuRead(three, &obu) == PrStatus_InvalidData);
}

TEST_CASE("an operating point drops the OBUs of the layers that it does not decode") {
    const Av1ObuHeader base = {.type = Av1ObuType_TileGroup, .hasExtension = true};
    const Av1ObuHeader enhancement = {
        .type = Av1ObuType_TileGroup,
        .hasExtension = true,
        .temporalId = 1,
        .spatialId = 1,
    };
    const Av1ObuHeader sequence = {.type = Av1ObuType_SequenceHeader, .hasExtension = true, .temporalId = 3};
    // Temporal layer 0 and spatial layer 0.
    const uint32_t idc = 0x101;
    CHECK(av1ObuInOperatingPoint(base, idc));
    CHECK_FALSE(av1ObuInOperatingPoint(enhancement, idc));
    CHECK(av1ObuInOperatingPoint(enhancement, 0x303));
    CHECK(av1ObuInOperatingPoint(sequence, idc));
    // An operating point of every layer decodes every OBU.
    CHECK(av1ObuInOperatingPoint(enhancement, 0));
}

TEST_CASE("a reduced still picture header gives its sequence's features") {
    Sequence s;
    s.level = 13;
    s.widthBits = 11;
    s.width = 1500;
    s.height = 33;
    s.use128 = true;
    s.superres = true;
    s.restoration = false;
    const PrAv1SequenceHeader header = readSequence(s);
    CHECK(header.reducedStillPictureHeader);
    CHECK(header.stillPicture);
    CHECK(header.operatingPointCount == 1);
    CHECK(header.operatingPoints[0].level == 13);
    CHECK(header.operatingPoints[0].idc == 0);
    CHECK(header.maxFrameWidth == 1500);
    CHECK(header.maxFrameHeight == 33);
    CHECK(header.use128x128Superblock);
    CHECK(header.enableSuperres);
    CHECK(header.enableCdef);
    CHECK_FALSE(header.enableRestoration);
    CHECK(header.forceScreenContentTools == kPrAv1SelectScreenContentTools);
    CHECK(header.forceIntegerMv == kPrAv1SelectIntegerMv);
    CHECK(header.orderHintBits == 0);
    CHECK(header.color.bitDepth == 8);
    CHECK(header.color.planeCount == 3);
    CHECK(header.color.subsamplingX == 1);
    CHECK(header.color.subsamplingY == 1);
    CHECK(header.color.primaries == Av1ColorPrimaries_Unspecified);
    CHECK(header.color.matrix == Av1MatrixCoefficients_Unspecified);
}

TEST_CASE("a full sequence header skips its timing and decoder model, and gives its operating points") {
    Sequence s;
    s.reduced = false;
    s.timing = true;
    s.operatingPointCount = 3;
    s.idcs[0] = 0x307;
    s.idcs[1] = 0x103;
    s.idcs[2] = 0x101;
    s.level = 9;
    s.frameIds = true;
    s.orderHint = true;
    s.screenContent = 1;
    const PrAv1SequenceHeader header = readSequence(s);
    CHECK_FALSE(header.stillPicture);
    CHECK(header.timingInfoPresent);
    CHECK(header.decoderModelInfoPresent);
    CHECK_FALSE(header.equalPictureInterval);
    CHECK(header.bufferRemovalTimeLength == 5);
    CHECK(header.framePresentationTimeLength == 7);
    REQUIRE(header.operatingPointCount == 3);
    CHECK(header.operatingPoints[0].idc == 0x307);
    CHECK(header.operatingPoints[1].idc == 0x103);
    CHECK(header.operatingPoints[1].tier == 1);
    CHECK(header.operatingPoints[2].level == 9);
    CHECK(header.operatingPoints[2].hasDecoderModel);
    CHECK(header.frameIdNumbersPresent);
    CHECK(header.deltaFrameIdLength == 7);
    CHECK(header.frameIdLength == 10);
    CHECK(header.enableOrderHint);
    CHECK(header.orderHintBits == 7);
    CHECK(header.forceScreenContentTools == 1);
    CHECK(header.forceIntegerMv == kPrAv1SelectIntegerMv);
}

TEST_CASE("a sequence header's color config follows its profile") {
    Sequence twelve;
    twelve.reduced = false;
    twelve.profile = 2;
    twelve.bitDepth = 12;
    twelve.subsamplingX = 0;
    twelve.subsamplingY = 0;
    twelve.description = true;
    twelve.primaries = 9;
    twelve.transfer = 16;
    twelve.matrix = 9;
    twelve.fullRange = true;
    twelve.separateUvDeltaQ = true;
    const PrAv1SequenceHeader deep = readSequence(twelve);
    CHECK(deep.color.bitDepth == 12);
    CHECK(deep.color.subsamplingX == 0);
    CHECK(deep.color.subsamplingY == 0);
    CHECK(deep.color.primaries == Av1ColorPrimaries_Bt2020);
    CHECK(deep.color.transfer == Av1TransferCharacteristics_Smpte2084);
    CHECK(deep.color.fullRange);
    CHECK(deep.color.separateUvDeltaQ);

    Sequence mono;
    mono.bitDepth = 10;
    mono.mono = true;
    mono.fullRange = true;
    const PrAv1SequenceHeader gray = readSequence(mono);
    CHECK(gray.color.monochrome);
    CHECK(gray.color.planeCount == 1);
    CHECK(gray.color.bitDepth == 10);
    CHECK(gray.color.fullRange);

    // sRGB with identity coefficients is 4:4:4 at full range, and reads neither.
    Sequence srgb;
    srgb.profile = 1;
    srgb.subsamplingX = 0;
    srgb.subsamplingY = 0;
    srgb.description = true;
    srgb.primaries = 1;
    srgb.transfer = 13;
    srgb.matrix = 0;
    const PrAv1SequenceHeader rgb = readSequence(srgb);
    CHECK(rgb.color.fullRange);
    CHECK(rgb.color.subsamplingX == 0);
    CHECK(rgb.color.matrix == Av1MatrixCoefficients_Identity);

    Sequence vertical;
    vertical.chromaSamplePosition = 1;
    CHECK(readSequence(vertical).color.chromaSamplePosition == Av1ChromaSamplePosition_Vertical);
}

TEST_CASE("a sequence header that breaks the specification is refused") {
    PrAv1SequenceHeader header = {};
    Sequence profile;
    profile.profile = 3;
    CHECK(av1SequenceHeaderRead(view(sequenceHeader(profile)), &header) == PrStatus_InvalidData);
    // Identity coefficients with subsampled chroma.
    Sequence identity;
    identity.description = true;
    identity.matrix = 0;
    CHECK(av1SequenceHeaderRead(view(sequenceHeader(identity)), &header) == PrStatus_InvalidData);
    // Two operating points of the same layers.
    Sequence twice;
    twice.reduced = false;
    twice.operatingPointCount = 2;
    twice.idcs[0] = 0x101;
    twice.idcs[1] = 0x101;
    CHECK(av1SequenceHeaderRead(view(sequenceHeader(twice)), &header) == PrStatus_InvalidData);
    // A reduced header of a sequence that is not a still picture.
    Bytes reduced = sequenceHeader(Sequence{});
    reduced[0] = uint8_t(reduced[0] & ~0x10);
    CHECK(av1SequenceHeaderRead(view(reduced), &header) == PrStatus_InvalidData);
    // A header without its trailing bits, or that ends early.
    Bytes cut = sequenceHeader(Sequence{});
    cut[cut.count() - 1] = 0;
    CHECK(av1SequenceHeaderRead(view(cut), &header) == PrStatus_InvalidData);
    CHECK(av1SequenceHeaderRead(PrByteView{cut.data(), 3}, &header) == PrStatus_InvalidData);
}

TEST_CASE("a symbol adapts its CDF toward it, faster for the CDF's first symbols") {
    // A literal of 15 ones decodes a symbol of a fresh CDF of two values as 0, and adapts it at the rate of 1/16.
    SymbolWriter w;
    uint16_t written[3] = {1u << 14, 1u << 15, 0};
    w.symbol(0, written, 2);
    const Bytes data = w.finish();
    uint16_t cdf[3] = {1u << 14, 1u << 15, 0};
    Av1SymbolDecoder decoder = av1SymbolDecoderCreate(view(data), false);
    CHECK(av1SymbolRead(decoder, cdf) == 0);
    CHECK(cdf[0] == (1u << 14) + (1u << 10));
    CHECK(cdf[1] == 1u << 15);
    CHECK(cdf[2] == 1);
    CHECK(av1SymbolDecoderExit(decoder));
    // A CDF that has coded 32 symbols adapts at its slowest rate, and its count stays at 32.
    uint16_t slow[3] = {1u << 14, 1u << 15, 32};
    adaptCdf(slow, 2, 1);
    CHECK(slow[0] == (1u << 14) - (1u << 8));
    CHECK(slow[2] == 32);
}

TEST_CASE("the symbol decoder reads the symbols, bits and literals that the encoder writes") {
    // A run of symbols of every alphabet size, from CDFs of random shapes, with bits and literals between them.
    struct Symbol {
        uint32_t count;
        uint32_t value;
        uint16_t cdf[17];
    };
    uint32_t seed = 12345;
    const auto next = [&seed](uint32_t bound) {
        seed = seed * 1664525u + 1013904223u;
        return (seed >> 8) % bound;
    };
    for (uint32_t round = 0; round < 8; ++round) {
        const bool adapt = round % 2 == 0;
        Array<Symbol> symbols;
        for (uint32_t i = 0; i < 300; ++i) {
            Symbol symbol = {};
            symbol.count = 2 + next(15);
            uint32_t at = 0;
            for (uint32_t k = 0; k + 1 < symbol.count; ++k) {
                at += next((32768 - at) / 2 + 1);
                symbol.cdf[k] = uint16_t(at);
            }
            symbol.cdf[symbol.count - 1] = 1u << 15;
            symbol.value = next(symbol.count);
            symbols.push(symbol);
        }
        // Every symbol shares one CDF of its alphabet size, so that each adapts the CDF that the next reads.
        uint16_t written[17][17] = {};
        uint16_t read[17][17] = {};
        for (const Symbol& symbol : symbols) {
            if (written[symbol.count][symbol.count - 1] == 0) {
                prMemCopy(written[symbol.count], symbol.cdf, sizeof(symbol.cdf));
                prMemCopy(read[symbol.count], symbol.cdf, sizeof(symbol.cdf));
            }
        }
        SymbolWriter w;
        for (uint32_t i = 0; i < symbols.count(); ++i) {
            const Symbol& symbol = symbols[i];
            w.symbol(symbol.value, written[symbol.count], symbol.count, adapt);
            w.boolean((i & 1) != 0);
            w.literal(i, 9);
        }
        const Bytes data = w.finish();
        Av1SymbolDecoder decoder = av1SymbolDecoderCreate(view(data), !adapt);
        bool same = true;
        for (uint32_t i = 0; i < symbols.count(); ++i) {
            const Symbol& symbol = symbols[i];
            same &= av1SymbolRead(decoder, read[symbol.count], symbol.count) == symbol.value;
            same &= av1SymbolReadBool(decoder) == ((i & 1) != 0);
            same &= av1SymbolReadLiteral(decoder, 9) == i;
        }
        CHECK(same);
        CHECK(prMemEquals(read, written, sizeof(read)));
        CHECK(av1SymbolDecoderExit(decoder));
        CHECK_FALSE(av1SymbolDecoderIsPastEnd(decoder));
    }
}

TEST_CASE("NS(n) codes its smaller values in one bit fewer") {
    SymbolWriter w;
    // Of 5 values, 0 to 2 take two bits and 3 and 4 take three.
    for (uint32_t value = 0; value < 5; ++value) {
        if (value < 3) {
            w.literal(value, 2);
        } else {
            w.literal(3, 2);
            w.literal(value - 3, 1);
        }
    }
    w.literal(0, 0);
    const Bytes data = w.finish();
    Av1SymbolDecoder decoder = av1SymbolDecoderCreate(view(data), false);
    for (uint32_t value = 0; value < 5; ++value)
        CHECK(av1SymbolReadNonSymmetric(decoder, 5) == value);
    CHECK(av1SymbolDecoderExit(decoder));
}

TEST_CASE("the symbols end at a one bit and zeros to the end of the data, or the data breaks the specification") {
    SymbolWriter w;
    w.literal(0x5A5A, 16);
    const Bytes data = w.finish();
    const auto exits = [](const Bytes& bytes) {
        Av1SymbolDecoder decoder = av1SymbolDecoderCreate(view(bytes), false);
        const bool same = av1SymbolReadLiteral(decoder, 16) == 0x5A5A;
        return same && av1SymbolDecoderExit(decoder);
    };
    CHECK(exits(data));
    // Zeros may pad the data past the trailing bit, and no other bits may.
    Bytes padded = data;
    padded.push(0);
    padded.push(0);
    CHECK(exits(padded));
    padded.push(0x80);
    CHECK_FALSE(exits(padded));
    // Without its trailing one bit, the data breaks the specification.
    Bytes cleared = data;
    cleared[cleared.count() - 1] = 0;
    CHECK_FALSE(exits(cleared));
    // A literal of 32 bits needs more bits than a byte and the padding past it hold.
    Bytes cut;
    cut.push(0x5A);
    Av1SymbolDecoder decoder = av1SymbolDecoderCreate(view(cut), false);
    av1SymbolReadLiteral(decoder, 32);
    CHECK(av1SymbolDecoderIsPastEnd(decoder));
    CHECK_FALSE(av1SymbolDecoderExit(decoder));
}

TEST_CASE("a key frame's header gives its size, quantizers and filters") {
    Sequence s;
    s.reduced = false;
    s.separateUvDeltaQ = true;
    s.widthBits = 10;
    s.width = 1000;
    s.heightBits = 10;
    s.height = 700;
    Frame f;
    f.sizeOverride = true;
    f.width = 300;
    f.height = 200;
    f.renderWidth = 600;
    f.renderHeight = 400;
    f.baseQIdx = 80;
    f.deltaQYDc = -3;
    f.deltaQUDc = 2;
    f.deltaQUAc = -1;
    f.diffUv = true;
    f.deltaQVDc = 5;
    f.deltaQVAc = 6;
    f.qm = true;
    f.qmY = 4;
    f.qmU = 5;
    f.qmV = 6;
    f.deltaQ = true;
    f.qRes = 2;
    f.deltaLf = true;
    f.lfRes = 1;
    f.lfMulti = true;
    f.lfDeltaUpdate = true;
    f.lrTypes[0] = 1;
    f.lrTypes[2] = 3;
    f.lrShift = 1;
    f.lrExtraShift = 1;
    f.lrUvShift = 1;
    f.reducedTxSet = true;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK(header.frameType == PrAv1FrameType_Key);
    CHECK(header.showFrame);
    CHECK(header.errorResilientMode);
    CHECK(header.refreshFrameFlags == 0xFF);
    CHECK(header.primaryRefFrame == kPrAv1PrimaryRefNone);
    CHECK(header.frameWidth == 300);
    CHECK(header.upscaledWidth == 300);
    CHECK(header.frameHeight == 200);
    CHECK(header.renderWidth == 600);
    CHECK(header.renderHeight == 400);
    CHECK(header.miCols == 76);
    CHECK(header.miRows == 50);
    CHECK(header.tileInfo.cols == 1);
    CHECK(header.tileInfo.rows == 1);
    CHECK(header.tileInfo.miColStarts[1] == 76);
    CHECK(header.quantization.baseQIdx == 80);
    CHECK(header.quantization.deltaQYDc == -3);
    CHECK(header.quantization.deltaQUAc == -1);
    CHECK(header.quantization.deltaQVDc == 5);
    CHECK(header.quantization.deltaQVAc == 6);
    CHECK(header.quantization.qmV == 6);
    Av1Segments segments = {};
    av1SegmentsDerive(readSequence(s), header, &segments);
    CHECK(segments.qmLevels[0][3] == 4);
    CHECK(segments.qmLevels[2][0] == 6);
    CHECK(header.delta.qPresent);
    CHECK(header.delta.qRes == 2);
    CHECK(header.delta.lfPresent);
    CHECK(header.delta.lfRes == 1);
    CHECK(header.delta.lfMulti);
    CHECK_FALSE(header.codedLossless);
    CHECK(header.loopFilter.levels[0] == 10);
    CHECK(header.loopFilter.levels[3] == 4);
    CHECK(header.loopFilter.sharpness == 2);
    CHECK(header.loopFilter.refDeltas[PrAv1RefFrame_Intra] == 1);
    CHECK(header.loopFilter.refDeltas[PrAv1RefFrame_Last2] == -5);
    CHECK(header.loopFilter.refDeltas[PrAv1RefFrame_Golden] == -1);
    CHECK(header.loopFilter.modeDeltas[0] == 3);
    CHECK(header.cdef.damping == 5);
    CHECK(header.cdef.bits == 1);
    CHECK(header.cdef.yPrimaryStrengths[0] == 7);
    CHECK(header.cdef.ySecondaryStrengths[0] == 4);
    CHECK(header.cdef.uvSecondaryStrengths[0] == 2);
    CHECK(header.cdef.ySecondaryStrengths[1] == 1);
    CHECK(header.restoration.usesLr);
    CHECK(header.restoration.types[0] == PrAv1RestorationType_Switchable);
    CHECK(header.restoration.types[1] == PrAv1RestorationType_None);
    CHECK(header.restoration.types[2] == PrAv1RestorationType_Sgrproj);
    CHECK(header.restoration.unitSizes[0] == 256);
    CHECK(header.restoration.unitSizes[2] == 128);
    CHECK(header.txMode == PrAv1TxMode_Select);
    CHECK(header.reducedTxSet);
    // The quantizers of the frame's base index (AV1 7.12.2).
    CHECK(segments.dequantizers[0].dc[0] == av1DcQ(8, 77));
    CHECK(segments.dequantizers[0].ac[0] == kAv1AcQlookup[0][80]);
    CHECK(segments.dequantizers[0].ac[2] == kAv1AcQlookup[0][86]);
}

TEST_CASE("superres codes a frame narrower than its upscaled width") {
    Sequence s;
    s.superres = true;
    s.widthBits = 10;
    s.width = 1000;
    Frame f;
    f.superresDenom = 16;
    f.screenContent = true;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK(header.useSuperres);
    CHECK(header.superresDenom == 16);
    CHECK(header.upscaledWidth == 1000);
    CHECK(header.frameWidth == 500);
    CHECK(header.renderWidth == 1000);
    CHECK(header.miCols == 126);
    // Intra block copy needs a frame that superres does not scale.
    CHECK_FALSE(header.allowIntrabc);
    f.superresDenom = 0;
    f.intrabc = true;
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK(header.allowIntrabc);
    CHECK(header.loopFilter.levels[0] == 0);
    CHECK(header.cdef.bits == 0);
    CHECK_FALSE(header.restoration.usesLr);
    // The coded width is at least 16 samples. A frame of 24 samples is coded at 16, and one of 12 is coded whole, and
    // so decodes without superres, which lets it use intra block copy.
    s.width = 24;
    f.superresDenom = 16;
    f.intrabc = false;
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK(header.useSuperres);
    CHECK(header.frameWidth == 16);
    CHECK(header.upscaledWidth == 24);
    s.width = 12;
    f.intrabc = true;
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK_FALSE(header.useSuperres);
    CHECK(header.superresDenom == 8);
    CHECK(header.frameWidth == 12);
    CHECK(header.upscaledWidth == 12);
    CHECK(header.allowIntrabc);
}

TEST_CASE("tile info divides the frame uniformly or by the sizes that it gives") {
    Sequence s;
    s.widthBits = 12;
    s.width = 2000;
    s.heightBits = 12;
    s.height = 1000;
    Frame uniform;
    uniform.colIncrements = 2;
    uniform.rowIncrements = 1;
    uniform.contextUpdateTileId = 5;
    uniform.tileSizeBytes = 2;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, uniform, &header) == PrStatus_Ok);
    // 32 superblocks across in 4 columns of 8, and 16 down in 2 rows of 8.
    const PrAv1TileInfo& tiles = header.tileInfo;
    CHECK(tiles.cols == 4);
    CHECK(tiles.colsLog2 == 2);
    CHECK(tiles.rows == 2);
    CHECK(tiles.miColStarts[1] == 128);
    CHECK(tiles.miColStarts[4] == 500);
    CHECK(tiles.miRowStarts[1] == 128);
    CHECK(tiles.miRowStarts[2] == 250);
    CHECK(tiles.contextUpdateTileId == 5);
    CHECK(tiles.tileSizeBytes == 2);

    Frame sized;
    sized.uniform = false;
    sized.widthCount = 3;
    sized.widthsSb[0] = 10;
    sized.widthsSb[1] = 20;
    sized.widthsSb[2] = 2;
    sized.heightCount = 2;
    sized.heightsSb[0] = 15;
    sized.heightsSb[1] = 1;
    REQUIRE(readFrame(s, sized, &header) == PrStatus_Ok);
    CHECK(header.tileInfo.cols == 3);
    CHECK(header.tileInfo.colsLog2 == 2);
    CHECK(header.tileInfo.miColStarts[1] == 160);
    CHECK(header.tileInfo.miColStarts[2] == 480);
    CHECK(header.tileInfo.miColStarts[3] == 500);
    CHECK(header.tileInfo.rows == 2);
    CHECK(header.tileInfo.miRowStarts[1] == 240);

    // The tile that updates the CDFs is one of the frame's 6.
    sized.contextUpdateTileId = 5;
    CHECK(readFrame(s, sized, &header) == PrStatus_Ok);
    sized.contextUpdateTileId = 6;
    CHECK(readFrame(s, sized, &header) == PrStatus_InvalidData);
}

TEST_CASE("segmentation gives each segment its features, quantizers and losslessness") {
    Sequence s;
    Frame f;
    f.baseQIdx = 20;
    f.segmentation = true;
    // Segment 1 lowers its index to zero, and so is lossless. Segment 2 raises it and skips.
    f.featureMasks[1] = 1;
    f.featureData[1][0] = -20;
    f.featureMasks[2] = 1 | (1 << kAv1SegLvlSkip) | (1 << 1);
    f.featureData[2][0] = 30;
    f.featureData[2][1] = -64;
    f.qm = true;
    f.qmY = 3;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK(header.segmentation.enabled);
    CHECK(header.segmentation.updateMap);
    CHECK(header.segmentation.updateData);
    CHECK_FALSE(header.segmentation.temporalUpdate);
    CHECK(header.segmentation.segIdPreSkip);
    CHECK(header.segmentation.lastActiveSegId == 2);
    CHECK(av1SegmentFeatureActive(header, 2, kAv1SegLvlSkip));
    CHECK_FALSE(av1SegmentFeatureActive(header, 1, kAv1SegLvlSkip));
    // A feature's value is clipped to its range.
    CHECK(header.segmentation.featureData[2][1] == -63);
    Av1Segments segments = {};
    av1SegmentsDerive(readSequence(s), header, &segments);
    CHECK(segments.lossless[1]);
    CHECK_FALSE(segments.lossless[0]);
    CHECK_FALSE(header.codedLossless);
    CHECK(segments.qmLevels[0][1] == 15);
    CHECK(segments.qmLevels[0][2] == 3);
    CHECK(av1QIndex(header, 2, 20, true) == 50);
    CHECK(av1QIndex(header, 0, 20, true) == 20);
    CHECK(segments.dequantizers[1].ac[0] == kAv1AcQlookup[0][0]);
    CHECK(segments.dequantizers[2].ac[0] == kAv1AcQlookup[0][50]);

    // A frame whose every segment is lossless codes only 4x4 transforms, and filters nothing.
    Frame lossless;
    lossless.baseQIdx = 0;
    REQUIRE(readFrame(s, lossless, &header) == PrStatus_Ok);
    CHECK(header.codedLossless);
    CHECK(header.allLossless);
    CHECK(header.txMode == PrAv1TxMode_Only4x4);
    CHECK(header.loopFilter.levels[0] == 0);
    CHECK_FALSE(header.delta.qPresent);
}

TEST_CASE("a block's quantizer index follows its superblock's when the frame lets it change") {
    Sequence s;
    Frame f;
    f.deltaQ = true;
    f.segmentation = true;
    f.featureMasks[3] = 1;
    f.featureData[3][0] = 10;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK(av1QIndex(header, 0, 60, false) == 60);
    CHECK(av1QIndex(header, 0, 60, true) == 100);
    CHECK(av1QIndex(header, 3, 250, false) == 255);
    CHECK(av1Dequantizer(header, 10, 0, 60).dc[0] == kAv1DcQlookup[1][60]);
    CHECK(av1DcQ(12, 300) == kAv1DcQlookup[2][255]);
    CHECK(av1AcQ(8, -4) == kAv1AcQlookup[0][0]);
}

TEST_CASE("film grain params are read, and checked against the specification's bounds") {
    Sequence s;
    s.reduced = false;
    s.filmGrain = true;
    Frame f;
    f.grain = true;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    const PrAv1FilmGrain& grain = header.filmGrain;
    CHECK(grain.applyGrain);
    CHECK(grain.grainSeed == 1234);
    CHECK(grain.yPointCount == 2);
    CHECK(grain.yPointValues[1] == 255);
    CHECK(grain.yPointScalings[1] == 40);
    CHECK(grain.cbPointCount == 1);
    CHECK(grain.crPointValues[0] == 64);
    CHECK(grain.grainScalingMinus8 == 1);
    CHECK(grain.arCoeffLag == 1);
    CHECK(grain.arCoeffsY[3] == 3);
    CHECK(grain.arCoeffsCb[4] == -8);
    CHECK(grain.arCoeffsCr[0] == 2);
    CHECK(grain.arCoeffShiftMinus6 == 2);
    CHECK(grain.grainScaleShift == 1);
    CHECK(grain.cbOffset == 300);
    CHECK(grain.crMult == 210);
    CHECK(grain.crOffset == 310);
    CHECK(grain.overlap);
    CHECK_FALSE(grain.clipToRestrictedRange);

    // A frame that neither shows nor can be shown has no grain.
    f.show = false;
    f.refresh = 1;
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    CHECK_FALSE(header.filmGrain.applyGrain);

    // Luma points out of order are refused: a header written without grain, then grain whose second point is lower.
    Sequence plain = s;
    plain.filmGrain = false;
    Bits b;
    frameHeader(b, plain, Frame{});
    b.flag(true);
    b.put(1234, 16);
    b.put(2, 4);
    b.put(100, 8);
    b.put(20, 8);
    b.put(50, 8);
    b.put(40, 8);
    b.put(0, 64);
    Av1BitReader reader = av1BitReaderCreate(view(b.bytes));
    Av1References references = {};
    CHECK(av1FrameHeaderRead(reader, readSequence(s), Av1ObuHeader{}, references, &header) == PrStatus_InvalidData);
}

TEST_CASE("an intra-only frame refreshes some references, and frames of slots that hold no frame do not read") {
    Sequence s;
    s.reduced = false;
    Frame intraOnly;
    intraOnly.type = PrAv1FrameType_IntraOnly;
    intraOnly.refresh = 0x0F;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, intraOnly, &header) == PrStatus_Ok);
    CHECK(header.frameType == PrAv1FrameType_IntraOnly);
    CHECK(header.refreshFrameFlags == 0x0F);
    CHECK(header.showableFrame);
    intraOnly.refresh = 0xFF;
    CHECK(readFrame(s, intraOnly, &header) == PrStatus_InvalidData);

    // An inter frame, and a frame that shows an existing one, name slots that no frame was decoded into.
    const PrAv1SequenceHeader sequence = readSequence(s);
    Av1References references = {};
    const uint8_t inter[] = {0x30, 0, 0, 0, 0, 0, 0, 0};    // show_existing_frame 0, frame_type INTER_FRAME
    Av1BitReader reader = av1BitReaderCreate(view(inter));
    CHECK(av1FrameHeaderRead(reader, sequence, Av1ObuHeader{}, references, &header) == PrStatus_InvalidState);
    const uint8_t existing[] = {0x80};       // show_existing_frame 1
    Av1BitReader shown = av1BitReaderCreate(view(existing));
    CHECK(av1FrameHeaderRead(shown, sequence, Av1ObuHeader{}, references, &header) == PrStatus_InvalidState);
}

TEST_CASE("tile groups locate each tile's data") {
    Sequence s;
    s.widthBits = 10;
    s.width = 512;
    s.heightBits = 10;
    s.height = 256;
    Frame f;
    f.colIncrements = 1;
    f.rowIncrements = 1;
    f.tileSizeBytes = 1;
    PrAv1FrameHeader header = {};
    REQUIRE(readFrame(s, f, &header) == PrStatus_Ok);
    REQUIRE(header.tileInfo.cols * header.tileInfo.rows == 4);
    PrAv1Tile tiles[4] = {};
    // Tiles 0 and 1, then tiles 2 and 3.
    Bits first;
    first.flag(true);
    first.put(0, 2);
    first.put(1, 2);
    first.align();
    putTiles(first, 0, 1, 1);
    uint32_t next = 0;
    REQUIRE(av1TileGroupRead(view(first.bytes), header.tileInfo, false, &next, tiles) == PrStatus_Ok);
    CHECK(next == 2);
    CHECK(tiles[0].data.size == 1);
    CHECK(tiles[1].data.size == 2);
    CHECK(tiles[1].data.data[0] == 1);
    CHECK(tiles[1].miColStart == 64);
    CHECK(tiles[1].miColEnd == 128);
    CHECK(tiles[1].miRowEnd == 32);
    Bits second;
    second.flag(true);
    second.put(2, 2);
    second.put(3, 2);
    second.align();
    putTiles(second, 2, 3, 1);
    // The group must start where the one before it ended, and a frame OBU's group holds every tile.
    uint32_t wrong = 0;
    CHECK(av1TileGroupRead(view(second.bytes), header.tileInfo, false, &wrong, tiles) == PrStatus_InvalidData);
    CHECK(av1TileGroupRead(view(second.bytes), header.tileInfo, true, &next, tiles) == PrStatus_InvalidData);
    REQUIRE(av1TileGroupRead(view(second.bytes), header.tileInfo, false, &next, tiles) == PrStatus_Ok);
    CHECK(next == 4);
    CHECK(tiles[3].data.size == 4);
    CHECK(tiles[3].miRowStart == 32);
    CHECK(tiles[3].miRowEnd == 64);

    // A tile's size past the group's data is refused, as is an empty last tile.
    Bits past;
    past.flag(false);
    past.align();
    past.put(200, 8);
    past.put(0, 16);
    uint32_t start = 0;
    CHECK(av1TileGroupRead(view(past.bytes), header.tileInfo, true, &start, tiles) == PrStatus_InvalidData);
    Bits empty;
    empty.flag(false);
    empty.align();
    putTiles(empty, 0, 2, 1);
    start = 0;
    CHECK(av1TileGroupRead(view(empty.bytes), header.tileInfo, true, &start, tiles) == PrStatus_InvalidData);
}

TEST_CASE("a temporal unit's frame is parsed whole, from a frame OBU or a frame header and its tile groups") {
    Sequence s;
    s.widthBits = 10;
    s.width = 512;
    s.heightBits = 10;
    s.height = 256;
    Frame f;
    f.colIncrements = 1;
    f.rowIncrements = 1;
    f.tileSizeBytes = 2;
    const Array<Bytes> tiles = skipTiles(s, f);
    TestDecoder one;
    const Bytes unit = temporalUnit(s, f);
    CHECK(one.decode(view(unit)) == PrStatus_Ok);
    REQUIRE(one.decoder.walk.tiles.count == 4);
    CHECK(one.decoder.walk.tiles.data[2].data.size == tiles[2].count());
    CHECK(one.decoder.state.miCols == 128);
    CHECK(one.decoder.current.planes[0].width == 512);
    CHECK(one.decoder.current.planes[1].height == 128);

    // The same frame as a frame header OBU, with a redundant copy, and two tile groups.
    Bits header;
    frameHeader(header, s, f);
    header.trailing();
    Bits first;
    first.flag(true);
    first.put(0, 2);
    first.put(2, 2);
    first.align();
    putTileData(first, tiles, 0, 2, 2);
    Bits second;
    second.flag(true);
    second.put(3, 2);
    second.put(3, 2);
    second.align();
    putTileData(second, tiles, 3, 3, 2);
    const Bytes parts[] = {
        obu(Av1ObuType_SequenceHeader, sequenceHeader(s)), obu(Av1ObuType_FrameHeader,
            header.bytes), obu(Av1ObuType_TileGroup, first.bytes), obu(Av1ObuType_RedundantFrameHeader, header.bytes),
        obu(Av1ObuType_TileGroup, second.bytes),
    };
    TestDecoder groups;
    const Bytes all = cat(parts);
    CHECK(groups.decode(view(all)) == PrStatus_Ok);
    REQUIRE(groups.decoder.walk.tiles.count == 4);
    CHECK(groups.decoder.walk.tiles.data[3].data.size == tiles[3].count());
    CHECK(groups.decoder.walk.tiles.data[3].data.data[0] == tiles[3][0]);

    // A unit that ends before its last tile group is truncated, and one with no frame is invalid.
    const Bytes partial[] = {parts[0], parts[1], parts[2]};
    CHECK(groups.decode(view(cat(partial))) == PrStatus_Truncated);
    CHECK(groups.decode(view(parts[0])) == PrStatus_InvalidData);
    // A tile group needs its frame header, and a frame header needs its sequence header.
    const Bytes orphan[] = {parts[0], parts[2]};
    CHECK(groups.decode(view(cat(orphan))) == PrStatus_InvalidData);
    const Bytes headless[] = {parts[1], parts[2], parts[4]};
    CHECK(groups.decode(view(cat(headless))) == PrStatus_InvalidData);
    // A frame header may not repeat as a frame header.
    const Bytes repeated[] = {parts[0], parts[1], parts[1]};
    CHECK(groups.decode(view(cat(repeated))) == PrStatus_InvalidData);
}

TEST_CASE("a tile whose symbols end with its data decodes, and others are refused") {
    Sequence s;
    s.widthBits = 10;
    s.width = 512;
    s.heightBits = 10;
    s.height = 256;
    Frame f;
    const Array<Bytes> tiles = skipTiles(s, f);
    REQUIRE(tiles.count() == 1);
    TestDecoder decoder;
    CHECK(decoder.decode(view(temporalUnit(s, f, &tiles))) == PrStatus_Ok);
    const Av1FrameState& state = decoder.decoder.state;
    const Av1ModeInfo& last = state.modeInfo[size_t(state.miRows - 1) * state.miCols + state.miCols - 1];
    CHECK(last.blockSize == Av1BlockSize_64x64);
    CHECK(last.skip);
    CHECK(last.txSize == Av1TxSize_64x64);
    CHECK(state.loopFilterTxExtents[1][0] == av1LoopFilterTxExtents(Av1TxSize_32x32));
    // A one bit past the trailing bit's zeros breaks the specification.
    Array<Bytes> padded = tiles;
    padded[0].push(0);
    padded[0].push(0);
    CHECK(decoder.decode(view(temporalUnit(s, f, &padded))) == PrStatus_Ok);
    padded[0].push(1);
    CHECK(decoder.decode(view(temporalUnit(s, f, &padded))) == PrStatus_InvalidData);
    // Data that ends before the tile's symbols do is truncated.
    Array<Bytes> cut;
    cut.push(Bytes());
    cut[0].push(0);
    CHECK(decoder.decode(view(temporalUnit(s, f, &cut))) == PrStatus_Truncated);
}

TEST_CASE("the sequence header may come from the container's configuration OBUs") {
    Sequence s;
    Frame f;
    const Bytes config = obu(Av1ObuType_SequenceHeader, sequenceHeader(s));
    const Bytes frame = obu(Av1ObuType_Frame, framePayload(s, f));
    TestDecoder decoder;
    CHECK(decoder.decode(view(frame), view(config)) == PrStatus_Ok);
    CHECK(decoder.decoder.walk.header.frameWidth == 64);
    // Configuration OBUs hold no frames.
    CHECK(decoder.decode(view(frame), view(frame)) == PrStatus_InvalidData);
    // A temporal delimiter before the sequence header carries nothing, and is taken.
    const Bytes delimited[] = {obu(Av1ObuType_TemporalDelimiter, Bytes()), config};
    CHECK(decoder.decode(view(frame), view(cat(delimited))) == PrStatus_Ok);
}

TEST_CASE("an operating point selects the layers that the decode reads") {
    Sequence s;
    s.reduced = false;
    s.operatingPointCount = 2;
    s.idcs[0] = 0x103;
    s.idcs[1] = 0x101;
    Frame f;
    // A frame of temporal layer 1, which only operating point 0 decodes, then a broken frame header of the same layer.
    const Bytes parts[] = {
        obu(Av1ObuType_SequenceHeader, sequenceHeader(s)), obu(Av1ObuType_Frame,
            framePayload(s, f), 1), obu(Av1ObuType_FrameHeader, Bytes(), 1),
    };
    const Bytes unit = cat(parts);
    TestDecoder decoder;
    CHECK(decoder.decode(view(unit), {}, 0) == PrStatus_Ok);
    CHECK(decoder.decoder.walk.operatingPointIdc == 0x103);
    // Operating point 1 drops both, and so has no frame.
    CHECK(decoder.decode(view(unit), {}, 1) == PrStatus_InvalidData);
    CHECK(decoder.decoder.walk.operatingPointIdc == 0x101);
    CHECK(decoder.decode(view(unit), {}, 2) == PrStatus_InvalidData);
}

TEST_CASE("a frame past the limits is refused") {
    Sequence s;
    s.widthBits = 12;
    s.width = 4032;
    s.heightBits = 12;
    s.height = 3000;
    Frame f;
    const Bytes unit = temporalUnit(s, f);
    PrAv1Limits limits = prAv1LimitsDefault();
    limits.pixels = 4032 * 2999;
    PrAv1Decoder* decoder = prAv1DecoderCreate(&limits);
    PrAv1Picture picture = {};
    CHECK(prAv1DecoderDecode(decoder, {}, view(unit), 0, &picture) == PrStatus_Limit);
    prAv1DecoderDestroy(decoder);
    limits.pixels = 4032 * 3000;
    limits.workingBytes = 4032 * 3000;
    decoder = prAv1DecoderCreate(&limits);
    CHECK(prAv1DecoderDecode(decoder, {}, view(unit), 0, &picture) == PrStatus_Limit);
    prAv1DecoderDestroy(decoder);
    decoder = prAv1DecoderCreate(nullptr);
    CHECK(prAv1DecoderDecode(decoder, {}, view(unit), 0, &picture) == PrStatus_Ok);
    prAv1DecoderDestroy(decoder);
}

TEST_CASE("aomenc's still picture parses to its frame") {
    TestDecoder decoder;
    CHECK(decoder.decode(view(kStillObus)) == PrStatus_Ok);
    const PrAv1SequenceHeader& sequence = decoder.decoder.walk.sequence;
    CHECK(sequence.reducedStillPictureHeader);
    CHECK(sequence.color.bitDepth == 8);
    CHECK(sequence.maxFrameWidth == 64);
    CHECK(sequence.maxFrameHeight == 48);
    const PrAv1FrameHeader& header = decoder.decoder.walk.header;
    CHECK(header.frameType == PrAv1FrameType_Key);
    CHECK(header.frameWidth == 64);
    CHECK(header.frameHeight == 48);
    CHECK(header.renderWidth == 64);
    CHECK(header.quantization.baseQIdx > 0);
    REQUIRE(decoder.decoder.walk.tiles.count == 1);
    CHECK(decoder.decoder.walk.tiles.data[0].data.size > 0);
    CHECK(decoder.decoder.walk.tiles.data[0].miColEnd == 16);
    CHECK(decoder.decoder.walk.tiles.data[0].miRowEnd == 12);
}

TEST_CASE("aomenc's tiled frame with film grain parses to its tiles and its grain") {
    TestDecoder decoder;
    CHECK(decoder.decode(view(kTiledGrainObus)) == PrStatus_Ok);
    const PrAv1SequenceHeader& sequence = decoder.decoder.walk.sequence;
    CHECK_FALSE(sequence.reducedStillPictureHeader);
    CHECK(sequence.color.bitDepth == 10);
    CHECK(sequence.filmGrainParamsPresent);
    const PrAv1FrameHeader& header = decoder.decoder.walk.header;
    CHECK(header.frameWidth == 160);
    CHECK(header.frameHeight == 136);
    CHECK(header.tileInfo.cols == 2);
    CHECK(header.tileInfo.rows == 2);
    CHECK(header.filmGrain.applyGrain);
    REQUIRE(decoder.decoder.walk.tiles.count == 4);
    for (uint32_t i = 0; i < 4; ++i)
        CHECK(decoder.decoder.walk.tiles.data[i].data.size > 0);
    CHECK(decoder.decoder.walk.tiles.data[3].miColStart == 32);
    CHECK(decoder.decoder.walk.tiles.data[3].miRowEnd == 34);
}

TEST_CASE("aomenc's tiled frame with film grain decodes to dav1d's picture") {
    // The frame restores its planes with Wiener and self-guided filters, and applies grain to each plane.
    const PictureCrcs expected = {.extent = {160, 136}, .crcs = {0x317A59DAu, 0x6BFFD714u, 0x9071A755u}};
    checkPicture(view(kTiledGrainObus), expected);
}

TEST_CASE("aomenc's superres frame decodes to dav1d's picture") {
    TestDecoder decoder;
    REQUIRE(decoder.decode(view(kSuperresObus)) == PrStatus_Ok);
    const PrAv1FrameHeader& header = decoder.decoder.walk.header;
    // The frame is coded at half its width, and restored after upscaling in stripes whose boundaries read the upscaled
    // rows of the frame before CDEF.
    CHECK(header.useSuperres);
    CHECK(header.frameWidth == 48);
    CHECK(header.upscaledWidth == 96);
    CHECK(header.frameHeight > 64);
    CHECK(av1CdefIsOn(header, decoder.decoder.walk.sequence.color.planeCount));
    CHECK(header.restoration.usesLr);
    CHECK(decoder.decoder.output == &decoder.decoder.upscaled);
    const PictureCrcs expected = {.extent = {96, 80}, .crcs = {0x883544D5u, 0x726C4C08u, 0x7FF1128Du}};
    checkPicture(view(kSuperresObus), expected);
}

TEST_CASE("a decoder holds the storage of the picture that it decodes, within its sequence's working bytes") {
    // The tiled frame restores and applies grain, and the superres frame upscales: each holds stores that the other
    // does not, at other sizes.
    const PrByteView units[] = {view(kTiledGrainObus), view(kSuperresObus), view(kStillObus), view(kTiledGrainObus)};
    TestDecoder decoder;
    for (PrByteView unit : units) {
        PrAv1SequenceHeader sequence = {};
        REQUIRE(prAv1SequenceHeaderRead({}, unit, &sequence) == PrStatus_Ok);
        REQUIRE(decoder.decode(unit) == PrStatus_Ok);
        CHECK(sizeof(Av1Decoder) + decoder.decoder.budget.used <= prAv1DecoderWorkingBytes(&sequence));
    }
    // A decoder whose limit is the largest of the sequences' working bytes decodes each of them, in any order.
    PrAv1Limits limits = prAv1LimitsDefault();
    limits.workingBytes = 0;
    for (PrByteView unit : units) {
        PrAv1SequenceHeader sequence = {};
        REQUIRE(prAv1SequenceHeaderRead({}, unit, &sequence) == PrStatus_Ok);
        limits.workingBytes = max(limits.workingBytes, prAv1DecoderWorkingBytes(&sequence));
    }
    PrAv1Decoder* bounded = prAv1DecoderCreate(&limits);
    for (PrByteView unit : units) {
        PrAv1Picture picture = {};
        CHECK(prAv1DecoderDecode(bounded, {}, unit, 0, &picture) == PrStatus_Ok);
    }
    prAv1DecoderDestroy(bounded);
}

TEST_CASE("aomenc's two frames decode the key frame, and the inter frame is not supported") {
    const PrByteView all = view(kTwoFramesObus);
    TestDecoder decoder;
    // The key frame turns off every post filter, so its picture is the frame that tile decoding writes.
    CHECK(decoder.decode(all) == PrStatus_Ok);
    CHECK(decoder.decoder.walk.header.frameType == PrAv1FrameType_Key);
    CHECK(decoder.decoder.output == &decoder.decoder.current);
    CHECK(decoder.decoder.current.planes[0].bytes != nullptr);
    // The second temporal unit's frame predicts from the first, after the first's sequence header.
    const size_t second = secondTemporalUnit(all);
    TestDecoder inter;
    Av1ObuReader reader = {.bytes = all};
    Av1Obu obu = {};
    REQUIRE(av1ObuRead(reader, &obu) == PrStatus_Ok);
    const size_t sequenceStart = reader.at;
    REQUIRE(av1ObuRead(reader, &obu) == PrStatus_Ok);
    REQUIRE(obu.header.type == Av1ObuType_SequenceHeader);
    const PrByteView sequence = {all.data + sequenceStart, reader.at - sequenceStart};
    CHECK(inter.decode(PrByteView{all.data + second, all.size - second}, sequence) == PrStatus_NotSupported);
    CHECK(inter.decoder.current.planes[0].bytes == nullptr);
}

TEST_CASE("the generated tables hold the specification's values") {
    CHECK(kAv1DcQlookup[0][0] == 4);
    CHECK(kAv1DcQlookup[2][255] == 21387);
    CHECK(kAv1AcQlookup[1][255] == 7312);
    CHECK(kAv1BlockWidth[Av1BlockSize_64x128] == 64);
    CHECK(kAv1BlockHeight[Av1BlockSize_64x128] == 128);
    CHECK(kAv1PartitionSubsize[Av1Partition_Split][Av1BlockSize_8x8] == Av1BlockSize_4x4);
    CHECK(kAv1PartitionSubsize[Av1Partition_Split][Av1BlockSize_4x4] == Av1BlockSize_Invalid);
    CHECK(kAv1SplitTxSize[Av1TxSize_64x32] == Av1TxSize_32x32);
    CHECK(kAv1SplitTxSize[Av1TxSize_4x8] == Av1TxSize_4x4);
    CHECK(kAv1ModeToTxfm[Av1PredictionMode_UvCfl] == Av1TxType_DctDct);
    CHECK(kAv1DefaultIntrabcCdf[0] == 30531);
    CHECK(kAv1DefaultScan4x4[15] == 15);
    CHECK(kAv1GaussianSequence[0] == 56);
    CHECK(kAv1QuantizerMatrix[14][1][kAv1QmTotalSize - 1] == 32);
    CHECK(kAv1SmWeightsTx64x64[63] == 4);
}

TEST_CASE("AV1's public header compiles as C") {
    CHECK(prTestAv1CApi() == 0);
}
