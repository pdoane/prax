// Limits: drawings whose parameters a page controls, set far past what content usually asks, which a renderer draws at
// a cost that the parameter does not grow, or within a limit that it defines: blurs, shadows and morphology of any
// size, filters over whole drawings, gradients of crowded stops, deep and repeated nesting of scopes, lists and keyed
// layers, huge paths and patterns, what reaches past what a renderer holds at full resolution, glyphs that paint
// themselves past the color atlas, in long palettes and at huge sizes, and kinds of draws that interleave in thousands.

#include "examples/draw_features/limits.h"

#include "pr/array.h"
#include "pr/draw_filter.h"
#include "pr/draw_list.h"
#include "pr/font.h"
#include "pr/path.h"

#include "examples/draw_features/drawing.h"
#include "examples/draw_features/workloads.h"

namespace drawings {

using namespace pr;

namespace {

// A group whose blur reaches far past the drawing, so that its layer draws at a lower resolution, in bounded memory.
// The squares spread to almost nothing.
void farBlur(PrDrawList* list, float width, float height, double) {
    const float sigmas[] = {2000, 100000};
    for (uint32_t i = 0; i < 2; ++i) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        PrDrawFilterNode blur{};
        blur.kind = PrDrawFilterKind_Blur;
        blur.inputs[0] = PrDrawFilterInput_Source;
        blur.blur.sigma = PrVec2{sigmas[i], sigmas[i]};
        prDrawFilterBuilderAdd(builder, &blur);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        PrDrawLayer group = prDrawLayerDefault();
        group.filter = filter;
        prDrawPushLayer(list, &group);
        float left = width * (0.15f + 0.5f * float(i));
        prDrawShape(list, prDrawGeometryRect(PrRect{left, height * 0.3f, left + width * 0.2f, height * 0.7f}),
            {.color = PrColor{0, 0, 0, 1}});
        prDrawPop(list);
        prDrawFilterRelease(filter);
    }
}

// An image of a list whose tile is larger than the largest texture, which draws at the largest size.
void hugeListSource(PrDrawList* list, float width, float height, double) {
    PrDrawList* inner = prDrawListCreate();
    prDrawShape(inner, prDrawGeometryRect(PrRect{0, 0, 1, 1}), {.color = PrColor{0.85f, 0.25f, 0.2f, 1}});
    prDrawShape(inner, prDrawGeometryRect(PrRect{0.25f, 0.25f, 0.75f, 0.75f}), {.color = PrColor{0.2f, 0.45f, 0.85f, 1}});
    const PrDrawList* drawn = prDrawListFreeze(inner);
    PrDrawSource source = prDrawSourceList(drawn, PrRect{0, 0, 1, 1});
    PrDrawBrush brush = prDrawBrushImage(source, PrRect{0, 0, 20000, 20000}, PrDrawSampling_Linear);
    prDrawShape(list, prDrawGeometryRect(PrRect{0, 0, width, height}), {.brush = &brush});
    prDrawListRelease(drawn);
}

// ---------------------------------------------------------------------------------------------------------------------
// Filters over the whole drawing

// Draws the page content that the filters below act on, over a gradient.
void filteredBackdrop(PrDrawList* list, float width, float height) {
    const PrDrawColorStop stops[] = {
        {.offset = 0, .color = prColor16FromColor(kPurple)},
        {.offset = 0.5f, .color = prColor16FromColor(kGold)},
        {.offset = 1, .color = prColor16FromColor(kTeal)},
    };
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{width, height}, stops, 3);
    prDrawShape(list, prDrawGeometryRect(PrRect{0, 0, width, height}), {.brush = &brush});
    pageContent(list, PrRect{20, 20, width - 20, height - 20});
}

// Pushes a layer over the whole drawing, filtered by what the builder holds, which it consumes.
void pushFiltered(PrDrawList* list, PrDrawFilterBuilder* builder, float width, float height) {
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawLayer group = prDrawLayerDefault();
    group.bounds = PrRect{0, 0, width, height};
    group.filter = filter;
    prDrawPushLayer(list, &group);
    prDrawFilterRelease(filter);
}

// Appends to `in` a chain of `count` steps that read their input at the pixel and do not merge into one another, and
// returns the chain's result.
PrDrawFilterInput pointTail(PrDrawFilterBuilder* builder, PrDrawFilterInput in, uint32_t count) {
    static const float table[] = {0, 0.3f, 0.5f, 0.9f, 1};
    for (uint32_t k = 0; k < count; ++k) {
        PrDrawFilterNode n = filterNode(PrDrawFilterKind_ColorMatrix);
        n.inputs[0] = in;
        switch (k % 4) {
            case 0:
                n.kind = PrDrawFilterKind_ComponentTransfer;
                for (PrDrawTransfer& t : n.transfer)
                    t = PrDrawTransfer{.kind = PrDrawTransferKind_Gamma, .amplitude = 1, .exponent = 0.8f + 0.05f * float(k)};
                n.transfer[3] = PrDrawTransfer{.kind = PrDrawTransferKind_Identity};
                break;
            case 1:
                for (uint32_t r = 0; r < 4; ++r) {
                    for (uint32_t c = 0; c < 5; ++c)
                        n.matrix.m[r][c] = r == 3 ? (c == 3 ? 1.0f : 0.0f) : (c < 3 ? (r == c ? 0.7f : 0.15f) : 0.0f);
                }
                break;
            case 2:
                n.kind = PrDrawFilterKind_ComponentTransfer;
                for (PrDrawTransfer& t : n.transfer)
                    t = PrDrawTransfer{.kind = PrDrawTransferKind_Table, .values = table, .valueCount = 5};
                n.transfer[3] = PrDrawTransfer{.kind = PrDrawTransferKind_Identity};
                break;
            default:
                n.kind = PrDrawFilterKind_Arithmetic;
                n.inputs[1] = PrDrawFilterInput_Source;
                n.k[0] = 0.2f;
                n.k[1] = 0.6f;
                n.k[2] = 0.3f;
                break;
        }
        in = prDrawFilterBuilderAdd(builder, &n);
    }
    return in;
}

