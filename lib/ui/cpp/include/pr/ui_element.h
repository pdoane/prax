// Elements in C++: nodes of the layout tree created in immediate mode, and styled by short chained calls, each of which
// sets one property or a common group of them (pr/ui.h).
//
//     PrLayoutNode card = ui.div(root).flexCol().gap(8).p(16).rounded(12).bg(prColorFromHex(0x1e1b4b));
//     ui.span(card).textXl().bold().text("Hello");
//     if (ui.div(card).px(12).py(6).rounded(6).bg(blue).hoverBg(lighter).cursorPointer().text("Play").clicked())
//         restart();
//
// `div` creates its node at once, so a chain can ask about it as it goes: whether it was clicked, or is hovered. The
// calls of a chain write the element's style, which the builder turns into the node's record once the build creates its
// next element or returns. So an element's style is complete before its children are created, and its children inherit
// its text properties, as CSS's do. An element styled again after that opens again, at the cost of finding its record
// once more. Text properties that it sets then do not reach the children that it already has.
//
// The record is found through the context's memo (pr/ui.h, Records), so an element whose style is unchanged since the
// last frame costs one comparison of its style's bytes.
//
// A memo is a part of a build that a round keeps, unbuilt, while its inputs are unchanged (Memos, below).
//
// A builder is used from its PrUi's thread, during builds.

#pragma once

#include "pr/app.h"
#include "pr/base.h"
#include "pr/callback.h"
#include "pr/color.h"
#include "pr/construct.h"
#include "pr/font_set.h"
#include "pr/layout_frame.h"
#include "pr/layout_style.h"
#include "pr/layout_value.h"
#include "pr/path.h"
#include "pr/span.h"
#include "pr/string_view.h"
#include "pr/texture.h"
#include "pr/texture_cache.h"
#include "pr/type_traits.h"
#include "pr/ui.h"
#include "pr/ui_builder.h"
#include "pr/ui_text_edit.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

class UiBuilder;
class UiPlaced;
struct UiEdit;

// ---------------------------------------------------------------------------------------------------------------------
// Values

// A length along an axis. A number is px, so that `w(120)` reads as it means.
struct UiLength {
    PrLayoutLength value;

    PR_CONSTEXPR UiLength(float px) : value(prLayoutLengthPx(px)) {}
    PR_CONSTEXPR UiLength(int px) : value(prLayoutLengthPx(float(px))) {}
    explicit PR_CONSTEXPR UiLength(PrLayoutLength length) : value(length) {}
};

// Return a percentage of the containing block, all of it, and auto.
inline PR_CONSTEXPR UiLength uiPct(float percent) {
    return UiLength(prLayoutLengthPercent(percent));
}
inline PR_CONSTEXPR UiLength uiFull() {
    return UiLength(prLayoutLengthPercent(100));
}
inline PR_CONSTEXPR UiLength uiAuto() {
    return UiLength(prLayoutLengthAuto());
}

// Return the sizes that content gives: its smallest, its largest, and the room available clamped between them.
inline PR_CONSTEXPR UiLength uiMinContent() {
    return UiLength(prLayoutLengthMinContent());
}
inline PR_CONSTEXPR UiLength uiMaxContent() {
    return UiLength(prLayoutLengthMaxContent());
}
inline PR_CONSTEXPR UiLength uiFitContent() {
    return UiLength(prLayoutLengthFitContent());
}

// The steps of the scales of container widths and of blurs.
enum : uint8_t {
    UiSize_3xs,
    UiSize_2xs,
    UiSize_Xs,
    UiSize_Sm,
    UiSize_Md,
    UiSize_Lg,
    UiSize_Xl,
    UiSize_2xl,
    UiSize_3xl,
    UiSize_4xl,
    UiSize_5xl,
    UiSize_6xl,
    UiSize_7xl,
};
typedef uint8_t UiSize;

// Returns the width in px of a container of `size`, from 256 at UiSize_3xs to 1280 at UiSize_7xl.
inline UiLength uiContainer(UiSize size) {
    constexpr float kWidths[] = {256, 288, 320, 384, 448, 512, 576, 672, 768, 896, 1024, 1152, 1280};
    return UiLength(kWidths[size]);
}

// Returns the standard deviation in px of a blur of `size`, from 4 at UiSize_Xs to 64 at UiSize_3xl. The steps outside
// that range take its ends.
inline float uiBlur(UiSize size) {
    constexpr float kBlurs[] = {4, 4, 4, 8, 12, 16, 24, 40, 64, 64, 64, 64, 64};
    return kBlurs[size];
}

// Returns the cubic Bézier easing through (x1, y1) and (x2, y2).
inline PrLayoutEasing uiCubicBezier(double x1, double y1, double x2, double y2) {
    return PrLayoutEasing{.x1 = x1, .y1 = y1, .x2 = x2, .y2 = y2, .kind = PrLayoutEasingKind_CubicBezier};
}

// ---------------------------------------------------------------------------------------------------------------------
// Animations

// The easing curves of transitions and animations: linear, ease-in, ease-out and ease-in-out.
enum : uint8_t {
    UiEase_Linear,
    UiEase_In,
    UiEase_Out,
    UiEase_InOut,
};
typedef uint8_t UiEase;

// When an animation runs, from `start` on the clock of the round's time (UiBuilder::time), with its other times in
// milliseconds, and how its iterations play: each from its start to its end, or, if they alternate, every other one
// back (PrUiAnimation).
struct UiAnimation {
    PrClockTime start;
    double delay = 0;
    double duration = 300;
    double iterations = 1;          // may be infinite
    bool alternate = false;
    UiEase ease = UiEase_InOut;
};

// Returns `animation` as lib/ui's builder times it, with its ease as a cubic Bézier curve: ease-in is (0.4, 0, 1, 1),
// ease-out (0, 0, 0.2, 1), and ease-in-out (0.4, 0, 0.2, 1).
inline PrUiAnimation uiAnimationTiming(const UiAnimation& animation) {
    PrUiAnimation timing = prUiAnimationDefault(animation.start);
    timing.delay = animation.delay;
    timing.duration = animation.duration;
    timing.iterations = animation.iterations;
    timing.alternate = animation.alternate;
    switch (animation.ease) {
        case UiEase_Linear: timing.easing = prLayoutEasingLinear(); break;
        case UiEase_In: timing.easing = uiCubicBezier(0.4, 0, 1, 1); break;
        case UiEase_Out: timing.easing = uiCubicBezier(0, 0, 0.2, 1); break;
        default: break;
    }
    return timing;
}

// Where an element is while it is away, which it animates in from and out to (PrUiAway): its opacity, its scale about
// its transform origin, and its translation along each axis. Each value is home unless it is set.
struct UiAway {
    float opacity = 1;
    float scale = 1;
    UiLength translateX = 0;
    UiLength translateY = 0;
};

