// Line clamping: the content of a block container up to its clamp point.

#include "layout/src/layout_clamp.h"

#include "pr/sort.h"

#include "layout/src/layout_box.h"
#include "layout/src/layout_fragment.h"
#include "layout/src/layout_fragmentation.h"
#include "layout/src/layout_position.h"
#include "layout/src/layout_sizing.h"
#include "layout/src/layout_tree.h"

namespace pr_impl {

namespace {

// A clamp opportunity of a container's first layout. `offset` is its block offset in the container's border box, where
// the flow placed what follows it. `ends` is the block offset there at which the content in flow would end if it ended
// at the opportunity (Walk::ending). `lines` counts the lines of the context before it, and `lineBefore` is the block
// offset in the context of the line just before it, or kLayoutOffsetNone if something in flow comes between that line
// and the opportunity, or no line comes before it, and `lineContainer` the container that holds that line. `forced` is
// true if the break values of the boxes about it force a region break there. The boxes in flow that hold it, the
// outermost first, are `chainCount` of the walk's chains from `chain`, until the walk starts again.
struct Opportunity {
    PrLayoutUnit offset;
    PrLayoutUnit ends;
    uint32_t lines;
    PrLayoutUnit lineBefore;
    LayoutNodeIndex lineContainer;
    bool forced;
    uint32_t chain;
    uint32_t chainCount;
};

// Returns true if the line `line` ends with the block overflow ellipsis.
bool endsWithBlockEllipsis(const LayoutFragment* line) {
    if (line->childCount == 0)
        return false;
    const LayoutFragment* last = line->children[line->childCount - 1].fragment;
    constexpr LayoutFragmentFlags kBlockEllipsis = LayoutFragmentFlag_Ellipsing | LayoutFragmentFlag_BlockEllipsis;
    return last->kind == LayoutFragmentKind_Text && (last->flags & kBlockEllipsis) == kBlockEllipsis;
}

// A box of the context that the walk is in: where its border box starts in the container's border box, and what decides
// its block size. A box whose style decides its block size, through an aspect ratio too, or whose size containment
// keeps its content from sizing it, has the size of its fragment, whatever its content. Another has the size of its
// content, through its block-axis border and padding, within its limits, which a piece after a fragmentation break does
// not apply alone.
struct Enclosing {
    LayoutNodeIndex node;
    const PrLayoutBoxStyle* box;
    PrLayoutUnit start;
    PrLayoutUnit size;          // of the fragment, if its style decides it, or negative
    PrLayoutUnit contentStart;  // the block-start border and padding
    PrLayoutUnit contentEnd;    // the block-end border and padding
    PrLayoutUnit edges;         // the block-axis border and padding
    PrLayoutUnit base;          // the block size that its limits resolve against, or negative, if it has limits
    PrLayoutUnit marginEnd;     // the block-end margin
    bool limits;                // true if its limits apply
    bool clones;                // true if a fragment that a break ends keeps its block-end edges
};

// The walk of the fragments of a container's first layout, in the order of its flow, that finds its clamp
// opportunities.
struct Walk {
    const LayoutState& state;
    LayoutNodeIndex root;                       // the container, whose own lines are in no box around them
    LayoutOuterMode outer;
    PrLayoutUnit origin;                        // the block-start edge of the container's content box
    bool regions;                               // true if it finds the region breaks that break values force
    bool collapses;                             // true if the content past the clamp point collapses
    RawArray<Opportunity> opportunities;
    RawArray<Enclosing> enclosing;              // the boxes around the item walked, the outermost first
    RawArray<LayoutNodeIndex> chains;           // the boxes that hold each opportunity (Opportunity::chain)
    uint32_t lines = 0;
    bool balanced = false;                      // true if a line walked is LayoutFragmentFlag_Balanced

    // The block offset in the context of the line that the content walked so far ends with, through the ends of the
    // block boxes around it, or kLayoutOffsetNone if it ends with anything else, and its block size. A box that a break
    // cuts ends at the break, and the line before the break may reach past it.
    PrLayoutUnit lastLine = kLayoutOffsetNone;
    PrLayoutUnit lastLineSize = kLayoutUnitZero;
    PrLayoutUnit lastLineEnds = kLayoutUnitZero;  // where the content in flow ends if it ends with that line (ending)
    RawArray<LayoutNodeIndex> lastLineChain;      // the boxes around the last line walked, the outermost first

    // The block container whose inline formatting context holds that line.
    LayoutNodeIndex lastLineContainer = kPrLayoutNodeNone;