// Large drop and inner shadows of boxes over the whole drawing, each overlapping all the others.
void overlappingShadows(PrDrawList* list, float width, float height, double) {
    for (uint32_t i = 0; i < 16; ++i) {
        float inset = 60 + 12 * float(i);
        PrDrawShadow shadow{
            .kind = PrDrawShadowKind(i % 3 == 2 ? PrDrawShadowKind_Inner : PrDrawShadowKind_Drop),
            .shape = prCornerRectRound(PrRect{inset, inset * 0.7f, width - inset, height - inset * 0.7f}, 40 + 4 * float(i)),
            .offset = PrVec2{float(i % 4) * 6, 10},
            .sigma = 20 + 5 * float(i % 5),
        };
        prDrawShadow(list, &shadow, {.color = withAlpha(kInk, .08f)});
    }
}

// Layers over the whole drawing, each filtered by a long chain of steps at the pixel, which fuse into one pass.
void fusedTails(PrDrawList* list, float width, float height, double) {
    for (uint32_t i = 0; i < 4; ++i) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        pointTail(builder, PrDrawFilterInput_Source, 8);
        pushFiltered(list, builder, width, height);
        filteredBackdrop(list, width, height);
        prDrawPop(list);
    }
}

// Layers over the whole drawing, each blurred by the widest sigma that blurs at full resolution, two with a tail.
void fullBlurs(PrDrawList* list, float width, float height, double) {
    for (uint32_t i = 0; i < 4; ++i) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        PrDrawFilterNode blur = filterNode(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{1.95f, 1.95f};
        blur.blur.edge = i % 2 == 0 ? PrImageEdgeMode_None : PrImageEdgeMode_Mirror;
        PrDrawFilterInput in = prDrawFilterBuilderAdd(builder, &blur);
        if (i >= 2)
            pointTail(builder, in, 7);
        pushFiltered(list, builder, width, height);
        filteredBackdrop(list, width, height);
        prDrawPop(list);
    }
}

// Layers over the whole drawing, each filtered by one node that resamples it.
void resampledBy(PrDrawList* list, float width, float height, PrDrawFilterNode node) {
    for (uint32_t i = 0; i < 4; ++i) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        prDrawFilterBuilderAdd(builder, &node);
        pushFiltered(list, builder, width, height);
        filteredBackdrop(list, width, height);
        prDrawPop(list);
    }
}

void wideBlurs(PrDrawList* list, float width, float height, double) {
    PrDrawFilterNode n = filterNode(PrDrawFilterKind_Blur);
    n.blur.sigma = PrVec2{400, 400};
    resampledBy(list, width, height, n);
}

// Layers over the whole drawing, each blurred by a sigma of 400 pixels that extends it past its edges by a mode: the
// pad reaches as far as the halved blur reads, at a cost that the sigma does not grow.
void wideEdgeBlurs(PrDrawList* list, float width, float height, double) {
    const PrImageEdgeMode edges[4] = {
        PrImageEdgeMode_Duplicate, PrImageEdgeMode_Wrap, PrImageEdgeMode_Mirror, PrImageEdgeMode_Duplicate,
    };
    for (uint32_t i = 0; i < 4; ++i) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        PrDrawFilterNode blur = filterNode(PrDrawFilterKind_Blur);
        blur.blur.sigma = PrVec2{400, i == 3 ? 4000.0f : 400.0f};
        blur.blur.edge = edges[i];
        prDrawFilterBuilderAdd(builder, &blur);
        pushFiltered(list, builder, width, height);
        filteredBackdrop(list, width, height);
        prDrawPop(list);
    }
}

void drawingDrops(PrDrawList* list, float width, float height, double) {
    PrDrawFilterNode n = filterNode(PrDrawFilterKind_Shadow);
    n.shadow = PrDrawFilterShadow{.offset = {12, 18}, .sigma = {6, 6}, .color = PR_COLOR16(0, 0, 0, .5f)};
    resampledBy(list, width, height, n);
}

void drawingOffsets(PrDrawList* list, float width, float height, double) {
    PrDrawFilterNode n = filterNode(PrDrawFilterKind_Offset);
    n.offset = PrVec2{3.5f, -2.25f};
    resampledBy(list, width, height, n);
}

