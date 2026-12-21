// The CoreGraphics engine: a format of lib/draw's translator walk whose hooks draw with Quartz 2D into a bitmap context
// over the target's pixels.
//
// Quartz fills, strokes and clips to paths, paints linear and radial gradients that pad and conic gradients, composites
// by every operator, bounded by what the draw covers, blends by every blend mode but hard-mix, draws images, and casts
// the shadows of a box with its own shadows. A layer draws into a bitmap context of its box, which composites at its
// end with its opacity, operator and blend mode, through its mask if it has one, and casts its drop shadow if its
// filter is one. Quartz has no other filter, nor a gradient that repeats, reflects or stops at its ends, nor a diamond,
// so the walk rasterizes those with Prax's renderer.
//
// Glyphs of a font that Quartz reads draw through CoreText, which keeps their outlines; a glyph under a brush or a
// stroke, or of a font that Quartz cannot read, fills or strokes its outline, kept as a path in ems.

#include "pr/draw_filter.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/path.h"

#include "compare/draw/draw_engines.h"

#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>
#include <map>
#include <memory>
#include <tuple>
#include <unordered_map>
#include <vector>

PR_ASSUME_NONNULL_BEGIN

namespace draw_compare {

namespace {

CGAffineTransform affineOf(PrAffine2 t) {
    return CGAffineTransformMake(t.a, t.b, t.c, t.d, t.e, t.f);
}

CGRect rectOf(PrRect r) {
    return CGRectMake(r.left, r.top, prRectWidth(r), prRectHeight(r));
}

void appendPath(CGMutablePathRef out, const PrPath* path) {
    const PrPathVerb* verbs = prPathVerbs(path);
    const PrVec2* p = prPathPoints(path);
    uint32_t next = 0;
    for (uint32_t i = 0; i < prPathVerbCount(path); ++i) {
        switch (verbs[i]) {
            case PrPathVerb_Move:
                CGPathMoveToPoint(out, nullptr, p[next].x, p[next].y);
                next += 1;
                break;
            case PrPathVerb_Line:
                CGPathAddLineToPoint(out, nullptr, p[next].x, p[next].y);
                next += 1;
                break;
            case PrPathVerb_Quad:
                CGPathAddQuadCurveToPoint(out, nullptr, p[next].x, p[next].y, p[next + 1].x, p[next + 1].y);
                next += 2;
                break;
            case PrPathVerb_Cubic:
                CGPathAddCurveToPoint(out, nullptr, p[next].x, p[next].y, p[next + 1].x, p[next + 1].y, p[next + 2].x,
                    p[next + 2].y);
                next += 3;
                break;
            default:
                CGPathCloseSubpath(out);
                break;
        }
    }
}

// Adds the polyline's contours to the context's path; `fill` closes each, as a fill does.
void addPolyline(CGContextRef c, const PrPathPolyline& p, bool fill) {
    for (uint32_t k = 0; k < p.contourCount; ++k) {
        uint32_t start = p.contours[k];
        uint32_t end = prPathPolylineContourEnd(&p, k);
        if (end == start)
            continue;
        CGContextMoveToPoint(c, p.points[start].x, p.points[start].y);
        for (uint32_t i = start + 1; i < end; ++i)
            CGContextAddLineToPoint(c, p.points[i].x, p.points[i].y);
        if (fill || prPathPolylineContourIsClosed(&p, k))
            CGContextClosePath(c);
    }
}

CGBlendMode blendOf(PrDrawComposite composite, PrDrawBlendMode blend) {
    switch (blend) {
        case PrDrawBlendMode_Multiply: return kCGBlendModeMultiply;
        case PrDrawBlendMode_Screen: return kCGBlendModeScreen;
        case PrDrawBlendMode_Overlay: return kCGBlendModeOverlay;
        case PrDrawBlendMode_Darken: return kCGBlendModeDarken;
        case PrDrawBlendMode_Lighten: return kCGBlendModeLighten;
        case PrDrawBlendMode_ColorDodge: return kCGBlendModeColorDodge;
        case PrDrawBlendMode_ColorBurn: return kCGBlendModeColorBurn;
        case PrDrawBlendMode_HardLight: return kCGBlendModeHardLight;
        case PrDrawBlendMode_SoftLight: return kCGBlendModeSoftLight;
        case PrDrawBlendMode_Difference: return kCGBlendModeDifference;
        case PrDrawBlendMode_Exclusion: return kCGBlendModeExclusion;
        case PrDrawBlendMode_Hue: return kCGBlendModeHue;
        case PrDrawBlendMode_Saturation: return kCGBlendModeSaturation;
        case PrDrawBlendMode_Color: return kCGBlendModeColor;
        case PrDrawBlendMode_Luminosity: return kCGBlendModeLuminosity;
        default: break;
    }
    switch (composite) {
        case PrDrawComposite_Clear: return kCGBlendModeClear;
        case PrDrawComposite_Copy: return kCGBlendModeCopy;
        case PrDrawComposite_SourceIn: return kCGBlendModeSourceIn;
        case PrDrawComposite_SourceOut: return kCGBlendModeSourceOut;
        case PrDrawComposite_SourceAtop: return kCGBlendModeSourceAtop;
        case PrDrawComposite_DestinationOver: return kCGBlendModeDestinationOver;
        case PrDrawComposite_DestinationIn: return kCGBlendModeDestinationIn;
        case PrDrawComposite_DestinationOut: return kCGBlendModeDestinationOut;
        case PrDrawComposite_DestinationAtop: return kCGBlendModeDestinationAtop;
        case PrDrawComposite_Xor: return kCGBlendModeXOR;
        // Lighter adds with no limit of its own, which the engine's 8-bit contexts clip at one, as plus-lighter does.
        case PrDrawComposite_Lighter:
        case PrDrawComposite_PlusLighter: return kCGBlendModePlusLighter;
        case PrDrawComposite_PlusDarker: return kCGBlendModePlusDarker;
        default: return kCGBlendModeNormal;
    }
}

// Quartz pads linear and radial gradients, and draws conic ones. Image brushes the walk lowers into images.
bool paintsBrush(const PrDrawBrush* brush) {
    switch (brush->kind) {
        case PrDrawBrushKind_Linear:
        case PrDrawBrushKind_Radial:
            return brush->extend == PrDrawExtend_Pad;
        case PrDrawBrushKind_Conic:
            return true;
        default:
            return false;
    }
}

// Quartz applies a drop shadow as a layer composites: one node, of the layer's contents.
bool appliesFilter(const PrDrawFilter* filter, bool backdrop) {
    if (backdrop || prDrawFilterNodeCount(filter) != 1)
        return false;
    const PrDrawFilterNode& n = prDrawFilterNodes(filter)[0];
    return n.kind == PrDrawFilterKind_Shadow && n.inputs[0] == PrDrawFilterInput_Source &&
        prRectIsEmpty(n.region) && n.space == PrColorSpace_Srgb && n.shadow.sigma.x == n.shadow.sigma.y &&
        n.shadow.spread == 0 && !n.shadow.inside && !n.shadow.alone;
}

CGFloat clamped(float v) {
    return CGFloat(prF32Clamp(v, 0, 1));
}

// A bitmap context that the engine draws into, whose user space is the root's, with y down: the target's pixels, or an
// offscreen over `box`.
struct Surface {
    CGContextRef context = nullptr;
    std::vector<uint8_t> pixels;            // the texels of an offscreen
    PrIRect box{};
    PrDrawTranslateScope scope{};          // the scope of a layer
    CGImageRef PR_NULLABLE mask = nullptr; // the mask of a layer, which its Mask scope drew, DeviceGray over the box

