// Y'CbCr: the equations that turn samples of luma and chroma into R'G'B' (Rec. ITU-T H.273, 8.3), how the samples are
// quantized, and where chroma samples lie among luma samples.

#pragma once

#include "pr/base.h"
#include "pr/color.h"
#include "pr/vec.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The kinds of the equations that turn Y'CbCr into R'G'B' (Rec. ITU-T H.273, 8.3).
enum {
    PrColorYcbcrKind_Ycbcr,         // the equations of KR and KB
    PrColorYcbcrKind_Identity,      // GBR: luma holds G', Cb holds B' and Cr holds R', each coded as luma is
    PrColorYcbcrKind_Ycgco,         // Y'CgCo, whose chroma samples hold Cg and then Co
    PrColorYcbcrKind_Count,
};
typedef uint8_t PrColorYcbcrKind;

// Where each chroma sample lies among the luma samples that it covers, as Rec. ITU-T H.273's chroma sample location
// types number them. Horizontally a sample is on its first luma column (cosited) or halfway between its two; vertically
// it is on its first row, halfway, or on its second.
enum {
    PrColorChromaSiting_Left,       // cosited, and halfway between its rows (type 0)
    PrColorChromaSiting_Center,     // halfway on both axes (type 1)
    PrColorChromaSiting_TopLeft,    // cosited, on its first row (type 2)
    PrColorChromaSiting_Top,        // halfway, on its first row (type 3)
    PrColorChromaSiting_BottomLeft, // cosited, on its second row (type 4)
    PrColorChromaSiting_Bottom,     // halfway, on its second row (type 5)
    PrColorChromaSiting_Count,
};
typedef uint8_t PrColorChromaSiting;

// A picture's samples of Y'CbCr: the equations that turn them into R'G'B', the range and bits of their values, and the
// layout of chroma. The chroma extent is the luma extent shifted right by the subsampling, rounded up.
PR_NO_PADDING_BEGIN
typedef struct PrColorYcbcr {
    float kr;                       // Ycbcr: the luminance of red and of blue
    float kb;
    PrColorYcbcrKind kind;
    bool fullRange;                 // values span every code, rather than the range of studio video
    uint8_t bitDepth;               // of a value: 8, 10, 12 or 16
    PrColorChromaSiting siting;
    uint8_t subsamplingX;           // the shift from the luma extent to the chroma extent along x, 0 or 1
    uint8_t subsamplingY;
    uint8_t _pad[2];
} PrColorYcbcr;
PR_NO_PADDING_END

// Writes the equations of matrix coefficients `matrix` (Rec. ITU-T H.273, table 4) to `out`'s kind, KR and KB, and
// `fullRange` to its range, and leaves its other fields. The chromaticity-derived system takes KR and KB from the
// chromaticities of colour primaries `primaries` (table 2). Unspecified coefficients are BT.601's. Returns false, and
// writes nothing, for coefficients that are not a matrix on R'G'B': reserved values, the systems of constant luminance,
// of SMPTE ST 2085 and of ICtCp, and the chromaticity-derived system of primaries that have no chromaticities.
bool prColorYcbcrFromCicp(uint8_t matrix, uint8_t primaries, bool fullRange, PrColorYcbcr* out);

// Returns the siting of chroma sample location type `type` (Rec. ITU-T H.273, figure 2), or Count for a type above 5.
PrColorChromaSiting prColorChromaSitingFromCicp(uint8_t type);

// Writes the affine map from samples as a sampler reads them to R'G'B': three rows, of R', G' and B', and four columns,
// which weigh luma, Cb and Cr and add the last. A value of `bitDepth` bits lies in the high bits of a sample of
// `sampleBits` bits, at least the bit depth, which a sampler reads normalized: the sample's bits over 2^sampleBits - 1.
// Limited range maps luma's codes 16 to 235 and chroma's 16 to 240, scaled to the bit depth, to [0, 1] and [-0.5, 0.5]
// (Rec. ITU-T H.273, equations 20 to 31).
void prColorYcbcrMatrix(const PrColorYcbcr* ycbcr, uint32_t sampleBits, float out[PR_NONNULL 12]);

// Returns where a picture samples chroma, in chroma texels, relative to the luma position scaled down by the
// subsampling: a sampler that reads chroma at `lumaCoordinate / 2^subsampling + shift`, in texels, reads the chroma of
// that luma position by the siting. Zero along an axis that is not subsampled.
PrVec2 prColorYcbcrChromaShift(const PrColorYcbcr* ycbcr);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
