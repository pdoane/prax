// The walk that translators share: what it draws natively, lowered and rasterized, through a format that logs its
// hooks.

#include "pr/draw.h"
#include "pr/draw_cpu.h"
#include "pr/draw_filter.h"
#include "pr/draw_list.h"
#include "pr/draw_play.h"
#include "pr/draw_translate.h"
#include "pr/format.h"
#include "pr/gpu_memory.h"
#include "pr/string.h"
#include "pr/string_ops.h"

#include "draw/src/draw_translate.h"
#include "tools/harness/test_files.h"

#include "tools/harness/test.h"

namespace pr_impl {

namespace {

using namespace harness;
using namespace pr;

const char* kindName(PrDrawGeometryKind kind) {
    constexpr const char* kNames[] = {"rect", "corner-rect", "ellipse", "line", "polyline", "path"};
    return kNames[kind];
}

String rectText(PrRect r) {
    return format("{} {} {} {}", r.left, r.top, r.right, r.bottom);
}

// A format that draws everything but knockout layers and HardMix, with linear gradients, and logs each hook as a line.
// Its capabilities are those of every format, unless a test adds to them.
struct Log {
    String text;
    PrDrawTranslateFlags flags = 0;
    uint8_t centerTexel[4] = {}; // the texel at the center of the last image with texels, as RGBA8

    static Log& of(void* PR_NULLABLE context) { return *static_cast<Log*>(context); }

    static String geometry(const PrDrawGeometry* g, PrAffine2 t) {
        String line = kindName(g->kind);
        if (g->kind == PrDrawGeometryKind_Rect)
            line.append(format(" {}", rectText(g->rect)));
        if (!prAffine2IsIdentity(t))
            line.append(format(" at {} {} {} {}", t.a, t.d, t.e, t.f));
        return line;
    }

    static String paint(const PrDrawTranslatePaint* paint) {
        if (paint->brush != nullptr)
            return " brush";
        return format(" color {} {} {} {}", paint->color.r, paint->color.g, paint->color.b, paint->color.a);
    }

    static void fill(void* PR_NULLABLE context, const PrDrawGeometry* g, PrAffine2 t, const PrDrawTranslatePaint* p) {
        of(context).text.append(format("fill {}{}\n", geometry(g, t), paint(p)));
    }

    static void stroke(void* PR_NULLABLE context, const PrDrawGeometry* g, const PrDrawStroke* stroke, PrAffine2 t,
            const PrDrawTranslatePaint* p) {
        of(context).text.append(format("stroke {} width {}{}\n", geometry(g, t), stroke->shape.width, paint(p)));
    }

    static void glyphs(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 t,
            const PrDrawStroke* PR_NULLABLE stroke, const PrDrawTranslatePaint* p) {
        (void)t;
        (void)stroke;
        of(context).text.append(format("glyphs {}{}\n", run->glyphCount, paint(p)));
    }

    static void image(void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect source, PrRect destination,
            PrAffine2 t, PrDrawSampling sampling, const PrDrawTranslatePaint* p) {
        (void)source;
        (void)t;
        (void)sampling;
        const char* held = image->key.texture.id == 0 ? " rendered" : image->pixels.data == nullptr ? " in place" : "";
        if (image->pixels.data != nullptr && image->format == PrPixelFormat_Rgba8) {
            PrUVec2 center{image->pixels.extent.x / 2, image->pixels.extent.y / 2};
            prMemCopy(of(context).centerTexel, image->pixels.data + center.y * image->pixels.stride + center.x * 4, 4);
        }
        of(context).text.append(format("image {}x{} on {} opacity {}{}\n", image->pixels.extent.x,
            image->pixels.extent.y, rectText(destination), p->color.a, held));
    }

    static void shadow(void* PR_NULLABLE context, PrDrawShadowKind kind, PrCornerRect shape, PrCornerRect caster,
            float sigma, PrAffine2 t, const PrDrawTranslatePaint* p) {
        (void)caster;
        (void)t;
        of(context).text.append(format("shadow {} {} sigma {}{}\n", kind == PrDrawShadowKind_Drop ? "drop" : "inner",
            rectText(shape.rect), sigma, paint(p)));
    }

