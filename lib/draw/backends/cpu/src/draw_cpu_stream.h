// Streams on the CPU: a pass's instances (pr/draw_stream.h), each drawn as the GPU executor's Generic program computes
// it: its paint times its color times each of its covers' coverage at the pixel, composited by its run's mode. A band
// of rows draws the runs in order, and each run's instances in order, as the GPU draws them.

#pragma once

#include "pr/draw_plan.h"
#include "pr/draw_stream.h"

#include "draw/backends/cpu/src/draw_cpu_pixels.h"
#include "draw/backends/cpu/src/draw_cpu_sample.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The handle of the CPU's white texel, which a Solid instance in a Glyph run reads as its cover
// (prDrawStreamWriteInstances): a coverage of one.
constexpr uint32_t kDrawCpuWhite = ~0u;

// A pass of a stream as the CPU draws it: what it holds; its instances, in the order of their runs, and each run's
// first byte, by run (prDrawStreamWriteInstances); its records, from the pass's recordBase, which name its images and
// ramps by their places in the pass (prDrawStreamWriteRecords); the coverage of its paths' cells (drawCpuStreamCells);
// the views that its slots read, by slot, and the textures of those that Image paints sample, by slot, null for any
// other; the textures of its images, by their places in the pass, null where the frame holds none; and the frame's
// atlas pages.
struct DrawCpuStream {
    const PrDrawStream* stream;
    PrDrawStreamPassData data;
    const uint8_t* instances;
    const uint32_t* firsts;
    const uint8_t* records;
    const float* PR_NULLABLE cells;
    uint32_t cellCount;
    const DrawCpuView* PR_NULLABLE const* PR_NULLABLE views;
    const DrawCpuTexture* PR_NULLABLE const* PR_NULLABLE viewTextures;
    uint32_t viewCount;
    const DrawCpuTexture* PR_NULLABLE const* PR_NULLABLE images;
    const PrDrawPlanPage* PR_NULLABLE pages;
    uint32_t pageCount;
};

// A thread's room for the spans of a band: a span's coverage as floats and in 255ths, and its paint in each form.
struct DrawCpuStreamScratch {
    alignas(32) float coverage[kDrawCpuSpan + kDrawCpuChunk];
    alignas(32) float mask[kDrawCpuSpan + kDrawCpuChunk];
    alignas(32) uint8_t bytes[kDrawCpuSpan + kDrawCpuChunk];
    DrawCpuColors<DrawCpuLowp> lowp;
    DrawCpuColors<DrawCpuHighp> highp;
};

// The floats of a cell's coverage: kPrDrawStreamTileSide rows of kPrDrawStreamTileSide.
constexpr uint32_t kDrawCpuCellFloats = kPrDrawStreamTileSide * kPrDrawStreamTileSide;

// Writes the coverage of each cell of a stream's pass to `out`, kDrawCpuCellFloats for each, in the order of the pass's
// cells, as the GPU executor's Tiles program renders them into their cells.
void drawCpuStreamCells(const PrDrawStreamPassData& pass, float* out);

// Draws the pass's instances that reach `rows` of `target`, which they composite into.
void drawCpuStreamBand(const DrawCpuStream& s, const DrawCpuPixels& target, PrIRect rows, DrawCpuStreamScratch& scratch);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
