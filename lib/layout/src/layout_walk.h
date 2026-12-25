// The paint walk: a tree's fragments visited in painting order, which recording and hit testing share.
//
// CSS2 - https://drafts.csswg.org/css2/
// css-overflow-3 - https://drafts.csswg.org/css-overflow-3/
// css-position-4 - https://drafts.csswg.org/css-position-4/
// css-transforms-1 - https://drafts.csswg.org/css-transforms-1/
//
// A stacking context paints in phases (CSS2/#elaborate-stacking-contexts, css-position-4/#paint-a-stacking-context):
// its own background and border, then the boxes of its list below level 0, then the backgrounds and borders of the
// block boxes in its flow, then its floats, then their inline content, then its own outline and those of the boxes in
// its flow, and then the boxes of its list at level 0 and above, each whole (layout_stacking.h). Outlines paint over
// the content in flow, so that content cannot hide them, and under the boxes of the list, which can
// (w3c/csswg-drafts#14513). A box that paints whole, a float and an inline-block each paint the outlines of their own
// content after their inline content in the same way. The outlines phase reaches only the boxes that lead to an outline
// (LayoutTreeNode::leadsOutline). The phases of its content skip every box that paints whole, because a list holds
// those boxes. A box that paints whole and makes no stacking context paints only its own content's phases, and the
// boxes that paint whole in it belong to its context. A float paints as if it made a stacking context, as an
// inline-block does on its line, and so does a flex item, with its container's inline content.
//
// A box of a list paints where the last layout placed it (LayoutPlacement), in its own containers: the boxes that clip
// along its placements (layoutNodeContainer), which the walk enters from the containers it is in. A box out of flow
// thereby escapes the containers between its holder and its placeholder, and a fixed box that the viewport holds
// escapes the viewport's scrolling.
//
// A line's children are in tree order. A float's own fragment is a child of the line's parent, and the floats phase
// visits it.
//
// An inline box that paints whole, because it is positioned or is a stacking context by its opacity, paints from its
// list with its own phases inside it: the blocks in its rows, its floats and their floats, and its parts and content
// line by line (css-position-4/#paint-a-stacking-context). The phases of its container skip its pieces: its parts and
// content on lines, its rows, and its floats.

#pragma once

#include "pr/draw.h"
#include "pr/vec.h"

#include "layout/src/layout_box.h"
#include "layout/src/layout_stacking.h"
#include "layout/src/layout_tree.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ---------------------------------------------------------------------------------------------------------------------
// Phases

// What a phase of a box's painting visits (CSS2/#elaborate-stacking-contexts).
enum {
    LayoutPhase_Blocks,             // the backgrounds and borders of the block boxes in flow
    LayoutPhase_Floats,             // the floats, each as if it made a stacking context
    LayoutPhase_Inlines,            // their inline content
    LayoutPhase_Outlines,           // the outlines of the boxes that the other phases visit; only for a visitor that
                                    // draws outlines (LayoutWalkVisitor::kOutlines)
    LayoutPhase_Body,               // a box that paints whole, all of its phases; a cache key, not a pass
    LayoutPhase_Atomic,             // an inline-block in its line's inline content, or a float: its decoration, then
                                    // its block-level content, its floats and its inline content; a cache key, not a
                                    // pass
    LayoutPhase_ListBelow,          // the boxes of a stacking context's list below level 0; a cache key, not a pass
    LayoutPhase_List,               // the boxes of a stacking context's list at 0 and above; a cache key, not a pass
    LayoutPhase_Count,
};
typedef uint8_t LayoutPhase;

// Returns true if `phase` keys the runs of a stacking context's list.
inline bool layoutPhaseIsList(LayoutPhase phase) {
    return phase == LayoutPhase_ListBelow || phase == LayoutPhase_List;
}

// The maximum number of children in a run of a box's children. A box with more children records them in runs of this
// many (LayoutPaintRun). A change re-records the run that holds it and the box's recording, which embeds one recording
// for each run.
constexpr uint32_t kPaintRun = 32;

// ---------------------------------------------------------------------------------------------------------------------
// Geometry

// A box's transform, resolved for its reference box (css-transforms-1/#transform-box), with the perspective of its
// parent (css-transforms-2/#perspective-property).
struct LayoutResolvedTransform {
    PrMatrix4 matrix;               // relative to the origin
    PrLayoutVec origin;             // relative to the top left of the border box
    float originZ;                  // in pixels
    PrVec2 reference;               // the extent of the reference box, in pixels
    float perspective;              // the parent's distance to the eye in pixels, or 0 for none
    bool backfaceHidden;            // the box is hidden while its plane shows its back (prDMatrix4ShowsBack)

    // The parent's perspective origin, relative to the top left of the box's border box with the parent unscrolled, and
    // the parent if it is a scroll container whose offset moves the box against that origin, or kPrLayoutNodeNone.
    PrLayoutVec perspectiveOrigin;
    LayoutNodeIndex scroller;
};

// Returns the transform of the box `node`, whose fragment is `fragment`.
LayoutResolvedTransform layoutNodeTransform(const LayoutTree* tree, LayoutNodeIndex node, const LayoutFragment* fragment);

// Returns the map from a box's plane into the plane that it paints on, its parent's, both with the box's border box's
// top left at the origin: T(p) * perspective(d) * T(-p) * T(o) * matrix * T(-o), where `matrix` stands for the resolved
// transform's own (a compositor may give another) and p is the perspective origin moved by `scroll`, the parent's
// scroll offset.
PrDMatrix4 layoutPlaneMap(const LayoutResolvedTransform& transform, const PrMatrix4& matrix, PrLayoutVec scroll);

// Returns the homography that `map` applies to the plane z = 0, in coordinates in which the box's top left is at
// `offset`.
PrDMatrix3 layoutPlaneHomography(const PrDMatrix4& map, PrLayoutVec offset);

// Returns the map that painting applies for the transform of the box `fragment` at `offset`, with its parent's
// perspective and scroll offset as the tree holds it, in coordinates in which the box's top left is at `offset`. Sets
// `*hidden` to true if the box hides its back and shows it.
PrDMatrix3 layoutBoxPlane(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset, bool* PR_NULLABLE hidden);

// Returns true if a line-ending ellipsis in the block container `block` is visible. While the user is interacting with
// the container, the ellipsis is hidden and the line's content is clipped instead
// (css-overflow-4/#ellipsis-interaction). Interaction means the container is scrolled along its lines, which reveals
// more of their content (css-overflow-4/#ellipsis-scrolling), or it is being edited: it holds a caret, or it is inside
// the element that the user is editing (prLayoutTreeSetEdited). The tree repaints the container when any of these
// states changes.
bool layoutEllipsisShows(const LayoutTree* tree, LayoutNodeIndex block);

// Returns true if the box `fragment` paints whole, from its stacking context's list (layoutPaintsWholeAs).
bool layoutFragmentPaintsWhole(const LayoutTree* tree, const LayoutFragment* fragment);

// Returns the box style of the element that `fragment` is a box fragment of, or null. The fragment of a document's root
// returns null, because its overflow is its viewport's (layoutIsDocumentRoot).
const PrLayoutBoxStyle* PR_NULLABLE layoutOverflowBox(const LayoutTree* tree, const LayoutFragment* fragment);

// Returns the axes in which the box `fragment` clips its content (layoutClips).
LayoutClips layoutFragmentClips(const LayoutTree* tree, const LayoutFragment* fragment);

// Returns the padding box of a box fragment at `offset`.
PrLayoutRect layoutPaddingBox(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset);

// Returns the overflow clip edge of `fragment` placed at `offset` (layoutOverflowClipEdge).
PrLayoutRect layoutOverflowClipEdge(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec offset);

// Returns the clip of the scroll container `fragment` whose scrollport is `port`, in the space of `port`: its overflow
// clip edge, which lies within the scrollport, cut by its clip rectangle if it has one. The scroll range still comes
// from the whole scrollport.
PrLayoutRect layoutScrollClip(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect port);

// Returns the clip of the scroll container `fragment` whose scrollport is `port`, in the space of `port`, for its
// content as laid out, where no scroll offset moves it: its clip rectangle if it has one, and else no limit, since an
// offset can bring any of the content into the scrollport.
PrLayoutRect layoutScrollClipLaid(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutRect port);

// Returns the viewport's scroll offset, within its range.
PrLayoutVec layoutViewportScroll(const LayoutTree* tree, const LayoutFragment* viewport);

// Returns true if the box `fragment` clips its content to its clip rectangle (PrLayoutBoxStyle::clipped).
bool layoutFragmentClipped(const LayoutTree* tree, const LayoutFragment* fragment);

// Returns true if the box `fragment` is a scroll container (layoutIsScrollContainer), which clips its content in both
// axes and scrolls it.
bool layoutFragmentScrolls(const LayoutTree* tree, const LayoutFragment* fragment);

// Returns the scroll offset of the scroll container `fragment`, within its range (layoutFragmentScrolls).
PrLayoutVec layoutFragmentScroll(const LayoutTree* tree, const LayoutFragment* fragment);