    static void push(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
        Log& log = of(context);
        switch (scope->kind) {
            case PrDrawTranslateScopeKind_Clip:
                log.text.append(format("push clip {}\n", geometry(&scope->clip.geometry, scope->clip.transform)));
                break;
            case PrDrawTranslateScopeKind_Layer:
                log.text.append(format("push layer {} on {}{}{}\n", scope->layer.opacity, rectText(scope->bounds),
                    scope->layer.filter != nullptr ? " filter" : "", scope->layer.backdrop != nullptr ? " backdrop" : ""));
                break;
            case PrDrawTranslateScopeKind_Mask:
                log.text.append(format("push mask{}\n", scope->mask.invert ? " inverted" : ""));
                break;
            default:
                log.text.append(format("push mark {}\n", scope->mark));
                break;
        }
    }

    static void pop(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
        Log& log = of(context);
        if (scope->kind == PrDrawTranslateScopeKind_Mark)
            log.text.append(format("pop mark {} on {}\n", scope->mark, rectText(scope->bounds)));
        else if (scope->kind == PrDrawTranslateScopeKind_Mask)
            log.text.append("pop mask\n");
        else
            log.text.append(scope->kind == PrDrawTranslateScopeKind_Clip ? "pop clip\n" : "pop layer\n");
    }

    static bool linear(const PrDrawBrush* brush) {
        return brush->kind == PrDrawBrushKind_Linear;
    }

    // Applies a filter of blurs alone.
    static bool blurs(const PrDrawFilter* filter, bool backdrop) {
        (void)backdrop;
        for (uint32_t i = 0; i < prDrawFilterNodeCount(filter); ++i) {
            if (prDrawFilterNodes(filter)[i].kind != PrDrawFilterKind_Blur)
                return false;
        }
        return true;
    }

    PrDrawTranslateFormat hooks() {
        return PrDrawTranslateFormat{
            .context = this,
            .caps = PrDrawTranslateCaps{
                .blendModes = ((1u << PrDrawBlendMode_Count) - 1) & ~(1u << PrDrawBlendMode_HardMix),
                .composites = 1u << PrDrawComposite_SourceOver,
                .flags = flags,
                .brush = linear,
                .filter = (flags & PrDrawTranslateFlag_Masks) != 0 ? blurs : nullptr,
            },
            .fill = fill,
            .stroke = stroke,
            .glyphs = glyphs,
            .image = image,
            .shadow = (flags & PrDrawTranslateFlag_Shadows) != 0 ? shadow : nullptr,
            .push = push,
            .pop = pop,
        };
    }
};

// A CPU renderer on a memory device, which rasterizes.
struct Rasterizer {
    PrGpuDevice* device = prGpuMemoryCreate(nullptr);
    PrDrawRenderer* renderer = nullptr;

