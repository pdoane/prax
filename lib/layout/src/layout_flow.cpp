// Flow layout: the content of a block container, laid out in normal flow.

#include "layout/src/layout_flow.h"

#include "layout/src/layout_block.h"
#include "layout/src/layout_cache.h"
#include "layout/src/layout_clamp.h"
#include "layout/src/layout_float.h"
#include "layout/src/layout_inline.h"
#include "layout/src/layout_line_align.h"
#include "layout/src/layout_position.h"

namespace pr_impl {

namespace {

// ---------------------------------------------------------------------------------------------------------------------
// Containers

// The state of the breaks of a container's content in a fragmentation context. A container outside one has none, so
// that laying out its content costs nothing of fragmentation.
struct FlowBreaks {
    LayoutFragmentainer fragmentainer;                // in the coordinates that the children are placed in
    const LayoutBreakToken* PR_NULLABLE resume;       // the token that the content resumes from
    bool resumed;                                     // true once the content has reached `resume`
    const LayoutBreakToken* PR_NULLABLE childResume;  // the token of the child that resumes now
    const LayoutBreakToken* PR_NULLABLE lineResume;   // the token whose line the run of inline content resumes at
    bool truncates;                                   // true if the margin before the resuming child is truncated
    LayoutBreakToken* PR_NULLABLE tokenOut;           // the token that ends the content in this fragmentainer
    LayoutBreakToken* PR_NULLABLE parallelFirst;      // the tokens of the children that ended here but whose content
    LayoutBreakToken* PR_NULLABLE parallelLast;       // goes on past the end, in order, linked by `sibling`
                                                      // (LayoutBreakToken::parallel)
    LayoutNodeIndex lastBlock;                        // the last block-level child placed in the fragmentainer, or none
                                                      // if the last sibling placed is an anonymous block box
    bool afterAnonymous;                              // true if the last sibling placed is an anonymous block box
    bool placedAny;                                   // true if anything was placed in the fragmentainer
    bool placedFlow;                                  // true if content in flow was placed in the fragmentainer
    bool edgesCross;                                  // true if the container's block-start edges cross the end of a
                                                      // fragmentainer whose top it is at
    PrLayoutName page;                                // the used page value

    // The unforced breaks that break-before and break-after avoid (css-break-4/#break-between): the last block-level
    // child placed in the fragmentainer that a break may go before, the child that the layout breaks before once it
    // rewinds there, and whether it is to rewind or has rewound. A container rewinds once, and keeps the break that it
    // then finds.
    LayoutNodeIndex lastAllowed;
    LayoutNodeIndex stopBefore;
    bool rewinds;
    bool rewound;
};

// A block container whose children are being laid out, and its position in its block formatting context.
struct Container {
    LayoutNodeIndex node;             // the box, or the parent of the content of an anonymous box

    // An anonymous box: the first and last node of the siblings it wraps. Otherwise kPrLayoutNodeNone, and the content
    // is the box's children.
    LayoutNodeIndex runFirst;
    LayoutNodeIndex runLast;

    const LayoutSpace* content;       // its content box, the containing block of its children; with no `bfc`
    LayoutOuterMode children;         // the mode of its content, which its children are laid out in
    LayoutLogicalOffset origin;       // inline-start, block-start corner of its content box in its border box
    PrLayoutUnit edgeStart;           // its block-start border and padding
    bool inContext;                   // true if it is in flow in a context it does not establish
    bool startCollapses;              // true if its block-start margin collapses with its first child's
    bool clears;                      // true if it has clear of its own, not only a floor of a box it collapses into
    LayoutContainingBlock containing; // its content box among the floats of its context

    // In a context: the margins before it and its own margin, which the margins of its first children join while its
    // block-start margin collapses with theirs.
    LayoutMarginChain chain;

    // The position in the context of a block-level child in flow, set for each such child, and the space the child is
    // laid out in, which refers to that position.
    LayoutBfc child;
    LayoutSpace inFlow;

    // The outside markers that the first line of its flow holds: those of its space, and its own if it is a list item.
    LayoutLineExtent marker;

    // In a context: whether its block-end margin collapses with its last child's, and whether it would if its block
    // size were auto. The size of its content, which is its automatic minimum, then ends before the pending margins.
    bool endCollapses;
    bool contentEndCollapses;

    FlowBreaks* PR_NULLABLE frag;   // the state of the content's breaks in a fragmentation context, or null outside one
};

// The state of the block-start edge of a container as its children are laid out.
enum {
    Edge_Open,                      // its margins collapse with what follows, and where they resolve is not known
    Edge_Located,                   // a restarted layout says where they resolve, but they still collapse
    Edge_Closed,                    // they have resolved, and its content is past them
    Edge_Stopped,                   // they resolve with floats waiting, so its layout stops or starts over there
};
typedef uint8_t Edge;

// A baseline of the flow of a container, measured from the block-start edge of its border box. It is either the
// baseline of a child, or a baseline of the container's own lines, or the block-end margin edge of a child that is a
// scroll container. The fragment of a child records its baseline with its set, and the baseline is read from there only
// when the container exports its baselines, so that taking one costs little.
struct FlowBaseline {
    const LayoutFragment* PR_NULLABLE child;
    PrLayoutUnit at;                // block-start edge of the child's border box, or else the baseline position
    uint32_t source;                // if not a child's: its set's source, a font group or kLayoutBaselineMarginEdge
    bool present;
};

// The content of a container laid out so far, and the position of the container in its context.
struct Flow {
    Edge edge;
    PrLayoutUnit top;               // block-start edge of its border box in the context, once located
    PrLayoutUnit contentTop;        // block-start edge of its content box in the context, once located
    bool cleared;                   // true if clearance put its border box at `top`

    // Where a layout that stopped found the margins resolve. `restart` is true if the container lays its children out
    // again with the margins resolved there, because the floats waiting for them are its own. Otherwise its parent
    // does.
    PrLayoutUnit stopAt;
    bool restart;

    PrLayoutUnit cursor;            // the block offset in the content box past the last in-flow content
    LayoutStrut pending;            // margins adjoining the end of the content
    LayoutStrut escaped;            // margins that collapsed through the container's block-start edge
    bool content;                   // true if some in-flow content was placed, past which margins cannot collapse
    bool sealed;                    // true if `pending` follows a cleared box that collapsed through, and stays inside
    bool blocks;                    // true once a block-level box in flow was reached: no later line is the first
                                    // formatted
    FlowBaseline first;             // the baseline of the first in-flow line
    FlowBaseline last;              // the baseline of the last in-flow line

    LayoutLineSides adjoining;      // the floats adjoining its margins while they collapse, placed or not
    LayoutLineSides unplaced;       // the adjoining floats not yet placed
};

// Returns true if the container's block-start margin collapses with what follows.
bool collapsing(const Flow& flow) {
    return flow.edge == Edge_Open || flow.edge == Edge_Located;
}

// Returns true if a break ended the content of the container in this fragmentainer.
bool ended(const Container& c) {
    return c.frag != nullptr && c.frag->tokenOut != nullptr;
}

// Returns where the pending margins, together with `more`, end. While the margins of the container collapse with them,
// they end through the chain. Otherwise they end past its content.
PrLayoutUnit nextEdge(const Container& c, const Flow& flow, LayoutStrut more = LayoutStrut{}) {
    if (collapsing(flow))
        return layoutMarginChainEnd(c.chain, flow.pending + more);
    return flow.contentTop + flow.cursor + layoutStrutSize(flow.pending + more);
}

// Stops the layout of the container because the margins before it resolve at `at`. The container starts its layout over
// if the waiting floats are its own. Otherwise its parent starts it over.
void stop(const Container& c, Flow& flow, PrLayoutUnit at) {
    flow.edge = Edge_Stopped;
    flow.stopAt = at;
    flow.restart = c.chain.adjoining == 0;
}

// Finds the position of the border box of the container. Its margins resolve at `end` if no earlier layout said where
// they resolve. Returns false if floats wait for the margins, in which case its layout stops.
bool locate(const Container& c, Flow& flow, PrLayoutUnit end) {
    PR_ASSERT(flow.edge != Edge_Stopped);
    if (flow.edge != Edge_Open)
        return true;
    LayoutResolution resolution = layoutMarginChainResolve(c.chain, end, (c.chain.adjoining | flow.unplaced) != 0);
    if (resolution.waits) {
        stop(c, flow, resolution.at);
        return false;
    }
    flow.edge = Edge_Located;
    flow.top = resolution.top;
    flow.contentTop = resolution.top + c.edgeStart;
    flow.cleared = resolution.cleared;
    return true;
}

// Ends the collapsing of the margins of the container at `end`. The pending margins escape through its block-start
// edge. Returns false if its layout stops.
bool close(const Container& c, Flow& flow, PrLayoutUnit end) {
    PR_ASSERT(collapsing(flow));
    if (!locate(c, flow, end))
        return false;
    flow.escaped += flow.pending;
    flow.pending = LayoutStrut{};
    flow.edge = Edge_Closed;
    return true;
}

// Returns a flow at the start of the content of the container. Its margins collapse if its block-start edge lets them,
// and are otherwise resolved. If the container establishes its context, there is nothing to collapse.
Flow startFlow(const Container& c) {
    Flow flow{};
    flow.stopAt = kLayoutOffsetNone;
    flow.edge = Edge_Closed;
    if (!c.inContext)
        return flow;
    flow.edge = Edge_Open;
    if (!c.startCollapses) {
        // Its block-start border or padding resolves the margins before it.
        if (locate(c, flow, layoutMarginChainEnd(c.chain)))
            flow.edge = Edge_Closed;
    } else if (c.chain.resolved != kLayoutOffsetNone) {
        locate(c, flow, c.chain.resolved);
    }
    return flow;
}

// Appends the fragment of a child at `at` in the content box, and takes the baselines of the child if it has them. The
// child's first baseline becomes the first baseline of the flow if the flow has none yet. The child's last baseline
// becomes the last baseline of the flow.
//
// A scroll container gives its parent its block-end margin edge as its last baseline, whether or not it has lines. Its
// baseline-source does not change this, because baseline-source applies only to inline-level boxes
// (css-align-3/#baseline-export).
//
// A table gives its parent no last baseline. The baseline of an inline-block is the baseline of its last line box in
// normal flow (CSS2/visudet.html#propdef-vertical-align), and the line boxes inside a table's cells are not in the
// parent's flow. The engine applies this to the last baseline of every block container, not only an inline-block's.
//
// Relative positioning moves neither baseline.
void pushChild(LayoutState& state, const Container& c, Flow& flow, const LayoutResult& result, LayoutLogicalOffset at,
        LayoutLogicalOffset relative) {
    state.scratch->children.push(LayoutLogicalChild{result.fragment, c.origin + at + relative});
    PrLayoutUnit by = c.origin.blockOffset + at.blockOffset;
    if ((result.flags & LayoutResultFlag_FirstBaseline) != 0 && !flow.first.present)
        flow.first = FlowBaseline{result.fragment, by, kLayoutBaselineSynthesized, true};
    // The field of a semi-replaced element scrolls as part of it, and its text is the element's baseline.
    bool field = layoutTreeNode(state.tree, c.node).kind == PrLayoutNodeKind_SemiReplaced;
    if ((result.flags & LayoutResultFlag_Scrolls) == 0 || field) {
        bool table = (result.fragment->flags & LayoutFragmentFlag_Table) != 0;
        if ((result.flags & LayoutResultFlag_LastBaseline) != 0 && !table)
            flow.last = FlowBaseline{result.fragment, by, kLayoutBaselineSynthesized, true};
        return;
    }
    const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, result.fragment->node).style);
    LayoutMode mode = c.content->mode;
    LayoutEdges e = layoutEdgesFromBox(state.styles, layoutLogicalBox(box, mode), c.content->containing.inlineSize);
    PrLayoutUnit edge = layoutLogicalSize(mode, result.fragment->extent).blockSize + e.margin[LayoutSide_BlockEnd];
    flow.last = FlowBaseline{nullptr, by + edge, kLayoutBaselineMarginEdge, true};
}

// Returns a baseline of the lines of a container, `offset` from the block-start edge of its border box. Its set comes
// from the font of the container, which is the font of the root inline box. The content of the container is in its own
// block flow whenever it has a baseline to export.
FlowBaseline lineBaseline(const Container& c, PrLayoutUnit offset) {
    return FlowBaseline{nullptr, offset, c.children.font, true};
}

// Returns the outside markers that the next child in flow holds on its first line. The container's markers go to its
// first line, which is in the first child that has a first baseline.
LayoutLineExtent markerFor(const Container& c, const Flow& flow) {
    return flow.first.present ? LayoutLineExtent{} : c.marker;
}

// ---------------------------------------------------------------------------------------------------------------------
// Children

