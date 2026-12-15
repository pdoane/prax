// The fragment builder's walk of a list, which turns the list's commands into instances whose coverage, clips and paint
// a fragment shader evaluates.
//
// A build walks the list in the same way as every backend. Each painting command becomes instances of its color, and a
// paint record if its brush or compositing needs one. A filled and antialiased rectangle, rounded rectangle or ellipse
// with round corners is one instance whose kind computes the shape's coverage. A shadow is one instance that blurs its
// shape and cuts out its caster. Glyphs and paths drawn without rotation or skew at modest sizes are instances of the
// atlas's coverage, which persists from build to build. Everything else becomes paths in target pixels, filled as the
// options' `paths` selects: triangles tessellated with a one-pixel fringe for their coverage, or instances of sparse
// coverage.
//
// The clips in force are one record: the intersection of the rectangle clips, the rounded or turned rectangles under a
// transform of the plane, and a mask layer that any other clip draws into.

#include "draw/backends/fragment/src/draw_fragment_walk.h"

#include "pr/color_ycbcr.h"
#include "pr/draw_commands.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/draw_shared_atlas.h"
#include "pr/draw_transform.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/mem.h"
#include "pr/path_polyline.h"
#include "pr/path_sparse.h"
#include "pr/path_tessellator.h"
#include "pr/raw_array.h"
#include "pr/texture_ycbcr.h"
#include "pr/vec.h"

#include "draw/backends/fragment/src/draw_fragment_group.h"
#include "draw/backends/fragment/src/draw_fragment_kept.h"

