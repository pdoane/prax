// Feature drawings for clips, compositing, groups, masks and lists.

#include "examples/draw_features/features_compose.h"

#include "pr/count_of.h"

#include "examples/draw_features/drawing.h"

namespace drawings {

using namespace pr;

namespace {

constexpr PrDrawColorStop kSunset[] = {
    {.offset = 0, .color = PrColor{0.95f, 0.75f, 0.2f, 1}},
    {.offset = 0.5f, .color = PrColor{0.9f, 0.3f, 0.35f, 1}},
    {.offset = 1, .color = PrColor{0.25f, 0.2f, 0.6f, 1}},
};

// Draws diagonal stripes over the rectangle, to show what shows through.
void stripes(PrDrawList* list, PrRect c, PrColor color) {
    prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryRect(c)});
    for (float x = c.left - 200; x < c.right + 200; x += 24) {
        PrVec2 band[] = {{x, c.top}, {x + 12, c.top}, {x + 12 + 200, c.bottom}, {x + 200, c.bottom}};
        drawContour(list, band, 4, true, {.color = color});
    }
    prDrawPop(list);
}

void clips(PrDrawList* list, float width, float height, double) {
    Grid grid{width, height, 3, 2};
    PrRect c = grid.at(0, 30);
    frameCell(list, c);
    prDrawPushClip(list,
        PrDrawClip{.geometry = prDrawGeometryRect(PrRect{c.left + 20, c.top + 60, c.right - 20, c.bottom - 60})});
    stripes(list, c, kBlue);
    prDrawPop(list);

    c = grid.at(1, 30);
    frameCell(list, c);
    PrVec2 center = prRectCenter(c);
    float r = extentOf(c) / 2 - 10;
    PrPath* circle = prPathCreate();
    prPathAddEllipse(circle, center, PrVec2{r, r}, 0);
    prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryPath(circle, PrPathFillRule_NonZero)});
    prPathDestroy(circle);
    PrPath* shape = star(center, r * 1.1f, 5, 2);
    prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryPath(shape, PrPathFillRule_EvenOdd)});
    prPathDestroy(shape);
    stripes(list, c, kBlue);
    prDrawPop(list);
    prDrawPop(list);

    // A clip recorded in a rotated space, with stripes drawn back in the drawing's space through the inverse. Every
    // push nests inside the previous one.
    c = grid.at(2, 30);
    frameCell(list, c);
    center = prRectCenter(c);
    PrAffine2 rotated = prAffine2Concat(prAffine2Rotate(0.3f), prAffine2Translate(center));
    PrAffine2 back = prAffine2Identity();
    prAffine2Invert(rotated, &back);
    prDrawPushTransform(list, PrDrawTransform{.affine = prDAffine2FromAffine2(rotated)});
    prDrawPushClip(list, PrDrawClip{
        .geometry = prDrawGeometryRect(PrRect{-r * 0.7f, -r * 0.7f, r * 0.7f, r * 0.7f}),
        .edges = PrDrawEdges_Aliased,
    });
    prDrawPushTransform(list, PrDrawTransform{.affine = prDAffine2FromAffine2(back)});
    stripes(list, c, kBlue);
    prDrawPop(list);
    prDrawPop(list);
    prDrawPop(list);

    // A target-pixel clip that ignores the rotation in force.
    c = grid.at(3, 30);
    frameCell(list, c);
    center = prRectCenter(c);
    prDrawPushTransform(list, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Rotate(0.6f), prAffine2Translate(center))),
    });
    prDrawPushClip(list, PrDrawClip{
        .geometry = prDrawGeometryRect(PrRect{ c.left + 30, c.top + 30, c.right - 30, c.bottom - 30, }),
        .target = true,
    });
    prDrawShape(list, prDrawGeometryRect(PrRect{-200, -200, 200, 200}), {.color = kGreen});
    stripes(list, PrRect{-200, -200, 200, 200}, kGold);
    prDrawPop(list);
    prDrawPop(list);

    // Shaped corners, and the same shape inset as a padding box clips.
    c = grid.at(4, 30);
    frameCell(list, c);
    prDrawPushClip(list, PrDrawClip{
        .geometry = prDrawGeometryCornerRect(PrCornerRect{
            inset(c, 10),
            {cornerOf(70, 2), cornerOf(30, -1), cornerOf(60, 1), cornerOf(40, 0)},
        }),
    });
    stripes(list, c, kPurple);
    prDrawPop(list);

    c = grid.at(5, 30);
    frameCell(list, c);
    PrCornerRect rounds{inset(c, 10), {cornerOf(80, 1), cornerOf(80, 1), cornerOf(80, 2), cornerOf(80, 2)}};
    const float insets[4] = {10, 30, 20, 50};
    prDrawShape(list, prDrawGeometryCornerRect(rounds), {.color = kGold});
    prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryCornerRect(prCornerRectInset(rounds, insets))});
    stripes(list, c, kTeal);
    prDrawPop(list);
    const char* captions[] = {
        "rect",
        "circle, then an evenodd star",
        "aliased rect in a rotated space",
        "target rect under a rotation",
        "shaped corners",
        "padding box, inset 10 30 20 50 from gold",
    };
    for (uint32_t i = 0; i < 6; ++i)
        grid.captionAt(i, captions[i], 30);
}