// Returns true if hit testing can find `fragment`, a box, an inline box's row or a text run that a walk visits as
// `visible`. It must be visible and take the pointer (css-ui-4/#pointer-events-control). A column or column group is
// never found, though its cells and the table between them are, and neither is a break, which has no extent along its
// line. Both hit tests read this: the tree's (prLayoutTreeHitTest) and the scene's (LayoutPaintHit), where a box is
// then found within the curves of its corners (layoutBorderContains, layoutBorderShape).
bool layoutHitFinds(const LayoutTree* tree, const LayoutFragment* fragment, bool visible);

// Returns true if the inline box `node` paints whole (layoutInlinePaintsWhole).
inline bool layoutNodeInlinePaintsWhole(const LayoutTree* tree, LayoutNodeIndex node) {
    return layoutInlinePaintsWhole(tree->styles, layoutTreeNode(tree, node).style);
}

// Returns true if an inline box that paints whole, around `node` and inside its container, holds `node` among its
// pieces.
bool layoutInOwningInline(const LayoutTree* tree, LayoutNodeIndex node);

// Appends to `out` the containers that something in the piece `at` of a container (layoutNodeContainer) paints in,
// outermost first, each with the piece of its box: the viewport's content, as kLayoutContainerViewport, and the boxes
// that clip or stick around it. Appends none of them for kLayoutContainerOutside.
void layoutContainerChain(const LayoutTree* tree, LayoutContainerAt at, RawArray<LayoutContainerAt>& out);

// ---------------------------------------------------------------------------------------------------------------------
// Visitors

// Where the walk is among a block container's lines and rows: the container, its content's offset, and the line or row
// (LayoutPieceAt).
struct LayoutWalkPlace {
    const LayoutFragment* PR_NULLABLE container;
    PrLayoutVec base;
    LayoutPieceAt at;
};

// What a box that paints whole pushed for its effects.
enum {
    LayoutPushed_Transform = 1 << 0,
    LayoutPushed_Opacity = 1 << 1,
    LayoutPushed_Hidden = 1 << 2,   // nothing: the box shows the back that it hides, and its body is not visited
    LayoutPushed_Clip = 1 << 3,     // its clip path or clip rectangle
};
typedef uint8_t LayoutPushed;

// What the walk tells a visitor and asks of it. Each default does nothing or declines. A visitor derives from this
// struct and declares what it does, and the walk calls the visitor's own member if it has one. A visitor says which
// subtrees it enters, how far the content of each scroll container it enters is moved, which boxes with layers of their
// own it takes separately rather than visiting them, and where it replays its cached recording of a subtree or a run of
// children for a phase.
struct LayoutWalkVisitor {
    // True for a visitor that draws outlines, for which the walk visits each box's outline in the outlines phase.
    static constexpr bool kOutlines = false;

    // True for a visitor of a box's flow, such as the walk that records the text that clips a background
    // (PrLayoutBackgroundClip_Text). The walk visits each box in flow at its place in the flow, including a box that
    // paints whole, with its effects. It visits no stacking context's list, so it skips the boxes out of flow.
    static constexpr bool kFlow = false;

    // True for a visitor that records the parts of a scroll container's background that its content's recording holds.
    // The walk calls scrolledBackground for such a visitor.
    static constexpr bool kScrolledBackgrounds = false;

    // Returns true if the walk enters the subtree of `fragment` at `offset`.
    bool enters(const LayoutFragment*, PrLayoutVec) const { return true; }

    // `box` is called with a box's border box to record its decoration. `outline` is called with it in the outlines
    // phase to record its outline.
    void box(const LayoutFragment*, PrLayoutRect, bool, bool) {}
    void outline(const LayoutFragment*, PrLayoutRect, bool) {}

    // Called for an inline box's row around a block-level box inside it, which paints nothing: in the blocks phase,
    // beneath the block, and again in the inlines phase, among the inline box's parts on lines in content order.
    void around(const LayoutFragment*, PrLayoutRect, bool, LayoutPhase) {}

    // Called for the content of a replaced box, and for a text run. Only the first `drawn` glyphs of the run paint.
    void replaced(const LayoutFragment*, PrLayoutVec, bool) {}
    void text(const LayoutFragment*, PrLayoutVec, bool, uint32_t) {}

    // Called for a line box at `at` in the inlines phase before the content of it that the walk visits there, which may
    // be all of the line's content or the content of one inline box that paints whole.
    void line(const LayoutFragment*, PrLayoutVec) {}

    // Called for a table at `at` in the blocks phase (LayoutFragmentFlag_Table). gridBackgrounds is called before the
    // table's parts, for the backgrounds of its tracks and track groups behind its cells. gridBorders is called after
    // them, for the collapsed borders of its grid.
    void gridBackgrounds(const LayoutFragment*, PrLayoutVec) {}
    void gridBorders(const LayoutFragment*, PrLayoutVec) {}

    // Called for a math box at `at` in the inlines phase, after its children (LayoutFragmentFlag_Math), for what it
    // draws beside them (mathml-core/#stacking-contexts).
    void math(const LayoutFragment*, PrLayoutVec) {}

    // Called before the decoration of a table's row group, row or cell at `at` that paints whole, for the backgrounds
    // of the tracks and track groups behind its cells, which its table's gridBackgrounds leaves to it.
    void trackBackgrounds(const LayoutFragment*, PrLayoutVec) {}

    // Called for a scroll container's content, with its padding box and its scroll offset, and for a box that only
    // clips. Returns how far a scroll container's content moves.
    PrLayoutVec pushScroll(const LayoutFragment*, PrLayoutRect, PrLayoutVec) { return kLayoutVecZero; }

    // Called once for each scroll container whose record has LayoutStyleTraits::scrolledBackground, inside the
    // container, right after its decoration, with its padding box. The visitor records the parts of the container's
    // background that belong to its content's recording, which paint beneath all of the content.
    void scrolledBackground(const LayoutFragment*, PrLayoutRect) {}
    void popScroll() {}
    void pushClip(const LayoutFragment*, PrLayoutRect) {}
    void popClip() {}

    // Called for the piece `at` of the container of a sticky box, which holds that piece of the box and what paints in
    // it. Returns how far the container moves its content back, as a scroll offset does: the box's sticky offset,
    // negated (layoutNodeStickyShift).
    PrLayoutVec pushSticky(LayoutContainerAt) { return kLayoutVecZero; }
    void popSticky() {}

    // Called for the container of a line-clamp container's floats, `container` (kLayoutContainerFloats), which clips
    // them to `clip` (layoutFloatsClip).
    void pushFloats(LayoutContainerAt, PrLayoutRect) {}
    void popFloats() {}

    // Called for the viewport's content, scrolled by `scroll`. Returns how far it moves. The walk leaves it for a fixed
    // box that the viewport holds, and enters it again afterward.
    PrLayoutVec scrollViewport(PrLayoutVec) { return kLayoutVecZero; }
    void leaveViewport() {}
    void enterViewport() {}

    // Called for the list of the stacking context `context` that the walk paints from, as found as `version`, and for
    // where a box of a list paints: its fragment, or the fragment of an inline box's block container, at `at`.
    void listed(LayoutNodeIndex, uint32_t) {}
    void placed(LayoutNodeIndex, const LayoutFragment*, PrLayoutVec) {}

    // Called around a box that paints whole, for its effects. pushClipPath is called inside the box's transform, for
    // the clip path of the box of `node` (PrLayoutCompositingStyle::clipKind), at `place`: the box's fragment and its
    // offset, or for an inline box, its block container's and the line of its opening part.
    void pushTransform(const PrDMatrix3&) {}
    void popTransform() {}
    void pushOpacity(float) {}
    void popOpacity() {}
    void pushClipPath(LayoutNodeIndex, const LayoutWalkPlace&) {}
    void popClipPath() {}

    // Called around the decoration of a box that its clip rectangle `rect` clips (PrLayoutBoxStyle::clipped). The box's
    // container clips its content.
    void pushBoxClip(PrLayoutRect) {}
    void popBoxClip() {}

    // Returns true if the visitor takes a box with a layer of its own separately, and the walk does not visit it. The
    // box has a fragment of its own, or is an inline box whose opening part is on the line at `place`.
    bool takesLayer(const LayoutFragment*, PrLayoutVec) { return false; }
    bool takesInlineLayer(LayoutNodeIndex, const LayoutWalkPlace&) { return false; }

    // Returns true if the visitor replays its cached recording of a subtree for a phase, and the walk does not visit
    // the subtree. Otherwise the walk enters the subtree, from where the visitor says, and leaves it.
    bool replay(const LayoutFragment*, PrLayoutVec, LayoutPhase) { return false; }
    PrLayoutVec enterSubtree(const LayoutFragment*, PrLayoutVec offset, LayoutPhase) { return offset; }
    void leaveSubtree() {}

    // The runs of a box's children: where a run that starts at a child ends, which the walk ends where the children it
    // visits end, and where the visitor replays what it cached of a run or enters the run as a subtree of its own. A
    // visitor with no runs takes all children as one run.
    uint32_t runEnd(const LayoutFragment* fragment, uint32_t) const { return fragment->childCount; }
    bool replayRun(const LayoutFragment*, uint32_t, uint32_t, PrLayoutVec, LayoutPhase) { return false; }
    bool enterRun(const LayoutFragment*, uint32_t, uint32_t, PrLayoutVec, LayoutPhase) { return false; }
    void leaveRun() {}