// Returns `away` as lib/ui's builder places it.
inline PrUiAway uiAwayOf(const UiAway& away) {
    return PrUiAway{
        .opacity = away.opacity,
        .scale = away.scale,
        .translateX = away.translateX.value,
        .translateY = away.translateY.value,
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// Gradients

// A color stop of a gradient: its color, and its place along the gradient from 0 to 1, or below 0 for halfway between
// the stops around it, as CSS places a stop without a position. A hint between two stops (uiHint) has no color, and its
// place is where their colors mix half and half.
struct UiColorStop {
    PrColor color;
    float position = -1;
    bool hint = false;
};

// Returns the hint between two stops at `position`.
inline UiColorStop uiHint(float position) {
    return UiColorStop{.position = position, .hint = true};
}

// ---------------------------------------------------------------------------------------------------------------------
// Elements

// The style calls of an element, which UiElement and UiPlaced share: each appends an op to the element's style, which
// applies where the element's place says, and returns the element as `Self`, so that calls chain. An element converts
// to its node.
template <typename Self>
class UiStyleCalls {
public:
    // The element's node.
    PrLayoutNode node() const { return node_; }
    operator PrLayoutNode() const { return node_; }

    // --- Ops ---

    // Appends `op`, or each of `ops`, a style kept as data, to the element's style. An op that says where it applies
    // (prUiOpWhere) applies there; any other applies where the element's calls do.
    Self& op(PrUiOp op) { return set(op); }
    Self& ops(Span<const PrUiOp> ops) {
        for (PrUiOp op : ops)
            set(op);
        return self();
    }

    // The element where its style calls apply only where it is first, not first, last, not last, odd or even among its
    // siblings (PrUiWhere), or to each of its children instead, after their own styles, which they override. The two
    // combine, as children().notFirst() styles each child but the first. What is not style, as input, is the element's
    // wherever it is, so the element that these return takes style calls alone.
    UiPlaced first() const;
    UiPlaced notFirst() const;
    UiPlaced last() const;
    UiPlaced notLast() const;
    UiPlaced odd() const;
    UiPlaced even() const;
    UiPlaced children() const;

    // --- Layout ---

    // The box that the element makes. `inlineBox` is CSS's display: inline, and `contents` makes no box of the
    // element's own (kPrUiDisplayContents).
    Self& block() { return display(PrLayoutDisplay_Block); }
    Self& inlineBlock() { return display(PrLayoutDisplay_InlineBlock); }
    Self& inlineBox() { return display(PrLayoutDisplay_Inline); }
    Self& flowRoot() { return display(PrLayoutDisplay_FlowRoot); }
    Self& flex() { return display(PrLayoutDisplay_Flex); }
    Self& inlineFlex() { return display(PrLayoutDisplay_InlineFlex); }
    Self& grid() { return display(PrLayoutDisplay_Grid); }
    Self& inlineGrid() { return display(PrLayoutDisplay_InlineGrid); }
    Self& table() { return display(PrLayoutDisplay_Table); }
    Self& inlineTable() { return display(PrLayoutDisplay_InlineTable); }
    Self& tableCaption() { return display(PrLayoutDisplay_TableCaption); }
    Self& tableCell() { return display(PrLayoutDisplay_TableCell); }
    Self& tableColumn() { return display(PrLayoutDisplay_TableColumn); }
    Self& tableColumnGroup() { return display(PrLayoutDisplay_TableColumnGroup); }
    Self& tableFooterGroup() { return display(PrLayoutDisplay_TableFooterGroup); }
    Self& tableHeaderGroup() { return display(PrLayoutDisplay_TableHeaderGroup); }
    Self& tableRowGroup() { return display(PrLayoutDisplay_TableRowGroup); }
    Self& tableRow() { return display(PrLayoutDisplay_TableRow); }
    Self& contents() { return display(kPrUiDisplayContents); }
    Self& hidden() { return display(PrLayoutDisplay_None); }
    Self& display(PrLayoutDisplay display) { return set(prUiOpDisplay(display)); }

    // A flex or grid container whose display keeps the outside that it had, as the calls that set a container's flex
    // direction or grid tracks make it: an inline-level element stays inline-level (prUiOpDisplayInside).
    Self& flexInside() { return set(prUiOpDisplayInside(PrLayoutDisplay_Flex)); }
    Self& gridInside() { return set(prUiOpDisplayInside(PrLayoutDisplay_Grid)); }

    // How the element is positioned.
    Self& positionStatic() { return set(prUiOpPosition(PrLayoutPosition_Static)); }
    Self& relative() { return set(prUiOpPosition(PrLayoutPosition_Relative)); }
    Self& absolute() { return set(prUiOpPosition(PrLayoutPosition_Absolute)); }
    Self& fixed() { return set(prUiOpPosition(PrLayoutPosition_Fixed)); }
    Self& sticky() { return set(prUiOpPosition(PrLayoutPosition_Sticky)); }

    // A positioned box's insets: on every side, on both sides of an axis, or on one, the start and end by the element's
    // direction.
    Self& inset(UiLength l) { return set(prUiOpInset(PrUiSideFlag_All, l.value)); }
    Self& insetX(UiLength l) { return set(prUiOpInset(PrUiSideFlag_X, l.value)); }
    Self& insetY(UiLength l) { return set(prUiOpInset(PrUiSideFlag_Y, l.value)); }
    Self& start(UiLength l) { return set(prUiOpInset(PrUiSideFlag_Start, l.value)); }
    Self& end(UiLength l) { return set(prUiOpInset(PrUiSideFlag_End, l.value)); }
    Self& top(UiLength l) { return set(prUiOpInset(PrUiSideFlag_Top, l.value)); }
    Self& right(UiLength l) { return set(prUiOpInset(PrUiSideFlag_Right, l.value)); }
    Self& bottom(UiLength l) { return set(prUiOpInset(PrUiSideFlag_Bottom, l.value)); }
    Self& left(UiLength l) { return set(prUiOpInset(PrUiSideFlag_Left, l.value)); }

    // Floats, and the floats that the element clears.
    Self& floatStart() { return set(prUiOpFloat(PrLayoutFloat_InlineStart)); }
    Self& floatEnd() { return set(prUiOpFloat(PrLayoutFloat_InlineEnd)); }
    Self& floatLeft() { return set(prUiOpFloat(PrLayoutFloat_Left)); }
    Self& floatRight() { return set(prUiOpFloat(PrLayoutFloat_Right)); }
    Self& floatNone() { return set(prUiOpFloat(PrLayoutFloat_None)); }
    Self& clearStart() { return set(prUiOpClear(PrLayoutClear_InlineStart)); }
    Self& clearEnd() { return set(prUiOpClear(PrLayoutClear_InlineEnd)); }
    Self& clearLeft() { return set(prUiOpClear(PrLayoutClear_Left)); }
    Self& clearRight() { return set(prUiOpClear(PrLayoutClear_Right)); }
    Self& clearBoth() { return set(prUiOpClear(PrLayoutClear_Both)); }
    Self& clearNone() { return set(prUiOpClear(PrLayoutClear_None)); }

    // Columns that the element's content flows through: how many, or as many as fit at least `width` wide; where the
    // content breaks between them; and whether a box that breaks draws its decoration on each fragment whole.
    Self& columns(uint32_t count) { return set(prUiOpColumnCount(count)); }
    Self& columnsWidth(UiLength width) { return set(prUiOpColumnWidth(width.value)); }
    Self& breakBefore(PrLayoutBreak value) { return set(prUiOpBreakBefore(value)); }
    Self& breakAfter(PrLayoutBreak value) { return set(prUiOpBreakAfter(value)); }
    Self& breakInside(PrLayoutBreakInside value) { return set(prUiOpBreakInside(value)); }
    Self& boxDecorationClone() { return set(prUiOpBoxDecorationBreak(PrLayoutBoxDecorationBreak_Clone)); }
    Self& boxDecorationSlice() { return set(prUiOpBoxDecorationBreak(PrLayoutBoxDecorationBreak_Slice)); }

    // How the content fills the columns, whether the element spans every column of the block around it, and the rule
    // between the columns, solid unless its style says otherwise and in the text's color without one.
    Self& columnFill(PrLayoutColumnFill fill) { return set(prUiOpColumnFill(fill)); }
    Self& columnSpanAll() { return set(prUiOpColumnSpan(PrLayoutColumnSpan_All)); }
    Self& columnSpanNone() { return set(prUiOpColumnSpan(PrLayoutColumnSpan_None)); }
    Self& columnRule(float width) { return set(prUiOpColumnRuleWidth(width)); }
    Self& columnRule(float width, PrColor color) { return columnRule(width).columnRuleColor(color); }
    Self& columnRuleColor(PrColor color) { return set(prUiOpColumnRuleColor(color)); }
    Self& columnRuleStyle(PrDrawBorderStyle style) { return set(prUiOpColumnRuleStyle(style)); }

    // Whether an element's sizes include its padding and border, which they do unless it sizes its content box instead.
    Self& boxBorder() { return set(prUiOpBoxSizing(PrLayoutBoxSizing_BorderBox)); }
    Self& boxContent() { return set(prUiOpBoxSizing(PrLayoutBoxSizing_ContentBox)); }

    // The ratio of width to height.
    Self& aspectRatio(float ratio) { return set(prUiOpAspectRatio(ratio)); }
    Self& aspectSquare() { return aspectRatio(1); }
    Self& aspectVideo() { return aspectRatio(16.0f / 9.0f); }
    Self& aspectAuto() { return aspectRatio(0); }

    // What of the element is independent of the rest of the tree (PrUiContainFlags).
    Self& contain(PrUiContainFlags flags) { return set(prUiOpContain(flags)); }
    Self& containNone() { return contain(0); }
    Self& containSize() { return contain(PrUiContainFlag_Size); }
    Self& containInlineSize() { return contain(PrUiContainFlag_InlineSize); }
    Self& containLayout() { return contain(PrUiContainFlag_Layout); }
    Self& containPaint() { return contain(PrUiContainFlag_Paint); }
    Self& containContent() { return contain(PrUiContainFlag_Content); }
    Self& containStrict() { return contain(PrUiContainFlag_Strict); }

    // Whether the element is a container that queries of its size read: along its inline axis, which is the size that a
    // query most often reads, along both, which fixes its block size too, or neither.
    Self& container() { return containerType(PrLayoutContainerType_InlineSize); }
    Self& containerSize() { return containerType(PrLayoutContainerType_Size); }
    Self& containerNormal() { return containerType(PrLayoutContainerType_Normal); }
    Self& containerType(PrLayoutContainerType type) { return set(prUiOpContainerType(type)); }

    // The size that an element with size containment takes in place of its content's.
    Self& containIntrinsicSize(UiLength width, UiLength height) {
        return set(prUiOpContainIntrinsicSize(width.value, height.value));
    }

    // Whether the element is a group that its descendants blend within (prUiOpIsolate).
    Self& isolate() { return set(prUiOpIsolate(true)); }
    Self& isolationAuto() { return set(prUiOpIsolate(false)); }

    // How the content of a replaced element, such as an image or a path, fits its content box, as CSS's object-fit
    // does, and where the fitted content sits in the room that its fit leaves or crops: a length from the left and one
    // from the top, of which a percentage is a fraction of that room. The defaults are Fill and the center.
    Self& objectFill() { return set(prUiOpObjectFit(PrLayoutObjectFit_Fill)); }
    Self& objectContain() { return set(prUiOpObjectFit(PrLayoutObjectFit_Contain)); }
    Self& objectCover() { return set(prUiOpObjectFit(PrLayoutObjectFit_Cover)); }
    Self& objectNone() { return set(prUiOpObjectFit(PrLayoutObjectFit_None)); }
    Self& objectScaleDown() { return set(prUiOpObjectFit(PrLayoutObjectFit_ScaleDown)); }
    Self& objectPosition(UiLength x, UiLength y) { return set(prUiOpObjectPosition(x.value, y.value)); }
    Self& objectCenter() { return objectPosition(uiPct(50), uiPct(50)); }
    Self& objectTop() { return objectPosition(uiPct(50), uiPct(0)); }
    Self& objectBottom() { return objectPosition(uiPct(50), uiPct(100)); }
    Self& objectLeft() { return objectPosition(uiPct(0), uiPct(50)); }
    Self& objectRight() { return objectPosition(uiPct(100), uiPct(50)); }

    // Overflow: shown, clipped, or a scroll container in one or both axes, which the user scrolls with the wheel. A
    // container that scrolls shows its scrollbars always, and one that scrolls when needed (Auto) shows them while its
    // content overflows. Clip clips without making a scroll container; Hidden makes one that only code scrolls.
    Self& overflowVisible() { return overflow(PrLayoutOverflow_Visible, PrLayoutOverflow_Visible); }
    Self& overflowClip() { return overflow(PrLayoutOverflow_Clip, PrLayoutOverflow_Clip); }
    Self& overflowHidden() { return overflow(PrLayoutOverflow_Hidden, PrLayoutOverflow_Hidden); }
    Self& overflowScroll() { return overflow(PrLayoutOverflow_Scroll, PrLayoutOverflow_Scroll); }
    Self& overflowXScroll() { return overflow(PrLayoutOverflow_Scroll, PrLayoutOverflow_Hidden); }
    Self& overflowYScroll() { return overflow(PrLayoutOverflow_Hidden, PrLayoutOverflow_Scroll); }
    Self& overflowAuto() { return overflow(PrLayoutOverflow_Auto, PrLayoutOverflow_Auto); }
    Self& overflowXAuto() { return overflow(PrLayoutOverflow_Auto, PrLayoutOverflow_Hidden); }
    Self& overflowYAuto() { return overflow(PrLayoutOverflow_Hidden, PrLayoutOverflow_Auto); }
    Self& overflow(PrLayoutOverflow x, PrLayoutOverflow y) {
        set(prUiOpOverflowX(x));
        return set(prUiOpOverflowY(y));
    }

    // What a scroll at the end of the element does to the scroll containers around it.
    Self& overscroll(PrLayoutOverscroll overscroll) { return overscrollX(overscroll).overscrollY(overscroll); }
    Self& overscrollX(PrLayoutOverscroll overscroll) { return set(prUiOpOverscrollX(overscroll)); }
    Self& overscrollY(PrLayoutOverscroll overscroll) { return set(prUiOpOverscrollY(overscroll)); }

    // Where an element whose overflow clips cuts its content off: `px` outside the edge of `box` on every side.
    Self& overflowClipMargin(float px, PrLayoutVisualBox box = PrLayoutVisualBox_PaddingBox) {
        return set(prUiOpOverflowClipMargin(PrUiSideFlag_All, box, px));
    }

    // What clips the element and what it holds: a basic shape placed in `box`, the edges of `box` with the element's
    // corners, or nothing.
    Self& clipPath(const PrLayoutShape& shape, PrLayoutGeometryBox box = PrLayoutGeometryBox_BorderBox) {
        return set(prUiOpClipPathShape(prLayoutShapeIntern(prUiBuilderTree(builder_), &shape), box));
    }
    Self& clipPathBox(PrLayoutGeometryBox box) { return set(prUiOpClipPathBox(box)); }
    Self& clipPathNone() { return set(prUiOpClipPathNone()); }

    // `invisible` makes an element that takes room and draws nothing; `collapse` removes a table's row or column.
    Self& visible() { return set(prUiOpVisibility(PrUiVisibility_Visible)); }
    Self& invisible() { return set(prUiOpVisibility(PrUiVisibility_Hidden)); }
    Self& collapse() { return set(prUiOpVisibility(PrUiVisibility_Collapse)); }

    Self& z(int32_t level) { return set(prUiOpZIndex(level)); }

    // --- Flexbox and grid ---

    Self& basis(UiLength length) { return set(prUiOpFlexBasis(length.value)); }
    Self& basisAuto() { return basis(uiAuto()); }
    Self& flexRow() { return flexInside().set(prUiOpFlexDirection(PrLayoutFlexDirection_Row)); }
    Self& flexRowReverse() { return flexInside().set(prUiOpFlexDirection(PrLayoutFlexDirection_RowReverse)); }
    Self& flexCol() { return flexInside().set(prUiOpFlexDirection(PrLayoutFlexDirection_Column)); }
    Self& flexColReverse() { return flexInside().set(prUiOpFlexDirection(PrLayoutFlexDirection_ColumnReverse)); }
    Self& flexWrap() { return set(prUiOpFlexWrap(PrLayoutFlexWrap_Wrap)); }
    Self& flexWrapReverse() { return set(prUiOpFlexWrap(PrLayoutFlexWrap_WrapReverse)); }
    Self& flexNowrap() { return set(prUiOpFlexWrap(PrLayoutFlexWrap_NoWrap)); }

    // How a flex item grows and shrinks from its basis, and the common combinations of all three: equal shares from
    // nothing, shares from its size, shrinking only, and neither.
    Self& flex1() { return grow(1).shrink(1).basis(0); }
    Self& flexAuto() { return grow(1).shrink(1).basisAuto(); }
    Self& flexInitial() { return grow(0).shrink(1).basisAuto(); }
    Self& flexNone() { return grow(0).shrink(0).basisAuto(); }
    Self& grow(float factor = 1) { return set(prUiOpFlexGrow(factor)); }
    Self& shrink(float factor = 1) { return set(prUiOpFlexShrink(factor)); }
    Self& shrink0() { return shrink(0); }

    // The order of an item among its container's items.
    Self& order(int32_t order) { return set(prUiOpOrder(order)); }
    Self& orderFirst() { return order(INT32_MIN); }
    Self& orderLast() { return order(INT32_MAX); }
    Self& orderNone() { return order(0); }

    // A grid container of `count` columns or rows, by default equal ones, each a share of the room that may shrink
    // below its content, as repeat(count, minmax(0, 1fr)); or each as wide or tall as its content with
    // PrUiGridTrack_Auto; or of the tracks of `tracks`. Each makes the element a grid container (gridInside).
    Self& gridCols(uint32_t count, PrUiGridTrack track = PrUiGridTrack_Share) {
        return gridInside().set(prUiOpGridColumns(count, track));
    }
    Self& gridCols(const PrLayoutGridTrackList& tracks) {
        return gridInside().set(prUiOpGridColumnTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder_), &tracks)));
    }
    Self& gridRows(uint32_t count, PrUiGridTrack track = PrUiGridTrack_Share) {
        return gridInside().set(prUiOpGridRows(count, track));
    }
    Self& gridRows(const PrLayoutGridTrackList& tracks) {
        return gridInside().set(prUiOpGridRowTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder_), &tracks)));
    }

    // The areas that a grid container's template names.
    Self& gridAreas(const PrLayoutGridAreas& areas) {
        return set(prUiOpGridAreas(prLayoutGridAreasIntern(prUiBuilderTree(builder_), &areas)));
    }

    // A grid item's lines: where it starts and ends, counting from 1, or back from the end of the explicit grid if
    // negative, or auto, or any grid line (prUiGridLine and the like); how many tracks it spans; the whole of the
    // explicit grid; or an area of its grid's template. Items that start at the same lines share a cell.
    Self& colSpan(uint32_t count) { return colEnd(prUiGridSpan(count)); }
    Self& colSpanFull() { return colStart(1).colEnd(-1); }
    Self& colStart(int32_t line) { return colStart(prUiGridLine(line)); }
    Self& colStart(PrLayoutGridLine line) { return set(prUiOpGridColumnStart(line)); }
    Self& colEnd(int32_t line) { return colEnd(prUiGridLine(line)); }
    Self& colEnd(PrLayoutGridLine line) { return set(prUiOpGridColumnEnd(line)); }
    Self& colAuto() { return colStart(0).colEnd(0); }
    Self& rowSpan(uint32_t count) { return rowEnd(prUiGridSpan(count)); }
    Self& rowSpanFull() { return rowStart(1).rowEnd(-1); }
    Self& rowStart(int32_t line) { return rowStart(prUiGridLine(line)); }
    Self& rowStart(PrLayoutGridLine line) { return set(prUiOpGridRowStart(line)); }
    Self& rowEnd(int32_t line) { return rowEnd(prUiGridLine(line)); }
    Self& rowEnd(PrLayoutGridLine line) { return set(prUiOpGridRowEnd(line)); }
    Self& rowAuto() { return rowStart(0).rowEnd(0); }
    Self& gridArea(PrLayoutName area) {
        PrLayoutGridLine edge = prUiGridNamedLine(area, 0);
        return rowStart(edge).colStart(edge).rowEnd(edge).colEnd(edge);
    }

    // How items without lines are placed, and how the implicit tracks that they make are sized.
    Self& gridFlowRow() { return set(prUiOpGridAutoFlow(0)); }
    Self& gridFlowCol() { return set(prUiOpGridAutoFlow(PrLayoutGridAutoFlowFlag_Column)); }
    Self& gridFlowDense() { return set(prUiOpGridAutoFlow(PrLayoutGridAutoFlowFlag_Dense)); }
    Self& gridFlowColDense() {
        return set(prUiOpGridAutoFlow(PrLayoutGridAutoFlowFlag_Column | PrLayoutGridAutoFlowFlag_Dense));
    }
    Self& autoCols(PrUiGridAuto track) { return set(prUiOpGridAutoColumns(track)); }
    Self& autoCols(const PrLayoutGridTrackList& tracks) {
        return set(prUiOpGridAutoColumnTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder_), &tracks)));
    }
    Self& autoRows(PrUiGridAuto track) { return set(prUiOpGridAutoRows(track)); }
    Self& autoRows(const PrLayoutGridTrackList& tracks) {
        return set(prUiOpGridAutoRowTracks(prLayoutGridTracksIntern(prUiBuilderTree(builder_), &tracks)));
    }

    // The gaps between a container's items: both, between columns, or between rows.
    Self& gap(UiLength length) { return gapX(length).gapY(length); }
    Self& gapX(UiLength length) { return set(prUiOpColumnGap(length.value)); }
    Self& gapY(UiLength length) { return set(prUiOpRowGap(length.value)); }

    // Alignment: of the container's lines or tracks along the main axis (justify) and across it (content), of its items
    // in their areas (justifyItems, items), and of the element in its own (justifySelf, self), with place- setting both
    // axes. A safe alignment keeps content that overflows from overflowing its start.
    Self& justifyStart() { return justify(PrLayoutAlignment_FlexStart); }
    Self& justifyEnd() { return justify(PrLayoutAlignment_FlexEnd); }
    Self& justifyEndSafe() { return justify(PrLayoutAlignment_FlexEnd | PrLayoutAlignmentFlag_Safe); }
    Self& justifyCenter() { return justify(PrLayoutAlignment_Center); }
    Self& justifyCenterSafe() { return justify(PrLayoutAlignment_Center | PrLayoutAlignmentFlag_Safe); }
    Self& justifyBetween() { return justify(PrLayoutAlignment_SpaceBetween); }
    Self& justifyAround() { return justify(PrLayoutAlignment_SpaceAround); }
    Self& justifyEvenly() { return justify(PrLayoutAlignment_SpaceEvenly); }
    Self& justifyStretch() { return justify(PrLayoutAlignment_Stretch); }
    Self& justifyNormal() { return justify(PrLayoutAlignment_Normal); }
    Self& justifyItemsStart() { return justifyItems(PrLayoutAlignment_Start); }
    Self& justifyItemsEnd() { return justifyItems(PrLayoutAlignment_End); }
    Self& justifyItemsCenter() { return justifyItems(PrLayoutAlignment_Center); }
    Self& justifyItemsStretch() { return justifyItems(PrLayoutAlignment_Stretch); }
    Self& justifySelfAuto() { return justifySelf(PrLayoutAlignment_Auto); }
    Self& justifySelfStart() { return justifySelf(PrLayoutAlignment_Start); }
    Self& justifySelfEnd() { return justifySelf(PrLayoutAlignment_End); }
    Self& justifySelfCenter() { return justifySelf(PrLayoutAlignment_Center); }
    Self& justifySelfStretch() { return justifySelf(PrLayoutAlignment_Stretch); }
    Self& contentStart() { return alignContent(PrLayoutAlignment_FlexStart); }
    Self& contentEnd() { return alignContent(PrLayoutAlignment_FlexEnd); }
    Self& contentCenter() { return alignContent(PrLayoutAlignment_Center); }
    Self& contentBetween() { return alignContent(PrLayoutAlignment_SpaceBetween); }
    Self& contentAround() { return alignContent(PrLayoutAlignment_SpaceAround); }
    Self& contentEvenly() { return alignContent(PrLayoutAlignment_SpaceEvenly); }
    Self& contentStretch() { return alignContent(PrLayoutAlignment_Stretch); }
    Self& itemsStart() { return items(PrLayoutAlignment_FlexStart); }
    Self& itemsEnd() { return items(PrLayoutAlignment_FlexEnd); }
    Self& itemsEndSafe() { return items(PrLayoutAlignment_FlexEnd | PrLayoutAlignmentFlag_Safe); }
    Self& itemsCenter() { return items(PrLayoutAlignment_Center); }
    Self& itemsCenterSafe() { return items(PrLayoutAlignment_Center | PrLayoutAlignmentFlag_Safe); }
    Self& itemsBaseline() { return items(PrLayoutAlignment_Baseline); }
    Self& itemsBaselineLast() { return items(PrLayoutAlignment_LastBaseline); }
    Self& itemsStretch() { return items(PrLayoutAlignment_Stretch); }
    Self& selfAuto() { return alignSelf(PrLayoutAlignment_Auto); }
    Self& selfStart() { return alignSelf(PrLayoutAlignment_FlexStart); }
    Self& selfEnd() { return alignSelf(PrLayoutAlignment_FlexEnd); }
    Self& selfCenter() { return alignSelf(PrLayoutAlignment_Center); }
    Self& selfStretch() { return alignSelf(PrLayoutAlignment_Stretch); }
    Self& selfBaseline() { return alignSelf(PrLayoutAlignment_Baseline); }
    Self& placeContent(PrLayoutAlignment a) { return alignContent(a).justify(a); }
    Self& placeItems(PrLayoutAlignment a) { return items(a).justifyItems(a); }
    Self& placeSelf(PrLayoutAlignment a) { return alignSelf(a).justifySelf(a); }
    Self& justify(PrLayoutAlignment a) { return set(prUiOpJustifyContent(a)); }
    Self& justifyItems(PrLayoutAlignment a) { return set(prUiOpJustifyItems(a)); }
    Self& justifySelf(PrLayoutAlignment a) { return set(prUiOpJustifySelf(a)); }
    Self& alignContent(PrLayoutAlignment a) { return set(prUiOpAlignContent(a)); }
    Self& items(PrLayoutAlignment a) { return set(prUiOpAlignItems(a)); }
    Self& alignSelf(PrLayoutAlignment a) { return set(prUiOpAlignSelf(a)); }

    // --- Spacing ---

    // Padding and margins: on every side, on both sides of an axis, or on one, the start and end by the element's
    // direction.
    Self& p(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_All, l.value)); }
    Self& px(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_X, l.value)); }
    Self& py(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_Y, l.value)); }
    Self& ps(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_Start, l.value)); }
    Self& pe(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_End, l.value)); }
    Self& pt(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_Top, l.value)); }
    Self& pr(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_Right, l.value)); }
    Self& pb(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_Bottom, l.value)); }
    Self& pl(UiLength l) { return set(prUiOpPadding(PrUiSideFlag_Left, l.value)); }
    Self& m(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_All, l.value)); }
    Self& mx(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_X, l.value)); }
    Self& my(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_Y, l.value)); }
    Self& ms(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_Start, l.value)); }
    Self& me(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_End, l.value)); }
    Self& mt(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_Top, l.value)); }
    Self& mr(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_Right, l.value)); }
    Self& mb(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_Bottom, l.value)); }
    Self& ml(UiLength l) { return set(prUiOpMargin(PrUiSideFlag_Left, l.value)); }
    Self& mAuto() { return m(uiAuto()); }
    Self& mxAuto() { return mx(uiAuto()); }
    Self& myAuto() { return my(uiAuto()); }
    Self& msAuto() { return ms(uiAuto()); }
    Self& meAuto() { return me(uiAuto()); }
    Self& mtAuto() { return mt(uiAuto()); }
    Self& mrAuto() { return mr(uiAuto()); }
    Self& mbAuto() { return mb(uiAuto()); }
    Self& mlAuto() { return ml(uiAuto()); }

    // The space between the element's children, which each child after the first takes as its margin on its inline
    // start or its top (prUiOpSpaceX).
    Self& spaceX(UiLength l) { return set(prUiOpSpaceX(l.value)); }
    Self& spaceY(UiLength l) { return set(prUiOpSpaceY(l.value)); }

    // --- Sizing ---

    Self& w(UiLength length) { return set(prUiOpWidth(length.value)); }
    Self& h(UiLength length) { return set(prUiOpHeight(length.value)); }
    Self& size(UiLength length) { return w(length).h(length); }
    Self& wAuto() { return w(uiAuto()); }
    Self& hAuto() { return h(uiAuto()); }
    Self& sizeAuto() { return size(uiAuto()); }
    Self& wFull() { return w(uiFull()); }
    Self& hFull() { return h(uiFull()); }
    Self& sizeFull() { return size(uiFull()); }
    Self& wMin() { return w(uiMinContent()); }
    Self& wMax() { return w(uiMaxContent()); }
    Self& wFit() { return w(uiFitContent()); }
    Self& hMin() { return h(uiMinContent()); }
    Self& hMax() { return h(uiMaxContent()); }
    Self& hFit() { return h(uiFitContent()); }
    Self& minW(UiLength length) { return set(prUiOpMinWidth(length.value)); }
    Self& minH(UiLength length) { return set(prUiOpMinHeight(length.value)); }
    Self& maxW(UiLength length) { return set(prUiOpMaxWidth(length.value)); }
    Self& maxH(UiLength length) { return set(prUiOpMaxHeight(length.value)); }
    Self& intrinsicChars(uint16_t count) { return set(prUiOpIntrinsicCharacters(count)); }

    // --- Typography, which the element's descendants inherit ---

    // The family that text is set in: one of the builder's resources, or the generic family without resources.
    Self& font(PrFontFamily family) { return set(prUiBuilderFontFamilyOp(builder_, family)); }
    Self& fontSans() {
        PrUiResources* r = prUiBuilderResources(builder_);
        return font(r != nullptr ? prUiResourcesSans(r) : prFontFamilyGeneric(PrFontGeneric_SystemUi));
    }
    Self& fontSerif() {
        PrUiResources* r = prUiBuilderResources(builder_);
        return font(r != nullptr ? prUiResourcesSerif(r) : prFontFamilyGeneric(PrFontGeneric_Serif));
    }
    Self& fontMono() {
        PrUiResources* r = prUiBuilderResources(builder_);
        return font(r != nullptr ? prUiResourcesMono(r) : prFontFamilyGeneric(PrFontGeneric_Monospace));
    }

    // A font size in px, and a scale of sizes, each with its line height.
    Self& textSize(float px) { return set(prUiOpFontSize(px)); }
    Self& textXs() { return textSize(12).leading(16); }
    Self& textSm() { return textSize(14).leading(20); }
    Self& textBase() { return textSize(16).leading(24); }
    Self& textLg() { return textSize(18).leading(28); }
    Self& textXl() { return textSize(20).leading(28); }
    Self& text2xl() { return textSize(24).leading(32); }
    Self& text3xl() { return textSize(30).leading(36); }
    Self& text4xl() { return textSize(36).leading(40); }
    Self& text5xl() { return textSize(48).leadingNone(); }
    Self& text6xl() { return textSize(60).leadingNone(); }
    Self& text7xl() { return textSize(72).leadingNone(); }
    Self& text8xl() { return textSize(96).leadingNone(); }
    Self& text9xl() { return textSize(128).leadingNone(); }

    // A font weight, as CSS numbers it, and names for them; a width as a percentage of the normal width; and the slant.
    Self& fontWeight(float weight) { return set(prUiOpFontWeight(weight)); }
    Self& thin() { return fontWeight(100); }
    Self& extralight() { return fontWeight(200); }
    Self& light() { return fontWeight(300); }
    Self& normal() { return fontWeight(400); }
    Self& medium() { return fontWeight(500); }
    Self& semibold() { return fontWeight(600); }
    Self& bold() { return fontWeight(700); }
    Self& extrabold() { return fontWeight(800); }
    Self& black() { return fontWeight(900); }
    Self& fontStretch(float percent) { return set(prUiOpFontStretch(percent)); }
    Self& italic() { return set(prUiOpFontItalic(true)); }
    Self& notItalic() { return set(prUiOpFontItalic(false)); }

    // A value for an axis of a variable font, such as 'opsz', over what the size, weight, width and slant give it.
    Self& fontVariation(uint32_t tag, float value) { return set(prUiOpFontVariation(tag, value)); }

    // The language of the text, which font fallback, shaping and hyphenation read.
    Self& lang(PrLocale locale) { return set(prUiOpLanguage(locale)); }

    // What the text asks of shaping: an OpenType feature's value, as font-feature-settings sets it; its capital forms;
    // its subscript or superscript forms; its kerning; and the forms that may be synthesized. The builder must have
    // resources.
    Self& fontFeature(uint32_t tag, uint32_t value = 1) { return set(prUiOpFontFeature(tag, value)); }
    Self& fontCaps(PrTextCaps caps) { return set(prUiOpFontVariantCaps(caps)); }
    Self& smallCaps() { return fontCaps(PrTextCaps_Small); }
    Self& allSmallCaps() { return fontCaps(PrTextCaps_AllSmall); }
    Self& normalCaps() { return fontCaps(PrTextCaps_Normal); }
    Self& fontPosition(PrTextVariantPosition position) { return set(prUiOpFontVariantPosition(position)); }
    Self& kerning(PrTextKerning kerning) { return set(prUiOpFontKerning(kerning)); }
    Self& fontSynthesis(PrTextSynthesisFlags synthesis) { return set(prUiOpFontSynthesis(synthesis)); }

    // The glyphs of numbers, each choice independent of the others, and all of them normal. The builder must have
    // resources.
    Self& ordinal() { return set(prUiOpNumericOrdinal(true)); }
    Self& slashedZero() { return set(prUiOpNumericSlashedZero(true)); }
    Self& liningNums() { return set(prUiOpNumericFigure(PrUiNumericFigure_Lining)); }
    Self& oldstyleNums() { return set(prUiOpNumericFigure(PrUiNumericFigure_Oldstyle)); }
    Self& proportionalNums() { return set(prUiOpNumericSpacing(PrUiNumericSpacing_Proportional)); }
    Self& tabularNums() { return set(prUiOpNumericSpacing(PrUiNumericSpacing_Tabular)); }
    Self& diagonalFractions() { return set(prUiOpNumericFraction(PrUiNumericFraction_Diagonal)); }
    Self& stackedFractions() { return set(prUiOpNumericFraction(PrUiNumericFraction_Stacked)); }
    Self& normalNums() {
        set(prUiOpNumericOrdinal(false)).set(prUiOpNumericSlashedZero(false));
        set(prUiOpNumericFigure(PrUiNumericFigure_Normal)).set(prUiOpNumericSpacing(PrUiNumericSpacing_Normal));
        return set(prUiOpNumericFraction(PrUiNumericFraction_Normal));
    }

    // The space after each character in px, or as a multiple of the font's size, and a scale of them.
    Self& tracking(float px) { return set(prUiOpLetterSpacing(px)); }
    Self& trackingEm(float em) { return set(prUiOpLetterSpacingEm(em)); }
    Self& trackingTighter() { return trackingEm(-0.05f); }
    Self& trackingTight() { return trackingEm(-0.025f); }
    Self& trackingNormal() { return trackingEm(0); }
    Self& trackingWide() { return trackingEm(0.025f); }
    Self& trackingWider() { return trackingEm(0.05f); }
    Self& trackingWidest() { return trackingEm(0.1f); }

    // The space after each word separator in px, or as a multiple of the font's size.
    Self& wordSpacing(float px) { return set(prUiOpWordSpacing(px)); }
    Self& wordSpacingEm(float em) { return set(prUiOpWordSpacingEm(em)); }

    // The most lines that the element shows, the last ending in an ellipsis, or none.
    Self& lineClamp(uint32_t lines) { return set(prUiOpLineClamp(lines)); }
    Self& lineClampNone() { return lineClamp(0); }

    // The height of a line of text in px, or as a multiple of the font's size, which the element's descendants inherit
    // as a multiple, as CSS's unitless line-height does, and a scale of them.
    Self& leading(float px) { return set(prUiOpLineHeight(px)); }
    Self& leadingRelative(float factor) { return set(prUiOpLineHeightNumber(factor)); }
    Self& leadingNone() { return leadingRelative(1); }
    Self& leadingTight() { return leadingRelative(1.25f); }
    Self& leadingSnug() { return leadingRelative(1.375f); }
    Self& leadingNormal() { return leadingRelative(1.5f); }
    Self& leadingRelaxed() { return leadingRelative(1.625f); }
    Self& leadingLoose() { return leadingRelative(2); }

    // How lines align: to a side, or to the start or end by the element's direction.
    Self& textLeft() { return set(prUiOpTextAlign(PrLayoutTextAlign_Left)); }
    Self& textCenter() { return set(prUiOpTextAlign(PrLayoutTextAlign_Center)); }
    Self& textRight() { return set(prUiOpTextAlign(PrLayoutTextAlign_Right)); }
    Self& textJustify() { return set(prUiOpTextAlign(PrLayoutTextAlign_Justify)); }
    Self& textStart() { return set(prUiOpTextAlign(PrLayoutTextAlign_Start)); }
    Self& textEnd() { return set(prUiOpTextAlign(PrLayoutTextAlign_End)); }

    // How the last line, and each line before a forced break, aligns; and what a justified line stretches.
    Self& textAlignLast(PrLayoutTextAlign align) { return set(prUiOpTextAlignLast(align)); }
    Self& textJustifyBy(PrLayoutTextJustify justify) { return set(prUiOpTextJustify(justify)); }

    Self& textColor(PrColor color) { return set(prUiOpColor(color)); }

    // Lines that decorate the text, their color, which is the text's without one, their style, their thickness in px,
    // and how far below the baseline an underline sits in px.
    Self& underline() { return decorationLine(PrLayoutTextDecorationLine_Underline); }
    Self& overline() { return decorationLine(PrLayoutTextDecorationLine_Overline); }
    Self& lineThrough() { return decorationLine(PrLayoutTextDecorationLine_LineThrough); }
    Self& noUnderline() { return decorationLine(0); }
    Self& decorationLine(PrLayoutTextDecorationLines lines) { return set(prUiOpTextDecorationLine(lines)); }
    Self& decorationColor(PrColor color) { return set(prUiOpTextDecorationColor(color)); }
    Self& decorationSolid() { return set(prUiOpTextDecorationStyle(PrDrawDecorationStyle_Solid)); }
    Self& decorationDouble() { return set(prUiOpTextDecorationStyle(PrDrawDecorationStyle_Double)); }
    Self& decorationDotted() { return set(prUiOpTextDecorationStyle(PrDrawDecorationStyle_Dotted)); }
    Self& decorationDashed() { return set(prUiOpTextDecorationStyle(PrDrawDecorationStyle_Dashed)); }
    Self& decorationWavy() { return set(prUiOpTextDecorationStyle(PrDrawDecorationStyle_Wavy)); }
    Self& decorationThickness(float px) { return set(prUiOpTextDecorationThickness(px)); }
    Self& underlineOffset(float px) { return set(prUiOpTextUnderlineOffset(px)); }

    // How far the decorating lines stop short of the start and the end of the element's lines.
    Self& decorationInset(UiLength start, UiLength end) {
        return set(prUiOpTextDecorationInset(start.value, end.value));
    }

    // The case that text shows in.
    Self& uppercase() { return set(prUiOpTextTransform(PrTextTransform_Uppercase)); }
    Self& lowercase() { return set(prUiOpTextTransform(PrTextTransform_Lowercase)); }
    Self& capitalize() { return set(prUiOpTextTransform(PrTextTransform_Capitalize)); }
    Self& normalCase() { return set(prUiOpTextTransform(PrTextTransform_None)); }

    // Ends text that overflows the element's line with an ellipsis, or clips it. `truncate` also keeps the text on one
    // line and clips the rest.
    Self& textEllipsis() { return set(prUiOpTextOverflow(PrLayoutTextOverflow_Ellipsis)); }
    Self& textClip() { return set(prUiOpTextOverflow(PrLayoutTextOverflow_Clip)); }
    Self& truncate() { return overflowHidden().whitespaceNowrap().textEllipsis(); }

    // Whether lines wrap, and how wrapping chooses their breaks, as CSS's text-wrap sets both.
    Self& textWrap() { return textWrapStyle(PrLayoutTextWrapMode_Wrap, PrLayoutTextWrapStyle_Auto); }
    Self& textNowrap() { return textWrapStyle(PrLayoutTextWrapMode_Nowrap, PrLayoutTextWrapStyle_Auto); }
    Self& textBalance() { return textWrapStyle(PrLayoutTextWrapMode_Wrap, PrLayoutTextWrapStyle_Balance); }
    Self& textPretty() { return textWrapStyle(PrLayoutTextWrapMode_Wrap, PrLayoutTextWrapStyle_Pretty); }
    Self& textWrapStyle(PrLayoutTextWrapMode mode, PrLayoutTextWrapStyle style) {
        return set(prUiOpTextWrapMode(mode)).set(prUiOpTextWrapStyle(style));
    }

    // The indent of the first line, and of each line after a forced break too, or of every line but those, as `flags`
    // say.
    Self& indent(UiLength l, PrLayoutTextIndentFlags flags = 0) { return set(prUiOpTextIndent(l.value, flags)); }

    // How an inline-level box aligns in its line, as CSS's vertical-align sets its alignment baseline and shift.
    Self& alignBaseline() { return verticalAlign(PrLayoutAlignmentBaseline_Baseline, prLayoutBaselineShiftPx(0)); }
    Self& alignTop() { return verticalAlign(PrLayoutAlignmentBaseline_Baseline, keywordShift(PrLayoutKeyword_Top)); }
    Self& alignMiddle() { return verticalAlign(PrLayoutAlignmentBaseline_Middle, prLayoutBaselineShiftPx(0)); }
    Self& alignBottom() {
        return verticalAlign(PrLayoutAlignmentBaseline_Baseline, keywordShift(PrLayoutKeyword_Bottom));
    }
    Self& alignTextTop() { return verticalAlign(PrLayoutAlignmentBaseline_TextTop, prLayoutBaselineShiftPx(0)); }
    Self& alignTextBottom() {
        return verticalAlign(PrLayoutAlignmentBaseline_TextBottom, prLayoutBaselineShiftPx(0));
    }
    Self& alignSub() { return verticalAlign(PrLayoutAlignmentBaseline_Baseline, keywordShift(PrLayoutKeyword_Sub)); }
    Self& alignSuper() {
        return verticalAlign(PrLayoutAlignmentBaseline_Baseline, keywordShift(PrLayoutKeyword_Super));
    }

    // Which baseline of an inline-level block its line aligns, and the baseline by which the element aligns its text.
    Self& baselineFirst() { return set(prUiOpBaselineSource(PrLayoutBaselineSource_First)); }
    Self& baselineLast() { return set(prUiOpBaselineSource(PrLayoutBaselineSource_Last)); }
    Self& dominantBaseline(PrLayoutDominantBaseline baseline) { return set(prUiOpDominantBaseline(baseline)); }

    // How white space collapses and whether lines wrap, both set as CSS's white-space shorthand sets them.
    Self& whitespaceNormal() { return whitespace(PrLayoutWhiteSpaceCollapse_Collapse, PrLayoutTextWrapMode_Wrap); }
    Self& whitespaceNowrap() {
        return whitespace(PrLayoutWhiteSpaceCollapse_Collapse, PrLayoutTextWrapMode_Nowrap);
    }
    Self& whitespacePre() { return whitespace(PrLayoutWhiteSpaceCollapse_Preserve, PrLayoutTextWrapMode_Nowrap); }
    Self& whitespacePreLine() {
        return whitespace(PrLayoutWhiteSpaceCollapse_PreserveBreaks, PrLayoutTextWrapMode_Wrap);
    }
    Self& whitespacePreWrap() { return whitespace(PrLayoutWhiteSpaceCollapse_Preserve, PrLayoutTextWrapMode_Wrap); }
    Self& whitespaceBreakSpaces() {
        return whitespace(PrLayoutWhiteSpaceCollapse_BreakSpaces, PrLayoutTextWrapMode_Wrap);
    }

    // Where lines may break within words, whether a word that fits no line breaks, and whether words hyphenate.
    Self& breakNormal() { return set(prUiOpWordBreak(PrTextWordBreak_Normal)); }
    Self& breakAll() { return set(prUiOpWordBreak(PrTextWordBreak_BreakAll)); }
    Self& breakKeep() { return set(prUiOpWordBreak(PrTextWordBreak_KeepAll)); }
    Self& wrapNormal() { return set(prUiOpOverflowWrap(PrTextOverflowWrap_Normal)); }
    Self& wrapBreakWord() { return set(prUiOpOverflowWrap(PrTextOverflowWrap_BreakWord)); }
    Self& wrapAnywhere() { return set(prUiOpOverflowWrap(PrTextOverflowWrap_Anywhere)); }
    Self& hyphensNone() { return set(prUiOpHyphens(PrTextHyphens_None)); }
    Self& hyphensManual() { return set(prUiOpHyphens(PrTextHyphens_Manual)); }
    Self& hyphensAuto() { return set(prUiOpHyphens(PrTextHyphens_Auto)); }

    // The fewest lines of a block that a column or page break leaves before it and after it.
    Self& orphans(uint32_t lines) { return set(prUiOpOrphans(lines)); }
    Self& widows(uint32_t lines) { return set(prUiOpWidows(lines)); }

    // The direction of the element's text and of its inline content, as HTML's dir attribute sets it; an isolate of its
    // direction that the text around it does not reorder, as HTML's bdi makes one; the direction in which blocks stack
    // and lines run; and how glyphs sit on a vertical line.
    Self& ltr() { return set(prUiOpDirection(PrTextDirection_Ltr)); }
    Self& rtl() { return set(prUiOpDirection(PrTextDirection_Rtl)); }
    Self& bidi(PrTextBidi bidi) { return set(prUiOpUnicodeBidi(bidi)); }
    Self& bidiIsolate() { return bidi(PrTextBidi_Isolate); }
    Self& writingMode(PrLayoutWritingMode mode) { return set(prUiOpWritingMode(mode)); }
    Self& textOrientation(PrLayoutTextOrientation orientation) {
        return set(prUiOpTextOrientation(orientation));
    }

    // Shadows of the text, the first on top, offset by `x` and `y` px and blurred by `blur` px, and a scale of them,
    // each in `color`.
    Self& textShadow(float x, float y, float blur, PrColor color) {
        set(prUiOpTextShadowOffset(PrVec2{x, y}));
        set(prUiOpTextShadowBlur(blur));
        return set(prUiOpTextShadowColor(color));
    }
    Self& textShadow2xs(PrColor color = PrColor{0, 0, 0, 0.15f}) { return textShadow(0, 1, 0, color); }
    Self& textShadowXs(PrColor color = PrColor{0, 0, 0, 0.2f}) { return textShadow(0, 1, 1, color); }
    Self& textShadowSm(PrColor color = PrColor{0, 0, 0, 0.075f}) {
        return textShadow(0, 1, 0, color).textShadow(0, 1, 1, color).textShadow(0, 2, 2, color);
    }
    Self& textShadowMd(PrColor color = PrColor{0, 0, 0, 0.1f}) {
        return textShadow(0, 1, 1, color).textShadow(0, 1, 2, color).textShadow(0, 2, 4, color);
    }
    Self& textShadowLg(PrColor color = PrColor{0, 0, 0, 0.1f}) {
        return textShadow(0, 1, 2, color).textShadow(0, 3, 2, color).textShadow(0, 4, 8, color);
    }

    // --- Backgrounds ---

    Self& bg(PrColor color) { return set(prUiOpBackgroundColor(color)); }

    // Starts a layer of the background beneath those that the calls before described, which the calls that follow
    // describe, as CSS lists a background's layers from the top down.
    Self& bgLayer() { return set(prUiOpBackgroundLayer()); }

    // An image over the background color, which the tree retains while the element shows it.
    Self& bgImage(const PrTextureSource* image) { return set(prUiOpBackgroundImage(image)); }

    // Whether the image scrolls with the element's content or stays with the viewport; what the background paints
    // within, the text alone included; and the box that the image is placed and sized in.
    Self& bgFixed() { return set(prUiOpBackgroundAttachment(PrLayoutBackgroundAttachment_Fixed)); }
    Self& bgLocal() { return set(prUiOpBackgroundAttachment(PrLayoutBackgroundAttachment_Local)); }
    Self& bgScroll() { return set(prUiOpBackgroundAttachment(PrLayoutBackgroundAttachment_Scroll)); }
    Self& bgClipBorder() { return set(prUiOpBackgroundClip(PrLayoutBackgroundClip_BorderBox)); }
    Self& bgClipPadding() { return set(prUiOpBackgroundClip(PrLayoutBackgroundClip_PaddingBox)); }
    Self& bgClipContent() { return set(prUiOpBackgroundClip(PrLayoutBackgroundClip_ContentBox)); }
    Self& bgClipText() { return set(prUiOpBackgroundClip(PrLayoutBackgroundClip_Text)); }
    Self& bgOriginBorder() { return set(prUiOpBackgroundOrigin(PrLayoutVisualBox_BorderBox)); }
    Self& bgOriginPadding() { return set(prUiOpBackgroundOrigin(PrLayoutVisualBox_PaddingBox)); }
    Self& bgOriginContent() { return set(prUiOpBackgroundOrigin(PrLayoutVisualBox_ContentBox)); }

    // Where the image sits in its box, whether it repeats, and its size.
    Self& bgPosition(UiLength x, UiLength y) { return set(prUiOpBackgroundPosition(x.value, y.value)); }
    Self& bgCenter() { return bgPosition(uiPct(50), uiPct(50)); }
    Self& bgTop() { return bgPosition(uiPct(50), uiPct(0)); }
    Self& bgBottom() { return bgPosition(uiPct(50), uiPct(100)); }
    Self& bgLeft() { return bgPosition(uiPct(0), uiPct(50)); }
    Self& bgRight() { return bgPosition(uiPct(100), uiPct(50)); }
    Self& bgRepeat() { return bgRepeat(PrLayoutBackgroundRepeat_Repeat, PrLayoutBackgroundRepeat_Repeat); }
    Self& bgNoRepeat() { return bgRepeat(PrLayoutBackgroundRepeat_NoRepeat, PrLayoutBackgroundRepeat_NoRepeat); }
    Self& bgRepeatX() { return bgRepeat(PrLayoutBackgroundRepeat_Repeat, PrLayoutBackgroundRepeat_NoRepeat); }
    Self& bgRepeatY() { return bgRepeat(PrLayoutBackgroundRepeat_NoRepeat, PrLayoutBackgroundRepeat_Repeat); }
    Self& bgRepeatRound() { return bgRepeat(PrLayoutBackgroundRepeat_Round, PrLayoutBackgroundRepeat_Round); }
    Self& bgRepeatSpace() { return bgRepeat(PrLayoutBackgroundRepeat_Space, PrLayoutBackgroundRepeat_Space); }
    Self& bgRepeat(PrLayoutBackgroundRepeat x, PrLayoutBackgroundRepeat y) {
        return set(prUiOpBackgroundRepeat(x, y));
    }
    Self& bgAuto() { return bgSize(uiAuto(), uiAuto()); }
    Self& bgCover() { return set(prUiOpBackgroundSize(PrLayoutBackgroundSize_Cover, {}, {})); }
    Self& bgContain() { return set(prUiOpBackgroundSize(PrLayoutBackgroundSize_Contain, {}, {})); }
    Self& bgSize(UiLength x, UiLength y) {
        return set(prUiOpBackgroundSize(PrLayoutBackgroundSize_Lengths, x.value, y.value));
    }

    // How the layer blends with the layers beneath it and the background color.
    Self& bgBlend(PrDrawBlendMode mode) { return set(prUiOpBackgroundBlend(mode)); }

    // --- Gradients ---

    // A gradient over the background color, in place of an image: linear along `degrees`, clockwise from up as CSS
    // measures it, or toward a corner; radial from its center out; or conic around its center from `degrees`; through
    // `stops`, at most kPrUiMaxGradientStops of them with their hints, or from one color to another; and repeating its
    // stops' range if `repeating` is set.
    Self& bgLinear(float degrees, Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpBackgroundGradient(PrLayoutGradientKind_Linear, degrees, repeating));
        return gradientStops(PrUiGradientTarget_Background, stops);
    }
    Self& bgLinear(float degrees, PrColor from, PrColor to) {
        const UiColorStop stops[] = {{from}, {to}};
        return bgLinear(degrees, stops);
    }
    Self& bgLinearTo(PrLayoutGradientCorner corner, Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpBackgroundGradientToCorner(corner, repeating));
        return gradientStops(PrUiGradientTarget_Background, stops);
    }
    Self& bgRadial(Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpBackgroundGradient(PrLayoutGradientKind_Radial, 0, repeating));
        return gradientStops(PrUiGradientTarget_Background, stops);
    }
    Self& bgRadial(PrColor inner, PrColor outer) {
        const UiColorStop stops[] = {{inner}, {outer}};
        return bgRadial(stops);
    }
    Self& bgConic(float degrees, Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpBackgroundGradient(PrLayoutGradientKind_Conic, degrees, repeating));
        return gradientStops(PrUiGradientTarget_Background, stops);
    }

    // The space that the gradient's colors mix in, and the way that hues go around in a polar space, as CSS's `in hsl
    // longer hue` (css-color-4/#color-interpolation-method). Without it, colors mix in Oklab. A strip of every hue is a
    // gradient from red to red in HSL, along the longer hue.
    Self& bgInterpolation(PrColorSpace space, PrColorHueMethod hue = PrColorHueMethod_Shorter) {
        return set(prUiOpGradientInterpolation(PrUiGradientTarget_Background, space, hue));
    }

    // A radial gradient's ending shape and how it is sized, and its radii if it is sized by them; and the center of a
    // radial or conic gradient.
    Self& bgRadialShape(PrLayoutRadialShape shape, PrLayoutRadialExtent extent) {
        return set(prUiOpGradientShape(PrUiGradientTarget_Background, shape, extent));
    }
    Self& bgRadialRadii(UiLength x, UiLength y) {
        return set(prUiOpGradientRadii(PrUiGradientTarget_Background, x.value, y.value));
    }
    Self& bgGradientCenter(UiLength x, UiLength y) {
        return set(prUiOpGradientCenter(PrUiGradientTarget_Background, x.value, y.value));
    }

    // --- Borders ---

    // Borders `width` px wide: on every side, on both sides of an axis, or on one, the start and end by the element's
    // direction; their color, the text's without one; and their style, solid without one.
    Self& border(float width = 1) { return borderWidth(PrUiSideFlag_All, width); }
    Self& borderX(float width = 1) { return borderWidth(PrUiSideFlag_X, width); }
    Self& borderY(float width = 1) { return borderWidth(PrUiSideFlag_Y, width); }
    Self& borderS(float width = 1) { return borderWidth(PrUiSideFlag_Start, width); }
    Self& borderE(float width = 1) { return borderWidth(PrUiSideFlag_End, width); }
    Self& borderT(float width = 1) { return borderWidth(PrUiSideFlag_Top, width); }
    Self& borderR(float width = 1) { return borderWidth(PrUiSideFlag_Right, width); }
    Self& borderB(float width = 1) { return borderWidth(PrUiSideFlag_Bottom, width); }
    Self& borderL(float width = 1) { return borderWidth(PrUiSideFlag_Left, width); }
    Self& borderWidth(PrUiSideFlags sides, float width) { return set(prUiOpBorderWidth(sides, width)); }
    Self& borderColor(PrColor color, PrUiSideFlags sides = PrUiSideFlag_All) {
        return set(prUiOpBorderColor(sides, color));
    }
    Self& borderSolid() { return borderStyle(PrDrawBorderStyle_Solid); }
    Self& borderDashed() { return borderStyle(PrDrawBorderStyle_Dashed); }
    Self& borderDotted() { return borderStyle(PrDrawBorderStyle_Dotted); }
    Self& borderDouble() { return borderStyle(PrDrawBorderStyle_Double); }
    Self& borderHidden() { return borderStyle(PrDrawBorderStyle_Hidden); }
    Self& borderNone() { return borderStyle(PrDrawBorderStyle_None); }
    Self& borderStyle(PrDrawBorderStyle style, PrUiSideFlags sides = PrUiSideFlag_All) {
        return set(prUiOpBorderStyle(sides, style));
    }

    // Corner radii in px: on every corner, on the two of a side, or on one, those named for the axes by the element's
    // direction; and a scale of them.
    Self& rounded(float radius) { return roundedOn(PrUiCornerFlag_All, radius); }
    Self& roundedXs() { return rounded(2); }
    Self& roundedSm() { return rounded(4); }
    Self& roundedMd() { return rounded(6); }
    Self& roundedLg() { return rounded(8); }
    Self& roundedXl() { return rounded(12); }
    Self& rounded2xl() { return rounded(16); }
    Self& rounded3xl() { return rounded(24); }
    Self& rounded4xl() { return rounded(32); }
    Self& roundedFull() { return rounded(9999); }
    Self& roundedNone() { return rounded(0); }
    Self& roundedS(float radius) { return roundedOn(PrUiCornerFlag_Start, radius); }
    Self& roundedE(float radius) { return roundedOn(PrUiCornerFlag_End, radius); }
    Self& roundedT(float radius) { return roundedOn(PrUiCornerFlag_Top, radius); }
    Self& roundedR(float radius) { return roundedOn(PrUiCornerFlag_Right, radius); }
    Self& roundedB(float radius) { return roundedOn(PrUiCornerFlag_Bottom, radius); }
    Self& roundedL(float radius) { return roundedOn(PrUiCornerFlag_Left, radius); }
    Self& roundedSs(float radius) { return roundedOn(PrUiCornerFlag_StartStart, radius); }
    Self& roundedSe(float radius) { return roundedOn(PrUiCornerFlag_StartEnd, radius); }
    Self& roundedEe(float radius) { return roundedOn(PrUiCornerFlag_EndEnd, radius); }
    Self& roundedEs(float radius) { return roundedOn(PrUiCornerFlag_EndStart, radius); }
    Self& roundedTl(float radius) { return roundedOn(PrUiCornerFlag_TopLeft, radius); }
    Self& roundedTr(float radius) { return roundedOn(PrUiCornerFlag_TopRight, radius); }
    Self& roundedBr(float radius) { return roundedOn(PrUiCornerFlag_BottomRight, radius); }
    Self& roundedBl(float radius) { return roundedOn(PrUiCornerFlag_BottomLeft, radius); }
    Self& roundedOn(PrUiCornerFlags corners, float radius) { return set(prUiOpBorderRadius(corners, radius)); }

    // The shape of the corners within their radii: K of superellipse(K), 1 for round, 2 for a squircle, 0 for a bevel.
    Self& cornerShape(float k, PrUiCornerFlags corners = PrUiCornerFlag_All) {
        return set(prUiOpCornerShape(corners, k));
    }
    Self& cornerSquircle() { return cornerShape(2); }
    Self& cornerBevel() { return cornerShape(0); }

    // Borders between the element's children, which each child after the first takes on its inline start or its top
    // (prUiOpDivideX), in a color and a style of their own.
    Self& divideX(float width = 1) { return set(prUiOpDivideX(width)); }
    Self& divideY(float width = 1) { return set(prUiOpDivideY(width)); }
    Self& divideColor(PrColor color) { return set(prUiOpDivideColor(color)); }
    Self& divideStyle(PrDrawBorderStyle style) { return set(prUiOpDivideStyle(style)); }

    // An outline `width` px wide, `offset` px outside the border, which takes no room, and its style.
    Self& outline(float width, PrColor color, float offset = 0) {
        set(prUiOpOutline(width, offset));
        return set(prUiOpOutlineColor(color));
    }
    Self& outlineStyle(PrDrawBorderStyle style) { return set(prUiOpOutlineStyle(style)); }
    Self& outlineNone() { return set(prUiOpOutline(0, 0)); }

    // A ring around the border box, `width` px wide, drawn by a shadow's spread, outside a ring `offset` px wide in
    // `offsetColor`, which separates the ring from the element; or inside the padding box.
    Self& ring(float width, PrColor color, float offset = 0, PrColor offsetColor = PrColor{1, 1, 1, 1}) {
        if (offset > 0)
            shadow(0, 0, 0, offset, offsetColor);
        return shadow(0, 0, 0, offset + width, color);
    }
    Self& insetRing(float width, PrColor color) { return shadow(0, 0, 0, width, color, true); }

    // --- Effects ---

    // Shadows, the first on top: an outer shadow cast by the border box, or an inset one inside the padding box, offset
    // by `x` and `y` px, blurred by `blur` px and grown by `spread` px. The presets are scales of elevations and of
    // inset shadows, each in `color`.
    Self& shadow(float x, float y, float blur, float spread, PrColor color, bool inset = false) {
        set(prUiOpShadowOffset(PrVec2{x, y}, inset));
        set(prUiOpShadowBlur(blur, spread));
        return set(prUiOpShadowColor(color));
    }
    Self& shadow2xs(PrColor color = PrColor{0, 0, 0, 0.05f}) { return shadow(0, 1, 0, 0, color); }
    Self& shadowXs(PrColor color = PrColor{0, 0, 0, 0.05f}) { return shadow(0, 1, 2, 0, color); }
    Self& shadowSm(PrColor color = PrColor{0, 0, 0, 0.1f}) {
        return shadow(0, 1, 3, 0, color).shadow(0, 1, 2, -1, color);
    }
    Self& shadowMd(PrColor color = PrColor{0, 0, 0, 0.1f}) {
        return shadow(0, 4, 6, -1, color).shadow(0, 2, 4, -2, color);
    }
    Self& shadowLg(PrColor color = PrColor{0, 0, 0, 0.1f}) {
        return shadow(0, 10, 15, -3, color).shadow(0, 4, 6, -4, color);
    }
    Self& shadowXl(PrColor color = PrColor{0, 0, 0, 0.1f}) {
        return shadow(0, 20, 25, -5, color).shadow(0, 8, 10, -6, color);
    }
    Self& shadow2xl(PrColor color = PrColor{0, 0, 0, 0.25f}) { return shadow(0, 25, 50, -12, color); }
    Self& insetShadow2xs(PrColor color = PrColor{0, 0, 0, 0.05f}) { return shadow(0, 1, 0, 0, color, true); }
    Self& insetShadowXs(PrColor color = PrColor{0, 0, 0, 0.05f}) { return shadow(0, 1, 1, 0, color, true); }
    Self& insetShadowSm(PrColor color = PrColor{0, 0, 0, 0.05f}) { return shadow(0, 2, 4, 0, color, true); }

    Self& opacity(float value) { return set(prUiOpOpacity(value)); }

    // How the element, as one picture, blends with what lies beneath it (prUiOpMixBlend).
    Self& mixBlend(PrDrawBlendMode mode) { return set(prUiOpMixBlend(mode, PrDrawComposite_SourceOver)); }
    Self& plusLighter() { return set(prUiOpMixBlend(PrDrawBlendMode_Normal, PrDrawComposite_PlusLighter)); }

    // A mask over the element and what it holds, in layers as a background's are (maskLayer starts the next): an image,
    // or a gradient as the background's is, whose alpha, or luminance in that mode, shows the element; placed, repeated
    // and sized in the border box unless its origin says otherwise; clipped to its clip; and composited onto the layers
    // beneath it, adding to them unless its operator says otherwise.
    Self& maskLayer() { return set(prUiOpMaskLayer()); }
    Self& maskImage(const PrTextureSource* image) { return set(prUiOpMaskImage(image)); }
    Self& maskLinear(float degrees, Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpMaskGradient(PrLayoutGradientKind_Linear, degrees, repeating));
        return gradientStops(PrUiGradientTarget_Mask, stops);
    }
    Self& maskLinearTo(PrLayoutGradientCorner corner, Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpMaskGradientToCorner(corner, repeating));
        return gradientStops(PrUiGradientTarget_Mask, stops);
    }
    Self& maskRadial(Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpMaskGradient(PrLayoutGradientKind_Radial, 0, repeating));
        return gradientStops(PrUiGradientTarget_Mask, stops);
    }
    Self& maskConic(float degrees, Span<const UiColorStop> stops, bool repeating = false) {
        set(prUiOpMaskGradient(PrLayoutGradientKind_Conic, degrees, repeating));
        return gradientStops(PrUiGradientTarget_Mask, stops);
    }
    Self& maskInterpolation(PrColorSpace space, PrColorHueMethod hue = PrColorHueMethod_Shorter) {
        return set(prUiOpGradientInterpolation(PrUiGradientTarget_Mask, space, hue));
    }
    Self& maskRadialShape(PrLayoutRadialShape shape, PrLayoutRadialExtent extent) {
        return set(prUiOpGradientShape(PrUiGradientTarget_Mask, shape, extent));
    }
    Self& maskRadialRadii(UiLength x, UiLength y) {
        return set(prUiOpGradientRadii(PrUiGradientTarget_Mask, x.value, y.value));
    }
    Self& maskGradientCenter(UiLength x, UiLength y) {
        return set(prUiOpGradientCenter(PrUiGradientTarget_Mask, x.value, y.value));
    }
    Self& maskAlpha() { return set(prUiOpMaskMode(PrLayoutMaskMode_Alpha)); }
    Self& maskLuminance() { return set(prUiOpMaskMode(PrLayoutMaskMode_Luminance)); }
    Self& maskMatch() { return set(prUiOpMaskMode(PrLayoutMaskMode_MatchSource)); }
    Self& maskComposite(PrDrawComposite composite) { return set(prUiOpMaskComposite(composite)); }
    Self& maskClip(PrLayoutVisualBox clip) { return set(prUiOpMaskClip(clip)); }
    Self& maskNoClip() { return set(prUiOpMaskNoClip()); }
    Self& maskOrigin(PrLayoutVisualBox origin) { return set(prUiOpMaskOrigin(origin)); }
    Self& maskPosition(UiLength x, UiLength y) { return set(prUiOpMaskPosition(x.value, y.value)); }
    Self& maskRepeat(PrLayoutBackgroundRepeat x, PrLayoutBackgroundRepeat y) {
        return set(prUiOpMaskRepeat(x, y));
    }
    Self& maskNoRepeat() { return maskRepeat(PrLayoutBackgroundRepeat_NoRepeat, PrLayoutBackgroundRepeat_NoRepeat); }
    Self& maskCover() { return set(prUiOpMaskSize(PrLayoutBackgroundSize_Cover, {}, {})); }
    Self& maskContain() { return set(prUiOpMaskSize(PrLayoutBackgroundSize_Contain, {}, {})); }
    Self& maskSize(UiLength x, UiLength y) {
        return set(prUiOpMaskSize(PrLayoutBackgroundSize_Lengths, x.value, y.value));
    }

    // --- Filters ---

    // CSS's filter functions over the element and what it holds, as one picture, and over what shows behind it, as
    // frosted glass: each sets its own amount, and they apply in a fixed order (Filters, pr/ui_builder.h). A blur is by
    // a standard deviation of `px`, as the scale of blurs gives it (uiBlur).
    Self& blur(float px) { return set(prUiOpBlur(px)); }
    Self& brightness(float amount) { return set(prUiOpBrightness(amount)); }
    Self& contrast(float amount) { return set(prUiOpContrast(amount)); }
    Self& grayscale(float amount = 1) { return set(prUiOpGrayscale(amount)); }
    Self& hueRotate(float degrees) { return set(prUiOpHueRotate(degrees)); }
    Self& invert(float amount = 1) { return set(prUiOpInvert(amount)); }
    Self& saturate(float amount) { return set(prUiOpSaturate(amount)); }
    Self& sepia(float amount = 1) { return set(prUiOpSepia(amount)); }
    Self& backdropBlur(float px) { return set(prUiOpBackdropBlur(px)); }
    Self& backdropBrightness(float amount) { return set(prUiOpBackdropBrightness(amount)); }
    Self& backdropContrast(float amount) { return set(prUiOpBackdropContrast(amount)); }
    Self& backdropGrayscale(float amount = 1) { return set(prUiOpBackdropGrayscale(amount)); }
    Self& backdropHueRotate(float degrees) { return set(prUiOpBackdropHueRotate(degrees)); }
    Self& backdropInvert(float amount = 1) { return set(prUiOpBackdropInvert(amount)); }
    Self& backdropOpacity(float amount) { return set(prUiOpBackdropOpacity(amount)); }
    Self& backdropSaturate(float amount) { return set(prUiOpBackdropSaturate(amount)); }
    Self& backdropSepia(float amount = 1) { return set(prUiOpBackdropSepia(amount)); }

    // A shadow of the element's alpha, offset by `x` and `y` px and blurred by a standard deviation of `blur` px, in
    // `color`, the text's without one; and a scale of them.
    Self& dropShadow(float x, float y, float blur) {
        set(prUiOpDropShadowOffset(PrVec2{x, y}));
        return set(prUiOpDropShadowBlur(blur));
    }
    Self& dropShadow(float x, float y, float blur, PrColor color) {
        return dropShadow(x, y, blur).set(prUiOpDropShadowColor(color));
    }
    Self& dropShadowXs(PrColor color = PrColor{0, 0, 0, 0.05f}) { return dropShadow(0, 1, 0.5f, color); }
    Self& dropShadowSm(PrColor color = PrColor{0, 0, 0, 0.15f}) { return dropShadow(0, 1, 1, color); }
    Self& dropShadowMd(PrColor color = PrColor{0, 0, 0, 0.12f}) { return dropShadow(0, 3, 1.5f, color); }
    Self& dropShadowLg(PrColor color = PrColor{0, 0, 0, 0.15f}) { return dropShadow(0, 4, 2, color); }
    Self& dropShadowXl(PrColor color = PrColor{0, 0, 0, 0.1f}) { return dropShadow(0, 9, 3.5f, color); }
    Self& dropShadow2xl(PrColor color = PrColor{0, 0, 0, 0.15f}) { return dropShadow(0, 25, 12.5f, color); }

    // --- Tables ---

    Self& borderCollapse() { return set(prUiOpBorderCollapse(PrLayoutBorderCollapse_Collapse)); }
    Self& borderSeparate() { return set(prUiOpBorderCollapse(PrLayoutBorderCollapse_Separate)); }
    Self& borderSpacing(float x, float y) { return set(prUiOpBorderSpacing(x, y)); }
    Self& tableAuto() { return set(prUiOpTableLayout(PrLayoutTableLayout_Auto)); }
    Self& tableFixed() { return set(prUiOpTableLayout(PrLayoutTableLayout_Fixed)); }
    Self& captionTop() { return set(prUiOpCaptionSide(PrLayoutCaptionSide_Top)); }
    Self& captionBottom() { return set(prUiOpCaptionSide(PrLayoutCaptionSide_Bottom)); }
    Self& cellSpan(uint32_t columns, uint32_t rows = 1) { return set(prUiOpTableSpan(columns, rows)); }
    Self& emptyCellsShow() { return set(prUiOpEmptyCells(PrLayoutEmptyCells_Show)); }
    Self& emptyCellsHide() { return set(prUiOpEmptyCells(PrLayoutEmptyCells_Hide)); }

    // --- Transitions and animation ---

    // Moves the properties that the transition names to new values over its duration instead of at once, wherever the
    // calls stand in the chain (Transitions, pr/ui_builder.h): by default colors, opacity, shadows, transforms and
    // filters, over 150 milliseconds, eased by cubic-bezier(0.4, 0, 0.2, 1).
    Self& transition() { return transitionProperty(PrUiTransitionFlag_Default); }
    Self& transitionAll() { return transitionProperty(PrUiTransitionFlag_All); }
    Self& transitionColors() { return transitionProperty(PrUiTransitionFlag_Colors); }
    Self& transitionOpacity() { return transitionProperty(PrUiTransitionFlag_Opacity); }
    Self& transitionShadow() { return transitionProperty(PrUiTransitionFlag_Shadow); }
    Self& transitionTransform() { return transitionProperty(PrUiTransitionFlag_Transform); }
    Self& transitionNone() { return transitionProperty(0); }
    Self& transitionProperty(PrUiTransitionFlags flags) { return set(prUiOpTransitionProperty(flags)); }
    Self& duration(float milliseconds) { return set(prUiOpTransitionDuration(milliseconds)); }
    Self& delay(float milliseconds) { return set(prUiOpTransitionDelay(milliseconds)); }
    Self& ease(const PrLayoutEasing& easing) { return set(prUiOpTransitionEase(easing)); }
    Self& easeLinear() { return ease(prLayoutEasingLinear()); }
    Self& easeIn() { return ease(uiCubicBezier(0.4, 0, 1, 1)); }
    Self& easeOut() { return ease(uiCubicBezier(0, 0, 0.2, 1)); }
    Self& easeInOut() { return ease(uiCubicBezier(0.4, 0, 0.2, 1)); }

    // --- Transforms ---

    // The element's transform about its origin, composed in a fixed order whatever order the calls come in (Transforms,
    // pr/ui_builder.h). Angles are in degrees. A translation along x or y is in px or a percentage of the element's
    // size. The element still takes the pointer where it is drawn.
    Self& rotate(float degrees) { return set(prUiOpRotate(degrees)); }
    Self& rotateX(float degrees) { return set(prUiOpRotateX(degrees)); }
    Self& rotateY(float degrees) { return set(prUiOpRotateY(degrees)); }
    Self& rotateZ(float degrees) { return set(prUiOpRotateZ(degrees)); }
    Self& scale(float factor) { return scaleX(factor).scaleY(factor); }
    Self& scaleX(float factor) { return set(prUiOpScaleX(factor)); }
    Self& scaleY(float factor) { return set(prUiOpScaleY(factor)); }
    Self& scaleZ(float factor) { return set(prUiOpScaleZ(factor)); }
    Self& skew(float degrees) { return skewX(degrees).skewY(degrees); }
    Self& skewX(float degrees) { return set(prUiOpSkewX(degrees)); }
    Self& skewY(float degrees) { return set(prUiOpSkewY(degrees)); }
    Self& translate(UiLength x, UiLength y) { return translateX(x).translateY(y); }
    Self& translateX(UiLength x) { return set(prUiOpTranslateX(x.value)); }
    Self& translateY(UiLength y) { return set(prUiOpTranslateY(y.value)); }
    Self& translateZ(float px) { return set(prUiOpTranslateZ(px)); }

    // The origin that the transform turns and scales about: a length from the left and one from the top.
    Self& origin(UiLength x, UiLength y) { return set(prUiOpTransformOrigin(x.value, y.value)); }
    Self& originCenter() { return origin(uiPct(50), uiPct(50)); }
    Self& originTop() { return origin(uiPct(50), uiPct(0)); }
    Self& originTopRight() { return origin(uiPct(100), uiPct(0)); }
    Self& originRight() { return origin(uiPct(100), uiPct(50)); }
    Self& originBottomRight() { return origin(uiPct(100), uiPct(100)); }
    Self& originBottom() { return origin(uiPct(50), uiPct(100)); }
    Self& originBottomLeft() { return origin(uiPct(0), uiPct(100)); }
    Self& originLeft() { return origin(uiPct(0), uiPct(50)); }
    Self& originTopLeft() { return origin(uiPct(0), uiPct(0)); }

    // The distance in px from the eye to the plane of the element's children, which projects their 3D transforms, and
    // the point that they are seen from; whether the element draws while it faces away; and whether its children share
    // its 3D space.
    Self& perspective(float px) { return set(prUiOpPerspective(px)); }
    Self& perspectiveOrigin(UiLength x, UiLength y) { return set(prUiOpPerspectiveOrigin(x.value, y.value)); }
    Self& backfaceHidden() { return set(prUiOpBackfaceHidden(true)); }
    Self& backfaceVisible() { return set(prUiOpBackfaceHidden(false)); }
    Self& transform3d() { return set(prUiOpTransformStyle3d(true)); }
    Self& transformFlat() { return set(prUiOpTransformStyle3d(false)); }

    // The box that the transform's origin and its percentages refer to.
    Self& transformBox(PrLayoutTransformBox box) { return set(prUiOpTransformBox(box)); }

    // --- Interactivity ---

    // `pointerEventsNone` makes an element that the pointer passes through, and its descendants inherit that.
    // `pointerEventsAuto` makes an element inside one of those take the pointer again.
    Self& pointerEventsNone() { return set(prUiOpPointerEvents(PrLayoutPointerEvents_None)); }
    Self& pointerEventsAuto() { return set(prUiOpPointerEvents(PrLayoutPointerEvents_Auto)); }

    // The cursor over the element, and names for each, as CSS's cursor names them.
    Self& cursor(PrAppCursor cursor) { return set(prUiOpCursor(cursor)); }
    Self& cursorAuto() { return cursor(PrAppCursor_Arrow); }
    Self& cursorDefault() { return cursor(PrAppCursor_Arrow); }
    Self& cursorPointer() { return cursor(PrAppCursor_Hand); }
    Self& cursorWait() { return cursor(PrAppCursor_Wait); }
    Self& cursorText() { return cursor(PrAppCursor_Text); }
    Self& cursorMove() { return cursor(PrAppCursor_Move); }
    Self& cursorHelp() { return cursor(PrAppCursor_Help); }
    Self& cursorNotAllowed() { return cursor(PrAppCursor_NotAllowed); }
    Self& cursorNone() { return cursor(PrAppCursor_None); }
    Self& cursorContextMenu() { return cursor(PrAppCursor_ContextMenu); }
    Self& cursorProgress() { return cursor(PrAppCursor_Progress); }
    Self& cursorCell() { return cursor(PrAppCursor_Cell); }
    Self& cursorCrosshair() { return cursor(PrAppCursor_Crosshair); }
    Self& cursorVerticalText() { return cursor(PrAppCursor_VerticalText); }
    Self& cursorAlias() { return cursor(PrAppCursor_Alias); }
    Self& cursorCopy() { return cursor(PrAppCursor_Copy); }
    Self& cursorNoDrop() { return cursor(PrAppCursor_NoDrop); }
    Self& cursorGrab() { return cursor(PrAppCursor_Grab); }
    Self& cursorGrabbing() { return cursor(PrAppCursor_Grabbing); }
    Self& cursorAllScroll() { return cursor(PrAppCursor_AllScroll); }
    Self& cursorColResize() { return cursor(PrAppCursor_ResizeColumn); }
    Self& cursorRowResize() { return cursor(PrAppCursor_ResizeRow); }
    Self& cursorNResize() { return cursor(PrAppCursor_ResizeN); }
    Self& cursorEResize() { return cursor(PrAppCursor_ResizeE); }
    Self& cursorSResize() { return cursor(PrAppCursor_ResizeS); }
    Self& cursorWResize() { return cursor(PrAppCursor_ResizeW); }
    Self& cursorNeResize() { return cursor(PrAppCursor_ResizeNE); }
    Self& cursorNwResize() { return cursor(PrAppCursor_ResizeNW); }
    Self& cursorSeResize() { return cursor(PrAppCursor_ResizeSE); }
    Self& cursorSwResize() { return cursor(PrAppCursor_ResizeSW); }
    Self& cursorEwResize() { return cursor(PrAppCursor_ResizeX); }
    Self& cursorNsResize() { return cursor(PrAppCursor_ResizeY); }
    Self& cursorNeswResize() { return cursor(PrAppCursor_ResizeNESW); }
    Self& cursorNwseResize() { return cursor(PrAppCursor_ResizeNWSE); }
    Self& cursorZoomIn() { return cursor(PrAppCursor_ZoomIn); }
    Self& cursorZoomOut() { return cursor(PrAppCursor_ZoomOut); }

    // What of the element's text the user may select: as its parent says, none of it, any of it, or all of it at once.
    // Text is selectable only where an element allows it (prUiSetUserSelect).
    Self& selectAuto() { return set(prUiOpUserSelect(PrUiUserSelect_Auto)); }
    Self& selectNone() { return set(prUiOpUserSelect(PrUiUserSelect_None)); }
    Self& selectText() { return set(prUiOpUserSelect(PrUiUserSelect_Text)); }
    Self& selectAll() { return set(prUiOpUserSelect(PrUiUserSelect_All)); }

    // The color of a text input's caret (edit), and of the background of the selected text of the element and its
    // descendants, a text input's included (prUiSetSelectionColor).
    Self& caretColor(PrColor color) { return set(prUiOpCaretColor(color)); }
    Self& selectionColor(PrColor color) { return set(prUiOpSelectionColor(color)); }

    // The margin around the element that a scroll that brings it into view keeps, and the padding inside a scroll
    // container that such a scroll keeps clear.
    Self& scrollM(UiLength l, PrUiSideFlags sides = PrUiSideFlag_All) {
        return set(prUiOpScrollMargin(sides, l.value));
    }
    Self& scrollP(UiLength l, PrUiSideFlags sides = PrUiSideFlag_All) {
        return set(prUiOpScrollPadding(sides, l.value));
    }

    // Scroll snapping: the axes of a scroll container that snap and how strictly, where a child snaps along both axes,
    // and whether a scroll may pass over the child without stopping.
    Self& snapX(PrUiSnapStrictness strictness = PrUiSnapStrictness_Proximity) {
        return set(prUiOpScrollSnapType(PrUiAxisFlag_X, strictness));
    }
    Self& snapY(PrUiSnapStrictness strictness = PrUiSnapStrictness_Proximity) {
        return set(prUiOpScrollSnapType(PrUiAxisFlag_Y, strictness));
    }
    Self& snapBoth(PrUiSnapStrictness strictness = PrUiSnapStrictness_Proximity) {
        return set(prUiOpScrollSnapType(PrUiAxisFlag_Both, strictness));
    }
    Self& snapNone() { return set(prUiOpScrollSnapType(0, PrUiSnapStrictness_None)); }
    Self& snapStart() { return set(prUiOpScrollSnapAlign(PrUiSnapAlign_Start, PrUiSnapAlign_Start)); }
    Self& snapEnd() { return set(prUiOpScrollSnapAlign(PrUiSnapAlign_End, PrUiSnapAlign_End)); }
    Self& snapCenter() { return set(prUiOpScrollSnapAlign(PrUiSnapAlign_Center, PrUiSnapAlign_Center)); }
    Self& snapAlignNone() { return set(prUiOpScrollSnapAlign(PrUiSnapAlign_None, PrUiSnapAlign_None)); }
    Self& snapAlways() { return set(prUiOpScrollSnapStop(true)); }
    Self& snapNormal() { return set(prUiOpScrollSnapStop(false)); }

    // Whether the element and what it holds take part in choosing the content that holds still as the content of the
    // scroll containers around it changes.
    Self& overflowAnchor(PrLayoutOverflowAnchor anchor) { return set(prUiOpOverflowAnchor(anchor)); }
    Self& overflowAnchorAuto() { return overflowAnchor(PrLayoutOverflowAnchor_Auto); }
    Self& overflowAnchorNone() { return overflowAnchor(PrLayoutOverflowAnchor_None); }

    // A scroll container's scrollbars: how wide they are, whether their room is kept while they do not show, and their
    // colors, a thumb over a track. A container that sets no colors takes the light defaults.
    Self& scrollbarWidth(PrLayoutScrollbarWidth width) { return set(prUiOpScrollbarWidth(width)); }
    Self& scrollbarGutter(PrLayoutScrollbarGutter gutter) { return set(prUiOpScrollbarGutter(gutter)); }
    Self& scrollbarColor(PrColor thumb, PrColor track) {
        set(prUiOpScrollbarThumbColor(thumb));
        return set(prUiOpScrollbarTrackColor(track));
    }

    // Paints the element as a layer of its own, as will-change of its transform or opacity does.
    Self& willChange() { return set(prUiOpWillChange(true)); }
    Self& willChangeAuto() { return set(prUiOpWillChange(false)); }

    // --- Accessibility ---

    // Hides the element from sight while it stays in the tree, for a screen reader to read, and shows it again.
    Self& srOnly() {
        return absolute().w(1).h(1).p(0).m(-1).overflowHidden().whitespaceNowrap().border(0);
    }
    Self& notSrOnly() {
        return positionStatic().wAuto().hAuto().p(0).m(0).overflowVisible().whitespaceNormal();
    }

