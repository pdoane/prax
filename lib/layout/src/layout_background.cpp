// Backgrounds: the background layers that a tree interns for its decoration groups, and how they paint.
//
// css-backgrounds-3 - https://drafts.csswg.org/css-backgrounds-3/
// css-images-3 - https://drafts.csswg.org/css-images-3/
// css-images-4 - https://drafts.csswg.org/css-images-4/

#include "layout/src/layout_background.h"

#include "pr/alloc.h"
#include "pr/draw_filter.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"

#include "layout/src/layout_effects.h"

namespace pr_impl {

namespace {

// The seed for hashing a list's key.
constexpr uint64_t kBackgroundSeed = 0x3c6ef372fe94f82bull;

// The most color stops that a repeating conic gradient expands to. A gradient whose period needs more paints its stops'
// average color, which is what its repetitions converge to.
constexpr uint32_t kMaxRepeatedStops = 4096;

template <typename T>
void appendKey(RawArray<uint8_t>& key, const T& value) {
    key.append(reinterpret_cast<const uint8_t*>(&value), uint32_t(sizeof(T)));
}

// Appends the bytes that identify `layers`: every field that painting reads, and the bytes of each layer's image
// (layoutImageKey).
void backgroundKey(RawArray<uint8_t>& key, const PrLayoutBackgroundLayer* layers, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const PrLayoutBackgroundLayer& l = layers[i];
        uint8_t bytes[] = {l.repeatX, l.repeatY, l.attachment, l.origin, l.clip, l.size, l.blendMode, l.composite};
        appendKey(key, bytes);
        uint32_t words[] = {l.sizeX.bits, l.sizeY.bits, l.positionX.bits, l.positionY.bits};
        appendKey(key, words);
        layoutImageKey(key, l);
    }
}

// Adds `delta` to the references of what the layers name: the compounds of their lengths, and what their images name
// (layoutImageCount).
void countLayers(LayoutCompounds* compounds, const PrLayoutBackgroundLayer* layers, uint32_t count, uint32_t delta) {
    for (uint32_t i = 0; i < count; ++i) {
        const PrLayoutBackgroundLayer& l = layers[i];
        const PrLayoutLength lengths[] = {l.sizeX, l.sizeY, l.positionX, l.positionY};
        for (PrLayoutLength length : lengths)
            layoutCompoundsCount(compounds, length.bits, delta);
        layoutImageCount(compounds, l, delta);
    }
}

void freeEntry(LayoutBackground& entry) {
    for (uint32_t i = 0; entry.layers != nullptr && i < entry.count; ++i)
        layoutImageFree(entry.layers[i]);
    prMemoryFree(entry.layers);
    entry.key.reset();
    entry = LayoutBackground{};
}

// ---------------------------------------------------------------------------------------------------------------------
// Painting

float resolvePx(const LayoutCompounds* compounds, PrLayoutLength length, float base) {
    return prLayoutUnitToPx(layoutLengthResolve(compounds, length, prLayoutUnitFromPx(base)));
}

bool hasWidth(const PrLayoutNaturalSize& n) {
    return n.width.raw >= 0;
}
bool hasHeight(const PrLayoutNaturalSize& n) {
    return n.height.raw >= 0;
}

// Returns the natural ratio, width over height, or zero for none.
float ratioOf(const PrLayoutNaturalSize& n) {
    if (hasWidth(n) && hasHeight(n))
        return n.height.raw > 0 ? float(n.width.raw) / float(n.height.raw) : 0;
    return n.ratio > 0 ? n.ratio : 0;
}

// Returns the size of a layer's image in a positioning area of `area` (css-backgrounds-3/#background-size), before
// round repetition adjusts it. An image with no natural dimensions, such as a gradient, takes the area's in each axis
// that its size leaves auto.
PrVec2 imageSize(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer, PrVec2 area) {
    PrLayoutNaturalSize natural = layer.kind == PrLayoutImageKind_Gradient ? prLayoutNaturalSizeNone() : layer.natural;
    float ratio = ratioOf(natural);
    if (layer.size == PrLayoutBackgroundSize_Cover || layer.size == PrLayoutBackgroundSize_Contain) {
        if (ratio <= 0)
            return area;
        bool cover = layer.size == PrLayoutBackgroundSize_Cover;
        bool widthFirst = cover ? area.x / area.y > ratio : area.x / area.y <= ratio;
        return widthFirst ? PrVec2{area.x, area.x / ratio} : PrVec2{area.y * ratio, area.y};
    }
    bool autoX = layoutLengthIsAuto(layer.sizeX);
    bool autoY = layoutLengthIsAuto(layer.sizeY);
    float x = autoX ? 0 : prF32Max(resolvePx(compounds, layer.sizeX, area.x), 0);
    float y = autoY ? 0 : prF32Max(resolvePx(compounds, layer.sizeY, area.y), 0);
    float naturalX = prLayoutUnitToPx(natural.width);
    float naturalY = prLayoutUnitToPx(natural.height);
    if (autoX && autoY) {
        // The default sizing algorithm (css-images-3/#default-sizing), with the area as the default object size.
        if (hasWidth(natural) && hasHeight(natural))
            return PrVec2{naturalX, naturalY};
        if (hasWidth(natural))
            return PrVec2{naturalX, ratio > 0 ? naturalX / ratio : area.y};
        if (hasHeight(natural))
            return PrVec2{ratio > 0 ? naturalY * ratio : area.x, naturalY};
        if (ratio > 0)
            return area.x / area.y > ratio ? PrVec2{area.y * ratio, area.y} : PrVec2{area.x, area.x / ratio};
        return area;
    }
    if (autoX)
        x = ratio > 0 ? y * ratio : hasWidth(natural) ? naturalX : area.x;
    if (autoY)
        y = ratio > 0 ? x / ratio : hasHeight(natural) ? naturalY : area.y;
    return PrVec2{x, y};
}

// One axis of a layer's tiling: where its first tile starts, the tile's size, the gap between tiles, and whether tiles
// repeat.
struct TileAxis {
    float start;
    float size;
    float spacing;
    bool repeats;
};

// Places one axis of a layer in a positioning area from `low` to `low + extent`, for an image of `size` that its
// repetition has already rounded (css-backgrounds-3/#background-repeat, #background-position).
TileAxis placeAxis(const LayoutCompounds* compounds, PrLayoutBackgroundRepeat repeat, PrLayoutLength position,
        float low, float extent, float size) {
    TileAxis axis{.start = low + resolvePx(compounds, position, extent - size), .size = size};
    switch (repeat) {
        case PrLayoutBackgroundRepeat_Repeat:
        case PrLayoutBackgroundRepeat_Round:
            axis.repeats = true;
            break;
        case PrLayoutBackgroundRepeat_Space: {
            // As many whole copies as fit, the first and last against the area's edges. Fewer than two copies are
            // placed as one, by the position.
            float copies = size > 0 ? prF32Floor(extent / size) : 0;
            if (copies >= 2) {
                axis.start = low;
                axis.spacing = (extent - copies * size) / (copies - 1);
                axis.repeats = true;
            }
            break;
        }
        default:
            break;
    }
    return axis;
}

// Returns the number of whole copies of `size` that `round` fits in `extent`, at least one.
float roundCopies(float extent, float size) {
    float copies = prF32Round(extent / size);
    return copies < 1 ? 1 : copies;
}

// A gradient's stops as draw takes them. Until normalize maps them to the range that the brush spans, each offset is
// the stop's position, as a fraction of the gradient line, ray or turn.
struct ResolvedStops {
    RawArray<PrDrawColorStop> stops;
    float first;                    // the first color stop's position
    float last;                     // the last color stop's position
};

// Resolves a gradient's stop positions against the length of its line or ray, `length`
// (css-images-4/#color-stop-fixup). A conic gradient's positions are percentages of a turn, with a length of 1.
void resolveStops(const LayoutCompounds* compounds, const PrLayoutGradient& g, float length, ResolvedStops* out) {
    struct Stop {
        float position;
        bool positioned;
        bool hint;
        PrDrawColorStop paint;               // the color and hue
        RawArray<PrDrawColorStop> followers; // the colors and hues of the stops at its position that follow it
    };
    auto paintOf = [](const PrLayoutColorStop& s) {
        return PrDrawColorStop{.color = s.color, .hue = s.hue, .hasHue = s.hasHue};
    };
    RawArray<Stop> stops;
    for (uint32_t i = 0; i < g.stopCount; ++i) {
        const PrLayoutColorStop& s = g.stops[i];
        // A color stop at none follows the color stop before it, and the fixup does not see it.
        if (s.kind == PrLayoutColorStopKind_Color && layoutLengthIsNone(s.position)) {
            if (stops.count != 0 && !stops.last().hint)
                stops.last().followers.push(paintOf(s));
            continue;
        }
        Stop stop{.hint = s.kind == PrLayoutColorStopKind_Hint, .paint = paintOf(s)};
        stop.positioned = !layoutLengthIsAuto(s.position);
        if (stop.positioned && length > 0)
            stop.position = resolvePx(compounds, s.position, length) / length;
        else if (stop.positioned && prLayoutWordKind(s.position.bits) == PrLayoutWordKind_Percent)
            stop.position = prLayoutWordPercentValue(s.position.bits) / 100;
        else if (stop.positioned)
            stop.position = 0;
        // A hint must lie between color stops. One that does not is dropped.
        if (stop.hint && (stops.count == 0 || stops.last().hint || !stop.positioned))
            continue;
        stops.push(stop);
    }
    while (stops.count != 0 && stops.last().hint)
        stops.pop();
    // The first and last color stops default to the ends. A stop before an earlier one moves to it.
    if (stops.count != 0 && !stops.data[0].positioned) {
        stops.data[0].position = 0;
        stops.data[0].positioned = true;
    }
    if (stops.count != 0 && !stops.last().positioned) {
        stops.last().position = 1;
        stops.last().positioned = true;
    }
    float largest = -kPrF32Infinity;
    for (uint32_t i = 0; i < stops.count; ++i) {
        if (!stops.data[i].positioned)
            continue;
        stops.data[i].position = prF32Max(stops.data[i].position, largest);
        largest = stops.data[i].position;
    }
    // A run of color stops with no position is spread evenly between the positioned stops around it.
    for (uint32_t i = 0; i < stops.count;) {
        if (stops.data[i].positioned) {
            ++i;
            continue;
        }
        uint32_t end = i;
        while (!stops.data[end].positioned)
            ++end;
        float from = stops.data[i - 1].position;
        float to = stops.data[end].position;
        for (uint32_t k = i; k < end; ++k)
            stops.data[k].position = from + (to - from) * float(k - i + 1) / float(end - i + 1);
        i = end;
    }
    out->stops.clear();
    out->first = stops.count != 0 ? stops.data[0].position : 0;
    out->last = stops.count != 0 ? stops.last().position : 1;
    for (uint32_t i = 0; i < stops.count; ++i) {
        const Stop& s = stops.data[i];
        if (s.hint) {
            // A hint is a fraction of the gap between the color stops around it. A hint at either stop leaves a hard
            // edge there.
            float previous = stops.data[i - 1].position;
            float gap = stops.data[i + 1].position - previous;
            float fraction = gap > 0 ? (s.position - previous) / gap : 0.5f;
            out->stops.last().hint = prF32Clamp(fraction, 1e-4f, 1 - 1e-4f);
            continue;
        }
        PrDrawColorStop paint = s.paint;
        paint.offset = s.position;
        out->stops.push(paint);
        for (uint32_t f = 0; f < s.followers.count; ++f) {
            paint = s.followers.data[f];
            paint.offset = s.position;
            out->stops.push(paint);
        }
    }
    for (uint32_t i = 0; i < stops.count; ++i)
        stops.data[i].followers.reset();
    stops.reset();
}

// Maps the stops' positions to offsets of the range from `low` to `high`, which the brush spans from 0 to 1.
void normalize(ResolvedStops* resolved, float low, float high) {
    float span = high - low;
    for (uint32_t i = 0; i < resolved->stops.count; ++i) {
        PrDrawColorStop& stop = resolved->stops.data[i];
        stop.offset = (stop.offset - low) / span;
    }
}

// Expands a repeating conic gradient's stops over one whole turn, as offsets of the turn.
bool repeatOverTurn(ResolvedStops* resolved) {
    float period = resolved->last - resolved->first;
    if (!(period > 0))
        return false;
    uint32_t perPeriod = resolved->stops.count;
    float copies = prF32Ceil(1 / period) + 2;
    if (copies * float(perPeriod) > float(kMaxRepeatedStops))
        return false;
    RawArray<PrDrawColorStop> turn;
    // The first copy starts at or before the turn's start, and the last ends at or after its end.
    float shift = -period * prF32Ceil(resolved->first / period) - period;
    for (uint32_t c = 0; float(c) < copies; ++c) {
        for (uint32_t i = 0; i < perPeriod; ++i) {
            PrDrawColorStop stop = resolved->stops.data[i];
            stop.offset += shift + float(c) * period;
            turn.push(stop);
        }
    }
    resolved->stops.reset();
    resolved->stops = turn;
    return true;
}

// The average color of a gradient's stops, by the length of each segment, with straight alpha.
PrColor16 averageColor(const ResolvedStops& resolved) {
    const RawArray<PrDrawColorStop>& s = resolved.stops;
    float sum[4] = {};
    float total = 0;
    for (uint32_t i = 0; i + 1 < s.count; ++i) {
        float width = s.data[i + 1].offset - s.data[i].offset;
        PrColor a = prColorFromColor16(s.data[i].color);
        PrColor b = prColorFromColor16(s.data[i + 1].color);
        sum[0] += width * (a.r * a.a + b.r * b.a) / 2;
        sum[1] += width * (a.g * a.a + b.g * b.a) / 2;
        sum[2] += width * (a.b * a.a + b.b * b.a) / 2;
        sum[3] += width * (a.a + b.a) / 2;
        total += width;
    }
    if (!(total > 0) && s.count != 0)
        return s.last().color;
    float alpha = sum[3] / total;
    if (!(alpha > 0))
        return PR_COLOR16(0, 0, 0, 0);
    return prColor16FromColor(PrColor{sum[0] / total / alpha, sum[1] / total / alpha, sum[2] / total / alpha, alpha});
}

// The ending shape's radii of a radial gradient centered at `center` in an image of `size`
// (css-images-3/#radial-gradient-syntax).
PrVec2 radialRadii(const LayoutCompounds* compounds, const PrLayoutGradient& g, PrVec2 center, PrVec2 size) {
    bool circle = g.shape == PrLayoutRadialShape_Circle;
    if (g.extent == PrLayoutRadialExtent_Radii) {
        float rx = prF32Max(resolvePx(compounds, g.radiusX, size.x), 0);
        float ry = circle ? rx : prF32Max(resolvePx(compounds, g.radiusY, size.y), 0);
        return PrVec2{rx, ry};
    }
    float left = prF32Abs(center.x);
    float right = prF32Abs(size.x - center.x);
    float top = prF32Abs(center.y);
    float bottom = prF32Abs(size.y - center.y);
    bool closest = g.extent == PrLayoutRadialExtent_ClosestSide || g.extent == PrLayoutRadialExtent_ClosestCorner;
    float sideX = closest ? prF32Min(left, right) : prF32Max(left, right);
    float sideY = closest ? prF32Min(top, bottom) : prF32Max(top, bottom);
    bool side = g.extent == PrLayoutRadialExtent_ClosestSide || g.extent == PrLayoutRadialExtent_FarthestSide;
    if (side) {
        if (circle) {
            float r = closest ? prF32Min(sideX, sideY) : prF32Max(sideX, sideY);
            return PrVec2{r, r};
        }
        return PrVec2{sideX, sideY};
    }
    // A corner: the circle through it, or the ellipse through it with the aspect ratio of the same side ellipse.
    if (circle) {
        float r = prF32Sqrt(sideX * sideX + sideY * sideY);
        return PrVec2{r, r};
    }
    if (sideX <= 0 || sideY <= 0)
        return PrVec2{sideX, sideY};
    float ratio = sideX / sideY;
    float ry = prF32Sqrt(sideX * sideX / (ratio * ratio) + sideY * sideY);
    return PrVec2{ry * ratio, ry};
}

// Returns the brush of a gradient drawn over `tile`. The brush's stops are in `resolved`, which must outlive it.
// Returns false if the gradient paints one color, written to `solid`.
//
// A brush pads past its range by clamping its parameter to 0 and 1, so its range covers every stop: a linear gradient
// spans its line and its stops beyond the line, a radial gradient spans its ray from the center, and a conic gradient
// spans its turn. A repeating gradient spans one period instead.
bool gradientBrush(const LayoutCompounds* compounds, const PrLayoutGradient& g, PrRect tile, ResolvedStops* resolved,
        PrDrawBrush* out, PrColor16* solid) {
    PrVec2 size{tile.right - tile.left, tile.bottom - tile.top};
    PrVec2 origin{tile.left, tile.top};
    float length = 1;
    PrVec2 direction{};
    PrVec2 center{};
    PrVec2 radii{};
    float degrees = g.angle;
    switch (g.kind) {
        case PrLayoutGradientKind_Linear: {
            if (g.corner != PrLayoutGradientCorner_None) {
                float toward = prF32Atan2(size.y, size.x) * 180 / kPrF32Pi;
                switch (g.corner) {
                    case PrLayoutGradientCorner_TopRight: degrees = toward; break;
                    case PrLayoutGradientCorner_BottomRight: degrees = 180 - toward; break;
                    case PrLayoutGradientCorner_BottomLeft: degrees = 180 + toward; break;
                    default: degrees = 360 - toward; break;
                }
            }
            float radians = degrees * kPrF32Pi / 180;
            direction = PrVec2{prF32Sin(radians), -prF32Cos(radians)};
            length = prF32Abs(size.x * direction.x) + prF32Abs(size.y * direction.y);
            break;
        }
        case PrLayoutGradientKind_Radial: {
            center = PrVec2{resolvePx(compounds, g.centerX, size.x), resolvePx(compounds, g.centerY, size.y)};
            radii = radialRadii(compounds, g, center, size);
            // A degenerate ellipse is drawn as a very thin one (css-images-3/#degenerate-radials).
            constexpr float kThin = 1.0f / 1024;
            radii = PrVec2{prF32Max(radii.x, kThin), prF32Max(radii.y, kThin)};
            length = radii.x;
            break;
        }
        default:
            center = PrVec2{resolvePx(compounds, g.centerX, size.x), resolvePx(compounds, g.centerY, size.y)};
            break;
    }
    resolveStops(compounds, g, length, resolved);
    if (resolved->stops.count == 0) {
        *solid = PR_COLOR16(0, 0, 0, 0);
        return false;
    }
    float period = resolved->last - resolved->first;
    if (g.repeating && !(period > 0)) {
        *solid = averageColor(*resolved);
        return false;
    }
    PrDrawBrush brush{};
    switch (g.kind) {
        case PrLayoutGradientKind_Linear: {
            float low = g.repeating ? resolved->first : prF32Min(resolved->first, 0);
            float high = g.repeating ? resolved->last : prF32Max(resolved->last, 1);
            normalize(resolved, low, high);
            PrVec2 middle = origin + size * 0.5f;
            PrVec2 start = middle + direction * (length * (low - 0.5f));
            PrVec2 end = middle + direction * (length * (high - 0.5f));
            brush = prDrawBrushLinear(start, end, resolved->stops.data, resolved->stops.count);
            break;
        }
        case PrLayoutGradientKind_Radial: {
            // A ray has no negative radius, so a repeating gradient moves its period out by whole periods.
            float low = 0;
            float high = prF32Max(resolved->last, 1);
            if (g.repeating) {
                float shift = resolved->first < 0 ? period * prF32Ceil(-resolved->first / period) : 0;
                low = resolved->first + shift;
                high = resolved->last + shift;
                for (uint32_t i = 0; i < resolved->stops.count; ++i)
                    resolved->stops.data[i].offset += shift;
            }
            normalize(resolved, low, high);
            PrVec2 at = origin + center;
            brush = prDrawBrushRadial(at, radii.x * low, at, radii.x * high, resolved->stops.data,
                resolved->stops.count);
            // An ellipse is the circle of its horizontal radius, scaled vertically about its center.
            if (radii.y != radii.x)
                brush.transform = prAffine2Concat(prAffine2Concat(prAffine2Translate(PrVec2{-at.x, -at.y}),
                    prAffine2Scale(PrVec2{1, radii.y / radii.x})), prAffine2Translate(at));
            break;
        }
        default:
            if (g.repeating && !repeatOverTurn(resolved)) {
                *solid = averageColor(*resolved);
                return false;
            }
            // The turn starts up, at the gradient's angle.
            brush = prDrawBrushConic(origin + center, (degrees - 90) * kPrF32Pi / 180, resolved->stops.data,
                resolved->stops.count);
            break;
    }
    brush.extend = g.repeating && g.kind != PrLayoutGradientKind_Conic ? PrDrawExtend_Repeat : PrDrawExtend_Pad;
    brush.interpolationSpace = g.space;
    brush.hueMethod = g.hueMethod;
    *out = brush;
    return true;
}

// Sets `out` to one tile of a gradient over `rect`, drawn as it is over `tile`, compositing by `blendMode` and
// `composite`.
void gradientFill(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutGradient& g, PrRect tile, PrRect rect,
        PrDrawBlendMode blendMode, PrDrawComposite composite, LayoutBackgroundFill* out) {
    ResolvedStops resolved{};
    PrColor16 solid{};
    *out = LayoutBackgroundFill{.rect = rect, .blendMode = blendMode, .composite = composite};
    out->brushed = gradientBrush(compounds, g, tile, &resolved, &out->brush, &solid);
    if (!out->brushed)
        out->color = solid;
    out->stops = resolved.stops;
}

// Records `fill` into `recorder`, with its rect's edges as `edges` says.
void drawFill(const LayoutBackgroundFill& fill, PrDrawEdges edges, PrDrawRecorder* recorder) {
    PrDrawGeometry rect = prDrawGeometryRect(fill.rect);
    if (fill.brushed || prFloat16ToFloat(fill.color.a) > 0)
        prDrawShape(recorder, rect, layoutBackgroundFillPaint(fill, edges));
}

// What identifies a painter's drawing, as its bytes are hashed.
PR_NO_PADDING_BEGIN
struct DrawingKey {
    const void* PR_NULLABLE context;
    PrLayoutPaintFn paint;
    PrVec2 extent;
};
PR_NO_PADDING_END

// Returns the hash of a painter's drawing at `extent`.
uint32_t drawingHash(const PrLayoutPainter& painter, PrVec2 extent) {
    DrawingKey key{painter.context, painter.paint, extent};
    return uint32_t(prHashBytes(&key, sizeof(DrawingKey), kBackgroundSeed));
}

// Drops the least recently drawn of `entries` if there are kLayoutPainterMaxDrawings, so that one more fits.
template <typename Entry, typename Erase>
void makeRoom(const RawArray<Entry>& entries, uint32_t paint, Erase erase) {
    if (entries.count < kLayoutPainterMaxDrawings)
        return;
    uint32_t oldest = 0;
    for (uint32_t i = 1; i < entries.count; ++i) {
        if (paint - entries.data[i].used > paint - entries.data[oldest].used)
            oldest = i;
    }
    erase(oldest);
}

// Returns what `painter` draws at `extent`, with a reference for the caller: the drawing that the tree keeps, if it
// keeps one that the painter would draw again, or a new one. A new drawing that awaits textures is waited for, as an
// image is. Sets `*kept` if the tree keeps the drawing that it returns.
const PrDrawPicture* paintedDrawing(LayoutTextures* textures, const PrLayoutPainter& painter, PrVec2 extent, bool* kept) {
    *kept = false;
    LayoutPainterDrawings* drawings = &textures->drawings;
    bool keeps = !drawings->bypass && painter.retain != nullptr && painter.release != nullptr;
    uint64_t generation = 0;
    if (textures->cache != nullptr)
        generation = prTextureCacheGeneration(textures->cache);
    uint32_t hash = drawingHash(painter, extent);
    if (keeps) {
        uint32_t at = drawings->index.find(hash, [&](uint32_t i) {
            const LayoutPainterDrawing& d = drawings->entries.data[i];
            return d.painter.context == painter.context && d.painter.paint == painter.paint &&
                d.extent.x == extent.x && d.extent.y == extent.y;
        });
        if (at != kHashMissing && drawings->entries.data[at].generation == generation) {
            LayoutPainterDrawing& found = drawings->entries.data[at];
            found.used = drawings->paint;
            prDrawPictureRetain(found.picture);
            *kept = true;
            return found.picture;
        }
        // A drawing of another generation draws the textures of another device.
        if (at != kHashMissing)
            layoutPainterDrawingsErase(drawings, at);
    }
    PrDrawRecorder* recorder = layoutRecorderBegin(textures);
    drawings->drewRoot = false;
    painter.paint(painter.context, extent, recorder);
    const PrDrawPicture* drawn = layoutRecorderFinish(textures, recorder);
    layoutTexturesAwait(textures, drawn);
    if (!keeps || drawings->drewRoot)
        return drawn;
    makeRoom(drawings->entries, drawings->paint, [&](uint32_t i) { layoutPainterDrawingsErase(drawings, i); });
    prLayoutPainterRetain(painter);
    prDrawPictureRetain(drawn);
    drawings->index.insert(hash, drawings->entries.count);
    drawings->entries.push(LayoutPainterDrawing{
        .painter = painter,
        .extent = extent,
        .picture = drawn,
        .generation = generation,
        .hash = hash,
        .used = drawings->paint,
    });
    *kept = true;
    return drawn;
}

// Returns how a layer's image is sampled where it is drawn at another size.
PrDrawSampling samplingOf(const PrLayoutBackgroundLayer& layer) {
    if (layer.rendering == PrLayoutImageRendering_Auto || layer.kind == PrLayoutImageKind_Gradient)
        return PrDrawSampling_Linear;
    return PrDrawSampling_Nearest;
}

// Returns a picture that draws `fade` over the rectangle from the origin to `size` (css-images-4/#cross-fade-painting):
// each item's image stretched over it and added in at its weight. The picture is a source, which a renderer renders as
// an image that starts transparent (PrDrawSourceKind_Picture), so the image holds the weighted sum of the images'
// premultiplied pixels. The weights sum to at most one, so the sum's alpha is at most one. An unfiltered gradient,
// which a solid color is, draws as a fill of its own, at its weight, so that its colors reach the sum unrounded. An
// image whose texture has not arrived adds nothing.
const PrDrawPicture* crossFadePicture(LayoutTextures* textures, const LayoutCompounds* PR_NULLABLE compounds,
        const PrLayoutCrossFade& fade, PrVec2 size) {
    PrRect own{0, 0, size.x, size.y};
    PrDrawRecorder* recorder = layoutRecorderBegin(textures);
    for (uint32_t i = 0; i < fade.itemCount; ++i) {
        const PrLayoutCrossFadeItem& item = fade.items[i];
        if (!(item.weight > 0))
            continue;
        if (item.image.kind == PrLayoutImageKind_Gradient && item.image.filterCount == 0) {
            LayoutBackgroundFill fill{};
            gradientFill(compounds, item.image.gradient, own, own, PrDrawBlendMode_Normal, PrDrawComposite_Lighter, &fill);
            fill.brush.opacity *= item.weight;
            fill.color.a = prFloat16FromFloat(prFloat16ToFloat(fill.color.a) * item.weight);
            drawFill(fill, PrDrawEdges_Antialiased, recorder);
            layoutBackgroundFillReset(&fill);
            continue;
        }
        const PrDrawPicture* drawn = nullptr;
        PrDrawSampling sampling = PrDrawSampling_Linear;
        PrDrawSource source = layoutImageSource(textures, compounds, item.image, size, &drawn, &sampling);
        if (prDrawSourceIsValid(source)) {
            PrDrawBrush brush = prDrawBrushImage(source, own, sampling);
            brush.opacity = item.weight;
            brush.image.tiles.flags = PrDrawTileFlag_Clamped;
            if (item.image.kind == PrLayoutImageKind_Image && item.image.filterCount == 0)
                brush.image.limit = item.image.limit;
            prDrawShape(recorder, prDrawGeometryRect(own), {.brush = &brush, .composite = PrDrawComposite_Lighter});
        }
        prDrawPictureRelease(drawn);
    }
    return layoutRecorderFinish(textures, recorder);
}

// Returns the source of a layer's image drawn at `size`, before its filter list, and writes the sampling that draws it
// to `sampling`. A picture that the source reads may be written to `drawn`, which the caller releases. The picture that
// records the source holds its texture or picture.
//
// An image is asked for at the detail that `size` shows in target pixels, as a replaced element's image is, so a large
// image drawn small realizes a preview of about that size. A smooth image asks for mip levels, which the cache makes
// where `size` minifies it (PrTextureCacheFlag_Levels), and is sampled from them if it has them, as a replaced
// element's image is.
PrDrawSource unfilteredSource(LayoutTextures* textures, const LayoutCompounds* PR_NULLABLE compounds,
        const PrLayoutBackgroundLayer& layer, PrVec2 size, const PrDrawPicture* PR_NULLABLE* PR_NONNULL drawn,
        PrDrawSampling* sampling) {
    PrRect own{0, 0, size.x, size.y};
    *sampling = samplingOf(layer);
    switch (layer.kind) {
        case PrLayoutImageKind_Image: {
            // An image draws its texture, which draws nothing until it arrives.
            const PrTextureDesc& desc = *prTextureSourceDesc(layer.image);
            PrUVec2 texels = desc.extent;
            float ratio = textures->pixelRatio > 0 ? textures->pixelRatio : 1;
            PrVec2 shownPixels{size.x * ratio, size.y * ratio};
            bool smooth = layer.rendering == PrLayoutImageRendering_Auto;
            PrTextureCacheAsk ask = prTextureCacheAskEncoded(smooth ? PrTextureCacheFlag_Levels : 0);
            ask.detail = uint32_t(prF32Ceil(prF32Max(prF32Max(shownPixels.x, shownPixels.y), 1)));
            const PrTexture* texture = nullptr;
            if (!layoutTextureOf(textures, layer.image, ask, true, nullptr, &texture))
                return PrDrawSource{};
            // The picture that records the source holds the texture. A smooth image samples the mip levels that the
            // cache makes where the image is minified.
            prTextureRelease(texture);
            if (smooth)
                *sampling = PrDrawSampling_Mipmap;
            if (!layer.upright || desc.orientation == 0)
                return prDrawSourceTexture(texture, PrRect{0, 0, float(texels.x), float(texels.y)}, 0);
            // If the orientation turns or mirrors the image, the image is drawn upright into a picture of its displayed
            // size, at one texel to the px. Every use of the source reads that picture.
            PrUVec2 shown = prTextureDescDisplayedExtent(&desc);
            PrRect displayed{0, 0, float(shown.x), float(shown.y)};
            PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, displayed, desc.orientation), displayed,
                samplingOf(layer));
            PrRect extent{0, 0, float(desc.extent.x), float(desc.extent.y)};
            prDrawBrushImageUpright(&brush, desc.orientation, extent);
            PrDrawRecorder* recorder = layoutRecorderBegin(textures);
            PrDrawGeometry rect = prDrawGeometryRect(displayed);
            prDrawShape(recorder, rect, {.brush = &brush});
            *drawn = layoutRecorderFinish(textures, recorder);
            *sampling = samplingOf(layer);
            return prDrawSourcePicture(*drawn, displayed);
        }
        case PrLayoutImageKind_Picture: {
            float width = hasWidth(layer.natural) ? prLayoutUnitToPx(layer.natural.width) : size.x;
            float height = hasHeight(layer.natural) ? prLayoutUnitToPx(layer.natural.height) : size.y;
            return prDrawSourcePicture(layer.picture, PrRect{0, 0, width, height});
        }
        case PrLayoutImageKind_Painter: {
            // A painter draws at the size that it is shown at, rather than being scaled to it.
            bool kept = false;
            *drawn = paintedDrawing(textures, layer.painter, size, &kept);
            return prDrawSourcePicture(*drawn, own);
        }
        case PrLayoutImageKind_CrossFade:
            *drawn = crossFadePicture(textures, compounds, layer.crossFade, size);
            return prDrawSourcePicture(*drawn, own);
        default: {
            PrDrawRecorder* recorder = layoutRecorderBegin(textures);
            layoutBackgroundDrawGradient(compounds, layer.gradient, own, own, PrDrawEdges_Antialiased, recorder);
            *drawn = layoutRecorderFinish(textures, recorder);
            return prDrawSourcePicture(*drawn, own);
        }
    }
}

