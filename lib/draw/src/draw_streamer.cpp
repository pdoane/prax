#include "draw/src/draw_streamer.h"

#include "pr/draw_items.h"
#include "pr/draw_list.h"
#include "pr/mem.h"
#include "pr/min_max.h"

#include "draw/src/draw_atlas.h"
#include "draw/src/draw_border.h"
#include "draw/src/draw_bounds.h"
#include "draw/src/draw_color_atlas.h"
#include "draw/src/draw_filter.h"
#include "draw/src/draw_glyph.h"
#include "draw/src/draw_glyph_cache.h"
#include "draw/src/draw_keyed.h"
#include "draw/src/draw_layers.h"
#include "draw/src/draw_lower.h"
#include "draw/src/draw_play.h"
#include "draw/src/draw_projection.h"
#include "draw/src/draw_ramps.h"
#include "draw/src/draw_space.h"
#include "draw/src/draw_steps.h"
#include "draw/src/draw_stream.h"

namespace pr_impl {

namespace {

// The most glyphs that one call finds in the atlas.
constexpr uint32_t kGlyphBatch = 64;

// The fewest pixels of a shape's interior that are left out of its draw, which costs a draw for each piece of the edges
// that are left.
constexpr uint64_t kHoleMinPixels = 1024;

// How what draws composites onto what lies beneath it: by its operator after its blend mode, in linear light or not.
struct Blend {
    PrDrawComposite composite;
    PrDrawBlendMode blendMode;
    bool linear;

