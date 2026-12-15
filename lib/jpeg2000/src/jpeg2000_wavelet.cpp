// JPEG 2000's inverse wavelet transform, by lifting (T.800, F.3.8).
//
// A one-dimensional transform runs on a sequence of elements, each `lanes` samples wide: one sample for a row, and a
// strip of columns for the vertical transform, whose lifting steps then run along rows of samples that vectorize.

#include "jpeg2000/src/jpeg2000_wavelet.h"

#include "pr/mem.h"

namespace pr_impl {

namespace {

// The columns of a strip of the vertical transform.
constexpr uint32_t kStrip = 64;

// The lifting coefficients and the scaling of the 9/7 filter (T.800, Table F.4).
constexpr float kAlpha = -1.586134342059924f;
constexpr float kBeta = -0.052980118572961f;
constexpr float kGamma = 0.882911075530934f;
constexpr float kDelta = 0.443506852043971f;
constexpr float kScale = 1.230174104914001f;

// Updates the elements `first`, `first + 2` and on of the `count` in `x` from the elements on each side of them, as
// `step` does: a lifting step, with the sequence extended symmetrically at its ends (T.800, F.3.7).
template <typename T, typename Step>
void lift(T* x, uint32_t count, uint32_t lanes, uint32_t first, Step step) {
    for (uint32_t k = first; k < count; k += 2) {
        T* at = x + size_t(k) * lanes;
        const T* left = x + size_t(k != 0 ? k - 1 : k + 1) * lanes;
        const T* right = x + size_t(k + 1 < count ? k + 1 : k - 1) * lanes;
        for (uint32_t i = 0; i < lanes; ++i)
            at[i] = step(at[i], left[i], right[i]);
    }
}

// The 5/3 filter on `count` elements whose first is at an odd coordinate if `odd`.
void reversible(int32_t* x, uint32_t count, uint32_t lanes, uint32_t odd) {
    if (count == 1) {
        if (odd != 0) {
            for (uint32_t i = 0; i < lanes; ++i)
                x[i] /= 2;
        }
        return;
    }
    lift(x, count, lanes, odd, [](int32_t at, int32_t left, int32_t right) { return at - ((left + right + 2) >> 2); });
    lift(x, count, lanes, odd ^ 1, [](int32_t at, int32_t left, int32_t right) { return at + ((left + right) >> 1); });
}

// The 9/7 filter on `count` elements whose first is at an odd coordinate if `odd`.
void irreversible(float* x, uint32_t count, uint32_t lanes, uint32_t odd) {
    if (count == 1) {
        if (odd != 0) {
            for (uint32_t i = 0; i < lanes; ++i)
                x[i] *= 0.5f;
        }
        return;
    }
    for (uint32_t k = 0; k < count; ++k) {
        const float scale = ((k + odd) & 1) == 0 ? kScale : 1.0f / kScale;
        float* at = x + size_t(k) * lanes;
        for (uint32_t i = 0; i < lanes; ++i)
            at[i] *= scale;
    }
    lift(x, count, lanes, odd, [](float at, float left, float right) { return at - kDelta * (left + right); });
    lift(x, count, lanes, odd ^ 1, [](float at, float left, float right) { return at - kGamma * (left + right); });
    lift(x, count, lanes, odd, [](float at, float left, float right) { return at - kBeta * (left + right); });
    lift(x, count, lanes, odd ^ 1, [](float at, float left, float right) { return at - kAlpha * (left + right); });
}

// Runs the transform of a level on its samples: each row, then strips of columns.
template <typename T, typename Filter>
void transform(Jpeg2000WaveletScratch& scratch, const Jpeg2000WaveletLevel& level, T* samples, Filter filter) {
    static_assert(sizeof(T) == sizeof(float), "the scratch holds samples of either type");
    const uint32_t most = level.width > level.height ? level.width : level.height;
    scratch.samples.resize(most * kStrip);
    T* line = reinterpret_cast<T*>(scratch.samples.data);
    const uint32_t xOdd = level.x & 1;
    const uint32_t yOdd = level.y & 1;
    // The element at `k` of the interleaved sequence is the low-pass subband's `k / 2`, or the high-pass's.
    if (level.width > 1 || xOdd != 0) {
        for (uint32_t y = 0; y < level.height; ++y) {
            T* row = samples + y * level.stride;
            for (uint32_t k = 0; k < level.width; ++k)
                line[k] = row[((k + xOdd) & 1) == 0 ? k / 2 : level.lowWidth + k / 2];
            filter(line, level.width, 1, xOdd);
            prMemCopy(row, line, level.width * sizeof(T));
        }
    }
    if (level.height > 1 || yOdd != 0) {
        for (uint32_t x0 = 0; x0 < level.width; x0 += kStrip) {
            const uint32_t lanes = level.width - x0 < kStrip ? level.width - x0 : kStrip;
            for (uint32_t k = 0; k < level.height; ++k) {
                const uint32_t y = ((k + yOdd) & 1) == 0 ? k / 2 : level.lowHeight + k / 2;
                prMemCopy(line + size_t(k) * lanes, samples + y * level.stride + x0, lanes * sizeof(T));
            }
            filter(line, level.height, lanes, yOdd);
            for (uint32_t k = 0; k < level.height; ++k)
                prMemCopy(samples + k * level.stride + x0, line + size_t(k) * lanes, lanes * sizeof(T));
        }
    }
}

} // namespace

void jpeg2000WaveletScratchReset(Jpeg2000WaveletScratch& scratch) {
    scratch.samples.reset();
}

void jpeg2000WaveletReversible(Jpeg2000WaveletScratch& scratch, const Jpeg2000WaveletLevel& level, int32_t* samples) {
    transform(scratch, level, samples, reversible);
}

void jpeg2000WaveletIrreversible(Jpeg2000WaveletScratch& scratch, const Jpeg2000WaveletLevel& level, float* samples) {
    transform(scratch, level, samples, irreversible);
}

} // namespace pr_impl