// Returns the filter of a layer's filter list for its image drawn over `own`, or null if a source of the list draws
// nothing. The filter region is `own`, within the region of a source that ends the list
// (filter-effects-1/#FilterCSSImageValue).
const PrDrawFilter* PR_NULLABLE imageFilterOf(const PrLayoutBackgroundLayer& layer, PrRect own) {
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    PrDrawFilterInput at = PrDrawFilterInput_Source;
    PrRect region = own;
    bool hidden = false;
    for (uint32_t i = 0; i < layer.filterCount && !hidden; ++i) {
        const PrLayoutFilter& f = layer.filters[i];
        region = own;
        if (f.kind != PrLayoutFilterKind_Source) {
            at = layoutFilterAppend(f, at, PrImageEdgeMode_Duplicate, builder);
            continue;
        }
        const PrLayoutSourceFunctions* functions = f.source.functions;
        if (functions == nullptr || functions->filter == nullptr)
            continue;
        PrRect made{};
        hidden = !layoutSourceFilterAppend(f.source, own, own, builder, &at, &made);
        if (made.right > made.left && made.bottom > made.top)
            region = prRectIntersect(own, made);
    }
    // A list whose items added no node filters as the identity.
    if (at == PrDrawFilterInput_Source) {
        PrDrawFilterNode node{};
        node.kind = PrDrawFilterKind_Offset;
        node.space = PrColorSpace_Srgb;
        node.inputs[0] = at;
        prDrawFilterBuilderAdd(builder, &node);
    }
    prDrawFilterBuilderSetRegion(builder, region);
    const PrDrawFilter* filter = hidden ? nullptr : prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

bool isEmpty(PrRect r) {
    return !(r.right > r.left && r.bottom > r.top);
}

// Adds `ask` for `image` to the asks that the tree waits for, unless it is already among them. The caller passes an ask
// whose version has not arrived.
void waitFor(LayoutTextures& textures, const PrTextureSource* image, PrTextureCacheAsk ask, bool plays,
        const PrTextureTimeline* PR_NULLABLE timeline) {
    RawArray<LayoutTextureAsk>& waiting = textures.waiting;
    PrTextureTimeline on = timeline != nullptr ? *timeline : PrTextureTimeline{};
    for (uint32_t i = 0; i < waiting.count; ++i) {
        const PrTextureCacheAsk& other = waiting.data[i].ask;
        if (waiting.data[i].image == image && waiting.data[i].plays == plays &&
                prTextureTimelineEqual(&waiting.data[i].timeline, &on) && other.flags == ask.flags &&
                other.values == ask.values &&
                other.alpha == ask.alpha && other.channels == ask.channels && other.priority == ask.priority &&
                other.detail == ask.detail)
            return;
    }
    prTextureSourceRetain(image);
    waiting.push(LayoutTextureAsk{image, ask, plays, on});
}

// Empties the asks that the tree waits for, and releases their images.
void stopWaiting(LayoutTextures& textures) {
    for (uint32_t i = 0; i < textures.waiting.count; ++i)
        prTextureSourceRelease(textures.waiting.data[i].image);
    textures.waiting.clear();
}

// Where a layer's image paints in its boxes: the rectangle that it covers, the tile that one copy of the image spans
// and the tile's size, and the gaps between the copies along the axes that repeat.
struct LayerPlacement {
    PrRect rect;
    PrRect tile;
    PrVec2 size;
    PrVec2 spacing;
    bool repeatsX;
    bool repeatsY;
};

// Places a layer's image in `boxes`. Returns false if it paints nothing.
bool placeLayer(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer,
        const LayoutBackgroundBoxes& boxes, LayerPlacement* out) {
    if (layer.kind == PrLayoutImageKind_None)
        return false;
    PrRect area = boxes.boxes[layer.origin];
    PrRect painted = isEmpty(boxes.area) ? boxes.boxes[prLayoutBackgroundClipBox(layer.clip)] : boxes.area;
    PrVec2 extent{area.right - area.left, area.bottom - area.top};
    if (isEmpty(painted) || !(extent.x > 0) || !(extent.y > 0))
        return false;
    PrVec2 size = layoutBackgroundTileSize(compounds, layer, extent);
    if (!(size.x > 0) || !(size.y > 0))
        return false;
    TileAxis x = placeAxis(compounds, layer.repeatX, layer.positionX, area.left, extent.x, size.x);
    TileAxis y = placeAxis(compounds, layer.repeatY, layer.positionY, area.top, extent.y, size.y);
    PrRect tile{x.start, y.start, x.start + size.x, y.start + size.y};
    PrRect rect = painted;
    if (!x.repeats) {
        rect.left = prF32Max(rect.left, tile.left);
        rect.right = prF32Min(rect.right, tile.right);
    }
    if (!y.repeats) {
        rect.top = prF32Max(rect.top, tile.top);
        rect.bottom = prF32Min(rect.bottom, tile.bottom);
    }
    if (isEmpty(rect))
        return false;
    *out = LayerPlacement{
        .rect = rect,
        .tile = tile,
        .size = size,
        .spacing = PrVec2{x.spacing, y.spacing},
        .repeatsX = x.repeats,
        .repeatsY = y.repeats,
    };
    return true;
}

// Records a layer's image, drawn from `source` with `sampling`, where `at` places it.
void drawPlaced(const PrLayoutBackgroundLayer& layer, const LayerPlacement& at, PrDrawSource source,
        PrDrawSampling sampling, PrDrawRecorder* recorder) {
    PrDrawBrush brush = prDrawBrushImage(source, at.tile, sampling);
    brush.image.tiles.spacing = at.spacing;
    // An axis that does not repeat pads its edge texels, so that a pixel that the tile's edge covers in part samples
    // the tile. The rect stops at the tile in that axis. Each copy of a repeated image is filtered on its own, because
    // each tile of a background is a copy of the image (css-backgrounds-3/#background-repeat).
    brush.image.tiles.x = at.repeatsX ? PrDrawExtend_Repeat : PrDrawExtend_Pad;
    brush.image.tiles.y = at.repeatsY ? PrDrawExtend_Repeat : PrDrawExtend_Pad;
    brush.image.tiles.flags = PrDrawTileFlag_Clamped;
    if (layer.kind == PrLayoutImageKind_Image && layer.filterCount == 0)
        brush.image.limit = layer.limit;
    PrDrawGeometry rect = prDrawGeometryRect(at.rect);
    prDrawShape(recorder, rect,
        {.brush = &brush, .composite = layer.composite, .blendMode = layer.blendMode, .edges = PrDrawEdges_Snapped});
}

// Sets `out` to the fill of a layer placed at `at`, if the layer paints as one fill: a gradient with no filter, whose
// one tile covers what it paints, so that it draws without tiling. Returns false otherwise.
bool placedFill(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer, const LayerPlacement& at,
        LayoutBackgroundFill* out) {
    bool once = at.tile.left <= at.rect.left && at.tile.right >= at.rect.right && at.tile.top <= at.rect.top &&
        at.tile.bottom >= at.rect.bottom;
    if (layer.kind != PrLayoutImageKind_Gradient || layer.filterCount != 0 || !once)
        return false;
    gradientFill(compounds, layer.gradient, at.tile, at.rect, layer.blendMode, layer.composite, out);
    return true;
}

// Records one layer. Returns true if it drew. A layer whose image has no texture draws nothing.
bool paintLayer(LayoutTextures* textures, const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer,
        const LayoutBackgroundBoxes& boxes, PrDrawRecorder* recorder) {
    LayerPlacement at{};
    if (!placeLayer(compounds, layer, boxes, &at))
        return false;
    LayoutBackgroundFill fill{};
    if (placedFill(compounds, layer, at, &fill)) {
        drawFill(fill, PrDrawEdges_Snapped, recorder);
        layoutBackgroundFillReset(&fill);
        return true;
    }
    const PrDrawPicture* drawn = nullptr;
    PrDrawSampling sampling = PrDrawSampling_Linear;
    PrDrawSource source = layoutImageSource(textures, compounds, layer, at.size, &drawn, &sampling);
    if (!prDrawSourceIsValid(source)) {
        prDrawPictureRelease(drawn);
        return false;
    }
    drawPlaced(layer, at, source, sampling, recorder);
    prDrawPictureRelease(drawn);
    return true;
}

// Returns the picture of a layer whose image a painter draws, placed at `at`, with a reference for the caller. The
// picture is the one that the tree keeps for the same drawing placed in the same way, if the painter's drawing is kept,
// so that its id stays the same from paint to paint. `rounded` clips the layer to the curve of its clip box.
const PrDrawPicture* placedPicture(LayoutTextures& textures, const PrLayoutBackgroundLayer& layer,
        const LayoutBackgroundBoxes& boxes, const LayerPlacement& at, bool rounded) {
    bool kept = false;
    const PrDrawPicture* drawing = paintedDrawing(&textures, layer.painter, at.size, &kept);
    PrDrawSampling sampling = samplingOf(layer);
    LayoutPlacedKey key{
        .drawing = drawing,
        .rect = at.rect,
        .tile = at.tile,
        .size = at.size,
        .spacing = at.spacing,
        .clip = rounded ? boxes.shapes[prLayoutBackgroundClipBox(layer.clip)] : PrCornerRect{},
        .repeatsX = uint8_t(at.repeatsX),
        .repeatsY = uint8_t(at.repeatsY),
        .sampling = sampling,
        .composite = layer.composite,
        .blendMode = layer.blendMode,
        .rounded = uint8_t(rounded),
    };
    uint32_t hash = uint32_t(prHashBytes(&key, sizeof(LayoutPlacedKey), kBackgroundSeed));
    LayoutPainterDrawings& drawings = textures.drawings;
    uint32_t found = kHashMissing;
    if (kept) {
        found = drawings.placedIndex.find(hash, [&](uint32_t i) {
            const LayoutPlacedDrawing& p = drawings.placed.data[i];
            return prMemEquals(&p.key, &key, sizeof(LayoutPlacedKey));
        });
    }
    if (found != kHashMissing) {
        LayoutPlacedDrawing& p = drawings.placed.data[found];
        p.used = drawings.paint;
        prDrawPictureRelease(drawing);
        prDrawPictureRetain(p.picture);
        return p.picture;
    }
    PrDrawRecorder* recorder = layoutRecorderBegin(&textures);
    PrDrawClip clip{
        .geometry = prDrawGeometryCornerRect(boxes.shapes[prLayoutBackgroundClipBox(layer.clip)]),
        .edges = PrDrawEdges_Snapped,
    };
    if (rounded)
        prDrawPushClip(recorder, clip);
    drawPlaced(layer, at, prDrawSourcePicture(drawing, PrRect{0, 0, at.size.x, at.size.y}), sampling, recorder);
    if (rounded)
        prDrawPop(recorder);
    prDrawPictureRelease(drawing);
    const PrDrawPicture* picture = layoutRecorderFinish(&textures, recorder);
    if (!kept)
        return picture;
    makeRoom(drawings.placed, drawings.paint, [&](uint32_t i) { layoutPainterDrawingsErasePlaced(&drawings, i); });
    prDrawPictureRetain(picture);
    drawings.placedIndex.insert(hash, drawings.placed.count);
    drawings.placed.push(LayoutPlacedDrawing{.key = key, .picture = picture, .hash = hash, .used = drawings.paint});
    return picture;
}

} // namespace

