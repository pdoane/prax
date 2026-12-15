// What the fragment builder keeps from build to build: the layers of the areas of settled lists that paints sample, and
// the records of embedded lists.

#include "draw/backends/fragment/src/draw_fragment_kept.h"

#include "pr/draw_lower.h"
#include "pr/draw_shared_atlas.h"
#include "pr/draw_transform.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/sort.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Kept layers

// The number of builds of its frame after which a kept layer that they did not use is evicted.
constexpr uint64_t kKeptIdleBuilds = 240;

// Returns the hash of a key, which takes the area's bits. The fields are hashed as bytes, since a fold by a product
// would hash alike the keys that differ only in fields that it weighs by zero.
uint32_t keptHash(const FragmentKeptKey& k) {
    uint32_t words[11] = {
        uint32_t(k.list), uint32_t(k.list >> 32), k.extent.x, k.extent.y,
        uint32_t(k.precise) | uint32_t(k.mipmapped) << 1, uint32_t(k.revision), uint32_t(k.revision >> 32),
    };
    prMemCopy(words + 7, &k.area, sizeof k.area);
    return uint32_t(prHashBytes(words, sizeof words, 0));
}

// Returns true if two keys are equal. The areas compare as bits, as they hash.
bool sameKept(const FragmentKeptKey& a, const FragmentKeptKey& b) {
    return a.list == b.list && a.revision == b.revision && prMemEquals(&a.area, &b.area, sizeof a.area) &&
        a.extent.x == b.extent.x && a.extent.y == b.extent.y && a.precise == b.precise && a.mipmapped == b.mipmapped;
}

// Returns the texels of a layer of `extent`, and of its mip levels down to one texel if it is mipmapped.
uint64_t layerTexels(PrUVec2 extent, bool mipmapped) {
    uint64_t texels = uint64_t(extent.x) * extent.y;
    for (PrUVec2 level = extent; mipmapped && (level.x > 1 || level.y > 1);) {
        level = PrUVec2{level.x > 1 ? level.x / 2 : 1, level.y > 1 ? level.y / 2 : 1};
        texels += uint64_t(level.x) * level.y;
    }
    return texels;
}

// Returns true if the layer of `key`, which renders an area of `list`, is kept from build to build: the list is
// settled, and the layer fits within the budget. A backdrop inside the list reads layers that the target's extent
// bounds (resampledUnder), so a list that reads one is drawn in every build.
bool keepsSource(const FragmentWalk& w, const PrDrawList* list, const FragmentKeptKey& key) {
    return (w.f->reference & PrDrawFragmentReferenceFlag_RedrawLayers) == 0 && prDrawListIsSettled(list) &&
        !prDrawListReadsBackdrop(list) && layerTexels(key.extent, key.mipmapped) <= w.f->sourceBudget;
}

// ---------------------------------------------------------------------------------------------------------------------
// List sources

// Returns how a texture of `alpha` holds its alpha, as an Image paint reads it.
FragmentAlpha fragmentAlphaOf(PrTextureAlpha alpha) {
    switch (alpha) {
        case PrTextureAlpha_None: return FragmentAlpha_Opaque;
        case PrTextureAlpha_Straight: return FragmentAlpha_Straight;
        default: return FragmentAlpha_Premultiplied;
    }
}

// ---------------------------------------------------------------------------------------------------------------------
// Embedded lists

// The most texture numbers that the kept records of a list name.
constexpr uint32_t kPreparedMaxTables = 16;

// Returns true if nothing that an embedded list draws reaches the current clip, so that playing it changes nothing.
bool missesClip(const FragmentWalk& w, const PrDrawList* embedded) {
    const PrDrawTransform& x = w.transforms.last();
    return !x.degenerate && prDrawListMisses(embedded, x.affine, prRectFromIRect(fragmentClipOf(w).box));
}

// The counts of the frame's arrays, to tell which ones an embedded list's records added to.
struct Counts {
    uint32_t instances;
    uint32_t values;
    uint32_t coverage;
    uint32_t tileData;
    uint32_t paints;
    uint32_t clips;
    uint32_t clipShapes;
    uint32_t shapes;
    uint32_t pieces;
    uint32_t maps;
    uint32_t mapData;
    uint32_t mapIndices;
    uint32_t rampTables;
    uint32_t rampCells;
    uint32_t rampPieces;
    uint32_t rampColors;
    uint32_t textures;
    uint32_t hostTextures;
    uint32_t layers;
    uint32_t passes;
    uint32_t filters;
    uint32_t filterData;
    uint32_t requests;
    uint32_t stacked;
};

