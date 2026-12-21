// The fixture of the SVG tests: a standalone document recorded into a picture, and its painting items as a test reads
// them.

#pragma once

#include "pr/array.h"
#include "pr/css.h"
#include "pr/dom_xml.h"
#include "pr/draw_items.h"
#include "pr/draw_picture.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/mem.h"
#include "pr/path.h"
#include "pr/string.h"
#include "pr/string_ops.h"
#include "pr/svg.h"
#include "pr/svg_render.h"

#include "tools/harness/harness_draw.h"

#include "tools/harness/test.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace harness;
using namespace pr;

// Returns `body` as the content of an outermost svg element in SVG's namespace, with xlink's declared.
inline String svgDocument(PrStringView body) {
    return format("<svg xmlns='http://www.w3.org/2000/svg' xmlns:xlink='http://www.w3.org/1999/xlink'>{}</svg>", body);
}

// What a painting item draws: a shape of each kind of geometry, or another leaf.
enum {
    DrawnKind_Rect,
    DrawnKind_CornerRect,
    DrawnKind_Ellipse,
    DrawnKind_Line,
    DrawnKind_Polyline,
    DrawnKind_Path,
    DrawnKind_Glyphs,
    DrawnKind_Border,
    DrawnKind_Shadow,
    DrawnKind_Decoration,
    DrawnKind_Image,
    DrawnKind_Pixels,
};
typedef uint8_t DrawnKind;

// A painting item, with its geometry in the space that the document is drawn in.
struct Drawn {
    DrawnKind kind;
    PrRect bounds;                  // the geometry's bounds before stroking, mapped into the drawing's space
    PrAffine2 transform;            // the user space of the item to the drawing's space
    PrColor color;
    bool brushed;                         // painted with a brush, such as a gradient's
    const PrDrawBrush* PR_NULLABLE brush; // the brush, valid while the drawing lives
    bool antialias;
    float opacity;                  // the product of the opacities of the layers that hold the item
    uint32_t clips;                 // the number of clips that hold the item

    // The stroke, if the item strokes, with its dashes copied.
    bool stroked;
    PrPathStroke stroke;
    Array<float> dashes;

    PrPathFillRule rule;                      // Path
    PrVec2 radii;                             // Ellipse, and the first corner of a CornerRect
    Array<PrPathVerb> verbs;                  // Path
    const PrPath* PR_NULLABLE path;           // Path, in the item's user space, valid while the drawing lives
    const PrFontGlyphRun* PR_NULLABLE glyphs; // Glyphs, valid while the drawing lives
};

// Records what `draw` records into a picture of its own, and returns the picture with a reference for the caller.
template <typename Draw>
const PrDrawPicture* recordPicture(Draw draw) {
    PrDrawRecorder* recorder = prDrawRecorderCreate();
    prDrawRecorderBegin(recorder);
    draw(recorder);
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    prDrawRecorderDestroy(recorder);
    return picture;
}

// Calls `visit` with each item of `items`, and of the scopes and the pictures that Embed items play among them, a scope
// before what it holds.
template <typename Visit>
void visitItems(PrDrawItems items, Visit&& visit) {
    for (PrDrawItem item : items) {
        visit(item);
        if (prDrawItemKind(item) == PrDrawItemKind_Embed)
            visitItems(prDrawPictureItems(prDrawItemEmbed(item)->picture), visit);
        else if (prDrawItemIsScope(item))
            visitItems(prDrawItemChildren(item), visit);
    }
}

// A document drawn into a picture, and the painting items of the picture in order.
struct Drawing {
    PrDomDocument* document = nullptr;
    const PrDrawPicture* picture = nullptr;
    Array<Drawn> commands;
    PrVec2 extent{};
    mutable Array<uint8_t> rendered;    // the picture rendered over white, once a pixel is asked for

    // Draws the document `source` in a viewport of `viewport`, with `options`, or the defaults if null.
    explicit Drawing(PrStringView source, PrVec2 viewport = PrVec2{100, 100},
            const PrSvgDrawOptions* PR_NULLABLE options = nullptr) {
        document = prDomParseXml(source, "image/svg+xml", nullptr);
        prCssEnable(document);
        prSvgEnable(document);
        REQUIRE(document != nullptr);
        PrSvgElement* root = prSvgElementQuery(prDomElementAsEventTarget(prDomDocumentElement(document)));
        REQUIRE(root != nullptr);
        picture = recordPicture([&](PrDrawRecorder* recorder) { prSvgElementDraw(root, viewport, options, recorder); });
        commands = commandsOf(picture);
        extent = viewport;
    }

    Drawing(const Drawing&) = delete;
    Drawing& operator=(const Drawing&) = delete;

    ~Drawing() {
        prDrawPictureRelease(picture);
        prDomDocumentRelease(document);
    }

    // Returns the items of `kind`.
    Array<const Drawn*> of(DrawnKind kind) const {
        Array<const Drawn*> found;
        for (const Drawn& command : commands)
            if (command.kind == kind)
                found.push(&command);
        return found;
    }