void layoutBackgroundsInit(LayoutBackgrounds* backgrounds) {
    backgrounds->entries.push(LayoutBackground{});
}

PrLayoutBackgroundIndex layoutBackgroundsIntern(LayoutBackgrounds* backgrounds, LayoutCompounds* compounds,
        const PrLayoutBackgroundLayer* layers, uint32_t count) {
    if (count == 0)
        return kPrLayoutBackgroundNone;
    RawArray<uint8_t> key;
    backgroundKey(key, layers, count);
    uint32_t hash = uint32_t(prHashBytes(key.data, key.count, kBackgroundSeed));
    uint32_t found = backgrounds->index.find(hash, [&](uint32_t i) {
        const LayoutBackground& b = backgrounds->entries.data[i];
        return b.key.count == key.count && prMemEquals(b.key.data, key.data, key.count);
    });
    if (found != kHashMissing) {
        key.reset();
        return found;
    }
    uint32_t at = 0;
    if (backgrounds->free.count != 0) {
        at = backgrounds->free.last();
        backgrounds->free.pop();
    } else {
        at = backgrounds->entries.count;
        backgrounds->entries.push(LayoutBackground{});
    }
    LayoutBackground& entry = backgrounds->entries.data[at];
    entry.layers = allocArray<PrLayoutBackgroundLayer>(count);
    prMemCopy(entry.layers, layers, sizeof(PrLayoutBackgroundLayer) * count);
    entry.count = count;
    for (uint32_t i = 0; i < count; ++i)
        layoutImageCopy(entry.layers[i]);
    entry.blends = layoutBackgroundBlends(entry.layers, count);
    entry.key = key;
    entry.hash = hash;
    entry.references = 0;
    countLayers(compounds, entry.layers, count, 1);
    backgrounds->index.insert(hash, at);
    backgrounds->candidates.push(at);
    return at;
}