protected:
    UiStyleCalls(PrUiBuilder* builder, PrLayoutNode node, PrUiWhere where) : builder_(builder), node_(node),
            where_(where) {}

    Self& set(PrUiOp op) {
        prUiBuilderStyle(builder_, node_, op.where == PrUiWhere_Always ? prUiOpWhere(op, where_) : op);
        return self();
    }

    PrUiBuilder* builder_;
    PrLayoutNode node_;
    PrUiWhere where_;

private:
    Self& self() { return static_cast<Self&>(*this); }
    UiPlaced where(PrUiWhere place) const;
    Self& gradientStops(PrUiGradientTarget target, Span<const UiColorStop> stops) {
        for (const UiColorStop& stop : stops) {
            if (stop.hint)
                set(prUiOpGradientHint(target, stop.position));
            else
                set(prUiOpGradientStop(target, stop.color, stop.position));
        }
        return self();
    }
    static PrLayoutBaselineShift keywordShift(PrLayoutKeyword keyword) { return prLayoutBaselineShiftKeyword(keyword); }
    Self& verticalAlign(PrLayoutAlignmentBaseline baseline, PrLayoutBaselineShift shift) {
        set(prUiOpAlignmentBaseline(baseline));
        return set(prUiOpBaselineShift(shift));
    }
    Self& whitespace(PrLayoutWhiteSpaceCollapse collapse, PrLayoutTextWrapMode wrap) {
        set(prUiOpWhiteSpaceCollapse(collapse));
        return set(prUiOpTextWrapMode(wrap));
    }
};

