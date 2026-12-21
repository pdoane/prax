// Painting: the recordings of the boxes that have layers of their own, and the caches that hold them.

#include "layout/src/layout_paint.h"

#include "pr/alloc.h"
#include "pr/assert.h"
#include "pr/draw_commands.h"
#include "pr/draw_list.h"
#include "pr/float.h"
#include "pr/geom.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/mem.h"
#include "pr/memory.h"
#include "pr/sort.h"
#include "pr/string_ops.h"

#include "layout/src/layout_query.h"
#include "layout/src/layout_table.h"
#include "layout/src/layout_text_position.h"
#include "layout/src/layout_walk.h"

namespace pr_impl {

// The kind of content that a batch or a segment of a recording holds.
enum {
    LayoutPaintContent_Other,       // anything but outlines
    LayoutPaintContent_Outlines,    // outlines, which do not take the pointer (LayoutPaintRecording::outlines)
};
typedef uint8_t LayoutPaintContent;

// The storage that a recording's walk works in (LayoutPaintCache::scratch). The paint cache keeps it between
// recordings, emptied, so that recording allocates nothing once the storage has grown to what the recordings need.
struct LayoutPaintScratch {
    // The containers that the walk is in, innermost last. The containers around the chunk's box come first, then the
    // chunk's own containers. Each is named by its node (PaintRefKind_Container), or is the chunk's own space, the
    // space of the layer around it, or none.
    RawArray<LayoutPaintContainerRef> stack;

    // The containers whose content the open recordings record. Each belongs to the innermost recording that first
    // entered it, and records how many parts were open around it there and its index in that recording's containers.
    //
    // A box that only clips has a container for each of its fragments, which clips to that fragment's own padding box
    // (css-break-4/#break-decoration). Its fragments' containers are told apart by `piece`, the piece of the box that
    // the fragment is (LayoutContainerAt), and `key`, the fragment's clip in the chunk's space, which tells apart the
    // copies of a box that repeats and is zero for the other kinds of container. `opened` holds the fragment that the
    // walk entered last, which a reference to the container by node names if it names that piece, and `others` holds
    // the box's other fragments.
    struct Opened {
        LayoutNodeIndex node;
        uint32_t piece;
        PrLayoutRect key;
        uint32_t depth;
        uint32_t index;
    };
    RawArray<Opened> opened;
    HashIndex openedIndex;          // `opened` by node
    RawArray<Opened> others;

    // The columns of the table whose backgrounds gridBackgrounds is recording, in order. Each entry is a column box
    // with the column group around it, or a column group with no column boxes, with their rectangles.
    struct GridColumn {
        LayoutNodeIndex node;
        LayoutNodeIndex group;
        PrLayoutRect rect;
        PrLayoutRect groupRect;
    };
    RawArray<GridColumn> columns;

    // A part being recorded separately, to be cached: a block subtree, a run of a box's children, or a run of a list's
    // boxes. A part that places a box through a box outside it records the placed box's position separately from the
    // part, and is not cached. A run of a list's boxes checks the positions of its boxes when it is replayed, and is
    // not cached if one of the boxes it places is for the chunk to check.
    struct Subtree {
        const LayoutFragment* PR_NULLABLE fragment; // null for a run of a list
        LayoutPhase phase;
        uint32_t run;                  // 0 for the fragment's subtree, or 1 + the index of a run
        PrLayoutVec offset;            // in the chunk's space, which is its recording's origin
        LayoutPaintContainerRef entry; // the container the walk was in when it began
        LayoutPaintRecording recording;
        PrDrawList* PR_NULLABLE outerList; // the list the enclosing recording used when it began
        LayoutPaintContainerRef outerCurrent;
        PrLayoutVec outerOrigin;
        uint32_t commands;               // `commands` when it started
        uint32_t visits;                 // `visits` when it started
        LayoutPaintContent outerContent; // the kind of content that `outerList` holds
        bool placesOutside;

        // For a run of a list: its boxes, and the position of its first box in the viewport's content.
        const LayoutStackedBox* PR_NULLABLE boxes;
        uint32_t count;
        PrLayoutVec first;
    };
    RawArray<Subtree> subtrees;        // innermost last

    // The containers of a part being appended, as named by the recording it is appended to.
    RawArray<LayoutPaintContainerRef> mapped;

    // Scratch: the stretch along a text fragment's line that each of its highlights covers, in px, empty if it covers
    // none of it, and the cuts where a stretch starts or ends.
    struct HighlightStretch {
        float lo;
        float hi;
        uint32_t range;             // by index of the node's highlights
    };
    RawArray<HighlightStretch> highlightStretches;
    RawArray<uint32_t> highlightsReaching;
    RawArray<float> highlightCuts;

    // The text of the glyph runs of the fragment being recorded, for a paint that marks content: by glyph, the bytes of
    // the node's text that each glyph was shaped from, and the text and clusters of one run.
    RawArray<uint32_t> glyphStarts;
    RawArray<uint32_t> glyphEnds;
    RawArray<uint32_t> runClusters;
    RawArray<char> runText;
    RawArray<uint32_t> stopBytes;   // the bytes of the fragment's caret stops, in the text's order

    // By caret of the tree: the fragment that holds the caret, once Painter::caretsSearched is true.
    RawArray<const LayoutFragment*> caretFragments;

    // Empties the storage, keeping its memory.
    void clear() {
        stack.clear();
        opened.clear();
        openedIndex.clear();
        others.clear();
        columns.clear();
        subtrees.clear();
        mapped.clear();
        highlightStretches.clear();
        highlightsReaching.clear();
        highlightCuts.clear();
        glyphStarts.clear();
        glyphEnds.clear();
        runClusters.clear();
        runText.clear();
        stopBytes.clear();
        caretFragments.clear();
    }