void layoutBackgroundsCount(LayoutBackgrounds* backgrounds, PrLayoutBackgroundIndex index, uint32_t delta) {
    if (index == kPrLayoutBackgroundNone)
        return;
    LayoutBackground& b = backgrounds->entries.data[index];
    b.references += delta;
    if (b.references == 0)
        backgrounds->candidates.push(index);
}

void layoutBackgroundsCollect(LayoutBackgrounds* backgrounds, LayoutCompounds* compounds) {
    for (uint32_t k = 0; k < backgrounds->candidates.count; ++k) {
        uint32_t i = backgrounds->candidates.data[k];
        LayoutBackground& b = backgrounds->entries.data[i];
        if (b.layers == nullptr || b.references != 0)
            continue;
        backgrounds->index.erase(b.hash, i);
        countLayers(compounds, b.layers, b.count, 0xffffffffu);
        freeEntry(b);
        backgrounds->free.push(i);
    }
    backgrounds->candidates.clear();
}

bool layoutBackgroundsVerify(const LayoutBackgrounds* backgrounds) {
    return layoutCandidatesCover(backgrounds->candidates, backgrounds->entries.count, [&](uint32_t i) {
        const LayoutBackground& b = backgrounds->entries.data[i];
        return b.layers != nullptr && b.references == 0;
    });
}