// Places the result of a block-level child in the flow, as normal flow places it. The child goes past the pending
// margins and its own block-start margins, and its block-end margins become pending after it. Records what the child
// read of the context from that position, in the context that childContext last gave. Relative positioning moves no
// baseline. Returns false if the layout of the container stops when its margins resolve.
PR_FORCE_INLINE bool placeBlock(LayoutState& state, Container& c, Flow& flow, const LayoutResult& result,
        LayoutLogicalOffset relative) {
    PrLayoutUnit size = layoutLogicalSize(c.content->mode, result.fragment->extent).blockSize;
    PrLayoutUnit offset = kLayoutUnitZero;
    if (result.cleared) {
        // Clearance ends the margins before the child, which resolve without the child's own margin
        // (CSS2/#flow-control).
        if (collapsing(flow) && !close(c, flow, nextEdge(c, flow)))
            return false;
        offset = result.top - flow.contentTop;
        if ((result.flags & LayoutResultFlag_CollapsedThrough) != 0) {
            // The margins after the child collapse with its own, as though they began with its block-start margins
            // above it.
            flow.cursor = offset - layoutStrutSize(result.start);
            flow.pending = result.start + result.end;
            flow.sealed = true;
        } else {
            flow.cursor = offset + size;
            flow.pending = result.end;
            flow.sealed = false;
        }
        flow.content = true;
    } else if ((result.flags & LayoutResultFlag_CollapsedThrough) != 0) {
        // Its border box is past the margins before it and its block-start margins, but not its block-end margin.
        offset = collapsing(flow) ? kLayoutUnitZero : flow.cursor + layoutStrutSize(flow.pending + result.start);
        flow.pending += result.start + result.end;
    } else {
        flow.pending += result.start;
        if (collapsing(flow)) {
            if (!close(c, flow, nextEdge(c, flow)))
                return false;
            offset = flow.cursor;
        } else {
            offset = flow.cursor + layoutStrutSize(flow.pending);
        }
        flow.cursor = offset + size;
        flow.pending = result.end;
        flow.content = true;
        flow.sealed = false;
    }
    // What the child read is recorded relative to its border box, which is either past the content or where the margins
    // before it end.
    if (result.readLo.raw < result.readHi.raw) {
        const LayoutMarginChain& chain = c.child.chain;
        PrLayoutUnit top;
        if (flow.edge != Edge_Open)
            top = flow.contentTop + offset;
        else if (chain.resolved != kLayoutOffsetNone)
            top = chain.resolved;
        else
            top = layoutMarginChainEnd(chain, result.start);
        layoutReadsRange(*c.containing.reads, result.readLo + top, result.readHi + top);
    }
    pushChild(state, c, flow, result, LayoutLogicalOffset{result.marginInlineStart, offset}, relative);
    return true;
}

// Returns the position in the context of a block-level child in flow. It comes after the pending margins, which
// collapse with the margins of the container while those still collapse, and below the floats on `clears`.
PR_FORCE_INLINE LayoutBfc& childContext(Container& c, const Flow& flow, LayoutLineSides clears) {
    LayoutMarginChain& chain = c.child.chain;
    if (collapsing(flow)) {
        chain = c.chain;
        chain.strut += flow.pending;
        chain.adjoining = LayoutLineSides(c.chain.adjoining | flow.adjoining);
    } else {
        chain = layoutMarginChainAt(flow.contentTop + flow.cursor);
        chain.strut = flow.pending;
    }
    if (clears != 0)
        layoutMarginChainClear(chain, layoutExclusionsClearance(c.containing, clears, kLayoutOffsetNone));
    return c.child;
}

void breakAt(LayoutState& state, Container& c, LayoutNodeIndex child, const LayoutBreakToken* PR_NULLABLE childToken,
    bool forced, LayoutBreakSide side);

// Returns the space that a float among the children of `c` is laid out in.
LayoutSpace floatSpace(const Container& c) {
    LayoutSpace space = *c.content;
    space.available = space.percentInline;
    space.bfc = nullptr;
    return space;
}

// Breaks inside the float `child`, laid out as `f` and placed at `*placed` from `top`, if it may break and starts
// before the end of the fragmentainer (css-break-4/#possible-breaks). Lays the float out again in the fragmentainer,
// places it again from `top` as the exclusions stood at `mark`, and records its token in the context, whose root
// resumes it (layoutFlowContent). Returns false if the float does not break, and leaves `f` and `*placed` as they were.
bool breakFloat(LayoutState& state, Container& c, uint32_t child, const PrLayoutBoxStyle& box, LayoutAtomic& f,
        PrLayoutUnit top, const LayoutExclusionMark& mark, LayoutExclusion* placed) {
    LayoutMode mode = c.content->mode;
    bool atTop = c.frag->fragmentainer.atTop && !c.frag->placedAny;
    PrLayoutUnit borderTop = placed->top + f.margin[LayoutSide_BlockStart];
    // A float in a line-clamp container stays whole (css-overflow-4/#line-clamp-containers).
    if (borderTop >= c.frag->fragmentainer.end || layoutIsMonolithic(state.tree, child, mode) ||
            c.frag->fragmentainer.kind == LayoutFragmentainerKind_Clamp)
        return false;
    bool avoids = layoutAvoidsBreakInside(state.tree, child, c.frag->fragmentainer.kind);
    if (avoids && !atTop)
        return false;
    LayoutFragmentainer fragmentainer =
        layoutFragmentainerMoved(c.frag->fragmentainer, borderTop, atTop && borderTop == top, atTop && borderTop == top);
    LayoutSpace space = floatSpace(c);
    LayoutFragmentation fragmentation{.fragmentainer = &fragmentainer, .resume = nullptr};
    space.fragmentation = &fragmentation;
    LayoutResult result = layoutBlockFragmented(state, child, space);
    if (result.token == nullptr) {
        layoutFragmentRelease(result.fragment);
        return false;
    }
    // At the top of the fragmentainer, a float that avoids breaking inside breaks only where a taller fragmentainer
    // would not hold it whole (css-break-3/#unforced-breaks).
    if (avoids)
        layoutUnbreakableBreaks(state, c.frag->fragmentainer, placed->bottom - c.frag->fragmentainer.end);
    layoutFragmentRelease(f.fragment);
    f.fragment = result.fragment;
    f.margin[LayoutSide_BlockEnd] = kLayoutUnitZero;
    LayoutExclusions& exclusions = *c.containing.exclusions;
    layoutExclusionsCut(exclusions, mark);
    *placed = layoutFloatPlace(box, f, c.containing, mode, top);
    LayoutBreakToken* token = const_cast<LayoutBreakToken*>(result.token);
    token->floatLeft = placed->left;
    exclusions.broken.push(LayoutBrokenFloat{exclusions.floats.count - 1, token});
    return true;
}

// Lays out again, at the top of the content of the root `c` of a block formatting context, the floats that broke in the
// fragmentainer before, each from its token in `floats`, at the line-left offset that it had there. A float that breaks
// again is recorded in the context as breakFloat records it. The floats are content placed in the fragmentainer, but
// not content in flow before what follows them (LayoutFragmentainer::flowAtTop).
void resumeFloats(LayoutState& state, Container& c, const Flow& flow, const LayoutBreakToken* floats) {
    LayoutMode mode = c.content->mode;
    LayoutExclusions& exclusions = *c.containing.exclusions;
    for (const LayoutBreakToken* k = floats; k != nullptr; k = k->sibling) {
        LayoutNodeIndex node = k->node;
        const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, node).style);
        LayoutSpace space = floatSpace(c);
        LayoutFragmentation fragmentation{.fragmentainer = &c.frag->fragmentainer, .resume = k->pushed ? nullptr : k};
        space.fragmentation = &fragmentation;
        LayoutResult result = layoutBlockFragmented(state, node, space);
        LayoutAtomic f{};
        f.fragment = result.fragment;
        f.relative = layoutRelativeOffset(state.styles, box, *c.content);
        LayoutEdges e = layoutEdgesFromBox(state.styles, layoutLogicalBox(box, mode), c.content->percentInline);
        for (LayoutSide side = 0; side < LayoutSide_Count; ++side)
            f.margin[side] = e.margin[side];
        // The margin before a break is truncated, and so is the margin after one.
        f.margin[LayoutSide_BlockStart] = kLayoutUnitZero;
        if (result.token != nullptr)
            f.margin[LayoutSide_BlockEnd] = kLayoutUnitZero;
        // A float that broke keeps its place across the line. One pushed whole is placed again, below the floats that
        // it clears.
        LayoutExclusion placed{};
        if (k->pushed) {
            placed = layoutFloatPlace(box, f, c.containing, mode, flow.contentTop);
        } else {
            LayoutLogicalSize size = layoutAtomicMarginBox(f, mode);
            placed = LayoutExclusion{
                .left = k->floatLeft,
                .right = k->floatLeft + size.inlineSize,
                .top = flow.contentTop,
                .bottom = flow.contentTop + size.blockSize,
                .side = layoutFloatSide(box, mode.direction),
            };
            layoutExclusionsAdd(exclusions, placed);
        }
        LayoutLogicalOffset at = layoutFloatOffset(f, placed, c.containing, mode, flow.contentTop);
        state.scratch->children.push(LayoutLogicalChild{f.fragment, c.origin + at});
        if (result.token != nullptr) {
            LayoutBreakToken* token = const_cast<LayoutBreakToken*>(result.token);
            token->floatLeft = k->floatLeft;
            exclusions.broken.push(LayoutBrokenFloat{exclusions.floats.count - 1, token});
        }
        c.frag->placedAny = true;
    }
}

// Lays out a float among the block-level children. The float is placed at the point where layout reaches it or, if the
// margins of the container have not resolved, waits for them (CSS2/#float-position).
PR_NOINLINE void floatChild(LayoutState& state, Container& c, Flow& flow, uint32_t child, const PrLayoutBoxStyle& box) {
    LayoutMode mode = c.content->mode;
    LayoutAtomic f = layoutFloat(state, child, *c.content);
    LayoutLineSides side = layoutFloatSide(box, mode.direction);
    if (flow.edge == Edge_Open) {
        flow.unplaced = LayoutLineSides(flow.unplaced | side);
        flow.adjoining = LayoutLineSides(flow.adjoining | side);
        layoutFragmentRelease(f.fragment);
        return;
    }
    PrLayoutUnit top = flow.edge == Edge_Located ? flow.contentTop : nextEdge(c, flow);
    LayoutExclusionMark exclusionMark = c.containing.exclusions->mark;
    LayoutExclusion placed = layoutFloatPlace(box, f, c.containing, mode, top);
    // A float that a break is forced before with no sibling before it, which a break between them would fall at
    // (forcedBeforeFloat), after something in this fragmentainer, starts past its end, and goes to the next one whole
    // on its own: the content after it stays. Its side of the spread is not kept.
    LayoutBreakSide forcedSide = LayoutBreakSide_Any;
    if (c.frag != nullptr && !(c.frag->fragmentainer.atTop && !c.frag->placedAny) &&
            layoutFloatForcesBreak(state.tree, child, c.frag->fragmentainer.kind, &forcedSide)) {
        layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
        placed = layoutFloatPlace(box, f, c.containing, mode, layoutUnitMax(top, c.frag->fragmentainer.end));
    }
    // In a fragmentation context a float that reaches past the fragmentainer breaks inside if it may, and the root of
    // its context resumes it at the top of the next fragmentainer. Otherwise it goes to the next one, unless nothing
    // comes before it in this one, and the content beside it moves with it.
    if (c.frag != nullptr && placed.bottom > c.frag->fragmentainer.end &&
            breakFloat(state, c, child, box, f, top, exclusionMark, &placed)) {
        LayoutLogicalOffset at = layoutFloatOffset(f, placed, c.containing, mode, flow.contentTop);
        state.scratch->children.push(LayoutLogicalChild{f.fragment, c.origin + at});
        if (collapsing(flow))
            flow.adjoining = LayoutLineSides(flow.adjoining | side);
        c.frag->placedAny = true;
        return;
    }
    // A float that starts past the end goes to the next fragmentainer whole, as breakFloat records it, and the content
    // after it stays in this one.
    if (c.frag != nullptr && placed.top >= c.frag->fragmentainer.end &&
            !(c.frag->fragmentainer.atTop && !c.frag->placedAny && placed.top == top)) {
        layoutFragmentRelease(f.fragment);
        LayoutBreakToken* token = layoutBreakTokenCreate(child, kLayoutUnitZero, kPrLayoutNodeNone, nullptr);
        token->pushed = true;
        LayoutExclusions& exclusions = *c.containing.exclusions;
        exclusions.broken.push(LayoutBrokenFloat{exclusions.floats.count - 1, token});
        return;
    }
    if (c.frag != nullptr && placed.bottom > c.frag->fragmentainer.end &&
            !(c.frag->fragmentainer.atTop && !c.frag->placedAny)) {
        state.fragmentShortage = layoutUnitMin(state.fragmentShortage, placed.bottom - c.frag->fragmentainer.end);
        layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
        layoutFragmentRelease(f.fragment);
        breakAt(state, c, child, nullptr, false, LayoutBreakSide_Any);
        return;
    }
    LayoutLogicalOffset at = layoutFloatOffset(f, placed, c.containing, mode, flow.contentTop);
    state.scratch->children.push(LayoutLogicalChild{f.fragment, c.origin + at});
    if (collapsing(flow))
        flow.adjoining = LayoutLineSides(flow.adjoining | side);
    if (c.frag != nullptr)
        c.frag->placedAny = true;
}