// ---------------------------------------------------------------------------------------------------------------------
// Sizes of filters and shadows

// Dilates and erodes rings of squares by a radius in pixels, which costs as much at any radius.
void morphologyBy(PrDrawList* list, float width, float height, float radius) {
    const PrDrawMorphologyOp ops[2] = {PrDrawMorphologyOp_Dilate, PrDrawMorphologyOp_Erode};
    for (uint32_t i = 0; i < 2; ++i) {
        PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
        PrDrawFilterNode node = filterNode(PrDrawFilterKind_Morphology);
        node.morphology = PrDrawFilterMorphology{.radius = PrVec2{radius, radius}, .op = ops[i]};
        prDrawFilterBuilderAdd(builder, &node);
        const PrDrawFilter* filter = prDrawFilterCreate(builder);
        prDrawFilterBuilderDestroy(builder);
        PrDrawLayer group = prDrawLayerDefault();
        group.filter = filter;
        prDrawPushLayer(list, &group);
        float left = width * (0.05f + 0.5f * float(i));
        for (uint32_t k = 0; k < 16; ++k) {
            float x = left + width * 0.4f * float(k % 4) / 4;
            float y = height * (0.1f + 0.8f * float(k / 4) / 4);
            prDrawShape(list, prDrawGeometryRect(PrRect{x, y, x + width * 0.06f, y + height * 0.12f}), {.color = kBlue});
        }
        prDrawPop(list);
        prDrawFilterRelease(filter);
    }
}

void morphology1(PrDrawList* list, float width, float height, double) {
    morphologyBy(list, width, height, 1);
}
void morphology16(PrDrawList* list, float width, float height, double) {
    morphologyBy(list, width, height, 16);
}
void morphology256(PrDrawList* list, float width, float height, double) {
    morphologyBy(list, width, height, 256);
}

// Box shadows of sigmas from a pixel to ten thousand, whose closed form costs alike at any sigma.
void wideShadows(PrDrawList* list, float width, float height, double) {
    const float sigmas[] = {1, 40, 400, 10000};
    for (uint32_t i = 0; i < 4; ++i) {
        float left = width * (0.05f + 0.25f * float(i));
        PrDrawShadow shadow{
            .shape = prCornerRectRound(PrRect{left, height * 0.3f, left + width * 0.15f, height * 0.7f}, 12),
            .sigma = sigmas[i],
        };
        prDrawShadow(list, &shadow, PrDrawPaint{.color = PrColor{0, 0, 0, 0.8f}});
    }
}

// A gradient of a thousand stops, which samples a table of its ramp at any count.
void manyStops(PrDrawList* list, float width, float height, double) {
    Array<PrDrawColorStop> stops(1000);
    for (uint32_t i = 0; i < 1000; ++i) {
        float t = float(i) / 999;
        stops[i] = PrDrawColorStop{.offset = t, .color = prColor16FromColor(PrColor{t, float(i % 2), 1 - t, 1})};
    }
    PrDrawBrush brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{width, height}, stops.data(), stops.count());
    prDrawShape(list, prDrawGeometryRect(PrRect{0, 0, width, height}), {.brush = &brush});
}

void morphology1000(PrDrawList* list, float width, float height, double) {
    morphologyBy(list, width, height, 1000);
}

// Box shadows and shadow filters whose sigmas, spreads and offsets reach from a pixel to millions of them.
void hugeShadows(PrDrawList* list, float width, float height, double) {
    const float sizes[] = {1, 400, 1e4f, 1e7f};
    for (uint32_t i = 0; i < 4; ++i) {
        float left = width * (0.05f + 0.25f * float(i));
        PrRect box{left, height * 0.1f, left + width * 0.15f, height * 0.4f};
        PrDrawShadow shadow{.shape = prCornerRectRound(box, 12), .sigma = sizes[i], .spread = sizes[3 - i]};
        prDrawShadow(list, &shadow, {.color = withAlpha(kInk, 0.8f)});
        shadow.kind = PrDrawShadowKind_Inner;
        shadow.shape = prCornerRectRound(prRectOffset(box, PrVec2{0, height * 0.45f}), 12);
        shadow.spread = -sizes[3 - i];
        prDrawShadow(list, &shadow, {.color = withAlpha(kRed, 0.8f)});
    }
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode n = filterNode(PrDrawFilterKind_Shadow);
    n.shadow = PrDrawFilterShadow{.offset = {1e6f, 1e6f}, .sigma = {1e5f, 3}, .spread = 1e6f, .color = PR_COLOR16(0, 0, 0, .5f)};
    prDrawFilterBuilderAdd(builder, &n);
    pushFiltered(list, builder, width, height);
    prDrawShape(list, prDrawGeometryEllipse(PrVec2{width / 2, height / 2}, PrVec2{60, 40}), {.color = kGold});
    prDrawPop(list);
}