void layoutBackgroundsReset(LayoutBackgrounds* backgrounds) {
    for (uint32_t i = 0; i < backgrounds->entries.count; ++i) {
        LayoutBackground& b = backgrounds->entries.data[i];
        if (b.layers == nullptr)
            continue;
        for (uint32_t l = 0; l < b.count; ++l)
            layoutImageCount(nullptr, b.layers[l], 0xffffffffu);
        freeEntry(b);
    }
    backgrounds->entries.reset();
    backgrounds->free.reset();
    backgrounds->candidates.reset();
    backgrounds->index.reset();
}

void layoutBackgroundKey(RawArray<uint8_t>& key, const PrLayoutBackgroundLayer* layers, uint32_t count) {
    backgroundKey(key, layers, count);
}

void layoutBackgroundCountLayers(LayoutCompounds* compounds, const PrLayoutBackgroundLayer* layers, uint32_t count,
        uint32_t delta) {
    countLayers(compounds, layers, count, delta);
}

void layoutBackgroundDrawGradient(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutGradient& g, PrRect box,
        PrRect rect, PrDrawEdges edges, PrDrawRecorder* recorder) {
    LayoutBackgroundFill fill{};
    layoutBackgroundGradientFill(compounds, g, box, rect, &fill);
    drawFill(fill, edges, recorder);
    layoutBackgroundFillReset(&fill);
}