    ~Surface() {
        CGImageRelease(mask);
        CGContextRelease(context);
    }
};

class CoreGraphicsEngine : public TranslatedEngine {
public:
    CoreGraphicsEngine(PrDrawRenderer* rasterizer) : TranslatedEngine(rasterizer) {
        srgb_ = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        gray_ = CGColorSpaceCreateDeviceGray();
        start(PrDrawTranslateFormat{
            .context = this,
            .caps = PrDrawTranslateCaps{
                .blendModes = ((1u << PrDrawBlendMode_Count) - 1) & ~(1u << PrDrawBlendMode_HardMix),
                .composites = (1u << PrDrawComposite_Count) - 1,
                .flags = PrDrawTranslateFlag_Masks | PrDrawTranslateFlag_Shadows,
                .brush = paintsBrush,
                .filter = appliesFilter,
            },
            .fill = [](void* c, const PrDrawGeometry* g, PrAffine2 t, const PrDrawTranslatePaint* p) {
                static_cast<CoreGraphicsEngine*>(c)->fill(*g, t, *p);
            },
            .stroke = [](void* c, const PrDrawGeometry* g, const PrDrawStroke* s, PrAffine2 t,
                const PrDrawTranslatePaint* p) { static_cast<CoreGraphicsEngine*>(c)->stroke(*g, *s, t, *p); },
            .glyphs = [](void* c, const PrFontGlyphRun* run, PrAffine2 t, const PrDrawStroke* s,
                const PrDrawTranslatePaint* p) { static_cast<CoreGraphicsEngine*>(c)->glyphs(*run, t, s, *p); },
            .image = [](void* c, const PrDrawTranslateImage* image, PrRect source, PrRect destination, PrAffine2 t,
                PrDrawSampling sampling, const PrDrawTranslatePaint* p) {
                    static_cast<CoreGraphicsEngine*>(c)->image(*image, source, destination, t, sampling, *p);
                },
            .shadow = [](void* c, PrDrawShadowKind kind, PrCornerRect shape, PrCornerRect caster, float sigma,
                PrAffine2 t, const PrDrawTranslatePaint* p) {
                    static_cast<CoreGraphicsEngine*>(c)->shadow(kind, shape, caster, sigma, t, *p);
                },
            .push = [](void* c, const PrDrawTranslateScope* scope) {
                static_cast<CoreGraphicsEngine*>(c)->push(*scope);
            },
            .pop = [](void* c, const PrDrawTranslateScope* scope) {
                static_cast<CoreGraphicsEngine*>(c)->pop(*scope);
            },
        });
    }