    // The runs of a stacking context's list: a run of the boxes of the list of `context` below level 0
    // (LayoutPhase_ListBelow) or at 0 and above (LayoutPhase_List), whose boxes are `boxes`, painted from the context's
    // reference box. That box is at `origin` in the containers the walk is in, and at `reference` in the viewport's
    // content as laid out. The visitor replays what it cached of a run, or enters the run as a subtree of its own. A
    // visitor with no runs takes each box alone.
    bool replayEntries(LayoutNodeIndex, LayoutPhase, const LayoutStackedBox*, uint32_t, PrLayoutVec, PrLayoutVec) {
        return false;
    }
    bool enterEntries(LayoutNodeIndex, LayoutPhase, const LayoutStackedBox*, uint32_t, PrLayoutVec, PrLayoutVec) {
        return false;
    }
    void leaveEntries() {}

    // A visitor with kPicks picks the boxes of a stacking context's list that it visits, as a query that needs only
    // those near a point does, so that its walk need not look at each box of a long list. picks starts on the boxes of
    // the list of `context` from `first` up to `end`, whose painting starts in the containers `base`, with the
    // context's reference box at `origin` in them and at `reference` in the viewport's content as laid out. It returns
    // false for the walk to visit them all. Otherwise pick returns the first box from `from` that the walk visits, or
    // `end` if there is none: one whose subtree the visitor may enter at that time, which may have become nearer.
    static constexpr bool kPicks = false;
    struct Picks {};
    bool picks(LayoutNodeIndex, const LayoutStackedBoxes&, uint32_t, uint32_t, const RawArray<LayoutContainerAt>&,
            PrLayoutVec, PrLayoutVec, Picks&) {
        return false;
    }
    uint32_t pick(const Picks&, uint32_t from) { return from; }
};

// ---------------------------------------------------------------------------------------------------------------------
// The walk

// A container the walk is in: a piece of a box that clips or scrolls its content, a sticky box, or the viewport's
// content, and how far the visitor said that its content moves.
struct LayoutWalkContainer {
    LayoutContainerAt at;
    PrLayoutVec scroll;
};

// What the walk entered at a box's content: its content's offset, and whether it entered a container.
struct LayoutWalkEntered {
    PrLayoutVec base;
    bool container;
};

// Visits a tree's fragments in painting order, telling `Visitor` about each box, text run, container and effect.
template <typename Visitor>
struct LayoutWalk {
    const LayoutTree* tree;
    const LayoutStyles* styles;
    Visitor& visitor;
    RawArray<LayoutWalkContainer> containers; // entered, outermost first
    RawArray<LayoutContainerAt> chain;        // scratch: the containers a box of a list paints in
    LayoutWalkPlace place;                    // where the walk is among a container's lines
    uint32_t clamps = 0;                      // the line-clamp containers whose content the walk is in

    // Frees the walk's storage.
    void release() {
        containers.reset();
        chain.reset();
    }

    const LayoutTreeNode& nodeOf(const LayoutFragment* fragment) const { return layoutTreeNode(tree, fragment->node); }

    // Returns true if the inline box `node` paints whole, from its stacking context's list rather than in the phases of
    // its lines. For a flow visitor this is always false: it visits every inline box in its lines.
    bool inlinePaintsWhole(LayoutNodeIndex node) const {
        if constexpr (Visitor::kFlow)
            return false;
        return layoutNodeInlinePaintsWhole(tree, node);
    }

    // Returns true if the fragment of `node` is visible. An anonymous box or a line has no node, and is visible: what
    // it holds is visible or hidden as its own nodes are.
    bool isVisible(LayoutNodeIndex node) const {
        return node == kPrLayoutNodeNone ||
            layoutColorStyle(styles, layoutNodeStyle(tree, node)).visibility == PrLayoutVisibility_Visible;
    }

    // Sets `*out` to the float that the anchor `anchor` on the line at `at` names, at its offset, and returns true.
    // Returns false if it names none.
    bool anchored(const LayoutFragment* anchor, const LayoutWalkPlace& at, LayoutChild* out) const {
        if (anchor->anchor.sibling == kLayoutAnchorNone)
            return false;
        uint32_t line = 0;
        LayoutChild holder = layoutPieceHolder(at.container, at.base, at.at, &line);
        const LayoutChild& floated = holder.fragment->children[uint32_t(int32_t(line) + anchor->anchor.sibling)];
        *out = LayoutChild{floated.fragment, holder.offset + floated.offset};
        return true;
    }

    // Visits the decoration of the box `fragment` at `at` (LayoutWalkVisitor::box), with `root` true for the root box.
    // Then, if the box is a scroll container, visits the parts of its background that its content's recording holds.
    void decorate(const LayoutFragment* fragment, PrLayoutVec at, bool visible, bool root) {
        visitor.box(fragment, layoutRectAt(at, fragment->extent), visible, root);
        if constexpr (Visitor::kScrolledBackgrounds) {
            if (fragment->kind == LayoutFragmentKind_Box && fragment->node != kPrLayoutNodeNone &&
                    layoutStyleTraits(styles, nodeOf(fragment).style).scrolledBackground &&
                    layoutFragmentScrolls(tree, fragment)) {
                LayoutWalkEntered entered = enterContent(fragment, at);
                visitor.scrolledBackground(fragment, layoutPaddingBox(tree, fragment, at));
                leaveContent(entered);
            }
        }
    }

    // --- Containers ---

    // Enters the piece `at` of the container of a sticky box (layoutContainerIsSticky). Returns how far its content
    // moves.
    PrLayoutVec pushSticky(LayoutContainerAt at) {
        PrLayoutVec scroll = visitor.pushSticky(at);
        containers.push(LayoutWalkContainer{at, scroll});
        return scroll;
    }

    // Enters `container`, the container of a line-clamp container's floats, whose box is at `offset`.
    void pushFloats(LayoutContainerAt at, PrLayoutVec offset) {
        visitor.pushFloats(at, layoutFloatsClip(tree, at, offset));
        containers.push(LayoutWalkContainer{at, kLayoutVecZero});
    }

    // Enters the container `fragment` at `offset`, a box that clips its content: a scroll container, or a box that only
    // clips, whose clip is its overflow clip edge extended without limit in an axis that it does not clip, cut by its
    // clip rectangle if it has one. Returns how far its content moves.
    PrLayoutVec push(const LayoutFragment* fragment, PrLayoutVec offset) {
        PrLayoutVec scroll = kLayoutVecZero;
        if (layoutFragmentScrolls(tree, fragment)) {
            PrLayoutRect padding = layoutPaddingBox(tree, fragment, offset);
            scroll = visitor.pushScroll(fragment, padding, layoutFragmentScroll(tree, fragment));
        } else {
            PrLayoutRect padding = layoutOverflowClipEdge(tree, fragment, offset);
            LayoutClips clips = layoutFragmentClips(tree, fragment);
            if (!clips.x) {
                padding.left = layoutUnit(-kLayoutClipUnbounded.raw);
                padding.right = kLayoutClipUnbounded;
            }
            if (!clips.y) {
                padding.top = layoutUnit(-kLayoutClipUnbounded.raw);
                padding.bottom = kLayoutClipUnbounded;
            }
            if (layoutFragmentClipped(tree, fragment))
                padding = layoutRectIntersect(
                    padding, layoutClipRect(tree, fragment->node, layoutRectAt(offset, fragment->extent)));
            visitor.pushClip(fragment, padding);
        }
        uint32_t piece = layoutCacheSplitOf(tree->cache, fragment->node, fragment);
        containers.push(LayoutWalkContainer{LayoutContainerAt{fragment->node, piece}, scroll});
        return scroll;
    }

    // Leaves the innermost container.
    void pop() {
        LayoutWalkContainer last = containers.last();
        containers.pop();
        if (last.at.container == kLayoutContainerViewport)
            visitor.leaveViewport();
        else if (layoutContainerIsSticky(last.at.container))
            visitor.popSticky();
        else if (layoutContainerIsFloats(last.at.container))
            visitor.popFloats();
        else if (layoutFragmentScrolls(tree, layoutCachePlaced(tree->cache, last.at.container)))
            visitor.popScroll();
        else
            visitor.popClip();
    }

    // Enters the content of the box `fragment` at `offset`, and its container if it clips its content.
    LayoutWalkEntered enterContent(const LayoutFragment* fragment, PrLayoutVec offset) {
        const PrLayoutBoxStyle* box = layoutOverflowBox(tree, fragment);
        if (box == nullptr)
            return LayoutWalkEntered{offset, false};
        LayoutClips clips = layoutClips(*box);
        if (!clips.x && !clips.y && !box->clipped)
            return LayoutWalkEntered{offset, false};
        return LayoutWalkEntered{offset - push(fragment, offset), true};
    }

    void leaveContent(const LayoutWalkEntered& entered) {
        if (entered.container)
            pop();
    }

