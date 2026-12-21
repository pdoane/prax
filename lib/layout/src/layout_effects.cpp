// Effects: the shapes, masks and filter lists that a tree interns for its compositing groups, and how a box's clip
// path, mask, filters and blending apply around its content.
//
// css-masking-1 - https://drafts.fxtf.org/css-masking-1/
// css-shapes-1 - https://drafts.csswg.org/css-shapes-1/
// filter-effects-1 - https://drafts.fxtf.org/filter-effects-1/
// filter-effects-2 - https://drafts.fxtf.org/filter-effects-2/

#include "layout/src/layout_effects.h"

#include "pr/alloc.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/memory.h"

#include "layout/src/layout_box.h"
#include "layout/src/layout_fragment.h"
#include "layout/src/layout_paint.h"
#include "layout/src/layout_stacking.h"
#include "layout/src/layout_style.h"
#include "layout/src/layout_tree.h"

namespace pr_impl {

namespace {

// The seed for hashing an entry's key.
constexpr uint64_t kEffectSeed = 0x510e527fade682d1ull;

// The luminance coefficients of filter-effects-1's matrices (filter-effects-1/#feColorMatrixElement).
constexpr float kRed = 0.2126f;
constexpr float kGreen = 0.7152f;
constexpr float kBlue = 0.0722f;

template <typename T>
void appendKey(RawArray<uint8_t>& key, const T& value) {
    key.append(reinterpret_cast<const uint8_t*>(&value), uint32_t(sizeof(T)));
}

void countLength(LayoutCompounds* compounds, PrLayoutLength length, uint32_t delta) {
    PR_ASSERT(prLayoutWordKind(length.bits) != PrLayoutWordKind_Number &&
        prLayoutWordKind(length.bits) != PrLayoutWordKind_Integer);
    layoutCompoundsCount(compounds, length.bits, delta);
}

// The lengths that a shape names.
template <typename Each>
void eachShapeLength(const PrLayoutShape& shape, Each each) {
    const PrLayoutLength lengths[] = {shape.radiusX, shape.radiusY, shape.centerX, shape.centerY};
    for (PrLayoutLength length : lengths)
        each(length);
    for (PrLayoutLength length : shape.inset)
        each(length);
    for (PrLayoutLength length : shape.radii)
        each(length);
    for (uint32_t i = 0; i < 2 * shape.pointCount; ++i)
        each(shape.points[i]);
}

// The lengths that a mask border names.
template <typename Each>
void eachBorderLength(const PrLayoutMaskBorder& border, Each each) {
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        each(border.slice[side]);
        each(border.width[side]);
        each(border.outset[side]);
    }
}

void shapeKey(RawArray<uint8_t>& key, const PrLayoutShape& shape) {
    uint8_t bytes[] = {shape.kind, shape.rule, shape.extentX, shape.extentY};
    appendKey(key, bytes);
    eachShapeLength(shape, [&](PrLayoutLength length) { appendKey(key, length.bits); });
    appendKey(key, shape.pointCount);
    appendKey(key, shape.round);
    if (shape.path != nullptr) {
        uint32_t verbs = prPathVerbCount(shape.path);
        uint32_t points = prPathPointCount(shape.path);
        appendKey(key, verbs);
        appendKey(key, points);
        if (verbs != 0)
            key.append(reinterpret_cast<const uint8_t*>(prPathVerbs(shape.path)), verbs * uint32_t(sizeof(PrPathVerb)));
        if (points != 0)
            key.append(reinterpret_cast<const uint8_t*>(prPathPoints(shape.path)), points * uint32_t(sizeof(PrVec2)));
    }
}

void maskKey(RawArray<uint8_t>& key, const PrLayoutMask& mask) {
    appendKey(key, mask.layerCount);
    for (uint32_t i = 0; i < mask.layerCount; ++i) {
        const PrLayoutMaskLayer& layer = mask.layers[i];
        layoutBackgroundKey(key, &layer.image, 1);
        layoutSourceKey(key, layer.source);
        uint8_t bytes[] = {layer.mode, layer.composite, uint8_t(layer.unclipped)};
        appendKey(key, bytes);
    }
    const PrLayoutMaskBorder& border = mask.border;
    layoutBackgroundKey(key, &border.image, 1);
    eachBorderLength(border, [&](PrLayoutLength length) { appendKey(key, length.bits); });
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        uint8_t kinds[] = {border.widthKind[side], border.outsetKind[side]};
        appendKey(key, kinds);
        appendKey(key, border.widthNumber[side]);
        appendKey(key, border.outsetNumber[side]);
    }
    uint8_t bytes[] = {uint8_t(border.fill), border.horizontal, border.vertical, border.mode};
    appendKey(key, bytes);
}

// Adds `delta` to the references of what an entry of `kind` holds: its compounds, images, lists, painters and sources.
void countEntry(LayoutCompounds* compounds, LayoutEffectKind kind, const LayoutEffectEntry& entry, uint32_t delta) {
    switch (kind) {
        case LayoutEffectKind_Shape:
            eachShapeLength(entry.shape, [&](PrLayoutLength length) { countLength(compounds, length, delta); });
            break;
        case LayoutEffectKind_Shadow:
            break;
        case LayoutEffectKind_Mask:
            for (uint32_t i = 0; i < entry.mask.layerCount; ++i) {
                layoutBackgroundCountLayers(compounds, &entry.mask.layers[i].image, 1, delta);
                layoutSourceCount(entry.mask.layers[i].source, delta);
            }
            layoutBackgroundCountLayers(compounds, &entry.mask.border.image, 1, delta);
            eachBorderLength(entry.mask.border, [&](PrLayoutLength length) { countLength(compounds, length, delta); });
            break;
        default:
            for (uint32_t i = 0; i < entry.filterCount; ++i)
                layoutSourceCount(entry.filters[i].source, delta);
            break;
    }
}

// Fills `entry` with a copy of the value that its kind holds, which it owns.
void copyInto(LayoutEffectEntry& entry, LayoutEffectKind kind, const PrLayoutShape* shape, const PrLayoutMask* mask,
        const PrLayoutFilter* filters, const PrLayoutShadow* shadows, uint32_t filterCount) {
    switch (kind) {
        case LayoutEffectKind_Shape: {
            entry.shape = *shape;
            entry.shape.points = nullptr;
            entry.shape.path = nullptr;
            if (shape->pointCount != 0) {
                size_t bytes = sizeof(PrLayoutLength) * 2 * shape->pointCount;
                PrLayoutLength* points = static_cast<PrLayoutLength*>(prMemoryAlloc(bytes));
                prMemCopy(points, shape->points, bytes);
                entry.shape.points = points;
            }
            if (shape->path != nullptr)
                entry.shape.path = prPathClone(shape->path);
            break;
        }
        case LayoutEffectKind_Mask: {
            entry.mask = *mask;
            entry.mask.layers = nullptr;
            if (mask->layerCount != 0) {
                PrLayoutMaskLayer* layers = allocArray<PrLayoutMaskLayer>(mask->layerCount);
                prMemCopy(layers, mask->layers, sizeof(PrLayoutMaskLayer) * mask->layerCount);
                for (uint32_t i = 0; i < mask->layerCount; ++i)
                    layoutImageCopy(layers[i].image);
                entry.mask.layers = layers;
            }
            layoutImageCopy(entry.mask.border.image);
            break;
        }
        case LayoutEffectKind_Shadow:
            entry.shadows = allocArray<PrLayoutShadow>(filterCount);
            prMemCopy(entry.shadows, shadows, sizeof(PrLayoutShadow) * filterCount);
            entry.shadowCount = filterCount;
            break;
        default:
            entry.filters = allocArray<PrLayoutFilter>(filterCount);
            prMemCopy(entry.filters, filters, sizeof(PrLayoutFilter) * filterCount);
            entry.filterCount = filterCount;
            break;
    }
}

void freeEntry(LayoutEffectEntry& entry) {
    prMemoryFree(const_cast<PrLayoutLength*>(entry.shape.points));
    prPathDestroy(const_cast<PrPath*>(entry.shape.path));
    PrLayoutMaskLayer* layers = const_cast<PrLayoutMaskLayer*>(entry.mask.layers);
    for (uint32_t i = 0; layers != nullptr && i < entry.mask.layerCount; ++i)
        layoutImageFree(layers[i].image);
    prMemoryFree(layers);
    layoutImageFree(entry.mask.border.image);
    prMemoryFree(entry.filters);
    prMemoryFree(entry.shadows);
    entry.key.reset();
    entry = LayoutEffectEntry{};
}

// Interns the value of `kind` whose key is `key`, which the entry takes.
uint32_t intern(LayoutEffectLists* lists, LayoutCompounds* compounds, LayoutEffectKind kind, RawArray<uint8_t>& key,
        const PrLayoutShape* shape, const PrLayoutMask* mask, const PrLayoutFilter* filters,
        const PrLayoutShadow* shadows, uint32_t filterCount) {
    LayoutEffectTable& table = lists->tables[kind];
    uint32_t hash = uint32_t(prHashBytes(key.data, key.count, kEffectSeed));
    uint32_t found = table.index.find(hash, [&](uint32_t i) {
        const LayoutEffectEntry& e = table.entries.data[i];
        return e.key.count == key.count && prMemEquals(e.key.data, key.data, key.count);
    });
    if (found != kHashMissing) {
        key.reset();
        return found;
    }
    uint32_t at = 0;
    if (table.free.count != 0) {
        at = table.free.last();
        table.free.pop();
    } else {
        at = table.entries.count;
        table.entries.push(LayoutEffectEntry{});
    }
    LayoutEffectEntry& entry = table.entries.data[at];
    copyInto(entry, kind, shape, mask, filters, shadows, filterCount);
    entry.live = true;
    entry.key = key;
    entry.hash = hash;
    entry.references = 0;
    countEntry(compounds, kind, entry, 1);
    table.index.insert(hash, at);
    table.candidates.push(at);
    return at;
}