    ~CoreGraphicsEngine() override {
        for (auto& [key, path] : paths_)
            CGPathRelease(path);
        for (auto& [key, glyph] : glyphs_)
            CGPathRelease(glyph);
        for (auto& [key, image] : images_)
            CGImageRelease(image);
        for (auto& [key, font] : fonts_)
            if (font != nullptr)
                CGFontRelease(font);
        for (auto& [key, font] : sized_)
            CFRelease(font);
        CGColorSpaceRelease(srgb_);
        CGColorSpaceRelease(gray_);
    }

    void render(const PrDrawPlay& play, PrPixels pixels) override {
        uint64_t picture = play.picture != nullptr ? prDrawPictureId(play.picture) : 0;
        if (picture != picture_) {
            for (auto& [key, path] : paths_)
                CGPathRelease(path);
            paths_.clear();
            picture_ = picture;
        }
        auto root = std::make_unique<Surface>();
        root->box = PrIRect{0, 0, int32_t(pixels.extent.x), int32_t(pixels.extent.y)};
        root->context = bitmap(pixels.data, pixels.extent, pixels.stride, root->box);
        surfaces_.push_back(std::move(root));
        walk(play, PrRect{0, 0, float(pixels.extent.x), float(pixels.extent.y)});
        CGContextFlush(surfaces_.back()->context);
        surfaces_.clear();
        pushed_.clear();
    }

private:
    CGContextRef ctx() { return surfaces_.back()->context; }