void layoutBackgroundGradientFill(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutGradient& g, PrRect box,
        PrRect rect, LayoutBackgroundFill* out) {
    gradientFill(compounds, g, box, rect, PrDrawBlendMode_Normal, PrDrawComposite_SourceOver, out);
}

PrDrawPaint layoutBackgroundFillPaint(const LayoutBackgroundFill& fill, PrDrawEdges edges) {
    return PrDrawPaint{
        .color = fill.color,
        .brush = fill.brushed ? &fill.brush : nullptr,
        .composite = fill.composite,
        .blendMode = fill.blendMode,
        .edges = edges,
    };
}

bool layoutBackgroundFillOf(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer,
        const LayoutBackgroundBoxes& boxes, LayoutBackgroundFill* out) {
    LayerPlacement at{};
    if (!placeLayer(compounds, layer, boxes, &at)) {
        *out = LayoutBackgroundFill{.blendMode = layer.blendMode, .composite = layer.composite};
        return true;
    }
    return placedFill(compounds, layer, at, out);
}

void layoutBackgroundFillReset(LayoutBackgroundFill* fill) {
    fill->stops.reset();
    fill->brushed = false;
}

void layoutBackgroundRound(LayoutBackgroundBoxes& boxes, const PrCornerRect& border, uint32_t used) {
    boxes.rounded = true;
    const PrRect& outer = border.rect;
    for (uint32_t b = 0; b < 3; ++b) {
        if ((used & (1u << b)) == 0)
            continue;
        const PrRect& inner = boxes.boxes[b];
        float insets[PrRectSide_Count] = {
            inner.top - outer.top, outer.right - inner.right,
            outer.bottom - inner.bottom, inner.left - outer.left,
        };
        bool same = insets[0] == 0 && insets[1] == 0 && insets[2] == 0 && insets[3] == 0;
        boxes.shapes[b] = same ? border : prCornerRectInset(border, insets);
    }
}

PrVec2 layoutBackgroundTileSize(const LayoutCompounds* compounds, const PrLayoutBackgroundLayer& layer, PrVec2 area) {
    PrVec2 size = imageSize(compounds, layer, area);
    // Round scales the image so that whole copies fill the area. If only one axis rounds and the other is auto, the
    // other keeps the image's ratio.
    bool roundX = layer.repeatX == PrLayoutBackgroundRepeat_Round && size.x > 0;
    bool roundY = layer.repeatY == PrLayoutBackgroundRepeat_Round && size.y > 0;
    bool lengths = layer.size == PrLayoutBackgroundSize_Lengths;
    if (roundX) {
        float rounded = area.x / roundCopies(area.x, size.x);
        if (!roundY && lengths && layoutLengthIsAuto(layer.sizeY))
            size.y *= rounded / size.x;
        size.x = rounded;
    }
    if (roundY) {
        float rounded = area.y / roundCopies(area.y, size.y);
        if (!roundX && lengths && layoutLengthIsAuto(layer.sizeX))
            size.x *= rounded / size.y;
        size.y = rounded;
    }
    return size;
}

