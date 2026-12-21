// Pictures: drawing recorded once and never changed.

#include "pr/draw_picture.h"
#include "draw/src/draw_picture.h"

#include "pr/align.h"
#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/atomic.h"
#include "pr/bitset.h"
#include "pr/draw_filter.h"
#include "pr/float.h"
#include "pr/float16.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/vec.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_filter.h"
#include "draw/src/draw_keyed.h"
#include "draw/src/draw_projection.h"

namespace pr_impl {

namespace {

constexpr uint32_t align8(size_t size) {
    return uint32_t(alignUp(size, 8));
}

// ---------------------------------------------------------------------------------------------------------------------
// Pictures and recorders

Atomic<uint64_t> nextId;

// ---------------------------------------------------------------------------------------------------------------------
// Releasing references

void releasePath(void* PR_NULLABLE path) {
    prPathDestroy(static_cast<PrPath*>(path));
}

void releaseFont(void* PR_NULLABLE font) {
    prFontRelease(static_cast<const PrFont*>(font));
}

void releaseFilter(void* PR_NULLABLE filter) {
    prDrawFilterRelease(static_cast<const PrDrawFilter*>(filter));
}

void releasePicture(void* PR_NULLABLE picture) {
    prDrawPictureRelease(static_cast<const PrDrawPicture*>(picture));
}

void releaseTexture(void* PR_NULLABLE texture) {
    prTextureRelease(static_cast<const PrTexture*>(texture));
}

// ---------------------------------------------------------------------------------------------------------------------
// Storage

// Grows the block to hold `bytes` more, and moves the pointers into it with it.
void reserve(DrawRecorder* r, uint32_t bytes) {
    if (bytes <= r->capacity - r->used)
        return;
    uint32_t capacity = r->capacity * 2 > r->used + bytes ? r->capacity * 2 : r->used + bytes;
    uintptr_t old = reinterpret_cast<uintptr_t>(r->data);
    r->data = static_cast<uint8_t*>(prMemoryRealloc(r->data, capacity));
    r->capacity = capacity;
    uintptr_t moved = reinterpret_cast<uintptr_t>(r->data) - old;
    if (moved == 0)
        return;
    for (uint32_t at : r->fixups) {
        uintptr_t pointer = 0;
        prMemCopy(&pointer, r->data + at, sizeof pointer);
        pointer += moved;
        prMemCopy(r->data + at, &pointer, sizeof pointer);
    }
}

// Appends one record of a size known in advance, so that the pointers into it stay valid while it is written.
struct Writer {
    DrawRecorder* recorder;
    uint32_t start;
    uint32_t cursor;
    uint32_t end;

    PrDrawRecord* record() const { return reinterpret_cast<PrDrawRecord*>(recorder->data + start); }

    template <typename T>
    T* place(uint32_t count = 1) {
        T* at = reinterpret_cast<T*>(recorder->data + cursor);
        cursor += align8(sizeof(T) * size_t(count));
        PR_ASSERT(cursor <= end);
        return at;
    }

    uint32_t offset(const void* at) const {
        return uint32_t(static_cast<const uint8_t*>(at) - recorder->data);
    }