    // Moves the walk from the containers it is in to those of `to`, outermost first. Leaves those that are not among
    // them, and enters the rest, each placed from the reference box of a stacking context. That box is at `reference`
    // in the viewport's content as laid out, and at `origin` in the `base` containers, which the context's list started
    // in. Returns how far that moves what the context places, relative to where `origin` puts it, whatever containers
    // an earlier box of the list left the walk in.
    PrLayoutVec enterChain(const RawArray<LayoutContainerAt>& to, const RawArray<LayoutWalkContainer>& base,
            PrLayoutVec origin, PrLayoutVec reference) {
        uint32_t kept = 0;
        while (kept < containers.count && kept < to.count && containers.data[kept].at == to.data[kept])
            ++kept;
        while (containers.count > kept)
            pop();
        // The content moves by the scroll of each base container that the chain leaves, back, and of each container
        // past the base that it keeps.
        uint32_t shared = 0;
        while (shared < base.count && shared < kept && base.data[shared].at == containers.data[shared].at)
            ++shared;
        PrLayoutVec moved = kLayoutVecZero;
        for (uint32_t i = shared; i < base.count; ++i)
            moved = moved + base.data[i].scroll;
        for (uint32_t i = shared; i < kept; ++i)
            moved = moved - containers.data[i].scroll;
        for (uint32_t i = kept; i < to.count; ++i) {
            LayoutContainerAt at = to.data[i];
            if (at.container == kLayoutContainerViewport) {
                visitor.enterViewport();
                PrLayoutVec scroll = visitor.scrollViewport(layoutViewportScroll(tree, tree->fragment));
                containers.push(LayoutWalkContainer{at, scroll});
                moved = moved - scroll;
                continue;
            }
            if (layoutContainerIsSticky(at.container)) {
                moved = moved - pushSticky(at);
                continue;
            }
            LayoutNodeIndex box = layoutContainerBox(at.container);
            PrLayoutVec offset = kLayoutVecZero;
            const LayoutFragment* fragment = layoutCacheSplit(tree->cache, box, at.piece, &offset);
            PR_ASSERT(fragment != nullptr);
            if (layoutContainerIsFloats(at.container)) {
                pushFloats(at, origin + moved + layoutNodePosition(tree, box) + offset - reference);
                continue;
            }
            moved = moved - push(fragment, origin + moved + layoutNodePosition(tree, box) + offset - reference);
        }
        return moved;
    }

    // --- Lines ---

    // Returns true if `child`, a child of a line whose ellipsis starts at `ellipsisAt`, is content that the ellipsis
    // replaces, which does not paint. That content is the glyphs of text past the ellipsis, each atomic inline that
    // starts at or past the ellipsis along the line, and the parts of inline boxes that the ellipsis marks
    // (LayoutFragmentFlag_Elided).
    static bool elided(const LayoutChild& child, PrLayoutUnit ellipsisAt) {
        const LayoutFragment* c = child.fragment;
        if (c->kind == LayoutFragmentKind_Inline)
            return (c->flags & LayoutFragmentFlag_Elided) != 0;
        return (c->kind == LayoutFragmentKind_Box || c->kind == LayoutFragmentKind_Replaced) &&
            child.offset.x >= ellipsisAt;
    }

    // Returns where the ellipsis that ends `line` starts along it, or kLayoutUnitMax if the line has none that shows.
    PrLayoutUnit ellipsisStart(const LayoutFragment* line) {
        if ((line->flags & LayoutFragmentFlag_Ellipsis) == 0 || !ellipsisShows(line))
            return PrLayoutUnit{kLayoutUnitMax};
        return line->children[line->childCount - 1].offset.x;
    }

    // Visits the outlines of a line's inline content from child `first` to `end`: those of the parts of its inline
    // boxes and of its replaced elements. An inline-block visits its own outlines, and an inline box that paints whole
    // visits the outlines of its own parts.
    void lineOutlines(const LayoutFragment* line, PrLayoutVec offset, uint32_t first, uint32_t end) {
        PrLayoutUnit ellipsisAt = ellipsisStart(line);
        bool ellipsis = ellipsisAt != PrLayoutUnit{kLayoutUnitMax};
        for (uint32_t i = first; i < end; ++i) {
            const LayoutChild& child = line->children[i];
            const LayoutFragment* c = child.fragment;
            if (layoutFragmentIsPoint(c) || (ellipsis && elided(child, ellipsisAt)))
                continue;
            if (c->kind == LayoutFragmentKind_Inline && inlinePaintsWhole(c->node)) {
                uint32_t parts = 0;
                i = layoutGroupEnd(line, i, &parts) - 1;
                continue;
            }
            bool outlined = c->kind == LayoutFragmentKind_Inline ||
                (c->kind == LayoutFragmentKind_Replaced && !layoutFragmentPaintsWhole(tree, c));
            if (outlined && drawsOutlines(c->node))
                visitor.outline(c, layoutRectAt(offset + child.offset, c->extent), isVisible(c->node));
        }
    }

    // Visits a line's inline content from child `first` to `end`, except for the atomic inlines and inline boxes that
    // paint whole, whose own phases visit their parts and content on the line.
    void lineRange(const LayoutFragment* line, PrLayoutVec offset, uint32_t first, uint32_t end) {
        // The content that a line's ellipsis replaces does not paint. That content is the glyphs of text past the
        // ellipsis, each atomic inline that starts at or past the ellipsis along the line, and the parts of inline
        // boxes that the ellipsis marks (LayoutFragmentFlag_Elided). If the ellipsis does not show, all of the line
        // paints.
        visitor.line(line, offset);
        PrLayoutUnit ellipsisAt = ellipsisStart(line);
        bool ellipsis = ellipsisAt != PrLayoutUnit{kLayoutUnitMax};
        for (uint32_t i = first; i < end; ++i) {
            const LayoutChild& child = line->children[i];
            const LayoutFragment* c = child.fragment;
            PrLayoutVec at = offset + child.offset;
            if (layoutFragmentIsPoint(c) || (ellipsis && elided(child, ellipsisAt)))
                continue;
            bool visible = isVisible(c->node);
            if (c->kind == LayoutFragmentKind_Text) {
                if (ellipsis)
                    visitor.text(c, at, visible, c->text.drawn);
                else if ((c->flags & LayoutFragmentFlag_Ellipsing) == 0 || (c->flags & LayoutFragmentFlag_BlockEllipsis) != 0)
                    visitor.text(c, at, visible, c->text.glyphCount);
                continue;
            }
            if (c->kind == LayoutFragmentKind_Inline) {
                if (inlinePaintsWhole(c->node)) {
                    uint32_t parts = 0;
                    i = layoutGroupEnd(line, i, &parts) - 1;
                    continue;
                }
                decorate(c, at, visible, false);
                continue;
            }
            if ((c->kind == LayoutFragmentKind_Replaced || c->kind == LayoutFragmentKind_Box) &&
                    layoutFragmentPaintsWhole(tree, c)) {
                if constexpr (Visitor::kFlow)
                    whole(c, at, false);
                continue;
            }
            if (c->kind == LayoutFragmentKind_Box) {
                inlineBlock(c, at);
                continue;
            }
            decorate(c, at, visible, false);
            if (c->kind == LayoutFragmentKind_Replaced)
                visitor.replaced(c, at, visible);
        }
    }

    // Returns true if the ellipsis that ends `line` shows. While the user interacts with the line's block container,
    // the line's content is clipped instead (css-overflow-4/#ellipsis-interaction). The user interacts with the
    // container while it is scrolled along its lines, which shows more of their content
    // (css-overflow-4/#ellipsis-scrolling), and while it holds a caret for editing.
    PR_NOINLINE bool ellipsisShows(const LayoutFragment* line) {
        LayoutNodeIndex text = line->children[line->childCount - 1].fragment->node;
        return layoutEllipsisShows(tree, layoutTextContainer(tree, text));
    }

    // Visits the floats anchored on a line from child `first` to `end` that do not paint whole, each as if it made a
    // stacking context, with the line at `place`. Skips the floats of the inline boxes that paint whole.
    void lineFloats(const LayoutFragment* line, uint32_t first, uint32_t end) {
        for (uint32_t i = first; i < end; ++i) {
            const LayoutFragment* c = line->children[i].fragment;
            if (c->kind == LayoutFragmentKind_Inline) {
                if (inlinePaintsWhole(c->node)) {
                    uint32_t parts = 0;
                    i = layoutGroupEnd(line, i, &parts) - 1;
                }
                continue;
            }
            LayoutChild floated{};
            if (c->kind != LayoutFragmentKind_FloatAnchor || !anchored(c, place, &floated))
                continue;
            bool paintsWhole = layoutFragmentPaintsWhole(tree, floated.fragment);
            if ((paintsWhole && !Visitor::kFlow) || !visitor.enters(floated.fragment, floated.offset))
                continue;
            floatBox(floated.fragment, floated.offset, paintsWhole);
        }
    }