bool layoutBackgroundPaintLayer(LayoutTextures* textures, const LayoutCompounds* compounds,
        const PrLayoutBackgroundLayer& layer, const LayoutBackgroundBoxes& boxes, PrDrawRecorder* recorder) {
    if (!boxes.rounded || !isEmpty(boxes.area))
        return paintLayer(textures, compounds, layer, boxes, recorder);
    // The layer is clipped to the curve of its box as well as to the box. The clip is recorded whether or not the layer
    // paints, so the layer counts as recorded.
    PrDrawClip clip{
        .geometry = prDrawGeometryCornerRect(boxes.shapes[prLayoutBackgroundClipBox(layer.clip)]),
        .edges = PrDrawEdges_Snapped,
    };
    prDrawPushClip(recorder, clip);
    paintLayer(textures, compounds, layer, boxes, recorder);
    prDrawPop(recorder);
    return true;
}

const PrDrawPicture* layoutBackgroundLayerPicture(LayoutTextures* textures, const LayoutCompounds* compounds,
        const PrLayoutBackgroundLayer& layer, const LayoutBackgroundBoxes& boxes) {
    LayerPlacement at{};
    if (layer.kind == PrLayoutImageKind_Painter && layer.filterCount == 0 && placeLayer(compounds, layer, boxes, &at))
        return placedPicture(*textures, layer, boxes, at, boxes.rounded && isEmpty(boxes.area));
    PrDrawRecorder* recorder = layoutRecorderBegin(textures);
    layoutBackgroundPaintLayer(textures, compounds, layer, boxes, recorder);
    return layoutRecorderFinish(textures, recorder);
}

bool layoutTextureOf(LayoutTextures* textures, const PrTextureSource* image, PrTextureCacheAsk ask, bool plays,
        const PrTextureTimeline* PR_NULLABLE timeline, const PrTexture* PR_NULLABLE* PR_NONNULL out) {
    *out = nullptr;
    if (textures->cache == nullptr)
        return false;
    PrTextureCacheState state = PrTextureCacheState_Pending;
    if (plays)
        state = prTextureCachePlay(textures->cache, image, ask, timeline, out);
    else
        state = prTextureCacheRealize(textures->cache, image, ask, out);
    if (state == PrTextureCacheState_Pending || state == PrTextureCacheState_Partial)
        waitFor(*textures, image, ask, plays, timeline);
    if (state != PrTextureCacheState_Failed && *out != nullptr)
        return true;
    prTextureRelease(*out);
    *out = nullptr;
    return false;
}

void layoutTexturesAwait(LayoutTextures* textures, const PrDrawPicture* drawing) {
    uint32_t count = prDrawPictureAwaitedCount(drawing);
    for (uint32_t i = 0; textures->cache != nullptr && i < count; ++i) {
        PrDrawAwaited awaited = prDrawPictureAwaited(drawing, i);
        waitFor(*textures, awaited.source, awaited.ask, false, nullptr);
    }
}

PrDrawRecorder* layoutRecorderBegin(LayoutTextures* textures) {
    PrDrawRecorder* recorder = nullptr;
    if (textures->recorders.count != 0) {
        recorder = textures->recorders.last();
        textures->recorders.pop();
    } else {
        recorder = prDrawRecorderCreate();
    }
    prDrawRecorderBegin(recorder);
    return recorder;
}

const PrDrawPicture* layoutRecorderFinish(LayoutTextures* textures, PrDrawRecorder* recorder) {
    const PrDrawPicture* picture = prDrawRecorderFinish(recorder);
    textures->recorders.push(recorder);
    return picture;
}

void layoutRecorderDiscard(LayoutTextures* textures, PrDrawRecorder* recorder) {
    // Beginning a picture discards the one begun, and lets go of what it held.
    prDrawRecorderBegin(recorder);
    textures->recorders.push(recorder);
}

bool layoutTexturesRefresh(LayoutTextures* textures) {
    if (textures->cache == nullptr)
        return false;
    if (prTextureCacheGeneration(textures->cache) != textures->generation)
        return true;
    RawArray<LayoutTextureAsk>& waiting = textures->waiting;
    if (waiting.count == 0)
        return false;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < waiting.count; ++i) {
        LayoutTextureAsk entry = waiting.data[i];
        // The ask is made again as it was made, which keeps a realization from being cancelled and an image playing.
        const PrTexture* texture = nullptr;
        PrTextureCacheState state = PrTextureCacheState_Pending;
        if (entry.plays) {
            const PrTextureTimeline* timeline = entry.timeline.id != 0 ? &entry.timeline : nullptr;
            state = prTextureCachePlay(textures->cache, entry.image, entry.ask, timeline, &texture);
        } else {
            state = prTextureCacheRealize(textures->cache, entry.image, entry.ask, &texture);
        }
        prTextureRelease(texture);
        // The texture of an ask that has arrived holds what arrived.
        if (state == PrTextureCacheState_Failed || state == PrTextureCacheState_Ready) {
            prTextureSourceRelease(entry.image);
            continue;
        }
        waiting.data[kept++] = entry;
    }
    waiting.count = kept;
    return false;
}

void layoutTexturesForget(LayoutTextures* textures) {
    stopWaiting(*textures);
    if (textures->cache != nullptr)
        textures->generation = prTextureCacheGeneration(textures->cache);
}

void layoutTexturesReset(LayoutTextures* textures) {
    stopWaiting(*textures);
    textures->waiting.reset();
    for (PrDrawRecorder* recorder : textures->recorders)
        prDrawRecorderDestroy(recorder);
    textures->recorders.reset();
    layoutPainterDrawingsClear(&textures->drawings);
    textures->drawings.entries.reset();
    textures->drawings.index.reset();
    textures->drawings.placed.reset();
    textures->drawings.placedIndex.reset();
}

void layoutPainterDrawingsBegin(LayoutPainterDrawings* drawings, uint32_t paint) {
    drawings->paint = paint;
    // Dropping a drawing moves the last one into its place, which these loops have already looked at.
    for (uint32_t i = drawings->entries.count; i-- > 0;) {
        if (paint - drawings->entries.data[i].used > kLayoutPainterMaxIdlePaints)
            layoutPainterDrawingsErase(drawings, i);
    }
    for (uint32_t i = drawings->placed.count; i-- > 0;) {
        if (paint - drawings->placed.data[i].used > kLayoutPainterMaxIdlePaints)
            layoutPainterDrawingsErasePlaced(drawings, i);
    }
}

void layoutPainterDrawingsErase(LayoutPainterDrawings* drawings, uint32_t at) {
    LayoutPainterDrawing& drawing = drawings->entries.data[at];
    prDrawPictureRelease(drawing.picture);
    prLayoutPainterRelease(drawing.painter);
    drawings->index.erase(drawing.hash, at);
    uint32_t last = drawings->entries.count - 1;
    if (at != last) {
        drawings->index.relocate(drawings->entries.data[last].hash, last, at);
        drawing = drawings->entries.data[last];
    }
    drawings->entries.pop();
}

void layoutPainterDrawingsErasePlaced(LayoutPainterDrawings* drawings, uint32_t at) {
    LayoutPlacedDrawing& placed = drawings->placed.data[at];
    prDrawPictureRelease(placed.picture);
    drawings->placedIndex.erase(placed.hash, at);
    uint32_t last = drawings->placed.count - 1;
    if (at != last) {
        drawings->placedIndex.relocate(drawings->placed.data[last].hash, last, at);
        placed = drawings->placed.data[last];
    }
    drawings->placed.pop();
}

void layoutPainterDrawingsClear(LayoutPainterDrawings* drawings) {
    for (uint32_t i = 0; i < drawings->entries.count; ++i) {
        prDrawPictureRelease(drawings->entries.data[i].picture);
        prLayoutPainterRelease(drawings->entries.data[i].painter);
    }
    drawings->entries.clear();
    drawings->index.clear();
    for (uint32_t i = 0; i < drawings->placed.count; ++i)
        prDrawPictureRelease(drawings->placed.data[i].picture);
    drawings->placed.clear();
    drawings->placedIndex.clear();
}