    Rasterizer() {
        PrDrawExecutor* executor = nullptr;
        REQUIRE(prDrawCpuCreate(device, nullptr, &executor) == PrStatus_Ok);
        REQUIRE(prDrawRendererCreate(executor, nullptr, &renderer) == PrStatus_Ok);
    }
    ~Rasterizer() {
        prDrawRendererDestroy(renderer);
        prGpuDeviceDestroy(device);
    }
    Rasterizer(const Rasterizer&) = delete;
    Rasterizer& operator=(const Rasterizer&) = delete;
};

// Translates the play over a 100 px square, through a format that has `flags`, and returns the log.
String translate(const PrDrawPlay& play, PrDrawRenderer* PR_NULLABLE rasterizer = nullptr, PrDrawTranslateFlags flags = 0) {
    Log log;
    log.flags = flags;
    PrDrawTranslateFormat hooks = log.hooks();
    PrDrawTranslator* translator = prDrawTranslatorCreate(&hooks, rasterizer, 2);
    prDrawTranslatorDraw(translator, &play, prDAffine2Identity(), PrRect{0, 0, 100, 100});
    prDrawTranslatorDestroy(translator);
    return log.text;
}

String translate(const PrDrawList* list, PrDrawRenderer* PR_NULLABLE rasterizer = nullptr, PrDrawTranslateFlags flags = 0) {
    return translate(PrDrawPlay{.list = list}, rasterizer, flags);
}

constexpr PrColor16 kRed = PR_COLOR16(1, 0, 0, 1);

void rect(PrDrawList* list, PrRect r, PrDrawPaint paint = PrDrawPaint{.color = kRed}) {
    PrDrawGeometry g = prDrawGeometryRect(r);
    prDrawShape(list, g, paint);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

TEST_CASE("a translator draws shapes, clips and marks natively, in nesting order") {
    PrDrawList* list = prDrawListCreate();
    PrDrawTransform moved{.affine = prDAffine2Translate(5, 0)};
    prDrawPushTransform(list, moved);
    PrDrawClip clip{.geometry = prDrawGeometryRect(PrRect{0, 0, 50, 50})};
    prDrawPushClip(list, clip);
    prDrawPushMark(list, 7);
    rect(list, PrRect{10, 10, 30, 20});
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 2;
    rect(list, PrRect{10, 30, 30, 40}, PrDrawPaint{.color = kRed, .stroke = &stroke});
    prDrawPop(list);
    prDrawPop(list);
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen) == "push clip rect 0 0 50 50 at 1 1 5 0\n"
        "push mark 7\n"
        "fill rect 10 10 30 20 at 1 1 5 0 color 1 0 0 1\n"
        "stroke rect 10 30 30 40 at 1 1 5 0 width 2 color 1 0 0 1\n"
        "pop mark 7 on 11 10 39 44\n"
        "pop clip\n");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator lowers what the format has no form of, and skips what cannot show") {
    PrDrawList* list = prDrawListCreate();
    // A border of one solid area is one fill; a triangle cap fills its outline in the root's space.
    PrDrawBorder border{.shape = {{10, 10, 40, 40}, {}}};
    for (PrDrawBorderSide& side : border.sides)
        side = PrDrawBorderSide{.width = 2, .style = PrDrawBorderStyle_Solid, .color = kRed};
    prDrawBorder(list, &border, PrDrawPaint{});
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 2;
    stroke.shape.startCap = stroke.shape.endCap = PrPathCap_Triangle;
    PrDrawGeometry line{.kind = PrDrawGeometryKind_Line};
    line.line.start = PrVec2{50, 50};
    line.line.end = PrVec2{60, 50};
    prDrawShape(list, line, PrDrawPaint{.color = kRed, .stroke = &stroke});
    // A transform that collapses the plane, and a rect past the area, draw nothing.
    PrDrawTransform flat{.affine = PrDAffine2{1, 0, 0, 0, 0, 0}};
    prDrawPushTransform(list, flat);
    rect(list, PrRect{0, 0, 10, 10});
    prDrawPop(list);
    rect(list, PrRect{200, 200, 210, 210});
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen) == "fill polyline color 1 0 0 1\n"
        "fill polyline color 1 0 0 1\n");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator snaps snapped edges in the root's space") {
    PrDrawList* list = prDrawListCreate();
    rect(list, PrRect{1.3f, 1.6f, 10.4f, 10.5f}, PrDrawPaint{.color = kRed, .edges = PrDrawEdges_Snapped});
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen) == "fill rect 1 2 10 11 color 1 0 0 1\n");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator rasterizes what it cannot draw, as an image in its first mark") {
    Rasterizer rasterizer;
    PrDrawList* list = prDrawListCreate();
    PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
    prDrawShadow(list, &shadow, PrDrawPaint{.color = kRed});
    // A projected layer, which no format draws.
    PrMatrix4 identity = prMatrix4Identity();
    PrDrawLayer layer = prDrawLayerDefault();
    layer.projection = &identity;
    layer.bounds = PrRect{20, 20, 30, 30};
    prDrawPushLayer(list, &layer);
    prDrawPushMark(list, 3);
    rect(list, PrRect{20, 20, 30, 30});
    prDrawPop(list);
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    String log = translate(frozen, rasterizer.renderer);
    CHECK(prStringStartsWith(log, "image "));
    CHECK(prStringContains(log, "rendered\npush mark 3\nimage 24x24 on 19 19 31 31 opacity 1 rendered\npop mark 3 on"));
    CHECK(!prStringContains(log, "fill"));
    // Without a rasterizer, it draws nothing.
    CHECK(translate(frozen) == "");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator rasterizes a target-space brush in the root's space, wherever the image lies") {
    Rasterizer rasterizer;
    PrDrawList* list = prDrawListCreate();
    // A radial brush, which the format does not paint, about the root's origin: the rect's center lies near the middle
    // of its range in the root's units, but near its start in the image's pixels and past its end at the raster's
    // scale.
    const PrDrawColorStop stops[] = {
        {.offset = 0, .color = PR_COLOR16(1, 0, 0, 1)},
        {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)},
    };
    PrDrawBrush brush = prDrawBrushRadial(PrVec2{0, 0}, 0, PrVec2{0, 0}, 200, stops, 2);
    brush.space = PrDrawBrushSpace_Target;
    PrDrawTransform turned{.affine = prDAffine2FromAffine2(prAffine2Rotate(0.3f))};
    prDrawPushTransform(list, turned);
    PrVec2 at = prAffine2MapPoint(prAffine2Rotate(-0.3f), PrVec2{65, 65});
    rect(list, PrRect{at.x - 5, at.y - 5, at.x + 5, at.y + 5}, PrDrawPaint{.brush = &brush});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    Log log;
    PrDrawTranslateFormat hooks = log.hooks();
    PrDrawTranslator* translator = prDrawTranslatorCreate(&hooks, rasterizer.renderer, 2);
    PrDrawPlay play{.list = frozen};
    prDrawTranslatorDraw(translator, &play, prDAffine2Identity(), PrRect{0, 0, 100, 100});
    prDrawTranslatorDestroy(translator);
    CHECK(prStringStartsWith(log.text, "image 30x30 on 57.5 57.5 72.5 72.5"));
    // About 92 units from the origin, 0.46 of the way from red to blue.
    CHECK(log.centerTexel[0] == doctest::Approx(138).epsilon(0.05));
    CHECK(log.centerTexel[2] == doctest::Approx(117).epsilon(0.05));
    prDrawListRelease(frozen);
}