    // Returns true if `fragment`, an in-flow block-level fragment, is a box of the context whose lines the walk counts,
    // rather than an atomic piece of it: an anonymous block box, a row around a block in an inline box, or a block
    // container that establishes no independent formatting context.
    bool entered(const LayoutFragment* fragment) const {
        if (fragment->kind == LayoutFragmentKind_Around)
            return true;
        if (fragment->kind != LayoutFragmentKind_Box)
            return false;
        if (fragment->node == kPrLayoutNodeNone)
            return true;
        const LayoutTreeNode& n = layoutTreeNode(state.tree, fragment->node);
        if (n.kind != PrLayoutNodeKind_Element)
            return false;
        const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, n.style);
        return !layoutEstablishesContext(state.tree, fragment->node, box, outer);
    }

    // Returns how far relative positioning moved `fragment`, a child in flow in the containing block `containing`,
    // along the block axis: the box's own offset, or for a row around a block in an inline box, the inline box's.
    PrLayoutUnit relative(const LayoutFragment* fragment, const LayoutSpace& containing) const {
        if ((fragment->kind != LayoutFragmentKind_Box && fragment->kind != LayoutFragmentKind_Around) ||
                fragment->node == kPrLayoutNodeNone)
            return kLayoutUnitZero;
        const LayoutTreeNode& n = layoutTreeNode(state.tree, fragment->node);
        if (n.kind != PrLayoutNodeKind_Element)
            return kLayoutUnitZero;
        return layoutRelativeOffset(state.styles, layoutBoxStyle(state.styles, n.style), containing).blockOffset;
    }