    // Returns the scope items of `kind` that the picture holds, and those of the pictures it plays, in order.
    Array<PrDrawItem> scopes(PrDrawItemKind kind) const {
        Array<PrDrawItem> found;
        visitItems(prDrawPictureItems(picture), [&](PrDrawItem item) {
            if (prDrawItemKind(item) == kind)
                found.push(item);
        });
        return found;
    }

    // Returns the number of clips of geometry `kind` that the picture holds.
    uint32_t clipsOf(PrDrawGeometryKind kind) const {
        uint32_t count = 0;
        for (PrDrawItem clip : scopes(PrDrawItemKind_Clip))
            count += prDrawItemClip(clip).geometry.kind == kind ? 1 : 0;
        return count;
    }

    // Returns the commands that fill, or that stroke.
    Array<const Drawn*> fills() const { return filtered(false); }
    Array<const Drawn*> strokes() const { return filtered(true); }

    // Returns the color of the pixel at `x`, `y` of the drawing rendered on the CPU over white, as "r g b". The drawing
    // is rendered once, on the first pixel asked for.
    String pixel(uint32_t x, uint32_t y) const {
        uint32_t width = uint32_t(extent.x);
        if (rendered.isEmpty()) {
            uint32_t height = uint32_t(extent.y);
            rendered.resize(width * height * 4);
            prMemFill(rendered.data(), 255, rendered.count());
            harnessRenderPicture(picture, PrPixels{rendered.data(), size_t(width) * 4, {width, height}});
        }
        const uint8_t* p = rendered.data() + (size_t(y) * width + x) * 4;
        return format("{} {} {}", p[0], p[1], p[2]);
    }

    // Returns the painting items of `picture` in order, as a drawing reads them, those of the pictures that it plays in
    // their place.
    static Array<Drawn> commandsOf(const PrDrawPicture* picture) {
        Array<Drawn> commands;
        collect(prDrawPictureItems(picture), prAffine2Identity(), 1, 0, commands);
        return commands;
    }

    // Returns the order in which the commands fill and stroke, as `f` for a fill and `s` for a stroke.
    String order() const {
        String out;
        for (const Drawn& command : commands)
            out.append(command.stroked ? 's' : 'f');
        return out;
    }

private:
    static void collect(PrDrawItems items, PrAffine2 transform, float opacity, uint32_t clips, Array<Drawn>& out) {
        for (PrDrawItem item : items) {
            switch (prDrawItemKind(item)) {
                case PrDrawItemKind_Transform: {
                    PrAffine2 inner = prAffine2Concat(prAffine2FromDAffine2(prDrawItemTransform(item)->affine),
                        transform);
                    collect(prDrawItemChildren(item), inner, opacity, clips, out);
                    continue;
                }
                case PrDrawItemKind_Layer:
                    collect(prDrawItemChildren(item), transform, opacity * prDrawItemLayer(item)->opacity, clips, out);
                    continue;
                case PrDrawItemKind_Clip:
                    collect(prDrawItemChildren(item), transform, opacity, clips + 1, out);
                    continue;
                case PrDrawItemKind_Mark:
                    collect(prDrawItemChildren(item), transform, opacity, clips, out);
                    continue;
                case PrDrawItemKind_Embed: {
                    const PrDrawItemEmbedDraw& embed = *prDrawItemEmbed(item);
                    PrAffine2 moved = prAffine2Concat(
                        prAffine2Translate(PrVec2{float(embed.offset.x), float(embed.offset.y)}), transform);
                    collect(prDrawPictureItems(embed.picture), moved, opacity, clips, out);
                    continue;
                }
                default: break;
            }
            out.push(drawnOf(item, transform, opacity, clips));
        }
    }