    bool plain() const {
        return composite == PrDrawComposite_SourceOver && blendMode == PrDrawBlendMode_Normal && !linear;
    }
};

constexpr Blend kPlain{.composite = PrDrawComposite_SourceOver, .blendMode = PrDrawBlendMode_Normal, .linear = false};

// Where the walk is: the space, the clips in force, the opacity of the layers around it, how the item drawn composites,
// and the number of the surfaces of spaces of their own that it is in. The Kept surfaces that it draws join the frame's
// once it completes (DrawPlanner::keptDrawn); `unsettled` once it draws an entry of the color atlas whose texture holds
// nothing yet, or retained contents that a later plan draws otherwise.
struct Walk {
    DrawPlanner& planner;
    DrawPlanStorage& storage;
    DrawKeptTable& kept;
    DrawStream& stream;
    RawArray<DrawStreamTarget>& targets;
    DrawSpace space;
    PrAffine2 target;               // maps the target's space, which a Target brush is in, to its pixels
    DrawStreamClip clip;
    float opacity;
    Blend blend;
    PrPixelFormat format;           // the target's pixel format
    bool rounds;                    // the target holds 8 bits a channel, to which colors round
    const DrawPlayIndex* PR_NULLABLE play;
    const PrDrawList* PR_NULLABLE list;       // the list whose items the walk is in
    const PrDrawBeneath* PR_NULLABLE beneath; // what lies beneath the target
    uint32_t beneathDrawn;                    // the surface that the host draws what lies beneath into, plus one, or
                                              // zero
    bool knockout;                            // the surface drawn into is a knockout layer's
    uint32_t snapshotReads;                   // the draws so far that read a snapshot, which no fragment holds
    bool unsettled;
    uint32_t ownSpaces;
    PrDrawStats& stats;
};

void walkItems(Walk& w, PrDrawItems items);
void pushClip(Walk& w, const PrDrawClip& clip);
void walkList(Walk& w, const PrDrawList* list, PrDVec2 offset);
bool brushInk(Walk& w, const PrDrawBrush& brush, PrColor color, PrAffine2 fromSurface, DrawStreamInk* out);

bool readsUnder(const PrDrawLayer& layer);

// Returns the walk's reader of the keyed scopes of the play.
DrawKeyedReader keyedOf(Walk& w) {
    return DrawKeyedReader{.scopes = &w.planner.keyed, .play = w.play};
}

// Returns the flags of what the scope `item` holds.
PrDrawListFlags insideOf(PrDrawItem item) {
    PrDrawListFlags inside = 0;
    for (PrDrawItem child : prDrawItemChildren(item))
        inside |= prDrawItemFacts(child).flags;
    return inside;
}

// Returns true if nothing of what `facts` describe can show through the clips in force.
bool misses(const Walk& w, const PrDrawListFacts& facts) {
    if (prIRectIsEmpty(w.clip.box) || w.space.degenerate)
        return true;
    if (facts.unbounded)
        return false;
    if (prRectIsEmpty(facts.bounds))
        return true;
    PrRect device = prAffine2MapRect(w.space.affine, facts.bounds);
    if (!prRectIsFinite(device))
        return false;
    device = prRectOutset(device, facts.reach + 1);
    return !prIRectOverlaps(prIRectRoundOut(device), w.clip.box);
}

// Returns true if what `facts` describe, widened as misses() widens it, lies within the whole pixels of the clips in
// force: no clip cuts or culls it.
bool inside(const Walk& w, const PrDrawListFacts& facts) {
    if (facts.unbounded)
        return false;
    if (prRectIsEmpty(facts.bounds))
        return true;
    PrRect device = prAffine2MapRect(w.space.affine, facts.bounds);
    if (!prRectIsFinite(device))
        return false;
    device = prRectOutset(device, facts.reach + 1);
    return prIRectContains(prIRectIntersect(w.clip.box, prIRectRoundIn(w.clip.rect)), prIRectRoundOut(device));
}

// The flags of a fragment's key: the target's colors round to 8 bits; what its list covers lies within the clips
// (inside); it draws onto a knockout layer's surface.
constexpr uint32_t kFragmentRounds = 1 << 0;
constexpr uint32_t kFragmentWithin = 1 << 1;
constexpr uint32_t kFragmentKnockout = 1 << 2;

// Returns the whole pixels of the rectangle of the walk's space within the clips in force.
PrIRect boxOf(const Walk& w, PrRect rect) {
    PrRect device = prAffine2MapRect(w.space.affine, rect);
    if (!prRectIsFinite(device))
        return w.clip.box;
    return prIRectIntersect(prIRectRoundOut(device), w.clip.box);
}

// Returns the rectangle grown so that each of its edges moves `pixels` surface pixels away from it under `toSurface`.
PrRect grownByPixels(PrRect r, PrAffine2 toSurface, float pixels) {
    float sx = prF32Sqrt(toSurface.a * toSurface.a + toSurface.b * toSurface.b);
    float sy = prF32Sqrt(toSurface.c * toSurface.c + toSurface.d * toSurface.d);
    float det = prF32Abs(toSurface.a * toSurface.d - toSurface.b * toSurface.c);
    float mx = det > 0 ? pixels * sy / det : 0;
    float my = det > 0 ? pixels * sx / det : 0;
    return PrRect{r.left - mx, r.top - my, r.right + mx, r.bottom + my};
}

// Returns the color premultiplied and faded by the layers around the walk. A target of 8 bits holds the color rounded
// before coverage applies, so that colors that round alike paint alike at antialiased edges too.
PrColor16 colorOf(const Walk& w, PrColor color) {
    float a = prF32Clamp(color.a, 0, 1);
    float c[4] = {color.r * a, color.g * a, color.b * a, a};
    const float o = w.opacity;
    for (float& channel : c)
        channel = (o < 1 && w.rounds ? prF32Clamp(channel, 0, 1) : channel) * o;
    if (w.rounds) {
        auto rounded = [](float v) { return prF32Floor(v * 255 + 0.5f); };
        float alpha = rounded(c[3]);
        for (uint32_t k = 0; k < 3; ++k) {
            float straight = c[3] > 0 ? rounded(c[k] / c[3]) : 0;
            c[k] = rounded(straight * alpha / 255 / 255) / 255;
        }
        c[3] = alpha / 255;
    }
    return prColor16FromColor(PrColor{c[0], c[1], c[2], c[3]});
}

void readsAt(Walk& w, PrDrawStreamMode mode, PrIRect box);

// Gives a draw to the stream.
void draw(Walk& w, PrIRect box, PrDrawCoverage coverage, const void* PR_NULLABLE record, const DrawStreamInk& ink, bool aliased) {
    readsAt(w, ink.mode, box);
    drawStreamDraw(w.stream, DrawStreamDraw{box, coverage, record, ink, aliased}, w.clip);
    ++w.stats.plan.draws;
}

// Draws a record that starts with a quad over `bounds` in the space that `toSurface` maps to the pass, of `coverage`.
// Where `hole`, a rectangle of that space, holds pixels that the coverage covers nowhere, they are left out.
template <typename Record>
void drawShaped(Walk& w, PrDrawCoverage coverage, Record record, PrAffine2 toSurface, PrRect bounds,
        const DrawStreamInk& ink, bool aliased, PrRect hole = PrRect{}) {
    record.quad = PrDrawPlanQuad{.rect = bounds, .toSurface = toSurface};
    PrRect device = prAffine2MapRect(toSurface, bounds);
    if (!prRectIsFinite(device))
        return;
    PrIRect box = prIRectRoundOut(device);
    PrIRect within{};
    if (!prRectIsEmpty(hole)) {
        PrRect mapped = drawInscribedRect(toSurface, hole);
        if (prRectIsFinite(mapped) && !prRectIsEmpty(mapped))
            within = prIRectIntersect(prIRectRoundIn(mapped), box);
    }
    if (prIRectArea(within) < kHoleMinPixels) {
        draw(w, box, coverage, &record, ink, aliased);
        return;
    }
    PrIRect rest[4];
    uint32_t count = drawBoxSubtract(box, within, rest);
    for (uint32_t k = 0; k < count; ++k)
        draw(w, rest[k], coverage, &record, ink, aliased);
}

// Fills a rectangle under `toSurface`: on whole pixels, Solid; axis-aligned, Rect; turned, a CornerRect.
void fillRect(Walk& w, PrRect rect, PrAffine2 toSurface, const DrawStreamInk& ink, bool aliased) {
    if (prAffine2IsAxisAligned(toSurface)) {
        PrRect device = prAffine2MapRect(toSurface, rect);
        if (!prRectIsFinite(device))
            return;
        if (aliased)
            device = prRectFromIRect(prIRectRound(device));
        if (prRectIsOnPixels(device)) {
            draw(w, prIRectRoundOut(device), PrDrawCoverage_Solid, nullptr, ink, aliased);
            return;
        }
        PrDrawPlanQuad quad{.rect = device, .toSurface = prAffine2Identity()};
        draw(w, prIRectRoundOut(device), PrDrawCoverage_Rect, &quad, ink, aliased);
        return;
    }
    PrDrawPlanShapeRecord record{.shape = drawPlanCornerRect(PrCornerRect{rect, {}})};
    drawShaped(w, PrDrawCoverage_CornerRect, record, toSurface, grownByPixels(rect, toSurface, 1), ink, aliased);
}

bool squareCorners(const PrDrawPlanCornerRect& shape) {
    for (const PrVec2& r : shape.radii) {
        if (r.x > 0 && r.y > 0)
            return false;
    }
    return true;
}

// Returns true if the generic program computes the shape: each corner a quarter of an ellipse or square.
bool computed(const PrDrawPlanCornerRect& shape) {
    PrDrawStreamCornerRect c;
    static_assert(sizeof(c) == sizeof(shape));
    prMemCopy(&c, &shape, sizeof(c));
    return drawEllipticCorners(c);
}

// Fills a rounded rectangle of the walk's space, in a frame of its own centered on its rect, so that the records that
// evaluate it keep their precision wherever it lies. Returns false, and draws nothing, for a shape of other corners
// than the generic program computes.
bool fillCornerRect(Walk& w, const PrCornerRect& shape, const DrawStreamInk& ink, bool aliased) {
    PrVec2 center = prRectCenter(shape.rect);
    PrCornerRect local = shape;
    local.rect = prRectOffset(shape.rect, PrVec2{-center.x, -center.y});
    PrAffine2 toSurface = prAffine2Concat(prAffine2Translate(center), w.space.affine);
    PrDrawPlanShapeRecord record{.shape = drawPlanCornerRect(local)};
    if (squareCorners(record.shape) && prAffine2IsAxisAligned(toSurface)) {
        fillRect(w, record.shape.rect, toSurface, ink, aliased);
        return true;
    }
    if (!computed(record.shape))
        return false;
    drawShaped(w, PrDrawCoverage_CornerRect, record, toSurface, grownByPixels(local.rect, toSurface, 1), ink, aliased);
    return true;
}

// The inner rectangle of a ring that has none: far away, so that it covers nothing.
constexpr PrDrawPlanCornerRect kNoInner{.rect = {1e9f, 1e9f, 1e9f, 1e9f}, .shapes = {1, 1, 1, 1}};

// Draws a ring as the rectangles between its contours, which partition its pixels, if they are square and on whole
// pixels, and returns true.
bool ringRects(Walk& w, PrAffine2 toSurface, const PrDrawPlanCornerRect& outer,
        const PrDrawPlanCornerRect* PR_NULLABLE inner, const DrawStreamInk& ink, bool aliased) {
    if (!prAffine2IsAxisAligned(toSurface) || !squareCorners(outer) || (inner != nullptr && !squareCorners(*inner)))
        return false;
    auto device = [&](PrRect r) {
        PrRect d = prAffine2MapRect(toSurface, r);
        return aliased ? prRectFromIRect(prIRectRound(d)) : d;
    };
    PrRect o = device(outer.rect);
    if (!prRectIsFinite(o) || !prRectIsOnPixels(o))
        return false;
    PrIRect a = prIRectRoundOut(o);
    PrRect i = inner != nullptr ? device(inner->rect) : PrRect{};
    if (inner == nullptr || prRectIsEmpty(i) || prRectIsEmpty(prRectIntersect(i, o))) {
        draw(w, a, PrDrawCoverage_Solid, nullptr, ink, aliased);
        return true;
    }
    if (!prRectIsFinite(i) || !prRectIsOnPixels(i))
        return false;
    PrIRect b = prIRectRoundOut(i);
    if (!prIRectContains(a, b))
        return false;
    const PrIRect parts[4] = {
        {a.left, a.top, a.right, b.top}, {a.left, b.bottom, a.right, a.bottom},
        {a.left, b.top, b.left, b.bottom}, {b.right, b.top, a.right, b.bottom},
    };
    for (const PrIRect& part : parts) {
        if (!prIRectIsEmpty(part))
            draw(w, part, PrDrawCoverage_Solid, nullptr, ink, aliased);
    }
    return true;
}

void drawRing(Walk& w, PrAffine2 toSurface, const PrDrawPlanCornerRect& outer,
        const PrDrawPlanCornerRect* PR_NULLABLE inner, const DrawStreamInk& ink, bool aliased) {
    if (ringRects(w, toSurface, outer, inner, ink, aliased))
        return;
    PrDrawPlanRingRecord record{.outer = outer, .inner = inner != nullptr ? *inner : kNoInner};
    drawShaped(w, PrDrawCoverage_Ring, record, toSurface, grownByPixels(outer.rect, toSurface, 1), ink, aliased);
}

// ---------------------------------------------------------------------------------------------------------------------
// Leaves

// Draws atlas entries in `ink` under the clips in force.
void drawAtlas(Walk& w, const PrDrawPlanAtlasEntry* entries, uint32_t count, const DrawStreamInk& ink) {
    PrIRect box{};
    for (uint32_t i = 0; i < count; ++i) {
        const PrIRect entry = prIRectAt(entries[i].origin, entries[i].extent);
        box = i == 0 ? entry : prIRectUnion(box, entry);
    }
    readsAt(w, ink.mode, box);
    drawStreamAtlas(w.stream, entries, count, ink, w.clip);
}

// Fills the walk's polyline, in the pass's pixels, by `rule`.
void fillPolyline(Walk& w, PrPathFillRule rule, const DrawStreamInk& ink, bool aliased) {
    const PrRect bounds = prPathPolylineBounds(&w.planner.polyline);
    readsAt(w, ink.mode, prRectIsFinite(bounds) ? prIRectRoundOut(bounds) : w.clip.box);
    drawStreamPath(w.stream, w.planner.polyline, rule, ink, aliased, w.clip);
    ++w.stats.plan.draws;
}

// Returns the planner's scratch path, empty.
PrPath* scratchPath(Walk& w) {
    if (w.planner.path == nullptr)
        w.planner.path = prPathCreate();
    prPathClear(w.planner.path);
    return w.planner.path;
}

// Returns true if the stroke is solid and of one width.
bool plainStroke(const PrDrawStroke& stroke) {
    const PrPathStroke& s = stroke.shape;
    return (s.dashes == nullptr || s.dashCount == 0) && (s.profile == nullptr || s.profileCount == 0);
}

// Returns the rectangle offset by `by`, outward if positive. A radius grows or shrinks with it, to no less than zero. A
// square corner stays square, or rounds by the offset outward if `round`.
PrDrawPlanCornerRect offsetShape(const PrDrawPlanCornerRect& shape, float by, bool round) {
    const PrRect& r = shape.rect;
    PrDrawPlanCornerRect out{.rect = {r.left - by, r.top - by, r.right + by, r.bottom + by}, .shapes = {1, 1, 1, 1}};
    for (uint32_t i = 0; i < 4; ++i) {
        const PrVec2 radius = shape.radii[i];
        const bool square = !(radius.x > 0 && radius.y > 0);
        const float grown = square ? (round && by > 0 ? by : 0) : prF32Max(radius.x + by, 0);
        out.radii[i] = PrVec2{grown, grown};
    }
    return out;
}

// Draws the stroke, as drawn, of a rectangle, rounded rectangle or circle with circular corners as a ring. Returns
// false for any other stroke.
bool strokeRing(Walk& w, const PrDrawGeometry& g, const PrDrawStroke& stroke, const DrawStreamInk& ink, bool aliased) {
    const PrPathStroke& s = stroke.shape;
    PrCornerRect fill{};
    if (!plainStroke(stroke) || !drawGeometryCornerRect(&g, &fill))
        return false;
    const PrVec2 center = prRectCenter(fill.rect);
    PrCornerRect local = fill;
    local.rect = prRectOffset(fill.rect, PrVec2{-center.x, -center.y});
    const PrDrawPlanCornerRect shape = drawPlanCornerRect(local);
    const PrAffine2 toSurface = prAffine2Concat(prAffine2Translate(center), w.space.affine);
    bool square = false;
    for (uint32_t k = 0; k < 4; ++k) {
        const PrVec2 r = shape.radii[k];
        if (r.x != r.y || (r.x > 0 && shape.shapes[k] != 1))
            return false;
        square = square || !(r.x > 0);
    }
    const bool round = s.join == PrPathJoin_Round;
    if (square && !round && !(s.join == PrPathJoin_Miter && s.miterLimit >= 1.4143f))
        return false;
    const float width = s.width;
    float outward = width / 2;
    if (stroke.align == PrDrawStrokeAlign_Inside)
        outward = 0;
    else if (stroke.align == PrDrawStrokeAlign_Outside)
        outward = width;
    const PrDrawPlanCornerRect outer = offsetShape(shape, outward, round);
    const PrDrawPlanCornerRect inner = offsetShape(shape, -(width - outward), false);
    drawRing(w, toSurface, outer, prRectIsEmpty(inner.rect) ? nullptr : &inner, ink, aliased);
    return true;
}

// Draws the stroke, as drawn, of a line with one cap at both ends as the rectangle along it, which a round cap rounds.
// A line of no length draws its caps along the stroke's direction for one, as a dot. Returns false for any other line.
bool strokeLine(Walk& w, const PrDrawGeometry& g, const PrDrawStroke& stroke, const DrawStreamInk& ink, bool aliased) {
    const PrPathStroke& s = stroke.shape;
    if (g.kind != PrDrawGeometryKind_Line || !plainStroke(stroke) || s.startCap != s.endCap ||
            s.startCap == PrPathCap_Triangle)
        return false;
    PrVec2 d{g.line.end.x - g.line.start.x, g.line.end.y - g.line.start.y};
    float length = prF32Sqrt(d.x * d.x + d.y * d.y);
    if (!(length > 0)) {
        if (s.startCap == PrPathCap_Butt)
            return true;
        d = s.zeroLengthDirection.x != 0 || s.zeroLengthDirection.y != 0 ? s.zeroLengthDirection : PrVec2{1, 0};
        length = 0;
    }
    const PrAffine2 along = prAffine2Concat(prAffine2Rotate(prF32Atan2(d.y, d.x)), prAffine2Translate(g.line.start));
    const PrAffine2 toSurface = prAffine2Concat(along, w.space.affine);
    const float half = s.width / 2;
    const float past = s.startCap == PrPathCap_Butt ? 0 : half;
    PrCornerRect rect{PrRect{-past, -half, length + past, half}, {}};
    if (s.startCap == PrPathCap_Round) {
        const PrCorner round = prCornerRound(PrVec2{half, half});
        rect.corners[0] = rect.corners[1] = rect.corners[2] = rect.corners[3] = round;
    }
    const PrDrawPlanShapeRecord record{.shape = drawPlanCornerRect(rect)};
    if (squareCorners(record.shape) && prAffine2IsAxisAligned(toSurface)) {
        fillRect(w, record.shape.rect, toSurface, ink, aliased);
        return true;
    }
    drawShaped(w, PrDrawCoverage_CornerRect, record, toSurface, grownByPixels(rect.rect, toSurface, 1), ink, aliased);
    return true;
}

// Writes the Ramp paint of a gradient, in `color` (straight alpha), whose brush space `fromSurface` maps the pass's
// pixels to, faded by the layers around the walk, to `out`. Returns false if it paints nothing anywhere
// (drawStreamGradient).
bool gradientInk(Walk& w, const PrDrawBrush& brush, PrColor color, PrAffine2 fromSurface, DrawStreamInk* out) {
    PrDrawStreamRampRecord record{};
    if (!drawStreamGradient(brush, fromSurface, &record))
        return false;
    // The ramp carries the color, and the instance the layers' opacity.
    const DrawRamp& ramp = drawRampOf(w.planner.ramps, &brush, color);
    const float o = w.opacity;
    *out = drawStreamRamp(w.stream, record, ramp.table, ramp.pieces, ramp.pieceCount, ramp.colors, ramp.colorCount,
        prColor16FromColor(PrColor{o, o, o, o}));
    return true;
}

// Adds a transient surface over `box` of the pass's pixels, drawn by this plan, and returns it.
uint32_t surfaceAdd(Walk& w, PrIRect box, PrDrawSurfaceFormat format, PrDrawSurfaceCause cause) {
    DrawPlanStorage& p = w.storage;
    p.surfaces.push(PrDrawPlanSurface{
        .box = box,
        .kind = PrDrawSurfaceKind_Transient,
        .format = format,
        .flags = PrDrawSurfaceFlag_Drawn,
        .cause = cause,
    });
    return p.surfaces.count - 1;
}

// Returns true if the walk draws the Kept surface of `key`, which the frame keeps once it completes.
bool keptDrawn(const Walk& w, uint64_t key) {
    for (const DrawKeptDrawn& drawn : w.planner.keptDrawn) {
        if (drawn.key == key)
            return true;
    }
    return false;
}

// Makes `surface` the Kept surface of `key`, read alone if the frame keeps it or the walk draws it already, and
// otherwise drawn by the walk, which keeps `texels` of it, showing the textures of the uses that it adds until keptEnd.
// Returns the walk's entry of it (DrawPlanner::keptDrawn) if the walk draws it, and otherwise kArrayMissing.
uint32_t keptSurface(Walk& w, uint32_t surface, uint64_t key, uint64_t texels) {
    PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
    made.kind = PrDrawSurfaceKind_Kept;
    made.key = key;
    if (keptDrawn(w, key) || drawKeptFind(w.kept, w.storage, key) != kArrayMissing) {
        made.flags &= ~PrDrawSurfaceFlag_Drawn;
        return kArrayMissing;
    }
    const DrawUsesMark from = drawUsesMark(w.storage);
    w.planner.keptDrawn.push(DrawKeptDrawn{
        .key = key,
        .texels = texels,
        .first = from.use,
        .end = from.use,
        .animating = from.animating,
    });
    return w.planner.keptDrawn.count - 1;
}

// Ends the uses of textures that the walk's entry `drawn` of a Kept surface (keptSurface), `surface`, shows. A surface
// that shows a texture that animates is drawn for the plan alone, which the frame does not keep.
void keptEnd(Walk& w, uint32_t surface, uint32_t drawn) {
    DrawKeptDrawn& entry = w.planner.keptDrawn.data[drawn];
    entry.end = w.storage.uses.count;
    if (!drawUsesAnimate(w.storage, DrawUsesMark{.use = entry.first, .animating = entry.animating}))
        return;
    PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
    made.kind = PrDrawSurfaceKind_Transient;
    made.key = 0;
    entry.key = 0;
}

// Adds a view of a surface alone, and returns it.
uint32_t viewAdd(Walk& w, uint32_t surface) {
    w.storage.views.push(PrDrawPlanView{.surface = surface + 1});
    return w.storage.views.count - 1;
}

// Binds the view `view` to a slot of the pass that instances go into, for an Image paint that samples it if `sampled`,
// and returns the slot, and in `key` the key of a paint that reads it (PrDrawStreamKeys::paint): with
// kPrDrawStreamKeySingle where the view's surface holds one channel.
uint32_t slotOf(Walk& w, uint32_t view, bool sampled, uint32_t* key) {
    const uint32_t slot = drawStreamSlot(w.stream, view, sampled);
    const uint32_t surface = w.storage.views.data[view].surface;
    bool single = false;
    if (surface != 0) {
        const PrDrawSurfaceFormat format = w.storage.surfaces.data[surface - 1].format;
        single = format == PrDrawSurfaceFormat_AlphaF16 || format == PrDrawSurfaceFormat_Coverage8 ||
            (format == PrDrawSurfaceFormat_Target && w.format == PrPixelFormat_R8);
    }
    *key = slot | kPrDrawStreamKeySlot | (single ? kPrDrawStreamKeySingle : 0);
    return slot;
}

// What a pass into a surface of its own leaves of the walk, which it restores as it ends.
struct Entered {
    DrawSpace space;
    DrawStreamClip clip;
    float opacity;
    Blend blend;
    bool rounds;
    bool knockout;
};

// Begins a pass of the stream into `surface`, which the walk draws into in `space`, unfaded, composited source-over,
// clipped by the surface's box alone: the clips around it cut its result once. The surface lies over nothing, for a
// backdrop inside, and is no knockout layer's, unless the caller says otherwise (DrawStreamTarget, Walk::knockout).
Entered enterSurface(Walk& w, uint32_t surface, const DrawSpace& space) {
    const Entered out{
        .space = w.space,
        .clip = w.clip,
        .opacity = w.opacity,
        .blend = w.blend,
        .rounds = w.rounds,
        .knockout = w.knockout,
    };
    w.knockout = false;
    drawStreamPassBegin(w.stream);
    DrawPlanStorage& p = w.storage;
    const PrDrawPlanSurface& made = p.surfaces.data[surface];
    const uint32_t pass = w.stream.pass;
    p.streamSurfaces.resize(pass + 1);
    p.streamSurfaces.data[pass] = surface;
    w.targets.push(DrawStreamTarget{.surface = surface, .pass = pass});
    w.space = space;
    w.clip = DrawStreamClip{.rect = prRectFromIRect(made.box), .box = made.box};
    w.opacity = 1;
    w.blend = kPlain;
    if (made.format != PrDrawSurfaceFormat_Target)
        w.rounds = made.format == PrDrawSurfaceFormat_Color8;
    return out;
}

// Adds what the pass drew, once it ended, to what the passes of the target drew.
void addDrawn(Walk& w, DrawStreamTarget& t, uint32_t pass) {
    const DrawStreamPass& drawn = w.stream.passes.data[pass];
    if (drawn.count != 0)
        t.drawn = prIRectIsEmpty(t.drawn) ? drawn.bounds : prIRectUnion(t.drawn, drawn.bounds);
}

// Ends the pass that enterSurface began, after the passes that draw what it reads, and goes on with the pass into the
// surface around it. Returns the part of the surface that holds what its passes drew, all of it where what it held was
// read before it was complete (DrawStreamTarget::read), and nothing where nothing drew.
PrIRect leaveSurface(Walk& w, const Entered& entered) {
    const uint32_t pass = w.stream.pass;
    DrawStreamTarget t = w.targets.last();
    w.storage.streamOrder.push(pass);
    w.targets.pop();
    drawStreamPassEnd(w.stream, w.targets.last().pass);
    addDrawn(w, t, pass);
    const PrIRect held = t.read ? w.storage.surfaces.data[t.surface].box : t.drawn;
    w.space = entered.space;
    w.clip = entered.clip;
    w.opacity = entered.opacity;
    w.blend = entered.blend;
    w.rounds = entered.rounds;
    w.knockout = entered.knockout;
    return held;
}

// Shrinks a surface over `box` to the part of it that holds what drew into it (leaveSurface), unless nothing drew, and
// returns its box.
PrIRect shrunk(Walk& w, uint32_t surface, PrIRect box, PrIRect held) {
    if (prIRectIsEmpty(held))
        return box;
    box = prIRectIntersect(box, held);
    w.storage.surfaces.data[surface].box = box;
    return box;
}

Blend blendOf(const PrDrawLayer& layer) {
    return Blend{
        .composite = layer.composite,
        .blendMode = layer.blendMode,
        .linear = layer.space == PrColorSpace_SrgbLinear,
    };
}

// Returns the cause of a layer's surfaces, by the first that it has of what needs one.
PrDrawSurfaceCause layerCause(const PrDrawLayer& layer) {
    if (layer.projection != nullptr)
        return PrDrawSurfaceCause_Projection;
    if (layer.filter != nullptr)
        return PrDrawSurfaceCause_Filter;
    if (layer.mask != nullptr)
        return PrDrawSurfaceCause_Mask;
    if (!blendOf(layer).plain())
        return PrDrawSurfaceCause_Blending;
    return layer.opacity < 1 ? PrDrawSurfaceCause_Opacity : PrDrawSurfaceCause_Isolation;
}

// Writes how what composites as `how` says draws, into the surface drawn into, to `mode` and `facts`
// (PrDrawStreamInstanceQuad::facts): by blending, or adding, where that computes it, and otherwise by reading the
// destination, as all that draws onto a knockout layer's surface does, against its initial state: on an executor that
// reads no destination, from a snapshot (readsAt).
bool modeOf(Walk& w, const Blend& how, PrDrawStreamMode* mode, uint32_t* facts) {
    *mode = PrDrawStreamMode_Blend;
    *facts = 0;
    if (how.linear || w.knockout || prDrawCompositeReadsDestination(how.composite, how.blendMode, w.rounds)) {
        *mode = PrDrawStreamMode_Read;
        *facts = uint32_t(how.composite) << kPrDrawStreamReadOpShift |
            uint32_t(how.blendMode) << kPrDrawStreamReadModeShift | (how.linear ? kPrDrawStreamReadLinear : 0) |
            (w.knockout ? kPrDrawStreamReadKnockout : 0);
    } else if (prDrawCompositeAdds(how.composite)) {
        *mode = PrDrawStreamMode_Add;
    }
    return true;
}

// Composites a view of a surface alone over `box`, times `opacity` and the layers' around the walk, and times the alpha
// of the view `mask` unless it is kArrayMissing, through the clips in force, as `how` says (modeOf); over the whole of
// the clips for an operator that changes what the view does not cover.
void compositeView(Walk& w, uint32_t view, PrIRect box, float opacity, uint32_t mask, const Blend& how) {
    PrDrawStreamMode mode = PrDrawStreamMode_Blend;
    uint32_t facts = 0;
    if (!modeOf(w, how, &mode, &facts))
        return;
    if (prDrawCompositeIsUnbounded(how.composite))
        box = w.clip.box;
    const float o = opacity * w.opacity;
    const uint32_t masked = mask != kArrayMissing ? drawStreamSlot(w.stream, mask, false) : 0;
    const PrColor16 color = prColor16FromColor(PrColor{o, o, o, o});
    readsAt(w, mode, box);
    uint32_t key = 0;
    const uint32_t slot = slotOf(w, view, false, &key);
    drawStreamView(w.stream, slot, (key & kPrDrawStreamKeySingle) != 0, box, color, w.clip, masked, mode, facts);
    ++w.stats.plan.draws;
}

// Composites a view as compositeView does, which may be a stack of two surfaces (PrDrawPlanView::under), whose draws
// read one surface each: in turn, where that composites what the stack would, and otherwise flattened into a surface of
// its own over `box` first.
void compositeStacked(Walk& w, uint32_t view, PrIRect box, float opacity, uint32_t mask, const Blend& how) {
    const PrDrawPlanView stack = w.storage.views.data[view];
    if (stack.under == 0) {
        compositeView(w, view, box, opacity, mask, how);
        return;
    }
    const uint32_t top = viewAdd(w, stack.surface - 1);
    if (opacity >= 1 && w.opacity >= 1 && mask == kArrayMissing && how.plain()) {
        compositeView(w, stack.under - 1, box, 1, kArrayMissing, kPlain);
        compositeView(w, top, box, 1, kArrayMissing, kPlain);
        return;
    }
    const uint32_t flat = surfaceAdd(w, box, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Backdrop);
    const Entered entered = enterSurface(w, flat, w.space);
    compositeView(w, stack.under - 1, box, 1, kArrayMissing, kPlain);
    compositeView(w, top, box, 1, kArrayMissing, kPlain);
    leaveSurface(w, entered);
    compositeView(w, viewAdd(w, flat), box, opacity, mask, how);
}

// Adds a pass of steps into `surface`, after the pass that draws `read`, the surface that they read.
void stepsAdd(Walk& w, uint32_t surface, const PrDrawPlanStep* steps, uint32_t count, uint32_t read) {
    DrawPlanStorage& p = w.storage;
    const PrDrawPlanPass pass{
        .surface = surface,
        .step = p.steps.count,
        .stepCount = count,
        .firstRead = p.reads.count,
        .readCount = 1,
        .kind = PrDrawPassKind_Step,
    };
    p.steps.append(steps, count);
    p.reads.push(read);
    p.streamOrder.push(kDrawStreamSteps | p.streamSteps.count);
    p.streamSteps.push(pass);
}

// Returns the format of the surface that the walk draws into.
PrDrawSurfaceFormat passFormat(const Walk& w) {
    return w.storage.surfaces.data[w.storage.streamSurfaces.data[w.stream.pass]].format;
}

// Draws a layer's mask into a surface of its own over `box` of the pass's pixels, and returns the view whose alpha is
// the mask's value at each pixel. The mask's brush fills the area of the layer's result, or the box, and renders only
// what the box shows. An alpha mask's value is its surface's alpha. Steps compute any other into a Coverage8 surface:
// the luminance of the premultiplied color, of the straight color in linear light times alpha for a mask in
// sRGB-linear, and one minus the value for an inverted mask.
uint32_t maskView(Walk& w, const PrDrawLayer& layer, PrIRect box) {
    const PrDrawMask mask = drawMaskWithin(layer.mask, w.space.affine, box);
    const PrDrawSurfaceFormat format = passFormat(w);
    const uint32_t surface = surfaceAdd(w, box, format, PrDrawSurfaceCause_Mask);
    const Entered entered = enterSurface(w, surface, w.space);
    PrRect area{};
    PrAffine2 fromPixels{};
    if (!prDrawLayerResultArea(&layer, &area) && prAffine2Invert(w.space.affine, &fromPixels))
        area = prAffine2MapRect(fromPixels, prRectFromIRect(box));
    PrAffine2 fromSurface{};
    DrawStreamInk ink{};
    if (!prRectIsEmpty(area) && drawBrushFromTarget(&mask.brush, w.space.affine, w.target, area, &fromSurface) &&
            brushInk(w, mask.brush, PrColor{1, 1, 1, mask.brush.opacity}, fromSurface, &ink))
        fillRect(w, area, w.space.affine, ink, false);
    leaveSurface(w, entered);
    const uint32_t view = viewAdd(w, surface);
    const bool luminance = mask.mode != PrDrawMaskMode_Alpha;
    if (!luminance && !mask.invert)
        return view;
    PrDrawPlanStep steps[3]{};
    uint32_t count = 0;
    uint32_t value = view + 1;
    auto add = [&](PrDrawStepOp op) -> PrDrawPlanStep& {
        steps[count] = PrDrawPlanStep{.box = box, .op = op};
        return steps[count++];
    };
    auto matrix = [&](PrDrawPlanStep& step, const float (&alpha)[5]) {
        float m[20]{};
        prMemCopy(m + 15, alpha, sizeof(alpha));
        step.data = w.storage.stepData.count;
        step.dataCount = 20;
        w.storage.stepData.append(m, 20);
    };
    if (luminance) {
        // The luminance of the straight color, in linear light for a mask in sRGB-linear, as alpha, times the mask's
        // alpha, or one minus that.
        if (mask.space == PrColorSpace_SrgbLinear) {
            PrDrawPlanStep& convert = add(PrDrawStepOp_Convert);
            convert.inputs[0] = value;
            convert.values[0] = 1;
            value = uint32_t(kPrDrawStepInputEarlier) + count - 1;
        }
        PrDrawPlanStep& toAlpha = add(PrDrawStepOp_ColorMatrix);
        toAlpha.inputs[0] = value;
        matrix(toAlpha, {kPrColorLuminanceRed, kPrColorLuminanceGreen, kPrColorLuminanceBlue, 0, 0});
        PrDrawPlanStep& times = add(PrDrawStepOp_Arithmetic);
        times.inputs[0] = uint32_t(kPrDrawStepInputEarlier) + count - 2;
        times.inputs[1] = view + 1;
        times.values[0] = mask.invert ? -1.0f : 1.0f;
        times.values[3] = mask.invert ? 1.0f : 0.0f;
    } else {
        PrDrawPlanStep& inverse = add(PrDrawStepOp_ColorMatrix);
        inverse.inputs[0] = value;
        matrix(inverse, {0, 0, 0, -1, 1});
    }
    const uint32_t coverage = surfaceAdd(w, box, PrDrawSurfaceFormat_Coverage8, PrDrawSurfaceCause_Mask);
    stepsAdd(w, coverage, steps, count, surface);
    return viewAdd(w, coverage);
}

// A layer's contents as the plan draws them (drawRetain): the key of their Kept surface, or zero for contents that draw
// for the plan alone, the translation by whole pixels that moves the surface, relative to which it lies, how the plan
// draws them, and where the Kept surface that the plan reads lies.
struct Retained {
    uint64_t key;
    PrIVec2 origin;
    DrawRetain how;
    DrawKeptPlace place;
};

// Returns how the plan draws the contents of the layer `item` in the walk's space, of which it needs the pixels `need`.
// They are retained unless what they draw depends on more than the list and the play's values: slots inside; a paint, a
// mask or a clip in the target's pixels, which stay where they are as the surface moves; or, unless the layer isolates
// them, a backdrop or a blend inside, which reads what lies beneath it. Nor are they where the layer reads what lies
// beneath it, knocks out, or lies in a space of its own. Contents with keyed scopes inside are retained under the
// values that the play gives those scopes, and no others. A Kept surface that the walk draws already is read where it
// holds what the contents need.
Retained retainedOf(Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect need) {
    Retained out{.how = DrawRetain_Transient};
    const PrDrawListFlags inside = insideOf(item);
    PrDrawListFlags depends = PrDrawListFlag_Slots | PrDrawListFlag_Pinned;
    if (!layer.isolated && !prDrawLayerIsBackdropRoot(&layer))
        depends |= PrDrawListFlag_ReadsBackdrop | PrDrawListFlag_ReadsDestination | PrDrawListFlag_Adds;
    const PrDAffine2& a = w.space.daffine;
    const PrDAffine2& snap = w.space.snap;
    const double ox = prF64Floor(a.e);
    const double oy = prF64Floor(a.f);
    if (w.list == nullptr || w.ownSpaces != 0 || readsUnder(layer) || layer.knockout || (inside & depends) != 0 ||
            !(prF64Abs(ox) < 1 << 22 && prF64Abs(oy) < 1 << 22))
        return out;
    const bool valued = (inside & PrDrawListFlag_Keyed) != 0;
    PR_NO_PADDING_BEGIN
    struct {
        uint64_t list;
        uint64_t offset;
        uint64_t values;
        double linear[4];
        double fraction[2];
        double snap[6];
        uint64_t format;
    } key{
        .list = prDrawListId(w.list), .offset =
            uint64_t(reinterpret_cast<const uint8_t*>(item.record) - reinterpret_cast<const uint8_t*>(w.list)),
            .values = valued ? drawPlayedValues(keyedOf(w), w.list, item) : 0, .linear = {a.a, a.b, a.c, a.d},
            .fraction = {a.e - ox, a.f - oy}, .snap = {snap.a, snap.b, snap.c, snap.d, snap.e - ox, snap.f - oy},
            .format = uint64_t(w.format) << 1 | (w.rounds ? 1u : 0u),
    };
    PR_NO_PADDING_END
    out.origin = PrIVec2{int32_t(ox), int32_t(oy)};
    const uint64_t hash = prHashBytes(&key, sizeof(key), 0x5e7a);
    const PrIRect needed = prIRectOffset(need, PrIVec2{-out.origin.x, -out.origin.y});
    for (const DrawKeptDrawn& drawn : w.planner.keptDrawn) {
        if (drawn.key != hash)
            continue;
        if (prIRectContains(drawn.place.covered, needed)) {
            out.key = hash;
            out.how = DrawRetain_Read;
            out.place = drawn.place;
        }
        return out;
    }
    bool unsettled = false;
    out.how = drawRetain(w.planner, w.storage, w.kept, hash, valued, needed, &out.place, &unsettled);
    w.unsettled = w.unsettled || unsettled;
    if ((w.planner.reference & (PrDrawPlanReferenceFlag_Replan | PrDrawPlanReferenceFlag_Redraw)) == 0)
        out.key = hash;
    return out;
}

// Returns the pixels that contents of a layer that a move draws again cover, for a layer whose visible pixels are
// `visible`: what shows and half as far again on each side, of what the result covers, so that a scroll that moves the
// layer by whole pixels reads them until what shows leaves that, or a quarter or an eighth as far for contents that
// would otherwise cover more than half of what a frame keeps, or more than a surface holds. Returns an empty box for
// contents that cover too much even so, which a move draws again as they need, and for contents that a backdrop in them
// reads, which would read past what shows otherwise.
PrIRect aroundShown(const Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect visible) {
    PrRect whole{};
    if ((insideOf(item) & PrDrawListFlag_ReadsBackdrop) != 0 || !prDrawLayerResultArea(&layer, &whole))
        return PrIRect{};
    const PrAffine2& affine = w.space.affine;
    const PrRect device = prAffine2MapRect(affine, whole);
    if (!prRectIsFinite(device))
        return PrIRect{};
    const PrIRect area = prIRectRoundOut(device);
    const int32_t reach = layer.filter != nullptr ? drawFilterReach(layer.filter, affine) : 0;
    const uint32_t side = w.planner.capabilities.maxSurfaceSide;
    for (int32_t part = 2; part <= 8; part *= 2) {
        const int32_t across = int32_t(prIRectWidth(visible)) / part;
        const int32_t down = int32_t(prIRectHeight(visible)) / part;
        const PrIRect grown{visible.left - across, visible.top - down, visible.right + across, visible.bottom + down};
        const PrIRect around = prIRectIntersect(area, prIRectOutset(grown, reach));
        if (uint32_t(prIRectWidth(around)) <= side && uint32_t(prIRectHeight(around)) <= side &&
                prIRectArea(around) <= w.planner.surfaceBudget / 2)
            return around;
    }
    return PrIRect{};
}

// Returns the box of the pixels that retained contents that the plan draws cover: those around what shows (aroundShown)
// of contents that a move left without what they need, and otherwise `box`.
PrIRect retainedBox(const Walk& w, PrDrawItem item, const PrDrawLayer& layer, const Retained& kept, PrIRect box,
        PrIRect visible) {
    if (kept.how != DrawRetain_Draw || prIRectIsEmpty(kept.place.covered))
        return box;
    const PrIRect around = aroundShown(w, item, layer, visible);
    return prIRectIsEmpty(around) ? box : around;
}

// Adds the frame's Kept surface of retained contents that the plan reads, and returns it.
uint32_t keptRead(Walk& w, const PrDrawLayer& layer, const Retained& kept) {
    const uint32_t surface = surfaceAdd(w, prIRectOffset(kept.place.box, kept.origin), kept.place.format,
        layerCause(layer));
    PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
    made.kind = PrDrawSurfaceKind_Kept;
    made.key = kept.key;
    made.flags &= ~PrDrawSurfaceFlag_Drawn;
    return surface;
}

// Makes `surface`, which holds retained contents that the walk draws over `box`, of which it holds `held`, the frame's
// Kept surface of them, `filtered` if it holds the layer's filter's result, which shows the textures that the plan's
// uses from `from` on show. Contents that show a texture that animates are drawn for the plan alone, which the frame
// does not keep.
void keptDraw(Walk& w, uint32_t surface, const Retained& kept, PrIRect box, PrIRect held, bool filtered, DrawUsesMark from) {
    if (drawUsesAnimate(w.storage, from))
        return;
    PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
    made.kind = PrDrawSurfaceKind_Kept;
    made.key = kept.key;
    const PrIVec2 back{-kept.origin.x, -kept.origin.y};
    w.planner.keptDrawn.push(DrawKeptDrawn{
        .key = kept.key,
        .texels = uint64_t(prIRectArea(held)),
        .first = from.use,
        .end = w.storage.uses.count,
        .animating = from.animating,
        .place = DrawKeptPlace{
            .box = prIRectOffset(held, back),
            .covered = prIRectOffset(box, back),
            .format = made.format,
            .filtered = filtered,
        },
    });
}

// Draws a layer's contents into a surface of its own over `box`, a pass of the stream, and composites the surface's
// view, times the layer's opacity, through the clips in force. Retained contents (retainedOf) are read from the frame's
// Kept surface of them, or drawn into it.
void drawSurface(Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect box) {
    const Retained kept = retainedOf(w, item, layer, box);
    if (kept.how == DrawRetain_Read) {
        const uint32_t surface = keptRead(w, layer, kept);
        const uint32_t mask = layer.mask != nullptr ? maskView(w, layer, box) : kArrayMissing;
        const PrIRect into = prIRectIntersect(w.storage.surfaces.data[surface].box, box);
        compositeView(w, viewAdd(w, surface), into, layer.opacity, mask, blendOf(layer));
        return;
    }
    const PrIRect placed = retainedBox(w, item, layer, kept, box, box);
    const DrawUsesMark from = drawUsesMark(w.storage);
    const uint32_t surface = surfaceAdd(w, placed, PrDrawSurfaceFormat_Target, layerCause(layer));
    const uint32_t parent = w.targets.count;
    const Entered entered = enterSurface(w, surface, w.space);
    w.knockout = layer.knockout;
    // A layer that is not a backdrop root lies over the surface drawn into, in its pixels.
    if (!prDrawLayerIsBackdropRoot(&layer)) {
        w.targets.last().over = parent;
        w.targets.last().toOver = prMatrix3FromAffine2(prAffine2Identity());
    }
    walkItems(w, prDrawItemChildren(item));
    // A surface of the layer's pixels holds nothing past what its contents drew, which is often much less than the
    // layer's bounds: it shrinks to that, and its composite with it.
    const PrIRect held = shrunk(w, surface, placed, leaveSurface(w, entered));
    if (kept.key != 0)
        drawRetainDrawn(w.planner, w.storage, kept.key, from);
    if (kept.how == DrawRetain_Draw)
        keptDraw(w, surface, kept, placed, held, false, from);
    const uint32_t mask = layer.mask != nullptr ? maskView(w, layer, box) : kArrayMissing;
    compositeView(w, viewAdd(w, surface), prIRectIntersect(held, box), layer.opacity, mask, blendOf(layer));
}

// The walk as a filter's steps' host: their passes join the plan's order of passes, and a node's brush fills its
// surface in a pass of the stream.
DrawStepsHost stepsHost(Walk& w) {
    auto pass = [](void* context, const PrDrawPlanPass& pass, const uint32_t* reads, uint32_t readCount) {
        DrawPlanStorage& p = static_cast<Walk*>(context)->storage;
        PrDrawPlanPass added = pass;
        added.firstRead = p.reads.count;
        added.readCount = readCount;
        p.reads.append(reads, readCount);
        p.streamOrder.push(kDrawStreamSteps | p.streamSteps.count);
        p.streamSteps.push(added);
    };
    auto fill = [](void* context, uint32_t surface, PrAffine2 toPixels, const PrDrawBrush& brush, PrRect area) {
        Walk& w = *static_cast<Walk*>(context);
        const Entered entered = enterSurface(w, surface, drawSpaceFromDAffine2(prDAffine2FromAffine2(toPixels)));
        PrAffine2 fromSurface{};
        DrawStreamInk ink{};
        if (drawBrushFromTarget(&brush, toPixels, w.target, area, &fromSurface) &&
                brushInk(w, brush, PrColor{1, 1, 1, brush.opacity}, fromSurface, &ink))
            fillRect(w, area, toPixels, ink, false);
        leaveSurface(w, entered);
    };
    return DrawStepsHost{.planner = &w.planner, .storage = &w.storage, .context = &w, .passFn = pass, .fillFn = fill};
}

// What an image paint samples, in the pass: its source, of which `tile` of brush space shows one copy, repeated along
// each axis as `x` and `y` say, each copy filtered on its own if `clamped`, how it samples and limits it, and for a
// list, the pass's pixels that a unit of the tile covers, at which the list renders.
struct ImagePaint {
    PrDrawSource source;
    PrRect tile;
    PrDrawExtend x;
    PrDrawExtend y;
    bool clamped;
    PrDrawSampling sampling;
    float limit;
    float scale;
};

// Adds a surface of the pass's format, `extent` texels with every level if `mipmapped`, whose texture is exactly its
// texels, that `drawn` draws into with the walk's space its texels': the frame's Kept surface of `key`, which later
// plans read while the textures that it shows hold what they held, but for a plan that redraws all. Returns it.
template <typename F>
uint32_t sourceSurface(Walk& w, PrUVec2 extent, bool mipmapped, uint64_t key, PrDAffine2 toTexels, F&& drawn) {
    const PrIRect box{0, 0, int32_t(extent.x), int32_t(extent.y)};
    const PrDrawSurfaceFormat format = w.storage.surfaces.data[w.storage.streamSurfaces.data[w.stream.pass]].format;
    // The source's texels lie in a space of their own.
    const uint32_t surface = surfaceAdd(w, box, format, PrDrawSurfaceCause_Source);
    w.storage.surfaces.data[surface].flags |=
        PrDrawSurfaceFlags(PrDrawSurfaceFlag_Exact | (mipmapped ? PrDrawSurfaceFlag_Mipmapped : 0));
    const bool keeps = (w.planner.reference & PrDrawPlanReferenceFlag_Redraw) == 0;
    const uint64_t texels = uint64_t(extent.x) * extent.y;
    const uint32_t kept = keeps ? keptSurface(w, surface, key, mipmapped ? texels * 4 / 3 : texels) : 0;
    if (kept == kArrayMissing)
        return surface;
    const Entered entered = enterSurface(w, surface, drawSpaceFromDAffine2(toTexels));
    drawn();
    leaveSurface(w, entered);
    if (keeps)
        keptEnd(w, surface, kept);
    return surface;
}

// Writes the Image paint of `paint`, whose copy `surface` holds, a surface of sourceSurface, to `out`, as imageInk
// does: through a step that limits its colors where they may pass the paint's limit. The paint samples the surface's
// view through the pass's slot of it.
void viewInk(Walk& w, const ImagePaint& paint, uint32_t surface, PrAffine2 fromSurface, PrColor16 color, DrawStreamInk* out) {
    const PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
    const PrIRect box = made.box;
    const PrDrawSurfaceFormat format = made.format;
    uint32_t view = viewAdd(w, surface);
    if (paint.limit > 0 && (paint.limit < 1 || format != PrDrawSurfaceFormat_Color8)) {
        const uint32_t limited = surfaceAdd(w, box, format, PrDrawSurfaceCause_Source);
        w.storage.surfaces.data[limited].flags |= made.flags & (PrDrawSurfaceFlag_Exact | PrDrawSurfaceFlag_Mipmapped);
        PrDrawPlanStep step{.box = box, .inputs = {view + 1}, .op = PrDrawStepOp_Limit};
        step.values[0] = paint.limit;
        stepsAdd(w, limited, &step, 1, surface);
        view = viewAdd(w, limited);
    }
    // The view's texels, rendered at the scale that the paint samples them at.
    uint32_t key = 0;
    const uint32_t slot = slotOf(w, view, true, &key);
    const PrDrawSampling kind = PrDrawSampling(paint.sampling & PrDrawSamplingFlag_Kind);
    const PrDrawStreamSampleRecord record = drawStreamSample(
        drawStreamTileMap(fromSurface, paint.tile, PrVec2{float(prIRectWidth(box)), float(prIRectHeight(box))}),
        slot | kPrDrawStreamImageView, paint.x, paint.y, paint.clamped, kind);
    *out = DrawStreamInk{
        .color = color,
        .paint = PrDrawStreamPaintForm_Image,
        .at = drawStreamRecord(w.stream, &record, sizeof(record)),
        .texture = key,
        .sampler = record.sampler + 1,
    };
    ++w.stats.plan.draws;
}

// Writes the Image paint of a list source to `out` (viewInk): it renders the source's rect of the list into a surface
// of its own (sourceSurface) at the paint's scale, whose texture is exactly its texels, so that the paint's sampler
// extends them. Returns false if it paints nothing.
bool listInk(Walk& w, const ImagePaint& paint, PrAffine2 fromSurface, PrColor16 color, DrawStreamInk* out) {
    const PrRect& area = paint.source.rect;
    const PrVec2 tileExtent{prRectWidth(paint.tile), prRectHeight(paint.tile)};
    const PrUVec2 extent = drawLayerExtent(tileExtent, PrVec2{paint.scale, paint.scale},
        w.planner.capabilities.maxSurfaceSide);
    if (extent.x == 0 || prRectIsEmpty(area))
        return false;
    const bool mipmapped = PrDrawSampling(paint.sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Mipmap;
    const PrDrawSurfaceFormat format = w.storage.surfaces.data[w.storage.streamSurfaces.data[w.stream.pass]].format;
    const double sx = double(extent.x) / double(prRectWidth(area));
    const double sy = double(extent.y) / double(prRectHeight(area));
    const PrDAffine2 toTexels{sx, 0, 0, sy, -double(area.left) * sx, -double(area.top) * sy};
    const uint64_t key = drawSourceKey(paint.source.list, area, extent, format, mipmapped);
    const uint32_t surface = sourceSurface(w, extent, mipmapped, key, toTexels,
        [&] { walkList(w, paint.source.list, PrDVec2{0, 0}); });
    viewInk(w, paint, surface, fromSurface, color, out);
    return true;
}

// Writes the Image paint of a source, whose brush space `fromSurface` maps the pass's pixels to, in `color`,
// premultiplied, to `out`. A texture's record maps the pixels to the points of its tile from (0, 0) to (1, 1), which
// its image holds. Returns false if it paints nothing: the texture holds nothing yet.
bool imageInk(Walk& w, const ImagePaint& paint, PrAffine2 fromSurface, PrColor16 color, DrawStreamInk* out) {
    const PrRect& tile = paint.tile;
    const PrVec2 tileExtent{prRectWidth(tile), prRectHeight(tile)};
    if (!(tileExtent.x > 0 && tileExtent.y > 0))
        return false;
    if (paint.source.kind == PrDrawSourceKind_List)
        return listInk(w, paint, fromSurface, color, out);
    if (paint.source.kind != PrDrawSourceKind_Texture)
        return false;
    if (prRectIsEmpty(paint.source.rect))
        return false;
    // The paint draws whatever the texture holds when the plan is prepared (resolveImages), which a layer that keeps
    // its pixels depends on.
    drawTextureRead(w.storage, paint.source.texture);
    const PrDrawSampling kind = PrDrawSampling(paint.sampling & PrDrawSamplingFlag_Kind);
    auto wraps = [](PrDrawExtend mode) { return mode == PrDrawExtend_Repeat || mode == PrDrawExtend_Reflect; };
    const bool whole = wraps(paint.x) || wraps(paint.y);
    const bool oversample = (paint.sampling & PrDrawSamplingFlag_Oversample) != 0;
    const PrDrawStreamImage image{
        .texture = paint.source.texture,
        .rect = paint.source.rect,
        .orientation = paint.source.orientation,
        .limit = paint.limit,
        .sampling = kind,
        .flags = PrDrawStreamImageFlags((whole ? PrDrawStreamImageFlag_Whole : 0) |
            (oversample ? PrDrawStreamImageFlag_Oversample : 0)),
    };
    const PrDrawStreamSampleRecord record = drawStreamSample(drawStreamTileMap(fromSurface, tile, PrVec2{1, 1}), 0, paint.x,
        paint.y, paint.clamped, kind);
    // A paint that pads its rect, upright and from one level, keeps its taps within the rect by holding the point at
    // the edge texels where a filter would read past them, so that the rect is sampled wherever its texture holds it.
    const bool upright = record.dx[1] == 0 && record.dy[0] == 0 && record.dx[0] != 0 && record.dy[1] != 0;
    if (!whole && !oversample && kind != PrDrawSampling_Mipmap && upright)
        *out = drawStreamImageWithin(w.stream, record, image, color);
    else
        *out = drawStreamImage(w.stream, record, image, color);
    return true;
}

// Returns a straight color, premultiplied and faded by the layers around the walk, as a paint's color multiplies what
// it samples.
PrColor16 fadedOf(const Walk& w, PrColor color) {
    const float a = prF32Clamp(color.a, 0, 1);
    float c[4] = {color.r * a, color.g * a, color.b * a, a};
    const float o = w.opacity;
    // A faded layer renders what its surface would, which an 8-bit surface holds clipped to [0, 1] before the layer's
    // opacity applies.
    for (float& channel : c)
        channel = (o < 1 && w.rounds ? prF32Clamp(channel, 0, 1) : channel) * o;
    return prColor16FromColor(PrColor{c[0], c[1], c[2], c[3]});
}

// Cuts the clips in force to what an image paint covers along an axis that does not extend (PrDrawExtend_None): its
// tile along it, of brush space, which `toSurface` maps to the pass's pixels. The caller restores the clips.
void clipToTile(Walk& w, const ImagePaint& paint, PrAffine2 toSurface) {
    const bool noneX = paint.x == PrDrawExtend_None;
    const bool noneY = paint.y == PrDrawExtend_None;
    if (!noneX && !noneY)
        return;
    // The tile, and along an axis that extends, all that shows of brush space.
    PrAffine2 fromSurface{};
    if (!prAffine2Invert(toSurface, &fromSurface)) {
        w.clip.box = PrIRect{};
        return;
    }
    const PrRect shown = prAffine2MapRect(fromSurface, prRectFromIRect(prIRectOutset(w.clip.box, 1)));
    const PrRect region{
        noneX ? paint.tile.left : shown.left,
        noneY ? paint.tile.top : shown.top,
        noneX ? paint.tile.right : shown.right,
        noneY ? paint.tile.bottom : shown.bottom,
    };
    const DrawSpace space = w.space;
    w.space = drawSpaceFromDAffine2(prDAffine2FromAffine2(toSurface));
    pushClip(w, PrDrawClip{.geometry = prDrawGeometryRect(region)});
    w.space = space;
}

// Writes the ink of an image brush whose tiles repeat with a gap, `spacing`, along an axis, as brushInk does: it
// renders one period, the tile and the transparent gap after it, into a surface of its own (sourceSurface), which the
// ink repeats with no gap, as any repeated source.
bool spacedInk(Walk& w, const PrDrawBrush& brush, PrVec2 spacing, PrColor color, PrAffine2 fromSurface,
        PrAffine2 toSurface, DrawStreamInk* out) {
    const PrDrawImageFill& fill = brush.image;
    const PrRect& tile = fill.tiles.tile;
    const PrVec2 period{prRectWidth(tile) + spacing.x, prRectHeight(tile) + spacing.y};
    const float scale = prAffine2MaxScale(toSurface);
    const PrUVec2 extent = drawLayerExtent(period, PrVec2{scale, scale}, w.planner.capabilities.maxSurfaceSide);
    const PrColor16 faded = fadedOf(w, color);
    if (!prF32IsFinite(period.x) || !prF32IsFinite(period.y) || extent.x == 0 || !(prColorFromColor16(faded).a > 0))
        return false;
    const bool mipmapped = PrDrawSampling(fill.sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Mipmap;
    const PrDrawSurfaceFormat format = w.storage.surfaces.data[w.storage.streamSurfaces.data[w.stream.pass]].format;
    const double sx = double(extent.x) / double(period.x);
    const double sy = double(extent.y) / double(period.y);
    const PrDAffine2 toTexels{sx, 0, 0, sy, -double(tile.left) * sx, -double(tile.top) * sy};
    const uint32_t surface = sourceSurface(w, extent, mipmapped, drawSpacedKey(fill, period, extent, format), toTexels, [&] {
            // The tile once, which nothing extends past.
        PrDrawBrush once = brush;
        once.image.tiles.x = PrDrawExtend_None;
        once.image.tiles.y = PrDrawExtend_None;
        once.image.tiles.spacing = PrVec2{0, 0};
        once.image.tiles.flags = 0;
        const PrAffine2 inPeriod = prAffine2FromDAffine2(toTexels);
        PrAffine2 fromTexels{};
        DrawStreamInk ink{};
        if (prAffine2Invert(inPeriod, &fromTexels) && brushInk(w, once, PrColor{1, 1, 1, 1}, fromTexels, &ink))
            fillRect(w, PrRect{tile.left, tile.top, tile.left + period.x, tile.top + period.y}, inPeriod, ink, false);
    });
    const ImagePaint paint{
        .tile = PrRect{tile.left, tile.top, tile.left + period.x, tile.top + period.y},
        .x = fill.tiles.x,
        .y = fill.tiles.y,
        .clamped = (fill.tiles.flags & PrDrawTileFlag_Clamped) != 0,
        .sampling = fill.sampling,
    };
    viewInk(w, paint, surface, fromSurface, faded, out);
    return true;
}

// Writes the ink of a brush, in `color` (straight alpha), whose brush space `fromSurface` maps the pass's pixels to, to
// `out`. An image brush that does not extend along an axis cuts the clips in force to its tile, which the caller
// restores. Returns false if it paints nothing, and fails the walk for a brush that the stream does not paint.
bool brushInk(Walk& w, const PrDrawBrush& brush, PrColor color, PrAffine2 fromSurface, DrawStreamInk* out) {
    if (brush.kind != PrDrawBrushKind_Image)
        return gradientInk(w, brush, color, fromSurface, out);
    const PrDrawImageFill& fill = brush.image;
    const PrDrawTiles& tiles = fill.tiles;
    PrAffine2 toSurface{};
    if (!prAffine2Invert(fromSurface, &toSurface))
        return false;
    auto repeats = [](PrDrawExtend mode) { return mode == PrDrawExtend_Repeat || mode == PrDrawExtend_Reflect; };
    const PrVec2 spacing{
        repeats(tiles.x) ? prF32Max(tiles.spacing.x, 0) : 0,
        repeats(tiles.y) ? prF32Max(tiles.spacing.y, 0) : 0,
    };
    if (spacing.x > 0 || spacing.y > 0)
        return spacedInk(w, brush, spacing, color, fromSurface, toSurface, out);
    // A list renders what the clips let through.
    const PrDrawImageFill within =
        fill.source.kind == PrDrawSourceKind_List ? drawImageFillWithin(&fill, toSurface, w.clip.box) : fill;
    const ImagePaint paint{
        .source = within.source,
        .tile = within.tiles.tile,
        .x = tiles.x,
        .y = tiles.y,
        .clamped = (tiles.flags & PrDrawTileFlag_Clamped) != 0,
        .sampling = fill.sampling,
        .limit = fill.limit,
        .scale = prAffine2MaxScale(toSurface),
    };
    const PrColor16 faded = fadedOf(w, color);
    if (!(prColorFromColor16(faded).a > 0) || !imageInk(w, paint, fromSurface, faded, out))
        return false;
    clipToTile(w, paint, toSurface);
    return true;
}

// Makes `ink`, the ink of a leaf that covers no more than `box` of the pass's pixels, composite as the item drawn does
// (Walk::blend, modeOf). A Read instance paints a color or a view alone, so any other paint that reads the destination
// draws over the box into a surface of half floats of its own first, which the leaf then paints as a view: it
// composites what the paint would, unrounded, as a blend mode such as HardMix, a step at a value that rounding moves,
// needs. Returns false if it draws nothing, or fails the walk.
bool composited(Walk& w, PrIRect box, DrawStreamInk* ink) {
    if (w.blend.plain() && !w.knockout)
        return true;
    PrDrawStreamMode mode = PrDrawStreamMode_Blend;
    uint32_t facts = 0;
    if (!modeOf(w, w.blend, &mode, &facts))
        return false;
    const bool painted = ink->paint != PrDrawStreamPaintForm_Color && ink->paint != PrDrawStreamPaintForm_View;
    if (mode == PrDrawStreamMode_Read && painted) {
        if (prIRectIsEmpty(box))
            return false;
        const uint32_t surface = surfaceAdd(w, box, PrDrawSurfaceFormat_ColorF16, PrDrawSurfaceCause_Blending);
        const Entered entered = enterSurface(w, surface, w.space);
        fillRect(w, prRectFromIRect(box), prAffine2Identity(), *ink, false);
        leaveSurface(w, entered);
        uint32_t key = 0;
        const uint32_t slot = slotOf(w, viewAdd(w, surface), false, &key);
        const PrDrawStreamViewRecord record{.slot = slot, .flags = kPrDrawStreamViewBounded};
        *ink = DrawStreamInk{
            .color = prColor16FromColor(PrColor{1, 1, 1, 1}),
            .paint = PrDrawStreamPaintForm_View,
            .at = drawStreamRecord(w.stream, &record, sizeof(record)),
            .texture = key,
            .sampler = kPrDrawStreamNearestSamplers + 1,
        };
    }
    ink->mode = mode;
    ink->facts = facts;
    return true;
}

// Returns the ink of a color alone, composited as the item drawn composites (composited), which fails the walk where it
// must.
DrawStreamInk colorInk(Walk& w, PrColor16 color) {
    DrawStreamInk ink = drawStreamInkOf(color);
    composited(w, PrIRect{}, &ink);
    return ink;
}

// Writes the ink of `brush` times `color` (straight alpha), or of the color alone without one, to `out`: a brush of
// `bounds` in the walk's space, as brushInk paints it, for an area that covers no more than `reach` in that space,
// composited as the item drawn composites (composited). The caller restores the clips, which the ink may cut.
bool paintInk(Walk& w, const PrDrawBrush* PR_NULLABLE brush, PrColor color, PrRect bounds, PrRect reach, DrawStreamInk* out) {
    if (brush == nullptr) {
        *out = colorInk(w, colorOf(w, color));
        return true;
    }
    PrAffine2 fromSurface{};
    if (!drawBrushFromTarget(brush, w.space.affine, w.target, bounds, &fromSurface))
        return false;
    return brushInk(w, *brush, color, fromSurface, out) && composited(w, boxOf(w, reach), out);
}

// Writes the ink of a painting leaf, of `bounds` in the walk's space for a brush of its bounds, which covers no more
// than `reach` in that space, to `out` (paintInk), its brush snapped as its edges are.
bool leafInk(Walk& w, PrDrawItem item, PrRect bounds, PrRect reach, DrawStreamInk* out) {
    const PrColor color = prColorFromColor16(prDrawItemColor(item));
    const PrDrawBrush* brush = prDrawItemBrush(item);
    const PrDrawEdges edges = prDrawItemEdges(item);
    if (brush == nullptr || edges != PrDrawEdges_Snapped)
        return paintInk(w, brush, color, bounds, reach, out);
    const PrDrawBrush snapped = drawSpaceSnapBrush(&w.space, brush, edges);
    return paintInk(w, &snapped, color, bounds, reach, out);
}

void drawShapeLeaf(Walk& w, PrDrawItem item);

// Draws a shape within the clips in force, which its ink may cut (leafInk).
void drawShape(Walk& w, PrDrawItem item) {
    const DrawStreamClip outer = w.clip;
    drawShapeLeaf(w, item);
    w.clip = outer;
}

// The most copies of a nine-slice's parts that drawNineSlice draws apart, past which its parts that leave gaps between
// copies stretch over their places instead, which bounds its draws.
constexpr uint32_t kNineSliceMaxCopies = 1024;

// A span of a nine-slice's part along an axis that one draw covers (copiesOf): from `lo` to `hi` of brush space, whose
// texels span `tile`, extended as `extend` says; a side that faces a gap between copies covers its pixels in part
// (`exactLo`, `exactHi`), and any other meets the next part's.
struct SliceSpan {
    float lo;
    float hi;
    float tileLo;
    float tileHi;
    PrDrawExtend extend;
    bool exactLo;
    bool exactHi;
};

// Returns the number of spans that a part of a nine-slice from `lo` to `hi` along an axis covers, whose copies `tiles`
// places if `middle`: one copy each, where they leave gaps, and otherwise the part whole, its texels stretched over it
// or repeated. Writes them to `out` if it is nonnull.
uint32_t copiesOf(float lo, float hi, const DrawSliceTiles& tiles, bool middle, bool apart, SliceSpan* PR_NULLABLE out) {
    if (!middle || tiles.period == 0 || (!apart && tiles.period > tiles.copy)) {
        if (out != nullptr)
            *out = SliceSpan{.lo = lo, .hi = hi, .tileLo = lo, .tileHi = hi, .extend = PrDrawExtend_Pad};
        return 1;
    }
    if (!(tiles.copy > 0))
        return 0;
    if (tiles.period <= tiles.copy) {
        if (out != nullptr)
            *out = SliceSpan{
                .lo = lo,
                .hi = hi,
                .tileLo = tiles.start,
                .tileHi = tiles.start + tiles.copy,
                .extend = PrDrawExtend_Repeat,
            };
        return 1;
    }
    const float first = prF32Floor((lo - tiles.start) / tiles.period);
    const float last = prF32Ceil((hi - tiles.start) / tiles.period);
    if (!(last - first < float(kNineSliceMaxCopies)))
        return kNineSliceMaxCopies;
    uint32_t count = 0;
    for (float k = first; k <= last; ++k) {
        const float at = tiles.start + k * tiles.period;
        const float from = prF32Max(at, lo);
        const float to = prF32Min(at + tiles.copy, hi);
        if (!(from < to))
            continue;
        if (out != nullptr)
            out[count] = SliceSpan{
                .lo = from,
                .hi = to,
                .tileLo = at,
                .tileHi = at + tiles.copy,
                .extend = PrDrawExtend_Pad,
                .exactLo = from == at,
                .exactHi = to == at + tiles.copy,
            };
        ++count;
    }
    return count;
}

// Returns the pixel edge where a part of a nine-slice that starts at `at` along an axis, which `scale` and `offset` map
// to pixels, takes over from the part before it: the first pixel whose center it holds.
int32_t partEdge(float at, float scale, float offset) {
    return int32_t(prF32Ceil(at * scale + offset - 0.5f));
}

// Draws a nine-slice (DrawNineSliceMap), times the item's color, as draws of each part (copiesOf): an image brush of
// the part's source over its place, stretched, or repeated as the tiles of its row or column say, each copy within its
// texels (PrDrawTileFlag_Clamped). In an upright space the parts part the pixels, each taking those whose centers it
// holds, and the destination's edges, and copies' edges that face gaps, cover their pixels in part; in any other, each
// draw covers its own quad.
void drawNineSlice(Walk& w, PrDrawItem item) {
    const PrDrawImageDraw& image = *prDrawItemImage(item);
    const PrRect& d = image.destination;
    DrawNineSliceMap map{};
    PrAffine2 fromSurface{};
    if (!drawNineSliceMap(image.slices, image.source.rect, d, &map) || !prAffine2Invert(w.space.affine, &fromSurface))
        return;
    const PrAffine2& m = w.space.affine;
    const bool upright = m.b == 0 && m.c == 0 && m.a > 0 && m.d > 0;
    const bool aliased = prDrawItemEdges(item) == PrDrawEdges_Aliased;
    PrRect device = prAffine2MapRect(m, d);
    if (aliased)
        device = prRectFromIRect(prIRectRound(device));
    // Copies with gaps between them draw apart, unless there are too many.
    uint64_t copies = 0;
    for (uint32_t i = 0; i < 9; ++i) {
        const uint32_t row = i / 3;
        const uint32_t column = i % 3;
        copies += uint64_t(copiesOf(map.destinationX[column], map.destinationX[column + 1], map.tilesX[row], column == 1,
            true, nullptr)) *
            copiesOf(map.destinationY[row], map.destinationY[row + 1], map.tilesY[column], row == 1, true, nullptr);
    }
    const bool apart = copies <= kNineSliceMaxCopies;
    // A list's source may hold nine-slices of its own, which its walk draws while these copies are in use.
    RawArray<SliceSpan> xs;
    RawArray<SliceSpan> ys;
    const PrColor color = prColorFromColor16(prDrawItemColor(item));
    const DrawStreamClip outer = w.clip;
    for (uint32_t row = 0; row < 3; ++row) {
        for (uint32_t column = 0; column < 3; ++column) {
            if (row == 1 && column == 1 && !image.slices->center)
                continue;
            const PrRect place{
                map.destinationX[column], map.destinationY[row], map.destinationX[column + 1],
                map.destinationY[row + 1],
            };
            PrDrawSource source = image.source;
            source.rect = PrRect{map.sourceX[column], map.sourceY[row], map.sourceX[column + 1], map.sourceY[row + 1]};
            if (prRectIsEmpty(place) || prRectIsEmpty(source.rect))
                continue;
            xs.resize(copiesOf(place.left, place.right, map.tilesX[row], column == 1, apart, nullptr));
            ys.resize(copiesOf(place.top, place.bottom, map.tilesY[column], row == 1, apart, nullptr));
            copiesOf(place.left, place.right, map.tilesX[row], column == 1, apart, xs.data);
            copiesOf(place.top, place.bottom, map.tilesY[column], row == 1, apart, ys.data);
            for (const SliceSpan& y : ys.span()) {
                for (const SliceSpan& x : xs.span()) {
                    const PrDrawBrush brush{
                        .kind = PrDrawBrushKind_Image,
                        .image = PrDrawImageFill{
                            .source = source,
                            .tiles = PrDrawTiles{
                                .tile = PrRect{x.tileLo, y.tileLo, x.tileHi, y.tileHi},
                                .x = x.extend,
                                .y = y.extend,
                                .flags = PrDrawTileFlag_Clamped,
                            },
                            .sampling = image.sampling,
                        },
                    };
                    const PrRect cell{x.lo, y.lo, x.hi, y.hi};
                    DrawStreamInk ink{};
                    if (brushInk(w, brush, color, fromSurface, &ink) && composited(w, boxOf(w, cell), &ink)) {
                        if (upright) {
                            // A side that faces a gap or the destination's edge covers its pixels in part.
                            PrRect rect = device;
                            if (x.exactLo)
                                rect.left = m.a * x.lo + m.e;
                            if (x.exactHi)
                                rect.right = m.a * x.hi + m.e;
                            if (y.exactLo)
                                rect.top = m.d * y.lo + m.f;
                            if (y.exactHi)
                                rect.bottom = m.d * y.hi + m.f;
                            const bool outerLeft = x.exactLo || (column == 0 && x.lo == place.left);
                            const bool outerTop = y.exactLo || (row == 0 && y.lo == place.top);
                            const bool outerRight = x.exactHi || (column == 2 && x.hi == place.right);
                            const bool outerBottom = y.exactHi || (row == 2 && y.hi == place.bottom);
                            const PrIRect box{
                                outerLeft ? int32_t(prF32Floor(rect.left)) : partEdge(x.lo, m.a, m.e),
                                outerTop ? int32_t(prF32Floor(rect.top)) : partEdge(y.lo, m.d, m.f),
                                outerRight ? int32_t(prF32Ceil(rect.right)) : partEdge(x.hi, m.a, m.e),
                                outerBottom ? int32_t(prF32Ceil(rect.bottom)) : partEdge(y.hi, m.d, m.f),
                            };
                            const PrDrawPlanQuad quad{.rect = rect, .toSurface = prAffine2Identity()};
                            if (!prIRectIsEmpty(box))
                                draw(w, box, prRectIsOnPixels(rect) ? PrDrawCoverage_Solid : PrDrawCoverage_Rect, &quad,
                                    ink, aliased);
                        } else {
                            fillRect(w, cell, m, ink, aliased);
                        }
                    }
                    w.clip = outer;
                }
            }
        }
    }
    xs.reset();
    ys.reset();
}

// Draws an image over its destination, times the item's color: one copy of its source's rect, extended by Pad, or a
// nine-slice of it.
void drawImage(Walk& w, PrDrawItem item) {
    const PrDrawImageDraw& image = *prDrawItemImage(item);
    const PrRect& d = image.destination;
    if (prIRectIsEmpty(boxOf(w, d)) || prRectIsEmpty(image.source.rect)) {
        ++w.stats.plan.culled;
        return;
    }
    if (image.slices != nullptr) {
        drawNineSlice(w, item);
        return;
    }
    PrAffine2 fromSurface{};
    if (!prAffine2Invert(w.space.affine, &fromSurface))
        return;
    const PrColor16 color = fadedOf(w, prColorFromColor16(prDrawItemColor(item)));
    // A list renders at the scale of its destination.
    const PrRect& area = image.source.rect;
    const float most = prF32Max(prRectWidth(d) / prRectWidth(area), prRectHeight(d) / prRectHeight(area));
    const ImagePaint paint{
        .source = image.source,
        .tile = d,
        .x = PrDrawExtend_Pad,
        .y = PrDrawExtend_Pad,
        .sampling = image.sampling,
        .scale = prAffine2MaxScale(w.space.affine) * most,
    };
    DrawStreamInk ink{};
    if (!(prColorFromColor16(color).a > 0) || !imageInk(w, paint, fromSurface, color, &ink) || !composited(w, boxOf(w, d), &ink))
        return;
    fillRect(w, d, w.space.affine, ink, prDrawItemEdges(item) == PrDrawEdges_Aliased);
}

// Writes a texture's pixels from an origin of the pixels of the surface drawn into, replacing what they cover there,
// unblended and unclipped.
void drawPixels(Walk& w, PrDrawItem item) {
    const PrDrawItemPixelsDraw& pixels = *prDrawItemPixels(item);
    const PrDrawSource& source = pixels.source;
    if (source.kind != PrDrawSourceKind_Texture)
        return;
    const PrIRect box{
        pixels.origin.x, pixels.origin.y, pixels.origin.x + int32_t(prF32Round(prRectWidth(source.rect))),
        pixels.origin.y + int32_t(prF32Round(prRectHeight(source.rect))),
    };
    const PrIRect whole = w.storage.surfaces.data[w.targets.last().surface].box;
    const PrIRect written = prIRectIntersect(box, whole);
    if (prIRectIsEmpty(written)) {
        ++w.stats.plan.culled;
        return;
    }
    const ImagePaint paint{
        .source = source,
        .tile = prRectFromIRect(box),
        .x = PrDrawExtend_None,
        .y = PrDrawExtend_None,
        .sampling = PrDrawSampling_Nearest,
    };
    DrawStreamInk ink{};
    if (!imageInk(w, paint, prAffine2Identity(), prColor16FromColor(PrColor{1, 1, 1, 1}), &ink))
        return;
    ink.mode = PrDrawStreamMode_Write;
    const DrawStreamClip outer = w.clip;
    w.clip = DrawStreamClip{.rect = prRectFromIRect(whole), .box = whole};
    draw(w, written, PrDrawCoverage_Solid, nullptr, ink, false);
    w.clip = outer;
}

// Draws a decoration: the rectangles of its area, where each covers pixels of its own, and otherwise its outline.
void drawDecoration(Walk& w, PrDrawItem item) {
    const PrDrawDecoration& decoration = *prDrawItemDecoration(item);
    const PrRect bounds = drawDecorationBounds(&decoration);
    const PrAffine2& toSurface = w.space.affine;
    const PrRect reach = grownByPixels(bounds, toSurface, 1);
    if (prIRectIsEmpty(boxOf(w, reach))) {
        ++w.stats.plan.culled;
        return;
    }
    const float scale = prAffine2MaxScale(toSurface);
    const DrawStreamClip outer = w.clip;
    DrawStreamInk ink{};
    if (scale > 0 && leafInk(w, item, bounds, reach, &ink)) {
        PrRect rects[kDrawDecorationMaxRects];
        const bool paths = (w.planner.reference & PrDrawPlanReferenceFlag_Paths) != 0;
        const uint32_t count = paths ? 0 : drawDecorationRects(&decoration, rects);
        if (count != 0 && drawDecorationRectsApart(toSurface, rects, count)) {
            for (uint32_t i = 0; i < count; ++i)
                fillRect(w, rects[i], toSurface, ink, false);
        } else {
            PrPathPolyline& polyline = w.planner.polyline;
            prPathPolylineClear(&polyline);
            drawDecorationOutline(&decoration, kDrawTolerance / scale, &polyline);
            prPathPolylineTransform(&polyline, toSurface);
            fillPolyline(w, PrPathFillRule_NonZero, ink, false);
        }
    }
    w.clip = outer;
}

void drawShapeLeaf(Walk& w, PrDrawItem item) {
    const PrDrawStroke* stroke = prDrawItemStroke(item);
    const PrDrawEdges edges = prDrawItemEdges(item);
    PrDrawGeometry recorded = prDrawItemGeometry(item);
    PrDrawGeometry g = drawSpaceSnapGeometry(&w.space, &recorded, edges);
    if (g.kind == PrDrawGeometryKind_Line && stroke == nullptr)
        return;
    // A stroke narrower than a pixel draws a pixel wide.
    const PrRect reach = grownByPixels(drawShapeBounds(&g, stroke), w.space.affine, stroke != nullptr ? 1 : 0);
    if (prIRectIsEmpty(boxOf(w, reach))) {
        ++w.stats.plan.culled;
        return;
    }
    const bool aliased = edges == PrDrawEdges_Aliased;
    // The Paths reference fills every shape as a polyline: no analytic coverage, no atlas.
    const bool paths = (w.planner.reference & PrDrawPlanReferenceFlag_Paths) != 0;
    DrawStreamInk ink{};
    if (!leafInk(w, item, drawGeometryBounds(&g), reach, &ink))
        return;
    PrPathPolyline& polyline = w.planner.polyline;
    prPathPolylineClear(&polyline);
    if (stroke == nullptr) {
        PrCornerRect shape{};
        if (!paths && drawGeometryCornerRect(&g, &shape) && fillCornerRect(w, shape, ink, aliased))
            return;
        PrDrawPlanAtlasEntry entry{};
        if (g.kind == PrDrawGeometryKind_Path && !aliased && !paths &&
                drawAtlasPath(w.planner.atlas, g.path, g.rule, nullptr, w.space.affine, &entry)) {
            if (entry.extent.x != 0 && entry.extent.y != 0)
                drawAtlas(w, &entry, 1, ink);
            return;
        }
        if (g.kind == PrDrawGeometryKind_Polyline) {
            prPathPolylineAddPolyline(&polyline, g.polyline, w.space.affine);
        } else {
            const PrPath* path = g.path;
            if (g.kind != PrDrawGeometryKind_Path) {
                PrPath* scratch = scratchPath(w);
                prDrawGeometryToPath(&g, scratch);
                path = scratch;
            }
            prPathFlatten(path, w.space.affine, kDrawTolerance, PrPathFlattening_Balanced, &polyline);
        }
        fillPolyline(w, g.rule, ink, aliased);
        return;
    }
    // A stroke as drawn: a hairline drawn a pixel wide fades.
    PrDrawStroke drawn{};
    float fade = 1;
    if (!drawStrokeAsDrawn(stroke, w.space.affine, aliased, &drawn, &fade))
        return;
    if (fade < 1) {
        const PrColor c = prColorFromColor16(ink.color);
        ink.color = prColor16FromColor(PrColor{c.r * fade, c.g * fade, c.b * fade, c.a * fade});
    }
    if (!paths && (strokeLine(w, g, drawn, ink, aliased) || strokeRing(w, g, drawn, ink, aliased)))
        return;
    PrDrawPlanAtlasEntry entry{};
    if (g.kind == PrDrawGeometryKind_Path && !aliased && !paths &&
            drawAtlasPath(w.planner.atlas, g.path, g.rule, &drawn, w.space.affine, &entry)) {
        if (entry.extent.x != 0 && entry.extent.y != 0)
            drawAtlas(w, &entry, 1, ink);
        return;
    }
    if (g.kind == PrDrawGeometryKind_Path && drawn.align != PrDrawStrokeAlign_Center) {
        // An aligned stroke's outline cuts the stroke with the path's region, which the atlas lowers once for the path.
        const PrAffine2 toSurface = w.space.affine;
        const PrPathPolyline* outline = drawAtlasPathStroke(w.planner.atlas, g.path, toSurface, &drawn);
        prPathPolylineAddPolyline(&polyline, outline, prAffine2Translate(PrVec2{toSurface.e, toSurface.f}));
    } else {
        const PrPath* path = g.path;
        if (g.kind != PrDrawGeometryKind_Path) {
            PrPath* scratch = scratchPath(w);
            prDrawGeometryToPath(&g, scratch);
            path = scratch;
        }
        drawStrokeLower(path, &drawn, w.space.affine, kDrawTolerance, &polyline);
    }
    fillPolyline(w, PrPathFillRule_NonZero, ink, aliased);
}

// Draws glyph `index` of the run, of `strike`, from its outline where it lands (drawGlyphLanded): filled, or stroked by
// `stroke`, whose outline the atlas keeps from plan to plan.
void outlinedGlyph(Walk& w, const PrFontGlyphRun& run, uint32_t index, const DrawGlyphStrike& strike,
        const PrDrawStroke* PR_NULLABLE stroke, const DrawStreamInk& ink, bool aliased) {
    const PrAffine2 landed = drawGlyphLanded(strike, &run, index, w.space.affine);
    PrPathPolyline& polyline = w.planner.polyline;
    prPathPolylineClear(&polyline);
    if (stroke != nullptr) {
        const PrPathPolyline* outline = drawAtlasGlyphStroke(w.planner.atlas, strike, run.glyphs[index].id, stroke);
        if (outline->pointCount == 0)
            return;
        prPathPolylineAddPolyline(&polyline, outline, prAffine2Translate(drawGlyphOrigin(&run, index, landed)));
    } else {
        PrPath* path = scratchPath(w);
        if (!prDrawGlyphPath(&run, index, &landed, path))
            return;
        prPathFlatten(path, landed, kDrawTolerance, PrPathFlattening_Balanced, &polyline);
    }
    fillPolyline(w, PrPathFillRule_NonZero, ink, aliased);
}

// Draws a run's glyphs, filled or stroked, from the atlas where it holds them, and from their outlines otherwise: an
// aliased font's, and those of a strike that lands at no phase. Each lands where its phase puts it. The most glyphs of
// a run that draw from the color atlas at once.
constexpr uint32_t kColorRunMax = 64;

// The glyphs of a run that draw from the color atlas, in order, and the entries that they added, which their pages draw
// first.
struct ColorRun {
    PrDrawPlanAtlasEntry entries[kColorRunMax];
    uint32_t count;
    struct Added {
        const PrDrawList* list;
        PrAffine2 place;            // the glyph's ems to its page's pixels
        PrIRect box;                // on its page
        uint32_t page;
        uint32_t slot;              // the entry's in the atlas
    } added[kColorRunMax];
    uint32_t addedCount;
};

// Returns the frame's color atlas, which it creates the first time a plan asks for it.
DrawColorAtlas* colorAtlasOf(Walk& w) {
    if (w.kept.colors == nullptr)
        w.kept.colors = drawColorAtlasCreate();
    return w.kept.colors;
}

// Adds a surface of page `page` of the color atlas, the Kept surface of its key, and returns the pass's slot of a view
// of it, with its paint's key in `paintKey` (slotOf), or kArrayMissing if the frame does not hold the page. Where `run`
// added entries on it, a pass of the stream draws each into its box, cleared first, and keeps what the page held
// elsewhere.
uint32_t colorPageSlot(Walk& w, const ColorRun& run, uint32_t page, uint32_t* paintKey) {
    DrawColorAtlas* atlas = colorAtlasOf(w);
    const uint64_t key = drawColorAtlasPageKey(atlas, page);
    bool draws = false;
    for (uint32_t i = 0; i < run.addedCount && !draws; ++i)
        draws = run.added[i].page == page;
    const bool drawn = keptDrawn(w, key);
    if (!draws && !drawn && drawKeptFind(w.kept, w.storage, key) == kArrayMissing)
        return kArrayMissing;
    constexpr int32_t kSize = int32_t(kDrawColorPageSize);
    const PrIRect box{0, 0, kSize, kSize};
    // The page's texels lie in a space of their own.
    ++w.ownSpaces;
    const uint32_t surface = surfaceAdd(w, box, PrDrawSurfaceFormat_Color8, PrDrawSurfaceCause_Glyphs);
    PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
    made.kind = PrDrawSurfaceKind_Kept;
    made.key = key;
    if (!draws)
        made.flags &= ~PrDrawSurfaceFlag_Drawn;
    if (draws) {
        const uint32_t uses = w.storage.uses.count;
        const Entered entered = enterSurface(w, surface, drawSpaceFromDAffine2(prDAffine2Identity()));
        for (uint32_t i = 0; i < run.addedCount; ++i) {
            const ColorRun::Added& added = run.added[i];
            if (added.page != page)
                continue;
            drawStreamClear(w.stream, added.box);
            w.clip = DrawStreamClip{.rect = prRectFromIRect(added.box), .box = added.box};
            w.space = drawSpaceFromDAffine2(prDAffine2FromAffine2(added.place));
            walkList(w, added.list, PrDVec2{0, 0});
            ++w.stats.colorGlyphsDrawn;
        }
        leaveSurface(w, entered);
        // An entry whose list shows a texture that holds nothing yet, as an SVG glyph's image that has not arrived, is
        // drawn again by a later plan.
        bool waiting = false;
        for (uint32_t i = uses; i < w.storage.uses.count && !waiting; ++i) {
            PrTextureView view{};
            prTextureView(w.storage.uses.data[i].texture, &view);
            waiting = view.texture.id == 0;
        }
        for (uint32_t i = 0; i < run.addedCount && waiting; ++i) {
            if (run.added[i].page == page)
                drawColorAtlasForget(atlas, run.added[i].slot);
        }
        w.unsettled = w.unsettled || waiting;
        // A page keeps no textures: an entry whose texture held nothing yet is forgotten, and drawn again.
        if (!drawn)
            w.planner.keptDrawn.push(DrawKeptDrawn{.key = key, .texels = uint64_t(kSize) * uint64_t(kSize)});
    }
    --w.ownSpaces;
    return slotOf(w, viewAdd(w, surface), false, paintKey);
}

// Draws the glyphs of `run` from the color atlas, their lists times `alpha` as the item drawn composites, each a View
// instance of its page's texels, after drawing those that it added into their pages, and empties it.
void drawColorRun(Walk& w, ColorRun& run, float alpha) {
    if (run.count == 0)
        return;
    uint32_t slots[kDrawColorMaxPages];
    uint32_t keys[kDrawColorMaxPages] = {};
    for (uint32_t& slot : slots)
        slot = kArrayMissing;
    for (uint32_t i = 0; i < run.count; ++i) {
        const uint32_t page = run.entries[i].page;
        if (slots[page] == kArrayMissing)
            slots[page] = colorPageSlot(w, run, page, &keys[page]);
    }
    const PrColor16 color = colorOf(w, PrColor{1, 1, 1, alpha});
    for (uint32_t i = 0; i < run.count && prColorFromColor16(color).a > 0; ++i) {
        const PrDrawPlanAtlasEntry& e = run.entries[i];
        const uint32_t slot = slots[e.page];
        if (slot == kArrayMissing)
            continue;
        const PrIRect box = prIRectAt(e.origin, e.extent);
        const PrDrawStreamViewRecord record{
            .shift = PrIVec2{int32_t(e.texel.x) - e.origin.x, int32_t(e.texel.y) - e.origin.y},
            .slot = slot,
        };
        DrawStreamInk ink{
            .color = color,
            .paint = PrDrawStreamPaintForm_View,
            .at = drawStreamRecord(w.stream, &record, sizeof(record)),
            .texture = keys[e.page],
            .sampler = kPrDrawStreamNearestSamplers + 1,
        };
        if (composited(w, box, &ink))
            draw(w, box, PrDrawCoverage_Solid, nullptr, ink, false);
    }
    run.count = 0;
    run.addedCount = 0;
}

// Returns true if the color atlas holds glyph `index` of the run, which paints itself with `list`, in `strike`, and
// adds it to `run`, drawing the run first if it is full.
bool colorGlyph(Walk& w, const PrFontGlyphRun& glyphs, uint32_t index, const DrawGlyphStrike& strike,
        const PrDrawList* list, ColorRun& run, float alpha) {
    DrawPhase phase{};
    if (!strike.phased || (w.planner.reference & PrDrawPlanReferenceFlag_Paths) != 0 ||
            !drawPhaseOf(drawGlyphOrigin(&glyphs, index, w.space.affine), strike.wholeX, strike.wholeY, &phase))
        return false;
    if (run.count == kColorRunMax)
        drawColorRun(w, run, alpha);
    DrawColorEntry entry{};
    if (!drawColorAtlasFind(colorAtlasOf(w), list, strike.linear, phase, &entry))
        return false;
    run.entries[run.count++] = PrDrawPlanAtlasEntry{
        .texel = entry.texel,
        .extent = entry.extent,
        .origin = {phase.pixel.x + entry.origin.x, phase.pixel.y + entry.origin.y},
        .page = entry.page,
    };
    if (entry.added) {
        const PrIRect box{
            int32_t(entry.texel.x), int32_t(entry.texel.y), int32_t(entry.texel.x + entry.extent.x),
            int32_t(entry.texel.y + entry.extent.y),
        };
        run.added[run.addedCount++] = ColorRun::Added{
            list, drawColorEntryPlace(entry, strike.linear, phase), box, entry.page, entry.slot,
        };
    }
    return true;
}

// Plays the list of glyph `index` of the run, which paints itself, in `strike`, where the glyph lands
// (drawGlyphLanded), times `alpha`, as the item drawn composites: in place, or where the alpha or the item's operator
// or blend mode change how it composites, into a surface of its own that then composites as one.
void drawGlyphList(Walk& w, const PrFontGlyphRun& run, uint32_t index, const DrawGlyphStrike& strike,
        const PrDrawList* list, float alpha) {
    // The run's space moved by what the phase moves the glyph by, in the pass's pixels.
    const DrawSpace outer = w.space;
    const PrAffine2& toSurface = outer.affine;
    const PrAffine2 landed = drawGlyphLanded(strike, &run, index, toSurface);
    PrDrawTransform moved{.affine = prDAffine2FromAffine2(prDrawGlyphTransform(&run, index))};
    PrAffine2 fromTarget{};
    if ((landed.e != toSurface.e || landed.f != toSurface.f) && prAffine2Invert(strike.toTarget, &fromTarget)) {
        const PrVec2 by = prAffine2MapPoint(fromTarget, PrVec2{landed.e - toSurface.e, landed.f - toSurface.f});
        moved.affine =
            prDAffine2FromAffine2(prAffine2Concat(prDrawGlyphTransform(&run, index), prAffine2Translate(by)));
    }
    w.space = drawSpacePush(&outer, &moved);
    const PrDrawListFacts facts = prDrawListFacts(list);
    const Blend how = w.blend;
    if (!misses(w, facts) && alpha >= 1 && how.plain()) {
        walkList(w, list, PrDVec2{0, 0});
    } else if (!misses(w, facts)) {
        PrIRect box = w.clip.box;
        const PrRect device = prRectOutset(prAffine2MapRect(w.space.affine, facts.bounds), facts.reach + 1);
        if (!facts.unbounded && prRectIsFinite(device))
            box = prIRectIntersect(box, prIRectRoundOut(device));
        if (!prIRectIsEmpty(box)) {
            const uint32_t surface = surfaceAdd(w, box, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Isolation);
            const Entered entered = enterSurface(w, surface, w.space);
            walkList(w, list, PrDVec2{0, 0});
            const PrIRect held = leaveSurface(w, entered);
            compositeView(w, viewAdd(w, surface), shrunk(w, surface, box, held), alpha, kArrayMissing, how);
        }
    }
    w.blend = how;
    w.space = outer;
}

// Draws a glyph run. Each glyph composites on its own. A filled glyph that paints itself draws in its own colors, with
// the item's color as the text color, opaque, times the item's alpha, from its list; every other glyph draws its
// outline in the item's paint, from the atlas where it holds the glyph at its phase.
void drawGlyphs(Walk& w, PrDrawItem item) {
    const PrDrawItemGlyphsDraw& glyphs = *prDrawItemGlyphs(item);
    const PrFontGlyphRun& run = glyphs.run;
    const PrDrawStroke* stroke = prDrawItemStroke(item);
    const PrAffine2& toSurface = w.space.affine;
    if (prIRectIsEmpty(boxOf(w, grownByPixels(drawGlyphsBounds(item), toSurface, 1)))) {
        ++w.stats.plan.culled;
        return;
    }
    PrColor foreground = prColorFromColor16(prDrawItemColor(item));
    const float alpha = prF32Clamp(foreground.a, 0, 1);
    foreground.a = 1;
    const bool painting = stroke == nullptr && alpha > 0 && (glyphs.flags & PrDrawGlyphsFlag_Painted) != 0;
    const DrawGlyphPalette palette = painting ? drawGlyphPaletteOf(&run.palette) : DrawGlyphPalette{};
    auto listOf = [&](uint32_t i) -> const PrDrawList* {
        if (!painting)
            return nullptr;
        const float pixelsPerEm = prAffine2MaxScale(prAffine2Concat(prDrawGlyphTransform(&run, i), toSurface));
        return drawGlyphCacheList(w.planner.glyphs, run.font, run.glyphs[i].id, pixelsPerEm, palette, foreground);
    };
    const bool aliased = prFontIsAliased(run.font);
    const DrawStreamClip outer = w.clip;
    // The ink, made for the first glyph that does not paint itself, may cut the clips.
    DrawStreamInk ink{};
    bool inked = false;
    bool paints = false;
    // The glyphs share the run's transform but for their positions, so a stroke draws alike for each: a hairline drawn
    // a pixel wide fades.
    PrDrawStroke drawn{};
    float fade = 1;
    if (stroke != nullptr) {
        if (!drawStrokeAsDrawn(stroke, toSurface, aliased, &drawn, &fade))
            return;
        stroke = &drawn;
    }
    // A run's glyphs share a strike unless they have transforms of their own.
    const bool own = run.transforms != nullptr;
    const DrawGlyphStrike shared = drawGlyphStrike(&run, 0, toSurface);
    PrDrawPlanAtlasEntry entries[kGlyphBatch];
    // The glyphs that paint themselves draw under the clips around the item, which the ink does not cut.
    ColorRun colors;
    colors.count = 0;
    colors.addedCount = 0;
    auto outside = [&](auto&& drawn) {
        const DrawStreamClip cut = w.clip;
        w.clip = outer;
        drawn();
        w.clip = cut;
    };
    for (uint32_t i = 0; i < run.glyphCount;) {
        const DrawGlyphStrike strike = own ? drawGlyphStrike(&run, i, toSurface) : shared;
        if (const PrDrawList* list = listOf(i)) {
            outside([&] {
                if (!colorGlyph(w, run, i, strike, list, colors, alpha)) {
                    drawColorRun(w, colors, alpha);
                    drawGlyphList(w, run, i, strike, list, alpha);
                }
            });
            ++i;
            continue;
        }
        outside([&] { drawColorRun(w, colors, alpha); });
        if (!inked) {
            inked = true;
            paints = leafInk(w, item, glyphs.bounds, grownByPixels(drawGlyphsBounds(item), toSurface, 1), &ink);
            const PrColor c = prColorFromColor16(ink.color);
            ink.color = prColor16FromColor(PrColor{c.r * fade, c.g * fade, c.b * fade, c.a * fade});
        }
        if (!paints) {
            ++i;
            continue;
        }
        if (!aliased && strike.phased && (w.planner.reference & PrDrawPlanReferenceFlag_Paths) == 0) {
            // The glyphs up to the next that paints itself draw from the atlas in batches.
            uint32_t count = own ? 1 : min(run.glyphCount - i, kGlyphBatch);
            for (uint32_t k = 1; painting && k < count; ++k) {
                if (listOf(i + k) != nullptr) {
                    count = k;
                    break;
                }
            }
            uint32_t written = 0;
            const uint32_t found = drawAtlasGlyphs(w.planner.atlas, &run, i, count, strike, toSurface, stroke, entries, &written);
            if (written != 0) {
                drawAtlas(w, entries, written, ink);
                ++w.stats.plan.draws;
            }
            i += found;
            if (found == count)
                continue;
        }
        outlinedGlyph(w, run, i, strike, stroke, ink, aliased);
        ++i;
    }
    w.clip = outer;
    drawColorRun(w, colors, alpha);
}

// Draws a band of a border's area between its contours at `from` and `to`, in `color` times its side's `brush`, as a
// Ring, under the clips in force.
void borderBand(Walk& w, const DrawBorderShape& border, float from, float to, const PrDrawBrush* PR_NULLABLE brush,
        PrColor color, PrRect bounds, bool aliased) {
    const PrCornerRect outer = drawBorderContour(border, from);
    if (prRectIsEmpty(outer.rect))
        return;
    const DrawStreamClip clip = w.clip;
    DrawStreamInk ink{};
    const PrRect reach = grownByPixels(outer.rect, w.space.affine, 1);
    if (paintInk(w, brush, color, bounds, reach, &ink) && prColorFromColor16(ink.color).a > 0) {
        const PrCornerRect inner = drawBorderContour(border, to);
        const PrDrawPlanCornerRect in = drawPlanCornerRect(inner);
        drawRing(w, w.space.affine, drawPlanCornerRect(outer), prRectIsEmpty(inner.rect) ? nullptr : &in, ink, aliased);
    }
    w.clip = clip;
}

// Draws each band of each run of a border's sides that paint alike (drawBorderRuns) as a Ring, under the run's wedge.
// Returns false and draws nothing if the border is not such runs, or clips of other shapes leave its instances no cover
// for a wedge.
bool borderRuns(Walk& w, const DrawBorderShape& border, bool aliased) {
    DrawBorderRun runs[PrRectSide_Count];
    const uint32_t count = drawBorderRuns(border, w.opacity >= 1 && w.blend.plain(), runs);
    PrAffine2 fromSurface{};
    if (count == 0 || w.clip.coverCount == kDrawStreamClipCovers || !prAffine2Invert(w.space.affine, &fromSurface))
        return false;
    const PrDrawBorder& b = *border.border;
    const PrRect rect = border.fitted.rect;
    const DrawStreamClip outer = w.clip;
    for (uint32_t r = 0; r < count; ++r) {
        const DrawBorderRun& run = runs[r];
        // The run's pixels lie in the quarters that its wedge keeps any of.
        const PrVec2 split = run.wedge.split;
        const PrRect quarters[PrRectCorner_Count] = {
            {rect.left, rect.top, split.x, split.y},
            {split.x, rect.top, rect.right, split.y},
            {split.x, split.y, rect.right, rect.bottom},
            {rect.left, split.y, split.x, rect.bottom},
        };
        PrRect bounds{};
        bool any = false;
        for (uint32_t k = 0; k < PrRectCorner_Count; ++k) {
            const float* line = run.wedge.lines[k];
            if (line[0] == 0 && line[1] == 0 && !(line[2] > 0))
                continue;
            bounds = any ? prRectUnion(bounds, quarters[k]) : quarters[k];
            any = true;
        }
        if (!any)
            continue;
        const PrDrawBorderSide& side = b.sides[run.side];
        const PrRect device = prAffine2MapRect(w.space.affine, bounds);
        w.clip.box = prRectIsFinite(device) ? prIRectIntersect(w.clip.box, prIRectRoundOut(device)) : PrIRect{};
        w.clip.covers[w.clip.coverCount++] = drawStreamClipWedge(w.stream, run.wedge, fromSurface);
        for (uint32_t i = 0; i < border.bandCounts[run.side]; ++i) {
            const DrawBorderBand& band = border.bands[run.side][i];
            borderBand(w, border, band.from, band.to, side.brush, band.color, b.shape.rect, aliased);
        }
        w.clip = outer;
    }
    return true;
}

// Draws each piece that a border lowers to (drawBorderLower), a path of its own, in its color times its side's brush.
void borderPieces(Walk& w, const DrawBorderShape& border, bool aliased) {
    struct Pieces {
        Walk& w;
        const PrDrawBorder& border;
        bool aliased;
    } pieces{w, *border.border, aliased};
    auto emit = [](void* PR_NULLABLE context, const DrawBorderPiece* piece, const PrPathPolyline* shape) {
        const Pieces& d = *static_cast<const Pieces*>(context);
        Walk& w = d.w;
        // The ink first: a list that a brush shows walks with the walk's polyline.
        const DrawStreamClip clip = w.clip;
        const PrRect reach = grownByPixels(prPathPolylineBounds(shape), w.space.affine, 1);
        DrawStreamInk ink{};
        if (paintInk(w, d.border.sides[piece->side].brush, piece->color, d.border.shape.rect, reach, &ink)) {
            PrPathPolyline& polyline = w.planner.polyline;
            prPathPolylineClear(&polyline);
            prPathPolylineAddPolyline(&polyline, shape, w.space.affine);
            fillPolyline(w, piece->rule, ink, d.aliased);
        }
        w.clip = clip;
    };
    drawBorderLower(border, kDrawTolerance / prAffine2MaxScale(w.space.affine), emit, &pieces);
}

void drawBorder(Walk& w, PrDrawItem item) {
    PrDrawBorder border = *prDrawItemBorder(item);
    const PrDrawEdges edges = prDrawItemEdges(item);
    if (edges == PrDrawEdges_Snapped)
        border = drawSpaceSnapBorder(&w.space, &border);
    if (prIRectIsEmpty(boxOf(w, drawBorderBounds(&border)))) {
        ++w.stats.plan.culled;
        return;
    }
    if (!(prAffine2MaxScale(w.space.affine) > 0))
        return;
    const bool aliased = edges == PrDrawEdges_Aliased;
    DrawBorderShape shape{};
    drawBorderAnalyze(&border, &shape);
    // One area is a Ring for each of its bands; any other border, a Ring for each band of each run of its sides, or the
    // pieces that it lowers to.
    const PrDrawBorderSide* uniform = shape.uniform;
    const bool paths = (w.planner.reference & PrDrawPlanReferenceFlag_Paths) != 0;
    if (uniform != nullptr && !paths) {
        const bool twice = uniform->style == PrDrawBorderStyle_Double;
        const float bands[2][2] = {{0, twice ? 1.0f / 3 : 1}, {2.0f / 3, 1}};
        const PrColor color =
            uniform->brush != nullptr ? PrColor{1, 1, 1, uniform->brush->opacity} : PrColor(uniform->color);
        for (uint32_t i = 0; i < (twice ? 2u : 1u); ++i)
            borderBand(w, shape, bands[i][0], bands[i][1], uniform->brush, color, shape.fitted.rect, aliased);
        return;
    }
    if (paths || !borderRuns(w, shape, aliased))
        borderPieces(w, shape, aliased);
}

void drawShadow(Walk& w, PrDrawItem item) {
    const PrDrawShadow& shadow = *prDrawItemShadow(item);
    float reach = 0;
    PrRect area = drawShadowBounds(&shadow, &reach);
    if (misses(w, PrDrawListFacts{.bounds = area, .reach = reach})) {
        ++w.stats.plan.culled;
        return;
    }
    DrawShadowPlace place{};
    if (!drawShadowPlace(&shadow, w.space.affine, &place))
        return;
    // A blur narrower than a pixel is the shape's own edge.
    const float scale = prAffine2MaxScale(place.toTarget);
    PrDrawPlanShadowRecord record{
        .shape = drawPlanCornerRect(place.shape),
        .caster = drawPlanCornerRect(place.caster),
        .sigma = place.sigma * scale < 0.5f ? 0 : place.sigma,
        .inner = shadow.kind == PrDrawShadowKind_Inner ? 1u : 0u,
    };
    // An inner shadow paints within its caster, and a drop shadow as far past its shape as its blur reaches; a drop
    // shadow is cut out where its caster covers whole.
    PrRect bounds = place.caster.rect;
    if (shadow.kind == PrDrawShadowKind_Drop)
        bounds = prRectOutset(place.shape.rect, prDrawBlurReach(place.sigma));
    bounds = grownByPixels(bounds, place.toTarget, 1);
    PrRect hole = shadow.kind == PrDrawShadowKind_Drop ? drawPlanCornerRectInterior(record.caster) : PrRect{};
    // A brush spans the shadow's shape.
    const DrawStreamClip outer = w.clip;
    DrawStreamInk ink{};
    if (leafInk(w, item, shadow.shape.rect, grownByPixels(area, w.space.affine, reach), &ink) &&
            prColorFromColor16(ink.color).a > 0)
        drawShaped(w, PrDrawCoverage_Shadow, record, place.toTarget, bounds, ink,
            prDrawItemEdges(item) == PrDrawEdges_Aliased, hole);
    w.clip = outer;
}

// ---------------------------------------------------------------------------------------------------------------------
// Scopes

// Narrows the clips in force by `clip`: an axis-aligned rectangle narrows their rectangle, and a rounded or turned
// rectangle is their shape, if they have none. Fails the walk for any other. Cuts the clips in force by a shape that no
// cover computes alone, `g` under `toSurface`: draws it, under the covers in force, into a Coverage8 surface of its own
// over the pixels that both leave, in a pass of the stream, whose view's alpha then covers what the clips leave in
// place of those covers.
void maskClip(Walk& w, const PrDrawGeometry& g, PrAffine2 toSurface, bool aliased) {
    PrPathPolyline& polyline = w.planner.polyline;
    prPathPolylineClear(&polyline);
    if (g.kind == PrDrawGeometryKind_Polyline) {
        prPathPolylineAddPolyline(&polyline, g.polyline, toSurface);
    } else {
        const PrPath* path = g.path;
        if (g.kind != PrDrawGeometryKind_Path) {
            PrPath* scratch = scratchPath(w);
            prDrawGeometryToPath(&g, scratch);
            path = scratch;
        }
        prPathFlatten(path, toSurface, kDrawTolerance, PrPathFlattening_Balanced, &polyline);
    }
    DrawStreamClip& c = w.clip;
    const PrRect bounds = prPathPolylineBounds(&polyline);
    c.box = prRectIsFinite(bounds) ? prIRectIntersect(c.box, prIRectRoundOut(bounds)) : PrIRect{};
    if (prIRectIsEmpty(c.box))
        return;
    const DrawStreamClip outer = c;
    const uint32_t surface = surfaceAdd(w, c.box, PrDrawSurfaceFormat_Coverage8, PrDrawSurfaceCause_ClipMask);
    const Entered entered = enterSurface(w, surface, w.space);
    w.clip = outer;
    const PrColor16 white = prColor16FromColor(PrColor{1, 1, 1, 1});
    drawStreamPath(w.stream, polyline, g.rule, drawStreamInkOf(white), aliased, w.clip);
    ++w.stats.plan.draws;
    leaveSurface(w, entered);
    const uint32_t slot = drawStreamSlot(w.stream, viewAdd(w, surface), false);
    c.covers[0] = PrDrawStreamCoverRef{.source = slot, .kind = PrDrawStreamCover_View};
    c.keys[0] = slot;
    c.coverCount = 1;
}

void pushClip(Walk& w, const PrDrawClip& clip) {
    DrawStreamClip& c = w.clip;
    if (w.space.degenerate) {
        c.box = PrIRect{};
        return;
    }
    const PrAffine2 toSurface = clip.target ? prAffine2Identity() : w.space.affine;
    const bool aliased = clip.edges == PrDrawEdges_Aliased;
    PrDrawGeometry g = clip.target ? clip.geometry : drawSpaceSnapGeometry(&w.space, &clip.geometry, clip.edges);
    if (g.kind == PrDrawGeometryKind_CornerRect) {
        bool square = true;
        for (const PrCorner& corner : g.cornerRect.corners)
            square = square && prCornerIsSquare(corner);
        if (square)
            g = prDrawGeometryRect(g.cornerRect.rect);
    }
    if (g.kind == PrDrawGeometryKind_Rect && prAffine2IsAxisAligned(toSurface)) {
        PrRect device = prAffine2MapRect(toSurface, g.rect);
        if (!prRectIsFinite(device) || prRectIsEmpty(device)) {
            c.box = PrIRect{};
            return;
        }
        if (aliased)
            device = prRectFromIRect(prIRectRound(device));
        c.rect = prRectIntersect(c.rect, device);
        c.box = prIRectIntersect(c.box, prIRectRoundOut(c.rect));
        return;
    }
    // A rectangle of elliptic corners is a cover of its own, while the clips have room for one; any other shape, and
    // one past them, is drawn into a mask (maskClip).
    PrCornerRect shape{};
    if (c.coverCount == kDrawStreamClipCovers || !drawGeometryCornerRect(&g, &shape)) {
        maskClip(w, g, toSurface, aliased);
        return;
    }
    const PrVec2 center = prRectCenter(shape.rect);
    shape.rect = prRectOffset(shape.rect, PrVec2{-center.x, -center.y});
    const PrAffine2 toShapeSurface = prAffine2Concat(prAffine2Translate(center), toSurface);
    PrAffine2 fromSurface{};
    const PrRect device = prAffine2MapRect(toShapeSurface, shape.rect);
    if (!prAffine2Invert(toShapeSurface, &fromSurface) || !prRectIsFinite(device) || prRectIsEmpty(shape.rect)) {
        c.box = PrIRect{};
        return;
    }
    const PrDrawPlanCornerRect fitted = drawPlanCornerRect(shape);
    PrDrawStreamCornerRect corners;
    prMemCopy(&corners, &fitted, sizeof(corners));
    if (!drawEllipticCorners(corners)) {
        maskClip(w, g, toSurface, aliased);
        return;
    }
    c.box = prIRectIntersect(c.box, prIRectRoundOut(device));
    c.keys[c.coverCount] = 0;
    c.covers[c.coverCount++] = drawStreamClipShape(w.stream, fitted, fromSurface);
}

// Gives an image of the stream what its texture holds for the plan, `read`: its view, and the texels of the version
// that it holds that the image's rect shows. A texture that holds nothing gives a view of no texture.
void resolveImage(PrDrawStreamImage& image, const DrawPlanTexture& read) {
    const PrTextureView& view = read.view;
    image.changes = read.changes;
    image.image = PrDrawPlanImage{
        .texture = view.texture,
        .format = view.format,
        .alpha = view.alpha,
        .extent = view.extent,
        .levelCount = view.levelCount,
        .layer = view.layer,
        .ycbcr = view.ycbcr,
        .changes = view.changes,
    };
    image.texels = view.texture.id != 0 ? prTextureViewRect(&view, image.rect, image.orientation) : PrRect{};
}

void resolveImages(DrawStream& stream, DrawPlanStorage& storage) {
    for (PrDrawStreamImage& image : stream.images.images)
        resolveImage(image, drawTextureOf(storage, image.texture));
}

// Notes the textures that a fragment of the last frame samples, which its paints draw as they hold them now.
void noteImages(Walk& w, const DrawStreamFragment& f) {
    for (uint32_t i = 0; i < f.imageUseCount; ++i)
        drawTextureRead(w.storage, drawStreamFragmentImage(w.stream, f, i).texture);
}

void walkList(Walk& w, const PrDrawList* list, PrDVec2 offset) {
    const DrawSpace outer = w.space;
    if (offset.x != 0 || offset.y != 0)
        w.space = drawSpaceMoved(&outer, offset);
    const PrDrawList* outerList = w.list;
    w.list = list;
    // What a list adds depends on the walk alone where no play's values or fills reach it, and on no clip's shape
    // outside it: the last frame's fragment of a walk alike is added again.
    const PrDrawListFacts facts = prDrawListFacts(list);
    const PrDrawListFlags played = PrDrawListFlag_Keyed | PrDrawListFlag_KeyedLayers | PrDrawListFlag_Slots;
    const bool kept = (facts.flags & played) == 0 && w.clip.coverCount == 0 && !w.space.degenerate &&
        (w.planner.reference & PrDrawPlanReferenceFlag_Replan) == 0;
    DrawStreamFragmentKey key{};
    DrawStreamMark mark{};
    const uint32_t draws = w.stats.plan.draws;
    const uint32_t snapshotReads = w.snapshotReads;
    if (kept) {
        // Where what the list covers, as misses() widens it, lies within the clips' whole pixels, no clip cuts or culls
        // what it adds, whatever the clips: they are left out of its key.
        const bool within = inside(w, facts);
        key = DrawStreamFragmentKey{
            .list = prDrawListId(list),
            .space = w.space.daffine,
            .snap = w.space.snap,
            .clipRect = within ? PrRect{} : w.clip.rect,
            .clipBox = within ? PrIRect{} : w.clip.box,
            .opacity = w.opacity,
            .flags = (w.rounds ? kFragmentRounds : 0u) | (within ? kFragmentWithin : 0u) |
                (w.knockout ? kFragmentKnockout : 0u),
        };
        const DrawStreamFragment* f = drawStreamFragmentFind(w.stream, key);
        if (f != nullptr && (f->pages == 0 || drawAtlasKeep(w.planner.atlas, f->pages, f->stamp))) {
            noteImages(w, *f);
            drawStreamReplay(w.stream, *f);
            w.stats.plan.draws += f->draws;
            ++w.stats.fragmentsTaken;
            w.space = outer;
            w.list = outerList;
            return;
        }
        mark = drawStreamMark(w.stream);
    }
    walkItems(w, prDrawListItems(list));
    // A snapshot's box grows to what reads it, which a fragment added again would not.
    if (kept && w.snapshotReads == snapshotReads &&
            drawStreamFragmentAdd(w.stream, key, mark, w.stats.plan.draws - draws, drawAtlasStamp(w.planner.atlas)))
        ++w.stats.fragmentsPlanned;
    w.space = outer;
    w.list = outerList;
}

// Returns true if `items` paint at most one leaf, among scopes and marks, adding to `paints` the leaves that paint: a
// fill of a rectangle, a rounded rectangle or an ellipse in a color, which composites source-over and normal. Such a
// fill does not overlap itself, so its color scaled by an opacity renders what a surface of it would.
bool fadable(PrDrawItems items, uint32_t& paints) {
    for (PrDrawItem item : items) {
        const PrDrawItemKind kind = prDrawItemKind(item);
        switch (kind) {
            case PrDrawItemKind_Transform:
            case PrDrawItemKind_Clip:
            case PrDrawItemKind_Mark:
            case PrDrawItemKind_Scroll:
                if (!fadable(prDrawItemChildren(item), paints))
                    return false;
                break;
            case PrDrawItemKind_Region: break;
            case PrDrawItemKind_Shape: {
                const PrDrawGeometryKind g = prDrawItemGeometry(item).kind;
                const bool filled = prDrawItemStroke(item) == nullptr && prDrawItemBrush(item) == nullptr &&
                    (g == PrDrawGeometryKind_Rect || g == PrDrawGeometryKind_CornerRect ||
                        g == PrDrawGeometryKind_Ellipse);
                if (!filled || prDrawItemComposite(item) != PrDrawComposite_SourceOver ||
                        prDrawItemBlendMode(item) != PrDrawBlendMode_Normal || ++paints > 1)
                    return false;
                break;
            }
            default: return false;
        }
    }
    return true;
}

// Returns true if the clips cover some pixel of `box` in part: a clip of another shape than a rectangle, or an edge of
// their rectangle that crosses the box between pixels.
bool clippedInPart(const DrawStreamClip& clip, PrIRect box) {
    if (clip.coverCount != 0)
        return true;
    const PrIRect touched = prIRectIntersect(box, prIRectRoundOut(clip.rect));
    if (prIRectIsEmpty(touched))
        return false;
    const PrIRect whole = prIRectRoundIn(clip.rect);
    return touched.left < whole.left || touched.top < whole.top || touched.right > whole.right ||
        touched.bottom > whole.bottom;
}

// Draws a layer of a filter, upright and at the resolution of its space, into a surface of its own over the pixels that
// its filter reads of what shows, `visible`, runs the filter's steps over it, and composites their result, times the
// layer's opacity, through the clips in force. Returns the box of the pixels of `toPixels` that a filtered layer's
// result covers where `visible` shows: the pixels that the filter reads to compute them, within the area of the layer's
// result.
PrIRect filteredBox(const PrDrawLayer& layer, PrIRect visible, PrAffine2 toPixels) {
    PrIRect box = layer.filter != nullptr ? drawFilterOutsetBox(visible, layer.filter, toPixels) : visible;
    PrRect area{};
    if (prDrawLayerResultArea(&layer, &area)) {
        const PrRect device = prAffine2MapRect(toPixels, area);
        if (prRectIsFinite(device))
            box = prIRectIntersect(box, prIRectRoundOut(device));
    }
    return box;
}

// Returns the record of an Image paint that maps the pass's pixels by `m`, a projective map, to the homogeneous points
// of its texture.
PrDrawStreamSampleRecord projectiveRecord(const PrMatrix3& m, uint32_t texture, uint32_t sampler) {
    return PrDrawStreamSampleRecord{
        .uv = {m.m[0][2], m.m[1][2], m.m[2][2]},
        .dx = {m.m[0][0], m.m[1][0], m.m[2][0]},
        .dy = {m.m[0][1], m.m[1][1], m.m[2][1]},
        .texture = texture,
        .sampler = sampler,
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// What lies beneath
//
// A backdrop reads what was drawn beneath it within the nearest backdrop root (DrawStreamTarget): what the surface
// drawn into holds so far, which ends its pass there, over what lies beneath that surface. A play that reads what lies
// beneath draws into a surface of its own, so that the target's pass is never ended.

// Makes the draws of a pass of the stream read `snapshot`, a view plus one, where they read the destination.
void snapshotSet(DrawPlanStorage& p, uint32_t pass, uint32_t snapshot) {
    while (p.streamSnapshots.count <= pass)
        p.streamSnapshots.push(0);
    p.streamSnapshots.data[pass] = snapshot;
}

// Ends the pass of the stream into the surface entered at `depth`, which a pass that goes on where it ended follows,
// reading the same snapshot.
void splitAt(Walk& w, uint32_t depth) {
    DrawStreamTarget& t = w.targets.data[depth];
    DrawPlanStorage& p = w.storage;
    p.streamOrder.push(t.pass);
    const uint32_t ended = t.pass;
    t.pass = drawStreamPassSplit(w.stream, t.pass);
    addDrawn(w, t, ended);
    p.streamSurfaces.resize(t.pass + 1);
    p.streamSurfaces.data[t.pass] = t.surface;
    if (t.snapshot != 0)
        snapshotSet(p, t.pass, t.snapshot);
    ++w.stats.plan.splits;
}

// Ends the pass of the stream into the surface entered at `depth`, which a pass that goes on where it ended follows,
// and returns a view of what the surface holds so far, plus one.
uint32_t partialOf(Walk& w, uint32_t depth) {
    w.targets.data[depth].read = true;
    splitAt(w, depth);
    return viewAdd(w, w.targets.data[depth].surface) + 1;
}

// Makes a draw of `mode` over `box` of the pass's pixels read the destination where the executor reads none: from a
// snapshot of the surface drawn into, which a pass copies after the draws so far. Later draws that read the destination
// read it too, its box grown to theirs, until one reads where something drawn since the snapshot lies, which ends the
// pass and reads a new one. The target's pass, which runs in the caller's, takes no snapshot: a play that reads the
// destination draws into a surface of its own there.
void readsAt(Walk& w, PrDrawStreamMode mode, PrIRect box) {
    if (mode != PrDrawStreamMode_Read || (w.planner.capabilities.flags & PrDrawExecutorFlag_ReadsDestination) != 0)
        return;
    box = prIRectIntersect(box, w.clip.box);
    if (prIRectIsEmpty(box))
        return;
    ++w.snapshotReads;
    const uint32_t depth = w.targets.count - 1;
    DrawPlanStorage& p = w.storage;
    DrawStreamTarget& t = w.targets.data[depth];
    uint32_t count = 0;
    const PrIRect* since = t.copy != 0 ? drawStreamWatched(w.stream, t.pass, &count) : nullptr;
    if (since != nullptr) {
        bool apart = true;
        for (uint32_t i = 0; i < count; ++i)
            apart = apart && !prIRectOverlaps(since[i], box);
        if (apart) {
            PrDrawPlanPass& copy = p.streamSteps.data[t.copy - 1];
            copy.box = prIRectUnion(copy.box, box);
            p.surfaces.data[copy.surface].box = copy.box;
            return;
        }
    }
    // A play that reads the destination where the executor reads none draws into a surface of its own.
    PR_ASSERT(t.surface != 0);
    t.read = true;
    splitAt(w, depth);
    const uint32_t surface = surfaceAdd(w, box, p.surfaces.data[t.surface].format, PrDrawSurfaceCause_Snapshot);
    p.reads.push(t.surface);
    p.streamOrder.push(kDrawStreamSteps | p.streamSteps.count);
    p.streamSteps.push(PrDrawPlanPass{
        .surface = surface,
        .from = t.surface,
        .box = box,
        .firstRead = p.reads.count - 1,
        .readCount = 1,
        .kind = PrDrawPassKind_Copy,
    });
    t.copy = p.streamSteps.count;
    t.snapshot = viewAdd(w, surface) + 1;
    snapshotSet(p, t.pass, t.snapshot);
    drawStreamWatch(w.stream, t.pass);
}

// What lies beneath drawing into an entered surface: views of surfaces, bottom first, over a color, premultiplied.
struct Beneath {
    uint32_t views[2];
    uint32_t count;
    PrColor16 color;
};

// Returns the premultiplied color that lies beneath the target, transparent if none.
PrColor16 beneathColor(const Walk& w) {
    if (w.beneath == nullptr || w.beneath->kind != PrDrawBeneathKind_Color)
        return PrColor16{};
    const PrColor c = prColorFromColor16(w.beneath->color);
    const float a = prF32Clamp(c.a, 0, 1);
    return prColor16FromColor(PrColor{c.r * a, c.g * a, c.b * a, a});
}

// Returns a view of the texels of what lies beneath the target, plus one: the host's texture, or a surface over the
// target that the host draws it into (PrDrawPassFlag_Beneath); or kArrayMissing for a color or nothing.
uint32_t beneathTexels(Walk& w) {
    const PrIRect whole = w.storage.surfaces.data[0].box;
    if (w.beneath == nullptr)
        return kArrayMissing;
    if (w.beneath->kind == PrDrawBeneathKind_Texture) {
        const uint32_t surface = surfaceAdd(w, whole, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Backdrop);
        PrDrawPlanSurface& made = w.storage.surfaces.data[surface];
        made.kind = PrDrawSurfaceKind_Beneath;
        made.flags &= ~PrDrawSurfaceFlag_Drawn;
        return viewAdd(w, surface) + 1;
    }
    if (w.beneath->kind != PrDrawBeneathKind_Draw || w.beneath->draw == nullptr)
        return kArrayMissing;
    const uint32_t surface = surfaceAdd(w, whole, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Backdrop);
    const Entered entered = enterSurface(w, surface, drawSpaceFromDAffine2(prDAffine2Identity()));
    leaveSurface(w, entered);
    w.beneathDrawn = surface + 1;
    return viewAdd(w, surface) + 1;
}

uint32_t seenOf(Walk& w, uint32_t depth);

// Returns what lies beneath drawing into the surface entered at `depth`: what lies beneath the surface, then what it
// holds so far.
Beneath beneathOf(Walk& w, uint32_t depth) {
    Beneath b{.color = w.targets.data[depth].root ? beneathColor(w) : PrColor16{}};
    const uint32_t below = seenOf(w, depth);
    if (below != 0 && below != kArrayMissing)
        b.views[b.count++] = below;
    b.views[b.count++] = partialOf(w, depth);
    return b;
}

// Returns a new surface over `box` that holds what lies beneath drawing into the surface entered at `depth`, resampled
// through `toThere`, which maps the new surface's pixels to that surface's, as a view plus one.
uint32_t resampled(Walk& w, uint32_t depth, const PrMatrix3& toThere, PrIRect box, PrDrawSurfaceCause cause) {
    const Beneath b = beneathOf(w, depth);
    const PrDrawSurfaceFormat format = w.storage.surfaces.data[w.targets.data[depth].surface].format;
    const uint32_t surface = surfaceAdd(w, box, format, cause);
    const Entered entered = enterSurface(w, surface, drawSpaceFromDAffine2(prDAffine2Identity()));
    if (prFloat16ToFloat(b.color.a) > 0)
        draw(w, box, PrDrawCoverage_Solid, nullptr, drawStreamInkOf(b.color), false);
    for (uint32_t i = 0; i < b.count; ++i) {
        uint32_t key = 0;
        const uint32_t slot = slotOf(w, b.views[i] - 1, true, &key);
        const PrDrawStreamSampleRecord record = projectiveRecord(toThere, slot | kPrDrawStreamImageView,
            drawStreamSampler(PrDrawExtend_Pad, PrDrawExtend_Pad, PrDrawSampling_Linear));
        const DrawStreamInk ink{
            .color = prColor16FromColor(PrColor{1, 1, 1, 1}),
            .paint = PrDrawStreamPaintForm_Image,
            .at = drawStreamRecord(w.stream, &record, sizeof(record)),
            .texture = key,
            .sampler = record.sampler + 1,
        };
        draw(w, box, PrDrawCoverage_Solid, nullptr, ink, false);
    }
    leaveSurface(w, entered);
    return viewAdd(w, surface) + 1;
}

// Returns what lies beneath the layer whose surface is entered at `depth`, in its pixels, made the first time that a
// backdrop reads it, as a view plus one, or kArrayMissing if nothing does: the layer is a backdrop root. It is made
// before anything draws over the layer's parent again, so it holds what the parent drew before the layer. Beneath the
// play's root surface lie the texels beneath the target, if any.
uint32_t seenOf(Walk& w, uint32_t depth) {
    const DrawStreamTarget t = w.targets.data[depth];
    if (t.root) {
        if (t.seen == 0)
            w.targets.data[depth].seen = beneathTexels(w);
        return w.targets.data[depth].seen;
    }
    if (t.over == 0)
        return kArrayMissing;
    if (t.seen == 0) {
        const PrIRect box = w.storage.surfaces.data[t.surface].box;
        const uint32_t seen = resampled(w, t.over - 1, t.toOver, box, PrDrawSurfaceCause_Backdrop);
        w.targets.data[depth].seen = seen;
    }
    return w.targets.data[depth].seen;
}

// Returns what lies beneath a layer drawn into the surface drawn into, in its pixels, as one view plus one: what the
// surface holds so far over what lies beneath the surface.
uint32_t underOf(Walk& w) {
    const Beneath b = beneathOf(w, w.targets.count - 1);
    if (b.count == 1) {
        w.storage.views.data[b.views[0] - 1].color = b.color;
        return b.views[0];
    }
    w.storage.views.push(PrDrawPlanView{.surface = w.storage.views.data[b.views[1] - 1].surface, .under = b.views[0]});
    return w.storage.views.count;
}

// Returns the view of a layer's contents' result over its backdrop's result, plus one, each a view plus one or zero: at
// most two surfaces, the backdrop's flattened into one over `box` where it is a stack itself.
uint32_t stacked(Walk& w, uint32_t contents, uint32_t backdrop, PrIRect box) {
    if (backdrop == 0)
        return contents;
    if (contents == 0)
        return backdrop;
    if (w.storage.views.data[backdrop - 1].under != 0) {
        const uint32_t flat = surfaceAdd(w, box, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Backdrop);
        const Entered entered = enterSurface(w, flat, drawSpaceFromDAffine2(prDAffine2Identity()));
        compositeStacked(w, backdrop - 1, box, 1, kArrayMissing, kPlain);
        leaveSurface(w, entered);
        backdrop = viewAdd(w, flat) + 1;
    }
    w.storage.views.push(PrDrawPlanView{.surface = w.storage.views.data[contents - 1].surface, .under = backdrop});
    return w.storage.views.count;
}

// Returns the result of a layer's backdrop, its filter run over what lies beneath, `under`, over `box` of the pixels
// that `toPixels` maps the layer's space to, of which `shown` are seen, as a view plus one, or zero if it has none.
uint32_t backdropResult(Walk& w, const PrDrawLayer& layer, uint32_t under, PrIRect box, PrIRect shown,
        PrAffine2 toPixels) {
    if (layer.backdrop == nullptr)
        return 0;
    DrawStepsHost host = stepsHost(w);
    const DrawFilterInputs inputs{
        .filter = layer.backdrop,
        .source = under,
        .backdrop = under,
        .box = box,
        .shown = shown,
        .toPixels = toPixels,
        .cause = PrDrawSurfaceCause_Backdrop,
    };
    return drawFilterRun(host, inputs, nullptr);
}

// Returns true if a layer reads what lies beneath it: its backdrop, or its filter.
bool readsUnder(const PrDrawLayer& layer) {
    return layer.backdrop != nullptr || (layer.filter != nullptr && layer.filter->readsBackdrop);
}

// Draws a layer's contents into a surface over `box` of the pixels of `space`, which `toParent` maps to the pixels of
// the surface drawn into, runs its filter's steps on them, if it has a filter, of which those of `shown` are seen, over
// what lies beneath it, `under`, and returns the view of the result plus one, or zero if it shows nothing. The contents
// of a layer that does not isolate them draw over its backdrop's result, `backdrop` (a view plus one, or zero), which
// the surface starts with, so that their blend modes reach it. Retained contents of a layer in the walk's space
// (retainedOf) are read from the frame's Kept surface of them, which may hold the filter's result, or drawn into it.
// Contents that a move drew again keep their filter's result, so that the moves after it run no filter.
uint32_t filterResult(Walk& w, PrDrawItem item, const PrDrawLayer& layer, const DrawSpace& space, PrIRect box,
        PrIRect shown, uint32_t under, uint32_t backdrop, const PrMatrix3& toParent) {
    const Retained kept = retainedOf(w, item, layer, box);
    const bool filtered = layer.filter != nullptr;
    uint32_t contents = 0;
    PrIRect placed = box;
    const DrawUsesMark from = drawUsesMark(w.storage);
    bool keepsResult = false;
    if (kept.how == DrawRetain_Read) {
        contents = viewAdd(w, keptRead(w, layer, kept)) + 1;
        if (kept.place.filtered || !filtered)
            return contents;
    } else {
        placed = retainedBox(w, item, layer, kept, box, shown);
        keepsResult = filtered && !prIRectEquals(placed, box);
        if (!prIRectEquals(placed, box))
            shown = placed;
        const uint32_t surface = surfaceAdd(w, placed, PrDrawSurfaceFormat_Target, layerCause(layer));
        const uint32_t parent = w.targets.count;
        const Entered entered = enterSurface(w, surface, space);
        if (backdrop != 0 && !layer.isolated)
            compositeStacked(w, backdrop - 1, placed, 1, kArrayMissing, kPlain);
        w.knockout = layer.knockout;
        if (!prDrawLayerIsBackdropRoot(&layer)) {
            w.targets.last().over = parent;
            w.targets.last().toOver = toParent;
        }
        walkItems(w, prDrawItemChildren(item));
        leaveSurface(w, entered);
        if (kept.key != 0)
            drawRetainDrawn(w.planner, w.storage, kept.key, from);
        if (kept.how == DrawRetain_Draw && !keepsResult)
            keptDraw(w, surface, kept, placed, placed, false, from);
        contents = viewAdd(w, surface) + 1;
        if (!filtered)
            return contents;
    }
    DrawStepsHost host = stepsHost(w);
    const DrawFilterInputs inputs{
        .filter = layer.filter,
        .source = contents,
        .backdrop = under,
        .box = placed,
        .shown = shown,
        .toPixels = space.affine,
        .cause = PrDrawSurfaceCause_Filter,
    };
    const uint32_t result = drawFilterRun(host, inputs, nullptr);
    if (!keepsResult || result == 0)
        return result;
    // The filter's result is kept as the filter wrote it, so that a play that reads it composites what one that draws
    // it would.
    const PrDrawPlanView& view = w.storage.views.data[result - 1];
    const PrDrawSurfaceFormat format =
        view.surface != 0 ? w.storage.surfaces.data[view.surface - 1].format : PrDrawSurfaceFormat_Target;
    const uint32_t flat = surfaceAdd(w, placed, format, layerCause(layer));
    const Entered entered = enterSurface(w, flat, drawSpaceFromDAffine2(prDAffine2Identity()));
    compositeStacked(w, result - 1, placed, 1, kArrayMissing, kPlain);
    leaveSurface(w, entered);
    keptDraw(w, flat, kept, placed, placed, true, from);
    return viewAdd(w, flat) + 1;
}

// Draws a layer of a filter or a backdrop, upright and at the resolution of its space, into a surface of its own over
// the pixels that its filter reads of what shows, `visible`: its backdrop's result over what lies beneath it, under its
// contents' result through its filter's steps, which composite, times the layer's opacity, through the clips in force.
void drawFiltered(Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect visible) {
    const PrIRect box = filteredBox(layer, visible, w.space.affine);
    if (prIRectIsEmpty(box))
        return;
    const PrIRect shown = prIRectIntersect(visible, box);
    const uint32_t under = readsUnder(layer) ? underOf(w) : 0;
    const uint32_t backdrop = backdropResult(w, layer, under, box, shown, w.space.affine);
    const uint32_t contents =
        filterResult(w, item, layer, w.space, box, shown, under, backdrop, prMatrix3FromAffine2(prAffine2Identity()));
    const uint32_t result = layer.isolated ? stacked(w, contents, backdrop, box) : contents;
    if (result == 0)
        return;
    // A result covers no more than its surface.
    const PrDrawPlanView& view = w.storage.views.data[result - 1];
    const PrIRect into = view.under != 0 ? box : prIRectIntersect(w.storage.surfaces.data[view.surface - 1].box, box);
    const uint32_t mask = layer.mask != nullptr ? maskView(w, layer, box) : kArrayMissing;
    compositeStacked(w, result - 1, into, layer.opacity, mask, blendOf(layer));
}

// Where a layer drawn in a space of its own lies: its texels, `box` from (0, 0), the walk's space in them, and the map
// from them to the pass's pixels; and for a projected layer, where it lands.
struct Own {
    PrIRect box;
    DrawSpace space;
    PrMatrix3 toPass;
    const DrawProjection* PR_NULLABLE projection;
};

// Draws a layer in a space of its own, as `at` places it: its surfaces lie in it from (0, 0), each a texture of exactly
// its texels, so that they move with what composites them. Its mask applies there, and the layer composites as an Image
// paint of its result over its texels' rectangle in the pass, sampled bilinearly, or through a projection's quad, with
// its levels and its edge texels extended, as the quad cuts its edges; or, where it composites otherwise than
// source-over, that paint draws into a surface of the pass's pixels over `visible`, whose view then composites.
void drawOwn(Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect visible, const Own& at) {
    const PrIRect box = at.box;
    const PrAffine2 toPixels = at.space.affine;
    // What lies beneath, resampled into the layer's pixels as far as its backdrop reads.
    const uint32_t parent = w.targets.count - 1;
    ++w.ownSpaces;
    uint32_t under = 0;
    if (readsUnder(layer)) {
        const PrIRect read = layer.backdrop != nullptr ? drawFilterOutsetBox(box, layer.backdrop, toPixels) : box;
        under = resampled(w, parent, at.toPass, read, PrDrawSurfaceCause_Backdrop);
    }
    const uint32_t backdrop = backdropResult(w, layer, under, box, box, toPixels);
    const uint32_t contents = filterResult(w, item, layer, at.space, box, box, under, backdrop, at.toPass);
    uint32_t result = layer.isolated ? stacked(w, contents, backdrop, box) : contents;
    // A result that is not a surface's whole, or that a mask cuts, flattens into one.
    if (result != 0) {
        const PrDrawPlanView& view = w.storage.views.data[result - 1];
        if (layer.mask != nullptr || view.surface == 0 || view.under != 0 ||
                !prIRectEquals(w.storage.surfaces.data[view.surface - 1].box, box)) {
            const uint32_t flat = surfaceAdd(w, box, PrDrawSurfaceFormat_Target,
                layer.mask != nullptr ? PrDrawSurfaceCause_Mask : layerCause(layer));
            const Entered entered = enterSurface(w, flat, at.space);
            const uint32_t mask = layer.mask != nullptr ? maskView(w, layer, box) : kArrayMissing;
            compositeStacked(w, result - 1, box, 1, mask, kPlain);
            leaveSurface(w, entered);
            result = viewAdd(w, flat) + 1;
        }
    }
    --w.ownSpaces;
    PrMatrix3 fromPass{};
    if (result == 0 || !prMatrix3Invert(&at.toPass, &fromPass))
        return;
    const bool projected = at.projection != nullptr;
    PrDrawPlanSurface& surface = w.storage.surfaces.data[w.storage.views.data[result - 1].surface - 1];
    surface.flags |= PrDrawSurfaceFlag_Exact | (projected ? PrDrawSurfaceFlag_Mipmapped : 0);
    uint32_t key = 0;
    const uint32_t slot = slotOf(w, result - 1, true, &key);
    const PrDrawStreamSampleRecord record = projectiveRecord(fromPass, slot | kPrDrawStreamImageView,
        drawStreamSampler(PrDrawExtend_Pad, PrDrawExtend_Pad,
            projected ? PrDrawSampling_Mipmap : PrDrawSampling_Linear));
    const Blend how = blendOf(layer);
    const float o = how.plain() ? layer.opacity * w.opacity : 1.0f;
    const DrawStreamInk ink{
        .color = prColor16FromColor(PrColor{o, o, o, o}),
        .paint = PrDrawStreamPaintForm_Image,
        .at = drawStreamRecord(w.stream, &record, sizeof(record)),
        .texture = key,
        .sampler = record.sampler + 1,
    };
    auto fill = [&] {
        if (!projected) {
            PrAffine2 toPass{};
            if (prAffine2FromMatrix3(&at.toPass, &toPass))
                fillRect(w, prRectFromIRect(box), toPass, ink, false);
            return;
        }
        // The plane's part that shows, in the layer's pixels, which the box's texels hold from (0, 0).
        const DrawProjection& projection = *at.projection;
        const PrAffine2 toPixels = prAffine2Scale(PrVec2{projection.scale, projection.scale});
        PrPathPolyline& quad = w.planner.polyline;
        prPathPolylineClear(&quad);
        drawProjectionQuad(&projection, prAffine2MapRect(toPixels, projection.area), &quad);
        fillPolyline(w, PrPathFillRule_NonZero, ink, false);
    };
    if (how.plain()) {
        fill();
        return;
    }
    const uint32_t placed = surfaceAdd(w, visible, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Blending);
    const Entered entered = enterSurface(w, placed, w.space);
    fill();
    leaveSurface(w, entered);
    compositeView(w, viewAdd(w, placed), visible, layer.opacity, kArrayMissing, how);
}

// Draws a filtered layer whose space turns, or whose filter reaches too far for its pixels, in a space of its own
// (drawOwn): the layer's space upright at `scale`.
void drawLocal(Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect visible, float scale) {
    const PrAffine2& affine = w.space.affine;
    PrAffine2 fromPass{};
    if (!prAffine2Invert(affine, &fromPass) || !(scale > 0) || !prF32IsFinite(scale))
        return;
    const PrRect area = prAffine2MapRect(fromPass, prRectFromIRect(visible));
    if (!prRectIsFinite(area) || prRectIsEmpty(area))
        return;
    const PrAffine2 scaled = prAffine2Scale(PrVec2{scale, scale});
    const PrIRect at = filteredBox(layer, prIRectRoundOut(prAffine2MapRect(scaled, area)), scaled);
    if (prIRectIsEmpty(at))
        return;
    const PrAffine2 toLocal = prAffine2Concat(scaled, prAffine2Translate(PrVec2{-float(at.left), -float(at.top)}));
    PrAffine2 fromLocal{};
    if (!prAffine2Invert(toLocal, &fromLocal))
        return;
    drawOwn(w, item, layer, visible, Own{
        .box = PrIRect{0, 0, int32_t(prIRectWidth(at)), int32_t(prIRectHeight(at))},
        .space = drawSpaceFromDAffine2(prDAffine2FromAffine2(toLocal)),
        .toPass = prMatrix3FromAffine2(prAffine2Concat(fromLocal, affine)),
    });
}

// Draws a projected layer flat in its plane, in a space of its own (drawOwn): the part of the plane that lands in
// `visible`, at the scale that drawProjectionPlace chooses.
void drawProjected(Walk& w, PrDrawItem item, const PrDrawLayer& layer, PrIRect visible) {
    DrawProjection projection{};
    if (!drawProjectionPlace(layer.projection, w.space.affine, layer.bounds, prRectFromIRect(visible),
            float(w.planner.capabilities.maxSurfaceSide), &projection))
        return;
    const PrAffine2 toPixels = prAffine2Scale(PrVec2{projection.scale, projection.scale});
    const PrIRect at = prIRectRoundOut(prAffine2MapRect(toPixels, projection.area));
    if (prIRectIsEmpty(at))
        return;
    const PrAffine2 fromBox = prAffine2Translate(PrVec2{float(at.left), float(at.top)});
    const PrMatrix3 fromTexels = prMatrix3FromAffine2(fromBox);
    PrAffine2 toBox{};
    if (!prAffine2Invert(fromBox, &toBox))
        return;
    drawOwn(w, item, layer, visible, Own{
        .box = PrIRect{0, 0, int32_t(prIRectWidth(at)), int32_t(prIRectHeight(at))},
        .space = drawSpaceFromDAffine2(prDAffine2FromAffine2(prAffine2Concat(toPixels, toBox))),
        .toPass = prMatrix3Concat(&fromTexels, &projection.layerToTarget),
        .projection = &projection,
    });
}

void walkLayer(Walk& w, PrDrawItem item) {
    // A keyed layer plays with the play's values, within bounds that hold what its children draw as the play places the
    // keyed layers inside it.
    const PrDrawTransform* transform = nullptr;
    PrDrawLayer layer = drawLayerReach(keyedOf(w), w.list, item, &transform);
    layer.opacity = prF32Clamp(layer.opacity, 0, 1);
    // A layer of no opacity draws nothing.
    if (!(layer.opacity > 0))
        return;
    const DrawSpace outerSpace = w.space;
    if (transform != nullptr) {
        w.space = drawSpacePush(&outerSpace, transform);
        if (w.space.degenerate) {
            w.space = outerSpace;
            return;
        }
    }
    const DrawStreamClip outer = w.clip;
    if (layer.clip != nullptr)
        pushClip(w, *layer.clip);
    // A projected layer draws flat in its plane.
    if (layer.projection != nullptr) {
        if (!prIRectIsEmpty(w.clip.box))
            drawProjected(w, item, layer, w.clip.box);
        w.clip = outer;
        w.space = outerSpace;
        return;
    }
    if (layer.filter != nullptr || layer.backdrop != nullptr) {
        // A filter or a backdrop that turns with its space, or reaches too far for its resolution, draws in a space of
        // its own.
        const PrAffine2& affine = w.space.affine;
        const bool turned = !(affine.b == 0 && affine.c == 0);
        const int32_t reach = max(layer.filter != nullptr ? drawFilterReach(layer.filter, affine) : 0,
            layer.backdrop != nullptr ? drawFilterReach(layer.backdrop, affine) : 0);
        const float resolution = drawLayerResolution(float(reach));
        if (!prIRectIsEmpty(w.clip.box) && (turned || resolution < 1))
            drawLocal(w, item, layer, w.clip.box, prAffine2MaxScale(affine) * resolution);
        else if (!prIRectIsEmpty(w.clip.box))
            drawFiltered(w, item, layer, w.clip.box);
        w.clip = outer;
        w.space = outerSpace;
        return;
    }
    // The layer covers what shows of its result.
    PrIRect box = w.clip.box;
    const PrDrawListFlags inside = insideOf(item);
    PrRect area{};
    if (prDrawLayerResultArea(&layer, &area)) {
        const PrRect device = prAffine2MapRect(w.space.affine, area);
        if (prRectIsFinite(device))
            box = prIRectIntersect(box, prIRectRoundOut(device));
    }
    if (!prIRectIsEmpty(box)) {
        // An opaque layer draws straight into the surface drawn into, unless it composites as a group that the clips
        // cut in part, which they would cut once for each of its contents that overlap, or isolates contents that read,
        // add to or write what lies beneath them, or holds a backdrop that reads no farther than it; a translucent one
        // does too, faded, where it paints one fill.
        uint32_t paints = 0;
        const bool layers = (w.planner.reference & PrDrawPlanReferenceFlag_Layers) != 0;
        const bool grouped = layer.isolated || layer.clip != nullptr;
        bool direct = false;
        const bool reads = (inside &
            (PrDrawListFlag_ReadsDestination | PrDrawListFlag_Adds | PrDrawListFlag_WritesPixels)) != 0;
        const bool backdrops = (inside & PrDrawListFlag_ReadsBackdrop) != 0;
        if (layer.mask != nullptr || !blendOf(layer).plain() || (layer.isolated && reads) ||
                (backdrops && prDrawLayerIsBackdropRoot(&layer)) || layer.knockout || w.knockout)
            direct = false;
        else if (layer.opacity >= 1)
            direct = !(grouped && clippedInPart(w.clip, box));
        else
            direct = fadable(prDrawItemChildren(item), paints);
        if (layers || !direct) {
            drawSurface(w, item, layer, box);
        } else {
            const float opacity = w.opacity;
            w.opacity *= layer.opacity;
            walkItems(w, prDrawItemChildren(item));
            w.opacity = opacity;
        }
    }
    w.clip = outer;
    w.space = outerSpace;
}

void walkItem(Walk& w, PrDrawItem item) {
    const PrDrawItemKind kind = prDrawItemKind(item);
    switch (kind) {
        case PrDrawItemKind_Region:
            return;
        case PrDrawItemKind_Mark:
            walkItems(w, prDrawItemChildren(item));
            return;
        case PrDrawItemKind_Embed: {
            const PrDrawItemEmbedDraw* embed = prDrawItemEmbed(item);
            if (!misses(w, prDrawItemFacts(item)))
                walkList(w, embed->list, embed->offset);
            return;
        }
        case PrDrawItemKind_Slot: {
            const PrDrawItemSlotDraw& slot = *prDrawItemSlot(item);
            const DrawPlayIndex* fill = w.play != nullptr ? drawPlaySlot(w.play, slot.key) : nullptr;
            if (fill == nullptr || fill->play->list == nullptr || misses(w, prDrawItemFacts(item)))
                return;
            const DrawStreamClip outer = w.clip;
            pushClip(w, PrDrawClip{.geometry = prDrawGeometryRect(slot.bounds)});
            const DrawPlayIndex* play = w.play;
            w.play = fill;
            walkList(w, fill->play->list, PrDVec2{0, 0});
            w.play = play;
            w.clip = outer;
            return;
        }
        case PrDrawItemKind_Transform:
        case PrDrawItemKind_Clip:
        case PrDrawItemKind_Scroll:
        case PrDrawItemKind_Layer:
            // A scope that nothing of shows is passed over whole; a leaf culls itself by what it draws.
            if (misses(w, prDrawItemFacts(item)))
                return;
            break;
        default: break;
    }
    switch (kind) {
        case PrDrawItemKind_Transform: {
            const DrawSpace outer = w.space;
            w.space = drawSpacePush(&outer, prDrawItemTransform(item));
            if (!w.space.degenerate)
                walkItems(w, prDrawItemChildren(item));
            w.space = outer;
            return;
        }
        case PrDrawItemKind_Clip: {
            const DrawStreamClip outer = w.clip;
            pushClip(w, prDrawItemClip(item));
            walkItems(w, prDrawItemChildren(item));
            w.clip = outer;
            return;
        }
        case PrDrawItemKind_Scroll: {
            const PrDrawValue* value = w.play != nullptr ? drawPlayValue(w.play, prDrawItemScroll(item)->key) : nullptr;
            const DrawSpace outer = w.space;
            if (value != nullptr && (value->flags & PrDrawValueFlag_Scroll) != 0 &&
                    (value->scroll.x != 0 || value->scroll.y != 0))
                w.space = drawSpaceMoved(&outer, PrDVec2{-value->scroll.x, -value->scroll.y});
            walkItems(w, prDrawItemChildren(item));
            w.space = outer;
            return;
        }
        case PrDrawItemKind_Layer:
            walkLayer(w, item);
            return;
        default: break;
    }
    // A leaf composites by its operator after its blend mode, bounded to what it covers.
    w.blend = Blend{.composite = prDrawItemComposite(item), .blendMode = prDrawItemBlendMode(item)};
    switch (kind) {
        case PrDrawItemKind_Shape: drawShape(w, item); break;
        case PrDrawItemKind_Glyphs: drawGlyphs(w, item); break;
        case PrDrawItemKind_Border: drawBorder(w, item); break;
        case PrDrawItemKind_Shadow: drawShadow(w, item); break;
        case PrDrawItemKind_Image: drawImage(w, item); break;
        case PrDrawItemKind_Decoration: drawDecoration(w, item); break;
        case PrDrawItemKind_Pixels: drawPixels(w, item); break;
        default: PR_ASSERT(false && "a scope or a leaf that draws nothing"); break;
    }
    w.blend = kPlain;
}

void walkItems(Walk& w, PrDrawItems items) {
    for (PrDrawItem item : items)
        walkItem(w, item);
}

// The flags of a pass of the stream into surface `index`: the target's draws while the frame renders, a page of the
// color atlas keeps what it holds where the pass does not draw, and every other surface begins clear in its `first`
// pass, which a pass that goes on where a read ended it follows (partialOf); the host first draws what lies beneath the
// target into the surface `beneath`, plus one.
PrDrawPassFlags passFlags(const PrDrawPlanSurface& surface, uint32_t index, bool first, uint32_t beneath) {
    if (index == 0)
        return PrDrawPassFlag_Render;
    const bool page = surface.kind == PrDrawSurfaceKind_Kept && surface.cause == PrDrawSurfaceCause_Glyphs;
    if (page || !first)
        return 0;
    return PrDrawPassFlags(PrDrawPassFlag_Clear | (index + 1 == beneath ? PrDrawPassFlag_Beneath : 0));
}

} // namespace

void drawPlan(DrawPlanner* planner, DrawPlanStorage* storage, DrawKeptTable* kept, const DrawPlanDesc& desc) {
    const PrDrawPlay* play = desc.play;
    const DrawPart* part = play == nullptr ? desc.part : nullptr;
    DrawPlanStorage& p = *storage;
    DrawStream& stream = p.stream;
    stream.clear();
    stream.flags = planner->streamFlags;
    if ((planner->reference & PrDrawPlanReferenceFlag_Boxes) != 0)
        stream.flags &= ~DrawStreamFlag_Occlude;
    p.stats = PrDrawStats{};
    const DrawPlayIndex* index = play != nullptr ? drawPlaysBegin(&planner->plays, play) : nullptr;
    PrDrawListFlags flags = 0;
    if (index != nullptr)
        flags = index->flags;
    else if (part != nullptr)
        flags = prDrawListFacts(part->list).flags;
    const PrIRect whole{0, 0, int32_t(desc.extent.x), int32_t(desc.extent.y)};
    p.surfaces.clear();
    p.views.clear();
    p.passes.clear();
    p.reads.clear();
    p.slots.clear();
    p.steps.clear();
    p.stepData.clear();
    p.releases.clear();
    drawPlanReleaseTextures(p);
    p.streamOrder.clear();
    p.streamSteps.clear();
    p.streamSnapshots.clear();
    // A blur's kernel is kept in the plan's step data, once for the plan.
    planner->kernels.clear();
    p.streamSurfaces.clear();
    p.streamSurfaces.push(0);
    p.unsettled = false;
    p.surfaces.push(PrDrawPlanSurface{
        .box = whole,
        .kind = PrDrawSurfaceKind_Target,
        .format = PrDrawSurfaceFormat_Target,
        .flags = PrDrawSurfaceFlag_Drawn,
        .cause = PrDrawSurfaceCause_Root,
    });
    planner->streamTargets.clear();
    planner->streamTargets.push(DrawStreamTarget{});
    Walk w{
        .planner = *planner,
        .storage = p,
        .kept = *kept,
        .stream = stream,
        .targets = planner->streamTargets,
        .space = part != nullptr ? part->space : drawSpaceFromDAffine2(prDAffine2Identity()),
        .target = part != nullptr ? part->target : prAffine2Identity(),
        .clip = DrawStreamClip{.rect = prRectFromIRect(whole), .box = whole},
        .opacity = 1,
        .blend = kPlain,
        .format = desc.format,
        .rounds = desc.format != PrPixelFormat_RgbaF16,
        .play = index,
        .list = part != nullptr ? part->list : nullptr,
        .beneath = desc.beneath,
        .stats = p.stats,
    };
    const uint64_t rasterized = drawAtlasInfo(planner->atlas).rasterizations;
    drawAtlasBegin(planner->atlas, desc.keepPages);
    drawRampsBegin(planner->ramps);
    drawGlyphCacheBegin(planner->glyphs);
    drawRetainedBegin(*planner);
    drawKeyedScopesBegin(planner->keyed);
    ++kept->prepare;
    if (kept->colors != nullptr)
        drawColorAtlasBegin(kept->colors, *kept, (planner->reference & PrDrawPlanReferenceFlag_Redraw) != 0);
    planner->keptDrawn.clear();
    // The play's list, or the part's items. One that reads what lies beneath, or reads the destination where the
    // executor reads none, draws into a surface of its own, which the target's pass composites.
    auto walked = [&] {
        if (part != nullptr)
            walkItems(w, part->items);
        else if (play != nullptr && play->list != nullptr)
            walkList(w, play->list, PrDVec2{0, 0});
    };
    const bool snapshots = (planner->capabilities.flags & PrDrawExecutorFlag_ReadsDestination) == 0 &&
        (flags & PrDrawListFlag_ReadsDestination) != 0;
    if ((flags & PrDrawListFlag_ReadsBackdrop) != 0 || snapshots) {
        const uint32_t root = surfaceAdd(w, whole, PrDrawSurfaceFormat_Target, PrDrawSurfaceCause_Root);
        const Entered entered = enterSurface(w, root, w.space);
        w.targets.last().root = true;
        walked();
        leaveSurface(w, entered);
        compositeView(w, viewAdd(w, root), whole, 1, kArrayMissing, kPlain);
    } else {
        walked();
    }
    for (const DrawKeptDrawn& drawn : planner->keptDrawn) {
        if (drawn.key != 0)
            drawKeptAdd(*kept, p, drawn.key, drawn.texels, drawn.first, drawn.end, drawn.place);
    }
    p.unsettled = w.unsettled;
    resolveImages(stream, p);
    drawStreamFinish(stream);
    // A group that an opaque instance hid whole draws nothing: at least one draw.
    p.stats.plan.occluded += stream.occluded;
    p.stats.plan.draws -= stream.occluded < p.stats.plan.draws ? stream.occluded : p.stats.plan.draws;
    // The plan: a pass for each of the stream's and for each pass of steps, each after the passes that draw what it
    // reads, and the target's last, which draws while the frame renders. A pass of the stream reads the surfaces of the
    // views of the slots added in it, and the last of the passes that read a pass's slots reads those of all of them,
    // so that each lives until the last that may read it.
    p.streamOrder.push(0);
    const uint32_t passCount = stream.passes.count;
    // The stream's slots by the pass that holds them, and by the pass they were added in, each in the order added.
    RawArray<uint32_t> heldAt, held, addedAt, added;
    auto bucket = [&](RawArray<uint32_t>& at, RawArray<uint32_t>& slots, auto passOf) {
        at.resize(passCount + 1);
        for (uint32_t& n : at)
            n = 0;
        for (const DrawStreamSlotEntry& slot : stream.slots)
            ++at.data[passOf(slot) + 1];
        for (uint32_t i = 0; i < passCount; ++i)
            at.data[i + 1] += at.data[i];
        slots.resize(stream.slots.count);
        for (uint32_t i = 0; i < stream.slots.count; ++i)
            slots.data[at.data[passOf(stream.slots.data[i])]++] = i;
        for (uint32_t i = passCount; i > 0; --i)
            at.data[i] = at.data[i - 1];
        at.data[0] = 0;
    };
    bucket(heldAt, held, [](const DrawStreamSlotEntry& slot) { return slot.pass; });
    bucket(addedAt, added, [](const DrawStreamSlotEntry& slot) { return slot.added; });
    // Where each pass's slots lie in the plan's, once given, and the last pass that reads them.
    RawArray<uint32_t> placedAt, lastReader;
    placedAt.resize(passCount);
    lastReader.resize(passCount);
    for (uint32_t i = 0; i < passCount; ++i)
        placedAt.data[i] = kArrayMissing;
    for (uint32_t entry : p.streamOrder) {
        if ((entry & kDrawStreamSteps) == 0)
            lastReader.data[stream.passes.data[entry].slots] = entry;
    }
    // The pass that last read each surface, plus one, which keeps a pass's reads distinct.
    RawArray<uint32_t> readBy;
    readBy.resize(p.surfaces.count);
    for (uint32_t& by : readBy)
        by = 0;
    // Whether a pass has drawn into each surface yet, by the surface's firstPass, which the passes then set.
    for (PrDrawPlanSurface& made : p.surfaces)
        made.firstPass = 0xffffffffu;
    for (uint32_t entry : p.streamOrder) {
        if ((entry & kDrawStreamSteps) != 0) {
            p.passes.push(p.streamSteps.data[entry & ~kDrawStreamSteps]);
            continue;
        }
        const uint32_t pass = entry;
        const DrawStreamPass& drawn = stream.passes.data[pass];
        const uint32_t surface = p.streamSurfaces.data[pass];
        const uint32_t holder = drawn.slots;
        const uint32_t firstRead = p.reads.count;
        if (placedAt.data[holder] == kArrayMissing) {
            placedAt.data[holder] = p.slots.count;
            for (uint32_t i = heldAt.data[holder]; i < heldAt.data[holder + 1]; ++i)
                p.slots.push(stream.slots.data[held.data[i]].view);
        }
        const uint32_t stamp = uint32_t(p.passes.count) + 1;
        auto read = [&](uint32_t surface) {
            if (readBy.data[surface] != stamp) {
                readBy.data[surface] = stamp;
                p.reads.push(surface);
            }
        };
        auto readSlot = [&](uint32_t slot) {
            for (uint32_t view = stream.slots.data[slot].view; view != kArrayMissing;) {
                const PrDrawPlanView& v = p.views.data[view];
                if (v.surface != 0)
                    read(v.surface - 1);
                view = v.under != 0 ? v.under - 1 : kArrayMissing;
            }
        };
        if (lastReader.data[holder] == pass) {
            for (uint32_t i = heldAt.data[holder]; i < heldAt.data[holder + 1]; ++i)
                readSlot(held.data[i]);
        } else {
            for (uint32_t i = addedAt.data[pass]; i < addedAt.data[pass + 1]; ++i)
                readSlot(added.data[i]);
        }
        // Its draws that read the destination read its snapshot, where the executor reads none.
        const uint32_t snapshot = pass < p.streamSnapshots.count ? p.streamSnapshots.data[pass] : 0;
        if (snapshot != 0)
            read(p.views.data[snapshot - 1].surface - 1);
        p.passes.push(PrDrawPlanPass{
            .id = ++planner->nextPass,
            .stream = pass,
            .firstSlot = placedAt.data[holder],
            .slotCount = stream.passes.data[holder].slotCount,
            .surface = surface,
            .box = prIRectIntersect(drawn.bounds, p.surfaces.data[surface].box),
            .snapshot = snapshot,
            .firstRead = firstRead,
            .readCount = p.reads.count - firstRead,
            .kind = PrDrawPassKind_Draw,
            .flags = passFlags(p.surfaces.data[surface], surface, p.surfaces.data[surface].firstPass == 0xffffffffu,
                w.beneathDrawn),
        });
        p.surfaces.data[surface].firstPass = 0;
    }
    heldAt.reset();
    held.reset();
    addedAt.reset();
    added.reset();
    placedAt.reset();
    lastReader.reset();
    readBy.reset();
    // Each surface's passes, from the first that draws into it to the last that reads it, and the surfaces' counts.
    for (PrDrawPlanSurface& made : p.surfaces) {
        made.firstPass = 0xffffffffu;
        made.lastPass = 0;
    }
    auto use = [&](uint32_t surface, uint32_t pass) {
        PrDrawPlanSurface& made = p.surfaces.data[surface];
        made.firstPass = min(made.firstPass, pass);
        made.lastPass = max(made.lastPass, pass);
    };
    for (uint32_t i = 0; i < p.passes.count; ++i) {
        const PrDrawPlanPass& pass = p.passes.data[i];
        use(pass.surface, i);
        for (uint32_t r = 0; r < pass.readCount; ++r)
            use(p.reads.data[pass.firstRead + r], i);
    }
    for (uint32_t i = 0; i < p.surfaces.count; ++i) {
        PrDrawPlanSurface& made = p.surfaces.data[i];
        if (made.firstPass == 0xffffffffu)
            made.firstPass = 0;
        if (i == 0)
            continue;
        const bool drawn = (made.flags & PrDrawSurfaceFlag_Drawn) != 0;
        if (made.kind == PrDrawSurfaceKind_Kept)
            ++(drawn ? p.stats.plan.keptSurfacesDrawn : p.stats.plan.keptSurfaces);
        if (!drawn)
            continue;
        const uint64_t pixels = uint64_t(prIRectArea(made.box));
        ++p.stats.plan.surfaces;
        p.stats.plan.surfacePixels += pixels;
        ++p.stats.plan.surfaceCauses[made.cause].count;
        p.stats.plan.surfaceCauses[made.cause].pixels += pixels;
    }
    drawKeptEvict(*kept, p, planner->surfaceBudget);
    p.stats.keptTexels = kept->texels;
    p.pages.resize(drawAtlasInfo(planner->atlas).pageCount);
    p.pageMask = drawAtlasEnd(planner->atlas, p.pages.data);
    p.stats.atlasRasterized = uint32_t(drawAtlasInfo(planner->atlas).rasterizations - rasterized);
    p.stats.plan.passes = p.passes.count;
    PrDrawPlan& plan = p.plan;
    plan = PrDrawPlan{
        .extent = desc.extent,
        .format = desc.format,
        .surfaces = p.surfaces.data,
        .surfaceCount = p.surfaces.count,
        .viewCount = p.views.count,
        .views = p.views.data,
        .passes = p.passes.data,
        .passCount = p.passes.count,
        .readCount = p.reads.count,
        .reads = p.reads.data,
        .stream = &p.stream,
        .slotCount = p.slots.count,
        .slots = p.slots.data,
        .steps = p.steps.data,
        .stepCount = p.steps.count,
        .stepDataCount = p.stepData.count,
        .stepData = p.stepData.data,
        .pages = p.pages.data,
        .pageCount = p.pages.count,
        .releaseCount = p.releases.count,
        .releases = p.releases.data,
        .counts = p.stats.plan,
    };
}

DrawPlanRefresh drawPlanRefresh(DrawPlanner* planner, DrawPlanStorage* storage) {
    DrawPlanStorage& p = *storage;
    bool changed = false;
    for (const DrawPlanTexture& t : p.textures) {
        if (drawTextureHolds(t.texture, t.changes))
            continue;
        if (t.kept)
            return DrawPlanRefresh_Stale;
        changed = true;
    }
    if (!changed)
        return DrawPlanRefresh_Same;
    // Each texture that changed, read again, and the images that sample it resolved again.
    RawArray<bool>& renewed = planner->renewed;
    renewed.resize(p.textures.count);
    for (uint32_t i = 0; i < p.textures.count; ++i) {
        DrawPlanTexture& t = p.textures.data[i];
        renewed.data[i] = !drawTextureHolds(t.texture, t.changes);
        if (!renewed.data[i])
            continue;
        if (t.device != nullptr)
            prGpuTextureRelease(t.device, t.view.texture);
        t.device = prTextureHold(t.texture, &t.view);
        t.changes = t.view.changes;
        t.animates = (prTextureFlags(t.texture) & PrTextureFlag_Animates) != 0;
    }
    RawArray<PrDrawStreamImage>& images = p.stream.images.images;
    RawArray<bool>& resolved = planner->resolved;
    resolved.resize(images.count);
    for (uint32_t i = 0; i < images.count; ++i) {
        PrDrawStreamImage& image = images.data[i];
        const uint64_t key = uint64_t(reinterpret_cast<uintptr_t>(image.texture));
        const uint32_t at = p.textureIndex.find(key, [&](uint32_t k) {
            return uint64_t(reinterpret_cast<uintptr_t>(p.textures.data[k].texture));
        });
        PR_ASSERT(at != kHashMissing && "the plan read each texture that its images sample");
        resolved.data[i] = renewed.data[at];
        if (resolved.data[i])
            resolveImage(image, p.textures.data[at]);
    }
    // A pass that samples an image resolved again draws as a pass of its own.
    for (PrDrawPlanPass& pass : p.passes) {
        if (pass.kind != PrDrawPassKind_Draw)
            continue;
        PrDrawStreamPassData data;
        prDrawStreamPass(&p.stream, pass.stream, &data);
        for (uint32_t k = 0; k < data.imageCount; ++k) {
            if (resolved.data[data.images[k]]) {
                pass.id = ++planner->nextPass;
                break;
            }
        }
    }
    return DrawPlanRefresh_Resolved;
}

} // namespace pr_impl