    // Returns the containing block that `fragment`, an entered box in `containing`, gives its children: its content
    // box, whose block size is definite if its style makes it so. A box that establishes no independent formatting
    // context has its containing block's writing mode, and no scrollbars.
    LayoutSpace inner(const LayoutFragment* fragment, const LayoutSpace& containing) const {
        if (fragment->kind != LayoutFragmentKind_Box || fragment->node == kPrLayoutNodeNone)
            return containing;
        const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, fragment->node).style);
        LayoutLogicalBox sizing = layoutLogicalBox(box, outer.mode);
        LayoutEdges edges = layoutEdgesFromBox(state.styles, sizing, containing.containing.inlineSize);
        LayoutLogicalSize size = layoutLogicalSize(outer.mode, fragment->extent);
        LayoutSpace space = containing;
        space.containing.inlineSize = layoutUnitMax(kLayoutUnitZero, size.inlineSize - layoutEdgesInline(edges));
        space.containing.blockSize = layoutUnit(-1);
        if (layoutResolves(sizing.blockSize, containing.containing.blockSize))
            space.containing.blockSize = layoutUnitMax(kLayoutUnitZero, size.blockSize - layoutEdgesBlock(edges));
        return space;
    }

    // Walks `count` children of a box, whose containing block is `containing`, in order. `child` gives the fragment of
    // each and the block offset of its block-start edge in the container's border box, as placed. The walk takes each
    // where the flow put it, before relative positioning moved it.
    template <typename Child>
    void children(uint32_t count, const LayoutSpace& containing, Child child) {
        const LayoutFragment* before = nullptr;
        PrLayoutUnit beforeEnd = kLayoutUnitZero;
        for (uint32_t i = 0; i < count; ++i) {
            PrLayoutUnit start = kLayoutUnitZero;
            const LayoutFragment* fragment = child(i, &start);
            if (layoutFragmentIsPoint(fragment) ||
                    (fragment->flags & (LayoutFragmentFlag_Float | LayoutFragmentFlag_OutOfFlow)) != 0)
                continue;
            start = start - relative(fragment, containing);
            PrLayoutUnit size = layoutLogicalSize(outer.mode, fragment->extent).blockSize;
            // A box with no block size between two others is placed wherever the content before it ends, so the
            // opportunity before it is not a place at which the content can end, and it comes between the line before
            // it and the opportunity after it.
            if (before != nullptr && size > kLayoutUnitZero) {
                LayoutStrut margin = layoutStrut(marginEndOf(before, containing));
                opportunity(start, ending(beforeEnd, margin), forces(before, fragment));
            }
            before = fragment;
            beforeEnd = start + size;
            item(fragment, containing, start, size);
        }
    }

    // Walks the in-flow children of `fragment`, whose block-start edge is at `start` in the container's border box and
    // which gives them the containing block `containing`.
    void childrenOf(const LayoutFragment* fragment, const LayoutSpace& containing, PrLayoutUnit start) {
        PrRectSide side = layoutPhysicalSide(outer.mode, LayoutSide_BlockStart);
        PrLayoutVec extent = fragment->extent;
        children(layoutFragmentHeldFirst(fragment), containing, [&](uint32_t i, PrLayoutUnit* top) {
            const LayoutChild& child = fragment->children[i];
            switch (side) {
                case PrRectSide_Top: *top = start + child.offset.y; break;
                case PrRectSide_Bottom: *top = start + extent.y - child.offset.y - child.fragment->extent.y; break;
                case PrRectSide_Left: *top = start + child.offset.x; break;
                default: *top = start + extent.x - child.offset.x - child.fragment->extent.x; break;
            }
            return child.fragment;
        });
    }

    // Returns the block-end margin of `fragment`, an in-flow child in `containing`, or zero if it is no box of an
    // element.
    PrLayoutUnit marginEndOf(const LayoutFragment* fragment, const LayoutSpace& containing) const {
        if (fragment->kind != LayoutFragmentKind_Box || fragment->node == kPrLayoutNodeNone)
            return kLayoutUnitZero;
        const LayoutTreeNode& n = layoutTreeNode(state.tree, fragment->node);
        if (!layoutKindIsElement(n.kind))
            return kLayoutUnitZero;
        LayoutLogicalBox sizing = layoutLogicalBox(layoutBoxStyle(state.styles, n.style), outer.mode);
        return layoutEdgesFromBox(state.styles, sizing, containing.containing.inlineSize).margin[LayoutSide_BlockEnd];
    }

    // Returns the block offset in the container's border box at which its content in flow ends if the clamp point
    // follows content that ends at `at`, with the margins `margin` after it, inside the boxes around the item walked.
    // Content that overflows a box sizes nothing past the box (css-overflow-4/#line-clamp), and a clamp truncates no
    // margins. Where the content past the clamp point collapses, each box ends where its block size would if its
    // content ended there, with its block-end edges. Where it is discarded, a break at the clamp point ends each box
    // that crosses it, with no block-end edges unless it clones them. A margin collapses through the block-end edge of
    // a box that has no block-end border or padding and whose content decides its size there.
    PrLayoutUnit ending(PrLayoutUnit at, LayoutStrut margin) const {
        for (uint32_t i = enclosing.count; i-- > 0;) {
            const Enclosing& e = enclosing.data[i];
            PrLayoutUnit endEdges = collapses || e.clones ? e.contentEnd : kLayoutUnitZero;
            bool adjoins = e.size < kLayoutUnitZero && endEdges == kLayoutUnitZero;
            PrLayoutUnit end = adjoins ? at : at + layoutStrutSize(margin);
            if (e.size >= kLayoutUnitZero) {
                // A break ends a box that crosses it, though its size would take it further.
                PrLayoutUnit own = e.start + e.size;
                at = collapses ? own : layoutUnitMin(own, end + endEdges);
            } else {
                PrLayoutUnit edges = e.edges - e.contentEnd + endEdges;
                PrLayoutUnit size = layoutUnitMax(kLayoutUnitZero, end - e.start - e.contentStart) + edges;
                if (e.limits) {
                    LayoutLogicalBox sizing = layoutLogicalBox(*e.box, outer.mode);
                    size = layoutClampSize(state.styles, *e.box, size, sizing.minBlockSize, sizing.maxBlockSize, e.base,
                        edges, layoutUnit(-1), [&](PrLayoutLength) { return size; });
                }
                at = e.start + size;
            }
            margin = adjoins ? margin + layoutStrut(e.marginEnd) : layoutStrut(e.marginEnd);
        }
        return at + layoutStrutSize(margin);
    }

    // Records the clamp opportunity at `offset` among the items walked, at which the content in flow ends at `ends`
    // (ending), and which a forced region break makes if `forced`. `holders` are the boxes that hold it, the outermost
    // first.
    void opportunity(PrLayoutUnit offset, PrLayoutUnit ends, bool forced, Span<const LayoutNodeIndex> holders) {
        uint32_t chain = chains.count;
        chains.append(holders);
        opportunities.push(Opportunity{
            .offset = offset,
            .ends = ends,
            .lines = lines,
            .lineBefore = lastLine,
            .lineContainer = lastLineContainer,
            .forced = forced,
            .chain = chain,
            .chainCount = holders.count(),
        });
    }

    // Records the clamp opportunity at `offset` inside the boxes around the item walked, at which the content in flow
    // ends at `ends`, and which a forced region break makes if `forced`.
    void opportunity(PrLayoutUnit offset, PrLayoutUnit ends, bool forced) {
        uint32_t chain = chains.count;
        for (const Enclosing& e : enclosing)
            chains.push(e.node);
        opportunities.push(Opportunity{
            .offset = offset,
            .ends = ends,
            .lines = lines,
            .lineBefore = lastLine,
            .lineContainer = lastLineContainer,
            .forced = forced,
            .chain = chain,
            .chainCount = enclosing.count,
        });
    }

    // Returns true if the walk finds region breaks and the break values of `before` and `after`, in-flow siblings in
    // that order, force one between them. Only boxes have break values: lines and rows around blocks have none.
    bool forces(const LayoutFragment* before, const LayoutFragment* after) const {
        if (!regions || before->kind != LayoutFragmentKind_Box || after->kind != LayoutFragmentKind_Box)
            return false;
        LayoutBreakSide side = LayoutBreakSide_Any;
        return layoutBreakBetween(state.tree, before->node, after->node, LayoutFragmentainerKind_Region,
            kPrLayoutNameNone, &side) == LayoutBreakAsk_Force;
    }

    // Walks one in-flow child in `containing` that starts at block offset `start` in the container's border box and is
    // `size` long.
    void item(const LayoutFragment* fragment, const LayoutSpace& containing, PrLayoutUnit start, PrLayoutUnit size) {
        if (fragment->kind == LayoutFragmentKind_Line) {
            balanced = balanced || (fragment->flags & LayoutFragmentFlag_Balanced) != 0;
            // A line counts if it has a block size, or ends with the block overflow ellipsis, which may have displaced
            // all of its content and left a strut with none.
            if (size > kLayoutUnitZero || endsWithBlockEllipsis(fragment)) {
                ++lines;
                lastLine = start - origin;
                lastLineSize = size;
                lastLineEnds = ending(start + size, LayoutStrut{}) - origin;
                lastLineContainer = enclosing.count != 0 ? enclosing.last().node : root;
                lastLineChain.clear();
                for (const Enclosing& e : enclosing)
                    lastLineChain.push(e.node);
            }
            return;
        }
        if (!entered(fragment)) {
            lastLine = kLayoutOffsetNone;
            return;
        }
        PrLayoutUnit lineBefore = lastLine;
        PrLayoutUnit lineSizeBefore = lastLineSize;
        PrLayoutUnit lineEndsBefore = lastLineEnds;
        LayoutNodeIndex lineContainerBefore = lastLineContainer;
        uint32_t linesBefore = lines;
        lastLine = kLayoutOffsetNone;
        bool sized = fragment->kind == LayoutFragmentKind_Box && fragment->node != kPrLayoutNodeNone;
        if (sized) {
            PrLayoutStyleIndex style = layoutTreeNode(state.tree, fragment->node).style;
            const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, style);
            LayoutLogicalBox sizing = layoutLogicalBox(box, outer.mode);
            LayoutEdges edges = layoutEdgesFromBox(state.styles, sizing, containing.containing.inlineSize);
            PrLayoutUnit base = containing.containing.blockSize;
            // A box whose block size stretches, or comes from its inline size through an aspect ratio, has the size of
            // its fragment too. A piece after a fragmentation break has no block-start edges unless it clones them.
            bool decided = layoutResolves(sizing.blockSize, base) || layoutLengthIsStretch(sizing.blockSize) ||
                box.containBlock || layoutNodeAspect(state.tree, fragment->node, box, outer.mode).ratio > 0;
            bool continues = (fragment->flags & LayoutFragmentFlag_Continuation) != 0;
            bool clones = layoutFragmentationStyle(state.styles, style).boxDecorationBreak ==
                PrLayoutBoxDecorationBreak_Clone;
            PrLayoutUnit startEdges = layoutEdgesContent(edges, LayoutSide_BlockStart);
            if (continues && !clones)
                startEdges = kLayoutUnitZero;
            enclosing.push(Enclosing{
                .node = fragment->node,
                .box = &box,
                .start = start,
                .size = decided ? size : layoutUnit(-1),
                .contentStart = startEdges,
                .contentEnd = layoutEdgesContent(edges, LayoutSide_BlockEnd),
                .edges = layoutEdgesBlock(edges) - layoutEdgesContent(edges, LayoutSide_BlockStart) + startEdges,
                .base = base,
                .marginEnd = edges.margin[LayoutSide_BlockEnd],
                .limits = !continues,
                .clones = clones,
            });
        }
        childrenOf(fragment, inner(fragment, containing), start);
        if (sized)
            enclosing.pop();
        // An anonymous block box with no block size and no lines, which holds only floats or boxes out of flow, comes
        // between no line and what follows it. An empty element does.
        if (fragment->node == kPrLayoutNodeNone && size == kLayoutUnitZero && lines == linesBefore) {
            lastLine = lineBefore;
            lastLineSize = lineSizeBefore;
            lastLineEnds = lineEndsBefore;
            lastLineContainer = lineContainerBefore;
        }
    }
};