    // Points `field`, a pointer in the record, at `target`, which is in the block too.
    template <typename T, typename U>
    void point(T*& field, U* target) {
        field = target;
        recorder->fixups.push(offset(&field));
    }
};

Writer beginRecord(DrawRecorder* r, PrDrawItemKind kind, uint32_t bytes) {
    reserve(r, bytes);
    ++r->walkItems;
    ++r->ownItems;
    Writer w{.recorder = r, .start = r->used, .cursor = r->used, .end = r->used + bytes};
    r->used += bytes;
    *w.place<PrDrawRecord>() = PrDrawRecord{.kind = kind, .size = bytes};
    return w;
}

void setCompositing(PrDrawRecord* record, PrDrawComposite composite, PrDrawBlendMode blendMode, PrDrawEdges edges) {
    record->composite = composite;
    record->blend = PrDrawRecordFlags(blendMode | edges << 5);
}

void hold(DrawRecorder* r, void (*release)(void* PR_NULLABLE), const void* PR_NULLABLE context) {
    r->resources.push(DrawResource{.release = release, .context = const_cast<void*>(context)});
}

// ---------------------------------------------------------------------------------------------------------------------
// Awaited asks

bool asksEqual(const PrTextureCacheAsk& a, const PrTextureCacheAsk& b) {
    return a.flags == b.flags && a.values == b.values && a.alpha == b.alpha && a.channels == b.channels &&
        a.priority == b.priority && a.detail == b.detail;
}

const PrDrawAwaited* awaitedOf(const PrDrawPicture* picture) {
    const uint8_t* start = reinterpret_cast<const uint8_t*>(picture);
    return reinterpret_cast<const PrDrawAwaited*>(start + picture->end + sizeof(DrawResource) * picture->resourceCount);
}

// ---------------------------------------------------------------------------------------------------------------------
// Reached items

const DrawReach* reachOf(const PrDrawPicture* picture) {
    return reinterpret_cast<const DrawReach*>(awaitedOf(picture) + picture->awaitedCount);
}

// Returns a picture's priority in a sample: its items over a uniform hash of its id in (0, 1].
double reachPriority(const DrawReach& r) {
    double u = double((prHashMixKeys(r.id, 0x5ea7c4) >> 11) + 1) * 0x1p-53;
    return double(r.items) / u;
}

// Adds a picture to a sample, unless the sample holds it, and keeps the kDrawReachKept of the highest priority.
void reachAdd(RawArray<DrawReach>& sample, const DrawReach& added) {
    for (const DrawReach& r : sample) {
        if (r.id == added.id)
            return;
    }
    sample.push(added);
    if (sample.count <= kDrawReachKept)
        return;
    uint32_t lowest = 0;
    for (uint32_t i = 1; i < sample.count; ++i) {
        if (reachPriority(sample.data[i]) < reachPriority(sample.data[lowest]))
            lowest = i;
    }
    sample.data[lowest] = sample.last();
    sample.pop();
}

// Adds what a picture reaches to a sample.
void reachMerge(RawArray<DrawReach>& sample, const PrDrawPicture* picture) {
    if (picture->reachCount == 0) {
        reachAdd(sample, DrawReach{.id = picture->id, .items = picture->walkItems});
        return;
    }
    const DrawReach* reach = reachOf(picture);
    for (uint32_t i = 0; i < picture->reachCount; ++i)
        reachAdd(sample, reach[i]);
}

// Returns the distinct items of the pictures that a sample was taken of: their sum, if it holds them all, and otherwise
// each sampled picture's items or the threshold, whichever is more.
uint64_t reachEstimate(const RawArray<DrawReach>& sample) {
    uint64_t sum = 0;
    if (sample.count < kDrawReachKept) {
        for (const DrawReach& r : sample)
            sum += r.items;
        return sum;
    }
    uint32_t lowest = 0;
    for (uint32_t i = 1; i < sample.count; ++i) {
        if (reachPriority(sample.data[i]) < reachPriority(sample.data[lowest]))
            lowest = i;
    }
    double threshold = reachPriority(sample.data[lowest]);
    double estimate = 0;
    for (uint32_t i = 0; i < sample.count; ++i) {
        if (i != lowest)
            estimate += prF64Max(double(sample.data[i].items), threshold);
    }
    return estimate < 1.8e19 ? uint64_t(estimate) : ~uint64_t(0);
}

void releaseAwaited(const PrDrawAwaited* PR_NULLABLE awaited, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        prTextureSourceRelease(awaited[i].source);
}

// Adds an ask to those that the picture being recorded awaits, unless it is among them.
void await(DrawRecorder* r, const PrDrawAwaited& awaited) {
    for (const PrDrawAwaited& other : r->awaited) {
        if (other.source == awaited.source && asksEqual(other.ask, awaited.ask))
            return;
    }
    prTextureSourceRetain(awaited.source);
    r->awaited.push(awaited);
}

// Adds what `picture`, which the picture being recorded plays or samples, awaits.
void awaitPicture(DrawRecorder* r, const PrDrawPicture* picture) {
    const PrDrawAwaited* awaited = awaitedOf(picture);
    for (uint32_t i = 0; i < picture->awaitedCount; ++i)
        await(r, awaited[i]);
}

// ---------------------------------------------------------------------------------------------------------------------
// Facts

bool writesPixels(const PrDrawPictureFacts& facts) {
    return (facts.flags & PrDrawPictureFlag_WritesPixels) != 0;
}

// Returns the facts of what `facts` describes, cut to `clip`. Written pixels are not cut.
PrDrawPictureFacts clipped(PrDrawPictureFacts facts, PrRect clip) {
    facts.regions = prRectIntersect(facts.regions, clip);
    if (facts.unbounded && !writesPixels(facts)) {
        facts.unbounded = false;
        facts.bounds = clip;
        facts.reach = 0;
        return facts;
    }
    PrRect cut = prRectIntersect(facts.bounds, clip);
    if (!prRectIsEmpty(cut)) {
        facts.bounds = cut;
    } else if (facts.reach > 0 && !prRectIsEmpty(facts.bounds)) {
        // What reaches past the bounds may still reach into the clip.
        facts.bounds = clip;
        facts.reach = 0;
    } else {
        facts.bounds = PrRect{0, 0, 0, 0};
        facts.reach = 0;
    }
    return facts;
}

// ---------------------------------------------------------------------------------------------------------------------
// Geometry

uint32_t polylineArrayBytes(const PrPathPolyline* polyline) {
    return align8(sizeof(PrVec2) * size_t(polyline->pointCount)) +
        align8(sizeof(uint32_t) * size_t(polyline->contourCount)) +
        align8(sizeof(uint64_t) * bitsetWords(polyline->contourCount));
}

// Returns the bytes of a geometry stored inline, with a polyline's arrays.
uint32_t inlineGeometryBytes(const PrDrawGeometry& geometry) {
    uint32_t bytes = align8(drawGeometryBytes(geometry.kind));
    if (geometry.kind == PrDrawGeometryKind_Polyline)
        bytes += polylineArrayBytes(geometry.polyline);
    return bytes;
}

PrPathPolyline* copyPolyline(Writer& w, const PrPathPolyline* polyline) {
    PrPathPolyline* copy = w.place<PrPathPolyline>();
    *copy = *polyline;
    uint32_t words = uint32_t(bitsetWords(polyline->contourCount));
    PrVec2* points = w.place<PrVec2>(polyline->pointCount);
    uint32_t* contours = w.place<uint32_t>(polyline->contourCount);
    uint64_t* closed = w.place<uint64_t>(words);
    prMemCopy(points, polyline->points, sizeof(PrVec2) * polyline->pointCount);
    prMemCopy(contours, polyline->contours, sizeof(uint32_t) * polyline->contourCount);
    prMemCopy(closed, polyline->closed, sizeof(uint64_t) * words);
    w.point(copy->points, points);
    w.point(copy->contours, contours);
    w.point(copy->closed, closed);
    copy->pointCapacity = copy->pointCount;
    copy->contourCapacity = copy->contourCount;
    return copy;
}

// Writes a geometry inline: the member of its union, a polyline and its arrays, or a clone of a path.
void writeGeometry(Writer& w, const PrDrawGeometry& geometry) {
    PrDrawRecord* record = w.record();
    record->geometry = PrDrawRecordFlags(record->geometry | geometry.kind |
        (geometry.rule == PrPathFillRule_EvenOdd ? PrDrawRecordFlag_EvenOdd : 0));
    if (geometry.kind == PrDrawGeometryKind_Polyline) {
        copyPolyline(w, geometry.polyline);
    } else if (geometry.kind == PrDrawGeometryKind_Path) {
        PrPath* clone = prPathClone(geometry.path);
        hold(w.recorder, releasePath, clone);
        *w.place<const PrPath*>() = clone;
    } else {
        uint32_t bytes = drawGeometryBytes(geometry.kind);
        prMemCopy(w.place<uint8_t>(bytes), &geometry.rect, bytes);
    }
}

// Returns the bytes of a geometry that is copied whole into a PrDrawGeometry of the record: a polyline's copy.
uint32_t geometryDataBytes(const PrDrawGeometry& geometry) {
    if (geometry.kind != PrDrawGeometryKind_Polyline)
        return 0;
    return align8(sizeof(PrPathPolyline)) + polylineArrayBytes(geometry.polyline);
}

// Makes `geometry`, a copy in the record, point at copies that the picture holds.
void holdGeometry(Writer& w, PrDrawGeometry& geometry) {
    if (geometry.kind == PrDrawGeometryKind_Polyline) {
        w.point(geometry.polyline, copyPolyline(w, geometry.polyline));
    } else if (geometry.kind == PrDrawGeometryKind_Path) {
        PrPath* clone = prPathClone(geometry.path);
        hold(w.recorder, releasePath, clone);
        geometry.path = clone;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Sources, brushes and strokes

// Takes a reference to what `source`, a copy in the record, draws from.
void holdSource(Writer& w, const PrDrawSource& source) {
    drawSourceRetain(source, &w.recorder->resources);
    if (source.kind == PrDrawSourceKind_Picture && source.picture != nullptr)
        awaitPicture(w.recorder, source.picture);
}

// Returns true if a brush paints anything: a gradient with stops, or an image brush with a valid source.
bool brushPaints(const PrDrawBrush& brush) {
    if (brush.kind == PrDrawBrushKind_Image)
        return prDrawSourceIsValid(brush.image.source);
    return brush.stops != nullptr && brush.stopCount != 0;
}

uint32_t brushDataBytes(const PrDrawBrush& brush) {
    return brush.stops != nullptr ? align8(sizeof(PrDrawColorStop) * size_t(brush.stopCount)) : 0;
}

uint32_t brushBytes(const PrDrawBrush& brush) {
    return align8(sizeof(PrDrawBrush)) + brushDataBytes(brush);
}

// Makes `brush`, a copy in the record, hold a copy of its stops and a reference to its source.
void holdBrush(Writer& w, PrDrawBrush& brush) {
    for (uint32_t i = 0; brush.stops != nullptr && i < brush.stopCount; ++i)
        PR_ASSERT(brush.stops[i].hint >= 0 && brush.stops[i].hint < 1);
    if (brush.stops != nullptr && brush.stopCount != 0) {
        PrDrawColorStop* stops = w.place<PrDrawColorStop>(brush.stopCount);
        prMemCopy(stops, brush.stops, sizeof(PrDrawColorStop) * brush.stopCount);
        w.point(brush.stops, stops);
    } else {
        brush.stops = nullptr;
        brush.stopCount = 0;
    }
    if (brush.kind == PrDrawBrushKind_Image)
        holdSource(w, brush.image.source);
}

// Returns true if two brushes have the same fields and stops. A brush has no padding, so its bytes compare.
bool brushesEqual(const PrDrawBrush& a, const PrDrawBrush& b) {
    uint32_t count = a.stops != nullptr ? a.stopCount : 0;
    if (count != (b.stops != nullptr ? b.stopCount : 0))
        return false;
    PrDrawBrush x = a;
    PrDrawBrush y = b;
    x.stops = nullptr;
    y.stops = nullptr;
    x.stopCount = count;
    y.stopCount = count;
    return prMemEquals(&x, &y, sizeof x) && (count == 0 || prMemEquals(a.stops, b.stops, sizeof(PrDrawColorStop) * count));
}

bool strokesEqual(const PrDrawStroke& a, const PrDrawStroke& b) {
    const PrPathStroke& x = a.shape;
    const PrPathStroke& y = b.shape;
    uint32_t dashes = x.dashes != nullptr ? x.dashCount : 0;
    uint32_t profile = x.profile != nullptr ? x.profileCount : 0;
    return a.align == b.align && x.width == y.width && x.miterLimit == y.miterLimit &&
        x.dashOffset == y.dashOffset && x.join == y.join && x.startCap == y.startCap && x.endCap == y.endCap &&
        x.dashCap == y.dashCap && x.zeroLengthDirection.x == y.zeroLengthDirection.x &&
        x.zeroLengthDirection.y == y.zeroLengthDirection.y &&
        dashes == (y.dashes != nullptr ? y.dashCount : 0) && profile == (y.profile != nullptr ? y.profileCount : 0) &&
        (dashes == 0 || prMemEquals(x.dashes, y.dashes, sizeof(float) * dashes)) &&
        (profile == 0 || prMemEquals(x.profile, y.profile, sizeof(PrPathWidthPoint) * profile));
}

uint32_t strokeBytes(const PrDrawStroke& stroke) {
    const PrPathStroke& s = stroke.shape;
    return align8(sizeof(PrDrawStroke)) + (s.dashes != nullptr ? align8(sizeof(float) * size_t(s.dashCount)) : 0) +
        (s.profile != nullptr ? align8(sizeof(PrPathWidthPoint) * size_t(s.profileCount)) : 0);
}

const PrDrawBrush* PR_NULLABLE lastBrush(const DrawRecorder* r) {
    return r->lastBrush != 0 ? reinterpret_cast<const PrDrawBrush*>(r->data + r->lastBrush) : nullptr;
}

const PrDrawStroke* PR_NULLABLE lastStroke(const DrawRecorder* r) {
    return r->lastStroke != 0 ? reinterpret_cast<const PrDrawStroke*>(r->data + r->lastStroke) : nullptr;
}

// Returns true if `brush` must be copied, because it differs from the brush copied last.
bool brushIsNew(const DrawRecorder* r, const PrDrawBrush& brush) {
    const PrDrawBrush* last = lastBrush(r);
    return last == nullptr || !brushesEqual(*last, brush);
}

bool strokeIsNew(const DrawRecorder* r, const PrDrawStroke& stroke) {
    const PrDrawStroke* last = lastStroke(r);
    return last == nullptr || !strokesEqual(*last, stroke);
}

// Returns the record's brush: the last copy, or a new copy if `copy` is set.
const PrDrawBrush* recordBrush(Writer& w, const PrDrawBrush& brush, bool copy) {
    if (copy) {
        PrDrawBrush* stored = w.place<PrDrawBrush>();
        *stored = brush;
        holdBrush(w, *stored);
        w.recorder->lastBrush = w.offset(stored);
    }
    return lastBrush(w.recorder);
}

const PrDrawStroke* recordStroke(Writer& w, const PrDrawStroke& stroke, bool copy) {
    if (copy) {
        PrDrawStroke* stored = w.place<PrDrawStroke>();
        *stored = stroke;
        PrPathStroke& shape = stored->shape;
        if (shape.dashes != nullptr && shape.dashCount != 0) {
            float* dashes = w.place<float>(shape.dashCount);
            prMemCopy(dashes, shape.dashes, sizeof(float) * shape.dashCount);
            w.point(shape.dashes, dashes);
        } else {
            shape.dashes = nullptr;
            shape.dashCount = 0;
        }
        if (shape.profile != nullptr && shape.profileCount != 0) {
            PrPathWidthPoint* profile = w.place<PrPathWidthPoint>(shape.profileCount);
            prMemCopy(profile, shape.profile, sizeof(PrPathWidthPoint) * shape.profileCount);
            w.point(shape.profile, profile);
        } else {
            shape.profile = nullptr;
            shape.profileCount = 0;
        }
        w.recorder->lastStroke = w.offset(stored);
    }
    return lastStroke(w.recorder);
}

// The paint of a painting leaf, decided before its record is written.
struct PaintPlan {
    PrDrawPaint paint;
    PrColor16 color;
    bool newBrush;
    bool newStroke;
    uint32_t bytes;             // the paint and the copies of its brush and stroke
};

// Plans the paint of a leaf, or returns false if the leaf cannot paint: its color has no alpha, or its brush paints
// nothing.
bool planPaint(const DrawRecorder* r, const PrDrawPaint& paint, PaintPlan* plan) {
    *plan = PaintPlan{.paint = paint, .color = paint.color, .bytes = align8(sizeof(PrDrawRecordPaint))};
    if (paint.brush != nullptr) {
        if (!brushPaints(*paint.brush))
            return false;
        plan->color = PR_COLOR16(1, 1, 1, paint.brush->opacity);
        plan->newBrush = brushIsNew(r, *paint.brush);
        if (plan->newBrush)
            plan->bytes += brushBytes(*paint.brush);
    }
    if (!(prFloat16ToFloat(plan->color.a) > 0))
        return false;
    if (paint.stroke != nullptr) {
        plan->newStroke = strokeIsNew(r, *paint.stroke);
        if (plan->newStroke)
            plan->bytes += strokeBytes(*paint.stroke);
    }
    return true;
}

// Writes the paint after the record, and returns it. Its brush and stroke are written by finishPaint, after the
// payload.
PrDrawRecordPaint* writePaint(Writer& w, const PaintPlan& plan) {
    PrDrawRecord* record = w.record();
    setCompositing(record, plan.paint.composite, plan.paint.blendMode, plan.paint.edges);
    PrDrawRecordPaint* paint = w.place<PrDrawRecordPaint>();
    *paint = PrDrawRecordPaint{.color = plan.color};
    return paint;
}

void finishPaint(Writer& w, PrDrawRecordPaint* paint, const PaintPlan& plan) {
    if (plan.paint.brush != nullptr) {
        const PrDrawBrush* brush = recordBrush(w, *plan.paint.brush, plan.newBrush);
        paint->brush = int32_t(w.offset(brush) - w.start);
    }
    if (plan.paint.stroke != nullptr) {
        const PrDrawStroke* stroke = recordStroke(w, *plan.paint.stroke, plan.newStroke);
        paint->stroke = int32_t(w.offset(stroke) - w.start);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Recording

DrawOpenScope& top(DrawRecorder* r) {
    return r->open.last();
}

// Adds the facts of the leaf just written to the scope that holds it.
void finishLeaf(DrawRecorder* r, const Writer& w) {
    PR_ASSERT(w.cursor == w.end);
    drawFactsMerge(top(r).children, prDrawItemFacts(PrDrawItem{w.record()}));
}

void openScope(DrawRecorder* r, uint32_t record, bool knockout) {
    uint32_t outer = r->open.count != 0 ? top(r).depth : 0;
    uint32_t depth = record != kDrawNoRecord ? outer + 1 : outer;
    bool over = (r->open.count != 0 && top(r).over) || depth > uint32_t(kPrDrawMaxDepth);
    if (!over)
        r->deepest = depth > r->deepest ? depth : r->deepest;
    r->open.push(DrawOpenScope{
        .record = record,
        .fixups = r->fixups.count,
        .resources = r->resources.count,
        .depth = depth,
        .knockout = knockout,
        .over = over,
    });
}

// Begins the record of a scope whose value takes `bytes`, and returns its writer, past its facts.
Writer beginScope(DrawRecorder* r, PrDrawItemKind kind, uint32_t bytes) {
    uint32_t own = align8(sizeof(PrDrawRecord)) + align8(sizeof(PrDrawRecordScope)) + bytes;
    Writer w = beginRecord(r, kind, own);
    *w.place<PrDrawRecordScope>() = PrDrawRecordScope{.children = own};
    return w;
}

// Removes the scope `open` and everything recorded in it, and releases what they reference.
void removeScope(DrawRecorder* r, const DrawOpenScope& open) {
    r->used = open.record;
    r->fixups.count = open.fixups;
    drawResourcesRelease(r->resources.data + open.resources, r->resources.count - open.resources);
    r->resources.count = open.resources;
    if (r->lastBrush >= open.record)
        r->lastBrush = 0;
    if (r->lastStroke >= open.record)
        r->lastStroke = 0;
}

// Releases what the picture being recorded references, and empties it.
void discard(DrawRecorder* r) {
    drawResourcesRelease(r->resources.data, r->resources.count);
    r->resources.clear();
    releaseAwaited(r->awaited.data, r->awaited.count);
    r->awaited.clear();
    r->fixups.clear();
    r->open.clear();
    r->used = kDrawPictureItems;
    r->lastBrush = 0;
    r->lastStroke = 0;
    r->deepest = 0;
    r->walkItems = 0;
    r->ownItems = 0;
    r->reach.clear();
    r->begun = false;
}

// Opens a layer scope, as prDrawPushLayer does, for a layer whose bounds may be left to its contents.
void openLayer(DrawRecorder* r, const PrDrawLayer* layer) {
    PR_ASSERT(r->begun);
    if (!prDrawLayerIsLayer(layer)) {
        openScope(r, kDrawNoRecord, false);
        return;
    }
    PR_ASSERT(layer->space == PrColorSpace_Srgb || layer->space == PrColorSpace_SrgbLinear);
    uint32_t bytes = align8(sizeof(PrDrawLayer));
    if (layer->projection != nullptr)
        bytes += align8(sizeof(PrMatrix4));
    if (layer->clip != nullptr)
        bytes += align8(sizeof(PrDrawClip)) + geometryDataBytes(layer->clip->geometry);
    if (layer->mask != nullptr)
        bytes += align8(sizeof(PrDrawMask)) + brushDataBytes(layer->mask->brush);
    Writer w = beginScope(r, PrDrawItemKind_Layer, bytes);
    PrDrawRecord* record = w.record();
    setCompositing(record, layer->composite, layer->blendMode, PrDrawEdges_Antialiased);
    PrDrawLayer* copy = w.place<PrDrawLayer>();
    *copy = *layer;
    // A filter that normalized to the contents filters nothing, and the layer only groups them, as a backdrop root.
    if (copy->filter != nullptr && prDrawFilterNodeCount(copy->filter) == 0) {
        copy->filter = nullptr;
        copy->isolated = true;
        copy->backdropRoot = true;
    }
    if (layer->projection != nullptr) {
        PrMatrix4* projection = w.place<PrMatrix4>();
        *projection = *layer->projection;
        w.point(copy->projection, projection);
    }
    if (layer->clip != nullptr) {
        PrDrawClip* clip = w.place<PrDrawClip>();
        *clip = *layer->clip;
        holdGeometry(w, clip->geometry);
        w.point(copy->clip, clip);
    }
    if (layer->mask != nullptr) {
        PrDrawMask* mask = w.place<PrDrawMask>();
        *mask = *layer->mask;
        holdBrush(w, mask->brush);
        w.point(copy->mask, mask);
    }
    const PrDrawFilter* filters[2] = {copy->filter, copy->backdrop};
    for (const PrDrawFilter* filter : filters) {
        if (filter == nullptr)
            continue;
        prDrawFilterRetain(filter);
        hold(r, releaseFilter, filter);
        const PrDrawFilterNode* nodes = prDrawFilterNodes(filter);
        for (uint32_t i = 0; i < prDrawFilterNodeCount(filter); ++i) {
            const PrDrawSource& source = nodes[i].image.source;
            if (nodes[i].kind == PrDrawFilterKind_Image && source.kind == PrDrawSourceKind_Picture)
                awaitPicture(r, source.picture);
        }
    }
    openScope(r, w.start, layer->knockout);
}

// Returns true if a shape of `geometry` filled has area.
bool hasArea(const PrDrawGeometry& g) {
    switch (g.kind) {
        case PrDrawGeometryKind_Rect: return !prRectIsEmpty(g.rect);
        case PrDrawGeometryKind_CornerRect: return !prRectIsEmpty(g.cornerRect.rect);
        case PrDrawGeometryKind_Ellipse: return g.ellipse.radii.x > 0 && g.ellipse.radii.y > 0;
        case PrDrawGeometryKind_Polyline:
            for (uint32_t i = 0; i < g.polyline->contourCount; ++i) {
                if (prPathPolylineContourEnd(g.polyline, i) - g.polyline->contours[i] >= 3)
                    return true;
            }
            return false;
        case PrDrawGeometryKind_Path: return true;
        default: return false;
    }
}

bool borderStylePaints(PrDrawBorderStyle style) {
    return style != PrDrawBorderStyle_None && style != PrDrawBorderStyle_Hidden;
}

// ---------------------------------------------------------------------------------------------------------------------
// Dump

void appendText(PrRawString* out, const char* text) {
    size_t size = 0;
    while (text[size] != 0)
        ++size;
    prRawStringAppend(out, PrStringView{text, size});
}

void appendNumbers(PrRawString* out, const float* values, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i) {
        char text[kPrF64TextMaxBytes + 1];
        text[0] = ' ';
        size_t size = prF32Format(values[i], text + 1);
        prRawStringAppend(out, PrStringView{text, size + 1});
    }
}

void appendNumber(PrRawString* out, float value) {
    appendNumbers(out, &value, 1);
}

void appendRect(PrRawString* out, PrRect rect) {
    float values[4] = {rect.left, rect.top, rect.right, rect.bottom};
    appendNumbers(out, values, 4);
}

void appendColor(PrRawString* out, const char* label, PrColor16 color) {
    PrColor c = prColorFromColor16(color);
    float values[4] = {c.r, c.g, c.b, c.a};
    appendText(out, label);
    appendNumbers(out, values, 4);
}

void appendCorners(PrRawString* out, const PrCorner* corners) {
    appendText(out, " corners");
    for (uint32_t i = 0; i < 4; ++i) {
        float values[3] = {corners[i].radii.x, corners[i].radii.y, corners[i].shape};
        appendNumbers(out, values, 3);
    }
}

void appendGeometry(PrRawString* out, const PrDrawGeometry& g) {
    switch (g.kind) {
        case PrDrawGeometryKind_Rect:
            appendText(out, " rect");
            appendRect(out, g.rect);
            break;
        case PrDrawGeometryKind_CornerRect:
            appendText(out, " corner-rect");
            appendRect(out, g.cornerRect.rect);
            appendCorners(out, g.cornerRect.corners);
            break;
        case PrDrawGeometryKind_Ellipse: {
            float values[4] = {g.ellipse.center.x, g.ellipse.center.y, g.ellipse.radii.x, g.ellipse.radii.y};
            appendText(out, " ellipse");
            appendNumbers(out, values, 4);
            break;
        }
        case PrDrawGeometryKind_Line: {
            float values[4] = {g.line.start.x, g.line.start.y, g.line.end.x, g.line.end.y};
            appendText(out, " line");
            appendNumbers(out, values, 4);
            break;
        }
        case PrDrawGeometryKind_Polyline: {
            const PrPathPolyline* p = g.polyline;
            appendText(out, " polyline");
            for (uint32_t i = 0; i < p->contourCount; ++i) {
                appendText(out, prPathPolylineContourIsClosed(p, i) ? " closed" : " open");
                for (uint32_t k = p->contours[i]; k < prPathPolylineContourEnd(p, i); ++k) {
                    float values[2] = {p->points[k].x, p->points[k].y};
                    appendNumbers(out, values, 2);
                }
            }
            break;
        }
        case PrDrawGeometryKind_Path: {
            constexpr const char* kVerbName[] = {" M", " L", " Q", " C", " Z"};
            constexpr uint32_t kVerbPoints[] = {1, 1, 2, 3, 0};
            const PrPathVerb* verbs = prPathVerbs(g.path);
            const PrVec2* points = prPathPoints(g.path);
            uint32_t next = 0;
            appendText(out, " path");
            for (uint32_t i = 0; i < prPathVerbCount(g.path); ++i) {
                appendText(out, kVerbName[verbs[i]]);
                for (uint32_t k = 0; k < kVerbPoints[verbs[i]]; ++k) {
                    float values[2] = {points[next + k].x, points[next + k].y};
                    appendNumbers(out, values, 2);
                }
                next += kVerbPoints[verbs[i]];
            }
            break;
        }
        default:
            break;
    }
    if ((g.kind == PrDrawGeometryKind_Polyline || g.kind == PrDrawGeometryKind_Path) &&
            g.rule == PrPathFillRule_EvenOdd)
        appendText(out, " evenodd");
}

void appendBrush(PrRawString* out, const PrDrawBrush* brush) {
    constexpr const char* kKind[] = {" linear", " radial", " conic", " diamond", " image"};
    appendText(out, " brush");
    appendText(out, kKind[brush->kind]);
    for (uint32_t i = 0; i < brush->stopCount; ++i) {
        appendText(out, " stop");
        appendNumber(out, brush->stops[i].offset);
        appendColor(out, "", brush->stops[i].color);
    }
}

void appendStroke(PrRawString* out, const PrDrawStroke* stroke) {
    constexpr const char* kJoin[] = {" miter", " miter-clip", " round", " bevel", " arcs"};
    constexpr const char* kCap[] = {" butt", " round", " square", " triangle"};
    constexpr const char* kAlign[] = {"", " inside", " outside"};
    const PrPathStroke& shape = stroke->shape;
    appendText(out, " stroke");
    float values[3] = {shape.width, shape.miterLimit, shape.dashOffset};
    appendNumbers(out, values, 3);
    appendText(out, kJoin[shape.join]);
    appendText(out, kCap[shape.startCap]);
    appendText(out, kCap[shape.endCap]);
    appendText(out, kCap[shape.dashCap]);
    if (shape.dashCount != 0) {
        appendText(out, " dashes");
        appendNumbers(out, shape.dashes, shape.dashCount);
    }
    if (shape.profileCount != 0) {
        appendText(out, " profile");
        for (uint32_t i = 0; i < shape.profileCount; ++i) {
            float point[3] = {shape.profile[i].position, shape.profile[i].left, shape.profile[i].right};
            appendNumbers(out, point, 3);
        }
    }
    appendText(out, kAlign[stroke->align]);
}

void appendCompositing(PrRawString* out, PrDrawItem item) {
    if (prDrawItemComposite(item) != PrDrawComposite_SourceOver) {
        appendText(out, " composite");
        appendNumber(out, float(prDrawItemComposite(item)));
    }
    if (prDrawItemBlendMode(item) != PrDrawBlendMode_Normal) {
        appendText(out, " blend");
        appendNumber(out, float(prDrawItemBlendMode(item)));
    }
    if (prDrawItemEdges(item) == PrDrawEdges_Aliased)
        appendText(out, " aliased");
    else if (prDrawItemEdges(item) == PrDrawEdges_Snapped)
        appendText(out, " snapped");
}

void appendPaint(PrRawString* out, PrDrawItem item) {
    if (prDrawItemStroke(item) != nullptr)
        appendStroke(out, prDrawItemStroke(item));
    if (prDrawItemBrush(item) != nullptr)
        appendBrush(out, prDrawItemBrush(item));
    appendColor(out, " color", prDrawItemColor(item));
    appendCompositing(out, item);
}

void appendSource(PrRawString* out, const PrDrawSource& source) {
    constexpr const char* kKind[] = {" none", " picture", " texture"};
    appendText(out, " source");
    appendText(out, kKind[source.kind]);
    appendRect(out, source.rect);
}

void dumpItems(PrRawString* out, PrDrawItems items, uint32_t depth);

void dumpItem(PrRawString* out, PrDrawItem item, uint32_t depth) {
    for (uint32_t i = 0; i < depth; ++i)
        appendText(out, "  ");
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Shape:
            appendText(out, "shape");
            appendGeometry(out, prDrawItemGeometry(item));
            appendPaint(out, item);
            break;
        case PrDrawItemKind_Glyphs: {
            const PrFontGlyphRun& run = prDrawItemGlyphs(item)->run;
            appendText(out, "glyphs");
            appendNumber(out, float(run.glyphCount));
            appendText(out, " size");
            appendNumber(out, run.size);
            appendText(out, " at");
            float origin[2] = {run.glyphs[0].position.x, run.glyphs[0].position.y};
            appendNumbers(out, origin, 2);
            appendPaint(out, item);
            break;
        }
        case PrDrawItemKind_Border: {
            const PrDrawBorder& border = (*prDrawItemBorder(item));
            appendText(out, "border");
            appendRect(out, border.shape.rect);
            for (const PrDrawBorderSide& side : border.sides) {
                appendText(out, " side");
                float values[2] = {side.width, float(side.style)};
                appendNumbers(out, values, 2);
                if (side.brush != nullptr)
                    appendBrush(out, side.brush);
                else
                    appendColor(out, "", side.color);
            }
            appendCompositing(out, item);
            break;
        }
        case PrDrawItemKind_Shadow: {
            const PrDrawShadow& s = (*prDrawItemShadow(item));
            appendText(out, s.kind == PrDrawShadowKind_Drop ? "drop-shadow" : "inner-shadow");
            appendRect(out, s.shape.rect);
            float values[4] = {s.offset.x, s.offset.y, s.sigma, s.spread};
            appendNumbers(out, values, 4);
            if (s.nonScaling)
                appendText(out, " non-scaling");
            appendPaint(out, item);
            break;
        }
        case PrDrawItemKind_Decoration: {
            const PrDrawDecoration& d = (*prDrawItemDecoration(item));
            appendText(out, "decoration");
            float values[5] = {d.origin.x, d.origin.y, d.length, d.thickness, float(d.style)};
            appendNumbers(out, values, 5);
            appendPaint(out, item);
            break;
        }
        case PrDrawItemKind_Image: {
            const PrDrawImageDraw& image = (*prDrawItemImage(item));
            appendText(out, "image");
            appendRect(out, image.destination);
            appendSource(out, image.source);
            if (image.slices != nullptr)
                appendText(out, " nine-slice");
            appendPaint(out, item);
            break;
        }
        case PrDrawItemKind_Pixels: {
            const PrDrawItemPixelsDraw& pixels = (*prDrawItemPixels(item));
            appendText(out, "pixels");
            float values[2] = {float(pixels.origin.x), float(pixels.origin.y)};
            appendNumbers(out, values, 2);
            appendSource(out, pixels.source);
            break;
        }
        case PrDrawItemKind_Embed: {
            const PrDrawItemEmbedDraw& embed = (*prDrawItemEmbed(item));
            appendText(out, "embed");
            float values[2] = {float(embed.offset.x), float(embed.offset.y)};
            appendNumbers(out, values, 2);
            appendText(out, "\n");
            dumpItems(out, prDrawPictureItems(embed.picture), depth + 1);
            return;
        }
        case PrDrawItemKind_Slot: {
            const PrDrawItemSlotDraw& slot = *prDrawItemSlot(item);
            appendText(out, "slot ");
            prRawStringAppendU64(out, slot.key, 10);
            appendRect(out, slot.bounds);
            break;
        }
        case PrDrawItemKind_Region:
            appendText(out, "region ");
            prRawStringAppendU64(out, prDrawItemRegion(item), 10);
            appendGeometry(out, prDrawItemGeometry(item));
            break;
        case PrDrawItemKind_Scroll: {
            const PrDrawItemScrollValue& scroll = *prDrawItemScroll(item);
            appendText(out, "scroll ");
            prRawStringAppendU64(out, scroll.key, 10);
            appendRect(out, scroll.range);
            break;
        }
        case PrDrawItemKind_Transform: {
            const PrDrawTransform& t = (*prDrawItemTransform(item));
            appendText(out, "transform");
            float values[6] = {
                float(t.affine.a), float(t.affine.b), float(t.affine.c), float(t.affine.d),
                float(t.affine.e), float(t.affine.f),
            };
            appendNumbers(out, values, 6);
            if (t.snap != 0) {
                appendText(out, " snap");
                appendNumber(out, float(t.snap));
            }
            break;
        }
        case PrDrawItemKind_Clip: {
            PrDrawClip clip = prDrawItemClip(item);
            appendText(out, "clip");
            appendGeometry(out, clip.geometry);
            if (clip.target)
                appendText(out, " target");
            appendCompositing(out, item);
            break;
        }
        case PrDrawItemKind_Layer: {
            const PrDrawLayer& l = (*prDrawItemLayer(item));
            appendText(out, "layer");
            appendRect(out, l.bounds);
            if (l.key != 0) {
                appendText(out, " key ");
                prRawStringAppendU64(out, l.key, 10);
            }
            if (l.opacity < 1) {
                appendText(out, " opacity");
                appendNumber(out, l.opacity);
            }
            appendCompositing(out, item);
            if (l.space != PrColorSpace_Srgb)
                appendText(out, " linear");
            const char* const names[] = {" projection", " filter", " backdrop", " clip", " mask"};
            const bool has[] = {
                l.projection != nullptr, l.filter != nullptr, l.backdrop != nullptr,
                l.clip != nullptr, l.mask != nullptr,
            };
            for (uint32_t i = 0; i < 5; ++i) {
                if (has[i])
                    appendText(out, names[i]);
            }
            if (l.isolated)
                appendText(out, " isolated");
            if (l.knockout)
                appendText(out, " knockout");
            if (l.backdropRoot)
                appendText(out, " backdrop-root");
            break;
        }
        case PrDrawItemKind_Mark: {
            appendText(out, "mark ");
            prRawStringAppendU64(out, prDrawItemMark(item), 10);
            break;
        }
    }
    appendText(out, "\n");
    if (prDrawItemIsScope(item))
        dumpItems(out, prDrawItemChildren(item), depth + 1);
}

void dumpItems(PrRawString* out, PrDrawItems items, uint32_t depth) {
    for (PrDrawItem item : items)
        dumpItem(out, item, depth);
}

} // namespace

uint32_t drawGeometryBytes(PrDrawGeometryKind kind) {
    switch (kind) {
        case PrDrawGeometryKind_Rect: return sizeof(PrRect);
        case PrDrawGeometryKind_CornerRect: return sizeof(PrCornerRect);
        case PrDrawGeometryKind_Ellipse: return sizeof(PrDrawGeometry::ellipse);
        case PrDrawGeometryKind_Line: return sizeof(PrDrawGeometry::line);
        case PrDrawGeometryKind_Polyline: return sizeof(PrPathPolyline);
        case PrDrawGeometryKind_Path: return sizeof(const PrPath*);
        default: return 0;
    }
}

void drawResourcesRelease(const DrawResource* PR_NULLABLE resources, uint32_t count) {
    for (uint32_t i = 0; i < count; ++i)
        resources[i].release(resources[i].context);
}

void drawSourceRetain(const PrDrawSource& source, RawArray<DrawResource>* resources) {
    if (source.kind == PrDrawSourceKind_Picture && source.picture != nullptr) {
        prDrawPictureRetain(source.picture);
        resources->push(DrawResource{.release = releasePicture, .context = const_cast<PrDrawPicture*>(source.picture)});
    } else if (source.kind == PrDrawSourceKind_Texture && source.texture != nullptr) {
        prTextureRetain(source.texture);
        resources->push(DrawResource{.release = releaseTexture, .context = const_cast<PrTexture*>(source.texture)});
    }
}

uint64_t drawNextId() {
    return nextId.fetchAdd(1) + 1;
}

void drawFactsMerge(PrDrawPictureFacts& into, const PrDrawPictureFacts& facts) {
    into.bounds = prRectUnion(into.bounds, facts.bounds);
    into.regions = prRectUnion(into.regions, facts.regions);
    into.reach = prF32Max(into.reach, facts.reach);
    into.unbounded = into.unbounded || facts.unbounded;
    into.flags = PrDrawPictureFlags(into.flags | facts.flags);
}

bool drawFactsPaint(const PrDrawPictureFacts& facts) {
    return !prRectIsEmpty(facts.bounds) || facts.unbounded || writesPixels(facts);
}

bool drawFactsHold(const PrDrawPictureFacts& facts) {
    return drawFactsPaint(facts) || (facts.flags & PrDrawPictureFlag_Regions) != 0;
}

PrDrawPictureFacts drawScrollFacts(PrRect range, const PrDrawPictureFacts& children) {
    PrDrawPictureFacts facts = children;
    facts.flags |= PrDrawPictureFlag_Keyed;
    // The content moves by minus each offset in the range.
    auto moved = [&](PrRect r) {
        return PrRect{r.left - range.right, r.top - range.bottom, r.right - range.left, r.bottom - range.top};
    };
    if (!prRectIsEmpty(facts.regions))
        facts.regions = prRectIsFinite(moved(facts.regions)) ? moved(facts.regions) : kDrawEverywhere;
    if (prRectIsEmpty(facts.bounds) || facts.unbounded)
        return facts;
    if (!prRectIsFinite(moved(facts.bounds)))
        facts.unbounded = true;
    else
        facts.bounds = moved(facts.bounds);
    return facts;
}

PrDrawPictureFacts drawTransformFacts(const PrDrawTransform& transform, const PrDrawPictureFacts& children) {
    PrDrawPictureFacts facts = children;
    PrAffine2 t = prAffine2FromDAffine2(transform.affine);
    double determinant = transform.affine.a * transform.affine.d - transform.affine.b * transform.affine.c;
    if (!(determinant != 0) || !prF64IsFinite(determinant) || !prF32IsFinite(t.e) || !prF32IsFinite(t.f)) {
        facts.bounds = PrRect{0, 0, 0, 0};
        facts.regions = PrRect{0, 0, 0, 0};
        facts.unbounded = writesPixels(children);
        return facts;
    }
    if (!prRectIsEmpty(facts.regions)) {
        facts.regions = prAffine2MapRect(t, facts.regions);
        if (!prRectIsFinite(facts.regions))
            facts.regions = kDrawEverywhere;
    }
    if (!prRectIsEmpty(facts.bounds)) {
        facts.bounds = prAffine2MapRect(t, facts.bounds);
        if (!prRectIsFinite(facts.bounds))
            facts.unbounded = true;
    }
    return facts;
}

PrDrawPictureFacts drawClipFacts(const PrDrawClip& clip, const PrDrawPictureFacts& children) {
    if (!clip.target)
        return clipped(children, drawGeometryBounds(&clip.geometry));
    PrDrawPictureFacts facts = children;
    facts.flags |= PrDrawPictureFlag_Pinned;
    return facts;
}

PrDrawPictureFacts drawLayerFacts(const PrDrawLayer& layer, const PrDrawPictureFacts& children) {
    PrDrawPictureFacts facts = children;
    uint32_t flags = children.flags & (PrDrawPictureFlag_Marks | PrDrawPictureFlag_Keyed | PrDrawPictureFlag_Slots |
        PrDrawPictureFlag_Regions | PrDrawPictureFlag_KeyedLayers | PrDrawPictureFlag_Pinned);
    if ((layer.clip != nullptr && layer.clip->target) ||
            (layer.mask != nullptr && layer.mask->brush.space == PrDrawBrushSpace_Target))
        flags |= PrDrawPictureFlag_Pinned;
    if (layer.key != 0)
        flags |= PrDrawPictureFlag_Keyed | PrDrawPictureFlag_KeyedLayers;
    if (writesPixels(children) && layer.projection == nullptr)
        flags |= PrDrawPictureFlag_WritesPixels;
    bool readsBackdrop = layer.backdrop != nullptr || (layer.filter != nullptr && layer.filter->readsBackdrop) ||
        ((children.flags & PrDrawPictureFlag_ReadsBackdrop) != 0 && !prDrawLayerIsBackdropRoot(&layer));
    if (readsBackdrop)
        flags |= PrDrawPictureFlag_ReadsBackdrop;
    // What the children composite with stays inside a layer that isolates them.
    uint32_t through = layer.isolated || prDrawLayerIsBackdropRoot(&layer) ? 0 : children.flags;
    bool readsDestination = prDrawCompositeReadsDestination(layer.composite, layer.blendMode, false) ||
        layer.space != PrColorSpace_Srgb || layer.knockout || (through & PrDrawPictureFlag_ReadsDestination) != 0;
    if (readsDestination)
        flags |= PrDrawPictureFlag_ReadsDestination;
    if (prDrawCompositeAdds(layer.composite) || (through & PrDrawPictureFlag_Adds) != 0)
        flags |= PrDrawPictureFlag_Adds;
    facts.flags = PrDrawPictureFlags(flags);
    if (layer.projection != nullptr) {
        // The contents are drawn in the plane, which covers at most its bounds, projected. Pixels written inside land
        // in the layer.
        facts.bounds = drawProjectionBounds(layer.projection, layer.bounds);
        if (!prRectIsEmpty(facts.regions))
            facts.regions = drawProjectionBounds(layer.projection, facts.regions);
        facts.unbounded = false;
        return facts;
    }
    bool known = !prRectIsEmpty(layer.bounds);
    // The contents draw within the layer's bounds where it has them.
    if (facts.unbounded && !writesPixels(children) && known) {
        facts.unbounded = false;
        facts.bounds = layer.bounds;
    }
    if (layer.filter != nullptr || layer.backdrop != nullptr) {
        PrRect area{};
        if (prDrawLayerResultArea(&layer, &area)) {
            facts.bounds = area;
        } else {
            facts.unbounded = true;
        }
    }
    if (prDrawCompositeIsUnbounded(layer.composite)) {
        // The operator changes everything within the layer's bounds.
        if (known)
            facts.bounds = prRectUnion(facts.bounds, layer.bounds);
        else
            facts.unbounded = true;
    }
    if (layer.clip != nullptr && !layer.clip->target)
        facts = clipped(facts, drawGeometryBounds(&layer.clip->geometry));
    return facts;
}

void drawLayerTakeBounds(PrDrawLayer& layer, const PrDrawPictureFacts& children) {
    if (prRectIsEmpty(layer.bounds) && !prDrawCompositeIsUnbounded(layer.composite) && !children.unbounded &&
            children.reach == 0 && !writesPixels(children) && prRectIsFinite(children.bounds))
        layer.bounds = children.bounds;
}

PrDrawClip drawClipNormalize(const PrDrawClip& clip) {
    PrDrawClip normal = clip;
    // A path that outlines a rectangle with round or square corners clips as that rectangle, whose edges do not snap as
    // a path's do not.
    PrCornerRect shape{};
    if (clip.geometry.kind == PrDrawGeometryKind_Path && prPathToCornerRect(clip.geometry.path, &shape)) {
        bool square = true;
        for (const PrCorner& corner : shape.corners)
            square = square && prCornerIsSquare(corner);
        normal.geometry = square ? prDrawGeometryRect(shape.rect) : prDrawGeometryCornerRect(shape);
        if (normal.edges == PrDrawEdges_Snapped)
            normal.edges = PrDrawEdges_Antialiased;
    }
    return normal;
}

void drawPushScope(PrDrawRecorder* recorder, PrDrawItem item) {
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Transform: prDrawPushTransform(recorder, *prDrawItemTransform(item)); break;
        case PrDrawItemKind_Clip: prDrawPushClip(recorder, prDrawItemClip(item)); break;
        case PrDrawItemKind_Layer: prDrawPushLayer(recorder, prDrawItemLayer(item)); break;
        case PrDrawItemKind_Mark: prDrawPushMark(recorder, prDrawItemMark(item)); break;
        case PrDrawItemKind_Scroll:
            prDrawPushScroll(recorder, prDrawItemScroll(item)->key, prDrawItemScroll(item)->range);
            break;
        default: PR_ASSERT(false); break;
    }
}

void drawRecordItem(PrDrawRecorder* recorder, PrDrawItem item) {
    switch (prDrawItemKind(item)) {
        case PrDrawItemKind_Shape:
            prDrawShape(recorder, prDrawItemGeometry(item), prDrawItemPaint(item));
            return;
        case PrDrawItemKind_Glyphs:
            // The run holds its glyphs where they were drawn, its origin added.
            prDrawGlyphs(recorder, &prDrawItemGlyphs(item)->run, PrVec2{0, 0}, prDrawItemPaint(item));
            return;
        case PrDrawItemKind_Border: {
            PrDrawPaint paint{
                .composite = prDrawItemComposite(item),
                .blendMode = prDrawItemBlendMode(item),
                .edges = prDrawItemEdges(item),
            };
            prDrawBorder(recorder, prDrawItemBorder(item), paint);
            return;
        }
        case PrDrawItemKind_Shadow:
            prDrawShadow(recorder, prDrawItemShadow(item), prDrawItemPaint(item));
            return;
        case PrDrawItemKind_Decoration:
            prDrawDecoration(recorder, prDrawItemDecoration(item), prDrawItemPaint(item));
            return;
        case PrDrawItemKind_Image:
            prDrawImage(recorder, prDrawItemImage(item), prDrawItemPaint(item));
            return;
        case PrDrawItemKind_Pixels:
            prDrawPixels(recorder, prDrawItemPixels(item)->source, prDrawItemPixels(item)->origin);
            return;
        case PrDrawItemKind_Embed:
            prDrawEmbed(recorder, prDrawItemEmbed(item)->picture, prDrawItemEmbed(item)->offset);
            return;
        case PrDrawItemKind_Slot:
            prDrawSlot(recorder, prDrawItemSlot(item)->key, prDrawItemSlot(item)->bounds);
            return;
        case PrDrawItemKind_Region:
            prDrawRegion(recorder, prDrawItemRegion(item), prDrawItemGeometry(item));
            return;
        default:
            drawPushScope(recorder, item);
            break;
    }
    for (PrDrawItem child : prDrawItemChildren(item))
        drawRecordItem(recorder, child);
    prDrawPop(recorder);
}

} // namespace pr_impl

using namespace pr_impl;

// C opaque types

PrDrawRecorder* prDrawRecorderCreate(void) {
    return allocZeroed<PrDrawRecorder>();
}

void prDrawRecorderDestroy(PrDrawRecorder* PR_NULLABLE recorder) {
    if (recorder == nullptr)
        return;
    discard(recorder);
    prMemoryFree(recorder->data);
    recorder->fixups.reset();
    recorder->resources.reset();
    recorder->awaited.reset();
    recorder->open.reset();
    recorder->reach.reset();
    prMemoryFree(recorder);
}

void prDrawRecorderBegin(PrDrawRecorder* recorder) {
    DrawRecorder* r = recorder;
    if (r->begun)
        discard(r);
    if (r->data == nullptr) {
        // The next picture starts with storage for as much as the last one held.
        uint32_t capacity = r->nextCapacity > 256 ? r->nextCapacity : 256;
        r->data = static_cast<uint8_t*>(prMemoryAlloc(capacity));
        r->capacity = capacity;
    }
    r->used = kDrawPictureItems;
    r->open.clear();
    openScope(r, kDrawNoRecord, false);
    r->begun = true;
}

PrDrawPicture* prDrawRecorderFinish(PrDrawRecorder* recorder) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && r->open.count == 1);
    uint32_t end = r->used;
    uint32_t resourceCount = r->resources.count;
    uint32_t awaitedCount = r->awaited.count;
    uint32_t resourceBytes = uint32_t(sizeof(DrawResource)) * resourceCount;
    uint32_t awaitedBytes = uint32_t(sizeof(PrDrawAwaited)) * awaitedCount;
    // A picture that embeds none reaches itself alone, which it knows without a sample.
    uint64_t id = drawNextId();
    uint64_t distinct = r->ownItems;
    if (r->reach.count != 0) {
        reachAdd(r->reach, DrawReach{.id = id, .items = r->ownItems});
        distinct = reachEstimate(r->reach);
    }
    uint32_t reachBytes = uint32_t(sizeof(DrawReach)) * r->reach.count;
    reserve(r, resourceBytes + awaitedBytes + reachBytes);
    prMemCopy(r->data + end, r->resources.data, resourceBytes);
    prMemCopy(r->data + end + resourceBytes, r->awaited.data, awaitedBytes);
    prMemCopy(r->data + end + resourceBytes + awaitedBytes, r->reach.data, reachBytes);
    r->used = end + resourceBytes + awaitedBytes + reachBytes;
    PrDrawPicture* picture = reinterpret_cast<PrDrawPicture*>(r->data);
    picture->references.storeRelaxed(1);
    picture->end = end;
    picture->id = id;
    picture->facts = r->open.data[0].children;
    picture->resourceCount = resourceCount;
    picture->capacity = r->capacity;
    picture->awaitedCount = awaitedCount;
    picture->depth = r->deepest;
    picture->walkItems = r->walkItems;
    picture->distinctItems = distinct;
    picture->reachCount = r->reach.count;
    picture->keyed.storeRelaxed(nullptr);
    // The picture takes the block, and the next picture starts in a block of its own.
    r->nextCapacity = r->used;
    r->data = nullptr;
    r->capacity = 0;
    r->used = 0;
    r->fixups.clear();
    r->resources.clear();
    r->awaited.clear();
    r->open.clear();
    r->lastBrush = 0;
    r->lastStroke = 0;
    r->deepest = 0;
    r->walkItems = 0;
    r->ownItems = 0;
    r->reach.clear();
    r->begun = false;
    return picture;
}