// Returns the counts of the frame's arrays.
Counts countsOf(const FragmentWalk& w) {
    const FragmentFrameStorage& b = *w.b;
    return Counts{
        b.instances.count,    b.values.count,       b.coverage.count,     b.tileData.count,
        b.paints.count,       b.clips.count,        b.clipShapes.count,   b.shapes.count,
        b.pieces.count,       b.maps.count,         b.mapData.count,      b.mapIndices.count,
        b.rampTables.count,   b.rampCells.count,    b.rampPieces.count,   b.rampColors.count,
        b.textures.count,     b.hostTextures.count, b.layers.count,       b.passes.count,
        b.filters.count,      b.filterData.count,   b.requests.count,     w.stacked.count,
    };
}

// Writes the walk's state, and the revision of `list`, as an embed's key. Returns false where no records are kept:
// under a clip of shapes or a mask.
bool keyOf(const FragmentWalk& w, const PrDrawList* list, FragmentPreparedKey* out) {
    const FragmentWalkClip& c = fragmentClipOf(w);
    if (c.count != 0 || c.mask != 0)
        return false;
    *out = FragmentPreparedKey{
        .transform = w.transforms.last().affine,
        .clipBox = c.box,
        .clipRect = c.rect,
        .surface = fragmentTargetBox(w),
        .opacity = fragmentOpacityOf(w),
        .composite = w.composite,
        .blendMode = w.blendMode,
        .knockout = w.knockouts.last(),
        .tracks = w.tracks.last(),
        .extended = w.extended,
        .revision = prDrawListRevision(list),
    };
    return true;
}

// Returns true if two keys are the same state.
bool sameKey(const FragmentPreparedKey& a, const FragmentPreparedKey& b) {
    bool placed = prMemEquals(&a.transform, &b.transform, sizeof a.transform) &&
        prMemEquals(&a.clipBox, &b.clipBox, sizeof a.clipBox) &&
        prMemEquals(&a.clipRect, &b.clipRect, sizeof a.clipRect);
    return placed && prMemEquals(&a.surface, &b.surface, sizeof a.surface) && a.opacity == b.opacity &&
        a.composite == b.composite && a.blendMode == b.blendMode && a.knockout == b.knockout && a.tracks == b.tracks &&
        a.extended == b.extended && a.revision == b.revision;
}

// Returns true if the coverage of an instance with `flags` reads a record from the values at its `data`.
bool readsValues(uint32_t flags) {
    uint32_t kind = flags & FragmentInstanceFlag_Coverage;
    return kind >= FragmentCoverage_Rect && kind <= FragmentCoverage_Shadow;
}

// Returns true if an instance's `data` names an atlas page in the frame's textures.
bool readsAtlas(uint32_t flags) {
    return (flags & FragmentInstanceFlag_Coverage) == FragmentCoverage_Atlas;
}

// Returns true if the list, under `transform`, lies inside the clip's box.
bool liesInside(const FragmentWalk& w, const PrDrawList* list, PrAffine2 transform) {
    PrRect bounds = prDrawListBounds(list);
    if (prDrawListWritesPixels(list) || !prF32IsFinite(bounds.left) || !prF32IsFinite(bounds.right) ||
            !prF32IsFinite(bounds.top) || !prF32IsFinite(bounds.bottom))
        return false;
    PrIRect box = prIRectRoundOut(prAffine2MapRect(transform, bounds));
    PrIRect clip = fragmentClipOf(w).box;
    return box.left >= clip.left && box.top >= clip.top && box.right <= clip.right && box.bottom <= clip.bottom;
}

// Returns true if `key` is `kept` moved by whole target pixels, which it sets `offset` to.
bool movedKey(const FragmentPreparedKey& kept, const FragmentPreparedKey& key, PrVec2* offset) {
    FragmentPreparedKey moved = kept;
    moved.transform.e = key.transform.e;
    moved.transform.f = key.transform.f;
    if (!sameKey(moved, key))
        return false;
    float dx = key.transform.e - kept.transform.e;
    float dy = key.transform.f - kept.transform.f;
    if (dx != prF32Round(dx) || dy != prF32Round(dy))
        return false;
    *offset = PrVec2{dx, dy};
    return true;
}

