// Plans built by hand for the executors' tests: surfaces, views and passes as a planner lays them out, whose draw
// passes each draw a pass of one stream, which the tests give draws as the walk gives them (draw_stream.h).

#pragma once

#include "pr/array.h"
#include "pr/draw_plan.h"
#include "pr/path_polyline.h"
#include "pr/span.h"
#include "pr/texture.h"

#include "draw/src/draw_ramps.h"
#include "draw/src/draw_stream.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

// A polyline of closed contours, which it frees.
struct TestPolyline {
    PrPathPolyline polyline{};

    TestPolyline() = default;
    TestPolyline(const TestPolyline&) = delete;
    TestPolyline& operator=(const TestPolyline&) = delete;
    ~TestPolyline() {
        prPathPolylineReset(&polyline);
    }

    // Adds a closed contour of the points.
    TestPolyline& contour(Span<const PrVec2> points) {
        prPathPolylineMoveTo(&polyline, points.first());
        for (PrVec2 point : points.from(1))
            prPathPolylineLineTo(&polyline, point);
        prPathPolylineClose(&polyline);
        return *this;
    }
};

// A plan under construction for an executor of `flags`, and the stream that its draw passes draw. Surface 0 is the
// target. Draws go into the pass begun last (drawPass), under the clips in force (`clip`), which a pass begins open.
struct TestPlan {
    PrUVec2 extent;
    PrPixelFormat format;
    PrDrawStream stream{};
    DrawStreamClip clip{};

    Array<PrDrawPlanSurface> surfaces;
    Array<PrDrawPlanView> views;
    Array<PrDrawPlanPass> passes;
    Array<uint32_t> reads;
    Array<PrDrawPlanStep> steps;
    Array<float> stepData;
    Array<PrDrawPlanPage> pages;
    Array<uint64_t> releases;

    // By draw pass of the plan: its pass of the stream, and the views of the slots that it holds.
    Array<uint32_t> streamPasses;
    Array<Array<uint32_t>> passSlots;

    // The ramps of the gradients that the stream paints.
    DrawRamps* rampCache = drawRampsCreate();

    // What finish() builds.
    Array<uint32_t> slots;
    Array<const PrDrawRampTable*> ramps;
    PrDrawPlan built{};

    TestPlan(PrUVec2 e, PrPixelFormat f, PrDrawExecutorFlags flags) : extent(e), format(f) {
        stream.clear();
        stream.flags = drawStreamFlagsOf(flags);
        surfaces.push(PrDrawPlanSurface{
            .box = PrIRect{0, 0, int32_t(e.x), int32_t(e.y)},
            .kind = PrDrawSurfaceKind_Target,
            .format = PrDrawSurfaceFormat_Target,
            .flags = PrDrawSurfaceFlag_Drawn,
        });
    }

    ~TestPlan() {
        stream.ramps.clear();
        stream.prior.ramps.clear();
        stream.reset();
        drawRampsDestroy(rampCache);
    }

    TestPlan(const TestPlan&) = delete;
    TestPlan& operator=(const TestPlan&) = delete;

    // Adds a surface, and returns it.
    uint32_t surface(PrIRect box, PrDrawSurfaceFormat surfaceFormat = PrDrawSurfaceFormat_Color8,
            PrDrawSurfaceKind kind = PrDrawSurfaceKind_Transient, uint64_t key = 0,
            PrDrawSurfaceFlags flags = PrDrawSurfaceFlag_Drawn) {
        surfaces.push(PrDrawPlanSurface{.box = box, .key = key, .kind = kind, .format = surfaceFormat, .flags = flags});
        return surfaces.count() - 1;
    }

    // Returns a view of the surface, plus one.
    uint32_t view(uint32_t surface, uint32_t under = 0, PrColor16 color = PrColor16{}) {
        views.push(PrDrawPlanView{.surface = surface + 1, .under = under, .color = color});
        return views.count();
    }

    // Begins a draw pass into the surface, whose draws read their destination from the view `snapshot` plus one, if it
    // is not zero. The target's pass renders, last.
    void drawPass(uint32_t surface, PrDrawPassFlags flags = PrDrawPassFlag_Clear, uint32_t snapshot = 0) {
        endPass();
        drawStreamPassBegin(stream);
        streamPasses.push(stream.pass);
        passSlots.push(Array<uint32_t>());
        const PrIRect box = surfaces[surface].box;
        clip = DrawStreamClip{.rect = prRectFromIRect(box), .box = box};
        passes.push(PrDrawPlanPass{
            .surface = surface,
            .snapshot = snapshot,
            .firstRead = reads.count(),
            .kind = PrDrawPassKind_Draw,
            .flags = PrDrawPassFlags(flags | (surface == 0 ? PrDrawPassFlag_Render : 0)),
        });
        if (snapshot != 0)
            read(views[snapshot - 1].surface - 1);
    }