// Returns the block size that the content box of the container that `input` describes would have if its automatic block
// size were infinite: its fixed block size, or else its maximum, or a negative size if neither bounds it.
PrLayoutUnit autoLimit(const LayoutFlowInput& input) {
    const LayoutBlockAxis& axis = input.axis;
    if (layoutIsDefinite(axis.size) && !axis.growsToContent)
        return layoutUnitMax(kLayoutUnitZero, axis.size - axis.edges);
    return input.content->blockLimit;
}

// Appends the boxes out of flow whose placeholders `fragment` and its subtree hold to `placed`.
void placeholdersOf(const LayoutFragment* fragment, RawArray<LayoutNodeIndex>& placed) {
    if (fragment->kind == LayoutFragmentKind_Placeholder) {
        placed.push(fragment->node);
        return;
    }
    if ((fragment->flags & LayoutFragmentFlag_Placeholders) == 0 || fragment->kind == LayoutFragmentKind_Text)
        return;
    for (uint32_t i = 0; i < fragment->childCount; ++i)
        placeholdersOf(fragment->children[i].fragment, placed);
}

} // namespace

LayoutClampLine layoutLastLine(const LayoutState& state, LayoutNodeIndex root, const LayoutFragment* content,
        const LayoutSpace& containing, LayoutOuterMode outer) {
    Walk walk{
        .state = state,
        .root = root,
        .outer = outer,
        .origin = kLayoutUnitZero,
        .regions = false,
        .collapses = true,
    };
    walk.childrenOf(content, containing, kLayoutUnitZero);
    walk.opportunities.reset();
    walk.enclosing.reset();
    walk.lastLineChain.reset();
    walk.chains.reset();
    return LayoutClampLine{walk.lastLine, walk.lastLineContainer};
}