uint32_t prDrawRecorderDepth(const PrDrawRecorder* recorder) {
    return recorder->open.count != 0 ? recorder->open.count - 1 : 0;
}

uint32_t prDrawPictureDepth(const PrDrawPicture* picture) {
    return picture->depth;
}

uint64_t prDrawPictureWalkItems(const PrDrawPicture* picture) {
    return picture->walkItems;
}

uint64_t prDrawPictureDistinctItems(const PrDrawPicture* picture) {
    return picture->distinctItems;
}

void prDrawShape(PrDrawRecorder* recorder, PrDrawGeometry geometry, PrDrawPaint paint) {
    DrawRecorder* r = recorder;
    const PrDrawGeometry& g = geometry;
    PR_ASSERT(r->begun);
    PR_ASSERT(g.kind != PrDrawGeometryKind_Line || paint.stroke != nullptr);
    if (g.kind == PrDrawGeometryKind_Polyline && (g.polyline->pointCount == 0 || g.polyline->contourCount == 0))
        return;
    if (g.kind == PrDrawGeometryKind_Path && prPathVerbCount(g.path) == 0)
        return;
    if (paint.stroke == nullptr ? !hasArea(g) : !(paint.stroke->shape.width > 0))
        return;
    PaintPlan plan{};
    if (!planPaint(r, paint, &plan))
        return;
    Writer w = beginRecord(r, PrDrawItemKind_Shape, align8(sizeof(PrDrawRecord)) + plan.bytes + inlineGeometryBytes(g));
    PrDrawRecordPaint* stored = writePaint(w, plan);
    writeGeometry(w, g);
    finishPaint(w, stored, plan);
    finishLeaf(r, w);
}