// Filters whose regions and generators reach millions of pixels past the drawing.
void hugeRegions(PrDrawList* list, float width, float height, double) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterNode noise = filterNode(PrDrawFilterKind_Turbulence);
    noise.region = PrRect{-1e7f, -1e7f, 1e7f, 1e7f};
    noise.turbulence = PrDrawFilterTurbulence{.baseFrequency = {0.01f, 0.02f}, .octaves = 1000};
    PrDrawFilterInput in = prDrawFilterBuilderAdd(builder, &noise);
    PrDrawFilterNode blur = filterNode(PrDrawFilterKind_Blur);
    blur.inputs[0] = in;
    blur.blur.sigma = PrVec2{3, 3};
    blur.region = noise.region;
    prDrawFilterBuilderAdd(builder, &blur);
    pushFiltered(list, builder, width, height);
    prDrawShape(list, prDrawGeometryRect(PrRect{10, 10, 20, 20}), {.color = kInk});
    prDrawPop(list);
}

// A gradient of a thousand hard stops, every one of them within one step of its ramp's table, and one of ten thousand
// stops spread across it.
void crowdedStops(PrDrawList* list, float width, float height, double) {
    Array<PrDrawColorStop> stops(10000);
    for (uint32_t i = 0; i < 1000; ++i) {
        float t = 0.5f + 0.003f * float(i / 2) / 500;
        PrColor c = i / 2 % 2 == 0 ? kRed : kBlue;
        stops[i] = PrDrawColorStop{.offset = t, .color = prColor16FromColor(c)};
    }
    PrDrawBrush crowded = prDrawBrushLinear(PrVec2{width * 0.5f - 300, 0}, PrVec2{width * 0.5f + 300, 0}, stops.data(), 1000);
    prDrawShape(list, prDrawGeometryRect(PrRect{0, 0, width, height / 2}), {.brush = &crowded});
    for (uint32_t i = 0; i < 10000; ++i) {
        float t = float(i) / 9999;
        stops[i] = PrDrawColorStop{.offset = t, .color = prColor16FromColor(PrColor{t, float(i % 2), 1 - t, 1})};
    }
    PrDrawBrush spread = prDrawBrushRadial(PrVec2{width / 2, height * 0.75f}, 0, PrVec2{width / 2, height * 0.75f},
        width / 2, stops.data(), 10000);
    prDrawShape(list, prDrawGeometryRect(PrRect{0, height / 2, width, height}), {.brush = &spread});
}

// ---------------------------------------------------------------------------------------------------------------------
// Nesting and repetition

// Scopes nested `depth` deep: transforms, clips and layers in turn, around a square; and `depth` lists that each embed
// the one before, around a circle.
void nestedTo(PrDrawList* list, PrRect square, uint32_t depth) {
    PrDrawLayer faded = prDrawLayerDefault();
    faded.opacity = 0.9999f;
    for (uint32_t i = 0; i < depth; ++i) {
        switch (i % 3) {
            case 0:
                prDrawPushTransform(list, PrDrawTransform{.affine = prDAffine2Translate(0.001, 0.001)});
                break;
            case 1:
                prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryRect(prRectOutset(square, 100))});
                break;
            default:
                prDrawPushLayer(list, &faded);
                break;
        }
    }
    prDrawShape(list, prDrawGeometryRect(square), {.color = kTeal});
    for (uint32_t i = 0; i < depth; ++i)
        prDrawPop(list);
    const PrDrawList* inner = nullptr;
    for (uint32_t i = 0; i < depth; ++i) {
        PrDrawList* r = prDrawListCreate();
        if (inner != nullptr) {
            prDrawEmbed(r, inner, PrDVec2{0.01, 0});
        } else {
            PrVec2 center{square.left + prRectWidth(square) / 2, square.bottom + 80};
            prDrawShape(r, prDrawGeometryEllipse(center, PrVec2{60, 60}), {.color = kRed});
        }
        prDrawListRelease(inner);
        inner = prDrawListFreeze(r);
    }
    prDrawEmbed(list, inner, PrDVec2{0, 0});
    prDrawListRelease(inner);
}

// Scopes and lists nested within the depth that a list holds, which draw, and ten thousand deep, which do not.
void deepNesting(PrDrawList* list, float width, float height, double) {
    nestedTo(list, PrRect{width * 0.1f, height * 0.1f, width * 0.4f, height * 0.5f}, 160);
    nestedTo(list, PrRect{width * 0.6f, height * 0.1f, width * 0.9f, height * 0.5f}, 10000);
}

// Layers nested two hundred deep, each blended so that it takes a surface of its own.
void deepLayers(PrDrawList* list, float width, float height, double) {
    constexpr uint32_t kDepth = 200;
    for (uint32_t i = 0; i < kDepth; ++i) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.blendMode = i % 2 == 0 ? PrDrawBlendMode_Multiply : PrDrawBlendMode_Screen;
        prDrawPushLayer(list, &layer);
        prDrawShape(list, prDrawGeometryRect(PrRect{float(i), float(i), width - float(i), height - float(i)}),
            {.color = withAlpha(i % 2 == 0 ? kGold : kBlue, 0.05f)});
    }
    for (uint32_t i = 0; i < kDepth; ++i)
        prDrawPop(list);
}

