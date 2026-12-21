// Pictures that the tests of lib/draw and of its executors render through the planner.

#pragma once

#include "pr/array.h"
#include "pr/draw.h"
#include "pr/draw_filter.h"
#include "pr/draw_picture.h"
#include "pr/draw_plan.h"
#include "pr/draw_play.h"
#include "pr/float16.h"
#include "pr/font.h"
#include "pr/mem.h"
#include "pr/path.h"
#include "pr/texture.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace draw_test {

// The colors of the pictures.
constexpr PrColor kRed{0.86f, 0.20f, 0.18f, 1};
constexpr PrColor kBlue{0.16f, 0.40f, 0.82f, 1};
constexpr PrColor kGreen{0.20f, 0.62f, 0.32f, 0.8f};

// Records a shape, or returns a rectangle with round corners of `radius`.
inline void shape(PrDrawRecorder* recorder, PrDrawGeometry geometry, PrDrawPaint paint) {
    prDrawShape(recorder, geometry, paint);
}
inline PrDrawGeometry roundRect(PrRect r, float radius) {
    PrCorner round = prCornerRound(PrVec2{radius, radius});
    return prDrawGeometryCornerRect(PrCornerRect{r, {round, round, round, round}});
}

// Records a picture of every kind of leaf, scope and layer that the planner lowers in more than one way.
inline const PrDrawPicture* recordFeatures(PrDrawRecorder* recorder, const PrFont* font) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{2.5f, 2.25f, 30.5f, 20.75f}), PrDrawPaint{.color = kRed});
    shape(recorder, roundRect(PrRect{34.3f, 2, 70, 24}, 6), PrDrawPaint{.color = kBlue});
    prDrawPushTransform(recorder, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(PrVec2{90, 14}))),
    });
    shape(recorder, prDrawGeometryEllipse(PrVec2{0, 0}, PrVec2{14, 9}), PrDrawPaint{.color = kGreen});
    prDrawPop(recorder);
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 3;
    shape(recorder, roundRect(PrRect{6, 30, 44, 60}, 8), PrDrawPaint{.color = kBlue, .stroke = &stroke});
    PrDrawStroke hairline = prDrawStrokeDefault();
    hairline.shape.width = 0.5f;
    shape(recorder, prDrawGeometryRect(PrRect{50.5f, 30.5f, 80.5f, 58.5f}),
        PrDrawPaint{.color = kRed, .stroke = &hairline});
    PrDrawGeometry line{.kind = PrDrawGeometryKind_Line};
    line.line.start = PrVec2{86, 32};
    line.line.end = PrVec2{116, 58};
    PrDrawStroke round = stroke;
    round.shape.startCap = round.shape.endCap = PrPathCap_Round;
    shape(recorder, line, PrDrawPaint{.color = kGreen, .stroke = &round});
    // Borders: one area of rectangles, a rounded ring, and dashed sides of two colors.
    PrDrawBorder border{.shape = {{4, 66, 40, 96}, {}}};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 3, .style = PrDrawBorderStyle_Solid, .color = kRed};
    prDrawBorder(recorder, &border, PrDrawPaint{});
    PrCorner corner = prCornerRound(PrVec2{9, 9});
    border.shape = PrCornerRect{{44, 66, 80, 96}, {corner, corner, corner, corner}};
    prDrawBorder(recorder, &border, PrDrawPaint{});
    border.shape = PrCornerRect{{84, 66, 120, 96}, {}};
    border.sides[0].style = PrDrawBorderStyle_Dashed;
    border.sides[1].color = kBlue;
    prDrawBorder(recorder, &border, PrDrawPaint{});
    // Clips: a rectangle, a rounded rectangle and a path.
    PrDrawClip clip{.geometry = roundRect(PrRect{4, 100, 40, 124}, 10)};
    prDrawPushClip(recorder, clip);
    shape(recorder, prDrawGeometryRect(PrRect{0, 96, 60, 130}), PrDrawPaint{.color = kGreen});
    prDrawPop(recorder);
    PrPath* triangle = prPathCreate();
    prPathMoveTo(triangle, PrVec2{44, 100});
    prPathLineTo(triangle, PrVec2{80, 104});
    prPathLineTo(triangle, PrVec2{52, 124});
    prPathClose(triangle);
    PrDrawClip shaped{.geometry = prDrawGeometryPath(triangle, PrPathFillRule_NonZero)};
    prDrawPushClip(recorder, shaped);
    shape(recorder, prDrawGeometryRect(PrRect{40, 96, 84, 128}), PrDrawPaint{.color = kBlue});
    prDrawPop(recorder);
    // Layers: one fill faded, overlapping fills in a surface, and a blend mode.
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.6f;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, roundRect(PrRect{86, 100, 110, 124}, 5), PrDrawPaint{.color = kRed});
    prDrawPop(recorder);
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{4.5f, 130, 30, 150}), PrDrawPaint{.color = kRed});
    shape(recorder, prDrawGeometryRect(PrRect{20, 140, 44, 158}), PrDrawPaint{.color = kBlue});
    prDrawPop(recorder);
    PrDrawPaint multiply{.color = kGreen, .blendMode = PrDrawBlendMode_Multiply};
    shape(recorder, prDrawGeometryEllipse(PrVec2{30, 150}, PrVec2{12, 8}), multiply);
    // A gradient and a decoration.
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = kBlue}};
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{50, 0}, PrVec2{120, 0}, stops, 2);
    shape(recorder, roundRect(PrRect{50, 130, 120, 150}, 4),
        PrDrawPaint{.color = PrColor{1, 1, 1, 1}, .brush = &gradient});
    PrDrawDecoration wavy{
        .origin = {50, 156},
        .length = 70,
        .thickness = 1.5f,
        .style = PrDrawDecorationStyle_Wavy,
        .wavelength = 6,
        .amplitude = 2,
    };
    prDrawDecoration(recorder, &wavy, PrDrawPaint{.color = kBlue});
    // Text, from the atlas or from outlines.
    const char* text = "Planned glyphs";
    PrFontGlyph glyphs[16];
    uint32_t count = 0;
    float x = 4;
    for (const char* c = text; *c != 0; ++c) {
        glyphs[count] = PrFontGlyph{prFontCodePointGlyph(font, uint32_t(*c)), PrVec2{x, 0}};
        x += 7.5f;
        ++count;
    }
    PrFontGlyphRun run{.font = font, .size = 13, .glyphs = glyphs, .glyphCount = count};
    prDrawGlyphs(recorder, &run, PrVec2{0.3f, 176}, PrDrawPaint{.color = PrColor{0.1f, 0.1f, 0.12f, 1}});
    prPathDestroy(triangle);
    return prDrawRecorderFinish(recorder);
}