void prDrawGlyphs(PrDrawRecorder* recorder, const PrFontGlyphRun* run, PrVec2 origin, PrDrawPaint paint) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun);
    if (run->glyphCount == 0 || !(run->size > 0) || !prF32IsFinite(run->size))
        return;
    if (paint.stroke != nullptr && !(paint.stroke->shape.width > 0))
        return;
    PaintPlan plan{};
    if (!planPaint(r, paint, &plan))
        return;
    bool text = run->text.data != nullptr && run->text.size != 0 && run->text.size < UINT32_MAX;
    bool clusters = text && run->clusters != nullptr;
    bool palette = run->palette.colors != nullptr && run->palette.colorCount != 0;
    uint32_t count = run->glyphCount;
    uint32_t bytes = align8(sizeof(PrDrawRecord)) + plan.bytes + align8(sizeof(PrDrawItemGlyphsDraw)) +
        align8(sizeof(PrFontGlyph) * size_t(count)) +
        (run->transforms != nullptr ? align8(sizeof(PrAffine2) * size_t(count)) : 0) +
        (palette ? align8(sizeof(PrFontPaletteColor) * size_t(run->palette.colorCount)) : 0) +
        (text ? align8(run->text.size) : 0) + (clusters ? align8(sizeof(uint32_t) * size_t(count)) : 0);
    Writer w = beginRecord(r, PrDrawItemKind_Glyphs, bytes);
    if (prFontIsAliased(run->font))
        plan.paint.edges = PrDrawEdges_Aliased;
    PrDrawRecordPaint* stored = writePaint(w, plan);
    PrDrawItemGlyphsDraw* draw = w.place<PrDrawItemGlyphsDraw>();
    PrFontGlyphRun* copy = &draw->run;
    *copy = *run;
    PrFontGlyph* glyphs = w.place<PrFontGlyph>(count);
    prMemCopy(glyphs, run->glyphs, sizeof(PrFontGlyph) * count);
    if (origin.x != 0 || origin.y != 0) {
        for (uint32_t i = 0; i < count; ++i)
            glyphs[i].position = glyphs[i].position + origin;
    }
    w.point(copy->glyphs, glyphs);
    if (run->transforms != nullptr) {
        PrAffine2* transforms = w.place<PrAffine2>(count);
        prMemCopy(transforms, run->transforms, sizeof(PrAffine2) * count);
        w.point(copy->transforms, transforms);
    }
    if (palette) {
        PrFontPaletteColor* colors = w.place<PrFontPaletteColor>(run->palette.colorCount);
        prMemCopy(colors, run->palette.colors, sizeof(PrFontPaletteColor) * run->palette.colorCount);
        w.point(copy->palette.colors, colors);
    } else {
        copy->palette.colors = nullptr;
        copy->palette.colorCount = 0;
    }
    if (text) {
        char* bytesOfText = w.place<char>(uint32_t(run->text.size));
        prMemCopy(bytesOfText, run->text.data, run->text.size);
        w.point(copy->text.data, bytesOfText);
    } else {
        copy->text = PrStringView{};
    }
    if (clusters) {
        for (uint32_t i = 0; i < count; ++i)
            PR_ASSERT(run->clusters[i] < run->text.size);
        uint32_t* offsets = w.place<uint32_t>(count);
        prMemCopy(offsets, run->clusters, sizeof(uint32_t) * count);
        w.point(copy->clusters, offsets);
    } else {
        copy->clusters = nullptr;
    }
    draw->bounds = drawGlyphRunBounds(copy);
    draw->flags = drawGlyphRunFlags(copy);
    prFontRetain(run->font);
    hold(r, releaseFont, run->font);
    finishPaint(w, stored, plan);
    finishLeaf(r, w);
}

