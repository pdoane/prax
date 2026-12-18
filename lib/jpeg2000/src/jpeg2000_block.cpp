// JPEG 2000's coefficient bit modeling (T.800, Annex D).

#include "jpeg2000/src/jpeg2000_block.h"

#include "pr/byte_view.h"
#include "pr/coding_mq.h"
#include "pr/mem.h"

namespace pr_impl {

namespace {

// A coefficient's flags: whether each of its eight neighbors is significant, whether those beside it, above and below
// are negative, and its own state.
constexpr uint16_t kNorthWest = 1 << 0;
constexpr uint16_t kNorth = 1 << 1;
constexpr uint16_t kNorthEast = 1 << 2;
constexpr uint16_t kWest = 1 << 3;
constexpr uint16_t kEast = 1 << 4;
constexpr uint16_t kSouthWest = 1 << 5;
constexpr uint16_t kSouth = 1 << 6;
constexpr uint16_t kSouthEast = 1 << 7;
constexpr uint16_t kNorthNegative = 1 << 8;
constexpr uint16_t kSouthNegative = 1 << 9;
constexpr uint16_t kWestNegative = 1 << 10;
constexpr uint16_t kEastNegative = 1 << 11;
constexpr uint16_t kSignificant = 1 << 12;
constexpr uint16_t kVisited = 1 << 13;      // coded in this bit plane's significance propagation pass
constexpr uint16_t kRefined = 1 << 14;      // refined at least once
constexpr uint16_t kNeighbors = 0xFF;

// The neighbors of the next stripe, which vertically causal contexts take as insignificant.
constexpr uint16_t kBelow = kSouthWest | kSouth | kSouthEast | kSouthNegative;

// The contexts (T.800, Table D.7): zero coding, sign coding, magnitude refinement, run-length and uniform.
constexpr uint32_t kRefineContext = 14;
constexpr uint32_t kRunContext = 17;
constexpr uint32_t kUniformContext = 18;
constexpr uint32_t kContexts = 19;

// The context labels of zero coding (T.800, Table D.1) by subband and the significance of the eight neighbors, and of
// sign coding (Table D.3) by the significance and sign of the four beside, above and below, with the bit that the sign
// is exclusive-ored with.
struct ContextTables {
    uint8_t zero[4][256];
    uint8_t sign[256];
    uint8_t flip[256];
};

constexpr uint32_t zeroContext(Jpeg2000Band band, uint32_t neighbors) {
    uint32_t h = ((neighbors & kWest) != 0) + ((neighbors & kEast) != 0);
    uint32_t v = ((neighbors & kNorth) != 0) + ((neighbors & kSouth) != 0);
    const uint32_t d = ((neighbors & kNorthWest) != 0) + ((neighbors & kNorthEast) != 0) +
        ((neighbors & kSouthWest) != 0) + ((neighbors & kSouthEast) != 0);
    if (band == Jpeg2000Band_Hh) {
        const uint32_t hv = h + v;
        if (d >= 3)
            return 8;
        if (d == 2)
            return hv >= 1 ? 7 : 6;
        if (d == 1)
            return hv >= 2 ? 5 : hv == 1 ? 4 : 3;
        return hv >= 2 ? 2 : hv;
    }
    if (band == Jpeg2000Band_Hl) {
        const uint32_t swap = h;
        h = v;
        v = swap;
    }
    if (h == 2)
        return 8;
    if (h == 1)
        return v >= 1 ? 7 : d >= 1 ? 6 : 5;
    if (v >= 1)
        return v + 2;
    return d >= 2 ? 2 : d;
}

constexpr ContextTables makeContextTables() {
    ContextTables tables{};
    for (uint32_t band = 0; band < 4; ++band)
        for (uint32_t neighbors = 0; neighbors < 256; ++neighbors)
            tables.zero[band][neighbors] = uint8_t(zeroContext(Jpeg2000Band(band), neighbors));
    // The index's bits: the north, south, west and east neighbors' significance, then their signs.
    for (uint32_t index = 0; index < 256; ++index) {
        const auto contribution = [index](uint32_t a, uint32_t b) {
            int32_t sum = 0;
            if ((index & (1u << a)) != 0)
                sum += (index & (16u << a)) != 0 ? -1 : 1;
            if ((index & (1u << b)) != 0)
                sum += (index & (16u << b)) != 0 ? -1 : 1;
            return sum < -1 ? -1 : sum > 1 ? 1 : sum;
        };
        int32_t h = contribution(2, 3);
        int32_t v = contribution(0, 1);
        uint8_t flip = 0;
        if (h < 0 || (h == 0 && v < 0)) {
            h = -h;
            v = -v;
            flip = 1;
        }
        tables.sign[index] = uint8_t(h == 0 ? 9 + v : 12 + v);
        tables.flip[index] = flip;
    }
    return tables;
}

constexpr ContextTables kTables = makeContextTables();

// Returns the index of sign coding's tables for `flags`.
inline uint32_t signIndex(uint32_t flags) {
    return ((flags & kNorth) >> 1) | ((flags & kSouth) >> 5) | ((flags & kWest) >> 1) | ((flags & kEast) >> 1) |
        ((flags >> 4) & 0xF0);
}

// Reads the raw bits of a pass that bypasses the MQ coder (T.800, D.6), which stuffs a zero bit after each 0xFF byte.
struct RawDecoder {
    const uint8_t* next;
    const uint8_t* end;
    uint32_t c;
    uint32_t ct;

