// The Blend2D engine: a format of lib/draw's translator walk whose hooks draw with Blend2D into the target's pixels.
//
// Blend2D fills and strokes paths, paints linear, radial and conic gradients that pad, repeat or reflect, and draws
// images as patterns. Built without its JIT, its pipelines composite by source-over and copy alone, and clear, which is
// a copy of transparent, so the walk rasterizes every other operator and blend mode. It clips only to rectangles, so a
// clip of any other shape draws into an image of its box that starts as a copy of what lies beneath and is copied back
// through the clip's coverage. A layer draws into an image of its box, composited at its end with its opacity and
// operator, through its mask if it has one. Blend2D has no blur, so the walk rasterizes shadows and filters with Prax's
// renderer, and has no gradient that stops at its ends, nor a diamond, nor a cone between two circles. Its stroker has
// no dashes, so a dashed stroke fills the outline that Prax's stroker makes of it.
//
// Each glyph's outline is kept as a Blend2D path in ems and placed by the glyph's transform. A path of a picture is
// kept as a Blend2D path until a play of another picture.

#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/path.h"
#include "pr/path_stroke.h"

#include "blend2d/blend2d.h"
#include "compare/draw/draw_engines.h"

#include <cstring>
#include <map>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace draw_compare {

namespace {

// How far a curve that Blend2D flattens may lie from the curve, in target pixels, as the walk flattens.
constexpr double kTolerance = 0.05;

BLMatrix2D matrixOf(PrAffine2 t) {
    return BLMatrix2D(double(t.a), double(t.b), double(t.c), double(t.d), double(t.e), double(t.f));
}

BLRgba rgbaOf(PrColor c) {
    return BLRgba(prF32Clamp(c.r, 0, 1), prF32Clamp(c.g, 0, 1), prF32Clamp(c.b, 0, 1), prF32Clamp(c.a, 0, 1));
}

void appendPath(BLPath& out, const PrPath* path) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* p = prPathPoints(path);
    uint32_t next = 0;
    for (uint32_t i = 0; i < prPathVerbCount(path); ++i) {
        switch (verbs[i]) {
            case PrPathVerb_Move:
                out.move_to(p[next].x, p[next].y);
                next += 1;
                break;
            case PrPathVerb_Line:
                out.line_to(p[next].x, p[next].y);
                next += 1;
                break;
            case PrPathVerb_Quad:
                out.quad_to(p[next].x, p[next].y, p[next + 1].x, p[next + 1].y);
                next += 2;
                break;
            case PrPathVerb_Cubic:
                out.cubic_to(p[next].x, p[next].y, p[next + 1].x, p[next + 1].y, p[next + 2].x, p[next + 2].y);
                next += 3;
                break;
            default:
                out.close();
                break;
        }
    }
}

// Appends the polyline's contours; `fill` closes each, as a fill does.
void appendPolyline(BLPath& out, const PrPathPolyline& p, bool fill) {
    for (uint32_t c = 0; c < p.contourCount; ++c) {
        uint32_t start = p.contours[c];
        uint32_t end = prPathPolylineContourEnd(&p, c);
        if (end == start)
            continue;
        out.move_to(p.points[start].x, p.points[start].y);
        for (uint32_t i = start + 1; i < end; ++i)
            out.line_to(p.points[i].x, p.points[i].y);
        if (fill || prPathPolylineContourIsClosed(&p, c))
            out.close();
    }
}

BLCompOp compOpOf(PrDrawComposite composite) {
    switch (composite) {
        case PrDrawComposite_Clear: return BL_COMP_OP_CLEAR;
        case PrDrawComposite_Copy: return BL_COMP_OP_SRC_COPY;
        default: return BL_COMP_OP_SRC_OVER;
    }
}

constexpr uint32_t kComposites = (1u << PrDrawComposite_SourceOver) | (1u << PrDrawComposite_Clear) |
    (1u << PrDrawComposite_Copy);