// Records a picture of nine-slices of a picture's texels that leave part of their destination out: one without its
// center, and one whose copies are spaced apart. It covers 80 by 56 pixels.
inline const PrDrawPicture* recordNineSlices(PrDrawRecorder* recorder) {
    // The source: a frame of 8 units around a center of another color.
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 24, 24}), PrDrawPaint{.color = kBlue});
    shape(recorder, prDrawGeometryRect(PrRect{8, 8, 16, 16}), PrDrawPaint{.color = kRed});
    shape(recorder, prDrawGeometryEllipse(PrVec2{12, 4}, PrVec2{3, 3}), PrDrawPaint{.color = kGreen});
    const PrDrawPicture* framed = prDrawRecorderFinish(recorder);

    prDrawRecorderBegin(recorder);
    PrDrawNineSlice slices{
        .slices = {8, 8, 8, 8},
        .widths = {8, 8, 8, 8},
        .horizontal = PrDrawSliceMode_Stretch,
        .vertical = PrDrawSliceMode_Stretch,
        .center = false,
    };
    PrDrawImageDraw image{
        .source = prDrawSourcePicture(framed, PrRect{0, 0, 24, 24}),
        .destination = PrRect{2.5f, 4, 35, 52},
        .sampling = PrDrawSampling_Linear,
        .slices = &slices,
    };
    prDrawImage(recorder, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    // 20 units between the corners hold two copies 8 wide and three spaces of 4 / 3; 30 hold three and four of 1.5.
    slices.horizontal = slices.vertical = PrDrawSliceMode_Space;
    image.destination = PrRect{40, 4, 76, 50};
    prDrawImage(recorder, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    prDrawPictureRelease(framed);
    return prDrawRecorderFinish(recorder);
}

// Returns a filter of one node, or of `count` nodes, over `region`, empty for the layer's bounds.
inline const PrDrawFilter* filterOf(const PrDrawFilterNode* nodes, uint32_t count, PrRect region = PrRect{}) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderSetRegion(builder, region);
    for (uint32_t i = 0; i < count; ++i)
        prDrawFilterBuilderAdd(builder, &nodes[i]);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}
inline const PrDrawFilter* filterOf(const PrDrawFilterNode& node, PrRect region = PrRect{}) {
    return filterOf(&node, 1, region);
}

// Returns a node of `kind` that reads `input`.
inline PrDrawFilterNode nodeOf(PrDrawFilterKind kind, PrDrawFilterInput input = PrDrawFilterInput_Source) {
    PrDrawFilterNode node{};
    node.kind = kind;
    node.space = PrColorSpace_Srgb;
    node.inputs[0] = input;
    node.inputs[1] = PrDrawFilterInput_Source;
    return node;
}

// Returns a blur of `sigma` in the layer's space.
inline PrDrawFilterNode blurOf(float sigma, PrDrawFilterInput input = PrDrawFilterInput_Source) {
    PrDrawFilterNode node = nodeOf(PrDrawFilterKind_Blur, input);
    node.blur = PrDrawFilterBlur{.sigma = {sigma, sigma}, .edge = PrImageEdgeMode_None};
    return node;
}

// A plane tilted back about its horizontal center line by `radians`, seen from `distance` in front, and placed at
// `center`.
inline PrMatrix4 tiltedPlane(float radians, float distance, PrVec2 center) {
    PrMatrix4 tilt = prMatrix4Rotate(PrVec3{1, 0, 0}, radians);
    PrMatrix4 eye = prMatrix4Perspective(distance);
    PrMatrix4 place = prMatrix4Translate(PrVec3{center.x, center.y, 0});
    PrMatrix4 seen = prMatrix4Concat(&tilt, &eye);
    return prMatrix4Concat(&seen, &place);
}

// Records a layer with `layer`'s effects over `bounds`, around a rounded rectangle and an ellipse that overlap.
inline void layered(PrDrawRecorder* recorder, PrDrawLayer layer, PrRect bounds) {
    layer.bounds = bounds;
    prDrawPushLayer(recorder, &layer);
    float w = prRectWidth(bounds);
    float h = prRectHeight(bounds);
    PrRect inner{bounds.left + w * 0.2f, bounds.top + h * 0.2f, bounds.right - w * 0.3f, bounds.bottom - h * 0.3f};
    shape(recorder, roundRect(inner, 3), PrDrawPaint{.color = kRed});
    PrVec2 center{bounds.left + w * 0.65f, bounds.top + h * 0.65f};
    shape(recorder, prDrawGeometryEllipse(center, PrVec2{w * 0.2f, h * 0.15f}), PrDrawPaint{.color = kBlue});
    prDrawPop(recorder);
}