TEST_CASE("what reads beneath it where the format cannot draw it rasterizes with what lies beneath") {
    Rasterizer rasterizer;
    PrDrawList* list = prDrawListCreate();
    rect(list, PrRect{0, 0, 20, 20});
    rect(list, PrRect{10, 10, 30, 30}, PrDrawPaint{.color = kRed, .blendMode = PrDrawBlendMode_HardMix});
    rect(list, PrRect{40, 40, 50, 50}, PrDrawPaint{.color = kRed, .blendMode = PrDrawBlendMode_Multiply});
    // An isolated layer keeps what it holds from reading beneath it.
    PrDrawLayer layer = prDrawLayerDefault();
    layer.isolated = true;
    prDrawPushLayer(list, &layer);
    rect(list, PrRect{60, 60, 70, 70}, PrDrawPaint{.color = kRed, .blendMode = PrDrawBlendMode_HardMix});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen, rasterizer.renderer) == "image 62x62 on 0 0 31 31 opacity 1 rendered\n"
        "fill rect 40 40 50 50 color 1 0 0 1\n"
        "push layer 1 on 59 59 71 71\n"
        "image 24x24 on 59 59 71 71 opacity 1 rendered\n"
        "pop layer\n");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator decides by the format's capabilities") {
    PrDrawList* list = prDrawListCreate();
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)}};
    PrDrawBrush linear = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    PrDrawBrush conic = prDrawBrushConic(PrVec2{5, 5}, 0, stops, 2);
    rect(list, PrRect{0, 0, 10, 10}, PrDrawPaint{.brush = &linear});
    rect(list, PrRect{0, 0, 10, 10}, PrDrawPaint{.brush = &conic});
    PrDrawDecoration decoration{.origin = {0, 5}, .length = 10, .thickness = 1};
    prDrawDecoration(list, &decoration, PrDrawPaint{.color = kRed});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.knockout = true;
    prDrawPushLayer(list, &layer);
    rect(list, PrRect{0, 0, 10, 10});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    Log log;
    PrDrawTranslateCaps caps = log.hooks().caps;
    PrDrawItems items = prDrawListItems(frozen);
    PrDrawItem item{items.first};
    CHECK(drawTranslateDecide(caps, item) == DrawTranslation_Native);
    item = prDrawItemNext(item);
    CHECK(drawTranslateDecide(caps, item) == DrawTranslation_Rasterized);
    item = prDrawItemNext(item);
    CHECK(drawTranslateDecide(caps, item) == DrawTranslation_Lowered);
    item = prDrawItemNext(item);
    CHECK(drawTranslateDecide(caps, item) == DrawTranslation_Rasterized);
    caps.flags = PrDrawTranslateFlag_Knockout;
    CHECK(drawTranslateDecide(caps, item) == DrawTranslation_Native);
    prDrawListRelease(frozen);
}