BLStrokeJoin joinOf(PrPathJoin join) {
    switch (join) {
        case PrPathJoin_Round: return BL_STROKE_JOIN_ROUND;
        case PrPathJoin_Bevel: return BL_STROKE_JOIN_BEVEL;
        default: return BL_STROKE_JOIN_MITER_BEVEL;
    }
}

BLStrokeCap capOf(PrPathCap cap) {
    switch (cap) {
        case PrPathCap_Round: return BL_STROKE_CAP_ROUND;
        case PrPathCap_Square: return BL_STROKE_CAP_SQUARE;
        default: return BL_STROKE_CAP_BUTT;
    }
}

BLExtendMode extendOf(PrDrawExtend extend) {
    switch (extend) {
        case PrDrawExtend_Repeat: return BL_EXTEND_MODE_REPEAT;
        case PrDrawExtend_Reflect: return BL_EXTEND_MODE_REFLECT;
        default: return BL_EXTEND_MODE_PAD;
    }
}

// Blend2D paints gradients that pad, repeat or reflect, and not a diamond. Its radial gradient has a focal circle
// within its outer circle, which holds a two-point gradient whose start circle lies within its end circle, and not a
// cone between circles apart. Image brushes the walk lowers into images.
bool paintsBrush(const PrDrawBrush* brush) {
    if (brush->kind == PrDrawBrushKind_Radial) {
        const PrDrawRadialGradient& r = brush->radial;
        float apart = prF32Sqrt((r.end.x - r.start.x) * (r.end.x - r.start.x) +
            (r.end.y - r.start.y) * (r.end.y - r.start.y));
        if (apart + r.startRadius > r.endRadius)
            return false;
    }
    return brush->kind != PrDrawBrushKind_Image && brush->kind != PrDrawBrushKind_Diamond &&
        brush->extend != PrDrawExtend_None;
}

// An image that the engine draws into, whose user space is the root's: the target's pixels, or an offscreen over `box`.
struct Surface {
    BLImage image;
    BLContext context;
    PrIRect box;

    // Clip: the clip's coverage over the box, and the image is copied back through it.
    BLImage coverage;

    // Layer: the layer's scope, and the mask that its Mask scope drew, as A8 over the box.
    PrDrawTranslateScope scope{};
    BLImage mask;
    bool masked = false;
};

// What a pushed scope did: a rectangle clip on the context, an offscreen, or nothing.
enum class Pushed : uint8_t { Rect, Surface, Nothing };

class Blend2dEngine : public TranslatedEngine {
public:
    Blend2dEngine(PrDrawRenderer* rasterizer) : TranslatedEngine(rasterizer) {
        start(PrDrawTranslateFormat{
            .context = this,
            .caps = PrDrawTranslateCaps{
                .blendModes = 1u << PrDrawBlendMode_Normal,
                .composites = kComposites,
                .flags = PrDrawTranslateFlag_BrushedStrokes | PrDrawTranslateFlag_Masks,
                .brush = paintsBrush,
            },
            .fill = [](void* c, const PrDrawGeometry* g, PrAffine2 t, const PrDrawTranslatePaint* p) {
                static_cast<Blend2dEngine*>(c)->fill(*g, t, *p);
            },
            .stroke = [](void* c, const PrDrawGeometry* g, const PrDrawStroke* s, PrAffine2 t,
                const PrDrawTranslatePaint* p) { static_cast<Blend2dEngine*>(c)->stroke(*g, *s, t, *p); },
            .glyphs = [](void* c, const PrFontGlyphRun* run, PrAffine2 t, const PrDrawStroke* s,
                const PrDrawTranslatePaint* p) { static_cast<Blend2dEngine*>(c)->glyphs(*run, t, s, *p); },
            .image = [](void* c, const PrDrawTranslateImage* image, PrRect source, PrRect destination, PrAffine2 t,
                PrDrawSampling sampling, const PrDrawTranslatePaint* p) {
                    static_cast<Blend2dEngine*>(c)->image(*image, source, destination, t, sampling, *p);
                },
            .push = [](void* c, const PrDrawTranslateScope* scope) { static_cast<Blend2dEngine*>(c)->push(*scope); },
            .pop = [](void* c, const PrDrawTranslateScope* scope) { static_cast<Blend2dEngine*>(c)->pop(*scope); },
        });
    }