    // Has the pass begun last read the surface, as one that its draws read.
    void read(uint32_t surface) {
        reads.push(surface);
        ++passes[passes.count() - 1].readCount;
    }

    // Returns a slot of the pass begun last that reads the view plus one, sampled through a sampler or read at each
    // pixel, plus one, as the stream names it. The pass reads the view's surface.
    uint32_t slot(uint32_t view, bool sampled = false) {
        passSlots[passSlots.count() - 1].push(view - 1);
        read(views[view - 1].surface - 1);
        return drawStreamSlot(stream, view - 1, sampled);
    }

    // Returns the ink of a color, straight alpha, premultiplied, composited by `composite` and `blendMode`, in linear
    // light if `linear`, over transparent if `knockout`, as the walk composites it (modeOf).
    DrawStreamInk ink(PrColor color, PrDrawComposite composite = PrDrawComposite_SourceOver,
            PrDrawBlendMode blendMode = PrDrawBlendMode_Normal, bool linear = false, bool knockout = false) const {
        const PrColor premultiplied{color.r * color.a, color.g * color.a, color.b * color.a, color.a};
        DrawStreamInk ink = drawStreamInkOf(prColor16FromColor(premultiplied));
        compose(ink, composite, blendMode, linear, knockout);
        return ink;
    }

    // Makes the ink composite by `composite` and `blendMode` (ink).
    void compose(DrawStreamInk& ink, PrDrawComposite composite, PrDrawBlendMode blendMode, bool linear = false,
            bool knockout = false) const {
        const bool rounds = format != PrPixelFormat_RgbaF16;
        ink.mode = PrDrawStreamMode_Blend;
        ink.facts = 0;
        if (linear || knockout || prDrawCompositeReadsDestination(composite, blendMode, rounds)) {
            ink.mode = PrDrawStreamMode_Read;
            ink.facts = uint32_t(composite) << kPrDrawStreamReadOpShift |
                uint32_t(blendMode) << kPrDrawStreamReadModeShift | (linear ? kPrDrawStreamReadLinear : 0) |
                (knockout ? kPrDrawStreamReadKnockout : 0);
        } else if (prDrawCompositeAdds(composite)) {
            ink.mode = PrDrawStreamMode_Add;
        }
    }

    // Returns the ink of the gradient `brush`, whose brush space `fromSurface` maps the pass's pixels to, times
    // `color`, straight alpha, as the walk paints a gradient (gradientInk).
    DrawStreamInk gradient(const PrDrawBrush& brush, PrAffine2 fromSurface = prAffine2Identity(),
            PrColor color = PrColor{1, 1, 1, 1}) {
        PrDrawStreamRampRecord record{};
        REQUIRE(drawStreamGradient(brush, fromSurface, &record));
        const DrawRamp& r = drawRampOf(rampCache, &brush, color);
        return drawStreamRamp(stream, record, r.table, r.pieces, r.pieceCount, r.colors, r.colorCount,
            prColor16FromColor(PrColor{1, 1, 1, 1}));
    }