// Clips of ellipses and paths nested two hundred deep.
void nestedClips(PrDrawList* list, float width, float height, double) {
    constexpr uint32_t kDepth = 200;
    PrPath* path = prPathCreate();
    for (uint32_t i = 0; i < kDepth; ++i) {
        float f = float(i) / float(kDepth);
        if (i % 2 == 0) {
            prDrawPushClip(list, PrDrawClip{
                .geometry = prDrawGeometryEllipse(PrVec2{width / 2, height / 2},
                    PrVec2{width * (0.6f - 0.2f * f), height * (0.6f - 0.2f * f)}),
            });
        } else {
            prPathClear(path);
            prPathMoveTo(path, PrVec2{width / 2, 0});
            prPathLineTo(path, PrVec2{width, height / 2 + f});
            prPathLineTo(path, PrVec2{width / 2, height});
            prPathLineTo(path, PrVec2{0, height / 2 - f});
            prPathClose(path);
            prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryPath(path, PrPathFillRule_NonZero)});
        }
    }
    prDrawShape(list, prDrawGeometryRect(PrRect{0, 0, width, height}), {.color = kPurple});
    for (uint32_t i = 0; i < kDepth; ++i)
        prDrawPop(list);
    prPathDestroy(path);
}

// Lists that each embed the one before twice, thirty deep: a billion copies of a small square from thirty small lists,
// of which a walk visits the least that a list may (kPrDrawMaxWalkItems), as so few distinct items allow.
void embedFanOut(PrDrawList* list, float width, float height, double) {
    const PrDrawList* inner = nullptr;
    for (uint32_t i = 0; i < 30; ++i) {
        PrDrawList* r = prDrawListCreate();
        if (inner == nullptr) {
            prDrawShape(r, prDrawGeometryRect(PrRect{0, 0, 4, 4}), {.color = withAlpha(kGreen, 0.5f)});
        } else {
            prDrawEmbed(r, inner, PrDVec2{0, 0});
            prDrawEmbed(r, inner, PrDVec2{i % 2 == 0 ? 0.5 : 0, i % 2 == 0 ? 0 : 0.5});
        }
        prDrawListRelease(inner);
        inner = prDrawListFreeze(r);
    }
    prDrawEmbed(list, inner, PrDVec2{double(width) / 3, double(height) / 3});
    prDrawListRelease(inner);
}

// A page's body of a million and a half items, as long as a long document, embedded once in a list that a page embeds,
// as a layout embeds what it painted: distinct content past the least limit of a walk, which draws whole.
void hugeBody(PrDrawList* list, float width, float, double) {
    constexpr uint32_t kItems = 1500000;
    constexpr uint32_t kColumns = 100;
    PrDrawList* r = prDrawListCreate();
    float cell = width / float(kColumns);
    for (uint32_t i = 0; i < kItems; ++i) {
        PrVec2 at{float(i % kColumns) * cell, float(i / kColumns) * cell};
        PrColor color = i % 3 == 0 ? kRed : i % 3 == 1 ? kGreen : kBlue;
        prDrawShape(r, prDrawGeometryRect(PrRect{at.x, at.y, at.x + cell - 1, at.y + cell - 1}), {.color = color});
    }
    const PrDrawList* body = prDrawListFreeze(r);
    r = prDrawListCreate();
    prDrawEmbed(r, body, PrDVec2{0, 0});
    const PrDrawList* scene = prDrawListFreeze(r);
    // The last rows, which draw only if the whole body does, scrolled into view.
    double last = double(kItems / kColumns) * double(cell);
    prDrawEmbed(list, scene, PrDVec2{0, 400 - last});
    prDrawListRelease(scene);
    prDrawListRelease(body);
}

// Five hundred keyed layers under scopes a hundred deep, in lists that embed the one below four times, three deep, each
// embed under scopes a hundred deep and a keyed layer of its own: keys below scopes, many scopes deep, through embeds.
void keyedDepth(PrDrawList* list, float width, float height, double) {
    constexpr uint32_t kKeys = 500;
    constexpr uint32_t kScopes = 100;
    const PrDrawTransform nudge{.affine = prDAffine2Translate(1e-4, 0)};
    PrDrawList* r = prDrawListCreate();
    for (uint32_t i = 0; i < kScopes; ++i)
        prDrawPushTransform(r, nudge);
    for (uint32_t k = 0; k < kKeys; ++k) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.key = 0x1000 + k;
        prDrawPushLayer(r, &layer);
        PrVec2 at{float(k % 25) * 2, float(k / 25) * 2};
        prDrawShape(r, prDrawGeometryRect(PrRect{at.x, at.y, at.x + 1.5f, at.y + 1.5f}), {.color = kBlue});
        prDrawPop(r);
    }
    for (uint32_t i = 0; i < kScopes; ++i)
        prDrawPop(r);
    const PrDrawList* inner = prDrawListFreeze(r);
    for (uint32_t level = 0; level < 3; ++level) {
        r = prDrawListCreate();
        for (uint32_t i = 0; i < kScopes; ++i)
            prDrawPushTransform(r, nudge);
        for (uint32_t e = 0; e < 8; ++e) {
            PrDrawLayer layer = prDrawLayerDefault();
            layer.key = 0x10000 * (level + 1) + e;
            prDrawPushLayer(r, &layer);
            prDrawEmbed(r, inner, PrDVec2{double(e % 2) * 55 * (level + 1), double(e / 2) * 45 * (level + 1)});
            prDrawPop(r);
        }
        for (uint32_t i = 0; i < kScopes; ++i)
            prDrawPop(r);
        prDrawListRelease(inner);
        inner = prDrawListFreeze(r);
    }
    for (uint32_t i = 0; i < 4; ++i)
        prDrawEmbed(list, inner, PrDVec2{double(width) * 0.25 * i + 20, double(height) / 4});
    prDrawListRelease(inner);
}