    uint32_t byte() {
        return next < end ? *next : 0xFFu;
    }

    uint32_t decode() {
        if (ct == 0) {
            if (c == 0xFF) {
                if (byte() > 0x8F) {
                    c = 0xFF;
                    ct = 8;
                } else {
                    c = byte();
                    ++next;
                    ct = 7;
                }
            } else {
                c = byte();
                ++next;
                ct = 8;
            }
        }
        --ct;
        return (c >> ct) & 1;
    }
};

// The decoder of a code-block, for one segment's coding at a time.
struct BlockDecoder {
    const Jpeg2000BlockParams& params;
    bool causal;                // vertically causal contexts
    uint16_t* flags;            // with a border of one around the code-block
    uint32_t stride;
    int32_t* out;
    PrCodingMqDecoder mq;
    RawDecoder raw;
    PrCodingMqContext contexts[kContexts];
    const uint8_t* zero;

    void resetContexts() {
        prMemZero(contexts, sizeof(contexts));
        contexts[0] = prCodingMqContextMake(4, 0);
        contexts[kRunContext] = prCodingMqContextMake(3, 0);
        contexts[kUniformContext] = prCodingMqContextMake(46, 0);
    }

    uint32_t decode(uint32_t context) {
        return prCodingMqDecode(&mq, &contexts[context]);
    }

    // Returns the flags of the coefficient at `flag`, row `row` of its stripe, as its contexts see them.
    uint32_t seen(const uint16_t* flag, uint32_t row) const {
        const uint32_t value = *flag;
        if (row == 3 && causal)
            return value & ~uint32_t(kBelow);
        return value;
    }

    // Makes the coefficient at `flag` and `at` significant, with the magnitude of `plane`, and tells its neighbors.
    void becomeSignificant(uint16_t* flag, int32_t* at, uint32_t negative, uint32_t plane) {
        const int32_t magnitude = int32_t(3u << plane);
        *at = negative != 0 ? -magnitude : magnitude;
        *flag |= kSignificant;
        uint16_t* above = flag - stride;
        uint16_t* below = flag + stride;
        above[-1] |= kSouthEast;
        above[0] |= uint16_t(kSouth | (negative != 0 ? kSouthNegative : 0));
        above[1] |= kSouthWest;
        flag[-1] |= uint16_t(kEast | (negative != 0 ? kEastNegative : 0));
        flag[1] |= uint16_t(kWest | (negative != 0 ? kWestNegative : 0));
        below[-1] |= kNorthEast;
        below[0] |= uint16_t(kNorth | (negative != 0 ? kNorthNegative : 0));
        below[1] |= kNorthWest;
    }