    // Returns the ink of an Image paint of `image`, whose texels `texels` stretch over `tile` of brush space, which
    // `fromSurface` maps the pass's pixels to, extended past it along each axis as `x` and `y` say, each copy filtered
    // on its own if `clamped`, and sampled by `sampling`, times `color`, premultiplied, as the walk paints an image
    // (imageInk).
    DrawStreamInk image(const PrDrawPlanImage& image, PrRect texels, PrRect tile, PrDrawExtend x, PrDrawExtend y,
            PrDrawSampling sampling, PrColor16 color = prColor16FromColor(PrColor{1, 1, 1, 1}),
            PrAffine2 fromSurface = prAffine2Identity(), bool clamped = false) {
        // The stream holds a reference to the texture of each of its images: one of no device here, which frees nothing
        // of the device's.
        const PrTextureView view{
            .texture = image.texture,
            .format = image.format,
            .alpha = image.alpha,
            .ycbcr = image.ycbcr,
            .extent = image.extent,
            .layer = image.layer,
            .levelCount = image.levelCount,
            .rect = PrRect{0, 0, float(image.extent.x), float(image.extent.y)},
            .changes = image.changes,
        };
        PrTexture* texture = prTextureCreate(nullptr, &view, 0);
        // An image resolved as a plan's prepare resolves it, of the texture as it holds `image`.
        const PrDrawStreamImage streamed{
            .texture = texture,
            .rect = texels,
            .sampling = sampling,
            .changes = image.changes,
            .image = image,
            .texels = texels,
        };
        // The pixels to the points of the tile from (0, 0) to (1, 1).
        const PrDrawStreamSampleRecord record = drawStreamSample(drawStreamTileMap(fromSurface, tile, PrVec2{1, 1}), 0, x, y,
            clamped, sampling);
        const DrawStreamInk ink = drawStreamImage(stream, record, streamed, color);
        prTextureRelease(texture);
        return ink;
    }

    // Draws the coverage over `box` of the pass's pixels, of `record` (none for Solid), in `ink`. Returns false if the
    // stream draws no such coverage alone (drawStreamDraw).
    bool draw(PrIRect box, PrDrawCoverage coverage, const void* PR_NULLABLE record, const DrawStreamInk& ink,
            bool aliased = false) {
        return drawStreamDraw(stream, DrawStreamDraw{box, coverage, record, ink, aliased}, clip);
    }

    template <typename T>
    bool draw(PrIRect box, PrDrawCoverage coverage, const T& record, const DrawStreamInk& ink, bool aliased = false) {
        return draw(box, coverage, static_cast<const void*>(&record), ink, aliased);
    }

    // Fills `box` with a color, straight alpha.
    void fill(PrIRect box, PrColor color) {
        draw(box, PrDrawCoverage_Solid, nullptr, ink(color));
    }

    // Fills the polyline, in the pass's pixels, by `rule`.
    void path(const PrPathPolyline& polyline, PrPathFillRule rule, const DrawStreamInk& ink, bool aliased = false) {
        drawStreamPath(stream, polyline, rule, ink, aliased, clip);
    }

    // Draws atlas entries of the plan's pages.
    void atlas(Span<const PrDrawPlanAtlasEntry> entries, const DrawStreamInk& ink) {
        drawStreamAtlas(stream, entries.data(), entries.count(), ink, clip);
    }

    // Draws the view of `slot` over `box`, times `color`, premultiplied, and times the alpha of the view of `mask`
    // unless it is zero, as `ink` composites (drawStreamView).
    void view(uint32_t slot, PrIRect box, PrColor16 color, const DrawStreamInk& how, uint32_t mask = 0) {
        const PrDrawPlanView& v = views[passSlots[passSlots.count() - 1][slot - 1]];
        const PrDrawSurfaceFormat held = v.surface != 0 ? surfaces[v.surface - 1].format : PrDrawSurfaceFormat_Color8;
        const bool single = held == PrDrawSurfaceFormat_AlphaF16 || held == PrDrawSurfaceFormat_Coverage8;
        drawStreamView(stream, slot, single, box, color, clip, mask, how.mode, how.facts);
    }

    // Clears `box` of the pass's pixels to transparent.
    void clear(PrIRect box) {
        drawStreamClear(stream, box);
    }

    // Cuts the clips to the rectangle of the pass's pixels.
    void clipRect(PrRect rect) {
        clip.rect = prRectIntersect(clip.rect, rect);
        clip.box = prIRectIntersect(clip.box, prIRectRoundOut(clip.rect));
    }

    // Clips to a rounded rectangle, of elliptic corners, in the space that `fromSurface` maps the pass's pixels to, or
    // to what lies outside it.
    void clipShape(const PrDrawPlanCornerRect& shape, PrAffine2 fromSurface, bool invert = false) {
        PrDrawStreamCoverRef cover = drawStreamClipShape(stream, shape, fromSurface);
        cover.kind |= invert ? kPrDrawStreamCoverInvert : 0;
        clip.keys[clip.coverCount] = 0;
        clip.covers[clip.coverCount++] = cover;
    }

    // Clips to a wedge of a border, in the space that `fromSurface` maps the pass's pixels to.
    void clipWedge(const PrDrawPlanWedge& wedge, PrAffine2 fromSurface) {
        clip.keys[clip.coverCount] = 0;
        clip.covers[clip.coverCount++] = drawStreamClipWedge(stream, wedge, fromSurface);
    }