TEST_CASE("a translator draws a play's keyed scopes with their values, and its slots' fills") {
    PrDrawList* list = prDrawListCreate();
    rect(list, PrRect{0, 0, 10, 10});
    const PrDrawList* filled = prDrawListFreeze(list);
    list = prDrawListCreate();
    prDrawPushScroll(list, 4, PrRect{0, 0, 100, 100});
    prDrawPushMark(list, 9);
    prDrawEmbed(list, filled, PrDVec2{0, 0});
    prDrawPop(list);
    prDrawPop(list);
    prDrawRegion(list, 3, prDrawGeometryRect(PrRect{0, 0, 50, 50}));
    prDrawSlot(list, 6, PrRect{0, 0, 5, 5});
    const PrDrawList* frozen = prDrawListFreeze(list);
    PrDrawValue scrolled{.key = 4, .flags = PrDrawValueFlag_Scroll, .scroll = PrDVec2{-30, -5}};
    PrDrawSlotFill fill{.key = 6, .play = {.list = filled}};
    PrDrawPlay play{.list = frozen, .values = &scrolled, .valueCount = 1, .slotCount = 1, .slots = &fill};
    CHECK(translate(play) == "push mark 9\n"
        "fill rect 0 0 10 10 at 1 1 30 5 color 1 0 0 1\n"
        "pop mark 9 on 30 5 40 15\n"
        "push clip rect 0 0 5 5\n"
        "fill rect 0 0 10 10 color 1 0 0 1\n"
        "pop clip\n");
    prDrawListRelease(frozen);
    prDrawListRelease(filled);
}