// Records a picture of every effect of a layer that the planner turns into steps, views and surfaces: filters of each
// kind, wide blurs, drop shadows, folded color matrices, filters in linear light, backdrops, masks, projections,
// rotated filters, layers in sRGB-linear, filter images of pictures, and knockout. It covers 192 by 160 pixels.
inline const PrDrawPicture* recordEffects(PrDrawRecorder* recorder) {
    // A picture that brushes and filter images draw.
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 8, 8}), PrDrawPaint{.color = kGreen});
    shape(recorder, prDrawGeometryEllipse(PrVec2{8, 8}, PrVec2{6, 6}), PrDrawPaint{.color = kRed});
    const PrDrawPicture* tile = prDrawRecorderFinish(recorder);

    prDrawRecorderBegin(recorder);
    // What lies beneath the backdrops: stripes across the whole picture.
    for (uint32_t i = 0; i < 12; ++i) {
        float x = float(i) * 16;
        shape(recorder, prDrawGeometryRect(PrRect{x, 0, x + 8, 160}), PrDrawPaint{.color = PrColor{0.9f, 0.85f, 0.3f, 1}});
    }
    PrDrawLayer layer = prDrawLayerDefault();
    // Blurs: narrow, wide (halved and expanded), and in linear light with an edge mode.
    PrDrawFilterNode blur = blurOf(1.5f);
    layer.filter = filterOf(blur);
    layered(recorder, layer, PrRect{4, 4, 40, 40});
    prDrawFilterRelease(layer.filter);
    blur = blurOf(9);
    layer.filter = filterOf(blur);
    layered(recorder, layer, PrRect{48, 4, 84, 40});
    prDrawFilterRelease(layer.filter);
    blur = blurOf(3);
    blur.space = PrColorSpace_SrgbLinear;
    blur.blur.edge = PrImageEdgeMode_Duplicate;
    layer.filter = filterOf(&blur, 1, PrRect{92, 4, 128, 40});
    layered(recorder, layer, PrRect{92, 4, 128, 40});
    prDrawFilterRelease(layer.filter);
    // A drop shadow, and one wide enough to halve.
    PrDrawFilterNode shadow = nodeOf(PrDrawFilterKind_Shadow);
    shadow.shadow = PrDrawFilterShadow{.offset = {3, 2}, .sigma = {2, 2}, .color = PrColor{0, 0, 0, 0.7f}};
    layer.filter = filterOf(shadow);
    layered(recorder, layer, PrRect{136, 4, 172, 40});
    prDrawFilterRelease(layer.filter);
    shadow.shadow.sigma = PrVec2{6, 6};
    layer.filter = filterOf(shadow);
    layered(recorder, layer, PrRect{4, 48, 40, 84});
    prDrawFilterRelease(layer.filter);
    // Color matrices that compose and fold into the composite, and a transfer between them.
    PrDrawFilterNode colors[3] = {
        nodeOf(PrDrawFilterKind_ColorMatrix), nodeOf(PrDrawFilterKind_ComponentTransfer),
        nodeOf(PrDrawFilterKind_ColorMatrix, 1),
    };
    colors[0].matrix = prDrawColorMatrixHueRotate(1.2f);
    const float table[3] = {0, 0.8f, 1};
    for (PrDrawTransfer& t : colors[1].transfer)
        t = PrDrawTransfer{.kind = PrDrawTransferKind_Identity};
    colors[1].transfer[0] = PrDrawTransfer{.kind = PrDrawTransferKind_Table, .values = table, .valueCount = 3};
    colors[1].inputs[0] = 0;
    colors[2].matrix = prDrawColorMatrixSaturate(0.4f);
    layer.filter = filterOf(colors, 3);
    layered(recorder, layer, PrRect{48, 48, 84, 84});
    prDrawFilterRelease(layer.filter);
    // Morphology wide enough that an executor may run it in passes of its own, an offset merged over the source, a glow
    // and an inner shadow.
    PrDrawFilterNode merged[4] = {
        nodeOf(PrDrawFilterKind_Morphology), nodeOf(PrDrawFilterKind_Offset, 0), nodeOf(PrDrawFilterKind_Merge),
        nodeOf(PrDrawFilterKind_Shadow, 2),
    };
    merged[0].morphology = PrDrawFilterMorphology{.radius = {40, 33}, .op = PrDrawMorphologyOp_Dilate};
    merged[1].offset = PrVec2{3, 3};
    const PrDrawFilterInput order[2] = {1, PrDrawFilterInput_Source};
    merged[2].merge = PrDrawFilterMerge{order, 2};
    merged[3].shadow = PrDrawFilterShadow{.sigma = {2, 2}, .spread = 1, .color = PrColor{0.2f, 0.9f, 0.2f, 1}};
    layer.filter = filterOf(merged, 4);
    layered(recorder, layer, PrRect{92, 48, 128, 84});
    prDrawFilterRelease(layer.filter);
    PrDrawFilterNode inner = nodeOf(PrDrawFilterKind_Shadow);
    inner.shadow = PrDrawFilterShadow{
        .offset = {2, 2},
        .sigma = {1.5f, 1.5f},
        .color = PrColor{0, 0, 0, 1},
        .inside = true,
    };
    layer.filter = filterOf(inner);
    layered(recorder, layer, PrRect{136, 48, 172, 84});
    prDrawFilterRelease(layer.filter);
    layer.filter = nullptr;
    // A backdrop that blurs what lies beneath, under contents at half opacity.
    PrDrawFilterNode frosted = blurOf(2.5f, PrDrawFilterInput_Source);
    layer.backdrop = filterOf(&frosted, 1, PrRect{4, 92, 40, 128});
    layer.opacity = 0.5f;
    layered(recorder, layer, PrRect{4, 92, 40, 128});
    prDrawFilterRelease(layer.backdrop);
    layer.backdrop = nullptr;
    layer.opacity = 1;
    // Masks: a gradient's alpha, and the inverted luminance of a picture in linear light.
    PrDrawColorStop stops[2] = {{.offset = 0, .color = PrColor{1, 1, 1, 1}}, {.offset = 1, .color = PrColor{1, 1, 1, 0}}};
    PrDrawMask mask{.brush = prDrawBrushLinear(PrVec2{48, 0}, PrVec2{84, 0}, stops, 2), .mode = PrDrawMaskMode_Alpha};
    layer.mask = &mask;
    layered(recorder, layer, PrRect{48, 92, 84, 128});
    PrDrawMask pictured{
        .brush = prDrawBrushImage(prDrawSourcePicture(tile, PrRect{0, 0, 16, 16}), PrRect{92, 92, 128, 128},
            PrDrawSampling_Linear),
        .mode = PrDrawMaskMode_Luminance,
        .space = PrColorSpace_SrgbLinear,
        .invert = true,
    };
    layer.mask = &pictured;
    layered(recorder, layer, PrRect{92, 92, 128, 128});
    layer.mask = nullptr;
    // A plane tilted back, blurred in its plane.
    PrMatrix4 plane = tiltedPlane(0.6f, 80, PrVec2{154, 110});
    layer.projection = &plane;
    PrDrawFilterNode soft = blurOf(1);
    layer.filter = filterOf(soft);
    layered(recorder, layer, PrRect{-18, -18, 18, 18});
    prDrawFilterRelease(layer.filter);
    layer.projection = nullptr;
    // A rotated layer whose filter draws upright in its own space.
    PrDrawTransform turn{
        .affine = prDAffine2Concat(prDAffine2FromAffine2(prAffine2Rotate(0.5f)), prDAffine2Translate(22, 146)),
    };
    prDrawPushTransform(recorder, turn);
    shadow.shadow.sigma = PrVec2{1.5f, 1.5f};
    layer.filter = filterOf(shadow);
    layered(recorder, layer, PrRect{-12, -10, 12, 10});
    prDrawFilterRelease(layer.filter);
    layer.filter = nullptr;
    prDrawPop(recorder);
    // A layer that multiplies in linear light, and a knockout layer.
    layer.space = PrColorSpace_SrgbLinear;
    layer.blendMode = PrDrawBlendMode_Multiply;
    layered(recorder, layer, PrRect{48, 136, 84, 160});
    layer.space = PrColorSpace_Srgb;
    layer.blendMode = PrDrawBlendMode_Normal;
    layer.knockout = true;
    layer.opacity = 0.75f;
    layered(recorder, layer, PrRect{92, 136, 128, 160});
    layer.knockout = false;
    layer.opacity = 1;
    // A filter whose image draws a picture, offset over a flood.
    PrDrawFilterNode imaged[3] = {
        nodeOf(PrDrawFilterKind_Image), nodeOf(PrDrawFilterKind_Flood), nodeOf(PrDrawFilterKind_Composite, 0),
    };
    imaged[0].image = PrDrawFilterImage{
        .source = prDrawSourcePicture(tile, PrRect{0, 0, 16, 16}),
        .rect = PrRect{140, 140, 164, 156},
        .sampling = PrDrawSampling_Linear,
    };
    imaged[1].flood = PrColor{0.3f, 0.3f, 0.9f, 0.5f};
    imaged[2].inputs[1] = 1;
    imaged[2].composite = PrDrawComposite_SourceOver;
    layer.filter = filterOf(imaged, 3, PrRect{136, 136, 172, 160});
    layered(recorder, layer, PrRect{136, 136, 172, 160});
    prDrawFilterRelease(layer.filter);
    prDrawPictureRelease(tile);
    return prDrawRecorderFinish(recorder);
}