// Places the placeholder of the box out of flow `child` among the block-level children, where a block-level box with no
// margins of its own would be placed, ignoring floats and clearance (css-position-3/#staticpos-rect). The placeholder
// goes at the inline start of the content box, past the margins before it. Those margins collapse past it, and it takes
// no room.
PR_NOINLINE void outOfFlowChild(LayoutState& state, const Container& c, const Flow& flow, uint32_t child) {
    PrLayoutUnit offset = collapsing(flow) ? kLayoutUnitZero : flow.cursor + layoutStrutSize(flow.pending);
    LayoutFragment* placeholder = layoutFragmentCreatePlaceholder(child, layoutStaticEdges(c.content->mode),
        layoutNodePositionScheme(state.tree, child));
    state.scratch->children.push(LayoutLogicalChild{placeholder, c.origin + LayoutLogicalOffset{kLayoutUnitZero, offset}});
}

// Returns the block-end edge of the content placed so far, in the coordinates of the container's children, or
// kLayoutOffsetNone while the container's position is not known.
PrLayoutUnit placedEnd(const Flow& flow) {
    if (flow.edge == Edge_Open)
        return kLayoutOffsetNone;
    return flow.contentTop + flow.cursor;
}

// Returns true if content that overflows a child of `c` breaks where it crosses the end of the fragmentainer, as a
// parallel flow. A clamp ends only the lines of the clamped box, which go on in overflow (css-overflow-4/#line-clamp).
bool breaksOverflow(const Container& c) {
    return c.frag->fragmentainer.kind != LayoutFragmentainerKind_Clamp;
}

// Returns true if `child`, a child of `c` in flow, holds the clamp point of the clamp that the context of `c` reads, so
// that its content breaks where it crosses the end of the clamp's fragmentainer, though the child ends before it
// (LayoutClamp::holders).
bool holdsClampPoint(const Container& c, LayoutNodeIndex child) {
    const LayoutClamp* PR_NULLABLE clamp = c.containing.exclusions->clamp;
    if (clamp == nullptr || c.frag->fragmentainer.kind != LayoutFragmentainerKind_Clamp)
        return false;
    for (uint32_t i = 0; i < clamp->holderCount; ++i) {
        if (clamp->holders[i] == child)
            return true;
    }
    return false;
}

// Records `token`, the token of a child that ended in this fragmentainer but whose content goes on past it, among the
// parallel flows of the container `c`, which takes the token.
void addParallel(Container& c, LayoutBreakToken* token) {
    PR_ASSERT(token->overflowed && token->sibling == nullptr);
    if (c.frag->parallelLast != nullptr)
        c.frag->parallelLast->sibling = token;
    else
        c.frag->parallelFirst = token;
    c.frag->parallelLast = token;
}

// Ends the content of the container in this fragmentainer before `child`, or inside it if `childToken` is given, which
// the token takes. The page after a break before `child` takes its name from the content from `child` on
// (layoutStartPageFrom).
void breakAt(LayoutState& state, Container& c, LayoutNodeIndex child, const LayoutBreakToken* PR_NULLABLE childToken,
        bool forced, LayoutBreakSide side) {
    LayoutBreakToken* token = layoutBreakTokenCreate(c.node, kLayoutUnitZero, child, childToken);
    if (childToken == nullptr) {
        token->forced = forced;
        token->side = side;
        token->hasPage = true;
        token->page = layoutStartPageFrom(state.tree, child, c.frag->page);
    }
    c.frag->tokenOut = token;
}

// Records that the block-level child `child`, whose fragment is `fragment`, is placed in the fragmentainer, and whether
// a break may go before it: one that its break values and those of the child before it do not avoid, after content in
// the fragmentainer. A child with no block size and no floats is not content of the fragmentainer, so a break after it
// alone is a break before the container, and an outside marker stays with the first line after it.
void placedBlock(const LayoutState& state, Container& c, LayoutNodeIndex child, const LayoutFragment* fragment) {
    bool allowed = c.frag->placedAny || !c.frag->fragmentainer.atTop;
    LayoutBreakSide side = LayoutBreakSide_Any;
    if (allowed && (c.frag->lastBlock != kPrLayoutNodeNone || c.frag->afterAnonymous))
        allowed = layoutBreakBetween(state.tree, c.frag->lastBlock, child, c.frag->fragmentainer.kind, c.frag->page, &side) !=
            LayoutBreakAsk_Avoid;
    if (allowed)
        c.frag->lastAllowed = child;
    bool sized = layoutLogicalSize(c.content->mode, fragment->extent).blockSize > kLayoutUnitZero;
    c.frag->placedAny = c.frag->placedAny || sized || layoutFragmentHoldsFloats(fragment);
    c.frag->placedFlow = c.frag->placedFlow || sized;
    c.frag->lastBlock = child;
    c.frag->afterAnonymous = false;
}

// Ends the content of the container in this fragmentainer before `child`, which does not fit, with an unforced break.
// If the break values avoid that break, and an earlier break that they do not avoid is possible in the fragmentainer,
// the container rewinds to it (css-break-4/#unforced-breaks, rule 1).
void pushBefore(LayoutState& state, Container& c, LayoutNodeIndex child) {
    breakAt(state, c, child, nullptr, false, LayoutBreakSide_Any);
    if (c.frag->rewound || c.frag->lastAllowed == kPrLayoutNodeNone ||
            (c.frag->lastBlock == kPrLayoutNodeNone && !c.frag->afterAnonymous))
        return;
    LayoutBreakSide side = LayoutBreakSide_Any;
    if (layoutBreakBetween(state.tree, c.frag->lastBlock, child, c.frag->fragmentainer.kind, c.frag->page, &side) !=
            LayoutBreakAsk_Avoid)
        return;
    c.frag->stopBefore = c.frag->lastAllowed;
    c.frag->rewinds = true;
}

// Returns true if a break before `child` would violate the break values that avoid it, with no break before it in the
// fragmentainer that does not and that the container could rewind to instead (pushBefore).
bool breakBeforeViolates(const LayoutState& state, const Container& c, LayoutNodeIndex child) {
    if (c.frag->lastBlock == kPrLayoutNodeNone && !c.frag->afterAnonymous)
        return false;
    LayoutBreakSide side = LayoutBreakSide_Any;
    return layoutBreakBetween(state.tree, c.frag->lastBlock, child, c.frag->fragmentainer.kind, c.frag->page, &side) ==
        LayoutBreakAsk_Avoid && (c.frag->rewound || c.frag->lastAllowed == kPrLayoutNodeNone);
}

// Lays out a block-level child in flow in a fragmentation context, as flowChild does outside one. A child that resumes
// is laid out from its token. Any other child is taken unfragmented, from its cache, if it ends in the fragmentainer.
// Otherwise a child that may break is laid out again in the fragmentainer, and a child that may not is pushed to the
// next one, unless nothing comes before it in this one. Returns false if the layout of the container stops, which
// includes a break.
PR_NOINLINE bool fragmentedChild(LayoutState& state, Container& c, Flow& flow, uint32_t child, const PrLayoutBoxStyle& box) {
    LayoutLineSides clears = layoutClearSides(box, c.content->mode.direction);
    bool clearsAdjoining = collapsing(flow) && (clears & (c.chain.adjoining | flow.adjoining)) != 0;
    if (clearsAdjoining && !close(c, flow, nextEdge(c, flow)))
        return false;
    LayoutBfc& bfc = childContext(c, flow, clears);
    bfc.chain.clearsAdjoining = bfc.chain.clearsAdjoining || clearsAdjoining;
    // An unforced break truncates the margins after it (css-break-4/#break-margins): the child's, and those that
    // collapse through its block-start edge.
    bfc.chain.truncates = bfc.chain.truncates || c.frag->truncates;
    c.inFlow.marker = markerFor(c, flow);
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    uint32_t mark = children.count;
    LayoutExclusionMark exclusionMark = c.containing.exclusions->mark;
    Flow saved = flow;
    bool atTop = c.frag->fragmentainer.atTop && !c.frag->placedAny;
    LayoutFragmentainer childFrag = c.frag->fragmentainer;
    childFrag.atTop = atTop;
    childFrag.flowAtTop = c.frag->fragmentainer.flowAtTop && !c.frag->placedFlow;
    LayoutFragmentainerKind kind = c.frag->fragmentainer.kind;
    bool breakable = !layoutIsMonolithic(state.tree, child, c.content->mode) &&
        (atTop || !layoutAvoidsBreakInside(state.tree, child, kind));
    LayoutSpace fragmented = c.inFlow;
    // A child that holds the clamp point ends at its own size if only its content crosses the point, as one that
    // overflows does where parallel flows go on.
    LayoutFragmentation fragmentation{
        .fragmentainer = &childFrag,
        .resume = c.frag->childResume,
        .resumesParallel = breaksOverflow(c) || holdsClampPoint(c, child),
    };
    fragmented.fragmentation = &fragmentation;
    LayoutResult result{};
    bool laidFragmented = c.frag->childResume != nullptr || (breakable && layoutHasForcedBreakInside(state.tree, child, kind));
    bool relaxed = false;
    // The token of the child if it ends here, but its content goes on past the end (LayoutBreakToken::overflowed).
    LayoutBreakToken* parallel = nullptr;
    for (uint32_t attempt = 0;; ++attempt) {
        layoutBreakTokenRelease(parallel);
        parallel = nullptr;
        result = laidFragmented ? layoutBlockFragmented(state, child, fragmented) : layoutBlock(state, child, c.inFlow);
        if (layoutResultStopped(result)) {
            stop(c, flow, result.resolution);
            return false;
        }
        if (result.unplaced != 0) {
            if (!collapsing(flow)) {
                // It collapsed through while holding floats, which go at the position of its border box.
                bfc.chain.resolved = layoutMarginChainEnd(bfc.chain, result.start);
                layoutFragmentRelease(result.fragment);
                layoutBreakTokenRelease(result.token);
                result = laidFragmented ? layoutBlockFragmented(state, child, fragmented) : layoutBlock(state, child, c.inFlow);
            } else {
                flow.unplaced = LayoutLineSides(flow.unplaced | result.unplaced);
                flow.adjoining = LayoutLineSides(flow.adjoining | result.unplaced);
            }
        }
        if (c.frag->truncates) {
            // An unforced break truncates the margins after it (css-break-4/#break-margins).
            result.start = LayoutStrut{};
        }
        if (!placeBlock(state, c, flow, result, layoutRelativeOffset(state.styles, box, *c.content))) {
            layoutFragmentRelease(result.fragment);
            layoutBreakTokenRelease(result.token);
            return false;
        }
        // A child that ends here, though its content goes on past the end, is placed as one that ends here, and its
        // content resumes in parallel with its siblings (css-break-4/#parallel-flows).
        if (result.token != nullptr && result.token->overflowed) {
            parallel = const_cast<LayoutBreakToken*>(result.token);
            result.token = nullptr;
        }
        PrLayoutUnit end = placedEnd(flow);
        bool nowhere = end != kLayoutOffsetNone && end > c.frag->fragmentainer.end;
        if (result.token != nullptr)
            nowhere = result.token->atStart || result.token->lastResort;
        if (relaxed && nowhere) {
            // Laid out as with nothing before it, the child neither breaks inside where a break is allowed nor fits, so
            // a break before it is the only one.
            layoutBreakTokenRelease(result.token);
            layoutBreakTokenRelease(parallel);
            layoutFragmentDiscard(children, mark);
            layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
            flow = saved;
            pushBefore(state, c, child);
            return false;
        }
        if (result.token != nullptr && result.token->atStart && !atTop) {
            // The child placed none of its content here, so it goes to the next fragmentainer whole, unless a break
            // before it would violate the values that avoid it as a break inside it would. Then it breaks inside
            // instead, as it would with nothing before it (avoiderChild).
            layoutBreakTokenRelease(result.token);
            layoutFragmentDiscard(children, mark);
            layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
            flow = saved;
            if (breakBeforeViolates(state, c, child)) {
                relaxed = true;
                atTop = true;
                childFrag.atTop = true;
                childFrag.flowAtTop = true;
                laidFragmented = true;
                continue;
            }
            pushBefore(state, c, child);
            return false;
        }
        if (result.token != nullptr) {
            // The child placed some of its content before its break.
            c.frag->placedAny = true;
            c.frag->placedFlow = true;
            breakAt(state, c, child, result.token, false, LayoutBreakSide_Any);
            return false;
        }
        // A float that the child placed may cross the fragmentainer's end where the child does not. It breaks there
        // only in a layout of the child in the fragmentainer, and goes on with a child that may not break.
        PrLayoutUnit fragmentainerEnd = c.frag->fragmentainer.end;
        PrLayoutUnit floatsEnd = kLayoutOffsetNone;
        if (!laidFragmented) {
            const LayoutExclusions& exclusions = *c.containing.exclusions;
            for (uint32_t i = exclusionMark.count; i < exclusions.floats.count; ++i) {
                if (exclusions.floats.data[i].top < fragmentainerEnd)
                    floatsEnd = layoutUnitMax(floatsEnd, exclusions.floats.data[i].bottom);
            }
        }
        bool floatsPast = floatsEnd > fragmentainerEnd;
        bool ends = end == kLayoutOffsetNone || end <= fragmentainerEnd;
        // So may content in flow in the child that overflows it, such as content past a fixed block size. It breaks
        // there only in a layout of the child in the fragmentainer, which gives it a parallel flow. A clamp breaks only
        // the content of a child that holds its clamp point: other content that overflows comes before the point.
        PrLayoutUnit contentEnd = kLayoutOffsetNone;
        if (!laidFragmented && breakable && ends && end != kLayoutOffsetNone && result.fragment != nullptr &&
                (breaksOverflow(c) || holdsClampPoint(c, child))) {
            PrLayoutUnit top = end - layoutLogicalSize(c.content->mode, result.fragment->extent).blockSize;
            contentEnd = top + layoutPassedBlockReach(state.tree, result.fragment, c.content->mode);
        }
        bool contentPast = contentEnd != kLayoutOffsetNone && contentEnd > fragmentainerEnd;
        if ((ends && !floatsPast && !contentPast) || (atTop && (!breakable || laidFragmented)))
            break;
        layoutBreakTokenRelease(parallel);
        parallel = nullptr;
        // The child, its floats or its content cross the fragmentainer's end. It is laid out again in the fragmentainer
        // if it may break, and otherwise goes to the next fragmentainer.
        PrLayoutUnit crossing = layoutUnitMax(ends ? kLayoutOffsetNone : end,
            layoutUnitMax(floatsPast ? floatsEnd : kLayoutOffsetNone, contentPast ? contentEnd : kLayoutOffsetNone));
        state.fragmentShortage = layoutUnitMin(state.fragmentShortage, crossing - fragmentainerEnd);
        if (!ends && atTop && layoutAvoidsBreakInside(state.tree, child, kind))
            layoutUnbreakableBreaks(state, c.frag->fragmentainer, end - fragmentainerEnd);
        layoutFragmentDiscard(children, mark);
        layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
        flow = saved;
        if (!breakable || laidFragmented || attempt != 0) {
            pushBefore(state, c, child);
            return false;
        }
        laidFragmented = true;
    }
    if (parallel != nullptr)
        addParallel(c, parallel);
    placedBlock(state, c, child, result.fragment);
    return true;
}