// An element where its style applies only at a place among its siblings, or to its children (UiStyleCalls::first).
class UiPlaced : public UiStyleCalls<UiPlaced> {
public:
    // The element `node` of `builder`, whose style calls apply `where`.
    UiPlaced(PrUiBuilder* builder, PrLayoutNode node, PrUiWhere where) : UiStyleCalls(builder, node, where) {}
};

// The definitions of the place calls, which make a UiPlaced.
template <typename Self>
UiPlaced UiStyleCalls<Self>::first() const {
    return where(PrUiWhere_First);
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::notFirst() const {
    return where(PrUiWhere_NotFirst);
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::last() const {
    return where(PrUiWhere_Last);
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::notLast() const {
    return where(PrUiWhere_NotLast);
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::odd() const {
    return where(PrUiWhere_Odd);
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::even() const {
    return where(PrUiWhere_Even);
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::children() const {
    return UiPlaced(builder_, node_, PrUiWhere(where_ | PrUiWhere_Children));
}
template <typename Self>
UiPlaced UiStyleCalls<Self>::where(PrUiWhere place) const {
    return UiPlaced(builder_, node_, PrUiWhere((where_ & PrUiWhere_Children) | place));
}

// An element that the build just created, whose chained calls write its style (UiStyleCalls), and set what else the
// element is: how the compositor animates it, what it means to assistive technology, the input that it takes, and the
// style that its states and the user's preferences apply.
class UiElement : public UiStyleCalls<UiElement> {
public:
    UiElement(PrUiBuilder* builder, PrLayoutNode node) : UiStyleCalls(builder, node, PrUiWhere_Always) {}
    UiElement(UiBuilder* builder, PrLayoutNode node);

    // --- Elements ---

    // Appends `text` to the element's content, after what it already holds, its children included.
    UiElement& text(PrStringView text);

    // --- Transitions and animation ---

    // An effect that the compositor animates (prUiBuilderAnimate).
    UiElement& animate(PrLayoutTrack track) {
        prUiBuilderOpen(builder_, node_);
        prUiBuilderAnimate(builder_, track);
        return *this;
    }

    // Animations that repeat forever, `frameRate` times a second, or with every frame for 0 (prUiBuilderAnimateSpin).
    UiElement& animateSpin(float frameRate = 0) { return animate(prUiBuilderAnimateSpin, frameRate); }
    UiElement& animatePing(float frameRate = 0) { return animate(prUiBuilderAnimatePing, frameRate); }
    UiElement& animatePulse(float frameRate = 0) { return animate(prUiBuilderAnimatePulse, frameRate); }
    UiElement& animateBounce(float frameRate = 0) { return animate(prUiBuilderAnimateBounce, frameRate); }

    // Animates the element in from `from`, or out to `to`, as the compositor plays it (prUiBuilderAnimateIn).
    UiElement& animateIn(const UiAnimation& animation, const UiAway& from) {
        prUiBuilderOpen(builder_, node_);
        prUiBuilderAnimateIn(builder_, uiAnimationTiming(animation), uiAwayOf(from));
        return *this;
    }
    UiElement& animateOut(const UiAnimation& animation, const UiAway& to) {
        prUiBuilderOpen(builder_, node_);
        prUiBuilderAnimateOut(builder_, uiAnimationTiming(animation), uiAwayOf(to));
        return *this;
    }

    // --- Accessibility ---

    // Declares what the element means to assistive technology: its role, name, states and actions (prUiSetSemantics).
    UiElement& semantics(const PrSemanticNodeDesc& desc) {
        prUiSetSemantics(ui(), node_, &desc);
        return *this;
    }

    // Hides the element and what it holds from assistive technology (prUiHideSemantics).
    UiElement& hideSemantics() {
        prUiHideSemantics(ui(), node_);
        return *this;
    }

    // --- Variants ---

    // Applies the style that `fn(element)` writes while the element, or `node`, is in a state: under the pointer,
    // pressed by the primary button, focused, focused with a visible ring as a key press shows it, holding focus within
    // it, or disabled; while the user prefers a dark scheme, more contrast, reduced motion or not, or reduced
    // transparency; or while `condition` holds. A state of another node, such as an ancestor's or a sibling's, styles
    // the element by what it sits in or beside.
    template <typename Fn>
    UiElement& hover(Fn&& fn) {
        return hover(node_, fn);
    }
    template <typename Fn>
    UiElement& hover(PrLayoutNode node, Fn&& fn) {
        return when(prUiIsHovered(ui(), node), fn);
    }
    template <typename Fn>
    UiElement& active(Fn&& fn) {
        return active(node_, fn);
    }
    template <typename Fn>
    UiElement& active(PrLayoutNode node, Fn&& fn) {
        return when(prUiIsPressed(ui(), node, 0), fn);
    }
    template <typename Fn>
    UiElement& focus(Fn&& fn) {
        return focus(node_, fn);
    }
    template <typename Fn>
    UiElement& focus(PrLayoutNode node, Fn&& fn) {
        return when(prUiIsFocused(ui(), node), fn);
    }
    template <typename Fn>
    UiElement& focusVisible(Fn&& fn) {
        return focusVisible(node_, fn);
    }
    template <typename Fn>
    UiElement& focusVisible(PrLayoutNode node, Fn&& fn) {
        return when(prUiIsFocusVisible(ui(), node), fn);
    }
    template <typename Fn>
    UiElement& focusWithin(Fn&& fn) {
        return focusWithin(node_, fn);
    }
    template <typename Fn>
    UiElement& focusWithin(PrLayoutNode node, Fn&& fn) {
        return when(prUiIsFocusWithin(ui(), node), fn);
    }
    template <typename Fn>
    UiElement& disabledStyle(Fn&& fn) {
        return disabledStyle(node_, fn);
    }
    template <typename Fn>
    UiElement& disabledStyle(PrLayoutNode node, Fn&& fn) {
        return when(prUiIsDisabled(ui(), node), fn);
    }
    template <typename Fn>
    UiElement& dark(Fn&& fn) {
        return when(prUiUserPreferences(ui()).colorScheme == PrAppColorScheme_Dark, fn);
    }
    template <typename Fn>
    UiElement& contrastMore(Fn&& fn) {
        return when(prUiUserPreferences(ui()).contrast == PrAppContrast_More, fn);
    }
    template <typename Fn>
    UiElement& motionReduce(Fn&& fn) {
        return when(prUiUserPreferences(ui()).reducedMotion, fn);
    }
    template <typename Fn>
    UiElement& motionSafe(Fn&& fn) {
        return when(!prUiUserPreferences(ui()).reducedMotion, fn);
    }
    template <typename Fn>
    UiElement& transparencyReduce(Fn&& fn) {
        return when(prUiUserPreferences(ui()).reducedTransparency, fn);
    }
    template <typename Fn>
    UiElement& when(bool condition, Fn&& fn) {
        if (condition)
            fn(*this);
        return *this;
    }

    // The properties that change most under the pointer or a press.
    UiElement& hoverBg(PrColor color) { return hovered() ? bg(color) : *this; }
    UiElement& hoverText(PrColor color) { return hovered() ? textColor(color) : *this; }
    UiElement& hoverBorder(PrColor color) { return hovered() ? borderColor(color) : *this; }
    UiElement& hoverOpacity(float value) { return hovered() ? opacity(value) : *this; }
    UiElement& hoverScale(float factor) { return hovered() ? scale(factor) : *this; }
    UiElement& activeBg(PrColor color) { return pressed() ? bg(color) : *this; }
    UiElement& activeScale(float factor) { return pressed() ? scale(factor) : *this; }

    // --- Input ---

    // Input that the element takes. A disabled element and everything created under it take none.
    UiElement& pressable() { return addFlags(PrUiFlag_Pressable); }
    UiElement& focusable() { return addFlags(PrUiFlag_Focusable); }

    // Makes a finger that moves along `axes` from a press within the element drag it, and not scroll what is around it:
    // PrUiFlag_TouchDragX, PrUiFlag_TouchDragY or both. A slider takes the one that its knob moves along, and leaves
    // the page the other.
    UiElement& touchDrags(PrUiFlags axes = PrUiFlag_TouchDrag) { return addFlags(axes & PrUiFlag_TouchDrag); }

    // Makes the element a region that takes focus from a press inside it, unless the press lands on something focusable
    // inside it. Tab traversal skips the element (PrUiFlag_PressFocus). A panel whose keys apply while focus is within
    // it uses this.
    UiElement& pressFocus() { return addFlags(PrUiFlag_PressFocus); }
    // Makes the element a region where a press, short of a node that takes focus, leaves focus where it is, as in a
    // list whose options a field keeps focus over (PrUiFlag_KeepsFocus).
    UiElement& keepsFocus() { return addFlags(PrUiFlag_KeepsFocus); }
    // Makes the element a focus group whose items the arrows of `axes` move between, PrUiFlag_FocusGroupX,
    // PrUiFlag_FocusGroupY or both, and that activates the item that they move to if `activates` (pr/ui.h).
    UiElement& focusGroup(PrUiFlags axes = PrUiFlag_FocusGroup, bool activates = false) {
        return addFlags(PrUiFlags((axes & PrUiFlag_FocusGroup) | (activates ? PrUiFlag_FocusActivates : 0)));
    }
    // Makes the element the item that Tab traversal enters its focus group at, if `on`.
    UiElement& focusDefault(bool on = true) { return on ? addFlags(PrUiFlag_FocusDefault) : *this; }
    UiElement& disabled(bool on = true) { return on ? addFlags(PrUiFlag_Disabled) : *this; }

    // Returns true if the element was clicked in the current round: a primary click, or Enter or Space while it has
    // focus (prUiActivated). The element takes presses and focus.
    bool clicked() {
        addFlags(PrUiFlag_Pressable | PrUiFlag_Focusable);
        return prUiActivated(ui(), node_);
    }

    // Returns true if the pointer is over the element or its descendants, or if the element holds the primary button's
    // press, as a drag that leaves it does.
    bool hovered() const { return prUiIsHovered(ui(), node_) || prUiIsPressed(ui(), node_, 0); }
    bool pressed() const { return prUiIsPressed(ui(), node_, 0); }

    // Returns true while the element is disabled, by its own flag or a node above it (prUiIsDisabled).
    bool isDisabled() const { return prUiIsDisabled(ui(), node_); }

    // Returns true while the element or one of its descendants holds the primary button's press (prUiIsPressWithin).
    bool pressedWithin() const { return prUiIsPressWithin(ui(), node_, 0); }

    // Returns true in the round in which the pointer comes over the element or its descendants (prUiIsEntered).
    bool entered() const { return prUiIsEntered(ui(), node_); }

    // Returns true once the pointer has rested over the element or its descendants for `milliseconds`. A tooltip waits
    // this way before it shows. While the element waits, it requests the frame at which the wait ends.
    bool hoveredFor(double milliseconds) const;

    // Cancels the drag that the element holds (prUiCancelDrag).
    void cancelDrag() { prUiCancelDrag(ui(), node_); }

    // Returns true while the element holds a drag of `button`, and in the round that ends the drag. Writes the drag's
    // state to `out` (prUiDrag). The element takes presses.
    bool dragged(PrUiDrag* out, uint8_t button = 0, float threshold = 3) {
        addFlags(PrUiFlag_Pressable);
        return prUiDrag(ui(), node_, button, threshold, out);
    }

    // Returns true if wheel deltas reached the element in the round, and writes their sum in px to `out`. The element
    // takes the wheel along `axes`, PrUiFlag_WheelX, PrUiFlag_WheelY or both, so the scroll containers around it do not
    // scroll along them, and do along the others. A canvas that zooms or pans takes both; a carousel takes the sideways
    // wheel and leaves the page the vertical one.
    bool wheel(PrVec2* out, PrUiFlags axes = PrUiFlag_Wheel) {
        addFlags(axes & PrUiFlag_Wheel);
        return prUiWheel(ui(), node_, out);
    }

    // Returns true if a press of `button` that the element captured ended over the element in the round. Writes the
    // number of presses in the sequence to `count`. A double click writes 2.
    bool clickedWith(uint8_t button, uint32_t* PR_NULLABLE count = nullptr) {
        addFlags(PrUiFlag_Pressable);
        if (!prUiClicked(ui(), node_, button))
            return false;
        if (count != nullptr)
            *count = prUiPressCount(ui(), button);
        return true;
    }

    // Returns true if a press of `key` with exactly `modifiers` was routed to the element in the round. The element
    // claims the key (prUiKeyPressed). If `repeats` is set, the repeats of a held key also return true. A repeat that
    // does not count is still routed to the element, and to no other node.
    bool keyPressed(PrAppKey key, PrAppModifierFlags modifiers = 0, bool repeats = false) {
        return prUiKeyPressed(ui(), node_, key, modifiers) && (repeats || !prUiKeyRepeated(ui()));
    }

    // Returns true as keyPressed does, for a key that the element captures (prUiKeyCaptured). A captured key reaches
    // the element before every claim on the focus path. A dialog uses this to take keys that its text field would
    // otherwise take.
    bool keyCaptured(PrAppKey key, PrAppModifierFlags modifiers = 0, bool repeats = false) {
        return prUiKeyCaptured(ui(), node_, key, modifiers) && (repeats || !prUiKeyRepeated(ui()));
    }

    // Gives the element focus, which it takes.
    UiElement& takeFocus() {
        addFlags(PrUiFlag_Focusable);
        prUiSetFocus(ui(), node_);
        return *this;
    }

    // Returns true if the element has focus, or holds the node that has it; and while its focus shows, as focus that
    // came by a key does (prUiIsFocusVisible).
    bool focused() const { return prUiIsFocused(ui(), node_); }
    bool focusWithin() const { return prUiIsFocusWithin(ui(), node_); }
    bool focusVisible() const { return prUiIsFocusVisible(ui(), node_); }

    // Makes the element a text input that edits the text of `edit`. The text follows any content that the element
    // already has. Returns true if the round's input changed the text, and writes the new text to `changed`
    // (prUiTextEdit).
    //
    // The element takes focus and presses. It keeps the spaces of its text, as an input does. The text is on one line
    // unless the edit is multiline. The element shows the text cursor unless it is disabled, and a later cursor() call
    // replaces that cursor.
    //
    // Like text(), this call ends the element's chain. The element's style is complete, and its text node inherits the
    // element's text properties.
    bool edit(const UiEdit& edit, PrStringView* changed);

    // Returns true if the round dismisses the popup whose content this element is (UiBuilder::popup). `from` is the
    // element that the popup floats from. Escape or the system's back key dismisses the popup, and the element and
    // `from` both claim them. A press of any button outside both also dismisses it.
    //
    // A popup that no element anchors, such as a context menu at the pointer, passes no `from`. A press outside the
    // popup then dismisses it.
    //
    // The caller keeps whether the popup is open, and closes it when this returns true.
    bool dismissed(PrLayoutNode from);

    // Writes the element's extent at the last layout, in px, and returns true. Returns false before the first layout.
    // The round depends on the extent along `axes` (prUiExtent).
    bool extent(PrVec2* out, PrUiAxisFlags axes = PrUiAxisFlag_Both) const { return prUiExtent(ui(), node_, axes, out); }

    // Writes the pointer's position in the element's own coordinates, through its transforms, and returns true. Returns
    // false before the first pointer event, or if the point does not reach the element's plane.
    bool pointer(PrVec2* out) const {
        PrVec2 point{};
        return prUiPointer(ui(), nullptr, &point) && prUiLocalPoint(ui(), node_, point, out);
    }

private:
    PrUi* ui() const { return prUiBuilderUi(builder_); }
    UiElement& animate(void (*fn)(PrUiBuilder* builder, float frameRate), float frameRate) {
        prUiBuilderOpen(builder_, node_);
        fn(builder_, frameRate);
        return *this;
    }
    UiElement& addFlags(PrUiFlags flags) {
        prUiAddFlags(ui(), node_, flags);
        return *this;
    }
};

// ---------------------------------------------------------------------------------------------------------------------
// Memos
//
// A view is functions that walk the application's model in every round, as immediate mode does, over the part of it
// that the view shows, and create elements of what they read. A function memoizes the part of its build that is worth
// it: the part's inputs, as a struct that compares with ==, and a build of them, which creates what they show on a root
// and under it. UiBuilder::memo creates the root and builds it, or keeps it as the last round built it. The struct is
// often local to the function, which keeps it beside the code that it memoizes, and keeps its build to its inputs:
//
//     UiElement badge(UiBuilder& ui, PrLayoutNode parent, PrStringView text, PrColor color) {
//         struct Memo {
//             String text;
//             PrColor color;
//             bool operator==(const Memo&) const = default;
//             void build(UiBuilder&, UiElement root) const { root.px(6).rounded(4).bg(color).text(text); }
//         };
//         return ui.memo(parent, Memo{.text = text, .color = color});
//     }
//
// A round keeps a memo's subtree, unbuilt, while its inputs equal the last round's, its root inherits the same from its
// parent, and lib/ui finds that nothing of the subtree has changed (prUiKeep): what the build asked about its own nodes
// has the same answers, as their hover, focus, presses and extents, and nothing of them moves on with time. A kept
// subtree costs a store for each of its nodes. Memos nest, and each decides on its own, so a change that reaches a memo
// inside a kept one builds that memo alone, again from the inputs that it kept.
//
// A memo saves building the elements of what its inputs show, and the walk that computed the inputs runs as before. Its
// build reads nothing but its inputs and the state of its own nodes, because a kept memo's build does not run, so what
// the inputs hold is what decides when it builds again. What it shows from outside its subtree, such as whether another
// node is focused or whether a time has passed, its inputs hold: lib/ui records no read of it. A part that changes by
// itself at a known time says so on one of its nodes instead (prUiRequestMotionAt). A memo of a large part of the
// model, whose walk would cost too much in every round, holds what tells that part's changes, such as a generation that
// the model counts. Text that the inputs hold is a String that they own, or a view of static text, because the round
// compares the next inputs with its copy of these. The root's style places the memo, as the build gives it, and as the
// caller's calls on the root after memo give it.
//
// A build may return what happened to its part in the round, such as a click or an edit, which memo returns with the
// root (UiResult). A kept memo had nothing happen to it, and memo returns the result's default. A build that memoizes a
// part with a result depends on the part's root (prUiRead), so that input that reaches the part builds it too, and it
// reads the result.

// The type that the build of a memo of inputs `C` returns: what happened to its part in the round, or void.
template <typename C>
using UiMemoResult = decltype(declval<const C&>().build(declval<UiBuilder&>(), declval<UiElement>()));

// The root of a part that a build created, and what the part's build returned: a click or an edit, as a build that
// memoizes the part with UiBuilder::memo returns it.
template <typename R>
struct UiResult : R {
    UiElement root;

    operator PrLayoutNode() const { return root; }
};

// What UiBuilder::memo returns for a memo of inputs `C`: its root, or for a build that returns a result, its root and
// the result.
template <typename C>
using UiMemoReturn = Conditional<isSame<UiMemoResult<C>, void>, UiElement, UiResult<UiMemoResult<C>>>;

// The owner of the state of type `T` that builders keep on nodes (UiBuilder::state), whose address tells apart the
// states of different types on one node.
template <typename T>
inline constexpr char kUiStateOwner = 0;

// The owner of the context of type `T` that nodes provide (UiBuilder::provide), whose address tells apart the contexts
// of different types on one node.
template <typename T>
inline constexpr char kUiContextOwner = 0;

// The storage of an object of type `T` that a builder keeps on a node (UiBuilder::object): the object, once it is made,
// and whether it is. Its owner tells it apart from plain state of the same type.
template <typename T>
struct UiObjectSlot {
    alignas(T) unsigned char storage[sizeof(T)];
    bool made;

    static void destroy(void* slot) {
        UiObjectSlot* s = static_cast<UiObjectSlot*>(slot);
        if (s->made)
            destruct(reinterpret_cast<T*>(s->storage));
    }
};
template <typename T>
inline constexpr char kUiObjectOwner = 0;

// ---------------------------------------------------------------------------------------------------------------------
// Builders

// One part of an element's paths (PrUiPathPart).
typedef PrUiPathPart UiPathPart;

// The paths that an element draws, such as an icon made of several strokes and fills. The parts paint in order, in one
// color, or in the element's text color if `currentColor` is set, in the space of the view box. The joins and caps
// apply to the parts that stroke, and the fill rule applies to the parts that fill (PrLayoutPath).
struct UiPath {
    Span<const UiPathPart> parts;
    PrVec2 viewBox;
    PrColor color;
    bool currentColor = false;
    PrPathJoin join = PrPathJoin_Round;
    PrPathCap cap = PrPathCap_Round;
    PrPathFillRule rule = PrPathFillRule_NonZero;
};

// What a text input edits (UiElement::edit). `value` is the text, which the caller holds and passes in every round.
// `flags` say how the input treats its text. `kind` is the kind of text, which chooses the on-screen keyboard
// (PrUiTextEditDesc). The colors of the caret and the selection are the element's (caretColor, selectionColor).
struct UiEdit {
    PrStringView value;
    PrUiTextEditFlags flags = 0;
    PrAppTextInputKind kind = PrAppTextInputKind_Text;
};

// An image that an element draws (PrLayoutContent). `rendering` says how the picture is sampled when it is scaled.
// `limit` is the brightest color that it paints, as a multiple of SDR white, or zero for no limit. `priority` says how
// soon its texture is needed. `upright` shows the picture as its orientation says, instead of as its texels are stored.
// `still` shows the first picture of an image that changes over time, such as an animated GIF, and does not play it.
// `timeline` is the timeline that such an image plays on, which the builder's owner keeps to pause or seek it, or a
// zero id for the texture cache's own timeline of the image.
//
// If the element shows fewer texels than the picture has, it draws a preview of the picture. It also draws a preview
// while the picture loads (PrTextureCacheAsk::detail).
struct UiImage {
    const PrTextureSource* source;
    PrLayoutImageRendering rendering = PrLayoutImageRendering_Auto;
    float limit = 0;
    PrTextureCachePriority priority = PrTextureCachePriority_Normal;
    bool upright = true;
    bool still = false;
    PrTextureTimeline timeline{};
};

// The rows of a list that a scroll container shows (UiBuilder::visibleRows): `count` rows from `first`, which the
// caller creates under `content`.
struct UiRows {
    UiElement content;
    uint32_t first;
    uint32_t count;
};

// What builders draw with, which outlives them (PrUiResources): the fonts that they set text in, in the families of a
// font set and the fonts made of them in each size, weight and slant that an element's style asks for, and the paths
// that path data describes, each parsed once and kept while content holds it. `set` must outlive them; with none, text
// is set in the tree's default font. Resources are used from one thread.
class UiResources {
public:
    explicit UiResources(PrFontSet* PR_NULLABLE set, PrFontFamily sans = prFontFamilyGeneric(PrFontGeneric_SystemUi),
            PrFontFamily mono = prFontFamilyGeneric(PrFontGeneric_Monospace)) {
        PrUiResourcesDesc desc = prUiResourcesDescDefault(set);
        desc.sans = sans;
        desc.mono = mono;
        resources_ = prUiResourcesCreate(&desc);
    }
    ~UiResources() { prUiResourcesDestroy(resources_); }
    UiResources(const UiResources&) = delete;
    UiResources& operator=(const UiResources&) = delete;

    PrUiResources* handle() const { return resources_; }

    // Returns the path that `data`, SVG path data, describes, which the resources parse on its first use and keep, so
    // that the same data gives the same path in every round while content holds it (prUiResourcesPath). The path stays
    // valid until the resources next collect their cache.
    const PrPath* path(PrStringView data) { return prUiResourcesPath(resources_, data); }

private:
    PrUiResources* resources_;
};

// The context that a builder creates elements on, what it draws with, and what it sets text in where nothing above an
// element sets it: the size, weight and color of its text. `resources` must outlive the builder. With no resources,
// text is set in the tree's default font.
struct UiBuilderDesc {
    PrUi* ui;
    UiResources* PR_NULLABLE resources = nullptr;
    float textSize = 16;
    float fontWeight = 400;
    PrColor textColor = {0, 0, 0, 1};
};

// A popup of a round (PrUiBuilderPopupDesc): the element that it floats from, its key among the context's portals, the
// node that it floats against, or none to float against `placement`'s anchor rect, where it floats, its portal's input,
// and whether focus moves into it as it opens.
struct UiPopup {
    PrLayoutNode from = kPrLayoutNodeNone;
    PrUiKey key = 0;
    PrLayoutNode anchor = kPrLayoutNodeNone;
    PrAppPopupPlacement placement{};
    PrUiFlags flags = 0;
    bool takesFocus = true;
};

// Creates elements on one context (PrUiBuilder). A builder is created and destroyed between rounds, and outlives no
// context that it creates elements on. A context keeps the subtrees of a builder's memos while the builder lives. A
// builder made over a handle uses the handle, which its owner destroys, as a memo's build gets it.
class UiBuilder {
public:
    explicit UiBuilder(const UiBuilderDesc& desc) : owned_(true) {
        PrUiBuilderDesc made = prUiBuilderDescDefault(desc.ui);
        made.resources = desc.resources != nullptr ? desc.resources->handle() : nullptr;
        made.textSize = desc.textSize;
        made.fontWeight = desc.fontWeight;
        made.textColor = desc.textColor;
        builder_ = prUiBuilderCreate(&made);
    }
    explicit UiBuilder(PrUiBuilder* builder) : builder_(builder), owned_(false) {}
    ~UiBuilder() {
        if (owned_)
            prUiBuilderDestroy(builder_);
    }
    UiBuilder(const UiBuilder&) = delete;
    UiBuilder& operator=(const UiBuilder&) = delete;

    PrUiBuilder* handle() const { return builder_; }

    // The context that the builder creates elements on, and its tree.
    PrUi* ui() const { return prUiBuilderUi(builder_); }
    PrLayoutTree* tree() const { return prUiBuilderTree(builder_); }

    // --- Elements ---

    // Creates a block element or an inline element under `parent`, keyed by `key` among the parent's children if it is
    // not zero.
    UiElement div(PrLayoutNode parent, PrUiKey key = 0) { return element(prUiBuilderDiv(builder_, parent, key)); }
    UiElement span(PrLayoutNode parent, PrUiKey key = 0) { return element(prUiBuilderSpan(builder_, parent, key)); }

    // Returns the direction of `node`'s content, its own or the one it inherits (prUiBuilderNodeDirection).
    PrTextDirection nodeDirection(PrLayoutNode node) { return prUiBuilderNodeDirection(builder_, node); }

    // Creates the root of a window's tree, which the round creates first: a block element that fills the viewport and
    // pads its content to the window's safe area, on `background`, which reaches under the system's bars
    // (prUiBuilderWindow).
    UiElement window(PrColor background) { return element(prUiBuilderWindow(builder_, background)); }

    // Creates a block element under `parent`, keyed by `key` across the whole tree, which keeps its identity and its
    // descendants' as it moves to another parent (prUiMovableElement).
    UiElement movable(PrLayoutNode parent, PrUiKey key) { return element(prUiBuilderMovable(builder_, parent, key)); }

    // Creates a replaced element under `parent`, keyed by `key` among the parent's children if it is not zero, a block
    // box whose content the caller sets (prLayoutTreeFrameSetContent).
    UiElement replaced(PrLayoutNode parent, PrUiKey key = 0) {
        return element(prUiBuilderReplaced(builder_, parent, key));
    }

    // Creates a replaced element under `parent` that draws the parts of `path` (prUiBuilderPath). The builder must have
    // resources. Its style sizes it as it sizes any element: `.size(14)` draws the paths scaled to 14 px.
    UiElement path(PrLayoutNode parent, const UiPath& path, PrUiKey key = 0);

    // Creates a replaced element under `parent` that draws `image` (prUiBuilderImage). Its style sizes and fits it as
    // it does any element: `.size(96).objectCover()` fills a square of 96 px.
    UiElement image(PrLayoutNode parent, const UiImage& image, PrUiKey key = 0);

    // Creates a replaced element under `parent` that draws what `record(PrDrawList*)` records, in px from the top left
    // of its content box, whose identity is `revision` (prUiBuilderDrawing). `record` runs only if the element does not
    // hold the drawing at that revision.
    template <typename Record>
    UiElement drawing(PrLayoutNode parent, uint64_t revision, Record&& record, PrUiKey key = 0) {
        PrUiDrawing drawing{.revision = revision, .record = scopedCallback(record), .context = &record};
        return element(prUiBuilderDrawing(builder_, parent, drawing, key));
    }

    // Creates a list of `count` rows of `rowHeight` px each in `scroll`, and returns the rows that its scrollport
    // shows, with `overscan` rows on either side, which the caller creates in order under the returned content
    // (prUiBuilderVisibleRows).
    UiRows visibleRows(UiElement scroll, uint32_t count, float rowHeight, uint32_t overscan = 4);

    // Creates the round's popup of `popup`, and returns the element that holds its content (prUiBuilderPopup).
    UiElement popup(const UiPopup& popup) {
        return element(prUiBuilderPopup(builder_, {
            .from = popup.from,
            .key = popup.key,
            .anchor = popup.anchor,
            .placement = popup.placement,
            .flags = popup.flags,
            .keepFocus = !popup.takesFocus,
        }));
    }

    // Creates the round's modal dialog over a scrim of `scrim`, placed on the viewport of `from` as `placement` says,
    // centered for the default (prUiBuilderDialog).
    UiElement dialog(PrLayoutNode from, PrUiKey key, PrColor scrim,
            PrUiDialogPlacement placement = PrUiDialogPlacement{}, PrUiFlags flags = 0) {
        PrUiBuilderDialogDesc desc{.from = from, .key = key, .scrim = scrim, .placement = placement, .flags = flags};
        return element(prUiBuilderDialog(builder_, desc));
    }

    // Creates the round's tooltip below `anchor`, or against `placement` (prUiBuilderTooltip).
    UiElement tooltip(PrLayoutNode anchor, PrUiKey key) {
        return element(prUiBuilderTooltip(builder_, anchor, key, nullptr));
    }
    UiElement tooltip(PrLayoutNode anchor, PrUiKey key, const PrAppPopupPlacement& placement) {
        return element(prUiBuilderTooltip(builder_, anchor, key, &placement));
    }

    // --- Memos ---

    // Creates the root of a memo of `inputs` under `parent`, keyed by `key` among the parent's children if it is not
    // zero, and keeps its subtree or builds it (Memos). Returns the root, or for a build that returns a result, the
    // root and the result in a UiResult.
    template <typename C>
    UiMemoReturn<C> memo(PrLayoutNode parent, const C& inputs, PrUiKey key = 0) {
        if constexpr (isSame<UiMemoResult<C>, void>) {
            return memoBuild(parent, key, MemoTypeOf<C>::kType, &inputs, sizeof(C), nullptr);
        } else {
            UiMemoResult<C> result{};
            UiElement root = memoBuild(parent, key, MemoTypeOf<C>::kType, &inputs, sizeof(C), &result);
            return UiMemoReturn<C>{result, root};
        }
    }

    // Returns the `T` kept on `node` under `key`, which starts zeroed and lasts while each round asks for it, as
    // prUiState keeps state, and as long as a round keeps the node. A memo keeps what its inputs do not hold this way,
    // such as where a drag began, on its root. No constructor or destructor runs, so `T` is trivial.
    template <typename T>
    T& state(PrLayoutNode node, uint64_t key = 0) {
        static_assert(isTriviallyCopyable<T> && isTriviallyDestructible<T>, "a node's state is plain data");
        return *static_cast<T*>(prUiState(ui(), node, &kUiStateOwner<T>, key, uint32_t(sizeof(T))));
    }

    // Returns the `T` that `node` provides under `key` to the nodes created under it in the current round, zeroed as
    // the round first asks for it (prUiProvide), as a group provides its value to its items. `T` is plain data.
    template <typename T>
    T& provide(PrLayoutNode node, uint64_t key = 0) {
        static_assert(isTriviallyCopyable<T> && isTriviallyDestructible<T>, "a node's context is plain data");
        return *static_cast<T*>(prUiProvide(ui(), node, &kUiContextOwner<T>, key, uint32_t(sizeof(T))));
    }

    // Returns the `T` that `node` or the nearest node that it was created under provides under `key` in the current
    // round, or null if none does, and writes the node that provides it to `provider`, if it is not null (prUiContext).
    template <typename T>
    T* PR_NULLABLE context(PrLayoutNode node, uint64_t key = 0, PrLayoutNode* PR_NULLABLE provider = nullptr) {
        return static_cast<T*>(prUiContext(ui(), node, &kUiContextOwner<T>, key, provider));
    }

    // Returns the `T` kept on `node` under `key`, as state keeps plain data, for a `T` that holds resources, such as
    // the text that a field holds while it is typed in. Its default constructor makes it in the first round that asks
    // for it, and its destructor runs when a round no longer asks for it, or the context is destroyed.
    template <typename T>
    T& object(PrLayoutNode node, uint64_t key = 0) {
        void* storage = prUiStateWithDestroy(ui(), node, &kUiObjectOwner<T>, key, uint32_t(sizeof(UiObjectSlot<T>)),
            &UiObjectSlot<T>::destroy);
        UiObjectSlot<T>* slot = static_cast<UiObjectSlot<T>*>(storage);
        if (!slot->made) {
            construct<T>(slot->storage);
            slot->made = true;
        }
        return *reinterpret_cast<T*>(slot->storage);
    }

    // --- Time ---

    // The time of the round being built (prUiBuilderTime).
    PrClockTime time() const { return prUiBuilderTime(builder_); }

    // Returns the eased progress of `animation` at the round's time, which `node` shows (prUiBuilderProgress), and the
    // value at that progress between `from` and `to`.
    float progress(PrLayoutNode node, const UiAnimation& animation) {
        PrUiAnimation timing = uiAnimationTiming(animation);
        return prUiBuilderProgress(builder_, node, timing);
    }
    float animate(PrLayoutNode node, const UiAnimation& animation, float from, float to) {
        return from + (to - from) * progress(node, animation);
    }

private:
    UiElement element(PrLayoutNode node) { return UiElement(builder_, node); }

    // The type of memo of inputs `C`, as the builder's memo holds it (PrUiBuilderMemoType): the build, which runs on a
    // builder over the handle, and C++'s ==, copy and destructor. A memo whose build returns nothing is given no
    // result.
    //
    // The type is a static member of a class template, as pr::Function's operations are, not a member variable
    // template: MSVC initializes a member variable template of this type at run time (C4268).
    template <typename C>
    struct MemoTypeOf {
        static void build(void* PR_NULLABLE, PrUiBuilder* builder, PrLayoutNode root, const void* inputs,
                void* PR_NULLABLE result) {
            UiBuilder ui(builder);
            const C& c = *static_cast<const C*>(inputs);
            if constexpr (isSame<UiMemoResult<C>, void>) {
                PR_ASSERT(result == nullptr);
                c.build(ui, UiElement(builder, root));
            } else {
                UiMemoResult<C> out = c.build(ui, UiElement(builder, root));
                if (result != nullptr)
                    *static_cast<UiMemoResult<C>*>(result) = out;
            }
        }
        static bool equal(const void* a, const void* b, uint32_t) {
            return bool(*static_cast<const C*>(a) == *static_cast<const C*>(b));
        }
        static void copy(void* to, const void* from, uint32_t) { construct<C>(to, *static_cast<const C*>(from)); }
        static void release(void* inputs) { destruct(static_cast<C*>(inputs)); }
        static constexpr PrUiBuilderMemoType kType = {.build = build, .equal = equal, .copy = copy, .destroy = release};
    };

    // Creates a memo's root with the builder's memo (prUiBuilderMemo), and keeps its subtree or builds it from `inputs`
    // of `type`, writing its result, which starts as nothing having happened, to `result` if it has one.
    UiElement memoBuild(PrLayoutNode parent, PrUiKey key, const PrUiBuilderMemoType& type, const void* inputs,
            uint32_t size, void* PR_NULLABLE result) {
        return element(prUiBuilderMemo(builder_, parent,
            {.type = &type, .inputs = inputs, .size = size, .result = result, .key = key}));
    }

    PrUiBuilder* builder_;
    bool owned_;
};

// An element of `builder`.
inline UiElement::UiElement(UiBuilder* builder, PrLayoutNode node) :
        UiStyleCalls(builder->handle(), node, PrUiWhere_Always) {}

// The definitions of the members of UiElement that need lib/ui's builder.
inline UiElement& UiElement::text(PrStringView text) {
    prUiBuilderText(builder_, node_, text);
    return *this;
}
inline bool UiElement::hoveredFor(double milliseconds) const {
    return prUiIsHoveredFor(ui(), node_, milliseconds);
}
inline bool UiElement::edit(const UiEdit& edit, PrStringView* changed) {
    return prUiBuilderEdit(builder_, node_, {.value = edit.value, .flags = edit.flags, .kind = edit.kind}, changed);
}
inline bool UiElement::dismissed(PrLayoutNode from) {
    return prUiDismissed(ui(), node_, from);
}

// The definitions of the members of UiBuilder that convert to lib/ui's builder's types.
inline UiElement UiBuilder::path(PrLayoutNode parent, const UiPath& path, PrUiKey key) {
    return element(prUiBuilderPath(builder_, parent, {
        .parts = path.parts.data(),
        .partCount = path.parts.count(),
        .viewBox = path.viewBox,
        .color = path.color,
        .currentColor = path.currentColor,
        .join = path.join,
        .cap = path.cap,
        .rule = path.rule,
    }, key));
}
inline UiElement UiBuilder::image(PrLayoutNode parent, const UiImage& image, PrUiKey key) {
    return element(prUiBuilderImage(builder_, parent, {
        .source = image.source,
        .rendering = image.rendering,
        .limit = image.limit,
        .priority = image.priority,
        .upright = image.upright,
        .still = image.still,
        .timeline = image.timeline,
    }, key));
}
inline UiRows UiBuilder::visibleRows(UiElement scroll, uint32_t count, float rowHeight, uint32_t overscan) {
    PrUiRows rows = prUiBuilderVisibleRows(builder_, scroll, count, rowHeight, overscan);
    return UiRows{.content = element(rows.content), .first = rows.first, .count = rows.count};
}

} // namespace pr

PR_ASSUME_NONNULL_END
