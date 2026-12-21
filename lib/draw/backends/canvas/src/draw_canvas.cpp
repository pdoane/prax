// The Canvas 2D backend. As a pass's work runs, the walk that translators share (pr/draw_translate.h) draws the frame's
// play through this backend's format, whose hooks make calls on the 2D context of the canvas that is the pass's
// attachment. The page's side of the backend (draw_canvas.js) makes those calls.
//
// The format paints colors, linear, radial and conic gradients, and patterns of textures that repeat; it strokes,
// clips, draws images and shadows, and draws layers with blurs and drop shadows, backdrops and masks in canvases of
// their own. A ramp that does not mix as the context mixes becomes stops that lie close enough together. Everything
// else the walk lowers, or rasterizes with the renderer that the host gives the executor.
//
// What does not change from one frame to the next is not made again: the page keeps glyph outlines and paths as Path2D
// objects, and what the walk rasterized as canvases, which the walk does not render again while their pictures and
// textures hold still (PrDrawTranslateFormat::held).

#include "pr/draw_canvas.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/draw_filter.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/draw_translate.h"
#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/memory.h"
#include "pr/path.h"
#include "pr/path_polyline.h"
#include "pr/raw_array.h"

// The page's side of the backend (draw_canvas.js). The page keeps an executor's caches between plays: paths and images,
// each by an id that no other reuses, which it drops when the executor says. A play draws into one canvas between Begin
// and End. Each call draws on the play's top surface: the canvas itself, or a layer or mask that the play pushed.
// Coordinates are in target pixels, and the page places them at the render's origin on the canvas. Colors are straight
// sRGB in [0, 1].
//
// A path is passed as its verbs (PrPathVerb) and points, or as a polyline's points, contours and closed bits. A source
// is words: a kind (CanvasSource) followed by its operands. Each stop is five floats: offset, r, g, b and a. Each
// filter is floats: a kind (CanvasFilter) followed by its operands.
extern "C" uint32_t prDrawCanvasOpen(void);
extern "C" void prDrawCanvasClose(uint32_t page);
extern "C" void prDrawCanvasBegin(uint32_t page, PrGpuCanvas canvas, int32_t originX, int32_t originY);
extern "C" void prDrawCanvasEnd(void);
extern "C" void prDrawCanvasSave(void);
extern "C" void prDrawCanvasRestore(void);
extern "C" void prDrawCanvasTransform(float a, float b, float c, float d, float e, float f);
extern "C" void prDrawCanvasPath(const PrPathVerb* PR_NULLABLE verbs, uint32_t verbCount, const PrVec2* PR_NULLABLE points);
extern "C" void prDrawCanvasPolyline(const PrVec2* PR_NULLABLE points, uint32_t pointCount,
    const uint32_t* PR_NULLABLE contours, uint32_t contourCount, const uint64_t* PR_NULLABLE closed);
extern "C" void prDrawCanvasRect(float left, float top, float right, float bottom);
extern "C" void prDrawCanvasKeptPath(uint32_t id, const PrPathVerb* PR_NULLABLE verbs, uint32_t verbCount,
    const PrVec2* PR_NULLABLE points);
extern "C" void prDrawCanvasKeepImage(uint32_t id, const uint32_t* source);
extern "C" void prDrawCanvasDrop(uint32_t page, const uint32_t* ids, uint32_t count);
extern "C" void prDrawCanvasMapPath(float a, float b, float c, float d, float e, float f);
extern "C" void prDrawCanvasColor(float r, float g, float b, float a);
extern "C" void prDrawCanvasLinear(float x0, float y0, float x1, float y1, const float* stops, uint32_t count);
extern "C" void prDrawCanvasRadial(float x0, float y0, float r0, float x1, float y1, float r1, const float* stops,
    uint32_t count);
extern "C" void prDrawCanvasConic(float angle, float x, float y, const float* stops, uint32_t count);
extern "C" void prDrawCanvasPattern(const uint32_t* source, float cropX, float cropY, float cropWidth,
    float cropHeight, uint32_t extendX, uint32_t extendY, float a, float b, float c, float d, float e, float f,
    uint32_t sampling);
extern "C" void prDrawCanvasComposite(uint32_t operation);
extern "C" void prDrawCanvasAlpha(float alpha);
extern "C" void prDrawCanvasFill(uint32_t rule);
extern "C" void prDrawCanvasStroke(float width, uint32_t cap, uint32_t join, float miterLimit, float dashOffset,
    const float* PR_NULLABLE dashes, uint32_t dashCount);
extern "C" void prDrawCanvasClip(uint32_t rule);
extern "C" void prDrawCanvasShadowFill(float shift, float sigma, float r, float g, float b, float a, uint32_t rule);
extern "C" void prDrawCanvasPushLayer(int32_t left, int32_t top, uint32_t width, uint32_t height, bool root);
extern "C" void prDrawCanvasPopLayer(float alpha, uint32_t operation, const float* filters, uint32_t count);
extern "C" void prDrawCanvasBackdrop(const float* filters, uint32_t count, int32_t left, int32_t top, uint32_t width,
    uint32_t height);
extern "C" void prDrawCanvasPushMask(void);
extern "C" void prDrawCanvasPopMask(bool luminance, bool invert);
extern "C" void prDrawCanvasDrawImage(const uint32_t* source, float sx, float sy, float sw, float sh, float dx,
    float dy, float dw, float dh, uint32_t sampling);

