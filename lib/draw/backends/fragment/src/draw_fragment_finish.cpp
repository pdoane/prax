// The fragment builder's work on a frame once the walk has finished it: the order in which its passes run, the small
// layers that share atlases, the instances that later opaque instances hide, the order of each pass's instances by
// class, and the passes that use each layer.

#include "draw/backends/fragment/src/draw_fragment_finish.h"

#include "pr/float.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/raw_array.h"
#include "pr/rect_pack.h"
#include "pr/sort.h"

namespace pr_impl {

namespace {

// The most texels of a layer that shares an atlas with other layers (FragmentAtlas). A layer that shares saves the
// device about the cost of a pass, some twenty microseconds in a steady stream of frames, whatever its size, and costs
// memory for its size: an atlas holds all of its layers at once, where layers of their own take textures that earlier
// layers of the frame gave back. Twenty blurred groups of up to 40K texels each save 30 to 70 microseconds a group for
// about twice the memory, and the saving falls past this bound, to 8 microseconds a group at 130K texels.
constexpr uint64_t kSharedLayerMaxTexels = 256 * 256;

// The texels of a layer, which an atlas holds one kind of.
enum : uint8_t {
    ShareKind_Bytes,            // 8 bits a channel
    ShareKind_Halves,           // half floats (FragmentLayer::precise)
    ShareKind_Alpha,            // one channel of half floats (FragmentLayer::single)
};
typedef uint8_t ShareKind;

// What fragmentShareLayers knows of a pass, at its place in the order that the passes closed.
struct SharePlace {
    uint32_t pass;              // its index in the frame's passes
    uint32_t level;             // its depth in the chains of moved passes that read one another, from zero
    uint32_t until;             // the place before which it runs (fragmentShareLayers)
    ShareKind kind;             // the texels of its layer
    bool moves;
    bool shares;
};

// A layer that the pass at a place reads.
struct ShareRead {
    uint32_t place;
    uint32_t layer;             // its index in the frame's layers
};

// The scratch of fragmentShareLayers.
struct ShareScratch {
    RawArray<uint32_t> place;           // by pass
    RawArray<uint32_t> writers;         // the passes that draw into each layer, by layer
    RawArray<uint32_t> lastWriter;      // the place of the last of them, by layer
    RawArray<bool> sampled;             // whether an Image paint samples the layer, by layer
    RawArray<ShareRead> reads;
    RawArray<uint32_t> readStarts;      // the first of `reads` at each place, by place, and their count after the last
    RawArray<SharePlace> places;
    RawArray<uint32_t> moved;           // the places of the passes that move, in the order that they run
    RawArray<uint32_t> order;           // the passes in their new order