// Records a picture of the draws that the planner divides into boxes: large rounded rectangles, ellipses and rings,
// whose middles draw Solid, and rectangles that later opaque ones hide whole or in part, around a draw that reads the
// destination, which nothing is hidden past. It covers 320 by 240 pixels.
inline const PrDrawPicture* recordBoxes(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    constexpr PrColor kGold{0.9f, 0.75f, 0.2f, 1};
    constexpr PrColor kGray{0.5f, 0.5f, 0.5f, 1};
    // Hidden whole, then hidden in part, by the background that follows.
    shape(recorder, prDrawGeometryRect(PrRect{10, 10, 60, 60}), PrDrawPaint{.color = kBlue});
    shape(recorder, prDrawGeometryRect(PrRect{100, 100, 400, 150}), PrDrawPaint{.color = kGold});
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 320, 240}), PrDrawPaint{.color = kGray});
    // Rounded, elliptical and translucent fills with large middles.
    shape(recorder, roundRect(PrRect{10.5f, 10.25f, 150.5f, 110.75f}, 18), PrDrawPaint{.color = kRed});
    shape(recorder, prDrawGeometryEllipse(PrVec2{230, 60}, PrVec2{70, 45}), PrDrawPaint{.color = kGreen});
    PrCorner squircle = prCornerRound(PrVec2{20, 30});
    squircle.shape = 2;
    PrCornerRect squircled{{170, 120, 310, 230}, {squircle, squircle, squircle, squircle}};
    shape(recorder, prDrawGeometryCornerRect(squircled), PrDrawPaint{.color = kBlue});
    const PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = kGold}};
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{10, 120}, PrVec2{150, 230}, stops, 2);
    shape(recorder, roundRect(PrRect{10, 120, 150, 230}, 24), PrDrawPaint{.color = kRed, .brush = &gradient});
    // A thick ring, whose sides draw Solid between its corners.
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 14;
    shape(recorder, roundRect(PrRect{30, 30, 290, 210}, 20), PrDrawPaint{.color = kGold, .stroke = &stroke});
    // A draw that reads the destination, and an opaque rectangle after it, which hides nothing before it.
    shape(recorder, prDrawGeometryRect(PrRect{100, 80, 220, 160}),
        PrDrawPaint{.color = kBlue, .blendMode = PrDrawBlendMode_Multiply});
    shape(recorder, prDrawGeometryRect(PrRect{150, 100, 310, 235}), PrDrawPaint{.color = PrColor{0.2f, 0.2f, 0.2f, 1}});
    return prDrawRecorderFinish(recorder);
}