void layoutPlaceClampedOutOfFlow(LayoutState& state, LayoutNodeIndex box, uint32_t mark, LayoutLogicalOffset at,
        LayoutMode mode, bool outside) {
    const LayoutTree* tree = state.tree;
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    RawArray<LayoutNodeIndex> placed;
    for (uint32_t i = mark; i < children.count; ++i)
        placeholdersOf(children.data[i].fragment, placed);
    sortItems(placed.span(), [](LayoutNodeIndex a, LayoutNodeIndex b) { return a < b; });
    auto isPlaced = [&](LayoutNodeIndex node) {
        uint32_t lo = 0;
        uint32_t hi = placed.count;
        while (lo < hi) {
            uint32_t mid = lo + (hi - lo) / 2;
            if (placed.data[mid] < node)
                lo = mid + 1;
            else
                hi = mid;
        }
        return lo < placed.count && placed.data[lo] == node;
    };
    const LayoutTreeNode& root = layoutTreeNode(tree, box);
    for (LayoutNodeIndex node = root.first; node != kPrLayoutNodeNone;) {
        const LayoutTreeNode& n = layoutTreeNode(tree, node);
        bool outOfFlow = n.kind == PrLayoutNodeKind_Element && layoutIsOutOfFlow(tree, node);
        if (outOfFlow && !isPlaced(node)) {
            LayoutNodeIndex holder = layoutNodeHolder(tree, node);
            if (holder == box || (outside && !layoutNodeWithin(tree, holder, box))) {
                LayoutFragment* placeholder = layoutFragmentCreatePlaceholder(node, layoutStaticEdges(mode),
                    layoutNodePositionScheme(tree, node));
                children.push(LayoutLogicalChild{placeholder, at});
            }
        }
        // A box out of flow lays out its own descendants.
        if (!outOfFlow && n.first != kPrLayoutNodeNone) {
            node = n.first;
            continue;
        }
        while (node != box && layoutTreeNode(tree, node).next == kPrLayoutNodeNone)
            node = layoutTreeNode(tree, node).parent;
        node = node == box ? kPrLayoutNodeNone : layoutTreeNode(tree, node).next;
    }
    placed.reset();
}