void prDrawBorder(PrDrawRecorder* recorder, const PrDrawBorder* border, PrDrawPaint paint) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun);
    bool paints = false;
    for (const PrDrawBorderSide& side : border->sides) {
        bool colored = prFloat16ToFloat(side.color.a) > 0;
        if (side.brush != nullptr)
            colored = brushPaints(*side.brush) && side.brush->opacity > 0;
        paints = paints || (side.width > 0 && borderStylePaints(side.style) && colored);
    }
    if (prRectIsEmpty(border->shape.rect) || !paints)
        return;
    // Sides in equal brushes share a copy, as consecutive items do.
    bool copies[PrRectSide_Count] = {};
    uint32_t bytes = align8(sizeof(PrDrawRecord)) + align8(sizeof(PrDrawBorder));
    const PrDrawBrush* last = lastBrush(r);
    for (uint32_t i = 0; i < PrRectSide_Count; ++i) {
        const PrDrawBrush* brush = border->sides[i].brush;
        if (brush == nullptr)
            continue;
        copies[i] = last == nullptr || !brushesEqual(*last, *brush);
        if (copies[i])
            bytes += brushBytes(*brush);
        last = brush;
    }
    Writer w = beginRecord(r, PrDrawItemKind_Border, bytes);
    PrDrawRecord* record = w.record();
    setCompositing(record, paint.composite, paint.blendMode, paint.edges);
    PrDrawBorder* copy = w.place<PrDrawBorder>();
    *copy = *border;
    for (uint32_t i = 0; i < PrRectSide_Count; ++i) {
        if (border->sides[i].brush != nullptr)
            w.point(copy->sides[i].brush, recordBrush(w, *border->sides[i].brush, copies[i]));
    }
    finishLeaf(r, w);
}