    uint32_t decodeSign(uint32_t value) {
        const uint32_t index = signIndex(value);
        return decode(kTables.sign[index]) ^ kTables.flip[index];
    }

    // Visits the coefficients in the order of the passes (T.800, D.1): stripes of four rows, column by column.
    template <typename Visit>
    void scan(Visit visit) {
        for (uint32_t y0 = 0; y0 < params.height; y0 += 4) {
            const uint32_t rows = params.height - y0 < 4 ? params.height - y0 : 4;
            for (uint32_t x = 0; x < params.width; ++x)
                visit(x, y0, rows);
        }
    }

    // The significance propagation pass (T.800, D.3.1).
    void significancePass(uint32_t plane, bool bypass) {
        scan([&](uint32_t x, uint32_t y0, uint32_t rows) {
            for (uint32_t row = 0; row < rows; ++row) {
                const uint32_t y = y0 + row;
                uint16_t* flag = &flags[(y + 1) * stride + x + 1];
                const uint32_t value = seen(flag, row);
                if ((value & kSignificant) != 0 || (value & kNeighbors) == 0)
                    continue;
                *flag |= kVisited;
                int32_t* at = &out[y * params.width + x];
                if (bypass) {
                    if (raw.decode() != 0)
                        becomeSignificant(flag, at, raw.decode(), plane);
                } else if (decode(zero[value & kNeighbors]) != 0) {
                    becomeSignificant(flag, at, decodeSign(value), plane);
                }
            }
        });
    }

    // The magnitude refinement pass (T.800, D.3.3).
    void refinementPass(uint32_t plane, bool bypass) {
        const int32_t half = int32_t(1u << plane);
        scan([&](uint32_t x, uint32_t y0, uint32_t rows) {
            for (uint32_t row = 0; row < rows; ++row) {
                const uint32_t y = y0 + row;
                uint16_t* flag = &flags[(y + 1) * stride + x + 1];
                const uint32_t value = seen(flag, row);
                if ((value & (kSignificant | kVisited)) != kSignificant)
                    continue;
                uint32_t bit;
                if (bypass) {
                    bit = raw.decode();
                } else {
                    uint32_t context = kRefineContext;
                    if ((value & kRefined) != 0)
                        context += 2;
                    else if ((value & kNeighbors) != 0)
                        context += 1;
                    bit = decode(context);
                }
                *flag |= kRefined;
                int32_t* at = &out[y * params.width + x];
                const int32_t step = bit != 0 ? half : -half;
                *at += *at < 0 ? -step : step;
            }
        });
    }