// Twenty thousand sibling layers, each blended so that it takes a surface of its own.
void manyLayers(PrDrawList* list, float width, float height, double) {
    for (uint32_t i = 0; i < 20000; ++i) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.blendMode = PrDrawBlendMode_Multiply;
        prDrawPushLayer(list, &layer);
        float x = float(i % 200) * width / 200;
        float y = float(i / 200) * height / 100;
        prDrawShape(list, prDrawGeometryEllipse(PrVec2{x + 3, y + 4}, PrVec2{5, 5}),
            {.color = i % 3 == 0 ? kRed : i % 3 == 1 ? kGreen : kBlue});
        prDrawPop(list);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Paths and patterns

// A circle of a radius of ten million pixels whose edge crosses the drawing, a star of fifty thousand points whose
// edges cross one another, and a curve whose control points lie millions of pixels away.
void hugePaths(PrDrawList* list, float width, float height, double) {
    prDrawShape(list, prDrawGeometryEllipse(PrVec2{width / 2, 1e7f + height / 3}, PrVec2{1e7f, 1e7f}), {.color = kTeal});
    PrPath* path = prPathCreate();
    constexpr uint32_t kPoints = 50001;
    for (uint32_t i = 0; i < kPoints; ++i) {
        float a = 2 * kPi * float(i) * 24999 / float(kPoints);
        PrVec2 p{width / 2 + prF32Cos(a) * height * 0.45f, height / 2 + prF32Sin(a) * height * 0.45f};
        if (i == 0)
            prPathMoveTo(path, p);
        else
            prPathLineTo(path, p);
    }
    prPathClose(path);
    prDrawShape(list, prDrawGeometryPath(path, PrPathFillRule_EvenOdd), {.color = withAlpha(kPurple, 0.7f)});
    prPathClear(path);
    prPathMoveTo(path, PrVec2{0, height});
    prPathCubicTo(path, PrVec2{-1e7f, -1e7f}, PrVec2{1e7f, -1e7f}, PrVec2{width, height});
    prPathClose(path);
    prDrawShape(list, prDrawGeometryPath(path, PrPathFillRule_NonZero), {.color = withAlpha(kGold, 0.5f)});
    prPathDestroy(path);
}

// Dashes and dots far shorter than what they pattern: a stroke of a million dashes, borders and decorations a million
// pixels long.
void densePatterns(PrDrawList* list, float width, float height, double) {
    PrPath* path = prPathCreate();
    prPathMoveTo(path, PrVec2{10, 10});
    for (uint32_t i = 0; i < 100; ++i)
        prPathLineTo(path, PrVec2{i % 2 == 0 ? width - 10 : 10, 10 + float(i) * 3});
    static const float dashes[] = {0.01f, 0.01f};
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 1;
    stroke.shape.dashes = dashes;
    stroke.shape.dashCount = 2;
    prDrawShape(list, prDrawGeometryPath(path, PrPathFillRule_NonZero), {.color = kInk, .stroke = &stroke});
    prPathDestroy(path);
    PrDrawBorder border{.shape = prCornerRectRound(PrRect{-1e6f, height * 0.4f, 1e6f, height * 0.6f}, 40)};
    for (uint32_t s = 0; s < 4; ++s)
        border.sides[s] = PrDrawBorderSide{
            .width = 1,
            .style = PrDrawBorderStyle(s % 2 == 0 ? PrDrawBorderStyle_Dashed : PrDrawBorderStyle_Dotted),
            .color = prColor16FromColor(kRed),
        };
    prDrawBorder(list, &border, {});
    const PrDrawDecorationStyle styles[3] = {
        PrDrawDecorationStyle_Dashed, PrDrawDecorationStyle_Dotted, PrDrawDecorationStyle_Wavy,
    };
    for (uint32_t i = 0; i < 3; ++i) {
        PrDrawDecoration line{
            .origin = PrVec2{-1e6f, height * (0.7f + 0.08f * float(i))},
            .length = 2e6f,
            .thickness = 0.5f,
            .style = styles[i],
            .wavelength = 0.5f,
            .amplitude = 2,
        };
        prDrawDecoration(list, &line, {.color = kBlue});
    }
}

// An image brush whose tile is a hundredth of a pixel, repeated across the drawing, and one whose tile is a million
// pixels.
void tinyTiles(PrDrawList* list, float width, float height, double) {
    PrDrawList* inner = prDrawListCreate();
    prDrawShape(inner, prDrawGeometryRect(PrRect{0, 0, 1, 1}), {.color = kGold});
    prDrawShape(inner, prDrawGeometryRect(PrRect{0, 0, 0.5f, 0.5f}), {.color = kBlue});
    const PrDrawList* drawn = prDrawListFreeze(inner);
    PrDrawSource source = prDrawSourceList(drawn, PrRect{0, 0, 1, 1});
    PrDrawBrush tiny = prDrawBrushImage(source, PrRect{0, 0, 0.01f, 0.01f}, PrDrawSampling_Linear);
    tiny.image.tiles.x = PrDrawExtend_Repeat;
    tiny.image.tiles.y = PrDrawExtend_Repeat;
    prDrawShape(list, prDrawGeometryRect(PrRect{0, 0, width / 2, height}), {.brush = &tiny});
    PrDrawBrush huge = prDrawBrushImage(source, PrRect{-5e5f, -5e5f, 5e5f, 5e5f}, PrDrawSampling_Linear);
    huge.image.tiles.x = PrDrawExtend_Reflect;
    huge.image.tiles.y = PrDrawExtend_Reflect;
    prDrawShape(list, prDrawGeometryRect(PrRect{width / 2, 0, width, height}), {.brush = &huge});
    prDrawListRelease(drawn);
}

// Draws `count` glyphs of `font` from `first`, at `size`, in rows across the drawing, with `palette`.
void glyphGrid(PrDrawList* list, const PrFont* font, uint16_t first, uint32_t count, float size, float width,
        float top, const PrFontPalette& palette) {
    Array<PrFontGlyph> glyphs;
    uint32_t across = uint32_t(width / size);
    for (uint32_t i = 0; i < count; ++i) {
        float x = float(i % across) * size;
        float y = top + float(i / across + 1) * size;
        glyphs.push(PrFontGlyph{uint16_t(first + i), PrVec2{x, y}});
    }
    PrFontGlyphRun run{.font = font, .size = size, .glyphs = glyphs.data(), .glyphCount = uint32_t(glyphs.count())};
    run.palette = palette;
    prDrawGlyphs(list, &run, PrVec2{0, 0}, {.color = PrColor{0, 0, 0, 1}});
}

// Every glyph of a color font, each a list of its own, more than the color atlas holds: once its pages are full and the
// plan reads each, a glyph plays its list.
void manyColorGlyphs(PrDrawList* list, float width, float, double) {
    const PrFont* font = fontNamed("Twemoji.ttf");
    uint32_t count = prFontGlyphCount(font);
    count = count > 4000 ? 4000 : count;
    glyphGrid(list, font, 0, count, 12, width, 0, PrFontPalette{});
}

// Color glyphs whose palette replaces its entries a hundred thousand times, each entry many times over, and a palette
// past the font's.
void longPalettes(PrDrawList* list, float width, float, double) {
    const PrFont* font = fontNamed("Twemoji.ttf");
    Array<PrFontPaletteColor> colors;
    for (uint32_t i = 0; i < 100000; ++i)
        colors.push(PrFontPaletteColor{i % 1024, PrColor{float(i % 7) / 7, 0.5f, float(i % 3) / 3, 1}});
    PrFontPalette palette{.index = 1000000, .colors = colors.data(), .colorCount = uint32_t(colors.count())};
    glyphGrid(list, font, 100, 200, 40, width, 0, palette);
}

// Glyphs of ems from a hundred pixels to millions, outlined, in color layers and from a bitmap strike, drawn from their
// outlines and lists, which only their pixels in view cost.
void hugeGlyphs(PrDrawList* list, float, float, double) {
    const char* const fonts[] = {"NotoSans.ttf", "Twemoji.ttf", "NotoColorEmoji.ttf"};
    const float sizes[] = {100, 5000, 2000000};
    for (uint32_t f = 0; f < 3; ++f) {
        const PrFont* font = fontNamed(fonts[f]);
        for (uint32_t k = 0; k < 3; ++k) {
            PrFontGlyph glyph{uint16_t(f == 0 ? prFontCodePointGlyph(font, 'g') : 200 + k), {40 + 300 * float(k), 300}};
            PrFontGlyphRun run{.font = font, .size = sizes[k], .glyphs = &glyph, .glyphCount = 1};
            prDrawGlyphs(list, &run, PrVec2{0, float(f) * 150}, {.color = PrColor{0, 0, 0, 1}});
        }
    }
}

// Thousands of shapes of three kinds in turn, a rounded rectangle, a gradient and a glyph, each over the one before, so
// that their order parts every program's runs; each of the first half in a keyed layer of its own, so a segment of its
// own, and the second half in one list. The draws of a pass stay within a budget however many there are.
void interleavedKinds(PrDrawList* list, float width, float height, double) {
    constexpr uint32_t kItems = 4000;
    constexpr float kSide = 24;
    constexpr float kStep = 10;
    const PrFont* font = fontNamed("NotoSans.ttf");
    const PrDrawColorStop stops[2] = {
        {.offset = 0, .color = prColor16FromColor(kBlue)},
        {.offset = 1, .color = prColor16FromColor(kPurple)},
    };
    uint32_t across = uint32_t((width - kSide) / kStep);
    for (uint32_t i = 0; i < kItems; ++i) {
        float x = float(i % across) * kStep;
        float y = float(i / across) * kStep * 1.5f;
        if (y + kSide > height)
            y = float(i % 7) * kStep;
        PrRect rect{x, y, x + kSide, y + kSide};
        bool keyed = i < kItems / 2;
        if (keyed) {
            PrDrawLayer layer = prDrawLayerDefault();
            layer.key = 0x20000 + i;
            prDrawPushLayer(list, &layer);
        }
        switch (i % 3) {
            case 0:
                prDrawShape(list, prDrawGeometryCornerRect(prCornerRectRound(rect, 6)),
                    {.color = PrColor{0.85f, 0.25f, 0.2f, 0.8f}});
                break;
            case 1: {
                PrDrawBrush brush = prDrawBrushLinear(PrVec2{x, y}, PrVec2{x + kSide, y + kSide}, stops, 2);
                prDrawShape(list, prDrawGeometryRect(rect), {.brush = &brush});
                break;
            }
            default: {
                PrFontGlyph glyph{prFontCodePointGlyph(font, 'A' + i % 26), PrVec2{x, y + kSide}};
                PrFontGlyphRun run{.font = font, .size = kSide, .glyphs = &glyph, .glyphCount = 1};
                prDrawGlyphs(list, &run, PrVec2{0, 0}, {.color = PrColor{0, 0, 0, 1}});
                break;
            }
        }
        if (keyed)
            prDrawPop(list);
    }
}

} // namespace