void countAt(LayoutEffectTable& table, uint32_t index, uint32_t delta) {
    if (index == 0)
        return;
    LayoutEffectEntry& e = table.entries.data[index];
    PR_ASSERT(e.live && (delta == 1 || e.references != 0));
    e.references += delta;
    if (e.references == 0)
        table.candidates.push(index);
}

// ---------------------------------------------------------------------------------------------------------------------
// Shapes

float resolvePx(const LayoutCompounds* PR_NULLABLE compounds, PrLayoutLength length, float base) {
    return prLayoutUnitToPx(layoutLengthResolve(compounds, length, prLayoutUnitFromPx(base)));
}

// Returns the radius that an extent gives along one axis from a center that lies at `near` and `far` from the axis's
// two sides (css-images-3/#typedef-radial-extent). A corner extent takes the side's distance scaled as an ellipse
// through the corner would be, for an axis taken alone.
float extentOf(PrLayoutRadialExtent extent, float near, float far) {
    switch (extent) {
        case PrLayoutRadialExtent_FarthestSide: return prF32Max(near, far);
        case PrLayoutRadialExtent_ClosestCorner: return prF32Min(near, far) * kPrF32Sqrt2;
        case PrLayoutRadialExtent_FarthestCorner: return prF32Max(near, far) * kPrF32Sqrt2;
        default: return prF32Min(near, far);
    }
}

// Returns the radii of corners whose lengths are `radii`, as PrLayoutShape::radii orders them, with percentages of
// `extent`.
void cornersOf(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutLength* radii, PrVec2 extent, PrCorner* corners) {
    for (uint32_t c = 0; c < PrRectCorner_Count; ++c) {
        PrVec2 r{
            prF32Max(resolvePx(compounds, radii[2 * c], extent.x), 0),
            prF32Max(resolvePx(compounds, radii[2 * c + 1], extent.y), 0),
        };
        corners[c] = prCornerRound(r);
    }
}

// Returns the rectangle of an inset in `box`, with its corners fitted (css-backgrounds-3/#corner-overlap). The
// rectangle is empty if the insets meet.
PrCornerRect insetShape(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box) {
    PrVec2 extent{prRectWidth(box), prRectHeight(box)};
    float insets[PrRectSide_Count];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        insets[side] = resolvePx(compounds, shape.inset[side], side % 2 == 0 ? extent.y : extent.x);
    for (uint32_t axis = 0; axis < 2; ++axis) {
        float& near = insets[axis == 0 ? PrRectSide_Top : PrRectSide_Left];
        float& far = insets[axis == 0 ? PrRectSide_Bottom : PrRectSide_Right];
        float whole = axis == 0 ? extent.y : extent.x;
        float sum = near + far;
        if (sum > whole && sum > 0) {
            near *= whole / sum;
            far *= whole / sum;
        }
    }
    PrRect rect{
        box.left + insets[PrRectSide_Left], box.top + insets[PrRectSide_Top],
        box.right - insets[PrRectSide_Right], box.bottom - insets[PrRectSide_Bottom],
    };
    if (!(prRectWidth(rect) > 0) || !(prRectHeight(rect) > 0))
        return PrCornerRect{};
    PrCornerRect corners{.rect = rect};
    // A corner's percentages are of the reference box (css-shapes-1/#funcdef-basic-shape-inset).
    cornersOf(compounds, shape.radii, extent, corners.corners);
    return prCornerRectFit(corners);
}

// An ellipse that a circle or an ellipse gives in its reference box.
struct ShapeEllipse {
    PrVec2 center;
    PrVec2 radii;
};

// Returns the ellipse of a circle or an ellipse in `box` (css-shapes-1/#funcdef-basic-shape-circle).
ShapeEllipse ellipseOf(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box) {
    PrVec2 extent{prRectWidth(box), prRectHeight(box)};
    PrVec2 center{
        box.left + resolvePx(compounds, shape.centerX, extent.x),
        box.top + resolvePx(compounds, shape.centerY, extent.y),
    };
    PrVec2 near{center.x - box.left, center.y - box.top};
    PrVec2 far{box.right - center.x, box.bottom - center.y};
    PrVec2 radii{};
    if (shape.kind == PrLayoutShapeKind_Circle) {
        PrLayoutRadialExtent e = shape.extentX;
        if (e == PrLayoutRadialExtent_Radii) {
            float diagonal = prF32Sqrt((extent.x * extent.x + extent.y * extent.y) / 2);
            radii.x = resolvePx(compounds, shape.radiusX, diagonal);
        } else if (e == PrLayoutRadialExtent_ClosestCorner || e == PrLayoutRadialExtent_FarthestCorner) {
            // The distance to the nearest or farthest corner.
            bool closest = e == PrLayoutRadialExtent_ClosestCorner;
            float dx = closest ? prF32Min(near.x, far.x) : prF32Max(near.x, far.x);
            float dy = closest ? prF32Min(near.y, far.y) : prF32Max(near.y, far.y);
            radii.x = prF32Sqrt(dx * dx + dy * dy);
        } else {
            float x = extentOf(e, near.x, far.x);
            float y = extentOf(e, near.y, far.y);
            radii.x = e == PrLayoutRadialExtent_FarthestSide ? prF32Max(x, y) : prF32Min(x, y);
        }
        radii.y = radii.x;
    } else {
        if (shape.extentX == PrLayoutRadialExtent_Radii)
            radii.x = resolvePx(compounds, shape.radiusX, extent.x);
        else
            radii.x = extentOf(shape.extentX, near.x, far.x);
        if (shape.extentY == PrLayoutRadialExtent_Radii)
            radii.y = resolvePx(compounds, shape.radiusY, extent.y);
        else
            radii.y = extentOf(shape.extentY, near.y, far.y);
    }
    return ShapeEllipse{center, radii};
}

// Returns true if an ellipse encloses nothing.
bool ellipseIsEmpty(ShapeEllipse ellipse) {
    return !(ellipse.radii.x > 0) || !(ellipse.radii.y > 0);
}

// Returns an ellipse as the rectangle that bounds it, with each corner a quarter of the ellipse.
PrCornerRect ellipseShape(ShapeEllipse ellipse) {
    if (ellipseIsEmpty(ellipse))
        return PrCornerRect{};
    PrVec2 c = ellipse.center;
    PrVec2 r = ellipse.radii;
    PrCorner round = prCornerRound(r);
    return PrCornerRect{PrRect{c.x - r.x, c.y - r.y, c.x + r.x, c.y + r.y}, {round, round, round, round}};
}

// Appends a polygon's vertices, each rounded by `round` if it is above zero
// (css-shapes-1/#funcdef-basic-shape-polygon): by an arc of a circle of that radius, tangent to both sides of the
// vertex, whose radius is clamped so that it rounds no more than half of either side.
void polygonPath(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box, PrPath* out) {
    PrVec2 extent{prRectWidth(box), prRectHeight(box)};
    uint32_t count = shape.pointCount;
    if (count == 0)
        return;
    RawArray<PrVec2> points;
    for (uint32_t i = 0; i < count; ++i)
        points.push(PrVec2{
            box.left + resolvePx(compounds, shape.points[2 * i], extent.x),
            box.top + resolvePx(compounds, shape.points[2 * i + 1], extent.y),
        });
    if (!(shape.round > 0) || count < 3) {
        prPathMoveTo(out, points.data[0]);
        for (uint32_t i = 1; i < count; ++i)
            prPathLineTo(out, points.data[i]);
        prPathClose(out);
        points.reset();
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        PrVec2 at = points.data[i];
        PrVec2 before = points.data[(i + count - 1) % count];
        PrVec2 after = points.data[(i + 1) % count];
        PrVec2 a{before.x - at.x, before.y - at.y};
        PrVec2 b{after.x - at.x, after.y - at.y};
        float la = prF32Sqrt(a.x * a.x + a.y * a.y);
        float lb = prF32Sqrt(b.x * b.x + b.y * b.y);
        float cosine = la > 0 && lb > 0 ? prF32Clamp((a.x * b.x + a.y * b.y) / (la * lb), -1, 1) : 1;
        float angle = prF32Acos(cosine);
        float half = prF32Tan(angle / 2);
        // A vertex at which the sides meet straight or fold back is not rounded.
        if (!(la > 0) || !(lb > 0) || !(half > 0) || !prF32IsFinite(half)) {
            if (i == 0)
                prPathMoveTo(out, at);
            else
                prPathLineTo(out, at);
            continue;
        }
        float radius = prF32Min(shape.round, prF32Min(half * la / 2, half * lb / 2));
        float distance = radius / half;
        PrVec2 in{at.x + a.x / la * distance, at.y + a.y / la * distance};
        PrVec2 outward{at.x + b.x / lb * distance, at.y + b.y / lb * distance};
        // The cubic that approximates the arc: its handles lie along the sides, toward the vertex.
        float sweep = kPrF32Pi - angle;
        float handle = 4.0f / 3.0f * prF32Tan(sweep / 4) * radius / distance;
        PrVec2 c1{in.x + (at.x - in.x) * handle, in.y + (at.y - in.y) * handle};
        PrVec2 c2{outward.x + (at.x - outward.x) * handle, outward.y + (at.y - outward.y) * handle};
        if (i == 0)
            prPathMoveTo(out, in);
        else
            prPathLineTo(out, in);
        prPathCubicTo(out, c1, c2, outward);
    }
    prPathClose(out);
    points.reset();
}