    // Visits the float `fragment` at `at` in its stacking context's floats phase: whole if `paintsWhole`, which only a
    // flow visitor visits there, and otherwise as if it made a stacking context. A float of a line-clamp container's
    // context paints in the container of its floats (kLayoutContainerFloats), which the walk enters here, inside the
    // containers of the boxes around it. Only a float that the walk reaches through the line-clamp container's content
    // is one (floatsContainer). A float in another float inherits the container that the walk is already in.
    void floatBox(const LayoutFragment* fragment, PrLayoutVec at, bool paintsWhole) {
        LayoutContainerAt container{kLayoutContainerOutside, 0};
        LayoutNodeIndex node = fragment->node;
        if (clamps != 0 && node != kPrLayoutNodeNone)
            container = layoutBoxContainerAt(tree, node, layoutCacheSplitOf(tree->cache, node, fragment));
        bool floats = layoutContainerIsFloats(container.container) &&
            (containers.count == 0 || !(containers.last().at == container));
        if (floats) {
            // The piece of the float is at `at`, and the piece of the container's box that holds it is placed from it.
            LayoutNodeIndex box = layoutContainerBox(container.container);
            PrLayoutVec own = kLayoutVecZero;
            layoutCacheSplit(tree->cache, node, layoutCacheSplitOf(tree->cache, node, fragment), &own);
            PrLayoutVec named = kLayoutVecZero;
            layoutCacheSplit(tree->cache, box, container.piece, &named);
            pushFloats(container, at - (layoutNodePosition(tree, node) + own) + layoutNodePosition(tree, box) + named);
        }
        if (paintsWhole)
            whole(fragment, at, false);
        else
            atomic(fragment, at);
        if (floats)
            pop();
    }

    // Visits an inline-block at `at` that does not paint whole, as if it made a stacking context
    // (CSS2/#elaborate-stacking-contexts): its decoration, then its block-level content, then its inline content. A
    // flex item paints in the same way, and an anonymous flex item has no decoration.
    void inlineBlock(const LayoutFragment* fragment, PrLayoutVec at) {
        if (!visitor.enters(fragment, at) || visitor.replay(fragment, at, LayoutPhase_Atomic))
            return;
        PrLayoutVec from = visitor.enterSubtree(fragment, at, LayoutPhase_Atomic);
        if (fragment->node != kPrLayoutNodeNone)
            decorate(fragment, from, isVisible(fragment->node), false);
        blocks(fragment, from);
        content(fragment, from, LayoutPhase_Floats);
        content(fragment, from, LayoutPhase_Inlines);
        outline(fragment, from);
        contentOutlines(fragment, from);
        visitor.leaveSubtree();
    }

    // Visits a float or a flex item at `at` that does not paint whole, as if it made a stacking context, in the same
    // way as inlineBlock.
    void atomic(const LayoutFragment* fragment, PrLayoutVec at) {
        if (fragment->kind == LayoutFragmentKind_Replaced) {
            decorate(fragment, at, isVisible(fragment->node), false);
            visitor.replaced(fragment, at, isVisible(fragment->node));
            outline(fragment, at);
            return;
        }
        inlineBlock(fragment, at);
    }

    // --- Stacking contexts ---

    // Visits the boxes of the list of the stacking context `context`, whose reference box is at `origin` in the
    // containers the walk is in. The reference box is the context's border box, or for an inline box its block
    // container's border box. Visits those below level 0 if `negative` is true, and otherwise those at 0 and above.
    // Visits only those that its piece `piece` holds: a context that no fragmentation break crossed holds all of them
    // in its one piece. Each paints whole in its own containers, and the walk then returns to the containers it was in.
    void paintList(LayoutNodeIndex context, PrLayoutVec origin, bool negative, uint32_t piece) {
        LayoutStackedBoxes list = layoutStackingList(tree, context);
        if (negative)
            visitor.listed(context, list.version);
        uint32_t first = negative ? 0 : list.zero;
        uint32_t end = negative ? list.zero : list.count;
        if (first == end)
            return;
        RawArray<LayoutContainerAt> around;
        RawArray<LayoutWalkContainer> base;
        for (uint32_t i = 0; i < containers.count; ++i) {
            around.push(containers.data[i].at);
            base.push(containers.data[i]);
        }
        PrLayoutVec reference = layoutNodePosition(tree, context);
        bool split = layoutCacheSplits(tree->cache, context).count() != 0;
        if (piece != 0) {
            PrLayoutVec offset = kLayoutVecZero;
            layoutCacheSplit(tree->cache, context, piece, &offset);
            reference = reference + offset;
        }
        // A visitor picks among the boxes of a context that is not split, whose boxes are where the list lays them out.
        if constexpr (Visitor::kPicks) {
            typename Visitor::Picks picks{};
            if (!split && visitor.picks(context, list, first, end, around, origin, reference, picks)) {
                for (uint32_t i = visitor.pick(picks, first); i < end; i = visitor.pick(picks, i + 1))
                    paintEntry(list.boxes[i].node, base, origin, reference, kPrLayoutNodeNone, piece);
                enterChain(around, base, origin, reference);
                around.reset();
                base.reset();
                return;
            }
        }
        // A list of more than kPaintRun boxes paints in runs, unless its context is split, where each piece paints only
        // some of a run's boxes. Each run starts in the containers that the list's painting starts in.
        bool runs = list.count > kPaintRun && !split;
        LayoutPhase phase = negative ? LayoutPhase_ListBelow : LayoutPhase_List;
        for (uint32_t start = first; start < end;) {
            uint32_t stop = runs ? runStop(list.boxes, start, end) : end;
            const LayoutStackedBox* boxes = list.boxes + start;
            uint32_t count = stop - start;
            if (runs) {
                enterChain(around, base, origin, reference);
                if (visitor.replayEntries(context, phase, boxes, count, origin, reference)) {
                    start = stop;
                    continue;
                }
            }
            bool run = runs && visitor.enterEntries(context, phase, boxes, count, origin, reference);
            for (uint32_t i = start; i < stop; ++i)
                paintEntry(list.boxes[i].node, base, origin, reference, split ? context : kPrLayoutNodeNone, piece);
            if (run)
                visitor.leaveEntries();
            start = stop;
        }
        enterChain(around, base, origin, reference);
        around.reset();
        base.reset();
    }

    // Returns the end, before `end`, of the run of a list's boxes that starts at `start`. A run ends after at least a
    // quarter of kPaintRun boxes at a box whose node's hash ends a run (one box in kPaintRun), or at twice kPaintRun
    // boxes. Inserting or removing a box therefore changes only the runs around it.
    static uint32_t runStop(const LayoutStackedBox* boxes, uint32_t start, uint32_t end) {
        for (uint32_t i = start; i < end; ++i) {
            uint32_t length = i + 1 - start;
            bool ends = length >= kPaintRun / 4 && (boxes[i].node * 0x9e3779b9u) % kPaintRun == 0;
            if (ends || length == 2 * kPaintRun)
                return i + 1;
        }
        return end;
    }

    // Visits the box `node` of a stacking context's list, whose reference box is at `origin` in the containers the list
    // is painted in and at `reference` in the viewport's content as laid out, whole in its own containers.
    void paintEntry(LayoutNodeIndex node, const RawArray<LayoutWalkContainer>& base, PrLayoutVec origin,
            PrLayoutVec reference, LayoutNodeIndex split, uint32_t piece) {
        // A context that a break split paints in each of its pieces the pieces of its boxes that that piece holds.
        auto holds = [&](LayoutPieceRef at) {
            return split == kPrLayoutNodeNone || layoutCachePieceWithin(tree->cache, at, split) == piece;
        };
        bool painted = false;
        PrLayoutVec shift = kLayoutVecZero;
        bool holdsList = false;
        if (holds(LayoutPieceRef{node, 0}))
            painted = paintFirst(node, base, origin, reference, &shift, &holdsList);
        else if (layoutIsInlineBox(tree, node))
            return;
        else {
            holdsList = layoutNodeLeadsWhole(tree, node) && layoutIsStackingContext(tree, node);
            painted = layoutCachePlaced(tree->cache, node) != nullptr;
        }
        if (!painted)
            return;
        // Only a tree with roots of fragmentation contexts repeats boxes.
        if (tree->stacking.fragmentationRoots.count != 0)
            paintRepeats(node, base, origin, reference, holdsList, split, piece);
        if (layoutCacheSplits(tree->cache, node).count() != 0)
            paintSplits(node, base, origin, reference, holdsList, split, piece);
    }

    // Paints the first piece of the box `node` of a list, as paintEntry does, and writes the move from positions in the
    // viewport's content to the coordinates of its containers to `*shift`, and whether it paints its own list to
    // `*holdsList`. Returns false if the box paints nothing, having no fragment.
    bool paintFirst(LayoutNodeIndex node, const RawArray<LayoutWalkContainer>& base, PrLayoutVec origin,
            PrLayoutVec reference, PrLayoutVec* shift, bool* holdsList) {
        bool inlineBox = layoutIsInlineBox(tree, node);
        // An inline box that starts in a piece of its container after the first, as a fragmentation break makes, has no
        // placement to paint it from.
        LayoutPlacement placement{};
        if (inlineBox) {
            placement = layoutCachePlacement(tree->cache, node);
            if (placement.parent == kPrLayoutNodeNone)
                return false;
        }
        LayoutPositioned positioned = inlineBox ? layoutNodePositioned(tree, node) : layoutBoxPositioned(tree, node);
        chain.clear();
        layoutContainerChain(tree, LayoutContainerAt{positioned.container, positioned.containerPiece}, chain);
        PrLayoutVec moved = enterChain(chain, base, origin, reference);
        PrLayoutVec at = origin + moved + positioned.position - reference;
        if (inlineBox) {
            const LayoutFragment* container = layoutCachePlaced(tree->cache, placement.parent);
            if (container == nullptr)
                return false;
            visitor.placed(node, container, at);
            inlineWhole(node, LayoutWalkPlace{container, at, placement.at});
            return false;
        }
        const LayoutFragment* fragment = layoutCachePlaced(tree->cache, node);
        if (fragment == nullptr)
            return false;
        visitor.placed(node, fragment, at);
        // A stacking context's area holds its own content, not the boxes of its list, which may escape its clips.
        *holdsList = layoutNodeLeadsWhole(tree, node) && layoutIsStackingContext(tree, node);
        *shift = at - positioned.position;
        if (*holdsList || visitor.enters(fragment, at))
            paintWhole(fragment, at);
        return true;
    }