// Lays out a block-level child in flow that does not avoid floats. Returns false if the layout of the container stops.
// `kFragmented` is true in a fragmentation context, whose children fragmentedChild lays out.
template <bool kFragmented>
PR_FORCE_INLINE bool flowChild(LayoutState& state, Container& c, Flow& flow, uint32_t child, const PrLayoutBoxStyle& box) {
    if constexpr (kFragmented)
        return fragmentedChild(state, c, flow, child, box);
    LayoutLineSides clears = layoutClearSides(box, c.content->mode.direction);
    // A child that clears floats adjoining its position has clearance. The margins before it resolve without its own
    // margin, and the floats are placed there.
    bool clearsAdjoining = collapsing(flow) && (clears & (c.chain.adjoining | flow.adjoining)) != 0;
    if (clearsAdjoining && !close(c, flow, nextEdge(c, flow)))
        return false;
    LayoutBfc& bfc = childContext(c, flow, clears);
    bfc.chain.clearsAdjoining = bfc.chain.clearsAdjoining || clearsAdjoining;
    c.inFlow.marker = markerFor(c, flow);
    LayoutResult result = layoutBlock(state, child, c.inFlow);
    if (layoutResultStopped(result)) {
        stop(c, flow, result.resolution);
        return false;
    }
    if (result.unplaced != 0) {
        if (!collapsing(flow)) {
            // It collapsed through while holding floats, which go at the position of its border box.
            bfc.chain.resolved = layoutMarginChainEnd(bfc.chain, result.start);
            layoutFragmentRelease(result.fragment);
            result = layoutBlock(state, child, c.inFlow);
            PR_ASSERT(result.unplaced == 0 && !layoutResultStopped(result));
        } else {
            flow.unplaced = LayoutLineSides(flow.unplaced | result.unplaced);
            flow.adjoining = LayoutLineSides(flow.adjoining | result.unplaced);
        }
    }
    if (!placeBlock(state, c, flow, result, layoutRelativeOffset(state.styles, box, *c.content))) {
        layoutFragmentRelease(result.fragment);
        return false;
    }
    return true;
}

// Lays out a block-level child that avoids floats, placed beside them (CSS2/#floats), or the anonymous table that wraps
// the run of table parts from `child` through `runLast` if that is not kPrLayoutNodeNone. While the margins of the
// container collapse, they resolve with the block-start margin of the child if the child fits beside the floats
// adjoining them. If it does not fit, they resolve without that margin, and the margin then takes no room, as with
// clearance. Returns false if the layout of the container stops.
PR_NOINLINE bool avoiderChild(LayoutState& state, Container& c, Flow& flow, uint32_t child,
        const PrLayoutBoxStyle& box, LayoutNodeIndex runLast = kPrLayoutNodeNone) {
    LayoutMode mode = c.content->mode;
    LayoutEdges e = layoutEdgesFromBox(state.styles, layoutLogicalBox(box, mode), c.content->containing.inlineSize);
    // A child that resumes has no block-start margin, and an unforced break truncates the margins after it
    // (css-break-4/#break-margins): the child's own, or one that joins the margins that an unforced break truncates
    // before it.
    bool truncates = c.frag != nullptr &&
        (c.frag->truncates || c.frag->childResume != nullptr || (collapsing(flow) && c.chain.truncates));
    LayoutStrut marginStart = truncates ? LayoutStrut{} : layoutStrut(e.margin[LayoutSide_BlockStart]);
    LayoutLineSides adjoining = LayoutLineSides(c.chain.adjoining | flow.adjoining);
    LayoutLineSides clears = layoutClearSides(box, mode.direction);
    // Where the margins before the child end without its own margin, and with it.
    PrLayoutUnit without = nextEdge(c, flow);
    PrLayoutUnit with = nextEdge(c, flow, marginStart);
    PrLayoutUnit top = with;
    bool absorbed = false;          // true if the margins before it resolved without its own, which takes no room
    if (collapsing(flow) && (clears & adjoining) != 0) {
        // The child clears floats adjoining its position, and so has clearance.
        if (!close(c, flow, without))
            return false;
        absorbed = true;
        top = flow.contentTop;
    }
    PrLayoutUnit floor = clears != 0 ? layoutExclusionsClearance(c.containing, clears, with) : kLayoutOffsetNone;
    if (!absorbed && floor != kLayoutOffsetNone && with.raw <= floor.raw) {
        // Its position is not past the floats it clears, so the child has clearance.
        if (collapsing(flow) && !close(c, flow, without))
            return false;
        absorbed = true;
    }
    if (!absorbed && collapsing(flow)) {
        if (c.chain.resolved != kLayoutOffsetNone && c.chain.resolved == without && without != with) {
            // This is a restarted layout, because the first layout found that the child did not fit beside the
            // adjoining floats with its margin.
            if (!close(c, flow, without))
                return false;
            absorbed = true;
        } else {
            // Its margin collapses into the margins of the container, and the child starts there.
            flow.pending += marginStart;
            if (!close(c, flow, with))
                return false;
        }
        top = flow.contentTop;
    }
    if (floor != kLayoutOffsetNone)
        top = layoutUnitMax(top, floor);
    // A child that holds outside markers on its first line is laid out with them, in a space of its own.
    LayoutSpace marked{};
    const LayoutSpace* content = c.content;
    if (!layoutLineExtentIsEmpty(markerFor(c, flow))) {
        marked = *c.content;
        marked.marker = markerFor(c, flow);
        content = &marked;
    }
    LayoutAvoider placed = layoutAvoiderPlace(state, child, runLast, *content, c.containing, top, e.margin);
    if (adjoining != 0 && !absorbed && c.chain.resolved != kLayoutOffsetNone && placed.top != top && without != with) {
        // The child does not fit beside the floats at the position its margin put them, so the margins resolve without
        // its margin.
        layoutFragmentRelease(placed.result.fragment);
        stop(c, flow, without);
        return false;
    }
    PR_ASSERT(flow.edge == Edge_Closed);
    const LayoutResult& result = placed.result;
    LayoutLogicalSize size = layoutLogicalSize(mode, result.fragment->extent);
    LayoutResult broken{};
    // The child, or content in flow in it that overflows it, crosses the end of the fragmentainer.
    bool overflows = false;
    if (c.frag != nullptr) {
        PrLayoutUnit reach = size.blockSize;
        if (breaksOverflow(c))
            reach = layoutUnitMax(reach, layoutPassedBlockReach(state.tree, result.fragment, mode));
        overflows = placed.top + reach > c.frag->fragmentainer.end;
    }
    bool atTop = c.frag != nullptr && c.frag->fragmentainer.atTop && !c.frag->placedAny;
    // A clamp never falls inside an independent formatting context (css-overflow-4/#line-clamp-containers).
    bool clamp = c.frag != nullptr && c.frag->fragmentainer.kind == LayoutFragmentainerKind_Clamp;
    PrLayoutStyleIndex childStyle = layoutTreeNode(state.tree, child).style;
    bool independent =
        clamp && layoutEstablishesContext(state.tree, child, layoutBoxStyle(state.styles, childStyle), c.children);
    bool breakable = c.frag != nullptr && runLast == kPrLayoutNodeNone && !independent &&
        !layoutIsMonolithic(state.tree, child, mode) &&
        (atTop || !layoutAvoidsBreakInside(state.tree, child, c.frag->fragmentainer.kind));
    // A forced break inside the child is looked for, through its subtree, only if nothing else breaks it.
    bool forced = breakable && !overflows && c.frag->childResume == nullptr &&
        layoutHasForcedBreakInside(state.tree, child, c.frag->fragmentainer.kind);
    if (breakable && (overflows || forced || c.frag->childResume != nullptr)) {
        // A box that establishes a formatting context of its own breaks inside if it does not fit, or if a break is
        // forced inside it. It is laid out again in the fragmentainer: a block container in its flow, a table between
        // its rows (layout_table.h), a flex or grid container between its lines or rows, and a multi-column container
        // between its rows of columns.
        LayoutFragmentainer childFrag = layoutFragmentainerMoved(c.frag->fragmentainer, placed.top, atTop,
            atTop || (c.frag->fragmentainer.flowAtTop && !c.frag->placedFlow && placed.top == flow.contentTop));
        LayoutSpace fragmented = *content;
        LayoutFragmentation fragmentation{
            .fragmentainer = &childFrag,
            .resume = c.frag->childResume,
            .resumesParallel = breaksOverflow(c),
        };
        fragmented.fragmentation = &fragmentation;
        broken = runLast == kPrLayoutNodeNone ? layoutBlockFragmented(state, child, fragmented) : LayoutResult{};
        if (broken.fragment != nullptr) {
            layoutFragmentRelease(placed.result.fragment);
            placed.result = broken;
            size = layoutLogicalSize(mode, broken.fragment->extent);
        }
    }
    bool relaxed = false;
    if (c.frag != nullptr && placed.result.token != nullptr && placed.result.token->atStart && !atTop && breakable &&
            breakBeforeViolates(state, c, child)) {
        // The child placed none of its content here, but a break before it would violate the values that avoid it, as a
        // break inside it would. It is laid out again as with nothing before it, to break inside instead, against the
        // values that avoid that (css-break-3/#unforced-breaks). If it then neither breaks inside nor fits, it goes on
        // to the next fragmentainer as before.
        LayoutFragmentainer childFrag = layoutFragmentainerMoved(c.frag->fragmentainer, placed.top, true, true);
        LayoutSpace fragmented = *content;
        LayoutFragmentation fragmentation{
            .fragmentainer = &childFrag,
            .resume = c.frag->childResume,
            .resumesParallel = breaksOverflow(c),
        };
        fragmented.fragmentation = &fragmentation;
        layoutFragmentRelease(placed.result.fragment);
        layoutBreakTokenRelease(placed.result.token);
        placed.result = layoutBlockFragmented(state, child, fragmented);
        size = layoutLogicalSize(mode, placed.result.fragment->extent);
        relaxed = true;
    }
    if (c.frag != nullptr && placed.result.token != nullptr && !atTop &&
            (placed.result.token->atStart || (relaxed && placed.result.token->lastResort))) {
        // The child placed none of its content here, so it goes to the next fragmentainer whole.
        layoutFragmentRelease(placed.result.fragment);
        layoutBreakTokenRelease(placed.result.token);
        pushBefore(state, c, child);
        return false;
    }
    // A child that ends here, though its content goes on past the end, is placed as one that ends here, and its content
    // resumes in parallel with its siblings (css-break-4/#parallel-flows).
    LayoutBreakToken* parallel = nullptr;
    if (c.frag != nullptr && placed.result.token != nullptr && placed.result.token->overflowed) {
        parallel = const_cast<LayoutBreakToken*>(placed.result.token);
        placed.result.token = nullptr;
    }
    if (c.frag != nullptr && placed.result.token != nullptr) {
        c.frag->placedAny = true;
        c.frag->placedFlow = true;
    } else if (c.frag != nullptr) {
        // A box that avoids floats is monolithic in a fragmentation context, and goes to the next fragmentainer if it
        // does not fit, unless nothing comes before it in this one.
        if (placed.top + size.blockSize > c.frag->fragmentainer.end && !atTop) {
            state.fragmentShortage =
                layoutUnitMin(state.fragmentShortage, placed.top + size.blockSize - c.frag->fragmentainer.end);
            layoutFragmentRelease(result.fragment);
            layoutBreakTokenRelease(parallel);
            pushBefore(state, c, child);
            return false;
        }
        if (parallel != nullptr)
            addParallel(c, parallel);
        placedBlock(state, c, child, result.fragment);
    }
    PrLayoutUnit offset = placed.top - flow.contentTop;
    LayoutLogicalOffset at{
        layoutInlineStartFromLeft(c.containing, mode.direction, placed.left, size.inlineSize), offset,
    };
    flow.cursor = offset + size.blockSize;
    flow.pending = result.end;
    flow.content = true;
    flow.sealed = false;
    pushChild(state, c, flow, result, at, layoutRelativeOffset(state.styles, box, *c.content));
    if (result.token != nullptr) {
        breakAt(state, c, child, result.token, false, LayoutBreakSide_Any);
        return false;
    }
    return true;
}

