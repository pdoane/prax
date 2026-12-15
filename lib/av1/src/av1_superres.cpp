// AV1's superres upscaling.

#include "av1/src/av1_superres.h"

#include "pr/min_max.h"

namespace pr_impl {

namespace {

// Returns the position of upscaled sample `x` in source samples, in units of 1 / (1 << SUPERRES_SCALE_BITS) (srcX).
inline int32_t sourcePosition(const Av1SuperresPlane& plane, uint32_t x) {
    return plane.initialSubpelX - (1 << kAv1SuperresScaleBits) + int32_t(x) * plane.stepX;
}

// Returns the first source column that the filter of upscaled sample `x` reads, before clamping.
inline int32_t firstTap(const Av1SuperresPlane& plane, uint32_t x) {
    return (sourcePosition(plane, x) >> kAv1SuperresScaleBits) - kAv1SuperresFilterOffset;
}

// Returns the filter of upscaled sample `x`, by tap.
inline const int16_t* filterTaps(const Av1SuperresPlane& plane, uint32_t x) {
    const int32_t subpel = (sourcePosition(plane, x) & kAv1SuperresScaleMask) >> kAv1SuperresExtraBits;
    return kAv1UpscaleFilter[subpel];
}

// Returns a filtered sum rounded and clipped to samples no greater than `pixelMax`.
inline uint16_t clipSum(int32_t sum, int32_t pixelMax) {
    return uint16_t(clamp((sum + (1 << (kAv1FilterBits - 1))) >> kAv1FilterBits, 0, pixelMax));
}

// Upscales each plane of `frame`, whose samples are of type `Pixel`, into `out`.
template <typename Pixel>
void superres(Av1FrameBuffer& out, const Av1FrameBuffer& frame, const PrAv1FrameHeader& header, const PrAv1ColorConfig& color) {
    for (uint32_t plane = 0; plane < frame.format.planeCount; ++plane) {
        const uint32_t subX = plane == 0 ? 0 : color.subsamplingX;
        const uint32_t subY = plane == 0 ? 0 : color.subsamplingY;
        const Av1SuperresPlane upscaling = av1SuperresPlane(header, subX);
        const Av1PlaneView<Pixel> source = av1PlaneView<Pixel>(frame.planes[plane]);
        const Av1PlaneView<Pixel> destination = av1PlaneView<Pixel>(out.planes[plane]);
        const uint32_t height = (header.frameHeight + subY) >> subY;
        for (uint32_t y = 0; y < height; ++y)
            av1SuperresUpscaleRow(destination.row(y), source.row(y), upscaling, color.bitDepth);
    }
}

} // namespace

Av1SuperresPlane av1SuperresPlane(const PrAv1FrameHeader& header, uint32_t subX) {
    const int32_t downscaled = int32_t((header.frameWidth + subX) >> subX);
    const int32_t upscaled = int32_t((header.upscaledWidth + subX) >> subX);
    const int32_t stepX = ((downscaled << kAv1SuperresScaleBits) + upscaled / 2) / upscaled;
    const int32_t err = upscaled * stepX - (downscaled << kAv1SuperresScaleBits);
    int32_t initialSubpelX = (-((upscaled - downscaled) << (kAv1SuperresScaleBits - 1)) + upscaled / 2) / upscaled +
        (1 << (kAv1SuperresExtraBits - 1)) - err / 2;
    initialSubpelX &= kAv1SuperresScaleMask;
    return {
        .initialSubpelX = initialSubpelX,
        .stepX = stepX,
        .width = uint32_t(upscaled),
        .maxX = int32_t(header.miCols >> subX) * kAv1MiSize - 1,
    };
}

template <typename Pixel>
void av1SuperresUpscaleRow(Pixel* out, const Pixel* row, const Av1SuperresPlane& plane, uint32_t bitDepth) {
    const int32_t pixelMax = (1 << bitDepth) - 1;
    // The source position grows with x, so the samples whose taps all lie within [0, maxX] are one run, which needs no
    // clamping. Those before and after it clamp each tap.
    uint32_t begin = 0;
    while (begin < plane.width && firstTap(plane, begin) < 0)
        ++begin;
    uint32_t end = plane.width;
    while (end > begin && firstTap(plane, end - 1) + kAv1SuperresFilterTaps - 1 > plane.maxX)
        --end;
    const auto clamped = [&](uint32_t from, uint32_t to) {
        for (uint32_t x = from; x < to; ++x) {
            const int32_t first = firstTap(plane, x);
            const int16_t* filter = filterTaps(plane, x);
            int32_t sum = 0;
            for (int32_t k = 0; k < kAv1SuperresFilterTaps; ++k)
                sum += row[clamp(first + k, 0, plane.maxX)] * filter[k];
            out[x] = Pixel(clipSum(sum, pixelMax));
        }
    };
    clamped(0, begin);
    for (uint32_t x = begin; x < end; ++x) {
        const Pixel* taps = row + firstTap(plane, x);
        const int16_t* filter = filterTaps(plane, x);
        int32_t sum = 0;
        for (int32_t k = 0; k < kAv1SuperresFilterTaps; ++k)
            sum += taps[k] * filter[k];
        out[x] = Pixel(clipSum(sum, pixelMax));
    }
    clamped(end, plane.width);
}

template void av1SuperresUpscaleRow<uint8_t>(uint8_t* out, const uint8_t* row, const Av1SuperresPlane& plane, uint32_t bitDepth);
template void av1SuperresUpscaleRow<uint16_t>(uint16_t* out, const uint16_t* row, const Av1SuperresPlane& plane,
    uint32_t bitDepth);

void av1Superres(Av1FrameBuffer& out, const Av1FrameBuffer& frame, const PrAv1FrameHeader& header,
        const PrAv1ColorConfig& color) {
    if (frame.format.sampleBytes == 1)
        superres<uint8_t>(out, frame, header, color);
    else
        superres<uint16_t>(out, frame, header, color);
}

} // namespace pr_impl