    // Paints the copies of the box `node` that paints whole other than the one that its placement gives, after it and
    // in the containers of its first piece, those that the piece `piece` of `split` holds if that is a box. The other
    // arguments are those of paintEntry.
    PR_NOINLINE void paintRepeats(LayoutNodeIndex node, const RawArray<LayoutWalkContainer>& base, PrLayoutVec origin,
            PrLayoutVec reference, bool holdsList, LayoutNodeIndex split, uint32_t piece) {
        LayoutRepeats repeats = layoutRepeatsOf(tree, node);
        bool entered = false;
        PrLayoutVec shift = kLayoutVecZero;
        for (uint32_t i = 0; i < repeats.count; ++i) {
            const LayoutRepeat& repeat = repeats.repeats[i];
            if (split != kPrLayoutNodeNone && layoutCachePieceWithin(tree->cache, repeat.holder, split) != piece)
                continue;
            if (!entered) {
                LayoutPositioned positioned = layoutBoxPositioned(tree, node);
                chain.clear();
                layoutContainerChain(tree, LayoutContainerAt{positioned.container, positioned.containerPiece}, chain);
                shift = origin + enterChain(chain, base, origin, reference) - reference;
                entered = true;
            }
            PrLayoutVec at = shift + repeat.position;
            if (holdsList || visitor.enters(repeat.fragment, at))
                paintWhole(repeat.fragment, at);
        }
    }

    // Paints the pieces after the first of the box `node` that paints whole, which a fragmentation break crossed, each
    // in the containers of the piece of its parent that holds it. The arguments are those of paintEntry.
    PR_NOINLINE void paintSplits(LayoutNodeIndex node, const RawArray<LayoutWalkContainer>& base, PrLayoutVec origin,
            PrLayoutVec reference, bool holdsList, LayoutNodeIndex split, uint32_t piece) {
        PrLayoutVec position = layoutNodePosition(tree, node);
        Span<const LayoutSplit> splits = layoutCacheSplits(tree->cache, node);
        for (uint32_t i = 0; i < splits.count(); ++i) {
            if (split != kPrLayoutNodeNone && layoutCachePieceWithin(tree->cache, LayoutPieceRef{node, i + 1}, split) != piece)
                continue;
            chain.clear();
            layoutContainerChain(tree, layoutBoxContainerAt(tree, node, i + 1), chain);
            PrLayoutVec moved = enterChain(chain, base, origin, reference);
            const LayoutSplit& next = splits[i];
            PrLayoutVec at = origin + moved + position + next.offset - reference;
            if (holdsList || visitor.enters(next.fragment, at))
                paintWhole(next.fragment, at);
        }
    }

    // --- Inline boxes that paint whole ---

    // Visits the inline box `node` whole, with its opening part on the line at `at`: as a separate layer if the visitor
    // takes it, and otherwise with its clip path and its opacity around its own phases.
    void inlineWhole(LayoutNodeIndex node, LayoutWalkPlace at) {
        if (visitor.takesInlineLayer(node, at))
            return;
        PrLayoutStyleIndex style = layoutTreeNode(tree, node).style;
        bool clips = layoutStyle(styles, style).groups[PrLayoutGroup_Compositing] != 0 &&
            layoutCompositingStyle(styles, style).clipKind != PrLayoutClipKind_None;
        if (clips)
            visitor.pushClipPath(node, at);
        float opacity = layoutEffectStyle(styles, style).opacity;
        if (opacity < 1)
            visitor.pushOpacity(opacity);
        inlineBody(node, at);
        if (opacity < 1)
            visitor.popOpacity();
        if (clips)
            visitor.popClipPath();
    }

    // Visits what the inline box `node` paints itself, with its opening part on the line at `at`
    // (css-position-4/#paint-a-stacking-context): the boxes of its list below 0 if it is a stacking context, the blocks
    // in its rows, its floats and their floats, its parts and content line by line, and the boxes of its list at 0 and
    // above.
    void inlineBody(LayoutNodeIndex node, LayoutWalkPlace at) {
        bool context = !Visitor::kFlow && layoutIsStackingContext(tree, node);
        LayoutWalkPlace saved = place;
        bool visible = isVisible(node);
        if (context)
            paintList(node, at.base, true, 0);
        const LayoutPhase phases[] = {
            LayoutPhase_Blocks, LayoutPhase_Floats, LayoutPhase_Inlines, LayoutPhase_Outlines,
        };
        for (LayoutPhase phase : phases) {
            if (phase == LayoutPhase_Outlines && !drawsOutlines(node))
                break;
            LayoutPieces walked = layoutPiecesFrom(tree->cache, at.container, at.base, node, at.at);
            LayoutPiece piece{};
            while (layoutPiecesNext(walked, &piece))
                inlinePiece(piece, walked.lines.container, walked.lines.base, phase, visible);
        }
        place = saved;
        if (context)
            paintList(node, at.base, false, 0);
    }

    // Visits `piece` of an inline box for one phase: a row around a block inside the box, or the group of the box's
    // parts on a line and its content there. `container` is the fragment of the box's container that `piece` is in,
    // whose content space is `base`.
    void inlinePiece(const LayoutPiece& piece, const LayoutFragment* container, PrLayoutVec base, LayoutPhase phase,
            bool visible) {
        if (piece.kind == LayoutPieceKind_Row) {
            around(piece.fragment, piece.offset, phase);
            return;
        }
        place = LayoutWalkPlace{container, base, piece.at};
        const LayoutFragment* line = piece.fragment;
        // The group is part of its line, which the walk enters only where it would enter the whole line.
        if (phase == LayoutPhase_Floats) {
            lineFloats(line, piece.parts, piece.end);
        } else if ((phase == LayoutPhase_Inlines || phase == LayoutPhase_Outlines) &&
                visitor.enters(line, piece.offset)) {
            for (uint32_t k = piece.first; k < piece.parts; ++k) {
                const LayoutChild& part = line->children[k];
                PrLayoutRect rect = layoutRectAt(piece.offset + part.offset, part.fragment->extent);
                if (phase == LayoutPhase_Inlines)
                    visitor.box(part.fragment, rect, visible, false);
                else
                    visitor.outline(part.fragment, rect, visible);
            }
            if (phase == LayoutPhase_Inlines)
                lineRange(line, piece.offset, piece.parts, piece.end);
            else
                lineOutlines(line, piece.offset, piece.parts, piece.end);
        }
    }

    // --- Boxes ---

    // Visits a box that paints whole: as a separate layer if the visitor takes it, otherwise from the visitor's cached
    // recording of it, and otherwise whole.
    void paintWhole(const LayoutFragment* fragment, PrLayoutVec at) {
        if (visitor.takesLayer(fragment, at) || visitor.replay(fragment, at, LayoutPhase_Body))
            return;
        PrLayoutVec from = visitor.enterSubtree(fragment, at, LayoutPhase_Body);
        whole(fragment, from, false);
        visitor.leaveSubtree();
    }

    // Visits the block-level content of a box at `offset`: a table's track backgrounds before its parts, and its
    // collapsed borders after them (css-tables-3/#drawing-cell-backgrounds). The collapsed borders belong to the table,
    // so a table that is not visible draws none.
    void blocks(const LayoutFragment* fragment, PrLayoutVec offset) {
        bool table = (fragment->flags & LayoutFragmentFlag_Table) != 0;
        if (table)
            visitor.gridBackgrounds(fragment, offset);
        content(fragment, offset, LayoutPhase_Blocks);
        if (table && isVisible(fragment->node))
            visitor.gridBorders(fragment, offset);
    }

    // For a visitor that draws outlines, visits the outline of the box `fragment` at `offset`, if it has a node.
    void outline(const LayoutFragment* fragment, PrLayoutVec offset) {
        if (fragment->node != kPrLayoutNodeNone && drawsOutlines(fragment->node))
            visitor.outline(fragment, layoutRectAt(offset, fragment->extent), isVisible(fragment->node));
    }

    // For a visitor that draws outlines, visits the outlines of the boxes in the content of the box `fragment` at
    // `offset`.
    void contentOutlines(const LayoutFragment* fragment, PrLayoutVec offset) {
        if (fragment->kind != LayoutFragmentKind_Replaced && drawsOutlines(fragment->node))
            content(fragment, offset, LayoutPhase_Outlines);
    }