// Returns true if the kept layers that the kept records of `p` read are kept by the frame being built. An evicted
// layer's number names no texture, and the kept layers of another frame are not the frame's.
bool preparedHolds(const FragmentFrameStorage* b, const FragmentPreparedList& p) {
    for (uint32_t t = 0; t < p.tables.count; ++t) {
        if ((p.keptTables >> t & 1) != 0 && fragmentFindKeptTexture(b, p.tables.data[t]) == kArrayMissing)
            return false;
    }
    return true;
}

// Copies the kept records of `p` into the frame, moved by `offset` target pixels. The instances keep their classes
// (fragmentClassOf): their paints and clips are copies of the records that the class was computed from, and the clips
// around the list have no shapes and no mask wherever records are kept (keyOf). An Opaque instance is Basic where it
// does not lie within the frame's clip. The kept layers that the records read must be kept by the frame
// (preparedHolds).
void copyPrepared(FragmentWalk& w, const FragmentPreparedList& p, PrVec2 offset = PrVec2{0, 0}) {
    FragmentFrameStorage& b = *w.b;
    uint32_t values = b.values.count;
    uint32_t paints = b.paints.count;
    uint32_t clips = b.clips.count;
    uint32_t tables[kPreparedMaxTables];
    for (uint32_t t = 0; t < p.tables.count; ++t) {
        tables[t] = fragmentTableEntry(w, p.tables.data[t], 0, PrColor16{});
        if ((p.keptTables >> t & 1) != 0)
            fragmentReadKept(w, fragmentFindKeptTexture(w.b, p.tables.data[t]));
    }
    b.values.append(p.values.span());
    b.paints.append(p.paints.span());
    b.clips.append(p.clips.span());
    for (uint32_t i = paints; i < b.paints.count; ++i) {
        if (b.paints.data[i].texture != 0)
            b.paints.data[i].texture = tables[b.paints.data[i].texture - 1];
    }
    bool moved = offset.x != 0 || offset.y != 0;
    if (moved) {
        for (uint32_t i = clips; i < b.clips.count; ++i) {
            PrRect& r = b.clips.data[i].rect;
            r = PrRect{r.left + offset.x, r.top + offset.y, r.right + offset.x, r.bottom + offset.y};
        }
    }
    uint32_t outer = 0;
    bool outerMade = false;
    uint32_t at = b.instances.count;
    b.instances.reserve(at + p.instances.count);
    b.instances.count = at + p.instances.count;
    FragmentInstance* out = b.instances.data + at;
    for (uint32_t i = 0; i < p.instances.count; ++i) {
        FragmentInstance n = p.instances.data[i];
        if (readsValues(n.flags))
            n.data += values;
        if (n.paint != 0)
            n.paint += paints;
        if (n.clip == kFragmentOuterClip) {
            if (!outerMade) {
                outer = fragmentClipRecord(w);
                outerMade = true;
            }
            n.clip = outer;
        } else if (n.clip != 0) {
            n.clip += clips;
        }
        if (readsAtlas(n.flags))
            n.data = tables[n.data - 1];
        if (moved) {
            if ((n.flags & FragmentInstanceFlag_Coverage) == FragmentCoverage_Triangle) {
                for (PrVec2& corner : n.corners)
                    corner = corner + offset;
            } else {
                n.transform.e += offset.x;
                n.transform.f += offset.y;
            }
            if ((n.flags & FragmentInstanceFlag_Coverage) == FragmentCoverage_Rect) {
                float* r = b.values.data + n.data;
                r[0] += offset.x;
                r[1] += offset.y;
                r[2] += offset.x;
                r[3] += offset.y;
            }
        }
        // An opaque instance lies within its clip's rectangle, which the frame's clip around the list may not hold.
        if (fragmentInstanceClass(n) == FragmentClass_Opaque) {
            const FragmentClip* clip = n.clip != 0 ? &b.clips.data[n.clip - 1] : nullptr;
            FragmentClass c = fragmentInstanceIsOpaque(n, clip) ? FragmentClass_Opaque : FragmentClass_Basic;
            n.flags = (n.flags & ~uint32_t(FragmentInstanceFlag_Class)) | c << kFragmentClassShift;
        }
        out[i] = n;
    }
    for (uint32_t i = 0; i < p.instances.count; ++i)
        b.instancePasses.push(w.passes.last());
    fragmentOpenPass(w).count += p.instances.count;
    // The copied instances draw over what the open snapshot holds, so an instance after them that reads the destination
    // takes a snapshot of its own.
    w.snapshotCopy = 0;
    for (uint32_t page = 0; page < 64; ++page) {
        if ((p.pages >> page & 1) != 0) {
            prDrawAtlasKeepPage(w.f->atlas, page);
            fragmentReadPage(w, page);
        }
    }
    if (w.tracks.last()) {
        PrIRect drawn = p.drawn;
        if (!prIRectIsEmpty(drawn))
            drawn = PrIRect{
                drawn.left + int32_t(offset.x), drawn.top + int32_t(offset.y),
                drawn.right + int32_t(offset.x), drawn.bottom + int32_t(offset.y),
            };
        w.drawn.last() = prIRectUnion(w.drawn.last(), drawn);
    }
}