// ---------------------------------------------------------------------------------------------------------------------
// Filters

// Returns the matrix that mixes `full`, the matrix of the whole effect, with the identity by `amount`
// (filter-effects-1/#grayscaleEquivalent, filter-effects-1/#sepiaEquivalent).
PrAffine4 mixedMatrix(const float full[3][3], float amount) {
    PrAffine4 m{};
    for (uint32_t r = 0; r < 3; ++r) {
        for (uint32_t c = 0; c < 3; ++c)
            m.m[r][c] = full[r][c] * amount + (r == c ? 1 - amount : 0);
    }
    m.m[3][3] = 1;
    return m;
}

// Appends a node of `kind` that reads `input`, set up by `fill`, and returns it.
template <typename Fill>
PrDrawFilterInput addNode(PrDrawFilterBuilder* builder, PrDrawFilterKind kind, PrDrawFilterInput input, Fill fill) {
    PrDrawFilterNode node{};
    node.kind = kind;
    node.space = PrColorSpace_Srgb;
    node.inputs[0] = input;
    fill(node);
    return prDrawFilterBuilderAdd(builder, &node);
}

// Returns a transfer function of a straight line.
PrDrawTransfer linear(float slope, float intercept) {
    return PrDrawTransfer{.kind = PrDrawTransferKind_Linear, .slope = slope, .intercept = intercept};
}

PrDrawFilterInput appendFunction(const PrLayoutFilter& f, PrDrawFilterInput input, PrImageEdgeMode edge,
        PrDrawFilterBuilder* builder) {
    float a = f.amount;
    switch (f.kind) {
        case PrLayoutFilterKind_Blur:
            return addNode(builder, PrDrawFilterKind_Blur, input, [&](PrDrawFilterNode& n) {
                n.blur = PrDrawFilterBlur{.sigma = PrVec2{a, a}, .edge = edge};
            });
        case PrLayoutFilterKind_DropShadow:
            return addNode(builder, PrDrawFilterKind_Shadow, input, [&](PrDrawFilterNode& n) {
                n.shadow = PrDrawFilterShadow{.offset = f.offset, .sigma = PrVec2{f.sigma, f.sigma}, .color = f.color};
            });
        case PrLayoutFilterKind_Brightness:
        case PrLayoutFilterKind_Contrast:
        case PrLayoutFilterKind_Invert:
        case PrLayoutFilterKind_Opacity:
            return addNode(builder, PrDrawFilterKind_ComponentTransfer, input, [&](PrDrawFilterNode& n) {
                // The tables of invert() and opacity() (filter-effects-1/#invertEquivalent), as the lines through their
                // two values.
                PrDrawTransfer color{.kind = PrDrawTransferKind_Identity};
                PrDrawTransfer alpha{.kind = PrDrawTransferKind_Identity};
                if (f.kind == PrLayoutFilterKind_Brightness)
                    color = linear(a, 0);
                else if (f.kind == PrLayoutFilterKind_Contrast)
                    color = linear(a, 0.5f - 0.5f * a);
                else if (f.kind == PrLayoutFilterKind_Invert)
                    color = linear(1 - 2 * a, a);
                else
                    alpha = linear(a, 0);
                n.transfer[PrDrawChannel_R] = color;
                n.transfer[PrDrawChannel_G] = color;
                n.transfer[PrDrawChannel_B] = color;
                n.transfer[PrDrawChannel_A] = alpha;
            });
        case PrLayoutFilterKind_Grayscale:
        case PrLayoutFilterKind_Sepia:
        case PrLayoutFilterKind_Saturate:
        case PrLayoutFilterKind_HueRotate:
            return addNode(builder, PrDrawFilterKind_ColorMatrix, input, [&](PrDrawFilterNode& n) {
                static const float kGray[3][3] = {{kRed, kGreen, kBlue}, {kRed, kGreen, kBlue}, {kRed, kGreen, kBlue}};
                static const float kSepia[3][3] = {
                    {0.393f, 0.769f, 0.189f}, {0.349f, 0.686f, 0.168f}, {0.272f, 0.534f, 0.131f},
                };
                if (f.kind == PrLayoutFilterKind_Grayscale)
                    n.matrix = mixedMatrix(kGray, a);
                else if (f.kind == PrLayoutFilterKind_Sepia)
                    n.matrix = mixedMatrix(kSepia, a);
                else if (f.kind == PrLayoutFilterKind_Saturate)
                    n.matrix = prDrawColorMatrixSaturate(a);
                else
                    n.matrix = prDrawColorMatrixHueRotate(a);
            });
        default:
            return input;
    }
}

// Returns the filter of the list at `index`, for a box whose border box is `box` and whose source filters' object
// bounding box is `bounds` (PrLayoutSourceFunctions::filter), or null for none. The region of a source that ends the
// list is the filter's region. Sets `spaced` if a source is in the list, whose nodes may have regions in the border
// box's space. Sets `hidden` if a source hides the box. A backdrop's blur reads past its edges by mirroring
// (filter-effects-2/#backdrop-filter-operation), within `edges`, which are its region.
const PrDrawFilter* PR_NULLABLE filterOf(const LayoutEffectLists* lists,
        PrLayoutFilterIndex index, PrRect box, PrRect bounds, bool backdrop, PrRect edges, bool* spaced, bool* hidden) {
    *spaced = false;
    PrRect region{};
    if (index == kPrLayoutFilterNone)
        return nullptr;
    const LayoutEffectEntry& entry = layoutEffectAt(lists, LayoutEffectKind_Filter, index);
    PrDrawFilterBuilder* builder = prDrawFilterBuilderCreate();
    if (backdrop)
        prDrawFilterBuilderSetRegion(builder, edges);
    PrDrawFilterInput at = backdrop ? PrDrawFilterInput_Backdrop : PrDrawFilterInput_Source;
    uint32_t added = 0;
    for (uint32_t i = 0; i < entry.filterCount && !*hidden; ++i) {
        const PrLayoutFilter& f = entry.filters[i];
        region = PrRect{};
        if (f.kind == PrLayoutFilterKind_Source) {
            const PrLayoutSourceFunctions* functions = f.source.functions;
            if (functions == nullptr || functions->filter == nullptr)
                continue;
            PrDrawFilterInput from = at;
            if (!layoutSourceFilterAppend(f.source, box, bounds, builder, &at, &region)) {
                *hidden = true;
                break;
            }
            if (at != from)
                ++added;
            *spaced = true;
            continue;
        }
        at = appendFunction(f, at, backdrop ? PrImageEdgeMode_Mirror : PrImageEdgeMode_None, builder);
        ++added;
    }
    // A list whose items added nothing still filters, as an identity, so that its box keeps its group.
    if (!*hidden && added == 0)
        at = addNode(builder, PrDrawFilterKind_Offset, at, [](PrDrawFilterNode& n) { n.offset = PrVec2{0, 0}; });
    if (!backdrop)
        prDrawFilterBuilderSetRegion(builder, region);
    const PrDrawFilter* filter = *hidden ? nullptr : prDrawFilterCreate(builder);
    prDrawFilterBuilderDestroy(builder);
    return filter;
}

// ---------------------------------------------------------------------------------------------------------------------
// Masks

// A mask layer as drawn: the picture whose values mask over its area, and how its values are read. A transparent layer
// has no picture.
struct DrawnLayer {
    const PrDrawPicture* PR_NULLABLE picture;
    PrRect area;
    PrDrawMaskMode mode;
    PrColorSpace space;
};

// Returns the operator that composites a layer of `composite` onto the layers below it: the operator itself, as
// css-masking-1/#the-mask-composite maps add, subtract, intersect and exclude.
PrDrawComposite layerOperator(PrDrawComposite composite) {
    return composite;
}

// Returns the natural size of an image, in px, or `fallback` in an axis in which it has none.
PrVec2 naturalOf(const PrLayoutBackgroundLayer& image, PrVec2 fallback) {
    if (image.kind == PrLayoutImageKind_Gradient)
        return fallback;
    return PrVec2{
        image.natural.width.raw >= 0 ? prLayoutUnitToPx(image.natural.width) : fallback.x,
        image.natural.height.raw >= 0 ? prLayoutUnitToPx(image.natural.height) : fallback.y,
    };
}

// Returns the units of the source of an image (layoutImageSource) to the px of its natural size `natural` in each axis:
// the pixels of an unfiltered raster image, as many to the px as its natural resolution says
// (css-images-4/#the-image-resolution), or px for a filtered image or one of no pixels of its own.
PrVec2 pixelsPerPxOf(const PrLayoutBackgroundLayer& image, PrVec2 natural) {
    if (image.kind != PrLayoutImageKind_Image || image.filterCount != 0 || !(natural.x > 0) || !(natural.y > 0))
        return PrVec2{1, 1};
    const PrTextureDesc& desc = *prTextureSourceDesc(image.image);
    PrUVec2 texels = image.upright ? prTextureDescDisplayedExtent(&desc) : desc.extent;
    return PrVec2{float(texels.x) / natural.x, float(texels.y) / natural.y};
}