namespace pr_impl {

namespace {

// The kinds of source, numbered as the page reads them. Each comment lists the source's operands.
enum {
    CanvasSource_Texture,   // the canvas of a texture (PrGpuCanvas)
    CanvasSource_Pixels,    // pointer, stride, width, height and CanvasPixelFlags: 8-bit texels for this call alone
    CanvasSource_Kept,      // the id of an image that the page keeps (prDrawCanvasKeepImage)
};
typedef uint32_t CanvasSource;

// How a Pixels source's texels are stored, beyond RGBA order and premultiplied alpha.
enum {
    CanvasPixelFlag_Bgra = 1 << 0,
    CanvasPixelFlag_Straight = 1 << 1,
};
typedef uint32_t CanvasPixelFlags;

// The most words in a source: its kind and its operands.
constexpr uint32_t kSourceMaxWords = 6;

// The kinds of filter, numbered as the page reads them.
enum {
    CanvasFilter_Blur,          // sigma, in target pixels
    CanvasFilter_DropShadow,    // dx dy sigma r g b a, in target pixels
};
typedef uint32_t CanvasFilter;

// How an image is sampled: without smoothing, or with the browser's low or high quality.
enum {
    CanvasSampling_Nearest,
    CanvasSampling_Low,
    CanvasSampling_High,
};
typedef uint32_t CanvasSampling;

// The number of colors per unit of the gradient's parameter in a ramp's pieces that mix nonlinearly
// (prDrawGradientStops). The context interpolates stops unpremultiplied.
constexpr uint32_t kRampResolution = 32;

// The most periods of a repeating gradient whose stops the context draws. A shape that spans more shows the stops of
// this many periods, and the end colors past them.
constexpr float kMaxPeriods = 1024;

// What the page keeps that no play has drawn for this many plays is dropped: a glyph, which any text may draw again,
// after many, and a path or a raster, which belong to the pictures of a frame, as soon as a frame draws without them.
constexpr uint32_t kGlyphAge = 240;
constexpr uint32_t kFrameAge = 2;

// The most that the page keeps, whatever the plays draw: the bytes of the rasters' texels, past which a raster draws
// from its texels and is not kept, and the glyphs, past which those that the last play did not draw are dropped.
constexpr uint64_t kKeptRasterBytes = 64u << 20;
constexpr uint32_t kKeptGlyphs = 8192;

// The composites that the context composites as lib/draw does, bounded to what a draw covers. The context's other
// operators change what lies outside the draw. Its `lighter` is plus-lighter, which is Lighter too in the context's 8
// bits, whose clip at one is plus-lighter's limit.
constexpr uint32_t kComposites = 1u << PrDrawComposite_SourceOver | 1u << PrDrawComposite_Clear |
    1u << PrDrawComposite_SourceAtop | 1u << PrDrawComposite_DestinationOver |
    1u << PrDrawComposite_DestinationOut | 1u << PrDrawComposite_Xor | 1u << PrDrawComposite_Lighter |
    1u << PrDrawComposite_PlusLighter;

// The kinds of what the page keeps from one play to the next.
enum {
    CanvasKeptKind_Glyph,           // a glyph's outline in ems, by its font's id and its id in the font
    CanvasKeptKind_Path,            // a path, by its id (prPathId)
    CanvasKeptKind_Part,            // what the walk rendered, by its part (PrDrawTranslateImageKey::part)
};
typedef uint8_t CanvasKeptKind;

// What the page keeps from one play to the next, as a Path2D or a canvas, by `id`, which nothing else that the page
// keeps reuses.
struct CanvasKept {
    uint64_t key;
    CanvasKeptKind kind;
    uint32_t id;                    // zero for a free slot
    uint32_t used;                  // the serial of the last play that drew it
    PrPath* PR_NULLABLE outline;    // a glyph's outline, or null for a glyph with none
    uint64_t bytes;                 // a raster's texels
};

// The executor: the translator that draws through its format, the renderer that rasterizes what the format cannot draw,
// its caches, and the state of the play in progress.
struct CanvasExecutor : PrDrawExecutor {
    uint32_t page;                          // the page's caches for this executor (prDrawCanvasOpen)
    PrDrawRenderer* PR_NULLABLE rasterizer;
    PrDrawTranslator* PR_NULLABLE translator;
    HashIndex keptIndex;                    // the slots of what the page keeps, by kind and key
    RawArray<CanvasKept> kept;
    RawArray<uint32_t> freeKept;
    RawArray<uint32_t> dropped;             // scratch: the ids that the page drops
    uint64_t keptBytes;                     // the bytes of the rasters' texels that the page keeps
    uint32_t keptGlyphs;
    uint32_t nextKeptId;
    uint32_t serial;                        // the plays so far

    // The play in progress: its extent, the operation and alpha that the context holds, or ~0 and a negative alpha once
    // a restore or a push makes them unknown, and the context's draws and the bytes of texels that it uploaded.
    PrUVec2 extent;
    uint32_t operation;
    float alpha;
    uint32_t draws;
    uint64_t uploaded;