    ~Blend2dEngine() override {
        prPathDestroy(path_);
        prPathPolylineReset(&outline_);
    }

    void render(const PrDrawPlay& play, PrPixels pixels) override {
        uint64_t picture = play.picture != nullptr ? prDrawPictureId(play.picture) : 0;
        if (picture != picture_) {
            paths_.clear();
            picture_ = picture;
        }
        auto root = std::make_unique<Surface>();
        root->image.create_from_data(int(pixels.extent.x), int(pixels.extent.y), BL_FORMAT_PRGB32, pixels.data,
            intptr_t(pixels.stride));
        root->box = PrIRect{0, 0, int32_t(pixels.extent.x), int32_t(pixels.extent.y)};
        begin(*root);
        surfaces_.push_back(std::move(root));
        walk(play, PrRect{0, 0, float(pixels.extent.x), float(pixels.extent.y)});
        surfaces_.back()->context.end();
        surfaces_.clear();
        pushed_.clear();
    }

private:
    BLContext& ctx() { return surfaces_.back()->context; }

    // Begins drawing into the surface, whose user space starts as the root's.
    void begin(Surface& s) {
        BLContextCreateInfo info{};
        s.context.begin(s.image, info);
        s.context.translate(-double(s.box.left), -double(s.box.top));
        s.context.user_to_meta();
        s.context.set_hint(BL_CONTEXT_HINT_GRADIENT_QUALITY, BL_GRADIENT_QUALITY_SMOOTH);
        s.context.set_flatten_tolerance(kTolerance);
    }

    // Creates an offscreen over `box`, transparent, or a copy of what lies beneath if `beneath`.
    std::unique_ptr<Surface> offscreen(PrIRect box, bool beneath) {
        auto s = std::make_unique<Surface>();
        s->box = box;
        s->image.create(prIRectWidth(box) > 0 ? prIRectWidth(box) : 1, prIRectHeight(box) > 0 ? prIRectHeight(box) : 1,
            BL_FORMAT_PRGB32);
        begin(*s);
        if (beneath) {
            Surface& parent = *surfaces_.back();
            parent.context.flush(BL_CONTEXT_FLUSH_SYNC);
            s->context.set_comp_op(BL_COMP_OP_SRC_COPY);
            s->context.blit_image(BLPointI(parent.box.left, parent.box.top), parent.image);
            s->context.set_comp_op(BL_COMP_OP_SRC_OVER);
        } else {
            s->context.clear_all();
        }
        return s;
    }

    // Sets the fill or stroke style of the paint, for geometry whose bounds in its space are `bounds`, and the
    // transform. Returns false if it paints nothing.
    bool setPaint(const PrDrawTranslatePaint& paint, PrAffine2 transform, bool fill) {
        BLContext& c = ctx();
        c.set_comp_op(compOpOf(paint.composite));
        c.set_transform(matrixOf(transform));
        if (paint.brush == nullptr) {
            BLRgba rgba = rgbaOf(paint.color);
            return fill ? c.set_fill_style(rgba) == BL_SUCCESS : c.set_stroke_style(rgba) == BL_SUCCESS;
        }
        const PrDrawBrush& brush = *paint.brush;
        gradientStops(brush, paint.color, ramp_);
        stops_.clear();
        auto channel = [](float v) { return uint64_t(prF32Clamp(v, 0, 1) * 65535 + 0.5f); };
        for (const PrDrawGradientStop& stop : ramp_) {
            const PrColor& c = stop.color;
            stops_.push_back(BLGradientStop(stop.offset, BLRgba64((channel(c.a) << 48) | (channel(c.r) << 32) |
                (channel(c.g) << 16) | channel(c.b))));
        }
        BLGradient gradient;
        BLMatrix2D m = matrixOf(paint.brushToUser);
        BLExtendMode extend = extendOf(brush.extend);
        switch (brush.kind) {
            case PrDrawBrushKind_Linear:
                gradient.create(BLLinearGradientValues(brush.linear.start.x, brush.linear.start.y, brush.linear.end.x,
                    brush.linear.end.y), extend, stops_.data(), stops_.size(), m);
                break;
            case PrDrawBrushKind_Radial: {
                // In units the size of a target pixel: Blend2D moves a focal point within half a unit of the outer
                // circle, and divides by zero for a focal point at the center with a radius below that.
                float k = prAffine2MaxScale(prAffine2Concat(paint.brushToUser, transform));
                if (!(k > 0))
                    return false;
                BLMatrix2D scaled = matrixOf(prAffine2Concat(prAffine2Scale(PrVec2{1 / k, 1 / k}), paint.brushToUser));
                const PrDrawRadialGradient& r = brush.radial;
                BLRadialGradientValues v(r.end.x * k, r.end.y * k, r.start.x * k, r.start.y * k, r.endRadius * k,
                    r.startRadius * k);
                gradient.create(v, extend, stops_.data(), stops_.size(), scaled);
                break;
            }
            default:
                gradient.create(BLConicGradientValues(brush.conic.center.x, brush.conic.center.y, brush.conic.angle, 1),
                    extend, stops_.data(), stops_.size(), m);
                break;
        }
        return fill ? c.set_fill_style(gradient) == BL_SUCCESS : c.set_stroke_style(gradient) == BL_SUCCESS;
    }