// Records a picture of turned shapes with large middles over opaque gray, in 240 by 180 pixels: a drop shadow, which is
// left out under its caster, a card with concave corners and a rectangle on it, whose middles draw Solid; and below
// them, upright shadows of a gradient and of a blend mode.
inline const PrDrawPicture* recordTurned(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 240, 180}), PrDrawPaint{.color = PrColor{0.5f, 0.5f, 0.5f, 1}});
    PrDrawTransform turn{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Translate(PrVec2{120, 90}), prAffine2Rotate(0.15f))),
    };
    prDrawPushTransform(recorder, turn);
    PrDrawShadow shadow{.shape = {{-70, -45, 70, 45}, {}}, .offset = {6, 8}, .sigma = 4};
    prDrawShadow(recorder, &shadow, PrDrawPaint{.color = PrColor{0, 0, 0, 0.5f}});
    PrCorner concave = prCornerRound(PrVec2{14, 14});
    concave.shape = -0.5f;
    PrCornerRect card{{-70, -45, 70, 45}, {concave, concave, concave, concave}};
    shape(recorder, prDrawGeometryCornerRect(card), PrDrawPaint{.color = PrColor{0.95f, 0.9f, 0.8f, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{-50, -30, 50, 30}), PrDrawPaint{.color = kGreen});
    prDrawPop(recorder);
    // Shadows that no shadow program paints: a blurred one of a gradient, and an inset sharp one and a blurred one that
    // multiply what lies beneath.
    const PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = kBlue}};
    PrDrawBrush gradient = prDrawBrushLinear(PrVec2{10, 0}, PrVec2{70, 0}, stops, 2);
    PrDrawShadow painted{.shape = {{10, 150, 70, 172}, {}}, .offset = {3, 2}, .sigma = 3};
    prDrawShadow(recorder, &painted, PrDrawPaint{.color = PrColor{1, 1, 1, 1}, .brush = &gradient});
    PrDrawShadow inset{.kind = PrDrawShadowKind_Inner, .shape = {{90, 148, 150, 176}, {}}, .offset = {5, 5}};
    prDrawShadow(recorder, &inset, PrDrawPaint{.color = kBlue, .blendMode = PrDrawBlendMode_Multiply});
    PrDrawShadow multiplied{.shape = {{172, 152, 224, 170}, {}}, .offset = {2, 2}, .sigma = 4};
    prDrawShadow(recorder, &multiplied, PrDrawPaint{.color = kRed, .blendMode = PrDrawBlendMode_Multiply});
    return prDrawRecorderFinish(recorder);
}

