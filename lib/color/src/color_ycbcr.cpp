// Y'CbCr: the equations of Rec. ITU-T H.273 as an affine map, and where chroma lies.

#include "pr/color_ycbcr.h"

#include "pr/assert.h"
#include "pr/color_space.h"

namespace pr_impl {

namespace {

// The affine map of a sample, as a sampler reads it, to its value: value = read * scale + offset. A code of `bitDepth`
// bits in the high bits of `sampleBits` reads as code * 2^(sampleBits - bitDepth) / (2^sampleBits - 1), and its value
// is (code - bias) / range (Rec. ITU-T H.273, equations 20 to 31).
struct Expansion {
    double scale;
    double offset;
};

Expansion expansionOf(uint32_t bitDepth, uint32_t sampleBits, double bias, double range) {
    const double reads = double((uint64_t(1) << sampleBits) - 1) / double(uint64_t(1) << (sampleBits - bitDepth));
    return Expansion{.scale = reads / range, .offset = -bias / range};
}

// The expansion of luma, and of R', G' and B' coded as luma is.
Expansion lumaExpansion(uint32_t bitDepth, uint32_t sampleBits, bool fullRange) {
    if (fullRange)
        return expansionOf(bitDepth, sampleBits, 0, double((uint64_t(1) << bitDepth) - 1));
    return expansionOf(bitDepth, sampleBits, double(16u << (bitDepth - 8)), double(219u << (bitDepth - 8)));
}

// The expansion of chroma.
Expansion chromaExpansion(uint32_t bitDepth, uint32_t sampleBits, bool fullRange) {
    const double bias = double(uint64_t(1) << (bitDepth - 1));
    const double range = fullRange ? double((uint64_t(1) << bitDepth) - 1) : double(224u << (bitDepth - 8));
    return expansionOf(bitDepth, sampleBits, bias, range);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

bool prColorYcbcrFromCicp(uint8_t matrix, uint8_t primaries, bool fullRange, PrColorYcbcr* out) {
    // KR and KB of each system that Rec. ITU-T H.273 table 4 gives them for.
    PrColorYcbcrKind kind = PrColorYcbcrKind_Ycbcr;
    double kr = 0;
    double kb = 0;
    switch (matrix) {
        case 0:
            kind = PrColorYcbcrKind_Identity;
            break;
        case 1:
            kr = 0.2126;
            kb = 0.0722;
            break;
        case 4:
            kr = 0.30;
            kb = 0.11;
            break;
        case 2:
        case 5:
        case 6:
            kr = 0.299;
            kb = 0.114;
            break;
        case 7:
            kr = 0.212;
            kb = 0.087;
            break;
        case 8:
            kind = PrColorYcbcrKind_Ycgco;
            break;
        case 9:
            kr = 0.2627;
            kb = 0.0593;
            break;
        case 12: {
            // The chromaticity-derived system of non-constant luminance takes KR and KB from the colour primaries: the
            // luminance of red and of blue (Rec. ITU-T H.273, equations 32 to 37).
            PrColorChromaticities chromaticities{};
            PrDMatrix3 toXyz{};
            if (!prColorChromaticitiesFromCicp(primaries, &chromaticities) ||
                    !prColorChromaticitiesToXyz(&chromaticities, &toXyz))
                return false;
            kr = toXyz.m[1][0];
            kb = toXyz.m[1][2];
            break;
        }
        default:
            return false;
    }
    out->kind = kind;
    out->kr = float(kr);
    out->kb = float(kb);
    out->fullRange = fullRange;
    return true;
}

PrColorChromaSiting prColorChromaSitingFromCicp(uint8_t type) {
    return type < PrColorChromaSiting_Count ? PrColorChromaSiting(type) : PrColorChromaSiting_Count;
}

void prColorYcbcrMatrix(const PrColorYcbcr* ycbcr, uint32_t sampleBits, float out[PR_NONNULL 12]) {
    const uint32_t depth = ycbcr->bitDepth;
    PR_ASSERT(depth >= 8 && depth <= 16 && sampleBits >= depth && sampleBits <= 16);
    PR_ASSERT(ycbcr->kind < PrColorYcbcrKind_Count);
    const Expansion luma = lumaExpansion(depth, sampleBits, ycbcr->fullRange);
    // Identity codes B' and R' as it codes G' (Rec. ITU-T H.273, equations 41 to 43).
    Expansion chroma = luma;
    if (ycbcr->kind != PrColorYcbcrKind_Identity)
        chroma = chromaExpansion(depth, sampleBits, ycbcr->fullRange);
    // The weights of luma, Cb and Cr in each of R', G' and B': Rec. ITU-T H.273's equations solved for R'G'B'.
    double weights[3][3] = {};
    switch (ycbcr->kind) {
        case PrColorYcbcrKind_Identity:
            weights[0][2] = 1;
            weights[1][0] = 1;
            weights[2][1] = 1;
            break;
        case PrColorYcbcrKind_Ycgco: {
            // Equations 47 to 50, whose chroma holds Cg and then Co.
            const double kYcgco[3][3] = {{1, -1, 1}, {1, 1, 0}, {1, -1, -1}};
            for (uint32_t row = 0; row < 3; ++row) {
                for (uint32_t column = 0; column < 3; ++column)
                    weights[row][column] = kYcgco[row][column];
            }
            break;
        }
        default: {
            // Equations 33 to 35.
            const double kr = double(ycbcr->kr);
            const double kb = double(ycbcr->kb);
            const double kg = 1 - kr - kb;
            const double weightsOf[3][3] = {
                {1, 0, 2 * (1 - kr)},
                {1, -2 * kb * (1 - kb) / kg, -2 * kr * (1 - kr) / kg},
                {1, 2 * (1 - kb), 0},
            };
            for (uint32_t row = 0; row < 3; ++row) {
                for (uint32_t column = 0; column < 3; ++column)
                    weights[row][column] = weightsOf[row][column];
            }
            break;
        }
    }
    const Expansion expansions[3] = {luma, chroma, chroma};
    for (uint32_t row = 0; row < 3; ++row) {
        double offset = 0;
        for (uint32_t column = 0; column < 3; ++column) {
            out[row * 4 + column] = float(weights[row][column] * expansions[column].scale);
            offset += weights[row][column] * expansions[column].offset;
        }
        out[row * 4 + 3] = float(offset);
    }
}

PrVec2 prColorYcbcrChromaShift(const PrColorYcbcr* ycbcr) {
    // A chroma texel's center, at j + 1/2, lies on the luma position of its sample. Halfway between luma columns 2j and
    // 2j + 1 that is 2j + 1, which scales down to j + 1/2: no shift. On the first column it is 2j + 1/2, a quarter of a
    // chroma texel short, and on the second row 2j + 3/2, a quarter past.
    const PrColorChromaSiting siting = ycbcr->siting;
    const bool cosited = siting == PrColorChromaSiting_Left || siting == PrColorChromaSiting_TopLeft ||
        siting == PrColorChromaSiting_BottomLeft;
    float y = 0;
    if (siting == PrColorChromaSiting_TopLeft || siting == PrColorChromaSiting_Top)
        y = 0.25f;
    else if (siting == PrColorChromaSiting_BottomLeft || siting == PrColorChromaSiting_Bottom)
        y = -0.25f;
    return PrVec2{ycbcr->subsamplingX != 0 && cosited ? 0.25f : 0.0f, ycbcr->subsamplingY != 0 ? y : 0.0f};
}