    // Frees the storage.
    void reset() {
        stack.reset();
        opened.reset();
        openedIndex.reset();
        others.reset();
        columns.reset();
        subtrees.reset();
        mapped.reset();
        highlightStretches.reset();
        highlightsReaching.reset();
        highlightCuts.reset();
        glyphStarts.reset();
        glyphEnds.reset();
        runClusters.reset();
        runText.reset();
        stopBytes.reset();
        caretFragments.reset();
    }
};

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Recording cache

// Returns the index of the cached recording of `fragment`'s subtree for `phase`, or kHashMissing. Every recording of a
// fragment has the fragment's hash, so one probe sequence finds them all.
uint32_t subFind(const LayoutPaintCache& cache, const LayoutFragment* fragment, LayoutPhase phase) {
    return cache.subIndex.find(prHashPointer(fragment, 0), [&](uint32_t i) {
        const LayoutPaintSub& sub = cache.subs.data[i];
        return sub.fragment == fragment && sub.phase == phase;
    });
}

// Returns the hash of a run's key.
uint32_t runHash(LayoutNodeIndex node, uint32_t phase, uint32_t index) {
    uint64_t key = uint64_t(node) << 32 | uint64_t(index) << 8 | phase;
    return uint32_t(prHashBytes(nullptr, 0, key));
}

// Returns the index of the cached run `index` of the children of `node` for `phase`, or kHashMissing.
uint32_t runFind(const LayoutPaintCache& cache, LayoutNodeIndex node, LayoutPhase phase, uint32_t index) {
    return cache.runIndex.find(runHash(node, phase, index), [&](uint32_t i) {
        const LayoutPaintRun& run = cache.runs.data[i];
        return run.node == node && run.phase == phase && run.index == index;
    });
}

// Releases what a recording holds and empties it, keeping its storage.
void clearRecording(LayoutPaintRecording& recording) {
    for (uint32_t i = 0; i < recording.segments.count; ++i)
        prDrawListRelease(recording.segments.data[i].list);
    for (uint32_t i = 0; i < recording.pinned.count; ++i)
        prDrawListRelease(recording.pinned.data[i].pinning.mask);
    recording.segments.clear();
    recording.scrolls.clear();
    recording.layers.clear();
    recording.slots.clear();
    recording.regions.clear();
    recording.lists.clear();
    recording.pinned.clear();
    recording.outlines.clear();
    recording.taken.clear();
    recording.raised.clear();
    recording.boxes.clear();
}

// Releases what a recording holds and frees its storage.
void resetRecording(LayoutPaintRecording& recording) {
    clearRecording(recording);
    recording.segments.reset();
    recording.scrolls.reset();
    recording.layers.reset();
    recording.slots.reset();
    recording.regions.reset();
    recording.lists.reset();
    recording.pinned.reset();
    recording.outlines.reset();
    recording.taken.reset();
    recording.raised.reset();
    recording.boxes.reset();
}

// The most emptied recordings that the cache keeps for parts to take their storage from (LayoutPaintCache::spare).
constexpr uint32_t kPaintSpareRecordings = 64;

// Empties a recording that the cache no longer holds, and keeps its storage for a part to take, unless the cache keeps
// enough already.
void spareRecording(LayoutPaintCache& cache, LayoutPaintRecording& recording) {
    clearRecording(recording);
    bool stored = recording.segments.capacity != 0 || recording.scrolls.capacity != 0 ||
        recording.layers.capacity != 0 || recording.slots.capacity != 0 || recording.regions.capacity != 0 ||
        recording.lists.capacity != 0 || recording.pinned.capacity != 0 || recording.outlines.capacity != 0 ||
        recording.taken.capacity != 0 || recording.raised.capacity != 0;
    if (!stored)
        return;
    if (cache.spare.count < kPaintSpareRecordings)
        cache.spare.push(recording);
    else
        resetRecording(recording);
    recording = LayoutPaintRecording{};
}

// Releases the fragments of the boxes that a recording placed from outside it, and frees the list.
void releaseOuter(RawArray<LayoutPaintPlaced>& outer) {
    for (uint32_t i = 0; i < outer.count; ++i)
        layoutFragmentRelease(outer.data[i].fragment);
    outer.reset();
}

// Frees what a run holds, and spares its recording's storage.
void runRelease(LayoutPaintCache& cache, LayoutPaintRun& run) {
    spareRecording(cache, run.recording);
    for (uint32_t i = 0; i < run.children.count; ++i)
        layoutFragmentRelease(run.children.data[i].fragment);
    run.children.reset();
    releaseOuter(run.entries);
}

// Drops the run at `at`.
void runDrop(LayoutPaintCache& cache, uint32_t at) {
    LayoutPaintRun& run = cache.runs.data[at];
    runRelease(cache, run);
    cache.runIndex.erase(runHash(run.node, run.phase, run.index), at);
    uint32_t last = cache.runs.count - 1;
    if (at != last) {
        const LayoutPaintRun& moved = cache.runs.data[last];
        cache.runIndex.relocate(runHash(moved.node, moved.phase, moved.index), last, at);
        cache.runs.data[at] = moved;
    }
    cache.runs.pop();
}

// Frees what a subtree's recording holds, and spares its storage.
void subRelease(LayoutPaintCache& cache, LayoutPaintSub& sub) {
    spareRecording(cache, sub.recording);
    layoutFragmentRelease(sub.fragment);
}

// Caches a subtree's recording, replacing one of the same fragment and phase.
void subStore(LayoutPaintCache& cache, LayoutPaintSub& sub) {
    uint32_t at = subFind(cache, sub.fragment, LayoutPhase(sub.phase));
    if (at != kHashMissing) {
        subRelease(cache, cache.subs.data[at]);
        cache.subs.data[at] = sub;
        return;
    }
    cache.subIndex.insert(prHashPointer(sub.fragment, 0), cache.subs.count);
    cache.subs.push(sub);
}

// Drops the cached recordings of `fragment`'s subtree, for every phase.
void subDrop(LayoutPaintCache& cache, const LayoutFragment* fragment) {
    uint32_t hash = prHashPointer(fragment, 0);
    for (;;) {
        uint32_t at = cache.subIndex.find(hash, [&](uint32_t i) { return cache.subs.data[i].fragment == fragment; });
        if (at == kHashMissing)
            return;
        subRelease(cache, cache.subs.data[at]);
        cache.subIndex.erase(hash, at);
        uint32_t last = cache.subs.count - 1;
        if (at != last) {
            const LayoutPaintSub& moved = cache.subs.data[last];
            cache.subIndex.relocate(prHashPointer(moved.fragment, 0), last, at);
            cache.subs.data[at] = moved;
        }
        cache.subs.pop();
    }
}

// Returns true if a change since the paint `recorded` reached the table parts from `node` up to its table: the tracks
// whose backgrounds a table part that paints whole records behind its cells (trackBackgrounds), and its table's
// columns, which mark the table when they change.
bool tableChangedSince(const LayoutTree* tree, LayoutNodeIndex node, uint32_t recorded) {
    for (LayoutNodeIndex at = layoutTreeNode(tree, node).parent; at != kPrLayoutNodeNone;
            at = layoutTreeNode(tree, at).parent) {
        const LayoutTreeNode& n = layoutTreeNode(tree, at);
        if (n.paintSubtree >= recorded)
            return true;
        if (layoutIsTable(layoutBoxStyle(tree->styles, n.style)))
            return false;
    }
    return false;
}

bool changedSince(const LayoutTree* tree, const LayoutFragment* fragment, uint32_t recorded);

// Returns true if `fragment`, the fragment of a box, is a table part that paints whole and a change since the paint
// `recorded` reached the tracks around it (tableChangedSince). Table parts that paint whole are rare, so this is kept
// out of changedSince, which a replay asks of each box that it replays.
PR_NOINLINE bool tablePartChangedSince(const LayoutTree* tree, const LayoutFragment* fragment, uint32_t recorded) {
    return layoutStyleTraits(tree->styles, layoutTreeNode(tree, fragment->node).style).wholeTablePart &&
        layoutFragmentPaintsWhole(tree, fragment) && tableChangedSince(tree, fragment->node, recorded);
}

// Returns true if what a recording of `fragment`, a fragment with no node, read from its nodes has changed since the
// paint `recorded` made it: what a recording of any of its children read (changedSince).
PR_NOINLINE bool anonymousChangedSince(const LayoutTree* tree, const LayoutFragment* fragment, uint32_t recorded) {
    for (uint32_t i = 0; i < fragment->childCount; ++i) {
        if (changedSince(tree, fragment->children[i].fragment, recorded))
            return true;
    }
    return false;
}

// Returns true if what a recording of `fragment` read from its nodes has changed since the paint `recorded` made it.
// The recording reads a box's subtree, as tracked by LayoutTreeNode::paintSubtree, the record of a text's parent, which
// the text of an anonymous block reads from outside the block, and for a table part that paints whole, the tracks
// around it. A replay asks this of each box that it replays, so the rarer cases are out of line, and the common one, a
// box, takes no frame.
bool changedSince(const LayoutTree* tree, const LayoutFragment* fragment, uint32_t recorded) {
    if (fragment->node == kPrLayoutNodeNone)
        return anonymousChangedSince(tree, fragment, recorded);
    const LayoutTreeNode& n = layoutTreeNode(tree, fragment->node);
    if (n.paintSubtree >= recorded)
        return true;
    if (n.kind == PrLayoutNodeKind_Text)
        return layoutTreeNode(tree, n.parent).paintChanged >= recorded;
    if (tree->styles->wholeTableParts == 0 || fragment->kind != LayoutFragmentKind_Box)
        return false;
    return tablePartChangedSince(tree, fragment, recorded);
}

// Returns true if each list in `lists` still has the version that the recording found.
bool listsCurrent(const LayoutTree* tree, const RawArray<LayoutPaintListed>& lists) {
    for (uint32_t i = 0; i < lists.count; ++i) {
        if (!layoutStackingListIs(tree, lists.data[i].context, lists.data[i].version))
            return false;
    }
    return true;
}

// Returns true if a subtree's recording is what recording it again would give: the lists it painted from are the ones
// it found, and nothing it read has changed since.
bool subIsCurrent(const LayoutTree* tree, const LayoutPaintSub& sub) {
    return listsCurrent(tree, sub.recording.lists) && !changedSince(tree, sub.fragment, sub.recorded);
}

// Returns true if a run's recording is what recording `fragment`'s children from `start` to `end` would give: the
// children are the fragments it recorded, at the same offsets from one another, and nothing they read has changed
// since.
bool runIsCurrent(const LayoutTree* tree, const LayoutPaintRun& run, const LayoutFragment* fragment, uint32_t start,
        uint32_t end) {
    if (run.children.count != end - start)
        return false;
    PrLayoutVec first = fragment->children[start].offset;
    for (uint32_t i = 0; i < run.children.count; ++i) {
        const LayoutChild& child = fragment->children[start + i];
        const LayoutChild& kept = run.children.data[i];
        if (child.fragment != kept.fragment || child.offset - first != kept.offset ||
                changedSince(tree, child.fragment, run.recorded))
            return false;
    }
    return true;
}

// Returns the fragment that a box of a list paints from: its own fragment, or the fragment of an inline box's block
// container.
const LayoutFragment* PR_NULLABLE entryFragment(const LayoutTree* tree, LayoutNodeIndex node) {
    LayoutNodeIndex holder = layoutIsInlineBox(tree, node) ? layoutCachePlacement(tree->cache, node).parent : node;
    return holder != kPrLayoutNodeNone ? layoutCachePlaced(tree->cache, holder) : nullptr;
}

// Returns true if a run's recording is what recording the boxes `boxes` of a list again would give, with the first box
// at `first` in the viewport's content as laid out. Each box must also be in the container that it was in.
bool entriesCurrent(const LayoutTree* tree, const LayoutPaintRun& run, const LayoutStackedBox* boxes, uint32_t count,
        PrLayoutVec first) {
    if (run.entries.count != count || !listsCurrent(tree, run.recording.lists))
        return false;
    // If nothing was laid out or placed again since the recording, the boxes have the fragments, positions and
    // containers they had.
    bool placed = run.layouts == tree->layouts && run.placed == tree->cache.placed;
    // A box placed in the piece of the first box's parent that holds the first box is offset from it by their
    // placements, in the first box's container.
    LayoutPlacement head = layoutCachePlacement(tree->cache, boxes[0].node);
    LayoutNodeIndex siblings = layoutIsInlineBox(tree, boxes[0].node) ? kPrLayoutNodeNone : head.parent;
    for (uint32_t i = 0; i < count; ++i) {
        const LayoutPaintPlaced& kept = run.entries.data[i];
        LayoutNodeIndex node = boxes[i].node;
        if (kept.node != node || layoutTreeNode(tree, node).paintSubtree >= run.recorded)
            return false;
        if (placed)
            continue;
        bool inlineBox = layoutIsInlineBox(tree, node);
        LayoutPlacement placement = layoutCachePlacement(tree->cache, node);
        LayoutNodeIndex holder = inlineBox ? placement.parent : node;
        // The pieces of a box after its first, which a fragmentation break makes, are not kept; they are where they
        // were only if nothing was placed again.
        if (holder == kPrLayoutNodeNone || layoutCachePlaced(tree->cache, holder) != kept.fragment ||
                (!inlineBox && layoutCacheSplits(tree->cache, node).count() != 0))
            return false;
        if (!inlineBox && i != 0 && placement.parent == siblings && placement.piece == head.piece &&
                siblings != kPrLayoutNodeNone) {
            if (placement.offset - head.offset != kept.offset || !(kept.container == run.entries.data[0].container))
                return false;
            continue;
        }
        LayoutPositioned at = inlineBox ? layoutNodePositioned(tree, node) : layoutBoxPositioned(tree, node);
        if (!(LayoutContainerAt{at.container, at.containerPiece} == kept.container) ||
                at.position - first != kept.offset)
            return false;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// Recording

// The minimum number of commands in a batch of a recording. A batch ends after the fragment that reaches this number,
// or among a text fragment's font ranges if that fragment's ranges alone reach it.
constexpr uint32_t kPaintBatch = 64;

// The minimum number of fragments that a subtree must visit for its recording to be cached if it draws nothing. A
// subtree that draws is always cached: it records into its own list, which is embedded in its parent's list, so caching
// costs one entry.
constexpr uint32_t kPaintSubVisits = 32;

// How a recording uses the cache of subtree recordings.
enum {
    RecordSubs_Cached,              // embeds the valid cached recordings and caches those it makes
    RecordSubs_Fresh,               // records every subtree and caches none. A subtree records in its own space either
                                    // way, so a fresh recording matches a cached one if the cache is correct.
};
typedef uint8_t RecordSubs;

// Records the body of a box that paints whole into a chunk: the commands in its own space, and the content of its
// containers, unscrolled, in segments of their own. A block subtree, a run of children and a run of a list each record
// separately, into a LayoutPaintRecording of their own, in their own space from their top-left corner. That recording
// is cached and appended to the recording around it, placed by a translation in doubles, so that a recording's
// coordinates stay as small as its parts' coordinates however far down the chunk they lie. The walk's offsets are in
// the chunk's space, in units, and each becomes a float only after the origin of the recording it records into is
// subtracted from it.
struct Painter : LayoutWalkVisitor, LayoutPaintScratch {
    static constexpr bool kOutlines = true;
    static constexpr bool kScrolledBackgrounds = true;

    const LayoutTree* tree;
    const LayoutStyles* styles;
    LayoutPaintChunk* chunk;

    // The paint that last recorded the chunk if this paint follows no layout change, or 0 if that is not known.
    // Recording a box again whose paint inputs are older than that paint is wasted work.
    uint32_t previous;

    LayoutPaintCache* cache;        // whose recordings of parts it uses as `subs` says
    RecordSubs subs;
    PrLayoutTreeStats* stats;

    // Where it records. `list` is the current segment's list in the innermost open recording, created when a command is
    // first recorded into it. `current` is the container that the segment is in, as that recording names it. `origin`
    // is the recording's origin in the chunk's space.
    PrDrawList* PR_NULLABLE list;
    LayoutPaintContainerRef current;
    PrLayoutVec origin;

    // The kind of content that is recorded now, that `batch` holds, and that `list` holds. A segment of outlines holds
    // only outlines (LayoutPaintRecording::outlines).
    LayoutPaintContent contentNow = LayoutPaintContent_Other;
    LayoutPaintContent batchContent = LayoutPaintContent_Other;
    LayoutPaintContent segmentContent = LayoutPaintContent_Other;

    // Whether `takesFor`, in the recording `takesIn`, takes the pointer, if `takesKnown` (currentTakes).
    bool takesKnown = false;
    bool takesValue = true;
    const LayoutPaintRecording* PR_NULLABLE takesIn = nullptr;
    LayoutPaintContainerRef takesFor{};

    // The batch of commands being recorded. The list embeds the batch once it is full or the list ends, so that a
    // player can use the bounds of each batch to skip the batches outside what it shows.
    PrDrawList* PR_NULLABLE batch;
    uint32_t batched;
    bool held;                      // the batch is a box's decoration, which its clip rectangle clips whole
    PrLayoutRect heldClip;
    uint32_t groups;                // the groups open in the batch, which holds the batch until they close

    uint32_t commands;              // recorded or embedded so far
    uint32_t visits;                // boxes and text runs visited so far

    bool caretsSearched;            // caretFragments holds the carets' fragments

    // Returns the reference by which the chunk names the content of its root's viewport: its own space in the root's
    // chunk, and the root's own space in any other chunk.
    LayoutPaintContainerRef viewportRef() const {
        LayoutNodeIndex root = layoutNodeRoot(tree, chunk->node);
        if (root == chunk->node)
            return layoutPaintOwn(kPaintScrollNone);
        return LayoutPaintContainerRef{root, PaintRefKind_Space};
    }

    // Returns the innermost open recording.
    LayoutPaintRecording& into() { return subtrees.count != 0 ? subtrees.last().recording : *chunk; }

    // Returns the container that the walk is in.
    LayoutPaintContainerRef top() const {
        return stack.count != 0 ? stack.last() : LayoutPaintContainerRef{0, PaintRefKind_Outside};
    }

    // Returns where an open recording records the content of the piece `piece` of the container `node`, or null. Of the
    // copies of a piece, this is the one that the walk entered last.
    const Opened* PR_NULLABLE openedOf(LayoutNodeIndex node, uint32_t piece) const {
        uint32_t at = openedIndex.find(KeyIndex::hashOf(node), [&](uint32_t i) { return opened.data[i].node == node; });
        if (at == kHashMissing)
            return nullptr;
        if (opened.data[at].piece == piece)
            return &opened.data[at];
        for (uint32_t i = others.count; i-- > 0;) {
            if (others.data[i].node == node && others.data[i].piece == piece)
                return &others.data[i];
        }
        return nullptr;
    }

    // Returns the key of a container's fragment (Opened::key) of `kind`, whose clip is `clip` in the chunk's space.
    static PrLayoutRect openedKey(LayoutContainerKind kind, PrLayoutRect clip) {
        return kind == LayoutContainerKind_Clip || kind == LayoutContainerKind_Floats ? clip : PrLayoutRect{};
    }

    // Makes the fragment `key` of the piece `piece` of the container `node` the one that a reference by node names, and
    // returns where an open recording records its content, or null if none does.
    const Opened* PR_NULLABLE select(LayoutNodeIndex node, uint32_t piece, PrLayoutRect key) {
        uint32_t at = openedIndex.find(KeyIndex::hashOf(node), [&](uint32_t i) { return opened.data[i].node == node; });
        if (at == kHashMissing)
            return nullptr;
        Opened& last = opened.data[at];
        if (last.piece == piece && last.key == key)
            return &last;
        for (uint32_t i = 0; i < others.count; ++i) {
            if (others.data[i].node == node && others.data[i].piece == piece && others.data[i].key == key) {
                Opened swapped = last;
                last = others.data[i];
                others.data[i] = swapped;
                return &last;
            }
        }
        return nullptr;
    }

    // Notes that the recording inside `depth` parts records the content of the fragment `key` of the piece `piece` of
    // the container `node` as its `index`, and makes it the fragment that a reference by node names.
    void open(LayoutNodeIndex node, uint32_t piece, PrLayoutRect key, uint32_t depth, uint32_t index) {
        uint32_t at = openedIndex.find(KeyIndex::hashOf(node), [&](uint32_t i) { return opened.data[i].node == node; });
        if (at == kHashMissing) {
            openedIndex.insert(KeyIndex::hashOf(node), opened.count);
            opened.push(Opened{node, piece, key, depth, index});
            return;
        }
        if (select(node, piece, key) == nullptr)
            others.push(opened.data[at]);
        opened.data[at] = Opened{node, piece, key, depth, index};
    }

    // Returns how the innermost open recording names the container that `ref` names by node: as one of its own
    // containers if it records the container's content, and otherwise by node.
    LayoutPaintContainerRef resolve(LayoutPaintContainerRef ref) const {
        if (ref.kind != PaintRefKind_Container)
            return ref;
        const Opened* found = openedOf(ref.value, ref.piece);
        return found != nullptr && found->depth == subtrees.count ? layoutPaintOwn(found->index) : ref;
    }

    // Returns true if a recording around the innermost one records the content of the piece `piece` of the container
    // `node`.
    bool opensAround(LayoutNodeIndex node, uint32_t piece) const {
        const Opened* found = openedOf(node, piece);
        return found != nullptr && found->depth < subtrees.count;
    }

    // Names the containers around the chunk's box, given by `chain` outermost first (layoutContainerChain). The last is
    // named as the chunk's own space, and the others as a recording around the chunk names them.
    void startIn(const RawArray<LayoutContainerAt>& chain) {
        for (uint32_t i = 0; i + 1 < chain.count; ++i)
            if (chain.data[i].container == kLayoutContainerViewport)
                stack.push(viewportRef());
        else
            stack.push(LayoutPaintContainerRef{chain.data[i].container, PaintRefKind_Container, chain.data[i].piece});
        if (chain.count != 0)
            stack.push(layoutPaintOwn(kPaintScrollNone));
        else
            stack.push(LayoutPaintContainerRef{0, PaintRefKind_Outside});
        segment(resolve(top()));
    }

    // Records into the container around the current one, or past the viewport if there is none.
    void leave() {
        stack.pop();
        segment(resolve(top()));
    }

    void leaveViewport() { leave(); }
    void enterViewport() {
        stack.push(viewportRef());
        segment(resolve(top()));
    }

    // Returns the batch, and starts one if there is none or if the batch holds outlines and what is recorded is not
    // one, or the other way around. Returns the batch for what is recorded now. Ends a batch of another kind of content
    // first.
    PrDrawList* out() {
        settle();
        if (batch == nullptr) {
            batch = prDrawListCreate();
            batchContent = contentNow;
        }
        return batch;
    }

    // Ends the batch if it holds another kind of content than what is recorded now.
    void settle() {
        if (batch != nullptr && batchContent != contentNow)
            flush();
    }

    // Counts a recorded command, and ends the batch if it holds enough.
    void recorded() {
        ++commands;
        ++stats->commandsRecorded;
        if (++batched >= kPaintBatch && !held && groups == 0)
            flush();
    }

    // Returns the current segment's list for `content`. Starts a segment of the innermost recording if there is none,
    // or if the current segment holds another kind of content (LayoutPaintRecording::outlines).
    PrDrawList* target(LayoutPaintContent content) {
        if (list == nullptr || segmentContent != content) {
            list = prDrawListCreate();
            LayoutPaintRecording& to = into();
            if (content == LayoutPaintContent_Outlines)
                to.outlines.push(to.segments.count);
            to.segments.push(LayoutPaintSegment{.list = list, .scroll = current, .offset = kLayoutVecZero});
            segmentContent = content;
        }
        return list;
    }

    // Embeds the batch recorded so far, clipped to the box's clip rectangle while one is held (pushBoxClip).
    void flush() {
        if (batch == nullptr)
            return;
        PR_ASSERT(groups == 0);
        PrDrawList* to = target(batchContent);
        if (held)
            prDrawListPushClipRect(to, prLayoutRectToPx(layoutRectMoved(heldClip, kLayoutVecZero - origin)),
                PrDrawEdges_Snapped);
        prDrawListEmbed(to, batch, PrDVec2{0, 0});
        if (held)
            prDrawListPopClip(to);
        prDrawListRelease(batch);
        batch = nullptr;
        batched = 0;
    }

    // Records what follows into the container `scroll`, as the innermost recording names it. Starts a segment of its
    // own if `scroll` differs from the current segment's container.
    void segment(LayoutPaintContainerRef scroll) {
        if (scroll == current)
            return;
        flush();
        list = nullptr;
        current = scroll;
    }

    // Records `content` as a pinned segment in the current container, which paints as `pinning` says. Takes over the
    // caller's reference to `content` and adds a reference to the mask. What follows starts a new segment. No group is
    // open in the batch, which the segment ends.
    void pin(PrDrawList* content, const LayoutPaintPinning& pinning) {
        PR_ASSERT(groups == 0 && pinning.pin != LayoutPaintPin_None);
        flush();
        LayoutPaintRecording& to = into();
        if (pinning.mask != nullptr)
            prDrawListRetain(pinning.mask);
        to.pinned.push(LayoutPaintPinned{.segment = to.segments.count, .pinning = pinning});
        to.segments.push(LayoutPaintSegment{.list = content, .scroll = current, .offset = kLayoutVecZero});
        list = nullptr;
        recorded();
    }

    // Starts a new segment for what follows, so that the layer or slot named next plays after what is recorded so far.
    void nameNext() {
        flush();
        list = nullptr;
    }

    // Records what follows into the container that the walk is in, if the innermost recording records elsewhere.
    void follow() { segment(resolve(top())); }

    // Embeds a recording's list, moved from its own space into the current list's.
    void embedMoved(PrDrawList* recording, PrLayoutVec moved) {
        prDrawListEmbed(target(LayoutPaintContent_Other), recording, layoutOffset(moved));
    }

    // Adds `rect`, in the current list's space, to the bounds in `run` of the current segment, which it starts if there
    // is none (LayoutPaintBounds).
    void bound(RawArray<LayoutPaintBounds>& run, PrLayoutRect rect) {
        settle();
        target(contentNow);
        uint32_t segment = into().segments.count - 1;
        if (run.count != 0 && run.data[run.count - 1].segment == segment) {
            PrLayoutRect& bounds = run.data[run.count - 1].rect;
            bounds = layoutRectUnion(bounds, rect);
            return;
        }
        run.push(LayoutPaintBounds{segment, rect});
    }

    // Returns true if the container that the walk records into takes the pointer: any that is not a scroll container,
    // and a scroll container whose box takes it. The answer is kept for the container and the recording it is in, which
    // change far less often than the boxes it is asked for.
    bool currentTakes() {
        const LayoutPaintRecording* in = &into();
        if (takesKnown && takesIn == in && takesFor == current)
            return takesValue;
        takesKnown = true;
        takesIn = in;
        takesFor = current;
        takesValue = true;
        if (current.kind == PaintRefKind_Own && current.value != kPaintScrollNone) {
            const LayoutPaintScroll& s = in->scrolls.data[current.value];
            takesValue = s.kind != LayoutContainerKind_Scroll || s.hit;
        } else if (current.kind == PaintRefKind_Container) {
            const LayoutFragment* fragment = layoutCachePlaced(tree->cache, current.value);
            if (fragment != nullptr && layoutFragmentScrolls(tree, fragment)) {
                PrLayoutStyleIndex style = layoutTreeNode(tree, current.value).style;
                bool visible = layoutColorStyle(styles, style).visibility == PrLayoutVisibility_Visible;
                takesValue = layoutHitFinds(tree, fragment, visible);
            }
        }
        return takesValue;
    }

    // Adds the border box `at` of the positioned box `fragment` to the raised bounds (LayoutPaintRecording::raised),
    // unless it paints a background color, where it is found, or is a scroll container, whose scrollport takes the
    // pointer over its own border box.
    void raisePositioned(const LayoutFragment* fragment, PrLayoutRect at, const PrLayoutDecorationStyle& decoration,
            bool visible) {
        if (prFloat16ToFloat(decoration.background.a) <= 0 && !layoutFragmentScrolls(tree, fragment) &&
                layoutHitFinds(tree, fragment, visible))
            bound(into().raised, layoutRectMoved(at, kLayoutVecZero - origin));
    }

    // Returns true if a cached part that began in `entry` in the chunk of `node` is appended where it began.
    bool beganHere(LayoutNodeIndex node, LayoutPaintContainerRef entry) const {
        return node == chunk->node && entry == top();
    }

    // Appends the part `part`, whose space is at `at` in the chunk's space, to the innermost recording, with the same
    // result as recording it there. Its segments follow the recording's segments, and the first continues the current
    // segment if both are in the same container. Its containers are added, except those that the recording already has.
    // The layers and slots it names, and the lists it painted from, are added too. The cost is proportional to its
    // segments, containers and names.
    void append(const LayoutPaintRecording& part, PrLayoutVec at) {
        flush();
        PrLayoutVec moved = at - origin;
        // Most parts are in one container, the one that the walk is in, and name nothing.
        bool names = part.scrolls.count != 0 || part.layers.count != 0 || part.slots.count != 0 ||
            part.regions.count != 0 || part.pinned.count != 0 || part.outlines.count != 0 || part.taken.count != 0 ||
            part.raised.count != 0;
        bool here = part.segments.count == 0 || (part.segments.count == 1 && part.segments.data[0].scroll == top());
        bool plain = !names && here;
        if (plain) {
            // The part's one segment is in the container that the walk is in, which need not be the container of the
            // segment being recorded, as when the last part appended ended elsewhere.
            if (part.segments.count != 0) {
                follow();
                embedMoved(part.segments.data[0].list, part.segments.data[0].offset + moved);
            }
            into().lists.append(part.lists.span());
            return;
        }
        LayoutPaintRecording& to = into();
        mapped.clear();
        auto map = [&](LayoutPaintContainerRef ref) {
            if (ref.kind == PaintRefKind_Own)
                return ref.value == kPaintScrollNone ? ref : mapped.data[ref.value];
            return resolve(ref);
        };
        uint32_t scrollAt = 0;
        uint32_t layerAt = 0;
        uint32_t slotAt = 0;
        // Adds the containers whose content begins before the part's segment `index`, and the names that play after the
        // part's first `index` segments.
        auto before = [&](uint32_t index) {
            for (; scrollAt < part.scrolls.count && part.scrolls.data[scrollAt].segment <= index; ++scrollAt) {
                // A part that was just recorded opened its own containers, and the recording takes them. A replayed
                // part may open containers that the recording, or a recording around it, has opened since.
                const LayoutPaintScroll& s = part.scrolls.data[scrollAt];
                PrLayoutRect key = openedKey(s.kind, layoutClipMoved(s.clip, at));
                const Opened* found = select(s.node, s.piece, key);
                LayoutPaintContainerRef ref{s.node, PaintRefKind_Container, s.piece};
                if (found != nullptr && found->depth == subtrees.count) {
                    ref = layoutPaintOwn(found->index);
                } else if (found == nullptr || found->depth > subtrees.count) {
                    LayoutPaintScroll made = s;
                    made.parent = map(s.parent);
                    made.segment = to.segments.count;
                    made.order = named();
                    made.clip = layoutClipMoved(s.clip, moved);
                    if (s.box != kPaintScrollNone) {
                        LayoutPaintBox box = part.boxes.data[s.box];
                        box.rect = layoutRectMoved(box.rect, moved);
                        made.box = to.boxes.count;
                        to.boxes.push(box);
                    }
                    ref = layoutPaintOwn(to.scrolls.count);
                    open(s.node, s.piece, key, subtrees.count, to.scrolls.count);
                    to.scrolls.push(made);
                }
                mapped.push(ref);
            }
            for (;;) {
                bool layerNext = layerAt < part.layers.count && part.layers.data[layerAt].segment == index;
                bool slotNext = slotAt < part.slots.count && part.slots.data[slotAt].segment == index;
                if (layerNext && slotNext)
                    layerNext = part.layers.data[layerAt].order < part.slots.data[slotAt].order;
                if (!layerNext && !slotNext)
                    break;
                nameNext();
                if (layerNext) {
                    LayoutPaintLayer l = part.layers.data[layerAt++];
                    l.offset = l.offset + moved;
                    l.scroll = map(l.scroll);
                    l.segment = to.segments.count;
                    l.order = named();
                    to.layers.push(l);
                } else {
                    LayoutPaintSlot s = part.slots.data[slotAt++];
                    s.box = layoutRectMoved(s.box, moved);
                    s.scroll = map(s.scroll);
                    s.segment = to.segments.count;
                    s.order = named();
                    to.slots.push(s);
                }
            }
        };
        // A segment that the part starts also becomes a segment of the recording, with its list taken as it is, and the
        // first segment continues the current one. A part therefore costs only its segments, however deeply the parts
        // around it are nested. A pinned segment or a segment of outlines is taken as it is and joins no other segment.
        uint32_t pinnedAt = 0;
        uint32_t outlinesAt = 0;
        uint32_t takenAt = 0;
        uint32_t raisedAt = 0;
        for (uint32_t i = 0; i < part.segments.count; ++i) {
            const LayoutPaintSegment& s = part.segments.data[i];
            before(i);
            segment(map(s.scroll));
            if (pinnedAt < part.pinned.count && part.pinned.data[pinnedAt].segment == i) {
                flush();
                prDrawListRetain(s.list);
                const LayoutPaintPinning& pinning = part.pinned.data[pinnedAt++].pinning;
                if (pinning.mask != nullptr)
                    prDrawListRetain(pinning.mask);
                to.pinned.push(LayoutPaintPinned{.segment = to.segments.count, .pinning = pinning});
                to.segments.push(LayoutPaintSegment{.list = s.list, .scroll = current, .offset = s.offset + moved});
                list = nullptr;
                continue;
            }
            if (outlinesAt < part.outlines.count && part.outlines.data[outlinesAt] == i) {
                flush();
                prDrawListRetain(s.list);
                ++outlinesAt;
                to.outlines.push(to.segments.count);
                to.segments.push(LayoutPaintSegment{.list = s.list, .scroll = current, .offset = s.offset + moved});
                list = nullptr;
                continue;
            }
            // The segment's taken and raised bounds go with its commands, into the current segment or the one it
            // becomes.
            bool takes = takenAt < part.taken.count && part.taken.data[takenAt].segment == i;
            bool raises = raisedAt < part.raised.count && part.raised.data[raisedAt].segment == i;
            if (list != nullptr || i == 0) {
                embedMoved(s.list, s.offset + moved);
                if (takes)
                    bound(into().taken, layoutRectMoved(part.taken.data[takenAt++].rect, s.offset + moved));
                if (raises)
                    bound(into().raised, layoutRectMoved(part.raised.data[raisedAt++].rect, s.offset + moved));
                continue;
            }
            prDrawListRetain(s.list);
            to.segments.push(LayoutPaintSegment{.list = s.list, .scroll = current, .offset = s.offset + moved});
            if (takes)
                to.taken.push(LayoutPaintBounds{to.segments.count - 1, part.taken.data[takenAt++].rect});
            if (raises)
                to.raised.push(LayoutPaintBounds{to.segments.count - 1, part.raised.data[raisedAt++].rect});
        }
        before(part.segments.count);
        for (uint32_t i = 0; i < part.regions.count; ++i)
            to.regions.push(LayoutPaintRegion{
                layoutRectMoved(part.regions.data[i].rect, moved),
                map(part.regions.data[i].scroll),
            });
        to.lists.append(part.lists.span());
        // A part ends where the walk is, which may be a different container from its last segment's. For example, a run
        // of a list ends in the container of its last box.
        follow();
    }

    // Starts recording a part into a recording of its own, at `offset` in the chunk's space.
    void enterPart(Subtree part) {
        flush();
        part.entry = top();
        part.outerList = list;
        part.outerContent = segmentContent;
        part.outerCurrent = current;
        part.outerOrigin = origin;
        part.commands = commands;
        part.visits = visits;
        if (cache->spare.count != 0) {
            part.recording = cache->spare.last();
            cache->spare.pop();
        }
        subtrees.push(part);
        list = nullptr;
        current = resolve(top());
        origin = part.offset;
    }

    // Ends the innermost part, appends it to the recording around it, and returns it, with what it recorded.
    Subtree leavePart() {
        flush();
        Subtree s = subtrees.data[--subtrees.count];
        list = s.outerList;
        segmentContent = s.outerContent;
        current = s.outerCurrent;
        origin = s.outerOrigin;
        append(s.recording, s.offset);
        return s;
    }

    // Returns true if a part recorded nothing: no commands, containers, names or wheel region.
    static bool isEmpty(const LayoutPaintRecording& recording) {
        return recording.segments.count == 0 && recording.scrolls.count == 0 && recording.layers.count == 0 &&
            recording.slots.count == 0 && recording.regions.count == 0;
    }

    // Embeds the cached recording of `fragment`'s subtree at `offset` for `phase` if it is valid. Returns false if
    // there is none to embed, so that the walk records the subtree.
    bool replay(const LayoutFragment* fragment, PrLayoutVec offset, LayoutPhase phase) {
        if (subs != RecordSubs_Cached)
            return false;
        uint32_t at = subFind(*cache, fragment, phase);
        if (at == kHashMissing)
            return false;
        const LayoutPaintSub& sub = cache->subs.data[at];
        if (!beganHere(sub.chunk, sub.entry) || !subIsCurrent(tree, sub))
            return false;
        append(sub.recording, offset);
        commands += sub.commands;
        ++stats->subtreesReused;
        return true;
    }

    // Starts recording `fragment`'s subtree into a recording of its own, whose origin is the subtree's top-left corner.
    // Returns the offset that the walk visits the subtree from, which is the subtree's position.
    PrLayoutVec enterSubtree(const LayoutFragment* fragment, PrLayoutVec offset, LayoutPhase phase) {
        enterPart(Subtree{.fragment = fragment, .phase = phase, .offset = offset});
        ++visits;
        return offset;
    }

    // Ends the innermost subtree or run and appends it to the recording around it. Caches a run's recording, and a
    // subtree's if it recorded anything, or if it recorded nothing but walking it again would visit at least
    // kPaintSubVisits fragments.
    void leaveSubtree() {
        Subtree s = leavePart();
        uint32_t recordedCommands = commands - s.commands;
        // A run is cached even if it records nothing, which saves examining its children again. A run of children holds
        // no box that paints whole, so it reads no list.
        bool worth = !s.placesOutside && (s.run != 0 || !isEmpty(s.recording) || visits - s.visits >= kPaintSubVisits);
        PR_ASSERT(s.run == 0 || layoutPhaseIsList(s.phase) || s.recording.lists.count == 0);
        if (subs != RecordSubs_Cached || !worth) {
            spareRecording(*cache, s.recording);
            return;
        }
        if (layoutPhaseIsList(s.phase)) {
            storeEntries(s, recordedCommands);
        } else if (s.run != 0) {
            storeRun(s, recordedCommands);
        } else {
            LayoutPaintSub sub{
                .fragment = s.fragment,
                .phase = s.phase,
                .chunk = chunk->node,
                .entry = s.entry,
                .recording = s.recording,
                .commands = recordedCommands,
                .recorded = cache->paints,
            };
            layoutFragmentRetain(s.fragment);
            subStore(*cache, sub);
            ++stats->subtreesRecorded;
        }
    }

    // Returns the end of the run of `fragment`'s children that starts at `start`. If the fragment has more than
    // kPaintRun children, they are split into runs of kPaintRun, and otherwise one run holds all of them. Runs are
    // recorded whether or not they are cached, so that a fresh recording has the same structure as a cached one.
    uint32_t runEnd(const LayoutFragment* fragment, uint32_t start) const {
        uint32_t count = fragment->childCount;
        return count > kPaintRun && start + kPaintRun < count ? start + kPaintRun : count;
    }

    // Returns true if `fragment` records its children in runs: it has more children than a run holds, and a node to key
    // the runs by.
    static bool hasRuns(const LayoutFragment* fragment) {
        return fragment->childCount > kPaintRun && fragment->node != kPrLayoutNodeNone;
    }

    // Embeds the cached recording of the run of `fragment`'s children from `start` to `end`, whose content space is at
    // `base`, if it is valid.
    bool replayRun(const LayoutFragment* fragment, uint32_t start, uint32_t end, PrLayoutVec base, LayoutPhase phase) {
        if (subs != RecordSubs_Cached || !hasRuns(fragment))
            return false;
        uint32_t at = runFind(*cache, fragment->node, phase, start / kPaintRun);
        if (at == kHashMissing)
            return false;
        const LayoutPaintRun& run = cache->runs.data[at];
        if (!beganHere(run.chunk, run.entry) || !runIsCurrent(tree, run, fragment, start, end))
            return false;
        append(run.recording, base + fragment->children[start].offset);
        commands += run.commands;
        ++stats->subtreesReused;
        return true;
    }

    // Starts recording the run of `fragment`'s children from `start` into a recording of its own, whose origin is the
    // top-left corner of its first child in the content space at `base`. Returns false if the children are not in runs,
    // in which case the walk records them in place.
    bool enterRun(const LayoutFragment* fragment, uint32_t start, uint32_t, PrLayoutVec base, LayoutPhase phase) {
        if (!hasRuns(fragment))
            return false;
        enterPart(Subtree{
            .fragment = fragment,
            .phase = phase,
            .run = start / kPaintRun + 1,
            .offset = base + fragment->children[start].offset,
        });
        return true;
    }

    void leaveRun() { leaveSubtree(); }

    // Embeds the cached recording of the run of a list whose boxes are `boxes`, keyed by the first box, if it is valid.
    bool replayEntries(LayoutNodeIndex, LayoutPhase phase, const LayoutStackedBox* boxes, uint32_t count,
            PrLayoutVec at, PrLayoutVec reference) {
        if (subs != RecordSubs_Cached)
            return false;
        uint32_t found = runFind(*cache, boxes[0].node, phase, 0);
        if (found == kHashMissing)
            return false;
        const LayoutPaintRun& run = cache->runs.data[found];
        PrLayoutVec first = layoutNodePosition(tree, boxes[0].node);
        if (!beganHere(run.chunk, run.entry) || !entriesCurrent(tree, run, boxes, count, first))
            return false;
        append(run.recording, at + first - reference);
        commands += run.commands;
        ++stats->subtreesReused;
        return true;
    }

    // Starts recording the run of a list whose boxes are `boxes` into a recording of its own. The recording's origin is
    // where the first box is placed, given that the context's reference box is at `at`.
    bool enterEntries(LayoutNodeIndex, LayoutPhase phase, const LayoutStackedBox* boxes, uint32_t count, PrLayoutVec at,
            PrLayoutVec reference) {
        PrLayoutVec first = layoutNodePosition(tree, boxes[0].node);
        enterPart(Subtree{
            .phase = phase,
            .run = 1,
            .offset = at + first - reference,
            .boxes = boxes,
            .count = count,
            .first = first,
        });
        return true;
    }

    void leaveEntries() { leaveSubtree(); }

    // Returns the cached run of `key`, emptied, and creates it if there is none.
    LayoutPaintRun& runFor(LayoutNodeIndex key, LayoutPhase phase, uint32_t index) {
        uint32_t at = runFind(*cache, key, phase, index);
        if (at == kHashMissing) {
            at = cache->runs.count;
            cache->runs.emplace() = LayoutPaintRun{};
            cache->runIndex.insert(runHash(key, phase, index), at);
        }
        LayoutPaintRun& run = cache->runs.data[at];
        runRelease(*cache, run);
        run.node = key;
        run.phase = phase;
        run.index = index;
        ++stats->subtreesRecorded;
        return run;
    }

    // Caches the recording of the run of a list that the part `s` recorded, replacing the one of the same key.
    void storeEntries(Subtree& s, uint32_t recordedCommands) {
        LayoutPaintRun& run = runFor(s.boxes[0].node, s.phase, 0);
        run.chunk = chunk->node;
        run.entry = s.entry;
        run.recording = s.recording;
        run.commands = recordedCommands;
        run.recorded = cache->paints;
        run.layouts = tree->layouts;
        run.placed = tree->cache.placed;
        for (uint32_t i = 0; i < s.count; ++i) {
            LayoutNodeIndex node = s.boxes[i].node;
            const LayoutFragment* fragment = entryFragment(tree, node);
            if (fragment != nullptr)
                layoutFragmentRetain(fragment);
            LayoutPositioned place = layoutNodePositioned(tree, node);
            LayoutContainerAt container{place.container, place.containerPiece};
            run.entries.push(LayoutPaintPlaced{node, fragment, place.position - s.first, container});
        }
    }

    // Caches the recording of the run that the part `s` recorded, replacing the one of the same key.
    void storeRun(Subtree& s, uint32_t recordedCommands) {
        uint32_t index = s.run - 1;
        uint32_t start = index * kPaintRun;
        uint32_t end = runEnd(s.fragment, start);
        LayoutPaintRun& run = runFor(s.fragment->node, s.phase, index);
        run.chunk = chunk->node;
        run.entry = s.entry;
        run.recording = s.recording;
        run.commands = recordedCommands;
        run.recorded = cache->paints;
        PrLayoutVec first = s.fragment->children[start].offset;
        for (uint32_t i = start; i < end; ++i) {
            const LayoutChild& child = s.fragment->children[i];
            layoutFragmentRetain(child.fragment);
            run.children.push(LayoutChild{child.fragment, child.offset - first});
        }
    }

    PrLayoutVec pushScroll(const LayoutFragment* fragment, PrLayoutRect padding, PrLayoutVec) {
        container(fragment->node, 0, fragment, padding, LayoutContainerKind_Scroll);
        return kLayoutVecZero;
    }

    // Records a box's outer shadows, or its inset shadows, from the bottom shadow up (css-backgrounds-3/#box-shadow).
    // `shape` is its border box with its corners. An outer shadow is cast by the border box, and an inset shadow opens
    // into the padding box.
    void shadows(const PrLayoutDecorationStyle& decoration, const PrLayoutBoxStyle& box, const PrCornerRect& shape, bool inset) {
        if (decoration.shadows == kPrLayoutShadowNone)
            return;
        const LayoutEffectEntry& e = layoutEffectAt(&styles->effectLists, LayoutEffectKind_Shadow, decoration.shadows);
        PrCornerRect opening = shape;
        if (inset) {
            float widths[PrRectSide_Count];
            for (uint32_t side = 0; side < PrRectSide_Count; ++side)
                widths[side] = prLayoutUnitToPx(box.border[side]);
            opening = prCornerRectInset(shape, widths);
        }
        for (uint32_t i = e.shadowCount; i-- > 0;) {
            const PrLayoutShadow& s = e.shadows[i];
            if (s.inset != inset || !(prFloat16ToFloat(s.color.a) > 0))
                continue;
            PrDrawShadow shadow{.shape = opening, .offset = s.offset, .sigma = s.blur / 2, .spread = s.spread};
            if (inset)
                prDrawListInnerShadow(out(), &shadow, {.color = s.color});
            else
                prDrawListDropShadow(out(), &shadow, {.color = s.color});
            recorded();
        }
    }

    // The text that masks the parts of a box's background clipped to text (PrLayoutBackgroundClip_Text): the text in
    // the flow of the box `fragment`, or of the inline box whose fragment it is on that fragment's line. The coverage
    // of the text is recorded once over `area`, in the recording's space, when a part first needs it (textCoverage),
    // and releaseTextMask releases it.
    struct TextMask {
        const LayoutFragment* fragment;
        PrLayoutVec at;                         // the top left of the border box of `fragment`, in the walk's space
        PrRect area;

        // True if the box is a scroll container whose content records the parts. The coverage is then in the space of
        // the unscrolled content, as the content's recording is.
        bool scrolls;

        // True once a fill of the text found a font with color glyphs (textFill), so that no other part tries one.
        bool colored;

        PrDrawList* PR_NULLABLE coverage;       // null until recorded
    };

    // The run of text-clipped parts of a background that is open (enterTextRun). A run is one group that the coverage
    // of `mask` masks. A run in place records into the batch. A pinned run records into a list of its own, which
    // becomes a pinned segment when the run ends.
    struct TextClipRun {
        TextMask* mask;
        bool open;
        LayoutPaintPin pin;                     // what the open run is pinned to, or LayoutPaintPin_None in place
        bool drew;                              // a part of the open pinned run recorded a command
        PrDrawList* PR_NULLABLE content;        // the list of the open pinned run
        LayoutPaintPinning pinning;             // how the segment of the open pinned run paints
    };

    // Records the background of the box `node`: its color within the box `colorClip` of `colorBoxes`, or within its
    // text, and then its layers, from the bottom layer up, and ends the run of text-clipped parts in `run`. `boxes` are
    // the box's background boxes. If the box `scrolls`, the content's recording records the layers attached to the
    // content and the text-clipped layers (scrolledBackground). A layer fixed to the viewport is recorded as a pinned
    // segment, unless a transform applies to the box or the layers blend as one group; then it is recorded as a
    // scrolling layer (css-transforms-1/#transform-rendering). If `clip` is given, each layer also paints within it. A
    // pinned segment ends the batch, so no clip is open across one.
    void paintBackground(LayoutNodeIndex node, PrColor16 color, const LayoutBackgroundBoxes& colorBoxes,
            PrLayoutBackgroundClip colorClip, const LayoutBackground& layers, const LayoutBackgroundBoxes& boxes,
            bool scrolls, const PrRect* PR_NULLABLE clip, TextClipRun& run) {
        // A fixed layer looks for a transform once, since the search walks the box's ancestors.
        bool fixedKnown = false;
        bool viewportFixed = false;
        auto pinOf = [&](const PrLayoutBackgroundLayer& layer) {
            if (layer.attachment != PrLayoutBackgroundAttachment_Fixed)
                return LayoutPaintPin_None;
            if (!fixedKnown) {
                viewportFixed = fixesToViewport(node, layers);
                fixedKnown = true;
            }
            return viewportFixed ? LayoutPaintPin_Viewport : LayoutPaintPin_None;
        };
        auto skipped = [&](const PrLayoutBackgroundLayer& layer) {
            return scrolls && (layer.clip == PrLayoutBackgroundClip_Text ||
                layer.attachment == PrLayoutBackgroundAttachment_Local);
        };
        // Whether the layer below `i`, the part above it, is text-clipped and pinned to `pin`, so that it joins a run.
        auto joins = [&](uint32_t i, LayoutPaintPin pin) {
            if (i == 0)
                return false;
            const PrLayoutBackgroundLayer& above = layers.layers[i - 1];
            return !skipped(above) && above.clip == PrLayoutBackgroundClip_Text && pinOf(above) == pin;
        };
        if (colorClip == PrLayoutBackgroundClip_Text)
            textColor(run, LayoutPaintPin_None, color, colorBoxes, joins(layers.count, LayoutPaintPin_None));
        else if (paintColor(out(), color, colorBoxes, prLayoutBackgroundClipBox(colorClip)))
            recorded();
        for (uint32_t i = layers.count; i-- > 0;) {
            const PrLayoutBackgroundLayer& layer = layers.layers[i];
            if (skipped(layer))
                continue;
            LayoutPaintPin pin = pinOf(layer);
            if (layer.clip == PrLayoutBackgroundClip_Text) {
                textLayer(run, pin, layer, boxes, clip, joins(i, pin));
                continue;
            }
            bool pinned = pin != LayoutPaintPin_None;
            leaveTextRun(run);
            if (pinned) {
                PrRect area = boxes.boxes[prLayoutBackgroundClipBox(layer.clip)];
                fixedLayer(layer, clip != nullptr ? prRectIntersect(area, *clip) : area);
                continue;
            }
            if (clip != nullptr)
                prDrawListPushClipRect(out(), *clip, PrDrawEdges_Aliased);
            if (layoutBackgroundPaintLayer(tree->textures, &styles->compounds, layer, boxes, out()))
                recorded();
            if (clip != nullptr)
                prDrawListPopClip(out());
        }
        leaveTextRun(run);
    }

    // Returns true if a fixed layer of `layers`, the background of the box `node`, is fixed to the viewport. It is,
    // unless a transform applies to the box or to a box around it, or the layers blend, which makes them one group.
    bool fixesToViewport(LayoutNodeIndex node, const LayoutBackground& layers) const {
        return !layers.blends && !transformedAround(node);
    }

    // Returns true if a transform applies to the box `node` or to a box around it.
    bool transformedAround(LayoutNodeIndex node) const {
        for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
            if (layoutIsTransformed(tree, at))
                return true;
        }
        return false;
    }

    // Records a background layer that is fixed to the viewport, as a pinned segment. The layer is sized and placed in
    // the viewport (css-backgrounds-3/#valdef-background-attachment-fixed), in the viewport's space. It paints within
    // `clip`, which is in the recording's space.
    void fixedLayer(const PrLayoutBackgroundLayer& layer, PrRect clip) {
        PrDrawList* content = prDrawListCreate();
        if (!layoutBackgroundPaintLayer(tree->textures, &styles->compounds, layer, viewportBoxes(), content)) {
            prDrawListRelease(content);
            return;
        }
        pin(content, LayoutPaintPinning{
            .clip = prLayoutRectFromPx(clip),
            .pin = LayoutPaintPin_Viewport,
            .blendMode = PrDrawBlendMode_Normal,
            .composite = PrDrawComposite_SourceOver,
        });
    }

    // Returns the background boxes of a layer fixed to the viewport: the viewport's, in its space.
    LayoutBackgroundBoxes viewportBoxes() const {
        PrRect viewport{0, 0, prLayoutUnitToPx(tree->viewport.x), prLayoutUnitToPx(tree->viewport.y)};
        return LayoutBackgroundBoxes{.boxes = {viewport, viewport, viewport}, .area = viewport};
    }

    // Opens a group in the batch, which holds the batch until closeGroup closes the group, since a list that is
    // embedded must have no open pushes.
    void openGroup(const PrDrawGroup& group) {
        prDrawListPushGroup(out(), &group);
        ++groups;
    }
    void closeGroup() {
        PR_ASSERT(groups != 0);
        prDrawListPopGroup(out());
        --groups;
        recorded();
    }

    // Opens the isolated group of a background whose layers blend (compositing-1/#background-blend-mode), so that they
    // blend with the layers below them and the background color, not with what lies beneath the box. The group covers
    // the border box and the painting area of `boxes`. closeGroup closes it.
    void openBlending(const LayoutBackgroundBoxes& boxes) {
        PrDrawGroup group = prDrawGroupDefault();
        group.isolated = true;
        group.bounds = boxes.boxes[PrLayoutVisualBox_BorderBox];
        if (boxes.area.right > boxes.area.left && boxes.area.bottom > boxes.area.top)
            group.bounds = prRectUnion(group.bounds, boxes.area);
        openGroup(group);
    }

    // Records `color` over the box `clip` of `boxes` into `to`. Returns true if it recorded anything.
    static bool paintColor(PrDrawList* to, PrColor16 color, const LayoutBackgroundBoxes& boxes, PrLayoutVisualBox clip) {
        PrRect rect = boxes.boxes[clip];
        if (!(prFloat16ToFloat(color.a) > 0) || !(rect.right > rect.left) || !(rect.bottom > rect.top))
            return false;
        if (boxes.rounded)
            prDrawListCornerRect(to, boxes.shapes[clip], {.color = color, .edges = PrDrawEdges_Snapped});
        else
            prDrawListRect(to, rect, {.color = color, .edges = PrDrawEdges_Snapped});
        return true;
    }

    // Records the color of a text-clipped background within the text of the mask of `run`, in a run pinned to `pin`.
    // The color is the bottom of the background, so it opens the run. `joined` says whether the next part of the
    // background joins its run.
    void textColor(TextClipRun& run, LayoutPaintPin pin, PrColor16 color, const LayoutBackgroundBoxes& boxes, bool joined) {
        if (!(prFloat16ToFloat(color.a) > 0))
            return;
        if (!joined && pin == LayoutPaintPin_None) {
            LayoutBackgroundFill fill{
                .rect = boxes.boxes[PrLayoutVisualBox_BorderBox],
                .color = color,
                .blendMode = PrDrawBlendMode_Normal,
                .composite = PrDrawComposite_SourceOver,
            };
            if (textFill(run, fill, boxes, nullptr))
                return;
        }
        enterTextRun(run, pin, PrDrawBlendMode_Normal, PrDrawComposite_SourceOver, nullptr);
        if (paintColor(runList(run), color, boxes, PrLayoutVisualBox_BorderBox))
            drewInRun(run);
    }

    // Records a text-clipped background layer within the text of the mask of `run`, in a run pinned to `pin`, and
    // within `clip` if it is given. If the layer opens the run, the run's group takes its blend mode and operator, and
    // the layer paints inside the group as normal source-over. `joined` says whether the next part of the background
    // joins the layer's run.
    void textLayer(TextClipRun& run, LayoutPaintPin pin, const PrLayoutBackgroundLayer& layer,
            const LayoutBackgroundBoxes& boxes, const PrRect* PR_NULLABLE clip, bool joined) {
        bool alone = !joined && pin == LayoutPaintPin_None && !(run.open && run.pin == pin);
        LayoutBackgroundFill fill{};
        if (alone && layoutBackgroundFillOf(&styles->compounds, layer, boxes, &fill)) {
            bool filled = textFill(run, fill, boxes, clip);
            layoutBackgroundFillReset(&fill);
            if (filled)
                return;
        }
        PrLayoutBackgroundLayer painted = layer;
        if (enterTextRun(run, pin, layer.blendMode, layer.composite, clip)) {
            painted.blendMode = PrDrawBlendMode_Normal;
            painted.composite = PrDrawComposite_SourceOver;
        }
        // A pinned run is clipped by its segment's clip.
        bool clips = clip != nullptr && pin == LayoutPaintPin_None;
        PrDrawList* to = runList(run);
        if (clips)
            prDrawListPushClipRect(to, *clip, PrDrawEdges_Aliased);
        const LayoutBackgroundBoxes& placed = pin == LayoutPaintPin_Viewport ? viewportBoxes() : boxes;
        if (layoutBackgroundPaintLayer(tree->textures, &styles->compounds, painted, placed, to))
            drewInRun(run);
        if (clips)
            prDrawListPopClip(to);
    }

    // Returns the list that the open run records into, and counts a command that a part of the run recorded there.
    PrDrawList* runList(const TextClipRun& run) {
        return run.pin != LayoutPaintPin_None ? run.content : out();
    }
    void drewInRun(TextClipRun& run) {
        if (run.pin != LayoutPaintPin_None)
            run.drew = true;
        else
            recorded();
    }

    // Records a text-clipped part of a background that is alone in its run and in place as the text of the mask of
    // `run` filled with `fill`, within `fill`'s rect, the curve of the border box if `boxes` are rounded, and `clip` if
    // it is given. It draws no group and no mask, and paints as the run would except where glyphs or decorations
    // overlap: each composites on its own, as text in its own color does. Ends the open run. Returns false, and records
    // nothing, if the text holds a font with color glyphs, which paint their own colors under any fill.
    bool textFill(TextClipRun& run, const LayoutBackgroundFill& fill, const LayoutBackgroundBoxes& boxes,
            const PrRect* PR_NULLABLE clip) {
        if (run.mask->colored)
            return false;
        leaveTextRun(run);
        if (prRectIsEmpty(fill.rect) || (!fill.brushed && !(prFloat16ToFloat(fill.color.a) > 0)))
            return true;
        PrDrawList* filled = prDrawListCreate();
        // The clips are those that the part would paint within, with the same edges.
        if (clip != nullptr)
            prDrawListPushClipRect(filled, *clip, PrDrawEdges_Aliased);
        prDrawListPushClipRect(filled, fill.rect, PrDrawEdges_Snapped);
        bool curved = boxes.rounded && prRectIsEmpty(boxes.area);
        if (curved)
            prDrawListPushClipCornerRect(filled, boxes.shapes[PrLayoutVisualBox_BorderBox], PrDrawEdges_Snapped);
        PrDrawPaint paint = layoutBackgroundFillPaint(fill, PrDrawEdges_Antialiased);
        bool plain = walkText(*run.mask, filled, &paint);
        run.mask->colored = !plain;
        if (curved)
            prDrawListPopClip(filled);
        prDrawListPopClip(filled);
        if (clip != nullptr)
            prDrawListPopClip(filled);
        if (plain) {
            prDrawListEmbed(out(), filled, PrDVec2{0, 0});
            recorded();
        }
        prDrawListRelease(filled);
        return plain;
    }

    // Opens a run of text-clipped background parts pinned to `pin`, closing the open run first, unless the open run is
    // already pinned to `pin`. Returns true if it opened a run. A run is one group, masked by the coverage of the text
    // over the mask's area, that blends and composites with `blendMode` and `composite`. These are the blend mode and
    // operator of the run's bottom part, which paints inside the group as normal source-over: a masked group draws into
    // a transparent layer, so a part's own blend mode would have nothing to blend with there. A run in place records
    // into the batch, which the run's group holds until the run ends. A pinned run records into a list of its own,
    // clipped to `clip` if it is given. Records the coverage if it is not yet recorded.
    bool enterTextRun(TextClipRun& run, LayoutPaintPin pin, PrDrawBlendMode blendMode, PrDrawComposite composite,
            const PrRect* PR_NULLABLE clip) {
        if (run.open && run.pin == pin)
            return false;
        leaveTextRun(run);
        TextMask& mask = *run.mask;
        PrDrawList* coverage = textCoverage(mask);
        run.open = true;
        run.pin = pin;
        if (pin != LayoutPaintPin_None) {
            run.drew = false;
            run.content = prDrawListCreate();
            run.pinning = LayoutPaintPinning{
                .clip = prLayoutRectFromPx(clip != nullptr ? prRectIntersect(mask.area, *clip) : mask.area),
                .mask = coverage,
                .pin = pin,
                .blendMode = blendMode,
                .composite = composite,
            };
            return true;
        }
        // The mask covers whole pixels, so that its texels align with pixels.
        PrRect area = mask.area;
        PrRect texels{prF32Floor(area.left), prF32Floor(area.top), prF32Ceil(area.right), prF32Ceil(area.bottom)};
        PrDrawMask drawn = prDrawMaskFromList(coverage, texels, PrDrawMaskMode_Alpha, PrColorSpace_Srgb);
        PrDrawGroup group = prDrawGroupDefault();
        group.bounds = area;
        group.mask = &drawn;
        group.blendMode = blendMode;
        group.composite = composite;
        openGroup(group);
        return true;
    }

    // Ends the open run, if there is one: closes its group, or records its pinned segment if it drew anything.
    void leaveTextRun(TextClipRun& run) {
        if (!run.open)
            return;
        run.open = false;
        if (run.pin == LayoutPaintPin_None) {
            closeGroup();
            return;
        }
        PrDrawList* content = run.content;
        run.content = nullptr;
        if (run.drew)
            pin(content, run.pinning);
        else
            prDrawListRelease(content);
    }

    // Returns the coverage of the text of `mask`, recording it on the first call.
    PrDrawList* textCoverage(TextMask& mask) {
        if (mask.coverage != nullptr)
            return mask.coverage;
        mask.coverage = prDrawListCreate();
        walkText(mask, mask.coverage, nullptr);
        return mask.coverage;
    }

    // Records the text of `mask` into `into` (TextWalk): opaque if `paint` is null, and otherwise in `paint`. Returns
    // false if a paint was given and the text holds a font with color glyphs, which leaves what it recorded incomplete.
    bool walkText(const TextMask& mask, PrDrawList* into, const PrDrawPaint* PR_NULLABLE paint) {
        TextWalk walk{
            .painter = *this,
            .into = into,
            .unscrolled = mask.scrolls ? mask.fragment->node : kPrLayoutNodeNone,
            .paint = paint,
            .frame = prAffine2Identity(),
        };
        if (mask.fragment->kind != LayoutFragmentKind_Inline) {
            layoutWalkFlow(tree, mask.fragment, mask.at, walk);
        } else {
            LayoutWalkPlace place{};
            LayoutPiece piece{};
            if (inlinePiece(mask.fragment, mask.at, &place, &piece))
                layoutWalkInlinePiece(tree, mask.fragment->node, place, piece, walk);
        }
        walk.pushed.reset();
        walk.frames.reset();
        walk.scrolled.reset();
        return !walk.colored;
    }

    // Releases the coverage that `mask` recorded. No run of the mask is open.
    static void releaseTextMask(TextMask& mask, const TextClipRun& run) {
        PR_ASSERT(!run.open && run.content == nullptr);
        prDrawListRelease(mask.coverage);
        mask.coverage = nullptr;
    }

    // A walk of a box's flow that records its text (TextMask): the glyphs and text decorations of the box and of the
    // boxes in its flow, excluding boxes out of flow (css-backgrounds-4/#valdef-background-clip-text). It records them
    // without content marks, opaque for a coverage, or in the fill of a part (textFill). Its commands are not the
    // recording's, so it counts none of them. A flat transform of a box in the flow moves its text. A projection is
    // ignored, and the text stays untransformed.
    struct TextWalk : LayoutWalkVisitor {
        static constexpr bool kFlow = true;

        Painter& painter;
        PrDrawList* into;
        LayoutNodeIndex unscrolled; // the scroll container whose own scroll is left out, or kPrLayoutNodeNone

        // The fill of the text, or null for opaque coverage. Its brush is in the recording's space. Each command takes
        // the brush moved into the command's own space, so that it lies across the text as it lies across the box.
        const PrDrawPaint* PR_NULLABLE paint;
        PrAffine2 frame;            // maps the space of the commands recorded next onto the recording's space
        bool colored = false;       // the text that `paint` fills has a font with color glyphs, so the walk stopped

        RawArray<bool> pushed;      // by transform that the walk is in, whether the walk pushed it
        RawArray<PrAffine2> frames; // by transform that the walk is in, `frame` outside it
        RawArray<bool> scrolled;    // by scroll container that the walk is in, whether the walk clipped it

        void text(const LayoutFragment* fragment, PrLayoutVec at, bool visible, uint32_t drawn) {
            if (!visible || drawn == 0 || colored)
                return;
            PrDrawPaint fill{.color = PR_COLOR16(1, 1, 1, 1)};
            if (paint != nullptr) {
                const PrFont* const* fonts = layoutFragmentTextFonts(fragment);
                const LayoutFragmentFontRange* ranges = layoutFragmentTextRanges(fragment);
                for (uint32_t i = 0; i < fragment->text.rangeCount; ++i) {
                    if (prFontHasColorGlyphs(fonts[ranges[i].font])) {
                        colored = true;
                        return;
                    }
                }
                fill = *paint;
            }
            PrDrawList* target = into;
            auto to = [target]() { return target; };
            painter.decorationLines(fragment, at,
                PrLayoutTextDecorationLine_Underline | PrLayoutTextDecorationLine_Overline, &fill, frame, to);
            painter.glyphCommands(into, fragment, at - painter.origin, fill, frame, drawn, 0);
            painter.decorationLines(fragment, at, PrLayoutTextDecorationLine_LineThrough, &fill, frame, to);
        }

        // The scroll container `unscrolled` is neither scrolled nor clipped here, matching the content's recording. The
        // container scrolls and clips both when the scene plays.
        PrLayoutVec pushScroll(const LayoutFragment* fragment, PrLayoutRect padding, PrLayoutVec scroll) {
            bool own = fragment->node == unscrolled;
            scrolled.push(!own);
            if (own)
                return kLayoutVecZero;
            pushClip(fragment, padding);
            return scroll;
        }
        void popScroll() {
            if (scrolled.last())
                popClip();
            scrolled.pop();
        }
        void pushClip(const LayoutFragment* PR_NULLABLE, PrLayoutRect rect) {
            PrRect clip = prLayoutRectToPx(layoutClipMoved(rect, kLayoutVecZero - painter.origin));
            prDrawListPushClipRect(into, clip, PrDrawEdges_Aliased);
        }
        void popClip() { prDrawListPopClip(into); }
        void pushFloats(LayoutContainerAt, PrLayoutRect rect) { pushClip(nullptr, rect); }
        void popFloats() { popClip(); }

        // The plane is in the walk's space. The text is in the recording's space, offset from it by the origin.
        void pushTransform(const PrDMatrix3& plane) {
            PrDAffine2 affine{};
            bool flat = prDAffine2FromDMatrix3(&plane, &affine);
            frames.push(frame);
            if (flat) {
                PrVec2 shift = prLayoutVecToPx(painter.origin);
                PrAffine2 moved = prAffine2Concat(prAffine2Translate(shift), prAffine2FromDAffine2(affine));
                PrAffine2 local = prAffine2Concat(moved, prAffine2Translate(-shift));
                prDrawListPushTransformAffine2(into, local);
                frame = prAffine2Concat(local, frame);
            }
            pushed.push(flat);
        }
        void popTransform() {
            if (pushed.last())
                prDrawListPopTransform(into);
            pushed.pop();
            frame = frames.last();
            frames.pop();
        }
    };

    // Finds the piece of an inline box that holds its part `part`, which is at `at`: the group of its parts on the line
    // of `part`. Sets `place` to the fragment of the box's container that holds the piece, with its content placed so
    // that `part` is at `at`, and the piece's line. Returns false if the box has no container or the part is not found.
    bool inlinePiece(const LayoutFragment* part, PrLayoutVec at, LayoutWalkPlace* place, LayoutPiece* found) const {
        LayoutPlacement placement = layoutCachePlacement(tree->cache, part->node);
        const LayoutFragment* container =
            placement.parent != kPrLayoutNodeNone ? layoutCachePlaced(tree->cache, placement.parent) : nullptr;
        if (container == nullptr)
            return false;
        LayoutPieces pieces = layoutPiecesFrom(tree->cache, container, kLayoutVecZero, part->node, placement.at);
        LayoutPiece piece{};
        while (layoutPiecesNext(pieces, &piece)) {
            for (uint32_t k = piece.first; piece.kind != LayoutPieceKind_Row && k < piece.parts; ++k) {
                const LayoutChild& child = piece.fragment->children[k];
                if (child.fragment != part)
                    continue;
                PrLayoutVec base = at - piece.offset - child.offset;
                *place = LayoutWalkPlace{pieces.lines.container, base + pieces.lines.base, piece.at};
                *found = piece;
                found->offset = piece.offset + base;
                return true;
            }
        }
        return false;
    }

    // Records, beneath the content of the scroll container `fragment` with padding box `padding`, the parts of its
    // background that the content's recording holds: the layers attached to the content, which scroll with it, and the
    // text-clipped parts, whose coverage scrolls with the text. The root's layers paint the canvas instead.
    //
    // The layers attached to the content are placed and painted relative to the scrollable overflow area rather than to
    // the border (css-backgrounds-3/#valdef-background-attachment-local). The border box and the padding box are that
    // area, and the content box is the area inside the padding. The color is recorded with them if the bottom layer is
    // attached to the content.
    //
    // A text-clipped part attached to the box or fixed to the viewport stays in place while the text scrolls, so its
    // runs are pinned segments (LayoutPaintPin). These runs are outside the group of a background whose layers blend,
    // because a segment cannot be inside a group.
    void scrolledBackground(const LayoutFragment* fragment, PrLayoutRect padding) {
        const LayoutTreeNode& n = layoutTreeNode(tree, fragment->node);
        if (fragment->node == tree->root || layoutColorStyle(styles, n.style).visibility != PrLayoutVisibility_Visible)
            return;
        const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(styles, n.style);
        const LayoutBackground& layers = layoutBackgroundAt(&styles->backgrounds, decoration.backgroundLayers);
        bool painted = prFloat16ToFloat(decoration.background.a) > 0;
        bool local = decoration.backgroundAttachment == PrLayoutBackgroundAttachment_Local;
        bool colorText = painted && decoration.backgroundClip == PrLayoutBackgroundClip_Text;
        bool localLayers = false;
        bool textLayers = false;
        for (uint32_t i = 0; i < layers.count; ++i) {
            const PrLayoutBackgroundLayer& layer = layers.layers[i];
            if (layer.clip == PrLayoutBackgroundClip_Text)
                textLayers = true;
            else if (layer.attachment == PrLayoutBackgroundAttachment_Local)
                localLayers = true;
        }
        bool localColor = painted && local && !colorText;
        if (!localColor && !localLayers && !colorText && !textLayers)
            return;
        const PrLayoutBoxStyle& box = layoutBoxStyle(styles, n.style);
        PrLayoutRect content = layoutScrollContent(tree, fragment, box);
        PrLayoutVec start{padding.left, padding.top};
        PrRect area = prLayoutRectToPx(layoutRectMoved(content, start - origin));
        PrLayoutRect inner = layoutPaddingBox(tree, fragment, box);
        PrRect framed{
            area.left - prLayoutUnitToPx(inner.left),
            area.top - prLayoutUnitToPx(inner.top),
            area.right + prLayoutUnitToPx(fragment->extent.x - inner.right),
            area.bottom + prLayoutUnitToPx(fragment->extent.y - inner.bottom),
        };
        LayoutSideFlags sliced = layoutFragmentSliced(styles, n.style, fragment);
        LayoutBackgroundBoxes boxes = layoutBackgroundBoxes(styles, fragment, sliced, box, framed);
        boxes.boxes[PrLayoutVisualBox_BorderBox] = boxes.boxes[PrLayoutVisualBox_PaddingBox];
        if (localColor || localLayers) {
            // The layers that scroll with the content blend among themselves, and with the color if it scrolls too.
            if (layers.blends)
                openBlending(boxes);
            if (localColor && paintColor(out(), decoration.background, boxes,
                    prLayoutBackgroundClipBox(decoration.backgroundClip)))
                recorded();
            for (uint32_t i = layers.count; i-- > 0;) {
                const PrLayoutBackgroundLayer& layer = layers.layers[i];
                if (layer.attachment == PrLayoutBackgroundAttachment_Local && layer.clip != PrLayoutBackgroundClip_Text &&
                        layoutBackgroundPaintLayer(tree->textures, &styles->compounds, layer, boxes, out()))
                    recorded();
            }
            if (layers.blends)
                closeGroup();
        }
        if (!colorText && !textLayers)
            return;

        // The text-clipped parts, masked by the text over the union of the content's area and the border box. The parts
        // attached to the box are placed in its border box, at the content's unscrolled position.
        PrLayoutVec corner = start - PrLayoutVec{inner.left, inner.top};
        PrRect border = prLayoutRectToPx(layoutRectMoved(layoutRectAt(kLayoutVecZero, fragment->extent), corner - origin));
        TextMask mask{.fragment = fragment, .at = corner, .area = prRectUnion(framed, border), .scrolls = true};
        TextClipRun run{.mask = &mask};
        LayoutBackgroundBoxes placed = layoutBackgroundBoxes(styles, fragment, sliced, box, border);
        bool fixedKnown = false;
        bool viewportFixed = false;
        auto pinOf = [&](const PrLayoutBackgroundLayer& layer) {
            if (layer.attachment == PrLayoutBackgroundAttachment_Local)
                return LayoutPaintPin_None;
            if (layer.attachment == PrLayoutBackgroundAttachment_Fixed && !fixedKnown) {
                viewportFixed = fixesToViewport(fragment->node, layers);
                fixedKnown = true;
            }
            bool fixed = layer.attachment == PrLayoutBackgroundAttachment_Fixed && viewportFixed;
            return fixed ? LayoutPaintPin_Viewport : LayoutPaintPin_Scrollport;
        };
        // Whether the next text-clipped layer below `i`, the part above it, is pinned to `pin`, so that it joins a run.
        // The other layers are recorded apart from these parts, and come between none of them.
        auto joins = [&](uint32_t i, LayoutPaintPin pin) {
            while (i-- > 0) {
                if (layers.layers[i].clip == PrLayoutBackgroundClip_Text)
                    return pinOf(layers.layers[i]) == pin;
            }
            return false;
        };
        if (colorText) {
            LayoutPaintPin pin = local ? LayoutPaintPin_None : LayoutPaintPin_Scrollport;
            textColor(run, pin, decoration.background, local ? boxes : placed, joins(layers.count, pin));
        }
        for (uint32_t i = layers.count; i-- > 0;) {
            const PrLayoutBackgroundLayer& layer = layers.layers[i];
            if (layer.clip != PrLayoutBackgroundClip_Text)
                continue;
            LayoutPaintPin pin = pinOf(layer);
            textLayer(run, pin, layer, pin == LayoutPaintPin_None ? boxes : placed, nullptr, joins(i, pin));
        }
        leaveTextRun(run);
        releaseTextMask(mask, run);
    }

    void pushClip(const LayoutFragment* fragment, PrLayoutRect rect) {
        uint32_t piece = layoutCacheSplitOf(tree->cache, fragment->node, fragment);
        container(fragment->node, piece, fragment, rect, LayoutContainerKind_Clip);
    }

    // A sticky box's content is recorded where it was laid out, and clipped by nothing of its own.
    PrLayoutVec pushSticky(LayoutContainerAt at) {
        container(at.container, at.piece, nullptr, kLayoutClipNone, LayoutContainerKind_Sticky);
        return kLayoutVecZero;
    }
    void popSticky() { leave(); }

    // The floats of a line-clamp container are clipped where they were laid out, with square corners. The clip depends
    // on the line-clamp container's content box, which no part inside the container checks when it is replayed, so none
    // of them is cached.
    void pushFloats(LayoutContainerAt at, PrLayoutRect clip) {
        LayoutNodeIndex node = at.container;
        LayoutNodeIndex clamp = layoutFloatsClamp(tree, node);
        for (uint32_t i = subtrees.count; i-- > 0;) {
            const Subtree& s = subtrees.data[i];
            if (s.run == 0 && s.fragment != nullptr && holdsBox(s.fragment->node, clamp))
                break;
            subtrees.data[i].placesOutside = true;
        }
        container(node, at.piece, nullptr, clip, LayoutContainerKind_Floats);
    }

    // Returns true if `node` is the box `box` or a box along its placements.
    bool holdsBox(LayoutNodeIndex node, LayoutNodeIndex box) const {
        if (node == kPrLayoutNodeNone)
            return false;
        for (LayoutNodeIndex at = box; at != kPrLayoutNodeNone; at = layoutCachePlacement(tree->cache, at).parent) {
            if (at == node)
                return true;
        }
        return false;
    }
    void popFloats() { leave(); }

    // Records the decoration that follows as a batch of its own, which popBoxClip embeds clipped to `rect`.
    void pushBoxClip(PrLayoutRect rect) {
        flush();
        held = true;
        heldClip = rect;
    }
    void popBoxClip() {
        flush();
        held = false;
    }

    // Returns true if the box `node` is the chunk's box or is inside it, so that what the chunk records of it is the
    // chunk's own.
    bool inChunk(LayoutNodeIndex node) const {
        for (LayoutNodeIndex at = node; at != kPrLayoutNodeNone; at = layoutTreeNode(tree, at).parent) {
            if (at == chunk->node)
                return true;
        }
        return false;
    }

    // Records what follows into the content of the piece `piece` of the container `node` (layoutNodeContainer), which
    // clips to `clip` and is of `kind`. Its box's fragment is `fragment`, which a sticky box and the container of a
    // line-clamp container's floats need not give. Only a scroll container has a scroll range and axes that a user
    // scrolls. A container around the chunk's box, which a box of a list escapes to, is recorded by a recording around
    // the chunk's. A container's content is entered once in each phase, and out of order for the boxes of lists in it.
    // It is one container of the chunk, recorded by the innermost recording that first enters it. A box that only clips
    // has a container for each fragment (Opened).
    void container(LayoutNodeIndex node, uint32_t piece, const LayoutFragment* PR_NULLABLE fragment, PrLayoutRect clip,
            LayoutContainerKind kind) {
        LayoutPaintContainerRef id{node, PaintRefKind_Container, piece};
        PrLayoutRect key = openedKey(kind, clip);
        bool entered = select(node, piece, key) != nullptr;
        LayoutPaintContainerRef ref = entered ? resolve(id) : id;
        LayoutNodeIndex owner = layoutContainerBox(node);
        if (ref.kind == PaintRefKind_Container && inChunk(owner) && !(entered && opensAround(node, piece))) {
            // The container opens after what is recorded so far, such as its box's own background, which plays beneath
            // it and is hit beneath it.
            nameNext();
            LayoutPaintRecording& to = into();
            PrLayoutVec port{layoutRectWidth(clip), layoutRectHeight(clip)};
            const PrLayoutBoxStyle& box = layoutBoxStyle(styles, layoutTreeNode(tree, owner).style);
            bool scrolls = kind == LayoutContainerKind_Scroll;
            LayoutPaintScroll made{
                .node = node,
                .piece = piece,
                .parent = current,
                .segment = to.segments.count,
                .order = named(),
                .clip = layoutClipMoved(clip, kLayoutVecZero - origin),
                .kind = kind,
                .box = kPaintScrollNone,
            };
            // A scroll container clips to less than its scrollport where its overflow clip edge or clip rectangle cuts
            // it, but the whole scrollport still decides the scroll range.
            PrLayoutRect clipped = scrolls ? layoutScrollClip(tree, fragment, clip) : clip;
            made.clip = layoutClipMoved(clipped, kLayoutVecZero - origin);
            if (kind == LayoutContainerKind_Scroll || kind == LayoutContainerKind_Clip)
                made.curved = layoutClipCorners(tree, fragment, clipped, made.corners);
            if (scrolls) {
                PrLayoutRect inner = layoutPaddingBox(tree, fragment, box);
                PrLayoutVec corner{clip.left - inner.left, clip.top - inner.top};
                LayoutPaintBox own{.rect = layoutRectAt(corner - origin, fragment->extent)};
                own.curved = layoutBorderCorners(tree, fragment, own.rect, own.corners);
                if (own.curved || own.rect != made.clip) {
                    made.box = to.boxes.count;
                    to.boxes.push(own);
                }
                made.content = layoutScrollContent(tree, fragment, box);
                made.range = layoutBoxScrollRange(box, port, made.content);
                made.portExtent = port;
                made.userAxes = layoutUserAxes(box);
                made.chainAxes = layoutChainAxes(box);
                bool visible = layoutColorStyle(styles, layoutTreeNode(tree, owner).style).visibility ==
                    PrLayoutVisibility_Visible;
                made.hit = layoutHitFinds(tree, fragment, visible);
            }
            ref = layoutPaintOwn(to.scrolls.count);
            open(node, piece, key, subtrees.count, to.scrolls.count);
            to.scrolls.push(made);
        }
        stack.push(id);
        segment(ref);
    }

    void popScroll() { leave(); }
    void popClip() { leave(); }

    // Names a box with a layer of its own at `offset`. The layer plays after what is recorded so far and before what
    // follows. Returns false for any other box, which the walk visits.
    bool takesLayer(const LayoutFragment* fragment, PrLayoutVec offset) {
        if (!layoutOwnsLayer(styles, layoutTreeNode(tree, fragment->node).style) &&
                !layoutIsolatesBlending(tree, fragment->node))
            return false;
        nameNext();
        into().layers.push(LayoutPaintLayer{
            fragment, offset - origin, current, into().segments.count, named(),
            fragment->node, LayoutPieceAt{kLayoutPieceNone, kLayoutPieceNone, kLayoutPieceNone},
        });
        return true;
    }

    // Names the inline box `node`, which has a layer of its own and whose opening part is on the line at `place`, in
    // the same way that takesLayer names a box. Its layer is placed at its container's border box, which is where the
    // container's content is.
    bool takesInlineLayer(LayoutNodeIndex node, const LayoutWalkPlace& place) {
        if (!layoutInlineOwnsLayer(styles, layoutTreeNode(tree, node).style))
            return false;
        nameNext();
        into().layers.push(LayoutPaintLayer{
            place.container, place.base - origin, current, into().segments.count,
            named(), node, place.at,
        });
        return true;
    }

    // Notes the list of a stacking context that the walk paints from, as the cache found it.
    void listed(LayoutNodeIndex context, uint32_t version) { into().lists.push(LayoutPaintListed{context, version}); }

    // Notes where the box `node` of a list paints: its fragment, or the fragment of an inline box's block container, at
    // `at`. If the box is placed through the box of an open subtree, that subtree's fragment determines its position.
    // If it is placed through the chunk's box, the chunk's fragment determines it. The subtrees inside the one that it
    // is placed through record its position separately, and the chunk does the same if it is placed through neither.
    // The box that it is placed through can move it while the chunk's fragment stays the same, so the recording is
    // current only while the box is where it was.
    void placed(LayoutNodeIndex node, const LayoutFragment* fragment, PrLayoutVec at) {
        LayoutNodeIndex reference = chunk->fragment->node;
        uint32_t through = 0;
        bool inner = false;
        for (LayoutNodeIndex p = layoutCachePlacement(tree->cache, node).parent; p != kPrLayoutNodeNone && !inner;
                p = layoutCachePlacement(tree->cache, p).parent) {
            inner = p == reference;
            for (uint32_t i = subtrees.count; i-- > through;) {
                if (subtrees.data[i].run == 0 && subtrees.data[i].fragment->node == p) {
                    through = i + 1;
                    break;
                }
            }
        }
        // A run of a list checks the positions of its boxes from its context, so it is not marked if the chunk's box or
        // an open subtree places the box.
        for (uint32_t i = through; i < subtrees.count; ++i) {
            if (!layoutPhaseIsList(subtrees.data[i].phase) || (!inner && through == 0))
                subtrees.data[i].placesOutside = true;
        }
        if (inner || through != 0)
            return;
        layoutFragmentRetain(fragment);
        LayoutPositioned positioned = layoutNodePositioned(tree, node);
        LayoutContainerAt container{positioned.container, positioned.containerPiece};
        chunk->outer.push(LayoutPaintPlaced{node, fragment, at, container});
    }

    // Returns the order of the next layer or slot among those that the innermost recording names.
    uint32_t named() { return into().layers.count + into().slots.count; }

    // Names a slot of embedded content with its content box `box` in the chunk's space. Like a layer, the slot plays
    // after what is recorded so far and before what follows.
    void slot(uint64_t embed, LayoutNodeIndex node, PrLayoutRect box, bool hit) {
        nameNext();
        into().slots.push(LayoutPaintSlot{
            .embed = embed,
            .node = node,
            .box = layoutRectMoved(box, kLayoutVecZero - origin),
            .scroll = current,
            .segment = into().segments.count,
            .order = named(),
            .hit = hit,
        });
    }

    // Names each of the tree's carets that stands in `fragment` after it, placed at `at`. The text around a caret
    // records as it would without one, so what a caret costs does not grow with its text. The search for the carets'
    // fragments runs once, since it visits the fragments of their nodes.
    void caretSlots(const LayoutFragment* fragment, PrLayoutVec at) {
        const RawArray<PrLayoutCaret>& carets = tree->carets.carets;
        if (carets.count == 0)
            return;
        if (!caretsSearched) {
            caretsSearched = true;
            caretFragments.resize(carets.count);
            for (uint32_t i = 0; i < carets.count; ++i) {
                const PrLayoutCaret& caret = carets.data[i];
                caretFragments.data[i] = nullptr;
                if (prLayoutNodeIsValid(static_cast<const PrLayoutTree*>(tree), caret.position.node)) {
                    caretFragments.data[i] = layoutCaretFragment(tree, layoutNodeIndex(tree, caret.position.node),
                        caret.position.offset, caret.affinity);
                }
            }
        }
        for (uint32_t i = 0; i < carets.count; ++i) {
            if (caretFragments.data[i] != fragment)
                continue;
            float along = layoutTextCaretAlong(tree, fragment, carets.data[i].position.offset);
            nameNext();
            into().slots.push(LayoutPaintSlot{
                .node = fragment->node,
                .box = layoutTextSpanRect(tree, fragment, at - origin, along, along + 1),
                .scroll = current,
                .segment = into().segments.count,
                .order = named(),
                .kind = LayoutSlotKind_Caret,
                .color = carets.data[i].color,
            });
        }
    }

    // Adds the border box `at` of `fragment` to the wheel region, with the area that its descendants reach, unless the
    // box clips them as a scroll container does.
    void region(const LayoutFragment* fragment, PrLayoutRect at) {
        PrLayoutRect rect = at;
        if (fragment->kind == LayoutFragmentKind_Box && !layoutFragmentScrolls(tree, fragment))
            rect = layoutRectUnion(rect, layoutRectMoved(fragment->overflow, PrLayoutVec{at.left, at.top}));
        into().regions.push(LayoutPaintRegion{layoutRectMoved(rect, kLayoutVecZero - origin), current});
    }

    // Boxes with effects are layers of their own, which the walk does not enter.
    void pushTransform(const PrDMatrix3&) { PR_ASSERT(false); }
    void pushOpacity(float) { PR_ASSERT(false); }

    // Counts a box or text run of `node` that is recorded again although nothing it paints has changed since
    // `previous`.
    void repainted(LayoutNodeIndex node) {
        if (previous == 0 || node == kPrLayoutNodeNone)
            return;
        const LayoutTreeNode& n = layoutTreeNode(tree, node);
        bool changed = n.paintSubtree >= previous ||
            (n.kind == PrLayoutNodeKind_Text && layoutTreeNode(tree, n.parent).paintChanged >= previous);
        if (!changed)
            ++stats->boxesRepaintedUnchanged;
    }

    // Records the column rules of the multi-column container `fragment`, whose border box is `rect`: one in the middle
    // of each gap between two adjacent columns of a column set that both hold content, as tall as the set
    // (css-multicol-1/#column-gaps-and-rules). The rule's width is snapped as a border's.
    void columnRules(const LayoutFragment* fragment, PrRect rect, const PrLayoutDecorationStyle& decoration) {
        float width = prLayoutUnitToPx(layoutBorderWidth(styles, decoration.columnRuleWidth));
        const LayoutFragment* last = nullptr;
        PrRect before{};
        bool any = false;
        for (uint32_t i = 0; i < fragment->childCount; ++i) {
            const LayoutChild& child = fragment->children[i];
            if ((child.fragment->flags & LayoutFragmentFlag_Column) == 0) {
                last = nullptr;
                continue;
            }
            PrRect column = prLayoutRectToPx(layoutRectAt(child.offset, child.fragment->extent));
            column = PrRect{
                column.left + rect.left, column.top + rect.top, column.right + rect.left,
                column.bottom + rect.top,
            };
            bool holds = child.fragment->childCount != 0;
            bool sameSet = last != nullptr && (column.top == before.top || column.left == before.left);
            if (holds && sameSet) {
                // Columns side by side in x have a vertical rule between them, and columns stacked in y, as a vertical
                // writing mode stacks them, a horizontal one.
                PrDrawBorder rule{};
                PrRect line;
                PrRectSide side;
                if (column.top == before.top && column.left != before.left) {
                    float middle = (prF32Min(column.right, before.right) + prF32Max(column.left, before.left)) / 2;
                    line = PrRect{middle - width / 2, column.top, middle + width / 2, column.bottom};
                    side = PrRectSide_Left;
                } else {
                    float middle = (prF32Min(column.bottom, before.bottom) + prF32Max(column.top, before.top)) / 2;
                    line = PrRect{column.left, middle - width / 2, column.right, middle + width / 2};
                    side = PrRectSide_Top;
                }
                rule.shape = prCornerRectRound(line, 0);
                rule.sides[side] = PrDrawBorderSide{
                    .width = width,
                    .style = decoration.columnRuleStyle,
                    .color = decoration.columnRuleColor,
                };
                prDrawListBorder(out(), &rule, {.edges = PrDrawEdges_Snapped});
                any = true;
            }
            last = holds ? child.fragment : nullptr;
            before = column;
        }
        if (any)
            recorded();
    }

    // What of its decoration a box paints, by its kind of table box (css-tables-3/#drawing-cell-backgrounds,
    // css-tables-3/#empty-cell-rendering). Corners do not apply to a track, nor to a table or cell whose borders
    // collapse (css-backgrounds-3/#corner-clipping).
    struct Decorated {
        bool shows;                     // false for a cell that empty-cells hides, which paints no decoration
        bool decorates;                 // it paints a background and shadows; false for a track or track group
        bool borders;                   // it paints its own border; false where its grid draws collapsed borders
        bool rounds;                    // its corners apply
    };

    // Returns what of its decoration the box `fragment`, styled by `style` and `box`, paints.
    Decorated decoratedAs(const LayoutFragment* fragment, PrLayoutStyleIndex style, const PrLayoutBoxStyle& box) const {
        Decorated decorated{.shows = true, .decorates = true, .borders = true, .rounds = true};
        if (box.display < PrLayoutDisplay_Table)
            return decorated;
        if (layoutDisplayIsTrack(box.display)) {
            decorated.decorates = false;
            decorated.borders = false;
        } else if (layoutIsTable(box) && (fragment->flags & LayoutFragmentFlag_Table) != 0) {
            decorated.borders = layoutTableStyle(styles, style).borderCollapse != PrLayoutBorderCollapse_Collapse;
        } else if (box.display == PrLayoutDisplay_TableCell) {
            decorated.borders = !layoutTableCellCollapses(tree, fragment->node);
            decorated.shows = !decorated.borders ||
                layoutColorStyle(styles, style).emptyCells != PrLayoutEmptyCells_Hide ||
                !layoutTableCellIsEmpty(fragment);
        }
        decorated.rounds = decorated.decorates && decorated.borders;
        return decorated;
    }

    // Returns true if the piece of a box with the border box `rect`, shaped `piece` with square corners at the sides
    // where it breaks, shows the same corners as the unbroken box shaped `whole` (stitched) cut to it: each corner of
    // `whole` that is a corner of the piece has the same radii and curves within the piece, and each other corner
    // curves outside it.
    static bool sameCorners(const PrCornerRect& whole, const PrCornerRect& piece, PrRect rect) {
        const PrVec2 points[PrRectCorner_Count] = {
            {whole.rect.left, whole.rect.top}, {whole.rect.right, whole.rect.top},
            {whole.rect.right, whole.rect.bottom}, {whole.rect.left, whole.rect.bottom},
        };
        const PrVec2 inward[PrRectCorner_Count] = {{1, 1}, {-1, 1}, {-1, -1}, {1, -1}};
        for (uint32_t i = 0; i < PrRectCorner_Count; ++i) {
            PrVec2 radii = whole.corners[i].radii;
            PrVec2 far{points[i].x + inward[i].x * radii.x, points[i].y + inward[i].y * radii.y};
            PrRect curve{
                prF32Min(points[i].x, far.x), prF32Min(points[i].y, far.y), prF32Max(points[i].x, far.x),
                prF32Max(points[i].y, far.y),
            };
            bool corner = points[i].x >= rect.left && points[i].x <= rect.right && points[i].y >= rect.top &&
                points[i].y <= rect.bottom;
            if (corner) {
                const PrCorner& own = piece.corners[i];
                if (own.radii.x != radii.x || own.radii.y != radii.y || own.shape != whole.corners[i].shape ||
                        curve.left < rect.left || curve.right > rect.right || curve.top < rect.top ||
                        curve.bottom > rect.bottom)
                    return false;
            } else if (radii.x > 0 && radii.y > 0 && curve.left < rect.right && curve.right > rect.left &&
                    curve.top < rect.bottom && curve.bottom > rect.top) {
                return false;
            }
        }
        return true;
    }

    // Records a box's background, unless the canvas took the background, and then its border. The background is its
    // color, within the box that its background-clip names, and its layers over it. A side at which an inline box
    // breaks across lines has no border (css-break-4/#break-decoration), and each of an inline box's fragments places
    // its background layers in its own boxes. A piece of a block-level box that a fragmentation break slices paints the
    // shadows, background and border of the unbroken box (layoutFragmentStitched), cut at the sides where it breaks, if
    // they differ from its own: if it has background layers, which are placed in the unbroken box, shadows, which no
    // broken side casts, or corners that differ (sameCorners). Its outline paints later, in the outlines phase
    // (outline).
    //
    // A table's tracks and track groups paint no decoration, only their outlines. Their cells paint their backgrounds
    // (gridBackgrounds). A table paints its background and border over its grid. A table or cell whose borders collapse
    // paints no border, because its grid draws the collapsed borders (gridBorders). A cell that empty-cells hides
    // paints nothing (css-tables-3/#empty-cell-rendering).
    void box(const LayoutFragment* fragment, PrLayoutRect at, bool visible, bool root) {
        ++visits;
        repainted(fragment->node);
        PrLayoutStyleIndex style = layoutFragmentStyle(tree, fragment);
        // A hidden box's descendants may show, and the wheel over them waits as well.
        const PrLayoutColorStyle& colors = layoutColorStyle(styles, style);
        if (colors.wheelEvents == PrLayoutWheelEvents_Blocking)
            region(fragment, at);
        if (!visible)
            return;
        // A box that takes the pointer in a scroll container that does not is where a user's scroll starts in it.
        if (colors.pointerEvents != PrLayoutPointerEvents_None && !currentTakes())
            bound(into().taken, layoutRectMoved(at, kLayoutVecZero - origin));
        const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(styles, style);
        const PrLayoutBoxStyle& box = layoutBoxStyle(styles, style);
        if (box.position != PrLayoutPosition_Static)
            raisePositioned(fragment, at, decoration, visible);
        Decorated decorated = decoratedAs(fragment, style, box);
        if (!decorated.shows)
            return;
        bool borders = decorated.borders;
        bool decorates = decorated.decorates;
        // A table decorates its grid. A replaced element that displays as a table is laid out as a replaced box, which
        // has no grid.
        if (layoutIsTable(box) && (fragment->flags & LayoutFragmentFlag_Table) != 0)
            at = layoutRectMoved(layoutFragmentTableGrid(fragment).rect, PrLayoutVec{at.left, at.top});
        PrRect rect = prLayoutRectToPx(layoutRectMoved(at, kLayoutVecZero - origin));
        bool rounded = decorated.rounds && layoutHasCorners(decoration);
        LayoutSideFlags sliced = layoutFragmentSliced(styles, style, fragment);
        PrCornerRect shape;
        if (rounded)
            shape = layoutBorderShape(styles, decoration, rect, sliced);
        else
            shape = prCornerRectRound(rect, 0);
        PrColor16 background = decoration.background;
        const LayoutBackground& layers = layoutBackgroundAt(&styles->backgrounds, decoration.backgroundLayers);
        bool cut = false;
        PrRect cutClip{};
        PrLayoutRect wholeAt{};
        if (decorates && sliced != 0 && layoutFragmentStitched(tree, fragment, at, &wholeAt)) {
            PrRect whole = prLayoutRectToPx(layoutRectMoved(wholeAt, kLayoutVecZero - origin));
            PrCornerRect wholeShape =
                rounded ? layoutBorderShape(styles, decoration, whole, 0) : prCornerRectRound(whole, 0);
            cut = layers.count != 0 || decoration.shadows != kPrLayoutShadowNone ||
                (rounded && !sameCorners(wholeShape, shape, rect));
            if (cut) {
                float unbounded = prLayoutUnitToPx(kLayoutClipUnbounded);
                cutClip = PrRect{-unbounded, -unbounded, unbounded, unbounded};
                float* sides[PrRectSide_Count] = {&cutClip.top, &cutClip.right, &cutClip.bottom, &cutClip.left};
                const float edges[PrRectSide_Count] = {rect.top, rect.right, rect.bottom, rect.left};
                for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
                    if ((sliced & (1u << side)) != 0)
                        *sides[side] = edges[side];
                }
                prDrawListPushClipRect(out(), cutClip, PrDrawEdges_Snapped);
                rect = whole;
                shape = wholeShape;
                sliced = 0;
            }
        }
        if (decorates && !root)
            shadows(decoration, box, shape, false);
        if (decorates && !root && (prFloat16ToFloat(background.a) > 0 || layers.count != 0)) {
            LayoutBackgroundBoxes boxes = layoutBackgroundBoxes(styles, fragment, sliced, box, rect);
            if (rounded) {
                uint32_t used = 1u << prLayoutBackgroundClipBox(decoration.backgroundClip);
                for (uint32_t i = 0; i < layers.count; ++i)
                    used |= 1u << prLayoutBackgroundClipBox(layers.layers[i].clip);
                layoutBackgroundRound(boxes, shape, used);
            }
            // The content of a scroll container records the parts of its background that are attached to the content or
            // clipped to its text (scrolledBackground).
            bool scrolls = layoutFragmentScrolls(tree, fragment);
            bool colorScrolls = scrolls && (decoration.backgroundAttachment == PrLayoutBackgroundAttachment_Local ||
                decoration.backgroundClip == PrLayoutBackgroundClip_Text);
            // The text that masks the background, and a group that blends it, cover only the piece of a box that is
            // cut.
            LayoutBackgroundBoxes bounds = boxes;
            if (cut) {
                bounds.boxes[PrLayoutVisualBox_BorderBox] = prRectIntersect(boxes.boxes[PrLayoutVisualBox_BorderBox], cutClip);
                if (bounds.area.right > bounds.area.left)
                    bounds.area = prRectIntersect(bounds.area, cutClip);
            }
            TextMask mask{
                .fragment = fragment,
                .at = PrLayoutVec{at.left, at.top},
                .area = bounds.boxes[PrLayoutVisualBox_BorderBox],
            };
            TextClipRun run{.mask = &mask};
            if (layers.blends)
                openBlending(bounds);
            PrColor16 color = colorScrolls ? PR_COLOR16(0, 0, 0, 0) : background;
            // No clip is open across a layer fixed to the viewport, which records a pinned segment: the cut then
            // closes, and clips the color and each layer on its own. A text-clipped color shows only in the piece's
            // text.
            bool pins = false;
            for (uint32_t i = 0; cut && i < layers.count; ++i)
                pins = pins || layers.layers[i].attachment == PrLayoutBackgroundAttachment_Fixed;
            pins = pins && fixesToViewport(fragment->node, layers);
            if (pins) {
                if (decoration.backgroundClip != PrLayoutBackgroundClip_Text) {
                    if (paintColor(out(), color, boxes, prLayoutBackgroundClipBox(decoration.backgroundClip)))
                        recorded();
                    color = PR_COLOR16(0, 0, 0, 0);
                }
                prDrawListPopClip(out());
            }
            paintBackground(fragment->node, color, boxes, decoration.backgroundClip, layers, boxes, scrolls,
                pins ? &cutClip : nullptr, run);
            if (pins)
                prDrawListPushClipRect(out(), cutClip, PrDrawEdges_Snapped);
            if (layers.blends)
                closeGroup();
            releaseTextMask(mask, run);
        }
        if (decorates && !root)
            shadows(decoration, box, shape, true);
        PrDrawBorder border{};
        border.shape = shape;
        bool any = false;
        for (uint32_t side = 0; borders && side < PrRectSide_Count; ++side) {
            bool broken = (sliced & (1u << side)) != 0;
            PrDrawBorderSide& s = border.sides[side];
            s.width = broken ? 0 : prLayoutUnitToPx(box.border[side]);
            s.style = broken ? PrDrawBorderStyle_None : decoration.borderStyle[side];
            s.color = decoration.borderColor[side];
            any = any || (s.width > 0 && prDrawBorderStylePaints(s.style) && prFloat16ToFloat(s.color.a) > 0);
        }
        if (any) {
            prDrawListBorder(out(), &border, {.edges = PrDrawEdges_Snapped});
            recorded();
        }
        if (cut) {
            prDrawListPopClip(out());
            rect = prLayoutRectToPx(layoutRectMoved(at, kLayoutVecZero - origin));
        }
        if (prDrawBorderStylePaints(decoration.columnRuleStyle) && decoration.columnRuleWidth > kLayoutUnitZero &&
                prFloat16ToFloat(decoration.columnRuleColor.a) > 0)
            columnRules(fragment, rect, decoration);
        // A scroll container's scrollbars that take room paint over its gutters, after its borders. Its content, which
        // its scrollport clips, does not reach them. An overlay's play over its layer's content
        // (LayoutSceneScrollbars).
        bool scrollbars = fragment->box.scrollbars != 0 &&
            (layoutFragmentGutters(fragment) != 0 || tree->scrollbarKind == PrLayoutScrollbarKind_Overlay);
        if (scrollbars && layoutFragmentScrolls(tree, fragment)) {
            nameNext();
            PrLayoutRect inner{
                at.left + box.border[PrRectSide_Left], at.top + box.border[PrRectSide_Top],
                at.right - box.border[PrRectSide_Right], at.bottom - box.border[PrRectSide_Bottom],
            };
            into().slots.push(LayoutPaintSlot{
                .node = fragment->node,
                .box = layoutRectMoved(inner, kLayoutVecZero - origin),
                .scroll = current,
                .segment = into().segments.count,
                .order = named(),
                .kind = LayoutSlotKind_Scrollbars,
                .clipped = held,
                .clip = held ? layoutRectMoved(heldClip, kLayoutVecZero - origin) : PrLayoutRect{},
            });
        }
    }

    // Records a box's outline (css-ui-4/#outline-props) around its border box, or around a table's whole box, captions
    // included. Its corners follow the border box's corners, except for a track, or a table or cell whose borders
    // collapse, which have square corners. A cell that empty-cells hides paints no outline, as it paints no decoration.
    // The box() visit of the box counts it as visited and repainted.
    void outline(const LayoutFragment* fragment, PrLayoutRect at, bool visible) {
        if (!visible)
            return;
        PrLayoutStyleIndex style = layoutFragmentStyle(tree, fragment);
        const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(styles, style);
        PrLayoutUnit outlineWidth = layoutBorderWidth(styles, decoration.outlineWidth);
        if (decoration.outlineStyle == PrDrawBorderStyle_None || outlineWidth <= kLayoutUnitZero ||
                prFloat16ToFloat(decoration.outlineColor.a) <= 0)
            return;
        Decorated decorated = decoratedAs(fragment, style, layoutBoxStyle(styles, style));
        if (!decorated.shows)
            return;
        bool rounded = decorated.rounds && layoutHasCorners(decoration);
        PrRect whole = prLayoutRectToPx(layoutRectMoved(at, kLayoutVecZero - origin));
        // A negative offset shrinks the outline into the border box, but the outline's outer edge is never smaller than
        // twice its width in either dimension (css-ui-4/#negative-offset). The offset snaps as the width does
        // (w3c/csswg-drafts#12906). The outline follows the border box's corners
        // (css-borders-4/#corner-shape-rendering): its inner edge is the border box's shape moved by the offset, grown
        // as a shadow's spread grows it or shrunk, and its outer edge is that edge grown by the width, whose curves the
        // width then insets back to the inner edge.
        float width = prLayoutUnitToPx(outlineWidth);
        float outset = prLayoutUnitToPx(layoutSnapBorderWidth(styles, decoration.outlineOffset)) + width;
        float outsetX = prF32Max(outset, (2 * width - (whole.right - whole.left)) / 2);
        float outsetY = prF32Max(outset, (2 * width - (whole.bottom - whole.top)) / 2);
        PrDrawBorder outline{};
        if (rounded) {
            PrCornerRect corners =
                layoutBorderShape(styles, decoration, whole, layoutFragmentSliced(styles, style, fragment));
            float offsetX = outsetX - width;
            float offsetY = outsetY - width;
            float grown[PrRectSide_Count] = {
                prF32Max(offsetY, 0), prF32Max(offsetX, 0), prF32Max(offsetY, 0),
                prF32Max(offsetX, 0),
            };
            float shrunk[PrRectSide_Count] = {
                prF32Max(-offsetY, 0), prF32Max(-offsetX, 0), prF32Max(-offsetY, 0),
                prF32Max(-offsetX, 0),
            };
            PrCornerRect inner = prCornerRectInset(prCornerRectOutset(corners, grown), shrunk);
            outline.shape = inner;
            outline.shape.rect = PrRect{
                inner.rect.left - width, inner.rect.top - width, inner.rect.right + width,
                inner.rect.bottom + width,
            };
            for (PrCorner& c : outline.shape.corners) {
                if (c.radii.x > 0 && c.radii.y > 0)
                    c.radii = PrVec2{c.radii.x + width, c.radii.y + width};
            }
        } else {
            outline.shape = prCornerRectRound(
                PrRect{whole.left - outsetX, whole.top - outsetY, whole.right + outsetX, whole.bottom + outsetY}, 0);
        }
        for (PrDrawBorderSide& s : outline.sides)
            s = PrDrawBorderSide{
                .width = prLayoutUnitToPx(outlineWidth),
                .style = decoration.outlineStyle,
                .color = decoration.outlineColor,
            };
        // The outline goes into a batch and a segment of outlines, which does not take the pointer.
        contentNow = LayoutPaintContent_Outlines;
        prDrawListBorder(out(), &outline, {.edges = PrDrawEdges_Snapped});
        recorded();
        contentNow = LayoutPaintContent_Other;
    }

    // Records the backgrounds of a table's column groups, columns, row groups and rows behind its cells, in that order
    // (css-tables-3/#drawing-cell-backgrounds). The table's fragment is `grid` at `at`, and holds its parts. A track's
    // background is positioned in the track's own box, and painted only within the border boxes of the cells that start
    // in the track. A cell starts in the first column, in column order, that its box overlaps. A cell that is hidden,
    // or that empty-cells hides, has none of these backgrounds. The backgrounds behind the cells of a track or cell
    // that paints whole paint with it instead, so that they move and stack with it.
    void gridBackgrounds(const LayoutFragment* grid, PrLayoutVec at) {
        tableColumns(grid, at);
        gridCells(grid, at, kPrLayoutNodeNone, PrLayoutRect{}, kPrLayoutNodeNone, PrLayoutRect{});
    }

    // Records the backgrounds of the tracks and track groups behind the cells of the row group, row or cell `part` at
    // `at`, which paints whole, so that they paint with it rather than with its table.
    void trackBackgrounds(const LayoutFragment* part, PrLayoutVec at) {
        LayoutNodeIndex node = part->node;
        LayoutNodeIndex table = kPrLayoutNodeNone;
        LayoutNodeIndex group = kPrLayoutNodeNone;
        LayoutNodeIndex row = kPrLayoutNodeNone;
        for (LayoutNodeIndex up = layoutTreeNode(tree, node).parent;
                up != kPrLayoutNodeNone && table == kPrLayoutNodeNone; up = layoutTreeNode(tree, up).parent) {
            const PrLayoutBoxStyle& box = layoutBoxStyle(styles, layoutTreeNode(tree, up).style);
            if (layoutIsTable(box))
                table = up;
            else if (box.display == PrLayoutDisplay_TableRow && row == kPrLayoutNodeNone)
                row = up;
            else if (layoutDisplayIsRowGroup(box.display) && group == kPrLayoutNodeNone)
                group = up;
        }
        const LayoutFragment* grid = table != kPrLayoutNodeNone ? layoutCachePlaced(tree->cache, table) : nullptr;
        if (grid == nullptr)
            return;
        PrLayoutVec position = layoutNodePosition(tree, node);
        auto rectOf = [&](LayoutNodeIndex box) {
            const LayoutFragment* f = box != kPrLayoutNodeNone ? layoutCachePlaced(tree->cache, box) : nullptr;
            if (f == nullptr)
                return PrLayoutRect{};
            return layoutRectAt(at + layoutNodePosition(tree, box) - position, f->extent);
        };
        tableColumns(grid, at + layoutNodePosition(tree, table) - position);
        PrLayoutRect rect = layoutRectAt(at, part->extent);
        PrLayoutDisplay display = layoutBoxStyle(styles, layoutTreeNode(tree, node).style).display;
        if (layoutDisplayIsRowGroup(display))
            gridCells(part, at, node, rect, kPrLayoutNodeNone, PrLayoutRect{});
        else if (display == PrLayoutDisplay_TableRow)
            gridCells(part, at, group, rectOf(group), node, rect);
        else
            cellBackgrounds(part, rect, group, rectOf(group), row, rectOf(row));
    }

    // Sets `columns` to the columns of the table `grid` at `at`, in order.
    void tableColumns(const LayoutFragment* grid, PrLayoutVec at) {
        columns.clear();
        for (uint32_t i = 0; i < grid->childCount; ++i) {
            const LayoutChild& child = grid->children[i];
            const LayoutFragment* f = child.fragment;
            if (f->node == kPrLayoutNodeNone)
                continue;
            PrLayoutDisplay display = layoutBoxStyle(styles, layoutTreeNode(tree, f->node).style).display;
            PrLayoutRect rect = layoutRectAt(at + child.offset, f->extent);
            if (display == PrLayoutDisplay_TableColumn) {
                columns.push(GridColumn{f->node, kPrLayoutNodeNone, rect, PrLayoutRect{}});
            } else if (display == PrLayoutDisplay_TableColumnGroup) {
                if (f->childCount == 0)
                    columns.push(GridColumn{kPrLayoutNodeNone, f->node, PrLayoutRect{}, rect});
                for (uint32_t k = 0; k < f->childCount; ++k) {
                    const LayoutChild& column = f->children[k];
                    columns.push(GridColumn{
                        column.fragment->node, f->node,
                        layoutRectAt(at + child.offset + column.offset, column.fragment->extent),
                        rect,
                    });
                }
            }
        }
    }

    // Records the track backgrounds behind each cell in `fragment` at `at`. The cells are in the row group `group` and
    // the row `row`, whose boxes are `groupRect` and `rowRect`, if those are not kPrLayoutNodeNone. A track or cell
    // that paints whole records its own (trackBackgrounds).
    void gridCells(const LayoutFragment* fragment, PrLayoutVec at, LayoutNodeIndex group, PrLayoutRect groupRect,
            LayoutNodeIndex row, PrLayoutRect rowRect) {
        for (uint32_t i = 0; i < fragment->childCount; ++i) {
            const LayoutChild& child = fragment->children[i];
            const LayoutFragment* f = child.fragment;
            if (f->kind != LayoutFragmentKind_Box)
                continue;
            if (styles->wholeTableParts != 0 && f->node != kPrLayoutNodeNone && layoutFragmentPaintsWhole(tree, f))
                continue;
            PrLayoutRect rect = layoutRectAt(at + child.offset, f->extent);
            PrLayoutDisplay display = PrLayoutDisplay_TableCell;
            if (f->node != kPrLayoutNodeNone)
                display = layoutBoxStyle(styles, layoutTreeNode(tree, f->node).style).display;
            if (layoutDisplayIsRowGroup(display))
                gridCells(f, at + child.offset, f->node, rect, kPrLayoutNodeNone, PrLayoutRect{});
            else if (display == PrLayoutDisplay_TableRow)
                gridCells(f, at + child.offset, group, groupRect, f->node, rect);
            else if (display == PrLayoutDisplay_TableCell)
                cellBackgrounds(f, rect, group, groupRect, row, rowRect);
        }
    }

    // Records the track backgrounds behind the cell `cell`, whose border box is `rect`, in the row group `group` and
    // the row `row`, whose boxes are `groupRect` and `rowRect`, if those are not kPrLayoutNodeNone.
    void cellBackgrounds(const LayoutFragment* cell, PrLayoutRect rect, LayoutNodeIndex group, PrLayoutRect groupRect,
            LayoutNodeIndex row, PrLayoutRect rowRect) {
        if (cell->node != kPrLayoutNodeNone) {
            PrLayoutStyleIndex style = layoutTreeNode(tree, cell->node).style;
            const PrLayoutColorStyle& color = layoutColorStyle(styles, style);
            if (color.visibility != PrLayoutVisibility_Visible ||
                    (color.emptyCells == PrLayoutEmptyCells_Hide && layoutTableCellIsEmpty(cell) &&
                        !layoutTableCellCollapses(tree, cell->node)))
                return;
        }
        for (uint32_t k = 0; k < columns.count; ++k) {
            const GridColumn& column = columns.data[k];
            PrLayoutRect area = column.node != kPrLayoutNodeNone ? column.rect : column.groupRect;
            if (!startsIn(area, rect))
                continue;
            trackBackground(column.group, column.groupRect, cell, rect);
            trackBackground(column.node, column.rect, cell, rect);
            break;
        }
        trackBackground(group, groupRect, cell, rect);
        trackBackground(row, rowRect, cell, rect);
    }

    // Returns true if the cell whose border box is `cell` starts in the column whose box is `area`: the boxes overlap,
    // or the column is collapsed and lies on the cell's start edge (css-tables-3/#visibility-collapse-track-rendering).
    static bool startsIn(PrLayoutRect area, PrLayoutRect cell) {
        if (area.right == area.left)
            return area.left >= cell.left && area.left < cell.right && area.top < cell.bottom && cell.top < area.bottom;
        PrLayoutRect meet = layoutRectIntersect(area, cell);
        return meet.right > meet.left && meet.bottom > meet.top;
    }

    // Records the background of the table track or track group `node`, if it is not kPrLayoutNodeNone and is visible.
    // The background is positioned in the box `area`, and painted over the whole of `cell`, the border box of the cell
    // `cellFragment` (css-tables-3/#drawing-cell-backgrounds). A text-clipped track background is clipped to the text
    // of that cell. A collapsed track has an empty box, and its background is positioned in the cell
    // (css-tables-3/#visibility-collapse-track-rendering).
    void trackBackground(LayoutNodeIndex node, PrLayoutRect area, const LayoutFragment* cellFragment, PrLayoutRect cell) {
        if (node == kPrLayoutNodeNone)
            return;
        if (area.right == area.left || area.bottom == area.top)
            area = cell;
        PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
        if (layoutColorStyle(styles, style).visibility != PrLayoutVisibility_Visible)
            return;
        const PrLayoutDecorationStyle& decoration = layoutDecorationStyle(styles, style);
        const LayoutBackground& layers = layoutBackgroundAt(&styles->backgrounds, decoration.backgroundLayers);
        if (prFloat16ToFloat(decoration.background.a) <= 0 && layers.count == 0)
            return;
        PrRect box = prLayoutRectToPx(layoutRectMoved(area, kLayoutVecZero - origin));
        PrRect clip = prLayoutRectToPx(layoutRectMoved(cell, kLayoutVecZero - origin));
        LayoutBackgroundBoxes boxes{.boxes = {box, box, box}, .area = clip};
        if (layers.blends)
            openBlending(boxes);
        LayoutBackgroundBoxes cellBoxes{.boxes = {clip, clip, clip}};
        TextMask mask{
            .fragment = cellFragment,
            .at = PrLayoutVec{cell.left, cell.top},
            .area = cellBoxes.boxes[PrLayoutVisualBox_BorderBox],
        };
        TextClipRun run{.mask = &mask};
        bool text = decoration.backgroundClip == PrLayoutBackgroundClip_Text;
        PrLayoutBackgroundClip colorClip = text ? PrLayoutBackgroundClip_Text : PrLayoutBackgroundClip_BorderBox;
        paintBackground(node, decoration.background, cellBoxes, colorClip, layers, boxes, false, &clip, run);
        if (layers.blends)
            closeGroup();
        releaseTextMask(mask, run);
    }

    // Records what the math box `fragment` at `at` draws beside its children, in its color: its rules, strokes and
    // glyphs (layoutFragmentMathData). It is out of line, because most walks reach no math box.
    PR_NOINLINE void math(const LayoutFragment* fragment, PrLayoutVec at) {
        LayoutMathData data = layoutFragmentMathData(fragment);
        if (data.paintCount == 0)
            return;
        PrColor16 color = layoutColorStyle(styles, layoutTreeNode(tree, fragment->node).style).color;
        PrVec2 offset = prLayoutVecToPx(at - origin);
        for (uint32_t i = 0; i < data.paintCount; ++i) {
            const LayoutMathPaint& p = data.paints[i];
            PrRect r{p.rect.left + offset.x, p.rect.top + offset.y, p.rect.right + offset.x, p.rect.bottom + offset.y};
            PrDrawStroke stroke = prDrawStrokeDefault();
            stroke.shape.width = p.thickness;
            switch (p.kind) {
                case LayoutMathPaintKind_Rule:
                    prDrawListRect(out(), r, {.color = color});
                    break;
                case LayoutMathPaintKind_Line:
                case LayoutMathPaintKind_Arrow: {
                    PrVec2 start{r.left, r.top};
                    PrVec2 end{r.right, r.bottom};
                    prDrawListLine(out(), start, end, {.color = color, .stroke = &stroke});
                    if (p.kind != LayoutMathPaintKind_Arrow)
                        break;
                    // A head of five strokes' length, back from the end along the line.
                    PrVec2 d{end.x - start.x, end.y - start.y};
                    float length = prF32Sqrt(d.x * d.x + d.y * d.y);
                    if (length <= 0)
                        break;
                    PrVec2 u{d.x / length, d.y / length};
                    float back = p.thickness * 5;
                    float side = p.thickness * 2.5f;
                    PrVec2 head[3] = {
                        end,
                        PrVec2{end.x - u.x * back - u.y * side, end.y - u.y * back + u.x * side},
                        PrVec2{end.x - u.x * back + u.y * side, end.y - u.y * back - u.x * side},
                    };
                    prDrawListPolylineContour(out(), head, 3, PrDrawContour_Closed, PrPathFillRule_NonZero, {.color = color});
                    break;
                }
                case LayoutMathPaintKind_Ellipse:
                    prDrawListEllipse(out(), PrVec2{(r.left + r.right) / 2, (r.top + r.bottom) / 2},
                        PrVec2{(r.right - r.left) / 2, (r.bottom - r.top) / 2}, 0, {.color = color, .stroke = &stroke});
                    break;
                case LayoutMathPaintKind_RoundBox:
                    prDrawListCornerRect(out(), prCornerRectRound(r, p.thickness * 4), {.color = color, .stroke = &stroke});
                    break;
                case LayoutMathPaintKind_Glyphs: {
                    PrFontGlyphRun run{};
                    run.font = p.font;
                    run.size = p.size;
                    run.glyphs = data.glyphs + p.glyphStart;
                    run.glyphCount = p.glyphCount;
                    if (p.mirrored)
                        prDrawListPushTransformAffine2(out(), PrAffine2{-1, 0, 0, 1, r.left + r.right, 0});
                    prDrawListGlyphs(out(), &run, offset, {.color = color});
                    if (p.mirrored)
                        prDrawListPopTransform(out());
                    break;
                }
                default:
                    break;
            }
            recorded();
        }
    }

    // Records the collapsed borders of the grid of a table, whose fragment is `table` at `at`, after its cells'
    // backgrounds (css-tables-3/#drawing-collapsed-borders-2). A solid segment is a rectangle, and any other style is
    // drawn as one side of its rectangle.
    void gridBorders(const LayoutFragment* table, PrLayoutVec at) {
        LayoutTableGrid grid = layoutFragmentTableGrid(table);
        for (uint32_t i = 0; i < grid.borderCount; ++i) {
            const LayoutGridBorder& segment = grid.borders[i];
            PrRect rect = prLayoutRectToPx(layoutRectMoved(segment.rect, at - origin));
            if (prFloat16ToFloat(segment.color.a) <= 0)
                continue;
            if (segment.style == PrDrawBorderStyle_Solid) {
                prDrawListRect(out(), rect, {.color = segment.color});
            } else {
                PrDrawBorder border{};
                border.shape = prCornerRectRound(rect, 0);
                bool across = segment.side == PrRectSide_Top || segment.side == PrRectSide_Bottom;
                border.sides[segment.side] = PrDrawBorderSide{
                    .width = across ? rect.bottom - rect.top : rect.right - rect.left,
                    .style = segment.style,
                    .color = segment.color,
                };
                prDrawListBorder(out(), &border, {});
            }
            recorded();
        }
    }

    // Writes the brush that draws the image of a replaced box over `covered`. The brush draws all of what the image
    // shows, upright if the content says so, at the content's limit, and resampled as the content's rendering says. The
    // image is asked for at the detail that `covered` shows in target pixels, so a large image in a small box realizes
    // a preview of about the box's size. If the rendering is Auto, the image is minified from mip levels if the cache
    // made them. Returns false if no texture of the image has arrived. The caller holds the image on the list that it
    // records the brush into.
    bool imageBrush(const LayoutReplaced& n, PrRect covered, PrDrawBrush* out) const {
        const PrTextureDesc& desc = *prTextureSourceDesc(n.image);
        PrUVec2 texels = n.upright ? prTextureDescDisplayedExtent(&desc) : desc.extent;
        float ratio = tree->styles->targetPixelRatio > 0 ? tree->styles->targetPixelRatio : 1;
        PrVec2 shown{(covered.right - covered.left) * ratio, (covered.bottom - covered.top) * ratio};
        // The cache decides whether the image needs mip levels at this size (PrTextureCacheFlag_Levels).
        bool smooth = n.rendering == PrLayoutImageRendering_Auto;
        PrTextureCacheAsk ask = prTextureCacheAskEncoded(smooth ? PrTextureCacheFlag_Levels : 0);
        ask.priority = n.priority;
        ask.detail = uint32_t(prF32Ceil(prF32Max(prF32Max(shown.x, shown.y), 1)));
        PrTextureTimeline timeline = n.timeline;
        const PrTextureTimeline* plays = n.timeline.id != 0 ? &timeline : nullptr;
        const PrTexture* texture = nullptr;
        if (!layoutTextureOf(tree->textures, n.image, ask, !n.still, plays, &texture))
            return false;
        PrTextureView view{};
        prTextureView(texture, &view);
        // The list that records the brush holds the texture.
        prTextureRelease(texture);
        bool minified = smooth && view.levelCount > 1;
        PrDrawSampling sampling = PrDrawSampling_Nearest;
        if (n.rendering == PrLayoutImageRendering_Auto)
            sampling = minified ? PrDrawSampling_Mipmap : PrDrawSampling_Linear;
        PrRect whole{0, 0, float(texels.x), float(texels.y)};
        PrDrawBrush brush = prDrawBrushImage(prDrawSourceTexture(texture, whole,
            n.upright ? desc.orientation : PrTextureOrientationFlags(0)), covered, sampling);
        brush.image.limit = n.limit;
        if (n.upright)
            prDrawBrushImageUpright(&brush, desc.orientation, PrRect{0, 0, float(desc.extent.x), float(desc.extent.y)});
        *out = brush;
        return true;
    }

    // Returns what the painter of the replaced box `node` draws at `extent`, with a reference the caller holds. The
    // node caches the drawing for one extent, unless the drawing awaits textures (prDrawListAwaited), which the tree
    // then waits for as it waits for an image's. A fresh recording draws again and bypasses the cache. The roots that
    // the painter draws are noted as the node's (LayoutTree::rootReaders).
    PrDrawList* painted(LayoutNodeIndex node, const LayoutReplaced& n, PrLayoutVec extent) {
        bool cached = subs != RecordSubs_Fresh;
        if (cached && n.content != nullptr && n.painted == extent) {
            prDrawListRetain(n.content);
            return n.content;
        }
        PrDrawList* drawing = prDrawListCreate();
        RawArray<LayoutRootReader>& readers = tree->rootReaders;
        for (uint32_t i = readers.count; i-- > 0;) {
            if (readers.data[i].replaced == node)
                readers.erase(i);
        }
        tree->painting = node;
        uint64_t arrivals = layoutTexturesArrivals(tree->textures);
        n.painter.paint(n.painter.context, prLayoutVecToPx(extent), drawing);
        tree->painting = kPrLayoutNodeNone;
        prDrawListFreeze(drawing);
        bool whole = layoutTexturesAwait(tree->textures, drawing, arrivals);
        if (cached && !whole) {
            prDrawListRelease(n.content);
            n.content = nullptr;
        } else if (cached) {
            prDrawListRelease(n.content);
            prDrawListRetain(drawing);
            n.content = drawing;
            n.painted = extent;
        }
        return drawing;
    }

    // Records a replaced box's content, clipped to its overflow clip edge: a list or an image fitted to the box, or
    // what its painter draws at the size that fitting gives it. The clip's edges snap as the content box's do. An image
    // paints as an image brush over the rectangle it is fitted to, whose edges snap too, so that an image that fills
    // the box covers whole target pixels. A list or a painter's drawing is placed with its origin on a target pixel.
    void replaced(const LayoutFragment* fragment, PrLayoutVec at, bool visible) {
        const LayoutReplaced& n = layoutReplaced(tree, fragment->node);
        if (!visible || n.contentKind == PrLayoutContentKind_None)
            return;
        if (n.contentKind == PrLayoutContentKind_Embed) {
            // Embedded content takes the pointer only if its element does: a frame whose pointer-events is none passes
            // the pointer to what lies beneath it, though other replaced content may take it.
            const PrLayoutColorStyle& color = layoutColorStyle(styles, layoutTreeNode(tree, fragment->node).style);
            slot(n.embed, fragment->node, layoutRectMoved(fragment->replaced.content, at),
                color.pointerEvents == PrLayoutPointerEvents_Auto);
            return;
        }
        PrLayoutStyleIndex style = layoutTreeNode(tree, fragment->node).style;
        PrLayoutRect box = layoutRectMoved(fragment->replaced.content, at - origin);
        PrLayoutVec fitted{};
        PrAffine2 placed = layoutFitContent(styles, layoutDecorationStyle(styles, style), n.natural, box, &fitted);
        // The natural space, the box's size along an axis that has no natural size.
        PrLayoutVec space{
            n.natural.width.raw >= 0 ? n.natural.width : layoutRectWidth(box),
            n.natural.height.raw >= 0 ? n.natural.height : layoutRectHeight(box),
        };
        PrDrawList* into = out();
        uint64_t key = markKey(fragment->node);
        if (key != 0)
            prDrawListPushMark(into, key);
        // In each axis that the box clips, the content is clipped to its overflow clip edge, which is the content box
        // by default, and to the curves of that edge's corners (css-overflow-4/#overflow-clip-margin).
        LayoutClips axes = layoutClips(layoutBoxStyle(styles, style));
        bool clips = axes.x || axes.y;
        if (clips) {
            PrLayoutRect edge = layoutOverflowClipEdge(tree, fragment, at - origin);
            if (!axes.x) {
                edge.left = layoutUnit(-kLayoutClipUnbounded.raw);
                edge.right = kLayoutClipUnbounded;
            }
            if (!axes.y) {
                edge.top = layoutUnit(-kLayoutClipUnbounded.raw);
                edge.bottom = kLayoutClipUnbounded;
            }
            PrCornerRect shape{.rect = prLayoutRectToPx(edge)};
            if (layoutClipCorners(tree, fragment, edge, shape.corners))
                prDrawListPushClipCornerRect(into, shape, PrDrawEdges_Snapped);
            else
                prDrawListPushClipRect(into, shape.rect, PrDrawEdges_Snapped);
        }
        if (n.contentKind == PrLayoutContentKind_Image) {
            PrVec2 extent = prLayoutVecToPx(space);
            PrRect drawn{placed.e, placed.f, placed.e + extent.x * placed.a, placed.f + extent.y * placed.d};
            // The list holds the texture that the brush draws, which follows the picture that the image shows.
            PrDrawBrush brush{};
            if (imageBrush(n, drawn, &brush))
                prDrawListRect(into, drawn, {.brush = &brush, .edges = PrDrawEdges_Snapped});
        } else if (n.contentKind == PrLayoutContentKind_Path) {
            // The view box is scaled over the natural space as an image is.
            PrVec2 extent = prLayoutVecToPx(space);
            const PrLayoutPath& path = n.path;
            float sx = path.viewBox.x > 0 ? extent.x / path.viewBox.x : 1;
            float sy = path.viewBox.y > 0 ? extent.y / path.viewBox.y : 1;
            PrAffine2 transform{
                .a = placed.a * sx,
                .b = placed.b * sx,
                .c = placed.c * sy,
                .d = placed.d * sy,
                .e = placed.e,
                .f = placed.f,
            };
            prDrawListPushTransformAffine2(into, transform);
            for (uint32_t i = 0; i < path.partCount; ++i) {
                const PrLayoutPathPart& part = path.parts[i];
                if (part.strokeWidth > 0) {
                    PrDrawStroke stroke = prDrawStrokeDefault();
                    stroke.shape.width = part.strokeWidth;
                    stroke.shape.join = path.join;
                    stroke.shape.startCap = path.cap;
                    stroke.shape.endCap = path.cap;
                    prDrawListPath(into, part.path, path.rule, {.color = path.color, .stroke = &stroke});
                } else {
                    prDrawListPath(into, part.path, path.rule, {.color = path.color});
                }
            }
            prDrawListPopTransform(into);
        } else {
            PrDrawList* content = nullptr;
            if (n.contentKind == PrLayoutContentKind_DrawList) {
                content = n.content;
                prDrawListRetain(content);
            } else {
                // A painter draws at the size that its natural space is fitted to, where a list would be scaled.
                content = painted(fragment->node, n, fitted);
                placed = prAffine2Translate(PrVec2{placed.e, placed.f});
            }
            // The content's extent, which fills the rectangle it is fitted to and snaps with it.
            PrVec2 extent;
            if (n.contentKind == PrLayoutContentKind_DrawList)
                extent = prLayoutVecToPx(space);
            else
                extent = prLayoutVecToPx(fitted);
            prDrawListPushTransformSnappedRect(into, prDAffine2FromAffine2(placed), extent);
            prDrawListEmbed(into, content, PrDVec2{0, 0});
            prDrawListPopTransform(into);
            prDrawListRelease(content);
        }
        if (clips)
            prDrawListPopClip(into);
        if (key != 0)
            prDrawListPopMark(into);
        recorded();
    }

    // Returns the key that marks the content of `node`: its key if the tree marks content, and zero otherwise.
    uint64_t markKey(LayoutNodeIndex node) const {
        return tree->marking == PrLayoutMarking_Content ? layoutTreeNode(tree, node).key : 0;
    }

    // Finds the bytes of the node's text that each glyph of the text fragment was shaped from. A glyph that starts a
    // cluster lies where the cluster's caret stop does along the line, and the glyphs after it up to the next stop
    // belong to the same cluster. A cluster runs to the next cluster in the order of the text.
    void glyphText(const LayoutFragment* fragment) {
        if ((fragment->flags & LayoutFragmentFlag_Ellipsing) != 0)
            return;
        const LayoutFragmentText& text = fragment->text;
        const LayoutCaretStop* stops = layoutFragmentTextStops(fragment);
        bool vertical = layoutStyleTraits(styles, layoutFragmentStyle(tree, fragment)).vertical;
        bool upright = vertical && fragment->turn == LayoutTextTurn_None;
        glyphStarts.resize(text.glyphCount);
        glyphEnds.resize(text.glyphCount);
        uint32_t stop = 0;
        for (uint32_t i = 0; i < text.glyphCount; ++i) {
            float along = upright ? text.glyphs[i].position.y : text.glyphs[i].position.x;
            while (stop + 1 < text.stopCount && stops[stop + 1].along <= along + 1e-3f)
                ++stop;
            glyphStarts.data[i] = stops[stop].byte;
        }
        // A glyph's characters end at the first stop in the text's order after their start, or at the end of the text.
        stopBytes.clear();
        for (uint32_t k = 0; k < text.stopCount; ++k)
            stopBytes.push(stops[k].byte);
        sortItems(stopBytes.span(), [](uint32_t a, uint32_t b) { return a < b; });
        for (uint32_t i = 0; i < text.glyphCount; ++i) {
            uint32_t lo = 0;
            uint32_t hi = stopBytes.count;
            while (lo < hi) {
                uint32_t mid = (lo + hi) / 2;
                if (stopBytes.data[mid] <= glyphStarts.data[i])
                    lo = mid + 1;
                else
                    hi = mid;
            }
            glyphEnds.data[i] = lo < stopBytes.count && stopBytes.data[lo] < text.end ? stopBytes.data[lo] : text.end;
        }
    }

    // Gives `run`, the glyphs from `first` of the fragment, its text and clusters, from the bytes that glyphText found.
    // White space that breaks lines reads as a space. White space at the end of the run that no glyph draws, as a space
    // that hangs or is removed at the end of a line, is left out, so that each glyph's characters are the ones that it
    // draws. An ellipsis is shaped from none of its node's text, so its runs carry no text.
    void runTextOf(const LayoutFragment* fragment, uint32_t first, PrFontGlyphRun* run) {
        if ((fragment->flags & LayoutFragmentFlag_Ellipsing) != 0)
            return;
        uint32_t begin = UINT32_MAX;
        uint32_t end = 0;
        uint32_t last = 0;
        for (uint32_t i = first; i < first + run->glyphCount; ++i) {
            begin = glyphStarts.data[i] < begin ? glyphStarts.data[i] : begin;
            end = glyphEnds.data[i] > end ? glyphEnds.data[i] : end;
            last = glyphStarts.data[i] > last ? glyphStarts.data[i] : last;
        }
        PrStringView source = layoutNodeText(tree, fragment->node);
        if (begin >= end || end > source.size)
            return;
        auto white = [](char c) { return c == ' ' || c == '\n' || c == '\r' || c == '\t'; };
        while (end > last + 1 && white(source.data[end - 1]))
            --end;
        runText.clear();
        for (uint32_t b = begin; b < end; ++b) {
            char c = source.data[b];
            runText.push(c == '\n' || c == '\r' || c == '\t' ? ' ' : c);
        }
        runClusters.resize(run->glyphCount);
        for (uint32_t i = 0; i < run->glyphCount; ++i)
            runClusters.data[i] = glyphStarts.data[first + i] - begin;
        run->text = PrStringView{runText.data, runText.count};
        run->clusters = runClusters.data;
    }

    // Records a text fragment's glyphs, one command for each of its font ranges. A fragment normally stays whole in its
    // batch, and the batch ends after the fragment if it holds enough commands. The exception is a fragment whose own
    // commands fill a batch, as a long line with many fonts may: its batch ends among its ranges. The ranges are in
    // placement order, so each batch holds a part of the line that playback can skip if it is outside the clip. A turn
    // is closed at the end of a batch and opened again in the next. Records the lines that decorate the text of a
    // horizontal fragment, which the boxes around it give: each box from the text's parent outward, to the first that
    // is an atomic inline, floats or is out of flow, whose content does not take the decoration of the boxes outside it
    // (css-text-decor-3/#line-decoration). Records the underlines and overlines if `under`, which paint below the text,
    // and the lines through it otherwise. Each line spans the fragment, placed by the metrics of its first font, in the
    // frame that snaps its glyphs. Where a text fragment falls along the text that a decorating box's lines span
    // (PrLayoutDecorationStyle): the length of that text before the fragment, and its whole length.
    struct TextSpan {
        float before = 0;
        float total = 0;
        bool found = false;
    };

    // Returns true if the node `node` is `box` or inside it.
    bool inside(LayoutNodeIndex node, LayoutNodeIndex box) const {
        for (LayoutNodeIndex n = node; n != kPrLayoutNodeNone; n = layoutTreeNode(tree, n).parent) {
            if (n == box)
                return true;
        }
        return false;
    }

    // Adds the text fragments of `box` in the lines of the block fragment `block` to `span`. A line on its own, if
    // `perLine`, starts the span again, and the line of `text` ends it. The box's text in a block in the flow of
    // `block` is a span of its own, which replaces `span` if it holds `text`, since a block breaks the box's lines.
    void addSpan(const LayoutFragment* block, LayoutNodeIndex box, const LayoutFragment* text, bool perLine,
            TextSpan* span) const {
        for (uint32_t i = 0; i < block->childCount && !(perLine && span->found); ++i) {
            const LayoutFragment* child = block->children[i].fragment;
            // An anonymous block box has no node, and is in flow.
            bool flows = child->node == kPrLayoutNodeNone || (!layoutIsAtomicInline(tree, child->node) &&
                !layoutIsOutOfFlow(tree, child->node) && !layoutIsFloat(tree, child->node));
            if (child->kind == LayoutFragmentKind_Box && flows) {
                TextSpan inner;
                addSpan(child, box, text, perLine, &inner);
                if (inner.found) {
                    *span = inner;
                    return;
                }
                continue;
            }
            if (child->kind != LayoutFragmentKind_Line)
                continue;
            if (perLine)
                *span = TextSpan{};
            for (uint32_t k = 0; k < child->childCount; ++k) {
                const LayoutFragment* piece = child->children[k].fragment;
                if (piece->kind != LayoutFragmentKind_Text || !inside(piece->node, box))
                    continue;
                if (piece == text) {
                    span->before = span->total;
                    span->found = true;
                }
                span->total += layoutTextLength(tree, piece);
            }
        }
    }

    // Returns where the text fragment `text` falls along the text of the decorating box `box`, in the block that holds
    // the box's lines: the box itself if it is a block, and otherwise the nearest block around it.
    TextSpan spanOf(LayoutNodeIndex box, const LayoutFragment* text) const {
        TextSpan span;
        const LayoutFragment* block = nullptr;
        for (LayoutNodeIndex n = box; n != kPrLayoutNodeNone && block == nullptr; n = layoutTreeNode(tree, n).parent) {
            const LayoutFragment* placed = layoutCachePlaced(tree->cache, n);
            if (placed != nullptr && placed->kind == LayoutFragmentKind_Box)
                block = placed;
        }
        if (block == nullptr)
            return span;
        PrLayoutStyleIndex style = layoutTreeNode(tree, box).style;
        bool perLine = layoutFragmentationStyle(styles, style).boxDecorationBreak == PrLayoutBoxDecorationBreak_Clone;
        addSpan(block, box, text, perLine, &span);
        return span;
    }

    // Records the lines of `wanted` that decorate the text `fragment` at `at`, and counts their commands.
    void decorate(const LayoutFragment* fragment, PrLayoutVec at, PrLayoutTextDecorationLines wanted) {
        counted(decorationLines(fragment, at, wanted, nullptr, prAffine2Identity(), [this]() { return out(); }));
    }

    // Counts `count` commands recorded into the batch.
    void counted(uint32_t count) {
        commands += count;
        stats->commandsRecorded += count;
        batched += count;
    }

    // Records the lines of `wanted` that the boxes around the text `fragment` at `at` decorate it with
    // (css-text-decor-4/#line-decoration), in `paint` if it is given and otherwise in each box's decoration color.
    // `frame` maps the space of the list's current commands onto the space of the paint's brush (inBrushSpace). Records
    // into the list that `into` returns, which it asks for only if a line paints. Returns the number of commands.
    template <typename IntoFn>
    uint32_t decorationLines(const LayoutFragment* fragment, PrLayoutVec at, PrLayoutTextDecorationLines wanted,
            const PrDrawPaint* PR_NULLABLE paint, PrAffine2 frame, IntoFn into) const {
        const LayoutFragmentText& text = fragment->text;
        if (text.glyphCount == 0 || text.rangeCount == 0 || fragment->turn != LayoutTextTurn_None ||
                layoutStyleTraits(styles, layoutFragmentStyle(tree, fragment)).vertical)
            return 0;
        const LayoutFragmentFontRange& range = layoutFragmentTextRanges(fragment)[0];
        const PrFont* font = layoutFragmentTextFonts(fragment)[range.font];
        float size = text.size * range.scale;
        PrVec2 offset = prLayoutVecToPx(at - origin);
        float baseline = text.glyphs[0].position.y;
        float length = layoutTextLength(tree, fragment);
        PrDrawList* target = nullptr;
        uint32_t count = 0;
        PrFontMetrics metrics{};
        PrAffine2 lineSpace = prAffine2Translate(PrVec2{0, offset.y});
        PrDrawBrush brush{};
        PrDrawPaint painted{};
        if (paint != nullptr)
            painted = inBrushSpace(*paint, prAffine2Concat(lineSpace, frame), &brush);
        for (LayoutNodeIndex n = layoutTreeNode(tree, fragment->node).parent; n != kPrLayoutNodeNone;
                n = layoutTreeNode(tree, n).parent) {
            const PrLayoutDecorationStyle& d = layoutDecorationStyle(styles, layoutTreeNode(tree, n).style);
            PrLayoutTextDecorationLines lines = PrLayoutTextDecorationLines(d.textDecorationLine & wanted);
            // The part of the fragment that the box's lines span, from the fragment's start: all of it, unless the box
            // insets its lines. The ends of the box's text move by the insets, which the fragment's own ends do not.
            float from = 0;
            float to = length;
            const PrLayoutLength* inset = d.textDecorationInset;
            uint64_t zero = prLayoutLengthPx(0).bits;
            bool insets = lines != 0 && (inset[0].bits != zero || inset[1].bits != zero);
            if (insets) {
                TextSpan span = spanOf(n, fragment);
                PrLayoutUnit base = prLayoutUnitFromPx(span.total);
                float start = prLayoutUnitToPx(layoutResolve(styles, inset[0], base));
                float end = span.total - prLayoutUnitToPx(layoutResolve(styles, inset[1], base));
                float fragmentEnd = span.before + length;
                float lo = span.before == 0 ? start : prF32Max(start, span.before);
                float hi = fragmentEnd >= span.total ? end : prF32Min(end, fragmentEnd);
                from = lo - span.before;
                to = hi - span.before;
                if (!span.found || !(to > from))
                    lines = 0;
            }
            for (PrLayoutTextDecorationLines line = 1; lines != 0 && line <= PrLayoutTextDecorationLine_LineThrough;
                    line = PrLayoutTextDecorationLines(line << 1)) {
                if ((lines & line) == 0)
                    continue;
                if (target == nullptr) {
                    metrics = prFontMetrics(font);
                    target = into();
                    prDrawListPushTransformSnapped(target, prDAffine2FromAffine2(lineSpace), PrDrawSnapFlag_Y);
                }
                bool through = line == PrLayoutTextDecorationLine_LineThrough;
                float thickness = (through ? metrics.strikeoutThickness : metrics.underlineThickness) * size;
                if (d.textDecorationThickness.raw > 0)
                    thickness = prLayoutUnitToPx(d.textDecorationThickness);
                thickness = thickness > 1 ? thickness : 1;
                float center = metrics.underlinePosition * size;
                bool offsetGiven = (d.textUnderline & PrLayoutTextUnderlineFlag_Offset) != 0;
                if (line == PrLayoutTextDecorationLine_Underline && offsetGiven) {
                    // The offset is from the font's underline top, or else from the baseline.
                    float top = 0;
                    if ((d.textUnderline & PrLayoutTextUnderlineFlag_FromFont) != 0)
                        top = (metrics.underlinePosition - metrics.underlineThickness / 2) * size;
                    center = top + prLayoutUnitToPx(d.textUnderlineOffset) + thickness / 2;
                }
                if (line == PrLayoutTextDecorationLine_Overline)
                    center = -metrics.ascent * size + thickness / 2;
                else if (line == PrLayoutTextDecorationLine_LineThrough)
                    center = metrics.strikeoutPosition * size;
                // A straight line covers whole pixels, with its top edge on one, as the baseline is, so that lines that
                // meet or overlap are as solid as one.
                if (d.textDecorationStyle != PrDrawDecorationStyle_Wavy) {
                    thickness = prF32Max(prF32Round(thickness), 1);
                    float top = prF32Round(baseline + center - thickness / 2);
                    center = top + thickness / 2 - baseline;
                }
                PrDrawDecoration drawn{
                    .origin = PrVec2{offset.x + from, baseline + center},
                    .length = to - from,
                    .thickness = thickness,
                    .style = d.textDecorationStyle,
                    .wavelength = thickness * 4,
                    .amplitude = thickness,
                };
                prDrawListDecoration(target, &drawn,
                    paint != nullptr ? painted : PrDrawPaint{.color = d.textDecorationColor});
                ++count;
            }
            if (layoutIsAtomicInline(tree, n) || layoutIsOutOfFlow(tree, n) || layoutIsFloat(tree, n))
                break;
        }
        if (target != nullptr) {
            prDrawListPopTransform(target);
            count += 2;
        }
        return count;
    }

    // Returns the record that the text `fragment` paints its glyphs in. An ellipsis paints in the record of its block
    // container (layoutEllipsisStyle).
    PrLayoutStyleIndex textStyle(const LayoutFragment* fragment) const {
        if ((fragment->flags & LayoutFragmentFlag_Ellipsing) != 0)
            return layoutEllipsisStyle(tree, fragment);
        return layoutFragmentStyle(tree, fragment);
    }

    void text(const LayoutFragment* fragment, PrLayoutVec at, bool visible, uint32_t drawn) {
        ++visits;
        repainted(fragment->node);
        const LayoutFragmentText& text = fragment->text;
        if (!visible)
            return;
        const LayoutHighlights* highlights = layoutTextHighlights(tree, fragment->node);
        if (highlights != nullptr) {
            marked(fragment, at, highlights, drawn);
            caretSlots(fragment, at);
            return;
        }
        if (text.glyphCount == 0 || drawn == 0) {
            caretSlots(fragment, at);
            return;
        }
        decorate(fragment, at, PrLayoutTextDecorationLine_Underline | PrLayoutTextDecorationLine_Overline);
        PrVec2 offset = prLayoutVecToPx(at - origin);
        PrColor16 color = layoutColorStyle(styles, textStyle(fragment)).color;
        // The glyphs are placed from the fragment's corner, in the frame of a horizontal line that a turn rotates by a
        // quarter turn about that corner, or by the run's origin if they are not turned. A pushed translation carries
        // the fragment's position in the block axis and snaps it to a target pixel, which puts the baseline there too,
        // since metrics are whole target pixels. Along the line, glyphs stay where layout placed them, by the run's
        // origin.
        bool turned = fragment->turn != LayoutTextTurn_None;
        bool vertical = layoutStyleTraits(styles, layoutFragmentStyle(tree, fragment)).vertical;
        PrAffine2 placed = vertical ? prAffine2Translate(PrVec2{offset.x, 0}) : prAffine2Translate(PrVec2{0, offset.y});
        PrVec2 pen = vertical ? PrVec2{0, offset.y} : PrVec2{offset.x, 0};
        PrDrawSnapFlags blockAxis = vertical ? PrDrawSnapFlag_X : PrDrawSnapFlag_Y;
        if (turned) {
            PrVec2 extent = prLayoutVecToPx(fragment->extent);
            if (fragment->turn == LayoutTextTurn_Clockwise)
                placed = PrAffine2{0, 1, -1, 0, offset.x + extent.x, offset.y};
            else
                placed = PrAffine2{0, -1, 1, 0, offset.x, offset.y + extent.y};
            pen = PrVec2{};
            blockAxis = PrDrawSnapFlag_X;
        }
        const PrFont* const* fonts = layoutFragmentTextFonts(fragment);
        const LayoutFragmentFontRange* ranges = layoutFragmentTextRanges(fragment);
        uint64_t key = markKey(fragment->node);
        if (key != 0)
            glyphText(fragment);
        PrDrawList* into = nullptr;     // the batch being recorded into, with the frame pushed
        uint32_t own = 0;               // the commands of the fragment in that batch
        uint32_t start = 0;
        for (uint32_t i = 0; i < text.rangeCount && start < drawn; ++i) {
            if (into == nullptr) {
                into = out();
                own = 0;
                prDrawListPushTransformSnapped(into, prDAffine2FromAffine2(placed), blockAxis);
                if (key != 0)
                    prDrawListPushMark(into, key);
            }
            PrFontGlyphRun run{};
            run.font = fonts[ranges[i].font];
            run.size = text.size * ranges[i].scale;
            run.glyphs = text.glyphs + start;
            run.glyphCount = (ranges[i].glyphEnd < drawn ? ranges[i].glyphEnd : drawn) - start;
            if (key != 0)
                runTextOf(fragment, start, &run);
            prDrawListGlyphs(into, &run, pen, {.color = color});
            start = ranges[i].glyphEnd;
            ++commands;
            ++stats->commandsRecorded;
            ++batched;
            ++own;
            if (batched >= kPaintBatch && (i + 1 == text.rangeCount || own >= kPaintBatch)) {
                if (key != 0)
                    prDrawListPopMark(into);
                prDrawListPopTransform(into);
                flush();
                into = nullptr;
            }
        }
        if (into != nullptr) {
            if (key != 0)
                prDrawListPopMark(into);
            prDrawListPopTransform(into);
        }
        decorate(fragment, at, PrLayoutTextDecorationLine_LineThrough);
        ++stats->textFragmentsRecorded;
        stats->glyphCommandsRecorded += text.rangeCount;
        caretSlots(fragment, at);
    }

    // Records a text fragment that has highlights, in one batch: the backgrounds of its highlights, then its glyphs,
    // clipped to each stretch along its line that one color paints (css-pseudo-4/#highlight-painting).
    void marked(const LayoutFragment* fragment, PrLayoutVec at, const LayoutHighlights* highlights, uint32_t drawn) {
        const LayoutFragmentText& text = fragment->text;
        PrLayoutVec offset = at - origin;
        PrColor16 base = layoutColorStyle(styles, textStyle(fragment)).color;
        float length = layoutTextLength(tree, fragment);
        uint32_t start = layoutTextStart(fragment);
        uint32_t before = commands;
        decorate(fragment, at, PrLayoutTextDecorationLine_Underline | PrLayoutTextDecorationLine_Overline);
        PrDrawList* into = out();
        auto record = [&]() {
            ++commands;
            ++stats->commandsRecorded;
            ++batched;
        };
        RawArray<HighlightStretch>& stretches = highlightStretches;
        stretches.clear();
        // Only the ranges that reach the fragment matter, which keeps the cost of a long text's many lines in
        // proportion to its ranges.
        layoutHighlightsReaching(highlights, start, text.end, highlightsReaching);
        for (uint32_t r = 0; r < highlightsReaching.count; ++r) {
            uint32_t i = highlightsReaching.data[r];
            const PrLayoutHighlight& h = highlights->ranges.data[i];
            uint32_t from = h.start > start ? h.start : start;
            uint32_t to = h.end < text.end ? h.end : text.end;
            if (from >= to)
                continue;
            float a = layoutTextCaretAlong(tree, fragment, from);
            float b = layoutTextCaretAlong(tree, fragment, to);
            stretches.push(HighlightStretch{a < b ? a : b, a < b ? b : a, i});
            // A highlight's background snaps its edges to pixels, as a box's background does.
            if (h.background.a > 0) {
                PrRect rect = prLayoutRectToPx(layoutTextSpanRect(tree, fragment, offset, a, b));
                prDrawListRect(into, rect, {.color = h.background, .edges = PrDrawEdges_Snapped});
                record();
            }
        }
        // The cuts along the line where a highlight starts or ends divide it into stretches of one color each. A
        // stretch is painted in the color of the last highlight that covers it, or in the text's own.
        RawArray<float>& cuts = highlightCuts;
        cuts.clear();
        cuts.push(-kPrF32Infinity);
        for (uint32_t i = 0; i < stretches.count; ++i) {
            if (stretches.data[i].lo < stretches.data[i].hi && highlights->ranges.data[stretches.data[i].range].color.a > 0) {
                cuts.push(stretches.data[i].lo);
                cuts.push(stretches.data[i].hi);
            }
        }
        cuts.push(kPrF32Infinity);
        sortItems(cuts.span(), [](float a, float b) { return a < b; });
        for (uint32_t c = 0; text.glyphCount != 0 && c + 1 < cuts.count; ++c) {
            float lo = cuts.data[c];
            float hi = cuts.data[c + 1];
            if (lo >= hi)
                continue;
            float middle = lo == -kPrF32Infinity ? hi - 1 : hi == kPrF32Infinity ? lo + 1 : (lo + hi) / 2;
            PrColor16 color = base;
            for (uint32_t i = 0; i < stretches.count; ++i) {
                const HighlightStretch& stretch = stretches.data[i];
                const PrLayoutHighlight& h = highlights->ranges.data[stretch.range];
                if (h.color.a > 0 && stretch.lo <= middle && middle < stretch.hi)
                    color = h.color;
            }
            // Glyphs reach past the fragment's content area, so the clip reaches an em past it across the line.
            bool whole = cuts.count == 2;
            if (!whole) {
                PrRect clip = prLayoutRectToPx(layoutTextSpanRect(tree, fragment, offset,
                    lo == -kPrF32Infinity ? -text.size : lo, hi == kPrF32Infinity ? length + text.size : hi));
                bool vertical = layoutStyleTraits(styles, layoutFragmentStyle(tree, fragment)).vertical;
                if (vertical) {
                    clip.left -= text.size;
                    clip.right += text.size;
                } else {
                    clip.top -= text.size;
                    clip.bottom += text.size;
                }
                prDrawListPushClipRect(into, clip, PrDrawEdges_Aliased);
                record();
            }
            glyphs(into, fragment, offset, color, drawn);
            if (!whole) {
                prDrawListPopClip(into);
                record();
            }
        }
        // The lines under the text paint in front of its glyphs, in the order of their highlights. A line sits on the
        // block-end side of the content area, and its wave is in phase along the whole line, so that the lines of
        // neighboring stretches meet.
        bool vertical = layoutStyleTraits(styles, layoutFragmentStyle(tree, fragment)).vertical;
        float thickness = text.size / 14 > 1 ? text.size / 14 : 1;
        for (uint32_t i = 0; i < stretches.count; ++i) {
            const HighlightStretch& stretch = stretches.data[i];
            const PrLayoutHighlight& h = highlights->ranges.data[stretch.range];
            if (h.underline.a <= 0 || stretch.lo >= stretch.hi)
                continue;
            PrRect span = prLayoutRectToPx(layoutTextSpanRect(tree, fragment, offset, stretch.lo, stretch.hi));
            PrDrawDecoration line{
                .length = stretch.hi - stretch.lo,
                .thickness = thickness,
                .style = h.underlineStyle,
                .wavelength = thickness * 4,
                .amplitude = thickness,
                .phase = stretch.lo,
            };
            float inset = thickness / 2 + (h.underlineStyle == PrDrawDecorationStyle_Wavy ? thickness : 0);
            if (vertical) {
                prDrawListPushTransformAffine2(into, PrAffine2{0, 1, -1, 0, span.left + inset, span.top});
                prDrawListDecoration(into, &line, {.color = h.underline});
                prDrawListPopTransform(into);
                record();
                record();
            } else {
                line.origin = PrVec2{span.left, span.bottom - inset};
                prDrawListDecoration(into, &line, {.color = h.underline});
            }
            record();
        }
        decorate(fragment, at, PrLayoutTextDecorationLine_LineThrough);
        ++stats->textFragmentsRecorded;
        if (commands != before && batched >= kPaintBatch)
            flush();
    }

    // Returns `paint` for commands in a space that `frame` maps onto the space of its brush, if it has one: its brush
    // is copied to `storage`, moved by the inverse of `frame`, and the paint returned points to it. The snapping of a
    // transform that the commands are in moves them by less than a pixel, which the brush does not follow.
    static PrDrawPaint inBrushSpace(const PrDrawPaint& paint, PrAffine2 frame, PrDrawBrush* storage) {
        PrAffine2 inverse{};
        if (paint.brush == nullptr || !prAffine2Invert(frame, &inverse))
            return paint;
        *storage = *paint.brush;
        storage->transform = prAffine2Concat(storage->transform, inverse);
        PrDrawPaint moved = paint;
        moved.brush = storage;
        return moved;
    }

    // Records the glyphs of a text fragment at `offset` from the origin in `color`, one command for each of its font
    // ranges, as text does, and counts the commands.
    void glyphs(PrDrawList* into, const LayoutFragment* fragment, PrLayoutVec offset, PrColor16 color, uint32_t drawn) {
        counted(glyphCommands(into, fragment, offset, {.color = color}, prAffine2Identity(), drawn,
            markKey(fragment->node)));
        stats->glyphCommandsRecorded += fragment->text.rangeCount;
    }

    // Records the glyphs of a text fragment at `offset` from the origin into `into` in `paint`, one command for each of
    // its font ranges, inside the content mark `key` unless it is 0. `frame` maps the space of the list's current
    // commands onto the space of the paint's brush (inBrushSpace). Returns the number of commands, not counting the
    // mark's.
    uint32_t glyphCommands(PrDrawList* into, const LayoutFragment* fragment, PrLayoutVec offset, const PrDrawPaint& paint,
            PrAffine2 frame, uint32_t drawn, uint64_t key) {
        const LayoutFragmentText& text = fragment->text;
        PrVec2 at = prLayoutVecToPx(offset);
        bool turned = fragment->turn != LayoutTextTurn_None;
        bool vertical = layoutStyleTraits(styles, layoutFragmentStyle(tree, fragment)).vertical;
        PrAffine2 placed = vertical ? prAffine2Translate(PrVec2{at.x, 0}) : prAffine2Translate(PrVec2{0, at.y});
        PrVec2 pen = vertical ? PrVec2{0, at.y} : PrVec2{at.x, 0};
        PrDrawSnapFlags blockAxis = vertical ? PrDrawSnapFlag_X : PrDrawSnapFlag_Y;
        if (turned) {
            PrVec2 extent = prLayoutVecToPx(fragment->extent);
            if (fragment->turn == LayoutTextTurn_Clockwise)
                placed = PrAffine2{0, 1, -1, 0, at.x + extent.x, at.y};
            else
                placed = PrAffine2{0, -1, 1, 0, at.x, at.y + extent.y};
            pen = PrVec2{};
            blockAxis = PrDrawSnapFlag_X;
        }
        prDrawListPushTransformSnapped(into, prDAffine2FromAffine2(placed), blockAxis);
        PrDrawBrush brush{};
        PrDrawPaint painted = inBrushSpace(paint, prAffine2Concat(placed, frame), &brush);
        const PrFont* const* fonts = layoutFragmentTextFonts(fragment);
        const LayoutFragmentFontRange* ranges = layoutFragmentTextRanges(fragment);
        if (key != 0) {
            glyphText(fragment);
            prDrawListPushMark(into, key);
        }
        uint32_t start = 0;
        for (uint32_t i = 0; i < text.rangeCount && start < drawn; ++i) {
            PrFontGlyphRun run{};
            run.font = fonts[ranges[i].font];
            run.size = text.size * ranges[i].scale;
            run.glyphs = text.glyphs + start;
            run.glyphCount = (ranges[i].glyphEnd < drawn ? ranges[i].glyphEnd : drawn) - start;
            if (key != 0)
                runTextOf(fragment, start, &run);
            prDrawListGlyphs(into, &run, pen, painted);
            start = ranges[i].glyphEnd;
        }
        if (key != 0)
            prDrawListPopMark(into);
        prDrawListPopTransform(into);
        return text.rangeCount + 2;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Chunks

// Frees what a chunk holds except its node, keeping its storage.
void resetChunk(LayoutPaintChunk& chunk) {
    layoutFragmentRelease(chunk.fragment);
    chunk.fragment = nullptr;
    clearRecording(chunk);
    for (uint32_t i = 0; i < chunk.outer.count; ++i)
        layoutFragmentRelease(chunk.outer.data[i].fragment);
    chunk.outer.clear();
}

// Frees what a chunk holds and its storage.
void destroyChunk(LayoutPaintChunk& chunk) {
    resetChunk(chunk);
    resetRecording(chunk);
    releaseOuter(chunk.outer);
}

// Returns true if the lists that a chunk painted from are the ones it found, and the boxes it placed from outside its
// box are where they were (LayoutPaintChunk::outer): the same fragments, at the same positions relative to the chunk's
// box, in the same containers.
bool outerCurrent(const LayoutTree* tree, const LayoutPaintChunk& chunk) {
    for (uint32_t i = 0; i < chunk.lists.count; ++i) {
        if (!layoutStackingListIs(tree, chunk.lists.data[i].context, chunk.lists.data[i].version))
            return false;
    }
    if (chunk.outer.count == 0)
        return true;
    PrLayoutVec reference = layoutNodePosition(tree, chunk.fragment->node);
    for (uint32_t i = 0; i < chunk.outer.count; ++i) {
        const LayoutPaintPlaced& placed = chunk.outer.data[i];
        LayoutNodeIndex node = placed.node;
        if (node >= tree->nodes.count || !tree->nodes.data[node].live)
            return false;
        bool inlineBox = layoutIsInlineBox(tree, node);
        LayoutNodeIndex holder = inlineBox ? layoutCachePlacement(tree->cache, node).parent : node;
        // The pieces of a box after its first, which a fragmentation break makes, are not kept.
        if (holder == kPrLayoutNodeNone || layoutCachePlaced(tree->cache, holder) != placed.fragment ||
                (!inlineBox && layoutCacheSplits(tree->cache, node).count() != 0))
            return false;
        LayoutPositioned positioned = layoutNodePositioned(tree, node);
        if (positioned.position - reference != placed.offset ||
                !(LayoutContainerAt{positioned.container, positioned.containerPiece} == placed.container))
            return false;
    }
    return true;
}

// Returns true if a chunk's recording is what recording the box `fragment` would give: the fragment is the one it
// recorded, the boxes it placed from outside it are where they were, and nothing it read from its nodes has changed
// since. A change to the box's own effects does not count, because effects apply around the recording.
bool isCurrent(const LayoutTree* tree, const LayoutPaintChunk& chunk, const LayoutFragment* fragment,
        LayoutPieceAt opening, bool root) {
    if (chunk.fragment != fragment || chunk.opening.child != opening.child || chunk.opening.line != opening.line ||
            chunk.root != root || !outerCurrent(tree, chunk))
        return false;
    // An inline box's recording reads only its pieces, which are fragments of its descendants. The descendants mark the
    // box when they change.
    bool changed;
    if (chunk.node != fragment->node)
        changed = layoutTreeNode(tree, chunk.node).paintSubtree >= chunk.recorded;
    else
        changed = changedSince(tree, fragment, chunk.recorded);
    if (changed)
        return false;
    // A box named as a layer must still have a layer of its own. An inline box is checked by its node, separately from
    // its container's fragment.
    for (uint32_t i = 0; i < chunk.layers.count; ++i) {
        const LayoutPaintLayer& layer = chunk.layers.data[i];
        PrLayoutStyleIndex style = layoutTreeNode(tree, layer.node).style;
        bool owns;
        if (layer.node != layer.fragment->node)
            owns = layoutInlineOwnsLayer(tree->styles, style);
        else
            owns = layoutOwnsLayer(tree->styles, style) || layoutIsolatesBlending(tree, layer.node);
        if (!owns)
            return false;
    }
    return true;
}

// Records the body of the box `fragment` into the chunk, in the box's own space, in the containers it paints in.
void record(LayoutTree* tree, LayoutPaintChunk& chunk, const LayoutFragment* fragment, LayoutPieceAt opening, bool root,
        RecordSubs subs) {
    bool reused = subs == RecordSubs_Cached && chunk.fragment == fragment && (tree->paintedFor & LayoutInputFlag_Layout) == 0;
    uint32_t previous = reused ? chunk.recorded : 0;
    resetChunk(chunk);
    layoutFragmentRetain(fragment);
    chunk.fragment = fragment;
    chunk.opening = opening;
    chunk.root = root;
    chunk.recorded = tree->paint.paints;
    Painter painter{
        .tree = tree,
        .styles = tree->styles,
        .chunk = &chunk,
        .previous = previous,
        .cache = &tree->paint,
        .subs = subs,
        .stats = &tree->stats,
        .current = layoutPaintOwn(kPaintScrollNone),
    };
    // The painter works in the cache's storage, which it takes for the recording so that a recording made while it
    // records would start its own.
    LayoutPaintScratch* scratch = tree->paint.scratch;
    tree->paint.scratch = nullptr;
    if (scratch != nullptr)
        static_cast<LayoutPaintScratch&>(painter) = *scratch;
    LayoutWalk<Painter> w{.tree = tree, .styles = tree->styles, .visitor = painter};
    RawArray<LayoutContainerAt> around;
    LayoutPositioned positioned = layoutNodePositioned(tree, chunk.node);
    layoutContainerChain(tree, LayoutContainerAt{positioned.container, positioned.containerPiece}, around);
    painter.startIn(around);
    around.reset();
    w.layer(chunk.node, fragment, opening, root);
    w.release();
    painter.flush();
    painter.clear();
    if (scratch == nullptr)
        scratch = allocZeroed<LayoutPaintScratch>();
    static_cast<LayoutPaintScratch&>(*scratch) = painter;
    if (tree->paint.scratch == nullptr) {
        tree->paint.scratch = scratch;
    } else {
        scratch->reset();
        prMemoryFree(scratch);
    }
    // Scenes embed the recording on whatever thread plays them.
    for (uint32_t i = 0; i < chunk.segments.count; ++i)
        prDrawListFreeze(chunk.segments.data[i].list);
}

// Returns true if two recordings of a box are the same: the commands of their segments, the containers they are in, the
// boxes they name, and their wheel regions. Returns true if the boxes of two recordings' containers, `x` of `a` and `y`
// of `b`, are the same.
bool sameBox(const LayoutPaintChunk& a, uint32_t x, const LayoutPaintChunk& b, uint32_t y) {
    if (x == kPaintScrollNone || y == kPaintScrollNone)
        return x == y;
    const LayoutPaintBox& p = a.boxes.data[x];
    const LayoutPaintBox& q = b.boxes.data[y];
    return p.rect == q.rect && p.curved == q.curved;
}

// Returns true if two lists, either of which may be null, record the same commands.
bool sameList(const PrDrawList* PR_NULLABLE a, const PrDrawList* PR_NULLABLE b) {
    if (a == nullptr || b == nullptr)
        return a == b;
    PrRawString x = prDrawListDump(a);
    PrRawString y = prDrawListDump(b);
    bool same = prRawStringView(&x) == prRawStringView(&y);
    prRawStringReset(&x);
    prRawStringReset(&y);
    return same;
}

bool sameRecording(const LayoutPaintChunk& a, const LayoutPaintChunk& b) {
    if (a.segments.count != b.segments.count || a.scrolls.count != b.scrolls.count ||
            a.layers.count != b.layers.count || a.slots.count != b.slots.count)
        return false;
    for (uint32_t i = 0; i < a.layers.count; ++i) {
        const LayoutPaintLayer& x = a.layers.data[i];
        const LayoutPaintLayer& y = b.layers.data[i];
        if (x.fragment != y.fragment || x.node != y.node || x.offset.x != y.offset.x || x.offset.y != y.offset.y ||
                x.scroll != y.scroll || x.segment != y.segment || x.order != y.order)
            return false;
    }
    if (a.outer.count != b.outer.count || a.pinned.count != b.pinned.count || a.regions.count != b.regions.count ||
            a.taken.count != b.taken.count || a.raised.count != b.raised.count || a.outlines.count != b.outlines.count)
        return false;
    for (uint32_t i = 0; i < a.outlines.count; ++i) {
        if (a.outlines.data[i] != b.outlines.data[i])
            return false;
    }
    for (uint32_t i = 0; i < a.taken.count; ++i) {
        if (a.taken.data[i].segment != b.taken.data[i].segment || a.taken.data[i].rect != b.taken.data[i].rect)
            return false;
    }
    for (uint32_t i = 0; i < a.raised.count; ++i) {
        if (a.raised.data[i].segment != b.raised.data[i].segment || a.raised.data[i].rect != b.raised.data[i].rect)
            return false;
    }
    for (uint32_t i = 0; i < a.regions.count; ++i) {
        if (a.regions.data[i].rect != b.regions.data[i].rect || a.regions.data[i].scroll != b.regions.data[i].scroll)
            return false;
    }
    for (uint32_t i = 0; i < a.pinned.count; ++i) {
        const LayoutPaintPinning& x = a.pinned.data[i].pinning;
        const LayoutPaintPinning& y = b.pinned.data[i].pinning;
        if (a.pinned.data[i].segment != b.pinned.data[i].segment || x.clip != y.clip || x.pin != y.pin ||
                x.blendMode != y.blendMode || x.composite != y.composite || !sameList(x.mask, y.mask))
            return false;
    }
    for (uint32_t i = 0; i < a.outer.count; ++i) {
        const LayoutPaintPlaced& x = a.outer.data[i];
        const LayoutPaintPlaced& y = b.outer.data[i];
        if (x.node != y.node || x.fragment != y.fragment || x.offset != y.offset || x.container != y.container)
            return false;
    }
    for (uint32_t i = 0; i < a.slots.count; ++i) {
        const LayoutPaintSlot& x = a.slots.data[i];
        const LayoutPaintSlot& y = b.slots.data[i];
        if (x.embed != y.embed || x.node != y.node || prMemCompare(&x.box, &y.box, sizeof(PrLayoutRect)) != 0 ||
                x.scroll != y.scroll || x.segment != y.segment || x.order != y.order || x.kind != y.kind ||
                !prMemEquals(&x.color, &y.color, sizeof(PrColor16)) ||
                x.clipped != y.clipped || x.hit != y.hit || prMemCompare(&x.clip, &y.clip, sizeof(PrLayoutRect)) != 0)
            return false;
    }
    for (uint32_t i = 0; i < a.scrolls.count; ++i) {
        const LayoutPaintScroll& x = a.scrolls.data[i];
        const LayoutPaintScroll& y = b.scrolls.data[i];
        if (x.node != y.node || x.parent != y.parent || prMemCompare(&x.clip, &y.clip, sizeof(PrLayoutRect)) != 0 ||
                !sameBox(a, x.box, b, y.box) || x.range != y.range || x.userAxes != y.userAxes ||
                x.chainAxes != y.chainAxes || x.kind != y.kind || x.order != y.order || x.hit != y.hit || x.piece != y.piece)
            return false;
    }
    bool same = true;
    for (uint32_t i = 0; i < a.segments.count && same; ++i) {
        PrRawString x = prDrawListDump(a.segments.data[i].list);
        PrRawString y = prDrawListDump(b.segments.data[i].list);
        same = a.segments.data[i].scroll == b.segments.data[i].scroll &&
            a.segments.data[i].offset == b.segments.data[i].offset && prRawStringView(&x) == prRawStringView(&y);
        prRawStringReset(&x);
        prRawStringReset(&y);
    }
    return same;
}

} // namespace

void layoutTreeForgetTextures(LayoutTree* tree) {
    layoutTreeRepaint(tree);
    layoutTexturesForget(tree->textures);
}

void layoutTreeRepaint(LayoutTree* tree) {
    layoutPaintCacheReset(tree->paint);
    tree->pendingPaint |= LayoutInputFlag_Layout | LayoutInputFlag_Effects;
}

void layoutPaintCacheReset(LayoutPaintCache& cache) {
    for (uint32_t i = 0; i < cache.chunks.count; ++i)
        destroyChunk(cache.chunks.data[i]);
    cache.chunks.reset();
    cache.byNode.reset();
    for (uint32_t i = 0; i < cache.subs.count; ++i)
        subRelease(cache, cache.subs.data[i]);
    cache.subs.reset();
    cache.subIndex.reset();
    for (uint32_t i = 0; i < cache.runs.count; ++i)
        runRelease(cache, cache.runs.data[i]);
    cache.runs.reset();
    cache.runIndex.reset();
    for (uint32_t i = 0; i < cache.spare.count; ++i)
        resetRecording(cache.spare.data[i]);
    cache.spare.reset();
    if (cache.scratch != nullptr) {
        cache.scratch->reset();
        prMemoryFree(cache.scratch);
        cache.scratch = nullptr;
    }
}

LayoutBackgroundBoxes layoutBackgroundBoxes(const LayoutStyles* styles, const LayoutFragment* fragment, LayoutSideFlags sliced,
        const PrLayoutBoxStyle& box, PrRect border) {
    LayoutBackgroundBoxes boxes{};
    PrLayoutUnit base = layoutUnitMax(fragment->box.containingInline, kLayoutUnitZero);
    PrRect padding = border;
    // A side that a break slices has no border or padding.
    float inset[2][PrRectSide_Count];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        bool broken = (sliced & (1u << side)) != 0;
        inset[0][side] = broken ? 0 : prLayoutUnitToPx(box.border[side]);
        inset[1][side] = broken ? 0 : prLayoutUnitToPx(layoutResolve(styles, box.padding[side], base));
    }
    padding.left += inset[0][PrRectSide_Left];
    padding.top += inset[0][PrRectSide_Top];
    padding.right -= inset[0][PrRectSide_Right];
    padding.bottom -= inset[0][PrRectSide_Bottom];
    PrRect content = padding;
    content.left += inset[1][PrRectSide_Left];
    content.top += inset[1][PrRectSide_Top];
    content.right -= inset[1][PrRectSide_Right];
    content.bottom -= inset[1][PrRectSide_Bottom];
    boxes.boxes[PrLayoutVisualBox_BorderBox] = border;
    boxes.boxes[PrLayoutVisualBox_PaddingBox] = padding;
    boxes.boxes[PrLayoutVisualBox_ContentBox] = content;
    return boxes;
}

void layoutPaintBegin(LayoutTree* tree) {
    layoutPaintReused(tree, 0);
    ++tree->paint.paints;
    layoutPainterDrawingsBegin(&tree->textures->drawings, tree->paint.paints);
}

void layoutPaintReused(LayoutTree* tree, uint32_t layers) {
    tree->stacking.listsFound = 0;
    tree->stats.layersRecorded = 0;
    tree->stats.layersReused = layers;
    tree->stats.subtreesRecorded = 0;
    tree->stats.subtreesReused = 0;
    tree->stats.commandsRecorded = 0;
    tree->stats.textFragmentsRecorded = 0;
    tree->stats.glyphCommandsRecorded = 0;
    tree->stats.boxesRepaintedUnchanged = 0;
}

uint32_t layoutPaintChunk(LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment, LayoutPieceAt opening,
        bool root) {
    LayoutPaintCache& cache = tree->paint;
    while (cache.byNode.count <= node)
        cache.byNode.push(kPaintChunkNone);
    uint32_t at = cache.byNode.data[node];
    if (at == kPaintChunkNone) {
        at = cache.chunks.count;
        cache.chunks.emplace() = LayoutPaintChunk{};
        cache.chunks.data[at].node = node;
        cache.byNode.data[node] = at;
    }
    LayoutPaintChunk& chunk = cache.chunks.data[at];
    chunk.painted = cache.paints;
    if (isCurrent(tree, chunk, fragment, opening, root)) {
        ++tree->stats.layersReused;
    } else {
        record(tree, chunk, fragment, opening, root, RecordSubs_Cached);
        ++tree->stats.layersRecorded;
    }
    return at;
}

void layoutPaintSweep(LayoutTree* tree) {
    LayoutPaintCache& cache = tree->paint;
    uint32_t i = 0;
    while (i < cache.chunks.count) {
        LayoutPaintChunk& chunk = cache.chunks.data[i];
        if (chunk.painted == cache.paints) {
            ++i;
            continue;
        }
        destroyChunk(chunk);
        cache.byNode.data[chunk.node] = kPaintChunkNone;
        uint32_t last = cache.chunks.count - 1;
        if (i != last) {
            chunk = cache.chunks.data[last];
            cache.byNode.data[chunk.node] = i;
        }
        cache.chunks.pop();
    }
}

void layoutPaintRetire(LayoutTree* tree) {
    for (uint32_t i = 0; i < tree->cache.retired.count; ++i)
        subDrop(tree->paint, tree->cache.retired.data[i]);
}

void layoutPaintForget(LayoutTree* tree, LayoutNodeIndex node) {
    LayoutPaintCache& cache = tree->paint;
    for (uint32_t phase = 0; phase < LayoutPhase_Count; ++phase) {
        for (uint32_t index = 0;; ++index) {
            uint32_t at = runFind(cache, node, LayoutPhase(phase), index);
            if (at == kHashMissing)
                break;
            runDrop(cache, at);
        }
    }
}

uint32_t layoutPaintVerify(LayoutTree* tree) {
    // A recording that waits for a texture, or that drew the textures of another device, is not compared. A fresh
    // recording draws what has arrived since, so it may differ, and the next paint records the tree again.
    const LayoutTextures& textures = *tree->textures;
    if (textures.cache != nullptr &&
            (textures.waiting.count != 0 || prTextureCacheGeneration(textures.cache) != textures.generation))
        return kPrLayoutNodeNone;
    // Recording again for the comparison does not count as the previous paint's work. It calls each painter again, so
    // that a kept drawing is compared with what its painter draws.
    PrLayoutTreeStats stats = tree->stats;
    tree->textures->drawings.bypass = true;
    uint32_t differs = kPrLayoutNodeNone;
    LayoutPaintCache& cache = tree->paint;
    for (uint32_t i = 0; i < cache.chunks.count && differs == kPrLayoutNodeNone; ++i) {
        const LayoutPaintChunk& chunk = cache.chunks.data[i];
        // A chunk of a box laid out since, or of a node erased, is recorded again before it is used.
        LayoutNodeIndex node = chunk.node;
        LayoutNodeIndex laid = chunk.fragment->node;
        bool laidOut = node < tree->nodes.count && tree->nodes.data[node].live && laid < tree->nodes.count &&
            tree->nodes.data[laid].live && layoutCachePlaced(tree->cache, laid) == chunk.fragment;
        if (!laidOut || !isCurrent(tree, chunk, chunk.fragment, chunk.opening, chunk.root))
            continue;
        LayoutPaintChunk fresh{};
        fresh.node = node;
        record(tree, fresh, chunk.fragment, chunk.opening, chunk.root, RecordSubs_Fresh);
        if (!sameRecording(chunk, fresh))
            differs = node;
        destroyChunk(fresh);
    }
    tree->textures->drawings.bypass = false;
    tree->stats = stats;
    return differs;
}

PrAffine2 layoutFitContent(const LayoutStyles* styles, const PrLayoutDecorationStyle& decoration, PrLayoutNaturalSize natural,
        PrLayoutRect box, PrLayoutVec* drawn) {
    double boxWidth = double(layoutRectWidth(box).raw);
    double boxHeight = double(layoutRectHeight(box).raw);
    bool hasWidth = natural.width.raw >= 0;
    bool hasHeight = natural.height.raw >= 0;
    double width = hasWidth ? double(natural.width.raw) : boxWidth;
    double height = hasHeight ? double(natural.height.raw) : boxHeight;
    double ratio = hasWidth && hasHeight && height > 0 ? width / height : double(natural.ratio);
    // The size at which the content is drawn: the box's size, the largest size at the ratio that fits in the box, the
    // smallest size at the ratio that covers it, or the size of the natural space.
    auto atRatio = [&](bool cover, double* w, double* h) {
        *w = boxWidth;
        *h = boxHeight;
        if (ratio <= 0 || boxHeight <= 0)
            return;
        if ((boxWidth / boxHeight > ratio) != cover)
            *w = boxHeight * ratio;
        else
            *h = boxWidth / ratio;
    };
    double drawnWidth = boxWidth;
    double drawnHeight = boxHeight;
    switch (decoration.objectFit) {
        case PrLayoutObjectFit_Contain:
            atRatio(false, &drawnWidth, &drawnHeight);
            break;
        case PrLayoutObjectFit_Cover:
            atRatio(true, &drawnWidth, &drawnHeight);
            break;
        case PrLayoutObjectFit_None:
            drawnWidth = width;
            drawnHeight = height;
            break;
        case PrLayoutObjectFit_ScaleDown:
            atRatio(false, &drawnWidth, &drawnHeight);
            if (width <= drawnWidth && height <= drawnHeight) {
                drawnWidth = width;
                drawnHeight = height;
            }
            break;
        default:
            break;
    }
    // Position percentages refer to the room that the drawn size leaves.
    PrLayoutUnit roomX = prLayoutUnitClamped(int64_t(boxWidth - drawnWidth));
    PrLayoutUnit roomY = prLayoutUnitClamped(int64_t(boxHeight - drawnHeight));
    PrLayoutVec at{
        box.left + layoutResolve(styles, decoration.objectPositionX, roomX),
        box.top + layoutResolve(styles, decoration.objectPositionY, roomY),
    };
    float scaleX = width > 0 ? float(drawnWidth / width) : 1;
    float scaleY = height > 0 ? float(drawnHeight / height) : 1;
    PrVec2 offset = prLayoutVecToPx(at);
    *drawn = PrLayoutVec{
        prLayoutUnitClamped(int64_t(prF64Round(drawnWidth))),
        prLayoutUnitClamped(int64_t(prF64Round(drawnHeight))),
    };
    return PrAffine2{scaleX, 0, 0, scaleY, offset.x, offset.y};
}

} // namespace pr_impl