// Keeps the records that the frame added since `before` for the list, if they can be copied to a later frame. Returns
// false if they cannot.
bool keepPrepared(FragmentWalk& w, FragmentPreparedList& p, const Counts& before, const Counts& after) {
    if (after.coverage != before.coverage || after.tileData != before.tileData || after.clipShapes != before.clipShapes ||
            after.shapes != before.shapes || after.pieces != before.pieces || after.maps != before.maps ||
            after.mapData != before.mapData || after.mapIndices != before.mapIndices ||
            after.rampTables != before.rampTables || after.rampCells != before.rampCells ||
            after.rampPieces != before.rampPieces || after.rampColors != before.rampColors ||
            after.hostTextures != before.hostTextures || after.layers != before.layers ||
            after.passes != before.passes || after.filters != before.filters || after.filterData != before.filterData ||
            after.requests != before.requests || after.stacked != before.stacked)
        return false;
    const FragmentFrameStorage& b = *w.b;
    p.instances.clear();
    p.values.clear();
    p.paints.clear();
    p.clips.clear();
    p.tables.clear();
    p.pages = 0;
    p.keptTables = 0;
    // Returns the index plus one in the tables of `texture`, which is added if it is new, or zero if the tables are
    // full.
    auto tableOfTexture = [&](uint32_t texture, bool kept) -> uint32_t {
        uint32_t t = 0;
        while (t < p.tables.count && p.tables.data[t] != texture)
            ++t;
        if (t == p.tables.count) {
            if (t == kPreparedMaxTables)
                return 0;
            p.tables.push(texture);
            p.keptTables |= kept ? uint32_t(1) << t : 0;
        }
        return t + 1;
    };
    // A paint is a color alone, or an image of a kept layer, which later builds read by its number while it is kept.
    for (uint32_t i = before.paints; i < after.paints; ++i) {
        const FragmentPaint& r = b.paints.data[i];
        if (r.map != 0 || r.groupMaskTexture != 0)
            return false;
        if (r.kind == FragmentPaintKind_Solid && r.texture == 0)
            continue;
        if (r.kind != FragmentPaintKind_Image || r.texture == 0)
            return false;
        const FragmentTexture& e = b.textures.data[r.texture - 1];
        if (e.under != 0 || e.hostTexture != 0 || fragmentFindKeptTexture(w.b, e.texture) == kArrayMissing)
            return false;
    }
    for (uint32_t i = before.clips; i < after.clips; ++i) {
        if (b.clips.data[i].shapeCount != 0 || b.clips.data[i].mask != 0)
            return false;
    }
    for (uint32_t i = before.instances; i < after.instances; ++i) {
        FragmentInstance n = b.instances.data[i];
        // On a device that cannot read its target, an instance that reads the destination reads a snapshot that a copy
        // takes over its pixels (snapshotFor), which a copy of the records would not take.
        if ((n.flags & FragmentInstanceFlag_ReadsDestination) != 0 && !w.f->targetReads)
            return false;
        if (readsValues(n.flags))
            n.data -= before.values;
        if (n.paint != 0) {
            if (n.paint <= before.paints)
                return false;
            n.paint -= before.paints;
        }
        if (n.clip != 0)
            n.clip = n.clip > before.clips ? n.clip - before.clips : kFragmentOuterClip;
        if (readsAtlas(n.flags)) {
            const FragmentTexture& e = b.textures.data[n.data - 1];
            if (e.under != 0 || e.hostTexture != 0)
                return false;
            n.data = tableOfTexture(e.texture, false);
            if (n.data == 0)
                return false;
            uint32_t page = 0;
            while (page < w.f->pageTextures.count && w.f->pageTextures.data[page] != e.texture)
                ++page;
            if (page == w.f->pageTextures.count || page >= 64)
                return false;
            p.pages |= uint64_t(1) << page;
        }
        p.instances.push(n);
    }
    p.values.append(b.values.data + before.values, after.values - before.values);
    p.paints.append(b.paints.data + before.paints, after.paints - before.paints);
    p.clips.append(b.clips.data + before.clips, after.clips - before.clips);
    for (FragmentPaint& r : p.paints) {
        if (r.texture != 0) {
            r.texture = tableOfTexture(b.textures.data[r.texture - 1].texture, true);
            if (r.texture == 0)
                return false;
        }
    }
    return true;
}