TEST_CASE("a translator draws shadows through a format that has them, in the space their offset moves them to") {
    PrDrawList* list = prDrawListCreate();
    PrDrawTransform scaled{.affine = PrDAffine2{2, 0, 0, 2, 0, 0}};
    prDrawPushTransform(list, scaled);
    PrDrawShadow drop{.shape = {.rect = PrRect{4, 4, 12, 12}}, .offset = PrVec2{1, 1}, .sigma = 2, .spread = 1};
    prDrawShadow(list, &drop, PrDrawPaint{.color = kRed});
    // A non-scaling shadow's offset and blur are in target pixels.
    PrDrawShadow fixed{
        .kind = PrDrawShadowKind_Inner,
        .nonScaling = true,
        .shape = {.rect = PrRect{20, 20, 30, 30}},
        .offset = PrVec2{3, 0},
        .sigma = 4,
    };
    prDrawShadow(list, &fixed, PrDrawPaint{.color = kRed});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen, nullptr, PrDrawTranslateFlag_Shadows) == "shadow drop 4 4 14 14 sigma 2 color 1 0 0 1\n"
        "shadow inner 20 20 30 30 sigma 2 color 1 0 0 1\n");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator lowers a stroke painted with a brush, unless the format strokes with brushes") {
    PrDrawList* list = prDrawListCreate();
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PR_COLOR16(0, 0, 1, 1)}};
    PrDrawBrush linear = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{10, 0}, stops, 2);
    PrDrawStroke stroke = prDrawStrokeDefault();
    stroke.shape.width = 2;
    rect(list, PrRect{10, 10, 30, 20}, PrDrawPaint{.brush = &linear, .stroke = &stroke});
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen) == "fill polyline brush\n");
    CHECK(translate(frozen, nullptr, PrDrawTranslateFlag_BrushedStrokes) == "stroke rect 10 10 30 20 width 2 brush\n");
    prDrawListRelease(frozen);
}

TEST_CASE("a translator draws a layer's filters, backdrop and mask through a format that applies them") {
    Rasterizer rasterizer;
    PrDrawList* list = prDrawListCreate();
    PrDrawFilterNode blur{.kind = PrDrawFilterKind_Blur, .inputs = {PrDrawFilterInput_Backdrop, 0}};
    blur.blur.sigma = PrVec2{2, 2};
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    prDrawFilterBuilderAdd(builder, &blur);
    const PrDrawFilter* filter = prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    PrDrawColorStop stops[2] = {{.offset = 0, .color = kRed}, {.offset = 1, .color = PR_COLOR16(0, 0, 1, 0)}};
    PrDrawMask mask{.brush = prDrawBrushLinear(PrVec2{0, 0}, PrVec2{50, 0}, stops, 2), .invert = true};
    rect(list, PrRect{0, 0, 50, 50});
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = PrRect{10, 10, 40, 40};
    layer.backdrop = filter;
    layer.mask = &mask;
    prDrawPushLayer(list, &layer);
    rect(list, PrRect{10, 10, 40, 40});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    // The backdrop reads what the format drew beneath it, which stays drawn natively.
    CHECK(translate(frozen, rasterizer.renderer, PrDrawTranslateFlag_Masks) == "fill rect 0 0 50 50 color 1 0 0 1\n"
        "push layer 1 on 9 9 41 41 backdrop\n"
        "fill rect 10 10 40 40 color 1 0 0 1\n"
        "push mask inverted\n"
        "fill rect 10 10 40 40 brush\n"
        "pop mask\n"
        "pop layer\n");
    // A format without them rasterizes the layer with what lies beneath it.
    CHECK(translate(frozen, rasterizer.renderer) == "image 102x102 on 0 0 51 51 opacity 1 rendered\n");
    prDrawListRelease(frozen);
    prDrawFilterRelease(filter);
}

TEST_CASE("a format that reads textures itself gets their images without texels") {
    Rasterizer rasterizer;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(rasterizer.device, &desc, &texture) == PrStatus_Ok);
    PrTextureView view = prTextureViewWhole(rasterizer.device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(rasterizer.device, &view, 0);
    PrDrawList* list = prDrawListCreate();
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(handle, PrRect{1, 1, 3, 3}, 0),
        .destination = PrRect{10, 10, 20, 20},
    };
    prDrawImage(list, &image, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 0.5f)});
    const PrDrawList* frozen = prDrawListFreeze(list);
    CHECK(translate(frozen, rasterizer.renderer) == "image 2x2 on 10 10 20 20 opacity 0.5\n");
    CHECK(translate(frozen, nullptr, PrDrawTranslateFlag_Textures) == "image 2x2 on 10 10 20 20 opacity 0.5 in place\n");
    prDrawListRelease(frozen);
    prTextureRelease(handle);
    prGpuTextureRelease(rasterizer.device, texture);
}