// Draws a cell that shows an operator: the blue destination, then the red source composited by the operator where it
// covers, inside an isolated group so that it composites over the blue alone.
void operatorCell(PrDrawList* list, PrRect c, PrDrawComposite op, PrDrawBlendMode blend) {
    prDrawShape(list, prDrawGeometryRect(c), {.color = PrColor{0.85f, 0.85f, 0.85f, 1}});
    PrDrawLayer group = prDrawLayerDefault();
    group.bounds = c;
    group.isolated = true;
    prDrawPushLayer(list, &group);
    float r = extentOf(c) * 0.3f;
    PrVec2 center = prRectCenter(c);
    prDrawShape(list, prDrawGeometryEllipse(PrVec2{center.x - r * 0.4f, center.y - r * 0.4f}, PrVec2{r, r}),
        {.color = withAlpha(kBlue, 0.9f)});
    prDrawShape(list, prDrawGeometryRect(PrRect{
        center.x - r * 0.2f, center.y - r * 0.2f, center.x + r * 1.2f, center.y + r * 1.2f,
    }), {.color = withAlpha(kRed, 0.9f), .composite = op, .blendMode = blend});
    prDrawPop(list);
}

void composites(PrDrawList* list, float width, float height, double) {
    Grid grid{width, height, 5, 3};
    const char* names[] = {
        "source-over",      "clear",          "copy",
        "source-in",        "source-out",     "source-atop",
        "destination-over", "destination-in", "destination-out",
        "destination-atop", "xor",            "lighter",
        "plus-lighter",     "plus-darker",
    };
    static_assert(countOf(names) == PrDrawComposite_Count);
    for (uint32_t op = 0; op < PrDrawComposite_Count; ++op) {
        operatorCell(list, grid.at(op, 10), PrDrawComposite(op), PrDrawBlendMode_Normal);
        grid.captionAt(op, names[op], 10);
    }
}

void blendModes(PrDrawList* list, float width, float height, double) {
    Grid grid{width, height, 5, 4};
    for (uint32_t mode = 0; mode < PrDrawBlendMode_Count; ++mode) {
        PrRect c = grid.at(mode, 8);
        PrDrawBrush back = prDrawBrushLinear(PrVec2{c.left, 0}, PrVec2{c.right, 0}, kSunset, 3);
        prDrawShape(list, prDrawGeometryRect(c), {.brush = &back});
        const PrDrawColorStop cool[] = {
            {.offset = 0, .color = PrColor{0.1f, 0.7f, 0.9f, 1}},
            {.offset = 1, .color = PrColor{0.2f, 0.9f, 0.3f, 1}},
        };
        PrDrawBrush front = prDrawBrushLinear(PrVec2{0, c.top}, PrVec2{0, c.bottom}, cool, 2);
        prDrawShape(list, prDrawGeometryEllipse(prRectCenter(c), PrVec2{extentOf(c) * 0.4f, extentOf(c) * 0.4f}),
            {.brush = &front, .blendMode = PrDrawBlendMode(mode)});
        const char* names[] = {
            "normal",     "multiply",   "screen",     "overlay",
            "darken",     "lighten",    "color-dodge", "color-burn",
            "hard-light", "soft-light", "difference", "exclusion",
            "hard-mix",   "hue",        "saturation", "color",
            "luminosity",
        };
        grid.captionAt(mode, names[mode], 8);
    }
}