// Records a picture of image brushes whose tiles do not extend along an axis, over gray: a 12 by 12 picture of a green
// square in red, filled once into a wider rect upright, turned, turned inside a rounded clip, repeated across alone
// while turned, repeated with gaps of 6 along both axes upright, and filled once into a turned rounded rectangle inside
// two rounded clips. It covers 240 by 120 pixels.
inline const PrDrawPicture* recordTiles(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 12, 12}), PrDrawPaint{.color = PrColor{1, 0, 0, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{3, 3, 9, 9}), PrDrawPaint{.color = kGreen});
    const PrDrawPicture* tile = prDrawRecorderFinish(recorder);
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 240, 120}), PrDrawPaint{.color = PrColor{0.5f, 0.5f, 0.5f, 1}});
    // A fill clipped by a rounded rectangle, or by two, which a mask holds, and then of a rounded rectangle.
    auto fill = [&](PrAffine2 place, PrDrawExtend x, bool clipped, PrVec2 spacing = {}, bool masked = false) {
        prDrawPushTransform(recorder, PrDrawTransform{.affine = prDAffine2FromAffine2(place)});
        if (clipped)
            prDrawPushClip(recorder, PrDrawClip{.geometry = roundRect(PrRect{-20, -20, 20, 20}, 8)});
        if (masked)
            prDrawPushClip(recorder, PrDrawClip{.geometry = roundRect(PrRect{-14, -22, 22, 14}, 10)});
        PrDrawBrush brush = prDrawBrushImage(prDrawSourcePicture(tile, PrRect{0, 0, 12, 12}), PrRect{-10, -10, 14, 14},
            PrDrawSampling_Linear);
        brush.image.tiles.x = x;
        brush.image.tiles.y = spacing.y > 0 ? PrDrawExtend_Repeat : PrDrawExtend_None;
        brush.image.tiles.spacing = spacing;
        PrDrawGeometry geometry = masked ? roundRect(PrRect{-24, -24, 24, 24}, 12) : prDrawGeometryRect(PrRect{-24, -24, 24, 24});
        shape(recorder, geometry, PrDrawPaint{.brush = &brush});
        if (masked)
            prDrawPop(recorder);
        if (clipped)
            prDrawPop(recorder);
        prDrawPop(recorder);
    };
    fill(prAffine2Translate(PrVec2{30, 40}), PrDrawExtend_None, false);
    fill(prAffine2Concat(prAffine2Translate(PrVec2{90, 40}), prAffine2Rotate(0.3f)), PrDrawExtend_None, false);
    fill(prAffine2Concat(prAffine2Translate(PrVec2{150, 40}), prAffine2Rotate(0.3f)), PrDrawExtend_None, true);
    fill(prAffine2Concat(prAffine2Translate(PrVec2{120, 95}), prAffine2Rotate(-0.2f)), PrDrawExtend_Repeat, false);
    fill(prAffine2Translate(PrVec2{210, 40}), PrDrawExtend_Repeat, false, PrVec2{6, 6});
    fill(prAffine2Concat(prAffine2Translate(PrVec2{40, 95}), prAffine2Rotate(0.3f)), PrDrawExtend_None, true, {}, true);
    prDrawPictureRelease(tile);
    return prDrawRecorderFinish(recorder);
}

// Records a picture of operators that change what lies beneath where the source is transparent, over opaque blue: Copy
// of opaque red over 0.5 to 3 across, and Clear over 5 to 6.5. It covers 8 by 4 pixels.
inline const PrDrawPicture* recordOperators(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 8, 4}), PrDrawPaint{.color = PrColor{0, 0, 1, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{0.5f, 0, 3, 4}),
        PrDrawPaint{.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Copy});
    shape(recorder, prDrawGeometryRect(PrRect{5, 0, 6.5f, 4}),
        PrDrawPaint{.color = PrColor{1, 0, 0, 1}, .composite = PrDrawComposite_Clear});
    return prDrawRecorderFinish(recorder);
}

// Records a picture of backdrops that invert what lies beneath them, over a background drawn before them: one inside a
// clip, at the left, then one at the right, outside it. It covers 64 by 32 pixels: the backdrops cover 4 to 28 and 36
// to 60 across, 4 to 28 down, and the background lies in kRed around them.
inline const PrDrawPicture* recordBackdrops(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 64, 32}), PrDrawPaint{.color = kRed});
    PrDrawFilterNode invert = nodeOf(PrDrawFilterKind_ColorMatrix, PrDrawFilterInput_Backdrop);
    const float matrix[20] = {-1, 0, 0, 0, 1, 0, -1, 0, 0, 1, 0, 0, -1, 0, 1, 0, 0, 0, 1, 0};
    for (uint32_t i = 0; i < 20; ++i)
        invert.matrix.m[i / 5][i % 5] = matrix[i];
    PrDrawLayer layer = prDrawLayerDefault();
    layer.backdrop = filterOf(invert);
    PrDrawClip clip{.geometry = prDrawGeometryRect(PrRect{4, 4, 28, 28})};
    prDrawPushClip(recorder, clip);
    layer.bounds = PrRect{0, 0, 32, 32};
    prDrawPushLayer(recorder, &layer);
    prDrawPop(recorder);
    prDrawPop(recorder);
    layer.bounds = PrRect{36, 4, 60, 28};
    prDrawPushLayer(recorder, &layer);
    prDrawPop(recorder);
    prDrawFilterRelease(layer.backdrop);
    return prDrawRecorderFinish(recorder);
}

// A picture of a scroll container whose content is taller than its clip, and a translucent layer of two shapes beside
// it, which a test plays scrolled by the scroll scope's key. It covers 96 by 64 pixels.
struct ScrolledScene {
    static constexpr uint64_t kScroll = 7;
    const PrDrawPicture* picture = nullptr;
    PrDrawValue scrolled{};

    explicit ScrolledScene(PrDrawRecorder* recorder) {
        prDrawRecorderBegin(recorder);
        prDrawPushClip(recorder, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{4, 4, 52, 60})});
        prDrawPushScroll(recorder, kScroll, PrRect{0, 0, 0, 200});
        for (uint32_t i = 0; i < 12; ++i) {
            float y = float(i) * 14;
            shape(recorder, roundRect(PrRect{6.5f, y + 5, 40, y + 15}, 4), PrDrawPaint{.color = i % 2 != 0 ? kRed : kBlue});
            shape(recorder, prDrawGeometryEllipse(PrVec2{46, y + 10}, PrVec2{4, 3}), PrDrawPaint{.color = kGreen});
        }
        prDrawPop(recorder);
        prDrawPop(recorder);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.6f;
        prDrawPushLayer(recorder, &layer);
        shape(recorder, roundRect(PrRect{58, 8, 86, 40}, 6), PrDrawPaint{.color = kRed});
        shape(recorder, prDrawGeometryEllipse(PrVec2{80, 40}, PrVec2{12, 12}), PrDrawPaint{.color = kBlue});
        prDrawPop(recorder);
        picture = prDrawRecorderFinish(recorder);
        scrolled = PrDrawValue{.key = kScroll, .flags = PrDrawValueFlag_Scroll};
    }

    ~ScrolledScene() { prDrawPictureRelease(picture); }

    // Returns the play of the picture scrolled down by `by` pixels, which stays valid until the next call.
    PrDrawPlay play(double by) {
        scrolled.scroll = PrDVec2{0, by};
        return PrDrawPlay{.picture = picture, .values = &scrolled, .valueCount = 1};
    }
};