// Lays out segment `segment` of `run` as an inline formatting context. It is either alone, as the content of the
// container, or in an anonymous block box among block-level children (css-display-4/#anonymous).
PR_NOINLINE void inlineSegment(LayoutState& state, Container& c, Flow& flow, LayoutInlineRun& run, uint32_t segment,
        bool alone, bool firstFormatted, LayoutNodeIndex first) {
    PrLayoutUnit end = nextEdge(c, flow);
    const LayoutLineStart* resume = nullptr;
    if (c.frag != nullptr && c.frag->lineResume != nullptr && c.frag->lineResume->segment == segment) {
        resume = &c.frag->lineResume->line;
        firstFormatted = false;
        c.frag->lineResume = nullptr;
    }
    LayoutInlineBfc bfc{
        .containing = c.containing,
        .top = end,
        .topFinal = true,
        .mayResolve = true,
        .firstFormatted = firstFormatted,
        .marker = markerFor(c, flow),
        .reuses = alone && !c.inContext,
        .resume = resume,
    };
    if (c.frag != nullptr) {
        bfc.limit = c.frag->fragmentainer.end;
        bfc.fragmentainer = &c.frag->fragmentainer;
        bfc.atTop = c.frag->fragmentainer.atTop && !c.frag->placedAny;
        bfc.flowAtTop = c.frag->fragmentainer.flowAtTop && !c.frag->placedFlow;
        // A clamp keeps no lines together (css-overflow-4/#max-lines).
        const PrLayoutFontStyle& font = layoutFontStyle(state.styles, layoutTreeNode(state.tree, c.node).style);
        bool clamp = c.frag->fragmentainer.kind == LayoutFragmentainerKind_Clamp;
        bfc.orphans = clamp ? uint8_t(1) : font.orphans;
        bfc.widows = clamp ? uint8_t(1) : font.widows;
    }
    if (flow.edge == Edge_Open) {
        // Its first line would resolve the margins of the container, either there or at the floor it clears.
        bfc.top = layoutMarginChainResolve(c.chain, end, false).top;
        bfc.topFinal = false;
        bfc.mayResolve = (c.chain.adjoining | flow.unplaced) == 0;
    } else if (flow.edge == Edge_Located) {
        bfc.top = flow.contentTop;
    }
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    uint32_t mark = children.count;
    LayoutInlineResult lines = layoutInlineSegment(state, run, segment, bfc);
    if (c.frag != nullptr && lines.broken) {
        // The lines of the segment continue in the next fragmentainer, from the line that did not fit.
        breakAt(state, c, first, nullptr, false, LayoutBreakSide_Any);
        c.frag->tokenOut->inLine = true;
        c.frag->tokenOut->line = lines.breakAt;
        c.frag->tokenOut->segment = segment;
        c.frag->tokenOut->page = c.frag->page;
    }
    if (c.frag != nullptr && lines.hasLines) {
        c.frag->placedAny = true;
        c.frag->placedFlow = true;
    }
    if (lines.stopped) {
        bool located = locate(c, flow, end);
        PR_ASSERT(!located);
        (void)located;
        return;
    }
    flow.unplaced = LayoutLineSides(flow.unplaced | lines.unplaced);
    if (collapsing(flow))
        flow.adjoining = LayoutLineSides(flow.adjoining | lines.unplaced | lines.placed);
    if (alone) {
        if (lines.hasLines) {
            if (collapsing(flow) && !close(c, flow, end)) {
                PR_ASSERT(false);
                return;
            }
            flow.content = true;
            flow.cursor = lines.blockSize;
            if (lines.hasBaselines) {
                flow.first = lineBaseline(c, c.origin.blockOffset + lines.firstBaseline);
                flow.last = lineBaseline(c, c.origin.blockOffset + lines.lastBaseline);
            }
        }
        for (uint32_t i = mark; i < children.count; ++i)
            children.data[i].offset += c.origin;
        return;
    }
    if (children.count == mark)
        return;
    LayoutFragment* anonymous = layoutFragmentBuild(children, mark, LayoutFragmentKind_Box, kPrLayoutNodeNone,
        c.content->mode, LayoutLogicalSize{c.content->containing.inlineSize, lines.blockSize});
    ++state.stats->boxFragmentsMade;
    layoutFragmentSetOverflow(state.tree, anonymous);
    LayoutResult result{};
    result.fragment = anonymous;
    if (lines.hasBaselines) {
        result.flags |= LayoutResultFlag_FirstBaseline | LayoutResultFlag_LastBaseline;
        layoutFragmentSetBaselines(anonymous, layoutBaselineAt(lines.firstBaseline, c.children.font),
            layoutBaselineAt(lines.lastBaseline, c.children.font));
    }
    if (!lines.hasLines)
        result.flags |= LayoutResultFlag_CollapsedThrough;
    if (!placeBlock(state, c, flow, result, kLayoutLogicalOffsetZero))
        layoutFragmentRelease(anonymous);
}

// Wraps the block-level box `block`, the last of the scratch children, in fragments for the inline boxes around it up
// to the container (CSS2/#anonymous-block-level), innermost first. Each fragment is a row that spans the content box of
// the container, is as tall as the border box of the block, and paints nothing.
//
// The block keeps its position, and keeps its relative offset within the rows. The rows sit where the border box of the
// block would be without that offset. Each row is moved by the relative offset of its inline box, together with the row
// around it (CSS2/#relative-positioning). Each row reaches as far as what it holds.
PR_NOINLINE void wrapInRows(LayoutState& state, const Container& c, uint32_t block, const PrLayoutBoxStyle& box) {
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    LayoutLogicalChild placed = children.last();
    children.pop();
    LayoutMode mode = c.content->mode;
    LayoutLogicalOffset relative = layoutRelativeOffset(state.styles, box, *c.content);
    LayoutLogicalOffset row{c.origin.inlineOffset, placed.offset.blockOffset - relative.blockOffset};
    LayoutLogicalSize size{
        c.content->containing.inlineSize,
        layoutLogicalSize(mode, placed.fragment->extent).blockSize,
    };
    LayoutLogicalChild inner{placed.fragment, placed.offset - row};
    for (uint32_t at = layoutTreeNode(state.tree, block).parent; at != c.node; at =
            layoutTreeNode(state.tree, at).parent) {
        children.push(inner);
        LayoutFragment* around = layoutFragmentBuild(children, children.count - 1, LayoutFragmentKind_Around, at, mode, size);
        layoutFragmentSetOverflow(state.tree, around);
        const PrLayoutBoxStyle& inlineBox = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, at).style);
        inner = LayoutLogicalChild{around, layoutRelativeOffset(state.styles, inlineBox, *c.content)};
    }
    children.push(LayoutLogicalChild{inner.fragment, row + inner.offset});
}

// In a fragmentation context, returns true if the break values force a break between the sibling placed last and the
// block-level box `box`, or an anonymous block box if it is none. Sets `*side` to the side of the spread that the break
// goes to.
bool forcesBreak(LayoutState& state, const Container& c, LayoutNodeIndex box, LayoutBreakSide* side) {
    if ((c.frag->lastBlock == kPrLayoutNodeNone && !c.frag->afterAnonymous) ||
            (!c.frag->placedAny && c.frag->fragmentainer.atTop))
        return false;
    return layoutBreakBetween(state.tree, c.frag->lastBlock, box, c.frag->fragmentainer.kind, c.frag->page, side) ==
        LayoutBreakAsk_Force;
}

// In a fragmentation context, ends the content in this fragmentainer before `child` and returns true if the break
// values force a break between it and the sibling before it.
bool forcedBefore(LayoutState& state, Container& c, uint32_t child) {
    LayoutBreakSide side = LayoutBreakSide_Any;
    LayoutNodeIndex box = layoutChildKindIsBlock(layoutChildKind(state.tree, child)) ? child : kPrLayoutNodeNone;
    if (!forcesBreak(state, c, box, &side))
        return false;
    breakAt(state, c, child, nullptr, true, side);
    return true;
}

// In a fragmentation context, ends the content in this fragmentainer before segment `segment` of the run that starts at
// the child `first`, and returns true, if the break values force a break between it and the block before it.
bool forcedBeforeSegment(LayoutState& state, Container& c, const LayoutInlineRun& run, uint32_t segment, uint32_t first) {
    LayoutBreakSide side = LayoutBreakSide_Any;
    if (!forcesBreak(state, c, kPrLayoutNodeNone, &side))
        return false;
    breakAt(state, c, first, nullptr, true, side);
    LayoutBreakToken* token = c.frag->tokenOut;
    token->inLine = true;
    token->line = layoutInlineSegmentStart(run, segment);
    token->segment = segment;
    return true;
}

// In a fragmentation context, ends the content in this fragmentainer before `child` and returns true if the container
// rewinds to the break before it.
bool stopsBefore(LayoutState& state, Container& c, uint32_t child) {
    if (child != c.frag->stopBefore)
        return false;
    breakAt(state, c, child, nullptr, false, LayoutBreakSide_Any);
    return true;
}

// Lays out the run of inline-level children from `first` through `last`. Each segment of the run is laid out as an
// inline formatting context. Between segments, the block-level boxes in flow inside its inline boxes are laid out as
// block-level children wrapped in the rows of their inline boxes (CSS2/#anonymous-block-level). A run with one segment
// is alone if `alone` says so. In a fragmentation context, a segment with content is an anonymous block box among those
// blocks, which breaks fall between as between siblings.
PR_NOINLINE void inlineChildren(LayoutState& state, Container& c, Flow& flow, uint32_t first, uint32_t last, bool alone) {
    LayoutInlineRun run = layoutInlineBegin(state, c.node, first, last, *c.content);
    uint32_t segments = layoutInlineSegmentCount(run);
    uint32_t from = c.frag != nullptr && c.frag->lineResume != nullptr ? c.frag->lineResume->segment : 0;
    // A run that resumes at a block between its segments resumes that block, and the segments after it.
    bool atBlock = c.frag != nullptr && c.frag->lineResume != nullptr && c.frag->lineResume->atBlock;
    if (atBlock)
        c.frag->lineResume = nullptr;
    for (uint32_t k = from; k < segments && flow.edge != Edge_Stopped && !ended(c); ++k) {
        bool anonymous = c.frag != nullptr && !atBlock && layoutInlineSegmentHasContent(run, k);
        if (anonymous && k > 0 && (c.frag->lineResume == nullptr || c.frag->lineResume->segment != k) &&
                forcedBeforeSegment(state, c, run, k, first))
            break;
        if (!atBlock)
            inlineSegment(state, c, flow, run, k, alone && segments == 1, k == 0 && !flow.blocks, first);
        if (anonymous) {
            c.frag->lastBlock = kPrLayoutNodeNone;
            c.frag->afterAnonymous = true;
        }
        if (k + 1 == segments || flow.edge == Edge_Stopped || ended(c))
            continue;
        uint32_t block = layoutInlineBlockAfter(run, k);
        const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, block).style);
        flow.blocks = true;
        // Only the block that the run resumes at resumes from a token.
        if (c.frag != nullptr && !atBlock) {
            c.frag->childResume = nullptr;
            c.frag->truncates = false;
        }
        // A break goes before the block as before a block-level sibling, if the break values force it or the container
        // rewinds to it.
        bool resumes = atBlock;
        atBlock = false;
        bool placed = false;
        if (c.frag == nullptr || resumes || !(stopsBefore(state, c, block) || forcedBefore(state, c, block))) {
            if (layoutAvoidsFloats(state.tree, block, box, c.children))
                placed = avoiderChild(state, c, flow, block, box);
            else if (c.frag != nullptr)
                placed = fragmentedChild(state, c, flow, block, box);
            else
                placed = flowChild<false>(state, c, flow, block, box);
        }
        LayoutBreakToken* token = c.frag != nullptr ? c.frag->tokenOut : nullptr;
        if (token != nullptr && token->child == block) {
            // A break before the block or inside it is a break in the run, which resumes at the block. A block that
            // breaks inside has a fragment here, if only of its block-start edges.
            bool brokeInside = token->childToken != nullptr;
            token->child = first;
            token->inLine = true;
            token->atBlock = true;
            token->segment = k;
            if (brokeInside)
                wrapInRows(state, c, block, box);
        } else if (placed) {
            wrapInRows(state, c, block, box);
        }
    }
    layoutInlineEnd(state, run);
}