void prDrawShadow(PrDrawRecorder* recorder, const PrDrawShadow* shadow, PrDrawPaint paint) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && paint.stroke == nullptr);
    PaintPlan plan{};
    if (prRectIsEmpty(shadow->shape.rect) || !planPaint(r, paint, &plan))
        return;
    Writer w = beginRecord(r, PrDrawItemKind_Shadow,
        align8(sizeof(PrDrawRecord)) + plan.bytes + align8(sizeof(PrDrawShadow)));
    PrDrawRecordPaint* stored = writePaint(w, plan);
    *w.place<PrDrawShadow>() = *shadow;
    finishPaint(w, stored, plan);
    finishLeaf(r, w);
}

void prDrawDecoration(PrDrawRecorder* recorder, const PrDrawDecoration* decoration, PrDrawPaint paint) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && paint.stroke == nullptr);
    PaintPlan plan{};
    if (!(decoration->length > 0 && decoration->thickness > 0) || !planPaint(r, paint, &plan))
        return;
    Writer w = beginRecord(r, PrDrawItemKind_Decoration,
        align8(sizeof(PrDrawRecord)) + plan.bytes + align8(sizeof(PrDrawDecoration)));
    PrDrawRecordPaint* stored = writePaint(w, plan);
    *w.place<PrDrawDecoration>() = *decoration;
    finishPaint(w, stored, plan);
    finishLeaf(r, w);
}

