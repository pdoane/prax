// AV1's inverse transforms (AV1 7.13): the 1D transforms, and the 2D inverse transform of a block's dequantized
// coefficients into its residual.
//
// A 1D transform runs on `count` arrays T of 2^n entries at once, which are stored by entry: `t[k * count + l]` is
// entry k of array l. The columns of a block in rows of `count` entries are such arrays, and so are the rows of its
// transpose. Each step of a transform then runs over contiguous entries.

#pragma once

#include "pr/base.h"

#include "av1/src/av1_tables.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The 1D transforms take entries within `range` bits, the range that their Hadamard rotations clamp to, as the 2D
// transform's clamps make them.

// The inverse DCT process (AV1 7.13.2.3), for n from 2 to 6.
void av1InverseDct(int32_t* t, uint32_t count, uint32_t n, uint32_t range);

// The inverse ADST process (AV1 7.13.2.9), for n from 2 to 4.
void av1InverseAdst(int32_t* t, uint32_t count, uint32_t n, uint32_t range);

// The inverse identity transform process (AV1 7.13.2.15), for n from 2 to 5.
void av1InverseIdentity(int32_t* t, uint32_t count, uint32_t n, uint32_t range);

// The inverse Walsh-Hadamard transform process (AV1 7.13.2.10) of arrays of 4 entries, which first shifts each entry
// right by `shift`.
void av1InverseWalshHadamard(int32_t* t, uint32_t count, uint32_t shift);

// The residual of the 2D inverse transform process (AV1 7.13.3) of a DCT_DCT block of `txSize` at `bitDepth`, not
// lossless, whose coefficients are zero past DC, `dc`: the same value at every position.
int32_t av1InverseDctOfDc(int32_t dc, Av1TxSize txSize, uint32_t bitDepth);

// The 2D inverse transform process (AV1 7.13.3) of a transform block of `txSize` and `txType` at `bitDepth`.
// `coefficients` is Dequant: the top-left Min(32, w) by Min(32, h) area, in rows of Min(32, w), outside which every
// coefficient is zero, as is every coefficient past its first `rows` rows. Writes Residual, in rows of w, to
// `residual`: the column transforms' outputs less 4 bits, which a conforming stream's values fit in 16 bits at any
// depth, saturated to them. `lossless` selects the Walsh-Hadamard transform of a 4x4 block.
void av1InverseTransform(const int32_t* coefficients, uint32_t rows, Av1TxSize txSize, Av1TxType txType, bool lossless,
    uint32_t bitDepth, int16_t* residual);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