// Removes the kept layers whose textures are zero, and indexes the rest again.
void compactKept(FragmentFrameStorage* b) {
    uint32_t count = 0;
    for (uint32_t i = 0; i < b->kept.count; ++i) {
        if (b->kept.data[i].texture != 0)
            b->kept.data[count++] = b->kept.data[i];
    }
    b->kept.resize(count);
    b->keptIndex.clear();
    for (uint32_t i = 0; i < count; ++i)
        b->keptIndex.insert(keptHash(b->kept.data[i].key), i);
    b->keptTextures.rebuild(count, [&](uint32_t i) { return uint64_t(b->kept.data[i].texture); });
}

} // namespace

// ---------------------------------------------------------------------------------------------------------------------
// Kept layers

uint32_t fragmentFindKept(const FragmentFrameStorage* b, const FragmentKeptKey& key) {
    uint32_t at = b->keptIndex.find(keptHash(key), [&](uint32_t i) { return sameKept(b->kept.data[i].key, key); });
    return at != kHashMissing ? at : kArrayMissing;
}

uint32_t fragmentFindKeptTexture(const FragmentFrameStorage* b, uint32_t texture) {
    uint32_t at = b->keptTextures.find(texture, [&](uint32_t i) { return uint64_t(b->kept.data[i].texture); });
    return at != kHashMissing ? at : kArrayMissing;
}

void fragmentReadKept(FragmentWalk& w, uint32_t index) {
    FragmentKeptLayer& k = w.b->kept.data[index];
    if (k.used == w.f->build)
        return;
    k.used = w.f->build;
    ++w.b->keptReads;
    w.b->keptReadPixels += uint64_t(k.key.extent.x) * k.key.extent.y;
}

void fragmentAddKept(FragmentWalk& w, const FragmentKeptKey& key, uint32_t texture) {
    FragmentFrameStorage* b = w.b;
    FragmentKeptLayer k{
        .key = key,
        .texture = texture,
        .used = w.f->build,
        .texels = layerTexels(key.extent, key.mipmapped),
    };
    b->keptIndex.insert(keptHash(key), b->kept.count);
    b->keptTextures.insert(texture, b->kept.count);
    b->kept.push(k);
    b->keptTexels += k.texels;
    b->keptDrawnTextures.push(texture);
    ++b->keptDrawn;
    fragmentLayerOf(w, texture).kept = true;
}

void fragmentDropDrawnKept(FragmentFrameStorage* b) {
    for (uint32_t texture : b->keptDrawnTextures) {
        uint32_t at = fragmentFindKeptTexture(b, texture);
        if (at == kArrayMissing)
            continue;
        FragmentKeptLayer& k = b->kept.data[at];
        b->keptTexels -= k.texels;
        b->releases.push(k.texture);
        k.texture = 0;
    }
    b->keptDrawnTextures.clear();
    compactKept(b);
}

void fragmentEvictKept(FragmentWalk& w) {
    Fragment* f = w.f;
    FragmentFrameStorage* b = w.b;
    RawArray<uint32_t>& evictable = f->evictable;
    evictable.clear();
    bool idle = false;
    for (uint32_t i = 0; i < b->kept.count; ++i) {
        const FragmentKeptLayer& k = b->kept.data[i];
        if (k.used != f->build) {
            evictable.push(i);
            idle = idle || f->build - k.used > kKeptIdleBuilds;
        }
    }
    if (!idle && b->keptTexels <= f->sourceBudget)
        return;
    sortItems(evictable.span(), [&](uint32_t x, uint32_t y) { return b->kept.data[x].used < b->kept.data[y].used; });
    // The layers are in the order of their last use, so the first that is neither idle nor needed for the budget ends
    // the evictions.
    for (uint32_t i : evictable) {
        FragmentKeptLayer& k = b->kept.data[i];
        if (f->build - k.used <= kKeptIdleBuilds && b->keptTexels <= f->sourceBudget)
            break;
        b->keptTexels -= k.texels;
        b->releases.push(k.texture);
        k.texture = 0;
    }
    compactKept(b);
}

