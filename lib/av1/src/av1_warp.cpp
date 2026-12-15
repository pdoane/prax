// AV1's warps.

#include "av1/src/av1_warp.h"

#include "pr/integer.h"
#include "pr/min_max.h"

#include "av1/src/av1_tables.h"

namespace pr_impl {

namespace {

// Returns Round2Signed(x, n) (AV1 4.7).
int64_t round2Signed(int64_t x, uint32_t n) {
    const int64_t half = (int64_t(1) << n) >> 1;
    return x >= 0 ? (x + half) >> n : -((-x + half) >> n);
}

// Returns `x` clipped to the range of a 16 bit signed integer.
int32_t clip16(int64_t x) {
    return int32_t(clamp(x, int64_t(-32768), int64_t(32767)));
}

// Returns a shear rounded to the precision of the warp filters.
int32_t reduce(int32_t x) {
    return int32_t(round2Signed(x, uint32_t(kAv1WarpParamReduceBits)) * (int64_t(1) << kAv1WarpParamReduceBits));
}

int64_t magnitude(int32_t x) {
    return x < 0 ? -int64_t(x) : int64_t(x);
}

} // namespace

Av1Shear av1SetupShear(const int32_t* params) {
    Av1Shear shear = {};
    if (params[2] <= 0)
        return shear;
    // resolve_divisor() (AV1 7.11.3.7) of params[2]: a factor and a shift whose quotient approximates its reciprocal.
    const uint32_t d = uint32_t(params[2]);
    const uint32_t n = prU64HighestBit(d);
    const uint64_t e = d - (uint64_t(1) << n);
    const uint32_t lutBits = uint32_t(kAv1DivLutBits);
    const uint64_t f = n > lutBits ? (e + ((uint64_t(1) << (n - lutBits)) >> 1)) >> (n - lutBits) : e << (lutBits - n);
    const uint32_t divShift = n + uint32_t(kAv1DivLutPrecBits);
    const int64_t divFactor = kAv1DivLut[f];

    const int64_t unit = int64_t(1) << kPrAv1WarpedmodelPrecBits;
    const int32_t alpha = clip16(params[2] - unit);
    const int32_t beta = clip16(params[3]);
    const int32_t gamma = clip16(round2Signed(int64_t(params[4]) * unit * divFactor, divShift));
    const int64_t w = int64_t(params[3]) * params[4];
    const int32_t delta = clip16(params[5] - round2Signed(w * divFactor, divShift) - unit);
    shear.alpha = reduce(alpha);
    shear.beta = reduce(beta);
    shear.gamma = reduce(gamma);
    shear.delta = reduce(delta);
    shear.valid = 4 * magnitude(shear.alpha) + 7 * magnitude(shear.beta) < unit &&
        4 * magnitude(shear.gamma) + 4 * magnitude(shear.delta) < unit;
    return shear;
}

} // namespace pr_impl
