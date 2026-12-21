// The atlas. Pages fill with shelves, rows of entries of about the same height (PrRectPackShelves_Fitted). Glyphs and
// paths are keyed apart, so that the lookup of a glyph, the common case, hashes and compares a key of eight bytes: its
// strike, which the run's glyphs share and which is looked up once for them, its id and its phase. Emptying a page
// forgets the entries that it lists and leaves its texels: an entry's rasterization writes every texel of its box, and
// nothing reads texels outside an entry. Entries that cover nothing lie on no page, and are forgotten with any page.

#include "draw/src/draw_atlas.h"

#include "pr/alloc.h"
#include "pr/draw_glyph.h"
#include "pr/draw_lower.h"
#include "pr/float.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/integer.h"
#include "pr/mem.h"
#include "pr/path_polyline.h"
#include "pr/path_rasterizer.h"
#include "pr/path_stroke.h"
#include "pr/raw_array.h"
#include "pr/rect_pack.h"

#include "draw/src/draw_bounds.h"
#include "draw/src/draw_lower.h"

namespace pr_impl {

namespace {

// The largest side, in target pixels, of a path's coverage drawn from the atlas.
constexpr float kMaxPathExtent = 128;

// The most entries that cover nothing that the atlas keeps, past which it forgets them all.
constexpr uint32_t kMaxBlankEntries = 4096;

constexpr uint32_t kNoPage = 0xffffffffu;

// The entries of a page, or of no page, by their slots in each table.
struct Held {
    RawArray<uint32_t> glyphs;
    RawArray<uint32_t> paths;
};

struct Page {
    uint8_t* texels;
    PrRectPack* pack;
    Held held;
    uint64_t found;             // the generation of the last plan that found an entry on the page or kept it
    uint64_t emptied;           // the atlas's count of emptied pages just after this page was last emptied
    PrIRect changed;            // texels rasterized since the last plan ended
    uint32_t id;
};

// A stroke's identity: what decides its outline (drawStrokeLower) besides what it strokes and the transform.
PR_NO_PADDING_BEGIN
struct StrokeKey {
    uint64_t pattern;           // the hash of the stroke's dashes and width profile
    float width;
    float miterLimit;
    float dashOffset;
    PrVec2 zeroLengthDirection;
    uint32_t dashCount;
    uint32_t profileCount;
    PrPathJoin join;
    PrPathCap startCap;
    PrPathCap endCap;
    PrPathCap dashCap;
    PrDrawStrokeAlign align;
    uint8_t _pad[7];
};
PR_NO_PADDING_END

// A strike's identity: what decides the coverage of its glyphs besides their ids and phases. A fill's coverage is its
// glyphs' outlines mapped to target pixels by `linear`, hinted at `pixelsPerEm`. A stroke's is the stroke of their
// outlines in the run's space, which the stroke is in, mapped to target pixels, and depends on the stroke, the
// transform from ems to the run's space, and the transform from the run's space to target pixels, each less its
// translation, which are zero for a fill.
PR_NO_PADDING_BEGIN
struct StrikeKey {
    uint64_t font;              // prFontId
    StrokeKey stroke;
    float linear[4];
    float fromEms[4];
    float toTarget[4];
    float pixelsPerEm;
    uint32_t stroked;
};
PR_NO_PADDING_END

// A strike, and the number of entries of its glyphs that the atlas holds. A strike that holds none is dropped at the
// next plan, and its id taken by a later strike.
struct Strike {
    StrikeKey key;
    uint32_t entries;
    bool live;
};

// Returns a glyph's key: its strike, its id and its phase.
uint64_t glyphKey(uint32_t strike, uint16_t glyph, DrawPhase phase) {
    return uint64_t(strike) | uint64_t(glyph) << 32 | uint64_t(phase.x) << 48 | uint64_t(phase.y) << 52;
}

uint32_t strikeOfKey(uint64_t key) {
    return uint32_t(key);
}

// The identity of a stroked outline: what it strokes, a glyph or a path, the linear part of the transform from the
// space that the stroke is in to target pixels, a glyph's from its ems, and the stroke.
PR_NO_PADDING_BEGIN
struct OutlineKey {
    uint64_t source;            // a glyph's prFontId, or prPathId
    StrokeKey stroke;
    float linear[4];
    float glyphLinear[4];       // zero for a path
    uint16_t glyph;
    bool path;
    uint8_t _pad[5];
};
PR_NO_PADDING_END

// A stroked outline, in target pixels from its origin, and the plan that last asked for it.
struct Outline {
    OutlineKey key;
    PrPathPolyline polyline;
    uint64_t used;
};

// The plans after which an outline that no plan asked for is dropped, at the sweep that each of that many plans begins
// with, so that a plan does not look at every outline.
constexpr uint64_t kIdleOutlinePlans = 16;

// A path's identity. The stroke's fields are zero for a fill, and the rule is nonzero for a stroke.
PR_NO_PADDING_BEGIN
struct PathKey {
    uint64_t path;              // prPathId
    StrokeKey stroke;
    float scaleX;
    float scaleY;
    PrPathFillRule rule;
    uint8_t phaseX;
    uint8_t phaseY;
    bool stroked;
    uint8_t _pad[4];
};
PR_NO_PADDING_END

// An entry: its key, and where its texels lie, with `origin` relative to the pixel that holds the drawn origin. A slot
// that no entry holds is free.
template <typename Key>
struct Entry {
    Key key;
    PrDrawPlanAtlasEntry placed;
    bool live;
};

// The entries of one kind of key, in slots that stay where they are while the entry lives, and their index.
template <typename Key>
struct Table {
    RawArray<Entry<Key>> entries;
    RawArray<uint32_t> free;
    HashIndex index;
};

uint32_t hashOf(uint64_t key) {
    return KeyIndex::hashOf(key);
}

template <typename Key>
uint32_t hashOf(const Key& key) {
    return uint32_t(prHashBytes(&key, sizeof(key), 0));
}

bool equal(uint64_t a, uint64_t b) {
    return a == b;
}

template <typename Key>
bool equal(const Key& a, const Key& b) {
    return prMemEquals(&a, &b, sizeof(Key));
}

struct Atlas {
    DrawAtlasOptions options;
    uint64_t generation;        // advanced by drawAtlasBegin
    uint64_t keep;              // pages that drawAtlasBegin keeps for other plans
    uint64_t rasterizations;
    uint64_t emptied;
    uint32_t nextId;
    RawArray<Page> pages;
    Held blank;                 // the entries that cover nothing
    Table<uint64_t> glyphs;
    Table<PathKey> paths;
    RawArray<Strike> strikes;
    RawArray<uint32_t> freeStrikes;
    HashIndex strikeIndex;
    RawArray<Outline> outlines;
    HashIndex outlineIndex;     // `outlines`, by the hash of their keys
    PrPathRasterizer* rasterizer;
    PrPath* shape;
    PrPathPolyline outline;     // an entry's coverage in target pixels, from the pixel of its origin
};

uint32_t addPage(Atlas* a) {
    uint32_t size = a->options.size;
    Page page{};
    page.texels = static_cast<uint8_t*>(prMemoryAllocZeroed(size_t(size) * size));
    PrRectPackDesc desc = prRectPackDescDefault(PrUVec2{size, size});
    page.pack = prRectPackCreate(&desc);
    page.id = a->nextId++;
    a->pages.push(page);
    return a->pages.count - 1;
}

// Forgets the entries of `table` in the slots of `held`, which it empties.
template <typename Key, typename Forgot>
void forget(Table<Key>& table, RawArray<uint32_t>& held, Forgot forgot) {
    for (uint32_t slot : held) {
        Entry<Key>& e = table.entries.data[slot];
        table.index.erase(hashOf(e.key), slot);
        forgot(e.key);
        e.live = false;
        table.free.push(slot);
    }
    held.clear();
}

// Forgets the entries that `held` lists.
void forgetHeld(Atlas* a, Held& held) {
    forget(a->glyphs, held.glyphs, [&](uint64_t key) { --a->strikes.data[strikeOfKey(key)].entries; });
    forget(a->paths, held.paths, [](const PathKey&) {});
}

// Empties the page and forgets its entries, and the entries that cover nothing.
void emptyPage(Atlas* a, uint32_t index) {
    Page& page = a->pages.data[index];
    prRectPackClear(page.pack);
    page.emptied = ++a->emptied;
    forgetHeld(a, page.held);
    forgetHeld(a, a->blank);
}

// Returns true if the page holds an entry that this plan, or another plan that the caller keeps, reads.
bool isRead(const Atlas* a, uint32_t index) {
    return a->pages.data[index].found == a->generation || (a->keep >> index & 1) != 0;
}

// Places a box of `extent` on a page, adding or emptying a page if no page has room. Returns false if the box is larger
// than a page, or if every page is read.
bool place(Atlas* a, PrUVec2 extent, uint32_t* page, PrIRect* box) {
    if (extent.x > a->options.size || extent.y > a->options.size)
        return false;
    for (uint32_t i = 0; i < a->pages.count; ++i) {
        if (prRectPackPlace(a->pages.data[i].pack, extent, box)) {
            *page = i;
            return true;
        }
    }
    uint32_t reclaimed = kNoPage;
    if (a->pages.count < a->options.maxPages) {
        reclaimed = addPage(a);
    } else {
        for (uint32_t i = 0; i < a->pages.count; ++i) {
            if (!isRead(a, i)) {
                emptyPage(a, i);
                reclaimed = i;
                break;
            }
        }
    }
    if (reclaimed == kNoPage || !prRectPackPlace(a->pages.data[reclaimed].pack, extent, box))
        return false;
    *page = reclaimed;
    return true;
}

// Returns the entry for the key, and marks its page as found. Returns null if the table has none.
template <typename Key>
const PrDrawPlanAtlasEntry* PR_NULLABLE lookUp(Atlas* a, Table<Key>& table, const Key& key, uint32_t hash) {
    uint32_t found = table.index.find(hash, [&](uint32_t i) { return equal(table.entries.data[i].key, key); });
    if (found == kHashMissing)
        return nullptr;
    const PrDrawPlanAtlasEntry& e = table.entries.data[found].placed;
    if (e.extent.x != 0)
        a->pages.data[e.page].found = a->generation;
    return &e;
}

// Adds the key's entry, rasterizing `a->outline` by `rule` on a page, and lists it in what holds it, which `held`
// returns for a page, or for none. Returns null if no page has room.
template <typename Key, typename HeldBy>
const PrDrawPlanAtlasEntry* PR_NULLABLE add(Atlas* a, Table<Key>& table, const Key& key, uint32_t hash,
        PrPathFillRule rule, HeldBy heldBy) {
    PrDrawPlanAtlasEntry e{};
    uint32_t page = kNoPage;
    if (a->outline.pointCount != 0) {
        PrRect bounds = prPathPolylineBounds(&a->outline);
        int32_t left = int32_t(prF32Floor(bounds.left));
        int32_t top = int32_t(prF32Floor(bounds.top));
        int32_t right = int32_t(prF32Ceil(bounds.right));
        int32_t bottom = int32_t(prF32Ceil(bounds.bottom));
        if (right > left && bottom > top) {
            PrUVec2 extent{uint32_t(right - left), uint32_t(bottom - top)};
            PrIRect box{};
            if (!place(a, extent, &page, &box))
                return nullptr;
            Page& p = a->pages.data[page];
            uint32_t size = a->options.size;
            PrPixels mask{p.texels + size_t(box.top) * size + uint32_t(box.left), size, extent};
            prPathRasterizerFill(a->rasterizer, &a->outline, rule, PrPathCoverage_Area, PrIVec2{left, top}, mask);
            ++a->rasterizations;
            p.changed = prIRectUnion(p.changed, box);
            p.found = a->generation;
            e = PrDrawPlanAtlasEntry{
                .texel = {uint32_t(box.left), uint32_t(box.top)},
                .extent = extent,
                .origin = {left, top},
                .page = page,
            };
        }
    }
    Held& held = page != kNoPage ? a->pages.data[page].held : a->blank;
    RawArray<uint32_t>& list = heldBy(held);
    if (page == kNoPage && list.count >= kMaxBlankEntries)
        forgetHeld(a, a->blank);
    uint32_t slot = 0;
    if (table.free.count != 0) {
        slot = table.free.last();
        table.free.pop();
    } else {
        slot = table.entries.count;
        table.entries.push(Entry<Key>{});
    }
    table.entries.data[slot] = Entry<Key>{key, e, true};
    table.index.insert(hash, slot);
    list.push(slot);
    return &table.entries.data[slot].placed;
}

// Returns the entry drawn with its origin in `pixel`.
PrDrawPlanAtlasEntry drawnAt(const PrDrawPlanAtlasEntry& e, PrIVec2 pixel) {
    PrDrawPlanAtlasEntry out = e;
    out.origin = PrIVec2{e.origin.x + pixel.x, e.origin.y + pixel.y};
    return out;
}

// Returns a stroke's identity.
StrokeKey strokeKeyOf(const PrDrawStroke& stroke) {
    const PrPathStroke& shape = stroke.shape;
    uint64_t pattern = 0;
    if (shape.dashCount != 0)
        pattern = prHashBytes(shape.dashes, sizeof(float) * shape.dashCount, pattern + 1);
    if (shape.profileCount != 0)
        pattern = prHashBytes(shape.profile, sizeof(PrPathWidthPoint) * shape.profileCount, pattern + 2);
    return StrokeKey{
        .pattern = pattern,
        .width = shape.width,
        .miterLimit = shape.miterLimit,
        .dashOffset = shape.dashCount != 0 ? shape.dashOffset : 0,
        .zeroLengthDirection = shape.zeroLengthDirection,
        .dashCount = shape.dashCount,
        .profileCount = shape.profileCount,
        .join = shape.join,
        .startCap = shape.startCap,
        .endCap = shape.endCap,
        .dashCap = shape.dashCap,
        .align = stroke.align,
    };
}

// Returns the id of the strike, filled or stroked by `stroke`, adding it the first time a plan asks for it.
uint32_t strikeOf(Atlas* a, const DrawGlyphStrike& strike, const PrDrawStroke* PR_NULLABLE stroke) {
    StrikeKey key{
        .font = prFontId(strike.font),
        .linear = {strike.linear.a, strike.linear.b, strike.linear.c, strike.linear.d},
        .pixelsPerEm = strike.pixelsPerEm,
    };
    if (stroke != nullptr) {
        key.stroke = strokeKeyOf(*stroke);
        const PrAffine2& f = strike.fromEms;
        const PrAffine2& t = strike.toTarget;
        float fromEms[4] = {f.a, f.b, f.c, f.d};
        float toTarget[4] = {t.a, t.b, t.c, t.d};
        prMemCopy(key.fromEms, fromEms, sizeof(fromEms));
        prMemCopy(key.toTarget, toTarget, sizeof(toTarget));
        key.stroked = 1;
    }
    uint32_t hash = hashOf(key);
    uint32_t found = a->strikeIndex.find(hash, [&](uint32_t i) { return equal(a->strikes.data[i].key, key); });
    if (found != kHashMissing)
        return found;
    if (a->freeStrikes.count != 0) {
        found = a->freeStrikes.last();
        a->freeStrikes.pop();
    } else {
        found = a->strikes.count;
        a->strikes.push(Strike{});
    }
    a->strikes.data[found] = Strike{.key = key, .live = true};
    a->strikeIndex.insert(hash, found);
    return found;
}

// Writes the outline of `glyph` of the strike at `phase`, filled or stroked by `stroke` in the run's space
// (drawStrokeLower), to `atlas->outline`, in target pixels from the pixel of its drawn origin.
void outlineGlyph(Atlas* atlas, const DrawGlyphStrike& strike, uint16_t glyph, DrawPhase phase,
        const PrDrawStroke* PR_NULLABLE stroke) {
    PrVec2 offset = drawPhaseOffset(phase);
    PrAffine2 place = strike.toTarget;
    place.e = offset.x;
    place.f = offset.y;
    prPathClear(atlas->shape);
    prPathPolylineClear(&atlas->outline);
    if (!prFontGlyphOutline(strike.font, glyph, strike.pixelsPerEm, strike.fromEms, atlas->shape))
        return;
    if (stroke != nullptr)
        drawStrokeLower(atlas->shape, stroke, place, atlas->options.tolerance, &atlas->outline);
    else
        prPathFlatten(atlas->shape, place, atlas->options.tolerance, PrPathFlattening_Balanced, &atlas->outline);
}

// Returns the outline of `key`, which the caller writes if it is `added` the first time a plan asks for it.
PrPathPolyline* strokedOutline(Atlas* atlas, const OutlineKey& key, bool* added) {
    uint32_t hash = hashOf(key);
    RawArray<Outline>& outlines = atlas->outlines;
    uint32_t found = atlas->outlineIndex.find(hash, [&](uint32_t i) {
        return prMemEquals(&outlines.data[i].key, &key, sizeof(key));
    });
    *added = found == kHashMissing;
    if (*added) {
        found = outlines.count;
        atlas->outlineIndex.insert(hash, found);
        outlines.push(Outline{.key = key});
    }
    Outline& o = outlines.data[found];
    o.used = atlas->generation;
    return &o.polyline;
}

// Returns the transform's linear part.
PrAffine2 linearOf(PrAffine2 transform) {
    transform.e = 0;
    transform.f = 0;
    return transform;
}

} // namespace

struct DrawAtlas : Atlas {};

DrawAtlas* drawAtlasCreate(const DrawAtlasOptions& options) {
    PR_ASSERT(options.maxPages <= kDrawAtlasMaxPages);
    DrawAtlas* a = allocZeroed<DrawAtlas>();
    a->options = options;
    a->rasterizer = prPathRasterizerCreate();
    a->shape = prPathCreate();
    return a;
}

void drawAtlasDestroy(DrawAtlas* PR_NULLABLE atlas) {
    DrawAtlas* a = atlas;
    if (a == nullptr)
        return;
    for (Page& page : a->pages) {
        prMemoryFree(page.texels);
        prRectPackDestroy(page.pack);
        page.held.glyphs.reset();
        page.held.paths.reset();
    }
    a->pages.reset();
    a->blank.glyphs.reset();
    a->blank.paths.reset();
    a->glyphs.entries.reset();
    a->glyphs.free.reset();
    a->glyphs.index.reset();
    a->paths.entries.reset();
    a->paths.free.reset();
    a->paths.index.reset();
    a->strikes.reset();
    a->freeStrikes.reset();
    a->strikeIndex.reset();
    for (Outline& o : a->outlines)
        prPathPolylineReset(&o.polyline);
    a->outlines.reset();
    a->outlineIndex.reset();
    prPathRasterizerDestroy(a->rasterizer);
    prPathDestroy(a->shape);
    prPathPolylineReset(&a->outline);
    prMemoryFree(a);
}

void drawAtlasBegin(DrawAtlas* atlas, uint64_t keep) {
    ++atlas->generation;
    atlas->keep = keep;
    // Strikes whose glyphs the atlas no longer holds are dropped, and their ids freed.
    for (uint32_t i = 0; i < atlas->strikes.count; ++i) {
        Strike& s = atlas->strikes.data[i];
        if (s.live && s.entries == 0) {
            atlas->strikeIndex.erase(hashOf(s.key), i);
            s.live = false;
            atlas->freeStrikes.push(i);
        }
    }
    if (atlas->generation % kIdleOutlinePlans != 0)
        return;
    RawArray<Outline>& outlines = atlas->outlines;
    uint32_t kept = 0;
    for (Outline& o : outlines) {
        if (o.used + kIdleOutlinePlans < atlas->generation)
            prPathPolylineReset(&o.polyline);
        else
            outlines.data[kept++] = o;
    }
    if (kept == outlines.count)
        return;
    outlines.count = kept;
    atlas->outlineIndex.clear();
    for (uint32_t i = 0; i < kept; ++i)
        atlas->outlineIndex.insert(hashOf(outlines.data[i].key), i);
}

uint64_t drawAtlasStamp(const DrawAtlas* atlas) {
    return atlas->emptied;
}

bool drawAtlasKeep(DrawAtlas* atlas, uint64_t pages, uint64_t stamp) {
    for (uint64_t rest = pages; rest != 0; rest &= rest - 1) {
        uint32_t page = prU64LowestBit(rest);
        if (page >= atlas->pages.count || atlas->pages.data[page].emptied > stamp)
            return false;
    }
    for (uint64_t rest = pages; rest != 0; rest &= rest - 1)
        atlas->pages.data[prU64LowestBit(rest)].found = atlas->generation;
    return true;
}

uint32_t drawAtlasGlyphs(DrawAtlas* atlas, const PrFontGlyphRun* run, uint32_t first, uint32_t count,
        const DrawGlyphStrike& strike, PrAffine2 toTarget, const PrDrawStroke* PR_NULLABLE stroke,
        PrDrawPlanAtlasEntry* out, uint32_t* written) {
    *written = 0;
    // A stroked glyph's coverage is its em grown by the stroke's reach on each side.
    const PrAffine2& g = strike.linear;
    float grown = stroke != nullptr ? 2 * drawStrokeReach(stroke) * prAffine2MaxScale(strike.toTarget) : 0;
    if (!strike.phased || !(prF32Max(g.a, g.d) + grown <= kDrawGlyphMaxPhasedEm))
        return 0;
    uint32_t id = strikeOf(atlas, strike, stroke);
    uint32_t entries = 0;
    uint32_t index = first;
    for (; index < first + count; ++index) {
        DrawPhase phase{};
        if (!drawPhaseOf(drawGlyphOrigin(run, index, toTarget), strike.wholeX, strike.wholeY, &phase))
            break;
        uint16_t glyph = run->glyphs[index].id;
        uint64_t key = glyphKey(id, glyph, phase);
        uint32_t hash = hashOf(key);
        const PrDrawPlanAtlasEntry* e = lookUp(atlas, atlas->glyphs, key, hash);
        if (e == nullptr) {
            outlineGlyph(atlas, strike, glyph, phase, stroke);
            e = add(atlas, atlas->glyphs, key, hash, PrPathFillRule_NonZero,
                [](Held& held) -> RawArray<uint32_t>& { return held.glyphs; });
            if (e == nullptr)
                break;
            ++atlas->strikes.data[id].entries;
        }
        if (e->extent.x != 0)
            out[entries++] = drawnAt(*e, phase.pixel);
    }
    *written = entries;
    return index - first;
}

bool drawAtlasPath(DrawAtlas* atlas, const PrPath* path, PrPathFillRule rule, const PrDrawStroke* PR_NULLABLE stroke,
        PrAffine2 toTarget, PrDrawPlanAtlasEntry* out) {
    if (toTarget.b != 0 || toTarget.c != 0 || !(toTarget.a > 0) || !(toTarget.d > 0))
        return false;
    if (stroke != nullptr && !(stroke->shape.width > 0))
        return false;
    // The size of the coverage is judged before stroking, from the path's bounds and the stroke's reach.
    PrRect bounds = prPathBounds(path);
    if (prRectIsEmpty(bounds) && stroke == nullptr)
        return false;
    float reach = 0;
    if (stroke != nullptr)
        reach = drawStrokeReach(stroke) * prF32Max(toTarget.a, toTarget.d);
    float width = (bounds.right - bounds.left) * toTarget.a + 2 * reach;
    float height = (bounds.bottom - bounds.top) * toTarget.d + 2 * reach;
    if (!(width <= kMaxPathExtent) || !(height <= kMaxPathExtent))
        return false;
    DrawPhase phase{};
    if (!drawPhaseOf(PrVec2{toTarget.e, toTarget.f}, false, false, &phase))
        return false;
    PathKey key{};
    key.path = prPathId(path);
    key.scaleX = toTarget.a;
    key.scaleY = toTarget.d;
    key.phaseX = phase.x;
    key.phaseY = phase.y;
    if (stroke != nullptr) {
        key.stroked = true;
        key.stroke = strokeKeyOf(*stroke);
    } else {
        key.rule = rule;
    }
    uint32_t hash = hashOf(key);
    const PrDrawPlanAtlasEntry* e = lookUp(atlas, atlas->paths, key, hash);
    if (e == nullptr) {
        // The transform's scale, with the origin at the phase.
        PrVec2 offset = drawPhaseOffset(phase);
        PrAffine2 place = toTarget;
        place.e = offset.x;
        place.f = offset.y;
        float tolerance = atlas->options.tolerance;
        prPathPolylineClear(&atlas->outline);
        if (stroke == nullptr) {
            prPathFlatten(path, place, tolerance, PrPathFlattening_Balanced, &atlas->outline);
        } else {
            drawStrokeLower(path, stroke, place, tolerance, &atlas->outline);
            rule = PrPathFillRule_NonZero;
        }
        e = add(atlas, atlas->paths, key, hash, rule, [](Held& held) -> RawArray<uint32_t>& { return held.paths; });
        if (e == nullptr)
            return false;
    }
    *out = drawnAt(*e, phase.pixel);
    return true;
}

const PrPathPolyline* drawAtlasGlyphStroke(DrawAtlas* atlas, const DrawGlyphStrike& strike, uint16_t glyph,
        const PrDrawStroke* stroke) {
    const PrAffine2& f = strike.fromEms;
    const PrAffine2& t = strike.toTarget;
    OutlineKey key{
        .source = prFontId(strike.font),
        .stroke = strokeKeyOf(*stroke),
        .linear = {t.a, t.b, t.c, t.d},
        .glyphLinear = {f.a, f.b, f.c, f.d},
        .glyph = glyph,
    };
    bool added = false;
    PrPathPolyline* out = strokedOutline(atlas, key, &added);
    if (!added)
        return out;
    // The glyph stroked at its own origin.
    prPathClear(atlas->shape);
    if (prFontGlyphOutline(strike.font, glyph, strike.pixelsPerEm, strike.fromEms, atlas->shape))
        drawStrokeLower(atlas->shape, stroke, strike.toTarget, atlas->options.tolerance, out);
    return out;
}

const PrPathPolyline* drawAtlasPathStroke(DrawAtlas* atlas, const PrPath* path, PrAffine2 toTarget, const PrDrawStroke* stroke) {
    OutlineKey key{
        .source = prPathId(path),
        .stroke = strokeKeyOf(*stroke),
        .linear = {toTarget.a, toTarget.b, toTarget.c, toTarget.d},
        .path = true,
    };
    bool added = false;
    PrPathPolyline* out = strokedOutline(atlas, key, &added);
    if (added)
        drawStrokeLower(path, stroke, linearOf(toTarget), atlas->options.tolerance, out);
    return out;
}

uint64_t drawAtlasEnd(DrawAtlas* atlas, PrDrawPlanPage* out) {
    uint64_t read = 0;
    uint32_t size = atlas->options.size;
    for (uint32_t i = 0; i < atlas->pages.count; ++i) {
        Page& page = atlas->pages.data[i];
        if (page.found == atlas->generation)
            read |= uint64_t(1) << i;
        out[i] = PrDrawPlanPage{PrPixelView{page.texels, size, {size, size}}, page.changed, page.id};
        page.changed = PrIRect{};
    }
    return read;
}

DrawAtlasInfo drawAtlasInfo(const DrawAtlas* atlas) {
    return DrawAtlasInfo{
        atlas->glyphs.index.count + atlas->paths.index.count,
        atlas->pages.count,
        atlas->rasterizations, atlas->emptied,
    };
}

} // namespace pr_impl
