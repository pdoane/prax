#include "draw/src/draw_stream.h"

#include "pr/align.h"
#include "pr/float.h"
#include "pr/mem.h"
#include "pr/min_max.h"
#include "pr/sort.h"
#include "pr/span.h"
#include "pr/texture.h"

#include "draw/src/draw_ramps.h"
#include "draw/src/draw_slabs.h"

namespace pr_impl {

namespace {

// Adds `item` to the end of a pass's chain, whose items' next `next` returns.
template <typename Next>
void chainAdd(DrawStreamChain& c, uint32_t item, Next next) {
    if (c.last != ~0u)
        next(c.last) = item;
    else
        c.first = item;
    c.last = item;
}

// Returns the bytes of a cover's and of a paint's record (prDrawStreamCoverBytes, prDrawStreamPaintBytes).
uint32_t coverBytes(PrDrawStreamCoverRef cover) {
    switch (cover.kind & kPrDrawStreamCoverKind) {
        case PrDrawStreamCover_Rounded: return sizeof(PrDrawStreamShapeFrame) + sizeof(PrDrawStreamRounded);
        case PrDrawStreamCover_Ring: return sizeof(PrDrawStreamShapeFrame) + 2 * sizeof(PrDrawStreamRounded);
        case PrDrawStreamCover_Shadow:
            if ((cover.kind & kPrDrawStreamCoverBox) != 0)
                return sizeof(PrDrawStreamShapeFrame) + sizeof(PrDrawStreamBoxShadow);
            return sizeof(PrDrawStreamShapeFrame) + sizeof(PrDrawStreamRoundedShadow);
        case PrDrawStreamCover_Wedge: return sizeof(PrDrawStreamShapeFrame) + sizeof(PrDrawStreamWedge);
        default: return 0;
    }
}

uint32_t paintBytes(PrDrawStreamPaintForm paint) {
    switch (paint) {
        case PrDrawStreamPaintForm_Image: return sizeof(PrDrawStreamSampleRecord);
        case PrDrawStreamPaintForm_View: return sizeof(PrDrawStreamViewRecord);
        case PrDrawStreamPaintForm_Ramp: return sizeof(PrDrawStreamRampRecord);
        default: return 0;
    }
}

// Notes that the pass reads the records of quad `q`, of `coverCount` covers: its span of the records, and its paint's
// record where that names an image or a ramp, once for quads that share it in turn.
void noteRecords(DrawStream& s, const PrDrawStreamInstanceQuad& q, uint32_t coverCount) {
    DrawStreamPass& p = s.passes.data[s.pass];
    for (uint32_t k = 0; k < coverCount; ++k) {
        const PrDrawStreamCoverRef& c = q.covers[k];
        const uint32_t bytes = coverBytes(c);
        if (bytes == 0)
            continue;
        p.recordLo = c.source < p.recordLo ? c.source : p.recordLo;
        p.recordHi = c.source + bytes > p.recordHi ? c.source + bytes : p.recordHi;
    }
    const uint32_t bytes = paintBytes(q.paint);
    if (bytes == 0)
        return;
    p.recordLo = q.paintAt < p.recordLo ? q.paintAt : p.recordLo;
    p.recordHi = q.paintAt + bytes > p.recordHi ? q.paintAt + bytes : p.recordHi;
    if (q.paintAt == p.lastPatch || q.paint == PrDrawStreamPaintForm_View)
        return;
    p.lastPatch = q.paintAt;
    const bool ramp = q.paint == PrDrawStreamPaintForm_Ramp;
    uint32_t item = 0;
    const uint32_t field = ramp ? uint32_t(offsetof(PrDrawStreamRampRecord, ramp)) : kPrDrawStreamSampleTexture;
    prMemCopy(&item, s.shapes.data + q.paintAt + field, sizeof(item));
    if (!ramp && (item & kPrDrawStreamImageView) != 0)
        return;
    s.patches.push(DrawStreamPatch{.at = q.paintAt, .item = item, .next = ~0u, .ramp = ramp});
    chainAdd(p.patches, s.patches.count - 1, [&](uint32_t i) -> uint32_t& { return s.patches.data[i].next; });
}

// The pixels that an instance's box may add to the union of the boxes before it in its run
// (DrawStreamRunState::pending).
constexpr int64_t kPendingSlack = 256;

// The pixels that instances' boxes may add to the union of a group's, beside their own (group).
constexpr int64_t kGroupSlack = 256;

// The fewest pixels of an opaque instance that draws without blending. A small one saves little, and would part the
// runs of the instances that it overlaps, such as a terminal's cells and their glyphs, into draws of their own.
constexpr uint64_t kOpaqueMinPixels = 16384;

// The program that draws an instance: Read for one that reads the destination; and otherwise the program that computes
// what it needs alone, Solid for a color over whole pixels, Glyph for a color times one texel of coverage, and Image
// for a texture's sample or a view's texel, with no cover; and Generic for any other.
PrDrawStreamProgram programOf(const DrawStreamInstance& n) {
    if (n.mode == PrDrawStreamMode_Read)
        return PrDrawStreamProgram_Read;
    const uint32_t first = n.q.covers[0].kind & kPrDrawStreamCoverKind;
    if (n.q.paint == PrDrawStreamPaintForm_Color && n.coverCount == 0)
        return PrDrawStreamProgram_Solid;
    if (n.q.paint == PrDrawStreamPaintForm_Color && n.coverCount == 1 &&
            (first == PrDrawStreamCover_Cell || first == PrDrawStreamCover_Page) &&
            (n.q.covers[0].kind & kPrDrawStreamCoverAliased) == 0)
        return PrDrawStreamProgram_Glyph;
    if ((n.q.paint == PrDrawStreamPaintForm_Image || n.q.paint == PrDrawStreamPaintForm_View) && n.coverCount == 0)
        return PrDrawStreamProgram_Image;
    return PrDrawStreamProgram_Generic;
}

// The variant of the Generic and Read programs that draws an instance: the form of its paint, a Ramp's gradient, and
// the kind of each of its covers.
uint32_t variantOf(const DrawStreamInstance& n) {
    uint32_t variant = (n.q.paint + 1) << kPrDrawStreamVariantPaintShift;
    if (n.q.paint == PrDrawStreamPaintForm_Ramp)
        variant |= (n.gradient + 1) << kPrDrawStreamVariantGradientShift;
    for (uint32_t i = 0; i < kPrDrawStreamCovers; ++i) {
        const uint32_t kind = i < n.coverCount ? n.q.covers[i].kind : PrDrawStreamCover_None;
        const bool box = (kind & kPrDrawStreamCoverKind) == PrDrawStreamCover_Shadow && (kind & kPrDrawStreamCoverBox) != 0;
        const uint32_t field = box ? kPrDrawStreamVariantBoxShadow : (kind & kPrDrawStreamCoverKind) + 1;
        variant |= field << (kPrDrawStreamVariantCoverShift + i * kPrDrawStreamVariantCoverBits);
    }
    return variant;
}

// How well a run of `program` draws an instance of `own`, the lower the better, or kNoRank if it does not draw it: a
// run of its own program; or a Glyph run on a device of bindless, which draws a Solid instance by a white texel, so
// that the spans of a path's interior join the run of its edges' tiles.
constexpr uint32_t kNoRank = ~0u;

uint32_t rankOf(const DrawStream& s, PrDrawStreamProgram program, PrDrawStreamProgram own) {
    if (program == own)
        return 0;
    if (program == PrDrawStreamProgram_Glyph)
        return own == PrDrawStreamProgram_Solid && (s.flags & DrawStreamFlag_Slots) == 0 ? 1 : kNoRank;
    return kNoRank;
}

// Whether an instance may join a run: of its mode and variant, of a program that draws it; and on a device of slots,
// one draw binds the textures of both.
bool fits(const DrawStream& s, const DrawStreamRunState& run, const DrawStreamClass& c) {
    if (run.mode != c.mode || run.variant != c.variant || rankOf(s, run.program, c.program) == kNoRank)
        return false;
    PrDrawStreamKeys merged = run.keys;
    return (s.flags & DrawStreamFlag_Slots) == 0 || drawStreamMergeKeys(merged, c.keys);
}

// Remembers `run` as the one that instances of its class moved to last, in place of the run of its class that it
// remembered, or of the one that it remembered first.
void remember(DrawStream& s, DrawStreamPass& p, uint32_t run) {
    const DrawStreamRunState& r = s.runs.data[run];
    uint32_t at = 0;
    while (at < p.recentCount) {
        const DrawStreamRunState& other = s.runs.data[p.recent[at]];
        if (other.program == r.program && other.mode == r.mode && other.variant == r.variant)
            break;
        ++at;
    }
    if (at == kDrawStreamRecent) {
        prMemMove(p.recent, p.recent + 1, sizeof(uint32_t) * (kDrawStreamRecent - 1));
        at = kDrawStreamRecent - 1;
    } else if (at == p.recentCount) {
        ++p.recentCount;
    }
    p.recent[at] = run;
}

// Returns the run that instances of class `c` join over `box`: the newest open run of the best rank that nothing opened
// after it overlaps, nor itself where instances that read the destination lie apart, or one of their own. Notes the box
// in the run's area.
uint32_t runFor(DrawStream& s, const DrawStreamClass& c, PrIRect box) {
    const bool slots = (s.flags & DrawStreamFlag_Slots) != 0;
    const bool apart = c.mode == PrDrawStreamMode_Read && (s.flags & DrawStreamFlag_ReadsApart) != 0;
    DrawStreamPass& p = s.passes.data[s.pass];
    p.bounds = p.runCount == 0 ? box : prIRectUnion(p.bounds, box);
    auto join = [&](uint32_t at) {
        DrawStreamRunState& run = s.runs.data[at];
        if (slots)
            drawStreamMergeKeys(run.keys, c.keys);
        else if (c.keys.paint != 0)
            run.keys.paint = c.keys.paint;
        run.add(box);
        p.tail = at;
        return at;
    };
    auto opened = [&]() {
        s.runs.push(DrawStreamRunState{
            .mode = c.mode,
            .program = c.program,
            .variant = c.variant,
            .keys = c.keys,
            .pass = s.pass,
            .index = p.runCount++,
            .next = ~0u,
        });
        p.last = s.runs.count - 1;
        chainAdd(p.runs, p.last, [&](uint32_t i) -> uint32_t& { return s.runs.data[i].next; });
        return join(s.runs.count - 1);
    };
    // An instance that writes the destination keeps its place: it joins only the run that holds the instance before it,
    // and nothing moves past it.
    if (c.mode == PrDrawStreamMode_Write) {
        p.recentCount = 0;
        p.open = 0;
        if (p.last != ~0u && p.tail == p.last && fits(s, s.runs.data[p.last], c))
            return join(p.last);
        return opened();
    }
    if (apart && p.last != ~0u && p.tail == p.last && fits(s, s.runs.data[p.last], c) &&
            !prIRectOverlaps(s.runs.data[p.last].reach, box)) {
        return join(p.last);
    } else if (apart) {
        p.recentCount = 0;
        p.open = 0;
        return opened();
    }
    // Where the last instances of its class moved, it follows, unless what a run opened since reaches meets it. On a
    // device of slots, a run passed may take its textures where it did not take theirs; and an instance that adds
    // passes the runs that add, whether it meets them or not.
    const bool recents = !slots && c.mode != PrDrawStreamMode_Add;
    for (uint32_t i = 0; recents && i < p.recentCount; ++i) {
        const uint32_t at = p.recent[i];
        const DrawStreamRunState& run = s.runs.data[at];
        if (run.program != c.program || run.mode != c.mode || run.variant != c.variant)
            continue;
        bool passes = true;
        for (uint32_t j = p.open; passes && j-- > 0 && p.window[j] > at;)
            passes = !prIRectOverlaps(s.runs.data[p.window[j]].reach, box);
        if (passes && fits(s, run, c))
            return join(at);
        break;
    }
    // Without ordering, an instance joins only the newest run. Adding is order independent, even where an 8-bit target
    // clamps, so an instance that adds moves past every run that adds.
    uint32_t joined = ~0u;
    uint32_t best = kNoRank;
    for (uint32_t j = p.open; j-- > 0;) {
        const DrawStreamRunState& run = s.runs.data[p.window[j]];
        if (fits(s, run, c) && rankOf(s, run.program, c.program) < best) {
            best = rankOf(s, run.program, c.program);
            joined = p.window[j];
            if (best == 0)
                break;
        }
        const bool adds = c.mode == PrDrawStreamMode_Add && run.mode == PrDrawStreamMode_Add;
        if ((s.flags & DrawStreamFlag_Order) == 0 || (!adds && run.meets(box)))
            break;
    }
    if (joined != ~0u) {
        if (best == 0 && recents)
            remember(s, p, joined);
        return join(joined);
    }
    if (p.open == kDrawStreamWindow) {
        // The oldest run leaves the window, and instances move to it no more.
        const uint32_t leaving = p.window[0];
        prMemMove(p.window, p.window + 1, sizeof(uint32_t) * (kDrawStreamWindow - 1));
        --p.open;
        uint32_t kept = 0;
        for (uint32_t i = 0; i < p.recentCount; ++i) {
            if (p.recent[i] != leaving)
                p.recent[kept++] = p.recent[i];
        }
        p.recentCount = kept;
    }
    p.window[p.open++] = s.runs.count;
    const uint32_t made = opened();
    if (recents)
        remember(s, p, made);
    return made;
}

// Joins the gathered group to the run that its class joins over its box, and adds it to the stream's groups.
void close(DrawStream& s) {
    DrawStreamPass& p = s.passes.data[s.pass];
    DrawStreamGroup& g = p.gathered;
    if (g.count == 0)
        return;
    g.run = runFor(s, g.klass, g.box);
    DrawStreamRunState& r = s.runs.data[g.run];
    g.white = r.program != g.klass.program;
    r.count += g.count;
    r.pixels += g.pixels;
    p.count += g.count;
    g.next = ~0u;
    s.groups.push(g);
    chainAdd(p.groups, s.groups.count - 1, [&](uint32_t i) -> uint32_t& { return s.groups.data[i].next; });
    g.count = 0;
}

// Whether instances of two classes join the same runs.
bool sameClass(const DrawStreamClass& a, const DrawStreamClass& b) {
    return a.mode == b.mode && a.program == b.program && a.variant == b.variant &&
        prMemEquals(&a.keys, &b.keys, sizeof(a.keys));
}

// Keeps `box`, where instances of the pass that instances go into lie, if the pass is watched (drawStreamWatch).
void watched(DrawStream& s, PrIRect box) {
    DrawStreamPass& p = s.passes.data[s.pass];
    if (p.watch == ~0u || p.overflowed)
        return;
    if (s.watched.count - p.watch < kDrawStreamWatchMax)
        s.watched.push(box);
    else
        p.overflowed = true;
}

// Adds the last `count` of the stream's quads, instances of class `c` over `box`, the union of their boxes, covering
// `pixels` in all: to the gathered group, where they are of its class and their box adds few pixels to its, as the
// glyphs of a line do; and otherwise as a group of their own, once the gathered group joins its run. An instance that
// writes the destination is a group of its own, and where reads lie apart, one that reads it gathers with none that it
// overlaps.
void group(DrawStream& s, const DrawStreamClass& c, PrIRect box, uint32_t count, uint64_t pixels) {
    watched(s, box);
    DrawStreamGroup& g = s.passes.data[s.pass].gathered;
    const bool apart = c.mode == PrDrawStreamMode_Read && (s.flags & DrawStreamFlag_ReadsApart) != 0;
    if (g.count != 0 && c.mode != PrDrawStreamMode_Write && sameClass(g.klass, c) && !(apart && prIRectOverlaps(g.box, box)) &&
            drawGrowth(g.box, box) <= max(int64_t(prIRectArea(box)), kGroupSlack)) {
        g.box = prIRectUnion(g.box, box);
        g.count += count;
        g.pixels += pixels;
        return;
    }
    close(s);
    g = DrawStreamGroup{.klass = c, .box = box, .pixels = pixels, .first = s.quads.count - count, .count = count};
    if (c.mode == PrDrawStreamMode_Write)
        close(s);
}

// The class of an instance. The variant of an Image instance is whether the view that it reads holds one channel.
DrawStreamClass classOf(const DrawStreamInstance& n) {
    const PrDrawStreamProgram program = programOf(n);
    uint32_t variant = 0;
    if (program == PrDrawStreamProgram_Generic || program == PrDrawStreamProgram_Read)
        variant = variantOf(n);
    else if (program == PrDrawStreamProgram_Image && (n.keys.paint & (kPrDrawStreamKeySlot | kPrDrawStreamKeySingle)) ==
            (kPrDrawStreamKeySlot | kPrDrawStreamKeySingle))
        variant = kPrDrawStreamImageSingle;
    return DrawStreamClass{.mode = n.mode, .program = program, .variant = variant, .keys = n.keys};
}

// Adds an instance as a group of its own.
void append(DrawStream& s, const DrawStreamInstance& n) {
    s.quads.push(n.q);
    noteRecords(s, n.q, n.coverCount);
    const PrIRect box{n.q.lo.x, n.q.lo.y, n.q.hi.x, n.q.hi.y};
    group(s, classOf(n), box, 1, uint64_t(prIRectArea(box)));
}

// The most groups that an opaque instance looks back over for the instances that it hides, which bounds its cost, and
// the most of their instances that it looks at one by one.
constexpr uint32_t kOccludeGroups = 32;
constexpr uint32_t kOccludeQuads = 256;

// Leaves out the instances of the pass before an opaque instance over `hidden`, whose pixels it replaces whole, that
// lie within those pixels: each an empty quad, which draws nothing. It looks back over the gathered group and the
// groups before it, newest first, as far as kOccludeGroups groups, and no further than the quads of the fragments
// added, which later frames replay as they were added, so that one replayed without its occluder draws what it hides.
// What reads the destination before it reads no pixel that the instance leaves.
void occlude(DrawStream& s, PrIRect hidden) {
    DrawStreamPass& p = s.passes.data[s.pass];
    uint32_t quads = 0;
    auto hide = [&](const DrawStreamGroup& g) {
        if (g.first < s.sealed || !prIRectOverlaps(g.box, hidden))
            return;
        if (prIRectContains(hidden, g.box)) {
            for (uint32_t i = 0; i < g.count; ++i)
                s.quads.data[g.first + i].hi = s.quads.data[g.first + i].lo;
            ++s.occluded;
            return;
        }
        for (uint32_t i = 0; i < g.count && quads < kOccludeQuads; ++i, ++quads) {
            PrDrawStreamInstanceQuad& q = s.quads.data[g.first + i];
            if (prIRectContains(hidden, PrIRect{q.lo.x, q.lo.y, q.hi.x, q.hi.y}))
                q.hi = q.lo;
        }
    };
    if (p.gathered.count != 0)
        hide(p.gathered);
    uint32_t looked = 0;
    for (uint32_t i = s.groups.count; i-- > 0 && looked < kOccludeGroups;) {
        const DrawStreamGroup& g = s.groups.data[i];
        if (g.first < s.sealed)
            break;
        if (s.runs.data[g.run].pass != s.pass)
            continue;
        ++looked;
        hide(g);
    }
}

// Writes an Image paint's record, of the stream's image `index`, to the stream's records, and returns its offset.
uint32_t imageRecord(DrawStream& s, PrDrawStreamSampleRecord record, uint32_t index) {
    record.texture = index;
    const uint32_t at = drawStreamRecord(s, &record, sizeof(record));
    s.images.uses.push(DrawStreamImageUse{.at = at, .image = index});
    return at;
}

// Returns the record of the part of `e` at `row` and `column`, written as a draw first reaches it.
uint32_t edgeRecord(DrawStream& s, DrawStreamEdges& e, uint32_t row, uint32_t column) {
    uint32_t& at = e.at[row * 3 + column];
    if (at != ~0u)
        return at;
    PrDrawStreamSampleRecord record = e.record;
    if (column != 1) {
        record.uv[0] = e.u[column / 2];
        record.dx[0] = 0;
    }
    if (row != 1) {
        record.uv[1] = e.v[row / 2];
        record.dy[1] = 0;
    }
    at = imageRecord(s, record, e.image);
    return at;
}

// Returns an instance of the ink, blended, with no quad and no covers.
DrawStreamInstance inkInstance(const DrawStreamInk& ink) {
    return DrawStreamInstance{
        .q = PrDrawStreamInstanceQuad{
            .color = ink.color,
            .paint = ink.paint,
            .paintAt = ink.at,
            .cover = 1,
            .facts = ink.facts,
        },
        .mode = ink.mode,
        .keys = PrDrawStreamKeys{.paint = ink.texture, .sampler = ink.sampler},
        .gradient = ink.gradient,
    };
}

// Adds the covers of the clips in force to an instance, with the textures that they read.
void addClipCovers(DrawStreamInstance& n, const DrawStreamClip& clip) {
    for (uint32_t k = 0; k < clip.coverCount; ++k) {
        n.keys.covers[n.coverCount] = clip.keys[k];
        n.q.covers[n.coverCount++] = clip.covers[k];
    }
}

// What an image is, which two images that an executor holds alike share: its texture, and what its paints read of it.
PR_NO_PADDING_BEGIN
struct ImageKey {
    uint64_t texture;
    PrRect rect;
    float limit;
    uint32_t sampling;
    uint32_t orientation;
    uint32_t flags;
};
PR_NO_PADDING_END

ImageKey imageKey(const PrDrawStreamImage& image) {
    return ImageKey{
        .texture = uint64_t(reinterpret_cast<uintptr_t>(image.texture)),
        .rect = image.rect,
        .limit = image.limit,
        .sampling = image.sampling,
        .orientation = image.orientation,
        .flags = image.flags,
    };
}

// Returns the image among the images that is `image`, added with a reference to its texture if they do not hold it.
uint32_t addImage(DrawStreamImages& r, const PrDrawStreamImage& image) {
    const ImageKey key = imageKey(image);
    const uint32_t hash = uint32_t(prHashBytes(&key, sizeof(key), 0x1a6e));
    const uint32_t found = r.index.find(hash, [&](uint32_t i) {
        const ImageKey other = imageKey(r.images.data[i]);
        return prMemEquals(&other, &key, sizeof(key));
    });
    if (found != kHashMissing)
        return found;
    prTextureRetain(image.texture);
    r.index.insert(hash, r.images.count);
    r.images.push(image);
    return r.images.count - 1;
}

// Returns the ramp of `table` among the ramps, added with its pieces and colors if they do not hold it.
uint32_t addRamp(DrawStreamRamps& r, const PrDrawRampTable* table, const PrDrawRampPiece* pieces, uint32_t pieceCount,
        const PrColor* colors, uint32_t colorCount) {
    const uint64_t key = uint64_t(uintptr_t(table));
    const uint32_t found = r.index.find(key, [&](uint32_t i) { return uint64_t(uintptr_t(r.ramps.data[i].table)); });
    if (found != kHashMissing)
        return found;
    const uint32_t at = r.ramps.count;
    r.ramps.push(DrawStreamRamp{
        .table = table,
        .firstPiece = r.pieces.count,
        .pieceCount = pieceCount,
        .firstColor = r.colors.count,
        .colorCount = colorCount,
    });
    r.pieces.append(pieces, pieceCount);
    r.colors.append(colors, colorCount);
    r.index.insert(key, at);
    drawRampRetain(table);
    return at;
}

// Exchanges the storage of two of a kind.
template <typename T>
void exchange(T& a, T& b) {
    const T held = a;
    a = b;
    b = held;
}

// A span of pixels along one axis that a rectangle covers alike: from `lo` to `hi`, each covered by `cover`.
struct AxisSpan {
    float lo;
    float hi;
    float cover;
};

// The spans of [a, b): the partial pixel at each end, and the whole pixels between them.
uint32_t spansOf(float a, float b, AxisSpan out[3]) {
    float first = prF32Floor(a);
    float end = prF32Ceil(b);
    if (end - first <= 1) {
        out[0] = AxisSpan{first, end, b - a};
        return 1;
    }
    uint32_t count = 0;
    float inner = prF32Ceil(a);
    float last = prF32Floor(b);
    if (a > first)
        out[count++] = AxisSpan{first, inner, inner - a};
    if (last > inner)
        out[count++] = AxisSpan{inner, last, 1};
    if (b > last)
        out[count++] = AxisSpan{last, end, b - last};
    return count;
}

bool wholePixels(PrRect r) {
    return r.left == prF32Floor(r.left) && r.top == prF32Floor(r.top) && r.right == prF32Floor(r.right) &&
        r.bottom == prF32Floor(r.bottom);
}

// Appends an instance over `rect`, within `box`: over the rectangle of whole pixels as it is, and otherwise as the
// pieces of it that cover pixels alike, each in its color times the part of its pixels that it covers, or for Read,
// which composites its color whole before coverage mixes it, with that part as its quad's cover.
void place(DrawStream& s, DrawStreamInstance n, PrRect rect, PrIRect box) {
    if (!(rect.left < rect.right && rect.top < rect.bottom))
        return;
    const bool read = n.mode == PrDrawStreamMode_Read;
    n.q.cover = 1;
    if (wholePixels(rect)) {
        n.q.lo = PrIVec2{int32_t(rect.left), int32_t(rect.top)};
        n.q.hi = PrIVec2{int32_t(rect.right), int32_t(rect.bottom)};
        append(s, n);
        return;
    }
    AxisSpan xs[3];
    AxisSpan ys[3];
    const uint32_t columns = spansOf(rect.left, rect.right, xs);
    const uint32_t rows = spansOf(rect.top, rect.bottom, ys);
    const PrColor color = prColorFromColor16(n.q.color);
    for (uint32_t y = 0; y < rows; ++y) {
        for (uint32_t x = 0; x < columns; ++x) {
            const float k = xs[x].cover * ys[y].cover;
            DrawStreamInstance piece = n;
            if (read)
                piece.q.cover = k;
            else
                piece.q.color = prColor16FromColor(PrColor{color.r * k, color.g * k, color.b * k, color.a * k});
            const PrIRect at = prIRectIntersect(box, prIRectRoundOut(PrRect{xs[x].lo, ys[y].lo, xs[x].hi, ys[y].hi}));
            if (prIRectIsEmpty(at))
                continue;
            piece.q.lo = PrIVec2{at.left, at.top};
            piece.q.hi = PrIVec2{at.right, at.bottom};
            append(s, piece);
        }
    }
}

// The frame of a shape whose quad maps it to the stream's pixels by `toSurface`: the inverse, or a frame that maps
// every pixel far away where there is none.
PrDrawStreamShapeFrame frameOf(PrAffine2 toSurface) {
    PrDAffine2 inverse{};
    if (!prDAffine2Invert(prDAffine2FromAffine2(toSurface), &inverse))
        return PrDrawStreamShapeFrame{.fromSurface = PrAffine2{0, 0, 0, 0, 1e30f, 1e30f}};
    return PrDrawStreamShapeFrame{
        .fromSurface = PrAffine2{
            float(inverse.a), float(inverse.b), float(inverse.c), float(inverse.d), float(inverse.e), float(inverse.f),
        },
    };
}

// Writes the record of the shape of a draw's coverage that Generic computes, a frame and the shape, and returns its
// byte offset.
uint32_t ownRecord(DrawStream& s, PrDrawCoverage coverage, const void* record) {
    PrDrawPlanQuad quad;
    prMemCopy(&quad, record, sizeof(quad));
    const uint8_t* after = static_cast<const uint8_t*>(record) + sizeof(quad);
    const PrDrawStreamShapeFrame frame = frameOf(quad.toSurface);
    const uint32_t at = drawStreamRecord(s, &frame, sizeof(frame));
    switch (coverage) {
        case PrDrawCoverage_CornerRect:
        case PrDrawCoverage_Ring:
            for (uint32_t k = 0; k < (coverage == PrDrawCoverage_Ring ? 2u : 1u); ++k) {
                PrDrawStreamCornerRect c;
                prMemCopy(&c, after + k * sizeof(c), sizeof(c));
                const PrDrawStreamRounded rounded = drawRoundedOf(c);
                drawStreamRecord(s, &rounded, sizeof(rounded));
            }
            break;
        default: {
            PrDrawStreamShadow shadow;
            prMemCopy(&shadow, after, sizeof(shadow));
            if (drawShadowKind(shadow) == PrDrawStreamShadowKind_Box) {
                const PrDrawStreamBoxShadow box = drawBoxShadowOf(shadow);
                drawStreamRecord(s, &box, sizeof(box));
            } else {
                const PrDrawStreamRoundedShadow rounded = drawRoundedShadowOf(shadow);
                drawStreamRecord(s, &rounded, sizeof(rounded));
            }
            break;
        }
    }
    return at;
}

// Returns true if every shape of a CornerRect or Ring record has corners that Generic computes.
bool ellipticRecord(PrDrawCoverage coverage, const void* record) {
    const uint8_t* after = static_cast<const uint8_t*>(record) + sizeof(PrDrawPlanQuad);
    for (uint32_t k = 0; k < (coverage == PrDrawCoverage_Ring ? 2u : 1u); ++k) {
        PrDrawStreamCornerRect c;
        prMemCopy(&c, after + k * sizeof(c), sizeof(c));
        if (!drawEllipticCorners(c))
            return false;
    }
    return true;
}

// The part of the pixel from `px` to px + 1 that lies right of a segment that crosses its row from x = `xa` to `xb`,
// averaged along the row, as the Tiles program measures it (draw_gpu_programs.slang's rightOf).
float rightOf(float xa, float xb, float px) {
    float lo = prF32Min(xa, xb);
    float hi = prF32Max(xa, xb);
    float width = hi - lo;
    if (!(width > 1e-6f))
        return prF32Clamp(px + 1 - (lo + hi) * 0.5f, 0, 1);
    float left = prF32Max(prF32Min(hi, px) - lo, 0);
    float a = prF32Clamp(lo, px, px + 1);
    float b = prF32Clamp(hi, px, px + 1);
    return (left + (b - a) * (px + 1 - (a + b) * 0.5f)) / width;
}

// Returns the place of `item` among `items`, which hold it once, in increasing order.
uint32_t placeOf(const uint32_t* items, uint32_t count, uint32_t item) {
    uint32_t lo = 0;
    while (count > 1) {
        const uint32_t half = count / 2;
        if (items[lo + half] <= item) {
            lo += half;
            count -= half;
        } else {
            count = half;
        }
    }
    return lo;
}

// Returns the bytes of an instance of a run of `program` (prDrawStreamInstanceBytes).
uint32_t instanceBytes(PrDrawStreamProgram program) {
    switch (program) {
        case PrDrawStreamProgram_Solid: return sizeof(PrDrawStreamInstanceSolid);
        case PrDrawStreamProgram_Glyph: return sizeof(PrDrawStreamInstanceGlyph);
        case PrDrawStreamProgram_Image: return sizeof(PrDrawStreamInstanceImage);
        default: return sizeof(PrDrawStreamInstanceQuad);
    }
}

// Writes `q` at `out`, a multiple of 8 bytes, as an instance of a run of `program`.
void writeInstance(PrDrawStreamProgram program, const PrDrawStreamInstanceQuad& q, uint8_t* out) {
    switch (program) {
        case PrDrawStreamProgram_Solid:
            *reinterpret_cast<PrDrawStreamInstanceSolid*>(out) = {.lo = q.lo, .hi = q.hi, .color = q.color};
            return;
        case PrDrawStreamProgram_Glyph:
            *reinterpret_cast<PrDrawStreamInstanceGlyph*>(out) =
                {.lo = q.lo, .hi = q.hi, .color = q.color, .cover = q.covers[0]};
            return;
        case PrDrawStreamProgram_Image:
            *reinterpret_cast<PrDrawStreamInstanceImage*>(out) =
                {.lo = q.lo, .hi = q.hi, .color = q.color, .paint = q.paint, .paintAt = q.paintAt};
            return;
        default: *reinterpret_cast<PrDrawStreamInstanceQuad*>(out) = q;
    }
}

// Returns what the stream reads of pass `pass`, reading it unless it read it last.
const DrawStreamPassIndex& passIndex(const DrawStream& s, uint32_t pass) {
    DrawStreamPassIndex& x = s.index;
    if (x.pass == pass)
        return x;
    x.pass = pass;
    const DrawStreamPass& p = s.passes.data[pass];
    // Its runs, in order, and the bytes of their instances as written.
    x.runs.clear();
    x.instanceBytes = 0;
    for (uint32_t r = p.runs.first; r != ~0u; r = s.runs.data[r].next) {
        const DrawStreamRunState& run = s.runs.data[r];
        x.runs.push(PrDrawStreamRun{
            .keys = run.keys,
            .box = run.reach,
            .pixels = run.pixels,
            .count = run.count,
            .variant = run.variant,
            .program = run.program,
            .mode = run.mode,
        });
        x.instanceBytes += alignUp(run.count * instanceBytes(run.program), 16u);
    }
    // Its cells, whose records count from its span of the tiles, and the views of the slots that it reads.
    x.cells.clear();
    for (uint32_t c = p.cells.first; c != ~0u; c = s.cellNext.data[c]) {
        PrDrawStreamTileCell cell = s.cells.data[c];
        cell.first -= p.tileLo;
        x.cells.push(cell);
    }
    x.slots.clear();
    const DrawStreamPass& holder = s.passes.data[p.slots];
    for (uint32_t k = holder.slotItems.first; k != ~0u; k = s.slots.data[k].next)
        x.slots.push(PrDrawStreamSlot{.view = s.slots.data[k].view, .sampled = s.slots.data[k].sampled});
    // The images and ramps that its paints name, each once: a mark holds the read that last found its image or ramp.
    const uint32_t mark = ++x.reads;
    const uint32_t imageCount = s.images.images.count;
    x.images.clear();
    x.ramps.clear();
    for (uint32_t k = p.patches.first; k != ~0u; k = s.patches.data[k].next) {
        const DrawStreamPatch& patch = s.patches.data[k];
        uint32_t& marked = x.marks.data[patch.ramp ? imageCount + patch.item : patch.item];
        if (marked == mark)
            continue;
        marked = mark;
        (patch.ramp ? x.ramps : x.images).push(patch.item);
    }
    auto less = [](uint32_t a, uint32_t b) { return a < b; };
    sortItems(Span<uint32_t>(x.images.data, x.images.count), less);
    sortItems(Span<uint32_t>(x.ramps.data, x.ramps.count), less);
    // Each ramp's first piece among the pass's, and its runs' images by their place among the pass's.
    x.rampPieces.clear();
    x.rampPieceCount = 0;
    x.rampColorCount = 0;
    for (uint32_t k = 0; k < x.ramps.count; ++k) {
        const DrawStreamRamp& r = s.ramps.ramps.data[x.ramps.data[k]];
        x.rampPieces.push(x.rampPieceCount);
        x.rampPieceCount += r.pieceCount;
        x.rampColorCount += r.colorCount;
    }
    for (PrDrawStreamRun& run : x.runs) {
        if (run.keys.paint != 0 && (run.keys.paint & kPrDrawStreamKeySlot) == 0)
            run.keys.paint = placeOf(x.images.data, x.images.count, run.keys.paint - 1) + 1;
    }
    return x;
}

} // namespace

bool drawStreamMergeKeys(PrDrawStreamKeys& a, const PrDrawStreamKeys& b) {
    auto merge = [](uint32_t x, uint32_t y, uint32_t* out) {
        if (x != 0 && y != 0 && x != y)
            return false;
        *out = x != 0 ? x : y;
        return true;
    };
    PrDrawStreamKeys m{};
    if (!merge(a.paint, b.paint, &m.paint) || !merge(a.sampler, b.sampler, &m.sampler))
        return false;
    for (uint32_t i = 0; i < kPrDrawStreamCovers; ++i) {
        if (!merge(a.covers[i], b.covers[i], &m.covers[i]))
            return false;
    }
    a = m;
    return true;
}

int64_t drawGrowth(PrIRect a, PrIRect b) {
    return int64_t(prIRectArea(prIRectUnion(a, b))) - int64_t(prIRectArea(a)) - int64_t(prIRectArea(b));
}

bool DrawStreamArea::meets(PrIRect box) const {
    if (partCount == 0 || !prIRectOverlaps(bounds, box))
        return false;
    for (uint32_t i = 0; i < partCount; ++i) {
        if (prIRectOverlaps(parts[i], box))
            return true;
    }
    return false;
}

void DrawStreamArea::add(PrIRect box) {
    if (prIRectIsEmpty(box))
        return;
    bounds = partCount == 0 ? box : prIRectUnion(bounds, box);
    if (partCount < kDrawStreamAreaParts) {
        parts[partCount++] = box;
        return;
    }
    // The part that grows least, the first that holds the box already.
    uint32_t nearest = 0;
    int64_t least = INT64_MAX;
    for (uint32_t i = 0; i < kDrawStreamAreaParts && least > 0; ++i) {
        int64_t g = drawGrowth(parts[i], box);
        if (g < least) {
            least = g;
            nearest = i;
        }
    }
    parts[nearest] = prIRectUnion(parts[nearest], box);
}

// ---------------------------------------------------------------------------------------------------------------------
// Shapes

bool drawCurvedCorner(const PrDrawStreamCornerRect& c, uint32_t k) {
    return c.radii[k].x > 0 && c.radii[k].y > 0;
}

bool drawEllipticCorners(const PrDrawStreamCornerRect& c) {
    for (uint32_t corner = 0; corner < 4; ++corner) {
        if (drawCurvedCorner(c, corner) && c.shapes[corner] != 1)
            return false;
    }
    // No corner's box of its radii, as the generic program reads them, meets another's: those of the corners along each
    // side span no more than the side, and those of opposite corners do not overlap along both axes.
    const float width = prRectWidth(c.rect);
    const float height = prRectHeight(c.rect);
    PrVec2 r[4];
    for (uint32_t k = 0; k < 4; ++k)
        r[k] = drawCurvedCorner(c, k) ? PrVec2{prF32Min(c.radii[k].x, width), prF32Min(c.radii[k].y, height)} : PrVec2{};
    auto apart = [&](uint32_t a, uint32_t b) { return r[a].x + r[b].x <= width || r[a].y + r[b].y <= height; };
    return r[0].x + r[1].x <= width && r[3].x + r[2].x <= width && r[0].y + r[3].y <= height &&
        r[1].y + r[2].y <= height && apart(0, 2) && apart(1, 3);
}

uint32_t drawShadowKind(const PrDrawStreamShadow& shadow) {
    auto box = [](const PrDrawStreamCornerRect& c) {
        bool curved = drawCurvedCorner(c, 0);
        PrVec2 r = c.radii[0];
        for (uint32_t k = 0; k < 4; ++k) {
            if (drawCurvedCorner(c, k) != curved ||
                    (curved && (c.radii[k].x != r.x || c.radii[k].y != r.y || c.shapes[k] != 1)))
                return false;
        }
        return !curved || (2 * r.x <= prRectWidth(c.rect) && 2 * r.y <= prRectHeight(c.rect));
    };
    if (box(shadow.shape) && box(shadow.caster))
        return PrDrawStreamShadowKind_Box;
    if (!drawEllipticCorners(shadow.shape) || !drawEllipticCorners(shadow.caster))
        return PrDrawStreamShadowKind_Shaped;
    return PrDrawStreamShadowKind_Elliptic;
}

PrDrawStreamRounded drawRoundedOf(const PrDrawStreamCornerRect& c) {
    PrVec2 half{prRectWidth(c.rect) / 2, prRectHeight(c.rect) / 2};
    PrDrawStreamRounded out{.box = PrDrawStreamFloat4{{c.rect.left + half.x, c.rect.top + half.y, half.x, half.y}}};
    for (uint32_t k = 0; k < 4; ++k) {
        if (drawCurvedCorner(c, k))
            out.radii[k] = PrVec2{prF32Min(c.radii[k].x, 2 * half.x), prF32Min(c.radii[k].y, 2 * half.y)};
    }
    return out;
}

PrDrawStreamRoundedShadow drawRoundedShadowOf(const PrDrawStreamShadow& shadow) {
    auto convex = [](PrDrawStreamCornerRect c) {
        for (uint32_t k = 0; k < 4; ++k) {
            if (c.shapes[k] < 0)
                c.radii[k] = PrVec2{0, 0};
        }
        return drawRoundedOf(c);
    };
    const PrDrawStreamRounded shape = convex(shadow.shape);
    const float top = shape.box.lanes[1] - shape.box.lanes[3] + prF32Max(shape.radii[0].y, shape.radii[1].y);
    const float bottom = shape.box.lanes[1] + shape.box.lanes[3] - prF32Max(shape.radii[3].y, shape.radii[2].y);
    return PrDrawStreamRoundedShadow{
        .shape = shape,
        .caster = convex(shadow.caster),
        .blur = PrDrawStreamFloat4{{shadow.sigma > 0 ? 0.70710678f / shadow.sigma : 0, 4 * shadow.sigma, top, bottom}},
    };
}

PrDrawStreamBoxShadow drawBoxShadowOf(const PrDrawStreamShadow& shadow) {
    const PrDrawStreamRounded shape = drawRoundedOf(shadow.shape);
    const PrDrawStreamRounded caster = drawRoundedOf(shadow.caster);
    return PrDrawStreamBoxShadow{
        .shape = shape.box,
        .caster = caster.box,
        .radii = shape.radii[0],
        .casterRadii = caster.radii[0],
        .blur = PrDrawStreamFloat4{
            {
                shadow.sigma > 0 ? 0.70710678f / shadow.sigma : 0, 4 * shadow.sigma,
                shape.box.lanes[3] - shape.radii[0].y, 0,
            },
        },
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// Streams

bool DrawStreamRunState::meets(PrIRect box) const {
    return (!prIRectIsEmpty(pending) && prIRectOverlaps(pending, box)) || area.meets(box);
}

void DrawStreamRunState::add(PrIRect box) {
    reach = prIRectIsEmpty(reach) ? box : prIRectUnion(reach, box);
    if (prIRectIsEmpty(pending)) {
        pending = box;
        return;
    }
    int64_t added = drawGrowth(pending, box);
    if (added <= int64_t(prIRectArea(box)) || added <= kPendingSlack) {
        pending = prIRectUnion(pending, box);
        return;
    }
    area.add(pending);
    pending = box;
}

void DrawStreamRamps::clear() {
    for (const DrawStreamRamp& r : ramps)
        drawRampRelease(r.table);
    ramps.clear();
    index.index.clear();
    pieces.clear();
    colors.clear();
    uses.clear();
}

void DrawStreamRamps::reset() {
    clear();
    ramps.reset();
    index.index.reset();
    pieces.reset();
    colors.reset();
    uses.reset();
}

void DrawStreamImages::clear() {
    for (const PrDrawStreamImage& image : images)
        prTextureRelease(image.texture);
    images.clear();
    index.clear();
    uses.clear();
}

void DrawStreamImages::reset() {
    clear();
    images.reset();
    index.reset();
    uses.reset();
}

void DrawStream::clear() {
    // What this frame added becomes what the next one may add again.
    exchange(groups, prior.groups);
    exchange(quads, prior.quads);
    exchange(shapes, prior.shapes);
    prior.ramps.clear();
    exchange(ramps, prior.ramps);
    prior.images.clear();
    exchange(images, prior.images);
    exchange(fragments, prior.fragments);
    prior.index.clear();
    prior.index.reserve(prior.fragments.count);
    for (uint32_t i = 0; i < prior.fragments.count; ++i)
        prior.index.insert(prior.fragments.data[i].hash, i);
    passes.clear();
    slots.clear();
    runs.clear();
    groups.clear();
    quads.clear();
    shapes.clear();
    fragments.clear();
    tiles.clear();
    cells.clear();
    cellNext.clear();
    patches.clear();
    edges.clear();
    index.pass = ~0u;
    pages = 0;
    sealed = 0;
    occluded = 0;
    fragmentPages = 0;
    pass = 0;
    watched.clear();
    passes.push(DrawStreamPass{.tail = ~0u, .last = ~0u, .slots = 0, .watch = ~0u});
}

void DrawStream::reset() {
    ramps.reset();
    prior.ramps.reset();
    images.reset();
    prior.images.reset();
    imageScratch.reset();
    runs.reset();
    groups.reset();
    quads.reset();
    shapes.reset();
    fragments.reset();
    prior.groups.reset();
    prior.quads.reset();
    prior.shapes.reset();
    prior.fragments.reset();
    prior.index.reset();
    passes.reset();
    slots.reset();
    tiles.reset();
    cells.reset();
    cellNext.reset();
    patches.reset();
    edges.reset();
    watched.reset();
    index.runs.reset();
    index.cells.reset();
    index.images.reset();
    index.ramps.reset();
    index.rampPieces.reset();
    index.slots.reset();
    index.marks.reset();
    index.pass = ~0u;
    prPathSparseRasterizerDestroy(sparse);
    sparse = nullptr;
    pages = 0;
    sealed = 0;
    occluded = 0;
    fragmentPages = 0;
    pass = 0;
}

DrawStreamFlags drawStreamFlagsOf(PrDrawExecutorFlags flags) {
    return ((flags & PrDrawExecutorFlag_StreamSlots) != 0 ? DrawStreamFlag_Slots : 0) |
        ((flags & PrDrawExecutorFlag_StreamUnordered) == 0 ? DrawStreamFlag_Order : 0) |
        ((flags & PrDrawExecutorFlag_StreamWhole) == 0 ? DrawStreamFlag_Slabs : 0) |
        ((flags & PrDrawExecutorFlag_StreamReadsApart) != 0 ? DrawStreamFlag_ReadsApart : 0) | DrawStreamFlag_Occlude;
}

uint32_t drawStreamRecord(DrawStream& s, const void* record, uint32_t size) {
    PR_ASSERT(size % 16 == 0 && "a record fills whole 16 bytes");
    const uint32_t at = s.shapes.count;
    s.shapes.resize(at + size);
    prMemCopy(s.shapes.data + at, record, size);
    return at;
}

DrawStreamInk drawStreamRamp(DrawStream& s, PrDrawStreamRampRecord record, const PrDrawRampTable* table,
        const PrDrawRampPiece* pieces, uint32_t pieceCount, const PrColor* colors, uint32_t colorCount, PrColor16 color) {
    const uint32_t ramp = addRamp(s.ramps, table, pieces, pieceCount, colors, colorCount);
    record.ramp = ramp;
    record.pieces = s.ramps.ramps.data[ramp].firstPiece;
    const uint32_t at = drawStreamRecord(s, &record, sizeof(record));
    s.ramps.uses.push(DrawStreamRampUse{.at = at, .ramp = ramp});
    return DrawStreamInk{.color = color, .paint = PrDrawStreamPaintForm_Ramp, .at = at, .gradient = record.form};
}

DrawStreamInk drawStreamImage(DrawStream& s, PrDrawStreamSampleRecord record, const PrDrawStreamImage& image, PrColor16 color) {
    const uint32_t index = addImage(s.images, image);
    return DrawStreamInk{
        .color = color,
        .paint = PrDrawStreamPaintForm_Image,
        .at = imageRecord(s, record, index),
        .texture = index + 1,
        .sampler = record.sampler + 1,
    };
}

DrawStreamInk drawStreamImageWithin(DrawStream& s, PrDrawStreamSampleRecord record, const PrDrawStreamImage& image,
        PrColor16 color) {
    PR_ASSERT(record.dx[0] != 0 && record.dy[1] != 0 && record.dx[1] == 0 && record.dy[0] == 0 && record.uv[2] == 1 &&
        record.dx[2] == 0 && record.dy[2] == 0 && "a paint within its rect maps the pixels upright");
    PrDrawStreamImage within = image;
    within.flags |= PrDrawStreamImageFlag_Within;
    DrawStreamInk ink = drawStreamImage(s, record, within, color);
    DrawStreamEdges e{.record = record, .image = ink.texture - 1, .loose = DrawStreamInk{.at = ~0u}};
    for (uint32_t& at : e.at)
        at = ~0u;
    e.at[4] = ink.at;
    // Along an axis of `extent` source texels, whose point is `origin` at pixel 0 and changes by `step` a pixel: the
    // pixels whose centers' points lie within half a texel of the rect's edges, which a filter of four taps reads past.
    auto cut = [](float origin, float step, float extent, int32_t* edges, float* held) {
        float low = 0.5f / extent;
        float high = 1 - low;
        if (low > high)
            low = high = 0.5f;
        const double a = (double(low) - double(origin)) / double(step) - 0.5;
        const double b = (double(high) - double(origin)) / double(step) - 0.5;
        const double most = double(1 << 30);
        const double first = prF64Clamp(prF64Ceil(prF64Min(a, b)), -most, most);
        const double last = prF64Clamp(prF64Floor(prF64Max(a, b)) + 1, first, most);
        edges[0] = int32_t(first);
        edges[1] = int32_t(last);
        held[0] = step > 0 ? low : high;
        held[1] = step > 0 ? high : low;
    };
    cut(record.uv[0], record.dx[0], prRectWidth(image.rect), e.x, e.u);
    cut(record.uv[1], record.dy[1], prRectHeight(image.rect), e.y, e.v);
    s.edges.push(e);
    ink.edges = s.edges.count;
    return ink;
}

DrawStreamInk drawStreamLoose(DrawStream& s, const DrawStreamInk& ink) {
    if (ink.edges == 0)
        return ink;
    DrawStreamEdges& e = s.edges.data[ink.edges - 1];
    if (e.loose.at == ~0u) {
        PrDrawStreamImage loose = s.images.images.data[e.image];
        loose.flags &= PrDrawStreamImageFlags(~PrDrawStreamImageFlag_Within);
        e.loose = drawStreamImage(s, e.record, loose, ink.color);
    }
    DrawStreamInk out = ink;
    out.at = e.loose.at;
    out.texture = e.loose.texture;
    out.edges = 0;
    return out;
}

bool drawStreamGradient(const PrDrawBrush& brush, PrAffine2 fromSurface, PrDrawStreamRampRecord* out) {
    PrDrawStreamRampRecord record{.toBrush = prMatrix3FromAffine2(fromSurface)};
    float* g = record.gradient;
    uint32_t form = PrDrawStreamGradient_Linear;
    switch (brush.kind) {
        case PrDrawBrushKind_Linear: {
            // Its parameter changes along brush space by its direction over its length squared.
            const PrDrawLinearGradient& l = brush.linear;
            const PrVec2 d{l.end.x - l.start.x, l.end.y - l.start.y};
            const float squared = prVec2Dot(d, d);
            if (!(squared > 0))
                return false;
            const float p[6] = {l.start.x, l.start.y, d.x / squared, d.y / squared, 0, 0};
            prMemCopy(g, p, sizeof(p));
            break;
        }
        case PrDrawBrushKind_Radial: {
            const PrDrawRadialGradient& r = brush.radial;
            if (r.start.x == r.end.x && r.start.y == r.end.y && r.startRadius == r.endRadius)
                return false;
            const float p[6] = {r.start.x, r.start.y, r.startRadius, r.end.x, r.end.y, r.endRadius};
            prMemCopy(g, p, sizeof(p));
            // Circles whose radii change as fast as their centers move meet at a focal point, where t is linear.
            const PrVec2 cd{r.end.x - r.start.x, r.end.y - r.start.y};
            const float dr = r.endRadius - r.startRadius;
            const float a = prVec2Dot(cd, cd) - dr * dr;
            const bool focal = prF32Abs(a) < 1e-6f * prF32Max(prVec2Dot(cd, cd), dr * dr);
            form = focal ? PrDrawStreamGradient_Focal : PrDrawStreamGradient_Radial;
            break;
        }
        case PrDrawBrushKind_Conic: {
            const float p[6] = {brush.conic.center.x, brush.conic.center.y, brush.conic.angle, 0, 0, 0};
            prMemCopy(g, p, sizeof(p));
            form = PrDrawStreamGradient_Conic;
            break;
        }
        default: {
            // A diamond's parameter is of the brush point's distances from its center, by its radii's reciprocals.
            const PrDrawDiamondGradient& d = brush.diamond;
            if (!(d.radii.x > 0 && d.radii.y > 0))
                return false;
            const float p[6] = {d.center.x, d.center.y, 1 / d.radii.x, 1 / d.radii.y, 1, 0};
            prMemCopy(g, p, sizeof(p));
            break;
        }
    }
    uint32_t extend = PrDrawStreamGradientExtend_Pad;
    if (brush.extend == PrDrawExtend_Repeat)
        extend = PrDrawStreamGradientExtend_Repeat;
    else if (brush.extend == PrDrawExtend_Reflect)
        extend = PrDrawStreamGradientExtend_Reflect;
    // A conic gradient goes around once, which no extend changes.
    record.form = form * PrDrawStreamGradientExtend_Count + (form == PrDrawStreamGradient_Conic ? 0 : extend);
    *out = record;
    return true;
}

uint32_t drawStreamSampler(PrDrawExtend x, PrDrawExtend y, PrDrawSampling kind) {
    auto address = [](PrDrawExtend mode) -> uint32_t {
        if (mode == PrDrawExtend_Repeat)
            return PrDrawStreamAddress_Repeat;
        return mode == PrDrawExtend_Reflect ? PrDrawStreamAddress_Mirror : PrDrawStreamAddress_Clamp;
    };
    const uint32_t sampler = address(x) * PrDrawStreamAddress_Count + address(y);
    if (kind == PrDrawSampling_Nearest)
        return sampler + kPrDrawStreamNearestSamplers;
    return kind == PrDrawSampling_Mipmap ? sampler + kPrDrawStreamAnisotropicSamplers : sampler;
}

PrAffine2 drawStreamTileMap(PrAffine2 fromSurface, PrRect tile, PrVec2 to) {
    const float kx = to.x / prRectWidth(tile);
    const float ky = to.y / prRectHeight(tile);
    return prAffine2Concat(fromSurface, PrAffine2{kx, 0, 0, ky, -tile.left * kx, -tile.top * ky});
}

PrDrawStreamSampleRecord drawStreamSample(PrAffine2 m, uint32_t texture, PrDrawExtend x, PrDrawExtend y, bool clamped,
        PrDrawSampling kind) {
    auto copiesOf = [](PrDrawExtend mode, uint32_t repeat, uint32_t reflect) {
        if (mode == PrDrawExtend_Repeat)
            return repeat;
        return mode == PrDrawExtend_Reflect ? reflect : 0u;
    };
    uint32_t copies = 0;
    if (clamped)
        copies = copiesOf(x, kPrDrawStreamCopiesRepeatX, kPrDrawStreamCopiesReflectX) |
            copiesOf(y, kPrDrawStreamCopiesRepeatY, kPrDrawStreamCopiesReflectY);
    const PrDrawExtend alongX = copies != 0 ? PrDrawExtend_Pad : x;
    const PrDrawExtend alongY = copies != 0 ? PrDrawExtend_Pad : y;
    const uint32_t sampler = drawStreamSampler(alongX, alongY, kind);
    return PrDrawStreamSampleRecord{
        .uv = {m.e, m.f, 1},
        .dx = {m.a, m.b, 0},
        .dy = {m.c, m.d, 0},
        .texture = texture,
        .sampler = sampler,
        .flags = copies,
    };
}

PrDrawStreamCoverRef drawStreamClipShape(DrawStream& s, const PrDrawPlanCornerRect& shape, PrAffine2 fromSurface) {
    const PrDrawStreamShapeFrame frame{.fromSurface = fromSurface};
    const uint32_t at = drawStreamRecord(s, &frame, sizeof(frame));
    PrDrawStreamCornerRect c;
    static_assert(sizeof(c) == sizeof(shape));
    prMemCopy(&c, &shape, sizeof(c));
    const PrDrawStreamRounded rounded = drawRoundedOf(c);
    drawStreamRecord(s, &rounded, sizeof(rounded));
    return PrDrawStreamCoverRef{.source = at, .kind = PrDrawStreamCover_Rounded};
}

PrDrawStreamCoverRef drawStreamClipWedge(DrawStream& s, const PrDrawPlanWedge& wedge, PrAffine2 fromSurface) {
    const PrDrawStreamShapeFrame frame{.fromSurface = fromSurface};
    const uint32_t at = drawStreamRecord(s, &frame, sizeof(frame));
    PrDrawStreamWedge w{};
    static_assert(sizeof(wedge) <= sizeof(w));
    prMemCopy(&w, &wedge, sizeof(wedge));
    drawStreamRecord(s, &w, sizeof(w));
    return PrDrawStreamCoverRef{.source = at, .kind = PrDrawStreamCover_Wedge};
}

bool drawStreamDraw(DrawStream& s, const DrawStreamDraw& d, const DrawStreamClip& clip) {
    // The kind of its own cover: what Generic computes of its coverage, or none for Solid and an upright Rect.
    uint32_t kind = PrDrawStreamCover_None;
    switch (d.coverage) {
        case PrDrawCoverage_Solid: break;
        case PrDrawCoverage_Rect: {
            PrDrawPlanQuad quad;
            prMemCopy(&quad, d.record, sizeof(quad));
            if (quad.toSurface.b != 0 || quad.toSurface.c != 0)
                return false;
            break;
        }
        case PrDrawCoverage_CornerRect:
        case PrDrawCoverage_Ring:
            if (!ellipticRecord(d.coverage, d.record))
                return false;
            kind = d.coverage == PrDrawCoverage_Ring ? PrDrawStreamCover_Ring : PrDrawStreamCover_Rounded;
            break;
        case PrDrawCoverage_Shadow: {
            PrDrawStreamShadow shadow;
            prMemCopy(&shadow, static_cast<const uint8_t*>(d.record) + sizeof(PrDrawPlanQuad), sizeof(shadow));
            const uint32_t corners = drawShadowKind(shadow);
            // A sharp shadow of corners of other curves is a path; a blurred one draws them as ellipses, which its blur
            // approximates.
            if (shadow.sigma == 0 && corners == PrDrawStreamShadowKind_Shaped)
                return false;
            kind = PrDrawStreamCover_Shadow | (shadow.inner != 0 ? kPrDrawStreamCoverInvert : 0) |
                (corners == PrDrawStreamShadowKind_Box ? kPrDrawStreamCoverBox : 0);
            break;
        }
        default: return false;
    }
    if (d.aliased && kind != PrDrawStreamCover_None)
        kind |= kPrDrawStreamCoverAliased;
    const PrIRect box = prIRectIntersect(d.box, clip.box);
    if (prIRectIsEmpty(box))
        return true;
    // A draw reads the clips' rectangle and shape where they cut its box.
    const bool clipped = clip.coverCount != 0 || !prIRectContains(prIRectRoundIn(clip.rect), box);
    // One of an opaque color, unclipped, replaces what its Solid instances cover where they are large.
    const bool opaque = !clipped && d.ink.mode == PrDrawStreamMode_Blend && d.ink.paint == PrDrawStreamPaintForm_Color &&
        prColorFromColor16(d.ink.color).a == 1;
    // An upright Rect's own rectangle, whose edges an aliased Rect rounds to the pixels whose centers it holds.
    PrRect own{-1e30f, -1e30f, 1e30f, 1e30f};
    if (d.coverage == PrDrawCoverage_Rect) {
        PrDrawPlanQuad quad;
        prMemCopy(&quad, d.record, sizeof(quad));
        const PrAffine2& m = quad.toSurface;
        const float x0 = m.a * quad.rect.left + m.e;
        const float x1 = m.a * quad.rect.right + m.e;
        const float y0 = m.d * quad.rect.top + m.f;
        const float y1 = m.d * quad.rect.bottom + m.f;
        own = PrRect{prF32Min(x0, x1), prF32Min(y0, y1), prF32Max(x0, x1), prF32Max(y0, y1)};
        if (d.aliased)
            own = PrRect{
                prF32Ceil(own.left - 0.5f), prF32Ceil(own.top - 0.5f), prF32Ceil(own.right - 0.5f),
                prF32Ceil(own.bottom - 0.5f),
            };
    }
    uint32_t ownAt = ~0u;
    auto emitPart = [&](PrIRect at, uint32_t ownKind, uint32_t paintAt) {
        DrawStreamInstance n = inkInstance(d.ink);
        n.q.paintAt = paintAt;
        if (opaque && ownKind == PrDrawStreamCover_None && d.coverage != PrDrawCoverage_Rect &&
                uint64_t(prIRectArea(at)) >= kOpaqueMinPixels) {
            n.mode = PrDrawStreamMode_Opaque;
            if ((s.flags & DrawStreamFlag_Occlude) != 0)
                occlude(s, at);
        }
        PrRect rect = prRectIntersect(prRectFromIRect(at), own);
        if (clipped) {
            at = prIRectIntersect(at, prIRectRoundOut(clip.rect));
            rect = prRectIntersect(rect, clip.rect);
        }
        if (ownKind != PrDrawStreamCover_None) {
            if (ownAt == ~0u)
                ownAt = ownRecord(s, d.coverage, d.record);
            n.q.covers[n.coverCount++] = PrDrawStreamCoverRef{.source = ownAt, .kind = ownKind};
        }
        addClipCovers(n, clip);
        place(s, n, rect, at);
    };
    // An Image paint within its rect draws each part of its box that its edges cut with the part's record.
    auto emit = [&](PrIRect at, uint32_t ownKind) {
        if (d.ink.edges == 0) {
            emitPart(at, ownKind, d.ink.at);
            return;
        }
        DrawStreamEdges& e = s.edges.data[d.ink.edges - 1];
        const int32_t xs[4] = {at.left, e.x[0], e.x[1], at.right};
        const int32_t ys[4] = {at.top, e.y[0], e.y[1], at.bottom};
        for (uint32_t row = 0; row < 3; ++row) {
            for (uint32_t column = 0; column < 3; ++column) {
                const PrIRect part = prIRectIntersect(at, PrIRect{xs[column], ys[row], xs[column + 1], ys[row + 1]});
                if (!prIRectIsEmpty(part))
                    emitPart(part, ownKind, edgeRecord(s, e, row, column));
            }
        }
    };
    if ((s.flags & DrawStreamFlag_Slabs) != 0 && kind != PrDrawStreamCover_None) {
        DrawSlab slabs[kDrawMaxSlabs];
        const uint32_t count = drawSlabsOf(d.coverage, d.record, box, slabs);
        for (uint32_t i = 0; i < count; ++i) {
            const DrawSlab& slab = slabs[i];
            if (prIRectIsEmpty(slab.box))
                continue;
            if (slab.kind == DrawSlabKind_Solid)
                emit(slab.box, PrDrawStreamCover_None);
            else
                emit(slab.box, kind | (slab.kind == DrawSlabKind_Uncut ? kPrDrawStreamCoverUncut : 0));
        }
        if (count != 0)
            return true;
    }
    emit(box, kind);
    return true;
}

void drawStreamAtlas(DrawStream& s, const PrDrawPlanAtlasEntry* entries, uint32_t count, const DrawStreamInk& given,
        const DrawStreamClip& clip) {
    const DrawStreamInk ink = drawStreamLoose(s, given);
    auto boxOf = [&](const PrDrawPlanAtlasEntry& e) { return prIRectIntersect(prIRectAt(e.origin, e.extent), clip.box); };
    auto instanceOf = [&](const PrDrawPlanAtlasEntry& e, PrIRect box) {
        DrawStreamInstance n = inkInstance(ink);
        n.q.lo = PrIVec2{box.left, box.top};
        n.q.hi = PrIVec2{box.right, box.bottom};
        n.coverCount = 1;
        n.q.covers[0] = PrDrawStreamCoverRef{
            .texel = PrIVec2{int32_t(e.texel.x) - e.origin.x, int32_t(e.texel.y) - e.origin.y},
            .source = e.page + 1,
            .kind = PrDrawStreamCover_Page,
        };
        n.keys.covers[0] = (e.page + 1) | kPrDrawStreamKeyPage;
        return n;
    };
    // Where no shape clips them and the clips' rectangle cuts them on whole pixels, the entries are Glyph instances
    // over their boxes within the clips, which join one run over the union of their boxes; on a device of slots, a run
    // of each page.
    const bool whole = clip.coverCount == 0 && prRectIsOnPixels(clip.rect);
    if (whole && (s.flags & DrawStreamFlag_Slots) == 0) {
        PrIRect bounds{};
        uint32_t drawn = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const PrIRect box = boxOf(entries[i]);
            if (prIRectIsEmpty(box))
                continue;
            bounds = drawn++ == 0 ? box : prIRectUnion(bounds, box);
        }
        if (drawn == 0)
            return;
        const DrawStreamInstance first = instanceOf(entries[0], bounds);
        uint32_t at = s.quads.count;
        s.quads.resize(at + drawn);
        uint64_t pixels = 0;
        for (uint32_t i = 0; i < count; ++i) {
            const PrDrawPlanAtlasEntry& e = entries[i];
            const PrIRect box = boxOf(e);
            if (prIRectIsEmpty(box))
                continue;
            PrDrawStreamInstanceQuad& q = s.quads.data[at++];
            q = PrDrawStreamInstanceQuad{
                .lo = PrIVec2{box.left, box.top},
                .hi = PrIVec2{box.right, box.bottom},
                .color = ink.color,
                .paint = ink.paint,
                .paintAt = ink.at,
                .cover = 1,
                .facts = ink.facts,
            };
            q.covers[0] = PrDrawStreamCoverRef{
                .texel = PrIVec2{int32_t(e.texel.x) - e.origin.x, int32_t(e.texel.y) - e.origin.y},
                .source = e.page + 1,
                .kind = PrDrawStreamCover_Page,
            };
            s.pages |= uint64_t(1) << e.page;
            s.fragmentPages |= uint64_t(1) << e.page;
            pixels += uint64_t(prIRectArea(box));
        }
        noteRecords(s, s.quads.data[s.quads.count - 1], 0);
        group(s, classOf(first), bounds, drawn, pixels);
        return;
    }
    for (uint32_t i = 0; i < count; ++i) {
        const PrDrawPlanAtlasEntry& e = entries[i];
        PrIRect box = boxOf(e);
        if (prIRectIsEmpty(box))
            continue;
        DrawStreamInstance n = instanceOf(e, box);
        s.pages |= uint64_t(1) << e.page;
        s.fragmentPages |= uint64_t(1) << e.page;
        PrRect rect = prRectFromIRect(box);
        if (clip.coverCount != 0 || !prIRectContains(prIRectRoundIn(clip.rect), box)) {
            box = prIRectIntersect(box, prIRectRoundOut(clip.rect));
            rect = prRectIntersect(rect, clip.rect);
            addClipCovers(n, clip);
        }
        place(s, n, rect, box);
    }
}

void drawStreamPath(DrawStream& s, const PrPathPolyline& polyline, PrPathFillRule rule, const DrawStreamInk& given,
        bool aliased, const DrawStreamClip& clip) {
    if (polyline.pointCount == 0 || polyline.contourCount == 0)
        return;
    const DrawStreamInk ink = drawStreamLoose(s, given);
    const PrRect bounds = prPathPolylineBounds(&polyline);
    if (!prRectIsFinite(bounds))
        return;
    const PrIRect box = prIRectIntersect(prIRectRoundOut(bounds), clip.box);
    if (prIRectIsEmpty(box))
        return;
    if (s.sparse == nullptr) {
        PrPathSparseRasterizerOptions options = prPathSparseRasterizerOptionsDefault();
        options.kind = PrPathSparseKind_Segments;
        options.tileExtent = PrUVec2{kPrDrawStreamTileSide, kPrDrawStreamTileSide};
        s.sparse = prPathSparseRasterizerCreate(&options);
    }
    const PrPathSparse sparse = prPathSparseRasterizerFill(s.sparse, &polyline, rule, box);
    const uint32_t tiles = s.tiles.count;
    if (sparse.tileDataCount != 0)
        s.tiles.append(sparse.tileData, sparse.tileDataCount);
    const bool evenOdd = rule == PrPathFillRule_EvenOdd;
    // Each piece within the clips: the clips' rectangle cuts it where it cuts its pixels in part, and the clips' shapes
    // cover it.
    const bool cut = !prIRectContains(prIRectRoundIn(clip.rect), box);
    auto add = [&](DrawStreamInstance n, PrIRect at) {
        addClipCovers(n, clip);
        PrRect rect = prRectFromIRect(at);
        if (cut) {
            at = prIRectIntersect(at, prIRectRoundOut(clip.rect));
            rect = prRectIntersect(rect, clip.rect);
        }
        place(s, n, rect, at);
    };
    DrawStreamPass& p = s.passes.data[s.pass];
    const uint32_t cellsBefore = p.cellCount;
    for (uint32_t i = 0; i < sparse.spanCount; ++i) {
        const PrPathSparseSpan& span = sparse.spans[i];
        const PrIRect at = prIRectAt(span.origin, span.extent);
        const DrawStreamInstance base = inkInstance(ink);
        if (span.data == kPrPathSparseSolid) {
            add(base, at);
            continue;
        }
        uint32_t record = tiles + span.data;
        const uint32_t height = span.extent.y;
        for (uint32_t x = 0; x < span.extent.x; x += kPrDrawStreamTileSide) {
            const uint32_t left = span.extent.x - x;
            const uint32_t width = left < kPrDrawStreamTileSide ? left : kPrDrawStreamTileSide;
            const PrIRect tile{at.left + int32_t(x), at.top, at.left + int32_t(x + width), at.bottom};
            const uint32_t next = record + 1 + height + uint32_t(s.tiles.data[record]) * 4;
            // A tile of more segments than the Tiles program integrates is a cell of the coverage computed here.
            uint32_t first = record;
            PrDrawStreamCellFactor factor = evenOdd ? PrDrawStreamCellFactor_EvenOdd : PrDrawStreamCellFactor_NonZero;
            if (s.tiles.data[record] > float(kPrDrawStreamTileMaxSegments)) {
                first = s.tiles.count;
                s.tiles.resize(first + kPrDrawStreamTileSide * kPrDrawStreamTileSide);
                prDrawStreamTileCoverage(s.tiles.data + record, height, evenOdd, s.tiles.data + first);
                factor = PrDrawStreamCellFactor_Dense;
            }
            const uint32_t cell = p.cellCount++;
            const uint32_t place = cell % kPrDrawStreamTextureCells;
            const PrIVec2 texel{
                int32_t(place % kPrDrawStreamCellsAcross * kPrDrawStreamTileSide),
                int32_t(place / kPrDrawStreamCellsAcross * kPrDrawStreamTileSide),
            };
            s.cells.push(PrDrawStreamTileCell{
                .at = texel,
                .origin = PrIVec2{tile.left, tile.top},
                .first = first,
                .shape = height | factor << kPrDrawStreamTileKindShift,
            });
            s.cellNext.push(~0u);
            chainAdd(p.cells, s.cells.count - 1, [&](uint32_t i) -> uint32_t& { return s.cellNext.data[i]; });
            const uint32_t texture = cell / kPrDrawStreamTextureCells + 1;
            DrawStreamInstance n = base;
            n.q.covers[0] = PrDrawStreamCoverRef{
                .texel = PrIVec2{texel.x - tile.left, texel.y - tile.top},
                .source = texture,
                .kind = PrDrawStreamCover_Cell | (aliased ? kPrDrawStreamCoverAliased : 0),
            };
            n.coverCount = 1;
            n.keys.covers[0] = texture | kPrDrawStreamKeyImage;
            add(n, tile);
            record = next;
        }
    }
    // The pass's cells' records lie in its span of the tiles, which this path's join.
    if (p.cellCount != cellsBefore) {
        p.tileLo = p.tileHi == p.tileLo ? tiles : (p.tileLo < tiles ? p.tileLo : tiles);
        p.tileHi = s.tiles.count;
    }
}

uint32_t drawStreamPassBegin(DrawStream& s) {
    const uint32_t outer = s.pass;
    s.pass = s.passes.count;
    s.passes.push(DrawStreamPass{.tail = ~0u, .last = ~0u, .slots = s.pass, .watch = ~0u});
    return outer;
}

void drawStreamPassEnd(DrawStream& s, uint32_t outer) {
    close(s);
    // What a pass drew is watched no longer once it ends, and the boxes of a pass inside another follow the other's.
    const DrawStreamPass& ended = s.passes.data[s.pass];
    if (ended.watch != ~0u)
        s.watched.count = ended.watch;
    s.pass = outer;
}

uint32_t drawStreamPassSplit(DrawStream& s, uint32_t pass) {
    const uint32_t current = s.pass;
    s.pass = pass;
    close(s);
    const uint32_t next = s.passes.count;
    const DrawStreamPass& ended = s.passes.data[pass];
    s.passes.push(DrawStreamPass{
        .tail = ~0u,
        .last = ~0u,
        .slots = ended.slots,
        .watch = ended.watch,
        .overflowed = ended.overflowed,
    });
    s.passes.data[pass].watch = ~0u;
    s.pass = current == pass ? next : current;
    return next;
}

void drawStreamWatch(DrawStream& s, uint32_t pass) {
    DrawStreamPass& p = s.passes.data[pass];
    PR_ASSERT((p.watch == ~0u || p.watch <= s.watched.count) && "a pass watched ends after those inside it");
    s.watched.count = p.watch != ~0u ? p.watch : s.watched.count;
    p.watch = s.watched.count;
    p.overflowed = false;
}

const PrIRect* PR_NULLABLE drawStreamWatched(const DrawStream& s, uint32_t pass, uint32_t* count) {
    const DrawStreamPass& p = s.passes.data[pass];
    *count = 0;
    if (p.watch == ~0u || p.overflowed)
        return nullptr;
    *count = s.watched.count - p.watch;
    return s.watched.data + p.watch;
}

uint32_t drawStreamSlot(DrawStream& s, uint32_t view, bool sampled) {
    const uint32_t holder = s.passes.data[s.pass].slots;
    s.slots.push(DrawStreamSlotEntry{.pass = holder, .added = s.pass, .view = view, .next = ~0u, .sampled = sampled});
    DrawStreamPass& p = s.passes.data[holder];
    chainAdd(p.slotItems, s.slots.count - 1, [&](uint32_t i) -> uint32_t& { return s.slots.data[i].next; });
    return ++p.slotCount;
}

void drawStreamClear(DrawStream& s, PrIRect box) {
    if (prIRectIsEmpty(box))
        return;
    DrawStreamInstance n = inkInstance(drawStreamInkOf(PrColor16{}));
    n.mode = PrDrawStreamMode_Write;
    n.q.lo = PrIVec2{box.left, box.top};
    n.q.hi = PrIVec2{box.right, box.bottom};
    append(s, n);
}

void drawStreamView(DrawStream& s, uint32_t slot, bool single, PrIRect box, PrColor16 color, const DrawStreamClip& clip,
        uint32_t mask, PrDrawStreamMode mode, uint32_t facts) {
    box = prIRectIntersect(box, clip.box);
    if (prIRectIsEmpty(box))
        return;
    const PrDrawStreamViewRecord record{.slot = slot, .flags = kPrDrawStreamViewBounded};
    DrawStreamInstance n{
        .q = PrDrawStreamInstanceQuad{
            .color = color,
            .paint = PrDrawStreamPaintForm_View,
            .paintAt = drawStreamRecord(s, &record, sizeof(record)),
            .facts = mode == PrDrawStreamMode_Read ? facts : 0,
        },
        .mode = mode,
    };
    n.keys.paint = slot | kPrDrawStreamKeySlot | (single ? kPrDrawStreamKeySingle : 0);
    n.keys.sampler = kPrDrawStreamNearestSamplers + 1;
    if (mask != 0) {
        const uint32_t paints = mode == PrDrawStreamMode_Read ? kPrDrawStreamCoverPaint : 0;
        n.q.covers[n.coverCount] = PrDrawStreamCoverRef{.source = mask, .kind = PrDrawStreamCover_View | paints};
        n.keys.covers[n.coverCount++] = mask;
    }
    PrRect rect = prRectFromIRect(box);
    if (clip.coverCount != 0 || !prIRectContains(prIRectRoundIn(clip.rect), box)) {
        box = prIRectIntersect(box, prIRectRoundOut(clip.rect));
        rect = prRectIntersect(rect, clip.rect);
        addClipCovers(n, clip);
    }
    place(s, n, rect, box);
}

void drawStreamFinish(DrawStream& s) {
    const uint32_t outer = s.pass;
    for (s.pass = 0; s.pass < s.passes.count; ++s.pass)
        close(s);
    s.pass = outer;
    DrawStreamPassIndex& x = s.index;
    x.pass = ~0u;
    x.reads = 0;
    x.marks.resize(s.images.images.count + s.ramps.ramps.count);
    prMemZero(x.marks.data, x.marks.count * sizeof(uint32_t));
}

const DrawStreamFragment* PR_NULLABLE drawStreamFragmentFind(const DrawStream& s, const DrawStreamFragmentKey& key) {
    const uint32_t hash = drawStreamFragmentHash(key);
    const uint32_t at = s.prior.index.find(hash, [&](uint32_t i) {
        return prMemEquals(&s.prior.fragments.data[i].key, &key, sizeof(key));
    });
    return at != kHashMissing ? &s.prior.fragments.data[at] : nullptr;
}

DrawStreamMark drawStreamMark(DrawStream& s) {
    close(s);
    const DrawStreamMark mark{
        .passes = s.passes.count,
        .slots = s.slots.count,
        .cells = s.cells.count,
        .group = s.groups.count,
        .quad = s.quads.count,
        .shape = s.shapes.count,
        .rampUse = s.ramps.uses.count,
        .imageUse = s.images.uses.count,
        .pages = s.fragmentPages,
    };
    s.fragmentPages = 0;
    return mark;
}

bool drawStreamFragmentAdd(DrawStream& s, const DrawStreamFragmentKey& key, const DrawStreamMark& mark, uint32_t draws,
        uint64_t stamp) {
    close(s);
    // What drew passes, read surfaces through slots, or drew paths' cells of its own does so again, which a fragment
    // does not.
    if (s.passes.count != mark.passes || s.slots.count != mark.slots || s.cells.count != mark.cells) {
        s.fragmentPages |= mark.pages;
        return false;
    }
    s.fragments.push(DrawStreamFragment{
        .key = key,
        .pages = s.fragmentPages,
        .stamp = stamp,
        .hash = drawStreamFragmentHash(key),
        .firstGroup = mark.group,
        .groupCount = s.groups.count - mark.group,
        .firstQuad = mark.quad,
        .quadCount = s.quads.count - mark.quad,
        .firstShape = mark.shape,
        .shapeBytes = s.shapes.count - mark.shape,
        .firstRampUse = mark.rampUse,
        .rampUseCount = s.ramps.uses.count - mark.rampUse,
        .firstImageUse = mark.imageUse,
        .imageUseCount = s.images.uses.count - mark.imageUse,
        .draws = draws,
    });
    s.sealed = s.quads.count;
    s.fragmentPages |= mark.pages;
    return true;
}

void drawStreamReplay(DrawStream& s, const DrawStreamFragment& f) {
    const DrawStreamMark mark = drawStreamMark(s);
    // Its records follow this frame's, and its instances name them where they lie now.
    const uint32_t shapeAt = s.shapes.count;
    s.shapes.resize(shapeAt + f.shapeBytes);
    prMemCopy(s.shapes.data + shapeAt, s.prior.shapes.data + f.firstShape, f.shapeBytes);
    const uint32_t moved = shapeAt - f.firstShape;
    DrawStreamPass& p = s.passes.data[s.pass];
    if (f.shapeBytes != 0) {
        p.recordLo = shapeAt < p.recordLo ? shapeAt : p.recordLo;
        p.recordHi = shapeAt + f.shapeBytes > p.recordHi ? shapeAt + f.shapeBytes : p.recordHi;
    }
    auto patch = [&](uint32_t at, uint32_t item, bool ramp) {
        s.patches.push(DrawStreamPatch{.at = at, .item = item, .next = ~0u, .ramp = ramp});
        chainAdd(p.patches, s.patches.count - 1, [&](uint32_t i) -> uint32_t& { return s.patches.data[i].next; });
    };
    const uint32_t quadAt = s.quads.count;
    s.quads.resize(quadAt + f.quadCount);
    PrDrawStreamInstanceQuad* quads = s.quads.data + quadAt;
    prMemCopy(quads, s.prior.quads.data + f.firstQuad, f.quadCount * sizeof(PrDrawStreamInstanceQuad));
    if (moved != 0 && f.shapeBytes != 0) {
        for (uint32_t i = 0; i < f.quadCount; ++i) {
            PrDrawStreamInstanceQuad& q = quads[i];
            for (PrDrawStreamCoverRef& c : q.covers) {
                const uint32_t kind = c.kind & kPrDrawStreamCoverKind;
                if (kind == PrDrawStreamCover_Rounded || kind == PrDrawStreamCover_Ring ||
                        kind == PrDrawStreamCover_Shadow || kind == PrDrawStreamCover_Wedge)
                    c.source += moved;
            }
            if (q.paint != PrDrawStreamPaintForm_Color)
                q.paintAt += moved;
        }
    }
    // Its Ramp paints' records name their ramps where this frame's stream holds them.
    const DrawStreamRamps& prior = s.prior.ramps;
    for (uint32_t i = 0; i < f.rampUseCount; ++i) {
        const DrawStreamRampUse& use = prior.uses.data[f.firstRampUse + i];
        const DrawStreamRamp& r = prior.ramps.data[use.ramp];
        const uint32_t ramp = addRamp(s.ramps, r.table, prior.pieces.data + r.firstPiece, r.pieceCount,
            prior.colors.data + r.firstColor, r.colorCount);
        const uint32_t at = use.at + moved;
        PrDrawStreamRampRecord record;
        prMemCopy(&record, s.shapes.data + at, sizeof(record));
        record.ramp = ramp;
        record.pieces = s.ramps.ramps.data[ramp].firstPiece;
        prMemCopy(s.shapes.data + at, &record, sizeof(record));
        s.ramps.uses.push(DrawStreamRampUse{.at = at, .ramp = ramp});
        patch(at, ramp, true);
    }
    // Its Image paints' records name their images where this frame's stream holds them, and so do its groups' keys,
    // through what each image of the last frame became.
    const DrawStreamImages& priorImages = s.prior.images;
    RawArray<uint32_t>& images = s.imageScratch;
    images.clear();
    for (uint32_t i = 0; i < f.imageUseCount; ++i) {
        const DrawStreamImageUse& use = priorImages.uses.data[f.firstImageUse + i];
        const uint32_t image = addImage(s.images, priorImages.images.data[use.image]);
        const uint32_t at = use.at + moved;
        prMemCopy(s.shapes.data + at + offsetof(PrDrawStreamSampleRecord, texture), &image, sizeof(image));
        s.images.uses.push(DrawStreamImageUse{.at = at, .image = image});
        patch(at, image, false);
        images.push(use.image);
        images.push(image);
    }
    auto imageKey = [&](uint32_t key) {
        if (key == 0 || (key & kPrDrawStreamKeySlot) != 0)
            return key;
        for (uint32_t k = 0; k < images.count; k += 2) {
            if (images.data[k] == key - 1)
                return images.data[k + 1] + 1;
        }
        return key;
    };
    // Its groups join this frame's runs as they would if its list were walked anew.
    s.quads.count = quadAt;
    for (uint32_t i = 0; i < f.groupCount; ++i) {
        const DrawStreamGroup& g = s.prior.groups.data[f.firstGroup + i];
        s.quads.count += g.count;
        watched(s, g.box);
        DrawStreamGroup& gathered = s.passes.data[s.pass].gathered;
        gathered = g;
        gathered.klass.keys.paint = imageKey(g.klass.keys.paint);
        gathered.first = s.quads.count - g.count;
        close(s);
    }
    s.pages |= f.pages;
    s.fragmentPages = f.pages;
    drawStreamFragmentAdd(s, f.key, mark, f.draws, f.stamp);
}

} // namespace pr_impl

using namespace pr_impl;

void prDrawStreamPass(const PrDrawStream* stream, uint32_t pass, PrDrawStreamPassData* out) {
    const DrawStream& s = *stream;
    const DrawStreamPass& p = s.passes.data[pass];
    const DrawStreamPassIndex& x = passIndex(s, pass);
    *out = PrDrawStreamPassData{
        .runs = x.runs.data,
        .runCount = x.runs.count,
        .instanceCount = p.count,
        .instanceBytes = x.instanceBytes,
        .recordBytes = p.recordLo < p.recordHi ? p.recordHi - p.recordLo : 0,
        .recordBase = p.recordLo < p.recordHi ? p.recordLo : 0,
        .tiles = s.tiles.data + p.tileLo,
        .tileCount = p.tileHi - p.tileLo,
        .cellCount = x.cells.count,
        .cells = x.cells.data,
        .images = x.images.data,
        .imageCount = x.images.count,
        .rampCount = x.ramps.count,
        .ramps = x.ramps.data,
        .rampPieceCount = x.rampPieceCount,
        .rampColorCount = x.rampColorCount,
        .bounds = p.bounds,
        .slots = x.slots.data,
        .slotCount = x.slots.count,
    };
}

const PrDrawStreamImage* prDrawStreamImage(const PrDrawStream* stream, uint32_t image) {
    return &stream->images.images.data[image];
}

const PrDrawRampTable* prDrawStreamRampTable(const PrDrawStream* stream, uint32_t ramp) {
    return stream->ramps.ramps.data[ramp].table;
}

PrColor prDrawStreamRampColor(const PrDrawStream* stream, uint32_t ramp, float t) {
    // That of the piece that holds `t` (prDrawRampColor), which it finds among those of `t`'s cell of the ramp's table,
    // so a stop that changes color abruptly stays exact.
    constexpr uint32_t steps = kPrDrawPlanRampSteps;
    const DrawStreamRamps& ramps = stream->ramps;
    const DrawStreamRamp& r = ramps.ramps.data[ramp];
    const float at = t * float(steps);
    const uint32_t step = at > 0 ? (at < float(steps - 1) ? uint32_t(at) : steps - 1) : 0;
    const uint32_t* cell = r.table->cells[t < 0 ? steps : t > 1 ? steps + 1 : step];
    const PrDrawRampPiece* pieces = ramps.pieces.data + r.firstPiece;
    const uint32_t k = prDrawRampPieceAt(pieces + cell[0], cell[1] - cell[0] + 1, t, 0) + cell[0];
    return prDrawRampColor(&pieces[k], ramps.colors.data + r.firstColor, t);
}

uint32_t prDrawStreamInstanceBytes(PrDrawStreamProgram program) {
    return instanceBytes(program);
}

void prDrawStreamInstanceRead(PrDrawStreamProgram program, const uint8_t* at, PrDrawStreamInstanceQuad* out) {
    // What a form leaves out is as an instance of no paint and no other cover has it.
    switch (program) {
        case PrDrawStreamProgram_Solid: {
            const PrDrawStreamInstanceSolid& n = *reinterpret_cast<const PrDrawStreamInstanceSolid*>(at);
            *out = PrDrawStreamInstanceQuad{.lo = n.lo, .hi = n.hi, .color = n.color, .cover = 1};
            return;
        }
        case PrDrawStreamProgram_Glyph: {
            const PrDrawStreamInstanceGlyph& n = *reinterpret_cast<const PrDrawStreamInstanceGlyph*>(at);
            *out = PrDrawStreamInstanceQuad{.lo = n.lo, .hi = n.hi, .color = n.color, .covers = {n.cover}, .cover = 1};
            return;
        }
        case PrDrawStreamProgram_Image: {
            const PrDrawStreamInstanceImage& n = *reinterpret_cast<const PrDrawStreamInstanceImage*>(at);
            *out = PrDrawStreamInstanceQuad{
                .lo = n.lo,
                .hi = n.hi,
                .color = n.color,
                .paint = n.paint,
                .paintAt = n.paintAt,
                .cover = 1,
            };
            return;
        }
        default: *out = *reinterpret_cast<const PrDrawStreamInstanceQuad*>(at);
    }
}

void prDrawStreamWriteInstances(const PrDrawStream* stream, uint32_t pass, uint32_t white,
        const uint32_t* PR_NULLABLE textures, uint8_t* out, uint32_t* firsts) {
    const DrawStream& s = *stream;
    const DrawStreamPass& p = s.passes.data[pass];
    const DrawStreamPassIndex& x = passIndex(s, pass);
    // Each run's instances from a multiple of 16 bytes, its groups' in the order that they joined it.
    uint32_t at = 0;
    for (uint32_t k = 0; k < x.runs.count; ++k) {
        const uint32_t size = x.runs.data[k].count * instanceBytes(x.runs.data[k].program);
        firsts[k] = at;
        const uint32_t end = alignUp(at + size, 16u);
        prMemZero(out + at + size, end - at - size);
        at = end;
    }
    // Each group's after those of its run's before it: `firsts` moves past each, and back to the run's first after.
    const PrDrawStreamCoverRef cell{
        .source = white,
        .kind = PrDrawStreamCover_Cell | 1u << kPrDrawStreamCoverAcrossShift | 1u << kPrDrawStreamCoverDownShift,
    };
    // A cell cover's texture and its extent in cells: a texture holds kPrDrawStreamTextureCells cells but the pass's
    // last.
    auto named = [&](PrDrawStreamCoverRef& c) {
        const uint32_t texture = c.source - 1;
        const uint32_t held = p.cellCount - texture * kPrDrawStreamTextureCells;
        const uint32_t across = held < kPrDrawStreamCellsAcross ? held : kPrDrawStreamCellsAcross;
        const uint32_t down =
            held < kPrDrawStreamTextureCells ? (held + across - 1) / across : kPrDrawStreamCellsAcross;
        c.kind |= across << kPrDrawStreamCoverAcrossShift | down << kPrDrawStreamCoverDownShift;
        if (textures != nullptr)
            c.source = textures[texture];
    };
    for (uint32_t k = p.groups.first; k != ~0u; k = s.groups.data[k].next) {
        const DrawStreamGroup& g = s.groups.data[k];
        const DrawStreamRunState& run = s.runs.data[g.run];
        const uint32_t bytes = instanceBytes(run.program);
        uint8_t* to = out + firsts[run.index];
        for (uint32_t n = 0; n < g.count; ++n) {
            PrDrawStreamInstanceQuad q = s.quads.data[g.first + n];
            if (g.white)
                q.covers[0] = cell;
            for (uint32_t i = 0; i < kPrDrawStreamCovers; ++i) {
                if ((g.klass.keys.covers[i] & kPrDrawStreamKeyImage) != 0)
                    named(q.covers[i]);
            }
            writeInstance(run.program, q, to + n * bytes);
        }
        firsts[run.index] += g.count * bytes;
    }
    for (uint32_t k = 0; k < x.runs.count; ++k)
        firsts[k] -= x.runs.data[k].count * instanceBytes(x.runs.data[k].program);
}

void prDrawStreamWriteRecords(const PrDrawStream* stream, uint32_t pass, const PrDrawStreamImagePlace* PR_NULLABLE images,
        const uint32_t* PR_NULLABLE ramps, uint8_t* out) {
    const DrawStream& s = *stream;
    const DrawStreamPass& p = s.passes.data[pass];
    const DrawStreamPassIndex& x = passIndex(s, pass);
    if (p.recordLo >= p.recordHi)
        return;
    prMemCopy(out, s.shapes.data + p.recordLo, p.recordHi - p.recordLo);
    // Its paints' records name the pass's images and ramps.
    for (uint32_t k = p.patches.first; k != ~0u; k = s.patches.data[k].next) {
        const DrawStreamPatch& patch = s.patches.data[k];
        uint8_t* record = out + (patch.at - p.recordLo);
        if (!patch.ramp) {
            const uint32_t local = placeOf(x.images.data, x.images.count, patch.item);
            if (images == nullptr) {
                prMemCopy(record + kPrDrawStreamSampleTexture, &local, sizeof(local));
                continue;
            }
            // Its points, from 0 to 1 of the image, mapped to the part of the texture that holds it: each of the
            // homogeneous point and its changes scales by the part's extent and moves by its origin times its third
            // coordinate.
            const PrDrawStreamImagePlace& place = images[local];
            PrDrawStreamSampleRecord r;
            prMemCopy(&r, record, sizeof(r));
            const PrRect& part = place.rect;
            float* const points[3] = {r.uv, r.dx, r.dy};
            for (float* v : points) {
                v[0] = part.left * v[2] + prRectWidth(part) * v[0];
                v[1] = part.top * v[2] + prRectHeight(part) * v[1];
            }
            r.texture = place.texture;
            if (place.straight)
                r.flags |= kPrDrawStreamSampleStraight;
            prMemCopy(record, &r, sizeof(r));
        } else {
            const uint32_t local = placeOf(x.ramps.data, x.ramps.count, patch.item);
            const uint32_t named = ramps != nullptr ? ramps[local] : local;
            prMemCopy(record + offsetof(PrDrawStreamRampRecord, ramp), &named, sizeof(named));
            prMemCopy(record + offsetof(PrDrawStreamRampRecord, pieces), &x.rampPieces.data[local], sizeof(uint32_t));
        }
    }
}

void prDrawStreamWriteRamps(const PrDrawStream* stream, uint32_t pass, PrDrawRampPiece* PR_NULLABLE pieces,
        PrColor16* PR_NULLABLE colors) {
    const DrawStream& s = *stream;
    const DrawStreamPassIndex& x = passIndex(s, pass);
    const DrawStreamRamps& ramps = s.ramps;
    uint32_t color = 0;
    for (uint32_t k = 0; k < x.ramps.count; ++k) {
        const DrawStreamRamp& r = ramps.ramps.data[x.ramps.data[k]];
        for (uint32_t i = 0; i < r.pieceCount; ++i) {
            PrDrawRampPiece piece = ramps.pieces.data[r.firstPiece + i];
            piece.first += color;
            *pieces++ = piece;
        }
        for (uint32_t i = 0; i < r.colorCount; ++i)
            *colors++ = prColor16FromColor(ramps.colors.data[r.firstColor + i]);
        color += r.colorCount;
    }
}

uint32_t prDrawStreamCoverBytes(PrDrawStreamCoverRef cover) {
    return coverBytes(cover);
}

uint32_t prDrawStreamPaintBytes(PrDrawStreamPaintForm paint) {
    return paintBytes(paint);
}

void prDrawStreamTileCoverage(const float* tile, uint32_t height, bool evenOdd, float* out) {
    constexpr uint32_t kSide = kPrDrawStreamTileSide;
    const uint32_t count = uint32_t(tile[0]);
    const float* segments = tile + 1 + height;
    float carried[kSide * (kSide + 1)];
    prMemZero(out, sizeof(float) * kSide * height);
    prMemZero(carried, sizeof(float) * (kSide + 1) * height);
    for (uint32_t i = 0; i < count; ++i) {
        const float* s = segments + i * 4;
        const float top = prF32Min(s[1], s[3]);
        const float bottom = prF32Max(s[1], s[3]);
        if (!(bottom > top))
            continue;
        const float slope = (s[2] - s[0]) / (s[3] - s[1]);
        const float dir = s[3] > s[1] ? 1.0f : -1.0f;
        const uint32_t first = uint32_t(prF32Clamp(prF32Floor(top), 0, float(height)));
        const uint32_t end = uint32_t(prF32Clamp(prF32Ceil(bottom), 0, float(height)));
        for (uint32_t y = first; y < end; ++y) {
            float row = float(y);
            float y0 = prF32Max(top, row);
            float y1 = prF32Min(bottom, row + 1);
            if (y1 <= y0)
                continue;
            float xa = s[0] + (y0 - s[1]) * slope;
            float xb = s[0] + (y1 - s[1]) * slope;
            float winding = dir * (y1 - y0);
            // The pixels from the one that holds the span's left end through the one that holds its right end: those
            // left of them it adds nothing to, and those right of them its whole winding.
            float lo = prF32Floor(prF32Min(xa, xb));
            float hi = prF32Floor(prF32Max(xa, xb)) + 1;
            uint32_t from = uint32_t(prF32Clamp(lo, 0, float(kSide)));
            uint32_t to = uint32_t(prF32Clamp(hi, 0, float(kSide)));
            for (uint32_t x = from; x < to; ++x)
                out[y * kSide + x] += winding * rightOf(xa, xb, float(x));
            carried[y * (kSide + 1) + to] += winding;
        }
    }
    for (uint32_t y = 0; y < height; ++y) {
        float sum = tile[1 + y];
        for (uint32_t x = 0; x < kSide; ++x) {
            sum += carried[y * (kSide + 1) + x];
            float m = prF32Abs(out[y * kSide + x] + sum);
            if (evenOdd) {
                m -= 2 * prF32Floor(m / 2);
                m = m > 1 ? 2 - m : m;
            }
            out[y * kPrDrawStreamTileSide + x] = prF32Min(m, 1);
        }
    }
}