void prDrawImage(PrDrawRecorder* recorder, const PrDrawImageDraw* image, PrDrawPaint paint) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && paint.brush == nullptr && paint.stroke == nullptr);
    PaintPlan plan{};
    if (!prDrawSourceIsValid(image->source) || prRectIsEmpty(image->destination) || !planPaint(r, paint, &plan))
        return;
    uint32_t bytes = align8(sizeof(PrDrawRecord)) + plan.bytes + align8(sizeof(PrDrawImageDraw)) +
        (image->slices != nullptr ? align8(sizeof(PrDrawNineSlice)) : 0);
    Writer w = beginRecord(r, PrDrawItemKind_Image, bytes);
    writePaint(w, plan);
    PrDrawImageDraw* copy = w.place<PrDrawImageDraw>();
    *copy = *image;
    holdSource(w, copy->source);
    if (image->slices != nullptr) {
        PrDrawNineSlice* slices = w.place<PrDrawNineSlice>();
        *slices = *image->slices;
        w.point(copy->slices, slices);
    }
    finishLeaf(r, w);
}

void prDrawPixels(PrDrawRecorder* recorder, PrDrawSource source, PrIVec2 origin) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun);
    if (!prDrawSourceIsValid(source))
        return;
    PR_ASSERT(source.kind == PrDrawSourceKind_Texture);
    Writer w =
        beginRecord(r, PrDrawItemKind_Pixels, align8(sizeof(PrDrawRecord)) + align8(sizeof(PrDrawItemPixelsDraw)));
    PrDrawItemPixelsDraw* pixels = w.place<PrDrawItemPixelsDraw>();
    pixels->source = source;
    pixels->origin = origin;
    holdSource(w, pixels->source);
    finishLeaf(r, w);
}

void prDrawEmbed(PrDrawRecorder* recorder, const PrDrawPicture* picture, PrDVec2 offset) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun);
    // The embed nests the picture's scopes one deeper than those open.
    uint32_t depth = top(r).depth + 1 + picture->depth;
    if (!drawFactsHold(picture->facts) || depth > uint32_t(kPrDrawMaxDepth))
        return;
    // The walk may visit what the picture reaches, with what it embeds already and its own items and the embed's, at
    // most kPrDrawMaxWalkRepeat times over.
    DrawReach kept[kDrawReachKept];
    uint32_t keptCount = r->reach.count;
    prMemCopy(kept, r->reach.data, sizeof(DrawReach) * keptCount);
    reachMerge(r->reach, picture);
    uint64_t distinct = reachEstimate(r->reach) + r->ownItems + 1;
    uint64_t walked = r->walkItems + 1 + picture->walkItems;
    uint64_t most = uint64_t(kPrDrawMaxWalkItems);
    if (distinct > ~uint64_t(0) / kPrDrawMaxWalkRepeat)
        most = ~uint64_t(0);
    else if (distinct * kPrDrawMaxWalkRepeat > most)
        most = distinct * kPrDrawMaxWalkRepeat;
    if (walked > most || walked < picture->walkItems) {
        r->reach.count = keptCount;
        prMemCopy(r->reach.data, kept, sizeof(DrawReach) * keptCount);
        return;
    }
    r->deepest = !top(r).over && depth > r->deepest ? depth : r->deepest;
    r->walkItems += picture->walkItems;
    Writer w = beginRecord(r, PrDrawItemKind_Embed, align8(sizeof(PrDrawRecord)) + align8(sizeof(PrDrawItemEmbedDraw)));
    *w.place<PrDrawItemEmbedDraw>() = PrDrawItemEmbedDraw{.picture = picture, .offset = offset};
    prDrawPictureRetain(picture);
    hold(r, releasePicture, picture);
    awaitPicture(r, picture);
    finishLeaf(r, w);
}