void threeCircles(PrDrawList* list, PrRect c, float alpha, PrDrawBlendMode blendMode = PrDrawBlendMode_Normal) {
    PrVec2 center = prRectCenter(c);
    float r = extentOf(c) * 0.25f;
    PrColor colors[] = {kRed, kGreen, kBlue};
    for (uint32_t i = 0; i < 3; ++i) {
        float angle = -kPi / 2 + 2 * kPi * float(i) / 3;
        PrVec2 p{center.x + r * 0.6f * prF32Cos(angle), center.y + r * 0.6f * prF32Sin(angle)};
        prDrawShape(list, prDrawGeometryEllipse(p, PrVec2{r, r}),
            {.color = withAlpha(colors[i], alpha), .blendMode = blendMode});
    }
}

void groups(PrDrawList* list, float width, float height, double) {
    Grid grid{width, height, 4, 2};
    for (uint32_t i = 0; i < 8; ++i)
        stripes(list, grid.at(i, 10), withAlpha(kInk, 0.15f));
    // Translucent shapes against the same shapes opaque in a translucent group.
    threeCircles(list, grid.at(0), 0.5f);
    PrDrawLayer group = prDrawLayerDefault();
    group.opacity = 0.5f;
    prDrawPushLayer(list, &group);
    threeCircles(list, grid.at(1), 1);
    prDrawPop(list);
    // Multiply reaching the stripes beneath, and kept inside an isolated group.
    PrRect c = grid.at(2);
    threeCircles(list, c, 1, PrDrawBlendMode_Multiply);
    group = prDrawLayerDefault();
    group.isolated = true;
    prDrawPushLayer(list, &group);
    threeCircles(list, grid.at(3), 1, PrDrawBlendMode_Multiply);
    prDrawPop(list);
    // Knockout: each translucent circle replaces those before it.
    group = prDrawLayerDefault();
    group.knockout = true;
    prDrawPushLayer(list, &group);
    threeCircles(list, grid.at(4), 0.6f);
    prDrawPop(list);
    // A group blended as a whole, and a group composited destination-out to punch its shape.
    group = prDrawLayerDefault();
    group.blendMode = PrDrawBlendMode_Difference;
    prDrawPushLayer(list, &group);
    threeCircles(list, grid.at(5), 1);
    prDrawPop(list);
    c = grid.at(6);
    PrDrawLayer isolated = prDrawLayerDefault();
    isolated.isolated = true;
    prDrawPushLayer(list, &isolated);
    prDrawShape(list, prDrawGeometryRect(inset(c, 20)), {.color = kGold});
    group = prDrawLayerDefault();
    group.opacity = 0.8f;
    group.composite = PrDrawComposite_DestinationOut;
    prDrawPushLayer(list, &group);
    threeCircles(list, c, 1);
    prDrawPop(list);
    prDrawPop(list);
    // A group bounded to part of what it holds.
    c = grid.at(7);
    group = prDrawLayerDefault();
    group.opacity = 0.9f;
    group.bounds = PrRect{c.left, c.top, (c.left + c.right) / 2, c.bottom};
    prDrawPushLayer(list, &group);
    threeCircles(list, c, 1);
    prDrawPop(list);
    const char* captions[] = {
        "translucent circles",
        "opaque circles, a group at half opacity",
        "multiply reaching the stripes",
        "multiply kept to an isolated group",
        "knockout",
        "a group blended by difference",
        "destination-out through gold",
        "a group bounded to its left half",
    };
    for (uint32_t i = 0; i < 8; ++i)
        grid.captionAt(i, captions[i], 10);
}