const Array<Drawing>& limitDrawings() {
    static const Array<Drawing> limits({
        {
            "Huge list image", "An image of a list 20,000 pixels on a side, drawn at the largest texture.",
            hugeListSource,
        },
        {"Morphology radius 1", "Squares dilated and eroded by a pixel.", morphology1},
        {"Morphology radius 16", "Squares dilated and eroded by 16 pixels, at the cost of one.", morphology16},
        {"Morphology radius 256", "Squares dilated and eroded by 256 pixels, at the cost of one.", morphology256},
        {"Wide shadows", "Box shadows of sigmas from 1 to 10,000, at the cost of one.", wideShadows},
        {"Many stops", "A gradient of a thousand stops.", manyStops},
        {
            "Overlapping shadows", "Large drop and inner shadows over the whole drawing, each over all the others.",
            overlappingShadows,
        },
        {"Fused tails", "Layers over the whole drawing, each filtered by eight steps at the pixel.", fusedTails},
        {
            "Full-resolution blurs", "Layers over the whole drawing, blurred by the widest sigma at full resolution.",
            fullBlurs,
        },
        {"Wide blurs", "Layers over the whole drawing, blurred by a sigma of 400 pixels.", wideBlurs},
        {"Drawing drops", "Layers over the whole drawing, each with a drop shadow filter.", drawingDrops},
        {"Drawing offsets", "Layers over the whole drawing, each moved by a fraction of a pixel.", drawingOffsets},
        {"Morphology radius 1000", "Squares dilated and eroded by 1000 pixels, at the cost of one.", morphology1000},
        {"Huge shadows", "Shadows of sigmas, spreads and offsets from a pixel to millions.", hugeShadows},
        {"Huge regions", "Noise of a thousand octaves over a region millions of pixels wide, blurred.", hugeRegions},
        {
            "Crowded stops", "A thousand hard stops within one step of the ramp's table, and ten thousand stops.",
            crowdedStops,
        },
        {"Deep nesting", "Scopes and lists nested 160 deep, which draw, and 10,000 deep, which do not.", deepNesting},
        {"Deep layers", "Blended layers nested two hundred deep.", deepLayers},
        {"Nested clips", "Clips of ellipses and paths nested two hundred deep.", nestedClips},
        {"Embed fan-out", "Lists that embed the one before twice, thirty deep.", embedFanOut},
        {"Keyed depth", "Keyed layers under deep scopes, in lists that embed the one below four times.", keyedDepth},
        {"Many layers", "Twenty thousand sibling layers, each with a surface of its own.", manyLayers},
        {
            "Huge paths", "A circle of radius ten million, a crossing star of 50,000 points and far control points.",
            hugePaths,
        },
        {"Dense patterns", "A million dashes and dots on strokes, borders and decorations.", densePatterns},
        {"Tiny tiles", "An image tile of a hundredth of a pixel repeated, and one a million pixels wide.", tinyTiles},
        {"Far blur", "Blurs that reach thousands and a hundred thousand pixels, drawn at a lower resolution.", farBlur},
        {"Huge body", "A body of a million and a half items embedded once, drawn whole, its last rows in view.", hugeBody},
        {"Many color glyphs", "Thousands of distinct color glyphs, more than the color atlas holds.", manyColorGlyphs},
        {"Long palettes", "Color glyphs in a palette of a hundred thousand replaced entries.", longPalettes},
        {"Huge glyphs", "Outlined, layered and bitmap glyphs of ems up to millions of pixels.", hugeGlyphs},
        {
            "Wide edge blurs", "Layers over the whole drawing, blurred by sigmas of 400 and 4,000 pixels past their edges.",
            wideEdgeBlurs,
        },
        {
            "Interleaved kinds", "Thousands of shapes of three programs in turn, each over the one before, in keyed layers "
                "and in one list.",
            interleavedKinds,
        },
    });
    return limits;
}

} // namespace drawings