    // Returns true if the walk visits the outlines phase in the subtree of `node`: the visitor draws outlines, and a
    // box in the subtree may have one (LayoutTreeNode::leadsOutline). The subtree of an anonymous box,
    // kPrLayoutNodeNone, is visited, since the box around it leads to an outline.
    bool drawsOutlines(LayoutNodeIndex node) const {
        if constexpr (Visitor::kOutlines)
            return node == kPrLayoutNodeNone || layoutTreeNode(tree, node).leadsOutline;
        return false;
    }

    // Returns true if `fragment` is a line-clamp container's that holds floats, which may be in the container's
    // context.
    bool clampsContent(const LayoutFragment* fragment) const {
        if (styles->clampGroups == 0 || !layoutFragmentHoldsFloats(fragment) || fragment->node == kPrLayoutNodeNone ||
                fragment->kind != LayoutFragmentKind_Box)
            return false;
        return layoutBoxStyle(styles, layoutTreeNode(tree, fragment->node).style).continueMode !=
            PrLayoutContinue_Normal;
    }

    // Visits the content of a box at `offset` for one phase.
    void content(const LayoutFragment* fragment, PrLayoutVec offset, LayoutPhase phase) {
        if (phase == LayoutPhase_Floats && !layoutFragmentHoldsFloats(fragment))
            return;
        LayoutWalkEntered entered = enterContent(fragment, offset);
        PrLayoutVec base = entered.base;
        bool clamp = phase == LayoutPhase_Floats && clampsContent(fragment);
        clamps += clamp;
        // In a block container, each child's index is the walk's position among its lines (`place.at.child`). In an
        // anonymous block, it is the line within the enclosing container (`place.at.line`), and in an anonymous block
        // inside another, the index of the inner one moves to `place.at.box` (LayoutPieceAt). Each child's index is
        // written through `at`, with one store.
        LayoutWalkPlace saved = place;
        uint32_t ignored = 0;
        uint32_t* at = &ignored;
        if (fragment->kind == LayoutFragmentKind_Box) {
            if (fragment->node != kPrLayoutNodeNone) {
                place = LayoutWalkPlace{fragment, base, LayoutPieceAt{0, kLayoutPieceNone, kLayoutPieceNone}};
                at = &place.at.child;
            } else if (place.at.line == kLayoutPieceNone) {
                at = &place.at.line;
            } else if (place.at.box == kLayoutPieceNone) {
                place.at.box = place.at.line;
                at = &place.at.line;
            }
        }
        // Only a fragment with lines has floats anchored on them. A flex or grid container's children in flow are its
        // items.
        bool lines = (fragment->flags & LayoutFragmentFlag_Lines) != 0;
        bool items = fragment->kind == LayoutFragmentKind_Box && fragment->node != kPrLayoutNodeNone &&
            layoutChildrenAreItems(layoutTreeNode(tree, fragment->node).children);
        // The floats phase visits the runs that hold the children that are floats or that hold floats. The boxes out of
        // flow that a holder holds, which are its last children, paint from their stacking contexts' lists.
        uint32_t first = 0;
        uint32_t last = layoutFragmentHeldFirst(fragment);
        if (phase == LayoutPhase_Floats) {
            first = fragment->floatsFirst - fragment->floatsFirst % kPaintRun;
            last = fragment->floatsEnd;
        }
        for (uint32_t start = first; start < last;) {
            // A run ends where the phase's children end, before the boxes out of flow that a holder holds.
            uint32_t end = visitor.runEnd(fragment, start);
            if (end > last)
                end = last;
            if (visitor.replayRun(fragment, start, end, base, phase)) {
                start = end;
                continue;
            }
            bool run = visitor.enterRun(fragment, start, end, base, phase);
            for (uint32_t i = start; i < end; ++i) {
                *at = i;
                child(fragment->children[i], base, phase, lines, items);
            }
            if (run)
                visitor.leaveRun();
            start = end;
        }
        place = saved;
        if (phase == LayoutPhase_Inlines && (fragment->flags & LayoutFragmentFlag_Math) != 0 &&
                isVisible(fragment->node))
            visitor.math(fragment, base);
        clamps -= clamp;
        leaveContent(entered);
    }

    // Visits one child of a box's content, whose content space is at `base`, for one phase. `lines` is true if the box
    // has floats anchored on its lines among its children, and `items` is true if it is a flex container.
    void child(const LayoutChild& child, PrLayoutVec base, LayoutPhase phase, bool lines, bool items) {
        const LayoutFragment* c = child.fragment;
        // The floats phase reaches only floats, through the boxes that hold them.
        if (phase == LayoutPhase_Floats && (c->flags & LayoutFragmentFlag_Float) == 0 && !layoutFragmentHoldsFloats(c))
            return;
        // The outlines phase reaches only the boxes that lead to an outline.
        if (phase == LayoutPhase_Outlines && !drawsOutlines(c->node))
            return;
        // A box out of flow, and therefore its placeholder, paints from a list, as does a box that paints whole. A flow
        // visitor visits a box in flow that paints whole once: in the floats phase for a float, and otherwise in the
        // blocks phase.
        if ((c->flags & LayoutFragmentFlag_OutOfFlow) != 0 || c->kind == LayoutFragmentKind_Placeholder)
            return;
        if (layoutFragmentPaintsWhole(tree, c)) {
            bool floated = (c->flags & LayoutFragmentFlag_Float) != 0;
            if constexpr (Visitor::kFlow) {
                if (floated && phase == LayoutPhase_Floats)
                    floatBox(c, base + child.offset, true);
                else if (!floated && phase == LayoutPhase_Blocks)
                    whole(c, base + child.offset, false);
            }
            return;
        }
        // A float anchored on a line is a piece of an inline box around it that paints whole.
        if constexpr (!Visitor::kFlow) {
            if (lines && (c->flags & LayoutFragmentFlag_Float) != 0 && layoutInOwningInline(tree, c->node))
                return;
        }
        // A row is a piece of its inline box, which paints it if the box paints whole.
        if (c->kind == LayoutFragmentKind_Around && inlinePaintsWhole(c->node))
            return;
        PrLayoutVec at = base + child.offset;
        // A flex item paints in the same way as an inline-block, with its container's inline content, in order-modified
        // document order, which is the order of its container's children (css-flexbox-2/#painting).
        if (items) {
            if (phase == LayoutPhase_Inlines)
                atomic(c, at);
            return;
        }
        if (!visitor.enters(c, at))
            return;
        if (c->kind == LayoutFragmentKind_Line) {
            if (phase == LayoutPhase_Inlines)
                lineRange(c, at, 0, c->childCount);
            else if (phase == LayoutPhase_Outlines)
                lineOutlines(c, at, 0, c->childCount);
            return;
        }
        if ((c->flags & LayoutFragmentFlag_Float) != 0) {
            // A float paints in its stacking context's floats phase (CSS2/#floats).
            if (phase == LayoutPhase_Floats)
                floatBox(c, at, false);
            return;
        }
        // A block-level replaced box paints its decoration with the blocks and its content with the inlines
        // (CSS2/#painting-order).
        if (c->kind == LayoutFragmentKind_Replaced) {
            if (phase == LayoutPhase_Blocks)
                decorate(c, at, isVisible(c->node), false);
            else if (phase == LayoutPhase_Inlines)
                visitor.replaced(c, at, isVisible(c->node));
            else if (phase == LayoutPhase_Outlines)
                visitor.outline(c, layoutRectAt(at, c->extent), isVisible(c->node));
            return;
        }
        if (c->kind == LayoutFragmentKind_Around) {
            around(c, at, phase);
            return;
        }
        // A visitor can replay its cached recording of the subtree for this phase.
        if (visitor.replay(c, at, phase))
            return;
        // The visitor returns the offset from which it visits the subtree, in place of `at`.
        PrLayoutVec from = visitor.enterSubtree(c, at, phase);
        if (phase == LayoutPhase_Blocks && c->node != kPrLayoutNodeNone)
            decorate(c, from, isVisible(c->node), false);
        if (phase == LayoutPhase_Outlines && c->node != kPrLayoutNodeNone)
            visitor.outline(c, layoutRectAt(from, c->extent), isVisible(c->node));
        if (phase == LayoutPhase_Blocks)
            blocks(c, from);
        else
            content(c, from, phase);
        visitor.leaveSubtree();
    }

    // Visits an inline box's row at `at` for one phase. A row paints nothing and is new with each layout of its
    // container, so it is not a subtree of its own: the walk passes through it to the block it holds, which may be one.
    // This is kept separate from child, which every fragment passes through, because rows are rare.
    PR_NOINLINE void around(const LayoutFragment* c, PrLayoutVec at, LayoutPhase phase) {
        if (phase == LayoutPhase_Blocks || phase == LayoutPhase_Inlines)
            visitor.around(c, layoutRectAt(at, c->extent), isVisible(c->node), phase);
        content(c, at, phase);
    }