void masks(PrDrawList* list, float width, float height, double) {
    Grid grid{width, height, 3, 2};
    const PrTextureSource* card = testCard();
    // An alpha mask fading left to right, and its inversion.
    for (uint32_t i = 0; i < 2; ++i) {
        PrRect c = grid.at(i, 20);
        stripes(list, c, withAlpha(kInk, 0.15f));
        const PrDrawColorStop fade[] = {
            {.offset = 0, .color = withAlpha(kWhite, 1)},
            {.offset = 1, .color = withAlpha(kWhite, 0)},
        };
        PrDrawBrush brush = prDrawBrushLinear(PrVec2{c.left, 0}, PrVec2{c.right, 0}, fade, 2);
        PrDrawMask mask = PrDrawMask{.brush = brush};
        mask.invert = i == 1;
        PrDrawLayer group = prDrawLayerDefault();
        group.mask = &mask;
        prDrawPushLayer(list, &group);
        drawImage(list, card, PrRect{0, 0, 64, 64}, c, PrDrawSampling_Linear, 1);
        prDrawPop(list);
    }
    // A luminance mask of a radial gradient, in sRGB and in linear light.
    for (uint32_t i = 0; i < 2; ++i) {
        PrRect c = grid.at(2 + i, 20);
        const PrDrawColorStop glow[] = {{.offset = 0, .color = kWhite}, {.offset = 1, .color = PrColor{0, 0, 0, 1}}};
        PrDrawBrush brush = prDrawBrushRadial(prRectCenter(c), 0, prRectCenter(c), extentOf(c) / 2, glow, 2);
        PrDrawMask mask = PrDrawMask{.brush = brush};
        mask.mode = PrDrawMaskMode_Luminance;
        mask.space = i == 0 ? PrColorSpace_Srgb : PrColorSpace_SrgbLinear;
        PrDrawLayer group = prDrawLayerDefault();
        group.mask = &mask;
        prDrawPushLayer(list, &group);
        prDrawShape(list, prDrawGeometryRect(c), {.color = kBlue});
        prDrawShape(list, prDrawGeometryRect(inset(c, 40)), {.color = kGold});
        prDrawPop(list);
    }
    // A list as the mask: the motif's alpha, tiled.
    PrRect c = grid.at(4, 20);
    PrDrawSource source = prDrawSourceList(motif(), PrRect{0, 0, 40, 40});
    PrRect tile{c.left, c.top, c.left + 60, c.top + 60};
    PrDrawBrush tiled = prDrawBrushImage(source, tile, PrDrawSampling_Linear);
    tiled.image.tiles.x = PrDrawExtend_Repeat;
    tiled.image.tiles.y = PrDrawExtend_Repeat;
    PrDrawMask mask = PrDrawMask{.brush = tiled};
    PrDrawLayer group = prDrawLayerDefault();
    group.mask = &mask;
    prDrawPushLayer(list, &group);
    PrDrawBrush sunset = prDrawBrushLinear(PrVec2{c.left, c.top}, PrVec2{c.right, c.bottom}, kSunset, 3);
    prDrawShape(list, prDrawGeometryRect(c), {.brush = &sunset});
    prDrawPop(list);
    // A mask with a translucent tint.
    c = grid.at(5, 20);
    const PrDrawColorStop bars[] = {
        {.offset = 0, .color = kWhite},
        {.offset = 0.5f, .color = kWhite},
        {.offset = 0.5f, .color = withAlpha(kWhite, 0)},
        {.offset = 1, .color = withAlpha(kWhite, 0)},
    };
    PrDrawBrush repeating = prDrawBrushLinear(PrVec2{c.left, 0}, PrVec2{c.left + 40, 0}, bars, 4);
    repeating.extend = PrDrawExtend_Repeat;
    mask = PrDrawMask{.brush = repeating};
    mask.brush.opacity = 0.6f;
    group = prDrawLayerDefault();
    group.mask = &mask;
    prDrawPushLayer(list, &group);
    threeCircles(list, c, 1);
    prDrawPop(list);
    const char* captions[] = {
        "alpha mask fading right", "the same inverted",
        "luminance of a radial, sRGB", "the same in linear light",
        "a list tiled as the mask", "repeating bars, 60% tint",
    };
    for (uint32_t i = 0; i < 6; ++i)
        grid.captionAt(i, captions[i], 20);
}