// Lays out again, at the top of the content of `c`, the children whose content went on past the end of the
// fragmentainer before, each from its token in `parallel`. Each is a parallel flow: its box ended before, so it takes
// no room from what follows it, which starts at the top as well, as if nothing came before it
// (css-break-4/#parallel-flows). A child whose content goes on past this fragmentainer too is recorded again: a child
// whose box ended before ends here as well, so none breaks or goes on whole, and the container's own break stays for
// what follows them. Stops if the layout of the container stops.
void resumeParallel(LayoutState& state, Container& c, Flow& flow, const LayoutBreakToken* parallel) {
    Flow start = flow;
    bool placedAny = c.frag->placedAny;
    bool placedFlow = c.frag->placedFlow;
    for (const LayoutBreakToken* k = parallel; k != nullptr; k = k->sibling) {
        flow = start;
        c.frag->placedAny = placedAny;
        c.frag->placedFlow = placedFlow;
        c.frag->childResume = k;
        c.frag->truncates = true;
        const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, k->node).style);
        if (layoutAvoidsFloats(state.tree, k->node, box, c.children))
            avoiderChild(state, c, flow, k->node, box);
        else
            fragmentedChild(state, c, flow, k->node, box);
        if (flow.edge == Edge_Stopped)
            return;
        PR_ASSERT(c.frag->tokenOut == nullptr && !c.frag->rewinds);
    }
    flow = start;
    c.frag->placedAny = placedAny;
    c.frag->placedFlow = placedFlow;
    c.frag->lastBlock = kPrLayoutNodeNone;
    c.frag->lastAllowed = kPrLayoutNodeNone;
    c.frag->childResume = nullptr;
    c.frag->truncates = false;
}

// In a fragmentation context, returns true if the content reaches `child` in this fragmentainer: the children before
// the one that the content resumes from are in earlier fragmentainers, and none follows the break that ends the content
// in this one. Sets what the child resumes from.
bool reachesChild(Container& c, const Flow& flow, uint32_t child) {
    if (c.frag->tokenOut != nullptr || flow.edge == Edge_Stopped)
        return false;
    c.frag->childResume = nullptr;
    c.frag->truncates = false;
    if (!c.frag->resumed) {
        if (child != c.frag->resume->child)
            return false;
        c.frag->resumed = true;
        c.frag->childResume = c.frag->resume->childToken;
        c.frag->truncates = c.frag->childResume == nullptr && !c.frag->resume->forced;
        if (c.frag->resume->inLine)
            c.frag->lineResume = c.frag->resume;
    }
    return true;
}

// In a fragmentation context, ends the content in this fragmentainer before `child` and returns true if a break is
// forced between the float `floated` and the sibling placed before it: a float and an adjacent box in flow are siblings
// that a break may fall between (css-break-4/#possible-breaks), forced by the break-after of the one or the
// break-before of the other (css-break-4/#forced-breaks). `child` is the float, or starts the run of inline content
// that holds it, which generates no box. The break takes the float and what follows it to the next fragmentainer, on
// the side of the spread that it asks for.
bool forcedBeforeFloat(LayoutState& state, Container& c, uint32_t child, LayoutNodeIndex floated) {
    if ((c.frag->lastBlock == kPrLayoutNodeNone && !c.frag->afterAnonymous) ||
            (!c.frag->placedAny && c.frag->fragmentainer.atTop))
        return false;
    LayoutFragmentainerKind kind = c.frag->fragmentainer.kind;
    LayoutBreakSide afterSide = LayoutBreakSide_Any;
    LayoutBreakSide beforeSide = LayoutBreakSide_Any;
    bool after = c.frag->lastBlock != kPrLayoutNodeNone &&
        layoutBreakAfter(state.tree, c.frag->lastBlock, kind, &afterSide) == LayoutBreakAsk_Force;
    bool before = layoutFloatForcesBreak(state.tree, floated, kind, &beforeSide);
    if (!after && !before)
        return false;
    breakAt(state, c, child, nullptr, true, beforeSide != LayoutBreakSide_Any ? beforeSide : afterSide);
    return true;
}

// In a fragmentation context, returns true if the block-level child `child`, styled by `box`, is laid out in this
// fragmentainer, and otherwise ends the content before it if a break goes there.
PR_NOINLINE bool fragmentedBlockStarts(LayoutState& state, Container& c, const Flow& flow, uint32_t child,
        const PrLayoutBoxStyle& box) {
    if (!reachesChild(c, flow, child) || stopsBefore(state, c, child))
        return false;
    if (layoutPositionIsOutOfFlow(box.position))
        return true;
    if (box.floating != PrLayoutFloat_None)
        return !forcedBeforeFloat(state, c, child, child);
    return !forcedBefore(state, c, child);
}

// In a fragmentation context, returns true if the run of inline content from `first` to `last` is laid out in this
// fragmentainer, and otherwise ends the content before it if a break goes there. Sets `*anonymous` if the run is an
// anonymous block box among block-level siblings, which a break may fall before or after.
PR_NOINLINE bool fragmentedInlinesStart(LayoutState& state, Container& c, const Flow& flow, uint32_t first,
        uint32_t last, bool alone, bool* anonymous) {
    if (!reachesChild(c, flow, first))
        return false;
    *anonymous = !alone && layoutRunGeneratesBox(state.tree, c.node, first, last);
    if (c.frag->lastBlock == kPrLayoutNodeNone || c.frag->lineResume != nullptr)
        return true;
    if (*anonymous)
        return !forcedBefore(state, c, first);
    // A run of floats among white space that collapses away is no box, and its floats follow the box before it.
    if (alone)
        return true;
    LayoutNodeIndex floated = layoutRunFirstFloat(state.tree, first, last);
    return floated == kPrLayoutNodeNone || !forcedBeforeFloat(state, c, first, floated);
}

// Lays out the children of the container and appends their fragments to the scratch children, until all are laid out or
// the layout stops. `kFragmented` is true in a fragmentation context, and the loop outside one does no work of it.
template <bool kFragmented>
void layoutChildrenIn(LayoutState& state, Container& c, Flow& flow) {
    auto blocks = [&](uint32_t child, const PrLayoutBoxStyle& box) {
        if (kFragmented && !fragmentedBlockStarts(state, c, flow, child, box))
            return;
        if (layoutPositionIsOutOfFlow(box.position)) {
            if (flow.edge != Edge_Stopped)
                outOfFlowChild(state, c, flow, child);
            return;
        }
        if (box.floating == PrLayoutFloat_None)
            flow.blocks = true;
        if (flow.edge == Edge_Stopped)
            return;
        if (box.floating != PrLayoutFloat_None)
            floatChild(state, c, flow, child, box);
        else if (layoutAvoidsFloats(state.tree, child, box, c.children))
            avoiderChild(state, c, flow, child, box);
        else
            flowChild<kFragmented>(state, c, flow, child, box);
    };
    // A run of inline content among block-level boxes is an anonymous block box, which is a sibling between which and
    // its neighbors breaks fall, unless its white space collapses away.
    auto inlines = [&](uint32_t first, uint32_t last, bool alone) {
        bool anonymous = false;
        if (kFragmented && !fragmentedInlinesStart(state, c, flow, first, last, alone, &anonymous))
            return;
        if (flow.edge != Edge_Stopped)
            inlineChildren(state, c, flow, first, last, alone);
        if (anonymous) {
            c.frag->lastBlock = kPrLayoutNodeNone;
            c.frag->afterAnonymous = true;
        }
    };
    // An anonymous table is a block-level box that avoids floats.
    auto tables = [&](uint32_t first, uint32_t last) {
        if (kFragmented && (!reachesChild(c, flow, first) || stopsBefore(state, c, first)))
            return;
        flow.blocks = true;
        if (flow.edge != Edge_Stopped)
            avoiderChild(state, c, flow, first, layoutAnonymousTableStyle(), last);
    };
    if (c.runFirst != kPrLayoutNodeNone)
        layoutEachChildIn(state.tree, c.runFirst, c.runLast, blocks, inlines, tables);
    else
        layoutEachChild(state.tree, c.node, blocks, inlines, tables);
}

// Lays out the children of the container, as layoutChildrenIn does in its context.
void layoutChildren(LayoutState& state, Container& c, Flow& flow) {
    if (c.frag != nullptr)
        layoutChildrenIn<true>(state, c, flow);
    else
        layoutChildrenIn<false>(state, c, flow);
}

// ---------------------------------------------------------------------------------------------------------------------
// Outside markers

// The outside marker of a list item, laid out apart from the item's flow (PrLayoutDisplay_Marker).
struct Marker {
    const LayoutFragment* PR_NULLABLE fragment; // a reference that the item holds; null if it has no marker
    PrLayoutUnit baseline;                      // its alphabetic baseline from the block-start edge of its border box
    PrLayoutUnit inlineEnd;                     // its inline-end margin
    LayoutLineExtent extent;                    // its margin box about that baseline, in the frame of a line
};

// Lays out the outside marker `node` of the container in the content box of the container, as an atomic inline is laid
// out. A marker with no baseline has the line-under edge of its margin box as its baseline (CSS2/#leading).
PR_NOINLINE Marker layOutMarker(LayoutState& state, const Container& c, LayoutNodeIndex node) {
    LayoutMode mode = c.content->mode;
    const PrLayoutBoxStyle& box = layoutBoxStyle(state.styles, layoutTreeNode(state.tree, node).style);
    LayoutEdges e = layoutEdgesFromBox(state.styles, layoutLogicalBox(box, mode), c.content->containing.inlineSize);
    LayoutResult result = layoutBlock(state, node, *c.content);
    PrLayoutUnit blockSize = layoutLogicalSize(mode, result.fragment->extent).blockSize;
    bool overIsStart = layoutLineOverIsBlockStart(mode);
    LayoutBaseline first = layoutFragmentBaseline(result.fragment, LayoutBaselineEdge_First);
    Marker marker{.fragment = result.fragment, .inlineEnd = e.margin[LayoutSide_InlineEnd]};
    if (first.present)
        marker.baseline = first.offset;
    else if (overIsStart)
        marker.baseline = blockSize + e.margin[LayoutSide_BlockEnd];
    else
        marker.baseline = kLayoutUnitZero - e.margin[LayoutSide_BlockStart];
    PrLayoutUnit before = marker.baseline + e.margin[LayoutSide_BlockStart];
    PrLayoutUnit after = blockSize - marker.baseline + e.margin[LayoutSide_BlockEnd];
    marker.extent = overIsStart ? LayoutLineExtent{before, after} : LayoutLineExtent{after, before};
    return marker;
}

// Returns the extent of a line that holds only the outside markers of the container: the strut of its text, with the
// markers aligned on its alphabetic baseline, as layoutLines aligns them. Sets `*alphabetic` to that baseline from the
// block-start edge of the line.
LayoutLineExtent markerLineOf(LayoutState& state, const Container& c, PrLayoutUnit* alphabetic) {
    PrLayoutStyleIndex style = layoutTreeNode(state.tree, c.node).style;
    LayoutLineExtent extent = layoutTextExtent(state, style);
    PrLayoutUnit dominant = layoutDominantOffset(state, style);
    layoutLineExtend(extent, LayoutLineExtent{c.marker.above + dominant, c.marker.below - dominant});
    *alphabetic = layoutLineOverIsBlockStart(c.content->mode) ? extent.above - dominant : extent.below + dominant;
    return extent;
}

// Lays out a line for the outside markers of a list item that has no in-flow content: no block-level box in flow, and
// no line. The line resolves the margins before it, as any line does, and gives the flow its baselines. Its floats stay
// where they are. The layout of the container may stop where the margins resolve.
PR_NOINLINE void markerLine(LayoutState& state, const Container& c, Flow& flow) {
    if (collapsing(flow) && !close(c, flow, nextEdge(c, flow)))
        return;
    PrLayoutUnit alphabetic = kLayoutUnitZero;
    LayoutLineExtent extent = markerLineOf(state, c, &alphabetic);
    PrLayoutUnit top = flow.cursor + layoutStrutSize(flow.pending);
    flow.pending = LayoutStrut{};
    flow.cursor = top + extent.above + extent.below;
    flow.content = true;
    flow.first = lineBaseline(c, c.origin.blockOffset + top + alphabetic);
    flow.last = flow.first;
}

