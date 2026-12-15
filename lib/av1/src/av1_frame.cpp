// The storage of AV1 decoding.

#include "av1/src/av1_frame.h"

#include "pr/align.h"
#include "pr/assert.h"
#include "pr/memory.h"

namespace pr_impl {

namespace {

// The bytes that a plane's rows are padded to a multiple of, so that each row starts on a 64-byte boundary.
constexpr uint32_t kRowAlignment = 64;

// Lays out `planes` for a luma extent of `width` by `height` of `format`, and returns the bytes that they span.
uint64_t layoutPlanes(uint32_t width, uint32_t height, const Av1FrameFormat& format, Av1PlaneBuffer (&planes)[3]) {
    uint64_t total = 0;
    for (uint32_t plane = 0; plane < format.planeCount; ++plane) {
        const uint32_t shiftX = plane == 0 ? 0 : format.subsamplingX;
        const uint32_t shiftY = plane == 0 ? 0 : format.subsamplingY;
        planes[plane].width = (width + (1u << shiftX) - 1) >> shiftX;
        planes[plane].height = (height + (1u << shiftY) - 1) >> shiftY;
        planes[plane].stride = alignUp(planes[plane].width, kRowAlignment / format.sampleBytes);
        total += uint64_t(planes[plane].stride) * planes[plane].height * format.sampleBytes;
    }
    return total;
}

} // namespace

bool av1BudgetTake(Av1Budget& budget, uint64_t bytes) {
    if (bytes > budget.limit - budget.used)
        return false;
    budget.used += bytes;
    return true;
}

void av1BudgetGive(Av1Budget& budget, uint64_t bytes) {
    PR_ASSERT(bytes <= budget.used);
    budget.used -= bytes;
}

Av1FrameFormat av1FrameFormat(const PrAv1ColorConfig& color) {
    return Av1FrameFormat{
        .planeCount = color.planeCount,
        .subsamplingX = color.subsamplingX,
        .subsamplingY = color.subsamplingY,
        .sampleBytes = color.bitDepth > 8 ? 2u : 1u,
    };
}

uint64_t av1FrameBytes(uint32_t width, uint32_t height, const Av1FrameFormat& format) {
    Av1PlaneBuffer planes[3] = {};
    return layoutPlanes(width, height, format, planes);
}

PrStatus av1FrameAllocate(Av1FrameBuffer& frame, uint32_t width, uint32_t height, const Av1FrameFormat& format,
        Av1Budget& budget) {
    PR_ASSERT(format.planeCount == 1 || format.planeCount == 3);
    PR_ASSERT(format.sampleBytes == 1 || format.sampleBytes == 2);
    Av1PlaneBuffer planes[3] = {};
    const uint64_t total = layoutPlanes(width, height, format, planes);
    if (total > frame.capacity) {
        av1FrameFree(frame, budget);
        if (total > SIZE_MAX || !av1BudgetTake(budget, total))
            return PrStatus_Limit;
        frame.storage = static_cast<uint8_t*>(prMemoryAlloc(size_t(total)));
        frame.capacity = total;
    }
    uint64_t at = 0;
    for (uint32_t plane = 0; plane < format.planeCount; ++plane) {
        planes[plane].bytes = frame.storage + at;
        at += uint64_t(planes[plane].stride) * planes[plane].height * format.sampleBytes;
        frame.planes[plane] = planes[plane];
    }
    for (uint32_t plane = format.planeCount; plane < 3; ++plane)
        frame.planes[plane] = {};
    frame.format = format;
    return PrStatus_Ok;
}

void av1FrameFree(Av1FrameBuffer& frame, Av1Budget& budget) {
    prMemoryFree(frame.storage);
    av1BudgetGive(budget, frame.capacity);
    frame = {};
}

} // namespace pr_impl