// A picture of a keyed layer whose opacity and transform a compositor animates by the values of its key, over a
// background, beside a shape that does not change. It covers 96 by 64 pixels.
struct AnimatedScene {
    static constexpr uint64_t kLayer = 9;
    const PrDrawPicture* picture = nullptr;
    PrDrawValue animated{};

    explicit AnimatedScene(PrDrawRecorder* recorder) {
        prDrawRecorderBegin(recorder);
        shape(recorder, prDrawGeometryRect(PrRect{0, 0, 96, 64}), PrDrawPaint{.color = PrColor{0.9f, 0.9f, 0.8f, 1}});
        shape(recorder, prDrawGeometryEllipse(PrVec2{70, 30}, PrVec2{20, 16}), PrDrawPaint{.color = kGreen});
        PrDrawLayer layer = prDrawLayerDefault();
        layer.isolated = true;
        layer.key = kLayer;
        prDrawPushLayer(recorder, &layer);
        shape(recorder, roundRect(PrRect{8.5f, 8, 40, 36}, 6), PrDrawPaint{.color = kRed});
        shape(recorder, prDrawGeometryEllipse(PrVec2{36, 34}, PrVec2{14, 12}), PrDrawPaint{.color = kBlue});
        prDrawPop(recorder);
        shape(recorder, roundRect(PrRect{60, 44, 90, 60}, 4), PrDrawPaint{.color = kBlue});
        picture = prDrawRecorderFinish(recorder);
        animated = PrDrawValue{.key = kLayer, .flags = PrDrawValueFlag_Opacity | PrDrawValueFlag_Transform};
    }

    ~AnimatedScene() { prDrawPictureRelease(picture); }

    // Returns the play of the picture with the layer at `opacity`, moved by `by`, which stays valid until the next
    // call.
    PrDrawPlay play(float opacity, PrDVec2 by = PrDVec2{0, 0}) {
        animated.opacity = opacity;
        animated.transform = PrDrawTransform{.affine = prDAffine2Translate(by.x, by.y)};
        return PrDrawPlay{.picture = picture, .values = &animated, .valueCount = 1};
    }
};

// Records a picture of draws that add by `composite`, Lighter or PlusLighter, over transparent, each of straight (1,
// 0.5, 0, 0.5): three over 0 to 8 across and one over 8 to 16; then over 16 to 24, two layers that add, each at half
// opacity, around (2, 2, 2) opaque, beyond what an 8-bit surface holds; then over 24 to 32, opaque (0.5, 0.25, 0) added
// onto opaque (0.25, 0.5, 0). It covers 32 by 8 pixels.
inline const PrDrawPicture* recordAdds(PrDrawRecorder* recorder, PrDrawComposite composite) {
    prDrawRecorderBegin(recorder);
    PrDrawPaint paint{.color = PrColor{1, 0.5f, 0, 0.5f}, .composite = composite};
    for (uint32_t i = 0; i < 3; ++i)
        shape(recorder, prDrawGeometryRect(PrRect{0, 0, 8, 8}), paint);
    shape(recorder, prDrawGeometryRect(PrRect{8, 0, 16, 8}), paint);
    for (uint32_t i = 0; i < 2; ++i) {
        PrDrawLayer layer = prDrawLayerDefault();
        layer.opacity = 0.5f;
        layer.composite = composite;
        prDrawPushLayer(recorder, &layer);
        shape(recorder, prDrawGeometryRect(PrRect{16, 0, 24, 8}), PrDrawPaint{.color = PrColor{2, 2, 2, 1}});
        prDrawPop(recorder);
    }
    shape(recorder, prDrawGeometryRect(PrRect{24, 0, 32, 8}), PrDrawPaint{.color = PrColor{0.25f, 0.5f, 0, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{24, 0, 32, 8}),
        PrDrawPaint{.color = PrColor{0.5f, 0.25f, 0, 1}, .composite = composite});
    return prDrawRecorderFinish(recorder);
}

// Records a picture of each blend mode: a circle of a cool gradient over a rectangle of a warm one, in a tile of 24 by
// 24 pixels, six tiles to a row, whose circle reaches into the tile beside it and the one below, inside a rounded clip.
// It covers 144 by 72 pixels.
inline const PrDrawPicture* recordBlendModes(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    const PrDrawColorStop warm[] = {
        {.offset = 0, .color = PrColor{0.95f, 0.75f, 0.2f, 1}},
        {.offset = 0.5f, .color = PrColor{0.9f, 0.3f, 0.35f, 1}},
        {.offset = 1, .color = PrColor{0.25f, 0.2f, 0.6f, 1}},
    };
    const PrDrawColorStop cool[] = {
        {.offset = 0, .color = PrColor{0.1f, 0.7f, 0.9f, 1}},
        {.offset = 1, .color = PrColor{0.2f, 0.9f, 0.3f, 0.8f}},
    };
    for (uint32_t mode = 0; mode < PrDrawBlendMode_Count; ++mode) {
        PrRect tile{24.0f * float(mode % 6), 24.0f * float(mode / 6), 0, 0};
        tile.right = tile.left + 24;
        tile.bottom = tile.top + 24;
        PrDrawBrush back = prDrawBrushLinear(PrVec2{tile.left, 0}, PrVec2{tile.right, 0}, warm, 3);
        shape(recorder, prDrawGeometryRect(tile), PrDrawPaint{.brush = &back});
    }
    prDrawPushClip(recorder, PrDrawClip{.geometry = roundRect(PrRect{1, 1, 143, 71}, 6)});
    for (uint32_t mode = 0; mode < PrDrawBlendMode_Count; ++mode) {
        PrVec2 center{24.0f * float(mode % 6) + 14.5f, 24.0f * float(mode / 6) + 14.25f};
        PrDrawBrush front = prDrawBrushLinear(PrVec2{0, center.y - 12}, PrVec2{0, center.y + 12}, cool, 2);
        shape(recorder, prDrawGeometryEllipse(center, PrVec2{12, 12}),
            PrDrawPaint{.brush = &front, .blendMode = PrDrawBlendMode(mode)});
    }
    prDrawPop(recorder);
    return prDrawRecorderFinish(recorder);
}

// Records a picture of colors beyond what an 8-bit surface holds, over transparent: straight (2, 0, 0, 0.5) over 0 to 8
// across, and over 8 to 16 a layer at half opacity around two rectangles of (3, 0.5, 0) opaque, the second over the
// first, so that the layer needs a surface. It covers 16 by 8 pixels.
inline const PrDrawPicture* recordExtended(PrDrawRecorder* recorder) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 8, 8}), PrDrawPaint{.color = PrColor{2, 0, 0, 0.5f}});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.opacity = 0.5f;
    prDrawPushLayer(recorder, &layer);
    shape(recorder, prDrawGeometryRect(PrRect{8, 0, 16, 8}), PrDrawPaint{.color = PrColor{3, 0.5f, 0, 1}});
    shape(recorder, prDrawGeometryRect(PrRect{10, 0, 16, 8}), PrDrawPaint{.color = PrColor{3, 0.5f, 0, 1}});
    prDrawPop(recorder);
    return prDrawRecorderFinish(recorder);
}