// Puts the outside marker of the container among the scratch children from `mark`, first, with its baseline on `first`,
// the first baseline of the container's flow. A container with no first baseline puts it as if on a line at the
// block-start edge of its content box.
//
// Its inline-end margin edge is at the inline-start edge of the border box, moved by as far as the floats placed before
// the container, the first `floats` of the context's, push a line at the marker past the content box's start. A list
// beside a float so keeps its markers beside its lines. The floats in the container do not move the marker.
void placeMarker(LayoutState& state, const Container& c, const Flow& flow, const Marker& marker,
        const LayoutBaseline& first, uint32_t floats, uint32_t mark) {
    PrLayoutUnit baseline = first.offset;
    if (!first.present) {
        PrLayoutUnit alphabetic = kLayoutUnitZero;
        markerLineOf(state, c, &alphabetic);
        baseline = c.origin.blockOffset + alphabetic;
    }
    LayoutMode mode = c.content->mode;
    LayoutLogicalSize size = layoutLogicalSize(mode, marker.fragment->extent);
    LayoutLogicalOffset at{kLayoutUnitZero - size.inlineSize - marker.inlineEnd, baseline - marker.baseline};
    if (c.inContext && flow.edge != Edge_Open && floats != 0) {
        LayoutSpan span = layoutExclusionsAvailableAmong(c.containing, flow.top + at.blockOffset, size.blockSize, floats);
        PrLayoutUnit moved;
        if (mode.direction == PrTextDirection_Ltr)
            moved = span.left - c.containing.lineLeft;
        else
            moved = c.containing.lineRight - span.right;
        at.inlineOffset += layoutUnitMax(kLayoutUnitZero, moved);
    }
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    children.push(LayoutLogicalChild{});
    for (uint32_t i = children.count - 1; i > mark; --i)
        children.data[i] = children.data[i - 1];
    children.data[mark] = LayoutLogicalChild{marker.fragment, at};
}

// The end of the content of a container, once its children are laid out.
struct Ending {
    PrLayoutUnit contentBlock;      // the end of its in-flow content in its content box
    PrLayoutUnit blockSize;         // the block size of its border box, clamped
    bool collapsedThrough;
};

// Returns the lowest block-end edge of the floats of the context that `c` is the root of, in this fragmentainer. A
// float that breaks or goes on whole keeps its exclusion past the fragmentainer's end, which the content after it
// clears, but what lies past the end is in the fragmentainers after this one.
PrLayoutUnit lowestHere(const Container& c) {
    const LayoutExclusions& exclusions = *c.containing.exclusions;
    PrLayoutUnit lowest = exclusions.mark.lowestAll;
    if (c.frag == nullptr || exclusions.broken.count == 0 || lowest <= c.frag->fragmentainer.end)
        return lowest;
    PrLayoutUnit end = c.frag->fragmentainer.end;
    lowest = kLayoutOffsetNone;
    for (uint32_t i = 0; i < exclusions.floats.count; ++i) {
        PrLayoutUnit bottom = exclusions.floats.data[i].bottom;
        for (uint32_t b = 0; b < exclusions.broken.count; ++b) {
            if (exclusions.broken.data[b].exclusion == i)
                bottom = layoutUnitMin(bottom, end);
        }
        lowest = layoutUnitMax(lowest, bottom);
    }
    return lowest;
}

// Ends the content of the container. The pending margins either collapse through its block-end edge or stay inside. A
// context root grows to contain its floats (CSS2/#root-height). The shell's clamp then gives the block size
// (layoutContentBlockSize). If its margins still collapse, they resolve at its end, unless it collapses through, and
// its layout may stop there.
Ending endFlow(const LayoutState& state, const LayoutFlowInput& in, const Container& c, Flow& flow) {
    const LayoutBlockAxis& axis = in.axis;
    Ending ending{};
    ending.contentBlock = flow.cursor;
    if (flow.content && ended(c) && layoutBreakTruncatesMargins(c.frag->fragmentainer.kind)) {
        // The margins pending adjoin the break that ends the content here, and are truncated
        // (css-break-4/#break-margins).
        flow.pending = LayoutStrut{};
    } else if (flow.content && c.endCollapses && !flow.sealed) {
        // The margins pending collapse through its block-end edge.
    } else if (!flow.content && c.startCollapses) {
        // The margins of the children it holds collapse through its block-start edge.
        flow.escaped += flow.pending;
        flow.pending = LayoutStrut{};
    } else {
        ending.contentBlock += layoutStrutSize(flow.pending);
    }
    bool fixed = layoutIsDefinite(axis.size);
    // The root of a context grows to hold its floats, except a line-clamp container up to its clamp point, whose floats
    // are clipped to it (css-overflow-4/#line-clamp-containers).
    PrLayoutUnit lowest = lowestHere(c);
    bool clamped = c.frag != nullptr && c.frag->fragmentainer.kind == LayoutFragmentainerKind_Clamp;
    if (!c.inContext && !clamped && (!fixed || axis.growsToContent) && lowest != kLayoutOffsetNone)
        ending.contentBlock = layoutUnitMax(ending.contentBlock, lowest);
    // A size from the box's aspect ratio grows to its content, which then ends before the margins that would collapse
    // through its block-end edge if its block size were auto.
    PrLayoutUnit contentSize = ending.contentBlock + axis.edges;
    PrLayoutUnit grown = c.contentEndCollapses ? flow.cursor + axis.edges : contentSize;
    ending.blockSize = layoutContentBlockSize(state.styles, *in.box, *in.sizing, axis, in.space->percentBlock,
        in.clamps, contentSize, grown);
    ending.collapsedThrough =
        !flow.content && c.startCollapses && c.endCollapses && ending.blockSize == kLayoutUnitZero;
    PrLayoutUnit end = layoutMarginChainEnd(c.chain, flow.escaped);
    if (ending.collapsedThrough) {
        // A box that collapses through and has clearance has its border box at the floor.
        if (c.clears && flow.edge == Edge_Open && layoutMarginChainResolve(c.chain, end, false).cleared)
            locate(c, flow, end);
    } else if (collapsing(flow)) {
        // The end of a box that does not collapse through resolves the margins that collapse with its own.
        if (locate(c, flow, end))
            flow.edge = Edge_Closed;
    }
    return ending;
}

// Returns a baseline of the flow with its set, read from the child that gave it, or from the flow's own record.
LayoutBaseline setOf(const FlowBaseline& flow, LayoutBaselineEdge edge) {
    if (flow.child != nullptr)
        return layoutBaselineMoved(layoutFragmentBaseline(flow.child, edge), flow.at);
    if (!flow.present)
        return LayoutBaseline{.source = kLayoutBaselineSynthesized};
    return layoutBaselineAt(flow.at, flow.source);
}

// Returns how far the content of the block container of `c` moves along its block axis. The content box is `free`
// larger than the content, whose block-end edge is at `contentEnd` from the block-start edge of the border box.
//
// A table cell moves its content by its vertical-align (css-tables-3/#row-layout), and so does a page-margin box, which
// has no row baseline (css-page-3/#page-properties). Bottom moves the content down by all of the free space, and middle
// by half of it. Baseline moves the content so that the cell's first baseline, `first`, lies on the baseline that the
// cell's row gives it. A cell that has no first baseline aligns the block-end edge of its content instead. An empty
// cell is not moved, because its table gives it no row baseline (layoutTableContent).
//
// Any other block container moves its content by its align-content (css-align-3/#align-block), but only if it
// establishes its own formatting context. A distributed alignment falls back to its single-subject alignment, and a
// baseline alignment falls back to start. Content that does not fit is not moved.
PR_NOINLINE PrLayoutUnit contentShift(const LayoutState& state, const Container& c, const LayoutSpace& space,
        const PrLayoutBoxStyle& box, PrLayoutUnit free, const LayoutBaseline& first, PrLayoutUnit contentEnd) {
    if (box.display == PrLayoutDisplay_TableCell || box.display == PrLayoutDisplay_PageMargin) {
        switch (layoutCellAlignFromBox(box)) {
            case LayoutCellAlign_Middle: return layoutUnitMax(kLayoutUnitZero, free / 2);
            case LayoutCellAlign_Bottom: return layoutUnitMax(kLayoutUnitZero, free);
            case LayoutCellAlign_Baseline: {
                const LayoutCellSpace* cell = layoutSpaceCell(space);
                if (cell == nullptr || !cell->aligned)
                    return kLayoutUnitZero;
                PrLayoutUnit own = first.present ? first.offset : contentEnd;
                return layoutUnitMax(kLayoutUnitZero, cell->baseline - own);
            }
            default: return kLayoutUnitZero;
        }
    }
    // A box in its parent's context has placed its floats there, where its content would leave them behind.
    if (c.runFirst != kPrLayoutNodeNone || c.inContext)
        return kLayoutUnitZero;
    const PrLayoutFlexStyle& flex = layoutFlexStyle(state.styles, layoutTreeNode(state.tree, c.node).style);
    // Content that overflows stays at the start, where it can be reached, unless the alignment is unsafe.
    if (free <= kLayoutUnitZero && (flex.alignContent & PrLayoutAlignmentFlag_Unsafe) == 0)
        return kLayoutUnitZero;
    switch (PrLayoutAlignment(flex.alignContent & kPrLayoutAlignmentValueMask)) {
        case PrLayoutAlignment_Center:
        case PrLayoutAlignment_SpaceAround:
        case PrLayoutAlignment_SpaceEvenly: return free / 2;
        case PrLayoutAlignment_End:
        case PrLayoutAlignment_FlexEnd: return free;
        default: return kLayoutUnitZero;
    }
}

// Sets up the container `c`, whose content `input` lays out, in the fragmentation context of its space, with `breaks`
// for the state of its breaks. The children of a box in its parent's context are placed in the context's coordinates,
// and those of any other box from its content box. A box that resumes has no block-start edge in this fragmentainer,
// and its margins collapse with nothing before it.
PR_NOINLINE void beginFragmented(const LayoutState& state, Container& c, FlowBreaks& breaks, const LayoutFlowInput& input,
        const LayoutEdges& inner) {
    const LayoutFragmentation& fragmentation = *input.space->fragmentation;
    const LayoutFragmentainer& outer = *fragmentation.fragmentainer;
    breaks = FlowBreaks{
        .fragmentainer =
            c.inContext ? outer : layoutFragmentainerMoved(outer, c.origin.blockOffset, outer.atTop, outer.flowAtTop),
        .resume = fragmentation.resume,
        .resumed = fragmentation.resume == nullptr,
        .lastBlock = kPrLayoutNodeNone,
        .page = layoutUsedPage(state.tree, c.node),
        .lastAllowed = kPrLayoutNodeNone,
        .stopBefore = kPrLayoutNodeNone,
    };
    // A box that clones its edges at a break keeps room for its block-end border and padding in each fragmentainer
    // (css-break-4/#break-decoration).
    if (input.runFirst == kPrLayoutNodeNone &&
            layoutFragmentationStyle(state.styles, layoutTreeNode(state.tree, c.node).style).boxDecorationBreak ==
            PrLayoutBoxDecorationBreak_Clone)
        breaks.fragmentainer.end -= layoutEdgesContent(inner, LayoutSide_BlockEnd);
    c.frag = &breaks;
    if (fragmentation.resume != nullptr)
        c.startCollapses = false;
}

// In a fragmentation context, rewinds the container `c`, whose content ended in the fragmentainer with `ending`, to
// break before its last block-level child that a break may go before, if its block-end border and padding then cross
// the end. A break before those edges is the last that the box has when its content box ends with its content
// (css-break-4/#possible-breaks, class C), which a break between its children avoids (fragmentedEnd).
void keepWithEndEdges(LayoutState& state, Container& c, const Flow& flow, const Ending& ending,
        const LayoutFlowInput& input, const LayoutEdges& inner) {
    PrLayoutUnit edges = layoutEdgesContent(inner, LayoutSide_BlockEnd);
    if (c.frag->tokenOut != nullptr || c.frag->rewound || c.frag->lastAllowed == kPrLayoutNodeNone ||
            edges == kLayoutUnitZero || input.runFirst != kPrLayoutNodeNone || flow.edge == Edge_Open ||
            ending.blockSize > ending.contentBlock + input.axis.edges ||
            layoutFragmentationStyle(state.styles, layoutTreeNode(state.tree, c.node).style).boxDecorationBreak ==
            PrLayoutBoxDecorationBreak_Clone)
        return;
    PrLayoutUnit contentEnd = (c.inContext ? flow.contentTop : kLayoutUnitZero) + ending.contentBlock;
    PrLayoutUnit end = c.frag->fragmentainer.end;
    if (contentEnd > end || contentEnd + edges <= end)
        return;
    state.fragmentShortage = layoutUnitMin(state.fragmentShortage, contentEnd + edges - end);
    c.frag->stopBefore = c.frag->lastAllowed;
    c.frag->rewinds = true;
}