// Draws a mask border into a picture of its own (css-masking-1/#masking-with-the-mask-border-image): the nine pieces of
// its image placed in the border image area, the border box grown by the outsets, as border-image places them
// (css-backgrounds-3/#border-image-process). The middle masks nothing unless the slices fill it. `border` is the box's
// border box and `widths` its border's widths. Returns false, with no picture, if the border masks nothing. That
// happens if its area is empty or its image has nothing to draw, for example while the image's texture has not arrived.
bool drawBorder(LayoutTextures* textures, const LayoutCompounds* compounds, const PrLayoutMaskBorder& b, PrRect border,
        const float* widths, DrawnLayer* out) {
    out->mode = b.mode;
    out->space = PrColorSpace_Srgb;
    auto edgeOf = [&](PrLayoutBorderImageKind kind, PrLayoutLength length, float number, float base, uint32_t side) -> float {
        if (kind == PrLayoutBorderImageKind_Number)
            return number * widths[side];
        return prF32Max(resolvePx(compounds, length, base), 0);
    };
    PrVec2 borderExtent{prRectWidth(border), prRectHeight(border)};
    float outsets[PrRectSide_Count];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side)
        outsets[side] = edgeOf(b.outsetKind[side], b.outset[side], b.outsetNumber[side],
            side % 2 == 0 ? borderExtent.y : borderExtent.x, side);
    PrRect area{
        border.left - outsets[PrRectSide_Left], border.top - outsets[PrRectSide_Top],
        border.right + outsets[PrRectSide_Right], border.bottom + outsets[PrRectSide_Bottom],
    };
    PrVec2 extent{prRectWidth(area), prRectHeight(area)};
    out->area = area;
    if (prRectIsEmpty(area))
        return false;
    // An image without natural dimensions takes the border image area's (css-backgrounds-3/#border-image-source). The
    // slices are in the units of the image's source, which a slice's number counts: the pixels of a raster image, and
    // px otherwise (css-backgrounds-3/#border-image-slice). An auto width is a slice's natural size, in px.
    PrVec2 natural = naturalOf(b.image, extent);
    PrVec2 perPx = pixelsPerPxOf(b.image, natural);
    PrDrawNineSlice slices{};
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        float scale = side % 2 == 0 ? perPx.y : perPx.x;
        float whole = (side % 2 == 0 ? natural.y : natural.x) * scale;
        slices.slices[side] = prF32Clamp(resolvePx(compounds, b.slice[side], whole), 0, whole);
        float base = side % 2 == 0 ? extent.y : extent.x;
        if (b.widthKind[side] == PrLayoutBorderImageKind_Auto)
            slices.widths[side] = slices.slices[side] / scale;
        else
            slices.widths[side] = edgeOf(b.widthKind[side], b.width[side], b.widthNumber[side], base, side);
    }
    // Widths that overlap are reduced in proportion (css-backgrounds-3/#border-image-width).
    float factor = 1;
    if (slices.widths[PrRectSide_Left] + slices.widths[PrRectSide_Right] > extent.x)
        factor = prF32Min(factor, extent.x / (slices.widths[PrRectSide_Left] + slices.widths[PrRectSide_Right]));
    if (slices.widths[PrRectSide_Top] + slices.widths[PrRectSide_Bottom] > extent.y)
        factor = prF32Min(factor, extent.y / (slices.widths[PrRectSide_Top] + slices.widths[PrRectSide_Bottom]));
    for (float& width : slices.widths)
        width *= factor;
    slices.horizontal = b.horizontal;
    slices.vertical = b.vertical;
    slices.center = b.fill;
    const PrDrawPicture* drawn = nullptr;
    // The nine slices scale each piece on its own, so they sample linearly whatever the whole would.
    PrDrawSampling whole = PrDrawSampling_Linear;
    PrDrawSource source = layoutImageSource(textures, compounds, b.image, natural, &drawn, &whole);
    if (!prDrawSourceIsValid(source)) {
        // A border whose image has nothing to draw masks nothing, as a border without an image does.
        prDrawPictureRelease(drawn);
        return false;
    }
    PrDrawRecorder* recorder = layoutRecorderBegin(textures);
    PrDrawImageDraw image{.source = source, .destination = area, .sampling = PrDrawSampling_Linear, .slices = &slices};
    prDrawImage(recorder, &image, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    if (!b.fill) {
        // The middle is opaque white, which masks nothing.
        PrRect middle{
            area.left + slices.widths[PrRectSide_Left], area.top + slices.widths[PrRectSide_Top],
            area.right - slices.widths[PrRectSide_Right], area.bottom - slices.widths[PrRectSide_Bottom],
        };
        PrDrawGeometry rect = prDrawGeometryRect(middle);
        if (!prRectIsEmpty(middle))
            prDrawShape(recorder, rect, PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1)});
    }
    out->picture = layoutRecorderFinish(textures, recorder);
    prDrawPictureRelease(drawn);
    return true;
}

// Draws a mask layer of an image into a picture of its own, placed as a background layer in `boxes`. A layer that is
// not clipped paints over `ink`.
void drawImageLayer(LayoutTextures* textures, const LayoutCompounds* compounds, const PrLayoutMaskLayer& layer,
        LayoutBackgroundBoxes boxes, PrRect ink, DrawnLayer* out) {
    out->mode = layer.mode == PrLayoutMaskMode_Luminance ? PrDrawMaskMode_Luminance : PrDrawMaskMode_Alpha;
    out->space = PrColorSpace_Srgb;
    boxes.area = layer.unclipped ? ink : PrRect{};
    out->area = layer.unclipped ? ink : boxes.boxes[prLayoutBackgroundClipBox(layer.image.clip)];
    if (layer.image.kind == PrLayoutImageKind_None || prRectIsEmpty(out->area))
        return;
    PrLayoutBackgroundLayer image = layer.image;
    image.attachment = PrLayoutBackgroundAttachment_Scroll;
    out->picture = layoutBackgroundLayerPicture(textures, compounds, image, boxes);
}