    static Drawn drawnOf(PrDrawItem item, PrAffine2 transform, float opacity, uint32_t clips) {
        Drawn d{};
        d.transform = transform;
        d.opacity = opacity;
        d.clips = clips;
        d.antialias = prDrawItemEdges(item) != PrDrawEdges_Aliased;
        PrRect local{};
        switch (prDrawItemKind(item)) {
            case PrDrawItemKind_Glyphs: d.kind = DrawnKind_Glyphs; d.glyphs = &prDrawItemGlyphs(item)->run; break;
            case PrDrawItemKind_Border: d.kind = DrawnKind_Border; break;
            case PrDrawItemKind_Shadow: d.kind = DrawnKind_Shadow; break;
            case PrDrawItemKind_Decoration: d.kind = DrawnKind_Decoration; break;
            case PrDrawItemKind_Image: d.kind = DrawnKind_Image; local = prDrawItemImage(item)->destination; break;
            case PrDrawItemKind_Pixels: d.kind = DrawnKind_Pixels; break;
            default: {
                PrDrawGeometry g = prDrawItemGeometry(item);
                d.kind = DrawnKind(DrawnKind_Rect + g.kind);
                d.rule = g.rule;
                switch (g.kind) {
                    case PrDrawGeometryKind_Rect: local = g.rect; break;
                    case PrDrawGeometryKind_CornerRect:
                        local = g.cornerRect.rect;
                        d.radii = g.cornerRect.corners[0].radii;
                        break;
                    case PrDrawGeometryKind_Ellipse:
                        local = PrRect{
                            g.ellipse.center.x - g.ellipse.radii.x, g.ellipse.center.y - g.ellipse.radii.y,
                            g.ellipse.center.x + g.ellipse.radii.x, g.ellipse.center.y + g.ellipse.radii.y,
                        };
                        d.radii = g.ellipse.radii;
                        break;
                    case PrDrawGeometryKind_Line:
                        local = PrRect{
                            prF32Min(g.line.start.x, g.line.end.x), prF32Min(g.line.start.y, g.line.end.y),
                            prF32Max(g.line.start.x, g.line.end.x), prF32Max(g.line.start.y, g.line.end.y),
                        };
                        break;
                    case PrDrawGeometryKind_Path: {
                        // The bounds of the points, which a path with no area, such as a line, has too.
                        const PrVec2* points = prPathPoints(g.path);
                        for (uint32_t p = 0; p < prPathPointCount(g.path); ++p) {
                            PrVec2 at = points[p];
                            if (p == 0)
                                local = PrRect{at.x, at.y, at.x, at.y};
                            else
                                local = PrRect{
                                    prF32Min(local.left, at.x), prF32Min(local.top, at.y),
                                    prF32Max(local.right, at.x), prF32Max(local.bottom, at.y),
                                };
                        }
                        d.path = g.path;
                        const PrPathVerb* verbs = prPathVerbs(g.path);
                        for (uint32_t v = 0; v < prPathVerbCount(g.path); ++v)
                            d.verbs.push(verbs[v]);
                        break;
                    }
                    default: break;
                }
                break;
            }
        }
        d.bounds = mapped(transform, local);
        if (prDrawItemKind(item) != PrDrawItemKind_Image && prDrawItemKind(item) != PrDrawItemKind_Pixels &&
                prDrawItemKind(item) != PrDrawItemKind_Border) {
            d.color = prColorFromColor16(prDrawItemColor(item));
            d.brush = prDrawItemBrush(item);
            d.brushed = d.brush != nullptr;
            if (const PrDrawStroke* stroke = prDrawItemStroke(item)) {
                d.stroked = true;
                d.stroke = stroke->shape;
                for (uint32_t k = 0; k < d.stroke.dashCount; ++k)
                    d.dashes.push(d.stroke.dashes[k]);
                d.stroke.dashes = nullptr;
            }
        }
        return d;
    }

    // Returns the bounds of the corners of `rect` mapped through `transform`, which keeps a rectangle with no area.
    static PrRect mapped(PrAffine2 transform, PrRect rect) {
        PrVec2 corners[] = {
            {rect.left, rect.top}, {rect.right, rect.top}, {rect.left, rect.bottom},
            {rect.right, rect.bottom},
        };
        PrRect out{};
        for (uint32_t i = 0; i < 4; ++i) {
            PrVec2 at = prAffine2MapPoint(transform, corners[i]);
            if (i == 0)
                out = PrRect{at.x, at.y, at.x, at.y};
            else
                out = PrRect{
                    prF32Min(out.left, at.x), prF32Min(out.top, at.y), prF32Max(out.right, at.x),
                    prF32Max(out.bottom, at.y),
                };
        }
        return out;
    }

    Array<const Drawn*> filtered(bool stroked) const {
        Array<const Drawn*> found;
        for (const Drawn& command : commands)
            if (command.stroked == stroked)
                found.push(&command);
        return found;
    }

};

// Returns true if two numbers are within a thousandth of each other.
inline bool near(float a, float b, float tolerance = 1e-3f) {
    return prF32Abs(a - b) <= tolerance;
}

// Returns true if two rectangles are within `tolerance` on each side. Reports both if they are not.
inline bool near(PrRect a, PrRect b, float tolerance = 1e-3f) {
    bool same = near(a.left, b.left, tolerance) && near(a.top, b.top, tolerance) && near(a.right, b.right, tolerance) &&
        near(a.bottom, b.bottom, tolerance);
    if (!same)
        MESSAGE("{" << a.left << ", " << a.top << ", " << a.right << ", " << a.bottom << "} is not {" << b.left <<
            ", " << b.top << ", " << b.right << ", " << b.bottom << "}");
    return same;
}

// Returns the angle that a transform turns the x-axis to, in degrees.
inline float angleOf(PrAffine2 transform) {
    return prF32Atan2(transform.b, transform.a) * 180 / 3.14159265f;
}

// Returns the scale of a transform along its x-axis.
inline float scaleOf(PrAffine2 transform) {
    return prF32Sqrt(transform.a * transform.a + transform.b * transform.b);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