    // Returns a context over premultiplied BGRA pixels that cover `box` of the root's space, drawing in the root's
    // space with y down.
    CGContextRef bitmap(void* data, PrUVec2 extent, size_t stride, PrIRect box) {
        CGContextRef c = CGBitmapContextCreate(data, extent.x, extent.y, 8, stride, srgb_,
            CGBitmapInfo(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little);
        CGContextTranslateCTM(c, 0, extent.y);
        CGContextScaleCTM(c, 1, -1);
        CGContextTranslateCTM(c, -box.left, -box.top);
        CGContextSetShouldSmoothFonts(c, false);
        CGContextSetAllowsFontSubpixelPositioning(c, true);
        CGContextSetShouldSubpixelPositionFonts(c, true);
        CGContextSetShouldSubpixelQuantizeFonts(c, false);
        return c;
    }

    std::unique_ptr<Surface> offscreen(PrIRect box) {
        auto s = std::make_unique<Surface>();
        s->box = box;
        PrUVec2 extent{
            uint32_t(prIRectWidth(box) > 0 ? prIRectWidth(box) : 1),
            uint32_t(prIRectHeight(box) > 0 ? prIRectHeight(box) : 1),
        };
        s->pixels.assign(size_t(extent.x) * extent.y * 4, 0);
        s->context = bitmap(s->pixels.data(), extent, size_t(extent.x) * 4, box);
        return s;
    }

    void setColor(PrColor color, bool fill) {
        CGFloat components[4] = {clamped(color.r), clamped(color.g), clamped(color.b), clamped(color.a)};
        CGColorRef c = CGColorCreate(srgb_, components);
        if (fill)
            CGContextSetFillColorWithColor(ctx(), c);
        else
            CGContextSetStrokeColorWithColor(ctx(), c);
        CGColorRelease(c);
    }

    // Adds the geometry to the context's path, in its own space.
    void addGeometry(const PrDrawGeometry& g, bool fill) {
        CGContextRef c = ctx();
        switch (g.kind) {
            case PrDrawGeometryKind_Rect:
                CGContextAddRect(c, rectOf(g.rect));
                return;
            case PrDrawGeometryKind_Polyline:
                addPolyline(c, *g.polyline, fill);
                return;
            case PrDrawGeometryKind_Path: {
                auto [at, added] = paths_.try_emplace(g.path, nullptr);
                if (added) {
                    CGMutablePathRef path = CGPathCreateMutable();
                    appendPath(path, g.path);
                    at->second = path;
                }
                CGContextAddPath(c, at->second);
                return;
            }
            default: {
                PrPath* path = prPathCreate();
                prDrawGeometryToPath(&g, path);
                CGMutablePathRef made = CGPathCreateMutable();
                appendPath(made, path);
                CGContextAddPath(c, made);
                CGPathRelease(made);
                prPathDestroy(path);
                return;
            }
        }
    }

    static bool evenOdd(const PrDrawGeometry& g) {
        bool ruled = g.kind == PrDrawGeometryKind_Polyline || g.kind == PrDrawGeometryKind_Path;
        return ruled && g.rule == PrPathFillRule_EvenOdd;
    }

    // Paints the brush over the context's clip, in the brush's space, which `brushToUser` places in the current space.
    void paintBrush(const PrDrawTranslatePaint& paint) {
        const PrDrawBrush& brush = *paint.brush;
        gradientStops(brush, paint.color, ramp_);
        components_.clear();
        locations_.clear();
        for (const PrDrawGradientStop& stop : ramp_) {
            const PrColor& c = stop.color;
            components_.insert(components_.end(), {clamped(c.r), clamped(c.g), clamped(c.b), clamped(c.a)});
            locations_.push_back(stop.offset);
        }
        CGGradientRef gradient = CGGradientCreateWithColorComponents(srgb_, components_.data(), locations_.data(),
            locations_.size());
        CGContextRef c = ctx();
        CGContextConcatCTM(c, affineOf(paint.brushToUser));
        CGGradientDrawingOptions pad = kCGGradientDrawsBeforeStartLocation | kCGGradientDrawsAfterEndLocation;
        switch (brush.kind) {
            case PrDrawBrushKind_Linear:
                CGContextDrawLinearGradient(c, gradient, CGPointMake(brush.linear.start.x, brush.linear.start.y),
                    CGPointMake(brush.linear.end.x, brush.linear.end.y), pad);
                break;
            case PrDrawBrushKind_Radial: {
                const PrDrawRadialGradient& r = brush.radial;
                CGContextDrawRadialGradient(c, gradient, CGPointMake(r.start.x, r.start.y), r.startRadius,
                    CGPointMake(r.end.x, r.end.y), r.endRadius, pad);
                break;
            }
            default:
                CGContextDrawConicGradient(c, gradient, CGPointMake(brush.conic.center.x, brush.conic.center.y),
                    brush.conic.angle);
                break;
        }
        CGGradientRelease(gradient);
    }

    void fill(const PrDrawGeometry& g, PrAffine2 transform, const PrDrawTranslatePaint& paint) {
        CGContextRef c = ctx();
        CGContextSaveGState(c);
        CGContextConcatCTM(c, affineOf(transform));
        CGContextSetBlendMode(c, blendOf(paint.composite, paint.blendMode));
        addGeometry(g, true);
        if (paint.brush != nullptr) {
            if (evenOdd(g))
                CGContextEOClip(c);
            else
                CGContextClip(c);
            paintBrush(paint);
        } else {
            setColor(paint.color, true);
            CGContextDrawPath(c, evenOdd(g) ? kCGPathEOFill : kCGPathFill);
        }
        CGContextRestoreGState(c);
    }

    void setStroke(const PrPathStroke& s) {
        CGContextRef c = ctx();
        CGContextSetLineWidth(c, s.width);
        CGContextSetMiterLimit(c, s.miterLimit);
        CGLineJoin join = kCGLineJoinMiter;
        if (s.join == PrPathJoin_Round)
            join = kCGLineJoinRound;
        else if (s.join == PrPathJoin_Bevel)
            join = kCGLineJoinBevel;
        CGLineCap cap = kCGLineCapButt;
        if (s.startCap == PrPathCap_Round)
            cap = kCGLineCapRound;
        else if (s.startCap == PrPathCap_Square)
            cap = kCGLineCapSquare;
        CGContextSetLineJoin(c, join);
        CGContextSetLineCap(c, cap);
        if (s.dashes != nullptr && s.dashCount != 0) {
            dashes_.clear();
            for (uint32_t n = 0; n < (s.dashCount % 2 != 0 ? 2u : 1u); ++n)
                for (uint32_t i = 0; i < s.dashCount; ++i)
                    dashes_.push_back(s.dashes[i]);
            CGContextSetLineDash(c, s.dashOffset, dashes_.data(), dashes_.size());
        }
    }

    void stroke(const PrDrawGeometry& g, const PrDrawStroke& stroke, PrAffine2 transform, const PrDrawTranslatePaint& paint) {
        if (!(stroke.shape.width > 0))
            return;
        CGContextRef c = ctx();
        CGContextSaveGState(c);
        CGContextConcatCTM(c, affineOf(transform));
        CGContextSetBlendMode(c, blendOf(paint.composite, paint.blendMode));
        setColor(paint.color, false);
        setStroke(stroke.shape);
        addGeometry(g, false);
        CGContextStrokePath(c);
        CGContextRestoreGState(c);
    }

    // Returns the font's face as Quartz reads it from its bytes, or null for a face that Quartz cannot read: any face
    // but a collection's first.
    CGFontRef PR_NULLABLE graphicsFontOf(const PrFont* font) {
        auto [at, added] = fonts_.try_emplace(prFontId(font), nullptr);
        if (!added || prFontIndex(font) != 0)
            return at->second;
        PrByteView bytes = prFontData(font);
        CFDataRef data = CFDataCreate(nullptr, bytes.data, CFIndex(bytes.size));
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
        at->second = CGFontCreateWithDataProvider(provider);
        CGDataProviderRelease(provider);
        CFRelease(data);
        return at->second;
    }

    // Returns the CoreText font of the face at the run's size, scaled by the font's size-adjust, at the font's value on
    // each of its axes, named by tag. Every axis is set, so that CoreText does not choose an optical size of its own.
    CTFontRef sizedFontOf(const PrFont* font, CGFontRef graphics, float size) {
        auto [at, added] = sized_.try_emplace(std::make_pair(prFontId(font), size), nullptr);
        if (!added)
            return at->second;
        CTFontDescriptorRef descriptor = nullptr;
        if (prFontAxisCount(font) != 0) {
            CFMutableDictionaryRef values = CFDictionaryCreateMutable(nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                &kCFTypeDictionaryValueCallBacks);
            for (uint32_t k = 0; k < prFontAxisCount(font); ++k) {
                int64_t tag = prFontAxis(font, k).tag;
                double value = prFontAxisValue(font, k);
                CFNumberRef key = CFNumberCreate(nullptr, kCFNumberSInt64Type, &tag);
                CFNumberRef number = CFNumberCreate(nullptr, kCFNumberDoubleType, &value);
                CFDictionarySetValue(values, key, number);
                CFRelease(key);
                CFRelease(number);
            }
            const void* keys[] = {kCTFontVariationAttribute};
            const void* objects[] = {values};
            CFDictionaryRef attributes = CFDictionaryCreate(nullptr, keys, objects, 1, &kCFTypeDictionaryKeyCallBacks,
                &kCFTypeDictionaryValueCallBacks);
            descriptor = CTFontDescriptorCreateWithAttributes(attributes);
            CFRelease(attributes);
            CFRelease(values);
        }
        at->second = CTFontCreateWithGraphicsFont(graphics, size * prFontSizeAdjust(font), nullptr, descriptor);
        if (descriptor != nullptr)
            CFRelease(descriptor);
        return at->second;
    }

    // Returns the outline of the glyph in ems, or null for a glyph with no outline.
    CGPathRef PR_NULLABLE glyphOf(const PrFont* font, uint16_t glyph) {
        auto [at, added] = glyphs_.try_emplace(std::make_pair(prFontId(font), glyph), nullptr);
        if (added) {
            PrPath* path = prPathCreate();
            if (prFontGlyphOutline(font, glyph, 0, prAffine2Identity(), path)) {
                CGMutablePathRef made = CGPathCreateMutable();
                appendPath(made, path);
                at->second = made;
            }
            prPathDestroy(path);
        }
        return at->second;
    }

    void glyphs(const PrFontGlyphRun& run, PrAffine2 transform, const PrDrawStroke* PR_NULLABLE stroke,
            const PrDrawTranslatePaint& paint) {
        if (stroke != nullptr && !(stroke->shape.width > 0))
            return;
        CGContextRef c = ctx();
        CGContextSaveGState(c);
        CGContextConcatCTM(c, affineOf(transform));
        CGContextSetBlendMode(c, blendOf(paint.composite, paint.blendMode));
        CTFontRef native = nullptr;
        if (stroke == nullptr && paint.brush == nullptr && prFontEmbolden(run.font) == 0) {
            if (CGFontRef graphics = graphicsFontOf(run.font))
                native = sizedFontOf(run.font, graphics, run.size);
        }
        if (native != nullptr) {
            setColor(paint.color, true);
            drawNative(run, native);
        } else {
            // The outlines in the run's space, filled with the paint or stroked.
            for (uint32_t i = 0; i < run.glyphCount; ++i) {
                if (CGPathRef glyph = glyphOf(run.font, run.glyphs[i].id)) {
                    CGAffineTransform place = affineOf(prDrawGlyphTransform(&run, i));
                    CGPathRef placed = CGPathCreateCopyByTransformingPath(glyph, &place);
                    CGContextAddPath(c, placed);
                    CGPathRelease(placed);
                }
            }
            if (stroke != nullptr) {
                setColor(paint.color, false);
                setStroke(stroke->shape);
                CGContextStrokePath(c);
            } else if (paint.brush != nullptr) {
                CGContextClip(c);
                paintBrush(paint);
            } else {
                setColor(paint.color, true);
                CGContextFillPath(c);
            }
        }
        CGContextRestoreGState(c);
    }

    // Draws the run's glyphs with CoreText in the run's space: at once if the run places them by position alone, and
    // one by one under their transforms otherwise. CoreText draws a glyph with y up, so each is flipped about its
    // origin.
    void drawNative(const PrFontGlyphRun& run, CTFontRef font) {
        CGContextRef c = ctx();
        float oblique = prFontOblique(run.font);
        if (run.transforms == nullptr && oblique == 0) {
            glyphIds_.resize(run.glyphCount);
            positions_.resize(run.glyphCount);
            for (uint32_t i = 0; i < run.glyphCount; ++i) {
                glyphIds_[i] = CGGlyph(run.glyphs[i].id);
                positions_[i] = CGPointMake(run.glyphs[i].position.x, -run.glyphs[i].position.y);
            }
            CGContextScaleCTM(c, 1, -1);
            CTFontDrawGlyphs(font, glyphIds_.data(), positions_.data(), run.glyphCount, c);
            return;
        }
        for (uint32_t i = 0; i < run.glyphCount; ++i) {
            PrAffine2 t{1, 0, -oblique, 1, 0, 0};
            if (run.transforms != nullptr)
                t = prAffine2Concat(t, run.transforms[i]);
            t = prAffine2Concat(t, prAffine2Translate(run.glyphs[i].position));
            CGContextSaveGState(c);
            CGContextConcatCTM(c, CGAffineTransformScale(affineOf(t), 1, -1));
            CGGlyph glyph = CGGlyph(run.glyphs[i].id);
            CGPoint origin = CGPointZero;
            CTFontDrawGlyphs(font, &glyph, &origin, 1, c);
            CGContextRestoreGState(c);
        }
    }

    // Returns a Quartz image of the walk's image, which the caller releases: kept by its key for a texture's texels,
    // and of what the walk rasterized, which it copies.
    CGImageRef imageOf(const PrDrawTranslateImage& image) {
        const PrDrawTranslateImageKey& k = image.key;
        bool kept = k.texture.id != 0;
        auto key = std::make_tuple(k.texture.id, k.texels.left, k.texels.top, k.texels.right, k.texels.bottom,
            uint8_t(k.alpha), k.level);
        if (kept) {
            auto found = images_.find(key);
            if (found != images_.end())
                return CGImageRetain(found->second);
        }
        PrUVec2 extent = image.pixels.extent;
        size_t stride = size_t(extent.x) * 4;
        CFMutableDataRef data = CFDataCreateMutable(nullptr, CFIndex(stride * extent.y));
        CFDataSetLength(data, CFIndex(stride * extent.y));
        imageToBgra(image, PrPixels{CFDataGetMutableBytePtr(data), stride, extent});
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
        CGImageRef made = CGImageCreate(extent.x, extent.y, 8, 32, stride, srgb_,
            CGBitmapInfo(kCGImageAlphaPremultipliedFirst) | kCGBitmapByteOrder32Little, provider, nullptr, false,
            kCGRenderingIntentDefault);
        CGDataProviderRelease(provider);
        CFRelease(data);
        if (kept)
            images_.emplace(key, CGImageRetain(made));
        return made;
    }

    // Draws `image` with its texels' rect `source` stretched over `destination`, in the current space with y down.
    void drawImage(CGContextRef c, CGImageRef image, PrRect source, PrRect destination) {
        float sx = prRectWidth(destination) / prRectWidth(source);
        float sy = prRectHeight(destination) / prRectHeight(source);
        float width = float(CGImageGetWidth(image)) * sx;
        float height = float(CGImageGetHeight(image)) * sy;
        float left = destination.left - source.left * sx;
        float top = destination.top - source.top * sy;
        CGContextClipToRect(c, rectOf(destination));
        CGContextTranslateCTM(c, left, top + height);
        CGContextScaleCTM(c, 1, -1);
        CGContextDrawImage(c, CGRectMake(0, 0, width, height), image);
    }

    void image(const PrDrawTranslateImage& image, PrRect source, PrRect destination, PrAffine2 transform,
            PrDrawSampling sampling, const PrDrawTranslatePaint& paint) {
        countImage(image);
        if (prRectIsEmpty(source) || prRectIsEmpty(destination) || !(paint.color.a > 0))
            return;
        CGImageRef texels = imageOf(image);
        CGContextRef c = ctx();
        CGContextSaveGState(c);
        CGContextConcatCTM(c, affineOf(transform));
        CGContextSetBlendMode(c, blendOf(paint.composite, paint.blendMode));
        CGContextSetAlpha(c, clamped(paint.color.a));
        bool nearest = (sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Nearest;
        CGContextSetInterpolationQuality(c, nearest ? kCGInterpolationNone : kCGInterpolationDefault);
        drawImage(c, texels, source, destination);
        CGContextRestoreGState(c);
        CGImageRelease(texels);
    }

    // Casts a box's shadow with Quartz's shadow: the shape, or what lies outside it for an inner shadow, is filled far
    // to the left of where it lies, cut to outside the caster or inside it, with a shadow offset back onto it.
    void shadow(PrDrawShadowKind kind, PrCornerRect shape, PrCornerRect caster, float sigma, PrAffine2 transform,
            const PrDrawTranslatePaint& paint) {
        if (!(paint.color.a > 0))
            return;
        CGContextRef c = ctx();
        float blur = sigma * prAffine2MaxScale(transform);
        float reach = 3 * blur + 2;
        PrPath* path = prPathCreate();
        prPathAddCornerRect(path, caster);
        prPathTransform(path, transform);
        CGMutablePathRef cut = CGPathCreateMutable();
        appendPath(cut, path);
        prPathClear(path);
        prPathAddCornerRect(path, shape);
        prPathTransform(path, transform);
        PrRect bounds = prPathBounds(path);
        CGMutablePathRef shaded = CGPathCreateMutable();
        appendPath(shaded, path);
        prPathDestroy(path);
        PrRect whole = prRectFromIRect(surfaces_.back()->box);
        CGContextSaveGState(c);
        CGContextSetBlendMode(c, blendOf(paint.composite, paint.blendMode));
        CGContextAddPath(c, cut);
        if (kind == PrDrawShadowKind_Drop) {
            CGContextAddRect(c, rectOf(prRectOutset(whole, 1)));
            CGContextEOClip(c);
        } else {
            CGContextClip(c);
            CGRect cutBounds = CGPathGetBoundingBox(cut);
            PrRect inside{
                float(CGRectGetMinX(cutBounds)), float(CGRectGetMinY(cutBounds)),
                float(CGRectGetMaxX(cutBounds)), float(CGRectGetMaxY(cutBounds)),
            };
            bounds = prRectUnion(prRectOutset(inside, reach), bounds);
            CGPathAddRect(shaded, nullptr, rectOf(bounds));
        }
        // The offset is in the context's base space, with y up, in pixels.
        float shift = prF32Ceil(bounds.right + reach) + 1 - whole.left;
        CGFloat components[4] = {
            clamped(paint.color.r), clamped(paint.color.g), clamped(paint.color.b),
            clamped(paint.color.a),
        };
        CGColorRef color = CGColorCreate(srgb_, components);
        CGContextSetShadowWithColor(c, CGSizeMake(shift, 0), 2 * blur, color);
        CGColorRelease(color);
        CGAffineTransform away = CGAffineTransformMakeTranslation(-shift, 0);
        CGPathRef moved = CGPathCreateCopyByTransformingPath(shaded, &away);
        CGContextAddPath(c, moved);
        CGPathRelease(moved);
        CGContextSetFillColorWithColor(c, CGColorGetConstantColor(kCGColorBlack));
        CGContextDrawPath(c, kind == PrDrawShadowKind_Drop ? kCGPathFill : kCGPathEOFill);
        CGContextRestoreGState(c);
        CGPathRelease(cut);
        CGPathRelease(shaded);
    }

    PrIRect boxOf(PrRect bounds) const {
        return prIRectIntersect(prIRectRoundOut(bounds), surfaces_.back()->box);
    }

    void push(const PrDrawTranslateScope& scope) {
        switch (scope.kind) {
            case PrDrawTranslateScopeKind_Clip: {
                CGContextRef c = ctx();
                CGContextSaveGState(c);
                CGContextConcatCTM(c, affineOf(scope.clip.transform));
                addGeometry(scope.clip.geometry, true);
                if (evenOdd(scope.clip.geometry))
                    CGContextEOClip(c);
                else
                    CGContextClip(c);
                PrAffine2 back;
                if (prAffine2Invert(scope.clip.transform, &back))
                    CGContextConcatCTM(c, affineOf(back));
                else
                    CGContextClipToRect(c, CGRectZero);
                pushed_.push_back(false);
                break;
            }
            case PrDrawTranslateScopeKind_Layer: {
                auto layer = offscreen(boxOf(scope.bounds));
                layer->scope = scope;
                surfaces_.push_back(std::move(layer));
                pushed_.push_back(true);
                break;
            }
            case PrDrawTranslateScopeKind_Mask:
                surfaces_.push_back(offscreen(surfaces_.back()->box));
                pushed_.push_back(true);
                break;
            default:
                pushed_.push_back(false);
                break;
        }
    }

    void pop(const PrDrawTranslateScope& scope) {
        bool surface = pushed_.back();
        pushed_.pop_back();
        if (!surface) {
            if (scope.kind == PrDrawTranslateScopeKind_Clip)
                CGContextRestoreGState(ctx());
            return;
        }
        std::unique_ptr<Surface> top = std::move(surfaces_.back());
        surfaces_.pop_back();
        PrRect box = prRectFromIRect(top->box);
        if (scope.kind == PrDrawTranslateScopeKind_Mask) {
            surfaces_.back()->mask = maskOf(*top, scope);
            return;
        }
        CGImageRef image = CGBitmapContextCreateImage(top->context);
        CGContextRef c = ctx();
        CGContextSaveGState(c);
        CGContextSetBlendMode(c, blendOf(scope.layer.composite, scope.layer.blendMode));
        CGContextSetAlpha(c, clamped(scope.layer.opacity));
        // Flipped, so that the images draw upright with y down.
        CGContextTranslateCTM(c, box.left, box.bottom);
        CGContextScaleCTM(c, 1, -1);
        CGRect placed = CGRectMake(0, 0, prRectWidth(box), prRectHeight(box));
        if (top->mask != nullptr)
            CGContextClipToMask(c, placed, top->mask);
        if (const PrDrawFilter* filter = scope.layer.filter) {
            const PrDrawFilterNode& n = prDrawFilterNodes(filter)[0];
            const PrAffine2& m = scope.layer.transform;
            PrColor shadow = prColorFromColor16(n.shadow.color);
            CGFloat components[4] = {clamped(shadow.r), clamped(shadow.g), clamped(shadow.b), clamped(shadow.a)};
            CGColorRef color = CGColorCreate(srgb_, components);
            float dx = m.a * n.shadow.offset.x + m.c * n.shadow.offset.y;
            float dy = m.b * n.shadow.offset.x + m.d * n.shadow.offset.y;
            CGContextSetShadowWithColor(c, CGSizeMake(dx, -dy), 2 * n.shadow.sigma.x * prAffine2MaxScale(m), color);
            CGColorRelease(color);
        }
        if (prRectWidth(box) > 0 && prRectHeight(box) > 0)
            CGContextDrawImage(c, placed, image);
        CGContextRestoreGState(c);
        CGImageRelease(image);
    }

    // Returns the mask that the Mask scope drew, as DeviceGray: its alpha or its luminance, inverted if asked.
    CGImageRef maskOf(const Surface& drawn, const PrDrawTranslateScope& scope) {
        PrUVec2 extent{
            uint32_t(CGBitmapContextGetWidth(drawn.context)),
            uint32_t(CGBitmapContextGetHeight(drawn.context)),
        };
        CFMutableDataRef data = CFDataCreateMutable(nullptr, CFIndex(size_t(extent.x) * extent.y));
        CFDataSetLength(data, CFIndex(size_t(extent.x) * extent.y));
        uint8_t* out = CFDataGetMutableBytePtr(data);
        bool luminance = scope.mask.mode == PrDrawMaskMode_Luminance;
        for (size_t i = 0; i < size_t(extent.x) * extent.y; ++i) {
            const uint8_t* in = &drawn.pixels[i * 4];
            uint32_t v = luminance ? (in[2] * 54u + in[1] * 183u + in[0] * 19u + 128) >> 8 : in[3];
            out[i] = uint8_t(scope.mask.invert ? 255 - v : v);
        }
        CGDataProviderRef provider = CGDataProviderCreateWithCFData(data);
        CGImageRef mask = CGImageCreate(extent.x, extent.y, 8, 8, extent.x, gray_, kCGImageAlphaNone, provider, nullptr,
            false, kCGRenderingIntentDefault);
        CGDataProviderRelease(provider);
        CFRelease(data);
        return mask;
    }

    CGColorSpaceRef srgb_;
    CGColorSpaceRef gray_;
    std::vector<std::unique_ptr<Surface>> surfaces_;
    std::vector<bool> pushed_;      // for each open scope, whether it drew into a surface of its own
    std::unordered_map<const PrPath*, CGPathRef> paths_;
    uint64_t picture_ = 0;
    std::map<std::pair<uint64_t, uint16_t>, CGPathRef> glyphs_;
    std::map<uint64_t, CGFontRef> fonts_;
    std::map<std::pair<uint64_t, float>, CTFontRef> sized_;
    std::map<std::tuple<uint32_t, int32_t, int32_t, int32_t, int32_t, uint8_t, uint8_t>, CGImageRef> images_;
    std::vector<CGFloat> components_;
    std::vector<CGFloat> locations_;
    std::vector<CGFloat> dashes_;
    std::vector<PrDrawGradientStop> ramp_;
    std::vector<CGGlyph> glyphIds_;
    std::vector<CGPoint> positions_;
};

} // namespace

std::unique_ptr<Engine> createCoreGraphics(PrDrawRenderer* rasterizer) {
    return std::make_unique<CoreGraphicsEngine>(rasterizer);
}

} // namespace draw_compare

PR_ASSUME_NONNULL_END