// The texels of a 4 by 4 texture of premultiplied half floats, opaque: (2, 2, 2) in the left half and (0, 1, 0) in the
// right, beyond what an 8-bit texture holds.
inline Array<PrFloat16> hdrTexels() {
    Array<PrFloat16> texels;
    for (uint32_t y = 0; y < 4; ++y) {
        for (uint32_t x = 0; x < 4; ++x) {
            float c[4] = {x < 2 ? 2.0f : 0, x < 2 ? 2.0f : 1, x < 2 ? 2.0f : 0, 1};
            for (float v : c)
                texels.push(prFloat16FromFloat(v));
        }
    }
    return texels;
}

// Records a picture of the 4 by 4 texture, sampled Cubic over 0 to 32 across and 0 to 8 down.
inline const PrDrawPicture* recordCubic(PrDrawRecorder* recorder, const PrTexture* texture) {
    prDrawRecorderBegin(recorder);
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0),
        .destination = PrRect{0, 0, 32, 8},
        .sampling = PrDrawSampling_Cubic,
    };
    prDrawImage(recorder, &image, PrDrawPaint{.color = PrColor{1, 1, 1, 1}});
    return prDrawRecorderFinish(recorder);
}

// Records the 4 by 4 texture over 0 to 16 across and 0 to 8 down, and a picture of (3, 0.5, 0) over 16 to 32, each
// filled by an image brush limited to `limit` (PrDrawImageFill::limit).
inline const PrDrawPicture* recordLimited(PrDrawRecorder* recorder, const PrTexture* texture, float limit) {
    prDrawRecorderBegin(recorder);
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 16, 8}), PrDrawPaint{.color = PrColor{3, 0.5f, 0, 1}});
    const PrDrawPicture* bright = prDrawRecorderFinish(recorder);
    prDrawRecorderBegin(recorder);
    PrDrawBrush textured = prDrawBrushImage(prDrawSourceTexture(texture, PrRect{0, 0, 4, 4}, 0), PrRect{0, 0, 16, 8},
        PrDrawSampling_Nearest);
    textured.image.limit = limit;
    shape(recorder, prDrawGeometryRect(PrRect{0, 0, 16, 8}), PrDrawPaint{.brush = &textured});
    PrDrawBrush pictured = prDrawBrushImage(prDrawSourcePicture(bright, PrRect{0, 0, 16, 8}), PrRect{16, 0, 32, 8},
        PrDrawSampling_Nearest);
    pictured.image.limit = limit;
    shape(recorder, prDrawGeometryRect(PrRect{16, 0, 32, 8}), PrDrawPaint{.brush = &pictured});
    prDrawPictureRelease(bright);
    return prDrawRecorderFinish(recorder);
}

// Returns the pixel (x, y) of a render into RgbaF16 pixels, `extent.x` to a row, as premultiplied floats.
inline PrColor halfPixel(const Array<uint8_t>& bytes, PrUVec2 extent, uint32_t x, uint32_t y) {
    PrFloat16 c[4];
    prMemCopy(c, bytes.data() + (size_t(y) * extent.x + x) * sizeof(c), sizeof(c));
    return PrColor{prFloat16ToFloat(c[0]), prFloat16ToFloat(c[1]), prFloat16ToFloat(c[2]), prFloat16ToFloat(c[3])};
}

} // namespace draw_test

} // namespace pr_impl

PR_ASSUME_NONNULL_END