void layoutImageKey(RawArray<uint8_t>& key, const PrLayoutBackgroundLayer& image) {
    uint8_t bytes[] = {image.kind, image.rendering, uint8_t(image.upright)};
    appendKey(key, bytes);
    appendKey(key, image.filterCount);
    layoutFilterKey(key, image.filters, image.filterCount);
    switch (image.kind) {
        case PrLayoutImageKind_Image:
        case PrLayoutImageKind_Picture:
        case PrLayoutImageKind_Painter: {
            int32_t natural[] = {image.natural.width.raw, image.natural.height.raw};
            appendKey(key, natural);
            appendKey(key, image.natural.ratio);
            appendKey(key, image.limit);
            const void* address = image.painter.context;
            if (image.kind == PrLayoutImageKind_Image)
                address = image.image;
            else if (image.kind == PrLayoutImageKind_Picture)
                address = image.picture;
            appendKey(key, address);
            if (image.kind == PrLayoutImageKind_Painter)
                appendKey(key, image.painter.paint);
            break;
        }
        case PrLayoutImageKind_Gradient: {
            const PrLayoutGradient& g = image.gradient;
            uint8_t fields[] = {g.kind, g.space, g.hueMethod, uint8_t(g.repeating), g.corner, g.shape, g.extent};
            appendKey(key, fields);
            appendKey(key, g.angle);
            uint32_t lengths[] = {g.radiusX.bits, g.radiusY.bits, g.centerX.bits, g.centerY.bits};
            appendKey(key, lengths);
            appendKey(key, g.stopCount);
            for (uint32_t s = 0; s < g.stopCount; ++s)
                appendKey(key, g.stops[s]);
            break;
        }
        case PrLayoutImageKind_CrossFade: {
            int32_t natural[] = {image.natural.width.raw, image.natural.height.raw};
            appendKey(key, natural);
            appendKey(key, image.natural.ratio);
            appendKey(key, image.crossFade.itemCount);
            for (uint32_t i = 0; i < image.crossFade.itemCount; ++i) {
                appendKey(key, image.crossFade.items[i].weight);
                layoutImageKey(key, image.crossFade.items[i].image);
            }
            break;
        }
        default:
            break;
    }
}

void layoutImageCount(LayoutCompounds* PR_NULLABLE compounds, const PrLayoutBackgroundLayer& image, uint32_t delta) {
    for (uint32_t f = 0; f < image.filterCount; ++f)
        layoutSourceCount(image.filters[f].source, delta);
    switch (image.kind) {
        case PrLayoutImageKind_Image:
            if (delta == 1)
                prTextureSourceRetain(image.image);
            else
                prTextureSourceRelease(image.image);
            break;
        case PrLayoutImageKind_Picture:
            if (delta == 1)
                prDrawPictureRetain(image.picture);
            else
                prDrawPictureRelease(image.picture);
            break;
        case PrLayoutImageKind_Painter:
            if (delta == 1)
                prLayoutPainterRetain(image.painter);
            else
                prLayoutPainterRelease(image.painter);
            break;
        case PrLayoutImageKind_Gradient: {
            if (compounds == nullptr)
                break;
            const PrLayoutGradient& g = image.gradient;
            const PrLayoutLength geometry[] = {g.radiusX, g.radiusY, g.centerX, g.centerY};
            for (PrLayoutLength length : geometry)
                layoutCompoundsCount(compounds, length.bits, delta);
            for (uint32_t s = 0; s < g.stopCount; ++s)
                layoutCompoundsCount(compounds, g.stops[s].position.bits, delta);
            break;
        }
        case PrLayoutImageKind_CrossFade:
            for (uint32_t i = 0; i < image.crossFade.itemCount; ++i)
                layoutImageCount(compounds, image.crossFade.items[i].image, delta);
            break;
        default:
            break;
    }
}

void layoutImageCopy(PrLayoutBackgroundLayer& image) {
    if (image.filterCount != 0) {
        PrLayoutFilter* filters = allocArray<PrLayoutFilter>(image.filterCount);
        prMemCopy(filters, image.filters, sizeof(PrLayoutFilter) * image.filterCount);
        image.filters = filters;
    } else {
        image.filters = nullptr;
    }
    if (image.kind == PrLayoutImageKind_Gradient && image.gradient.stopCount != 0) {
        PrLayoutColorStop* stops = allocArray<PrLayoutColorStop>(image.gradient.stopCount);
        prMemCopy(stops, image.gradient.stops, sizeof(PrLayoutColorStop) * image.gradient.stopCount);
        image.gradient.stops = stops;
    } else if (image.kind == PrLayoutImageKind_CrossFade && image.crossFade.itemCount != 0) {
        PrLayoutCrossFadeItem* items = allocArray<PrLayoutCrossFadeItem>(image.crossFade.itemCount);
        prMemCopy(items, image.crossFade.items, sizeof(PrLayoutCrossFadeItem) * image.crossFade.itemCount);
        for (uint32_t i = 0; i < image.crossFade.itemCount; ++i)
            layoutImageCopy(items[i].image);
        image.crossFade.items = items;
    }
}

void layoutImageFree(PrLayoutBackgroundLayer& image) {
    prMemoryFree(const_cast<PrLayoutFilter*>(image.filters));
    image.filters = nullptr;
    if (image.kind == PrLayoutImageKind_Gradient && image.gradient.stopCount != 0) {
        prMemoryFree(const_cast<PrLayoutColorStop*>(image.gradient.stops));
        image.gradient.stops = nullptr;
    } else if (image.kind == PrLayoutImageKind_CrossFade && image.crossFade.itemCount != 0) {
        PrLayoutCrossFadeItem* items = const_cast<PrLayoutCrossFadeItem*>(image.crossFade.items);
        for (uint32_t i = 0; i < image.crossFade.itemCount; ++i)
            layoutImageFree(items[i].image);
        prMemoryFree(items);
        image.crossFade.items = nullptr;
    }
}

PrDrawSource layoutImageSource(LayoutTextures* textures, const LayoutCompounds* PR_NULLABLE compounds,
        const PrLayoutBackgroundLayer& layer, PrVec2 size, const PrDrawPicture* PR_NULLABLE* PR_NONNULL drawn,
        PrDrawSampling* sampling) {
    *drawn = nullptr;
    if (layer.filterCount == 0)
        return unfilteredSource(textures, compounds, layer, size, drawn, sampling);
    // The filtered picture draws the unfiltered source at `size`, and holds its texture or picture. The filtered
    // picture covers `size` itself, so it is sampled as the layer's rendering says.
    PrDrawSampling inner = PrDrawSampling_Linear;
    PrDrawSource source = unfilteredSource(textures, compounds, layer, size, drawn, &inner);
    *sampling = samplingOf(layer);
    if (!prDrawSourceIsValid(source)) {
        prDrawPictureRelease(*drawn);
        *drawn = nullptr;
        return PrDrawSource{};
    }
    PrRect own{0, 0, size.x, size.y};
    PrDrawRecorder* recorder = layoutRecorderBegin(textures);
    const PrDrawFilter* filter = imageFilterOf(layer, own);
    if (filter != nullptr) {
        PrDrawLayer filtered = prDrawLayerDefault();
        filtered.bounds = own;
        filtered.filter = filter;
        prDrawPushLayer(recorder, &filtered);
        PrDrawBrush brush = prDrawBrushImage(source, own, inner);
        brush.image.tiles.x = PrDrawExtend_Pad;
        brush.image.tiles.y = PrDrawExtend_Pad;
        brush.image.tiles.flags = PrDrawTileFlag_Clamped;
        if (layer.kind == PrLayoutImageKind_Image)
            brush.image.limit = layer.limit;
        PrDrawGeometry rect = prDrawGeometryRect(own);
        prDrawShape(recorder, rect, {.brush = &brush});
        prDrawPop(recorder);
        prDrawFilterRelease(filter);
    }
    prDrawPictureRelease(*drawn);
    *drawn = layoutRecorderFinish(textures, recorder);
    return prDrawSourcePicture(*drawn, own);
}

bool layoutBackgroundBlends(const PrLayoutBackgroundLayer* layers, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        if (layers[i].blendMode != PrDrawBlendMode_Normal || layers[i].composite != PrDrawComposite_SourceOver)
            return true;
    }
    return false;
}

void layoutSourceKey(RawArray<uint8_t>& key, const PrLayoutSource& source) {
    appendKey(key, source.functions);
    appendKey(key, source.context);
    appendKey(key, source.version);
}

void layoutSourceCount(const PrLayoutSource& source, uint32_t delta) {
    if (source.functions == nullptr)
        return;
    if (delta == 1 && source.functions->retain != nullptr)
        source.functions->retain(source.context);
    else if (delta != 1 && source.functions->release != nullptr)
        source.functions->release(source.context);
}

void layoutFilterKey(RawArray<uint8_t>& key, const PrLayoutFilter* PR_NULLABLE filters, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        const PrLayoutFilter& f = filters[i];
        appendKey(key, f.kind);
        appendKey(key, f.amount);
        appendKey(key, f.offset);
        appendKey(key, f.sigma);
        appendKey(key, f.color);
        layoutSourceKey(key, f.source);
    }
}

} // namespace pr_impl