    // Scratch for the call being made.
    RawArray<float> operands;
    RawArray<PrDrawGradientStop> stops;
    PrPath* path;
    PrPath* extra;
};

CanvasExecutor& executorOf(void* PR_NULLABLE context) {
    return *static_cast<CanvasExecutor*>(context);
}

// ---------------------------------------------------------------------------------------------------------------------
// Calls

void sendPath(const PrPath* path) {
    prDrawCanvasPath(prPathVerbs(path), prPathVerbCount(path), prPathPoints(path));
}

void sendTransform(PrAffine2 m) {
    prDrawCanvasTransform(m.a, m.b, m.c, m.d, m.e, m.f);
}

void sendMapPath(PrAffine2 m) {
    if (!prAffine2IsIdentity(m))
        prDrawCanvasMapPath(m.a, m.b, m.c, m.d, m.e, m.f);
}

void sendColor(PrColor c) {
    prDrawCanvasColor(prF32Clamp(c.r, 0, 1), prF32Clamp(c.g, 0, 1), prF32Clamp(c.b, 0, 1), prF32Clamp(c.a, 0, 1));
}

uint32_t canvasRule(PrPathFillRule rule) {
    return rule == PrPathFillRule_EvenOdd ? 1 : 0;
}

// Returns the index of the page's name for a draw's composite operation, by PrDrawComposite and then by PrDrawBlendMode
// after those. The context composites a blend mode source-over.
uint32_t canvasOperation(PrDrawComposite composite, PrDrawBlendMode blend) {
    return blend != PrDrawBlendMode_Normal ? PrDrawComposite_Count + blend : composite;
}

CanvasSampling canvasSampling(PrDrawSampling sampling) {
    switch (sampling & PrDrawSamplingFlag_Kind) {
        case PrDrawSampling_Nearest: return CanvasSampling_Nearest;
        case PrDrawSampling_Linear: return CanvasSampling_Low;
        default: return CanvasSampling_High;
    }
}

void forgetState(CanvasExecutor& e) {
    e.operation = ~0u;
    e.alpha = -1;
}

void restore(CanvasExecutor& e) {
    prDrawCanvasRestore();
    forgetState(e);
}

void setOperation(CanvasExecutor& e, PrDrawComposite composite, PrDrawBlendMode blend) {
    uint32_t operation = canvasOperation(composite, blend);
    if (operation != e.operation) {
        prDrawCanvasComposite(operation);
        e.operation = operation;
    }
}

void setAlpha(CanvasExecutor& e, float alpha) {
    alpha = prF32Clamp(alpha, 0, 1);
    if (alpha != e.alpha) {
        prDrawCanvasAlpha(alpha);
        e.alpha = alpha;
    }
}

void sendKeptPath(CanvasExecutor& e, const PrPath* path);

// Makes the geometry the current path, and returns its bounds in its space.
PrRect sendGeometry(CanvasExecutor& e, const PrDrawGeometry& g) {
    switch (g.kind) {
        case PrDrawGeometryKind_Rect:
            prDrawCanvasRect(g.rect.left, g.rect.top, g.rect.right, g.rect.bottom);
            return g.rect;
        case PrDrawGeometryKind_Polyline: {
            const PrPathPolyline& p = *g.polyline;
            prDrawCanvasPolyline(p.points, p.pointCount, p.contours, p.contourCount, p.closed);
            if (p.pointCount == 0)
                return PrRect{};
            PrRect bounds{p.points[0].x, p.points[0].y, p.points[0].x, p.points[0].y};
            for (uint32_t i = 1; i < p.pointCount; ++i) {
                bounds.left = prF32Min(bounds.left, p.points[i].x);
                bounds.top = prF32Min(bounds.top, p.points[i].y);
                bounds.right = prF32Max(bounds.right, p.points[i].x);
                bounds.bottom = prF32Max(bounds.bottom, p.points[i].y);
            }
            return bounds;
        }
        case PrDrawGeometryKind_Path:
            sendKeptPath(e, g.path);
            return prPathBounds(g.path);
        default:
            prPathClear(e.path);
            prDrawGeometryToPath(&g, e.path);
            sendPath(e.path);
            return prPathBounds(e.path);
    }
}

PrPathFillRule ruleOf(const PrDrawGeometry& g) {
    bool ruled = g.kind == PrDrawGeometryKind_Polyline || g.kind == PrDrawGeometryKind_Path;
    return ruled ? g.rule : PrPathFillRule_NonZero;
}

// ---------------------------------------------------------------------------------------------------------------------
// Sources

uint32_t keptHash(CanvasKeptKind kind, uint64_t key) {
    return KeyIndex::hashOf(key * 3 + kind);
}

// Returns the slot of what the page keeps of `kind` and `key`, marked as drawn by this play, or kHashMissing.
uint32_t findKept(CanvasExecutor& e, CanvasKeptKind kind, uint64_t key) {
    uint32_t found = e.keptIndex.find(keptHash(kind, key), [&](uint32_t at) {
        return e.kept.data[at].key == key && e.kept.data[at].kind == kind;
    });
    if (found != kHashMissing)
        e.kept.data[found].used = e.serial;
    return found;
}

// Adds a slot for what the page keeps of `kind` and `key`, under a new id, and returns it.
CanvasKept& addKept(CanvasExecutor& e, CanvasKeptKind kind, uint64_t key) {
    uint32_t slot = e.kept.count;
    if (e.freeKept.count != 0) {
        slot = e.freeKept.last();
        e.freeKept.pop();
    } else {
        e.kept.push(CanvasKept{});
    }
    CanvasKept& k = e.kept.data[slot];
    k = CanvasKept{.key = key, .kind = kind, .id = ++e.nextKeptId, .used = e.serial};
    e.keptIndex.insert(keptHash(kind, key), slot);
    e.keptGlyphs += kind == CanvasKeptKind_Glyph ? 1 : 0;
    return k;
}

// Drops what no play has drawn for its age, here and in the page: glyphs every so often, or past the most that the page
// keeps, and the rest after each play.
void dropKept(CanvasExecutor& e) {
    bool full = e.keptGlyphs > kKeptGlyphs;
    bool glyphs = e.serial % 64 == 0 || full;
    uint32_t glyphAge = full ? 1 : kGlyphAge;
    e.dropped.clear();
    for (uint32_t i = 0; i < e.kept.count; ++i) {
        CanvasKept& k = e.kept.data[i];
        bool glyph = k.kind == CanvasKeptKind_Glyph;
        if (k.id == 0 || (glyph && !glyphs) || e.serial - k.used < (glyph ? glyphAge : kFrameAge))
            continue;
        e.keptIndex.erase(keptHash(k.kind, k.key), i);
        e.keptBytes -= k.bytes;
        e.keptGlyphs -= glyph ? 1 : 0;
        e.dropped.push(k.id);
        prPathDestroy(k.outline);
        k = CanvasKept{};
        e.freeKept.push(i);
    }
    if (e.dropped.count != 0)
        prDrawCanvasDrop(e.page, e.dropped.data, e.dropped.count);
}

// Makes the path the current path, kept by the page under its id.
void sendKeptPath(CanvasExecutor& e, const PrPath* path) {
    uint64_t key = prPathId(path);
    uint32_t found = findKept(e, CanvasKeptKind_Path, key);
    uint32_t id = found != kHashMissing ? e.kept.data[found].id : addKept(e, CanvasKeptKind_Path, key).id;
    prDrawCanvasKeptPath(id, prPathVerbs(path), prPathVerbCount(path), prPathPoints(path));
}

// Writes the words of an image's source to `words`. Returns false for texels that the page does not read.
bool imageSource(CanvasExecutor& e, const PrDrawTranslateImage& image, uint32_t (&words)[kSourceMaxWords]) {
    // What the walk rendered is kept by the page, under the part's id, from the first draw that gives its texels. Past
    // the most bytes that the page keeps, a raster draws from its texels for this call alone.
    uint64_t bytes = uint64_t(image.pixels.extent.x) * image.pixels.extent.y * 4;
    uint32_t found = image.key.part != 0 ? findKept(e, CanvasKeptKind_Part, image.key.part) : kHashMissing;
    if (image.key.part != 0 && (found != kHashMissing || e.keptBytes + bytes <= kKeptRasterBytes)) {
        if (found == kHashMissing) {
            if (image.pixels.data == nullptr)
                return false;
            CanvasKept& k = addKept(e, CanvasKeptKind_Part, image.key.part);
            k.bytes = bytes;
            e.keptBytes += bytes;
            found = uint32_t(&k - e.kept.data);
        }
        if (image.pixels.data != nullptr) {
            uint32_t pixels[kSourceMaxWords] = {};
            PrDrawTranslateImage texels = image;
            texels.key.part = 0;
            if (!imageSource(e, texels, pixels))
                return false;
            prDrawCanvasKeepImage(e.kept.data[found].id, pixels);
        }
        words[0] = CanvasSource_Kept;
        words[1] = e.kept.data[found].id;
        return true;
    }
    if (image.pixels.data == nullptr) {
        PrGpuNativeTexture held{};
        if (!prGpuTextureNative(e.device, image.key.texture, PrGpuNativeTextureKind_Canvas, &held))
            return false;
        words[0] = CanvasSource_Texture;
        words[1] = held.canvas;
        return true;
    }
    if (image.format != PrPixelFormat_Rgba8 && image.format != PrPixelFormat_Bgra8)
        return false;
    CanvasPixelFlags flags = (image.format == PrPixelFormat_Bgra8 ? CanvasPixelFlag_Bgra : 0u) |
        (image.key.alpha == PrTextureAlpha_Straight ? CanvasPixelFlag_Straight : 0u);
    e.uploaded += uint64_t(image.pixels.extent.x) * image.pixels.extent.y * 4;
    words[0] = CanvasSource_Pixels;
    words[1] = uint32_t(uintptr_t(image.pixels.data));
    words[2] = uint32_t(image.pixels.stride);
    words[3] = image.pixels.extent.x;
    words[4] = image.pixels.extent.y;
    words[5] = flags;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Gradients

// Returns the gradient's color at `t` in [0, 1], before the gradient extends, between its stops, straight.
PrColor stopsAt(const CanvasExecutor& e, float t) {
    const RawArray<PrDrawGradientStop>& stops = e.stops;
    uint32_t k = 0;
    while (k + 1 < stops.count && stops.data[k + 1].offset <= t)
        ++k;
    const PrDrawGradientStop& a = stops.data[k];
    if (k + 1 == stops.count || !(stops.data[k + 1].offset > a.offset))
        return a.color;
    const PrDrawGradientStop& b = stops.data[k + 1];
    float f = (t - a.offset) / (b.offset - a.offset);
    return PrColor{
        a.color.r + (b.color.r - a.color.r) * f, a.color.g + (b.color.g - a.color.g) * f,
        a.color.b + (b.color.b - a.color.b) * f, a.color.a + (b.color.a - a.color.a) * f,
    };
}

// Adds one stop at `t`, as an offset in [0, 1] of the range from `from` to `to`, of the straight color `c`.
void addStop(RawArray<float>& out, float t, float from, float to, PrColor c) {
    out.push(prF32Clamp((t - from) / (to - from), 0, 1));
    out.push(prF32Clamp(c.r, 0, 1));
    out.push(prF32Clamp(c.g, 0, 1));
    out.push(prF32Clamp(c.b, 0, 1));
    out.push(prF32Clamp(c.a, 0, 1));
}

// Adds the stops of one period of the gradient, [0, 1], placed at [at, at + 1], reflected if `reflect`, and kept within
// [from, to].
void addPeriod(CanvasExecutor& e, float at, bool reflect, float from, float to) {
    const RawArray<PrDrawGradientStop>& stops = e.stops;
    for (uint32_t k = 0; k < stops.count; ++k) {
        const PrDrawGradientStop& stop = stops.data[reflect ? stops.count - 1 - k : k];
        float t = at + (reflect ? 1 - stop.offset : stop.offset);
        if (t >= from && t <= to)
            addStop(e.operands, t, from, to, stop.color);
    }
}

// Fills e.operands with the stops of the gradient over its parameter's range [from, to], and returns their number.
uint32_t writeStops(CanvasExecutor& e, const PrDrawBrush& brush, PrColor color, PrDrawExtend extend, float from, float to) {
    e.stops.resize(prDrawGradientStopsMax(brush.stopCount, kRampResolution));
    e.stops.count = prDrawGradientStops(&brush, color, PrDrawAlpha_Straight, kRampResolution, e.stops.data);
    RawArray<float>& out = e.operands;
    out.clear();
    if (extend == PrDrawExtend_Pad) {
        addPeriod(e, 0, false, 0, 1);
        return out.count / 5;
    }
    // The range's ends, and then each period within it.
    auto edge = [&](float t) {
        float u = t;
        addStop(out, t, from, to, prDrawGradientExtend(extend, &u) ? stopsAt(e, prF32Clamp(u, 0, 1)) : PrColor{});
    };
    edge(from);
    for (float at = prF32Floor(from); at < to; ++at) {
        if (extend == PrDrawExtend_None && (at < 0 || at >= 1)) {
            // Outside its range, the gradient paints nothing. Transparent stops cut sharply at the period's ends.
            addStop(out, prF32Max(at, from), from, to, PrColor{});
            addStop(out, prF32Min(at + 1, to), from, to, PrColor{});
            continue;
        }
        addPeriod(e, at, extend == PrDrawExtend_Reflect && (int64_t(at) & 1) != 0, from, to);
    }
    edge(to);
    return out.count / 5;
}

// Writes to `from` and `to` the whole periods of the gradient's parameter over `bounds`, a rect of brush space, at most
// kMaxPeriods of them. A radial gradient's parameter is sampled at the bounds' corners and edge midpoints.
void parameterRange(const PrDrawBrush& brush, PrRect bounds, float* from, float* to) {
    float lo = 0;
    float hi = 1;
    const float xs[] = {bounds.left, (bounds.left + bounds.right) / 2, bounds.right};
    const float ys[] = {bounds.top, (bounds.top + bounds.bottom) / 2, bounds.bottom};
    for (float y : ys) {
        for (float x : xs) {
            float t = 0;
            if (prDrawGradientParameter(&brush, PrVec2{x, y}, &t) && prF32IsFinite(t)) {
                lo = prF32Min(lo, t);
                hi = prF32Max(hi, t);
            }
        }
    }
    // A radial gradient's circles keep growing past the bounds' farthest point, which the sampled points may miss.
    if (brush.kind == PrDrawBrushKind_Radial)
        hi += 1;
    *from = prF32Max(prF32Floor(lo), -kMaxPeriods / 2);
    *to = prF32Min(prF32Ceil(hi), *from + kMaxPeriods);
}

// Sets a gradient as the paint, in brush space. `bounds` are the geometry's, in brush space.
void setGradient(CanvasExecutor& e, const PrDrawBrush& brush, PrColor color, PrRect bounds) {
    float from = 0;
    float to = 1;
    PrDrawExtend extend = brush.kind == PrDrawBrushKind_Conic ? PrDrawExtend_Pad : brush.extend;
    if (extend != PrDrawExtend_Pad)
        parameterRange(brush, bounds, &from, &to);
    switch (brush.kind) {
        case PrDrawBrushKind_Linear: {
            uint32_t count = writeStops(e, brush, color, extend, from, to);
            PrVec2 a = brush.linear.start;
            PrVec2 d{brush.linear.end.x - a.x, brush.linear.end.y - a.y};
            prDrawCanvasLinear(a.x + d.x * from, a.y + d.y * from, a.x + d.x * to, a.y + d.y * to, e.operands.data, count);
            break;
        }
        case PrDrawBrushKind_Radial: {
            const PrDrawRadialGradient& r = brush.radial;
            // The context draws no circle of negative radius, so the range starts where the radius reaches zero.
            float dr = r.endRadius - r.startRadius;
            if (r.startRadius + dr * from < 0 && dr != 0)
                from = -r.startRadius / dr;
            uint32_t count = writeStops(e, brush, color, extend, from, to);
            PrVec2 d{r.end.x - r.start.x, r.end.y - r.start.y};
            prDrawCanvasRadial(r.start.x + d.x * from, r.start.y + d.y * from, prF32Max(r.startRadius + dr * from, 0),
                r.start.x + d.x * to, r.start.y + d.y * to, prF32Max(r.startRadius + dr * to, 0), e.operands.data, count);
            break;
        }
        default: {
            uint32_t count = writeStops(e, brush, color, extend, from, to);
            prDrawCanvasConic(brush.conic.angle, brush.conic.center.x, brush.conic.center.y, e.operands.data, count);
            break;
        }
    }
}

// Sets an image brush's pattern of the texels that its texture holds now as the paint, in brush space. Returns false if
// it paints nothing.
bool setPattern(CanvasExecutor& e, const PrDrawBrush& brush, float alpha) {
    const PrDrawImageFill& fill = brush.image;
    const PrRect& tile = fill.tiles.tile;
    PrTextureView view{};
    prTextureView(fill.source.texture, &view);
    PrGpuNativeTexture held{};
    if (prRectIsEmpty(tile) || view.texture.id == 0 ||
            !prGpuTextureNative(e.device, view.texture, PrGpuNativeTextureKind_Canvas, &held))
        return false;
    PrRect texels = prTextureViewRect(&view, fill.source.rect, fill.source.orientation);
    // The crop covers every texel that the source's rect touches, mapped onto the tile.
    float cropLeft = prF32Max(prF32Floor(texels.left), 0);
    float cropTop = prF32Max(prF32Floor(texels.top), 0);
    float cropRight = prF32Min(prF32Ceil(texels.right), float(view.extent.x));
    float cropBottom = prF32Min(prF32Ceil(texels.bottom), float(view.extent.y));
    if (!(cropLeft < cropRight && cropTop < cropBottom))
        return false;
    float sx = prRectWidth(tile) / prRectWidth(texels);
    float sy = prRectHeight(tile) / prRectHeight(texels);
    const uint32_t source[kSourceMaxWords] = {CanvasSource_Texture, held.canvas};
    setAlpha(e, alpha * brush.opacity);
    prDrawCanvasPattern(source, cropLeft, cropTop, cropRight - cropLeft, cropBottom - cropTop, fill.tiles.x,
        fill.tiles.y, sx, 0, 0, sy, tile.left + (cropLeft - texels.left) * sx, tile.top + (cropTop - texels.top) * sy,
        canvasSampling(fill.sampling));
    return true;
}

// Returns true if the context paints `brush`: a linear, radial or conic gradient, or an image brush that repeats or
// ends the premultiplied texels that a texture holds along both axes, with no gap between its tiles, filtering across
// them.
bool paintsBrush(const PrDrawBrush* brush) {
    if (brush->kind != PrDrawBrushKind_Image)
        return brush->kind != PrDrawBrushKind_Diamond;
    const PrDrawImageFill& fill = brush->image;
    if (fill.source.kind != PrDrawSourceKind_Texture)
        return false;
    PrTextureView view{};
    prTextureView(fill.source.texture, &view);
    return view.alpha == PrTextureAlpha_Premultiplied &&
        fill.tiles.x != PrDrawExtend_Pad && fill.tiles.y != PrDrawExtend_Pad && fill.tiles.spacing.x == 0 &&
        fill.tiles.spacing.y == 0 && (fill.tiles.flags & PrDrawTileFlag_Clamped) == 0;
}

// ---------------------------------------------------------------------------------------------------------------------
// Paint

// How a draw places its path. Without a brush, the draw's transform places the path in the root's space. With a brush,
// the path is placed in the brush's space, which `toRoot` maps to the root's space.
struct Placement {
    bool brushed;
    PrAffine2 toRoot;
    PrAffine2 fromGeometry;     // the geometry's space to the brush's
};

// Sets the paint of a draw whose geometry `transform` places in the root's space and has `bounds` in its own. Returns
// false if the draw paints nothing.
bool setPaint(CanvasExecutor& e, const PrDrawTranslatePaint& paint, PrRect bounds, PrAffine2 transform, Placement* out) {
    *out = Placement{};
    setOperation(e, paint.composite, paint.blendMode);
    // Clear removes what lies under the coverage, which an opaque source does with destination-out.
    if (paint.composite == PrDrawComposite_Clear) {
        setAlpha(e, 1);
        sendColor(PrColor{0, 0, 0, 1});
        return true;
    }
    if (!(paint.color.a > 0))
        return false;
    if (paint.brush == nullptr) {
        setAlpha(e, 1);
        sendColor(paint.color);
        return true;
    }
    const PrDrawBrush& brush = *paint.brush;
    PrAffine2 fromGeometry;
    if (!prAffine2Invert(paint.brushToUser, &fromGeometry))
        return false;
    *out = Placement{
        .brushed = true,
        .toRoot = prAffine2Concat(paint.brushToUser, transform),
        .fromGeometry = fromGeometry,
    };
    if (brush.kind == PrDrawBrushKind_Image)
        return setPattern(e, brush, paint.color.a);
    setAlpha(e, 1);
    setGradient(e, brush, paint.color, prAffine2MapRect(fromGeometry, bounds));
    return true;
}

// Places the current path, whose space `transform` maps to the root's.
void placePath(const Placement& placement, PrAffine2 transform) {
    if (!placement.brushed) {
        sendTransform(transform);
        return;
    }
    sendTransform(placement.toRoot);
    sendMapPath(placement.fromGeometry);
}

// ---------------------------------------------------------------------------------------------------------------------
// The format's hooks

void fill(void* PR_NULLABLE context, const PrDrawGeometry* geometry, PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    CanvasExecutor& e = executorOf(context);
    PrRect bounds = sendGeometry(e, *geometry);
    Placement placement;
    if (!setPaint(e, *paint, bounds, transform, &placement))
        return;
    placePath(placement, transform);
    prDrawCanvasFill(canvasRule(ruleOf(*geometry)));
    ++e.draws;
}

// Strokes the current path, in the space of the context's transform. The page numbers the caps butt, round and square,
// and the joins miter, round and bevel, in that order.
void sendStroke(const PrPathStroke& s) {
    uint32_t join = s.join == PrPathJoin_Miter ? 0 : s.join == PrPathJoin_Round ? 1 : 2;
    bool dashed = s.dashes != nullptr && s.dashCount != 0;
    prDrawCanvasStroke(s.width, s.startCap, join, s.miterLimit, s.dashOffset, dashed ? s.dashes : nullptr,
        dashed ? s.dashCount : 0);
}

// The context strokes in the space of its transform, so a brush's own transform would distort the stroke: the format
// strokes in a color alone (no PrDrawTranslateFlag_BrushedStrokes).
void stroke(void* PR_NULLABLE context, const PrDrawGeometry* geometry, const PrDrawStroke* stroke,
        PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    CanvasExecutor& e = executorOf(context);
    PR_ASSERT(paint->brush == nullptr);
    if (!(stroke->shape.width > 0))
        return;
    PrRect bounds = sendGeometry(e, *geometry);
    Placement placement;
    if (!setPaint(e, *paint, bounds, transform, &placement))
        return;
    sendTransform(transform);
    sendStroke(stroke->shape);
    ++e.draws;
}

// Returns the glyph's outline in ems, kept by the page, made the first time that any play draws the glyph, or null for
// a glyph with no outline.
const CanvasKept* PR_NULLABLE findGlyph(CanvasExecutor& e, const PrFont* font, uint16_t glyph) {
    uint64_t key = (prFontId(font) << 16) | glyph;
    uint32_t found = findKept(e, CanvasKeptKind_Glyph, key);
    if (found == kHashMissing) {
        CanvasKept& k = addKept(e, CanvasKeptKind_Glyph, key);
        PrPath* path = prPathCreate();
        if (prFontGlyphOutline(font, glyph, 0, prAffine2Identity(), path))
            k.outline = path;
        else
            prPathDestroy(path);
        found = uint32_t(&k - e.kept.data);
    }
    const CanvasKept& k = e.kept.data[found];
    return k.outline != nullptr ? &k : nullptr;
}

void glyphs(void* PR_NULLABLE context, const PrFontGlyphRun* run, PrAffine2 transform,
        const PrDrawStroke* PR_NULLABLE stroke, const PrDrawTranslatePaint* paint) {
    CanvasExecutor& e = executorOf(context);
    PR_ASSERT(stroke == nullptr || paint->brush == nullptr);
    if (stroke != nullptr && !(stroke->shape.width > 0))
        return;
    // A brush's range of periods spans the outlines in the run's space.
    PrRect bounds{};
    if (paint->brush != nullptr) {
        for (uint32_t i = 0; i < run->glyphCount; ++i) {
            if (const CanvasKept* g = findGlyph(e, run->font, run->glyphs[i].id))
                bounds = prRectUnion(bounds, prAffine2MapRect(prDrawGlyphTransform(run, i), prPathBounds(g->outline)));
        }
    }
    Placement placement;
    if (!setPaint(e, *paint, bounds, transform, &placement))
        return;
    for (uint32_t i = 0; i < run->glyphCount; ++i) {
        const CanvasKept* g = findGlyph(e, run->font, run->glyphs[i].id);
        if (g == nullptr)
            continue;
        prDrawCanvasKeptPath(g->id, prPathVerbs(g->outline), prPathVerbCount(g->outline), prPathPoints(g->outline));
        PrAffine2 place = prDrawGlyphTransform(run, i);
        if (stroke != nullptr) {
            // The stroke is measured in the run's space.
            sendMapPath(place);
            sendTransform(transform);
            sendStroke(stroke->shape);
        } else if (placement.brushed) {
            sendTransform(placement.toRoot);
            sendMapPath(prAffine2Concat(place, placement.fromGeometry));
            prDrawCanvasFill(0);
        } else {
            sendTransform(prAffine2Concat(place, transform));
            prDrawCanvasFill(0);
        }
        ++e.draws;
    }
}

void image(void* PR_NULLABLE context, const PrDrawTranslateImage* image, PrRect source, PrRect destination,
        PrAffine2 transform, PrDrawSampling sampling, const PrDrawTranslatePaint* paint) {
    CanvasExecutor& e = executorOf(context);
    uint32_t words[kSourceMaxWords] = {};
    if (!(paint->color.a > 0) || !imageSource(e, *image, words))
        return;
    // A texture's texels are read in place, from the image's first texel.
    if (image->pixels.data == nullptr)
        source = prRectOffset(source, PrVec2{float(image->key.texels.left), float(image->key.texels.top)});
    setOperation(e, paint->composite, paint->blendMode);
    setAlpha(e, paint->color.a);
    sendTransform(transform);
    prDrawCanvasDrawImage(words, source.left, source.top, prRectWidth(source), prRectHeight(source), destination.left,
        destination.top, prRectWidth(destination), prRectHeight(destination), canvasSampling(sampling));
    ++e.draws;
}

void shadow(void* PR_NULLABLE context, PrDrawShadowKind kind, PrCornerRect shape, PrCornerRect caster, float sigma,
        PrAffine2 transform, const PrDrawTranslatePaint* paint) {
    CanvasExecutor& e = executorOf(context);
    const PrColor& c = paint->color;
    if (!(c.a > 0))
        return;
    setOperation(e, paint->composite, paint->blendMode);
    setAlpha(e, 1);
    float blur = sigma * prAffine2MaxScale(transform);
    float reach = 3 * blur + 2;
    // The caster and the shape in target pixels. The caster clips the shadow.
    PrPath* cut = e.extra;
    prPathClear(cut);
    prPathAddCornerRect(cut, caster);
    prPathTransform(cut, transform);
    PrPath* shaded = e.path;
    prPathClear(shaded);
    prPathAddCornerRect(shaded, shape);
    prPathTransform(shaded, transform);
    PrRect bounds = prPathBounds(shaded);
    prDrawCanvasSave();
    sendTransform(prAffine2Identity());
    if (kind == PrDrawShadowKind_Drop) {
        // A drop shadow lies outside the caster: everywhere around it, less the caster.
        prPathAddRect(cut, PrRect{-1, -1, float(e.extent.x) + 1, float(e.extent.y) + 1});
        sendPath(cut);
        prDrawCanvasClip(1);
    } else {
        // An inner shadow lies inside the caster: the shadow of what lies outside the opening.
        sendPath(cut);
        prDrawCanvasClip(0);
        bounds = prRectUnion(prRectOutset(prPathBounds(cut), reach), bounds);
        prPathAddRect(shaded, bounds);
    }
    sendPath(shaded);
    // The shape draws off the surface, to the left, and its shadow falls back in place.
    prDrawCanvasShadowFill(-(prF32Ceil(bounds.right + reach) + 1), blur, prF32Clamp(c.r, 0, 1), prF32Clamp(c.g, 0, 1),
        prF32Clamp(c.b, 0, 1), prF32Clamp(c.a, 0, 1), kind == PrDrawShadowKind_Drop ? 0 : 1);
    restore(e);
    ++e.draws;
}

// Returns true if the context applies `filter`: a chain of blurs and drop shadows in sRGB, each over the whole layer
// and with one sigma on both axes, a blur reading transparency past its input. A backdrop's chain may start from what
// lies beneath.
bool appliesFilter(const PrDrawFilter* filter, bool backdrop) {
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    uint32_t count = prDrawFilterNodeCount(filter);
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawFilterNode& n = nodes[i];
        int32_t previous = i == 0 ? PrDrawFilterInput_Source : int32_t(i - 1);
        bool beneath = backdrop && i == 0 && n.inputs[0] == PrDrawFilterInput_Backdrop;
        if ((n.inputs[0] != previous && !beneath) || !prRectIsEmpty(n.region) || n.space != PrColorSpace_Srgb)
            return false;
        bool applies = (n.kind == PrDrawFilterKind_Blur && n.blur.sigma.x == n.blur.sigma.y &&
            n.blur.edge == PrImageEdgeMode_None) ||
            (n.kind == PrDrawFilterKind_Shadow && n.shadow.sigma.x == n.shadow.sigma.y && n.shadow.spread == 0 &&
                !n.shadow.inside && !n.shadow.alone);
        if (!applies)
            return false;
    }
    return count != 0;
}

// Fills e.operands with the filters that the context applies for `filter`, measured in the space that `m` maps to
// target pixels, and returns their number.
uint32_t writeFilters(CanvasExecutor& e, const PrDrawFilter* PR_NULLABLE filter, PrAffine2 m) {
    RawArray<float>& out = e.operands;
    out.clear();
    if (filter == nullptr)
        return 0;
    float scale = prAffine2MaxScale(m);
    const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
    uint32_t count = prDrawFilterNodeCount(filter);
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawFilterNode& n = nodes[i];
        if (n.kind == PrDrawFilterKind_Blur) {
            out.push(float(CanvasFilter_Blur));
            out.push(n.blur.sigma.x * scale);
            continue;
        }
        PrColor c = prColorFromColor16(n.shadow.color);
        const float values[] = {
            float(CanvasFilter_DropShadow),
            m.a * n.shadow.offset.x + m.c * n.shadow.offset.y,
            m.b * n.shadow.offset.x + m.d * n.shadow.offset.y,
            n.shadow.sigma.x * scale,
            prF32Clamp(c.r, 0, 1), prF32Clamp(c.g, 0, 1), prF32Clamp(c.b, 0, 1), prF32Clamp(c.a, 0, 1),
        };
        out.append(values, 8);
    }
    return count;
}

// Returns the box of target pixels that a layer's canvas covers.
PrIRect layerBox(const CanvasExecutor& e, const PrDrawTranslateScope& scope) {
    PrIRect target{0, 0, int32_t(e.extent.x), int32_t(e.extent.y)};
    return prIRectIntersect(prIRectRoundOut(prRectIntersect(scope.bounds, prRectFromIRect(target))), target);
}

void push(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
    CanvasExecutor& e = executorOf(context);
    switch (scope->kind) {
        case PrDrawTranslateScopeKind_Clip: {
            prDrawCanvasSave();
            sendGeometry(e, scope->clip.geometry);
            sendTransform(scope->clip.transform);
            prDrawCanvasClip(canvasRule(ruleOf(scope->clip.geometry)));
            break;
        }
        case PrDrawTranslateScopeKind_Layer: {
            PrIRect box = layerBox(e, *scope);
            prDrawCanvasPushLayer(box.left, box.top, uint32_t(prIRectWidth(box)), uint32_t(prIRectHeight(box)),
                scope->layer.backdropRoot);
            if (const PrDrawFilter* backdrop = scope->layer.backdrop) {
                // The backdrop draws within its region, and reads what lies beneath the whole layer.
                const PrAffine2& m = scope->layer.transform;
                PrRect region = prDrawFilterRegion(backdrop);
                PrIRect shown = prRectIsEmpty(region) ? box : prIRectIntersect(box, prIRectRoundOut(prAffine2MapRect(m, region)));
                uint32_t count = writeFilters(e, backdrop, m);
                prDrawCanvasBackdrop(e.operands.data, count, shown.left - box.left, shown.top - box.top,
                    uint32_t(prIRectWidth(shown)), uint32_t(prIRectHeight(shown)));
            }
            forgetState(e);
            break;
        }
        case PrDrawTranslateScopeKind_Mask:
            prDrawCanvasPushMask();
            forgetState(e);
            break;
        default:
            break;
    }
}

void pop(void* PR_NULLABLE context, const PrDrawTranslateScope* scope) {
    CanvasExecutor& e = executorOf(context);
    switch (scope->kind) {
        case PrDrawTranslateScopeKind_Clip:
            restore(e);
            break;
        case PrDrawTranslateScopeKind_Layer: {
            uint32_t count = writeFilters(e, scope->layer.filter, scope->layer.transform);
            prDrawCanvasPopLayer(scope->layer.opacity, canvasOperation(scope->layer.composite, scope->layer.blendMode),
                e.operands.data, count);
            forgetState(e);
            break;
        }
        case PrDrawTranslateScopeKind_Mask:
            prDrawCanvasPopMask(scope->mask.mode == PrDrawMaskMode_Luminance, scope->mask.invert);
            forgetState(e);
            break;
        default:
            break;
    }
}

// Returns true if the page keeps what the walk rendered for `key`.
bool held(void* PR_NULLABLE context, const PrDrawTranslateImageKey* key) {
    return findKept(executorOf(context), CanvasKeptKind_Part, key->part) != kHashMissing;
}

// ---------------------------------------------------------------------------------------------------------------------
// Frames

// A frame: a copy of the play that it prepared, with the values and slot fills that it and its slots' plays hold, the
// extent of its target, the origin of its render, and what its last render drew.
struct CanvasFrame : PrDrawExecutorFrame {
    CanvasExecutor* executor;
    PrDrawPlay play;
    RawArray<PrDrawValue> values;
    RawArray<PrDrawSlotFill> slots;
    PrUVec2 extent;
    PrIVec2 origin;
    uint32_t draws;
    uint64_t uploaded;
};

void countPlay(const PrDrawPlay& play, uint32_t* values, uint32_t* slots) {
    *values += play.valueCount;
    *slots += play.slotCount;
    for (uint32_t i = 0; i < play.slotCount; ++i)
        countPlay(play.slots[i].play, values, slots);
}

// Returns a copy of the play whose values and slot fills lie in the frame's storage, which holds room for them.
PrDrawPlay copyPlay(CanvasFrame& f, const PrDrawPlay& play) {
    PrDrawPlay copy = play;
    if (play.valueCount != 0) {
        copy.values = f.values.data + f.values.count;
        f.values.append(play.values, play.valueCount);
    }
    if (play.slotCount != 0) {
        uint32_t first = f.slots.count;
        f.slots.append(play.slots, play.slotCount);
        copy.slots = f.slots.data + first;
        for (uint32_t i = 0; i < play.slotCount; ++i)
            f.slots.data[first + i].play = copyPlay(f, play.slots[i].play);
    }
    return copy;
}

PrStatus translateFrame(PrDrawExecutorFrame* frame, const PrDrawPlay* play, const PrDrawTarget* target) {
    CanvasFrame& f = *static_cast<CanvasFrame*>(frame);
    // The page's canvases hold 8-bit texels.
    if (target->format == PrPixelFormat_RgbaF16)
        return PrStatus_NotSupported;
    uint32_t values = 0;
    uint32_t slots = 0;
    countPlay(*play, &values, &slots);
    f.values.clear();
    f.slots.clear();
    f.values.reserve(values);
    f.slots.reserve(slots);
    f.play = copyPlay(f, *play);
    f.extent = target->extent;
    return PrStatus_Ok;
}

// Draws the frame's play into the canvas, within the render's rectangle.
void play(void* PR_NULLABLE context, const PrGpuNativeTarget* native) {
    CanvasFrame& f = *static_cast<CanvasFrame*>(context);
    CanvasExecutor& e = *f.executor;
    ++e.serial;
    dropKept(e);
    e.extent = f.extent;
    e.draws = 0;
    e.uploaded = 0;
    forgetState(e);
    prDrawCanvasBegin(e.page, native->canvas, f.origin.x, f.origin.y);
    PrRect whole{0, 0, float(f.extent.x), float(f.extent.y)};
    prDrawCanvasSave();
    prDrawCanvasRect(whole.left, whole.top, whole.right, whole.bottom);
    sendTransform(prAffine2Identity());
    prDrawCanvasClip(0);
    prDrawTranslatorDraw(e.translator, &f.play, prDAffine2Identity(), whole);
    prDrawCanvasRestore();
    prDrawCanvasEnd();
    f.draws = e.draws;
    f.uploaded = e.uploaded;
}

void renderFrame(PrDrawExecutorFrame* frame, const PrDrawPlan* PR_NULLABLE plan, PrGpuPass* pass, PrIVec2 origin) {
    (void)plan;
    CanvasFrame& f = *static_cast<CanvasFrame*>(frame);
    f.origin = origin;
    prGpuPassNativeDraw(pass, PrGpuNativeTargetKind_Canvas, play, &f);
}

// Counts what the frame's last render drew, once its pass's work has run: the context's draws, and the texels that it
// uploaded, of what the CPU renderer rasterized and of textures in memory.
void frameStats(const PrDrawExecutorFrame* frame, PrDrawStats* out) {
    const CanvasFrame& f = *static_cast<const CanvasFrame*>(frame);
    out->devicePasses = 1;
    out->deviceDraws = f.draws;
    out->uploadBytes = f.uploaded;
}

void destroyFrame(PrDrawExecutorFrame* frame) {
    CanvasFrame* f = static_cast<CanvasFrame*>(frame);
    f->values.reset();
    f->slots.reset();
    prMemoryFree(f);
}

PrDrawExecutorFrame* createFrame(PrDrawExecutor* executor) {
    CanvasFrame* f = allocZeroed<CanvasFrame>();
    f->destroyFn = destroyFrame;
    f->translateFn = translateFrame;
    f->renderFn = renderFrame;
    f->statsFn = frameStats;
    f->executor = static_cast<CanvasExecutor*>(executor);
    return f;
}

// ---------------------------------------------------------------------------------------------------------------------
// The executor

void destroyExecutor(PrDrawExecutor* executor) {
    CanvasExecutor* e = static_cast<CanvasExecutor*>(executor);
    prDrawCanvasClose(e->page);
    prDrawTranslatorDestroy(e->translator);
    prDrawRendererDestroy(e->rasterizer);
    for (CanvasKept& k : e->kept)
        prPathDestroy(k.outline);
    e->kept.reset();
    e->freeKept.reset();
    e->keptIndex.reset();
    e->dropped.reset();
    e->operands.reset();
    e->stops.reset();
    prPathDestroy(e->path);
    prPathDestroy(e->extra);
    prMemoryFree(e);
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

PrStatus prDrawCanvasCreate(PrGpuDevice* device, PrDrawRenderer* PR_NULLABLE rasterizer,
        PrDrawExecutor* PR_NULLABLE* PR_NONNULL out) {
    PR_ASSERT(rasterizer == nullptr || prDrawRendererDevice(rasterizer) == device);
    *out = nullptr;
    PrStatus status = PrStatus_Ok;
    if (!prGpuDeviceHasNativeTarget(device, PrGpuNativeTargetKind_Canvas) ||
            !prGpuDeviceHasNativeTexture(device, PrGpuNativeTextureKind_Canvas))
        status = PrStatus_NotSupported;
    else if (prGpuDeviceIsLost(device))
        status = PrStatus_Lost;
    if (status != PrStatus_Ok) {
        prDrawRendererDestroy(rasterizer);
        return status;
    }
    CanvasExecutor* e = allocZeroed<CanvasExecutor>();
    e->destroyFn = destroyExecutor;
    e->name = "canvas";
    e->device = device;
    e->frameCreateFn = createFrame;
    e->page = prDrawCanvasOpen();
    e->rasterizer = rasterizer;
    e->path = prPathCreate();
    e->extra = prPathCreate();
    PrDrawTranslateFormat format{
        .context = e,
        .caps = PrDrawTranslateCaps{
            .blendModes = ((1u << PrDrawBlendMode_Count) - 1) & ~(1u << PrDrawBlendMode_HardMix),
            .composites = kComposites,
            .flags = PrDrawTranslateFlag_Masks | PrDrawTranslateFlag_Textures | PrDrawTranslateFlag_Shadows,
            .brush = paintsBrush,
            .filter = appliesFilter,
        },
        .fill = fill,
        .stroke = stroke,
        .glyphs = glyphs,
        .image = image,
        .shadow = shadow,
        .push = push,
        .pop = pop,
        .held = held,
    };
    // The root's space is the target's pixels.
    e->translator = prDrawTranslatorCreate(&format, rasterizer, 1);
    *out = e;
    return PrStatus_Ok;
}