// Readies the container `c` in a fragmentation context to lay its children out again, from where its content resumes,
// for an attempt that `rewinding` says rewinds to an earlier break.
PR_NOINLINE void restartFragmented(Container& c, bool rewinding) {
    if (rewinding) {
        c.frag->rewinds = false;
        c.frag->rewound = true;
    }
    c.frag->lastAllowed = kPrLayoutNodeNone;
    layoutBreakTokenRelease(c.frag->tokenOut);
    c.frag->tokenOut = nullptr;
    layoutBreakTokenRelease(c.frag->parallelFirst);
    c.frag->parallelFirst = nullptr;
    c.frag->parallelLast = nullptr;
    c.frag->resumed = c.frag->resume == nullptr;
    c.frag->lineResume = nullptr;
    c.frag->placedAny = false;
    c.frag->placedFlow = false;
    c.frag->lastBlock = kPrLayoutNodeNone;
    c.frag->afterAnonymous = false;
}

} // namespace

LayoutFlowOutcome layoutFlowContent(LayoutState& state, const LayoutFlowInput& input) {
    const LayoutSpace& space = *input.space;
    const LayoutEdges& e = *input.outer;
    const LayoutEdges& inner = *input.inner;
    Container c{};
    c.node = input.node;
    c.runFirst = input.runFirst;
    c.runLast = input.runLast;
    c.children = input.children;
    c.content = input.content;
    c.edgeStart = layoutEdgesContent(inner, LayoutSide_BlockStart);
    c.origin = input.origin;
    PrLayoutUnit contentInline = c.content->containing.inlineSize;

    // A box that establishes a block formatting context keeps the margins of its children and its floats inside it
    // (CSS2/#block-formatting). For a box in flow in the context of its parent, the margins of its children collapse
    // with its own.
    PR_ASSERT((space.bfc != nullptr) == (input.reads != nullptr));
    LayoutExclusions exclusions;
    layoutExclusionsInit(exclusions);
    LayoutReads ownReads = layoutReadsBegin(exclusions);
    c.inContext = space.bfc != nullptr;
    if (c.inContext) {
        const LayoutBfc& bfc = *space.bfc;
        PrLayoutUnit left = layoutLineLeftFromInlineStart(bfc.containing, space.mode.direction,
            e.margin[LayoutSide_InlineStart], input.inlineSize);
        PrLayoutUnit lineLeftEdge = layoutEdgesContent(inner, layoutLineLeft(c.content->mode));
        c.containing = LayoutContainingBlock{
            bfc.containing.exclusions, input.reads, left + lineLeftEdge,
            left + lineLeftEdge + contentInline,
        };
        c.chain = bfc.chain;
        if (!c.chain.truncates)
            c.chain.strut += layoutStrut(e.margin[LayoutSide_BlockStart]);
        c.clears = input.box->clear != PrLayoutClear_None;
        c.startCollapses = c.edgeStart == kLayoutUnitZero;
        c.contentEndCollapses = layoutEdgesContent(inner, LayoutSide_BlockEnd) == kLayoutUnitZero;
        c.endCollapses = c.contentEndCollapses && (!layoutIsDefinite(input.axis.size) || input.axis.containedSize);
    } else {
        c.containing = LayoutContainingBlock{&exclusions, &ownReads, kLayoutUnitZero, contentInline};
        exclusions.clamp = input.clamp;
    }
    c.child.containing = c.containing;
    c.inFlow = *c.content;
    c.inFlow.bfc = &c.child;
    c.inFlow.fragmentation = nullptr;

    FlowBreaks breaks;
    if (space.fragmentation != nullptr)
        beginFragmented(state, c, breaks, input, inner);

    // A list item lays out its outside marker apart from its flow, and gives the marker to the first line of its flow,
    // along with the markers of its space.
    c.marker = space.marker;
    Marker marker{};
    if (input.marked && layoutSpaceResume(space) == nullptr) {
        LayoutNodeIndex markerNode = layoutNodeMarker(state.tree, input.node);
        if (markerNode != kPrLayoutNodeNone) {
            marker = layOutMarker(state, c, markerNode);
            layoutLineExtend(c.marker, marker.extent);
        }
    }

    // Lays out the children. If floats wait for their margins, they are laid out again once the margins resolve.
    RawArray<LayoutLogicalChild>& children = state.scratch->children;
    uint32_t mark = children.count;
    LayoutExclusionMark exclusionMark = c.containing.exclusions->mark;
    Flow flow{};
    Ending ending{};
    bool atTop = c.frag != nullptr && c.frag->fragmentainer.atTop;
    bool flowAtTop = c.frag != nullptr && c.frag->fragmentainer.flowAtTop;
    for (uint32_t attempt = 0;; ++attempt) {
        flow = startFlow(c);
        if (c.frag != nullptr) {
            // Block-start border and padding are monolithic. Where they cross the end of the fragmentainer, the content
            // after them is not at its top, and a break before the content is a break before the box, or past its edges
            // if nothing comes before it (css-break-4/#possible-breaks).
            bool crossed = c.frag->resume == nullptr && c.edgeStart > kLayoutUnitZero && flow.edge != Edge_Stopped &&
                flow.contentTop > c.frag->fragmentainer.end;
            c.frag->fragmentainer.atTop = atTop && !crossed;
            c.frag->fragmentainer.flowAtTop = flowAtTop && !crossed;
            c.frag->edgesCross = atTop && crossed;
        }
        if (flow.edge != Edge_Stopped && !c.inContext && c.frag != nullptr && c.frag->resume != nullptr &&
                c.frag->resume->floats != nullptr)
            resumeFloats(state, c, flow, c.frag->resume->floats);
        if (flow.edge != Edge_Stopped && c.frag != nullptr && c.frag->resume != nullptr && c.frag->resume->parallel != nullptr)
            resumeParallel(state, c, flow, c.frag->resume->parallel);
        // The block-start edges hold on to the first content, which they push past the end only as a last resort: the
        // fragmentation context grows to hold them together if it can. With nothing placed, the least shortage that the
        // content records is what its first content needs.
        bool edgesCross = c.frag != nullptr && c.frag->edgesCross;
        PrLayoutUnit shortage = state.fragmentShortage;
        if (edgesCross)
            state.fragmentShortage = PrLayoutUnit{INT32_MAX};
        if (flow.edge != Edge_Stopped)
            layoutChildren(state, c, flow);
        if (edgesCross) {
            if (!c.frag->placedAny && state.fragmentShortage != PrLayoutUnit{INT32_MAX})
                layoutUnbreakableBreaks(state, c.frag->fragmentainer, state.fragmentShortage);
            state.fragmentShortage = layoutUnitMin(shortage, state.fragmentShortage);
        }
        if (flow.edge != Edge_Stopped && marker.fragment != nullptr && !flow.first.present && !flow.blocks)
            markerLine(state, c, flow);
        if (flow.edge != Edge_Stopped)
            ending = endFlow(state, input, c, flow);
        if (c.frag != nullptr && flow.edge != Edge_Stopped)
            keepWithEndEdges(state, c, flow, ending, input, inner);
        bool rewinding = c.frag != nullptr && c.frag->rewinds && flow.edge != Edge_Stopped;
        if (!rewinding && (flow.edge != Edge_Stopped || !flow.restart))
            break;
        layoutFragmentDiscard(children, mark);
        layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
        *c.containing.reads = layoutReadsBegin(*c.containing.exclusions);
        if (!rewinding)
            c.chain.resolved = flow.stopAt;
        if (c.frag != nullptr)
            restartFragmented(c, rewinding);
        ++state.stats->blocksRestarted;
        PR_ASSERT(attempt < 8);
    }
    // The root of a context resumes the floats that break in this fragmentainer, after its own content if that ends
    // here (css-break-4/#parallel-flows).
    if (flow.edge != Edge_Stopped && !c.inContext && c.frag != nullptr && exclusions.broken.count != 0) {
        const LayoutBreakToken* floats = nullptr;
        for (uint32_t i = exclusions.broken.count; i-- > 0;) {
            LayoutBreakToken* token = const_cast<LayoutBreakToken*>(exclusions.broken.data[i].token);
            token->sibling = floats;
            floats = token;
        }
        exclusions.broken.count = 0;
        if (c.frag->tokenOut == nullptr)
            c.frag->tokenOut = layoutBreakTokenCreate(c.node, kLayoutUnitZero, kPrLayoutNodeNone, nullptr);
        c.frag->tokenOut->floats = floats;
    }
    // The children whose content goes on past the end resume in parallel at the top of the content in the next
    // fragmentainer. A container that resumes nothing else ends here, and its content goes on only in them
    // (LayoutBreakToken::overflowed). One that resumes its own content or its floats as well breaks with them, since it
    // holds them in its own block size.
    if (flow.edge != Edge_Stopped && c.frag != nullptr && c.frag->parallelFirst != nullptr) {
        if (c.frag->tokenOut == nullptr) {
            c.frag->tokenOut = layoutBreakTokenCreate(c.node, kLayoutUnitZero, kPrLayoutNodeNone, nullptr);
            c.frag->tokenOut->overflowed = true;
        }
        c.frag->tokenOut->parallel = c.frag->parallelFirst;
        c.frag->parallelFirst = nullptr;
        c.frag->parallelLast = nullptr;
    }
    layoutExclusionsReset(exclusions);
    LayoutFlowOutcome outcome{};
    outcome.top = kLayoutOffsetNone;
    outcome.stopAt = kLayoutOffsetNone;
    if (flow.edge == Edge_Stopped) {
        if (c.frag != nullptr) {
            layoutBreakTokenRelease(c.frag->parallelFirst);
            c.frag->parallelFirst = nullptr;
            c.frag->parallelLast = nullptr;
        }
        if (c.frag != nullptr)
            layoutBreakTokenRelease(c.frag->tokenOut);
        layoutFragmentRelease(marker.fragment);
        layoutFragmentDiscard(children, mark);
        layoutExclusionsCut(*c.containing.exclusions, exclusionMark);
        outcome.stopAt = flow.stopAt;
        return outcome;
    }
    outcome.first = setOf(flow.first, LayoutBaselineEdge_First);
    outcome.last = setOf(flow.last, LayoutBaselineEdge_Last);
    // Content in a block size that its style or its container fixes is aligned in it, and so is the content of a
    // semi-replaced element, which is centered in what its minimum block size leaves.
    if (input.fixedBlock || layoutTreeNode(state.tree, c.node).kind == PrLayoutNodeKind_SemiReplaced) {
        PrLayoutUnit free = ending.blockSize - input.axis.edges - ending.contentBlock;
        outcome.shift = contentShift(state, c, space, *input.box, free, outcome.first,
            c.origin.blockOffset + ending.contentBlock);
    }
    if (outcome.shift != kLayoutUnitZero) {
        for (uint32_t i = mark; i < children.count; ++i)
            children.data[i].offset.blockOffset += outcome.shift;
        if (outcome.first.present)
            outcome.first = layoutBaselineMoved(outcome.first, outcome.shift);
        if (outcome.last.present)
            outcome.last = layoutBaselineMoved(outcome.last, outcome.shift);
    }
    // The marker is among the children that the fragment is built from.
    if (marker.fragment != nullptr)
        placeMarker(state, c, flow, marker, outcome.first, exclusionMark.count, mark);
    outcome.contentBlock = ending.contentBlock;
    outcome.blockSize = ending.blockSize;
    outcome.collapsedThrough = ending.collapsedThrough;
    outcome.start = flow.escaped;
    if (flow.content && c.endCollapses && !flow.sealed)
        outcome.end = flow.pending;
    if (c.inContext && flow.edge != Edge_Open) {
        outcome.top = flow.top;
        outcome.cleared = flow.cleared;
    }
    if (ending.collapsedThrough && flow.edge == Edge_Open)
        outcome.unplaced = flow.unplaced;
    if (c.frag != nullptr) {
        if (c.frag->tokenOut != nullptr && c.frag->resume == nullptr && !c.frag->placedAny)
            c.frag->tokenOut->atStart = true;
        outcome.token = c.frag->tokenOut;
    }
    // A box that a clamp cuts has no fragment past it, so it holds, after its content, the boxes out of flow whose
    // placeholders its content past the clamp point would have held.
    if (outcome.token != nullptr && c.frag->fragmentainer.kind == LayoutFragmentainerKind_Clamp &&
            input.runFirst == kPrLayoutNodeNone) {
        LayoutLogicalOffset end{c.origin.inlineOffset, c.origin.blockOffset + ending.contentBlock + outcome.shift};
        layoutPlaceClampedOutOfFlow(state, input.node, mark, end, input.children.mode, false);
    }
    return outcome;
}

} // namespace pr_impl