    // Pushes the effects of a box at `offset` that paints whole, and returns what it pushed, or only
    // LayoutPushed_Hidden if the box shows the back that it hides.
    LayoutPushed pushEffects(const LayoutFragment* fragment, PrLayoutVec offset) {
        LayoutPushed pushed = 0;
        if (fragment->node == kPrLayoutNodeNone)
            return pushed;
        PrLayoutStyleIndex style = nodeOf(fragment).style;
        const LayoutStyleTraits& traits = layoutStyleTraits(styles, style);
        if (traits.transforms) {
            bool hidden = false;
            PrDMatrix3 plane = layoutBoxPlane(tree, fragment, offset, &hidden);
            if (hidden)
                return LayoutPushed_Hidden;
            visitor.pushTransform(plane);
            pushed |= LayoutPushed_Transform;
        }
        if (traits.composites && layoutStyle(styles, style).groups[PrLayoutGroup_Compositing] != 0) {
            const PrLayoutCompositingStyle& compositing = layoutCompositingStyle(styles, style);
            if (compositing.clipKind != PrLayoutClipKind_None) {
                visitor.pushClipPath(fragment->node, LayoutWalkPlace{fragment, offset, LayoutPieceAt{}});
                pushed |= LayoutPushed_Clip;
            }
        }
        float opacity = traits.composites ? layoutEffectStyle(styles, style).opacity : 1;
        if (opacity < 1) {
            visitor.pushOpacity(opacity);
            pushed |= LayoutPushed_Opacity;
        }
        return pushed;
    }

    void popEffects(LayoutPushed pushed) {
        if ((pushed & LayoutPushed_Opacity) != 0)
            visitor.popOpacity();
        if ((pushed & LayoutPushed_Clip) != 0)
            visitor.popClipPath();
        if ((pushed & LayoutPushed_Transform) != 0)
            visitor.popTransform();
    }

    // Visits what a box that paints whole paints itself: its decoration; the boxes of its list below 0 if it is a
    // stacking context; its content in phases; and the boxes of its list at 0 and above if it is a stacking context.
    void body(const LayoutFragment* fragment, PrLayoutVec offset, bool root) {
        // A clip rectangle clips the box's own decoration too.
        bool clipped = fragment->node != kPrLayoutNodeNone && layoutFragmentClipped(tree, fragment);
        if (clipped)
            visitor.pushBoxClip(layoutClipRect(tree, fragment->node, layoutRectAt(offset, fragment->extent)));
        if (fragment->node != kPrLayoutNodeNone) {
            if (styles->wholeTableParts != 0 && layoutStyleTraits(styles, nodeOf(fragment).style).wholeTablePart)
                visitor.trackBackgrounds(fragment, offset);
            decorate(fragment, offset, isVisible(fragment->node), root);
        }
        if (fragment->kind == LayoutFragmentKind_Replaced)
            visitor.replaced(fragment, offset, isVisible(fragment->node));
        if (clipped)
            visitor.popBoxClip();
        // Each piece of a stacking context that a fragmentation break crossed paints the boxes of its list that it
        // holds, in their own containers. A fragment of the context that is not one of its pieces paints none.
        bool context = !Visitor::kFlow && fragment->node != kPrLayoutNodeNone &&
            layoutIsStackingContext(tree, fragment->node);
        uint32_t piece = 0;
        if (context && (fragment->flags & LayoutFragmentFlag_Continuation) != 0) {
            piece = layoutCacheSplitOf(tree->cache, fragment->node, fragment);
            context = piece != 0;
        }
        if (context)
            paintList(fragment->node, offset, true, piece);
        blocks(fragment, offset);
        content(fragment, offset, LayoutPhase_Floats);
        content(fragment, offset, LayoutPhase_Inlines);
        if (drawsOutlines(fragment->node)) {
            // A clip rectangle clips the box's own outline as it does its decoration.
            if (clipped)
                visitor.pushBoxClip(layoutClipRect(tree, fragment->node, layoutRectAt(offset, fragment->extent)));
            outline(fragment, offset);
            if (clipped)
                visitor.popBoxClip();
            contentOutlines(fragment, offset);
        }
        if (context)
            paintList(fragment->node, offset, false, piece);
    }

    // Visits a box that paints whole: its effects around its body.
    void whole(const LayoutFragment* fragment, PrLayoutVec offset, bool root) {
        LayoutPushed pushed = pushEffects(fragment, offset);
        if ((pushed & LayoutPushed_Hidden) != 0)
            return;
        body(fragment, offset, root);
        popEffects(pushed);
    }

    // Visits the recording of a box with a layer of its own, at the origin and in the containers it paints in, which a
    // visitor that records it separately is already in. For a box, visits the body of `node`, whose fragment is
    // `fragment`, which is the root's if `root` is true. For an inline box `node`, visits its pieces from the line
    // `opening` of its block container's fragment `fragment`.
    void layer(LayoutNodeIndex node, const LayoutFragment* fragment, LayoutPieceAt opening, bool root) {
        LayoutPositioned positioned = layoutNodePositioned(tree, node);
        chain.clear();
        layoutContainerChain(tree, LayoutContainerAt{positioned.container, positioned.containerPiece}, chain);
        for (uint32_t i = 0; i < chain.count; ++i)
            containers.push(LayoutWalkContainer{chain.data[i], kLayoutVecZero});
        if (node != fragment->node)
            inlineBody(node, LayoutWalkPlace{fragment, kLayoutVecZero, opening});
        else
            body(fragment, kLayoutVecZero, root);
    }

    // Visits the content of a root other than the viewport's, from the top left of its containing block, unscrolled.
    void otherRoot(const LayoutFragment* fragment) {
        if (fragment->childCount == 0)
            return;
        const LayoutChild& root = fragment->children[0];
        containers.push(LayoutWalkContainer{LayoutContainerAt{kLayoutContainerViewport, 0}, kLayoutVecZero});
        whole(root.fragment, root.offset, true);
    }

    // Visits the viewport's content, scrolled as the visitor says, and the root in it. The root's list holds the boxes
    // out of flow that the viewport holds.
    void viewport(const LayoutFragment* fragment) {
        if (fragment->childCount == 0)
            return;
        const LayoutChild& root = fragment->children[0];
        PrLayoutVec scroll = visitor.scrollViewport(layoutViewportScroll(tree, fragment));
        containers.push(LayoutWalkContainer{LayoutContainerAt{kLayoutContainerViewport, 0}, scroll});
        whole(root.fragment, root.offset - scroll, true);
    }

    // Visits a box of the top layer whose fragment of the viewport is `fragment`, in the viewport's content, scrolled
    // as the visitor says, or in the viewport itself if the box is fixed (layoutRootScrolls). Its list holds the boxes
    // out of flow that its viewport holds.
    void topLayer(const LayoutFragment* fragment) {
        if (fragment->childCount == 0)
            return;
        const LayoutChild& box = fragment->children[0];
        PrLayoutVec scroll = kLayoutVecZero;
        if (layoutRootScrolls(tree, box.fragment->node)) {
            scroll = visitor.scrollViewport(layoutViewportScroll(tree, tree->fragment));
            containers.push(LayoutWalkContainer{LayoutContainerAt{kLayoutContainerViewport, 0}, scroll});
        }
        whole(box.fragment, box.offset - scroll, false);
    }
};

// Visits the tree's last layout with `visitor`, from the viewport: the root, then each box of the top layer over it, in
// its order.
template <typename Visitor>
void layoutWalk(const LayoutTree* tree, Visitor& visitor) {
    if (tree->fragment == nullptr)
        return;
    LayoutWalk<Visitor> w{.tree = tree, .styles = tree->styles, .visitor = visitor};
    w.viewport(tree->fragment);
    for (const LayoutTopLayerBox& box : tree->topLayer) {
        if (box.fragment == nullptr)
            continue;
        w.release();
        w.topLayer(box.fragment);
    }
    w.release();
}

// Visits the content of the box `fragment` at `at`, but not the box itself, with a flow visitor
// (LayoutWalkVisitor::kFlow).
template <typename Visitor>
void layoutWalkFlow(const LayoutTree* tree, const LayoutFragment* fragment, PrLayoutVec at, Visitor& visitor) {
    static_assert(Visitor::kFlow);
    LayoutWalk<Visitor> w{.tree = tree, .styles = tree->styles, .visitor = visitor};
    w.blocks(fragment, at);
    w.content(fragment, at, LayoutPhase_Floats);
    w.content(fragment, at, LayoutPhase_Inlines);
    w.release();
}

// Visits `piece` of the inline box `node`, the group of its parts on one line and its content there, with a flow
// visitor. `at` holds the fragment of the box's container that `piece` is in and its content space.
template <typename Visitor>
void layoutWalkInlinePiece(const LayoutTree* tree, LayoutNodeIndex node, const LayoutWalkPlace& at,
        const LayoutPiece& piece, Visitor& visitor) {
    static_assert(Visitor::kFlow);
    LayoutWalk<Visitor> w{.tree = tree, .styles = tree->styles, .visitor = visitor};
    bool visible = w.isVisible(node);
    const LayoutPhase phases[] = {LayoutPhase_Blocks, LayoutPhase_Floats, LayoutPhase_Inlines};
    for (LayoutPhase phase : phases)
        w.inlinePiece(piece, at.container, at.base, phase, visible);
    w.release();
}

// Visits the last layout of a root other than the viewport's, whose fragment is `fragment`, with `visitor`.
template <typename Visitor>
void layoutWalkRoot(const LayoutTree* tree, const LayoutFragment* fragment, Visitor& visitor) {
    LayoutWalk<Visitor> w{.tree = tree, .styles = tree->styles, .visitor = visitor};
    w.otherRoot(fragment);
    w.release();
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