// Combines the drawn layers, from the top layer down, and a border, into one mask (css-masking-1/#layering): each
// layer's values become alpha by its mode, the layers composite from the bottom up by their operators as an isolated
// group, and the border then masks the result. Writes the mask's picture and area to `out`. Returns false if the mask
// masks everything away.
bool combine(LayoutTextures* textures, RawArray<DrawnLayer>& layers, const RawArray<PrDrawComposite>& operators,
        DrawnLayer* border, DrawnLayer* out) {
    *out = DrawnLayer{.mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
    if (border == nullptr && layers.count == 1) {
        *out = layers.data[0];
        layers.data[0].picture = nullptr;
        return out->picture != nullptr && !prRectIsEmpty(out->area);
    }
    PrRect area{};
    for (uint32_t i = 0; i < layers.count; ++i)
        area = layers.data[i].picture != nullptr ? prRectUnion(area, layers.data[i].area) : area;
    bool onlyBorder = layers.count == 0;
    if (onlyBorder && border != nullptr)
        area = border->area;
    if (prRectIsEmpty(area))
        return false;
    PrDrawRecorder* recorder = layoutRecorderBegin(textures);
    PrDrawPaint white{.color = PR_COLOR16(1, 1, 1, 1)};
    PrDrawGeometry fill = prDrawGeometryRect(area);
    // Draws `area` white, masked by `masking`, composited by `composite`.
    auto masked = [&](const DrawnLayer& masking, PrDrawComposite composite) {
        PrDrawMask mask = layoutMaskOf(masking.picture, masking.area, masking.mode, masking.space);
        PrDrawLayer layer = prDrawLayerDefault();
        layer.bounds = area;
        layer.composite = composite;
        layer.mask = &mask;
        prDrawPushLayer(recorder, &layer);
        prDrawShape(recorder, fill, white);
        prDrawPop(recorder);
    };
    for (uint32_t k = layers.count; k-- > 0;) {
        const DrawnLayer& layer = layers.data[k];
        PrDrawComposite composite = k + 1 == layers.count ? PrDrawComposite_SourceOver : operators.data[k];
        if (layer.picture == nullptr) {
            // A transparent layer leaves what lies below it, or clears it.
            if (composite == PrDrawComposite_SourceIn || composite == PrDrawComposite_SourceOut)
                prDrawShape(recorder, fill, PrDrawPaint{.color = white.color, .composite = PrDrawComposite_Clear});
            continue;
        }
        masked(layer, composite);
    }
    // The border masks after the layers, as alpha that the layers' result is multiplied by.
    if (border != nullptr)
        masked(*border, onlyBorder ? PrDrawComposite_SourceOver : PrDrawComposite_DestinationIn);
    out->picture = layoutRecorderFinish(textures, recorder);
    out->area = area;
    return true;
}

// Returns the area of the box's space where its content can show, once the filter and the backdrop of `effects` apply
// to content that inks `ink`, as a group's result lies within its contents spread by its filter
// (prDrawLayerResultArea). The area is unbounded if the result can lie anywhere. A group's operator does not widen it:
// outside the result, the group's layer is transparent whatever a mask holds there.
PrRect shownOf(PrRect ink, const LayoutResolvedEffects& effects) {
    PrDrawLayer layer = prDrawLayerDefault();
    layer.bounds = ink;
    layer.filter = effects.filter;
    layer.backdrop = effects.backdrop;
    PrRect area{};
    if (prDrawLayerResultArea(&layer, &area))
        return area;
    return PrRect{-kPrF32Infinity, -kPrF32Infinity, kPrF32Infinity, kPrF32Infinity};
}

// Returns the area of a mask, which is zero outside it, within `shown`, out to whole px from the area's corner. The
// box's content shows nowhere outside `shown`, so the bound changes no pixel that shows. Whole px from the corner, a
// renderer renders the mask's picture onto the texels that the whole area would.
PrRect boundArea(PrRect area, PrRect shown) {
    PrRect bound{
        area.left + prF32Floor(shown.left - area.left), area.top + prF32Floor(shown.top - area.top),
        area.left + prF32Ceil(shown.right - area.left), area.top + prF32Ceil(shown.bottom - area.top),
    };
    return prRectIntersect(area, bound);
}

// Bounds a drawn layer of a mask to `shown` (boundArea). A layer whose area lies outside it is transparent.
void boundLayer(DrawnLayer* layer, PrRect shown) {
    layer->area = boundArea(layer->area, shown);
    if (prRectIsEmpty(layer->area)) {
        prDrawPictureRelease(layer->picture);
        layer->picture = nullptr;
    }
}

// Resolves the mask at `index` into `out`. A mask layer that is not clipped paints over `ink`. Each layer's area is
// bounded to `shown`, where the box's content can show, so that a mask whose region is far larger than the box, as an
// SVG mask's region in object bounding box units can be, covers no more than the content. Returns false if the box
// draws nothing.
bool resolveMask(const LayoutTree* tree, PrLayoutMaskIndex index, const LayoutBackgroundBoxes& boxes, PrRect ink,
        PrRect shown, const float* widths, LayoutResolvedEffects* out) {
    const LayoutStyles* styles = tree->styles;
    const LayoutEffectEntry& entry = layoutEffectAt(&styles->effectLists, LayoutEffectKind_Mask, index);
    const PrLayoutMask& mask = entry.mask;
    PrRect border = boxes.boxes[PrLayoutVisualBox_BorderBox];
    RawArray<DrawnLayer> layers;
    RawArray<PrDrawComposite> operators;
    bool draws = true;
    for (uint32_t i = 0; i < mask.layerCount && draws; ++i) {
        const PrLayoutMaskLayer& layer = mask.layers[i];
        DrawnLayer drawn{.mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
        if (layer.source.functions != nullptr) {
            // A source draws its mask in place, and decides its own mode unless the layer's mode overrides it.
            if (layer.source.functions->draw == nullptr)
                continue;
            PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
            PrLayoutSourceMask made{.mode = PrDrawMaskMode_Luminance, .space = PrColorSpace_Srgb};
            draws = layer.source.functions->draw(layer.source.context, border, recorder, &made);
            drawn = DrawnLayer{layoutRecorderFinish(tree->textures, recorder), made.area, made.mode, made.space};
            if (layer.mode == PrLayoutMaskMode_Alpha)
                drawn.mode = PrDrawMaskMode_Alpha;
            else if (layer.mode == PrLayoutMaskMode_Luminance)
                drawn.mode = PrDrawMaskMode_Luminance;
        } else {
            drawImageLayer(tree->textures, &styles->compounds, layer, boxes, ink, &drawn);
        }
        boundLayer(&drawn, shown);
        layers.push(drawn);
        operators.push(layerOperator(layer.composite));
    }
    DrawnLayer drawnBorder{};
    bool bordered = draws && mask.border.image.kind != PrLayoutImageKind_None &&
        drawBorder(tree->textures, &styles->compounds, mask.border, border, widths, &drawnBorder);
    // The border multiplies the result, so a border that covers nothing that shows masks everything away.
    if (bordered) {
        boundLayer(&drawnBorder, shown);
        draws = drawnBorder.picture != nullptr;
    }
    DrawnLayer combined{};
    if (draws && (layers.count != 0 || bordered))
        draws = combine(tree->textures, layers, operators, bordered ? &drawnBorder : nullptr, &combined);
    for (uint32_t i = 0; i < layers.count; ++i)
        prDrawPictureRelease(layers.data[i].picture);
    prDrawPictureRelease(drawnBorder.picture);
    layers.reset();
    operators.reset();
    if (!draws) {
        prDrawPictureRelease(combined.picture);
        return false;
    }
    out->mask = combined.picture;
    out->maskArea = combined.area;
    out->maskMode = combined.mode;
    out->maskSpace = combined.space;
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Boxes

// The boxes of a box with effects, in the space of its border box, which reference boxes name, and the radii of the
// border box's corners.
struct EffectBoxes {
    LayoutBackgroundBoxes boxes;
    PrRect margin;
    float widths[PrRectSide_Count];     // the border's widths
    float paddings[PrRectSide_Count];
    float margins[PrRectSide_Count];
};

// Returns the boxes of the box of `node`, whose border box is `border`, styled by `box`. An inline box's percentages of
// padding and margins are of zero.
EffectBoxes boxesOf(const LayoutTree* tree, const LayoutFragment* PR_NULLABLE fragment, const PrLayoutBoxStyle& box,
        PrRect border) {
    const LayoutStyles* styles = tree->styles;
    EffectBoxes out{};
    PrLayoutUnit base =
        fragment != nullptr ? layoutUnitMax(fragment->box.containingInline, kLayoutUnitZero) : kLayoutUnitZero;
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        out.widths[side] = prLayoutUnitToPx(box.border[side]);
        out.paddings[side] = prLayoutUnitToPx(layoutResolve(styles, box.padding[side], base));
        if (layoutLengthIsAuto(box.margin[side]))
            out.margins[side] = 0;
        else
            out.margins[side] = prLayoutUnitToPx(layoutResolve(styles, box.margin[side], base));
    }
    auto inset = [](PrRect r, const float* by, float sign) {
        return PrRect{
            r.left + sign * by[PrRectSide_Left], r.top + sign * by[PrRectSide_Top],
            r.right - sign * by[PrRectSide_Right], r.bottom - sign * by[PrRectSide_Bottom],
        };
    };
    out.boxes.boxes[PrLayoutVisualBox_BorderBox] = border;
    out.boxes.boxes[PrLayoutVisualBox_PaddingBox] = inset(border, out.widths, 1);
    out.boxes.boxes[PrLayoutVisualBox_ContentBox] = inset(out.boxes.boxes[PrLayoutVisualBox_PaddingBox], out.paddings, 1);
    out.margin = inset(border, out.margins, -1);
    return out;
}

// Returns the shape of the reference box `which`, with its corners (css-shapes-1/#shapes-from-box-values): the border
// box's corners, reduced by the border's widths for the padding box and by the padding too for the content box, and
// grown by the margins for the margin box as a shadow's spread grows them.
PrCornerRect referenceShape(const LayoutStyles* styles, const PrLayoutDecorationStyle& decoration,
        const EffectBoxes& boxes, PrLayoutGeometryBox which) {
    PrCornerRect border = layoutBorderShape(styles, decoration, boxes.boxes.boxes[PrLayoutVisualBox_BorderBox]);
    switch (which) {
        case PrLayoutGeometryBox_PaddingBox: return prCornerRectInset(border, boxes.widths);
        case PrLayoutGeometryBox_ContentBox: {
            float insets[PrRectSide_Count];
            for (uint32_t side = 0; side < PrRectSide_Count; ++side)
                insets[side] = boxes.widths[side] + boxes.paddings[side];
            return prCornerRectInset(border, insets);
        }
        case PrLayoutGeometryBox_MarginBox: {
            // A negative margin moves its side inward, and leaves the corners as they are.
            float outsets[PrRectSide_Count];
            for (uint32_t side = 0; side < PrRectSide_Count; ++side)
                outsets[side] = boxes.margins[side] > 0 ? boxes.margins[side] : 0;
            PrCornerRect margin = prCornerRectOutset(border, outsets);
            margin.rect = boxes.margin;
            return prCornerRectFit(margin);
        }
        default: return border;
    }
}

// Returns the reference box `which` of `boxes`.
PrRect referenceBox(const EffectBoxes& boxes, PrLayoutGeometryBox which) {
    return which == PrLayoutGeometryBox_MarginBox ? boxes.margin : boxes.boxes.boxes[which];
}

// The border box of the box of `node` in the space of the layer that paints it: its fragment's extent from the origin,
// or for an inline box, the bounds of its parts and rows in its block container's content, from the line `opening`.
PrRect borderOf(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment, LayoutPieceAt opening) {
    if (fragment->node == node)
        return prLayoutRectToPx(layoutRectAt(kLayoutVecZero, fragment->extent));
    PrLayoutRect bounds{};
    bool any = false;
    LayoutPieces pieces = layoutPiecesFrom(tree->cache, fragment, kLayoutVecZero, node, opening);
    LayoutPiece piece{};
    while (layoutPiecesNext(pieces, &piece)) {
        auto add = [&](PrLayoutRect rect) {
            bounds = any ? layoutRectUnion(bounds, rect) : rect;
            any = true;
        };
        if (piece.kind == LayoutPieceKind_Row) {
            add(layoutRectAt(piece.offset, piece.fragment->extent));
            continue;
        }
        for (uint32_t k = piece.first; k < piece.parts; ++k) {
            const LayoutChild& part = piece.fragment->children[k];
            add(layoutRectAt(piece.offset + part.offset, part.fragment->extent));
        }
    }
    return prLayoutRectToPx(bounds);
}

// Returns the rectangle of the clip property, in `border`'s space (css-masking-1/#clip-property).
PrRect clipRectOf(const LayoutCompounds* compounds, const PrLayoutCompositingStyle& c, PrRect border) {
    float width = prRectWidth(border);
    float height = prRectHeight(border);
    auto edge = [&](uint32_t side, float fallback) {
        return layoutLengthIsAuto(c.clip[side]) ? fallback : resolvePx(compounds, c.clip[side], side % 2 == 0 ? height : width);
    };
    return PrRect{
        border.left + edge(PrRectSide_Left, 0), border.top + edge(PrRectSide_Top, 0),
        border.left + edge(PrRectSide_Right, width), border.top + edge(PrRectSide_Bottom, height),
    };
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Interning

void layoutEffectListsInit(LayoutEffectLists* lists) {
    for (LayoutEffectTable& table : lists->tables)
        table.entries.push(LayoutEffectEntry{});
}

PrLayoutShapeIndex layoutEffectListsInternShape(LayoutEffectLists* lists, LayoutCompounds* compounds,
        const PrLayoutShape& shape) {
    PrLayoutShape own = shape;
    own.pointCount = shape.pointCount < kPrLayoutShapeMaxPoints ? shape.pointCount : uint32_t(kPrLayoutShapeMaxPoints);
    RawArray<uint8_t> key;
    shapeKey(key, own);
    return intern(lists, compounds, LayoutEffectKind_Shape, key, &own, nullptr, nullptr, nullptr, 0);
}

PrLayoutMaskIndex layoutEffectListsInternMask(LayoutEffectLists* lists, LayoutCompounds* compounds, const PrLayoutMask& mask) {
    if (mask.layerCount == 0 && mask.border.image.kind == PrLayoutImageKind_None)
        return kPrLayoutMaskNone;
    RawArray<uint8_t> key;
    maskKey(key, mask);
    return intern(lists, compounds, LayoutEffectKind_Mask, key, nullptr, &mask, nullptr, nullptr, 0);
}

PrLayoutFilterIndex layoutEffectListsInternFilter(LayoutEffectLists* lists, LayoutCompounds* compounds,
        const PrLayoutFilter* filters, uint32_t count) {
    if (count == 0)
        return kPrLayoutFilterNone;
    RawArray<uint8_t> key;
    layoutFilterKey(key, filters, count);
    return intern(lists, compounds, LayoutEffectKind_Filter, key, nullptr, nullptr, filters, nullptr, count);
}

PrLayoutShadowIndex layoutEffectListsInternShadows(LayoutEffectLists* lists, LayoutCompounds* compounds,
        const PrLayoutShadow* shadows, uint32_t count) {
    if (count == 0)
        return kPrLayoutShadowNone;
    RawArray<uint8_t> key;
    key.append(reinterpret_cast<const uint8_t*>(shadows), uint32_t(sizeof(PrLayoutShadow) * count));
    return intern(lists, compounds, LayoutEffectKind_Shadow, key, nullptr, nullptr, nullptr, shadows, count);
}

void layoutEffectListsCountShadows(LayoutEffectLists* lists, PrLayoutShadowIndex shadows, uint32_t delta) {
    countAt(lists->tables[LayoutEffectKind_Shadow], shadows, delta);
}

float layoutShadowsReach(const LayoutEffectLists* lists, PrLayoutShadowIndex shadows) {
    if (shadows == kPrLayoutShadowNone)
        return 0;
    const LayoutEffectEntry& e = layoutEffectAt(lists, LayoutEffectKind_Shadow, shadows);
    float reach = 0;
    for (uint32_t i = 0; i < e.shadowCount; ++i) {
        const PrLayoutShadow& s = e.shadows[i];
        if (s.inset)
            continue;
        float dx = s.offset.x < 0 ? -s.offset.x : s.offset.x;
        float dy = s.offset.y < 0 ? -s.offset.y : s.offset.y;
        // The blur radius is twice the shadow's sigma, as the shadow is recorded.
        float r = (dx > dy ? dx : dy) + prDrawBlurReach(s.blur / 2) + (s.spread > 0 ? s.spread : 0);
        reach = r > reach ? r : reach;
    }
    return reach;
}

void layoutEffectListsCount(LayoutEffectLists* lists, LayoutCompounds* compounds,
        const PrLayoutCompositingStyle& compositing, uint32_t delta) {
    countAt(lists->tables[LayoutEffectKind_Shape], compositing.clipShape, delta);
    countAt(lists->tables[LayoutEffectKind_Mask], compositing.mask, delta);
    countAt(lists->tables[LayoutEffectKind_Filter], compositing.filter, delta);
    countAt(lists->tables[LayoutEffectKind_Filter], compositing.backdrop, delta);
    for (PrLayoutLength length : compositing.clip) {
        PR_ASSERT(layoutLengthIsAuto(length) || prLayoutWordKind(length.bits) < PrLayoutWordKind_Number ||
            prLayoutWordKind(length.bits) == PrLayoutWordKind_Compound);
        layoutCompoundsCount(compounds, length.bits, delta);
    }
    if (compositing.clipKind == PrLayoutClipKind_Source)
        layoutSourceCount(compositing.clipSource, delta);
}

void layoutEffectListsCollect(LayoutEffectLists* lists, LayoutCompounds* compounds) {
    for (uint32_t kind = 0; kind < LayoutEffectKind_Count; ++kind) {
        LayoutEffectTable& table = lists->tables[kind];
        for (uint32_t k = 0; k < table.candidates.count; ++k) {
            uint32_t i = table.candidates.data[k];
            LayoutEffectEntry& e = table.entries.data[i];
            if (!e.live || e.references != 0)
                continue;
            table.index.erase(e.hash, i);
            countEntry(compounds, LayoutEffectKind(kind), e, 0xffffffffu);
            freeEntry(e);
            table.free.push(i);
        }
        table.candidates.clear();
    }
}

bool layoutEffectListsVerify(const LayoutEffectLists* lists) {
    for (const LayoutEffectTable& table : lists->tables) {
        bool covered = layoutCandidatesCover(table.candidates, table.entries.count, [&](uint32_t i) {
            const LayoutEffectEntry& e = table.entries.data[i];
            return e.live && e.references == 0;
        });
        if (!covered)
            return false;
    }
    return true;
}

void layoutEffectListsReset(LayoutEffectLists* lists) {
    for (uint32_t kind = 0; kind < LayoutEffectKind_Count; ++kind) {
        LayoutEffectTable& table = lists->tables[kind];
        for (uint32_t i = 0; i < table.entries.count; ++i) {
            LayoutEffectEntry& e = table.entries.data[i];
            if (!e.live)
                continue;
            // Compounds are freed with the styles, so only what the entry holds outside them is released.
            if (kind == LayoutEffectKind_Mask) {
                for (uint32_t l = 0; l < e.mask.layerCount; ++l) {
                    layoutImageCount(nullptr, e.mask.layers[l].image, 0xffffffffu);
                    layoutSourceCount(e.mask.layers[l].source, 0xffffffffu);
                }
                layoutImageCount(nullptr, e.mask.border.image, 0xffffffffu);
            } else if (kind == LayoutEffectKind_Filter) {
                for (uint32_t f = 0; f < e.filterCount; ++f)
                    layoutSourceCount(e.filters[f].source, 0xffffffffu);
            }
            freeEntry(e);
        }
        table.entries.reset();
        table.free.reset();
        table.candidates.reset();
        table.index.reset();
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Questions

bool layoutCompositingGroups(const PrLayoutCompositingStyle& compositing) {
    const PrLayoutCompositingStyle& c = compositing;
    return c.clipKind != PrLayoutClipKind_None || c.mask != kPrLayoutMaskNone || c.filter != kPrLayoutFilterNone ||
        c.backdrop != kPrLayoutFilterNone || c.blendMode != PrDrawBlendMode_Normal ||
        c.composite != PrDrawComposite_SourceOver || c.isolated || c.backdropRoot;
}

bool layoutStyleBlends(const LayoutStyles* styles, PrLayoutStyleIndex style) {
    if (layoutStyle(styles, style).groups[PrLayoutGroup_Compositing] == 0)
        return false;
    const PrLayoutCompositingStyle& c = layoutCompositingStyle(styles, style);
    return c.blendMode != PrDrawBlendMode_Normal || c.composite != PrDrawComposite_SourceOver;
}

bool layoutIsolatesBlending(const LayoutTree* tree, LayoutNodeIndex node) {
    if (tree->styles->blendingGroups == 0 || !layoutNodeLeadsWhole(tree, node) || !layoutIsStackingContext(tree, node))
        return false;
    LayoutStackedBoxes list = layoutStackingList(tree, node);
    for (uint32_t i = 0; i < list.count; ++i) {
        if (layoutStyleBlends(tree->styles, layoutTreeNode(tree, list.boxes[i].node).style))
            return true;
    }
    return false;
}

bool layoutHasCorners(const PrLayoutDecorationStyle& decoration) {
    for (PrLayoutLength length : decoration.radii) {
        if (length.bits != prLayoutLengthPx(0).bits)
            return true;
    }
    return false;
}

PrCornerRect layoutBorderShape(const LayoutStyles* styles, const PrLayoutDecorationStyle& decoration, PrRect border,
        uint8_t broken) {
    // The sides that meet at each corner.
    static const uint8_t kSides[PrRectCorner_Count] = {
        1u << PrRectSide_Top | 1u << PrRectSide_Left,
        1u << PrRectSide_Top | 1u << PrRectSide_Right,
        1u << PrRectSide_Bottom | 1u << PrRectSide_Right,
        1u << PrRectSide_Bottom | 1u << PrRectSide_Left,
    };
    PrCornerRect shape{.rect = border};
    cornersOf(&styles->compounds, decoration.radii, PrVec2{prRectWidth(border), prRectHeight(border)}, shape.corners);
    for (uint32_t c = 0; c < PrRectCorner_Count; ++c) {
        shape.corners[c].shape = decoration.cornerShapes[c];
        if ((broken & kSides[c]) != 0)
            shape.corners[c].radii = PrVec2{0, 0};
    }
    return prCornerRectFit(shape);
}

bool layoutBorderCorners(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect border,
        PrCorner out[PR_NONNULL PrRectCorner_Count]) {
    const PrLayoutDecorationStyle& decoration =
        layoutDecorationStyle(tree->styles, layoutTreeNode(tree, fragment->node).style);
    if (!layoutHasCorners(decoration))
        return false;
    PrCornerRect shape = layoutBorderShape(tree->styles, decoration, prLayoutRectToPx(border));
    bool curved = false;
    for (uint32_t c = 0; c < PrRectCorner_Count; ++c) {
        out[c] = shape.corners[c];
        curved = curved || (out[c].radii.x > 0 && out[c].radii.y > 0);
    }
    return curved;
}

bool layoutClipCorners(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect clip,
        PrCorner out[PrRectCorner_Count]) {
    const LayoutStyles* styles = tree->styles;
    PrLayoutStyleIndex style = layoutTreeNode(tree, fragment->node).style;
    const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(styles, style);
    if (!layoutHasCorners(decoration))
        return false;
    PrLayoutRect edge = layoutOverflowClipEdge(tree, fragment, layoutBoxStyle(styles, style));
    if (layoutRectWidth(edge) != layoutRectWidth(clip) || layoutRectHeight(edge) != layoutRectHeight(clip))
        return false;
    PrLayoutVec at{clip.left - edge.left, clip.top - edge.top};
    // How far the clip edge lies inside the border edge on each side (insets), or outside it (outsets).
    const PrLayoutUnit in[PrRectSide_Count] = {
        edge.top, fragment->extent.x - edge.right, fragment->extent.y - edge.bottom, edge.left,
    };
    float insets[PrRectSide_Count];
    float outsets[PrRectSide_Count];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        float px = prLayoutUnitToPx(in[side]);
        insets[side] = px > 0 ? px : 0;
        outsets[side] = px < 0 ? -px : 0;
    }
    static_assert(PrRectSide_Top == 0 && PrRectSide_Right == 1 && PrRectSide_Bottom == 2 && PrRectSide_Left == 3,
        "insets are in PrRectSide order");
    PrCornerRect border = layoutBorderShape(styles, decoration, prLayoutRectToPx(layoutRectAt(at, fragment->extent)),
        layoutFragmentSliced(styles, style, fragment));
    PrCornerRect shape = prCornerRectInset(border, insets);
    // A radius grows by an outset as an outer shadow's radius grows by its spread: by less if the radius is smaller
    // than the outset, so that a sharp corner stays sharp (css-backgrounds-3/#shadow-shape).
    auto grow = [](float& r, float outset) {
        if (r > 0 && outset > 0)
            r += r >= outset ? outset : outset * (1 + prF32Pow(r / outset - 1, 3));
    };
    bool curved = false;
    for (uint32_t c = 0; c < PrRectCorner_Count; ++c) {
        PrCorner corner = shape.corners[c];
        bool left = c == PrRectCorner_TopLeft || c == PrRectCorner_BottomLeft;
        bool top = c == PrRectCorner_TopLeft || c == PrRectCorner_TopRight;
        grow(corner.radii.x, outsets[left ? PrRectSide_Left : PrRectSide_Right]);
        grow(corner.radii.y, outsets[top ? PrRectSide_Top : PrRectSide_Bottom]);
        out[c] = corner;
        curved = curved || (corner.radii.x > 0 && corner.radii.y > 0);
    }
    return curved;
}

bool layoutBorderContains(const LayoutStyles* styles, PrLayoutStyleIndex style, PrLayoutRect border, uint8_t broken,
        PrLayoutVec at) {
    if (!layoutRectContains(border, at))
        return false;
    const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(styles, style);
    if (!layoutHasCorners(decoration))
        return true;
    PrCornerRect shape = layoutBorderShape(styles, decoration, prLayoutRectToPx(border), broken);
    return prCornerRectContains(shape, PrVec2{prLayoutUnitToPx(at.x), prLayoutUnitToPx(at.y)});
}

PrLayoutRect layoutClipRect(const LayoutTree* tree, LayoutNodeIndex node, PrLayoutRect border) {
    const LayoutStyles* styles = tree->styles;
    const PrLayoutCompositingStyle& c = layoutCompositingStyle(styles, layoutTreeNode(tree, node).style);
    return prLayoutRectFromPx(clipRectOf(&styles->compounds, c, prLayoutRectToPx(border)));
}

bool layoutCompositingIsBackdropRoot(const PrLayoutCompositingStyle& compositing) {
    const PrLayoutCompositingStyle& c = compositing;
    return c.clipKind != PrLayoutClipKind_None || c.mask != kPrLayoutMaskNone || c.filter != kPrLayoutFilterNone ||
        c.backdrop != kPrLayoutFilterNone || c.blendMode != PrDrawBlendMode_Normal ||
        c.composite != PrDrawComposite_SourceOver || c.backdropRoot;
}

PrDrawFilterInput layoutFilterAppend(const PrLayoutFilter& filter, PrDrawFilterInput input, PrImageEdgeMode edge,
        PrDrawFilterBuilder* builder) {
    PR_ASSERT(filter.kind != PrLayoutFilterKind_Source);
    return appendFunction(filter, input, edge, builder);
}

bool layoutSourceFilterAppend(const PrLayoutSource& source, PrRect box, PrRect bounds, PrDrawFilterBuilder* builder,
        PrDrawFilterInput* at, PrRect* region) {
    PrLayoutSourceFilter result{.result = *at};
    bool draws = source.functions->filter(source.context, box, bounds, *at, builder, &result);
    if (draws)
        *at = result.result;
    *region = result.region;
    return draws;
}

PrDrawMask layoutMaskOf(const PrDrawPicture* picture, PrRect area, PrDrawMaskMode mode, PrColorSpace space) {
    PrDrawMask mask{
        .brush = prDrawBrushImage(prDrawSourcePicture(picture, area), area, PrDrawSampling_Linear),
        .mode = mode,
        .space = space,
    };
    mask.brush.image.tiles.x = PrDrawExtend_None;
    mask.brush.image.tiles.y = PrDrawExtend_None;
    return mask;
}

bool layoutShapeCornerRect(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box,
        PrCornerRect* out) {
    switch (shape.kind) {
        case PrLayoutShapeKind_Inset: *out = insetShape(compounds, shape, box); return true;
        case PrLayoutShapeKind_Circle:
        case PrLayoutShapeKind_Ellipse: *out = ellipseShape(ellipseOf(compounds, shape, box)); return true;
        default: return false;
    }
}

void layoutShapePath(const LayoutCompounds* PR_NULLABLE compounds, const PrLayoutShape& shape, PrRect box, PrPath* out) {
    switch (shape.kind) {
        case PrLayoutShapeKind_Inset: prPathAddCornerRect(out, insetShape(compounds, shape, box)); break;
        case PrLayoutShapeKind_Circle:
        case PrLayoutShapeKind_Ellipse: {
            ShapeEllipse ellipse = ellipseOf(compounds, shape, box);
            if (!ellipseIsEmpty(ellipse))
                prPathAddEllipse(out, ellipse.center, ellipse.radii, 0);
            break;
        }
        case PrLayoutShapeKind_Polygon: polygonPath(compounds, shape, box, out); break;
        case PrLayoutShapeKind_Path:
            if (shape.path != nullptr)
                prPathAddPath(out, shape.path, prAffine2Translate(PrVec2{box.left, box.top}));
            break;
        default: break;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Resolving a box's effects

bool layoutEffectsResolve(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment,
        LayoutPieceAt opening, PrRect ink, LayoutResolvedEffects* out) {
    *out = LayoutResolvedEffects{};
    const LayoutStyles* styles = tree->styles;
    PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
    if (layoutStyle(styles, style).groups[PrLayoutGroup_Compositing] == 0)
        return false;
    const PrLayoutCompositingStyle& c = layoutCompositingStyle(styles, style);
    const PrLayoutBoxStyle& box = layoutBoxStyle(styles, style);
    const LayoutCompounds* compounds = &styles->compounds;
    bool inlineBox = fragment->node != node;
    PrRect border = borderOf(tree, node, fragment, opening);
    EffectBoxes boxes = boxesOf(tree, inlineBox ? nullptr : fragment, box, border);
    out->blendMode = c.blendMode;
    out->composite = c.composite;
    out->isolated = c.isolated;
    out->backdropRoot = layoutCompositingIsBackdropRoot(c);
    if (box.clipped) {
        out->clipsRect = true;
        out->clipRect = clipRectOf(compounds, c, border);
    }
    switch (c.clipKind) {
        case PrLayoutClipKind_Shape: {
            const LayoutEffectEntry& shape = layoutEffectAt(&styles->effectLists, LayoutEffectKind_Shape, c.clipShape);
            PrRect reference = referenceBox(boxes, c.clipBox);
            if (layoutShapeCornerRect(compounds, shape.shape, reference, &out->clipShape)) {
                if (prRectIsEmpty(out->clipShape.rect)) {
                    out->hidden = true;
                    return true;
                }
                out->clipsShape = true;
                break;
            }
            PrPath* path = prPathCreate();
            layoutShapePath(compounds, shape.shape, reference, path);
            out->clipRule = shape.shape.rule;
            if (prPathVerbCount(path) == 0) {
                prPathDestroy(path);
                out->hidden = true;
                return true;
            }
            out->clipPath = path;
            break;
        }
        case PrLayoutClipKind_Box: {
            PrCornerRect shape = referenceShape(styles, layoutDecorationStyle(styles, style), boxes, c.clipBox);
            if (prRectIsEmpty(shape.rect)) {
                out->hidden = true;
                return true;
            }
            out->clipsShape = true;
            out->clipShape = shape;
            break;
        }
        case PrLayoutClipKind_Source: {
            const PrLayoutSourceFunctions* functions = c.clipSource.functions;
            if (functions == nullptr || functions->draw == nullptr)
                break;
            PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
            PrLayoutSourceMask made{.mode = PrDrawMaskMode_Alpha, .space = PrColorSpace_Srgb};
            if (!functions->draw(c.clipSource.context, border, recorder, &made) || prRectIsEmpty(made.area)) {
                layoutRecorderDiscard(tree->textures, recorder);
                out->hidden = true;
                return true;
            }
            out->coverage = layoutRecorderFinish(tree->textures, recorder);
            out->coverageArea = made.area;
            break;
        }
        default: break;
    }
    bool hidden = false;
    out->filter = filterOf(&styles->effectLists, c.filter, border, prRectUnion(border, ink), false, PrRect{},
        &out->filterSpaced, &hidden);
    // A document's root is the outermost backdrop root, so nothing lies beneath it within one, and its backdrop filter
    // reads nothing (filter-effects-2/#BackdropRoot). What a box of the top layer lies over is beneath it.
    bool root = layoutIsDocumentRoot(tree, node);
    // A box without area filters nothing beneath it. The backdrop filter is part of the box's own painting, so an
    // invisible box draws none, even if its descendants show (CSS2/#visibility).
    bool visible = layoutColorStyle(styles, style).visibility == PrLayoutVisibility_Visible;
    if (!hidden && !root && visible && c.backdrop != kPrLayoutFilterNone && !prRectIsEmpty(border)) {
        bool unused = false;
        out->backdrop = filterOf(&styles->effectLists, c.backdrop, border, border, true, border, &unused, &hidden);
        out->backdropBounds = prRectUnion(border, ink);
        // The layer starts with the backdrop erased outside the corners. The backdrop's region is the border box, so it
        // draws nothing outside the box to erase.
        PrCornerRect shape = layoutBorderShape(styles, layoutDecorationStyle(styles, style), border);
        if (out->backdrop != nullptr && layoutHasCorners(layoutDecorationStyle(styles, style))) {
            PrPath* outside = prPathCreate();
            prPathAddRect(outside, shape.rect);
            prPathAddCornerRect(outside, shape);
            PrDrawRecorder* recorder = layoutRecorderBegin(tree->textures);
            PrDrawGeometry geometry = prDrawGeometryPath(outside, PrPathFillRule_EvenOdd);
            prDrawShape(recorder, geometry,
                PrDrawPaint{.color = PR_COLOR16(1, 1, 1, 1), .composite = PrDrawComposite_DestinationOut});
            out->backdropErase = layoutRecorderFinish(tree->textures, recorder);
            prPathDestroy(outside);
        }
    }
    // A clip that a source drew and the mask matter only where the content can show, which bounds their areas.
    PrRect shown = shownOf(ink, *out);
    if (!hidden && out->coverage != nullptr) {
        out->coverageArea = boundArea(out->coverageArea, shown);
        hidden = prRectIsEmpty(out->coverageArea);
    }
    if (!hidden && c.mask != kPrLayoutMaskNone)
        hidden = !resolveMask(tree, c.mask, boxes.boxes, ink, shown, boxes.widths, out);
    if (hidden) {
        layoutEffectsReset(out);
        out->hidden = true;
    }
    return true;
}

void layoutEffectsReset(LayoutResolvedEffects* effects) {
    prPathDestroy(effects->clipPath);
    prDrawPictureRelease(effects->coverage);
    prDrawPictureRelease(effects->mask);
    prDrawFilterRelease(effects->filter);
    prDrawFilterRelease(effects->backdrop);
    prDrawPictureRelease(effects->backdropErase);
    *effects = LayoutResolvedEffects{};
}

uint32_t layoutEffectsScopes(const LayoutResolvedEffects& effects, float opacity, bool isolate,
        LayoutEffectScope out[PR_NONNULL kLayoutEffectsMaxScopes]) {
    const LayoutResolvedEffects& e = effects;
    PR_ASSERT(!e.hidden);
    uint32_t count = 0;
    // Takes a scope for a clip, or adds the clip to the scope before it if that holds neither.
    auto clip = [&](PrDrawClip made) {
        LayoutEffectScope& scope = out[count++];
        scope = LayoutEffectScope{.clips = true, .clip = made};
    };
    // Takes a scope for a layer, or adds it to the scope before it if that holds only a clip.
    auto layer = [&]() -> LayoutEffectScope& {
        if (count == 0 || out[count - 1].layered)
            out[count++] = LayoutEffectScope{};
        LayoutEffectScope& scope = out[count - 1];
        scope.layered = true;
        scope.layer = prDrawLayerDefault();
        return scope;
    };
    if (e.clipsRect)
        clip(PrDrawClip{.geometry = prDrawGeometryRect(e.clipRect), .edges = PrDrawEdges_Snapped});
    if (e.clipsShape) {
        bool square = true;
        for (const PrCorner& corner : e.clipShape.corners)
            square = square && prCornerIsSquare(corner);
        PrDrawGeometry shape = square ? prDrawGeometryRect(e.clipShape.rect) : prDrawGeometryCornerRect(e.clipShape);
        clip(PrDrawClip{.geometry = shape, .edges = PrDrawEdges_Antialiased});
    }
    if (e.clipPath != nullptr)
        clip(PrDrawClip{.geometry = prDrawGeometryPath(e.clipPath, e.clipRule), .edges = PrDrawEdges_Antialiased});
    // A clip path that a source drew is its coverage, which masks a layer around the rest.
    if (e.coverage != nullptr) {
        LayoutEffectScope& scope = layer();
        scope.mask = layoutMaskOf(e.coverage, e.coverageArea, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
        scope.layer.mask = &scope.mask;
    }
    bool layered = opacity < 1 || e.filter != nullptr || e.backdrop != nullptr || e.mask != nullptr ||
        e.blendMode != PrDrawBlendMode_Normal || e.composite != PrDrawComposite_SourceOver || e.isolated ||
        e.backdropRoot || isolate;
    if (!layered)
        return count;
    LayoutEffectScope& scope = layer();
    PrDrawLayer& l = scope.layer;
    l.opacity = opacity;
    l.blendMode = e.blendMode;
    l.composite = e.composite;
    l.isolated = true;
    l.backdropRoot = e.backdropRoot;
    l.filter = e.filter;
    l.backdrop = e.backdrop;
    if (e.backdrop != nullptr)
        l.bounds = e.backdropBounds;
    if (e.mask != nullptr) {
        scope.mask = layoutMaskOf(e.mask, e.maskArea, e.maskMode, e.maskSpace);
        l.mask = &scope.mask;
    }
    scope.content = e.backdropErase;
    PR_ASSERT(count <= kLayoutEffectsMaxScopes);
    return count;
}

bool layoutEffectsContain(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment,
        LayoutPieceAt opening, PrVec2 at) {
    const LayoutStyles* styles = tree->styles;
    PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
    if (layoutStyle(styles, style).groups[PrLayoutGroup_Compositing] == 0)
        return true;
    const PrLayoutCompositingStyle& c = layoutCompositingStyle(styles, style);
    const PrLayoutBoxStyle& box = layoutBoxStyle(styles, style);
    bool inlineBox = fragment->node != node;
    PrRect border = borderOf(tree, node, fragment, opening);
    switch (c.clipKind) {
        case PrLayoutClipKind_Shape:
        case PrLayoutClipKind_Box: {
            // The box is hit within the shape that layoutEffectsResolve clips to.
            EffectBoxes boxes = boxesOf(tree, inlineBox ? nullptr : fragment, box, border);
            PrCornerRect corners{};
            if (c.clipKind == PrLayoutClipKind_Box) {
                corners = referenceShape(styles, layoutDecorationStyle(styles, style), boxes, c.clipBox);
                return !prRectIsEmpty(corners.rect) && prCornerRectContains(corners, at);
            }
            const LayoutEffectEntry& shape = layoutEffectAt(&styles->effectLists, LayoutEffectKind_Shape, c.clipShape);
            PrRect reference = referenceBox(boxes, c.clipBox);
            if (layoutShapeCornerRect(&styles->compounds, shape.shape, reference, &corners))
                return !prRectIsEmpty(corners.rect) && prCornerRectContains(corners, at);
            PrPath* path = prPathCreate();
            layoutShapePath(&styles->compounds, shape.shape, reference, path);
            bool inside = prPathContains(path, at, shape.shape.rule);
            prPathDestroy(path);
            return inside;
        }
        case PrLayoutClipKind_Source: {
            const PrLayoutSourceFunctions* functions = c.clipSource.functions;
            return functions == nullptr || functions->contains == nullptr ||
                functions->contains(c.clipSource.context, border, at);
        }
        default: return true;
    }
}

} // namespace pr_impl