    // Returns the geometry as a path, which a picture's path keeps until a play of another picture.
    const BLPath& pathOf(const PrDrawGeometry& g, bool fill) {
        if (g.kind == PrDrawGeometryKind_Path) {
            auto [at, added] = paths_.try_emplace(g.path);
            if (added)
                appendPath(at->second, g.path);
            return at->second;
        }
        scratch_.clear();
        if (g.kind == PrDrawGeometryKind_Polyline) {
            appendPolyline(scratch_, *g.polyline, fill);
        } else {
            PrPath* path = prPathCreate();
            prDrawGeometryToPath(&g, path);
            appendPath(scratch_, path);
            prPathDestroy(path);
        }
        return scratch_;
    }

    static BLFillRule ruleOf(const PrDrawGeometry& g) {
        bool ruled = g.kind == PrDrawGeometryKind_Polyline || g.kind == PrDrawGeometryKind_Path;
        return ruled && g.rule == PrPathFillRule_EvenOdd ? BL_FILL_RULE_EVEN_ODD : BL_FILL_RULE_NON_ZERO;
    }

    void fill(const PrDrawGeometry& g, PrAffine2 transform, const PrDrawTranslatePaint& paint) {
        if (!setPaint(paint, transform, true))
            return;
        BLContext& c = ctx();
        if (g.kind == PrDrawGeometryKind_Rect) {
            c.fill_rect(BLRect(g.rect.left, g.rect.top, prRectWidth(g.rect), prRectHeight(g.rect)));
            return;
        }
        if (g.kind == PrDrawGeometryKind_Ellipse) {
            c.fill_ellipse(BLEllipse(g.ellipse.center.x, g.ellipse.center.y, g.ellipse.radii.x, g.ellipse.radii.y));
            return;
        }
        c.set_fill_rule(ruleOf(g));
        c.fill_path(pathOf(g, true));
    }

    void setStroke(const PrPathStroke& s) {
        BLContext& c = ctx();
        c.set_stroke_width(s.width);
        c.set_stroke_miter_limit(s.miterLimit);
        c.set_stroke_join(joinOf(s.join));
        c.set_stroke_caps(capOf(s.startCap));
    }

    static bool dashed(const PrPathStroke& s) {
        return s.dashes != nullptr && s.dashCount != 0;
    }

    // Fills the outline that Prax's stroker makes of the path, flattened as finely as the walk flattens in the root's
    // space, which `transform` maps the path's space to. Blend2D's stroker has no dashes.
    void fillStrokeOutline(const PrPath* path, const PrPathStroke& stroke, PrAffine2 transform) {
        float scale = prAffine2MaxScale(transform);
        if (!(scale > 0))
            return;
        prPathPolylineClear(&outline_);
        prPathStrokeOutline(path, &stroke, float(kTolerance) / scale, &outline_);
        scratch_.clear();
        appendPolyline(scratch_, outline_, true);
        ctx().set_fill_rule(BL_FILL_RULE_NON_ZERO);
        ctx().fill_path(scratch_);
    }