namespace pr_impl {

namespace {

// The largest distance of a flattened curve from the curve, in target pixels, for tessellated paths and for sparse
// paths. The segments of sparse paths cost no vertices.
constexpr float kTolerance = 0.25f;
constexpr float kSparseTolerance = 0.05f;

// The width of the band that antialiases a tessellated edge, in target pixels.
constexpr float kFringe = 1;

// The smallest cell of a mapped stroke's grid, in pixels, and the maximum number of cells along a side.
constexpr float kMapCell = 16;
constexpr float kMapCells = 64;

uint64_t colorBits(PrColor16 c) {
    return uint64_t(c.r) | uint64_t(c.g) << 16 | uint64_t(c.b) << 32 | uint64_t(c.a) << 48;
}

// ---------------------------------------------------------------------------------------------------------------------
// Ramps

// Returns the index of the gradient's ramp for the color. The ramp is written into the frame the first time this build
// asks for it, for this gradient or any gradient with the same ramp.
uint32_t rampOf(FragmentWalk& w, const PrDrawBrush* brush, PrColor color) {
    Fragment* f = w.f;
    const uint32_t hash = uint32_t(prDrawGradientRampHash(brush, color));
    const uint32_t found = f->rampIndex.find(hash, [&](uint32_t i) {
        return prDrawGradientRampEquals(f->ramps.data[i].brush, f->ramps.data[i].color, brush, color);
    });
    if (found != kHashMissing)
        return f->ramps.data[found].index;
    f->rampIndex.insert(hash, f->ramps.count);
    RawArray<PrDrawRampPiece>& pieces = w.b->rampPieces;
    const uint32_t first = pieces.count;
    pieces.resize(first + prDrawGradientRampMaxPieces(brush->stopCount));
    RawArray<PrColor>& colors = w.rampColors;
    colors.resize(prDrawGradientRampMaxColors(brush->stopCount, kFragmentRampResolution));
    uint32_t count =
        prDrawGradientRamp(brush, color, PrColorSpace_Srgb, kFragmentRampResolution, pieces.data + first, colors.data);
    pieces.resize(first + count);
    colors.resize(prDrawRampColorCount(pieces.data + first, count));
    // The table holds the colors at its steps. A step that two pieces meet within, or at the end of, is marked with the
    // piece that holds its start, so a shader finds the exact color there from the pieces.
    constexpr uint32_t kSteps = kFragmentRampResolution;
    // The steps rise through the pieces in order, as prDrawRampPieceAt and prDrawRampColor find them.
    const PrDrawRampPiece* ramp = pieces.data + first;
    uint32_t piece = 0;
    for (uint32_t i = 0; i <= kSteps; ++i) {
        float t = float(i) / float(kSteps);
        while (t > ramp[piece].end || (t == ramp[piece].end && t < 1))
            ++piece;
        const PrDrawRampPiece& p = ramp[piece];
        const PrColor* c = colors.data + p.first;
        PrColor at = c[0];
        if (p.count > 1) {
            float x = (t - p.start) / (p.end - p.start) * float(p.count - 1);
            float k = prF32Clamp(prF32Floor(x), 0, float(p.count - 2));
            float u = prF32Clamp(x - k, 0, 1);
            const PrColor& a = c[uint32_t(k)];
            const PrColor& b = c[uint32_t(k) + 1];
            at = PrColor{a.r + (b.r - a.r) * u, a.g + (b.g - a.g) * u, a.b + (b.b - a.b) * u, a.a + (b.a - a.a) * u};
        }
        w.b->rampTables.push(fragmentRecordColor(w, at));
        if (i == kSteps)
            break;
        float end = float(i + 1) / float(kSteps);
        bool meets = p.end < end || (p.end == end && end < 1);
        w.b->rampCells.push(meets ? first + piece + 1 : 0);
    }
    w.b->rampCells.push(first + 1);
    w.b->rampCells.push(first + count);
    // The pieces name colors in the frame's colors.
    const uint32_t base = w.b->rampColors.count;
    for (uint32_t i = first; i < pieces.count; ++i)
        pieces.data[i].first += base;
    for (uint32_t i = 0; i < colors.count; ++i)
        w.b->rampColors.push(fragmentRecordColor(w, colors.data[i]));
    uint32_t index = w.b->rampTables.count / (kSteps + 1) - 1;
    f->ramps.push(FragmentCachedRamp{brush, color, index});
    return index;
}

// ---------------------------------------------------------------------------------------------------------------------
// Instances and records

// Returns a paint record of the color alone, composited with the walk's current operator and blend mode.
FragmentPaint plainPaint(const FragmentWalk& w) {
    FragmentPaint r{};
    r.brush = prMatrix3FromAffine2(prAffine2Identity());
    r.kind = FragmentPaintKind_Solid;
    r.composite = w.composite;
    r.blendMode = w.blendMode;
    r.knockout = w.knockouts.last() ? 1 : 0;
    return r;
}

// Sets whether the paint's texels span its texture whole along each axis.
void setWhole(FragmentPaint& r, PrRect texels, float width, float height) {
    r.wholeX = texels.left == 0 && texels.right == width;
    r.wholeY = texels.top == 0 && texels.bottom == height;
}

// Returns the sampler that an Image paint read by FragmentImageRead_Sampler filters its texels with. Along each axis,
// it addresses by the tile mode if the texels span the texture whole, and is transparent past the texture's edge
// otherwise. A copy that is filtered on its own (PrDrawTileFlag_Clamped) pads, and tiles with spacing are transparent
// between them. Mipmap sampling reads along the pixel's footprint, which a mapped stroke's image has none of.
uint32_t imageSampler(const FragmentPaint& r) {
    bool clamped = (r.tileFlags & PrDrawTileFlag_Clamped) != 0;
    auto address = [&](uint32_t mode, float spacing, bool whole) -> uint32_t {
        bool wraps = mode == PrDrawExtend_Repeat || mode == PrDrawExtend_Reflect;
        if (!whole || mode == PrDrawExtend_None)
            return FragmentAddress_Zero;
        if (mode == PrDrawExtend_Pad || (wraps && clamped))
            return FragmentAddress_Clamp;
        if (spacing > 0)
            return FragmentAddress_Zero;
        return mode == PrDrawExtend_Repeat ? FragmentAddress_Repeat : FragmentAddress_Mirror;
    };
    uint32_t sampler = address(r.tileX, r.spacing.x, r.wholeX != 0) * 4 + address(r.tileY, r.spacing.y, r.wholeY != 0);
    if (r.sampling == PrDrawSampling_Mipmap && (r.pieceCount != 0 || r.map == 0))
        sampler += kFragmentAnisotropicSamplers;
    return sampler;
}

// Returns the ink with its color scaled by `factor`.
FragmentInk fadedInk(FragmentInk ink, float factor) {
    float f = prF32Clamp(factor, 0, 1);
    PrColor c = ink.color;
    ink.color = PrColor{c.r * f, c.g * f, c.b * f, c.a * f};
    return ink;
}

// Returns how an Image paint reads its texture. The hardware's samplers serve every case except three: a filter whose
// taps must stay within a part of the texture, unless the sampling has a gutter (PrDrawSamplingFlag_Gutter), an opaque
// texture whose taps can land on no texel, since the samplers' transparent texels would read as opaque, and, on a
// device whose samplers cannot read transparency past the texture's edge (`border` false), any tap that must read
// transparent there. A copy that is filtered on its own (PrDrawTileFlag_Clamped) is read as a tile that extends by Pad.
// The shader leaves the gaps between such copies empty.
FragmentImageRead imageRead(PrDrawSampling sampling, FragmentAlpha alpha, const PrDrawTiles& tiles,
        PrRect texels, float width, float height, bool border) {
    PrDrawSampling kind = PrDrawSampling(sampling & PrDrawSamplingFlag_Kind);
    if (kind == PrDrawSampling_Nearest)
        return FragmentImageRead_Sampler;
    bool gutter = (sampling & PrDrawSamplingFlag_Gutter) != 0;
    bool clamped = (tiles.flags & PrDrawTileFlag_Clamped) != 0;
    auto copied = [&](PrDrawExtend mode) -> PrDrawExtend {
        return clamped && (mode == PrDrawExtend_Repeat || mode == PrDrawExtend_Reflect) ? PrDrawExtend(PrDrawExtend_Pad) : mode;
    };
    const PrDrawExtend modes[2] = {copied(tiles.x), copied(tiles.y)};
    const bool spaced[2] = {!clamped && tiles.spacing.x > 0, !clamped && tiles.spacing.y > 0};
    const bool whole[2] = {texels.left == 0 && texels.right == width, texels.top == 0 && texels.bottom == height};
    for (uint32_t axis = 0; axis < 2; ++axis) {
        bool wraps = modes[axis] == PrDrawExtend_Repeat || modes[axis] == PrDrawExtend_Reflect;
        bool transparent = modes[axis] == PrDrawExtend_None || (wraps && spaced[axis]);
        if (alpha == FragmentAlpha_Opaque && transparent)
            return FragmentImageRead_Texels;
        // Pad keeps every tap that has weight within the texels, so only the other modes read past the texture's edge.
        if (!border && (transparent || (!whole[axis] && modes[axis] != PrDrawExtend_Pad)))
            return FragmentImageRead_Texels;
        // Pad within a part of the texture stays exact only for a bilinear filter of the first level, whose taps beyond
        // the clamped point have no weight.
        if (!whole[axis] && !gutter && (modes[axis] != PrDrawExtend_Pad || kind != PrDrawSampling_Linear))
            return FragmentImageRead_Texels;
    }
    return FragmentImageRead_Sampler;
}

// Returns plane `plane` of the host's texture of Y'CbCr as the frame's records name it: an entry of the host's texture,
// which the device reads the plane's texture at (FragmentPlane). A plane that the build reads more than once takes one
// entry.
uint32_t planeEntry(FragmentWalk& w, PrGpuTexture texture, uint32_t plane) {
    for (const FragmentPlane& known : w.b->planes) {
        if (known.texture.id == texture.id && known.plane == plane)
            return known.entry + 1;
    }
    w.b->hostTextures.push(texture);
    FragmentTexture entry{};
    entry.hostTexture = w.b->hostTextures.count;
    w.b->planes.push(FragmentPlane{.texture = texture, .plane = plane, .entry = w.b->textures.count});
    w.b->textures.push(entry);
    return w.b->textures.count;
}

// Returns the source's texture as the frame's instances and records name it. A host texture takes an entry of its own,
// which every source in that texture shares, so that a draw through slots binds the texture once for all of them. So
// does a host's texture of Y'CbCr, whose entry the driver fills with the texture that it resolves it into.
uint32_t tableOfSource(FragmentWalk& w, const FragmentSourceTexture& source) {
    if (source.ycbcr != 0) {
        FragmentYcbcr& picture = w.b->ycbcrs.data[source.ycbcr - 1];
        if (picture.entry == kArrayMissing) {
            picture.entry = w.b->textures.count;
            w.b->textures.push(FragmentTexture{});
        }
        return picture.entry + 1;
    }
    if (source.hostTexture.id == 0)
        return fragmentTableOf(w, source.texture);
    // The entries of host textures share the table's index with the others, under a hash of their own.
    uint32_t hash = uint32_t(prHashFold(source.hostTexture.id, 0x686f7374u));
    uint32_t found = w.f->tableIndex.find(hash, [&](uint32_t i) {
        const FragmentTexture& e = w.b->textures.data[i];
        return e.hostTexture != 0 && w.b->hostTextures.data[e.hostTexture - 1].id == source.hostTexture.id;
    });
    if (found != kHashMissing)
        return found + 1;
    w.b->hostTextures.push(source.hostTexture);
    FragmentTexture entry{};
    entry.hostTexture = w.b->hostTextures.count;
    w.f->tableIndex.insert(hash, w.b->textures.count);
    w.b->textures.push(entry);
    return w.b->textures.count;
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

// Returns the depth in the walk's `layers` of the innermost entry of the layer, or kArrayMissing if the layer is not
// open or is the target.
uint32_t openDepth(const FragmentWalk& w, uint32_t layer) {
    uint32_t depth = w.layers.count;
    while (depth > 0 && w.layers.data[depth - 1] != layer)
        --depth;
    return depth == 0 || layer == 0 ? kArrayMissing : depth - 1;
}

// Readies the instance that reads the destination over `pixels` to read a snapshot of its layer, on a device that
// cannot read its target. It joins the open batch if its pixels touch none of the batch's, and otherwise a copy pass
// takes a new snapshot of the layer, which the pass after it reads. The batch's copy grows to cover its pixels.
void snapshotFor(FragmentWalk& w, PrIRect pixels) {
    constexpr uint32_t kBatchMax = 64;
    uint32_t layer = w.layers.last();
    PR_ASSERT(layer != 0 && "a list that reads the destination draws into a layer of its own");
    if (layer == 0)
        return;
    if (w.snapshotCopy != 0 && w.snapshotRects.count < kBatchMax) {
        bool overlaps = false;
        for (uint32_t i = 0; i < w.snapshotRects.count && !overlaps; ++i)
            overlaps = !prIRectIsEmpty(prIRectIntersect(w.snapshotRects.data[i], pixels));
        if (!overlaps) {
            w.snapshotRects.push(pixels);
            FragmentPass& copy = w.b->passes.data[w.snapshotCopy - 1];
            copy.box = prIRectUnion(copy.box, pixels);
            return;
        }
    }
    FragmentLayer drawn = w.b->layers.data[layer - 1];
    uint32_t snapshot = 0;
    for (uint32_t i = w.b->passes.count; i-- > 0 && snapshot == 0;) {
        if (w.b->passes.data[i].copy != 0 && w.b->passes.data[i].layer == layer)
            snapshot = w.b->passes.data[i].copy;
    }
    if (snapshot == 0) {
        uint32_t texture = ++w.f->nextTexture;
        w.f->layerIndex.insert(texture, w.b->layers.count);
        w.b->layers.push(FragmentLayer{
            .texture = texture,
            .origin = drawn.origin,
            .extent = drawn.extent,
            .cause = PrDrawLayerCause_Snapshot,
            .precise = drawn.precise,
        });
        snapshot = w.b->layers.count;
    }
    // The copy reads what the layer's pass has drawn so far, so it splits the list.
    ++w.b->listSplits;
    fragmentClosePass(w, w.passes.last());
    uint32_t copy = fragmentAddPass(w, FragmentPass{.layer = layer, .copy = snapshot, .box = pixels});
    fragmentClosePass(w, copy);
    w.passes.last() = fragmentAddPass(w, FragmentPass{.layer = layer, .snapshot = snapshot});
    w.snapshotCopy = copy + 1;
    w.snapshotRects.clear();
    w.snapshotRects.push(pixels);
}

// Adds the instance, painting with the ink under the clips in force, if any pixel of `box` shows through them. Returns
// false if no pixel shows through.
bool emit(FragmentWalk& w, FragmentInstance instance, const FragmentInk& ink, const PrIRect& box) {
    PrIRect pixels = prIRectIntersect(box, fragmentClipOf(w).box);
    if (prIRectIsEmpty(pixels))
        return false;
    instance.color = ink.color;
    instance.paint = ink.paint;
    if (ink.reads) {
        instance.flags |= FragmentInstanceFlag_ReadsDestination;
        // The batch's pixels are all that each instance rasterizes, as the device bounds them, and not only those that
        // the clip lets through: the shader writes what it reads from the snapshot wherever its coverage is zero.
        if (!w.f->targetReads && w.layers.last() != 0) {
            const FragmentLayer& l = w.b->layers.data[w.layers.last() - 1];
            snapshotFor(w, fragmentInstancePixels(instance, PrVec2{0, 0}, prIRectAt(l.origin, l.extent)));
        }
    } else {
        w.snapshotCopy = 0;
    }
    if (ink.writes)
        instance.flags |= FragmentInstanceFlag_Writes;
    if (ink.adds)
        instance.flags |= FragmentInstanceFlag_Adds;
    instance.clip = fragmentClipRecord(w);
    FragmentClass c = FragmentClass_General;
    if ((w.f->reference & PrDrawFragmentReferenceFlag_GeneralPipeline) == 0) {
        const FragmentPaint* paint = ink.paint != 0 ? &w.b->paints.data[ink.paint - 1] : nullptr;
        const FragmentClip* clip = instance.clip != 0 ? &w.b->clips.data[instance.clip - 1] : nullptr;
        c = fragmentClassOf(instance, paint, clip);
    }
    instance.flags |= c << kFragmentClassShift;
    fragmentAddInstance(w, instance);
    if (w.tracks.last())
        w.drawn.last() = prIRectUnion(w.drawn.last(), prIRectIntersect(box, fragmentClipOf(w).box));
    return true;
}

// Adds an instance of a shape kind over each of the pieces, which are disjoint rectangles in local space that
// `toDevice` maps to target pixels. The instances read one record from the values, so each evaluates the same coverage
// over its own pixels.
template <typename Record>
void drawShapedPieces(FragmentWalk& w, FragmentCoverage kind, PrAffine2 toDevice, const PrRect* pieces, uint32_t count,
        const Record& record, const FragmentInk& ink) {
    static_assert(sizeof(Record) % sizeof(float) == 0);
    FragmentInstance i{};
    i.transform = toDevice;
    i.flags = kind;
    i.data = w.b->values.count;
    bool emitted = false;
    for (uint32_t k = 0; k < count; ++k) {
        i.bounds = pieces[k];
        emitted = emit(w, i, ink, prIRectRoundOut(prAffine2MapRect(toDevice, pieces[k]))) || emitted;
    }
    if (emitted) {
        RawArray<float>& values = w.b->values;
        uint32_t at = values.count;
        values.reserve(at + uint32_t(sizeof(Record) / sizeof(float)));
        values.count = at + uint32_t(sizeof(Record) / sizeof(float));
        prMemCopy(values.data + at, &record, sizeof(Record));
    }
}

// Adds an instance of a shape kind over `bounds` in local space, which `toDevice` maps to target pixels. The instance
// reads the record from the values.
template <typename Record>
void drawShaped(FragmentWalk& w, FragmentCoverage kind, PrAffine2 toDevice, PrRect bounds, const Record& record,
        const FragmentInk& ink) {
    drawShapedPieces(w, kind, toDevice, &bounds, 1, record, ink);
}

// Returns the rectangle grown by `pixels` target pixels along each axis of its space, using the scale of `toDevice`.
PrRect grownByPixels(PrRect r, PrAffine2 toDevice, float pixels) {
    float sx = prF32Sqrt(toDevice.a * toDevice.a + toDevice.b * toDevice.b);
    float sy = prF32Sqrt(toDevice.c * toDevice.c + toDevice.d * toDevice.d);
    float mx = sx > 0 ? pixels / sx : 0;
    float my = sy > 0 ? pixels / sy : 0;
    return PrRect{r.left - mx, r.top - my, r.right + mx, r.bottom + my};
}

// ---------------------------------------------------------------------------------------------------------------------
// Meshes

// Draws the mesh in target pixels with the ink, with one instance for each triangle.
void drawMesh(FragmentWalk& w, const PrPathMesh& mesh, const FragmentInk& ink) {
    ++w.b->pathFills;
    if (mesh.indexCount == 0 || prIRectIsEmpty(fragmentClipOf(w).box))
        return;
    PrIRect everywhere = fragmentClipOf(w).box;
    for (uint32_t k = 0; k + 2 < mesh.indexCount; k += 3) {
        FragmentInstance i{};
        for (uint32_t c = 0; c < 3; ++c) {
            uint32_t v = mesh.indices[k + c];
            i.corners[c] = mesh.points[v];
            i.coverages[c] = mesh.coverage[v];
        }
        i.flags = FragmentCoverage_Triangle;
        emit(w, i, ink, everywhere);
    }
}

// Fills a polyline in target pixels with quads of sparse coverage within the clip's box.
void fillSparse(FragmentWalk& w, const PrPathPolyline& polyline, PrPathFillRule rule, const FragmentInk& ink) {
    if (polyline.pointCount == 0)
        return;
    PrIRect covered = prIRectRoundOut(prPathPolylineBounds(&polyline));
    PrIRect box = prIRectIntersect(fragmentClipOf(w).box, covered);
    if (prIRectIsEmpty(box))
        return;
    ++w.b->pathFills;
    PrPathSparse sparse = prPathSparseRasterizerFill(w.f->sparse, &polyline, rule, box);
    if (sparse.spanCount == 0)
        return;
    uint32_t coverage = w.b->coverage.count;
    uint32_t tiles = w.b->tileData.count;
    if (sparse.coverageCount != 0)
        w.b->coverage.append(sparse.coverage, sparse.coverageCount);
    if (sparse.tileDataCount != 0)
        w.b->tileData.append(sparse.tileData, sparse.tileDataCount);
    FragmentCoverage tileKind =
        rule == PrPathFillRule_EvenOdd ? FragmentCoverage_TilesEvenOdd : FragmentCoverage_TilesNonZero;
    for (uint32_t i = 0; i < sparse.spanCount; ++i) {
        const PrPathSparseSpan& s = sparse.spans[i];
        PrIRect span{s.origin.x, s.origin.y, s.origin.x + int32_t(s.extent.x), s.origin.y + int32_t(s.extent.y)};
        if (s.data == kPrPathSparseSolid) {
            emit(w, fragmentBoxInstance(span, FragmentCoverage_Solid), ink, span);
        } else if (w.f->paths == PrDrawFragmentPaths_Strips) {
            FragmentInstance q = fragmentBoxInstance(span, FragmentCoverage_Bytes);
            q.data = coverage + s.data;
            emit(w, q, ink, span);
        } else {
            // One instance for each tile. Each tile's record follows the record of the tile before it.
            uint32_t record = s.data;
            for (uint32_t x = 0; x < s.extent.x; x += kFragmentSegmentTile) {
                uint32_t width = s.extent.x - x < kFragmentSegmentTile ? s.extent.x - x : kFragmentSegmentTile;
                PrIRect tile{span.left + int32_t(x), span.top, span.left + int32_t(x + width), span.bottom};
                FragmentInstance q = fragmentBoxInstance(tile, tileKind);
                q.data = tiles + record;
                emit(w, q, ink, tile);
                record += 1 + s.extent.y + uint32_t(sparse.tileData[record]) * 4;
            }
        }
    }
}

// Returns true if a fill is sparse instead of tessellated.
bool sparseFill(const FragmentWalk& w, bool antialias) {
    return antialias && w.f->paths != PrDrawFragmentPaths_Tessellate;
}

// Returns the tolerance of an outline, depending on whether `sparseFill` selects a sparse fill.
float toleranceOf(const FragmentWalk& w, bool antialias) {
    return sparseFill(w, antialias) ? kSparseTolerance : kTolerance;
}

// Flattens the path into `out` in target pixels, under the current transform, within `tolerance`, and returns `out`. A
// fill's curves keep their area.
const PrPathPolyline& land(FragmentWalk& w, const PrPath* path, float tolerance, PrPathFlattening flattening,
        PrPathPolyline& out) {
    const PrDrawTransform& x = w.transforms.last();
    prPathPolylineClear(&out);
    prPathFlatten(path, x.affine, tolerance, flattening, &out);
    return out;
}

// Computes the stroke drawn for `stroke` in the current space, and its ink. A stroke narrower than a pixel is drawn a
// pixel wide, and its ink fades with its width. Returns false if it draws nothing.
bool drawnStroke(const FragmentWalk& w, const PrDrawStroke* stroke, bool antialias, PrDrawStroke* out, FragmentInk* ink) {
    if (!(stroke->shape.width > 0))
        return false;
    float scale = prAffine2MaxScale(w.transforms.last().affine);
    if (!(scale > 0))
        return false;
    *out = *stroke;
    float device = out->shape.width * scale;
    if (antialias && device < 1) {
        *ink = fadedInk(*ink, device);
        out->shape.width /= device;
    }
    return true;
}

// Strokes a path in the current space, with the stroke that drawnStroke computes.
void strokePath(FragmentWalk& w, const PrPath* shape, const PrDrawStroke* stroke, bool antialias, FragmentInk ink) {
    Fragment* f = w.f;
    const PrDrawTransform& x = w.transforms.last();
    PrDrawStroke s{};
    if (!drawnStroke(w, stroke, antialias, &s, &ink))
        return;
    float tolerance = toleranceOf(w, antialias);
    prPathPolylineClear(&f->fill);
    prPathPolylineClear(&f->aligned);
    prPathPolylineClear(&f->strokeRegion);
    prDrawLowerStroke(shape, &s, x.affine, tolerance, &f->fill, &f->aligned, &f->strokeRegion);
    if (f->aligned.pointCount != 0) {
        // Cuts the aligned outline to the region's interior or exterior.
        prPathPolylineClear(&f->combined);
        PrPathPolylineOp op =
            s.align == PrDrawStrokeAlign_Inside ? PrPathPolylineOp_Intersect : PrPathPolylineOp_Difference;
        prPathPolylineCombine(&f->aligned, PrPathFillRule_NonZero, &f->strokeRegion, PrPathFillRule_NonZero, op,
            &f->combined);
        fragmentFillDevice(w, f->combined, PrPathFillRule_NonZero, antialias, ink);
    }
    if (f->fill.pointCount != 0)
        fragmentFillDevice(w, f->fill, PrPathFillRule_NonZero, antialias, ink);
}

// ---------------------------------------------------------------------------------------------------------------------
// Shapes that instances and clips evaluate

// Returns true if the corner is round or square. A shape's radii can describe only those corners.
bool radiusCorner(const PrCorner& corner) {
    return prCornerIsSquare(corner) || corner.shape == 1;
}

// A rectangle with shaped corners in an instance's space, in the form that FragmentCornerRect describes.
struct InstanceCornerRect {
    PrRect rect;
    float radii[8];
    float corners[4] = {1, 1, 1, 1};
};

FragmentCornerRect recordOf(const InstanceCornerRect& shape) {
    FragmentCornerRect out{};
    out.rect = shape.rect;
    for (uint32_t i = 0; i < PrRectCorner_Count; ++i) {
        out.radii[i] = PrVec2{shape.radii[i * 2], shape.radii[i * 2 + 1]};
        out.shapes[i] = shape.corners[i];
    }
    return out;
}

// Returns the shape with its corners fitted.
InstanceCornerRect fittedCorners(const PrCornerRect& shape) {
    PrCornerRect fittedShape = prCornerRectFit(shape);
    InstanceCornerRect out{shape.rect, {}};
    for (uint32_t i = 0; i < 4; ++i) {
        const PrCorner& corner = fittedShape.corners[i];
        bool square = prCornerIsSquare(corner);
        out.radii[i * 2] = square ? 0 : corner.radii.x;
        out.radii[i * 2 + 1] = square ? 0 : corner.radii.y;
        out.corners[i] = square ? 1 : corner.shape;
    }
    return out;
}

// Writes the fitted radii of the rectangle's corners, horizontal and vertical, clockwise from the top left. Returns
// false if a corner is neither round nor square.
bool fittedRadii(const PrCornerRect& shape, float radii[8]) {
    PrCornerRect fittedShape = prCornerRectFit(shape);
    const PrCorner* fitted = fittedShape.corners;
    for (uint32_t i = 0; i < 4; ++i) {
        if (!radiusCorner(fitted[i]))
            return false;
        bool square = prCornerIsSquare(fitted[i]);
        radii[i * 2] = square ? 0 : fitted[i].radii.x;
        radii[i * 2 + 1] = square ? 0 : fitted[i].radii.y;
    }
    return true;
}

// Writes the rectangle with fitted corners as a clip's shape, in the space that `fromDevice` maps target pixels to.
void cornerShape(const PrCornerRect& shape, PrAffine2 fromDevice, FragmentClipShape* out) {
    *out = FragmentClipShape{};
    out->shape = recordOf(fittedCorners(shape));
    out->transform = prMatrix3FromAffine2(fromDevice);
}

// A shape that an instance evaluates, in its own space, which `toDevice` maps to target pixels.
struct LocalShape : InstanceCornerRect {
    PrAffine2 toDevice;
};

// Writes the shape that a command fills, if an instance can evaluate it. Returns false for any other command.
bool localShapeOf(const FragmentWalk& w, const PrDrawCommand& c, LocalShape* out) {
    const PrDrawTransform& x = w.transforms.last();
    *out = LocalShape{};
    out->toDevice = x.affine;
    switch (c.kind) {
        case PrDrawCommandKind_Rect:
            out->rect = c.rect;
            return true;
        case PrDrawCommandKind_CornerRect:
            static_cast<InstanceCornerRect&>(*out) = fittedCorners(*c.cornerRect);
            return true;
        case PrDrawCommandKind_Capsule: {
            // The capsule's own frame runs from its start along its axis. The capsule is a rounded rectangle with the
            // capsule's radius.
            PrVec2 d{c.capsule.end.x - c.capsule.start.x, c.capsule.end.y - c.capsule.start.y};
            float length = prF32Sqrt(d.x * d.x + d.y * d.y);
            float r = c.capsule.radius;
            if (!(r > 0))
                return false;
            out->toDevice = prAffine2Concat(prAffine2Concat(prAffine2Rotate(prF32Atan2(d.y, d.x)),
                prAffine2Translate(c.capsule.start)), x.affine);
            out->rect = PrRect{-r, -r, length + r, r};
            for (float& radius : out->radii)
                radius = r;
            return true;
        }
        case PrDrawCommandKind_Ellipse: {
            // The ellipse's own frame is turned by its rotation about its center.
            PrVec2 r = c.ellipse.radii;
            out->toDevice = prAffine2Concat(prAffine2Concat(prAffine2Rotate(c.ellipse.rotation),
                prAffine2Translate(c.ellipse.center)), x.affine);
            out->rect = PrRect{-r.x, -r.y, r.x, r.y};
            PrCorner round = prCornerRound(r);
            return fittedRadii(PrCornerRect{out->rect, {round, round, round, round}}, out->radii);
        }
        default:
            return false;
    }
}

// Draws a local shape with the ink. A rectangle that stays axis-aligned is drawn as the area of each pixel that it
// covers. Any other shape is drawn as the rounded rectangle's coverage.
void drawLocalShape(FragmentWalk& w, const LocalShape& shape, const FragmentInk& ink) {
    bool square = true;
    for (float radius : shape.radii)
        square = square && radius <= 0;
    if (square && prAffine2IsAxisAligned(shape.toDevice)) {
        PrRect device = prAffine2MapRect(shape.toDevice, shape.rect);
        PrIRect box = prIRectIntersect(prIRectRoundOut(device), fragmentClipOf(w).box);
        if (prIRectIsEmpty(box))
            return;
        if (prRectIsOnPixels(device)) {
            emit(w, fragmentBoxInstance(box, FragmentCoverage_Solid), ink, box);
            return;
        }
        FragmentInstance i = fragmentBoxInstance(box, FragmentCoverage_Rect);
        i.data = w.b->values.count;
        float values[4] = {device.left, device.top, device.right, device.bottom};
        if (emit(w, i, ink, box))
            w.b->values.append(values, 4);
        return;
    }
    drawShaped(w, FragmentCoverage_Shape, shape.toDevice, grownByPixels(shape.rect, shape.toDevice, 1), recordOf(shape), ink);
}

// ---------------------------------------------------------------------------------------------------------------------
// Rings

// The most pieces that a ring's quad divides into: a box at each corner and a strip along each side.
constexpr uint32_t kRingMaxPieces = 8;

// The fewest target pixels that dividing a ring's quad must leave out. Each piece is an instance, which costs more than
// the pixels of a small ring's middle.
constexpr float kRingMinSaved = 2048;

// Writes the pieces of the quad `bounds` of a ring whose inner rounded rectangle is `inner`, in local space, and
// returns their number. The pieces leave out the ring's middle: the points a target pixel or more inside `inner`, and
// past the radii of its corners, where the inner rectangle covers each pixel whole and the ring covers nothing. They
// are disjoint, so the instances over them shade each pixel that the one quad would shade, once, and evaluate the same
// coverage there. Returns zero for a ring that draws as one quad: one that is not axis-aligned, one whose middle is
// small, or one with no inner rectangle within its quad.
uint32_t ringPieces(const FragmentWalk& w, PrAffine2 toDevice, PrRect bounds, const InstanceCornerRect& inner,
        PrRect out[kRingMaxPieces]) {
    if ((w.f->reference & PrDrawFragmentReferenceFlag_WholeQuads) != 0 || !prAffine2IsAxisAligned(toDevice))
        return 0;
    const PrRect& o = bounds;
    const PrRect& i = inner.rect;
    if (!(i.left > o.left && i.top > o.top && i.right < o.right && i.bottom < o.bottom))
        return 0;
    // A target pixel along each axis of local space.
    float sx = prF32Sqrt(toDevice.a * toDevice.a + toDevice.b * toDevice.b);
    float sy = prF32Sqrt(toDevice.c * toDevice.c + toDevice.d * toDevice.d);
    if (!(sx > 0 && sy > 0))
        return 0;
    const float gx = 1 / sx;
    const float gy = 1 / sy;
    const float* r = inner.radii;   // horizontal and vertical, clockwise from the top left

    // The inner corners of the boxes at the corners, clockwise from the top left.
    const float leftTop = i.left + r[0] + gx;
    const float topLeft = i.top + r[1] + gy;
    const float rightTop = i.right - r[2] - gx;
    const float topRight = i.top + r[3] + gy;
    const float rightBottom = i.right - r[4] - gx;
    const float bottomRight = i.bottom - r[5] - gy;
    const float leftBottom = i.left + r[6] + gx;
    const float bottomLeft = i.bottom - r[7] - gy;
    if (!(leftTop <= rightTop && leftBottom <= rightBottom && topLeft <= bottomLeft && topRight <= bottomRight))
        return 0;
    const PrRect pieces[kRingMaxPieces] = {
        {o.left, o.top, leftTop, topLeft},
        {leftTop, o.top, rightTop, i.top + gy},
        {rightTop, o.top, o.right, topRight},
        {i.right - gx, topRight, o.right, bottomRight},
        {rightBottom, bottomRight, o.right, o.bottom},
        {leftBottom, i.bottom - gy, rightBottom, o.bottom},
        {o.left, bottomLeft, leftBottom, o.bottom},
        {o.left, topLeft, i.left + gx, bottomLeft},
    };
    float kept = 0;
    uint32_t count = 0;
    for (const PrRect& piece : pieces) {
        if (prRectIsEmpty(piece))
            continue;
        kept += prRectWidth(piece) * prRectHeight(piece);
        out[count++] = piece;
    }
    float saved = (prRectWidth(o) * prRectHeight(o) - kept) * sx * sy;
    return saved >= kRingMinSaved ? count : 0;
}

// Draws a ring's coverage over its quad `bounds`, as one instance or as the pieces that leave out its middle
// (ringPieces).
template <typename Record>
void drawRingQuad(FragmentWalk& w, FragmentCoverage kind, PrAffine2 toDevice, PrRect bounds,
        const InstanceCornerRect* PR_NULLABLE inner, const Record& record, const FragmentInk& ink) {
    PrRect pieces[kRingMaxPieces];
    uint32_t count = inner != nullptr ? ringPieces(w, toDevice, bounds, *inner, pieces) : 0;
    if (count == 0)
        drawShaped(w, kind, toDevice, bounds, record, ink);
    else
        drawShapedPieces(w, kind, toDevice, pieces, count, record, ink);
}

// Draws the outer rounded rectangle less the inner one, if there is one.
void drawRing(FragmentWalk& w, PrAffine2 toDevice, const InstanceCornerRect& outer,
        const InstanceCornerRect* PR_NULLABLE inner, const FragmentInk& ink) {
    FragmentRing ring{};
    ring.outer = recordOf(outer);
    // Without an inner rectangle, the record uses one far away, which covers nothing.
    ring.inner = recordOf(inner != nullptr ? *inner : InstanceCornerRect{PrRect{1e9f, 1e9f, 1e9f, 1e9f}, {}});
    drawRingQuad(w, FragmentCoverage_Ring, toDevice, grownByPixels(outer.rect, toDevice, 1), inner, ring, ink);
}

// Returns the rounded rectangle offset by `by`, outward if `by` is positive. A radius grows or shrinks with the offset,
// to no less than zero. A square corner stays square, or rounds by the offset outward if `round`.
InstanceCornerRect offsetRounded(const InstanceCornerRect& shape, float by, bool round) {
    const PrRect& r = shape.rect;
    InstanceCornerRect out{PrRect{r.left - by, r.top - by, r.right + by, r.bottom + by}, {}};
    for (uint32_t i = 0; i < 8; ++i)
        out.radii[i] = shape.radii[i] > 0 ? prF32Max(shape.radii[i] + by, 0) : round && by > 0 ? by : 0;
    return out;
}

// Returns true if the rectangles, each drawn under `toDevice` as an instance of its own, cover every pixel as one fill
// of all of them would. That fails if two of them cover parts of one target pixel: each composites its own coverage
// there, which is not the coverage of their union, and a seam shows where they meet. Rectangles that cover their pixels
// whole meet without one. There are at most kPrDrawBorderMaxRects rectangles.
bool drawsApart(PrAffine2 toDevice, const PrRect* rects, uint32_t count) {
    PR_ASSERT(count <= kPrDrawBorderMaxRects);
    const bool aligned = prAffine2IsAxisAligned(toDevice);
    PrIRect boxes[kPrDrawBorderMaxRects];
    bool whole[kPrDrawBorderMaxRects];
    for (uint32_t i = 0; i < count; ++i) {
        PrRect device = prAffine2MapRect(toDevice, rects[i]);
        boxes[i] = prIRectRoundOut(device);
        whole[i] = aligned && prRectIsOnPixels(device);
    }
    for (uint32_t i = 0; i < count; ++i) {
        for (uint32_t j = i + 1; j < count; ++j) {
            if (!(whole[i] && whole[j]) && !prIRectIsEmpty(prIRectIntersect(boxes[i], boxes[j])))
                return false;
        }
    }
    return true;
}

// Draws a border whose area is rectangles (prDrawBorderRects) as those rectangles, each as a fill of it draws
// (drawLocalShape). Returns false for any other border, for one that is not antialiased, and for one whose rectangles
// do not draw apart (drawsApart).
bool drawBorderRects(FragmentWalk& w, const PrDrawCommand& c) {
    PrDrawBorderRect pieces[kPrDrawBorderMaxRects];
    uint32_t count = 0;
    if (!c.antialias || !prDrawBorderRects(c.border, pieces, &count))
        return false;
    const PrAffine2& toDevice = w.transforms.last().affine;
    PrRect rects[kPrDrawBorderMaxRects];
    for (uint32_t i = 0; i < count; ++i)
        rects[i] = pieces[i].rect;
    if (!drawsApart(toDevice, rects, count))
        return false;
    for (uint32_t i = 0; i < count; ++i) {
        FragmentPaint paint{};
        float color[4];
        if (!fragmentMakePaint(w, nullptr, pieces[i].color, prDrawFillBounds(&c), &paint, color))
            continue;
        LocalShape shape{};
        shape.rect = rects[i];
        shape.toDevice = toDevice;
        drawLocalShape(w, shape, fragmentInkOf(w, paint, color));
    }
    return true;
}

// Draws a band of a border whose sides color it as one area (prDrawBorderSides) as one instance whose pixels take the
// color of the side that they lie on (FragmentSidedRing).
void drawSidedBand(FragmentWalk& w, const PrDrawCommand& c, const PrDrawBorderSides& sides) {
    const PrDrawBorder& border = *c.border;
    FragmentSidedRing ring{};
    FragmentPaint paint{};
    for (uint32_t k = 0; k < 4; ++k) {
        for (uint32_t j = 0; j < 2; ++j)
            fragmentMakePaint(w, nullptr, sides.colors[k][j], prDrawFillBounds(&c), &paint, ring.colors[k][j]);
    }
    prMemCopy(ring.divides, sides.lines, sizeof(ring.divides));
    ring.split = sides.split;
    PrCornerRect contour = prDrawBorderContour(&border, sides.from);
    if (prRectIsEmpty(contour.rect))
        return;
    InstanceCornerRect outer = fittedCorners(contour);
    PrCornerRect within = prDrawBorderContour(&border, sides.to);
    ring.outer = recordOf(outer);
    // Without an inner rectangle, the record uses one far away, which covers nothing.
    InstanceCornerRect inner = InstanceCornerRect{PrRect{1e9f, 1e9f, 1e9f, 1e9f}, {}};
    bool hasInner = !prRectIsEmpty(within.rect);
    if (hasInner)
        inner = fittedCorners(within);
    ring.inner = recordOf(inner);
    const PrAffine2& toDevice = w.transforms.last().affine;
    drawRingQuad(w, FragmentCoverage_SidedRing, toDevice, grownByPixels(outer.rect, toDevice, 1),
        hasInner ? &inner : nullptr, ring, fragmentInkOf(w, paint, ring.colors[0][1]));
}

// Draws a border whose sides color its bands (prDrawBorderSides), each band as one instance. Returns false for any
// other border.
bool drawSidedRing(FragmentWalk& w, const PrDrawCommand& c) {
    PrDrawBorderSides bands[kPrDrawBorderMaxBands];
    uint32_t count = prDrawBorderSides(c.border, bands);
    for (uint32_t i = 0; i < count; ++i)
        drawSidedBand(w, c, bands[i]);
    return count != 0;
}

// Draws a border with round or square corners as rings. A border that is one area (prDrawBorderUniformSide) has one
// ring for each band of that area. A border whose sides color their bands is one ring for each band, which colors each
// side (drawSidedRing). Returns false for any other border, which draws nothing here.
bool drawBorderRings(FragmentWalk& w, const PrDrawCommand& c) {
    if (drawSidedRing(w, c))
        return true;
    const PrDrawBorder& border = *c.border;
    const PrDrawBorderSide* uniform = prDrawBorderUniformSide(&border);
    if (uniform == nullptr)
        return false;
    // One area with the style and paint that every side shares, solid or double.
    bool twice = uniform->style == PrDrawBorderStyle_Double;
    const PrDrawBorderBand bands[2] = {{0, twice ? 1.0f / 3 : 1, uniform->color}, {2.0f / 3, 1, uniform->color}};
    for (uint32_t i = 0; i < (twice ? 2u : 1u); ++i) {
        PrCornerRect contour = prDrawBorderContour(&border, bands[i].from);
        if (prRectIsEmpty(contour.rect))
            continue;
        InstanceCornerRect outer = fittedCorners(contour);
        contour = prDrawBorderContour(&border, bands[i].to);
        bool hasInner = !prRectIsEmpty(contour.rect);
        InstanceCornerRect inner = hasInner ? fittedCorners(contour) : InstanceCornerRect{contour.rect, {}};
        FragmentPaint r{};
        float color[4];
        if (!fragmentMakePaint(w, uniform->brush, bands[i].color, prDrawFillBounds(&c), &r, color))
            continue;
        drawRing(w, w.transforms.last().affine, outer, hasInner ? &inner : nullptr, fragmentInkOf(w, r, color));
    }
    return true;
}

// A stroke as a ring: the transform of its shape's space, its outer and inner rounded rectangles, and how much its
// paint fades.
struct StrokeRing {
    PrAffine2 toDevice;
    InstanceCornerRect outer;
    InstanceCornerRect inner;
    bool hasInner;
    float fade;
};

// Computes the stroke of a rectangle, rounded rectangle or capsule with circular corners, or of a circle, as a ring.
// Returns false for any other stroke: one that is dashed, has a width profile, has bevel joins or miters that do not
// reach, or is of another shape.
bool strokeRingOf(const FragmentWalk& w, const PrDrawCommand& c, StrokeRing* out) {
    const PrDrawStroke& stroke = *c.stroke;
    const PrPathStroke& s = stroke.shape;
    LocalShape shape{};
    if (!c.antialias || !(s.width > 0) || (s.dashes != nullptr && s.dashCount != 0) ||
            (s.profile != nullptr && s.profileCount != 0) || !localShapeOf(w, c, &shape))
        return false;
    // Offsetting keeps the shape of a circular corner, and of no other corner.
    bool square = false;
    for (uint32_t k = 0; k < 4; ++k) {
        float rx = shape.radii[k * 2];
        float ry = shape.radii[k * 2 + 1];
        if (rx != ry || (rx > 0 && shape.corners[k] != 1))
            return false;
        square = square || rx <= 0;
    }
    bool round = s.join == PrPathJoin_Round;
    if (square && !round && !(s.join == PrPathJoin_Miter && s.miterLimit >= 1.4143f))
        return false;
    // The width in the shape's space, and on the device.
    float scale = prAffine2MaxScale(shape.toDevice);
    if (!(scale > 0))
        return false;
    float width = s.width;
    out->fade = 1;
    if (width * scale < 1) {
        out->fade = width * scale;
        width = 1 / scale;
    }
    float outward =
        stroke.align == PrDrawStrokeAlign_Inside    ? 0 : stroke.align == PrDrawStrokeAlign_Outside ? width : width / 2;
    float inward = width - outward;
    const InstanceCornerRect& base = shape;
    out->toDevice = shape.toDevice;
    out->outer = offsetRounded(base, outward, round);
    out->inner = offsetRounded(base, -inward, false);
    out->hasInner = !prRectIsEmpty(out->inner.rect);
    return true;
}

// Computes the stroke of a line with the same cap at both ends, as a rectangle or rounded rectangle along the line.
// Butt caps end at the line's ends, square caps extend half the width past them, and round caps are half circles.
// Returns false for any other line.
bool lineShapeOf(const FragmentWalk& w, const PrDrawCommand& c, LocalShape* out, float* fade) {
    const PrDrawTransform& x = w.transforms.last();
    const PrPathStroke& s = c.stroke->shape;
    if (!c.antialias || !(s.width > 0) || (s.dashes != nullptr && s.dashCount != 0) ||
            (s.profile != nullptr && s.profileCount != 0) || s.startCap != s.endCap || s.startCap == PrPathCap_Triangle)
        return false;
    PrVec2 d{c.line.end.x - c.line.start.x, c.line.end.y - c.line.start.y};
    float length = prF32Sqrt(d.x * d.x + d.y * d.y);
    if (!(length > 0))
        return false;
    *out = LocalShape{};
    out->toDevice = prAffine2Concat(prAffine2Concat(prAffine2Rotate(prF32Atan2(d.y, d.x)),
        prAffine2Translate(c.line.start)), x.affine);
    float scale = prAffine2MaxScale(out->toDevice);
    if (!(scale > 0))
        return false;
    float width = s.width;
    *fade = 1;
    if (width * scale < 1) {
        *fade = width * scale;
        width = 1 / scale;
    }
    float half = width / 2;
    float past = s.startCap == PrPathCap_Butt ? 0 : half;
    out->rect = PrRect{-past, -half, length + past, half};
    if (s.startCap == PrPathCap_Round) {
        for (float& radius : out->radii)
            radius = half;
    }
    return true;
}

// Writes the shape that a command clips to, if a clip record can evaluate it, and its device bounds. Returns false for
// any other command.
bool clipShapeOf(const FragmentWalk& w, const PrDrawCommand& c, FragmentClipShape* out, PrRect* bounds) {
    const PrDrawTransform& x = w.transforms.last();
    PrAffine2 fromDevice{};
    if (c.kind == PrDrawCommandKind_PushClipTargetRect) {
        *bounds = c.rect;
        cornerShape(PrCornerRect{c.rect, {}}, prAffine2Identity(), out);
        return true;
    }
    if (!prAffine2Invert(x.affine, &fromDevice))
        return false;
    switch (c.kind) {
        case PrDrawCommandKind_Rect:
        case PrDrawCommandKind_PushClipRect:
            *bounds = prAffine2MapRect(x.affine, c.rect);
            cornerShape(PrCornerRect{c.rect, {}}, fromDevice, out);
            return true;
        case PrDrawCommandKind_CornerRect:
        case PrDrawCommandKind_PushClipCornerRect:
            *bounds = prAffine2MapRect(x.affine, c.cornerRect->rect);
            cornerShape(*c.cornerRect, fromDevice, out);
            return true;
        case PrDrawCommandKind_Ellipse: {
            // The ellipse's own frame is centered on the ellipse and turned back by its rotation.
            PrVec2 r = c.ellipse.radii;
            PrAffine2 local = prAffine2Concat(prAffine2Translate(-c.ellipse.center),
                prAffine2Rotate(-c.ellipse.rotation));
            PrCorner round = prCornerRound(r);
            PrCornerRect rect{PrRect{-r.x, -r.y, r.x, r.y}, {round, round, round, round}};
            prPathClear(w.f->region);
            prDrawShapePath(&c, w.f->region);
            *bounds = prAffine2MapRect(x.affine, prPathBounds(w.f->region));
            cornerShape(rect, prAffine2Concat(fromDevice, local), out);
            return true;
        }
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Commands

// Bins the map's segments into its grid's cells in the frame's map indices.
void binSegments(FragmentWalk& w, FragmentMap& m, uint32_t segmentCount, PrRect bounds) {
    float extentX = prRectWidth(bounds) + 2 * m.reach;
    float extentY = prRectHeight(bounds) + 2 * m.reach;
    m.origin = PrVec2{bounds.left - m.reach, bounds.top - m.reach};
    m.cellSize = prF32Max(kMapCell, prF32Max(extentX, extentY) / float(kMapCells));
    m.columns = uint32_t(prF32Max(prF32Ceil(extentX / m.cellSize), 1));
    m.rows = uint32_t(prF32Max(prF32Ceil(extentY / m.cellSize), 1));
    uint32_t cells = m.columns * m.rows;
    RawArray<uint32_t>& indices = w.b->mapIndices;
    m.cells = indices.count;
    indices.reserve(indices.count + cells + 1);
    indices.count += cells + 1;
    uint32_t* starts = indices.data + m.cells;
    prMemZero(starts, (cells + 1) * sizeof(uint32_t));
    // The cells that a segment's reach overlaps.
    auto each = [&](uint32_t k, auto visit) {
        const float* g = w.b->mapData.data + m.segments + k * 6;
        float left = (prF32Min(g[0], g[2]) - m.reach - m.origin.x) / m.cellSize;
        float top = (prF32Min(g[1], g[3]) - m.reach - m.origin.y) / m.cellSize;
        float right = (prF32Max(g[0], g[2]) + m.reach - m.origin.x) / m.cellSize;
        float bottom = (prF32Max(g[1], g[3]) + m.reach - m.origin.y) / m.cellSize;
        uint32_t x0 = uint32_t(prF32Clamp(prF32Floor(left), 0, float(m.columns - 1)));
        uint32_t x1 = uint32_t(prF32Clamp(prF32Floor(right), 0, float(m.columns - 1)));
        uint32_t y0 = uint32_t(prF32Clamp(prF32Floor(top), 0, float(m.rows - 1)));
        uint32_t y1 = uint32_t(prF32Clamp(prF32Floor(bottom), 0, float(m.rows - 1)));
        for (uint32_t y = y0; y <= y1; ++y) {
            for (uint32_t x = x0; x <= x1; ++x)
                visit(y * m.columns + x);
        }
    };
    for (uint32_t k = 0; k < segmentCount; ++k)
        each(k, [&](uint32_t cell) { ++starts[cell + 1]; });
    uint32_t base = indices.count;
    starts[0] = base;
    for (uint32_t cell = 0; cell < cells; ++cell)
        starts[cell + 1] += starts[cell];
    uint32_t total = starts[cells] - base;
    RawArray<uint32_t>& cursors = w.f->cursors;
    cursors.clear();
    cursors.append(starts, cells);
    indices.reserve(indices.count + total);
    indices.count += total;
    for (uint32_t k = 0; k < segmentCount; ++k)
        each(k, [&](uint32_t cell) { w.b->mapIndices.data[cursors.data[cell]++] = k; });
}

// A mapped stroke's map, the transform from its unit square to brush space, and the number of target pixels that one
// unit of the square covers along each axis.
struct StrokeMapping {
    uint32_t map;
    PrAffine2 unitToBrush;
    PrVec2 unitPixels;
};

// Measures the centerline of a stroke whose brush is mapped along or across it into a map of the frame, as
// draw_fragment.h describes, and places the record's brush by it. Returns false if it paints nothing.
bool mapStroke(FragmentWalk& w, const PrDrawCommand& c, StrokeMapping* out) {
    Fragment* f = w.f;
    const PrDrawTransform& x = w.transforms.last();
    const PrDrawStroke& stroke = *c.stroke;
    PrAffine2 unitToBrush{};
    if (!prAffine2Invert(c.brush->transform, &unitToBrush))
        return false;
    prPathClear(f->shape);
    prDrawShapePath(&c, f->shape);
    const PrPathPolyline& centerline = land(w, f->shape, kSparseTolerance, PrPathFlattening_Inside, f->centerline);
    float scale = prAffine2MaxScale(x.affine);
    FragmentMap m{};
    m.mapping = stroke.mapping;
    m.width = stroke.shape.width * scale;
    // A stroke narrower than a pixel is drawn a pixel wide.
    m.reach = prDrawStrokeReach(&stroke) * prF32Max(stroke.shape.width * scale, 1) + 2;
    RawArray<float>& data = w.b->mapData;
    m.segments = data.count;
    PrRect bounds{kPrF32Infinity, kPrF32Infinity, -kPrF32Infinity, -kPrF32Infinity};
    float longest = 0;
    for (uint32_t contour = 0; contour < centerline.contourCount; ++contour) {
        const PrVec2* points = centerline.points + centerline.contours[contour];
        uint32_t end = prPathPolylineContourEnd(&centerline, contour);
        uint32_t count = end - centerline.contours[contour];
        bool closed = prPathPolylineContourIsClosed(&centerline, contour);
        // A closed contour's last segment returns to its start.
        uint32_t segments = closed ? count : count - 1;
        float length = 0;
        for (uint32_t i = 0; i < segments; ++i) {
            PrVec2 a = points[i];
            PrVec2 b = points[(i + 1) % count];
            length += prF32Sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
        }
        if (count < 2)
            continue;
        longest = prF32Max(longest, length);
        if (!(length > 0))
            continue;
        float along = 0;
        for (uint32_t i = 0; i < segments; ++i) {
            PrVec2 a = points[i];
            PrVec2 b = points[(i + 1) % count];
            float span = prF32Sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y));
            if (!(span > 0))
                continue;
            float segment[6] = {a.x, a.y, b.x, b.y, along, length};
            data.append(segment, 6);
            bounds = PrRect{
                prF32Min(bounds.left, prF32Min(a.x, b.x)), prF32Min(bounds.top, prF32Min(a.y, b.y)),
                prF32Max(bounds.right, prF32Max(a.x, b.x)), prF32Max(bounds.bottom, prF32Max(a.y, b.y)),
            };
            along += span;
        }
    }
    uint32_t segmentCount = (data.count - m.segments) / 6;
    if (segmentCount == 0) {
        data.count = m.segments;
        return false;
    }
    m.profile = data.count;
    m.profileCount = stroke.shape.profile != nullptr ? stroke.shape.profileCount : 0;
    for (uint32_t i = 0; i < m.profileCount; ++i) {
        const PrPathWidthPoint& point = stroke.shape.profile[i];
        float values[3] = {point.position, point.left, point.right};
        data.append(values, 3);
    }
    binSegments(w, m, segmentCount, bounds);
    float across = prF32Max(stroke.shape.width * scale, 1);
    uint32_t map = w.b->maps.count + 1;
    w.b->maps.push(m);
    *out = StrokeMapping{
        map, unitToBrush,
        stroke.mapping == PrDrawStrokeMapping_Along ? PrVec2{longest, across} : PrVec2{across, longest},
    };
    return true;
}

// Returns true if the command strokes with a brush mapped along or across the stroke.
bool mapsStroke(const PrDrawCommand& c) {
    return c.stroke != nullptr && c.brush != nullptr && c.stroke->mapping != PrDrawStrokeMapping_Plain;
}

struct BorderDraw {
    FragmentWalk* w;
    const PrDrawCommand* command;
};

void drawBorderPiece(void* PR_NULLABLE context, const PrDrawBorderPiece* piece, const PrPathPolyline* shape,
        const PrPathPolyline* PR_NULLABLE cut) {
    BorderDraw& d = *static_cast<BorderDraw*>(context);
    FragmentWalk& w = *d.w;
    const PrDrawCommand& c = *d.command;
    FragmentPaint r{};
    float color[4];
    if (!fragmentMakePaint(w, c.border->sides[piece->side].brush, piece->color, prDrawFillBounds(&c), &r, color))
        return;
    FragmentInk ink = fragmentInkOf(w, r, color);
    const PrDrawTransform& x = w.transforms.last();
    prPathPolylineClear(&w.f->polyline);
    prPathPolylineAddPolyline(&w.f->polyline, shape, x.affine);
    if (cut == nullptr) {
        fragmentFillDevice(w, w.f->polyline, piece->rule, c.antialias, ink);
        return;
    }
    // The piece and its cut are combined in target pixels.
    prPathPolylineClear(&w.f->cut);
    prPathPolylineAddPolyline(&w.f->cut, cut, x.affine);
    prPathPolylineClear(&w.f->combined);
    prPathPolylineCombine(&w.f->polyline, piece->rule, &w.f->cut, PrPathFillRule_NonZero, PrPathPolylineOp_Intersect,
        &w.f->combined);
    fragmentFillDevice(w, w.f->combined, PrPathFillRule_NonZero, c.antialias, ink);
}

void drawBorder(FragmentWalk& w, const PrDrawCommand& c) {
    float scale = prAffine2MaxScale(w.transforms.last().affine);
    if (!(scale > 0))
        return;
    if (drawBorderRects(w, c) || drawBorderRings(w, c))
        return;
    BorderDraw d{&w, &c};
    prDrawBorderLower(c.border, toleranceOf(w, c.antialias) / scale, drawBorderPiece, &d);
}

void drawDecoration(FragmentWalk& w, const PrDrawCommand& c) {
    FragmentPaint r{};
    float color[4];
    if (!fragmentMakePaint(w, c.brush, c.color, prDrawFillBounds(&c), &r, color))
        return;
    FragmentInk ink = fragmentInkOf(w, r, color);
    const PrDrawTransform& x = w.transforms.last();
    float scale = prAffine2MaxScale(x.affine);
    if (!(scale > 0))
        return;
    // A solid or double decoration is rectangles, which draw as rectangles where they draw apart.
    PrRect rects[kPrDrawDecorationMaxRects];
    uint32_t count = c.antialias ? prDrawDecorationRects(c.decoration, rects) : 0;
    if (count != 0 && drawsApart(x.affine, rects, count)) {
        for (uint32_t i = 0; i < count; ++i) {
            LocalShape shape{};
            shape.rect = rects[i];
            shape.toDevice = x.affine;
            drawLocalShape(w, shape, ink);
        }
        return;
    }
    prPathPolylineClear(&w.f->cut);
    prDrawDecorationOutline(c.decoration, toleranceOf(w, c.antialias) / scale, &w.f->cut);
    prPathPolylineClear(&w.f->polyline);
    prPathPolylineAddPolyline(&w.f->polyline, &w.f->cut, x.affine);
    fragmentFillDevice(w, w.f->polyline, PrPathFillRule_NonZero, c.antialias, ink);
}

// Replaces what the clip lets through with the color.
void drawClear(FragmentWalk& w, const PrDrawCommand& c) {
    PrIRect box = prIRectIntersect(fragmentClipOf(w).box, fragmentTargetBox(w));
    FragmentPaint r{};
    float color[4];
    if (prIRectIsEmpty(box))
        return;
    fragmentMakePaint(w, nullptr, c.color, PrRect{}, &r, color);
    // If the target is not a knockout group, copying an opaque color is the same as drawing it over what lies beneath.
    bool opaque = color[3] >= 1 && r.knockout == 0;
    r.composite = opaque ? PrDrawComposite_SourceOver : PrDrawComposite_Copy;
    r.blendMode = PrDrawBlendMode_Normal;
    FragmentInk ink = fragmentInkOf(w, r, color);
    // A clip that is one rectangle on pixels covers each pixel fully or not at all, so the color replaces what lies
    // there without reading it (prDrawListReadsDestination).
    const FragmentWalkClip& clip = fragmentClipOf(w);
    if (!opaque && clip.count == 0 && clip.mask == 0 && prRectIsOnPixels(clip.rect)) {
        ink.reads = false;
        ink.writes = true;
    }
    fragmentDrawSolid(w, box, ink);
}

// Draws a shadow as one instance in the shadow's space, which blurs its shape by the shadow's sigma. A drop shadow cuts
// out its caster, and an inner shadow blurs the outside of its shape within its opening.
void drawShadow(FragmentWalk& w, const PrDrawCommand& c) {
    const PrDrawTransform& x = w.transforms.last();
    const PrDrawShadowKind kind =
        c.kind == PrDrawCommandKind_InnerShadow ? PrDrawShadowKind_Inner : PrDrawShadowKind_Drop;
    PrDrawShadowGeometry g = prDrawShadowGeometry(c.shadow, kind);
    PrAffine2 device = x.affine;
    float scale = prAffine2MaxScale(device);
    PrAffine2 shifted = device;
    if (c.shadow->nonScaling)
        shifted = prAffine2Concat(device, prAffine2Translate(c.shadow->offset));
    PrAffine2 shadowFromDevice{};
    if (!(scale > 0) || !prAffine2Invert(shifted, &shadowFromDevice))
        return;
    FragmentPaint r{};
    float color[4];
    if (!fragmentMakePaint(w, c.brush, c.color, prDrawFillBounds(&c), &r, color))
        return;
    // The caster in the shadow's space, which differs from the caster's own space by a translation.
    PrRect caster = prAffine2MapRect(prAffine2Concat(device, shadowFromDevice), c.shadow->shape.rect);
    const PrRect& shape = g.shape.rect;
    InstanceCornerRect shapeCorners{shape, {}};
    InstanceCornerRect casterCorners{caster, {}};
    if (!fittedRadii(g.shape, shapeCorners.radii) || !fittedRadii(c.shadow->shape, casterCorners.radii))
        return;
    FragmentShadow values{};
    values.shape = recordOf(shapeCorners);
    values.caster = recordOf(casterCorners);
    // A blur narrower than a pixel is replaced by the shape's own edge.
    float sigma = c.shadow->nonScaling ? g.sigma / scale : g.sigma;
    values.sigma = sigma * scale < 0.5f ? 0 : sigma;
    values.inner = kind == PrDrawShadowKind_Inner ? 1 : 0;
    float reach = prDrawBlurReach(sigma);
    PrRect bounds;
    if (kind == PrDrawShadowKind_Inner)
        bounds = caster;
    else
        bounds = PrRect{shape.left - reach, shape.top - reach, shape.right + reach, shape.bottom + reach};
    // Half a pixel more takes every pixel that the bounds touch, and none past them.
    drawShaped(w, FragmentCoverage_Shadow, shifted, grownByPixels(bounds, shifted, 0.5f), values, fragmentInkOf(w, r, color));
}

// ---------------------------------------------------------------------------------------------------------------------
// Images

// Draws a nine-slice. Its pieces draw as one shape, so that no edge between two of them is antialiased. Each pixel
// samples the piece that it falls in. A list source renders at the largest scale of any piece.
void drawNineSlice(FragmentWalk& w, const PrDrawCommand& c) {
    const PrDrawSource& source = c.nineSlice.source;
    const PrRect& area = source.rect;
    const PrDrawTransform& x = w.transforms.last();
    uint32_t count = prDrawNineSliceRects(c.nineSlice.slices, PrVec2{prRectWidth(area), prRectHeight(area)},
        c.nineSlice.destination, nullptr, 0);
    if (count == 0 || prIRectIsEmpty(fragmentClipOf(w).box))
        return;
    RawArray<PrDrawImageRect> rects;
    rects.reserve(count);
    rects.count = prDrawNineSliceRects(c.nineSlice.slices, PrVec2{prRectWidth(area), prRectHeight(area)},
        c.nineSlice.destination, rects.data, count);
    float most = 0;
    for (uint32_t i = 0; i < rects.count; ++i) {
        const PrDrawImageRect& p = rects.data[i];
        most = prF32Max(most, prRectWidth(p.destination) / prF32Max(prRectWidth(p.source), 1e-6f));
        most = prF32Max(most, prRectHeight(p.destination) / prF32Max(prRectHeight(p.source), 1e-6f));
    }
    float device = prAffine2MaxScale(x.affine);
    FragmentSourceTexture texture{};
    FragmentPaint r{};
    float color[4];
    // Maps target pixels to the command's space, which holds the pieces.
    PrAffine2 inverse{};
    bool placed = prAffine2Invert(x.affine, &inverse);
    PrMatrix3 fromDevice = prMatrix3FromAffine2(inverse);
    if (placed && fragmentSourceTexture(w, source, area, PrVec2{device * most, device * most}, c.sampling, &texture) &&
            fragmentMakePaint(w, nullptr, c.color, c.nineSlice.destination, &r, color)) {
        r.brush = fromDevice;
        r.kind = FragmentPaintKind_Image;
        r.sampling = c.sampling & PrDrawSamplingFlag_Kind;
        // Each piece clamps to its texels, which pad as a tile does.
        PrDrawTiles padded{.tile = {0, 0, 1, 1}, .x = PrDrawExtend_Pad, .y = PrDrawExtend_Pad};
        r.read = imageRead(c.sampling, texture.alpha, padded, PrRect{0, 0, 0, 0}, texture.width, texture.height,
            w.f->border);
        r.alpha = texture.alpha;
        r.pieces = w.b->pieces.count;
        r.pieceCount = rects.count;
        r.texture = tableOfSource(w, texture);
        // The sources of the pieces, in the texture's texels.
        float kx = prRectWidth(texture.texels) / prRectWidth(area);
        float ky = prRectHeight(texture.texels) / prRectHeight(area);
        prPathClear(w.f->shape);
        for (uint32_t i = 0; i < rects.count; ++i) {
            const PrDrawImageRect& piece = rects.data[i];
            const PrRect& d = piece.destination;
            const PrRect& t = texture.texels;
            FragmentPiece p{
                {d.left, d.top, d.right, d.bottom},
                {
                    t.left + piece.source.left * kx, t.top + piece.source.top * ky,
                    t.left + piece.source.right * kx, t.top + piece.source.bottom * ky,
                },
            };
            w.b->pieces.push(p);
            prPathAddRect(w.f->shape, d);
            // The samplers filter the pieces only if the pieces span the texture whole along the same axes, so that
            // their taps beyond their texels read by the same address modes. Nearest reads one texel, with no sampler.
            FragmentPaint piecewise{};
            setWhole(piecewise, p.source, texture.width, texture.height);
            if (i == 0) {
                r.wholeX = piecewise.wholeX;
                r.wholeY = piecewise.wholeY;
            } else if ((piecewise.wholeX != r.wholeX || piecewise.wholeY != r.wholeY) &&
                    r.sampling != PrDrawSampling_Nearest) {
                r.read = FragmentImageRead_Texels;
            }
        }
        fragmentFillPath(w, w.f->shape, PrPathFillRule_NonZero, c.antialias, fragmentInkOf(w, r, color));
    }
    rects.reset();
}

// Draws the source's texels at a device point, over the target regardless of the clip. The texels are blended instead
// of replacing the target's pixels.
void writePixels(FragmentWalk& w, const PrDrawCommand& c) {
    const PrDrawSource& source = c.writePixels.source;
    PrIRect into = fragmentTargetBox(w);
    FragmentSourceTexture texture{};
    if (!prDrawSourceIsValid(source) || prIRectIsEmpty(into) ||
            !fragmentSourceTexture(w, source, source.rect, PrVec2{1, 1}, PrDrawSampling_Nearest, &texture))
        return;
    PrUVec2 extent = prDrawSourceTexels(source);
    float width = float(extent.x);
    float height = float(extent.y);
    FragmentPaint r{};
    r.brush = prMatrix3FromAffine2(prAffine2Identity());
    r.kind = FragmentPaintKind_Image;
    r.sampling = PrDrawSampling_Nearest;
    PrDrawTiles tiles{
        .tile = prRectFromIRect(prIRectAt(c.writePixels.origin, extent)),
        .x = PrDrawExtend_None,
        .y = PrDrawExtend_None,
    };
    r.read = imageRead(PrDrawSampling_Nearest, texture.alpha, tiles, texture.texels, texture.width, texture.height,
        w.f->border);
    r.alpha = texture.alpha;
    r.tileX = PrDrawExtend_None;
    r.tileY = PrDrawExtend_None;
    r.tile = tiles.tile;
    r.texels = texture.texels;
    setWhole(r, texture.texels, texture.width, texture.height);
    r.texture = tableOfSource(w, texture);
    float white[4] = {1, 1, 1, 1};
    FragmentInk ink = fragmentInkOf(w, r, white);
    FragmentWalkClip everywhere{};
    everywhere.box = into;
    everywhere.rect = PrRect{float(into.left), float(into.top), float(into.right), float(into.bottom)};
    everywhere.whole = true;
    w.clips.push(everywhere);
    PrIRect box{
        c.writePixels.origin.x, c.writePixels.origin.y, c.writePixels.origin.x + int32_t(width),
        c.writePixels.origin.y + int32_t(height),
    };
    fragmentDrawSolid(w, box, ink);
    w.clips.pop();
}

// ---------------------------------------------------------------------------------------------------------------------
// Glyphs

// Draws the atlas's entry with the ink.
void drawAtlasEntry(FragmentWalk& w, const PrDrawAtlasEntry& e, const FragmentInk& ink) {
    PrIRect box{e.origin.x, e.origin.y, e.origin.x + int32_t(e.extent.x), e.origin.y + int32_t(e.extent.y)};
    if (e.extent.x == 0 || prIRectIsEmpty(prIRectIntersect(box, fragmentClipOf(w).box)))
        return;
    // Local space is the page's texels.
    FragmentInstance i = fragmentBoxInstance(box, FragmentCoverage_Atlas);
    i.transform = prAffine2Translate(PrVec2{float(box.left) - float(e.texel.x), float(box.top) - float(e.texel.y)});
    i.bounds = PrRect{float(e.texel.x), float(e.texel.y), float(e.texel.x + e.extent.x), float(e.texel.y + e.extent.y)};
    i.data = fragmentTableOf(w, fragmentPageTexture(w, e.page));
    fragmentReadPage(w, e.page);
    emit(w, i, ink, box);
}

// Draws the glyph from the atlas if it is drawn without rotation or skew at a size that the atlas holds. Returns false
// if the glyph must be filled as a path instead.
bool drawAtlasGlyph(FragmentWalk& w, const PrDrawCommand& c, uint32_t index, const FragmentInk& ink) {
    const PrDrawTransform& x = w.transforms.last();
    if (!c.antialias)
        return false;
    PrDrawAtlasEntry e{};
    if (!prDrawAtlasGlyph(w.f->atlas, c.glyphs, index, x.affine, &e))
        return false;
    drawAtlasEntry(w, e, ink);
    return true;
}

// Draws a Path command from the atlas if the atlas holds its coverage. Returns false if the path must be filled or
// stroked as a path instead.
bool drawAtlasPath(FragmentWalk& w, const PrDrawCommand& c, const FragmentInk& ink) {
    const PrDrawTransform& x = w.transforms.last();
    if (c.kind != PrDrawCommandKind_Path || !c.antialias)
        return false;
    FragmentInk drawn = ink;
    PrDrawStroke stroke{};
    if (c.stroke != nullptr && !drawnStroke(w, c.stroke, c.antialias, &stroke, &drawn))
        return true;
    uint64_t rasterized = prDrawAtlasInfo(w.f->atlas).rasterizations;
    PrDrawAtlasEntry e{};
    if (!prDrawAtlasPath(w.f->atlas, c.path, c.rule, c.stroke != nullptr ? &stroke : nullptr, x.affine, &e))
        return false;
    w.b->pathFills += uint32_t(prDrawAtlasInfo(w.f->atlas).rasterizations - rasterized);
    drawAtlasEntry(w, e, drawn);
    return true;
}

// Draws a glyph run. Each glyph draws on its own. A filled color glyph plays its list. Other glyphs come from the
// atlas, or are filled or stroked as paths.
void drawGlyphs(FragmentWalk& w, const PrDrawCommand& c) {
    const PrFontGlyphRun& run = *c.glyphs;
    StrokeMapping mapping{};
    bool mapped = mapsStroke(c);
    if (mapped && !mapStroke(w, c, &mapping))
        return;
    FragmentPaint r{};
    float color[4];
    if (!fragmentMakePaint(w, c.brush, c.color, prDrawFillBounds(&c), &r, color, mapped ? &mapping.unitPixels : nullptr))
        return;
    if (mapped) {
        r.map = mapping.map;
        r.brush = prMatrix3FromAffine2(mapping.unitToBrush);
    }
    FragmentInk ink = fragmentInkOf(w, r, color);
    PrColor foreground = c.color;
    foreground.a = 1;
    for (uint32_t i = 0; i < run.glyphCount; ++i) {
        if (c.stroke == nullptr) {
            float pixelsPerEm = prDrawGlyphPixelsPerEm(&run, i, w.transforms.last().affine);
            bool perUse = false;
            PrDrawList* drawn = prDrawGlyphCacheList(w.f->lists, run.font, run.glyphs[i].id, pixelsPerEm, &run.palette,
                foreground, &perUse);
            w.perUseGlyphs += perUse ? 1 : 0;
            if (drawn != nullptr) {
                PrDrawGroup group{};
                PrDrawCommand commands[kPrDrawGlyphMaxCommands];
                fragmentRunCommands(w, commands, prDrawGlyphListCommands(&c, i, drawn, &group, commands));
                continue;
            }
            if (drawAtlasGlyph(w, c, i, ink))
                continue;
        }
        const PrDrawTransform& x = w.transforms.last();
        prPathClear(w.f->shape);
        if (!prDrawGlyphPath(&run, i, &x.affine, w.f->shape))
            continue;
        if (c.stroke != nullptr)
            strokePath(w, w.f->shape, c.stroke, c.antialias, ink);
        else
            fragmentFillPath(w, w.f->shape, PrPathFillRule_NonZero, c.antialias, ink);
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// The walk

// Returns the rectangle of the pixels whose centers lie inside the given rectangle.
PrRect centersOf(PrRect r) {
    return PrRect{prF32Ceil(r.left - 0.5f), prF32Ceil(r.top - 0.5f), prF32Ceil(r.right - 0.5f), prF32Ceil(r.bottom - 0.5f)};
}

void drawCommand(FragmentWalk& w, const PrDrawCommand& c);

// Draws a painting command with its operator and blend mode, which apply where its shape covers.
void drawPainting(FragmentWalk& w, const PrDrawCommand& c) {
    w.composite = c.composite;
    w.blendMode = c.blendMode;
    w.painting = &c;
    drawCommand(w, c);
    w.painting = nullptr;
    w.composite = PrDrawComposite_SourceOver;
    w.blendMode = PrDrawBlendMode_Normal;
}

void drawCommand(FragmentWalk& w, const PrDrawCommand& c) {
    switch (c.kind) {
        case PrDrawCommandKind_Clear:
            drawClear(w, c);
            break;
        case PrDrawCommandKind_Border:
            drawBorder(w, c);
            break;
        case PrDrawCommandKind_DropShadow:
        case PrDrawCommandKind_InnerShadow:
            drawShadow(w, c);
            break;
        case PrDrawCommandKind_Decoration:
            drawDecoration(w, c);
            break;
        case PrDrawCommandKind_NineSlice:
            drawNineSlice(w, c);
            break;
        case PrDrawCommandKind_Glyphs:
            drawGlyphs(w, c);
            break;
        default:
            fragmentDrawShape(w, c);
            break;
    }
}

// Returns true if the walk draws into 8 bits per channel: the target of a frame that is not extended, or a layer of its
// own that is neither precise nor single. Blending into such a layer clips each sum at one, as its format holds.
bool drawsIntoBytes(const FragmentWalk& w) {
    if (w.extended)
        return false;
    if (w.layers.last() == 0)
        return true;
    const FragmentLayer& l = w.b->layers.data[w.layers.last() - 1];
    return !l.precise && !l.single && l.hostTexture == 0;
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Instances and records

PrColor16 fragmentRecordColor(const FragmentWalk& w, PrColor c) {
    float a = prF32Clamp(c.a, 0, 1);
    if (!w.extended)
        return PrColor{prF32Clamp(c.r, 0, a), prF32Clamp(c.g, 0, a), prF32Clamp(c.b, 0, a), a};
    return PrColor{c.r, c.g, c.b, a};
}

PrIRect fragmentTargetBox(const FragmentWalk& w) {
    uint32_t layer = w.layers.last();
    if (layer == 0)
        return w.target;
    const FragmentLayer& l = w.b->layers.data[layer - 1];
    return PrIRect{l.origin.x, l.origin.y, l.origin.x + int32_t(l.extent.x), l.origin.y + int32_t(l.extent.y)};
}

uint32_t fragmentTableEntry(FragmentWalk& w, uint32_t texture, uint32_t under, PrColor16 color, PrIVec2 shift) {
    RawArray<FragmentTexture>& table = w.b->textures;
    FragmentTexture entry{};
    entry.texture = texture;
    entry.under = under;
    entry.color = color;
    entry.reach = w.f->border ? FragmentReach_Border : FragmentReach_Texture;
    uint64_t moved = uint64_t(uint32_t(shift.x)) | uint64_t(uint32_t(shift.y)) << 32;
    // Folding by a product, a key of zeros would hash every entry alike, so the key's words are hashed as bytes.
    const uint64_t key[3] = {uint64_t(texture) | uint64_t(under) << 32, colorBits(color), moved};
    uint32_t hash = uint32_t(prHashBytes(key, sizeof(key), 0));
    uint32_t layer = fragmentLayerIndex(w, texture);
    if (layer != kHashMissing) {
        const FragmentLayer& l = w.b->layers.data[layer];
        entry.origin.x = l.origin.x + shift.x;
        entry.origin.y = l.origin.y + shift.y;
        entry.extent.x = l.extent.x;
        entry.extent.y = l.extent.y;
    }
    uint32_t found = w.f->tableIndex.find(hash, [&](uint32_t i) {
        const FragmentTexture& e = table.data[i];
        return e.hostTexture == 0 && e.texture == texture && e.under == under && colorBits(e.color) == colorBits(color) &&
            e.origin.x == entry.origin.x && e.origin.y == entry.origin.y;
    });
    if (found != kHashMissing)
        return found + 1;
    w.f->tableIndex.insert(hash, table.count);
    table.push(entry);
    return table.count;
}

uint32_t fragmentTableOf(FragmentWalk& w, uint32_t texture) {
    if (texture == 0)
        return 0;
    for (uint32_t i = 0; i < w.stacked.count; ++i) {
        const FragmentStacked& t = w.stacked.data[i];
        if (t.texture == texture)
            return fragmentTableEntry(w, t.top, fragmentTableOf(w, t.under), t.color, t.shift);
    }
    return fragmentTableEntry(w, texture, 0, PrColor16{});
}

FragmentInk fragmentInkOf(FragmentWalk& w, const FragmentPaint& r, const float color[PR_NONNULL 4]) {
    FragmentInk ink{fragmentRecordColor(w, PrColor{color[0], color[1], color[2], color[3]}), 0, false};
    ink.reads = prDrawCompositeReadsDestination(PrDrawComposite(r.composite), PrDrawBlendMode(r.blendMode),
        drawsIntoBytes(w)) || r.knockout != 0;
    ink.adds = !ink.reads && (r.composite == PrDrawComposite_Lighter || r.composite == PrDrawComposite_PlusLighter);
    if (r.kind != FragmentPaintKind_Solid || ink.reads || r.groupMask != FragmentMask_None || r.map != 0) {
        w.b->paints.push(r);
        // The sampler follows from the record as it is drawn, whose tile modes a caller may set after it is made.
        FragmentPaint& pushed = w.b->paints.data[w.b->paints.count - 1];
        if (pushed.kind == FragmentPaintKind_Image)
            pushed.sampler = imageSampler(pushed);
        ink.paint = w.b->paints.count;
    }
    return ink;
}

bool fragmentMakePaint(FragmentWalk& w, const PrDrawBrush* PR_NULLABLE brush, PrColor color, PrRect bounds,
        FragmentPaint* out, float premultiplied[PR_NONNULL 4], const PrVec2* PR_NULLABLE unitPixels) {
    FragmentPaint& r = *out;
    r = plainPaint(w);
    float opacity = fragmentOpacityOf(w);
    float a = prF32Clamp(color.a, 0, 1) * opacity;
    premultiplied[0] = (w.extended ? color.r : prF32Clamp(color.r, 0, 1)) * a;
    premultiplied[1] = (w.extended ? color.g : prF32Clamp(color.g, 0, 1)) * a;
    premultiplied[2] = (w.extended ? color.b : prF32Clamp(color.b, 0, 1)) * a;
    premultiplied[3] = a;
    if (brush == nullptr) {
        // Into 8-bit pixels, a color is rounded to what they hold before coverage applies, so that colors that round to
        // one color paint alike, at antialiased edges too.
        if (!w.extended) {
            for (uint32_t k = 0; k < 4; ++k)
                premultiplied[k] = prF32Floor(prF32Clamp(premultiplied[k], 0, 1) * 255 + 0.5f) / 255;
        }
        return a > 0;
    }
    // Maps target pixels to brush space.
    const PrDrawTransform& x = w.transforms.last();
    PrAffine2 fromSpace{};
    if (!prDrawBrushFromTarget(brush, x.affine, bounds, &fromSpace))
        return false;
    r.brush = prMatrix3FromAffine2(fromSpace);
    r.extend = brush->extend;
    switch (brush->kind) {
        case PrDrawBrushKind_Image: {
            // A list renders only the part of its tile that can show, within the clip and the painting command's
            // bounds. Along a mapped stroke, its brush space is the stroke's unit square, which they do not bound.
            PrDrawImageFill image = brush->image;
            PrAffine2 toPixels{};
            if (brush->image.source.kind == PrDrawSourceKind_List && unitPixels == nullptr &&
                    prAffine2Invert(fromSpace, &toPixels)) {
                PrIRect visible = prIRectIntersect(fragmentClipOf(w).box, fragmentTargetBox(w));
                PrRect painted = w.painting != nullptr ? prDrawPaintedBounds(w.painting) : PrRect{};
                if (!prRectIsEmpty(painted))
                    visible = prIRectIntersect(visible, fragmentDeviceBox(w, painted));
                image = prDrawImageFillWithin(&brush->image, toPixels, visible);
            }
            const PrDrawSource& source = image.source;
            const PrDrawTiles& tiles = image.tiles;
            if (!(tiles.tile.right > tiles.tile.left && tiles.tile.bottom > tiles.tile.top))
                return false;
            // A list renders at the number of target pixels that a unit of brush space covers. Along a mapped stroke,
            // it renders at the stroke's size.
            PrVec2 scale{};
            if (unitPixels != nullptr) {
                const PrAffine2& t = brush->transform;
                float ax = t.a * unitPixels->x;
                float by = t.b * unitPixels->y;
                float cx = t.c * unitPixels->x;
                float dy = t.d * unitPixels->y;
                scale = PrVec2{prF32Sqrt(ax * ax + by * by), prF32Sqrt(cx * cx + dy * dy)};
            } else if (source.kind == PrDrawSourceKind_List && source.list != nullptr) {
                PrAffine2 toDevice{};
                if (!prAffine2Invert(fromSpace, &toDevice))
                    return false;
                float uniform = prAffine2MaxScale(toDevice);
                scale = PrVec2{uniform, uniform};
            }
            FragmentSourceTexture texture{};
            if (!fragmentSourceTexture(w, source, tiles.tile, scale, image.sampling, &texture))
                return false;
            r.kind = FragmentPaintKind_Image;
            r.sampling = brush->image.sampling & PrDrawSamplingFlag_Kind;
            r.read = imageRead(image.sampling, texture.alpha, tiles, texture.texels, texture.width, texture.height,
                w.f->border);
            setWhole(r, texture.texels, texture.width, texture.height);
            r.alpha = texture.alpha;
            r.limit = brush->image.limit;
            r.tileX = tiles.x;
            r.tileY = tiles.y;
            r.tileFlags = tiles.flags;
            r.tile = tiles.tile;
            r.spacing = PrVec2{prF32Max(tiles.spacing.x, 0), prF32Max(tiles.spacing.y, 0)};
            r.texels = texture.texels;
            // On a device with bindless, the paint samples a picture's planes and converts them itself (the General
            // class's ycbcrPaint), and nothing resolves the picture. A device of slots has one texture slot for a
            // paint, so its paints read the picture resolved into a texture.
            if (texture.ycbcr != 0 && !w.f->slots && (w.f->reference & PrDrawFragmentReferenceFlag_ResolvePictures) == 0) {
                const PrTextureView& picture = w.b->ycbcrs.data[texture.ycbcr - 1].texture;
                const PrColorYcbcr& ycbcr = picture.ycbcr;
                r.texture = planeEntry(w, picture.texture, 0);
                r.chroma = planeEntry(w, picture.texture, 1);
                if (prGpuFormatPlaneCount(picture.format) == 3)
                    r.chromaR = planeEntry(w, picture.texture, 2);
                float conversion[16];
                prTextureYcbcrMatrix(&ycbcr, conversion);
                PrVec2 shift = prColorYcbcrChromaShift(&ycbcr);
                conversion[12] = 1.0f / float(1u << ycbcr.subsamplingX);
                conversion[13] = 1.0f / float(1u << ycbcr.subsamplingY);
                conversion[14] = shift.x;
                conversion[15] = shift.y;
                r.matrix = w.b->filterData.count + 1;
                w.b->filterData.append(conversion, 16);
                return a > 0;
            }
            r.texture = tableOfSource(w, texture);
            return a > 0;
        }
        case PrDrawBrushKind_Linear: {
            r.kind = FragmentPaintKind_Linear;
            float g[6] = {brush->linear.start.x, brush->linear.start.y, brush->linear.end.x, brush->linear.end.y, 0, 0};
            prMemCopy(r.gradient, g, sizeof(g));
            break;
        }
        case PrDrawBrushKind_Radial: {
            r.kind = FragmentPaintKind_Radial;
            float g[6] = {
                brush->radial.end.x, brush->radial.end.y, brush->radial.endRadius,
                brush->radial.start.x,  brush->radial.start.y,  brush->radial.startRadius,
            };
            prMemCopy(r.gradient, g, sizeof(g));
            break;
        }
        case PrDrawBrushKind_Conic: {
            r.kind = FragmentPaintKind_Conic;
            float g[6] = {brush->conic.center.x, brush->conic.center.y, brush->conic.angle, 0, 0, 0};
            prMemCopy(r.gradient, g, sizeof(g));
            break;
        }
        default: {
            r.kind = FragmentPaintKind_Diamond;
            float g[6] = {
                brush->diamond.center.x, brush->diamond.center.y, brush->diamond.radii.x,
                brush->diamond.radii.y,  0,                        0,
            };
            prMemCopy(r.gradient, g, sizeof(g));
            break;
        }
    }
    // The ramp carries the color. The premultiplied carries the groups' opacity.
    r.ramp = rampOf(w, brush, color);
    for (uint32_t i = 0; i < 4; ++i)
        premultiplied[i] = opacity;
    return opacity > 0;
}

PrIRect fragmentDeviceBox(const FragmentWalk& w, PrRect r) {
    return prIRectRoundOut(prAffine2MapRect(w.transforms.last().affine, r));
}

uint32_t fragmentClipRecord(FragmentWalk& w) {
    FragmentWalkClip& c = w.clips.last();
    if (c.whole)
        return 0;
    if (c.record == 0) {
        FragmentClip r{};
        r.rect = c.rect;
        r.shapes = w.b->clipShapes.count;
        r.shapeCount = c.count;
        w.b->clipShapes.append(w.clipShapes.data + c.first, c.count);
        r.mask = fragmentTableOf(w, c.mask);
        w.b->clips.push(r);
        c.record = w.b->clips.count;
    }
    return c.record;
}

// ---------------------------------------------------------------------------------------------------------------------
// Passes

uint32_t fragmentAddPass(FragmentWalk& w, FragmentPass pass) {
    pass.first = 0;
    pass.count = 0;
    w.b->passes.push(pass);
    return w.b->passes.count - 1;
}

void fragmentClosePass(FragmentWalk& w, uint32_t pass) {
    w.b->closed.push(pass);
}

FragmentPass& fragmentOpenPass(FragmentWalk& w) {
    return w.b->passes.data[w.passes.last()];
}

void fragmentAddInstance(FragmentWalk& w, const FragmentInstance& instance) {
    w.b->instances.push(instance);
    w.b->instancePasses.push(w.passes.last());
    ++fragmentOpenPass(w).count;
}

bool fragmentLayerIsBlank(const FragmentWalk& w, uint32_t layer) {
    uint32_t depth = openDepth(w, layer);
    if (depth == kArrayMissing)
        return false;
    const FragmentPass& open = w.b->passes.data[w.passes.data[depth]];
    return open.clear && open.count == 0 && !open.beneath;
}

void fragmentSplitList(FragmentWalk& w, uint32_t layer) {
    uint32_t depth = openDepth(w, layer);
    if (depth == kArrayMissing)
        return;
    const FragmentPass& open = w.b->passes.data[w.passes.data[depth]];
    if (open.count == 0 && !open.clear && !open.beneath)
        return;
    ++w.b->listSplits;
    fragmentClosePass(w, w.passes.data[depth]);
    w.passes.data[depth] = fragmentAddPass(w, FragmentPass{.layer = layer});
    if (depth + 1 == w.layers.count)
        w.snapshotCopy = 0;
}

FragmentInstance fragmentBoxInstance(PrIRect b, FragmentCoverage kind) {
    FragmentInstance i{};
    i.transform = prAffine2Translate(PrVec2{float(b.left), float(b.top)});
    i.bounds = PrRect{0, 0, float(prIRectWidth(b)), float(prIRectHeight(b))};
    i.flags = kind;
    return i;
}

void fragmentDrawSolid(FragmentWalk& w, PrIRect box, const FragmentInk& ink) {
    box = prIRectIntersect(box, fragmentClipOf(w).box);
    if (!prIRectIsEmpty(box))
        emit(w, fragmentBoxInstance(box, FragmentCoverage_Solid), ink, box);
}

// ---------------------------------------------------------------------------------------------------------------------
// Meshes

void fragmentFillDevice(FragmentWalk& w, const PrPathPolyline& polyline, PrPathFillRule rule, bool antialias,
        const FragmentInk& ink) {
    if (sparseFill(w, antialias)) {
        fillSparse(w, polyline, rule, ink);
        return;
    }
    PrPathMesh mesh = prPathTessellatorFill(w.f->tessellator, &polyline, rule, antialias ? kFringe : 0);
    drawMesh(w, mesh, ink);
}

void fragmentFillPath(FragmentWalk& w, const PrPath* path, PrPathFillRule rule, bool antialias, const FragmentInk& ink) {
    const PrPathPolyline& landed = land(w, path, toleranceOf(w, antialias), PrPathFlattening_Balanced, w.f->polyline);
    fragmentFillDevice(w, landed, rule, antialias, ink);
}

// ---------------------------------------------------------------------------------------------------------------------
// Commands

void fragmentDrawShape(FragmentWalk& w, const PrDrawCommand& c) {
    if (c.kind == PrDrawCommandKind_Line && c.stroke == nullptr)
        return;
    StrokeMapping mapping{};
    bool mapped = mapsStroke(c);
    if (mapped && !mapStroke(w, c, &mapping))
        return;
    FragmentPaint r{};
    float color[4];
    if (!fragmentMakePaint(w, c.brush, c.color, prDrawFillBounds(&c), &r, color, mapped ? &mapping.unitPixels : nullptr))
        return;
    LocalShape shape{};
    if (c.stroke == nullptr && c.antialias && localShapeOf(w, c, &shape)) {
        drawLocalShape(w, shape, fragmentInkOf(w, r, color));
        return;
    }
    StrokeRing ring{};
    float fade = 1;
    if (c.stroke != nullptr && !mapped && c.kind == PrDrawCommandKind_Line && lineShapeOf(w, c, &shape, &fade)) {
        drawLocalShape(w, shape, fadedInk(fragmentInkOf(w, r, color), fade));
        return;
    }
    if (c.stroke != nullptr && !mapped && c.kind != PrDrawCommandKind_Line && strokeRingOf(w, c, &ring)) {
        drawRing(w, ring.toDevice, ring.outer, ring.hasInner ? &ring.inner : nullptr,
            fadedInk(fragmentInkOf(w, r, color), ring.fade));
        return;
    }
    if (mapped) {
        r.map = mapping.map;
        r.brush = prMatrix3FromAffine2(mapping.unitToBrush);
    }
    FragmentInk ink = fragmentInkOf(w, r, color);
    if (!mapped && drawAtlasPath(w, c, ink))
        return;
    prPathClear(w.f->shape);
    prDrawShapePath(&c, w.f->shape);
    if (c.stroke != nullptr)
        strokePath(w, w.f->shape, c.stroke, c.antialias, ink);
    else
        fragmentFillPath(w, w.f->shape, c.rule, c.antialias, ink);
}

// ---------------------------------------------------------------------------------------------------------------------
// Glyphs

uint32_t fragmentPageTexture(FragmentWalk& w, uint32_t page) {
    Fragment* f = w.f;
    while (f->pageTextures.count <= page)
        f->pageTextures.push(++f->nextTexture);
    return f->pageTextures.data[page];
}

void fragmentReadPage(FragmentWalk& w, uint32_t page) {
    RawArray<bool>& read = w.b->pagesRead;
    while (read.count <= page)
        read.push(false);
    read.data[page] = true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Layers

FragmentWalkClip fragmentClipOfBox(const FragmentWalk& w, PrIRect box) {
    FragmentWalkClip clip{};
    clip.box = box;
    clip.rect = PrRect{float(box.left), float(box.top), float(box.right), float(box.bottom)};
    clip.first = w.clipShapes.count;
    clip.whole = true;
    return clip;
}

uint32_t fragmentEnterLayer(FragmentWalk& w, PrIRect box, PrDrawLayerCause cause, bool clipped, bool precise) {
    uint32_t texture = ++w.f->nextTexture;
    uint32_t layer = w.b->layers.count + 1;
    w.f->layerIndex.insert(texture, w.b->layers.count);
    w.b->layers.push(FragmentLayer{
        .texture = texture,
        .origin = {box.left, box.top},
        .extent = {uint32_t(prIRectWidth(box)), uint32_t(prIRectHeight(box))},
        .cause = cause,
        .precise = precise || w.extended,
        .single = w.single,
    });
    w.layers.push(layer);
    w.knockouts.push(false);
    w.tracks.push(false);
    w.drawn.push(PrIRect{0, 0, 0, 0});
    w.passes.push(fragmentAddPass(w, FragmentPass{.layer = layer, .clear = true}));
    w.snapshotCopy = 0;
    FragmentWalkClip clip = fragmentClipOfBox(w, box);
    if (clipped) {
        clip = fragmentClipOf(w);
        clip.box = prIRectIntersect(clip.box, box);
    }
    w.clips.push(clip);
    w.opacities.push(1);
    return texture;
}

PrIRect fragmentLeaveLayer(FragmentWalk& w) {
    fragmentClosePass(w, w.passes.last());
    w.passes.pop();
    w.snapshotCopy = 0;
    const FragmentLayer& entered = w.b->layers.data[w.layers.last() - 1];
    PrIRect drawn = w.tracks.last() ? w.drawn.last() : prIRectAt(entered.origin, entered.extent);
    w.tracks.pop();
    w.drawn.pop();
    w.layers.pop();
    w.knockouts.pop();
    w.clips.pop();
    w.opacities.pop();
    return drawn;
}

FragmentPaint fragmentLayerPaint(const FragmentWalk& w, float opacity, float color[PR_NONNULL 4]) {
    for (uint32_t i = 0; i < 4; ++i)
        color[i] = opacity;
    return plainPaint(w);
}

void fragmentCompositeLayer(FragmentWalk& w, uint32_t texture, PrIRect box, FragmentPaint& r,
        const float color[PR_NONNULL 4]) {
    r.kind = FragmentPaintKind_Layer;
    r.texture = fragmentTableOf(w, texture);
    fragmentDrawSolid(w, box, fragmentInkOf(w, r, color));
}

uint32_t fragmentLayerIndex(const FragmentWalk& w, uint32_t texture) {
    return w.f->layerIndex.find(texture, [&](uint32_t i) { return uint64_t(w.b->layers.data[i].texture); });
}

FragmentLayer& fragmentLayerOf(const FragmentWalk& w, uint32_t texture) {
    uint32_t i = fragmentLayerIndex(w, texture);
    PR_ASSERT(i != kHashMissing && "the frame has the layer");
    return w.b->layers.data[i];
}

void fragmentMipmapLayer(FragmentWalk& w, uint32_t texture) {
    FragmentLayer& layer = fragmentLayerOf(w, texture);
    layer.exact = true;
    layer.mipmapped = true;
    uint32_t index = uint32_t(&layer - w.b->layers.data) + 1;
    fragmentClosePass(w, fragmentAddPass(w, FragmentPass{.layer = index, .mipmaps = true}));
}

// ---------------------------------------------------------------------------------------------------------------------
// The walk

void fragmentPushClip(FragmentWalk& w, const PrDrawCommand& c) {
    FragmentWalkClip clip = fragmentClipOf(w);
    clip.record = 0;
    const PrDrawTransform& x = w.transforms.last();
    FragmentClipShape shape{};
    PrRect rect{};
    bool analytic = clipShapeOf(w, c, &shape, &rect);
    if (!analytic) {
        prPathClear(w.f->shape);
        prDrawShapePath(&c, w.f->shape);
        if (c.kind == PrDrawCommandKind_PushClipTargetRect) {
            rect = c.rect;
        } else {
            rect = prAffine2MapRect(x.affine, prPathTightBounds(w.f->shape));
        }
    }
    if (prDrawTransformDrawsNothing(&x, &c) || prRectIsEmpty(rect)) {
        clip.box = PrIRect{0, 0, 0, 0};
        clip.whole = false;
        w.clips.push(clip);
        return;
    }
    bool square = true;
    for (PrVec2 radius : shape.shape.radii)
        square = square && radius.x <= 0 && radius.y <= 0;
    bool aligned = c.kind == PrDrawCommandKind_PushClipTargetRect || prAffine2IsAxisAligned(x.affine);
    if (analytic && square && aligned) {
        PrRect device = c.antialias ? rect : centersOf(rect);
        PrIRect into = fragmentTargetBox(w);
        clip.whole = clip.whole && device.left <= float(into.left) && device.top <= float(into.top) &&
            device.right >= float(into.right) && device.bottom >= float(into.bottom);
        clip.rect = prRectIntersect(clip.rect, device);
        clip.box = prIRectIntersect(clip.box, prIRectRoundOut(clip.rect));
        w.clips.push(clip);
        return;
    }
    clip.box = prIRectIntersect(clip.box, prIRectRoundOut(rect));
    clip.whole = false;
    if (analytic) {
        // The walk's clip shapes are truncated to end with the shapes of the clips in force, and the new shape follows.
        w.clipShapes.count = clip.first + clip.count;
        w.clipShapes.push(w.b->shapes.count);
        w.b->shapes.push(shape);
        ++clip.count;
    } else if (!prIRectIsEmpty(clip.box)) {
        uint32_t mask = fragmentEnterLayer(w, clip.box, PrDrawLayerCause_ClipMask, true);
        float color[4];
        FragmentPaint r = fragmentLayerPaint(w, 1, color);
        r.composite = PrDrawComposite_SourceOver;
        r.blendMode = PrDrawBlendMode_Normal;
        FragmentInk ink = fragmentInkOf(w, r, color);
        if (c.kind == PrDrawCommandKind_PushClipTargetRect) {
            prPathClear(w.f->shape);
            prPathAddRect(w.f->shape, c.rect);
            prPathPolylineClear(&w.f->polyline);
            prPathFlatten(w.f->shape, prAffine2Identity(), kTolerance, PrPathFlattening_Inside, &w.f->polyline);
            fragmentFillDevice(w, w.f->polyline, PrPathFillRule_NonZero, c.antialias, ink);
        } else {
            prPathClear(w.f->shape);
            prDrawShapePath(&c, w.f->shape);
            fragmentFillPath(w, w.f->shape, c.kind == PrDrawCommandKind_PushClipPath ? c.rule : PrPathFillRule_NonZero,
                c.antialias, ink);
        }
        fragmentLeaveLayer(w);
        // The mask holds every clip pushed so far.
        clip.rect = PrRect{float(clip.box.left), float(clip.box.top), float(clip.box.right), float(clip.box.bottom)};
        clip.first = w.clipShapes.count;
        clip.count = 0;
        clip.mask = mask;
    }
    w.clips.push(clip);
}

void fragmentPopClip(FragmentWalk& w) {
    w.clips.pop();
}

void fragmentRunCommands(FragmentWalk& w, const PrDrawCommand* commands, uint32_t count) {
    // The commands run within a painting command, as a glyph's list does, paint where their own bounds say.
    const PrDrawCommand* painting = w.painting;
    w.painting = nullptr;
    PrDrawSnapped snapped;
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawCommand& c = *prDrawTransformSnap(&w.transforms.last(), &commands[i], &snapped);
        if (prDrawTransformDrawsNothing(&w.transforms.last(), &c)) {
            // A push still opens a scope that its pop closes.
            if (c.kind >= PrDrawCommandKind_PushClipRect && c.kind <= PrDrawCommandKind_PushClipPath) {
                FragmentWalkClip nothing = fragmentClipOf(w);
                nothing.box = PrIRect{0, 0, 0, 0};
                w.clips.push(nothing);
            } else if (c.kind == PrDrawCommandKind_PushGroup) {
                FragmentGroupFrame hidden{};
                hidden.composite = c.composite;
                hidden.blendMode = c.blendMode;
                hidden.group = c.group;
                hidden.transform = w.transforms.last();
                w.groups.push(hidden);
                w.opacities.push(0);
                if (prDrawGroupHasEffect(c.group)) {
                    FragmentWalkClip nothing = fragmentClipOf(w);
                    nothing.box = PrIRect{0, 0, 0, 0};
                    w.clips.push(nothing);
                }
            }
            continue;
        }
        switch (c.kind) {
            case PrDrawCommandKind_WritePixels:
                writePixels(w, c);
                break;
            case PrDrawCommandKind_Embed:
                w.transforms.push(prDrawTransformMoved(&w.transforms.last(), c.embed.offset));
                fragmentEmbed(w, c.embed.list);
                w.transforms.pop();
                break;
            case PrDrawCommandKind_PushTransformAffine2: {
                PrDrawTransform next = prDrawTransformPush(&w.transforms.last(), &c);
                w.transforms.push(next);
                break;
            }
            case PrDrawCommandKind_PopTransform:
                w.transforms.pop();
                break;
            case PrDrawCommandKind_PushClipRect:
            case PrDrawCommandKind_PushClipTargetRect:
            case PrDrawCommandKind_PushClipCornerRect:
            case PrDrawCommandKind_PushClipPath:
                fragmentPushClip(w, c);
                break;
            case PrDrawCommandKind_PopClip:
                fragmentPopClip(w);
                break;
            case PrDrawCommandKind_PushGroup:
                fragmentPushGroup(w, c, &commands[i], count - i);
                break;
            case PrDrawCommandKind_PopGroup:
                fragmentPopGroup(w);
                break;
            case PrDrawCommandKind_PushMark:
            case PrDrawCommandKind_PopMark:
                break;
            default:
                drawPainting(w, c);
                break;
        }
    }
    w.painting = painting;
}

} // namespace pr_impl