void prDrawSlot(PrDrawRecorder* recorder, uint64_t key, PrRect bounds) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && key != 0);
    if (prRectIsEmpty(bounds))
        return;
    Writer w = beginRecord(r, PrDrawItemKind_Slot, align8(sizeof(PrDrawRecord)) + align8(sizeof(PrDrawItemSlotDraw)));
    *w.place<PrDrawItemSlotDraw>() = PrDrawItemSlotDraw{.key = key, .bounds = bounds};
    finishLeaf(r, w);
}

void prDrawRegion(PrDrawRecorder* recorder, uint64_t key, PrDrawGeometry geometry) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && key != 0);
    if (geometry.kind == PrDrawGeometryKind_Polyline &&
            (geometry.polyline->pointCount == 0 || geometry.polyline->contourCount == 0))
        return;
    if (geometry.kind == PrDrawGeometryKind_Path && prPathVerbCount(geometry.path) == 0)
        return;
    if (geometry.kind == PrDrawGeometryKind_Line || !hasArea(geometry))
        return;
    Writer w = beginRecord(r, PrDrawItemKind_Region,
        align8(sizeof(PrDrawRecord)) + align8(sizeof(uint64_t)) + inlineGeometryBytes(geometry));
    *w.place<uint64_t>() = key;
    writeGeometry(w, geometry);
    finishLeaf(r, w);
}

void prDrawAwait(PrDrawRecorder* recorder, const PrTextureSource* source, PrTextureCacheAsk ask) {
    PR_ASSERT(recorder->begun);
    await(recorder, PrDrawAwaited{.source = source, .ask = ask});
}

PrTextureCacheState prDrawRealize(PrDrawRecorder* recorder, PrTextureCache* cache, const PrTextureSource* source,
        PrTextureCacheAsk ask, const PrTexture* PR_NULLABLE* PR_NONNULL out) {
    PrTextureCacheState state = prTextureCacheRealize(cache, source, ask, out);
    if (state == PrTextureCacheState_Pending || state == PrTextureCacheState_Partial)
        prDrawAwait(recorder, source, ask);
    return state;
}

void prDrawPushTransform(PrDrawRecorder* recorder, PrDrawTransform transform) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun);
    const PrDAffine2& a = transform.affine;
    if (transform.snap == 0 && a.a == 1 && a.b == 0 && a.c == 0 && a.d == 1 && a.e == 0 && a.f == 0) {
        openScope(r, kDrawNoRecord, false);
        return;
    }
    Writer w = beginScope(r, PrDrawItemKind_Transform, align8(sizeof(PrDrawTransform)));
    *w.place<PrDrawTransform>() = transform;
    openScope(r, w.start, false);
}

void prDrawPushClip(PrDrawRecorder* recorder, PrDrawClip clip) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun);
    PR_ASSERT(!clip.target || clip.geometry.kind == PrDrawGeometryKind_Rect);
    PrDrawClip normal = drawClipNormalize(clip);
    Writer w = beginScope(r, PrDrawItemKind_Clip, inlineGeometryBytes(normal.geometry));
    setCompositing(w.record(), PrDrawComposite_SourceOver, PrDrawBlendMode_Normal, normal.edges);
    if (normal.target)
        w.record()->geometry = PrDrawRecordFlag_Target;
    writeGeometry(w, normal.geometry);
    openScope(r, w.start, false);
}

void prDrawPushLayer(PrDrawRecorder* recorder, const PrDrawLayer* layer) {
    PR_ASSERT(layer->projection == nullptr || layer->key != 0 || !prRectIsEmpty(layer->bounds));
    openLayer(recorder, layer);
}

void prDrawPushScroll(PrDrawRecorder* recorder, uint64_t key, PrRect range) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && key != 0);
    Writer w = beginScope(r, PrDrawItemKind_Scroll, align8(sizeof(PrDrawItemScrollValue)));
    *w.place<PrDrawItemScrollValue>() = PrDrawItemScrollValue{.key = key, .range = range};
    openScope(r, w.start, false);
}

void prDrawPushMark(PrDrawRecorder* recorder, uint64_t key) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && key != 0);
    Writer w = beginScope(r, PrDrawItemKind_Mark, align8(sizeof(uint64_t)));
    *w.place<uint64_t>() = key;
    openScope(r, w.start, false);
}

void prDrawPop(PrDrawRecorder* recorder) {
    DrawRecorder* r = recorder;
    PR_ASSERT(r->begun && r->open.count > 1);
    if (r->open.count <= 1)
        return;
    DrawOpenScope open = r->open.last();
    r->open.pop();
    if (open.record == kDrawNoRecord) {
        drawFactsMerge(top(r).children, open.children);
        return;
    }
    // A scope deeper than a picture nests records nothing.
    if (open.over) {
        removeScope(r, open);
        return;
    }
    PrDrawRecord* record = reinterpret_cast<PrDrawRecord*>(r->data + open.record);
    PrDrawItem item{record};
    PrDrawRecordScope* scope = static_cast<PrDrawRecordScope*>(const_cast<void*>(prDrawItemPayload(item)));
    const PrDrawPictureFacts& children = open.children;
    bool empty = scope->children == r->used - open.record;
    PrDrawPictureFacts facts = children;
    bool remove = empty;
    switch (record->kind) {
        case PrDrawItemKind_Transform:
            facts = drawTransformFacts(*prDrawItemTransform(item), children);
            remove = remove || !drawFactsHold(facts);
            break;
        case PrDrawItemKind_Clip:
            facts = drawClipFacts(prDrawItemClip(item), children);
            remove = remove || !drawFactsHold(facts);
            break;
        case PrDrawItemKind_Scroll:
            facts = drawScrollFacts(prDrawItemScroll(item)->range, children);
            remove = remove || !drawFactsHold(facts);
            break;
        case PrDrawItemKind_Layer: {
            // The record is the recorder's, and nothing has read it yet.
            PrDrawLayer& layer = *const_cast<PrDrawLayer*>(&(*prDrawItemLayer(item)));
            bool unboundedOperator = prDrawCompositeIsUnbounded(layer.composite);
            bool inKnockout = top(r).knockout;
            // A layer in a knockout layer knocks out what its siblings drew, even if it draws nothing, and a layer with
            // an unbounded operator changes what lies beneath its bounds.
            bool removable = !unboundedOperator && !inKnockout && !writesPixels(children);
            bool drawsAlone = layer.backdrop != nullptr ||
                (layer.filter != nullptr && !layer.filter->keepsTransparency);
            remove = removable &&
                ((!(layer.opacity > 0) && layer.key == 0) || (!drawFactsHold(children) && !drawsAlone));
            if (remove)
                break;
            drawLayerTakeBounds(layer, children);
            facts = drawLayerFacts(layer, children);
            break;
        }
        case PrDrawItemKind_Mark:
            facts.flags |= PrDrawPictureFlag_Marks;
            remove = remove || !drawFactsHold(facts);
            break;
        default:
            break;
    }
    if (remove) {
        removeScope(r, open);
        return;
    }
    scope->facts = facts;
    record->size = r->used - open.record;
    drawFactsMerge(top(r).children, facts);
}

void prDrawPictureRetain(const PrDrawPicture* picture) {
    picture->references.fetchAdd(1);
}

void prDrawPictureRelease(const PrDrawPicture* PR_NULLABLE picture) {
    if (picture == nullptr || picture->references.fetchSub(1) != 1)
        return;
    const uint8_t* start = reinterpret_cast<const uint8_t*>(picture);
    drawResourcesRelease(reinterpret_cast<const DrawResource*>(start + picture->end), picture->resourceCount);
    releaseAwaited(awaitedOf(picture), picture->awaitedCount);
    drawKeyedIndexDestroy(picture->keyed.load());
    prMemoryFree(const_cast<PrDrawPicture*>(picture));
}

uint64_t prDrawPictureId(const PrDrawPicture* picture) {
    return picture->id;
}

PrDrawPictureFacts prDrawPictureFacts(const PrDrawPicture* picture) {
    return picture->facts;
}

bool prDrawPictureMisses(const PrDrawPicture* picture, PrAffine2 transform, PrRect clip) {
    const PrDrawPictureFacts& facts = picture->facts;
    if (facts.unbounded)
        return false;
    if (prRectIsEmpty(facts.bounds) || prRectIsEmpty(clip))
        return true;
    PrRect mapped = prAffine2MapRect(transform, facts.bounds);
    if (!prRectIsFinite(mapped))
        return false;
    // A pixel past the bounds covers the antialiased and snapped edges.
    float reach = facts.reach + 1;
    return mapped.right + reach <= clip.left || mapped.left - reach >= clip.right || mapped.bottom + reach <= clip.top ||
        mapped.top - reach >= clip.bottom;
}

uint32_t prDrawPictureAwaitedCount(const PrDrawPicture* picture) {
    return picture->awaitedCount;
}

PrDrawAwaited prDrawPictureAwaited(const PrDrawPicture* picture, uint32_t index) {
    PR_ASSERT(index < picture->awaitedCount);
    return awaitedOf(picture)[index];
}

size_t prDrawPictureBytes(const PrDrawPicture* picture) {
    return picture->capacity;
}

PrRawString prDrawPictureDump(const PrDrawPicture* picture) {
    PrRawString out = prRawStringEmpty();
    dumpItems(&out, prDrawPictureItems(picture), 0);
    return out;
}