    // The cleanup pass (T.800, D.3.4), with run-length coding of four insignificant coefficients in a column.
    void cleanupPass(uint32_t plane) {
        scan([&](uint32_t x, uint32_t y0, uint32_t rows) {
            uint16_t* column = &flags[(y0 + 1) * stride + x + 1];
            uint32_t row = 0;
            if (rows == 4) {
                bool quiet = true;
                for (uint32_t r = 0; r < 4 && quiet; ++r)
                    quiet = (seen(column + r * stride, r) & (kSignificant | kVisited | kNeighbors)) == 0;
                if (quiet) {
                    if (decode(kRunContext) == 0)
                        return;
                    row = decode(kUniformContext) << 1;
                    row |= decode(kUniformContext);
                    uint16_t* flag = column + row * stride;
                    becomeSignificant(flag, &out[(y0 + row) * params.width + x], decodeSign(seen(flag, row)), plane);
                    ++row;
                }
            }
            // The cleanup pass ends the bit plane, and its significance propagation pass's marks.
            for (; row < rows; ++row) {
                uint16_t* flag = column + row * stride;
                const uint32_t value = seen(flag, row);
                if ((value & (kSignificant | kVisited)) == 0 && decode(zero[value & kNeighbors]) != 0)
                    becomeSignificant(flag, &out[(y0 + row) * params.width + x], decodeSign(value), plane);
                *flag &= uint16_t(~kVisited);
            }
        });
        if ((params.style & Jpeg2000BlockStyle_Segmentation) != 0) {
            for (uint32_t i = 0; i < 4; ++i)
                decode(kUniformContext);
        }
    }
};

} // namespace

void jpeg2000BlockScratchReset(Jpeg2000BlockScratch& scratch) {
    scratch.flags.reset();
}

PrStatus jpeg2000BlockDecode(Jpeg2000BlockScratch& scratch, const Jpeg2000BlockParams& params,
        const uint8_t* PR_NULLABLE data, const Jpeg2000Segment* PR_NULLABLE segments, uint32_t segmentCount, int32_t* out) {
    prMemZero(out, size_t(params.width) * params.height * sizeof(int32_t));
    if (segmentCount == 0 || params.planes == 0)
        return PrStatus_Ok;
    if (params.planes > kJpeg2000MaxBlockPlanes)
        return PrStatus_NotSupported;
    const uint32_t stride = params.width + 2;
    scratch.flags.resize(stride * (params.height + 2));
    prMemZero(scratch.flags.data, size_t(scratch.flags.count) * sizeof(uint16_t));
    BlockDecoder decoder{
        .params = params,
        .causal = (params.style & Jpeg2000BlockStyle_Causal) != 0,
        .flags = scratch.flags.data,
        .stride = stride,
        .out = out,
        .mq = {},
        .raw = {},
        .contexts = {},
        .zero = kTables.zero[params.band],
    };
    decoder.resetContexts();
    // The first pass is the cleanup pass of the most significant bit plane; then each plane has its three.
    int32_t plane = int32_t(params.planes) - 1;
    uint32_t kind = 2;
    uint32_t pass = 0;
    const uint8_t* bytes = data;
    for (uint32_t s = 0; s < segmentCount && plane >= 0; ++s) {
        const Jpeg2000Segment& segment = segments[s];
        const bool bypass = (params.style & Jpeg2000BlockStyle_Bypass) != 0 && pass >= 10 && kind != 2;
        if (bypass)
            decoder.raw = RawDecoder{bytes, bytes + segment.bytes, 0, 0};
        else
            prCodingMqDecoderInit(&decoder.mq, PrByteView(bytes, segment.bytes));
        bytes += segment.bytes;
        for (uint32_t p = 0; p < segment.passes && plane >= 0; ++p) {
            switch (kind) {
                case 0:
                    decoder.significancePass(uint32_t(plane), bypass);
                    break;
                case 1:
                    decoder.refinementPass(uint32_t(plane), bypass);
                    break;
                default:
                    decoder.cleanupPass(uint32_t(plane));
                    break;
            }
            if ((params.style & Jpeg2000BlockStyle_Reset) != 0 && !bypass)
                decoder.resetContexts();
            ++pass;
            kind = kind == 2 ? 0 : kind + 1;
            if (kind == 0)
                --plane;
        }
    }
    // The region of interest's coefficients are those that its shift put above the background's bit planes (T.800,
    // H.1). Shifted down, a coefficient keeps its half: its bit planes below the shift are zero.
    if (params.roiShift != 0) {
        const int32_t threshold = int32_t(1u << (params.roiShift + 1));
        const size_t count = size_t(params.width) * params.height;
        for (size_t i = 0; i < count; ++i) {
            const int32_t value = out[i];
            const int32_t magnitude = value < 0 ? -value : value;
            if (magnitude >= threshold) {
                const int32_t shifted = (magnitude >> params.roiShift) | 1;
                out[i] = value < 0 ? -shifted : shifted;
            }
        }
    }
    return PrStatus_Ok;
}

} // namespace pr_impl