LayoutFlowOutcome layoutClampedFlowContent(LayoutState& state, const LayoutFlowInput& input) {
    const PrLayoutBoxStyle& box = *input.box;
    // A container that a fragmentation break crossed counts its lines on from those before the break, and its content
    // fits what the content boxes of its earlier pieces left of its limit.
    const LayoutBreakToken* PR_NULLABLE resume = layoutSpaceResume(*input.space);
    uint32_t before = resume != nullptr ? resume->clampLines : 0;
    PrLayoutUnit limit = box.maxLinesAuto ? autoLimit(input) : layoutUnit(-1);
    if (resume != nullptr && layoutIsDefinite(limit))
        limit = layoutUnitMax(kLayoutUnitZero, layoutBlockLeft(input.axis, box, limit, resume));
    // A box whose continue is discard is a region, whose forced region breaks are clamp points too.
    bool regions = box.continueMode == PrLayoutContinue_Discard && state.styles->forcedBreakGroups != 0;
    if (box.maxLines == 0 && !layoutIsDefinite(limit) && !regions)
        return layoutFlowContent(state, input);
    // What the content reads of the clamp is the container's own: its result is the clamped one.
    bool readsClamp = state.readsClamp;
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    uint32_t mark = children.count;
    PrLayoutUnit origin = input.origin.blockOffset;

    // Whether a break of the fragmentation around the container ended the layout that made an outcome. The layouts that
    // clamp the content break where they clamp it, which ends it.
    bool clamping = false;
    auto outerBreak = [&](const LayoutFlowOutcome& outcome) { return !clamping && outcome.token != nullptr; };
    Walk walk{
        .state = state,
        .root = input.node,
        .outer = input.children,
        .origin = origin,
        .regions = regions,
        .collapses = box.continueMode == PrLayoutContinue_Collapse,
    };
    // Returns the block size of the content of the layout that made `outcome`, as far as the line that it ends with
    // sizes it: through the boxes around that line, which content that overflows them does not size (Walk::ending).
    auto grown = [&](const LayoutFlowOutcome& outcome) {
        if (walk.lastLine == kLayoutOffsetNone)
            return outcome.contentBlock;
        return layoutUnitMax(outcome.contentBlock, walk.lastLineEnds);
    };
    // Returns where the content of the layout that made `outcome`, whose walk is the last, reaches before a break of
    // the fragmentation around the container that ends it, or kLayoutOffsetNone if none does: as far as the line that
    // it ends with reaches, past the boxes around it.
    auto reachOf = [&](const LayoutFlowOutcome& outcome) {
        if (!outerBreak(outcome))
            return kLayoutOffsetNone;
        if (walk.lastLine == kLayoutOffsetNone)
            return origin + outcome.contentBlock;
        return origin + layoutUnitMax(outcome.contentBlock, walk.lastLine + walk.lastLineSize);
    };
    // Walks the layout in the scratch children that made `outcome` for its clamp opportunities and lines, where the
    // flow placed them, before alignment moved them, as the content's limit and the clamp's fragmentainer measure.
    auto walkLayout = [&](const LayoutFlowOutcome& outcome) {
        walk.opportunities.clear();
        walk.chains.clear();
        walk.lines = 0;
        walk.balanced = false;
        walk.lastLine = kLayoutOffsetNone;
        walk.lastLineContainer = kPrLayoutNodeNone;
        walk.lastLineChain.clear();
        walk.opportunity(origin, origin, false);
        walk.children(children.count - mark, *input.content, [&](uint32_t i, PrLayoutUnit* top) {
            *top = children.data[mark + i].offset.blockOffset - outcome.shift;
            return children.data[mark + i].fragment;
        });
        // Content that a break of the fragmentation around the container ends goes on past it, so where it reaches
        // before the break is a place at which it can end too, inside the boxes around the line that it ends with.
        PrLayoutUnit reach = reachOf(outcome);
        if (reach != kLayoutOffsetNone && walk.opportunities.last().offset < reach)
            walk.opportunity(reach, reach, false,
                walk.lastLine != kLayoutOffsetNone ? walk.lastLineChain.span() : Span<const LayoutNodeIndex>{});
    };
    // Returns the clamp point among the opportunities that the walk found in the layout that made `outcome`: the first
    // opportunity after the Nth line or at a forced region break, and the last at which the content fits its limit if
    // the content does not fit, whichever comes first, or null if there is none. Content that a fragmentation break
    // ends has more past it, so it does not fit once it reaches its limit.
    auto clampPoint = [&](const LayoutFlowOutcome& outcome) -> const Opportunity* {
        const Opportunity* found = nullptr;
        for (uint32_t i = 0; i < walk.opportunities.count && found == nullptr; ++i) {
            const Opportunity& at = walk.opportunities.data[i];
            if ((box.maxLines != 0 && before + at.lines >= box.maxLines) || at.forced)
                found = &at;
        }
        PrLayoutUnit reach = grown(outcome);
        if (layoutIsDefinite(limit) && (reach > limit || (outerBreak(outcome) && reach >= limit))) {
            // Content in flow that ends later may end sooner, as past a box that its content overflows, or one with a
            // negative margin, so each opportunity is tried.
            const Opportunity* fits = nullptr;
            for (uint32_t i = 0; i < walk.opportunities.count; ++i) {
                if (walk.opportunities.data[i].ends - origin <= limit)
                    fits = &walk.opportunities.data[i];
            }
            if (fits != nullptr && (found == nullptr || fits < found))
                found = fits;
        }
        return found;
    };

    // The first layout is the content's own, unclamped, which the caches hold. If it has no clamp point, it is the
    // result.
    LayoutFlowOutcome outcome = layoutFlowContent(state, input);
    walkLayout(outcome);
    const Opportunity* found = clampPoint(outcome);
    // Balanced lines break as text-wrap-style: stable breaks them for the clamp point, and are balanced only in the
    // layouts up to it (css-overflow-4/#continue). If the first layout balanced lines, the clamp point is found in a
    // layout that breaks them as stable, unless that has none and the balanced layout has one, which balancing then
    // grew the content to. Balance keeps the number of lines, so only a limit on the block size can tell the two apart
    // where the first has no clamp point.
    //
    // `bound` is where a fragmentation break ended the layout that the clamp point comes from, or kLayoutOffsetNone if
    // none did. The clamp point moves no further than it.
    PrLayoutUnit bound = reachOf(outcome);
    // The boxes that hold an opportunity kept past the walk that found it, the outermost first.
    auto chainOf = [&](const Opportunity& at, RawArray<LayoutNodeIndex>& out) {
        out.clear();
        for (uint32_t i = 0; i < at.chainCount; ++i)
            out.push(walk.chains.data[at.chain + i]);
    };
    Opportunity balancedPoint{};
    RawArray<LayoutNodeIndex> balancedChain;
    PrLayoutUnit balancedBound = bound;
    if (walk.balanced && (found != nullptr || layoutIsDefinite(limit))) {
        bool balancedClamps = found != nullptr;
        if (balancedClamps) {
            balancedPoint = *found;
            chainOf(balancedPoint, balancedChain);
        }
        layoutBreakTokenRelease(outcome.token);
        layoutFragmentDiscard(children, mark);
        LayoutClamp stable{.ellipsisAt = kLayoutOffsetNone, .ellipsized = false, .stable = true};
        LayoutFlowInput unbalanced = input;
        unbalanced.clamp = &stable;
        outcome = layoutFlowContent(state, unbalanced);
        walkLayout(outcome);
        found = clampPoint(outcome);
        bound = reachOf(outcome);
        if (found == nullptr && balancedClamps) {
            found = &balancedPoint;
            bound = balancedBound;
        } else if (found == nullptr) {
            layoutBreakTokenRelease(outcome.token);
            layoutFragmentDiscard(children, mark);
            outcome = layoutFlowContent(state, input);
            // A fragmentation break may end the balanced lines at a different line than the stable ones.
            if (outcome.token != nullptr)
                walkLayout(outcome);
        }
    }
    if (found == nullptr) {
        // The content goes on past a fragmentation break, where the next fragment counts on from its lines.
        if (outcome.token != nullptr)
            outcome.token->clampLines = before + walk.lines;
        walk.opportunities.reset();
        walk.enclosing.reset();
        walk.lastLineChain.reset();
        walk.chains.reset();
        balancedChain.reset();
        state.readsClamp = readsClamp;
        return outcome;
    }
    Opportunity point = *found;
    RawArray<LayoutNodeIndex> chain;
    if (found == &balancedPoint)
        chain.append(balancedChain.data, balancedChain.count);
    else
        chainOf(point, chain);
    balancedChain.reset();
    // The layouts that clamp the content lay it out in their own fragmentainer in place of the one around the
    // container, so the clamp point moves no further than where that one ends either.
    if (input.space->fragmentation != nullptr) {
        PrLayoutUnit end = input.space->fragmentation->fragmentainer->end;
        bound = bound == kLayoutOffsetNone ? end : layoutUnitMin(bound, end);
    }

    // The next lays the content out up to the clamp point, in one fragmentainer that ends there, from where the
    // container resumes if a fragmentation break crossed it. The lines that it breaks again before the clamp point may
    // differ in height from the first layout's, which moves the clamp point: the layout then shows more or fewer than
    // the lines up to it, has no line where the first had the line before it, or outgrows the content's limit. The
    // clamp point is then found again in this layout, a bounded number of times, and never past where a fragmentation
    // break ended the layout it comes from, nor past the end of the fragmentainer around the container.
    clamping = true;
    LayoutFragmentainer fragmentainer{
        .kind = LayoutFragmentainerKind_Clamp,
        .atTop = false,
        .flowAtTop = false,
        .collapses = box.continueMode == PrLayoutContinue_Collapse,
    };
    LayoutFragmentation fragmentation{.fragmentainer = &fragmentainer, .resume = resume};
    LayoutSpace space = *input.space;
    space.fragmentation = &fragmentation;
    LayoutClamp clamp{};
    LayoutFlowInput clamped = input;
    clamped.space = &space;
    clamped.clamp = &clamp;
    constexpr uint32_t kAttempts = 4;
    for (uint32_t attempt = 1;; ++attempt) {
        layoutBreakTokenRelease(outcome.token);
        layoutFragmentDiscard(children, mark);
        clamp = LayoutClamp{
            .ellipsisAt = point.lineBefore,
            .ellipsisContainer = point.lineContainer,
            .ellipsized = false,
            .stable = false,
            .holders = chain.data,
            .holderCount = chain.count,
        };
        fragmentainer.blockSize = point.offset;
        fragmentainer.end = point.offset;
        outcome = layoutFlowContent(state, clamped);
        if (attempt == kAttempts)
            break;
        walkLayout(outcome);
        Opportunity next = point;
        if (walk.lines > point.lines || (layoutIsDefinite(limit) && grown(outcome) > limit)) {
            const Opportunity* earlier = clampPoint(outcome);
            if (earlier == nullptr || earlier->offset >= point.offset)
                break;
            next = *earlier;
            chainOf(next, chain);
        } else if (walk.lines < point.lines && walk.lines != 0 && walk.lastLine != kLayoutOffsetNone) {
            // Each line that it lacks takes the room of its last line, as far as the bound, in the boxes that hold the
            // clamp point.
            PrLayoutUnit line = outcome.contentBlock - walk.lastLine;
            if (line <= kLayoutUnitZero)
                break;
            uint32_t lines = walk.lines;
            for (; lines < point.lines && (bound == kLayoutOffsetNone || next.offset + line <= bound); ++lines) {
                next.offset = next.offset + line;
                next.lineBefore = next.lineBefore == kLayoutOffsetNone ? kLayoutOffsetNone : next.lineBefore + line;
            }
            if (lines == walk.lines)
                break;
            next.lines = lines;
        } else if (walk.lines == point.lines && point.lineBefore != kLayoutOffsetNone && !clamp.ellipsized &&
                walk.lastLine != kLayoutOffsetNone &&
                (walk.lastLine != point.lineBefore || walk.lastLineContainer != point.lineContainer)) {
            next.lineBefore = walk.lastLine;
            next.lineContainer = walk.lastLineContainer;
        } else {
            break;
        }
        point = next;
    }
    // The content placed those out of flow that the container holds (layoutPlaceClampedOutOfFlow), and the container
    // places those that a box around it holds.
    if (outcome.token != nullptr) {
        LayoutLogicalOffset end{input.origin.inlineOffset, origin + outcome.contentBlock + outcome.shift};
        layoutPlaceClampedOutOfFlow(state, input.node, mark, end, input.children.mode, true);
    }
    layoutBreakTokenRelease(outcome.token);
    outcome.token = nullptr;
    chain.reset();
    walk.opportunities.reset();
    walk.enclosing.reset();
    walk.lastLineChain.reset();
    walk.chains.reset();
    state.readsClamp = readsClamp;
    return outcome;
}

} // namespace pr_impl