    void stroke(const PrDrawGeometry& g, const PrDrawStroke& stroke, PrAffine2 transform, const PrDrawTranslatePaint& paint) {
        bool dashes = dashed(stroke.shape);
        if (!(stroke.shape.width > 0) || !setPaint(paint, transform, dashes))
            return;
        if (!dashes) {
            setStroke(stroke.shape);
            ctx().stroke_path(pathOf(g, false));
            return;
        }
        prPathClear(path_);
        prDrawGeometryToPath(&g, path_);
        fillStrokeOutline(path_, stroke.shape, transform);
    }

    // Returns the outline of the glyph in ems, or null for a glyph with no outline.
    const BLPath* PR_NULLABLE glyphOf(const PrFont* font, uint16_t glyph) {
        std::pair<uint64_t, uint16_t> key{prFontId(font), glyph};
        auto [at, added] = glyphs_.try_emplace(key);
        if (added) {
            PrPath* path = prPathCreate();
            if (prFontGlyphOutline(font, glyph, 0, prAffine2Identity(), path)) {
                at->second = std::make_unique<BLPath>();
                appendPath(*at->second, path);
            }
            prPathDestroy(path);
        }
        return at->second.get();
    }

    void glyphs(const PrFontGlyphRun& run, PrAffine2 transform, const PrDrawStroke* PR_NULLABLE stroke,
            const PrDrawTranslatePaint& paint) {
        if (stroke != nullptr && !(stroke->shape.width > 0))
            return;
        // A brush and a stroke are in the run's space, so their glyphs are placed in it; a plain fill places each glyph
        // by its transform.
        bool inRun = stroke != nullptr || paint.brush != nullptr;
        bool dashes = stroke != nullptr && dashed(stroke->shape);
        if (!setPaint(paint, transform, stroke == nullptr || dashes))
            return;
        if (dashes) {
            for (uint32_t i = 0; i < run.glyphCount; ++i) {
                prPathClear(path_);
                if (prDrawGlyphPath(&run, i, nullptr, path_))
                    fillStrokeOutline(path_, stroke->shape, transform);
            }
            return;
        }
        BLContext& c = ctx();
        if (stroke != nullptr)
            setStroke(stroke->shape);
        c.set_fill_rule(BL_FILL_RULE_NON_ZERO);
        for (uint32_t i = 0; i < run.glyphCount; ++i) {
            const BLPath* glyph = glyphOf(run.font, run.glyphs[i].id);
            if (glyph == nullptr)
                continue;
            PrAffine2 place = prDrawGlyphTransform(&run, i);
            if (!inRun) {
                c.set_transform(matrixOf(prAffine2Concat(place, transform)));
                c.fill_path(*glyph);
                continue;
            }
            scratch_.clear();
            scratch_.add_path(*glyph, matrixOf(place));
            if (stroke != nullptr)
                c.stroke_path(scratch_);
            else
                c.fill_path(scratch_);
        }
    }

    // Returns the Blend2D image of the walk's image: kept by its key for a texture's texels, and made anew for what the
    // walk rasterized.
    const BLImage& imageOf(const PrDrawTranslateImage& image) {
        const PrDrawTranslateImageKey& k = image.key;
        bool kept = k.texture.id != 0;
        auto key = std::make_tuple(k.texture.id, k.texels.left, k.texels.top, k.texels.right, k.texels.bottom,
            uint8_t(k.alpha), k.level);
        if (kept) {
            auto found = images_.find(key);
            if (found != images_.end())
                return found->second;
        }
        BLImage made;
        made.create(int(image.pixels.extent.x), int(image.pixels.extent.y), BL_FORMAT_PRGB32);
        BLImageData data{};
        made.make_mutable(&data);
        imageToBgra(image, PrPixels{static_cast<uint8_t*>(data.pixel_data), size_t(data.stride), image.pixels.extent});
        if (!kept) {
            raster_ = made;
            return raster_;
        }
        return images_.emplace(key, made).first->second;
    }

