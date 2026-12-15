// The storage of AV1 decoding: the budget of bytes that a decoder holds, and the planes of samples that its stages
// write, from the frame that prediction and reconstruction build (CurrFrame) to the picture after its post filters.
//
// A frame of an 8-bit stream holds its samples in 8 bits, and one of a 10- or 12-bit stream in 16 bits. A stage that
// reads or writes samples is written once, as a template on the type of a sample (Av1PlaneView), and chooses the type
// once for a frame from its format.

#pragma once

#include "pr/base.h"
#include "pr/status.h"

#include "av1/src/av1_sequence.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The bytes that a decoder may hold, and how many it holds. An allocation that would hold more fails with Limit before
// it allocates.
struct Av1Budget {
    uint64_t limit;
    uint64_t used;
};

// Counts `bytes` against `budget`. Returns false, and counts nothing, if they do not fit.
bool av1BudgetTake(Av1Budget& budget, uint64_t bytes);

// Returns `bytes` that av1BudgetTake counted.
void av1BudgetGive(Av1Budget& budget, uint64_t bytes);

// The shape of a frame's planes: Y, then U and V unless there is one plane, each chroma plane the luma plane's extent
// shifted right by the subsampling, rounded up, and each sample of `sampleBytes` bytes, 1 or 2.
struct Av1FrameFormat {
    uint32_t planeCount;
    uint32_t subsamplingX;
    uint32_t subsamplingY;
    uint32_t sampleBytes;
};

// Returns the format of the frames of a stream whose color config is `color`.
Av1FrameFormat av1FrameFormat(const PrAv1ColorConfig& color);

// A plane of samples, each of the frame's bit depth in the low bits of a sample of the frame's size, in rows of
// `stride` samples. The plane's `width` by `height` samples cover the area that its stage writes, which may extend past
// the frame's own samples to whole blocks.
struct Av1PlaneBuffer {
    uint8_t* PR_NULLABLE bytes;
    uint32_t stride;                // in samples
    uint32_t width;                 // in samples
    uint32_t height;                // in samples
};

// A view of a plane whose samples are of type `Pixel`, uint8_t or uint16_t, as a stage reads and writes them.
template <typename Pixel>
struct Av1PlaneView {
    Pixel* PR_NULLABLE samples;
    uint32_t stride;                // in samples
    uint32_t width;                 // in samples
    uint32_t height;                // in samples

    Pixel* PR_NONNULL row(uint32_t y) const { return samples + size_t(y) * stride; }
    Pixel* PR_NONNULL at(uint32_t x, uint32_t y) const { return samples + size_t(y) * stride + x; }
};

// Returns a view of `buffer`, whose samples are of type `Pixel`.
template <typename Pixel>
Av1PlaneView<Pixel> av1PlaneView(const Av1PlaneBuffer& buffer) {
    return Av1PlaneView<Pixel>{
        .samples = reinterpret_cast<Pixel*>(buffer.bytes),
        .stride = buffer.stride,
        .width = buffer.width,
        .height = buffer.height,
    };
}

// The planes of a frame, of its format. The frame owns one allocation for all of its planes, which it keeps for a later
// frame that fits it.
struct Av1FrameBuffer {
    Av1PlaneBuffer planes[3];
    Av1FrameFormat format;
    uint8_t* PR_NULLABLE storage;
    uint64_t capacity;              // in bytes
};

// Returns the bytes of the storage of a frame that av1FrameAllocate lays out for the same arguments.
uint64_t av1FrameBytes(uint32_t width, uint32_t height, const Av1FrameFormat& format);

// Lays out the frame's planes for a luma extent of `width` by `height` samples, of `format`. Each plane's rows are
// padded to a multiple of 64 bytes. Reuses the frame's storage if it is large enough, and otherwise replaces it with
// storage that `budget` counts. Returns Limit if the storage does not fit the budget. The samples are not initialized.
PrStatus av1FrameAllocate(Av1FrameBuffer& frame, uint32_t width, uint32_t height, const Av1FrameFormat& format,
    Av1Budget& budget);

// Frees the frame's storage and returns its bytes to `budget`.
void av1FrameFree(Av1FrameBuffer& frame, Av1Budget& budget);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