    void reset() {
        place.reset();
        writers.reset();
        lastWriter.reset();
        sampled.reset();
        reads.reset();
        readStarts.reset();
        places.reset();
        moved.reset();
        order.reset();
    }
};

// The most opaque rectangles that fragmentTrimHidden holds while it sweeps back over a pass. It keeps the largest.
constexpr uint32_t kTrimOccluders = 8;

// The fewest target pixels that an added piece must save. A piece is an instance, which costs more than a few pixels.
constexpr uint64_t kTrimMinSavedPerPiece = 16384;

// The fewest target pixels of an opaque rectangle that fragmentTrimHidden keeps to hide others with. The shading it can
// save is in large rectangles, such as backgrounds, and a sweep over many small rectangles then tests none.
constexpr uint64_t kTrimMinOccluder = 16384;

// Writes the target pixels of an instance that covers each pixel of a box of target pixels to `out`, and returns true,
// if it is a Solid or Rect instance over such a box: its transform moves by whole pixels, and its bounds are whole
// pixels. Rect coverage takes each pixel's area from its record, so any part of the box covers what it covers whole.
bool trimBox(const FragmentInstance& n, PrIRect* out) {
    uint32_t coverage = n.flags & FragmentInstanceFlag_Coverage;
    if (coverage != FragmentCoverage_Solid && coverage != FragmentCoverage_Rect)
        return false;
    const PrAffine2& t = n.transform;
    const PrRect& b = n.bounds;
    if (t.a != 1 || t.b != 0 || t.c != 0 || t.d != 1 || t.e != prF32Round(t.e) || t.f != prF32Round(t.f) ||
            b.left != prF32Round(b.left) || b.top != prF32Round(b.top) || b.right != prF32Round(b.right) ||
            b.bottom != prF32Round(b.bottom) || !(prF32Abs(t.e) < 1e7f && prF32Abs(t.f) < 1e7f))
        return false;
    *out = PrIRect{int32_t(b.left + t.e), int32_t(b.top + t.f), int32_t(b.right + t.e), int32_t(b.bottom + t.f)};
    return !prIRectIsEmpty(*out);
}

// Returns the target pixels that the instance, whose box is `box` (trimBox), paints opaque over whatever lies beneath,
// or an empty rectangle. Those are the pixels that it covers whole, within its clip's rectangle, with a color of alpha
// one composited source-over. An instance with a paint record does not count: a record is there because the color alone
// does not paint the instance.
PrIRect trimOpaque(const FragmentFrameStorage& b, const FragmentInstance& n, PrIRect box) {
    constexpr FragmentInstanceFlags kNotOver =
        FragmentInstanceFlag_ReadsDestination | FragmentInstanceFlag_Writes | FragmentInstanceFlag_Adds;
    if (n.paint != 0 || (n.flags & kNotOver) != 0 || PrColor(n.color).a < 1)
        return PrIRect{};
    PrIRect whole = box;
    if ((n.flags & FragmentInstanceFlag_Coverage) == FragmentCoverage_Rect) {
        const float* r = b.values.data + n.data;
        whole = prIRectIntersect(whole, prIRectRoundIn(PrRect{r[0], r[1], r[2], r[3]}));
    }
    if (n.clip != 0) {
        const FragmentClip& clip = b.clips.data[n.clip - 1];
        if (clip.shapeCount != 0 || clip.mask != 0)
            return PrIRect{};
        whole = prIRectIntersect(whole, prIRectRoundIn(clip.rect));
    }
    return whole;
}

// Writes the parts of `a` outside `b` to `out`, at most four, and returns their number.
uint32_t trimSubtract(PrIRect a, PrIRect b, PrIRect out[4]) {
    PrIRect cut = prIRectIntersect(a, b);
    if (prIRectIsEmpty(cut)) {
        out[0] = a;
        return 1;
    }
    uint32_t count = 0;
    if (cut.top > a.top)
        out[count++] = PrIRect{a.left, a.top, a.right, cut.top};
    if (cut.bottom < a.bottom)
        out[count++] = PrIRect{a.left, cut.bottom, a.right, a.bottom};
    if (cut.left > a.left)
        out[count++] = PrIRect{a.left, cut.top, cut.left, cut.bottom};
    if (cut.right < a.right)
        out[count++] = PrIRect{cut.right, cut.top, a.right, cut.bottom};
    return count;
}

uint64_t trimArea(PrIRect r) {
    return prIRectIsEmpty(r) ? 0 : uint64_t(prIRectWidth(r)) * prIRectHeight(r);
}

// The most runs that an instance looks back over for a run of its class (fragmentOrderClasses). Ordering costs time
// linear in it for each instance.
constexpr uint32_t kClassWindow = 16;

} // namespace

void fragmentShareLayers(FragmentWalk& w) {
    FragmentFrameStorage& b = *w.b;
    const uint32_t n = b.closed.count;
    if ((w.f->reference & PrDrawFragmentReferenceFlag_OwnLayers) != 0 || n < 3)
        return;
    const uint32_t layerCount = b.layers.count;
    ShareScratch t{};
    t.place.resize(b.passes.count);
    t.writers.resize(layerCount);
    t.lastWriter.resize(layerCount);
    t.sampled.resize(layerCount);
    for (uint32_t l = 0; l < layerCount; ++l) {
        t.writers.data[l] = 0;
        t.lastWriter.data[l] = 0;
        t.sampled.data[l] = false;
    }
    for (uint32_t k = 0; k < n; ++k) {
        const FragmentPass& p = b.passes.data[b.closed.data[k]];
        t.place.data[b.closed.data[k]] = k;
        const uint32_t drawn[2] = {p.layer, p.copy};
        for (uint32_t layer : drawn) {
            if (layer == 0)
                continue;
            ++t.writers.data[layer - 1];
            t.lastWriter.data[layer - 1] = k;
        }
    }
    // The layers that each place reads: through the entries that its instances' records and its filter name, each with
    // the entries that it stacks on, and its snapshot.
    auto readEntry = [&](uint32_t k, uint32_t entry, bool image) {
        for (; entry != 0 && entry <= b.textures.count; entry = b.textures.data[entry - 1].under) {
            const FragmentTexture& e = b.textures.data[entry - 1];
            if (e.hostTexture != 0)
                continue;
            uint32_t at = fragmentLayerIndex(w, e.texture);
            if (at == kHashMissing)
                continue;
            t.reads.push(ShareRead{k, at});
            if (image)
                t.sampled.data[at] = true;
        }
    };
    for (uint32_t i = 0; i < b.instances.count; ++i) {
        const FragmentInstance& instance = b.instances.data[i];
        uint32_t k = t.place.data[b.instancePasses.data[i]];
        if (instance.paint != 0) {
            const FragmentPaint& r = b.paints.data[instance.paint - 1];
            readEntry(k, r.texture, r.kind == FragmentPaintKind_Image);
            readEntry(k, r.groupMaskTexture, false);
        }
        if (instance.clip != 0)
            readEntry(k, b.clips.data[instance.clip - 1].mask, false);
    }
    for (uint32_t k = 0; k < n; ++k) {
        const FragmentPass& p = b.passes.data[b.closed.data[k]];
        if (p.filter != 0) {
            for (uint32_t input : b.filters.data[p.filter - 1].inputs)
                readEntry(k, input, false);
        }
        if (p.snapshot != 0)
            t.reads.push(ShareRead{k, p.snapshot - 1});
    }
    sortItems(t.reads.span(), [](const ShareRead& a, const ShareRead& c) { return a.place < c.place; });
    t.readStarts.resize(n + 1);
    for (uint32_t k = 0, r = 0; k <= n; ++k) {
        while (r < t.reads.count && t.reads.data[r].place < k)
            ++r;
        t.readStarts.data[k] = r;
    }
    // Which passes move, and which of their layers share. A pass moves if it alone draws its layer, clearing it first,
    // and every layer that it reads is complete before it.
    t.places.resize(n);
    for (uint32_t k = 0; k < n; ++k) {
        const FragmentPass& p = b.passes.data[b.closed.data[k]];
        SharePlace& s = t.places.data[k];
        s = SharePlace{.pass = b.closed.data[k], .until = n};
        if (p.layer == 0 || !p.clear || p.beneath || p.mipmaps || p.copy != 0 || p.snapshot != 0 ||
                t.writers.data[p.layer - 1] != 1 || p.layer == b.beneath)
            continue;
        const FragmentLayer& l = b.layers.data[p.layer - 1];
        if (l.hostTexture != 0)
            continue;
        bool complete = true;
        for (uint32_t r = t.readStarts.data[k]; r < t.readStarts.data[k + 1] && complete; ++r) {
            uint32_t read = t.reads.data[r].layer;
            complete = read + 1 != p.layer && (t.writers.data[read] == 0 || t.lastWriter.data[read] < k);
        }
        if (!complete)
            continue;
        s.kind = l.single ? ShareKind_Alpha : l.precise ? ShareKind_Halves : ShareKind_Bytes;
        uint64_t texels = uint64_t(l.extent.x) * l.extent.y;
        uint32_t most = kFragmentAtlasSize - 2 * uint32_t(kFragmentBoxGutter);
        s.shares = !l.kept && !l.exact && !l.mipmapped && !t.sampled.data[p.layer - 1] && texels != 0 &&
            texels <= kSharedLayerMaxTexels && l.extent.x <= most && l.extent.y <= most;
        // A moved pass is one deeper than the deepest moved pass whose layer it reads. A pass whose layer does not
        // share moves only to follow such a pass, since moving it later only keeps its layer longer.
        bool follows = false;
        for (uint32_t r = t.readStarts.data[k]; r < t.readStarts.data[k + 1]; ++r) {
            uint32_t read = t.reads.data[r].layer;
            if (t.writers.data[read] == 1 && t.places.data[t.lastWriter.data[read]].moves) {
                uint32_t below = t.places.data[t.lastWriter.data[read]].level + 1;
                s.level = below > s.level ? below : s.level;
                follows = true;
            }
        }
        s.moves = s.shares || follows;
    }
    // A moved pass runs before the first pass that reads its layer and stays in place, and before the place where any
    // moved pass that reads its layer runs. Readers come later, so a backward sweep settles each reader first.
    for (uint32_t k = n; k-- > 0;) {
        uint32_t until = t.places.data[k].moves ? t.places.data[k].until : k;
        for (uint32_t r = t.readStarts.data[k]; r < t.readStarts.data[k + 1]; ++r) {
            uint32_t read = t.reads.data[r].layer;
            if (t.writers.data[read] != 1)
                continue;
            SharePlace& writer = t.places.data[t.lastWriter.data[read]];
            if (writer.moves && t.lastWriter.data[read] < k && until < writer.until)
                writer.until = until;
        }
    }
    // The moved passes by where they run, then by depth, by their texels, those that share first, and by their places.
    for (uint32_t k = 0; k < n; ++k) {
        if (t.places.data[k].moves)
            t.moved.push(k);
    }
    sortItems(t.moved.span(), [&](uint32_t a, uint32_t c) {
        const SharePlace& x = t.places.data[a];
        const SharePlace& y = t.places.data[c];
        if (x.until != y.until)
            return x.until < y.until;
        if (x.level != y.level)
            return x.level < y.level;
        if (x.kind != y.kind)
            return x.kind < y.kind;
        if (x.shares != y.shares)
            return x.shares;
        return a < c;
    });
    auto layerAt = [&](uint32_t k) -> FragmentLayer& {
        return b.layers.data[b.passes.data[t.places.data[k].pass].layer - 1];
    };
    auto sameRun = [&](uint32_t a, uint32_t c) {
        const SharePlace& x = t.places.data[a];
        const SharePlace& y = t.places.data[c];
        return x.until == y.until && x.level == y.level && x.kind == y.kind && x.shares == y.shares;
    };
    // Each run of moved passes that share, at one place, of one depth and of one kind, packs its layers into atlases,
    // tallest first. Their passes follow the order in which they were packed, so that each atlas's are consecutive.
    t.order.reserve(n);
    uint32_t next = 0;
    auto emitMoved = [&](uint32_t before) {
        while (next < t.moved.count && t.places.data[t.moved.data[next]].until == before) {
            uint32_t end = next + 1;
            while (end < t.moved.count && sameRun(t.moved.data[next], t.moved.data[end]))
                ++end;
            if (!t.places.data[t.moved.data[next]].shares || end - next < 2) {
                for (uint32_t m = next; m < end; ++m)
                    t.order.push(b.closed.data[t.moved.data[m]]);
                next = end;
                continue;
            }
            sortItems(Span<uint32_t>{t.moved.data + next, end - next}, [&](uint32_t a, uint32_t c) {
                if (layerAt(a).extent.y != layerAt(c).extent.y)
                    return layerAt(a).extent.y > layerAt(c).extent.y;
                return a < c;
            });
            for (uint32_t at = next; at < end;) {
                prRectPackClear(w.f->boxes);
                uint32_t atlas = b.atlases.count + 1;
                PrUVec2 extent{0, 0};
                uint32_t packed = at;
                for (; packed < end; ++packed) {
                    FragmentLayer& l = layerAt(t.moved.data[packed]);
                    PrIRect box{};
                    if (!prRectPackPlace(w.f->boxes, l.extent, &box))
                        break;
                    l.atlas = atlas;
                    l.at = PrIVec2{box.left, box.top};
                    uint32_t right = uint32_t(box.right + kFragmentBoxGutter);
                    extent.x = right > extent.x ? right : extent.x;
                    t.order.push(b.closed.data[t.moved.data[packed]]);
                }
                extent.y = prRectPackInfo(w.f->boxes).height;
                const FragmentLayer& l = layerAt(t.moved.data[at]);
                b.atlases.push(FragmentAtlas{
                    .texture = ++w.f->nextTexture,
                    .extent = extent,
                    .precise = l.precise,
                    .single = l.single,
                });
                at = packed;
            }
            next = end;
        }
    };
    for (uint32_t k = 0; k < n; ++k) {
        if (t.places.data[k].moves)
            continue;
        emitMoved(k);
        t.order.push(b.closed.data[k]);
    }
    emitMoved(n);
    PR_ASSERT(t.order.count == n);
    prMemCopy(b.closed.data, t.order.data, sizeof(uint32_t) * n);
    // The entries of shared layers read their boxes.
    for (FragmentTexture& e : b.textures) {
        if (e.hostTexture != 0)
            continue;
        uint32_t at = fragmentLayerIndex(w, e.texture);
        if (at != kHashMissing && b.layers.data[at].atlas != 0) {
            e.at = b.layers.data[at].at;
            e.reach = FragmentReach_Box;
        }
    }
    t.reset();
}

void fragmentOrderPasses(FragmentWalk& w) {
    FragmentFrameStorage& b = *w.b;
    PR_ASSERT(b.closed.count == b.passes.count && "every pass closes once");
    // The first instance of each pass, by pass, as the instances are sorted into it.
    RawArray<uint32_t> starts;
    starts.resize(b.passes.count);
    b.ordered.clear();
    uint32_t next = 0;
    for (uint32_t c : b.closed) {
        FragmentPass pass = b.passes.data[c];
        pass.first = next;
        starts.data[c] = next;
        next += pass.count;
        bool idle = pass.count == 0 && !pass.clear && !pass.beneath && !pass.mipmaps && pass.copy == 0;
        if (!idle)
            b.ordered.push(pass);
    }
    b.sorted.resize(b.instances.count);
    for (uint32_t i = 0; i < b.instances.count; ++i)
        b.sorted.data[starts.data[b.instancePasses.data[i]]++] = b.instances.data[i];
    RawArray<FragmentInstance> instances = b.instances;
    b.instances = b.sorted;
    b.sorted = instances;
    RawArray<FragmentPass> passes = b.passes;
    b.passes = b.ordered;
    b.ordered = passes;
    starts.reset();
}

void fragmentTrimHidden(FragmentWalk& w) {
    FragmentFrameStorage& b = *w.b;
    if ((w.f->reference & PrDrawFragmentReferenceFlag_WholeQuads) != 0)
        return;
    // The instances to leave out or cut, by their index, from the last to the first within each pass.
    RawArray<FragmentTrimChange> changes;
    for (uint32_t p = 0; p < b.passes.count; ++p) {
        const FragmentPass& pass = b.passes.data[p];
        if (pass.filter != 0 || pass.count < 2)
            continue;
        const FragmentInstance* instances = b.instances.data + pass.first;
        PrIRect occluders[kTrimOccluders];
        uint32_t occluderCount = 0;
        for (uint32_t k = pass.count; k-- > 0;) {
            const FragmentInstance& n = instances[k];
            if ((n.flags & (FragmentInstanceFlag_ReadsDestination | FragmentInstanceFlag_Writes)) != 0) {
                occluderCount = 0;
                continue;
            }
            PrIRect box{};
            if (!trimBox(n, &box))
                continue;
            if (occluderCount != 0) {
                FragmentTrimChange change{.instance = pass.first + k, .count = 1, .pieces = {box}};
                for (uint32_t o = 0; o < occluderCount && change.count != 0; ++o) {
                    PrIRect next[kFragmentTrimMaxPieces * 4];
                    uint32_t nextCount = 0;
                    uint64_t before = 0;
                    for (uint32_t i = 0; i < change.count; ++i) {
                        before += trimArea(change.pieces[i]);
                        nextCount += trimSubtract(change.pieces[i], occluders[o], next + nextCount);
                    }
                    uint64_t after = 0;
                    for (uint32_t i = 0; i < nextCount; ++i)
                        after += trimArea(next[i]);
                    // An occluder that adds pieces must save enough pixels for each.
                    bool worth = nextCount <= change.count || (nextCount <= kFragmentTrimMaxPieces &&
                        before - after >= kTrimMinSavedPerPiece * (nextCount - change.count));
                    if (after < before && worth) {
                        prMemCopy(change.pieces, next, sizeof(PrIRect) * nextCount);
                        change.count = nextCount;
                    }
                }
                bool same = change.count == 1 && change.pieces[0].left == box.left && change.pieces[0].top == box.top &&
                    change.pieces[0].right == box.right && change.pieces[0].bottom == box.bottom;
                if (!same)
                    changes.push(change);
            }
            PrIRect opaque = trimOpaque(b, n, box);
            if (trimArea(opaque) < kTrimMinOccluder)
                continue;
            // Keeps the largest occluders.
            uint32_t at = occluderCount;
            if (occluderCount == kTrimOccluders) {
                at = 0;
                for (uint32_t o = 1; o < occluderCount; ++o) {
                    if (trimArea(occluders[o]) < trimArea(occluders[at]))
                        at = o;
                }
                if (trimArea(occluders[at]) >= trimArea(opaque))
                    continue;
            } else {
                ++occluderCount;
            }
            occluders[at] = opaque;
        }
    }
    if (changes.count == 0)
        return;
    // Rewrites the instances with the changes, which run from the last instance of each pass to its first.
    RawArray<FragmentInstance>& out = b.sorted;
    out.clear();
    out.reserve(b.instances.count + changes.count * (kFragmentTrimMaxPieces - 1));
    uint32_t pending = 0;               // the changes of passes before the one in hand
    for (uint32_t p = 0; p < b.passes.count; ++p) {
        FragmentPass& pass = b.passes.data[p];
        uint32_t first = out.count;
        uint32_t end = pending;
        while (end < changes.count && changes.data[end].instance < pass.first + pass.count)
            ++end;
        uint32_t next = end;            // the pass's changes, taken from the last pushed, which is the first instance
        for (uint32_t k = pass.first; k < pass.first + pass.count; ++k) {
            const FragmentInstance& n = b.instances.data[k];
            if (next == pending || changes.data[next - 1].instance != k) {
                out.push(n);
                continue;
            }
            const FragmentTrimChange& change = changes.data[--next];
            if (change.count == 0) {
                ++b.hiddenInstances;
                continue;
            }
            ++b.cutInstances;
            for (uint32_t i = 0; i < change.count; ++i) {
                FragmentInstance cut = n;
                const PrIRect& r = change.pieces[i];
                cut.bounds = PrRect{
                    float(r.left) - n.transform.e, float(r.top) - n.transform.f,
                    float(r.right) - n.transform.e, float(r.bottom) - n.transform.f,
                };
                // A piece of an opaque instance stays opaque only if it is as large as the class asks.
                if (fragmentInstanceClass(cut) == FragmentClass_Opaque) {
                    const FragmentClip* clip = cut.clip != 0 ? &b.clips.data[cut.clip - 1] : nullptr;
                    FragmentClass c = fragmentInstanceIsOpaque(cut, clip) ? FragmentClass_Opaque : FragmentClass_Basic;
                    cut.flags = (cut.flags & ~uint32_t(FragmentInstanceFlag_Class)) | c << kFragmentClassShift;
                }
                out.push(cut);
            }
        }
        pending = end;
        pass.first = first;
        pass.count = out.count - first;
    }
    RawArray<FragmentInstance> instances = b.instances;
    b.instances = b.sorted;
    b.sorted = instances;
    changes.reset();
}

void fragmentOrderClasses(FragmentWalk& w, const FragmentFrame& frame) {
    FragmentFrameStorage& b = *w.b;
    RawArray<FragmentClassRun> runs;
    RawArray<uint32_t> next;            // the next instance of each instance's run, by instance of the pass
    constexpr FragmentInstanceFlags kFixed = FragmentInstanceFlag_ReadsDestination | FragmentInstanceFlag_Writes;
    for (uint32_t p = 0; p < b.passes.count; ++p) {
        const FragmentPass& pass = b.passes.data[p];
        if (pass.filter != 0 || pass.count < 2)
            continue;
        PrIRect surface{0, 0, int32_t(frame.extent.x), int32_t(frame.extent.y)};
        if (pass.layer != 0)
            surface = prIRectAt(b.layers.data[pass.layer - 1].origin, b.layers.data[pass.layer - 1].extent);
        FragmentInstance* instances = b.instances.data + pass.first;
        // Ordering only joins runs of one class, so a pass in which no class has two runs keeps its order: ordering it
        // could save no draw. Through slots, it also joins runs whose textures one draw binds, so only a pass of one
        // run is skipped. The check is one scan of the classes.
        bool gains = false;
        uint32_t seen = uint32_t(1) << fragmentInstanceBlend(instances[0]);
        FragmentSlotTextures bound = fragmentNoSlotTextures();
        if (w.f->slots)
            fragmentMergeSlotTextures(bound, fragmentInstanceTextures(&frame, instances[0]));
        for (uint32_t k = 1; k < pass.count && !gains; ++k) {
            uint32_t c = fragmentInstanceBlend(instances[k]);
            if (c == fragmentInstanceBlend(instances[k - 1])) {
                if (w.f->slots)
                    gains = !fragmentMergeSlotTextures(bound, fragmentInstanceTextures(&frame, instances[k]));
                continue;
            }
            gains = w.f->slots || (seen >> c & 1) != 0;
            seen |= uint32_t(1) << c;
        }
        if (!gains)
            continue;
        runs.clear();
        next.resize(pass.count);
        // The runs that an instance may join, newest last, as indices in `runs`.
        uint32_t window[kClassWindow];
        uint32_t open = 0;
        bool moved = false;         // whether an instance joined a run whose last instance is not the one before it
        for (uint32_t k = 0; k < pass.count; ++k) {
            const FragmentInstance& n = instances[k];
            next.data[k] = kArrayMissing;
            FragmentClass c = fragmentInstanceClass(n);
            bool adds = (n.flags & FragmentInstanceFlag_Adds) != 0;
            PrIRect box = fragmentInstancePixels(n, PrVec2{0, 0}, surface);
            if (n.clip != 0)
                box = prIRectIntersect(box, prIRectRoundOut(b.clips.data[n.clip - 1].rect));
            FragmentSlotTextures textures{};
            if (w.f->slots)
                textures = fragmentInstanceTextures(&frame, n);
            bool fixed = (n.flags & kFixed) != 0;
            if (fixed)
                open = 0;
            uint32_t joined = kArrayMissing;
            for (uint32_t j = open; j-- > 0 && joined == kArrayMissing;) {
                FragmentClassRun& run = runs.data[window[j]];
                if (run.instanceClass == c && run.adds == adds &&
                        (!w.f->slots || fragmentMergeSlotTextures(run.textures, textures)))
                    joined = window[j];
                else if (!prIRectIsEmpty(prIRectIntersect(run.bounds, box)))
                    break;
            }
            if (joined != kArrayMissing) {
                FragmentClassRun& run = runs.data[joined];
                moved = moved || run.last + 1 != k;
                next.data[run.last] = k;
                run.last = k;
                run.bounds = prIRectUnion(run.bounds, box);
                continue;
            }
            runs.push(FragmentClassRun{
                .instanceClass = c,
                .adds = adds,
                .bounds = box,
                .first = k,
                .last = k,
                .textures = textures,
            });
            if (fixed)
                continue;
            if (open == kClassWindow) {
                prMemMove(window, window + 1, sizeof(uint32_t) * (kClassWindow - 1));
                --open;
            }
            window[open++] = runs.count - 1;
        }
        if (!moved)
            continue;
        b.sorted.resize(pass.count);
        uint32_t at = 0;
        for (const FragmentClassRun& run : runs) {
            for (uint32_t m = run.first; m != kArrayMissing; m = next.data[m])
                b.sorted.data[at++] = instances[m];
        }
        prMemCopy(instances, b.sorted.data, sizeof(FragmentInstance) * pass.count);
    }
    runs.reset();
    next.reset();
}

void fragmentSpanLayers(FragmentWalk& w) {
    FragmentFrameStorage& b = *w.b;
    RawArray<FragmentLayer>& layers = b.layers;
    for (FragmentLayer& l : layers) {
        l.firstPass = kFragmentPassesEnd;
        l.lastPass = 0;
    }
    auto reach = [&](uint32_t layer, uint32_t pass) {
        FragmentLayer& l = layers.data[layer - 1];
        l.lastPass = pass > l.lastPass ? pass : l.lastPass;
    };
    for (uint32_t i = 0; i < b.passes.count; ++i) {
        const FragmentPass& p = b.passes.data[i];
        uint32_t drawn[2] = {p.layer, p.copy};
        for (uint32_t layer : drawn) {
            if (layer == 0)
                continue;
            FragmentLayer& l = layers.data[layer - 1];
            l.firstPass = i < l.firstPass ? i : l.firstPass;
            reach(layer, i);
        }
    }
    // The layer of each entry of the table, as its index plus one, or zero.
    RawArray<uint32_t> entryLayers;
    entryLayers.resize(b.textures.count);
    for (uint32_t t = 0; t < b.textures.count; ++t) {
        const FragmentTexture& e = b.textures.data[t];
        uint32_t layer = kHashMissing;
        if (e.hostTexture == 0)
            layer = fragmentLayerIndex(w, e.texture);
        entryLayers.data[t] = layer == kHashMissing ? 0 : layer + 1;
    }
    auto read = [&](uint32_t entry, uint32_t pass) {
        for (; entry != 0; entry = b.textures.data[entry - 1].under) {
            if (entryLayers.data[entry - 1] != 0)
                reach(entryLayers.data[entry - 1], pass);
        }
    };
    for (uint32_t i = 0; i < b.passes.count; ++i) {
        const FragmentPass& p = b.passes.data[i];
        uint32_t until = p.layer == 0 ? kFragmentPassesEnd : i;
        if (p.snapshot != 0)
            reach(p.snapshot, until);
        if (p.filter != 0) {
            for (uint32_t input : b.filters.data[p.filter - 1].inputs)
                read(input, until);
        }
        for (uint32_t k = p.first; k < p.first + p.count; ++k) {
            const FragmentInstance& n = b.instances.data[k];
            if (n.paint != 0) {
                read(b.paints.data[n.paint - 1].texture, until);
                read(b.paints.data[n.paint - 1].groupMaskTexture, until);
            }
            if (n.clip != 0)
                read(b.clips.data[n.clip - 1].mask, until);
        }
    }
    for (uint32_t i = 0; i < layers.count; ++i) {
        FragmentLayer& l = layers.data[i];
        if (l.firstPass == kFragmentPassesEnd || l.kept || l.hostTexture != 0 || l.mipmapped || i + 1 == b.beneath) {
            l.firstPass = 0;
            l.lastPass = kFragmentPassesEnd;
        }
    }
    // An atlas is in use from the first pass of its layers to the last that reads one of them.
    for (FragmentAtlas& a : b.atlases) {
        a.firstPass = kFragmentPassesEnd;
        a.lastPass = 0;
    }
    for (const FragmentLayer& l : layers) {
        if (l.atlas == 0)
            continue;
        FragmentAtlas& a = b.atlases.data[l.atlas - 1];
        a.firstPass = l.firstPass < a.firstPass ? l.firstPass : a.firstPass;
        a.lastPass = l.lastPass > a.lastPass ? l.lastPass : a.lastPass;
    }
    entryLayers.reset();
}

} // namespace pr_impl