    void image(const PrDrawTranslateImage& image, PrRect source, PrRect destination, PrAffine2 transform,
            PrDrawSampling sampling, const PrDrawTranslatePaint& paint) {
        countImage(image);
        if (prRectIsEmpty(source) || prRectIsEmpty(destination) || !(paint.color.a > 0))
            return;
        const BLImage& texels = imageOf(image);
        BLContext& c = ctx();
        c.set_comp_op(compOpOf(paint.composite));
        c.set_transform(matrixOf(transform));
        float sx = prRectWidth(destination) / prRectWidth(source);
        float sy = prRectHeight(destination) / prRectHeight(source);
        BLMatrix2D place = BLMatrix2D::make_scaling(sx, sy);
        place.post_translate(destination.left - source.left * sx, destination.top - source.top * sy);
        BLPattern pattern(texels, BL_EXTEND_MODE_PAD, place);
        bool nearest = (sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Nearest;
        c.set_hint(BL_CONTEXT_HINT_PATTERN_QUALITY, nearest ? BL_PATTERN_QUALITY_NEAREST : BL_PATTERN_QUALITY_BILINEAR);
        c.set_fill_style(pattern);
        c.set_fill_alpha(prF32Clamp(paint.color.a, 0, 1));
        c.fill_rect(BLRect(destination.left, destination.top, prRectWidth(destination), prRectHeight(destination)));
        c.set_fill_alpha(1);
    }

    // Returns the box of the target that `bounds` of the root's space cover, within the current surface's.
    PrIRect boxOf(PrRect bounds) const {
        return prIRectIntersect(prIRectRoundOut(bounds), surfaces_.back()->box);
    }

    void push(const PrDrawTranslateScope& scope) {
        switch (scope.kind) {
            case PrDrawTranslateScopeKind_Clip:
                pushClip(scope);
                break;
            case PrDrawTranslateScopeKind_Layer: {
                auto layer = offscreen(boxOf(scope.bounds), false);
                layer->scope = scope;
                surfaces_.push_back(std::move(layer));
                pushed_.push_back(Pushed::Surface);
                break;
            }
            case PrDrawTranslateScopeKind_Mask:
                surfaces_.push_back(offscreen(surfaces_.back()->box, false));
                pushed_.push_back(Pushed::Surface);
                break;
            default:
                pushed_.push_back(Pushed::Nothing);
                break;
        }
    }

    // Clips to a rectangle that lies on the target's axes on the context. Any other shape draws into an offscreen.
    void pushClip(const PrDrawTranslateScope& scope) {
        const PrDrawGeometry& g = scope.clip.geometry;
        const PrAffine2& m = scope.clip.transform;
        BLContext& c = ctx();
        if (g.kind == PrDrawGeometryKind_Rect && m.b == 0 && m.c == 0) {
            PrRect r = prAffine2MapRect(m, g.rect);
            c.save();
            c.reset_transform();
            c.clip_to_rect(BLRect(r.left, r.top, prRectWidth(r), prRectHeight(r)));
            pushed_.push_back(Pushed::Rect);
            return;
        }
        const BLPath& path = pathOf(g, true);
        BLBox bounds{};
        path.get_bounding_box(&bounds);
        PrRect inRoot =
            prAffine2MapRect(m, PrRect{float(bounds.x0), float(bounds.y0), float(bounds.x1), float(bounds.y1)});
        PrIRect box = boxOf(inRoot);
        auto clip = offscreen(box, true);
        clip->coverage.create(prIRectWidth(box) > 0 ? prIRectWidth(box) : 1,
            prIRectHeight(box) > 0 ? prIRectHeight(box) : 1, BL_FORMAT_A8);
        BLContext cover(clip->coverage);
        cover.clear_all();
        cover.set_transform(matrixOf(prAffine2Concat(m, prAffine2Translate(PrVec2{
            -float(box.left),
            -float(box.top),
        }))));
        cover.set_flatten_tolerance(kTolerance);
        cover.set_fill_rule(ruleOf(g));
        cover.fill_path(path, BLRgba32(0xFFFFFFFFu));
        cover.end();
        surfaces_.push_back(std::move(clip));
        pushed_.push_back(Pushed::Surface);
    }

    void pop(const PrDrawTranslateScope& scope) {
        Pushed pushed = pushed_.back();
        pushed_.pop_back();
        if (pushed == Pushed::Nothing)
            return;
        if (pushed == Pushed::Rect) {
            ctx().restore();
            return;
        }
        std::unique_ptr<Surface> top = std::move(surfaces_.back());
        surfaces_.pop_back();
        top->context.end();
        Surface& parent = *surfaces_.back();
        BLContext& c = parent.context;
        c.save();
        c.reset_transform();
        BLPointI origin(top->box.left, top->box.top);
        switch (scope.kind) {
            case PrDrawTranslateScopeKind_Clip:
                // What the clip held is copied back where its coverage lets it through.
                c.set_comp_op(BL_COMP_OP_SRC_COPY);
                c.set_fill_style(BLPattern(top->image, BL_EXTEND_MODE_PAD,
                    BLMatrix2D::make_translation(top->box.left, top->box.top)));
                c.fill_mask(origin, top->coverage);
                break;
            case PrDrawTranslateScopeKind_Mask:
                maskOf(*top, scope, parent);
                break;
            default:
                c.set_comp_op(compOpOf(scope.layer.composite));
                c.set_global_alpha(scope.layer.opacity);
                if (top->masked) {
                    c.set_fill_style(BLPattern(top->image, BL_EXTEND_MODE_PAD,
                        BLMatrix2D::make_translation(top->box.left, top->box.top)));
                    c.fill_mask(origin, top->mask);
                } else {
                    c.blit_image(origin, top->image);
                }
                break;
        }
        c.restore();
    }

    // Makes the layer's mask, over its box, of what the Mask scope drew: its alpha or its luminance, inverted if asked.
    static void maskOf(const Surface& drawn, const PrDrawTranslateScope& scope, Surface& layer) {
        BLImageData from{};
        drawn.image.get_data(&from);
        layer.mask.create(from.size.w, from.size.h, BL_FORMAT_A8);
        BLImageData to{};
        layer.mask.make_mutable(&to);
        bool luminance = scope.mask.mode == PrDrawMaskMode_Luminance;
        for (int y = 0; y < from.size.h; ++y) {
            const uint8_t* in = static_cast<const uint8_t*>(from.pixel_data) + intptr_t(y) * from.stride;
            uint8_t* out = static_cast<uint8_t*>(to.pixel_data) + intptr_t(y) * to.stride;
            for (int x = 0; x < from.size.w; ++x, in += 4) {
                // Premultiplied BGRA: luminance of the premultiplied color is luminance times alpha.
                uint32_t v = luminance ? (in[2] * 54u + in[1] * 183u + in[0] * 19u + 128) >> 8 : in[3];
                out[x] = uint8_t(scope.mask.invert ? 255 - v : v);
            }
        }
        layer.masked = true;
    }

    std::vector<std::unique_ptr<Surface>> surfaces_;
    std::vector<Pushed> pushed_;
    std::unordered_map<const PrPath*, BLPath> paths_;
    uint64_t picture_ = 0;
    std::map<std::pair<uint64_t, uint16_t>, std::unique_ptr<BLPath>> glyphs_;
    std::map<std::tuple<uint32_t, int32_t, int32_t, int32_t, int32_t, uint8_t, uint8_t>, BLImage> images_;
    BLImage raster_;
    BLPath scratch_;
    PrPath* path_ = prPathCreate();
    PrPathPolyline outline_{};
    std::vector<BLGradientStop> stops_;
    std::vector<PrDrawGradientStop> ramp_;
};

} // namespace

std::unique_ptr<Engine> createBlend2d(PrDrawRenderer* rasterizer) {
    return std::make_unique<Blend2dEngine>(rasterizer);
}

} // namespace draw_compare

PR_ASSUME_NONNULL_END