TEST_CASE("a translator draws a nine-slice's pieces that show, and rasterizes one of too many") {
    Rasterizer rasterizer;
    PrGpuTextureDesc desc = prGpuTextureDesc2d(PrGpuFormat_Rgba8, PrUVec2{4, 4}, PrGpuTextureUsageFlag_Sampled);
    PrGpuTexture texture{};
    REQUIRE(prGpuTextureCreate(rasterizer.device, &desc, &texture) == PrStatus_Ok);
    PrTextureView view = prTextureViewWhole(rasterizer.device, texture, PrTextureAlpha_Premultiplied);
    PrTexture* handle = prTextureCreate(rasterizer.device, &view, 0);
    auto lines = [](const String& text, const char* of) {
        uint32_t count = 0;
        for (size_t at = prStringFind(text, of); at != text.count(); at = prStringFindFrom(text, of, at + 1))
            ++count;
        return count;
    };
    // Copies 2 wide along a destination 10000 wide: 4999 in each row, of which the 50 over the 100 shown draw.
    PrDrawNineSlice slices{
        .slices = {1, 1, 1, 1},
        .widths = {1, 1, 1, 1},
        .horizontal = PrDrawSliceMode_Repeat,
        .vertical = PrDrawSliceMode_Stretch,
        .center = true,
    };
    PrDrawImageDraw image{
        .source = prDrawSourceTexture(handle, PrRect{0, 0, 4, 4}, 0),
        .destination = PrRect{0, 0, 10000, 100},
        .slices = &slices,
    };
    PrDrawList* list = prDrawListCreate();
    prDrawImage(list, &image, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    const PrDrawList* frozen = prDrawListFreeze(list);
    String log = translate(frozen, rasterizer.renderer);
    CHECK(!prStringContains(log, "rendered"));
    CHECK(lines(log, "image ") == 3 * (1 + 50));
    prDrawListRelease(frozen);
    // Copies a fiftieth wide fill what shows with 25 million pieces: the nine-slice rasterizes, and loses nothing.
    for (float& width : slices.widths)
        width = 0.01f;
    slices.vertical = PrDrawSliceMode_Repeat;
    image.destination = PrRect{0, 0, 100, 100};
    list = prDrawListCreate();
    prDrawImage(list, &image, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    frozen = prDrawListFreeze(list);
    log = translate(frozen, rasterizer.renderer);
    CHECK(prStringStartsWith(log, "image "));
    CHECK(prStringContains(log, "rendered"));
    CHECK(lines(log, "image ") == 1);
    prDrawListRelease(frozen);
    prTextureRelease(handle);
    prGpuTextureRelease(rasterizer.device, texture);
}

TEST_CASE("a format that keeps what the walk rendered draws an unchanged part again without its texels") {
    Rasterizer rasterizer;
    PrDrawList* list = prDrawListCreate();
    PrDrawShadow shadow{.shape = {.rect = PrRect{4, 4, 12, 12}}, .sigma = 2};
    prDrawShadow(list, &shadow, PrDrawPaint{.color = kRed});
    const PrDrawList* frozen = prDrawListFreeze(list);
    // The format holds every part that it was given texels of.
    struct Keeper {
        Log log;
        uint64_t parts[4] = {};
        uint32_t count = 0;
        uint32_t rendered = 0;
    } keeper;
    PrDrawTranslateFormat hooks = keeper.log.hooks();
    hooks.context = &keeper;
    hooks.image = [](void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect, PrRect, PrAffine2,
            PrDrawSampling, const PrDrawTranslatePaint*) {
        Keeper& k = *static_cast<Keeper*>(context);
        if (image->pixels.data != nullptr && k.count < 4) {
            k.parts[k.count++] = image->key.part;
            ++k.rendered;
        }
    };
    hooks.held = [](void* PR_NULLABLE context, const PrDrawTranslateImageKey* key) {
        const Keeper& k = *static_cast<const Keeper*>(context);
        for (uint32_t i = 0; i < k.count; ++i) {
            if (k.parts[i] == key->part)
                return true;
        }
        return false;
    };
    PrDrawTranslator* translator = prDrawTranslatorCreate(&hooks, rasterizer.renderer, 1);
    PrDrawPlay play{.list = frozen};
    for (uint32_t i = 0; i < 3; ++i)
        prDrawTranslatorDraw(translator, &play, prDAffine2Identity(), PrRect{0, 0, 100, 100});
    CHECK(keeper.rendered == 1);
    CHECK(keeper.parts[0] != 0);
    // Elsewhere, the part renders again under a key of its own.
    prDrawTranslatorDraw(translator, &play, prDAffine2Translate(0.5, 0), PrRect{0, 0, 100, 100});
    CHECK(keeper.rendered == 2);
    CHECK(keeper.parts[1] != keeper.parts[0]);
    prDrawTranslatorDestroy(translator);
    prDrawListRelease(frozen);
}

TEST_CASE("a rasterized image carries the text of the runs that it holds") {
    Rasterizer rasterizer;
    const PrFont* font = nullptr;
    REQUIRE(prFontCreate(openFile(PR_FONTS_DIR "/NotoSans[wdth,wght].ttf"), 0, nullptr, &font) == PrStatus_Ok);
    uint16_t a = prFontCodePointGlyph(font, 'a');
    PrFontGlyph glyphs[2] = {{a, PrVec2{0, 0}}, {a, PrVec2{6, 0}}};
    PrFontGlyphRun run{.font = font, .size = 10, .glyphs = glyphs, .glyphCount = 2, .text = "aa"};
    PrDrawList* list = prDrawListCreate();
    PrDrawLayer layer = prDrawLayerDefault();
    layer.blendMode = PrDrawBlendMode_HardMix;
    prDrawPushLayer(list, &layer);
    // A run that continues the line where the last ended joins it; one on the next line is apart from it.
    prDrawGlyphs(list, &run, PrVec2{10, 20}, PrDrawPaint{.color = kRed});
    float end = 6 + prFontGlyphAdvance(font, a, 0) * 10;
    prDrawGlyphs(list, &run, PrVec2{10 + end, 20}, PrDrawPaint{.color = kRed});
    prDrawGlyphs(list, &run, PrVec2{10, 40}, PrDrawPaint{.color = kRed});
    prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    struct Text {
        String text;
    } seen;
    Log log;
    PrDrawTranslateFormat hooks = log.hooks();
    hooks.context = &seen;
    hooks.image = [](void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect, PrRect, PrAffine2,
            PrDrawSampling, const PrDrawTranslatePaint*) {
        static_cast<Text*>(context)->text = String(image->text);
    };
    PrDrawTranslator* translator = prDrawTranslatorCreate(&hooks, rasterizer.renderer, 1);
    PrDrawPlay play{.list = frozen};
    prDrawTranslatorDraw(translator, &play, prDAffine2Identity(), PrRect{0, 0, 100, 100});
    prDrawTranslatorDestroy(translator);
    CHECK(seen.text == "aaaa aa");
    prDrawListRelease(frozen);
    prFontRelease(font);
}

TEST_CASE("a translator rasterizes what nests past its deepest scope as one image") {
    Rasterizer rasterizer;
    PrDrawList* list = prDrawListCreate();
    for (uint32_t i = 0; i < 100; ++i)
        prDrawPushClip(list, PrDrawClip{.geometry = prDrawGeometryRect(PrRect{0, 0, 50, 50})});
    rect(list, PrRect{10, 10, 20, 20});
    for (uint32_t i = 0; i < 100; ++i)
        prDrawPop(list);
    const PrDrawList* frozen = prDrawListFreeze(list);
    String log = translate(frozen, rasterizer.renderer);
    uint32_t clips = 0;
    for (size_t at = prStringFind(log, "push clip"); at != log.count(); at = prStringFindFrom(log, "push clip", at + 1))
        ++clips;
    CHECK(clips == 64);
    CHECK(prStringContains(log, "rendered"));
    CHECK(!prStringContains(log, "fill"));
    prDrawListRelease(frozen);
}