void lists(PrDrawList* list, float width, float height, double) {
    const PrDrawList* drawn = motif();
    // The motif played many times, each under its own transform.
    for (uint32_t i = 0; i < 24; ++i) {
        float angle = 2 * kPi * float(i) / 24;
        float s = 0.6f + 0.05f * float(i % 6);
        PrAffine2 t = prAffine2Concat(prAffine2Concat(prAffine2Translate(PrVec2{-20, -20}), prAffine2Scale(PrVec2{s * 2, s * 2})),
            prAffine2Concat(prAffine2Rotate(angle), prAffine2Translate(PrVec2{
                width * 0.25f + 180 * prF32Cos(angle),
                height * 0.5f + 180 * prF32Sin(angle),
            })));
        prDrawPushTransform(list, PrDrawTransform{.affine = prDAffine2FromAffine2(t)});
        prDrawEmbed(list, drawn, PrDVec2{0, 0});
        prDrawPop(list);
    }
    PrVec2 corner{width * 0.25f - 80, height * 0.5f - 80};
    prDrawPushTransform(list, PrDrawTransform{
        .affine = prDAffine2FromAffine2(prAffine2Concat(prAffine2Scale(PrVec2{4, 4}), prAffine2Translate(corner))),
    });
    prDrawEmbed(list, drawn, PrDVec2{0, 0});
    prDrawPop(list);
    // The motif as a brush: tiles repeating, and reflecting in a rotated space.
    PrRect c{width * 0.55f, 40, width - 40, height / 2 - 20};
    PrDrawBrush brush = prDrawBrushDefault(PrDrawBrushKind_Image);
    brush.image.source = prDrawSourceList(drawn, PrRect{0, 0, 40, 40});
    brush.image.tiles.tile = prRectAt(PrVec2{c.left, c.top}, PrVec2{50, 50});
    brush.image.tiles.spacing = PrVec2{10, 10};
    brush.image.tiles.x = PrDrawExtend_Repeat;
    brush.image.tiles.y = PrDrawExtend_Repeat;
    brush.image.sampling = PrDrawSampling_Linear;
    prDrawShape(list, prDrawGeometryCornerRect(prCornerRectRound(c, 30)), {.brush = &brush});
    c = PrRect{width * 0.55f, height / 2 + 20, width - 40, height - 40};
    brush.image.tiles.tile = PrRect{0, 0, 80, 80};
    brush.image.tiles.spacing = PrVec2{0, 0};
    brush.image.tiles.x = PrDrawExtend_Reflect;
    brush.image.tiles.y = PrDrawExtend_Reflect;
    brush.transform = prAffine2Concat(prAffine2Rotate(0.25f), prAffine2Translate(PrVec2{c.left, c.top}));
    prDrawShape(list, prDrawGeometryEllipse(prRectCenter(c), PrVec2{prRectWidth(c) / 2, prRectHeight(c) / 2}), {.brush = &brush});
    caption(PrRect{0, height - 30, width * 0.5f, height - 12}, "one list embedded in a ring, and at 4x");
    caption(PrRect{width * 0.55f, height / 2 - 18, width - 40, height / 2}, "as a brush: spaced repeats");
    caption(PrRect{width * 0.55f, height - 36, width - 40, height - 18}, "as a brush: rotated reflections");
}

} // namespace

const Array<Drawing>& composeFeatures() {
    static const Array<Drawing> features({
        {"Clips", "Clips of each kind, nested and under transforms.", clips},
        {
            "Composite operators",
            "The red square onto the blue circle by each operator, inside an isolated group.",
            composites,
        },
        {"Blend modes", "A cool gradient circle over a warm gradient by each blend mode.", blendModes},
        {"Groups", "Opacity, isolation, knockout, blending, operators and bounds on groups.", groups},
        {"Masks", "Alpha and luminance masks from gradients and lists.", masks},
        {"Embedded lists", "One list embedded under many transforms, and as a brush.", lists},
    });
    return features;
}

} // namespace drawings