    // Clips by the alpha of the view of a slot of the pass.
    void clipMask(uint32_t slot) {
        clip.keys[clip.coverCount] = slot;
        clip.covers[clip.coverCount++] = PrDrawStreamCoverRef{.source = slot, .kind = PrDrawStreamCover_View};
    }

    // Adds a pass of one step into the surface, of `data`, which reads the surfaces of its inputs' views.
    void stepPass(uint32_t surface, const PrDrawPlanStep& step, Span<const float> data = {}) {
        endPass();
        PrDrawPlanStep copy = step;
        copy.data = stepData.count();
        copy.dataCount = data.count();
        stepData.append(data);
        steps.push(copy);
        passes.push(PrDrawPlanPass{
            .surface = surface,
            .step = steps.count() - 1,
            .stepCount = 1,
            .firstRead = reads.count(),
            .kind = PrDrawPassKind_Step,
            .flags = PrDrawPassFlags(PrDrawPassFlag_Clear | (surface == 0 ? PrDrawPassFlag_Render : 0)),
        });
        for (uint32_t input : copy.inputs) {
            if (input != 0)
                read(views[input - 1].surface - 1);
        }
    }

    // Adds a pass that copies `box` of a surface's pixels into another.
    void copyPass(uint32_t surface, uint32_t from, PrIRect box) {
        endPass();
        passes.push(PrDrawPlanPass{
            .surface = surface,
            .from = from,
            .box = box,
            .firstRead = reads.count(),
            .kind = PrDrawPassKind_Copy,
        });
        read(from);
    }

    // Ends the stream, and returns the plan, of `id`.
    const PrDrawPlan* finish(uint64_t id = 1) {
        endPass();
        drawStreamFinish(stream);
        slots.clear();
        uint32_t drawn = 0;
        for (PrDrawPlanPass& pass : passes) {
            if (pass.kind != PrDrawPassKind_Draw)
                continue;
            const uint32_t streamPass = streamPasses[drawn];
            const DrawStreamPass& p = stream.passes.data[streamPass];
            pass.id = id << 16 | drawn;
            pass.stream = streamPass;
            pass.firstSlot = slots.count();
            pass.slotCount = p.slotCount;
            pass.box = prIRectIntersect(p.bounds, surfaces[pass.surface].box);
            slots.append(passSlots[drawn].span());
            ++drawn;
        }
        ramps.clear();
        for (const DrawStreamRamp& r : stream.ramps.ramps)
            ramps.push(r.table);
        // Each surface's passes, from the first that draws it to the last that reads it.
        for (PrDrawPlanSurface& s : surfaces) {
            s.firstPass = ~0u;
            s.lastPass = 0;
        }
        for (uint32_t i = 0; i < passes.count(); ++i) {
            PrDrawPlanSurface& s = surfaces[passes[i].surface];
            s.firstPass = i < s.firstPass ? i : s.firstPass;
            s.lastPass = i;
            for (uint32_t k = 0; k < passes[i].readCount; ++k) {
                PrDrawPlanSurface& r = surfaces[reads[passes[i].firstRead + k]];
                r.firstPass = i < r.firstPass ? i : r.firstPass;
                r.lastPass = i;
            }
        }
        for (PrDrawPlanSurface& s : surfaces)
            s.firstPass = s.firstPass == ~0u ? 0 : s.firstPass;
        built = PrDrawPlan{
            .id = id,
            .extent = extent,
            .format = format,
            .surfaces = surfaces.data(),
            .surfaceCount = surfaces.count(),
            .viewCount = views.count(),
            .views = views.data(),
            .passes = passes.data(),
            .passCount = passes.count(),
            .readCount = reads.count(),
            .reads = reads.data(),
            .stream = &stream,
            .slotCount = slots.count(),
            .slots = slots.data(),
            .steps = steps.data(),
            .stepCount = steps.count(),
            .stepDataCount = stepData.count(),
            .stepData = stepData.data(),
            .pages = pages.data(),
            .pageCount = pages.count(),
            .rampCount = ramps.count(),
            .ramps = ramps.data(),
            .releaseCount = releases.count(),
            .releases = releases.data(),
        };
        return &built;
    }

private:
    void endPass() {
        if (stream.pass != 0)
            drawStreamPassEnd(stream, 0);
    }
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
