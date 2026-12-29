// What the writers' tests share: a rasterizer, and lists recorded in a call.

#pragma once

#include "pr/draw.h"
#include "pr/draw_list.h"
#include "pr/draw_writer.h"

#include "tools/harness/harness_draw.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;

namespace draw_writer_test {

// Returns the CPU renderer on the memory device that the tests share (harnessRasterizer), for the life of the process.
// The images that a test realizes in the device's cache (harnessMemoryTextures) are its textures.
inline PrDrawRenderer* rasterizer() {
    PrDrawRenderer* renderer = harnessRasterizer();
    REQUIRE(renderer != nullptr);
    return renderer;
}

// A list that `record` records, released with the value.
struct Recorded {
    const PrDrawList* list;

    template <typename Fn>
    explicit Recorded(Fn record) {
        PrDrawList* recording = prDrawListCreate();
        record(recording);
        list = prDrawListFreeze(recording);
    }
    ~Recorded() { prDrawListRelease(list); }
    Recorded(const Recorded&) = delete;
    Recorded& operator=(const Recorded&) = delete;

    // Returns a page of the list on a sheet of `extent`.
    PrDrawWriterPage page(PrVec2 extent, PrRect bleed = {}, PrRect trim = {}) const {
        return PrDrawWriterPage{.play = {.list = list}, .extent = extent, .bleed = bleed, .trim = trim};
    }
};

// Fills a rect with a color.
inline void rect(PrDrawList* list, PrRect r, PrColor color) {
    PrDrawGeometry g = prDrawGeometryRect(r);
    prDrawShape(list, g, PrDrawPaint{.color = prColor16FromColor(color)});
}

} // namespace draw_writer_test

} // namespace pr_impl

PR_ASSUME_NONNULL_END