// ---------------------------------------------------------------------------------------------------------------------
// List sources

bool fragmentSourceTexture(FragmentWalk& w, const PrDrawSource& source, PrRect tile, PrVec2 scale, PrDrawSampling sampling,
        FragmentSourceTexture* out) {
    bool mipmapped = (sampling & PrDrawSamplingFlag_Kind) == PrDrawSampling_Mipmap;
    if (source.kind == PrDrawSourceKind_Texture) {
        // The texture's view as it is now. One that holds nothing draws nothing.
        PrDrawSampled sampled{};
        if (!prDrawSourceSampled(source, &sampled))
            return false;
        const PrTextureView& view = sampled.view;
        *out = FragmentSourceTexture{
            .hostTexture = view.texture,
            .width = float(view.extent.x),
            .height = float(view.extent.y),
            .texels = sampled.rect,
            .alpha = fragmentAlphaOf(view.alpha),
        };
        if (view.ycbcr.bitDepth == 0)
            return true;
        // A texture of Y'CbCr that the build reads more than once is resolved, where it is, once.
        RawArray<FragmentYcbcr>& pictures = w.b->ycbcrs;
        uint32_t found = 0;
        for (uint32_t i = 0; i < pictures.count && found == 0; ++i) {
            if (pictures.data[i].texture.texture.id == view.texture.id)
                found = i + 1;
        }
        if (found == 0) {
            pictures.push(FragmentYcbcr{.texture = view, .extent = view.extent, .entry = kArrayMissing});
            found = pictures.count;
        }
        out->hostTexture = PrGpuTexture{};
        out->ycbcr = found;
        out->alpha = FragmentAlpha_Opaque;
        return true;
    }
    if (source.kind != PrDrawSourceKind_List || source.list == nullptr || !(scale.x > 0) || !(scale.y > 0) ||
            !prF32IsFinite(scale.x) || !prF32IsFinite(scale.y))
        return false;
    const PrRect& area = source.rect;
    PrUVec2 layer =
        prDrawLayerExtent(PrVec2{prRectWidth(tile), prRectHeight(tile)}, scale, kFragmentListTextureMaxSize);
    if (layer.x == 0 || !(area.right > area.left && area.bottom > area.top))
        return false;
    float width = float(layer.x);
    float height = float(layer.y);
    FragmentKeptKey key{
        .list = prDrawListId(source.list),
        .revision = prDrawListRevision(source.list),
        .area = area,
        .extent = layer,
        .precise = w.extended,
        .mipmapped = mipmapped,
    };
    bool keeps = keepsSource(w, source.list, key);
    uint32_t found = keeps ? fragmentFindKept(w.b, key) : kArrayMissing;
    if (found != kArrayMissing) {
        fragmentReadKept(w, found);
        *out = FragmentSourceTexture{
            .texture = w.b->kept.data[found].texture,
            .width = width,
            .height = height,
            .texels = PrRect{0, 0, width, height},
            .alpha = FragmentAlpha_Premultiplied,
        };
        return true;
    }
    // The area fills the layer, which draws with source-over and normal blending, whatever the command's operator.
    PrDrawComposite composite = w.composite;
    PrDrawBlendMode blendMode = w.blendMode;
    w.composite = PrDrawComposite_SourceOver;
    w.blendMode = PrDrawBlendMode_Normal;
    uint32_t texture =
        fragmentEnterLayer(w, PrIRect{0, 0, int32_t(width), int32_t(height)}, PrDrawLayerCause_ListSource, false);
    w.transforms.push(prDrawTransformFromAffine2(prAffine2Concat(prAffine2Translate(PrVec2{-area.left, -area.top}),
        prAffine2Scale(PrVec2{width / prRectWidth(area), height / prRectHeight(area)}))));
    const PrDrawList* outer = w.list;
    w.list = source.list;
    uint32_t perUseBefore = w.perUseGlyphs;
    fragmentRunCommands(w, prDrawListCommands(source.list), prDrawListCommandCount(source.list));
    keeps = keeps && w.perUseGlyphs == perUseBefore;
    w.list = outer;
    w.transforms.pop();
    fragmentLeaveLayer(w);
    w.composite = composite;
    w.blendMode = blendMode;
    // The layer is sampled as a whole texture, so its tiles wrap at its edges.
    if (mipmapped)
        fragmentMipmapLayer(w, texture);
    else
        fragmentLayerOf(w, texture).exact = true;
    if (keeps)
        fragmentAddKept(w, key, texture);
    *out = FragmentSourceTexture{
        .texture = texture,
        .width = width,
        .height = height,
        .texels = PrRect{0, 0, width, height},
        .alpha = FragmentAlpha_Premultiplied,
    };
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Embedded lists

void fragmentResizePrepared(Fragment* f, uint32_t count) {
    for (uint32_t i = 0; i < f->prepared.count; ++i) {
        FragmentPreparedList& p = f->prepared.data[i];
        p.instances.reset();
        p.values.reset();
        p.paints.reset();
        p.clips.reset();
        p.tables.reset();
    }
    f->prepared.reset();
    for (uint32_t i = 0; i < count; ++i)
        f->prepared.push(FragmentPreparedList{});
}

void fragmentEmbed(FragmentWalk& w, const PrDrawList* list) {
    Fragment* f = w.f;
    FragmentPreparedList* entry = nullptr;
    uint64_t id = 0;
    FragmentPreparedKey key{};
    if ((f->reference & PrDrawFragmentReferenceFlag_WalkEmbeds) == 0 && f->prepared.count != 0) {
        id = prDrawListId(list);
        entry = &f->prepared.data[KeyIndex::hashOf(id) & (f->prepared.count - 1)];
        if ((entry->id == id && entry->never) || !keyOf(w, list, &key)) {
            entry = nullptr;
        } else if (entry->id == id && entry->build == f->build && !sameKey(entry->key, key)) {
            entry->never = true;
            entry = nullptr;
        }
    }
    const PrDrawList* outer = w.list;
    w.list = list;
    if (entry == nullptr) {
        if (!missesClip(w, list))
            fragmentRunCommands(w, prDrawListCommands(list), prDrawListCommandCount(list));
        w.list = outer;
        return;
    }
    ++f->embedded;
    entry->build = f->build;
    if (entry->id == id && entry->kept && entry->clears == prDrawAtlasInfo(f->atlas).clears && preparedHolds(w.b, *entry)) {
        PrVec2 offset{};
        if (sameKey(entry->key, key) ||
                (entry->whole && movedKey(entry->key, key, &offset) && liesInside(w, list, key.transform))) {
            copyPrepared(w, *entry, offset);
            w.list = outer;
            return;
        }
    }
    Counts before = countsOf(w);
    uint32_t perUseBefore = w.perUseGlyphs;
    PrIRect drawnBefore{};
    if (w.tracks.last()) {
        drawnBefore = w.drawn.last();
        w.drawn.last() = PrIRect{};
    }
    if (!missesClip(w, list))
        fragmentRunCommands(w, prDrawListCommands(list), prDrawListCommandCount(list));
    PrIRect drawn{};
    if (w.tracks.last()) {
        drawn = w.drawn.last();
        w.drawn.last() = prIRectUnion(drawnBefore, drawn);
    }
    // The walk may have kept records of the lists embedded within this one, in other entries, but the table does not
    // move. A list's records are kept the second time that it is walked in the same state, so that a list whose state
    // changes from frame to frame costs no copies.
    bool again = entry->id == id && !entry->kept && !entry->never && sameKey(entry->key, key);
    if (entry->id != id) {
        entry->id = id;
        entry->never = false;
    }
    entry->key = key;
    entry->kept = false;
    w.list = outer;
    // A list that drew a per-use glyph is not kept. The next build walks it again, and keeps it once its glyphs are
    // final.
    if (!again || w.perUseGlyphs != perUseBefore)
        return;
    entry->drawn = drawn;
    entry->whole = liesInside(w, list, key.transform);
    entry->clears = prDrawAtlasInfo(f->atlas).clears;
    entry->kept = keepPrepared(w, *entry, before, countsOf(w));
    entry->never = !entry->kept;
}

} // namespace pr_impl
