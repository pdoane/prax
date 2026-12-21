// What the writers' tests share: a rasterizer, and pictures recorded in a call.

#pragma once

#include "pr/draw.h"
#include "pr/draw_picture.h"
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

// A picture that `record` records, released with the value.
struct Picture {
    const PrDrawPicture* picture;

    template <typename Fn>
    explicit Picture(Fn record) {
        PrDrawRecorder* recorder = prDrawRecorderCreate();
        prDrawRecorderBegin(recorder);
        record(recorder);
        picture = prDrawRecorderFinish(recorder);
        prDrawRecorderDestroy(recorder);
    }
    ~Picture() { prDrawPictureRelease(picture); }
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;

    // Returns a page of the picture on a sheet of `extent`.
    PrDrawWriterPage page(PrVec2 extent, PrRect bleed = {}, PrRect trim = {}) const {
        return PrDrawWriterPage{.play = {.picture = picture}, .extent = extent, .bleed = bleed, .trim = trim};
    }
};

// Fills a rect with a color.
inline void rect(PrDrawRecorder* recorder, PrRect r, PrColor color) {
    PrDrawGeometry g = prDrawGeometryRect(r);
    prDrawShape(recorder, g, PrDrawPaint{.color = prColor16FromColor(color)});
}

} // namespace draw_writer_test

} // namespace pr_impl

PR_ASSUME_NONNULL_END
