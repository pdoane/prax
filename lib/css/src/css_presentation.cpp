// Rendering documents: the computed style of each element, projected onto a layout tree.
//
// css-cascade-5 - https://drafts.csswg.org/css-cascade-5/
// css-display-4 - https://drafts.csswg.org/css-display-4/
// css-backgrounds-3 - https://drafts.csswg.org/css-backgrounds-3/
// css-transforms-1 - https://drafts.csswg.org/css-transforms-1/
// css-fonts-4 - https://drafts.csswg.org/css-fonts-4/

#include "pr/css_presentation.h"
#include "css/src/css_presentation.h"

#include "pr/alloc.h"
#include "pr/ascii.h"
#include "pr/atomic.h"
#include "pr/color_space.h"
#include "pr/count_of.h"
#include "pr/float.h"
#include "pr/font_math.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/layout_query.h"
#include "pr/layout_scene.h"
#include "pr/layout_scroller.h"
#include "pr/locale.h"
#include "pr/mem.h"
#include "pr/perf.h"
#include "pr/sort.h"
#include "pr/string_ops.h"
#include "pr/string_trim.h"
#include "pr/text_break.h"
#include "pr/text_buffer.h"
#include "pr/thread.h"
#include "pr/time.h"
#include "pr/url.h"
#include "pr/utf8.h"

#include "css/src/css_animation.h"
#include "css/src/css_boxes.h"
#include "css/src/css_cascade.h"
#include "css/src/css_color_value.h"
#include "css/src/css_computed.h"
#include "css/src/css_counter_pass.h"
#include "css/src/css_cross_fade.h"
#include "css/src/css_filter.h"
#include "css/src/css_font_face.h"
#include "css/src/css_gradient.h"
#include "css/src/css_grid.h"
#include "css/src/css_hints.h"
#include "css/src/css_inline_style.h"
#include "css/src/css_keyword.h"
#include "css/src/css_math.h"
#include "css/src/css_media.h"
#include "css/src/css_object.h"
#include "css/src/css_parser.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_presentation_page.h"
#include "css/src/css_resize_observer.h"
#include "css/src/css_root.h"
#include "css/src/css_selection.h"
#include "css/src/css_serialize.h"
#include "css/src/css_shape.h"
#include "css/src/css_unit.h"
#include "dom/src/dom_attribute.h"
#include "dom/src/dom_class.h"
#include "dom/src/dom_control.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_flat.h"
#include "dom/src/dom_microsyntax.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_resource.h"
#include "dom/src/dom_slot.h"
#include "dom/src/dom_top_layer.h"
#include "dom/src/dom_use.h"

namespace pr_impl {

namespace {

bool hasKeyword(CssValueRun run, PrCssKeyword keyword) {
    for (uint32_t i = 0; i < run.count; ++i) {
        if (cssValueIsKeyword(&run.values[i], keyword))
            return true;
    }
    return false;
}

// Returns true if `node` is a keyword that is an operand of a calculation: the none of clamp(), or the size of a
// calc-size() calculation. Any other keyword of a math function, as round()'s strategy, is an argument of its own.
bool isOperandKeyword(const CssValueNode& node) {
    if (node.kind != PrCssValueKind_Keyword)
        return false;
    PrCssKeyword keyword = cssValueKeyword(&node);
    return keyword == PrCssKeyword_None || keyword == PrCssKeyword_Size;
}

// Appends the node at `index` of a computed calculation tree, and the nodes of its operands, to `out` as layout
// calculation nodes. The `size` of a calc-size() calculation is a PrLayoutCalcLeaf_Size leaf. Returns false for a node
// that layout calculations cannot hold.
bool calcNodes(CssValueRun run, uint32_t index, RawArray<PrLayoutCalcNode>& out) {
    const CssValueNode* value = &run.values[index];
    auto leaf = [&](PrLayoutCalcLeaf kind, double number) {
        out.push(prLayoutCalcLeaf(kind, number));
        return true;
    };
    // Appends an operation, then the operands among the node's children, skipping commas and the keywords that are not
    // operands.
    auto operation = [&](PrLayoutCalcOp op) {
        uint32_t at = out.count;
        out.push(prLayoutCalcOperation(op, 0));
        uint32_t operands = 0;
        CssValueRun children = cssValueChildren(run, index);
        for (uint32_t i = 0; i < children.count; i = i + children.values[i].next) {
            const CssValueNode& child = children.values[i];
            bool argument = child.kind == PrCssValueKind_Keyword && !isOperandKeyword(child);
            if (child.kind == PrCssValueKind_Literal || argument)
                continue;
            if (!calcNodes(children, i, out))
                return false;
            ++operands;
        }
        out.data[at] = prLayoutCalcOperation(op, operands);
        return true;
    };
    switch (value->kind) {
        case PrCssValueKind_Math:
            return calcNodes(run, index + 1, out);
        case PrCssValueKind_Number:
        case PrCssValueKind_Integer:
            return leaf(PrLayoutCalcLeaf_Number, value->number);
        case PrCssValueKind_Percentage:
            return leaf(PrLayoutCalcLeaf_Percent, value->number);
        case PrCssValueKind_Dimension: {
            double scale = cssUnitCategory(value->unit) == CssUnitCategory_Length ? cssUnitScale(value->unit) : 0;
            return scale != 0 && leaf(PrLayoutCalcLeaf_Px, cssUnitToCanonical(value->number, value->unit));
        }
        case PrCssValueKind_Keyword:
            if (cssValueKeyword(value) == PrCssKeyword_Size)
                return leaf(PrLayoutCalcLeaf_Size, 0);
            return cssValueKeyword(value) == PrCssKeyword_None && leaf(PrLayoutCalcLeaf_None, 0);
        case PrCssValueKind_Calc:
            switch (value->aux & CssValueAuxFlag_CalcOperator) {
                case PrCssCalc_Sum:     return operation(PrLayoutCalcOp_Sum);
                case PrCssCalc_Product: return operation(PrLayoutCalcOp_Product);
                case PrCssCalc_Negate:  return operation(PrLayoutCalcOp_Negate);
                default:                      return operation(PrLayoutCalcOp_Invert);
            }
        case PrCssValueKind_Function: {
            PrCssKeyword strategy = PrCssKeyword_Nearest;
            CssValueRun children = cssValueChildren(run, index);
            for (uint32_t i = 0; i < children.count; i = i + children.values[i].next) {
                if (children.values[i].kind == PrCssValueKind_Keyword && !isOperandKeyword(children.values[i]))
                    strategy = cssValueKeyword(&children.values[i]);
            }
            switch (cssMathFunction(cssValueKeyword(value))) {
                case CssValueDef_MinFn:     return operation(PrLayoutCalcOp_Min);
                case CssValueDef_MaxFn:     return operation(PrLayoutCalcOp_Max);
                case CssValueDef_ClampFn:   return operation(PrLayoutCalcOp_Clamp);
                case CssValueDef_HypotFn:   return operation(PrLayoutCalcOp_Hypot);
                case CssValueDef_ModFn:     return operation(PrLayoutCalcOp_Mod);
                case CssValueDef_RemFn:     return operation(PrLayoutCalcOp_Rem);
                case CssValueDef_AbsFn:     return operation(PrLayoutCalcOp_Abs);
                case CssValueDef_SignFn:    return operation(PrLayoutCalcOp_Sign);
                case CssValueDef_RandomFn: {
                    // A computed random() has a `fixed` key, whose base is its first operand (prF64RangeAt). A step
                    // left out is None.
                    uint32_t at = out.count;
                    if (!operation(PrLayoutCalcOp_Random))
                        return false;
                    if (out.data[at].count == 3) {
                        out.push(prLayoutCalcLeaf(PrLayoutCalcLeaf_None, 0));
                        out.data[at] = prLayoutCalcOperation(PrLayoutCalcOp_Random, 4);
                    }
                    return out.data[at].count == 4;
                }
                case CssValueDef_RoundFn:
                    if (strategy == PrCssKeyword_Up)
                        return operation(PrLayoutCalcOp_RoundUp);
                    if (strategy == PrCssKeyword_Down)
                        return operation(PrLayoutCalcOp_RoundDown);
                    if (strategy == PrCssKeyword_ToZero)
                        return operation(PrLayoutCalcOp_RoundToZero);
                    return operation(PrLayoutCalcOp_RoundNearest);
                default:
                    return false;
            }
        }
        default:
            return false;
    }
}

// Appends to `out` the calc-size() `run` of a computed value prepared (cssCalcSizeOf): its calculation, with what its
// basis was substituted into it, and sets `basis` to the basis that it is left with. Returns false if the preparation
// fails, or the calc-size() is more than layout calculations hold.
bool calcSizeNodes(CssValueRun run, RawArray<PrLayoutCalcNode>& out, PrLayoutSizeBasis* basis) {
    CssValuePool pool{};
    CssMathScratch scratch{};
    bool held = cssCalcSizeOf(&pool, run, &scratch);
    if (held) {
        CssValueRun prepared = cssValuePoolRun(&pool, CssValueSpan{0, pool.values.count});
        const CssValueNode* given = &prepared.values[kCssCalcSizeBasis];
        // A prepared basis is a keyword or 100%.
        PrCssKeyword keyword = given->kind == PrCssValueKind_Keyword ? cssValueKeyword(given) : PrCssKeyword_Count;
        switch (keyword) {
            case PrCssKeyword_Any:        *basis = PrLayoutSizeBasis_Any; break;
            case PrCssKeyword_Auto:       *basis = PrLayoutSizeBasis_Auto; break;
            case PrCssKeyword_Stretch:    *basis = PrLayoutSizeBasis_Stretch; break;
            case PrCssKeyword_MinContent: *basis = PrLayoutSizeBasis_MinContent; break;
            case PrCssKeyword_MaxContent: *basis = PrLayoutSizeBasis_MaxContent; break;
            case PrCssKeyword_FitContent: *basis = PrLayoutSizeBasis_FitContent; break;
            case PrCssKeyword_Content:    *basis = PrLayoutSizeBasis_Content; break;
            default:                      held = false; break;
        }
        if (given->kind == PrCssValueKind_Percentage) {
            *basis = PrLayoutSizeBasis_Percent;
            held = true;
        }
        held = held && calcNodes(prepared, kCssCalcSizeCalculation, out);
    }
    cssMathScratchReset(&scratch);
    cssValuePoolReset(&pool);
    return held;
}

// Returns a length in the form that layout takes: pixels, a percentage, a calculation of both, auto, none, stretch,
// min-content, max-content, fit-content or a calc-size(). A value that layout cannot hold is `fallback`, which the
// caller chooses from the property's grammar, usually its initial value. Such a value is a calculation that layout
// calculations cannot hold, a sizing function that layout does not support, such as fit-content(), or any other
// keyword.
PrLayoutLength lengthOf(PrCssPresentation* r, CssValueRun run, PrLayoutLength fallback) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Auto: return prLayoutLengthAuto();
        case PrCssKeyword_None: return prLayoutLengthNone();
        case PrCssKeyword_Stretch: return prLayoutLengthStretch();
        case PrCssKeyword_MinContent: return prLayoutLengthMinContent();
        case PrCssKeyword_MaxContent: return prLayoutLengthMaxContent();
        case PrCssKeyword_FitContent: return prLayoutLengthFitContent();
        case PrCssKeyword_Count: break;
        default: return fallback;
    }
    if (run.count == 0)
        return fallback;
    const CssValueNode* value = &run.values[0];
    if (value->kind == PrCssValueKind_Function && cssValueKeyword(value) == PrCssKeyword_CalcSize) {
        r->calc.clear();
        PrLayoutSizeBasis basis = PrLayoutSizeBasis_None;
        if (!calcSizeNodes(run, r->calc, &basis))
            return fallback;
        return prLayoutLengthInternSize(r->tree, basis, r->calc.data, r->calc.count);
    }
    if (value->kind == PrCssValueKind_Percentage)
        return prLayoutLengthPercent(float(value->number));
    if (value->kind != PrCssValueKind_Math) {
        double px = 0;
        return cssResolveLength(run, 0, 0, &px) ? prLayoutLengthPx(float(px)) : fallback;
    }
    r->calc.clear();
    if (!calcNodes(run, 0, r->calc))
        return fallback;
    return prLayoutLengthIntern(r->tree, r->calc.data, r->calc.count);
}

// Returns the length that `run` holds, as lengthOf does, or `fallback` if it holds a keyword. A property whose grammar
// takes a keyword that layout does not hold, such as a gap's normal, takes the keyword as the fallback.
PrLayoutLength fixedLengthOf(PrCssPresentation* r, CssValueRun run, PrLayoutLength fallback) {
    PrLayoutLength length = lengthOf(r, run, fallback);
    return prLayoutWordKind(length.bits) == PrLayoutWordKind_Keyword ? fallback : length;
}

// Returns the px of a computed length, or 0 if it does not resolve.
double pxOf(CssValueRun run) {
    double px = 0;
    cssResolveLength(run, 0, 0, &px);
    return px;
}

// Returns true if the display generates a ruby box (css-ruby-1/#ruby-display). Every ruby box is inline-level.
bool rubyDisplay(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Ruby:
        case PrCssKeyword_RubyBase:
        case PrCssKeyword_RubyText:
        case PrCssKeyword_RubyBaseContainer:
        case PrCssKeyword_RubyTextContainer:
            return true;
        default:
            return false;
    }
}

// Returns the kind of box that a computed display value generates. The parser holds the two-keyword forms as their
// legacy keywords. The engine lays out every inner display other than flow, flow-root, flex, grid and table as flow. It
// lays out an inline-level box of another inner display as an inline box. A ruby box is such a box.
PrLayoutDisplay displayOf(CssValueRun run) {
    if (hasKeyword(run, PrCssKeyword_None))
        return PrLayoutDisplay_None;
    if (hasKeyword(run, PrCssKeyword_InlineBlock))
        return PrLayoutDisplay_InlineBlock;
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_InlineFlex: return PrLayoutDisplay_InlineFlex;
        case PrCssKeyword_Flex: return PrLayoutDisplay_Flex;
        // A legacy box lays out as a flex container (compat/#css-keyword-mappings, flexOf).
        case PrCssKeyword_WebkitInlineBox: return PrLayoutDisplay_InlineFlex;
        case PrCssKeyword_WebkitBox: return PrLayoutDisplay_Flex;
        case PrCssKeyword_InlineGrid: return PrLayoutDisplay_InlineGrid;
        case PrCssKeyword_Grid: return PrLayoutDisplay_Grid;
        case PrCssKeyword_Table: return PrLayoutDisplay_Table;
        case PrCssKeyword_InlineTable: return PrLayoutDisplay_InlineTable;
        case PrCssKeyword_TableRowGroup: return PrLayoutDisplay_TableRowGroup;
        case PrCssKeyword_TableHeaderGroup: return PrLayoutDisplay_TableHeaderGroup;
        case PrCssKeyword_TableFooterGroup: return PrLayoutDisplay_TableFooterGroup;
        case PrCssKeyword_TableRow: return PrLayoutDisplay_TableRow;
        case PrCssKeyword_TableColumnGroup: return PrLayoutDisplay_TableColumnGroup;
        case PrCssKeyword_TableColumn: return PrLayoutDisplay_TableColumn;
        case PrCssKeyword_TableCell: return PrLayoutDisplay_TableCell;
        case PrCssKeyword_TableCaption: return PrLayoutDisplay_TableCaption;
        default: break;
    }
    // Only a MathML element keeps a math display, which gives a math box (mathml-core/#new-display-math-value).
    if (hasKeyword(run, PrCssKeyword_Math))
        return hasKeyword(run, PrCssKeyword_Block) ? PrLayoutDisplay_BlockMath : PrLayoutDisplay_InlineMath;
    if (hasKeyword(run, PrCssKeyword_Inline) || hasKeyword(run, PrCssKeyword_Contents) || rubyDisplay(run))
        return PrLayoutDisplay_Inline;
    if (hasKeyword(run, PrCssKeyword_FlowRoot))
        return PrLayoutDisplay_FlowRoot;
    return PrLayoutDisplay_Block;
}

// Returns true if size containment applies to a box of `display`, of a replaced element if `replaced` is set: not to a
// box whose inner display is table, to an internal table box, which a caption is not, or to an inline box that is not
// atomic (css-contain-2/#containment-size). A replaced element has no inner display, and one whose display is
// layout-internal is laid out as inline.
bool sizeContainable(PrLayoutDisplay display, bool replaced) {
    if (replaced)
        return true;
    bool internal = prLayoutDisplayIsLayoutInternal(display) && display != PrLayoutDisplay_TableCaption;
    return !internal && display != PrLayoutDisplay_Inline && display != PrLayoutDisplay_Table &&
        display != PrLayoutDisplay_InlineTable;
}

// Returns the alignment that a computed alignment property names (css-align-3/#alignment-values), with its overflow
// position. Returns `otherwise` if the keywords name no alignment that a flex container reads.
PrLayoutAlignment alignmentOf(CssValueRun run, PrLayoutAlignment otherwise) {
    PrLayoutAlignment value = otherwise;
    uint32_t flags = 0;
    bool last = false;
    bool legacy = false;
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        if (run.values[i].kind != PrCssValueKind_Keyword)
            continue;
        switch (cssValueKeyword(&run.values[i])) {
            case PrCssKeyword_Safe: flags |= PrLayoutAlignmentFlag_Safe; break;
            case PrCssKeyword_Legacy: legacy = true; break;
            case PrCssKeyword_Unsafe: flags |= PrLayoutAlignmentFlag_Unsafe; break;
            case PrCssKeyword_Last: last = true; break;
            case PrCssKeyword_Baseline:
                value = last ? PrLayoutAlignment_LastBaseline : PrLayoutAlignment_Baseline;
                break;
            case PrCssKeyword_Auto: value = PrLayoutAlignment_Auto; break;
            case PrCssKeyword_Normal: value = PrLayoutAlignment_Normal; break;
            case PrCssKeyword_Stretch: value = PrLayoutAlignment_Stretch; break;
            case PrCssKeyword_Center: value = PrLayoutAlignment_Center; break;
            case PrCssKeyword_Start: value = PrLayoutAlignment_Start; break;
            case PrCssKeyword_End: value = PrLayoutAlignment_End; break;
            case PrCssKeyword_SelfStart: value = PrLayoutAlignment_SelfStart; break;
            case PrCssKeyword_SelfEnd: value = PrLayoutAlignment_SelfEnd; break;
            case PrCssKeyword_FlexStart: value = PrLayoutAlignment_FlexStart; break;
            case PrCssKeyword_FlexEnd: value = PrLayoutAlignment_FlexEnd; break;
            case PrCssKeyword_Left: value = PrLayoutAlignment_Left; break;
            case PrCssKeyword_Right: value = PrLayoutAlignment_Right; break;
            case PrCssKeyword_SpaceBetween: value = PrLayoutAlignment_SpaceBetween; break;
            case PrCssKeyword_SpaceAround: value = PrLayoutAlignment_SpaceAround; break;
            case PrCssKeyword_SpaceEvenly: value = PrLayoutAlignment_SpaceEvenly; break;
            default: break;
        }
    }
    // Legacy with a position passes its alignment to descendants whose own value is plain legacy, which the cascade has
    // computed to it.
    if (legacy && value != otherwise)
        flags |= PrLayoutAlignmentFlag_Legacy;
    return PrLayoutAlignment(value | flags);
}

// Returns the number that a computed flex-grow or flex-shrink holds, in a float's range. A factor past it, written as a
// number or the sum of an animation, is the largest finite one, as an infinite calculation is
// (css-values-4/#calc-ieee). NaN, which an animation may give, is 0.
float factorOf(CssValueRun run, float otherwise) {
    bool number = run.count == 1 &&
        (run.values[0].kind == PrCssValueKind_Number || run.values[0].kind == PrCssValueKind_Integer);
    if (!number)
        return otherwise;
    double factor = run.values[0].number;
    return prF64IsNan(factor) ? 0 : float(prF64Clamp(factor, -double(kPrF32Max), double(kPrF32Max)));
}

// Sets the preferred aspect ratio of `box` from a computed aspect-ratio (css-sizing-4/#aspect-ratio). The ratio is the
// width over the height, or zero for auto or a degenerate ratio. Also records whether auto was given with the ratio.
void aspectRatioOf(CssValueRun run, PrLayoutBoxStyle& box) {
    double terms[2] = {0, 0};
    uint32_t count = 0;
    for (uint32_t i = 0; i < run.count && count < 2; i = i + run.values[i].next) {
        const CssValueNode& value = run.values[i];
        if (value.kind == PrCssValueKind_Number || value.kind == PrCssValueKind_Integer)
            terms[count++] = value.number;
    }
    double ratio = count == 2 && terms[0] > 0 && terms[1] > 0 ? terms[0] / terms[1] : 0;
    box.aspectRatio = prF64IsFinite(ratio) && float(ratio) > 0 && prF32IsFinite(float(ratio)) ? float(ratio) : 0;
    box.aspectRatioAuto = box.aspectRatio > 0 && hasKeyword(run, PrCssKeyword_Auto);
}

// Returns the table group that a computed style projects onto (css-tables-3), with the spans `columnSpan` and `rowSpan`
// that the element's attributes give.
PrLayoutTableStyle tableOf(const CssComputedStyle* style, uint16_t columnSpan, uint16_t rowSpan) {
    PrLayoutTableStyle table = prLayoutTableStyleDefault();
    // The computed value is two absolute lengths, horizontal then vertical.
    CssValueRun spacing = cssComputedValue(style, PrCssProperty_BorderSpacing);
    if (spacing.count != 0) {
        double horizontal = pxOf(cssValueSubtree(spacing, 0));
        uint32_t second = spacing.values[0].next;
        double vertical = second < spacing.count ? pxOf(cssValueSubtree(spacing, second)) : horizontal;
        table.borderSpacing[0] = prLayoutUnitFromPxDouble(horizontal > 0 ? horizontal : 0);
        table.borderSpacing[1] = prLayoutUnitFromPxDouble(vertical > 0 ? vertical : 0);
    }
    if (cssComputedFirstKeyword(style, PrCssProperty_BorderCollapse) == PrCssKeyword_Collapse)
        table.borderCollapse = PrLayoutBorderCollapse_Collapse;
    if (cssComputedFirstKeyword(style, PrCssProperty_CaptionSide) == PrCssKeyword_Bottom)
        table.captionSide = PrLayoutCaptionSide_Bottom;
    if (cssComputedFirstKeyword(style, PrCssProperty_TableLayout) == PrCssKeyword_Fixed)
        table.tableLayout = PrLayoutTableLayout_Fixed;
    table.columnSpan = columnSpan;
    table.rowSpan = rowSpan;
    return table;
}

// Returns the breadth of a track sizing function that the computed value `run` holds (css-grid-1/#track-sizes).
PrLayoutTrackBreadth breadthOf(PrCssPresentation* r, CssValueRun run) {
    if (run.count == 0)
        return prLayoutTrackBreadthAuto();
    const CssValueNode& value = run.values[0];
    if (value.kind == PrCssValueKind_Dimension && value.unit == PrCssUnit_Fr)
        return prLayoutTrackBreadthFlex(float(value.number > 0 ? value.number : 0));
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_MinContent: return prLayoutTrackBreadthMinContent();
        case PrCssKeyword_MaxContent: return prLayoutTrackBreadthMaxContent();
        case PrCssKeyword_Count: break;
        default: return prLayoutTrackBreadthAuto();
    }
    PrLayoutLength length = lengthOf(r, run, prLayoutLengthAuto());
    bool fixed = prLayoutWordKind(length.bits) != PrLayoutWordKind_Keyword;
    return fixed ? prLayoutTrackBreadthLength(length) : prLayoutTrackBreadthAuto();
}

// Returns the track sizing function at `index` of `run`: a breadth, minmax(), or fit-content()
// (css-grid-1/#track-sizes).
PrLayoutGridTrack trackOf(PrCssPresentation* r, CssValueRun run, uint32_t index) {
    const CssValueNode* value = &run.values[index];
    if (cssValueIsFunction(value, PrCssKeyword_Minmax)) {
        CssValueRun args = cssValueChildren(run, index);
        uint32_t second = args.values[0].next;
        if (second < args.count && args.values[second].kind == PrCssValueKind_Literal)
            second += args.values[second].next;
        PrLayoutTrackBreadth max;
        if (second < args.count)
            max = breadthOf(r, cssValueSubtree(args, second));
        else
            max = prLayoutTrackBreadthAuto();
        return PrLayoutGridTrack{breadthOf(r, cssValueSubtree(args, 0)), max, prLayoutLengthPx(0)};
    }
    // A limit that layout cannot hold limits nothing, which leaves the track auto.
    if (cssValueIsFunction(value, PrCssKeyword_FitContent)) {
        CssValueRun args = cssValueChildren(run, index);
        PrLayoutLength limit =
            args.count != 0 ? fixedLengthOf(r, cssValueSubtree(args, 0), prLayoutLengthAuto()) : prLayoutLengthAuto();
        if (prLayoutWordKind(limit.bits) == PrLayoutWordKind_Keyword)
            return PrLayoutGridTrack{prLayoutTrackBreadthAuto(), prLayoutTrackBreadthAuto(), prLayoutLengthPx(0)};
        return PrLayoutGridTrack{prLayoutTrackBreadthAuto(), prLayoutTrackBreadthFitContent(), limit};
    }
    PrLayoutTrackBreadth breadth = breadthOf(r, cssValueSubtree(run, index));
    bool flexible = prLayoutWordKind(breadth.bits) == PrLayoutWordKind_Number;
    return PrLayoutGridTrack{flexible ? prLayoutTrackBreadthAuto() : breadth, breadth, prLayoutLengthPx(0)};
}

// Adds the names of the <line-names> block at `*at` of `run`, which starts with its '[', to `names` at `line`, and
// moves `*at` past its ']'.
void lineNamesOf(PrCssPresentation* r, CssValueRun run, uint32_t* at, uint32_t line, RawArray<PrLayoutGridLineName>& names) {
    uint32_t i = *at + run.values[*at].next;
    for (; i < run.count && !cssValueIsLiteral(&run.values[i], ']'); i += run.values[i].next) {
        if (run.values[i].kind != PrCssValueKind_Ident)
            continue;
        PrLayoutName name = prLayoutNameIntern(r->tree, cssValueText(run, &run.values[i]));
        names.push(PrLayoutGridLineName{line, name});
    }
    *at = i < run.count ? i + run.values[i].next : i;
}

// Adds the line names and tracks of the list `run`, the content of a repeat() after its count or of a whole track list,
// to the presentation's scratch, with each name at the line before the next track, counted from `first`.
void trackItemsOf(PrCssPresentation* r, CssValueRun run, uint32_t first, RawArray<PrLayoutGridLineName>& names) {
    for (uint32_t i = 0; i < run.count;) {
        const CssValueNode* value = &run.values[i];
        if (cssValueIsLiteral(value, '[')) {
            lineNamesOf(r, run, &i, r->gridTracks.count - first, names);
            continue;
        }
        if (value->kind != PrCssValueKind_Literal && r->gridTracks.count < kPrLayoutGridMaxLine)
            r->gridTracks.push(trackOf(r, run, i));
        i += value->next;
    }
}

// The arguments of a computed repeat(): its count, and the items after the comma that it repeats.
struct RepeatArgs {
    const CssValueNode* count;  // an Integer, or the keyword of an automatic repetition
    CssValueRun items;
};

// Reads the arguments of the repeat() function at `index` of `run`. Returns false if it has none.
bool repeatArgsOf(CssValueRun run, uint32_t index, RepeatArgs* out) {
    CssValueRun args = cssValueChildren(run, index);
    if (args.count == 0)
        return false;
    uint32_t start = args.values[0].next;
    if (start < args.count && cssValueIsLiteral(&args.values[start], ','))
        start += args.values[start].next;
    *out = RepeatArgs{.count = args.values, .items = CssValueRun{args.values + start, args.count - start, args.text}};
    return true;
}

// Returns the number of times that a repetition by a count repeats its items.
double repetitionsOf(const RepeatArgs& args) {
    return args.count->kind == PrCssValueKind_Integer ? args.count->number : 1;
}

// Returns the line-name list of a computed `subgrid <line-name-list>?`, interned (css-grid-2/#subgrid-listing). Each
// <line-names> names one line. A repetition by a count is expanded, and an auto-fill repetition is kept as one
// repetition whose names are stored separately.
PrLayoutGridTracksIndex subgridListOf(PrCssPresentation* r, CssValueRun run) {
    r->gridNames.clear();
    r->gridRepeatNames.clear();
    PrLayoutGridTrackList list{.subgrid = true};
    uint32_t line = 0;
    // Adds each <line-names> block of `items` to `names`, one line per block, starting at line `*at`, and advances
    // `*at`.
    auto namesOf = [&](CssValueRun items, uint32_t* at, RawArray<PrLayoutGridLineName>& names) {
        for (uint32_t k = 0; k < items.count && *at < uint32_t(kPrLayoutGridMaxLine);) {
            if (!cssValueIsLiteral(&items.values[k], '[')) {
                k += items.values[k].next;
                continue;
            }
            lineNamesOf(r, items, &k, *at, names);
            ++*at;
        }
    };
    for (uint32_t i = 0; i < run.count;) {
        const CssValueNode* value = &run.values[i];
        if (cssValueIsLiteral(value, '[')) {
            if (line < uint32_t(kPrLayoutGridMaxLine))
                lineNamesOf(r, run, &i, line++, r->gridNames);
            else
                i += value->next;
            continue;
        }
        uint32_t at = i;
        i += value->next;
        RepeatArgs args{};
        if (!cssValueIsFunction(value, PrCssKeyword_Repeat) || !repeatArgsOf(run, at, &args))
            continue;
        if (cssValueIsKeyword(args.count, PrCssKeyword_AutoFill)) {
            if (list.repeat != PrLayoutGridRepeat_None)
                continue;
            uint32_t count = 0;
            namesOf(args.items, &count, r->gridRepeatNames);
            if (count == 0)
                continue;
            list.repeat = PrLayoutGridRepeat_AutoFill;
            list.repeatStart = line;
            list.repeatCount = count;
            continue;
        }
        double count = repetitionsOf(args);
        for (double k = 0; k < count && line < uint32_t(kPrLayoutGridMaxLine); ++k)
            namesOf(args.items, &line, r->gridNames);
    }
    list.names = r->gridNames.data;
    list.nameCount = r->gridNames.count;
    list.repeatNames = r->gridRepeatNames.data;
    list.repeatNameCount = r->gridRepeatNames.count;
    list.lineCount = line;
    return prLayoutGridTracksIntern(r->tree, &list);
}

// Returns the track list that a computed grid-template-columns, grid-template-rows or implicit track size holds,
// interned (css-grid-1/#track-sizing). A repetition by a count is expanded, and an automatic repetition is kept as one
// repetition with its names apart. None has no tracks, and subgrid gives a line-name list (subgridListOf).
PrLayoutGridTracksIndex trackListOf(PrCssPresentation* r, CssValueRun run) {
    PrCssKeyword keyword = cssValueRunFirstKeyword(run);
    if (run.count == 0 || keyword == PrCssKeyword_None)
        return kPrLayoutGridTracksNone;
    if (keyword == PrCssKeyword_Subgrid)
        return subgridListOf(r, run);
    r->gridTracks.clear();
    r->gridNames.clear();
    r->gridRepeatNames.clear();
    PrLayoutGridTrackList list{};
    for (uint32_t i = 0; i < run.count;) {
        const CssValueNode* value = &run.values[i];
        if (cssValueIsLiteral(value, '[')) {
            lineNamesOf(r, run, &i, r->gridTracks.count, r->gridNames);
            continue;
        }
        if (!cssValueIsFunction(value, PrCssKeyword_Repeat)) {
            if (value->kind != PrCssValueKind_Literal && r->gridTracks.count < kPrLayoutGridMaxLine)
                r->gridTracks.push(trackOf(r, run, i));
            i += value->next;
            continue;
        }
        RepeatArgs args{};
        bool repeats = repeatArgsOf(run, i, &args);
        i += value->next;
        if (!repeats)
            continue;
        bool fills = cssValueIsKeyword(args.count, PrCssKeyword_AutoFill);
        bool automatic = fills || cssValueIsKeyword(args.count, PrCssKeyword_AutoFit);
        if (automatic && list.repeat == PrLayoutGridRepeat_None) {
            list.repeat = fills ? PrLayoutGridRepeat_AutoFill : PrLayoutGridRepeat_AutoFit;
            list.repeatStart = r->gridTracks.count;
            trackItemsOf(r, args.items, list.repeatStart, r->gridRepeatNames);
            list.repeatCount = r->gridTracks.count - list.repeatStart;
            if (list.repeatCount == 0)
                list.repeat = PrLayoutGridRepeat_None;
            continue;
        }
        double count = repetitionsOf(args);
        for (double k = 0; k < count && r->gridTracks.count < kPrLayoutGridMaxLine; ++k)
            trackItemsOf(r, args.items, 0, r->gridNames);
    }
    list.tracks = r->gridTracks.data;
    list.trackCount = r->gridTracks.count;
    list.names = r->gridNames.data;
    list.nameCount = r->gridNames.count;
    list.repeatNames = r->gridRepeatNames.data;
    list.repeatNameCount = r->gridRepeatNames.count;
    return prLayoutGridTracksIntern(r->tree, &list);
}

// Returns the areas that a computed grid-template-areas names, interned (css-grid-1/#grid-template-areas-property). Its
// strings form a template, which parsing checked (cssGridAreasFold): rows of an equal number of cells, in which each
// name's cells fill a rectangle.
PrLayoutGridAreasIndex areasOf(PrCssPresentation* r, CssValueRun run) {
    if (run.count == 0 || run.values[0].kind != PrCssValueKind_String)
        return kPrLayoutGridAreasNone;
    r->gridAreas.clear();
    uint32_t rows = 0;
    uint32_t columns = 0;
    for (uint32_t i = 0; i < run.count && rows < kPrLayoutGridMaxLine; i += run.values[i].next) {
        if (run.values[i].kind != PrCssValueKind_String)
            continue;
        uint32_t column = 0;
        cssGridAreaCells(cssValueText(run, &run.values[i]), [&](PrStringView text) {
            if (text.size != 0 && column < kPrLayoutGridMaxLine) {
                PrLayoutName name = prLayoutNameIntern(r->tree, text);
                uint32_t at = 0;
                while (at < r->gridAreas.count && r->gridAreas.data[at].name != name)
                    ++at;
                if (at == r->gridAreas.count)
                    r->gridAreas.push(PrLayoutGridArea{
                        name, uint16_t(rows), uint16_t(rows + 1), uint16_t(column),
                        uint16_t(column + 1),
                    });
                PrLayoutGridArea& area = r->gridAreas.data[at];
                area.rowEnd = uint16_t(rows + 1);
                area.columnEnd = uint16_t(column + 1 > area.columnEnd ? column + 1 : area.columnEnd);
            }
            ++column;
        });
        columns = column < kPrLayoutGridMaxLine ? column : kPrLayoutGridMaxLine;
        ++rows;
    }
    PrLayoutGridAreas areas{
        .rowCount = rows,
        .columnCount = columns,
        .areas = r->gridAreas.data,
        .areaCount = r->gridAreas.count,
    };
    return prLayoutGridAreasIntern(r->tree, &areas);
}

// Returns the value of a grid-placement property that a computed <grid-line> holds (css-grid-1/#line-placement), with
// its integer clamped to the lines that the implicit grid can hold.
PrLayoutGridLine gridLineOf(PrCssPresentation* r, CssValueRun run) {
    PrLayoutGridLine line{};
    bool spans = false;
    double integer = 0;
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        const CssValueNode& value = run.values[i];
        if (cssValueIsKeyword(&value, PrCssKeyword_Span))
            spans = true;
        else if (value.kind == PrCssValueKind_Integer)
            integer = value.number;
        else if (value.kind == PrCssValueKind_Ident)
            line.name = prLayoutNameIntern(r->tree, cssValueText(run, &value));
    }
    double most = double(kPrLayoutGridMaxLine);
    if (spans) {
        line.kind = PrLayoutGridLineKind_Span;
        line.integer = int16_t(integer >= 1 ? (integer < most ? integer : most) : 1);
    } else if (integer != 0 || line.name != kPrLayoutNameNone) {
        line.kind = PrLayoutGridLineKind_Line;
        line.integer = int16_t(integer < -most ? -most : integer > most ? most : integer);
    }
    return line;
}

// Returns the grid group that a computed style projects onto (css-grid-1).
PrLayoutGridStyle gridOf(PrCssPresentation* r, const CssComputedStyle* style) {
    PrLayoutGridStyle grid = prLayoutGridStyleDefault();
    grid.templateColumns = trackListOf(r, cssComputedValue(style, PrCssProperty_GridTemplateColumns));
    grid.templateRows = trackListOf(r, cssComputedValue(style, PrCssProperty_GridTemplateRows));
    grid.templateAreas = areasOf(r, cssComputedValue(style, PrCssProperty_GridTemplateAreas));
    // An implicit track size of auto alone is the default list.
    CssValueRun autoColumns = cssComputedValue(style, PrCssProperty_GridAutoColumns);
    CssValueRun autoRows = cssComputedValue(style, PrCssProperty_GridAutoRows);
    if (!(autoColumns.count == 1 && cssValueRunFirstKeyword(autoColumns) == PrCssKeyword_Auto))
        grid.autoColumns = trackListOf(r, autoColumns);
    if (!(autoRows.count == 1 && cssValueRunFirstKeyword(autoRows) == PrCssKeyword_Auto))
        grid.autoRows = trackListOf(r, autoRows);
    grid.columnStart = gridLineOf(r, cssComputedValue(style, PrCssProperty_GridColumnStart));
    grid.columnEnd = gridLineOf(r, cssComputedValue(style, PrCssProperty_GridColumnEnd));
    grid.rowStart = gridLineOf(r, cssComputedValue(style, PrCssProperty_GridRowStart));
    grid.rowEnd = gridLineOf(r, cssComputedValue(style, PrCssProperty_GridRowEnd));
    CssValueRun flow = cssComputedValue(style, PrCssProperty_GridAutoFlow);
    if (hasKeyword(flow, PrCssKeyword_Column))
        grid.autoFlow |= PrLayoutGridAutoFlowFlag_Column;
    if (hasKeyword(flow, PrCssKeyword_Dense))
        grid.autoFlow |= PrLayoutGridAutoFlowFlag_Dense;
    return grid;
}

// Sets the container properties of the flex group of a legacy box from its -webkit-box properties
// (compat/#css-property-mappings): it lays its items out on one line, along the axis that -webkit-box-orient names, in
// the order that -webkit-box-direction gives, packed as -webkit-box-pack says and aligned as -webkit-box-align says.
// Its flex and gap properties do not apply.
void setLegacyBox(PrLayoutFlexStyle& flex, const CssComputedStyle* style) {
    PrCssKeyword orient = cssComputedFirstKeyword(style, PrCssProperty_WebkitBoxOrient);
    bool column = orient == PrCssKeyword_Vertical || orient == PrCssKeyword_BlockAxis;
    bool reverse = cssComputedFirstKeyword(style, PrCssProperty_WebkitBoxDirection) == PrCssKeyword_Reverse;
    if (column)
        flex.direction = reverse ? PrLayoutFlexDirection_ColumnReverse : PrLayoutFlexDirection_Column;
    else
        flex.direction = reverse ? PrLayoutFlexDirection_RowReverse : PrLayoutFlexDirection_Row;
    switch (cssComputedFirstKeyword(style, PrCssProperty_WebkitBoxPack)) {
        case PrCssKeyword_End: flex.justifyContent = PrLayoutAlignment_FlexEnd; break;
        case PrCssKeyword_Center: flex.justifyContent = PrLayoutAlignment_Center; break;
        case PrCssKeyword_Justify: flex.justifyContent = PrLayoutAlignment_SpaceBetween; break;
        default: flex.justifyContent = PrLayoutAlignment_FlexStart; break;
    }
    switch (cssComputedFirstKeyword(style, PrCssProperty_WebkitBoxAlign)) {
        case PrCssKeyword_Start: flex.alignItems = PrLayoutAlignment_FlexStart; break;
        case PrCssKeyword_End: flex.alignItems = PrLayoutAlignment_FlexEnd; break;
        case PrCssKeyword_Center: flex.alignItems = PrLayoutAlignment_Center; break;
        case PrCssKeyword_Baseline: flex.alignItems = PrLayoutAlignment_Baseline; break;
        default: flex.alignItems = PrLayoutAlignment_Stretch; break;
    }
}

// Sets the item properties of the flex group of an item of a legacy box (compat/#css-property-mappings): it grows and
// shrinks by its -webkit-box-flex from its automatic basis, in the order of its -webkit-box-ordinal-group. Its flex
// properties do not apply.
void setLegacyItem(PrLayoutFlexStyle& flex, const CssComputedStyle* style) {
    float factor = factorOf(cssComputedValue(style, PrCssProperty_WebkitBoxFlex), 0);
    flex.grow = factor;
    flex.shrink = factor;
    flex.basis = prLayoutLengthAuto();
    CssValueRun group = cssComputedValue(style, PrCssProperty_WebkitBoxOrdinalGroup);
    if (group.count == 1 && group.values[0].kind == PrCssValueKind_Integer)
        flex.order = int32_t(prF64Min(group.values[0].number, double(INT32_MAX)));
}

// Returns the flex group that a computed style projects onto (css-flexbox-2, css-align-3, css-gaps-1). A legacy box and
// its items take theirs from the legacy box model instead (setLegacyBox, setLegacyItem).
PrLayoutFlexStyle flexOf(PrCssPresentation* r, const CssComputedStyle* style) {
    PrLayoutFlexStyle flex = prLayoutFlexStyleDefault();
    PrCssKeyword display = cssComputedFirstKeyword(style, PrCssProperty_Display);
    if (display == PrCssKeyword_WebkitBox || display == PrCssKeyword_WebkitInlineBox) {
        setLegacyBox(flex, style);
    } else {
        switch (cssComputedFirstKeyword(style, PrCssProperty_FlexDirection)) {
            case PrCssKeyword_RowReverse: flex.direction = PrLayoutFlexDirection_RowReverse; break;
            case PrCssKeyword_Column: flex.direction = PrLayoutFlexDirection_Column; break;
            case PrCssKeyword_ColumnReverse: flex.direction = PrLayoutFlexDirection_ColumnReverse; break;
            default: flex.direction = PrLayoutFlexDirection_Row; break;
        }
        switch (cssComputedFirstKeyword(style, PrCssProperty_FlexWrap)) {
            case PrCssKeyword_Wrap: flex.wrap = PrLayoutFlexWrap_Wrap; break;
            case PrCssKeyword_WrapReverse: flex.wrap = PrLayoutFlexWrap_WrapReverse; break;
            default: flex.wrap = PrLayoutFlexWrap_NoWrap; break;
        }
        // A gap is normal or a length. A gap of normal is zero in a flex container (css-gaps-1/#valdef-row-gap-normal).
        flex.rowGap = fixedLengthOf(r, cssComputedValue(style, PrCssProperty_RowGap), prLayoutLengthNormal());
        flex.columnGap = fixedLengthOf(r, cssComputedValue(style, PrCssProperty_ColumnGap), prLayoutLengthNormal());
        flex.justifyContent =
            alignmentOf(cssComputedValue(style, PrCssProperty_JustifyContent), PrLayoutAlignment_Normal);
        flex.alignItems = alignmentOf(cssComputedValue(style, PrCssProperty_AlignItems), PrLayoutAlignment_Normal);
        flex.alignContent = alignmentOf(cssComputedValue(style, PrCssProperty_AlignContent), PrLayoutAlignment_Normal);
    }
    if ((style->flags & CssStyleFlag_LegacyItem) != 0) {
        setLegacyItem(flex, style);
    } else {
        flex.grow = factorOf(cssComputedValue(style, PrCssProperty_FlexGrow), 0);
        flex.shrink = factorOf(cssComputedValue(style, PrCssProperty_FlexShrink), 1);
        // Flex layout sizes a basis of content, or any size that a width takes.
        CssValueRun basis = cssComputedValue(style, PrCssProperty_FlexBasis);
        bool content = cssValueRunFirstKeyword(basis) == PrCssKeyword_Content;
        flex.basis = content ? prLayoutLengthContent() : lengthOf(r, basis, prLayoutLengthAuto());
        CssValueRun order = cssComputedValue(style, PrCssProperty_Order);
        if (order.count == 1 && order.values[0].kind == PrCssValueKind_Integer)
            flex.order = int32_t(order.values[0].number);
    }
    flex.alignSelf = alignmentOf(cssComputedValue(style, PrCssProperty_AlignSelf), PrLayoutAlignment_Auto);
    flex.justifyItems = alignmentOf(cssComputedValue(style, PrCssProperty_JustifyItems), PrLayoutAlignment_Normal);
    flex.justifySelf = alignmentOf(cssComputedValue(style, PrCssProperty_JustifySelf), PrLayoutAlignment_Auto);
    return flex;
}

// Returns the number of lines that orphans or widows keeps (css-break-4/#widows-orphans), from 1 to 255.
uint8_t linesOf(CssValueRun run) {
    if (run.count != 1 || run.values[0].kind != PrCssValueKind_Integer)
        return 2;
    return uint8_t(prF64Min(prF64Max(run.values[0].number, 1), 255));
}

// Returns where words hyphenate for a computed hyphens (css-text-4/#hyphens-property).
PrTextHyphens hyphensOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_None: return PrTextHyphens_None;
        case PrCssKeyword_Auto: return PrTextHyphens_Auto;
        default: return PrTextHyphens_Manual;
    }
}

// Returns the limits of a computed hyphenate-limit-chars (css-text-4/#propdef-hyphenate-limit-chars): the fewest
// characters of a word, and before and after a hyphen, each auto or an integer. A missing second value is auto, and a
// missing third is the second. Auto is zero. A count is at least one, which zero is the same as, since a word breaks
// only between characters, and a count over 255 is 255.
PrTextHyphenLimits hyphenLimitsOf(CssValueRun run) {
    uint8_t limits[3] = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < run.count && count < 3; i += run.values[i].next, ++count) {
        const CssValueNode& value = run.values[i];
        if (value.kind == PrCssValueKind_Integer)
            limits[count] = uint8_t(prF64Min(prF64Max(value.number, 1), 255));
    }
    if (count == 2)
        limits[2] = limits[1];
    return PrTextHyphenLimits{.word = limits[0], .before = limits[1], .after = limits[2]};
}

// Returns the most lines in a row that a computed hyphenate-limit-lines lets end in a hyphen
// (css-text-4/#hyphenate-line-limits): 255 for no-limit, and for a count over 255.
uint8_t hyphenateLinesOf(CssValueRun run) {
    if (run.count != 1 || run.values[0].kind != PrCssValueKind_Integer)
        return 255;
    return uint8_t(prF64Min(prF64Max(run.values[0].number, 0), 255));
}

// Returns which lines a computed hyphenate-limit-last keeps from ending in a hyphen
// (css-text-4/#propdef-hyphenate-limit-last).
PrLayoutHyphenateLast hyphenateLastOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Always: return PrLayoutHyphenateLast_Always;
        case PrCssKeyword_Column: return PrLayoutHyphenateLast_Column;
        case PrCssKeyword_Page: return PrLayoutHyphenateLast_Page;
        case PrCssKeyword_Spread: return PrLayoutHyphenateLast_Spread;
        default: return PrLayoutHyphenateLast_None;
    }
}

// Returns the string of a computed hyphenate-character (css-text-4/#hyphenate-character), interned, or
// kPrLayoutStringNone for auto.
PrLayoutString hyphenateCharacterOf(PrCssPresentation* r, CssValueRun run) {
    if (run.count != 1 || run.values[0].kind != PrCssValueKind_String)
        return kPrLayoutStringNone;
    return prLayoutStringIntern(r->tree, cssValueText(run, run.values));
}

// Sets the box's continue and max-lines from the computed style (css-overflow-4/#continue, css-overflow-4/#max-lines).
// -webkit-legacy collapses only the lines of a legacy box (CssStyleFlag_LegacyClamp), and is normal on any other. A
// max-lines past the most that the box holds is that most.
void setContinue(PrLayoutBoxStyle& box, const CssComputedStyle* style) {
    PrLayoutContinue legacy = PrLayoutContinue_Normal;
    if ((style->flags & CssStyleFlag_LegacyClamp) != 0)
        legacy = PrLayoutContinue_Collapse;
    switch (cssComputedFirstKeyword(style, PrCssProperty_Continue)) {
        case PrCssKeyword_Collapse: box.continueMode = PrLayoutContinue_Collapse; break;
        case PrCssKeyword_Discard: box.continueMode = PrLayoutContinue_Discard; break;
        case PrCssKeyword_WebkitLegacy: box.continueMode = legacy; break;
        default: box.continueMode = PrLayoutContinue_Normal; break;
    }
    if (box.continueMode == PrLayoutContinue_Normal)
        return;
    CssValueRun lines = cssComputedValue(style, PrCssProperty_MaxLines);
    for (uint32_t i = 0; i < lines.count; i += lines.values[i].next) {
        const CssValueNode& value = lines.values[i];
        if (value.kind == PrCssValueKind_Keyword)
            box.maxLinesAuto = 1;
        else if (cssValueIsNumeric(value.kind) && value.number >= 1)
            box.maxLines = value.number < 65535 ? uint16_t(value.number) : uint16_t(65535);
    }
}

// Returns the block overflow ellipsis of a computed block-ellipsis (css-overflow-4/#block-ellipsis), interned: U+2026
// for ellipsis, or the string, or kPrLayoutStringNone for no-ellipsis.
PrLayoutString blockEllipsisOf(PrCssPresentation* r, CssValueRun run) {
    if (run.count != 1)
        return kPrLayoutStringNone;
    if (cssValueIsKeyword(run.values, PrCssKeyword_Ellipsis))
        return prLayoutStringIntern(r->tree, "\u2026");
    if (run.values[0].kind != PrCssValueKind_String)
        return kPrLayoutStringNone;
    return prLayoutStringIntern(r->tree, cssValueText(run, run.values));
}

// Returns the break that a break-before or break-after value asks for (css-break-4/#break-between). A legacy
// page-break-before or page-break-after value, `legacy`, applies if the value is auto: `always` is a page break, and
// the other values are their own (css-break-4/#page-break-properties).
PrLayoutBreak breakOf(CssValueRun run, CssValueRun legacy) {
    PrCssKeyword keyword = cssValueRunFirstKeyword(run);
    if (keyword == PrCssKeyword_Auto || run.count == 0) {
        keyword = cssValueRunFirstKeyword(legacy);
        if (keyword == PrCssKeyword_Always)
            keyword = PrCssKeyword_Page;
    }
    switch (keyword) {
        case PrCssKeyword_Avoid: return PrLayoutBreak_Avoid;
        case PrCssKeyword_AvoidPage: return PrLayoutBreak_AvoidPage;
        case PrCssKeyword_AvoidColumn: return PrLayoutBreak_AvoidColumn;
        case PrCssKeyword_AvoidRegion: return PrLayoutBreak_AvoidRegion;
        case PrCssKeyword_Always: return PrLayoutBreak_Always;
        case PrCssKeyword_All: return PrLayoutBreak_All;
        case PrCssKeyword_Page: return PrLayoutBreak_Page;
        case PrCssKeyword_Left: return PrLayoutBreak_Left;
        case PrCssKeyword_Right: return PrLayoutBreak_Right;
        case PrCssKeyword_Recto: return PrLayoutBreak_Recto;
        case PrCssKeyword_Verso: return PrLayoutBreak_Verso;
        case PrCssKeyword_Column: return PrLayoutBreak_Column;
        case PrCssKeyword_Region: return PrLayoutBreak_Region;
        default: return PrLayoutBreak_Auto;
    }
}

// Returns the fragmentation values of `style`: its breaks, its columns and its page.
PrLayoutFragmentationStyle fragmentationOf(PrCssPresentation* r, const CssComputedStyle* style) {
    PrLayoutFragmentationStyle fragmentation = prLayoutFragmentationStyleDefault();
    fragmentation.breakBefore = breakOf(cssComputedValue(style, PrCssProperty_BreakBefore),
        cssComputedValue(style, PrCssProperty_PageBreakBefore));
    fragmentation.breakAfter = breakOf(cssComputedValue(style, PrCssProperty_BreakAfter),
        cssComputedValue(style, PrCssProperty_PageBreakAfter));
    PrCssKeyword inside = cssComputedFirstKeyword(style, PrCssProperty_BreakInside);
    if (inside == PrCssKeyword_Auto)
        inside = cssComputedFirstKeyword(style, PrCssProperty_PageBreakInside);
    switch (inside) {
        case PrCssKeyword_Avoid: fragmentation.breakInside = PrLayoutBreakInside_Avoid; break;
        case PrCssKeyword_AvoidPage: fragmentation.breakInside = PrLayoutBreakInside_AvoidPage; break;
        case PrCssKeyword_AvoidColumn: fragmentation.breakInside = PrLayoutBreakInside_AvoidColumn; break;
        case PrCssKeyword_AvoidRegion: fragmentation.breakInside = PrLayoutBreakInside_AvoidRegion; break;
        default: break;
    }
    bool clone = cssComputedFirstKeyword(style, PrCssProperty_BoxDecorationBreak) == PrCssKeyword_Clone;
    fragmentation.boxDecorationBreak = clone ? PrLayoutBoxDecorationBreak_Clone : PrLayoutBoxDecorationBreak_Slice;
    CssValueRun count = cssComputedValue(style, PrCssProperty_ColumnCount);
    if (count.count == 1 && count.values[0].kind == PrCssValueKind_Integer)
        fragmentation.columnCount = uint16_t(prF64Min(prF64Max(count.values[0].number, 1), kPrLayoutMaxColumns));
    // Layout takes a column width of auto or a length. The content-based widths are auto (css-multicol-2/#cw).
    fragmentation.columnWidth =
        fixedLengthOf(r, cssComputedValue(style, PrCssProperty_ColumnWidth), prLayoutLengthAuto());
    switch (cssComputedFirstKeyword(style, PrCssProperty_ColumnFill)) {
        case PrCssKeyword_Auto: fragmentation.columnFill = PrLayoutColumnFill_Auto; break;
        case PrCssKeyword_BalanceAll: fragmentation.columnFill = PrLayoutColumnFill_BalanceAll; break;
        default: break;
    }
    if (cssComputedFirstKeyword(style, PrCssProperty_ColumnSpan) == PrCssKeyword_All)
        fragmentation.columnSpan = PrLayoutColumnSpan_All;
    CssValueRun page = cssComputedValue(style, PrCssProperty_Page);
    if (page.count == 1 && page.values[0].kind != PrCssValueKind_Keyword)
        fragmentation.page = prLayoutNameIntern(r->tree, cssValueText(page, &page.values[0]));
    return fragmentation;
}

PrLayoutOverflow overflowOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Hidden:
            return PrLayoutOverflow_Hidden;
        case PrCssKeyword_Clip:
            return PrLayoutOverflow_Clip;
        case PrCssKeyword_Scroll:
            return PrLayoutOverflow_Scroll;
        case PrCssKeyword_Auto:
            return PrLayoutOverflow_Auto;
        default:
            return PrLayoutOverflow_Visible;
    }
}

// Returns what a block container shows at the end side of a line that overflows. text-overflow has one or two values,
// and the last value applies to the end side.
PrLayoutTextOverflow textOverflowOf(CssValueRun run) {
    uint32_t last = run.count;
    for (uint32_t at = 0; at < run.count; at += run.values[at].next)
        last = at;
    if (last == run.count || run.values[last].kind != PrCssValueKind_Keyword)
        return PrLayoutTextOverflow_Clip;
    if (cssValueKeyword(&run.values[last]) == PrCssKeyword_Ellipsis)
        return PrLayoutTextOverflow_Ellipsis;
    return PrLayoutTextOverflow_Clip;
}

PrLayoutOverscroll overscrollOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Contain:
            return PrLayoutOverscroll_Contain;
        case PrCssKeyword_None:
            return PrLayoutOverscroll_None;
        case PrCssKeyword_Chain:
            return PrLayoutOverscroll_Chain;
        default:
            return PrLayoutOverscroll_Auto;
    }
}

PrLayoutPosition positionOf(CssValueRun run) {
    // running() takes the element out of flow, to be copied into page-margin boxes (css-gcpm-3/#running-elements).
    if (run.count != 0 && cssValueIsFunction(run.values, PrCssKeyword_Running))
        return PrLayoutPosition_Running;
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Relative: return PrLayoutPosition_Relative;
        case PrCssKeyword_Absolute: return PrLayoutPosition_Absolute;
        case PrCssKeyword_Fixed: return PrLayoutPosition_Fixed;
        case PrCssKeyword_Sticky: return PrLayoutPosition_Sticky;
        default: return PrLayoutPosition_Static;
    }
}

PrLayoutFloat floatOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Left: return PrLayoutFloat_Left;
        case PrCssKeyword_Right: return PrLayoutFloat_Right;
        case PrCssKeyword_InlineStart: return PrLayoutFloat_InlineStart;
        case PrCssKeyword_InlineEnd: return PrLayoutFloat_InlineEnd;
        default: return PrLayoutFloat_None;
    }
}

PrLayoutClear clearOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Left: return PrLayoutClear_Left;
        case PrCssKeyword_Right: return PrLayoutClear_Right;
        case PrCssKeyword_Both: return PrLayoutClear_Both;
        case PrCssKeyword_InlineStart: return PrLayoutClear_InlineStart;
        case PrCssKeyword_InlineEnd: return PrLayoutClear_InlineEnd;
        default: return PrLayoutClear_None;
    }
}

// Returns the drawn style of a border-style value. Groove, ridge, inset and outset give the illusion of depth with
// colors derived from the border's color, which the specifications leave to the implementation
// (css-backgrounds-3/#border-style, CSS2/#border-style-properties). The drawn styles derive them for every color when
// they are drawn, so that their bands differ visibly even for black and white.
PrDrawBorderStyle borderStyleOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Solid: return PrDrawBorderStyle_Solid;
        case PrCssKeyword_Double: return PrDrawBorderStyle_Double;
        case PrCssKeyword_Dotted: return PrDrawBorderStyle_Dotted;
        case PrCssKeyword_Dashed: return PrDrawBorderStyle_Dashed;
        case PrCssKeyword_Groove: return PrDrawBorderStyle_Groove;
        case PrCssKeyword_Ridge: return PrDrawBorderStyle_Ridge;
        case PrCssKeyword_Inset: return PrDrawBorderStyle_Inset;
        case PrCssKeyword_Outset: return PrDrawBorderStyle_Outset;
        case PrCssKeyword_Hidden: return PrDrawBorderStyle_Hidden;
        default: return PrDrawBorderStyle_None;
    }
}

// The margin and padding properties of each side, by PrRectSide.
constexpr PrCssProperty kMargins[] = {
    PrCssProperty_MarginTop, PrCssProperty_MarginRight, PrCssProperty_MarginBottom,
    PrCssProperty_MarginLeft,
};
constexpr PrCssProperty kPaddings[] = {
    PrCssProperty_PaddingTop, PrCssProperty_PaddingRight,
    PrCssProperty_PaddingBottom, PrCssProperty_PaddingLeft,
};

// The border properties of each side, by PrRectSide.
constexpr PrCssProperty kBorderWidths[] = {
    PrCssProperty_BorderTopWidth, PrCssProperty_BorderRightWidth,
    PrCssProperty_BorderBottomWidth, PrCssProperty_BorderLeftWidth,
};
constexpr PrCssProperty kBorderStyles[] = {
    PrCssProperty_BorderTopStyle, PrCssProperty_BorderRightStyle,
    PrCssProperty_BorderBottomStyle, PrCssProperty_BorderLeftStyle,
};

// Returns true if the border at `side` has a style. Without one, its used width is 0 (css-backgrounds-3/#border-width).
bool borderStyled(const CssComputedStyle* style, uint32_t side) {
    PrCssKeyword border = cssComputedFirstKeyword(style, kBorderStyles[side]);
    return border != PrCssKeyword_None && border != PrCssKeyword_Hidden;
}

// Returns a computed baseline-shift: a keyword, or a raise projected in the same way as a length.
PrLayoutBaselineShift baselineShiftOf(PrCssPresentation* r, CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Sub: return prLayoutBaselineShiftKeyword(PrLayoutKeyword_Sub);
        case PrCssKeyword_Super: return prLayoutBaselineShiftKeyword(PrLayoutKeyword_Super);
        case PrCssKeyword_Top: return prLayoutBaselineShiftKeyword(PrLayoutKeyword_Top);
        case PrCssKeyword_Center: return prLayoutBaselineShiftKeyword(PrLayoutKeyword_Center);
        case PrCssKeyword_Bottom: return prLayoutBaselineShiftKeyword(PrLayoutKeyword_Bottom);
        default: break;
    }
    return prLayoutBaselineShiftLength(fixedLengthOf(r, run, prLayoutLengthPx(0)));
}

PrLayoutAlignmentBaseline alignmentBaselineOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_TextBottom: return PrLayoutAlignmentBaseline_TextBottom;
        case PrCssKeyword_Alphabetic: return PrLayoutAlignmentBaseline_Alphabetic;
        case PrCssKeyword_Ideographic: return PrLayoutAlignmentBaseline_Ideographic;
        case PrCssKeyword_Middle: return PrLayoutAlignmentBaseline_Middle;
        case PrCssKeyword_Central: return PrLayoutAlignmentBaseline_Central;
        case PrCssKeyword_Mathematical: return PrLayoutAlignmentBaseline_Mathematical;
        case PrCssKeyword_TextTop: return PrLayoutAlignmentBaseline_TextTop;
        case PrCssKeyword_Hanging: return PrLayoutAlignmentBaseline_Hanging;
        default: return PrLayoutAlignmentBaseline_Baseline;
    }
}

PrLayoutDominantBaseline dominantBaselineOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_TextBottom: return PrLayoutDominantBaseline_TextBottom;
        case PrCssKeyword_Alphabetic: return PrLayoutDominantBaseline_Alphabetic;
        case PrCssKeyword_Ideographic: return PrLayoutDominantBaseline_Ideographic;
        case PrCssKeyword_Middle: return PrLayoutDominantBaseline_Middle;
        case PrCssKeyword_Central: return PrLayoutDominantBaseline_Central;
        case PrCssKeyword_Mathematical: return PrLayoutDominantBaseline_Mathematical;
        case PrCssKeyword_TextTop: return PrLayoutDominantBaseline_TextTop;
        case PrCssKeyword_Hanging: return PrLayoutDominantBaseline_Hanging;
        default: return PrLayoutDominantBaseline_Auto;
    }
}

PrLayoutWritingMode writingModeOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_VerticalRl: return PrLayoutWritingMode_VerticalRl;
        case PrCssKeyword_VerticalLr: return PrLayoutWritingMode_VerticalLr;
        case PrCssKeyword_SidewaysRl: return PrLayoutWritingMode_SidewaysRl;
        case PrCssKeyword_SidewaysLr: return PrLayoutWritingMode_SidewaysLr;
        default: return PrLayoutWritingMode_HorizontalTb;
    }
}

PrLayoutTextOrientation textOrientationOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Upright: return PrLayoutTextOrientation_Upright;
        case PrCssKeyword_Sideways: return PrLayoutTextOrientation_Sideways;
        default: return PrLayoutTextOrientation_Mixed;
    }
}

PrTextBidi unicodeBidiOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Embed: return PrTextBidi_Embed;
        case PrCssKeyword_Isolate: return PrTextBidi_Isolate;
        case PrCssKeyword_BidiOverride: return PrTextBidi_BidiOverride;
        case PrCssKeyword_IsolateOverride: return PrTextBidi_IsolateOverride;
        case PrCssKeyword_Plaintext: return PrTextBidi_Plaintext;
        default: return PrTextBidi_Normal;
    }
}

PrLayoutBaselineSource baselineSourceOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_First: return PrLayoutBaselineSource_First;
        case PrCssKeyword_Last: return PrLayoutBaselineSource_Last;
        default: return PrLayoutBaselineSource_Auto;
    }
}

// Returns a component of a transform origin: a length, a percentage, or a keyword of the axis.
PrLayoutLength originOf(PrCssPresentation* r, CssValueRun run, uint32_t index) {
    const CssValueNode* value = &run.values[index];
    if (value->kind == PrCssValueKind_Keyword) {
        switch (cssValueKeyword(value)) {
            case PrCssKeyword_Left:
            case PrCssKeyword_Top:
                return prLayoutLengthPercent(0);
            case PrCssKeyword_Right:
            case PrCssKeyword_Bottom:
                return prLayoutLengthPercent(100);
            default:
                return prLayoutLengthPercent(50);
        }
    }
    // A length that layout cannot hold is the initial value, the center (css-transforms-1/#transform-origin-property).
    return fixedLengthOf(r, cssValueSubtree(run, index), prLayoutLengthPercent(50));
}

// Returns the length of a <position> component on one axis: an edge keyword, with the offset at `offset` from that edge
// if `offset` is not kArrayMissing, or a length or percentage measured from the start edge. A component that layout
// cannot hold is `fallback`.
PrLayoutLength positionComponentOf(PrCssPresentation* r, CssValueRun run, uint32_t index, uint32_t offset,
        PrLayoutLength fallback) {
    const CssValueNode* value = &run.values[index];
    if (value->kind != PrCssValueKind_Keyword)
        return fixedLengthOf(r, cssValueSubtree(run, index), fallback);
    PrCssKeyword keyword = cssValueKeyword(value);
    bool far = keyword == PrCssKeyword_Right || keyword == PrCssKeyword_Bottom;
    if (keyword == PrCssKeyword_Center)
        return prLayoutLengthPercent(50);
    if (offset == kArrayMissing)
        return prLayoutLengthPercent(far ? 100 : 0);
    if (!far)
        return fixedLengthOf(r, cssValueSubtree(run, offset), fallback);
    // An offset from the far edge is 100% minus the offset.
    const CssValueNode* by = &run.values[offset];
    if (by->kind == PrCssValueKind_Percentage)
        return prLayoutLengthPercent(float(100 - by->number));
    r->calc.clear();
    r->calc.push(prLayoutCalcOperation(PrLayoutCalcOp_Sum, 2));
    r->calc.push(prLayoutCalcLeaf(PrLayoutCalcLeaf_Percent, 100));
    r->calc.push(prLayoutCalcOperation(PrLayoutCalcOp_Negate, 1));
    if (!calcNodes(run, offset, r->calc))
        return fallback;
    return prLayoutLengthIntern(r->tree, r->calc.data, r->calc.count);
}

// Sets `*x` and `*y` to the components of a computed <position>. A component that layout cannot hold is `fallback`, the
// property's initial value.
void positionOf(PrCssPresentation* r, CssValueRun run, PrLayoutLength fallback, PrLayoutLength* x, PrLayoutLength* y) {
    *x = prLayoutLengthPercent(50);
    *y = prLayoutLengthPercent(50);
    cssPositionAxes(run, [&](bool vertical, uint32_t index, uint32_t offset) {
        *(vertical ? y : x) = positionComponentOf(r, run, index, offset, fallback);
    });
}

// Writes the pixels of a computed <position> from the top left of a box of `extent` to `out`.
void positionPx(CssValueRun run, PrVec2 extent, double out[2]) {
    out[0] = double(extent.x) / 2;
    out[1] = double(extent.y) / 2;
    cssPositionAxes(run, [&](bool vertical, uint32_t index, uint32_t offset) {
        double size = double(vertical ? extent.y : extent.x);
        auto lengthAt = [&](uint32_t at) {
            const CssValueNode* value = &run.values[at];
            if (value->kind == PrCssValueKind_Percentage)
                return size * value->number / 100;
            double px = 0;
            cssResolveLength(run, at, size, &px);
            return px;
        };
        const CssValueNode* value = &run.values[index];
        double px = 0;
        if (value->kind != PrCssValueKind_Keyword) {
            px = lengthAt(index);
        } else {
            PrCssKeyword keyword = cssValueKeyword(value);
            bool far = keyword == PrCssKeyword_Right || keyword == PrCssKeyword_Bottom;
            double by = offset != kArrayMissing ? lengthAt(offset) : 0;
            px = keyword == PrCssKeyword_Center ? size / 2 : far ? size - by : by;
        }
        out[vertical ? 1 : 0] = px;
    });
}

// Returns the reference box of a computed transform-box (css-transforms-1/#transform-box).
PrLayoutTransformBox transformBoxOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_ContentBox: return PrLayoutTransformBox_ContentBox;
        case PrCssKeyword_BorderBox: return PrLayoutTransformBox_BorderBox;
        case PrCssKeyword_FillBox: return PrLayoutTransformBox_FillBox;
        case PrCssKeyword_StrokeBox: return PrLayoutTransformBox_StrokeBox;
        default: return PrLayoutTransformBox_ViewBox;
    }
}

// Returns the item of a computed background list property that applies to the bottom layer. The background color paints
// under that layer (css-backgrounds-3/#background-color). There is a layer for each item of background-image, and the
// items of the other properties repeat as needed (css-backgrounds-3/#layering).
CssValueRun bottomLayerItem(const CssComputedStyle* style, PrCssProperty property) {
    CssListItems layers = cssListItems(cssComputedValue(style, PrCssProperty_BackgroundImage));
    CssValueRun run = cssComputedValue(style, property);
    CssListItems items = cssListItems(run);
    if (items.count == 0)
        return run;
    uint32_t bottom = layers.count != 0 ? layers.count - 1 : 0;
    return cssListItem(run, items, bottom % items.count);
}

// Returns the painting area that a background-clip item clips its layer to.
PrLayoutBackgroundClip clipOf(CssValueRun clip) {
    if (hasKeyword(clip, PrCssKeyword_Text))
        return PrLayoutBackgroundClip_Text;
    if (hasKeyword(clip, PrCssKeyword_ContentBox))
        return PrLayoutBackgroundClip_ContentBox;
    if (hasKeyword(clip, PrCssKeyword_PaddingBox))
        return PrLayoutBackgroundClip_PaddingBox;
    return PrLayoutBackgroundClip_BorderBox;
}

// Returns the painting area of the background color, which is the bottom layer's clip.
PrLayoutBackgroundClip backgroundClipOf(const CssComputedStyle* style) {
    return clipOf(bottomLayerItem(style, PrCssProperty_BackgroundClip));
}

// Returns what the background color is attached to: the bottom layer's attachment.
PrLayoutBackgroundAttachment backgroundAttachmentOf(const CssComputedStyle* style) {
    CssValueRun attachment = bottomLayerItem(style, PrCssProperty_BackgroundAttachment);
    if (hasKeyword(attachment, PrCssKeyword_Local))
        return PrLayoutBackgroundAttachment_Local;
    if (hasKeyword(attachment, PrCssKeyword_Fixed))
        return PrLayoutBackgroundAttachment_Fixed;
    return PrLayoutBackgroundAttachment_Scroll;
}

// Returns how a computed object-fit fits a replaced box's content (css-images-4/#the-object-fit). scale-down combined
// with contain or cover behaves the same as scale-down alone.
PrLayoutObjectFit objectFitOf(CssValueRun run) {
    if (hasKeyword(run, PrCssKeyword_ScaleDown))
        return PrLayoutObjectFit_ScaleDown;
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Contain: return PrLayoutObjectFit_Contain;
        case PrCssKeyword_Cover: return PrLayoutObjectFit_Cover;
        case PrCssKeyword_None: return PrLayoutObjectFit_None;
        default: return PrLayoutObjectFit_Fill;
    }
}

// Sets the slope that a font-style value asks for: normal, italic, or oblique by its angle, which is 14deg if it gives
// none (css-fonts-4/#font-style-prop).
void setSlope(PrFontStyle& style, CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Italic:
            style.slope = PrFontSlope_Italic;
            break;
        case PrCssKeyword_Oblique: {
            double degrees = double(kPrFontSetObliqueAngle);
            if (run.count > 1)
                cssMathTo(run, run.values[0].next, PrCssUnit_Deg, &degrees);
            style.slope = PrFontSlope_Oblique;
            style.obliqueAngle = float(degrees);
            break;
        }
        default:
            style.slope = PrFontSlope_Normal;
            break;
    }
}

// Appends `size` bytes at `bytes` to a text font's key.
void appendKey(RawArray<char>& key, const void* bytes, size_t size) {
    key.append(static_cast<const char*>(bytes), uint32_t(size));
}

// Returns the text font of `fonts`, in the font set `set`, that a computed style sets its text in, at `size` px, with
// the palette that its font-palette chooses among `palettes`, or each font's first palette if they are null. `fonts`
// makes one text font for each family list, style, size, locale and palette.
PrTextFont* textFontIn(PrFontSet* set, CssPresentationTextFonts& fonts, const CssComputedStyle* style, double size,
        const CssFontPalettes* PR_NULLABLE palettes) {
    cssFontFamilies(cssComputedValue(style, PrCssProperty_FontFamily), &fonts.families, &fonts.familyViews);
    PrFontStyle font = prFontStyleDefault();
    font.weight = float(cssStyleFontWeight(style));
    font.width = float(cssStyleFontWidth(style));
    setSlope(font, cssComputedValue(style, PrCssProperty_FontStyle));
    if (!cssStyleOpticalSizing(style))
        font.flags = PrFontStyleFlags(font.flags & ~PrFontStyleFlag_OpticalSizing);
    // The size is in whole layout units, which is how layout measures every length.
    font.size = prLayoutUnitToPx(prLayoutUnitFromPxDouble(size));
    RawArray<char>& key = fonts.key;
    key.clear();
    for (uint32_t i = 0; i < fonts.familyViews.count; ++i) {
        const PrFontFamily& family = fonts.familyViews.data[i];
        uint32_t length = uint32_t(family.name.size);
        appendKey(key, &family.generic, sizeof(family.generic));
        appendKey(key, &length, sizeof(length));
        appendKey(key, family.name.data, family.name.size);
    }
    float values[] = {font.weight, font.width, font.obliqueAngle, font.size};
    appendKey(key, values, sizeof(values));
    appendKey(key, &font.slope, sizeof(font.slope));
    appendKey(key, &font.flags, sizeof(font.flags));
    appendKey(key, &style->locale, sizeof(style->locale));
    fonts.variations.clear();
    cssFontVariations(style, &fonts.variations);
    appendKey(key, fonts.variations.data, fonts.variations.count * sizeof(PrFontVariation));
    const PrTextPaletteDesc* palette = nullptr;
    if (palettes != nullptr)
        palette = cssPaletteChoose(*palettes, cssComputedValue(style, PrCssProperty_FontPalette), &fonts.palette);
    if (palette != nullptr) {
        appendKey(key, palette->nodes, sizeof(PrTextPaletteNode) * palette->nodeCount);
        for (uint32_t i = 0; i < palette->valueCount; ++i) {
            const PrTextPaletteValues& v = palette->values[i];
            uint32_t length = uint32_t(v.family.size);
            appendKey(key, &length, sizeof(length));
            appendKey(key, v.family.data, v.family.size);
            appendKey(key, &v.base, sizeof(v.base));
            appendKey(key, &v.index, sizeof(v.index));
            appendKey(key, &v.colorCount, sizeof(v.colorCount));
            if (v.colorCount != 0)
                appendKey(key, v.colors, sizeof(PrFontPaletteColor) * v.colorCount);
        }
    }
    uint32_t hash = uint32_t(prHashBytes(key.data, key.count, 0x7e3a91c5b2d4f608ull));
    uint32_t found = fonts.index.find(hash, [&](uint32_t at) {
        const CssPresentationTextFont& entry = fonts.fonts.data[at];
        return entry.keyLength == key.count && prMemEquals(fonts.keys.data + entry.keyStart, key.data, key.count);
    });
    if (found != kHashMissing)
        return fonts.fonts.data[found].font;
    PrTextFontDesc desc{
        .set = set,
        .families = fonts.familyViews.data,
        .familyCount = fonts.familyViews.count,
        .style = font,
        .locale = style->locale,
        .variations = fonts.variations.data,
        .variationCount = fonts.variations.count,
        .palette = palette,
    };
    CssPresentationTextFont entry{fonts.keys.count, key.count, prTextFontCreate(&desc)};
    fonts.keys.append(key.span());
    fonts.index.insert(hash, fonts.fonts.count);
    fonts.fonts.push(entry);
    return entry.font;
}

// Releases the text fonts and frees the memory.
void textFontsReset(CssPresentationTextFonts& fonts) {
    for (uint32_t i = 0; i < fonts.fonts.count; ++i)
        prTextFontRelease(fonts.fonts.data[i].font);
    fonts.fonts.reset();
    fonts.keys.reset();
    fonts.index.reset();
    fonts.key.reset();
    prTextBufferReset(&fonts.families);
    fonts.familyViews.reset();
    fonts.variations.reset();
    cssPaletteChoiceReset(&fonts.palette);
}

bool measureFont(void* PR_NULLABLE data, const CssComputedStyle* style, CssFontMetric metric, bool upright, double* ems);

// Returns the used font size of a computed style (css-fonts-5/#font-size-adjust-prop). A font-size-adjust number scales
// the computed size so that the font's metric, the x-height unless the value names another, is that number of ems. The
// metric is measured in the first available font. A font that cannot measure it, and from-font, keep the computed size,
// as does none.
double usedFontSize(PrCssPresentation* r, const CssComputedStyle* style) {
    double size = cssStyleFontSize(style);
    CssValueRun adjust = cssComputedValue(style, PrCssProperty_FontSizeAdjust);
    CssFontMetric metric = CssFontMetric_Ex;
    bool upright = false;
    double number = -1;
    for (uint32_t i = 0; i < adjust.count; i += adjust.values[i].next) {
        const CssValueNode& value = adjust.values[i];
        if (value.kind == PrCssValueKind_Number || value.kind == PrCssValueKind_Integer) {
            number = value.number;
            continue;
        }
        switch (value.kind == PrCssValueKind_Keyword ? cssValueKeyword(&value) : PrCssKeyword_Count) {
            case PrCssKeyword_CapHeight: metric = CssFontMetric_Cap; break;
            case PrCssKeyword_ChWidth: metric = CssFontMetric_Ch; break;
            case PrCssKeyword_IcWidth: metric = CssFontMetric_Ic; break;
            case PrCssKeyword_IcHeight:
                metric = CssFontMetric_Ic;
                upright = true;
                break;
            default: break;
        }
    }
    if (number < 0)
        return size;
    if (number == 0)
        return 0;
    double ems = 0;
    if (!measureFont(r, style, metric, upright, &ems) || !(ems > 0))
        return size;
    return size * number / ems;
}

// Returns the text font, in the document's fonts, that a computed style sets its text in at its used font size, so that
// equal fonts are one text font and project to one font group.
PrTextFont* textFontOf(PrCssPresentation* r, const CssComputedStyle* style) {
    return textFontIn(r->fonts, r->textFonts, style, usedFontSize(r, style), &r->rules.palettes);
}

// Measures a metric of the font that `style` sets, for the cascade (CssFontMeasure), in the presentation's measuring
// text fonts, brought up to date with the document's fonts. The x-height and cap height are those of the first
// available face, and a face with no cap height measures its ascent (css-values-4/#cap). An advance is that of the
// glyph in the face that sets the character. The scale factors of scripts are those of the first available face's MATH
// table.
bool measureFont(void* PR_NULLABLE data, const CssComputedStyle* style, CssFontMetric metric, bool upright, double* ems) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(data);
    prMutexLock(&r->measuring);
    r->readsMetrics = true;
    PrTextFont* font = textFontIn(r->fonts, r->measured, style, cssStyleFontSize(style), nullptr);
    prTextFontUpdate(font);
    bool found = false;
    if (metric == CssFontMetric_ScriptPercentScaleDown || metric == CssFontMetric_ScriptScriptPercentScaleDown) {
        // The scale factors of font-size: math are the MATH table's, which a font without one does not give
        // (mathml-core/#the-math-script-level-property).
        uint32_t first = prTextFontFirst(font);
        const PrFont* face = first != kPrTextMatchNone ? prTextFontMatchedFont(font, first) : nullptr;
        if (face != nullptr && prFontHasMath(face)) {
            const PrFontMathConstants* constants = prFontMathConstants(face);
            *ems = double(constants->scriptScriptPercentScaleDown);
            if (metric == CssFontMetric_ScriptPercentScaleDown)
                *ems = double(constants->scriptPercentScaleDown);
            found = true;
        }
    } else if (metric == CssFontMetric_Ex || metric == CssFontMetric_Cap) {
        uint32_t first = prTextFontFirst(font);
        if (first != kPrTextMatchNone) {
            PrFontMetrics metrics = prFontMetrics(prTextFontMatchedFont(font, first));
            bool cap = (metrics.fromFont & PrFontMetricFlag_CapHeight) != 0;
            *ems = double(metric == CssFontMetric_Ex ? metrics.xHeight : cap ? metrics.capHeight : metrics.ascent);
            found = true;
        }
    } else {
        float advance = 0;
        PrTextAxis axis = upright ? PrTextAxis_Vertical : PrTextAxis_Horizontal;
        if (metric == CssFontMetric_Ch)
            found = prTextFontAdvance(font, '0', PrScript_Zyyy, axis, &advance);
        else
            found = prTextFontAdvance(font, 0x6c34, PrScript_Hani, axis, &advance);
        *ems = double(advance);
    }
    prMutexUnlock(&r->measuring);
    return found;
}

// What an element's record presents apart from its computed style. This covers what the root and the body give the
// canvas and the viewport, which their own records then leave out.
struct Presentation {
    const CssComputedStyle* PR_NULLABLE background; // style whose background the element takes, or null
    bool dropBackground;                            // the element paints no background, because the canvas paints it
    bool dropOverflow;                              // the element's overflow is the viewport's, and the element clips
                                                    // nothing itself
    const CssComputedStyle* PR_NULLABLE overflow;   // style whose overflow the element takes, or null
    const CssComputedStyle* PR_NULLABLE flow;       // style whose writing-mode and direction the element takes, or null
    const CssComputedStyle* PR_NULLABLE bidi;       // style whose unicode-bidi the element takes, or null
    bool buttonLayout;                              // the element uses button layout (CssBoxKind_Button)
    bool replaced;                                  // the element is replaced (CssBoxKind_Replaced)
    bool outsideMarker;                             // the element is an outside marker (isOutsideMarker)

    // The element is a ::marker, whose text no text-align or text-indent places. Neither applies to a marker box
    // (css-lists-3/#marker-properties), and the engine lays out an outside marker's text as a block container's.
    bool marker;

    // The root is an svg element. Its auto width and height are used as 100% of the viewport
    // (SVG2/geometry.html#Sizing).
    bool fillsViewport;

    // A generated image (generatedImage) that an anonymous replaced box shows as its content, painted as its
    // background, or empty.
    CssValueRun image;

    // The columns and rows that a cell, column or column group spans, if `spans` is set, and the inline size of a text
    // field in characters, or 0, as the element's markup gives them (CssBoxTraits).
    bool spans;
    uint16_t columnSpan;
    uint16_t rowSpan;
    uint16_t characters;

    // The element is a foreignObject, whose box is a root that the content of its svg element places and draws: the box
    // fills its containing block, and its margins, insets, position, float, transform and effects, which SVG applies or
    // which have no effect, apply to nothing (SVG2/embedded.html#Placement).
    bool placed;

    bool waitsForWheel;                             // the element has a wheel listener that is not passive

    // The element's last remembered size (css-sizing-4/#last-remembered), in CSS px, in each logical axis that it
    // remembers.
    bool remembersInline;
    bool remembersBlock;
    double rememberedInline;
    double rememberedBlock;
};

bool neverRendered(const PrDomElement* element);

// Returns true if an element is a foreignObject of SVG content, whose box is a root of the layout tree: the content of
// an svg element draws it, at the place and size that its geometry gives (SVG2/embedded.html#ForeignObjectElement). A
// foreignObject inside an element that is never rendered, such as a pattern or a defs, renders nothing, and has no box
// (SVG2/render.html#Rendered-vs-NonRendered).
bool isForeignRoot(const PrDomElement* element) {
    if (element->space != PrDomNamespace_Svg || element->tag != PrDomTag_ForeignObject)
        return false;
    const PrDomNode* flat = domFlatParent(element);
    const PrDomElement* parent = flat != nullptr ? domElementFromNode(flat) : nullptr;
    if (parent == nullptr || parent->space != PrDomNamespace_Svg || parent->tag == PrDomTag_ForeignObject)
        return false;
    for (const PrDomElement* at = parent; at != nullptr && at->space == PrDomNamespace_Svg;
            at = domElementFromNode(domFlatParent(at))) {
        if (neverRendered(at))
            return false;
        if (domIsOuterSvg(at))
            return true;
    }
    return false;
}

// Returns what the element of `node` gives its box beyond its computed style, or nothing for a node that is not an
// element.
CssBoxTraits traitsOf(const PrDomNode* node) {
    const PrDomElement* element = domElementFromNode(node);
    return element != nullptr ? cssBoxTraits(element) : CssBoxTraits{};
}

// Returns true if an element is replaced: the content of its box is its resource, not the boxes of its children.
bool isReplaced(const PrDomElement* element) {
    return cssBoxTraits(element).kind == CssBoxKind_Replaced;
}

// Returns true if `node` is laid out as a line break, as a br is. The root element's box is blockified
// (css-display-3/#root), so a br that is the document's element lays out as an element.
bool isLineBreak(const PrDomNode* node) {
    bool root = node->parent != nullptr && node->parent->type == PrDomNodeType_Document;
    return !root && traitsOf(node).kind == CssBoxKind_LineBreak;
}

// Returns true if `node` is a pseudo-element that the presentation generates.
bool isPseudo(const PrDomNode* node) {
    return node->type == DomTargetType_PseudoElement;
}

// Returns true if a computed contain applies size containment in both axes (css-contain-2/#contain-property).
bool containsSize(CssValueRun run) {
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        if (cssValueIsKeyword(&run.values[i], PrCssKeyword_Size) ||
                cssValueIsKeyword(&run.values[i], PrCssKeyword_Strict))
            return true;
    }
    return false;
}

// Returns true if a computed contain or container-type applies inline-size containment
// (css-contain-2/#contain-property, css-conditional-5/#container-type). Size containment contains the inline axis too.
bool containsInline(CssValueRun run) {
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        if (cssValueIsKeyword(&run.values[i], PrCssKeyword_Size) ||
                cssValueIsKeyword(&run.values[i], PrCssKeyword_InlineSize) ||
                cssValueIsKeyword(&run.values[i], PrCssKeyword_Strict))
            return true;
    }
    return false;
}

// A computed contain-intrinsic-width or contain-intrinsic-height (css-sizing-4/#intrinsic-size-override): its length,
// or none, and whether an auto before it asks for the last remembered size in its place.
struct ContainIntrinsic {
    PrLayoutLength length;
    bool remembered;
};

ContainIntrinsic containIntrinsicOf(PrCssPresentation* r, CssValueRun run) {
    ContainIntrinsic out{prLayoutLengthNone(), false};
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        const CssValueNode* value = &run.values[i];
        if (cssValueIsKeyword(value, PrCssKeyword_Auto))
            out.remembered = true;
        else if (!cssValueIsKeyword(value, PrCssKeyword_None))
            out.length = fixedLengthOf(r, cssValueSubtree(run, i), prLayoutLengthNone());
    }
    return out;
}

// Returns true if `element` is a one-line text control, which has a part that holds its text (::field-content).
bool isTextField(const PrDomElement* element) {
    return cssBoxTraits(element).kind == CssBoxKind_TextField;
}

// Returns true if `child` of an element with `traits` generates its boxes, where the element's children generate boxes
// at all. A text control's children are its default value, which its ::field-content shows, and a closed details
// element shows only its summary.
bool showsChildBoxes(const CssBoxTraits& traits, const PrDomNode* child) {
    return traits.kind != CssBoxKind_TextField &&
        ((traits.flags & CssBoxTraitFlag_ShowsOneChild) == 0 || child == traits.shownChild);
}

// Returns true if `node` is an element whose box layout sizes as a semi-replaced element (html/#button-layout): an
// element that uses button layout, or a text field.
bool isSemiReplaced(const PrDomNode* node) {
    CssBoxKind kind = traitsOf(node).kind;
    return kind == CssBoxKind_Button || kind == CssBoxKind_TextField;
}

// Returns what the element is to the rendered text steps.
PrLayoutRenderedFlags renderedFlagsOf(const PrDomElement* element) {
    PrLayoutRenderedFlags flags = cssBoxIsParagraph(element) ? PrLayoutRenderedFlag_Paragraph : 0;
    if ((cssBoxTraits(element).flags & CssBoxTraitFlag_ChildrenAreValue) != 0)
        flags |= PrLayoutRenderedFlag_ChildrenSkipped;
    return flags;
}

// Returns `presentation` with the last remembered size of `element` (css-sizing-4/#last-remembered).
Presentation remembering(Presentation presentation, const PrDomElement* PR_NULLABLE element) {
    const DomElementState* state = element != nullptr ? element->state : nullptr;
    if (state != nullptr) {
        presentation.remembersInline = state->remembersInline;
        presentation.remembersBlock = state->remembersBlock;
        presentation.rememberedInline = state->rememberedInline;
        presentation.rememberedBlock = state->rememberedBlock;
    }
    return presentation;
}

// Returns the presentation of an element that is neither the root nor the body.
Presentation presentationOf(const PrDomNode* node) {
    const PrDomElement* element = domElementFromNode(node);
    CssBoxTraits traits = traitsOf(node);
    return remembering(Presentation{
        .buttonLayout = traits.kind == CssBoxKind_Button,
        .replaced = traits.kind == CssBoxKind_Replaced,
        .spans = (traits.flags & CssBoxTraitFlag_Spans) != 0,
        .columnSpan = traits.columnSpan,
        .rowSpan = traits.rowSpan,
        .characters = traits.characters,
        .placed = element != nullptr && isForeignRoot(element),
        .waitsForWheel = element != nullptr && domHasBlockingWheelListener(element),
    }, element);
}

// Makes a box fill its containing block, in place of where its own position, margins and sizes would put it, as a
// foreignObject's box fills the positioning rectangle that SVG places.
void placeInContainingBlock(PrLayoutBoxStyle& box) {
    box.display = PrLayoutDisplay_Block;
    box.position = PrLayoutPosition_Static;
    box.floating = PrLayoutFloat_None;
    box.boxSizing = PrLayoutBoxSizing_BorderBox;
    box.width = prLayoutLengthPercent(100);
    box.height = prLayoutLengthPercent(100);
    box.minWidth = prLayoutLengthPx(0);
    box.minHeight = prLayoutLengthPx(0);
    box.maxWidth = prLayoutLengthNone();
    box.maxHeight = prLayoutLengthNone();
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        box.margin[side] = prLayoutLengthPx(0);
        box.inset[side] = prLayoutLengthAuto();
    }
    box.transformed = false;
}

// Makes the inner display of a box flow-root, as button layout does (html/#button-layout) and as a text control's is
// (html/#form-controls): an inline display behaves as inline-block, and a block display as flow-root. A display of flex
// or grid stays.
void applyFlowRootInside(PrLayoutBoxStyle& box) {
    switch (box.display) {
        case PrLayoutDisplay_Inline: box.display = PrLayoutDisplay_InlineBlock; break;
        case PrLayoutDisplay_Block: box.display = PrLayoutDisplay_FlowRoot; break;
        default: break;
    }
}

// Returns the alignment that a computed text-align-all or text-align-last names. match-parent has already computed to
// another value.
PrLayoutTextAlign textAlignOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_End: return PrLayoutTextAlign_End;
        case PrCssKeyword_Left: return PrLayoutTextAlign_Left;
        case PrCssKeyword_Right: return PrLayoutTextAlign_Right;
        case PrCssKeyword_Center: return PrLayoutTextAlign_Center;
        case PrCssKeyword_Justify: return PrLayoutTextAlign_Justify;
        case PrCssKeyword_Auto: return PrLayoutTextAlign_Auto;
        default: return PrLayoutTextAlign_Start;
    }
}

PrLayoutTextJustify textJustifyOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_None: return PrLayoutTextJustify_None;
        case PrCssKeyword_InterWord: return PrLayoutTextJustify_InterWord;
        case PrCssKeyword_InterCharacter: return PrLayoutTextJustify_InterCharacter;
        default: return PrLayoutTextJustify_Auto;
    }
}

// Sets the font's indent from a computed text-indent: its length or percentage, and its keywords.
void setTextIndent(PrCssPresentation* r, PrLayoutFontStyle& font, CssValueRun run) {
    font.textIndentFlags = 0;
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        const CssValueNode* value = &run.values[i];
        if (cssValueIsKeyword(value, PrCssKeyword_Hanging))
            font.textIndentFlags |= PrLayoutTextIndentFlag_Hanging;
        else if (cssValueIsKeyword(value, PrCssKeyword_EachLine))
            font.textIndentFlags |= PrLayoutTextIndentFlag_EachLine;
        else
            font.textIndent = fixedLengthOf(r, cssValueSubtree(run, i), prLayoutLengthPx(0));
    }
}

// Returns the transform that a computed text-transform names (css-text-4/#text-transform-property): none, math-auto, a
// case transform with full-width and full-size-kana, in any order, or one of the math variants that only the engine's
// hints name (the -pr-math- keywords).
PrTextTransform textTransformOf(CssValueRun run) {
    uint32_t transform = PrTextTransform_None;
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        switch (run.values[i].kind == PrCssValueKind_Keyword ? cssValueKeyword(&run.values[i]) : PrCssKeyword_None) {
            case PrCssKeyword_Capitalize: transform |= PrTextTransform_Capitalize; break;
            case PrCssKeyword_Uppercase: transform |= PrTextTransform_Uppercase; break;
            case PrCssKeyword_Lowercase: transform |= PrTextTransform_Lowercase; break;
            case PrCssKeyword_MathAuto: transform |= PrTextTransform_MathAuto; break;
            case PrCssKeyword_PrMathBold: transform |= PrTextTransform_MathBold; break;
            case PrCssKeyword_PrMathItalic: transform |= PrTextTransform_MathItalic; break;
            case PrCssKeyword_PrMathBoldItalic: transform |= PrTextTransform_MathBoldItalic; break;
            case PrCssKeyword_PrMathScript: transform |= PrTextTransform_MathScript; break;
            case PrCssKeyword_PrMathBoldScript: transform |= PrTextTransform_MathBoldScript; break;
            case PrCssKeyword_PrMathFraktur: transform |= PrTextTransform_MathFraktur; break;
            case PrCssKeyword_PrMathDoubleStruck: transform |= PrTextTransform_MathDoubleStruck; break;
            case PrCssKeyword_PrMathBoldFraktur: transform |= PrTextTransform_MathBoldFraktur; break;
            case PrCssKeyword_PrMathSansSerif: transform |= PrTextTransform_MathSansSerif; break;
            case PrCssKeyword_PrMathBoldSansSerif: transform |= PrTextTransform_MathBoldSansSerif; break;
            case PrCssKeyword_PrMathSansSerifItalic: transform |= PrTextTransform_MathSansSerifItalic; break;
            case PrCssKeyword_PrMathSansSerifBoldItalic: transform |= PrTextTransform_MathSansSerifBoldItalic; break;
            case PrCssKeyword_PrMathMonospace: transform |= PrTextTransform_MathMonospace; break;
            case PrCssKeyword_PrMathInitial: transform |= PrTextTransform_MathInitial; break;
            case PrCssKeyword_PrMathTailed: transform |= PrTextTransform_MathTailed; break;
            case PrCssKeyword_PrMathLooped: transform |= PrTextTransform_MathLooped; break;
            case PrCssKeyword_PrMathStretched: transform |= PrTextTransform_MathStretched; break;
            case PrCssKeyword_FullWidth: transform |= PrTextTransformFlag_FullWidth; break;
            case PrCssKeyword_FullSizeKana: transform |= PrTextTransformFlag_FullSizeKana; break;
            default: break;
        }
    }
    return PrTextTransform(transform);
}

PrLayoutWhiteSpaceCollapse whiteSpaceCollapseOf(CssValueRun run) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_Discard: return PrLayoutWhiteSpaceCollapse_Discard;
        case PrCssKeyword_Preserve: return PrLayoutWhiteSpaceCollapse_Preserve;
        case PrCssKeyword_PreserveBreaks: return PrLayoutWhiteSpaceCollapse_PreserveBreaks;
        case PrCssKeyword_PreserveSpaces: return PrLayoutWhiteSpaceCollapse_PreserveSpaces;
        case PrCssKeyword_BreakSpaces: return PrLayoutWhiteSpaceCollapse_BreakSpaces;
        default: return PrLayoutWhiteSpaceCollapse_Collapse;
    }
}

// Returns the layout's text-wrap-style for `keyword` (css-text-4/#text-wrap-style). Avoid-short-last-line is what
// pretty does. Stable breaks each line without regard to the lines after it, as auto does.
PrLayoutTextWrapStyle textWrapStyleOf(PrCssKeyword keyword) {
    switch (keyword) {
        case PrCssKeyword_Balance: return PrLayoutTextWrapStyle_Balance;
        case PrCssKeyword_Pretty:
        case PrCssKeyword_AvoidShortLastLine: return PrLayoutTextWrapStyle_Pretty;
        default: return PrLayoutTextWrapStyle_Auto;
    }
}

// The headroom in stops that `constrained` allows (css-color-hdr-1/#valdef-dynamic-range-limit-constrained), one stop
// past SDR white, which the specification leaves to the engine.
constexpr float kConstrainedHeadroom = 1;

// Returns the headroom in stops that the dynamic-range-limit at `index` of `run` allows on a display of `headroom`
// stops: none for standard, kConstrainedHeadroom for constrained, the display's for no-limit, and for a mix the mean of
// its limits weighted by their percentages. Sets `readsDisplay` if the result depends on the display's headroom.
float rangeLimitOf(CssValueRun run, uint32_t index, float headroom, bool* readsDisplay) {
    if (index >= run.count) {
        *readsDisplay = true;
        return headroom;
    }
    const CssValueNode* value = &run.values[index];
    if (value->kind == PrCssValueKind_Keyword) {
        switch (cssValueKeyword(value)) {
            case PrCssKeyword_Standard: return 0;
            case PrCssKeyword_Constrained: return kConstrainedHeadroom < headroom ? kConstrainedHeadroom : headroom;
            default: *readsDisplay = true; return headroom;
        }
    }
    if (value->kind != PrCssValueKind_Function || cssValueKeyword(value) != PrCssKeyword_DynamicRangeLimitMix) {
        *readsDisplay = true;
        return headroom;
    }
    float sum = 0;
    float weights = 0;
    uint32_t limit = kArrayMissing;
    for (uint32_t at = index + 1; at < index + value->next; at += run.values[at].next) {
        const CssValueNode* item = &run.values[at];
        if (item->kind == PrCssValueKind_Percentage) {
            float weight = float(item->number);
            if (limit != kArrayMissing)
                sum += weight * rangeLimitOf(run, limit, headroom, readsDisplay);
            weights += weight;
            limit = kArrayMissing;
        } else if (item->kind != PrCssValueKind_Literal) {
            limit = at;
        }
    }
    if (!(weights > 0)) {
        *readsDisplay = true;
        return headroom;
    }
    return sum / weights;
}

// Returns the headroom in stops that an element's dynamic-range-limit allows its colors and images, and writes the cap
// on them, as a multiple of SDR white, to `cap`: zero if it allows the display's whole headroom. Sets `readsOutside` if
// a cap depends on the display's headroom.
float rangeCapOf(const PrCssPresentation* r, const CssComputedStyle* style, float* cap, bool* readsOutside) {
    bool readsDisplay = false;
    CssValueRun limit = cssComputedValue(style, PrCssProperty_DynamicRangeLimit);
    float allowed = rangeLimitOf(limit, 0, r->headroom, &readsDisplay);
    *cap = allowed < r->headroom ? prF32Pow(2, allowed) : 0;
    if (*cap > 0 && readsDisplay)
        *readsOutside = true;
    return allowed;
}

// Returns how an element with `style` draws its images. The angle and flip forms of image-orientation, which are
// deprecated and optional (css-images-3/#the-image-orientation), apply the image's orientation as from-image does.
CssPresentationImageDrawing imageDrawingOf(const PrCssPresentation* r, const CssComputedStyle* style) {
    CssPresentationImageDrawing drawing{.rendering = PrLayoutImageRendering_Auto};
    bool reads = false;
    rangeCapOf(r, style, &drawing.limit, &reads);
    switch (cssComputedFirstKeyword(style, PrCssProperty_ImageRendering)) {
        // optimizeSpeed is a deprecated value that behaves as crisp-edges (css-images-3/#the-image-rendering).
        case PrCssKeyword_CrispEdges:
        case PrCssKeyword_Optimizespeed: drawing.rendering = PrLayoutImageRendering_CrispEdges; break;
        case PrCssKeyword_Pixelated: drawing.rendering = PrLayoutImageRendering_Pixelated; break;
        default: break;
    }
    drawing.oriented = cssComputedFirstKeyword(style, PrCssProperty_ImageOrientation) != PrCssKeyword_None;
    drawing.dark = cssUsesDarkScheme(style, cssPresentationColorEnvironment(r));
    return drawing;
}

// Returns the environment that an SVG image of an element draws in: the color scheme that `drawing` gives, and the
// document's media environment (DomImageEnvironment).
DomImageEnvironment imageEnvironmentOf(const PrCssPresentation* r, CssPresentationImageDrawing drawing) {
    return DomImageEnvironment{.dark = drawing.dark, .media = r->document->media};
}

// Returns the natural size of an image as an element shows it. `size` is the size of `image` as its orientation
// displays it (PrTextureDesc::orientation). The result is `size` if `oriented` is true. Otherwise it is the size of the
// stored texels, which exchanges the width and height if the orientation transposes the image. A null `image`, such as
// an SVG image, has no orientation.
PrLayoutNaturalSize orientedSize(PrLayoutNaturalSize size, const PrTextureSource* PR_NULLABLE image, bool oriented) {
    if (oriented || image == nullptr || (prTextureSourceDesc(image)->orientation & PrTextureOrientationFlag_Transpose) == 0)
        return size;
    float ratio = size.ratio != 0 ? 1 / size.ratio : 0;
    return PrLayoutNaturalSize{.width = size.height, .height = size.width, .ratio = ratio};
}

// Returns the environment that colors resolve in for a display of `headroom` stops, with the user's preferred scheme
// and the page's supported schemes that the presentation projects for.
CssColorEnvironment colorEnvironmentOf(const PrCssPresentation* r, float headroom, bool* PR_NULLABLE readsOutside) {
    return CssColorEnvironment{
        .headroom = headroom,
        .prefersDark = r->prefersDark,
        .pageSchemes = r->pageSchemes,
        .readsOutside = readsOutside,
    };
}

// ---------------------------------------------------------------------------------------------------------------------
// Images

void mark(PrDomNode* node, DomStyleFlags flags);
void svgNote(PrCssPresentation* r, const PrDomElement* element, CssPresentationSvgNoteKind kind);
const CssPresentationSvg* PR_NULLABLE svgFind(const PrCssPresentation* r, const PrDomElement* element);

// Receives the result of fetching an image that a style names, and decodes it. The boxes whose records named the image
// while it loaded project again at the next update.
void imageFetched(void* PR_NULLABLE data, const DomFetchResult* result) {
    CssPresentationImageFetch* fetch = static_cast<CssPresentationImageFetch*>(data);
    PrCssPresentation* r = fetch->presentation;
    if (r == nullptr)
        return;
    CssPresentationImage& image = r->images.data[fetch->image];
    image.state = CssPresentationImageState_Broken;
    const DomDocumentHost* host = r->document->host;
    DomDecodedImage decoded{};
    PrByteView bytes = prStringBytes(domFetchText(result));
    if (result->status == PrStatus_Ok && host != nullptr && host->decodeImage != nullptr &&
            host->decodeImage(host->context, bytes, prRawStringView(&image.url), &decoded)) {
        image.state = CssPresentationImageState_Loaded;
        image.image = decoded.image;
        image.variants = decoded.variants;
        image.natural = decoded.natural;
    }
    for (uint32_t i = 0; i < image.waiting.count; ++i) {
        uint32_t at = cssPresentationNodeEntry(r, image.waiting.data[i]);
        if (at == kHashMissing || r->entries.data[at].node == nullptr)
            continue;
        r->entries.data[at].reprojectPending = true;
        mark(const_cast<PrDomNode*>(image.waiting.data[i]), DomStyleFlag_Self);
    }
    image.waiting.reset();
    r->changed = true;
}

// Forgets a fetch once its result arrived or the browsing context dropped it.
void dropImageFetch(void* PR_NULLABLE data) {
    CssPresentationImageFetch* fetch = static_cast<CssPresentationImageFetch*>(data);
    if (PrCssPresentation* r = fetch->presentation) {
        for (uint32_t i = 0; i < r->imageFetches.count; ++i) {
            if (r->imageFetches.data[i] == fetch) {
                r->imageFetches.erase(i);
                break;
            }
        }
    }
    prMemoryFree(fetch);
}

void imageFetchedAndDropped(void* PR_NULLABLE data, const DomFetchResult* result) {
    imageFetched(data, result);
    dropImageFetch(data);
}

// Writes the URL that a computed <url> names, written as url() with or without quotes, or as src()
// (css-values-4/#urls). Returns false for any other value.
bool urlOf(CssValueRun run, PrStringView* out) {
    const CssValueNode* value = run.values;
    if (value->kind == PrCssValueKind_Url) {
        *out = cssValueText(run, value);
        return true;
    }
    bool function = value->kind == PrCssValueKind_Function &&
        (cssValueKeyword(value) == PrCssKeyword_Url || cssValueKeyword(value) == PrCssKeyword_Src);
    if (!function || value->next < 2 || value[1].kind != PrCssValueKind_String)
        return false;
    *out = cssValueText(run, &value[1]);
    return true;
}

// Returns the image that the url() `reference` names, resolved against the document's base URL, or null if it does not
// parse. Starts the image's fetch the first time a style names it.
CssPresentationImage* PR_NULLABLE imageOf(PrCssPresentation* r, PrStringView reference) {
    PrUrl* base = domDocumentBaseUrl(r->document);
    PrUrl* parsed = nullptr;
    bool ok = prUrlCreate(reference, base, PrCharset_Utf8, &parsed) == PrStatus_Ok;
    prUrlDestroy(base);
    if (!ok) {
        prUrlDestroy(parsed);
        return nullptr;
    }
    PrRawString url = prUrlSerialize(parsed, PrUrlSerialization_Whole);
    prUrlDestroy(parsed);
    PrStringView view = prRawStringView(&url);
    uint32_t hash = uint32_t(prHashBytes(view.data, view.size, 0x5be0cd19137e2179ull));
    uint32_t found = r->imageIndex.find(hash, [&](uint32_t at) { return prRawStringView(&r->images.data[at].url) == view; });
    if (found != kHashMissing) {
        prRawStringReset(&url);
        return &r->images.data[found];
    }
    uint32_t at = r->images.count;
    r->images.push(CssPresentationImage{.url = url, .state = CssPresentationImageState_Loading});
    r->imageIndex.insert(hash, at);
    const DomDocumentHost* host = r->document->host;
    if (host == nullptr || host->decodeImage == nullptr) {
        r->images.data[at].state = CssPresentationImageState_Broken;
        return &r->images.data[at];
    }
    CssPresentationImageFetch* fetch = allocZeroed<CssPresentationImageFetch>();
    fetch->presentation = r;
    fetch->image = at;
    r->imageFetches.push(fetch);
    // The fetch is of the URL without its fragment, which decoding reads.
    PrStringView fragment = domUrlFragment(view);
    PrStringView request{view.data, fragment.data != nullptr ? size_t(fragment.data - 1 - view.data) : view.size};
    DomFetchRequest asked{request, DomFetchDestination_Image, DomCorsSettings_NoCors, DomFetchInitiator_Css};
    host->fetch(host->context, &asked, imageFetchedAndDropped, fetch, dropImageFetch);
    return &r->images.data[at];
}

// ---------------------------------------------------------------------------------------------------------------------
// Backgrounds

// Returns the run of values from `start` up to `end`.
CssValueRun runBetween(CssValueRun run, uint32_t start, uint32_t end) {
    return CssValueRun{run.values + start, end - start, run.text};
}

// What a projection resolves colors for: the element's color context, and the cap of its dynamic-range-limit, or zero
// for none.
struct ColorTarget {
    CssColorContext context;
    float cap;
};

// Returns the box of a computed <visual-box>.
PrLayoutVisualBox backgroundBoxOf(CssValueRun run, PrLayoutVisualBox fallback) {
    if (hasKeyword(run, PrCssKeyword_ContentBox))
        return PrLayoutVisualBox_ContentBox;
    if (hasKeyword(run, PrCssKeyword_PaddingBox))
        return PrLayoutVisualBox_PaddingBox;
    if (hasKeyword(run, PrCssKeyword_BorderBox))
        return PrLayoutVisualBox_BorderBox;
    return fallback;
}

PrLayoutBackgroundRepeat repeatOf(PrCssKeyword keyword) {
    switch (keyword) {
        case PrCssKeyword_Space: return PrLayoutBackgroundRepeat_Space;
        case PrCssKeyword_Round: return PrLayoutBackgroundRepeat_Round;
        case PrCssKeyword_NoRepeat: return PrLayoutBackgroundRepeat_NoRepeat;
        default: return PrLayoutBackgroundRepeat_Repeat;
    }
}

// Sets how a layer repeats from a computed <repeat-style> (css-backgrounds-3/#background-repeat).
void repeatStyleOf(CssValueRun run, PrLayoutBackgroundLayer& layer) {
    PrCssKeyword first = cssValueRunFirstKeyword(run);
    if (first == PrCssKeyword_RepeatX) {
        layer.repeatX = PrLayoutBackgroundRepeat_Repeat;
        layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    } else if (first == PrCssKeyword_RepeatY) {
        layer.repeatX = PrLayoutBackgroundRepeat_NoRepeat;
        layer.repeatY = PrLayoutBackgroundRepeat_Repeat;
    } else if (run.count != 0) {
        layer.repeatX = repeatOf(first);
        layer.repeatY =
            run.values[0].next < run.count ? repeatOf(cssValueKeyword(&run.values[run.values[0].next])) : layer.repeatX;
    }
}

// Sets how a layer is sized from a computed <bg-size> (css-backgrounds-3/#background-size).
void sizeOf(PrCssPresentation* r, CssValueRun run, PrLayoutBackgroundLayer& layer) {
    PrCssKeyword keyword = cssValueRunFirstKeyword(run);
    if (keyword == PrCssKeyword_Cover || keyword == PrCssKeyword_Contain) {
        layer.size = keyword == PrCssKeyword_Cover ? PrLayoutBackgroundSize_Cover : PrLayoutBackgroundSize_Contain;
        return;
    }
    if (run.count == 0)
        return;
    uint32_t second = run.values[0].next;
    layer.sizeX = lengthOf(r, cssValueSubtree(run, 0), prLayoutLengthAuto());
    layer.sizeY =
        second < run.count ? lengthOf(r, cssValueSubtree(run, second), prLayoutLengthAuto()) : prLayoutLengthAuto();
}

// Returns true if a computed background-image has no images: none in every layer.
bool hasNoImages(CssValueRun run) {
    CssListItems items = cssListItems(run);
    for (uint32_t i = 0; i < items.count; ++i) {
        if (cssValueRunFirstKeyword(cssListItem(run, items, i)) != PrCssKeyword_None)
            return false;
    }
    return true;
}

// Returns the image of a background-image item. For light-dark(), it returns the image or none that the element's used
// color scheme picks (css-color-5/#light-dark), and the choice may read the user's preference. Any other item is
// returned as it is.
CssValueRun schemeImageOf(CssValueRun image, const ColorTarget& target) {
    if (image.count == 0 || image.values[0].kind != PrCssValueKind_Function ||
            cssValueKeyword(image.values) != PrCssKeyword_LightDark)
        return image;
    uint32_t end = image.values[0].next;
    uint32_t comma = 1;
    while (comma < end && !cssValueIsLiteral(&image.values[comma], ','))
        comma += image.values[comma].next;
    if (cssUsesDarkScheme(target.context.style, target.context.environment))
        return runBetween(image, comma + 1, end);
    return runBetween(image, 1, comma);
}

// Returns a length of a computed value as the presentation's layout tree holds it, or auto if the tree cannot hold it.
// The tree interns a compound calculation.
PrLayoutLength treeLength(void* PR_NULLABLE context, CssValueRun run) {
    return lengthOf(static_cast<PrCssPresentation*>(context), run, prLayoutLengthAuto());
}

// Returns an axis of a computed <position> as the presentation's layout tree holds it. An axis that the tree cannot
// hold is the center, the initial position of a gradient's center (css-images-3/#radial-gradients).
PrLayoutLength treePosition(void* PR_NULLABLE context, CssValueRun run, uint32_t index, uint32_t offset) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(context);
    return positionComponentOf(r, run, index, offset, prLayoutLengthPercent(50));
}

// Writes the gradient of the computed <gradient> at `index` to `out`, with its stops appended to `stops`, for the
// presentation's layout tree.
void gradientOf(PrCssPresentation* r, CssValueRun run, uint32_t index, const ColorTarget& target,
        RawArray<PrLayoutColorStop>& stops, PrLayoutGradient* out) {
    cssGradientFromValue(run, index, target.context, target.cap, CssLayoutLengths{treeLength, treePosition, r}, stops, out);
}

bool imageLayerOf(PrCssPresentation* r, CssValueRun image, const ColorTarget& target,
    CssPresentationImageDrawing drawing, PrLayoutBackgroundLayer& layer, CssPresentationImageSpans* spans);
bool filterItemsOf(PrCssPresentation* r, CssValueRun run, const CssColorContext& colors, RawArray<PrLayoutFilter>& out,
    RawArray<PrLayoutSource>& sources);
void releaseSource(const PrLayoutSource& source);

// Returns where the gradient stops, filter items and cross-fade items of the image that is resolved next start in the
// presentation's scratch arrays.
CssPresentationImageSpans imageSpansOf(const PrCssPresentation* r) {
    return CssPresentationImageSpans{
        .stops = r->backgroundStops.count,
        .filters = r->imageFilters.count,
        .items = r->crossFadeItems.count,
    };
}

// Points the gradient stops, filter items and cross-fade items of `image` into the presentation's scratch arrays, where
// `spans` says they start, and the images of its cross-fade items where theirs start.
void pointImage(PrCssPresentation* r, PrLayoutBackgroundLayer& image, CssPresentationImageSpans spans) {
    if (image.kind == PrLayoutImageKind_Gradient)
        image.gradient.stops = r->backgroundStops.data + spans.stops;
    image.filters = image.filterCount != 0 ? r->imageFilters.data + spans.filters : nullptr;
    if (image.kind != PrLayoutImageKind_CrossFade)
        return;
    PrLayoutCrossFadeItem* items = image.crossFade.itemCount != 0 ? r->crossFadeItems.data + spans.items : nullptr;
    image.crossFade.items = items;
    for (uint32_t i = 0; i < image.crossFade.itemCount; ++i)
        pointImage(r, items[i].image, r->crossFadeSpans.data[spans.items + i]);
}

// Empties the presentation's scratch arrays of images: gradient stops, filter items, cross-fade items and the sources
// that the filter items name.
void clearImages(PrCssPresentation* r) {
    r->backgroundStops.clear();
    r->imageFilters.clear();
    r->crossFadeItems.clear();
    r->crossFadeSpans.clear();
    PR_ASSERT(r->imageSources.count == 0);
}

// Releases the presentation's references to the sources that the filter items of images name, once the tree holds its
// own.
void releaseImageSources(PrCssPresentation* r) {
    for (uint32_t i = 0; i < r->imageSources.count; ++i)
        releaseSource(r->imageSources.data[i]);
    r->imageSources.clear();
}

// Sets the image of `layer` from the image that the url() `reference` names. Returns false if the image has not loaded
// or failed to load. A box that names an image that is loading projects again when it loads.
bool loadedImageOf(PrCssPresentation* r, PrStringView reference, CssPresentationImageDrawing drawing,
        PrLayoutBackgroundLayer& layer, bool* PR_NULLABLE readsOutside) {
    CssPresentationImage* loaded = imageOf(r, reference);
    if (loaded != nullptr && loaded->state == CssPresentationImageState_Loading && r->projecting != nullptr)
        loaded->waiting.push(r->projecting);
    if (loaded == nullptr || loaded->state != CssPresentationImageState_Loaded)
        return false;
    layer.natural = orientedSize(loaded->natural, loaded->image, drawing.oriented);
    layer.rendering = drawing.rendering;
    if (loaded->image != nullptr) {
        layer.kind = PrLayoutImageKind_Image;
        layer.image = loaded->image;
        layer.upright = drawing.oriented;
    } else {
        layer.kind = PrLayoutImageKind_Painter;
        layer.painter = domImageVariantsPainter(loaded->variants, imageEnvironmentOf(r, drawing));
        // Which variant draws depends on the document's media environment, which is outside the style.
        if (readsOutside != nullptr)
            *readsOutside = true;
    }
    return true;
}

// Returns true if `image` is a computed filter() (filter-effects-1/#FilterCSSImageValue).
bool isFilterImage(CssValueRun image) {
    return image.count != 0 && cssValueIsFunction(image.values, PrCssKeyword_Filter);
}

// Returns true if `image` is a computed image-set() (css-images-4/#image-set-notation).
bool isImageSet(CssValueRun image) {
    return image.count != 0 && cssValueIsFunction(image.values, PrCssKeyword_ImageSet);
}

// Returns true if `image` is a computed cross-fade() (css-images-4/#cross-fade-function).
bool isCrossFade(CssValueRun image) {
    return image.count != 0 && cssValueIsFunction(image.values, PrCssKeyword_CrossFade);
}

// Returns the position of the comma that ends the argument of the function `run` that starts at `begin`, or the end of
// the function's arguments if no comma does.
uint32_t argumentEnd(CssValueRun run, uint32_t begin) {
    uint32_t end = run.values[0].next;
    uint32_t comma = begin;
    while (comma < end && !cssValueIsLiteral(&run.values[comma], ','))
        comma += run.values[comma].next;
    return comma;
}

// Writes to `out` the URL of the computed <url> `run`, or of the <string> that stands for one as filter()'s input does.
// Returns false for any other value.
bool imageUrlOf(CssValueRun run, PrStringView* out) {
    if (run.count != 0 && run.values[0].kind == PrCssValueKind_String) {
        *out = cssValueText(run, run.values);
        return true;
    }
    return run.count != 0 && urlOf(run, out);
}

// Returns true if `image` is a computed image() of a color alone, a solid-color image (css-images-4/#image-notation),
// rather than of an image source (css-images-5/#image-notation).
bool isColorImage(CssValueRun image) {
    PrStringView url{};
    return image.count > 1 && cssValueIsFunction(image.values, PrCssKeyword_Image) &&
        image.values[0].next == 1 + image.values[1].next && !imageUrlOf(cssValueSubtree(image, 1), &url);
}

// Sets the image of `layer` from the computed filter() `image`: its input, an image or a string that is the URL of one,
// with the items of its filter list appended to the input's. A URL in the list that names no filter element leaves the
// list filtering nothing, as it does in the filter property (filter-effects-1/#FilterProperty). Returns false if the
// input cannot be displayed.
bool filteredImageOf(PrCssPresentation* r, CssValueRun image, const ColorTarget& target,
        CssPresentationImageDrawing drawing, PrLayoutBackgroundLayer& layer, CssPresentationImageSpans* spans) {
    uint32_t comma = argumentEnd(image, 1);
    CssValueRun input = runBetween(image, 1, comma);
    PrStringView reference{};
    bool shown;
    if (imageUrlOf(input, &reference))
        shown = loadedImageOf(r, reference, drawing, layer, target.context.environment.readsOutside);
    else
        shown = imageLayerOf(r, input, target, drawing, layer, spans);
    if (!shown)
        return false;
    uint32_t mark = r->imageFilters.count;
    if (filterItemsOf(r, runBetween(image, comma + 1, image.values[0].next), target.context, r->imageFilters,
            r->imageSources))
        layer.filterCount += r->imageFilters.count - mark;
    return true;
}

// An option of a computed image-set() (css-images-4/#image-set-notation): its image, its resolution in dppx, and the
// string of its type(), or the null view if it has none.
struct ImageSetOption {
    CssValueRun image;
    double resolution;
    PrStringView type;
};

// Returns the option of the computed image-set() `set` from `begin` to `end`. Computing gives every option a
// resolution.
ImageSetOption imageSetOptionOf(CssValueRun set, uint32_t begin, uint32_t end) {
    ImageSetOption option{.image = cssValueSubtree(set, begin), .resolution = 1};
    for (uint32_t i = begin + set.values[begin].next; i < end; i += set.values[i].next) {
        const CssValueNode* value = &set.values[i];
        double dppx = 0;
        if (cssValueIsFunction(value, PrCssKeyword_Type)) {
            if (value->next > 1 && value[1].kind == PrCssValueKind_String)
                option.type = cssValueText(set, &value[1]);
        } else if (cssMathTo(set, i, PrCssUnit_Dppx, &dppx)) {
            option.resolution = dppx;
        }
    }
    return option;
}

// Writes to `out` the option of the computed image-set() `set` that the display chooses
// (css-images-4/#image-set-notation). An option whose type() names a type that the browsing context does not decode is
// left out. Of the rest, the option with the lowest resolution at least the display's pixel ratio is chosen, as an img
// chooses from its srcset (html/#select-an-image-source), or else the one with the highest resolution. Of options of
// one resolution, the first is chosen, as the others are left out. Sets `readsOutside` if the choice read the pixel
// ratio. Returns false if every option is left out, which makes the image-set() an invalid image.
bool chosenOptionOf(PrCssPresentation* r, CssValueRun set, ImageSetOption* out, bool* PR_NULLABLE readsOutside) {
    const DomDocumentHost* host = r->document->host;
    double ratio = double(cssMediaEnvironmentPixelRatio(r->document->media));
    uint32_t end = set.values[0].next;
    uint32_t kept = 0;
    bool above = false;
    for (uint32_t begin = 1; begin < end;) {
        uint32_t comma = argumentEnd(set, begin);
        ImageSetOption option = imageSetOptionOf(set, begin, comma);
        begin = comma + 1;
        bool decoded = option.type.data == nullptr || (host != nullptr && host->decodesImageType != nullptr &&
            host->decodesImageType(host->context, option.type));
        if (!decoded)
            continue;
        bool enough = option.resolution >= ratio;
        bool better = kept == 0 || (enough && !above) || (enough && option.resolution < out->resolution) ||
            (!enough && !above && option.resolution > out->resolution);
        if (better) {
            *out = option;
            above = enough;
        }
        ++kept;
    }
    if (kept > 1 && readsOutside != nullptr)
        *readsOutside = true;
    return kept != 0;
}

// Returns `natural` with its dimensions divided by `resolution`, in image pixels per px.
PrLayoutNaturalSize atResolution(PrLayoutNaturalSize natural, double resolution) {
    if (natural.width.raw >= 0)
        natural.width = prLayoutUnitFromPx(float(double(prLayoutUnitToPx(natural.width)) / resolution));
    if (natural.height.raw >= 0)
        natural.height = prLayoutUnitFromPx(float(double(prLayoutUnitToPx(natural.height)) / resolution));
    return natural;
}

// Sets the image of `layer` from the computed image-set() `set`: the image of the option that the display chooses. The
// option's resolution is the natural resolution of a raster image, which divides its natural dimensions
// (css-images-4/#image-set-notation). An option of no positive resolution, or none at all, is an invalid image, which
// cannot be displayed.
bool imageSetImageOf(PrCssPresentation* r, CssValueRun set, const ColorTarget& target,
        CssPresentationImageDrawing drawing, PrLayoutBackgroundLayer& layer, CssPresentationImageSpans* spans) {
    bool* readsOutside = target.context.environment.readsOutside;
    ImageSetOption option{};
    if (!chosenOptionOf(r, set, &option, readsOutside) || !(option.resolution > 0))
        return false;
    if (!imageLayerOf(r, option.image, target, drawing, layer, spans))
        return false;
    if (layer.kind == PrLayoutImageKind_Image)
        layer.natural = atResolution(layer.natural, option.resolution);
    return true;
}

// Sets `image` to a solid-color image of `color`, which has no natural dimensions: a gradient whose stops are all the
// color, appended to the presentation's scratch array. Layout draws such a gradient as one fill.
void solidImageOf(PrCssPresentation* r, PrColor color, float cap, PrLayoutBackgroundLayer& image) {
    if (cap > 0)
        color = prColorLimit(color, cap);
    image.kind = PrLayoutImageKind_Gradient;
    image.gradient = prLayoutGradientDefault();
    image.gradient.stopCount = 2;
    PrLayoutColorStop stop{.position = prLayoutLengthPercent(0), .color = prColor16FromColor(color)};
    r->backgroundStops.push(stop);
    stop.position = prLayoutLengthPercent(100);
    r->backgroundStops.push(stop);
}

// Sets the image of `layer` from the computed cross-fade() `fade` (css-images-4/#cross-fade-function): an item for each
// argument, a color as a solid-color image, with the argument's normalized percentage as its weight. An image that
// cannot be displayed is an invalid image, transparent black with no natural dimensions (css-images-4/#invalid-image),
// so it has no item, and its weight is left to transparent black. The natural dimensions are the averages of those of
// the images that have both, weighted by their percentages (css-images-4/#cross-fade-sizing). The items, and where
// their stops, filter items and items start, are appended to the presentation's scratch arrays once every item's image
// is resolved, and `spans` says where the cross-fade's own start.
bool crossFadeImageOf(PrCssPresentation* r, CssValueRun fade, const ColorTarget& target,
        CssPresentationImageDrawing drawing, PrLayoutBackgroundLayer& layer, CssPresentationImageSpans* spans) {
    RawArray<CssCrossFadeArgument> arguments;
    cssCrossFadeArguments(fade, arguments);
    cssCrossFadeNormalize(arguments);
    RawArray<PrLayoutCrossFadeItem> items;
    RawArray<CssPresentationImageSpans> itemSpans;
    double width = 0;
    double height = 0;
    double weights = 0;
    for (const CssCrossFadeArgument& argument : arguments) {
        PrLayoutCrossFadeItem item{.image = prLayoutBackgroundLayerDefault(), .weight = float(argument.percentage / 100)};
        CssPresentationImageSpans at = imageSpansOf(r);
        PrColor color{};
        if (argument.image.count != 0 && cssResolveColor(argument.image, 0, target.context, &color)) {
            solidImageOf(r, color, target.cap, item.image);
        } else if (argument.image.count == 0 || !imageLayerOf(r, argument.image, target, drawing, item.image, &at)) {
            continue;
        } else {
            item.image.limit = target.cap;
            const PrLayoutNaturalSize& natural = item.image.natural;
            bool sized = item.image.kind != PrLayoutImageKind_Gradient && natural.width.raw >= 0 && natural.height.raw >= 0;
            if (sized) {
                width += double(item.weight * prLayoutUnitToPx(natural.width));
                height += double(item.weight * prLayoutUnitToPx(natural.height));
                weights += double(item.weight);
            }
        }
        items.push(item);
        itemSpans.push(at);
    }
    layer.kind = PrLayoutImageKind_CrossFade;
    layer.rendering = drawing.rendering;
    layer.natural = prLayoutNaturalSizeNone();
    if (weights > 0) {
        layer.natural.width = prLayoutUnitFromPx(float(width / weights));
        layer.natural.height = prLayoutUnitFromPx(float(height / weights));
    }
    *spans = imageSpansOf(r);
    r->crossFadeItems.append(items.data, items.count);
    r->crossFadeSpans.append(itemSpans.data, itemSpans.count);
    layer.crossFade.itemCount = items.count;
    layer.crossFade.items = nullptr;
    arguments.reset();
    items.reset();
    itemSpans.reset();
    return true;
}

// Sets the image of `layer` from a computed <image>: the URL of an image, a gradient, filter() of an image, the image
// of the option of image-set() that the display chooses, the image that light-dark() picks, cross-fade() of images and
// colors, or image() of a color. Appends a gradient's stops, a filter list's items and a cross-fade's items to the
// presentation's scratch arrays, and writes to `spans` where the image's own start, which pointImage points the image
// at once every image of the value is resolved. Appends the sources that the filter items name to `imageSources`, which
// releaseImageSources releases. Returns false if the image cannot be displayed, now or ever: an image that has not
// loaded, that failed to load, or of a kind that the engine does not draw. When the image loads, the box projects
// again.
bool imageLayerOf(PrCssPresentation* r, CssValueRun image, const ColorTarget& target,
        CssPresentationImageDrawing drawing, PrLayoutBackgroundLayer& layer, CssPresentationImageSpans* spans) {
    *spans = imageSpansOf(r);
    PrStringView reference{};
    if (image.count == 0)
        return false;
    if (urlOf(image, &reference))
        return loadedImageOf(r, reference, drawing, layer, target.context.environment.readsOutside);
    if (cssIsGradient(image)) {
        layer.kind = PrLayoutImageKind_Gradient;
        gradientOf(r, image, 0, target, r->backgroundStops, &layer.gradient);
        return true;
    }
    if (isFilterImage(image))
        return filteredImageOf(r, image, target, drawing, layer, spans);
    if (isImageSet(image))
        return imageSetImageOf(r, image, target, drawing, layer, spans);
    if (isCrossFade(image))
        return crossFadeImageOf(r, image, target, drawing, layer, spans);
    if (isColorImage(image)) {
        PrColor color{};
        if (!cssResolveColor(image, 1, target.context, &color))
            return false;
        solidImageOf(r, color, target.cap, layer);
        return true;
    }
    if (cssValueIsFunction(image.values, PrCssKeyword_LightDark)) {
        CssValueRun picked = schemeImageOf(image, target);
        return cssValueRunFirstKeyword(picked) != PrCssKeyword_None && imageLayerOf(r, picked, target, drawing, layer, spans);
    }
    return false;
}

// Returns true if a computed <image> is drawn by the engine rather than decoded: a gradient, filter(), image-set(),
// cross-fade() or image() of a color.
bool generatedImage(CssValueRun image) {
    return cssIsGradient(image) || isFilterImage(image) || isImageSet(image) || isCrossFade(image) ||
        isColorImage(image);
}

// Returns true if the image that the url() `reference` names may show: it has not failed to load.
bool referenceShows(PrCssPresentation* r, PrStringView reference) {
    CssPresentationImage* loaded = imageOf(r, reference);
    return loaded != nullptr && loaded->state != CssPresentationImageState_Broken;
}

// Returns true if a computed <image> shows, or may once it loads: a gradient, a cross-fade(), image() of a color, an
// image that has not failed to load, filter() of one, or image-set() whose chosen option is one. Sets `readsOutside` if
// an image-set()'s choice read the pixel ratio.
bool imageShows(PrCssPresentation* r, CssValueRun image, bool* PR_NULLABLE readsOutside) {
    PrStringView reference{};
    if (image.count == 0)
        return false;
    if (imageUrlOf(image, &reference))
        return referenceShows(r, reference);
    if (isFilterImage(image))
        return imageShows(r, runBetween(image, 1, argumentEnd(image, 1)), readsOutside);
    if (isImageSet(image)) {
        ImageSetOption option{};
        return chosenOptionOf(r, image, &option, readsOutside) && option.resolution > 0 &&
            imageShows(r, option.image, readsOutside);
    }
    return cssIsGradient(image) || isCrossFade(image) || isColorImage(image);
}

// Returns true if the generated image `image` (generatedImage) can be displayed now, as imageLayerOf says, and writes
// its natural dimensions to `natural`: none for a gradient, its input's for filter()
// (filter-effects-1/#FilterCSSImageValue), its chosen option's at the option's resolution for image-set(), and the
// weighted average of its images' for cross-fade() (crossFadeImageOf). An image that is loading registers the node
// being projected to project again when it loads.
bool generatedNaturalOf(PrCssPresentation* r, CssValueRun image, const ColorTarget& target,
        CssPresentationImageDrawing drawing, PrLayoutNaturalSize* natural) {
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    CssPresentationImageSpans spans{};
    clearImages(r);
    bool shown = imageLayerOf(r, image, target, drawing, layer, &spans);
    releaseImageSources(r);
    clearImages(r);
    bool sized = shown && layer.kind != PrLayoutImageKind_Gradient;
    *natural = sized ? layer.natural : prLayoutNaturalSizeNone();
    return shown;
}

// Returns the background of an anonymous box that shows the generated image `image` as its content: one layer, the
// image stretched over its padding box, which is its content box.
PrLayoutBackgroundIndex generatedBackgroundOf(PrCssPresentation* r, CssValueRun image, const ColorTarget& target,
        CssPresentationImageDrawing drawing) {
    PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
    layer.sizeX = prLayoutLengthPercent(100);
    layer.sizeY = prLayoutLengthPercent(100);
    layer.repeatX = PrLayoutBackgroundRepeat_NoRepeat;
    layer.repeatY = PrLayoutBackgroundRepeat_NoRepeat;
    clearImages(r);
    CssPresentationImageSpans spans{};
    if (!imageLayerOf(r, image, target, drawing, layer, &spans)) {
        releaseImageSources(r);
        return kPrLayoutBackgroundNone;
    }
    layer.limit = target.cap;
    pointImage(r, layer, spans);
    PrLayoutBackgroundIndex index = prLayoutBackgroundIntern(r->tree, &layer, 1);
    releaseImageSources(r);
    return index;
}

// Sets how a layer composites from a computed <'mix-blend-mode'> (compositing-2/#mix-blend-mode): a blend mode, or
// plus-lighter, which is an operator (compositing-2/#porterduffcompositingoperators_plus_lighter).
void mixBlendOf(PrCssKeyword keyword, PrDrawBlendMode* blendMode, PrDrawComposite* composite) {
    if (keyword == PrCssKeyword_PlusLighter)
        *composite = PrDrawComposite_PlusLighter;
    else
        cssBlendModeFromKeyword(keyword, blendMode);
}

// Returns the background layers of a computed style, interned by the tree, or kPrLayoutBackgroundNone if every layer is
// none. Each layer takes its image's item of background-image and the same item of each other background list property,
// whose items repeat as needed (css-backgrounds-3/#layering). A layer whose image cannot be displayed draws nothing.
PrLayoutBackgroundIndex backgroundLayersOf(PrCssPresentation* r, const CssComputedStyle* style, const ColorTarget& target) {
    CssValueRun images = cssComputedValue(style, PrCssProperty_BackgroundImage);
    if (hasNoImages(images))
        return kPrLayoutBackgroundNone;
    CssValueRun positions = cssComputedValue(style, PrCssProperty_BackgroundPosition);
    CssValueRun sizes = cssComputedValue(style, PrCssProperty_BackgroundSize);
    CssValueRun repeats = cssComputedValue(style, PrCssProperty_BackgroundRepeat);
    CssValueRun attachments = cssComputedValue(style, PrCssProperty_BackgroundAttachment);
    CssValueRun origins = cssComputedValue(style, PrCssProperty_BackgroundOrigin);
    CssValueRun clips = cssComputedValue(style, PrCssProperty_BackgroundClip);
    CssValueRun blends = cssComputedValue(style, PrCssProperty_BackgroundBlendMode);
    CssListItems imageItems = cssListItems(images);
    CssListItems positionItems = cssListItems(positions);
    CssListItems sizeItems = cssListItems(sizes);
    CssListItems repeatItems = cssListItems(repeats);
    CssListItems attachmentItems = cssListItems(attachments);
    CssListItems originItems = cssListItems(origins);
    CssListItems clipItems = cssListItems(clips);
    CssListItems blendItems = cssListItems(blends);
    CssPresentationImageDrawing drawing = imageDrawingOf(r, style);
    r->backgroundLayers.clear();
    clearImages(r);
    RawArray<CssPresentationImageSpans>& spans = r->backgroundSpans;
    spans.clear();
    for (uint32_t i = 0; i < imageItems.count; ++i) {
        PrLayoutBackgroundLayer layer = prLayoutBackgroundLayerDefault();
        CssValueRun image = schemeImageOf(cssListItem(images, imageItems, i), target);
        CssPresentationImageSpans at = imageSpansOf(r);
        if (cssValueRunFirstKeyword(image) != PrCssKeyword_None && imageLayerOf(r, image, target, drawing, layer, &at))
            layer.limit = target.cap;
        spans.push(at);
        if (positionItems.count != 0) {
            positionOf(r, cssListItem(positions, positionItems, i), prLayoutLengthPercent(0), &layer.positionX,
                &layer.positionY);
        }
        if (sizeItems.count != 0)
            sizeOf(r, cssListItem(sizes, sizeItems, i), layer);
        if (repeatItems.count != 0)
            repeatStyleOf(cssListItem(repeats, repeatItems, i), layer);
        if (attachmentItems.count != 0) {
            PrCssKeyword attachment = cssValueRunFirstKeyword(cssListItem(attachments, attachmentItems, i));
            if (attachment == PrCssKeyword_Fixed)
                layer.attachment = PrLayoutBackgroundAttachment_Fixed;
            else if (attachment == PrCssKeyword_Local)
                layer.attachment = PrLayoutBackgroundAttachment_Local;
            else
                layer.attachment = PrLayoutBackgroundAttachment_Scroll;
        }
        if (originItems.count != 0)
            layer.origin = backgroundBoxOf(cssListItem(origins, originItems, i), PrLayoutVisualBox_PaddingBox);
        if (clipItems.count != 0)
            layer.clip = clipOf(cssListItem(clips, clipItems, i));
        if (blendItems.count != 0)
            mixBlendOf(cssValueRunFirstKeyword(cssListItem(blends, blendItems, i)), &layer.blendMode, &layer.composite);
        r->backgroundLayers.push(layer);
    }
    for (uint32_t i = 0; i < r->backgroundLayers.count; ++i)
        pointImage(r, r->backgroundLayers.data[i], spans.data[i]);
    PrLayoutBackgroundIndex index =
        prLayoutBackgroundIntern(r->tree, r->backgroundLayers.data, r->backgroundLayers.count);
    releaseImageSources(r);
    return index;
}

// ---------------------------------------------------------------------------------------------------------------------
// Compositing

// Notes that the node being projected names a source of the references, so that it takes its sources again when what
// they draw may have changed.
void noteReferencing(PrCssPresentation* r) {
    const PrDomNode* node = r->projecting;
    if (node == nullptr)
        return;
    for (uint32_t i = 0; i < r->referencing.count; ++i) {
        if (r->referencing.data[i] == node)
            return;
    }
    r->referencing.push(node);
}

// Writes to `out` the source of the element of `kind` that `url` names in a property of the node being projected. The
// caller owns a reference to the source. Returns false if `url` names no such element. An element of an external
// document counts as none.
bool referenceOf(PrCssPresentation* r, PrStringView url, CssPresentationReferenceKind kind, PrLayoutSource* out) {
    *out = PrLayoutSource{};
    const PrDomNode* node = r->projecting;
    // A pseudo-element's URLs are its originating element's.
    while (node != nullptr && isPseudo(node))
        node = node->parent;
    const PrDomElement* element = node != nullptr ? domElementFromNode(node) : nullptr;
    if (element == nullptr || r->references == nullptr)
        return false;
    noteReferencing(r);
    return r->references->reference(r->references->context, element, url, kind, out);
}

// Releases the caller's reference to a source that referenceOf wrote, once the tree holds its own.
void releaseSource(const PrLayoutSource& source) {
    if (source.functions != nullptr && source.functions->release != nullptr)
        source.functions->release(source.context);
}

// Appends to `out` the items of a computed <filter-value-list>, `run`, with drop-shadow()'s color resolved in `colors`
// and each URL resolved to the filter element that it names, and appends each source to `sources`. Returns false, and
// appends nothing, if a URL names no filter element.
bool filterItemsOf(PrCssPresentation* r, CssValueRun run, const CssColorContext& colors, RawArray<PrLayoutFilter>& out,
        RawArray<PrLayoutSource>& sources) {
    RawArray<CssFilterFunction> functions;
    cssFilterFunctions(run, colors, &functions);
    uint32_t mark = out.count;
    uint32_t sourceMark = sources.count;
    bool found = true;
    for (uint32_t i = 0; i < functions.count && found; ++i) {
        PrLayoutFilter filter = functions.data[i].filter;
        if (filter.kind == PrLayoutFilterKind_Source) {
            found = referenceOf(r, functions.data[i].url, CssPresentationReferenceKind_Filter, &filter.source);
            if (!found)
                break;
            sources.push(filter.source);
        }
        out.push(filter);
    }
    functions.reset();
    if (!found) {
        while (sources.count > sourceMark) {
            releaseSource(sources.last());
            sources.pop();
        }
        out.resize(mark);
    }
    return found;
}

PrLayoutLength shapeLength(void* PR_NULLABLE context, CssValueRun run, CssShapeAxis) {
    return fixedLengthOf(static_cast<PrCssPresentation*>(context), run, prLayoutLengthPx(0));
}

// Returns an axis of a shape's center. An axis that the tree cannot hold is the center, the initial position of a
// circle's or an ellipse's center (css-shapes-1/#funcdef-basic-shape-circle).
PrLayoutLength shapePosition(void* PR_NULLABLE context, CssValueRun run, uint32_t index, uint32_t offset, CssShapeAxis) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(context);
    return positionComponentOf(r, run, index, offset, prLayoutLengthPercent(50));
}

// Returns the box that a <geometry-box> keyword names on a box with CSS layout (css-masking-1/#the-clip-path): fill-box
// is the content box, and stroke-box and view-box are the border box.
PrLayoutGeometryBox geometryBoxOf(PrCssKeyword keyword, PrLayoutGeometryBox fallback) {
    switch (keyword) {
        case PrCssKeyword_ContentBox:
        case PrCssKeyword_FillBox: return PrLayoutGeometryBox_ContentBox;
        case PrCssKeyword_PaddingBox: return PrLayoutGeometryBox_PaddingBox;
        case PrCssKeyword_MarginBox: return PrLayoutGeometryBox_MarginBox;
        case PrCssKeyword_BorderBox:
        case PrCssKeyword_StrokeBox:
        case PrCssKeyword_ViewBox: return PrLayoutGeometryBox_BorderBox;
        default: return fallback;
    }
}

// Returns the first <geometry-box> keyword among the top-level values of `run`, or PrCssKeyword_Count.
PrCssKeyword geometryKeywordOf(CssValueRun run) {
    for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
        const CssValueNode* value = &run.values[i];
        if (value->kind != PrCssValueKind_Keyword)
            continue;
        switch (cssValueKeyword(value)) {
            case PrCssKeyword_ContentBox:
            case PrCssKeyword_PaddingBox:
            case PrCssKeyword_BorderBox:
            case PrCssKeyword_MarginBox:
            case PrCssKeyword_FillBox:
            case PrCssKeyword_StrokeBox:
            case PrCssKeyword_ViewBox: return cssValueKeyword(value);
            default: break;
        }
    }
    return PrCssKeyword_Count;
}

// Sets the clip path of `c` from a computed clip-path (css-masking-1/#the-clip-path). A URL that names no clipPath, and
// a shape that the engine does not draw, clip nothing. Like any value but none, they still make the box a group.
void clipPathOf(PrCssPresentation* r, CssValueRun clip, PrLayoutCompositingStyle* c, RawArray<PrLayoutSource>& sources) {
    if (clip.count == 0 || cssValueRunFirstKeyword(clip) == PrCssKeyword_None)
        return;
    PrStringView url{};
    if (urlOf(clip, &url)) {
        c->clipKind = PrLayoutClipKind_Source;
        if (referenceOf(r, url, CssPresentationReferenceKind_ClipPath, &c->clipSource))
            sources.push(c->clipSource);
        return;
    }
    PrCssKeyword box = geometryKeywordOf(clip);
    c->clipKind = PrLayoutClipKind_Box;
    c->clipBox = geometryBoxOf(box, PrLayoutGeometryBox_BorderBox);
    for (uint32_t i = 0; i < clip.count; i += clip.values[i].next) {
        if (!cssIsBasicShape(clip, i))
            continue;
        r->shapePoints.clear();
        PrPath* path = prPathCreate();
        PrLayoutShape shape{};
        c->clipKind = PrLayoutClipKind_Source;
        if (cssShapeFromValue(clip, i, CssShapeLengths{shapeLength, shapePosition, r}, r->shapePoints, path, &shape)) {
            shape.points = r->shapePoints.data;
            shape.path = shape.kind == PrLayoutShapeKind_Path ? path : nullptr;
            c->clipKind = PrLayoutClipKind_Shape;
            c->clipShape = prLayoutShapeIntern(r->tree, &shape);
        }
        prPathDestroy(path);
        break;
    }
}

// Sets the corners of `decoration` from the computed border radii (css-backgrounds-3/#border-radius), each a horizontal
// radius and an optional vertical one, and the computed corner shapes (css-borders-4/#corner-shape).
void cornersOf(PrCssPresentation* r, const CssComputedStyle* style, PrLayoutDecorationStyle* decoration) {
    static const PrCssProperty kRadii[PrRectCorner_Count] = {
        PrCssProperty_BorderTopLeftRadius, PrCssProperty_BorderTopRightRadius, PrCssProperty_BorderBottomRightRadius,
        PrCssProperty_BorderBottomLeftRadius,
    };
    static const PrCssProperty kShapes[PrRectCorner_Count] = {
        PrCssProperty_CornerTopLeftShape, PrCssProperty_CornerTopRightShape, PrCssProperty_CornerBottomRightShape,
        PrCssProperty_CornerBottomLeftShape,
    };
    bool rounded = false;
    for (uint32_t corner = 0; corner < PrRectCorner_Count; ++corner) {
        CssValueRun run = cssComputedValue(style, kRadii[corner]);
        if (run.count == 0)
            continue;
        // A radius that layout cannot hold is 0, the initial value.
        uint32_t second = run.values[0].next;
        PrLayoutLength horizontal = fixedLengthOf(r, cssValueSubtree(run, 0), prLayoutLengthPx(0));
        decoration->radii[2 * corner] = horizontal;
        decoration->radii[2 * corner + 1] = horizontal;
        if (second < run.count)
            decoration->radii[2 * corner + 1] = fixedLengthOf(r, cssValueSubtree(run, second), prLayoutLengthPx(0));
        rounded = rounded || decoration->radii[2 * corner].bits != prLayoutLengthPx(0).bits ||
            decoration->radii[2 * corner + 1].bits != prLayoutLengthPx(0).bits;
    }
    // A shape matters only at a corner with a radius, so boxes with square corners share a group whatever their shapes.
    for (uint32_t corner = 0; rounded && corner < PrRectCorner_Count; ++corner)
        decoration->cornerShapes[corner] = float(cssCornerShapeParameter(cssComputedValue(style, kShapes[corner])));
}

// Sets the rectangle of `c` from a computed clip (css-masking-1/#clip-property): rect() with an edge or auto for each
// side, top, right, bottom and left.
void clipRectOf(PrCssPresentation* r, CssValueRun clip, PrLayoutCompositingStyle* c) {
    if (clip.count == 0 || clip.values[0].kind != PrCssValueKind_Function)
        return;
    uint32_t side = 0;
    for (uint32_t i = 1; i < clip.count && side < PrRectSide_Count; i += clip.values[i].next) {
        if (cssValueIsLiteral(&clip.values[i], ','))
            continue;
        c->clip[side++] = lengthOf(r, cssValueSubtree(clip, i), prLayoutLengthAuto());
    }
    c->clips = side == PrRectSide_Count;
}

// Returns the box that a keyword of `property`, mask-origin or mask-clip, names on a box with CSS layout. fill-box is
// the content box for mask-clip (css-masking-1/#the-mask-clip), and the initial value, the border box, for mask-origin
// (css-masking-1/#the-mask-origin). stroke-box and view-box are the border box for both.
PrLayoutVisualBox maskBoxOf(CssValueRun run, PrCssProperty property) {
    switch (cssValueRunFirstKeyword(run)) {
        case PrCssKeyword_ContentBox: return PrLayoutVisualBox_ContentBox;
        case PrCssKeyword_FillBox:
            if (property == PrCssProperty_MaskClip)
                return PrLayoutVisualBox_ContentBox;
            return PrLayoutVisualBox_BorderBox;
        case PrCssKeyword_PaddingBox: return PrLayoutVisualBox_PaddingBox;
        default: return PrLayoutVisualBox_BorderBox;
    }
}

// Sets the sides of a mask border's width or outset from a computed value of one to four sides, each a length, a
// percentage, a number or auto (css-backgrounds-3/#border-image-width).
void borderSidesOf(PrCssPresentation* r, CssValueRun run, PrLayoutBorderImageKind* kinds, PrLayoutLength* lengths,
        float* numbers) {
    uint32_t items[4] = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < run.count && count < 4; i += run.values[i].next)
        items[count++] = i;
    if (count == 0)
        return;
    if (count < 2)
        items[1] = items[0];
    if (count < 3)
        items[2] = items[0];
    if (count < 4)
        items[3] = items[1];
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        const CssValueNode* value = &run.values[items[side]];
        if (value->kind == PrCssValueKind_Keyword) {
            kinds[side] = PrLayoutBorderImageKind_Auto;
        } else if (value->kind == PrCssValueKind_Number || value->kind == PrCssValueKind_Integer) {
            kinds[side] = PrLayoutBorderImageKind_Number;
            numbers[side] = float(value->number);
        } else {
            kinds[side] = PrLayoutBorderImageKind_Length;
            lengths[side] = fixedLengthOf(r, cssValueSubtree(run, items[side]), prLayoutLengthPx(0));
        }
    }
}

PrDrawSliceMode sliceModeOf(PrCssKeyword keyword) {
    switch (keyword) {
        case PrCssKeyword_Repeat: return PrDrawSliceMode_Repeat;
        case PrCssKeyword_Round: return PrDrawSliceMode_Round;
        case PrCssKeyword_Space: return PrDrawSliceMode_Space;
        default: return PrDrawSliceMode_Stretch;
    }
}

// Sets `border` from the computed mask border properties (css-masking-1/#mask-borders). A border whose image cannot be
// displayed masks nothing.
void maskBorderOf(PrCssPresentation* r, const CssComputedStyle* style, const ColorTarget& target,
        CssPresentationImageDrawing drawing, PrLayoutMaskBorder* border, CssPresentationImageSpans* spans) {
    CssValueRun source = cssComputedValue(style, PrCssProperty_MaskBorderSource);
    if (source.count == 0 || cssValueRunFirstKeyword(source) == PrCssKeyword_None)
        return;
    if (!imageLayerOf(r, source, target, drawing, border->image, spans)) {
        border->image.kind = PrLayoutImageKind_None;
        border->image.filterCount = 0;
        return;
    }
    CssValueRun slice = cssComputedValue(style, PrCssProperty_MaskBorderSlice);
    uint32_t items[4] = {};
    uint32_t count = 0;
    for (uint32_t i = 0; i < slice.count; i += slice.values[i].next) {
        if (cssValueIsKeyword(&slice.values[i], PrCssKeyword_Fill))
            border->fill = true;
        else if (count < 4)
            items[count++] = i;
    }
    if (count != 0) {
        if (count < 2)
            items[1] = items[0];
        if (count < 3)
            items[2] = items[0];
        if (count < 4)
            items[3] = items[1];
        // A number is pixels of the image, and a percentage is of its size.
        for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
            const CssValueNode* value = &slice.values[items[side]];
            if (value->kind == PrCssValueKind_Percentage)
                border->slice[side] = prLayoutLengthPercent(float(value->number));
            else
                border->slice[side] = prLayoutLengthPx(float(value->number));
        }
    }
    borderSidesOf(r, cssComputedValue(style, PrCssProperty_MaskBorderWidth), border->widthKind, border->width,
        border->widthNumber);
    borderSidesOf(r, cssComputedValue(style, PrCssProperty_MaskBorderOutset), border->outsetKind, border->outset,
        border->outsetNumber);
    CssValueRun repeat = cssComputedValue(style, PrCssProperty_MaskBorderRepeat);
    if (repeat.count != 0) {
        border->horizontal = sliceModeOf(cssValueKeyword(repeat.values));
        uint32_t second = repeat.values[0].next;
        if (second < repeat.count)
            border->vertical = sliceModeOf(cssValueKeyword(&repeat.values[second]));
        else
            border->vertical = border->horizontal;
    }
    bool luminance = cssComputedFirstKeyword(style, PrCssProperty_MaskBorderMode) == PrCssKeyword_Luminance;
    border->mode = luminance ? PrDrawMaskMode_Luminance : PrDrawMaskMode_Alpha;
}

// Returns the mask of a computed style, interned by the tree (css-masking-1/#positioned-masks): a layer for each item
// of mask-image, which takes the same item of each other mask list property, and the mask border. A layer of none is
// transparent. A layer that references no mask element, or whose image cannot be displayed, is left out, so that it
// masks nothing.
PrLayoutMaskIndex maskOf(PrCssPresentation* r, const CssComputedStyle* style, const ColorTarget& target,
        RawArray<PrLayoutSource>& sources) {
    PrLayoutMask mask{.border = prLayoutMaskBorderDefault()};
    CssPresentationImageDrawing drawing = imageDrawingOf(r, style);
    r->maskLayers.clear();
    r->maskSpans.clear();
    clearImages(r);
    CssValueRun images = cssComputedValue(style, PrCssProperty_MaskImage);
    if (!hasNoImages(images)) {
        CssValueRun modes = cssComputedValue(style, PrCssProperty_MaskMode);
        CssValueRun repeats = cssComputedValue(style, PrCssProperty_MaskRepeat);
        CssValueRun positions = cssComputedValue(style, PrCssProperty_MaskPosition);
        CssValueRun sizes = cssComputedValue(style, PrCssProperty_MaskSize);
        CssValueRun origins = cssComputedValue(style, PrCssProperty_MaskOrigin);
        CssValueRun clips = cssComputedValue(style, PrCssProperty_MaskClip);
        CssValueRun composites = cssComputedValue(style, PrCssProperty_MaskComposite);
        CssListItems imageItems = cssListItems(images);
        auto itemOf = [](CssValueRun run, uint32_t i) {
            CssListItems items = cssListItems(run);
            return items.count != 0 ? cssListItem(run, items, i) : CssValueRun{run.values, 0, run.text};
        };
        for (uint32_t i = 0; i < imageItems.count; ++i) {
            PrLayoutMaskLayer layer = prLayoutMaskLayerDefault();
            CssValueRun image = schemeImageOf(cssListItem(images, imageItems, i), target);
            CssPresentationImageSpans spans = imageSpansOf(r);
            PrStringView url{};
            bool fragment = image.count != 0 && urlOf(image, &url) && url.size != 0 && url.data[0] == '#';
            if (fragment) {
                if (!referenceOf(r, url, CssPresentationReferenceKind_Mask, &layer.source))
                    continue;
                sources.push(layer.source);
            } else if (cssValueRunFirstKeyword(image) != PrCssKeyword_None &&
                    !imageLayerOf(r, image, target, drawing, layer.image, &spans)) {
                continue;
            }
            PrCssKeyword mode = cssValueRunFirstKeyword(itemOf(modes, i));
            if (mode == PrCssKeyword_Alpha)
                layer.mode = PrLayoutMaskMode_Alpha;
            else if (mode == PrCssKeyword_Luminance)
                layer.mode = PrLayoutMaskMode_Luminance;
            else
                layer.mode = PrLayoutMaskMode_MatchSource;
            CssValueRun repeat = itemOf(repeats, i);
            if (repeat.count != 0)
                repeatStyleOf(repeat, layer.image);
            CssValueRun position = itemOf(positions, i);
            if (position.count != 0)
                positionOf(r, position, prLayoutLengthPercent(0), &layer.image.positionX, &layer.image.positionY);
            CssValueRun size = itemOf(sizes, i);
            if (size.count != 0)
                sizeOf(r, size, layer.image);
            CssValueRun origin = itemOf(origins, i);
            if (origin.count != 0)
                layer.image.origin = maskBoxOf(origin, PrCssProperty_MaskOrigin);
            CssValueRun clip = itemOf(clips, i);
            if (clip.count != 0) {
                layer.unclipped = cssValueRunFirstKeyword(clip) == PrCssKeyword_NoClip;
                layer.image.clip = maskBoxOf(clip, PrCssProperty_MaskClip);
            }
            CssValueRun composite = itemOf(composites, i);
            if (composite.count != 0)
                layer.composite = cssMaskCompositeOperator(cssValueRunFirstKeyword(composite));
            r->maskLayers.push(layer);
            r->maskSpans.push(spans);
        }
    }
    // Every image of the mask is resolved before any is pointed into the scratch arrays, which move as they grow.
    CssPresentationImageSpans borderSpans = imageSpansOf(r);
    maskBorderOf(r, style, target, drawing, &mask.border, &borderSpans);
    for (uint32_t i = 0; i < r->maskLayers.count; ++i)
        pointImage(r, r->maskLayers.data[i].image, r->maskSpans.data[i]);
    mask.layerCount = r->maskLayers.count;
    mask.layers = r->maskLayers.count != 0 ? r->maskLayers.data : nullptr;
    pointImage(r, mask.border.image, borderSpans);
    PrLayoutMaskIndex index = prLayoutMaskIntern(r->tree, &mask);
    releaseImageSources(r);
    return index;
}

// Returns the shadows of a computed style's box-shadow longhands, from the top shadow down, interned by the tree
// (css-borders-4/#box-shadow). box-shadow-offset is the coordinating list's base: each of its items is a shadow, or
// none, and each other longhand's list repeats to its length (css-values-4/#linked-properties). A single offset length
// is both offsets. A shadow's color is the current color unless it names one.
PrLayoutShadowIndex shadowsOf(PrCssPresentation* r, const CssComputedStyle* style, const ColorTarget& target) {
    CssValueRun offsets = cssComputedValue(style, PrCssProperty_BoxShadowOffset);
    if (offsets.count == 0)
        return kPrLayoutShadowNone;
    CssValueRun colors = cssComputedValue(style, PrCssProperty_BoxShadowColor);
    CssValueRun blurs = cssComputedValue(style, PrCssProperty_BoxShadowBlur);
    CssValueRun spreads = cssComputedValue(style, PrCssProperty_BoxShadowSpread);
    CssValueRun positions = cssComputedValue(style, PrCssProperty_BoxShadowPosition);
    // Returns item `i` of a list, repeated to the base's length, or an empty run for an empty list.
    auto itemOf = [](CssValueRun run, uint32_t i) {
        CssListItems items = cssListItems(run);
        return items.count != 0 ? cssListItem(run, items, i % items.count) : CssValueRun{run.values, 0, run.text};
    };
    auto pxAt = [](CssValueRun item) {
        double px = 0;
        return item.count != 0 && cssResolveLength(item, 0, 0, &px) ? float(px) : 0.0f;
    };
    r->shadows.clear();
    CssListItems items = cssListItems(offsets);
    for (uint32_t i = 0; i < items.count; ++i) {
        CssValueRun offset = cssListItem(offsets, items, i);
        if (offset.count == 0 || cssValueRunFirstKeyword(offset) == PrCssKeyword_None)
            continue;
        // An offset that does not resolve is zero, and keeps its place.
        float lengths[2] = {0, 0};
        uint32_t count = 0;
        for (uint32_t k = 0; k < offset.count && count < 2; k += offset.values[k].next)
            lengths[count++] = pxAt(cssValueSubtree(offset, k));
        if (count == 1)
            lengths[1] = lengths[0];
        PrColor color = target.context.current;
        CssValueRun named = itemOf(colors, i);
        if (named.count != 0)
            cssResolveColor(named, 0, target.context, &color);
        if (target.cap > 0)
            color = prColorLimit(color, target.cap);
        r->shadows.push(PrLayoutShadow{
            .offset = PrVec2{lengths[0], lengths[1]},
            .blur = prF32Max(pxAt(itemOf(blurs, i)), 0),
            .spread = pxAt(itemOf(spreads, i)),
            .color = prColor16FromColor(color),
            .inset = cssValueRunFirstKeyword(itemOf(positions, i)) == PrCssKeyword_Inset,
        });
    }
    return prLayoutShadowIntern(r->tree, r->shadows.data, r->shadows.count);
}

// Returns the filter list of a computed filter or backdrop-filter, interned by the tree
// (filter-effects-1/#FilterProperty). If a URL names no filter element, the whole list is ignored and filters nothing,
// though the box keeps its group.
PrLayoutFilterIndex filterListOf(PrCssPresentation* r, CssValueRun run, const CssColorContext& colors,
        RawArray<PrLayoutSource>& sources) {
    if (run.count == 0 || cssValueRunFirstKeyword(run) == PrCssKeyword_None)
        return kPrLayoutFilterNone;
    r->filters.clear();
    filterItemsOf(r, run, colors, r->filters, sources);
    // A list that filters nothing, because a URL names no filter element or the engine draws none of its functions,
    // still filters, as the identity.
    if (r->filters.count == 0)
        r->filters.push(PrLayoutFilter{.kind = PrLayoutFilterKind_Source});
    return prLayoutFilterIntern(r->tree, r->filters.data, r->filters.count);
}

// Returns the compositing group of a computed style (css-masking-1, filter-effects-1, filter-effects-2, compositing-1),
// interned by the tree, and sets `filtered` if its filter or backdrop filter is not none, or `will` names either. The
// default group is index 0, which most styles take without reading the properties.
PrLayoutGroupIndex compositingOf(PrCssPresentation* r, const CssComputedStyle* style, const ColorTarget& target,
        CssWillChangeFlags will, bool* filtered) {
    *filtered = (will & CssWillChangeFlag_Filters) != 0;
    const CssWillChangeFlags backdropRoots =
        CssWillChangeFlag_Composites | CssWillChangeFlag_Filters | CssWillChangeFlag_Groups;
    bool initial = style->groups[CssStyleGroup_Compositing] == r->styles.initial[CssStyleGroup_Compositing];
    if (initial && (will & backdropRoots) == 0)
        return 0;
    // A view-transition-name other than none makes the box a backdrop root, and therefore a stacking context
    // (css-view-transitions-1/#named-and-transitioning). The initial group's name is none.
    bool named = false;
    if (!initial) {
        CssValueRun name = cssComputedValue(style, PrCssProperty_ViewTransitionName);
        named = name.count != 0 && cssValueRunFirstKeyword(name) != PrCssKeyword_None;
    }
    bool backdropRoot = (will & backdropRoots) != 0 || named;
    RawArray<PrLayoutSource> sources;
    PrLayoutCompositingStyle c = prLayoutCompositingStyleDefault();
    clipPathOf(r, cssComputedValue(style, PrCssProperty_ClipPath), &c, sources);
    clipRectOf(r, cssComputedValue(style, PrCssProperty_Clip), &c);
    c.mask = maskOf(r, style, target, sources);
    CssValueRun filter = cssComputedValue(style, PrCssProperty_Filter);
    CssValueRun backdrop = cssComputedValue(style, PrCssProperty_BackdropFilter);
    c.filter = filterListOf(r, filter, target.context, sources);
    c.backdrop = filterListOf(r, backdrop, target.context, sources);
    *filtered = *filtered || c.filter != kPrLayoutFilterNone || c.backdrop != kPrLayoutFilterNone;
    c.backdropRoot = backdropRoot;
    mixBlendOf(cssComputedFirstKeyword(style, PrCssProperty_MixBlendMode), &c.blendMode, &c.composite);
    c.isolated = cssComputedFirstKeyword(style, PrCssProperty_Isolation) == PrCssKeyword_Isolate;
    PrLayoutGroupIndex index = prLayoutCompositingStyleIntern(r->tree, &c);
    for (uint32_t i = 0; i < sources.count; ++i)
        releaseSource(sources.data[i]);
    sources.reset();
    return index;
}

// Returns the px that letter-spacing or word-spacing computes to in `style`: a length, or a percentage of the font size
// (css-text-4/#letter-spacing-property, css-text-4/#word-spacing-property).
float spacingOf(const CssComputedStyle* style, PrCssProperty property) {
    double px = 0;
    return cssResolveLength(cssComputedValue(style, property), 0, cssStyleFontSize(style), &px) ? float(px) : 0;
}

// Returns what the font properties of `style`, whose typography group is not the initial one, ask of shaping, as that
// group gives it (CssPresentation::featureSets), or null for the shaper's defaults. The presentation holds the
// reference.
const PrTextFeatureSet* PR_NULLABLE featureSetOf(PrCssPresentation* r, const CssComputedStyle* style) {
    const CssStyleValues* group = style->groups[CssStyleGroup_Typography];
    uint32_t hash = KeyIndex::hashOf(uint64_t(reinterpret_cast<uintptr_t>(group)));
    uint32_t at = r->featureSetIndex.find(hash, [&](uint32_t i) { return r->featureSets.data[i].group == group; });
    if (at != kHashMissing)
        return r->featureSets.data[at].set;
    cssStyleValuesRetain(group);
    r->featureSetIndex.insert(hash, r->featureSets.count);
    r->featureSets.push(CssPresentationFeatures{group, cssFontFeatureSet(style)});
    return r->featureSets.last().set;
}

// Returns the layout record that a computed style projects onto in `presentation`, including what the element's
// animations require of its box (`animated`). Sets `readsOutside` if a color resolved for the display's headroom or the
// user's preferred scheme.
PrLayoutStyleIndex project(PrCssPresentation* r, const CssComputedStyle* style, const Presentation& presentation,
        CssAnimateSideEffects animated, bool* readsOutside) {

    PrLayoutStyle record = prLayoutStyleDefault();

    PrLayoutFontStyle font = prLayoutFontStyleDefault();
    font.font = textFontOf(r, style);
    // A length is rounded to the nearest unit. A number is multiplied by the font size in layout, and the result is
    // floored there. A length that does not resolve is normal, the initial value.
    CssValueRun lineHeight = cssComputedValue(style, PrCssProperty_LineHeight);
    double lineHeightPx = 0;
    if (lineHeight.count == 1 && (lineHeight.values[0].kind == PrCssValueKind_Number ||
            lineHeight.values[0].kind == PrCssValueKind_Integer))
        font.lineHeight = prLayoutLineHeightNumber(float(lineHeight.values[0].number));
    else if (cssResolveLength(lineHeight, 0, 0, &lineHeightPx))
        font.lineHeight = prLayoutLineHeightUnits(prLayoutUnitFromPxRoundDouble(lineHeightPx));
    const CssComputedStyle* flow = presentation.flow != nullptr ? presentation.flow : style;
    font.writingMode = writingModeOf(cssComputedValue(flow, PrCssProperty_WritingMode));
    bool rtl = cssComputedFirstKeyword(flow, PrCssProperty_Direction) == PrCssKeyword_Rtl;
    font.direction = rtl ? PrTextDirection_Rtl : PrTextDirection_Ltr;
    font.textOrientation = textOrientationOf(cssComputedValue(style, PrCssProperty_TextOrientation));
    font.dominantBaseline = dominantBaselineOf(cssComputedValue(style, PrCssProperty_DominantBaseline));
    font.whiteSpaceCollapse = whiteSpaceCollapseOf(cssComputedValue(style, PrCssProperty_WhiteSpaceCollapse));
    bool nowrap = cssComputedFirstKeyword(style, PrCssProperty_TextWrapMode) == PrCssKeyword_Nowrap;
    font.textWrapMode = nowrap ? PrLayoutTextWrapMode_Nowrap : PrLayoutTextWrapMode_Wrap;
    font.textWrapStyle = textWrapStyleOf(cssComputedFirstKeyword(style, PrCssProperty_TextWrapStyle));
    if (!presentation.marker) {
        setTextIndent(r, font, cssComputedValue(style, PrCssProperty_TextIndent));
        font.textAlign = textAlignOf(cssComputedValue(style, PrCssProperty_TextAlignAll));
        font.textAlignLast = textAlignOf(cssComputedValue(style, PrCssProperty_TextAlignLast));
    }
    font.textJustify = textJustifyOf(cssComputedValue(style, PrCssProperty_TextJustify));
    font.textTransform = textTransformOf(cssComputedValue(style, PrCssProperty_TextTransform));
    font.letterSpacing = spacingOf(style, PrCssProperty_LetterSpacing);
    font.wordSpacing = spacingOf(style, PrCssProperty_WordSpacing);
    // Text that declares no typography properties, as most text does, has no font features and no tailoring of line
    // breaks.
    bool typography = style->groups[CssStyleGroup_Typography] != r->styles.initial[CssStyleGroup_Typography];
    if (typography)
        font.features = featureSetOf(r, style);
    // The math state that math layout reads. Its math-depth also selects the script forms of the font for text
    // (mathml-core/#the-math-script-level-property).
    CssValueRun depth = cssComputedValue(style, PrCssProperty_MathDepth);
    if (depth.count == 1 && cssValueIsNumeric(depth.values[0].kind) && depth.values[0].number > 0)
        font.mathDepth = depth.values[0].number < 255 ? uint8_t(depth.values[0].number) : uint8_t(255);
    if (cssComputedFirstKeyword(style, PrCssProperty_MathStyle) == PrCssKeyword_Compact)
        font.mathFlags |= PrLayoutMathFlag_CompactStyle;
    if (cssComputedFirstKeyword(style, PrCssProperty_MathShift) == PrCssKeyword_Compact)
        font.mathFlags |= PrLayoutMathFlag_CompactShift;
    if (typography) {
        PrTextBreakStyle breaks = cssTextBreakStyle(style);
        font.wordBreak = breaks.wordBreak;
        font.overflowWrap = breaks.overflowWrap;
        font.orphans = linesOf(cssComputedValue(style, PrCssProperty_Orphans));
        font.widows = linesOf(cssComputedValue(style, PrCssProperty_Widows));
        font.hyphens = hyphensOf(cssComputedValue(style, PrCssProperty_Hyphens));
        font.hyphenLimits = hyphenLimitsOf(cssComputedValue(style, PrCssProperty_HyphenateLimitChars));
        font.hyphenateLimitLines = hyphenateLinesOf(cssComputedValue(style, PrCssProperty_HyphenateLimitLines));
        font.hyphenateLimitLast = hyphenateLastOf(cssComputedValue(style, PrCssProperty_HyphenateLimitLast));
        font.hyphenateLimitZone =
            fixedLengthOf(r, cssComputedValue(style, PrCssProperty_HyphenateLimitZone), prLayoutLengthPx(0));
        font.hyphenateCharacter = hyphenateCharacterOf(r, cssComputedValue(style, PrCssProperty_HyphenateCharacter));
        font.blockEllipsis = blockEllipsisOf(r, cssComputedValue(style, PrCssProperty_BlockEllipsis));
    }
    record.groups[PrLayoutGroup_Font] = prLayoutFontStyleIntern(r->tree, &font);

    // Colors resolve for the headroom that the element's dynamic-range-limit allows, and are capped at it if it is
    // below the display's. Only an element with such a limit pays for the cap.
    float cap = 0;
    float allowed = rangeCapOf(r, style, &cap, readsOutside);
    auto capped = [&](PrColor c) { return cap > 0 ? prColorLimit(c, cap) : c; };
    CssColorEnvironment environment = colorEnvironmentOf(r, allowed, readsOutside);
    CssColorContext colors = cssStyleColorContext(style, environment);
    colors.current = capped(colors.current);
    PrColor currentColor = colors.current;
    PrLayoutColorStyle color = prLayoutColorStyleDefault();
    color.color = prColor16FromColor(currentColor);
    bool visible = cssComputedFirstKeyword(style, PrCssProperty_Visibility) == PrCssKeyword_Visible;
    color.visibility = visible ? PrLayoutVisibility_Visible : PrLayoutVisibility_Hidden;
    bool hideCells = cssComputedFirstKeyword(style, PrCssProperty_EmptyCells) == PrCssKeyword_Hide;
    color.emptyCells = hideCells ? PrLayoutEmptyCells_Hide : PrLayoutEmptyCells_Show;
    // On a CSS box, SVG's values of pointer-events take the pointer as auto does. A replaced element whose
    // pointer-events is none still lets the content that it draws take the pointer. The descendants of an outermost svg
    // element may take it, as the descendants of a CSS box may (SVG2/interact.html#PointerEventsProp). An inert box,
    // with what it draws, hit tests as if its pointer-events were none (html/#inert-subtrees).
    bool inert = cssComputedFirstKeyword(style, PrCssProperty_Interactivity) == PrCssKeyword_Inert;
    bool none = cssComputedFirstKeyword(style, PrCssProperty_PointerEvents) == PrCssKeyword_None;
    if (inert)
        color.pointerEvents = PrLayoutPointerEvents_None;
    else if (!none)
        color.pointerEvents = PrLayoutPointerEvents_Auto;
    else if (presentation.replaced)
        color.pointerEvents = PrLayoutPointerEvents_Content;
    else
        color.pointerEvents = PrLayoutPointerEvents_None;
    color.wheelEvents = presentation.waitsForWheel ? PrLayoutWheelEvents_Blocking : PrLayoutWheelEvents_Passive;
    record.groups[PrLayoutGroup_Color] = prLayoutColorStyleIntern(r->tree, &color);

    PrLayoutBoxStyle box = prLayoutBoxStyleDefault();
    box.display = displayOf(cssComputedValue(style, PrCssProperty_Display));
    // A legacy box whose children are not its items lays out as flow (cssBoxFlowsLegacyBox).
    if (box.display == PrLayoutDisplay_Flex || box.display == PrLayoutDisplay_InlineFlex) {
        PrCssKeyword display = cssComputedFirstKeyword(style, PrCssProperty_Display);
        bool legacy = display == PrCssKeyword_WebkitBox || display == PrCssKeyword_WebkitInlineBox;
        if (legacy && (style->flags & CssStyleFlag_ChildrenAreLegacyItems) == 0)
            box.display = display == PrCssKeyword_WebkitBox ? PrLayoutDisplay_Block : PrLayoutDisplay_InlineBlock;
    }
    bool borderBox = cssComputedFirstKeyword(style, PrCssProperty_BoxSizing) == PrCssKeyword_BorderBox;
    box.boxSizing = borderBox ? PrLayoutBoxSizing_BorderBox : PrLayoutBoxSizing_ContentBox;
    box.position = positionOf(cssComputedValue(style, PrCssProperty_Position));
    box.staticInline = (style->flags & CssStyleFlag_StaticInline) != 0;
    setContinue(box, style);
    box.floating = floatOf(cssComputedValue(style, PrCssProperty_Float));
    box.clear = clearOf(cssComputedValue(style, PrCssProperty_Clear));
    box.baselineShift = baselineShiftOf(r, cssComputedValue(style, PrCssProperty_BaselineShift));
    box.alignmentBaseline = alignmentBaselineOf(cssComputedValue(style, PrCssProperty_AlignmentBaseline));
    box.baselineSource = baselineSourceOf(cssComputedValue(style, PrCssProperty_BaselineSource));
    const CssComputedStyle* bidi = presentation.bidi != nullptr ? presentation.bidi : style;
    box.unicodeBidi = unicodeBidiOf(cssComputedValue(bidi, PrCssProperty_UnicodeBidi));

    // A size that layout cannot hold is the initial value: auto, or none for a maximum.
    box.width = lengthOf(r, cssComputedValue(style, PrCssProperty_Width), prLayoutLengthAuto());
    box.height = lengthOf(r, cssComputedValue(style, PrCssProperty_Height), prLayoutLengthAuto());
    if (presentation.fillsViewport && box.width.bits == prLayoutLengthAuto().bits)
        box.width = prLayoutLengthPercent(100);
    if (presentation.fillsViewport && box.height.bits == prLayoutLengthAuto().bits)
        box.height = prLayoutLengthPercent(100);
    box.minWidth = lengthOf(r, cssComputedValue(style, PrCssProperty_MinWidth), prLayoutLengthAuto());
    box.minHeight = lengthOf(r, cssComputedValue(style, PrCssProperty_MinHeight), prLayoutLengthAuto());
    // An item of a legacy box has no automatic minimum size (compat/#css-property-mappings): its used minimum is zero,
    // though it computes to auto.
    if ((style->flags & CssStyleFlag_LegacyItem) != 0 && box.minWidth.bits == prLayoutLengthAuto().bits)
        box.minWidth = prLayoutLengthPx(0);
    if ((style->flags & CssStyleFlag_LegacyItem) != 0 && box.minHeight.bits == prLayoutLengthAuto().bits)
        box.minHeight = prLayoutLengthPx(0);
    box.maxWidth = lengthOf(r, cssComputedValue(style, PrCssProperty_MaxWidth), prLayoutLengthNone());
    box.maxHeight = lengthOf(r, cssComputedValue(style, PrCssProperty_MaxHeight), prLayoutLengthNone());

    const PrCssProperty insets[] = {PrCssProperty_Top, PrCssProperty_Right, PrCssProperty_Bottom, PrCssProperty_Left};
    const PrCssProperty borderColors[] = {
        PrCssProperty_BorderTopColor, PrCssProperty_BorderRightColor,
        PrCssProperty_BorderBottomColor, PrCssProperty_BorderLeftColor,
    };
    // A length that layout cannot hold is the initial value: 0 for a margin or a padding, and auto for an inset. Such a
    // margin is never auto, which would take free space.
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        box.margin[side] = lengthOf(r, cssComputedValue(style, kMargins[side]), prLayoutLengthPx(0));
        box.padding[side] = fixedLengthOf(r, cssComputedValue(style, kPaddings[side]), prLayoutLengthPx(0));
        box.inset[side] = lengthOf(r, cssComputedValue(style, insets[side]), prLayoutLengthAuto());
        double border = borderStyled(style, side) ? pxOf(cssComputedValue(style, kBorderWidths[side])) : 0;
        box.border[side] = prLayoutUnitFromPxDouble(border);
    }
    const CssComputedStyle* overflow = presentation.overflow != nullptr ? presentation.overflow : style;
    box.overflowX = overflowOf(cssComputedValue(overflow, PrCssProperty_OverflowX));
    box.overflowY = overflowOf(cssComputedValue(overflow, PrCssProperty_OverflowY));
    if (presentation.dropOverflow) {
        box.overflowX = PrLayoutOverflow_Visible;
        box.overflowY = PrLayoutOverflow_Visible;
    }
    // The root's own overscroll behavior is the viewport's, whichever element's overflow the viewport takes.
    box.textOverflow = textOverflowOf(cssComputedValue(style, PrCssProperty_TextOverflow));
    box.overscrollX = overscrollOf(cssComputedValue(style, PrCssProperty_OverscrollBehaviorX));
    box.overscrollY = overscrollOf(cssComputedValue(style, PrCssProperty_OverscrollBehaviorY));
    // The root's scrollbar width and gutter are the viewport's too (css-scrollbars-1/#scrollbar-width).
    PrCssKeyword width = cssComputedFirstKeyword(style, PrCssProperty_ScrollbarWidth);
    if (width == PrCssKeyword_Thin)
        box.scrollbarWidth = PrLayoutScrollbarWidth_Thin;
    else if (width == PrCssKeyword_None)
        box.scrollbarWidth = PrLayoutScrollbarWidth_None;
    CssValueRun gutter = cssComputedValue(style, PrCssProperty_ScrollbarGutter);
    for (uint32_t i = 0; i < gutter.count; ++i) {
        if (gutter.values[i].kind != PrCssValueKind_Keyword)
            continue;
        PrCssKeyword keyword = cssValueKeyword(&gutter.values[i]);
        if (keyword == PrCssKeyword_Stable && box.scrollbarGutter == PrLayoutScrollbarGutter_Auto)
            box.scrollbarGutter = PrLayoutScrollbarGutter_Stable;
        else if (keyword == PrCssKeyword_BothEdges)
            box.scrollbarGutter = PrLayoutScrollbarGutter_StableBothEdges;
    }
    // Layout reads whether the box has a transform. Only compositing reads its matrix. Most elements have no transform,
    // and skip making the function list.
    CssValueRun transforms[4] = {
        cssComputedValue(style, PrCssProperty_Translate), cssComputedValue(style, PrCssProperty_Rotate),
        cssComputedValue(style, PrCssProperty_Scale), cssComputedValue(style, PrCssProperty_Transform),
    };
    bool anyTransform = false;
    for (CssValueRun run : transforms)
        anyTransform = anyTransform || cssValueRunFirstKeyword(run) != PrCssKeyword_None;
    // A perspective makes a containing block for all descendants, as a transform does
    // (css-transforms-2/#perspective-property). A length that does not resolve is none, the initial value.
    double perspectivePx = 0;
    bool perspectives = cssResolveLength(cssComputedValue(style, PrCssProperty_Perspective), 0, 0, &perspectivePx);
    CssWillChangeFlags will = cssWillChangeFromValue(cssComputedValue(style, PrCssProperty_WillChange)) | animated.will;
    box.transformed = perspectives || (will & CssWillChangeFlag_Transforms) != 0;
    bool layer = animated.layer || (will & CssWillChangeFlag_Composites) != 0;
    PrLayoutTransform transform = prLayoutTransformIdentity();
    if (anyTransform) {
        PrLayoutTransformList functions =
            cssTransformFunctions(transforms[0], transforms[1], transforms[2], transforms[3]);
        box.transformed = box.transformed || functions.count != 0;
        // A translation by a percentage before a perspective counts as zero (prLayoutTransformListTransform).
        transform = prLayoutTransformListTransform(&functions);
    }
    // Layout reads whether the box's z-index is auto. Only painting reads its integer. If will-change names z-index, a
    // box whose z-index is auto is given stack level 0. It paints in the same place as auto, but it makes a stacking
    // context wherever z-index applies.
    CssValueRun zIndex = cssComputedValue(style, PrCssProperty_ZIndex);
    bool leveled = zIndex.count == 1 && zIndex.values[0].kind == PrCssValueKind_Integer;
    box.zIndexed = leveled || (will & CssWillChangeFlag_Levels) != 0;
    // Layout decides where the effects of containment apply, including those that will-change asks for when it names
    // contain (PrLayoutHeldBoxes_All).
    box.stacks = (will & (CssWillChangeFlag_Positions | CssWillChangeFlag_Isolates)) != 0;
    if ((will & CssWillChangeFlag_Contains) != 0)
        box.holds = PrLayoutHeldBoxes_All;
    else if ((will & CssWillChangeFlag_Positions) != 0)
        box.holds = PrLayoutHeldBoxes_Absolute;
    // Layout reads whether the box's visibility is collapse. Painting reads whether it is visible.
    box.collapsed = cssComputedFirstKeyword(style, PrCssProperty_Visibility) == PrCssKeyword_Collapse;
    bool unanchored = cssComputedFirstKeyword(style, PrCssProperty_OverflowAnchor) == PrCssKeyword_None;
    box.overflowAnchor = unanchored ? PrLayoutOverflowAnchor_None : PrLayoutOverflowAnchor_Auto;
    aspectRatioOf(cssComputedValue(style, PrCssProperty_AspectRatio), box);
    // content-visibility: hidden skips the element's contents, which applies size containment
    // (css-contain-2/#content-visibility). A foreignObject's box, which SVG places, is no size query container: SVG's
    // layout sizes it (queryContainable).
    CssValueRun contain = cssComputedValue(style, PrCssProperty_Contain);
    CssValueRun containerType =
        presentation.placed ? CssValueRun{} : cssComputedValue(style, PrCssProperty_ContainerType);
    PrCssKeyword visibility = cssComputedFirstKeyword(style, PrCssProperty_ContentVisibility);
    bool hidden = visibility == PrCssKeyword_Hidden;
    box.containInline = containsInline(contain) || containsInline(containerType) || hidden;
    box.containBlock = containsSize(contain) || containsSize(containerType) || hidden;
    // contain: layout and contain: paint, and the content and strict values that include them, give layout and paint
    // containment, as does any content-visibility other than visible (css-contain-2/#contain-property,
    // css-contain-2/#content-visibility). Layout decides where they apply, and clips the content of a box with paint
    // containment (css-contain-2/#containment-paint).
    bool skips = visibility != PrCssKeyword_Visible;
    box.containLayout = skips || hasKeyword(contain, PrCssKeyword_Layout) || hasKeyword(contain, PrCssKeyword_Content) ||
        hasKeyword(contain, PrCssKeyword_Strict);
    box.containPaint = skips || hasKeyword(contain, PrCssKeyword_Paint) || hasKeyword(contain, PrCssKeyword_Content) ||
        hasKeyword(contain, PrCssKeyword_Strict);
    PrCssKeyword container = cssValueRunFirstKeyword(containerType);
    if (container == PrCssKeyword_Size)
        box.containerType = PrLayoutContainerType_Size;
    else if (container == PrCssKeyword_InlineSize)
        box.containerType = PrLayoutContainerType_InlineSize;
    // The overflow clip edge (css-overflow-4/#overflow-clip-margin) is an edge of the named box, the padding box by
    // default, moved outward by the margin. The computed value omits padding-box because it is the default. Only a box
    // that clips reads it: one whose overflow clips, one with paint containment, and a replaced element. Any other box
    // keeps the default, so that its record does not differ by a value that nothing reads.
    if (box.overflowX != PrLayoutOverflow_Visible || box.overflowY != PrLayoutOverflow_Visible || box.containPaint ||
            presentation.replaced) {
        const PrCssProperty clipMargins[] = {
            PrCssProperty_OverflowClipMarginTop, PrCssProperty_OverflowClipMarginRight,
            PrCssProperty_OverflowClipMarginBottom, PrCssProperty_OverflowClipMarginLeft,
        };
        for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
            CssValueRun run = cssComputedValue(style, clipMargins[side]);
            if (hasKeyword(run, PrCssKeyword_ContentBox))
                box.clipBox[side] = PrLayoutVisualBox_ContentBox;
            else if (hasKeyword(run, PrCssKeyword_BorderBox))
                box.clipBox[side] = PrLayoutVisualBox_BorderBox;
            double margin = 0;
            for (uint32_t i = 0; i < run.count; i += run.values[i].next) {
                if (run.values[i].kind == PrCssValueKind_Dimension || run.values[i].kind == PrCssValueKind_Integer ||
                        run.values[i].kind == PrCssValueKind_Number)
                    margin = pxOf(cssValueSubtree(run, i));
            }
            box.clipMargin[side] = prLayoutUnitFromPxDouble(margin);
        }
    }
    // A box that skips its contents takes its last remembered size, which is logical, in each axis whose
    // contain-intrinsic-size asks for it and that it remembers (css-sizing-4/#last-remembered).
    ContainIntrinsic intrinsicWidth =
        containIntrinsicOf(r, cssComputedValue(style, PrCssProperty_ContainIntrinsicWidth));
    ContainIntrinsic intrinsicHeight =
        containIntrinsicOf(r, cssComputedValue(style, PrCssProperty_ContainIntrinsicHeight));
    bool horizontal = font.writingMode == PrLayoutWritingMode_HorizontalTb;
    r->asksInline = horizontal ? intrinsicWidth.remembered : intrinsicHeight.remembered;
    r->asksBlock = horizontal ? intrinsicHeight.remembered : intrinsicWidth.remembered;
    bool widthRemembered = horizontal ? presentation.remembersInline : presentation.remembersBlock;
    bool heightRemembered = horizontal ? presentation.remembersBlock : presentation.remembersInline;
    box.containIntrinsicWidth = intrinsicWidth.length;
    if (hidden && intrinsicWidth.remembered && widthRemembered) {
        double size = horizontal ? presentation.rememberedInline : presentation.rememberedBlock;
        box.containIntrinsicWidth = prLayoutLengthPx(float(size));
    }
    box.containIntrinsicHeight = intrinsicHeight.length;
    if (hidden && intrinsicHeight.remembered && heightRemembered) {
        double size = horizontal ? presentation.rememberedBlock : presentation.rememberedInline;
        box.containIntrinsicHeight = prLayoutLengthPx(float(size));
    }
    // A text field of fixed field sizing sizes its inline axis in characters, and not by the text it shows
    // (html/#the-input-element-as-a-text-entry-widget).
    if (presentation.characters != 0 &&
            cssComputedFirstKeyword(style, PrCssProperty_FieldSizing) != PrCssKeyword_Content) {
        box.containInline = 1;
        box.intrinsicCharacters = presentation.characters;
    }
    // A replaced element whose display is layout-internal is laid out as inline
    // (css-display-3/#layout-specific-display), and so is a text field, whose box is a control's.
    if ((presentation.replaced || presentation.characters != 0) && prLayoutDisplayIsLayoutInternal(box.display))
        box.display = PrLayoutDisplay_Inline;
    if (presentation.buttonLayout || presentation.characters != 0)
        applyFlowRootInside(box);
    if (presentation.outsideMarker)
        box.display = PrLayoutDisplay_Marker;
    if (presentation.placed)
        placeInContainingBlock(box);
    r->contentBoxed = box.display != PrLayoutDisplay_Inline || presentation.replaced;
    // SVG applies a foreignObject's effects to its content, as it applies the foreignObject's transform, so a placed
    // box takes no compositing group.
    bool filtered = false;
    PrLayoutGroupIndex compositing =
        presentation.placed ? 0 : compositingOf(r, style, ColorTarget{colors, cap}, will, &filtered);
    box.filtered = filtered ? 1 : 0;
    // The clip rectangle applies to an absolutely positioned box alone (css-masking-1/#clip-property).
    bool absolute = box.position == PrLayoutPosition_Absolute || box.position == PrLayoutPosition_Fixed;
    box.clipped = absolute && compositing != 0 && prLayoutCompositingStyleRecord(r->tree, compositing).clips ? 1 : 0;
    if (!sizeContainable(box.display, presentation.replaced)) {
        box.containInline = 0;
        box.containBlock = 0;
    }
    record.groups[PrLayoutGroup_Box] = prLayoutBoxStyleIntern(r->tree, &box);
    // For most elements, the flex group is the default, which is the record's own.
    PrLayoutFlexStyle flex = flexOf(r, style);
    PrLayoutFlexStyle initial = prLayoutFlexStyleDefault();
    if (!prMemEquals(&flex, &initial, sizeof(PrLayoutFlexStyle)))
        record.groups[PrLayoutGroup_Flex] = prLayoutFlexStyleIntern(r->tree, &flex);
    // For most elements, the grid group is the default, which only a grid container or an element placed in a grid
    // declares.
    if (style->groups[CssStyleGroup_Grid] != r->styles.initial[CssStyleGroup_Grid]) {
        PrLayoutGridStyle grid = gridOf(r, style);
        PrLayoutGridStyle initialGrid = prLayoutGridStyleDefault();
        if (!prMemEquals(&grid, &initialGrid, sizeof(PrLayoutGridStyle)))
            record.groups[PrLayoutGroup_Grid] = prLayoutGridStyleIntern(r->tree, &grid);
    }
    // For most elements, the table group is the default too. The spacing, border model and caption side in it are
    // inherited, and have their initial values outside a table. Only a table reads table-layout. Most elements declare
    // no break, column or page either.
    bool tableLike = box.display == PrLayoutDisplay_Table || box.display == PrLayoutDisplay_InlineTable;
    bool given = style->groups[CssStyleGroup_Table] != r->styles.initial[CssStyleGroup_Table];
    bool fragments = style->groups[CssStyleGroup_Fragmentation] != r->styles.initial[CssStyleGroup_Fragmentation];
    if (presentation.spans || tableLike || given || fragments) {
        PrLayoutTableStyle table = tableOf(style, presentation.spans ? presentation.columnSpan : 1,
            presentation.spans ? presentation.rowSpan : 1);
        if (fragments)
            table.fragmentation = fragmentationOf(r, style);
        PrLayoutTableStyle initialTable = prLayoutTableStyleDefault();
        if (!prMemEquals(&table, &initialTable, sizeof(PrLayoutTableStyle)))
            record.groups[PrLayoutGroup_Table] = prLayoutTableStyleIntern(r->tree, &table);
    }
    // Few elements declare a scroll padding or margin either. An auto scroll padding is zero, which
    // css-scroll-snap-1/#valdef-scroll-padding-auto leaves to the user agent. Scrollbars take the colors of the
    // element's color scheme, or the thumb and track colors that scrollbar-color gives, whose track then fills the
    // edges too.
    CssValueRun scrollbarColor = cssComputedValue(style, PrCssProperty_ScrollbarColor);
    bool colored = cssValueRunFirstKeyword(scrollbarColor) != PrCssKeyword_Auto;
    bool dark = cssUsesDarkScheme(style, environment);
    if (style->groups[CssStyleGroup_Scroll] != r->styles.initial[CssStyleGroup_Scroll] || colored || dark) {
        constexpr PrCssProperty kPadding[] = {
            PrCssProperty_ScrollPaddingTop, PrCssProperty_ScrollPaddingRight, PrCssProperty_ScrollPaddingBottom,
            PrCssProperty_ScrollPaddingLeft,
        };
        constexpr PrCssProperty kMargin[] = {
            PrCssProperty_ScrollMarginTop, PrCssProperty_ScrollMarginRight, PrCssProperty_ScrollMarginBottom,
            PrCssProperty_ScrollMarginLeft,
        };
        PrLayoutScrollStyle scroll = prLayoutScrollStyleDefault();
        for (PrRectSide side = 0; side < PrRectSide_Count; ++side) {
            CssValueRun padding = cssComputedValue(style, kPadding[side]);
            if (cssValueRunFirstKeyword(padding) != PrCssKeyword_Auto)
                scroll.padding[side] = lengthOf(r, padding, prLayoutLengthPx(0));
            scroll.margin[side] = lengthOf(r, cssComputedValue(style, kMargin[side]), prLayoutLengthPx(0));
        }
        prLayoutScrollbarColorsDefault(dark, scroll.scrollbarColors);
        if (colored && scrollbarColor.count != 0) {
            PrColor thumb{};
            PrColor track{};
            cssResolveColor(scrollbarColor, 0, colors, &thumb);
            cssResolveColor(scrollbarColor, scrollbarColor.values[0].next, colors, &track);
            scroll.scrollbarColors[PrLayoutScrollbarColor_Thumb] = prColor16FromColor(capped(thumb));
            for (PrLayoutScrollbarColor part = PrLayoutScrollbarColor_Track; part < PrLayoutScrollbarColor_Count; ++part)
                scroll.scrollbarColors[part] = prColor16FromColor(capped(track));
        }
        PrLayoutScrollStyle initialScroll = prLayoutScrollStyleDefault();
        if (!prMemEquals(&scroll, &initialScroll, sizeof(PrLayoutScrollStyle)))
            record.groups[PrLayoutGroup_Scroll] = prLayoutScrollStyleIntern(r->tree, &scroll);
    }

    PrLayoutDecorationStyle decoration = prLayoutDecorationStyleDefault();
    // The background is the element's own, or the one that it takes from another, which resolves its colors with that
    // element's color.
    const CssComputedStyle* backgroundStyle = presentation.background != nullptr ? presentation.background : style;
    CssColorContext backgroundColors = colors;
    if (backgroundStyle != style) {
        backgroundColors = cssStyleColorContext(backgroundStyle, environment);
        backgroundColors.current = capped(backgroundColors.current);
    }
    if (!presentation.dropBackground) {
        PrColor background{0, 0, 0, 0};
        cssResolveColor(cssComputedValue(backgroundStyle, PrCssProperty_BackgroundColor), 0, backgroundColors,
            &background);
        decoration.background = prColor16FromColor(capped(background));
        if (presentation.image.count != 0)
            decoration.backgroundLayers =
                generatedBackgroundOf(r, presentation.image, ColorTarget{backgroundColors, cap}, imageDrawingOf(r, style));
        else
            decoration.backgroundLayers = backgroundLayersOf(r, backgroundStyle, ColorTarget{backgroundColors, cap});
        decoration.backgroundClip = backgroundClipOf(backgroundStyle);
        decoration.backgroundAttachment = backgroundAttachmentOf(backgroundStyle);
    } else {
        decoration.background = PR_COLOR16(0, 0, 0, 0);
    }
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        PrColor border = prColorFromColor16(decoration.borderColor[side]);
        cssResolveColor(cssComputedValue(style, borderColors[side]), 0, colors, &border);
        decoration.borderColor[side] = prColor16FromColor(capped(border));
        decoration.borderStyle[side] = borderStyleOf(cssComputedValue(style, kBorderStyles[side]));
    }
    cornersOf(r, style, &decoration);
    decoration.shadows = shadowsOf(r, style, ColorTarget{colors, cap});
    decoration.objectFit = objectFitOf(cssComputedValue(style, PrCssProperty_ObjectFit));
    CssValueRun objectPosition = cssComputedValue(style, PrCssProperty_ObjectPosition);
    if (objectPosition.count != 0)
        positionOf(r, objectPosition, prLayoutLengthPercent(50), &decoration.objectPositionX,
            &decoration.objectPositionY);
    // An outline of style auto is drawn solid. An outline of style none has no width (css-ui-4/#outline-style).
    CssValueRun outlineStyle = cssComputedValue(style, PrCssProperty_OutlineStyle);
    if (cssValueRunFirstKeyword(outlineStyle) == PrCssKeyword_Auto)
        decoration.outlineStyle = PrDrawBorderStyle_Solid;
    else
        decoration.outlineStyle = borderStyleOf(outlineStyle);
    if (decoration.outlineStyle != PrDrawBorderStyle_None) {
        PrColor outline = currentColor;
        cssResolveColor(cssComputedValue(style, PrCssProperty_OutlineColor), 0, colors, &outline);
        decoration.outlineColor = prColor16FromColor(capped(outline));
        decoration.outlineWidth = prLayoutUnitFromPxDouble(pxOf(cssComputedValue(style, PrCssProperty_OutlineWidth)));
        decoration.outlineOffset = prLayoutUnitFromPxDouble(pxOf(cssComputedValue(style, PrCssProperty_OutlineOffset)));
    }
    // The lines that decorate the box's text and its in-flow content's (css-text-decor-3/#line-decoration). A thickness
    // of auto or from-font is the font's, which painting reads.
    CssValueRun lines = cssComputedValue(style, PrCssProperty_TextDecorationLine);
    for (uint32_t i = 0; i < lines.count; i += lines.values[i].next) {
        if (lines.values[i].kind != PrCssValueKind_Keyword)
            continue;
        switch (cssValueKeyword(lines.values + i)) {
            case PrCssKeyword_Underline: decoration.textDecorationLine |= PrLayoutTextDecorationLine_Underline; break;
            case PrCssKeyword_Overline: decoration.textDecorationLine |= PrLayoutTextDecorationLine_Overline; break;
            case PrCssKeyword_LineThrough: decoration.textDecorationLine |= PrLayoutTextDecorationLine_LineThrough; break;
            default: break;
        }
    }
    if (decoration.textDecorationLine != 0) {
        PrColor line = currentColor;
        cssResolveColor(cssComputedValue(style, PrCssProperty_TextDecorationColor), 0, colors, &line);
        decoration.textDecorationColor = prColor16FromColor(capped(line));
        switch (cssValueRunFirstKeyword(cssComputedValue(style, PrCssProperty_TextDecorationStyle))) {
            case PrCssKeyword_Double: decoration.textDecorationStyle = PrDrawDecorationStyle_Double; break;
            case PrCssKeyword_Dotted: decoration.textDecorationStyle = PrDrawDecorationStyle_Dotted; break;
            case PrCssKeyword_Dashed: decoration.textDecorationStyle = PrDrawDecorationStyle_Dashed; break;
            case PrCssKeyword_Wavy: decoration.textDecorationStyle = PrDrawDecorationStyle_Wavy; break;
            default: decoration.textDecorationStyle = PrDrawDecorationStyle_Solid; break;
        }
        CssValueRun thickness = cssComputedValue(style, PrCssProperty_TextDecorationThickness);
        if (thickness.count != 0 && thickness.values[0].kind != PrCssValueKind_Keyword)
            decoration.textDecorationThickness = prLayoutUnitFromPxDouble(pxOf(thickness));
        // A percentage offset is of the font size (css-text-decor-4/#underline-offset).
        CssValueRun position = cssComputedValue(style, PrCssProperty_TextUnderlinePosition);
        for (uint32_t i = 0; i < position.count; ++i) {
            if (cssValueIsKeyword(position.values + i, PrCssKeyword_FromFont))
                decoration.textUnderline |= PrLayoutTextUnderlineFlag_FromFont;
        }
        // One inset is both ends.
        CssValueRun inset = cssComputedValue(style, PrCssProperty_TextDecorationInset);
        for (uint32_t end = 0, at = 0; end < 2 && inset.count != 0; ++end) {
            CssValueRun value = cssValueSubtree(inset, at);
            PrLayoutLength length = fixedLengthOf(r, value, prLayoutLengthPx(0));
            if (cssValueRunFirstKeyword(value) == PrCssKeyword_Auto)
                length = prLayoutLengthPx(float(cssTextDecorationInsetAuto(cssStyleFontSize(style))));
            decoration.textDecorationInset[end] = length;
            if (at + inset.values[at].next < inset.count)
                at += inset.values[at].next;
        }
        double offset = 0;
        if (cssResolveLength(cssComputedValue(style, PrCssProperty_TextUnderlineOffset), 0, cssStyleFontSize(style),
                &offset)) {
            decoration.textUnderline |= PrLayoutTextUnderlineFlag_Offset;
            decoration.textUnderlineOffset = prLayoutUnitFromPxDouble(offset);
        }
    }
    // A column rule of style none has no width (css-multicol-1/#crw).
    if (style->groups[CssStyleGroup_Fragmentation] != r->styles.initial[CssStyleGroup_Fragmentation]) {
        decoration.columnRuleStyle = borderStyleOf(cssComputedValue(style, PrCssProperty_ColumnRuleStyle));
        if (decoration.columnRuleStyle != PrDrawBorderStyle_None &&
                decoration.columnRuleStyle != PrDrawBorderStyle_Hidden) {
            PrColor rule = currentColor;
            cssResolveColor(cssComputedValue(style, PrCssProperty_ColumnRuleColor), 0, colors, &rule);
            decoration.columnRuleColor = prColor16FromColor(capped(rule));
            decoration.columnRuleWidth =
                prLayoutUnitFromPxDouble(pxOf(cssComputedValue(style, PrCssProperty_ColumnRuleWidth)));
        } else {
            decoration.columnRuleStyle = PrDrawBorderStyle_None;
        }
    }
    record.groups[PrLayoutGroup_Decoration] = prLayoutDecorationStyleIntern(r->tree, &decoration);

    PrLayoutEffectStyle effect = prLayoutEffectStyleDefault();
    CssValueRun opacity = cssComputedValue(style, PrCssProperty_Opacity);
    if (opacity.count == 1 && opacity.values[0].kind == PrCssValueKind_Number)
        effect.opacity = prF32Clamp(float(opacity.values[0].number), 0, 1);
    effect.transform = transform;
    CssValueRun origin = cssComputedValue(style, PrCssProperty_TransformOrigin);
    if (origin.count != 0) {
        effect.originX = originOf(r, origin, 0);
        uint32_t second = origin.values[0].next;
        // A single vertical keyword sets the y of the origin, and leaves x at the center.
        bool vertical = cssValueIsKeyword(origin.values, PrCssKeyword_Top) ||
            cssValueIsKeyword(origin.values, PrCssKeyword_Bottom);
        if (second >= origin.count && vertical) {
            effect.originY = effect.originX;
            effect.originX = prLayoutLengthPercent(50);
        }
        if (second < origin.count) {
            effect.originY = originOf(r, origin, second);
            uint32_t third = second + origin.values[second].next;
            if (third < origin.count)
                effect.originZ = float(pxOf(cssValueSubtree(origin, third)));
        }
    }
    effect.transformBox = transformBoxOf(cssComputedValue(style, PrCssProperty_TransformBox));
    // A perspective below 1px renders as 1px (css-transforms-2/#perspective-property). Its origin matters only with it,
    // and a hidden back face only on a box that a transform can turn.
    if (perspectives) {
        effect.perspective = prF32Max(float(perspectivePx), 1);
        CssValueRun perspectiveOrigin = cssComputedValue(style, PrCssProperty_PerspectiveOrigin);
        if (perspectiveOrigin.count != 0)
            positionOf(r, perspectiveOrigin, prLayoutLengthPercent(50), &effect.perspectiveOriginX,
                &effect.perspectiveOriginY);
    }
    if (anyTransform || layer)
        effect.backfaceHidden = cssComputedFirstKeyword(style, PrCssProperty_BackfaceVisibility) == PrCssKeyword_Hidden;
    effect.layer = layer;
    if (leveled)
        effect.zIndex = int32_t(zIndex.values[0].number);
    // The content of a foreignObject's svg element applies the foreignObject's transform and effects.
    if (presentation.placed)
        effect = prLayoutEffectStyleDefault();
    record.groups[PrLayoutGroup_Effect] = prLayoutEffectStyleIntern(r->tree, &effect);
    record.groups[PrLayoutGroup_Compositing] = compositing;
    return prLayoutStyleIntern(r->tree, &record);
}

// Returns true if display: contents makes the element generate no box at all, the same as display: none.
bool unboxesToNothing(const PrDomElement* element) {
    return (cssBoxTraits(element).flags & CssBoxTraitFlag_Unboxes) != 0;
}

// Returns true if the element, styled by `style`, generates a box, assuming that its parent has a box for its
// children's boxes. Neither display none nor display contents generates one.
bool generatesBox(const PrDomElement*, const CssComputedStyle* style) {
    CssValueRun display = cssComputedValue(style, PrCssProperty_Display);
    return displayOf(display) != PrLayoutDisplay_None && cssValueRunFirstKeyword(display) != PrCssKeyword_Contents;
}

// Returns true if the element, styled by `style`, has display contents, so that it generates no box of its own and
// gives its children's boxes to its parent's box in its place (css-display-4/#box-generation). This assumes that its
// parent has a box for its children's boxes. An element whose box is unusual generates no boxes at all
// (css-display-4/#unbox).
bool passesBoxes(const PrDomElement* element, const CssComputedStyle* style) {
    return cssComputedFirstKeyword(style, PrCssProperty_Display) == PrCssKeyword_Contents && !unboxesToNothing(element);
}

// Returns true if `element`, styled by `style`, has a box that layout may give the size of a size query container
// (PrLayoutQueryState): a box under size containment that CSS lays out. SVG places the box of a foreignObject, whose
// container-type then makes no size query container (project).
bool queryContainable(const PrDomElement* element, const CssComputedStyle* style) {
    return generatesBox(element, style) && !isForeignRoot(element) &&
        sizeContainable(displayOf(cssComputedValue(style, PrCssProperty_Display)), isReplaced(element));
}

// Returns true if `element`, styled by `style`, is a size query container with content that layout lays out, which a
// walk that restyles all of it leaves to layout (Walk::defers). A replaced element's children have no boxes.
bool defersContents(const PrDomElement* element, const CssComputedStyle* style) {
    return cssContainerSizeAxes(style) != 0 && queryContainable(element, style) && !isReplaced(element) &&
        domFlatHasChildren(element);
}

// Returns true if the ::marker of a list item styled by `item` is outside, and takes no place in the item's content
// (css-lists-3/#list-style-position-property). The marker of an inline list item is inside whatever its
// list-style-position says.
bool isOutsideMarker(const CssComputedStyle* item) {
    return cssComputedFirstKeyword(item, PrCssProperty_ListStylePosition) != PrCssKeyword_Inside &&
        displayOf(cssComputedValue(item, PrCssProperty_Display)) != PrLayoutDisplay_Inline;
}

// Returns the record of the box of `node`, styled by `style`, for a node that is neither the root nor the body.
//
// A marker's box takes the inherited values of its style, and its unicode-bidi. Of the properties that do not inherit,
// only those apply to a marker box that css-lists-3/#marker-properties lists, and the box takes the initial values of
// the others. The inherited values also reach the marker's text, whose record is the box's. An outside marker's box is
// a marker box, which layout places beside its list item's first line.
PrLayoutStyleIndex recordOf(PrCssPresentation* r, const PrDomNode* node, const CssComputedStyle* style,
        CssAnimateSideEffects animated, bool* readsOutside) {
    if (!isPseudo(node) || !cssPseudoIsMarker(static_cast<const CssPresentationPseudo*>(node)->pseudo))
        return project(r, style, presentationOf(node), animated, readsOutside);
    CssComputedStyle marker{};
    for (uint32_t g = 0; g < CssStyleGroup_Count; ++g)
        marker.groups[g] = cssStyleGroupInherited(CssStyleGroup(g)) ? style->groups[g] : r->styles.initial[g];
    marker.custom = style->custom;
    marker.locale = style->locale;
    marker.font = style->font;
    const CssComputedStyle* item = r->entries.data[cssPresentationNodeEntry(r, node->parent)].style;
    return project(r, &marker, Presentation{.bidi = style, .outsideMarker = isOutsideMarker(item), .marker = true},
        animated, readsOutside);
}

// Projects the box of `node` again at the next update, if it has one, though its style may not change.
void reprojectNode(PrCssPresentation* r, PrDomNode* node) {
    uint32_t at = cssPresentationNodeEntry(r, node);
    if (at == kHashMissing || r->entries.data[at].node == nullptr)
        return;
    r->entries.data[at].reprojectPending = true;
    r->changed = true;
    mark(node, DomStyleFlag_Self);
}

// Calls `fn` with each element whose layout record a change of kind `change` at `node` reaches, as the provider of the
// node's namespace says (CssBoxProvider::reach). A presentation that has refined no record has none that a change
// reaches.
template <typename Fn>
void eachReach(const PrCssPresentation* r, PrDomNode* PR_NULLABLE node, CssBoxChange change, Fn fn) {
    if (!r->refined)
        return;
    PrDomElement* element = domElementFromNode(node);
    const CssBoxProvider* provider = element != nullptr ? cssBoxProviderOfNamespace(element) : nullptr;
    if (provider == nullptr || provider->reach == nullptr)
        return;
    provider->reach(element, change, [](void* context, PrDomElement* at) { (*static_cast<Fn*>(context))(at); }, &fn);
}

// Projects again, at the next update, the records that a change of kind `change` at `node` reaches.
void reprojectReach(PrCssPresentation* r, PrDomNode* PR_NULLABLE node, CssBoxChange change) {
    eachReach(r, node, change, [&](PrDomElement* at) { reprojectNode(r, at); });
}

// Returns true if the change of the style of `element` from `old` to `style` changes records that a change to its
// parent's children reaches, as the provider of the parent's namespace says (CssBoxProvider::childStyleReaches).
bool childStyleReaches(const PrDomElement* element, const CssComputedStyle* old, const CssComputedStyle* style) {
    const PrDomElement* parent = domNodeParentElement(element);
    const CssBoxProvider* provider = parent != nullptr ? cssBoxProviderOfNamespace(parent) : nullptr;
    return provider != nullptr && provider->childStyleReaches != nullptr && provider->childStyleReaches(old, style);
}

// Returns true if the change of the style of `element` from `old` to `style` changes the records of other elements, as
// the provider of its namespace says (CssBoxProvider::styleReaches).
bool styleReaches(const PrDomElement* element, const CssComputedStyle* old, const CssComputedStyle* style) {
    const CssBoxProvider* provider = cssBoxProviderOfNamespace(element);
    return provider != nullptr && provider->styleReaches != nullptr && provider->styleReaches(element, old, style);
}

// Returns the viewport that styles are computed in: the presentation's extent, less the room of the root's scrollbars
// that its overflow or scrollbar-gutter keep whatever its content (css-values-4/#viewport-relative-lengths).
CssViewport viewportOf(const PrCssPresentation* r) {
    return CssViewport{
        prF32Max(0, prLayoutUnitToPx(r->extent.x) - r->unitGutters.x),
        prF32Max(0, prLayoutUnitToPx(r->extent.y) - r->unitGutters.y),
    };
}

// Returns the room in px, across and down, that the scrollbars of the viewport take whatever its content, as the root's
// style `style` keeps for them: a scrollbar along an axis whose overflow is scroll, and the gutter at the inline sides
// if scrollbar-gutter is stable. Overflow that the body passes to the viewport does not count.
PrVec2 unitGuttersOf(const PrCssPresentation* r, const CssComputedStyle* PR_NULLABLE style) {
    if (style == nullptr || cssMediaEnvironmentScrollbarKind(r->document->media) != PrLayoutScrollbarKind_Room)
        return PrVec2{0, 0};
    PrCssKeyword width = cssComputedFirstKeyword(style, PrCssProperty_ScrollbarWidth);
    if (width == PrCssKeyword_None)
        return PrVec2{0, 0};
    float room = width == PrCssKeyword_Thin ? 11.0f : 15.0f;
    PrLayoutWritingMode mode = writingModeOf(cssComputedValue(style, PrCssProperty_WritingMode));
    bool vertical = mode != PrLayoutWritingMode_HorizontalTb;
    PrLayoutOverflow x = overflowOf(cssComputedValue(style, PrCssProperty_OverflowX));
    PrLayoutOverflow y = overflowOf(cssComputedValue(style, PrCssProperty_OverflowY));
    // The vertical scrollbar takes room across, and the horizontal one down.
    PrVec2 gutters{y == PrLayoutOverflow_Scroll ? room : 0, x == PrLayoutOverflow_Scroll ? room : 0};
    bool stable = false;
    bool bothEdges = false;
    CssValueRun gutter = cssComputedValue(style, PrCssProperty_ScrollbarGutter);
    for (uint32_t i = 0; i < gutter.count; ++i) {
        if (gutter.values[i].kind != PrCssValueKind_Keyword)
            continue;
        PrCssKeyword keyword = cssValueKeyword(&gutter.values[i]);
        stable = stable || keyword == PrCssKeyword_Stable;
        bothEdges = bothEdges || keyword == PrCssKeyword_BothEdges;
    }
    // The gutter that scrollbar-gutter keeps is at the inline sides, unless the axis clips.
    PrLayoutOverflow block = vertical ? x : y;
    float& inlineRoom = vertical ? gutters.y : gutters.x;
    if (stable && block != PrLayoutOverflow_Clip)
        inlineRoom = room;
    if (bothEdges && inlineRoom > 0)
        inlineRoom = 2 * room;
    return gutters;
}

// Returns `record`, the record that the style `style` of `element` projects to, as the provider of the element's
// namespace refines it (CssBoxProvider::record).
PrLayoutStyleIndex refineRecord(PrCssPresentation* r, const PrDomElement* element, const CssComputedStyle* style,
        PrLayoutStyleIndex record) {
    const CssRoot* root = element->document->style;
    if (root == nullptr || element->space >= kCssProviderNamespaces || (root->refiningSpaces & (1u << element->space)) == 0)
        return record;
    const CssBoxProvider* provider = root->boxProviders[element->space];
    r->refined = true;
    CssBoxRecordContext context{
        .presentation = r,
        .tree = r->tree,
        .measure = &r->fontMeasure,
        .viewport = viewportOf(r),
    };
    return provider->record(context, element, style, record);
}

// Takes an element's entry out of the presentation's `remembering`, in place of the last.
void forgetRemembering(PrCssPresentation* r, CssPresentationEntry& entry) {
    if (entry.rememberAt == 0)
        return;
    uint32_t at = entry.rememberAt - 1;
    entry.rememberAt = 0;
    const PrDomNode* last = r->remembering.last();
    r->remembering.pop();
    if (last == entry.node)
        return;
    r->remembering.data[at] = last;
    r->entries.data[cssPresentationNodeEntry(r, last)].rememberAt = at + 1;
}

// Keeps an element's entry in the presentation's `remembering` while the style of its box asks for its last remembered
// size, as the record just projected from it said (CssPresentation::asksInline, asksBlock), so that the rendering
// update records it. A box with a content box of its own forgets the size in each axis in which its style does not ask
// for it, but an inline box that is not atomic neither records nor forgets it, nor does an element of display contents,
// whose record, which its text takes, is an inline box's.
void noteRemembering(PrCssPresentation* r, CssPresentationEntry& entry) {
    PrDomElement* element = const_cast<PrDomElement*>(domElementFromNode(entry.node));
    if (element == nullptr)
        return;
    if (DomElementState* state = element->state; state != nullptr && r->contentBoxed) {
        state->remembersInline = state->remembersInline && r->asksInline;
        state->remembersBlock = state->remembersBlock && r->asksBlock;
    }
    entry.asksInline = r->asksInline;
    entry.asksBlock = r->asksBlock;
    if (!entry.asksInline && !entry.asksBlock) {
        forgetRemembering(r, entry);
    } else if (entry.rememberAt == 0) {
        r->remembering.push(entry.node);
        entry.rememberAt = r->remembering.count;
    }
}

// Records the last remembered size of the element of `entry`, as cssPresentationRememberSizes describes.
void rememberSize(PrCssPresentation* r, const CssPresentationEntry& entry) {
    PrDomElement* element = const_cast<PrDomElement*>(domElementFromNode(entry.node));
    if (cssComputedFirstKeyword(entry.style, PrCssProperty_ContentVisibility) == PrCssKeyword_Hidden)
        return;
    PrCssResizeObserverSize size{};
    if (!cssResizeObserverContentSize(r, element, &size))
        return;
    DomElementState* state = domElementState(element);
    if (entry.asksInline) {
        state->remembersInline = true;
        state->rememberedInline = size.inlineSize;
    }
    if (entry.asksBlock) {
        state->remembersBlock = true;
        state->rememberedBlock = size.blockSize;
    }
}

// Returns the record of an entry's box, for a node that is neither the root nor the body. projectCanvas sets the
// records of the root and the body.
PrLayoutStyleIndex projectEntry(PrCssPresentation* r, CssPresentationEntry& entry) {
    entry.readsOutside = false;
    r->projecting = entry.node;
    PrLayoutStyleIndex record = recordOf(r, entry.node, entry.style, entry.sideEffects, &entry.readsOutside);
    noteRemembering(r, entry);
    if (const PrDomElement* element = domElementFromNode(entry.node))
        record = refineRecord(r, element, entry.style, record);
    r->readsOutside = r->readsOutside || entry.readsOutside;
    return record;
}

// Returns true if an element's box holds the boxes of its children. The box of a replaced element does not, because its
// content is its resource, and neither does the box of a br, which is a line break.
bool holdsChildren(const PrDomElement* element) {
    return !isReplaced(element) && !isLineBreak(element);
}

// Returns the content that the element's box embeds, which is the id of the scenes of the content navigable that its
// browsing context shows in it, as in an iframe or an object, or else 0.
uint64_t embedOf(const PrDomElement* element) {
    return element->state != nullptr ? element->state->embed : 0;
}

// Returns the natural dimensions of a replaced element's resource, oriented as `oriented` says: those that its markup
// gives it, or else its image's once the image is completely available. An image that is not completely available has
// nothing to show, and its natural width and height are 0. Embedded content has the dimensions that the browsing
// context gives it (DomElementState::embedNatural).
PrLayoutNaturalSize naturalOf(PrCssPresentation* r, const PrDomElement* element, bool oriented) {
    const DomElementState* state = element->state;
    PrLayoutNaturalSize size = prLayoutNaturalSizeNone();
    if (embedOf(element) != 0)
        return state->embedNatural;
    CssBoxTraits traits = cssBoxTraits(element);
    if ((traits.flags & CssBoxTraitFlag_Sized) != 0)
        return traits.natural;
    if (domIsOuterSvg(element)) {
        const CssPresentationSvg* svg = svgFind(r, element);
        return svg != nullptr ? svg->natural : size;
    }
    bool available = state != nullptr && state->image == PrDomImageState_CompletelyAvailable;
    // An SVG image's natural dimensions are its own, and it may lack them.
    if (available && state->variants.painter != nullptr)
        return state->vectorNatural;
    size.width = available ? prLayoutUnitFromPxDouble(state->naturalWidth) : PrLayoutUnit{0};
    size.height = available ? prLayoutUnitFromPxDouble(state->naturalHeight) : PrLayoutUnit{0};
    return available ? orientedSize(size, state->picture, oriented) : size;
}

// Returns the decoded image that a replaced element shows, in its stored orientation, or null for none. The content
// that draws the image says whether its orientation applies (PrLayoutContent::upright).
const PrTextureSource* PR_NULLABLE pictureOf(const PrDomElement* element) {
    const DomElementState* state = element->state;
    return state != nullptr ? state->picture : nullptr;
}

// Returns true if lib/svg keeps state for the presentation, which it does once it has attached to it, and so draws the
// content of outermost svg elements.
bool presentsSvg(const PrCssPresentation* r) {
    return r->svgState != nullptr;
}

// Frees a record of an outermost svg element, with its content.
void freeSvg(CssPresentationSvg* svg) {
    if (svg->functions != nullptr)
        svg->functions->release(svg->content);
    svg->foreignObjects.reset();
    prMemoryFree(svg);
}

// Returns the record of the outermost svg element `element`, or null if it has none.
const CssPresentationSvg* PR_NULLABLE svgFind(const PrCssPresentation* r, const PrDomElement* element) {
    for (uint32_t i = 0; i < r->svgs.count; ++i) {
        if (r->svgs.data[i]->element == element)
            return r->svgs.data[i];
    }
    return nullptr;
}

// Returns the record of the outermost svg element `element`, making it if the presentation has none, or null if nothing
// draws the content of svg elements.
CssPresentationSvg* PR_NULLABLE svgOf(PrCssPresentation* r, const PrDomElement* element) {
    if (const CssPresentationSvg* found = svgFind(r, element))
        return const_cast<CssPresentationSvg*>(found);
    if (!presentsSvg(r))
        return nullptr;
    CssPresentationSvg* svg = allocZeroed<CssPresentationSvg>();
    svg->element = element;
    svg->natural = prLayoutNaturalSizeNone();
    svg->stale = true;
    r->svgs.push(svg);
    r->svgStale = true;
    return svg;
}

// Projects again the nodes whose records name a source of the references, so that they take their sources again.
void reprojectReferencing(PrCssPresentation* r) {
    for (uint32_t i = 0; i < r->referencing.count; ++i) {
        const PrDomNode* node = r->referencing.data[i];
        uint32_t at = cssPresentationNodeEntry(r, node);
        if (at == kHashMissing || r->entries.data[at].node == nullptr)
            continue;
        r->entries.data[at].reprojectPending = true;
        mark(const_cast<PrDomNode*>(node), DomStyleFlag_Self);
        r->changed = true;
    }
}

// Notes a change at the SVG element `element` for lib/svg, which takes it once the boxes are applied.
void svgNote(PrCssPresentation* r, const PrDomElement* element, CssPresentationSvgNoteKind kind) {
    if (element->space != PrDomNamespace_Svg || !presentsSvg(r))
        return;
    PrDomElement* held = const_cast<PrDomElement*>(element);
    domNodeHold(held);
    r->svgNotes.push(CssPresentationSvgNote{held, kind});
}

// Notes for lib/svg that everything that the content of svg elements reads may have changed: the document's fonts, or
// what colors resolve for.
void svgInvalidate(PrCssPresentation* r) {
    if (!presentsSvg(r))
        return;
    r->svgInvalid = true;
    r->changed = true;
}

// Sets the natural size and content of a replaced element's box from the element. The content is the element's image,
// drawn at its natural size, whether the host decoded it or it is an already drawn SVG image. For an iframe or an
// object that represents its content navigable, the content is the browsing context that it embeds.
void applyContent(PrCssPresentation* r, const PrDomElement* element, PrLayoutNode box) {
    // The image is oriented as the element's image-orientation says, capped as its dynamic-range-limit caps its colors,
    // and resampled as its image-rendering says.
    CssPresentationImageDrawing drawing{.rendering = PrLayoutImageRendering_Auto, .oriented = true};
    uint32_t at = cssPresentationNodeEntry(r, element);
    if (at != kHashMissing && r->entries.data[at].style != nullptr) {
        drawing = imageDrawingOf(r, r->entries.data[at].style);
        r->entries.data[at].imageDrawing = drawing;
    }
    // The box of an outermost svg element is drawn by its content, which lib/svg brings up to date for the new box.
    CssPresentationSvg* svg = domIsOuterSvg(element) ? svgOf(r, element) : nullptr;
    if (svg != nullptr)
        cssPresentationSvgStale(r, svg);
    PrLayoutNaturalSize size = naturalOf(r, element, drawing.oriented);
    prLayoutNodeSetNaturalSize(r->tree, box, size);
    if (domIsOuterSvg(element))
        return;
    const PrTextureSource* picture = pictureOf(element);
    PrLayoutContent content{};
    if (embedOf(element) != 0) {
        content.kind = PrLayoutContentKind_Embed;
        content.embed = embedOf(element);
    } else if (picture != nullptr && size.width.raw > 0 && size.height.raw > 0) {
        content.kind = PrLayoutContentKind_Image;
        content.image = picture;
        content.timeline = element->state->timeline;
        content.upright = drawing.oriented;
        content.limit = drawing.limit;
        content.rendering = drawing.rendering;
    } else if (element->state != nullptr && element->state->variants.painter != nullptr) {
        content.kind = PrLayoutContentKind_Painter;
        content.painter = domImageVariantsPainter(element->state->variants, imageEnvironmentOf(r, drawing));
    } else if (element->state != nullptr && element->state->vector.paint != nullptr) {
        content.kind = PrLayoutContentKind_Painter;
        content.painter = element->state->vector;
        content.revision = element->state->vectorRevision;
    }
    if (const CssBoxProvider* provider = cssBoxProviderOf(element)) {
        content.text = provider->replacedText;
        content.textContext = const_cast<PrDomElement*>(element);
    }
    prLayoutNodeSetContent(r->tree, box, &content);
}

// The viewport that a presentation lays out in before its first update, in CSS pixels. A media environment starts with
// the same viewport.
constexpr PrLayoutVec kDefaultExtent = PrLayoutVec{{800 * kPrLayoutUnitsPerPx}, {600 * kPrLayoutUnitsPerPx}};

// Returns the entry of `node`, making one if the presentation has none.
uint32_t entryFor(PrCssPresentation* r, const PrDomNode* node) {
    uint32_t at = cssPresentationNodeEntry(r, node);
    if (at != kHashMissing)
        return at;
    if (r->free.count != 0) {
        at = r->free.last();
        r->free.pop();
    } else {
        at = r->entries.count;
        r->entries.emplace();
    }
    r->entries.data[at] = CssPresentationEntry{.node = node, .layoutNode = kPrLayoutNodeNone};
    node->presentationEntry = at + 1;
    r->entrySerials.insert(node->serial, at);
    return at;
}

// Returns the node that a query of the document sees for `node`: the originating element of a pseudo-element, which the
// document does not hold, and `node` itself otherwise.
PrDomNode* PR_NULLABLE seen(PrDomNode* PR_NULLABLE node) {
    while (node != nullptr && isPseudo(node))
        node = node->parent;
    return node;
}

// Records `node`, which has an entry, as the node that the layout node presents, by making its serial the layout node's
// key, which the marks of the box carry and the document's semantics name the node by.
void present(PrCssPresentation* r, PrLayoutNode layoutNode, PrDomNode* PR_NULLABLE node) {
    prLayoutNodeSetKey(r->tree, layoutNode, node != nullptr ? node->serial : 0);
}

// Returns the node of the document that a layout node presents, or null: the node of the entry whose serial is the
// layout node's key. A node that has left the presentation has no entry, and no later node takes its serial. The
// presentation must own the tree. A key whose lowest bit is set names a box that the presentation copied, such as a
// link's content in a copy of a running element (CssPageMarginLink), and presents no node: no serial has that bit.
PrDomNode* PR_NULLABLE presented(const PrCssPresentation* r, PrLayoutNode layoutNode) {
    if (!prLayoutNodeIsValid(r->tree, layoutNode))
        return nullptr;
    uint64_t key = prLayoutNodeKey(r->tree, layoutNode);
    if (key == 0 || (key & 1) != 0)
        return nullptr;
    uint32_t at = r->entrySerials.find(key, [&](uint32_t i) {
        const PrDomNode* node = r->entries.data[i].node;
        return node != nullptr ? node->serial : 0;
    });
    return at != kHashMissing ? const_cast<PrDomNode*>(r->entries.data[at].node) : nullptr;
}

// Returns the node of the document that the nearest of a layout node and its ancestors presents, or null. The boxes of
// a pseudo-element's content are anonymous, and the pseudo-element's box presents it. The presentation must own the
// tree.
PrDomNode* PR_NULLABLE presenter(const PrCssPresentation* r, PrLayoutNode layoutNode) {
    for (PrLayoutNode n = layoutNode; n != kPrLayoutNodeNone && prLayoutNodeIsValid(r->tree, n);
            n = prLayoutNodeParent(r->tree, n)) {
        if (PrDomNode* node = presented(r, n))
            return node;
    }
    return nullptr;
}

// Forgets the nodes that a layout node and its subtree present, as those nodes leave the document, so that no query
// returns them. The layout nodes stay in the tree, which queries read as of the last layout, until the next update
// erases them.
void unmap(PrCssPresentation* r, PrLayoutNode box) {
    for (PrLayoutNode n = box; n != kPrLayoutNodeNone;) {
        if (const PrDomNode* node = presented(r, n)) {
            uint32_t entry = cssPresentationNodeEntry(r, node);
            if (entry != kHashMissing && r->entries.data[entry].layoutNode == n) {
                r->entries.data[entry].layoutNode = kPrLayoutNodeNone;
                r->entries.data[entry].boxed = false;
            }
        }
        present(r, n, nullptr);
        PrLayoutNode next = prLayoutNodeFirstChild(r->tree, n);
        while (next == kPrLayoutNodeNone && n != box) {
            next = prLayoutNodeNextSibling(r->tree, n);
            if (next == kPrLayoutNodeNone)
                n = prLayoutNodeParent(r->tree, n);
        }
        n = next;
    }
}

// Clears the boxes that the descendants of `element` and their pseudo-elements were to be given, as the element loses
// its box. Erasing the element's box forgets the boxes that its descendants have. A box that was queued and not made
// would otherwise be made with no parent, and its entry would not be queued again once the element has a box.
void dropPendingBoxes(PrCssPresentation* r, const PrDomElement* element) {
    DomFlatWalk walk;
    for (const PrDomNode* node = domFlatWalkNext(walk, element, element); node != nullptr;
            node = domFlatWalkNext(walk, element, node)) {
        auto drop = [&](const PrDomNode* owner) {
            uint32_t at = cssPresentationNodeEntry(r, owner);
            if (at != kHashMissing && r->entries.data[at].boxed && r->entries.data[at].layoutNode == kPrLayoutNodeNone)
                r->entries.data[at].boxed = false;
            return at;
        };
        uint32_t at = drop(node);
        for (uint32_t which = 0; at != kHashMissing && which < kCssPresentationPseudos; ++which) {
            if (const CssPresentationPseudo* pseudo = r->entries.data[at].pseudos[which])
                drop(pseudo);
        }
    }
    domFlatWalkReset(walk);
}

// Removes an entry's box from the presentation's layout tree, to be erased at the next update.
void eraseBox(PrCssPresentation* r, uint32_t at) {
    PrLayoutNode box = r->entries.data[at].layoutNode;
    r->entries.data[at].boxed = false;
    if (box == kPrLayoutNodeNone)
        return;
    const PrDomElement* element = domElementFromNode(r->entries.data[at].node);
    if (element != nullptr && isForeignRoot(element)) {
        --r->foreignBoxes;
        svgNote(r, element, CssPresentationSvgNoteKind_Box);
    }
    r->entries.data[at].layoutNode = kPrLayoutNodeNone;
    r->erasing.push(box);
    unmap(r, box);
}

// Queues the scroll and scrollend events of the scroll container of layout `node`, or of the document for
// kPrLayoutNodeNone, for the next rendering update. A container is queued once.
void queueScrolled(PrCssPresentation* r, PrLayoutNode node) {
    PrDomNode* target;
    if (node == kPrLayoutNodeNone)
        target = static_cast<PrDomNode*>(r->document);
    else
        target = cssPresentationNodeFromLayout(r, node);
    if (target == nullptr)
        return;
    for (uint32_t i = 0; i < r->scrolled.count; ++i) {
        if (r->scrolled.data[i] == target)
            return;
    }
    domNodeHold(target);
    r->scrolled.push(target);
}

// Scrolls the tree in the same way as cssPresentationScrollTo. The host's compositor takes the offset with the next
// frame's scene.
void scrollTree(PrCssPresentation* r, PrLayoutNode node, PrLayoutScrollVec offset) {
    // A scroll that a compositor made of a box that has since been erased refers to nothing.
    if (node != kPrLayoutNodeNone && !prLayoutNodeIsValid(r->tree, node))
        return;
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(r->tree, node, &info) || !info.scrollContainer)
        return;
    PrLayoutScrollVec to = prLayoutScrollClamp(offset, info.range);
    prLayoutNodeSetScroll(r->tree, node, to);
    if (to == info.offset)
        return;
    queueScrolled(r, node);
}

// Adds the moves that scroll anchoring made in the tree's last layouts (css-scroll-anchoring-1/#scroll-adjustment) to
// the moves since the last run of the scroll steps, which queues their scroll events. The host's compositor learns of
// the moves from the scene.
void anchorsMoved(PrCssPresentation* r) {
    PrLayoutScrollAdjustment moved[8];
    uint32_t count = 0;
    while ((count = prLayoutTreeTakeScrollAdjustments(r->tree, moved, 8)) != 0) {
        for (uint32_t i = 0; i < count; ++i) {
            uint32_t at = 0;
            while (at < r->anchorMoves.count && r->anchorMoves.data[at].node != moved[i].node)
                ++at;
            if (at == r->anchorMoves.count)
                r->anchorMoves.push(moved[i]);
            else
                r->anchorMoves.data[at].delta = r->anchorMoves.data[at].delta + moved[i].delta;
        }
    }
}

// Brings up to date at the next update the content of each svg element whose box the last layout resized. Its
// percentages and the layout roots of its foreignObjects may be of the box's extent, and its hit testing and queries
// map through that extent even when a viewBox sizes what it builds. Returns true if any content is stale.
bool svgsResized(PrCssPresentation* r) {
    // A layout that made no box fragment resized no box.
    if (r->svgs.count == 0 || prLayoutTreeStats(r->tree).boxFragmentsMade == 0)
        return false;
    bool stale = false;
    for (uint32_t i = 0; i < r->svgs.count; ++i) {
        CssPresentationSvg* svg = r->svgs.data[i];
        uint32_t at = cssPresentationNodeEntry(r, svg->element);
        if (at == kHashMissing || !r->entries.data[at].boxed || r->entries.data[at].layoutNode == kPrLayoutNodeNone)
            continue;
        if (prLayoutRectExtent(prLayoutNodeReplacedContent(r->tree, r->entries.data[at].layoutNode)) != svg->extent) {
            cssPresentationSvgStale(r, svg);
            stale = true;
        }
    }
    return stale;
}

// Erases the boxes removed since the last update. No query reads them after that update. A box inside one that was
// erased before it went with that box's subtree.
void eraseTaken(PrCssPresentation* r) {
    for (uint32_t i = 0; i < r->erasing.count; ++i) {
        PrLayoutNode box = r->erasing.data[i];
        if (!prLayoutNodeIsValid(r->tree, box))
            continue;
        if (r->root == box)
            r->root = kPrLayoutNodeNone;
        prLayoutTreeErase(r->tree, box);
        ++r->accrued.boxesErased;
    }
    r->erasing.clear();
}

// Frees a pseudo-element that no entry, queue or box refers to.
void freePseudo(CssPresentationPseudo* PR_NULLABLE pseudo) {
    if (pseudo == nullptr)
        return;
    pseudo->counters.text.reset();
    pseudo->counters.ends.reset();
    prMemoryFree(pseudo);
}

uint32_t firstsHash(const PrDomElement* element) {
    return KeyIndex::hashOf(uint64_t(reinterpret_cast<uintptr_t>(element)));
}

// Returns the index in CssPresentation::firsts of the styles of `element`, or kHashMissing.
uint32_t firstsOf(const PrCssPresentation* r, const PrDomElement* element) {
    return r->firstsIndex.find(firstsHash(element), [&](uint32_t i) { return r->firsts.data[i].element == element; });
}

// Takes from the boxes what the ::first-line and ::first-letter of `firsts` gave them: the records of the first
// formatted line, and the box of the first letter, whose text goes back to the text box it was taken from.
void clearFirsts(PrCssPresentation* r, CssPresentationFirsts& firsts) {
    for (uint32_t i = 0; i < firsts.lined.count; ++i) {
        if (prLayoutNodeIsValid(r->tree, firsts.lined.data[i]))
            prLayoutNodeSetFirstLineStyle(r->tree, firsts.lined.data[i], kPrLayoutStyleNone);
    }
    firsts.lined.clear();
    // A text node of the document holds its data, which may have changed since. A text box of generated content holds
    // the text it held before.
    if (firsts.letterSource != kPrLayoutNodeNone && prLayoutNodeIsValid(r->tree, firsts.letterSource)) {
        PrDomNode* node = presented(r, firsts.letterSource);
        PrStringView text{firsts.letterFull.data, firsts.letterFull.count};
        if (node != nullptr && domIsText(node))
            text = prRawStringView(&static_cast<PrDomCharacterData*>(node)->data);
        prLayoutNodeSetText(r->tree, firsts.letterSource, text);
    }
    if (firsts.letterBox != kPrLayoutNodeNone && prLayoutNodeIsValid(r->tree, firsts.letterBox)) {
        if (prLayoutNodeParent(r->tree, firsts.letterBox) != kPrLayoutNodeNone)
            prLayoutTreeRemove(r->tree, firsts.letterBox);
        r->erasing.push(firsts.letterBox);
    }
    firsts.letterBox = kPrLayoutNodeNone;
    firsts.letterSource = kPrLayoutNodeNone;
    firsts.letterFull.clear();
}

// Forgets the ::first-line and ::first-letter styles at `i` of CssPresentation::firsts. If `boxes` is set, also takes
// back what they gave the boxes. `boxes` is false once the tree is gone.
void dropFirsts(PrCssPresentation* r, uint32_t i, bool boxes = true) {
    CssPresentationFirsts& firsts = r->firsts.data[i];
    if (boxes)
        clearFirsts(r, firsts);
    firsts.lined.reset();
    firsts.letterFull.reset();
    cssComputedStyleRelease(firsts.line);
    cssComputedStyleRelease(firsts.letter);
    r->firstsIndex.erase(firstsHash(firsts.element), i);
    uint32_t last = r->firsts.count - 1;
    if (i != last) {
        r->firstsIndex.relocate(firstsHash(r->firsts.data[last].element), last, i);
        firsts = r->firsts.data[last];
    }
    r->firsts.pop();
}

// Drops the deferred animation restyle of `entry`, whose target is gone or no longer restyled.
void dropDeferredAnimation(PrCssPresentation* r, CssPresentationEntry& entry) {
    if (entry.deferredAnimation == 0)
        return;
    CssPresentationDeferredAnimation& deferred = r->deferredAnimations.data[entry.deferredAnimation - 1];
    entry.deferredAnimation = 0;
    domNodeRelease(const_cast<PrDomElement*>(deferred.element));
    deferred.target = nullptr;
    deferred.element = nullptr;
}

// Frees an entry.
void dropEntry(PrCssPresentation* r, uint32_t at) {
    CssPresentationEntry& entry = r->entries.data[at];
    if (entry.originates)
        dropFirsts(r, firstsOf(r, static_cast<const PrDomElement*>(entry.node)));
    // Erasing a box forgets the boxes of its subtree, so a box left here is outside the boxes of the node's ancestors,
    // as the root that a foreignObject's box is. It goes with the node, whose address a later node's box may take as
    // its key.
    if (entry.layoutNode != kPrLayoutNodeNone)
        eraseBox(r, at);
    // The counters of the nodes after a participant change once it is gone, and a change listed at it has no place.
    if (entry.counts || entry.countsBelow || entry.counterChanged) {
        cssCountersChanged(r, nullptr);
        r->changed = true;
    }
    // An element's pseudo-elements go with it.
    for (CssPresentationPseudo* pseudo : entry.pseudos) {
        if (pseudo == nullptr)
            continue;
        uint32_t own = cssPresentationNodeEntry(r, pseudo);
        if (own != kHashMissing)
            dropEntry(r, own);
        r->retired.push(pseudo);
    }
    for (uint32_t i = 0; i < r->svgs.count; ++i) {
        if (r->svgs.data[i]->element == entry.node) {
            r->retiredSvgs.push(r->svgs.data[i]);
            r->svgs.data[i] = r->svgs.last();
            r->svgs.pop();
            break;
        }
    }
    for (uint32_t i = 0; i < r->referencing.count; ++i) {
        if (r->referencing.data[i] == entry.node) {
            r->referencing.data[i] = r->referencing.last();
            r->referencing.pop();
            break;
        }
    }
    forgetRemembering(r, entry);
    // A disconnected element forgets its last remembered size at the next rendering update, unless it is connected
    // again by then.
    if (const PrDomElement* element = domElementFromNode(entry.node); element != nullptr && element->state != nullptr &&
            (element->state->remembersInline || element->state->remembersBlock)) {
        domNodeRetain(const_cast<PrDomElement*>(element));
        r->dropRemembered.push(const_cast<PrDomElement*>(element));
    }
    if ((entry.ops & CssPresentationBoxOp_Queued) != 0) {
        domNodeRetain(const_cast<PrDomNode*>(entry.node));
        r->boxQueueDropped.push(entry.node);
    }
    entry.node->presentationEntry = 0;
    r->entrySerials.index.erase(KeyIndex::hashOf(entry.node->serial), at);
    // A held pseudo-element that an interim restyle stopped generating keeps its animations (visitPseudo).
    if (entry.animated || entry.deferredAnimation != 0)
        cssAnimateForget(r, entry.node);
    dropDeferredAnimation(r, entry);
    cssComputedStyleRelease(entry.style);
    cssComputedStyleRelease(entry.base);
    entry.matched.reset();
    entry.queryReads.reset();
    cssCascadeMemoReset(&entry.memo);
    entry = CssPresentationEntry{};
    r->free.push(at);
}

// Erases the box of `node`, which holds the boxes of its descendants. If `node` is an element of display contents,
// which has no box, erases the boxes of its children in turn.
void eraseBoxes(PrCssPresentation* r, PrDomNode* node) {
    uint32_t at = cssPresentationNodeEntry(r, node);
    if (at == kHashMissing)
        return;
    if (!r->entries.data[at].contents) {
        eraseBox(r, at);
        return;
    }
    DomFlatChildren children = domFlatChildren(node);
    while (PrDomNode* child = domFlatNext(children))
        eraseBoxes(r, child);
    // The boxes of its pseudo-elements are among its children's.
    for (CssPresentationPseudo* pseudo : r->entries.data[at].pseudos) {
        uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(r, pseudo) : kHashMissing;
        if (own != kHashMissing)
            eraseBox(r, own);
    }
}

// Drops the entries of `node` and its shadow-including descendants, each of which the flat tree may hold.
void dropEntries(PrCssPresentation* r, PrDomNode* node) {
    bool shadows = node->document->slots != nullptr;
    for (PrDomNode* n = node; n != nullptr; n = shadows ? domShadowIncludingNext(node, n) : domNodeNext(node, n)) {
        uint32_t entry = cssPresentationNodeEntry(r, n);
        if (entry != kHashMissing)
            dropEntry(r, entry);
        n->pending = 0;
    }
}

// Forgets `node` and its descendants, as they leave the document or the flat tree. Erases the boxes of `node`, which
// hold the boxes of its descendants, and drops every entry.
void forget(PrCssPresentation* r, PrDomNode* node) {
    eraseBoxes(r, node);
    dropEntries(r, node);
}

// Marks the work that the next update redoes for `node`, and marks its ancestors as having a descendant to visit.
void mark(PrDomNode* node, DomStyleFlags flags) {
    node->pending |= flags;
    bool shadows = node->document->slots != nullptr;
    for (PrDomNode* at = shadows ? domFlatParentShadowed(node) : node->parent; at != nullptr;
            at = shadows ? domFlatParentShadowed(at) : at->parent) {
        if ((at->pending & DomStyleFlag_Descendant) != 0)
            break;
        at->pending |= DomStyleFlag_Descendant;
    }
}

// Returns the first of the element's pending invalidations, or kHashMissing.
uint32_t firstInvalidation(const PrCssPresentation* r, const PrDomElement* element) {
    return r->invalidationIndex.find(element->serial, [&](uint32_t i) { return r->invalidations.data[i].element; });
}

// Adds `features` to the features by which the descendants of `element` are restyled at the next update.
void addFeatures(PrCssPresentation* r, PrDomElement* element, const RawArray<uint32_t>& features) {
    uint32_t head = firstInvalidation(r, element);
    for (uint32_t f = 0; f < features.count; ++f) {
        uint32_t feature = features.data[f];
        bool known = false;
        for (uint32_t i = head; i != kHashMissing && !known; i = r->invalidations.data[i].next)
            known = r->invalidations.data[i].feature == feature;
        if (known)
            continue;
        uint32_t at = r->invalidations.count;
        if (head == kHashMissing) {
            r->invalidations.push(CssPresentationInvalidation{element->serial, feature, kHashMissing});
            r->invalidationIndex.insert(element->serial, at);
            head = at;
        } else {
            uint32_t next = r->invalidations.data[head].next;
            r->invalidations.push(CssPresentationInvalidation{element->serial, feature, next});
            r->invalidations.data[head].next = at;
        }
    }
    mark(element, DomStyleFlag_Features);
}

// Marks the elements that a change to the style of `element` reaches: the element, its siblings, its subtree, or the
// descendants that carry one of `descendants`.
void restyleReach(PrCssPresentation* r, PrDomElement* element, bool itself, bool laterSiblings, bool siblings,
        bool subtree, const RawArray<uint32_t>& descendants) {
    r->changed = true;
    if (itself)
        mark(element, DomStyleFlag_Self);
    if (subtree)
        mark(element, DomStyleFlag_Subtree);
    else if (descendants.count != 0)
        addFeatures(r, element, descendants);
    if (siblings && element->parent != nullptr) {
        mark(element->parent, DomStyleFlag_Subtree);
    } else if (laterSiblings) {
        for (PrDomNode* sibling = element->next; sibling != nullptr; sibling = sibling->next) {
            if (domElementFromNode(sibling) != nullptr)
                mark(sibling, DomStyleFlag_Self | DomStyleFlag_Subtree);
        }
    }
}

// Returns true if the element carries one of `features`: an ID, a class, its type, or an attribute's name.
bool carries(const PrDomElement* element, const uint32_t* features, uint32_t count) {
    auto any = [&](uint32_t hash) {
        for (uint32_t i = 0; i < count; ++i) {
            if (features[i] == hash)
                return true;
        }
        return false;
    };
    if (any(cssFeatureHash(CssFeature_Type, domElementName(element))))
        return true;
    PrStringView id = domElementId(element);
    if (id.size != 0 && any(cssFeatureHash(CssFeature_Id, id)))
        return true;
    if (element->classes != kDomClassesNone) {
        DomClassList classes = domClassesList(element->document, element->classes);
        for (uint32_t i = 0; i < classes.count; ++i) {
            if (any(cssFeatureHash(CssFeature_Class, domClassesName(element->document, classes.atoms[i]))))
                return true;
        }
    }
    for (const PrDomAttr* a = element->firstAttribute; a != nullptr; a = static_cast<const PrDomAttr*>(a->next)) {
        if (any(cssFeatureHash(CssFeature_Attribute, prRawStringView(&a->name))))
            return true;
    }
    return false;
}

// Writes the features that the element carries to `out`, each a cssFeatureHash: its type, its ID, its classes, and its
// attributes' names.
void featuresOf(const PrDomElement* element, RawArray<uint32_t>* out) {
    out->clear();
    out->push(cssFeatureHash(CssFeature_Type, domElementName(element)));
    PrStringView id = domElementId(element);
    if (id.size != 0)
        out->push(cssFeatureHash(CssFeature_Id, id));
    if (element->classes != kDomClassesNone) {
        DomClassList classes = domClassesList(element->document, element->classes);
        for (uint32_t i = 0; i < classes.count; ++i)
            out->push(cssFeatureHash(CssFeature_Class, domClassesName(element->document, classes.atoms[i])));
    }
    for (const PrDomAttr* a = element->firstAttribute; a != nullptr; a = static_cast<const PrDomAttr*>(a->next))
        out->push(cssFeatureHash(CssFeature_Attribute, prRawStringView(&a->name)));
}

// Marks the anchors whose :has() arguments a change at `node` can make match or stop matching. These are the ancestors
// of `node` that carry an anchor's feature and, if an argument reaches siblings, the earlier siblings of `node` and of
// its ancestors. Each candidate finds the anchors that it can be by its own features (CssHasAnchors).
//
// An earlier sibling needs no work if it already waits to restyle with its subtree, as does every sibling after it, and
// no anchor whose argument reaches later siblings also reaches every sibling. Its anchors would restyle only the
// sibling, its subtree and its later siblings, which all restyle anyway. A parser that appends a page's elements meets
// such siblings at every level, and so does not walk them at the cost of finding their anchors.
void invalidateAnchors(PrCssPresentation* r, PrDomNode* node, const CssHasAnchors& anchors) {
    constexpr DomStyleFlags kWhole = DomStyleFlag_Self | DomStyleFlag_Subtree;
    bool previous = anchors.previous.count != 0;
    bool everySibling = false;
    for (uint32_t i = 0; i < anchors.previous.count; ++i)
        everySibling = everySibling || anchors.anchors.data[anchors.previous.data[i]].siblings;
    RawArray<uint32_t> features;
    RawArray<uint32_t> descendants;
    auto restyle = [&](PrDomElement* candidate, bool sibling) {
        featuresOf(candidate, &features);
        cssHasAnchorsEach(anchors, features.data, features.count, sibling, [&](const CssHasAnchor& a) {
            descendants.clear();
            if (a.descendant != 0)
                descendants.push(a.descendant);
            restyleReach(r, candidate, a.self, a.laterSiblings, a.siblings, a.subtree, descendants);
        });
    };
    for (PrDomNode* at = node; at != nullptr; at = at->parent) {
        bool covered = !everySibling && at->next == nullptr && (at->pending & kWhole) == kWhole;
        for (PrDomNode* sibling = previous ? at->previous : nullptr; sibling != nullptr; sibling = sibling->previous) {
            covered = covered && (sibling->pending & kWhole) == kWhole;
            if (covered)
                continue;
            if (PrDomElement* e = domElementFromNode(sibling))
                restyle(e, true);
        }
        if (at != node) {
            if (PrDomElement* e = domElementFromNode(at))
                restyle(e, false);
        }
    }
    features.reset();
    descendants.reset();
}

// Marks the elements that a change to the feature of `element` that hashes to `hash` restyles, according to the rule
// set's invalidation for the feature.
void invalidate(PrCssPresentation* r, PrDomElement* element, uint32_t hash) {
    for (const CssInvalidation* invalidation = cssRuleSetInvalidation(&r->rules, hash); invalidation != nullptr;
            invalidation = invalidation->next != kHashMissing ? &r->rules.invalidations.data[invalidation->next] : nullptr) {
        if (invalidation->qualifier != 0 && !carries(element, &invalidation->qualifier, 1))
            continue;
        restyleReach(r, element, invalidation->self, invalidation->laterSiblings, invalidation->siblings,
            invalidation->subtree, invalidation->descendants);
        if (invalidation->anchors.anchors.count != 0)
            invalidateAnchors(r, element, invalidation->anchors);
    }
}

// Returns true if the element's direction is auto, which means that the text it holds decides it
// (html/#the-directionality).
bool automaticDirection(const PrDomElement* element) {
    PrStringView dir = domAttributeValue(element, "dir");
    return prAsciiEqualsFold(dir, "auto") ||
        (dir.data == nullptr && (cssBoxTraits(element).flags & CssBoxTraitFlag_AutoDirection) != 0);
}

// Restyles what :dir() reads after a change to the text or children under `node`. A change can affect the direction of
// the nearest enclosing element whose direction is auto, which the text it holds decides. If the element's entry noted
// its directionality, the element is queued instead, and the next restyle restyles what reads it only if the
// directionality changed (queuedDirections).
void invalidateDirection(PrCssPresentation* r, PrDomNode* node) {
    for (PrDomNode* at = node->parent; at != nullptr; at = at->parent) {
        PrDomElement* element = domElementFromNode(at);
        if (element == nullptr)
            continue;
        if (automaticDirection(element)) {
            uint32_t entry = cssPresentationNodeEntry(r, element);
            if (entry == kHashMissing || r->entries.data[entry].direction == CssPresentationDirection_Unknown) {
                invalidate(r, element, cssFeatureHash(CssFeature_Attribute, "dir"));
            } else if (!r->entries.data[entry].directionQueued) {
                r->entries.data[entry].directionQueued = true;
                r->directionQueue.push(entry);
                r->changed = true;
            }
            return;
        }
        // An element with a direction of its own ends the text that decides the direction of its ancestors.
        if (domAttributeValue(element, "dir").data != nullptr)
            return;
    }
}

// Restyles what :dir() reads under each queued element whose directionality differs from the one that it was last
// styled with. An entry that has since been dropped is no longer queued.
void queuedDirections(PrCssPresentation* r, bool all) {
    for (uint32_t i = 0; i < r->directionQueue.count; ++i) {
        CssPresentationEntry& entry = r->entries.data[r->directionQueue.data[i]];
        if (!entry.directionQueued)
            continue;
        entry.directionQueued = false;
        PrDomElement* element = const_cast<PrDomElement*>(domElementFromNode(entry.node));
        bool rtl = domElementRtl(element);
        if (!all && (entry.direction == CssPresentationDirection_Rtl) != rtl)
            invalidate(r, element, cssFeatureHash(CssFeature_Attribute, "dir"));
    }
    r->directionQueue.clear();
}

// Returns true if a change to the tree should be passed to the rule set's invalidations. Returns false if every element
// is restyled anyway. Also returns false if a selector can reach any element from the change, in which case every
// element is restyled.
bool invalidates(PrCssPresentation* r) {
    if (r->restyleAll)
        return false;
    if (r->rules.reads.global) {
        cssPresentationChanged(r);
        return false;
    }
    return true;
}

// Returns true if an attribute can decide a state that a pseudo-class reads (html/#pseudo-classes). Classes, IDs,
// inline style, and data and ARIA attributes decide none.
bool decidesStates(PrStringView name) {
    if (name == "class" || name == "id" || name == "style")
        return false;
    bool data = name.size > 5 && prAsciiStartsWithFold(name, "data-");
    bool aria = name.size > 5 && prAsciiStartsWithFold(name, "aria-");
    return !data && !aria;
}

// Calls `visit` with each of the whitespace-separated tokens of a class attribute's value.
template <typename Visit>
void eachClass(PrStringView value, Visit visit) {
    size_t i = 0;
    while (i < value.size) {
        while (i < value.size && prAsciiIsSpace(value.data[i]))
            ++i;
        size_t start = i;
        while (i < value.size && !prAsciiIsSpace(value.data[i]))
            ++i;
        if (i != start)
            visit(PrStringView{value.data + start, i - start});
    }
}

bool hasClass(PrStringView value, PrStringView name) {
    bool found = false;
    eachClass(value, [&](PrStringView token) { found = found || token == name; });
    return found;
}

// Invalidates the classes that are in one value of a class attribute and not the other.
void invalidateClasses(PrCssPresentation* presentation, PrDomElement* element, PrStringView oldValue, PrStringView value) {
    eachClass(oldValue, [&](PrStringView token) {
        if (!hasClass(value, token))
            invalidate(presentation, element, cssFeatureHash(CssFeature_Class, token));
    });
    eachClass(value, [&](PrStringView token) {
        if (!hasClass(oldValue, token))
            invalidate(presentation, element, cssFeatureHash(CssFeature_Class, token));
    });
}

// Returns true if a style read whether `parent` has children (:empty). A parent with no entry is assumed to have been
// read.
bool readsEmpty(const PrCssPresentation* r, const PrDomNode* parent) {
    uint32_t at = cssPresentationNodeEntry(r, parent);
    return at == kHashMissing || (r->entries.data[at].structure & DomStructureFlag_Empty) != 0;
}

// Marks `child`, in its place among the children of its parent, as added or about to be removed. If styles read the
// structure of the children, the change also reaches the parent and the other children.
void markChildren(PrCssPresentation* r, PrDomNode* child) {
    PrDomNode* parent = child->parent;
    r->changed = true;
    if (r->rules.reads.global) {
        cssPresentationChanged(r);
        return;
    }
    mark(parent, DomStyleFlag_Children);
    if (!r->rules.reads.structure && !r->countsSiblings)
        return;
    // A parent with no entry, which is not an element, is assumed to have had every kind of structure read.
    uint32_t at = cssPresentationNodeEntry(r, parent);
    DomStructureFlags read = at != kHashMissing ? r->entries.data[at].structure : DomStructureFlags(0xff);
    if (read == 0)
        return;
    if ((read & DomStructureFlag_Empty) != 0)
        mark(parent, DomStyleFlag_Self);
    // Restyling a sibling also restyles its subtree if a selector read the structure from below the sibling.
    DomStyleFlags flags = DomStyleFlag_Self;
    if ((read & DomStructureFlag_Descendants) != 0)
        flags |= DomStyleFlag_Subtree;
    auto restyle = [&](PrDomNode* PR_NULLABLE from, bool after, bool all) {
        for (PrDomNode* at = from; at != nullptr; at = after ? at->next : at->previous) {
            if (at->type != PrDomNodeType_Element)
                continue;
            mark(at, flags);
            if (!all)
                return;
        }
    };
    if ((read & (DomStructureFlag_Next | DomStructureFlag_Forward)) != 0)
        restyle(child->next, true, (read & DomStructureFlag_Forward) != 0);
    if ((read & (DomStructureFlag_Previous | DomStructureFlag_Backward)) != 0)
        restyle(child->previous, false, (read & DomStructureFlag_Backward) != 0);
}

// Marks the elements whose hints read the place of `node` in its tree, as `node` is inserted, is about to be removed or
// changes its data. CSS hears the change first, and has dropped those hints (css_hints.h).
void markStructureReaders(PrCssPresentation* r, PrDomNode* node) {
    if (!invalidates(r))
        return;
    cssHintsEachStructureReader(node, [](void* PR_NULLABLE context, PrDomElement* reader) {
        static_cast<PrCssPresentation*>(context)->changed = true;
        mark(reader, DomStyleFlag_Self);
    }, r);
}

// Adds the features by which the descendants of `element` are restyled to the update's features.
void pushFeatures(PrCssPresentation* r, const PrDomElement* element) {
    uint32_t head = firstInvalidation(r, element);
    for (uint32_t i = head; i != kHashMissing; i = r->invalidations.data[i].next)
        r->features.push(r->invalidations.data[i].feature);
}

// Returns true if two styles have the same groups, locale, used appearance and flags, given whether they have the same
// custom properties.
bool sameStyle(const CssComputedStyle* a, const CssComputedStyle* b, bool sameCustom) {
    for (uint32_t g = 0; g < CssStyleGroup_Count; ++g) {
        if (a->groups[g] != b->groups[g])
            return false;
    }
    return sameCustom && a->locale == b->locale && a->appearance == b->appearance &&
        ((a->flags ^ b->flags) & CssStyleFlag_Boxes) == 0 && a->legacyItems == b->legacyItems;
}

// How a parent's style changed. This decides which of its children are restyled under it.
enum {
    ParentChange_None,
    ParentChange_Reset,             // only properties that do not inherit, which a child takes if it asks to
    ParentChange_Inherited,         // properties that inherit, which every child takes
};
typedef uint8_t ParentChange;

// Returns how a parent's style changed from `old` to `style`. `sameCustom` says whether the styles have the same custom
// properties.
ParentChange changeOf(const CssComputedStyle* PR_NULLABLE old, const CssComputedStyle* style, bool sameCustom) {
    // Whether the children are items, and of a legacy box, decides their display and flex layout when their own styles
    // compute them, and a legacy justify-items decides the justify-items of those whose own is plain legacy.
    if (old == nullptr || !sameCustom || old->locale != style->locale ||
            ((old->flags ^ style->flags) & CssStyleFlag_Items) != 0 || old->legacyItems != style->legacyItems)
        return ParentChange_Inherited;
    ParentChange change = ParentChange_None;
    for (uint32_t g = 0; g < CssStyleGroup_Count; ++g) {
        if (old->groups[g] == style->groups[g])
            continue;
        if (cssStyleGroupInherited(CssStyleGroup(g)))
            return ParentChange_Inherited;
        change = ParentChange_Reset;
    }
    return change;
}

// The minimum number of elements that a restyle gives each thread that it wakes, so that the cost of waking a thread is
// small compared to its share.
constexpr uint32_t kPrefetchPerThread = 256;

// Creates the state with which each of the agent's restyle threads computes the presentation's styles, the first time a
// restyle asks for it.
void startThreads(PrCssPresentation* r) {
    if (r->threads.count != 0)
        return;
    uint32_t count = domAgentRestyleWidth(r->agent);
    for (uint32_t i = 0; i < count; ++i) {
        CssPresentationThread& thread = r->threads.emplace();
        thread = CssPresentationThread{};
        thread.builder.table = &r->styles;
        thread.builder.measure = &r->fontMeasure;
    }
}

// The pseudo-elements that may generate a box, before cssCascadeGenerating finds them.
constexpr uint32_t kGeneratingUnknown = UINT32_MAX;

// Records the entries that the scratch's last style was computed from as the matches of the element at `at`.
void keepMatches(PrCssPresentation* r, uint32_t at, const CssCascadeScratch& scratch) {
    CssPresentationEntry& entry = r->entries.data[at];
    entry.matched.clear();
    entry.matched.append(cssCascadeMatched(&scratch).span());
    entry.matchedGeneration = r->rules.generation;
    entry.generating = kGeneratingUnknown;
}

// Returns what the element at `at` matched in the current rule set when its style was last computed, or null.
const RawArray<uint32_t>* PR_NULLABLE cachedMatches(const PrCssPresentation* r, uint32_t at) {
    const CssPresentationEntry& entry = r->entries.data[at];
    bool current = entry.matchedGeneration != 0 && entry.matchedGeneration == r->rules.generation;
    return current ? &entry.matched : nullptr;
}

// Returns true if the top layer of the element's document holds the element where it can render there. The root
// element, whose box is the root of the others, is rendered where it is, as nothing can be its sibling. The content of
// a table column renders nothing (CSS2/tables.html#columns), and an element there renders nowhere.
bool layerHolds(const PrCssPresentation* r, const PrDomElement* element) {
    if (element->document->topLayer.count == 0 || element->parent == element->document || !domTopLayerContains(element))
        return false;
    for (const PrDomNode* at = domFlatParent(element); at != nullptr; at = domFlatParent(at)) {
        const CssComputedStyle* style = cssPresentationNodeStyle(r, at);
        if (style == nullptr)
            continue;
        PrCssKeyword display = cssComputedFirstKeyword(style, PrCssProperty_Display);
        if (display == PrCssKeyword_TableColumn || display == PrCssKeyword_TableColumnGroup)
            return false;
    }
    return true;
}

// Sets the place of `element` in its document's top layer in the input of its base style (CssCascadeInput::topLayer):
// it is rendered there while the top layer holds it and it is not pending removal, as its own overlay says. Its
// animations may decide otherwise (cssAnimateCascade).
void topLayerInput(const PrCssPresentation* r, const PrDomElement* element, CssCascadeInput& input) {
    if (element->document->topLayer.count == 0)
        return;
    input.inTopLayer = domInTopLayer(element);
    input.topLayer = input.inTopLayer && layerHolds(r, element);
}

// Returns true if the pseudo-element `kind` of an element whose presented style is `parent` is rendered in the top
// layer: a ::backdrop is, while its element is (css-position-4/#backdrop).
bool pseudoInTopLayer(CssPseudo kind, const CssComputedStyle* PR_NULLABLE parent) {
    return kind == CssPseudo_Backdrop && parent != nullptr && (parent->flags & CssStyleFlag_TopLayer) != 0;
}

// Returns the element's computed style, computed on the presentation's own thread. If `matched` is not null, the style
// is computed from what the element matched last. A fresh style is computed from the declarations, bypassing the
// matched properties cache and the element's memo, which verification needs. With the element's entry `at`, the style
// may come from the entry's memo, which the cascade updates. Returns the input that the style of `element` under
// `parent` cascades from, having prepared the element for it.
CssCascadeInput cascadeInput(PrCssPresentation* r, PrDomElement* element, const CssComputedStyle* PR_NULLABLE parent,
        CssFontBases rootFont, bool fresh = false, const RawArray<uint32_t>* PR_NULLABLE matched = nullptr,
        uint32_t at = kHashMissing) {
    cssStylePrepare(element);
    startThreads(r);
    CssCascadeInput input{
        .element = element,
        .parent = parent,
        .rootFont = rootFont,
        .viewport = viewportOf(r),
        .fresh = fresh,
        .matched = matched,
        .pseudo = CssPseudo_None,
        .containers = &r->containers,
    };
    if (at != kHashMissing && !fresh)
        input.memo = &r->entries.data[at].memo;
    topLayerInput(r, element, input);
    return input;
}

const CssComputedStyle* cascade(PrCssPresentation* r, PrDomElement* element, const CssComputedStyle* PR_NULLABLE parent,
        CssFontBases rootFont, bool fresh = false, const RawArray<uint32_t>* PR_NULLABLE matched = nullptr,
        uint32_t at = kHashMissing) {
    CssCascadeInput input = cascadeInput(r, element, parent, rootFont, fresh, matched, at);
    return cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
}

// Returns the style of the ::first-line or ::first-letter `pseudo` of `element` under `parent`. The caller owns a
// reference to the style.
const CssComputedStyle* cascadeFirst(PrCssPresentation* r, const PrDomElement* element, CssPseudo pseudo,
        const CssComputedStyle* PR_NULLABLE parent) {
    startThreads(r);
    CssCascadeInput input{
        .element = element,
        .parent = parent,
        .rootFont = r->rootFont,
        .viewport = viewportOf(r),
        .fresh = false,
        .matched = nullptr,
        .pseudo = pseudo,
        .containers = &r->containers,
    };
    return cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
}

// Returns true if a rule of the presentation's set may style a ::first-line or ::first-letter.
bool stylesFirsts(const PrCssPresentation* r) {
    const CssRuleIndex& line = r->rules.filed[CssPseudo_FirstLine];
    const CssRuleIndex& letter = r->rules.filed[CssPseudo_FirstLetter];
    constexpr uint32_t kFirsts = (1u << CssPseudo_FirstLine) | (1u << CssPseudo_FirstLetter);
    return !cssRuleIndexIsEmpty(line) || !cssRuleIndexIsEmpty(letter) || (r->rules.partPseudos & kFirsts) != 0;
}

// Returns the style of the highlight pseudo-element `pseudo` of `element`, which inherits as `highlight` says from
// `parent`, with `originating` the element's own style. The caller owns a reference to the style.
const CssComputedStyle* cascadeHighlight(PrCssPresentation* r, const PrDomElement* element, CssPseudo pseudo,
        CssHighlightParent highlight, const CssComputedStyle* parent, const CssComputedStyle* originating) {
    startThreads(r);
    CssCascadeInput input{
        .element = element,
        .parent = parent,
        .rootFont = r->rootFont,
        .viewport = viewportOf(r),
        .fresh = false,
        .matched = nullptr,
        .pseudo = pseudo,
        .highlight = highlight,
        .originating = originating,
    };
    return cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
}

// Returns the style of the highlight pseudo-element `pseudo` of `element` (css-pseudo-4/#highlight-cascade), or null if
// no rule styles the highlight of the element or of an ancestor, or the element has no style. The caller owns a
// reference to the style. The highlight of an ancestor that no rule matches inherits each property of its parent's, so
// only the highlights that a rule matches are cascaded, under the root element's.
const CssComputedStyle* PR_NULLABLE highlightStyle(PrCssPresentation* r, const PrDomElement* element, CssPseudo pseudo) {
    if (cssRuleIndexIsEmpty(r->rules.filed[pseudo]))
        return nullptr;
    auto styleOf = [&](const PrDomElement* at) -> const CssComputedStyle* {
        uint32_t entry = cssPresentationNodeEntry(r, at);
        return entry != kHashMissing ? r->entries.data[entry].style : nullptr;
    };
    if (styleOf(element) == nullptr)
        return nullptr;
    startThreads(r);
    CssCascadeScratch* scratch = &r->threads.data[0].scratch;
    // The element and the ancestors whose highlights a rule matches, from the element up, and the outermost ancestor.
    RawArray<const PrDomElement*> matched;
    const PrDomElement* root = element;
    for (const PrDomElement* at = element; at != nullptr && styleOf(at) != nullptr;
            at = domElementFromNode(domFlatParent(at))) {
        if (cssCascadeOriginating(&r->rules, scratch, at, 1u << pseudo) != 0)
            matched.push(at);
        root = at;
    }
    if (matched.count == 0)
        return nullptr;
    const CssComputedStyle* rootStyle = styleOf(root);
    const CssComputedStyle* style = cascadeHighlight(r, root, pseudo, CssHighlightParent_Element, rootStyle, rootStyle);
    for (uint32_t i = matched.count; i-- > 0;) {
        const PrDomElement* at = matched.data[i];
        if (at == root)
            continue;
        const CssComputedStyle* inner =
            cascadeHighlight(r, at, pseudo, CssHighlightParent_Highlight, style, styleOf(at));
        cssComputedStyleRelease(style);
        style = inner;
    }
    matched.reset();
    return style;
}

// Brings the ::first-line and ::first-letter styles of the element at `at` up to date under `style`, its style as
// presented. A change to them is noted for the SVG content that reads them. It also marks the element's boxes, so that
// applyFirsts gives them the new styles.
void restyleFirsts(PrCssPresentation* r, uint32_t at, PrDomElement* element, const CssComputedStyle* style) {
    startThreads(r);
    uint32_t originating = cssCascadeOriginating(&r->rules, &r->threads.data[0].scratch, element,
        (1u << CssPseudo_FirstLine) | (1u << CssPseudo_FirstLetter));
    const CssComputedStyle* line = nullptr;
    if ((originating & (1u << CssPseudo_FirstLine)) != 0)
        line = cascadeFirst(r, element, CssPseudo_FirstLine, style);
    const CssComputedStyle* letter = nullptr;
    if ((originating & (1u << CssPseudo_FirstLetter)) != 0)
        letter = cascadeFirst(r, element, CssPseudo_FirstLetter, line != nullptr ? line : style);
    uint32_t i = r->entries.data[at].originates ? firstsOf(r, element) : kHashMissing;
    auto same = [](const CssComputedStyle* PR_NULLABLE a, const CssComputedStyle* PR_NULLABLE b) {
        return a == b ||
            (a != nullptr && b != nullptr && sameStyle(a, b, cssCustomPropertiesEqual(a->custom, b->custom)));
    };
    const CssComputedStyle* oldLine = i != kHashMissing ? r->firsts.data[i].line : nullptr;
    const CssComputedStyle* oldLetter = i != kHashMissing ? r->firsts.data[i].letter : nullptr;
    bool changed = !same(oldLine, line) || !same(oldLetter, letter);
    bool originates = line != nullptr || letter != nullptr;
    if (i != kHashMissing && originates) {
        cssComputedStyleRelease(oldLine);
        cssComputedStyleRelease(oldLetter);
        r->firsts.data[i].line = line;
        r->firsts.data[i].letter = letter;
        r->firsts.data[i].stale = true;
    } else if (i != kHashMissing) {
        dropFirsts(r, i);
    } else if (originates) {
        r->firstsIndex.insert(firstsHash(element), r->firsts.count);
        r->firsts.push(CssPresentationFirsts{
            .element = element,
            .line = line,
            .letter = letter,
            .stale = true,
            .letterBox = kPrLayoutNodeNone,
            .letterSource = kPrLayoutNodeNone,
        });
    }
    r->entries.data[at].originates = originates;
    if (changed)
        svgNote(r, element, CssPresentationSvgNoteKind_Style);
}

// Marks the ::first-line and ::first-letter of `node` and of each of its ancestors stale, because something that their
// boxes depend on changed at `node` (CssPresentationFirsts::stale). Costs nothing on a page where no element originates
// one.
void staleFirsts(PrCssPresentation* r, const PrDomNode* node) {
    if (r->firsts.count == 0)
        return;
    for (const PrDomNode* at = node; at != nullptr; at = domFlatParent(at)) {
        const PrDomElement* element = domElementFromNode(at);
        uint32_t entry = element != nullptr ? cssPresentationNodeEntry(r, element) : kHashMissing;
        if (entry == kHashMissing || !r->entries.data[entry].originates)
            continue;
        uint32_t i = firstsOf(r, element);
        if (i != kHashMissing)
            r->firsts.data[i].stale = true;
    }
}

// How a box takes part in the first formatted line of its block container (css-pseudo-4/#first-text-line).
enum {
    FirstFlow_Skip,                 // out of flow, a marker, or no box: neither on the line nor in its way
    FirstFlow_Inline,               // an inline box, whose content is on the line
    FirstFlow_Atomic,               // an atomic inline: content of the line that holds no text of it
    FirstFlow_Block,                // a block-level box in flow, whose first line may be the container's
};
typedef uint8_t FirstFlow;

// Returns the computed style of the node that the box `box` presents, or null for an anonymous box.
const CssComputedStyle* PR_NULLABLE presentedStyle(const PrCssPresentation* r, PrLayoutNode box) {
    PrDomNode* node = presented(r, box);
    uint32_t at = node != nullptr ? cssPresentationNodeEntry(r, node) : kHashMissing;
    return at != kHashMissing ? r->entries.data[at].style : nullptr;
}

// Returns how the element box `box` takes part in the first formatted line of the block container that holds it.
FirstFlow firstFlowOf(const PrCssPresentation* r, PrLayoutNode box) {
    PrDomNode* node = presented(r, box);
    const CssComputedStyle* style = presentedStyle(r, box);
    if (style == nullptr || (isPseudo(node) && cssPseudoIsMarker(static_cast<CssPresentationPseudo*>(node)->pseudo)))
        return FirstFlow_Skip;
    PrCssKeyword position = cssComputedFirstKeyword(style, PrCssProperty_Position);
    if (cssComputedFirstKeyword(style, PrCssProperty_Float) != PrCssKeyword_None ||
            position == PrCssKeyword_Absolute || position == PrCssKeyword_Fixed)
        return FirstFlow_Skip;
    PrLayoutNodeKind kind = prLayoutNodeKind(r->tree, box);
    if (kind != PrLayoutNodeKind_Element)
        return FirstFlow_Atomic;
    switch (cssComputedFirstKeyword(style, PrCssProperty_Display)) {
        case PrCssKeyword_Inline: return FirstFlow_Inline;
        case PrCssKeyword_InlineBlock:
        case PrCssKeyword_InlineFlex:
        case PrCssKeyword_InlineGrid:
        case PrCssKeyword_InlineTable: return FirstFlow_Atomic;
        default: return FirstFlow_Block;
    }
}

// Returns true if the computed style `style` makes a block container, which ::first-line and ::first-letter apply to
// (css-pseudo-4/#first-text-line): one that lays out its content in lines, not a flex, grid or table container.
bool isBlockContainer(const CssComputedStyle* style) {
    switch (cssComputedFirstKeyword(style, PrCssProperty_Display)) {
        case PrCssKeyword_Block:
        case PrCssKeyword_ListItem:
        case PrCssKeyword_InlineBlock:
        case PrCssKeyword_FlowRoot:
        case PrCssKeyword_TableCell:
        case PrCssKeyword_TableCaption: return true;
        default: return false;
    }
}

// Returns true if `text` holds only white space, which collapses away at the start of a line.
bool onlySpace(PrStringView text) {
    for (size_t i = 0; i < text.size; ++i) {
        if (!prAsciiIsSpace(text.data[i]))
            return false;
    }
    return true;
}

// A box on the first formatted line, and its style there, which the presentation holds a reference to while applyFirsts
// runs.
struct LinedBox {
    PrLayoutNode box;
    const CssComputedStyle* style;
};

// Returns the style of the box `box` on the first formatted line. The style inherits from `parent`, the style of the
// box's parent on that line. Custom properties inherit from `own`, the parent's own style, instead
// (css-pseudo-4/#first-line-inheritance). The caller owns a reference to the style. The box presents an element or a
// ::before or ::after.
const CssComputedStyle* lineStyleOf(PrCssPresentation* r, PrLayoutNode box, const CssComputedStyle* parent,
        const CssComputedStyle* PR_NULLABLE own) {
    PrDomNode* node = presented(r, box);
    bool pseudo = isPseudo(node);
    startThreads(r);
    CssComputedStyle mixed{};
    if (own != nullptr && own->custom != parent->custom) {
        for (uint32_t g = 0; g < CssStyleGroup_Count; ++g)
            mixed.groups[g] = parent->groups[g];
        mixed.custom = own->custom;
        mixed.important = parent->important;
        mixed.locale = parent->locale;
        mixed.appearance = parent->appearance;
        mixed.flags = CssStyleFlags(parent->flags & ~CssStyleFlag_Metrics);
        mixed.legacyItems = parent->legacyItems;
        mixed.font = parent->font;
        parent = &mixed;
    }
    CssCascadeInput input{
        .element = static_cast<const PrDomElement*>(pseudo ? node->parent : node),
        .parent = parent,
        .rootFont = r->rootFont,
        .viewport = viewportOf(r),
        .fresh = false,
        .matched = nullptr,
        .pseudo = pseudo ? static_cast<CssPresentationPseudo*>(node)->pseudo : CssPseudo(CssPseudo_None),
        .containers = &r->containers,
    };
    return cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
}

// Gives the box `box` and the boxes on its first formatted line their records for that line: `style` for the box
// itself, and for each inline box in it, its style under its parent's style there. If only white space and boxes out of
// flow come before a block-level box in flow, the first formatted line is that box's (css-pseudo-4/#first-text-line).
// That box takes the line's styles the same way, with its own ::first-line nested inside the line's. Appends each box
// and its style there to `lined`.
void lineRecords(PrCssPresentation* r, CssPresentationFirsts& firsts, PrLayoutNode box, const CssComputedStyle* style,
        RawArray<LinedBox>& lined, bool container) {
    bool reads = false;
    prLayoutNodeSetFirstLineStyle(r->tree, box, recordOf(r, presented(r, box), style, CssAnimateSideEffects{}, &reads));
    r->readsOutside = r->readsOutside || reads;
    firsts.lined.push(box);
    cssComputedStyleRetain(style);
    lined.push(LinedBox{box, style});
    bool before = false;
    for (PrLayoutNode child = prLayoutNodeFirstChild(r->tree, box); child != kPrLayoutNodeNone;
            child = prLayoutNodeNextSibling(r->tree, child)) {
        PrLayoutNodeKind kind = prLayoutNodeKind(r->tree, child);
        if (child == firsts.letterBox)
            continue;
        if (kind == PrLayoutNodeKind_Text) {
            before = before || !onlySpace(prLayoutNodeText(r->tree, child));
            continue;
        }
        if (kind == PrLayoutNodeKind_LineBreak) {
            before = true;
            continue;
        }
        FirstFlow flow = firstFlowOf(r, child);
        if (flow == FirstFlow_Skip)
            continue;
        if (flow == FirstFlow_Atomic) {
            before = true;
            continue;
        }
        if (flow == FirstFlow_Inline) {
            const CssComputedStyle* inner = lineStyleOf(r, child, style, presentedStyle(r, box));
            lineRecords(r, firsts, child, inner, lined, false);
            cssComputedStyleRelease(inner);
            before = true;
            continue;
        }
        // A block-level box: the line is its own if nothing in flow comes before it in a block container.
        if (!container || before)
            break;
        const CssComputedStyle* inner = lineStyleOf(r, child, style, presentedStyle(r, box));
        const CssComputedStyle* own = inner;
        PrDomNode* node = presented(r, child);
        const PrDomElement* element = domElementFromNode(node);
        if (element != nullptr && isBlockContainer(inner)) {
            if (const CssComputedStyle* nested = cssPresentationPseudoStyleUnder(r, element, CssPseudo_FirstLine, inner))
                own = nested;
        }
        if (isBlockContainer(inner))
            lineRecords(r, firsts, child, own, lined, true);
        if (own != inner)
            cssComputedStyleRelease(own);
        cssComputedStyleRelease(inner);
        break;
    }
}

// The first-letter text that a search found: the text box that holds it, its text, and the letter's bytes in it.
struct FirstLetterText {
    PrLayoutNode box;
    PrStringView text;
    size_t start;
    size_t end;
};

// How the search for the first-letter text in a box ended.
enum {
    LetterSearch_Continue,          // nothing in the box keeps the search from going on past it
    LetterSearch_Found,
    LetterSearch_None,              // other content of the line comes first, so there is no first letter
};
typedef uint8_t LetterSearch;

// Searches the box `box` for the first-letter text of the first formatted line
// (css-pseudo-4/#first-letter-application): the first text in flow, unless an atomic inline or a line break comes
// first. Marker boxes, boxes out of flow and the anonymous boxes of letters already taken are passed over.
LetterSearch findLetter(const PrCssPresentation* r, PrLayoutNode box, bool container, FirstLetterText* out) {
    for (PrLayoutNode child = prLayoutNodeFirstChild(r->tree, box); child != kPrLayoutNodeNone;
            child = prLayoutNodeNextSibling(r->tree, child)) {
        PrLayoutNodeKind kind = prLayoutNodeKind(r->tree, child);
        if (kind == PrLayoutNodeKind_Text) {
            // A text node of the document holds its data. A text box of generated content holds its own text, or the
            // text it held before a letter was taken from it.
            PrDomNode* node = presented(r, child);
            bool data = node != nullptr && domIsText(node);
            PrStringView text;
            if (data)
                text = prRawStringView(&static_cast<PrDomCharacterData*>(node)->data);
            else
                text = prLayoutNodeText(r->tree, child);
            for (uint32_t k = 0; k < r->firsts.count && !data; ++k) {
                const CssPresentationFirsts& taken = r->firsts.data[k];
                if (taken.letterSource == child)
                    text = PrStringView{taken.letterFull.data, taken.letterFull.count};
            }
            if (onlySpace(text))
                continue;
            size_t skip = 0;
            while (skip < text.size && prAsciiIsSpace(text.data[skip]))
                ++skip;
            size_t start = 0;
            size_t end = 0;
            if (!prTextFirstLetter(PrStringView{text.data + skip, text.size - skip}, &start, &end))
                return LetterSearch_None;
            *out = FirstLetterText{child, text, skip + start, skip + end};
            return LetterSearch_Found;
        }
        if (kind == PrLayoutNodeKind_LineBreak)
            return LetterSearch_None;
        FirstFlow flow = firstFlowOf(r, child);
        if (flow == FirstFlow_Skip)
            continue;
        if (flow == FirstFlow_Atomic)
            return LetterSearch_None;
        if (flow == FirstFlow_Inline) {
            LetterSearch found = findLetter(r, child, false, out);
            if (found != LetterSearch_Continue)
                return found;
            continue;
        }
        if (!container)
            return LetterSearch_None;
        const CssComputedStyle* style = presentedStyle(r, child);
        if (style == nullptr || !isBlockContainer(style))
            return LetterSearch_None;
        LetterSearch found = findLetter(r, child, true, out);
        return found == LetterSearch_Continue ? LetterSearch_None : found;
    }
    return LetterSearch_Continue;
}

// Returns true if the box of the first letter of `firsts` is still where applyFirsts put it: before the text box it was
// taken from, which still holds the text after the letter.
bool letterHolds(const PrCssPresentation* r, const CssPresentationFirsts& firsts) {
    if (firsts.letterBox == kPrLayoutNodeNone)
        return true;
    if (!prLayoutNodeIsValid(r->tree, firsts.letterBox) || !prLayoutNodeIsValid(r->tree, firsts.letterSource))
        return false;
    PrStringView rest{firsts.letterFull.data + firsts.letterEnd, firsts.letterFull.count - firsts.letterEnd};
    return prLayoutNodeParent(r->tree, firsts.letterBox) == prLayoutNodeParent(r->tree, firsts.letterSource) &&
        prLayoutNodeNextSibling(r->tree, firsts.letterBox) == firsts.letterSource &&
        prLayoutNodeText(r->tree, firsts.letterSource) == rest;
}

// Returns true if `node`, a node of the document or a pseudo-element, is `scope` or in its flat subtree, or is a
// pseudo-element that one of those originates.
bool presentedWithin(const PrDomNode* node, const PrDomNode* scope) {
    for (const PrDomNode* at = node; at != nullptr; at = isPseudo(at) ? at->parent : domFlatParent(at)) {
        if (at == scope)
            return true;
    }
    return false;
}

// Returns true if the ::first-line or ::first-letter of an element waits to be applied (CssPresentationFirsts::stale),
// as a layout's restyle of a container leaves those that reach outside it (applyFirsts).
bool firstsStale(const PrCssPresentation* r) {
    for (const CssPresentationFirsts& firsts : r->firsts) {
        if (firsts.stale)
            return true;
    }
    return false;
}

// Returns the number of ancestors of `node` in the flat tree.
uint32_t flatDepth(const PrDomNode* node) {
    uint32_t depth = 0;
    for (const PrDomNode* at = domFlatParent(node); at != nullptr; at = domFlatParent(at))
        ++depth;
    return depth;
}

// Gives the boxes of each element that originates a ::first-line or a ::first-letter what that pseudo-element asks
// (css-pseudo-4/#first-line-pseudo, css-pseudo-4/#first-letter-pseudo), once the boxes of an update are in place. The
// boxes on the first formatted line get records for that line (lineRecords). The first-letter text gets a box of its
// own, styled by the ::first-letter, which inherits from the box that holds the text as that box is styled on the first
// line. The text box keeps the text after the letter.
//
// The pseudo-elements of an element and of its ancestors nest (css-pseudo-4/#first-text-line,
// css-pseudo-4/#first-letter-tree), so the elements are applied outermost first. If an ancestor's first line reached an
// element's box, the element keeps the records into which the ancestor's lineRecords nested the element's own
// ::first-line. If an ancestor's letter already holds an element's first-letter text, the element's letter restyles
// that letter's box, with the ancestor's letter as its parent. So the elements whose pseudo-elements may nest, each
// with its nearest ancestor that originates one, are applied together: all of them again if any has a change, or if a
// reconciliation has removed a letter's box from its place. Those of other elements keep their boxes.
//
// A non-null `scope` is a size query container whose content layout restyles (restyleContents), when no box outside its
// flat subtree may change, since layout may be done with it. Then only the elements in the subtree are applied. Another
// element's first line may still reach into the container (css-pseudo-4/#first-text-line), and its group stays stale
// for the update to apply once its layout is done (cssPresentationUpdateLayout).
void applyFirsts(PrCssPresentation* r, const PrDomElement* PR_NULLABLE scope) {
    bool any = false;
    for (uint32_t i = 0; i < r->firsts.count && !any; ++i)
        any = r->firsts.data[i].stale || !letterHolds(r, r->firsts.data[i]);
    if (!any)
        return;
    // Each element's group is the root of a forest of the elements whose pseudo-elements nest.
    RawArray<uint32_t> groups;
    for (uint32_t i = 0; i < r->firsts.count; ++i)
        groups.push(i);
    auto groupOf = [&](uint32_t i) {
        while (groups.data[i] != i)
            i = groups.data[i] = groups.data[groups.data[i]];
        return i;
    };
    for (uint32_t i = 0; i < r->firsts.count; ++i) {
        for (const PrDomNode* at = domFlatParent(r->firsts.data[i].element); at != nullptr; at = domFlatParent(at)) {
            const PrDomElement* element = domElementFromNode(at);
            uint32_t entry = element != nullptr ? cssPresentationNodeEntry(r, element) : kHashMissing;
            if (entry == kHashMissing || !r->entries.data[entry].originates)
                continue;
            uint32_t outer = firstsOf(r, element);
            if (outer != kHashMissing) {
                groups.data[groupOf(i)] = groupOf(outer);
                break;
            }
        }
    }
    // A group is applied if any of its elements needs it and, with a scope, every one is in the scope.
    enum : uint8_t { Group_Kept = 0, Group_Needed = 1, Group_Outside = 2 };
    RawArray<uint8_t> needs;
    for (uint32_t i = 0; i < r->firsts.count; ++i)
        needs.push(Group_Kept);
    for (uint32_t i = 0; i < r->firsts.count; ++i) {
        const CssPresentationFirsts& firsts = r->firsts.data[i];
        uint8_t& group = needs.data[groupOf(i)];
        if (firsts.stale || !letterHolds(r, firsts))
            group |= Group_Needed;
        if (scope != nullptr && !presentedWithin(firsts.element, scope))
            group |= Group_Outside;
    }
    RawArray<uint32_t> order;
    RawArray<uint32_t> depths;
    for (uint32_t i = 0; i < r->firsts.count; ++i) {
        CssPresentationFirsts& firsts = r->firsts.data[i];
        depths.push(flatDepth(firsts.element));
        uint8_t group = needs.data[groupOf(i)];
        if (group == (Group_Needed | Group_Outside))
            firsts.stale = true;
        if (group != Group_Needed)
            continue;
        firsts.stale = false;
        clearFirsts(r, firsts);
        order.push(i);
    }
    groups.reset();
    needs.reset();
    sortItems(order.span(), [&](uint32_t a, uint32_t b) { return depths.data[a] < depths.data[b]; });
    RawArray<LinedBox> lined;
    // The held style of the letter's box for each entry of CssPresentation::firsts, or null.
    RawArray<const CssComputedStyle*> letters;
    for (uint32_t i = 0; i < r->firsts.count; ++i)
        letters.push(nullptr);
    for (uint32_t o = 0; o < order.count; ++o) {
        uint32_t i = order.data[o];
        CssPresentationFirsts& firsts = r->firsts.data[i];
        uint32_t at = cssPresentationNodeEntry(r, firsts.element);
        // A text field's text is not its content, so neither pseudo-element reaches it (csswg-drafts/issues/13926). A
        // replaced element is no block container, whatever its display (css-display-3/#replaced-element).
        if (at == kHashMissing || !r->entries.data[at].boxed || r->entries.data[at].layoutNode == kPrLayoutNodeNone ||
                r->entries.data[at].style == nullptr || !isBlockContainer(r->entries.data[at].style) ||
                isTextField(firsts.element) ||
                (prLayoutNodeKind(r->tree, r->entries.data[at].layoutNode) & PrLayoutNodeKindFlag_Element) == 0)
            continue;
        PrLayoutNode box = r->entries.data[at].layoutNode;
        bool reached = false;
        for (uint32_t k = 0; k < lined.count && !reached; ++k)
            reached = lined.data[k].box == box;
        if (firsts.line != nullptr && !reached)
            lineRecords(r, firsts, box, firsts.line, lined, true);
        FirstLetterText letter{};
        if (firsts.letter == nullptr || findLetter(r, box, true, &letter) != LetterSearch_Found)
            continue;
        // The letter inherits from the box around its text, as styled on the first line if it has a style there, or
        // from an ancestor's letter around the same text.
        PrLayoutNode holder = prLayoutNodeParent(r->tree, letter.box);
        const CssComputedStyle* parent = presentedStyle(r, holder);
        for (uint32_t k = 0; k < lined.count; ++k) {
            if (lined.data[k].box == holder)
                parent = lined.data[k].style;
        }
        uint32_t outer = kHashMissing;
        for (uint32_t k = 0; k < r->firsts.count && outer == kHashMissing; ++k) {
            if (k != i && letters.data[k] != nullptr && r->firsts.data[k].letterSource == letter.box)
                outer = k;
        }
        if (outer != kHashMissing)
            parent = letters.data[outer];
        const CssComputedStyle* style =
            parent != nullptr ? cascadeFirst(r, firsts.element, CssPseudo_FirstLetter, parent) : nullptr;
        if (style == nullptr)
            continue;
        bool reads = false;
        PrLayoutStyleIndex record = project(r, style, Presentation{}, CssAnimateSideEffects{}, &reads);
        r->readsOutside = r->readsOutside || reads;
        if (outer != kHashMissing) {
            // The innermost letter's style is the box's.
            prLayoutNodeSetStyle(r->tree, r->firsts.data[outer].letterBox, record);
            cssComputedStyleRelease(letters.data[outer]);
            letters.data[outer] = style;
            continue;
        }
        letters.data[i] = style;
        firsts.letterFull.append(letter.text.data, uint32_t(letter.text.size));
        firsts.letterStart = uint32_t(letter.start);
        firsts.letterEnd = uint32_t(letter.end);
        firsts.letterSource = letter.box;
        firsts.letterBox = prLayoutNodeCreateElement(r->tree, kPrLayoutNodeNone, record);
        prLayoutNodeSetRendered(r->tree, firsts.letterBox, PrLayoutRenderedFlag_Inline);
        prLayoutNodeCreateText(r->tree, firsts.letterBox,
            PrStringView{letter.text.data + letter.start, letter.end - letter.start});
        prLayoutTreeInsert(r->tree, holder, firsts.letterBox, letter.box);
        prLayoutNodeSetText(r->tree, letter.box,
            PrStringView{letter.text.data + letter.end, letter.text.size - letter.end});
    }
    for (uint32_t k = 0; k < lined.count; ++k)
        cssComputedStyleRelease(lined.data[k].style);
    for (uint32_t k = 0; k < letters.count; ++k)
        cssComputedStyleRelease(letters.data[k]);
    lined.reset();
    letters.reset();
    order.reset();
    depths.reset();
}

// Releases the styles computed ahead that the walk did not take.
void dropPrefetch(PrCssPresentation* r) {
    for (uint32_t i = r->prefetchNext; i < r->prefetched.count; ++i)
        cssComputedStyleRelease(r->prefetched.data[i].style);
    r->prefetched.clear();
    r->prefetchNext = 0;
}

// Returns the style that a prefetch computed for `element` under `parentStyle`, or null if there is none. The walk
// takes prefetched styles in tree order. A style computed under a different parent style is dropped, and the walk
// computes the element's style itself. This happens if the parent presents an animation, which the cascade does not,
// and then to the parent's descendants, which were computed under the dropped style. The walk takes an element's style
// only after its parent's, so the parent style that a prefetch read is still held if the walk took it, and then its
// address tells whether the walk's parent style is the same. A dropped style may be freed and its address reused. A
// prefetch computes no element's place in the top layer, whose ancestors' styles decide whether it renders there
// (layerHolds), and so the style of an element that the top layer holds is dropped too.
const CssComputedStyle* PR_NULLABLE takePrefetched(PrCssPresentation* r, const PrDomElement* element,
        const CssComputedStyle* PR_NULLABLE parentStyle, uint32_t* generating) {
    if (r->prefetchNext == r->prefetched.count)
        return nullptr;
    // The walk visits the prefetched elements in tree order, among other elements that it computes as it goes.
    CssPresentationPrefetch& next = r->prefetched.data[r->prefetchNext];
    if (next.element != element)
        return nullptr;
    ++r->prefetchNext;
    const CssComputedStyle* style = next.style;
    *generating = next.generating;
    bool parentTaken = next.parent == kHashMissing || r->prefetched.data[next.parent].taken;
    if (!parentTaken || next.parentStyle != parentStyle ||
            (element->document->topLayer.count != 0 && domTopLayerContains(element))) {
        cssComputedStyleRelease(style);
        style = nullptr;
    } else {
        ++r->accrued.elementsStyledAhead;
    }
    next.taken = style != nullptr;
    if (r->prefetchNext == r->prefetched.count) {
        r->prefetched.clear();
        r->prefetchNext = 0;
    }
    return style;
}

// Drops the styles that a prefetch computed for the flat descendants of `element`, whose content the walk leaves to
// layout, so that the walk takes the styles that follow them.
void dropPrefetchedWithin(PrCssPresentation* r, const PrDomElement* element) {
    while (r->prefetchNext != r->prefetched.count && r->prefetched.data[r->prefetchNext].element != element &&
            presentedWithin(r->prefetched.data[r->prefetchNext].element, element)) {
        cssComputedStyleRelease(r->prefetched.data[r->prefetchNext].style);
        ++r->prefetchNext;
    }
    if (r->prefetchNext == r->prefetched.count) {
        r->prefetched.clear();
        r->prefetchNext = 0;
    }
}

// Leaves to layout the content of `element`, at entry `at` and styled by `style`, which a walk restyles whole, if
// `element` is a size query container that defers it (defersContents). `rematch` says whether what the content matches
// may have changed, and `wasDeferred` whether an earlier restyle left it to layout as well. Returns true if it does.
bool deferContents(PrCssPresentation* r, PrDomElement* element, uint32_t at, const CssComputedStyle* style,
        bool rematch, bool wasDeferred) {
    if (!defersContents(element, style))
        return false;
    r->entries.data[at].contentsDeferred = true;
    r->entries.data[at].contentsRematch = rematch || r->features.count != 0;
    if (!wasDeferred) {
        domNodeRetain(element);
        r->deferredContents.push(element);
    }
    dropPrefetchedWithin(r, element);
    return true;
}

// --- Container queries ---

// Keeps of the axes in which `at` was given a size those in which its style still lets layout give one: a style that a
// change gives it may leave its box no size containment before the walk reaches it and forgets the size.
void maskSized(CssContainerAncestor* at) {
    if (at->sized == 0)
        return;
    if (at->style == nullptr || !queryContainable(at->element, at->style))
        at->sized = 0;
    else
        at->sized &= cssContainerSizeAxes(at->style);
}

// Fills `at` with what container queries read of `element`: its presented style, and the size of its content box that
// layout last styled its content for (CssPresentationEntry::querySize) in the axes that the style still has one in.
void describeAncestor(const PrCssPresentation* r, const PrDomElement* element, CssContainerAncestor* at) {
    uint32_t entry = cssPresentationNodeEntry(r, element);
    const CssPresentationEntry* described = entry != kHashMissing ? &r->entries.data[entry] : nullptr;
    at->element = element;
    at->style = described != nullptr ? described->style : nullptr;
    at->size = described != nullptr ? described->querySize : PrVec2{};
    at->sized = described != nullptr ? described->querySized : 0;
    maskSized(at);
}

// Moves `at` to the next flat tree ancestor that is an element, from the entries of the presentation `context`
// (CssPresentation::containers). A cursor past the first is left as it is, which a source that continues from these
// ancestors keeps for its own.
bool nextAncestor(const void* PR_NULLABLE context, CssContainerAncestor* at) {
    const PrCssPresentation* r = static_cast<const PrCssPresentation*>(context);
    const PrDomElement* next =
        at->cursor == 0 && at->self ? at->element : domElementFromNode(domFlatParent(at->element));
    if (next == nullptr)
        return false;
    describeAncestor(r, next, at);
    if (at->cursor == 0)
        at->cursor = 1;
    return true;
}

// The ancestors that the container queries of a prefetched element select from: its prefetched ancestors, whose styles
// the prefetch computed before its own, then the subtree's root and its ancestors, whose styles the entries hold.
struct PrefetchAncestors {
    const PrCssPresentation* presentation;
    uint32_t index;                 // the element's index among the prefetched elements
};

// The cursor of an ancestor of a prefetched element past the prefetched elements (CssContainerAncestor::cursor).
constexpr uint32_t kPastPrefetched = UINT32_MAX;

// Moves `at` to the next flat tree ancestor of a prefetched element (PrefetchAncestors). A cursor of a prefetched
// ancestor is its index plus one.
bool nextPrefetched(const void* PR_NULLABLE context, CssContainerAncestor* at) {
    const PrefetchAncestors& ancestors = *static_cast<const PrefetchAncestors*>(context);
    const PrCssPresentation* r = ancestors.presentation;
    if (at->cursor != kPastPrefetched) {
        uint32_t from = at->cursor == 0 ? ancestors.index : at->cursor - 1;
        uint32_t parent = r->prefetched.data[from].parent;
        if (parent == kHashMissing) {
            at->element = r->prefetched.data[from].element;
            at->cursor = kPastPrefetched;
            return nextAncestor(r, at);
        }
        const CssPresentationPrefetch& above = r->prefetched.data[parent];
        describeAncestor(r, above.element, at);
        at->style = above.style;
        maskSized(at);
        at->cursor = parent + 1;
        return true;
    }
    return nextAncestor(r, at);
}

// The state that the threads of a prefetch share.
struct PrefetchJob {
    PrCssPresentation* presentation;
    const CssComputedStyle* root;   // style of the subtree's root
    CssFontBases rootFont;          // font bases of the document root, for root-relative lengths
    uint32_t slices;                // number of slices that the tasks are dealt among
};

// Returns the style of a prefetched element's parent, which was computed before the element.
const CssComputedStyle* parentOf(const PrefetchJob& job, const CssPresentationPrefetch& entry) {
    return entry.parent == kHashMissing ? job.root : job.presentation->prefetched.data[entry.parent].style;
}

// Computes the styles of slice `slice` of the tasks. A slice holds every task whose index modulo the number of slices
// is the slice's index. Each task's subtree is computed with each style after its parent's, using the slice's own
// builder and scratch, whichever thread runs it. A slice finds the same styles cached in its scratch whichever thread
// runs it and whenever it runs, so that a restyle does the same work in every run.
void runPrefetch(void* PR_NULLABLE context, uint32_t slice, uint32_t) {
    PrefetchJob* job = static_cast<PrefetchJob*>(context);
    PrCssPresentation* r = job->presentation;
    CssPresentationThread& t = r->threads.data[slice];
    for (uint32_t task = slice; task < r->tasks.count; task += job->slices) {
        uint32_t start = r->tasks.data[task];
        uint32_t end = r->prefetched.data[start].end;
        for (uint32_t i = start; i < end; ++i) {
            CssPresentationPrefetch& entry = r->prefetched.data[i];
            if (entry.style != nullptr)
                continue;
            entry.parentStyle = parentOf(*job, entry);
            PrefetchAncestors ancestors{r, i};
            CssContainerSource containers{nextPrefetched, &ancestors};
            CssCascadeInput input{
                .element = entry.element,
                .parent = entry.parentStyle,
                .rootFont = job->rootFont,
                .viewport = viewportOf(r),
                .fresh = false,
                .matched = entry.matched,
                .pseudo = CssPseudo_None,
                .containers = &containers,
            };
            entry.style = cssCascadeStyle(&r->rules, &t.builder, &t.scratch, input);
            if (entry.matched == nullptr)
                entry.generating = cssCascadeGenerating(&r->rules, &t.scratch, entry.element);
            // Each slice keeps the matches of its own elements, in entries that the walk does not move while the
            // threads run.
            if (entry.entry != kHashMissing && entry.matched == nullptr)
                keepMatches(r, entry.entry, t.scratch);
        }
    }
}

// Computes the styles of the descendants of `element`, whose style is `style`, ahead of a walk that restyles each of
// them. Divides the subtrees among the presentation's threads. Wakes a thread for each kPrefetchPerThread elements, and
// does nothing for fewer than two threads' worth. `rematch` says whether what the descendants match may have changed.
// If it has not, each descendant takes what it matched last, unless its own change, or the change of an element between
// it and `element`, can change that. If `defers`, the walk leaves to layout the content of the size query containers
// among the descendants (Walk::defers), and none of it is computed: those that are containers as they were last styled.
void prefetch(PrCssPresentation* r, PrDomElement* element, const CssComputedStyle* style, CssFontBases rootFont, bool rematch,
        bool defers) {
    if (r->prefetchNext != r->prefetched.count || domAgentRestyleWidth(r->agent) == 1)
        return;
    // Lists the descendant elements in tree order, each with its parent's index and the end of its subtree.
    RawArray<uint32_t> open;
    DomFlatWalk walk;
    bool skip = false;
    for (PrDomNode* n = domFlatWalkNext(walk, element, element); n != nullptr; n = domFlatWalkNext(walk, element, n, skip)) {
        skip = false;
        PrDomElement* e = domElementFromNode(n);
        if (e == nullptr)
            continue;
        uint32_t entry = cssPresentationNodeEntry(r, e);
        PrDomNode* flatParent = domFlatParent(e);
        while (open.count != 0 && r->prefetched.data[open.last()].element != flatParent) {
            r->prefetched.data[open.last()].end = r->prefetched.count;
            open.pop();
        }
        cssStylePrepare(e);
        uint32_t parent = open.count != 0 ? open.last() : kHashMissing;
        bool above = parent != kHashMissing ? r->prefetched.data[parent].rematch : rematch;
        bool own = above || (e->pending & DomStyleFlag_Self) != 0 ||
            (r->features.count != 0 && carries(e, r->features.data, r->features.count));
        const RawArray<uint32_t>* matched = !own && entry != kHashMissing ? cachedMatches(r, entry) : nullptr;
        bool below = above || (e->pending & (DomStyleFlag_Subtree | DomStyleFlag_Features)) != 0;
        r->prefetched.push(CssPresentationPrefetch{
            .element = e,
            .parent = parent,
            .end = 0,
            .style = nullptr,
            .parentStyle = nullptr,
            .entry = entry,
            .matched = matched,
            .rematch = below,
            .taken = false,
            .generating = kGeneratingUnknown,
        });
        open.push(r->prefetched.count - 1);
        if (defers && entry != kHashMissing && r->entries.data[entry].style != nullptr)
            skip = defersContents(e, r->entries.data[entry].style);
    }
    while (open.count != 0) {
        r->prefetched.data[open.last()].end = r->prefetched.count;
        open.pop();
    }
    open.reset();
    domFlatWalkReset(walk);
    uint32_t count = r->prefetched.count;
    startThreads(r);
    uint32_t width = count / kPrefetchPerThread;
    PrTaskPool* pool = width >= 2 ? domAgentRestylePool(r->agent) : nullptr;
    if (pool == nullptr) {
        r->prefetched.clear();
        return;
    }
    // The presentation's threads are as many as the agent's restyle width, which is no wider than the pool.
    if (width > r->threads.count)
        width = r->threads.count;
    // Tasks are subtrees. A subtree much larger than its share is split: its root is computed here, and the subtrees of
    // its children become tasks in its place.
    PrefetchJob job{r, style, rootFont, width};
    uint32_t share = count / (width * 4);
    r->tasks.clear();
    for (uint32_t i = 0; i < count; i = r->prefetched.data[i].end)
        r->tasks.push(i);
    for (uint32_t k = 0; k < r->tasks.count;) {
        uint32_t root = r->tasks.data[k];
        CssPresentationPrefetch& entry = r->prefetched.data[root];
        if (entry.end - root <= share || entry.end - root == 1) {
            ++k;
            continue;
        }
        entry.parentStyle = parentOf(job, entry);
        PrefetchAncestors ancestors{r, root};
        CssContainerSource containers{nextPrefetched, &ancestors};
        CssCascadeInput input{
            .element = entry.element,
            .parent = entry.parentStyle,
            .rootFont = rootFont,
            .viewport = viewportOf(r),
            .fresh = false,
            .matched = entry.matched,
            .pseudo = CssPseudo_None,
            .containers = &containers,
        };
        entry.style = cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
        if (entry.matched == nullptr)
            entry.generating = cssCascadeGenerating(&r->rules, &r->threads.data[0].scratch, entry.element);
        if (entry.entry != kHashMissing && entry.matched == nullptr)
            keepMatches(r, entry.entry, r->threads.data[0].scratch);
        r->tasks.data[k] = r->tasks.data[r->tasks.count - 1];
        r->tasks.pop();
        for (uint32_t i = root + 1; i < entry.end; i = r->prefetched.data[i].end)
            r->tasks.push(i);
    }
    // The states that selectors read look up elements by ID. A lookup writes what it finds unless it was already found,
    // so the IDs are resolved here, before the threads run.
    if (r->rules.reads.states)
        domResolveIds(r->document);
    prTaskPoolRun(pool, width, width, runPrefetch, &job);
}

void releaseDroppedQueue(PrCssPresentation* r) {
    for (uint32_t i = 0; i < r->boxQueueDropped.count; ++i)
        domNodeRelease(const_cast<PrDomNode*>(r->boxQueueDropped.data[i]));
    r->boxQueueDropped.clear();
}

// Queues box operations for the entry's box. Applying them makes or erases the box as `boxed` says, and performs `ops`.
void queueBox(PrCssPresentation* r, uint32_t at, CssPresentationBoxOps ops) {
    CssPresentationEntry& entry = r->entries.data[at];
    if ((entry.ops & CssPresentationBoxOp_Queued) == 0)
        r->boxQueue.push(entry.node);
    entry.ops |= ops | CssPresentationBoxOp_Queued;
}

// Queues the boxes whose records a change of kind `change` at `node` reaches to be projected again when this update
// applies its boxes, for a change that the update's own walk makes after it has passed some of them.
void requeueReach(PrCssPresentation* r, PrDomNode* PR_NULLABLE node, CssBoxChange change) {
    eachReach(r, node, change, [&](PrDomElement* at) {
        uint32_t entry = cssPresentationNodeEntry(r, at);
        if (entry != kHashMissing && r->entries.data[entry].node != nullptr && r->entries.data[entry].boxed)
            queueBox(r, entry, CssPresentationBoxOp_Style);
    });
}

// Prepares the presentation's threads for a walk of the document, which may follow changes to the tree that their
// matchers learned of.
void startWalk(PrCssPresentation* r) {
    startThreads(r);
    for (uint32_t i = 0; i < r->threads.count; ++i)
        cssCascadeScratchForget(&r->threads.data[i].scratch);
    cssSiblingCounterForget(&r->keyframeSiblings);
}

// Records what the cascades read of the sizes of query containers: each reader queries containers, each container keeps
// the truth that each condition of @container rules gave at its size (CssPresentationEntry::queryReads), and the axes
// that container-relative lengths read of it (CssPresentationEntry::lengthAxes).
void noteQueryReads(PrCssPresentation* r, RawArray<CssContainerRead>& reads) {
    for (const CssContainerRead& read : reads) {
        uint32_t reader = cssPresentationNodeEntry(r, read.reader);
        if (reader != kHashMissing) {
            r->entries.data[reader].queries = true;
            r->queried = true;
        }
        uint32_t container = read.container != nullptr ? cssPresentationNodeEntry(r, read.container) : kHashMissing;
        if (container == kHashMissing)
            continue;
        // A pseudo-element's query of its originating element, which the container's own walk restyles.
        if (read.reader == read.container)
            r->entries.data[container].queriesSelf = true;
        if (read.condition == kCssContainerNone) {
            r->entries.data[container].lengthAxes |= read.axis;
            continue;
        }
        RawArray<CssPresentationQueryRead>& kept = r->entries.data[container].queryReads;
        bool found = false;
        for (CssPresentationQueryRead& was : kept) {
            if (was.condition == read.condition) {
                was.truth = read.truth;
                found = true;
                break;
            }
        }
        if (!found)
            kept.push(CssPresentationQueryRead{read.condition, read.truth});
    }
    reads.clear();
}

// Takes from the presentation's threads what the styles that a walk computed read, and forgets the tree that their
// matchers learned of.
void takeWalkReads(PrCssPresentation* r) {
    for (uint32_t i = 0; i < r->threads.count; ++i) {
        CssCascadeScratch& scratch = r->threads.data[i].scratch;
        cssPresentationReadStructure(r, scratch.structure.span());
        r->readsViewport = r->readsViewport || scratch.readsViewport;
        r->countsSiblings = r->countsSiblings || scratch.siblings.readStructure;
        cssMediaReadsAdd(&r->mediaReads, scratch.mediaReads);
        noteQueryReads(r, scratch.containerReads);
        r->accrued.elementsStyledCached += scratch.matchedHits;
        scratch.matchedHits = 0;
        cssCascadeScratchForget(&scratch);
    }
    r->countsSiblings = r->countsSiblings || r->keyframeSiblings.readStructure;
    cssSiblingCounterForget(&r->keyframeSiblings);
}

// Marks for a restyle each element whose style queried a container's size, in the flat subtree of `element` without
// `element`, so that its container queries are evaluated again. The marks reach up to `element` alone if `within` is
// set, for a walk that visits `element` now, and to the root otherwise. Returns true if it marked any.
bool markQueries(PrCssPresentation* r, PrDomElement* element, bool within) {
    bool marked = false;
    DomFlatWalk walk;
    for (PrDomNode* n = domFlatWalkNext(walk, element, element); n != nullptr; n = domFlatWalkNext(walk, element, n)) {
        uint32_t at = cssPresentationNodeEntry(r, n);
        if (at == kHashMissing || !r->entries.data[at].queries)
            continue;
        marked = true;
        if (!within) {
            mark(n, DomStyleFlag_Self);
            continue;
        }
        n->pending |= DomStyleFlag_Self;
        for (PrDomNode* up = domFlatParent(n); up != nullptr && up != element; up = domFlatParent(up)) {
            if ((up->pending & DomStyleFlag_Descendant) != 0)
                break;
            up->pending |= DomStyleFlag_Descendant;
        }
    }
    domFlatWalkReset(walk);
    return marked;
}

// Forgets what the content of each size query container read of it, whose conditions a new rule set numbers anew, and
// marks each element whose style read a container's size, so that the next walk evaluates its queries in the new set.
void forgetQueryReads(PrCssPresentation* r) {
    for (uint32_t i = 0; i < r->entries.count; ++i) {
        CssPresentationEntry& entry = r->entries.data[i];
        entry.queryReads.clear();
        entry.lengthAxes = 0;
        entry.queriesSelf = false;
        if (entry.queries && entry.node != nullptr && domElementFromNode(const_cast<PrDomNode*>(entry.node)) != nullptr)
            mark(const_cast<PrDomNode*>(entry.node), DomStyleFlag_Self);
    }
}

// Returns true if what container queries read of an element's style differs between `old` and `style`: whether it is a
// query container and of which kind, its names, its writing mode, and its font, which the lengths of a size query
// resolve against (css-conditional-5/#container-rule). A change to its custom properties, which style queries read,
// restyles every descendant.
bool queriedChanged(const CssComputedStyle* old, const CssComputedStyle* style) {
    if (old->groups[CssStyleGroup_Box] != style->groups[CssStyleGroup_Box]) {
        if (!cssValueRunEquals(cssComputedValue(old, PrCssProperty_ContainerType),
                cssComputedValue(style, PrCssProperty_ContainerType)) ||
                !cssValueRunEquals(cssComputedValue(old, PrCssProperty_ContainerName),
                    cssComputedValue(style, PrCssProperty_ContainerName)))
            return true;
    }
    CssFontBases was = cssStyleFontBases(old);
    CssFontBases now = cssStyleFontBases(style);
    return was.em != now.em || was.lh != now.lh || cssComputedFirstKeyword(old, PrCssProperty_WritingMode) !=
        cssComputedFirstKeyword(style, PrCssProperty_WritingMode);
}

// The state of one update as it walks the document.
struct Walk {
    PrCssPresentation* presentation;
    bool all;                       // every element is restyled
    bool parallel;                  // a restyle of whole subtrees divides them among the agent's pool
    CssFontBases rootFont;          // font bases of the root, for root-relative lengths
    PrDomElement* PR_NULLABLE body; // the body element (html/#the-body-element-2)

    // The elements visited are in the flat subtree of a size query container, or are its pseudo-elements, which layout
    // may restyle again in the update (CssPresentationDeferredAnimation).
    bool contained;

    // The size query container whose content layout restyles (restyleContents), if the walk is that restyle, and
    // whether the walk leaves to layout the content of the other containers that it would restyle whole
    // (CssPresentationEntry::contentsDeferred). Layout restyles the content of a container that it lays out, at the
    // size that it gives it. One whose box it keeps as it was leaves the content to the update, which styles it after
    // the layout and lays out again what that changes.
    const PrDomElement* PR_NULLABLE scope;
    bool defers;
};

// Decides whether a text node has a box, which it has if its parent has a box and the node has data. Returns true if
// this made or erased a box.
bool visitText(Walk& w, PrDomNode* node, bool parentBox) {
    PrCssPresentation* r = w.presentation;
    DomStyleFlags flags = node->pending;
    node->pending = 0;
    PrStringView data = prRawStringView(&static_cast<PrDomCharacterData*>(node)->data);
    bool box = parentBox && data.size != 0;
    uint32_t at = cssPresentationNodeEntry(r, node);
    if (!box) {
        if (at == kHashMissing || !r->entries.data[at].boxed)
            return false;
        r->entries.data[at].boxed = false;
        queueBox(r, at, 0);
        return true;
    }
    at = entryFor(r, node);
    if (!r->entries.data[at].boxed) {
        r->entries.data[at].boxed = true;
        queueBox(r, at, CssPresentationBoxOp_Text);
        staleFirsts(r, node);
        return true;
    }
    if ((flags & DomStyleFlag_Self) != 0) {
        queueBox(r, at, CssPresentationBoxOp_Text);
        staleFirsts(r, node);
    }
    return false;
}

// Returns the record that the text of an element of display contents is set in. This is the element's own record,
// because its children's properties inherit from it. Returns kPrLayoutStyleNone for an element that has a box, whose
// text uses the record of the box.
PrLayoutStyleIndex textStyleOf(PrCssPresentation* r, const PrDomElement* element) {
    uint32_t at = cssPresentationNodeEntry(r, element);
    if (at == kHashMissing || !r->entries.data[at].contents)
        return kPrLayoutStyleNone;
    return projectEntry(r, r->entries.data[at]);
}

// Puts `node`, the box of a child of the box `box`, at `next`, the place of the next child.
void placeBox(PrCssPresentation* r, PrLayoutNode box, PrLayoutNode node, PrLayoutNode& next) {
    if (node == next) {
        next = prLayoutNodeNextSibling(r->tree, next);
        return;
    }
    if (prLayoutNodeParent(r->tree, node) != kPrLayoutNodeNone)
        prLayoutTreeRemove(r->tree, node);
    prLayoutTreeInsert(r->tree, box, node, next);
}

// Puts the box of the element's pseudo-element at `which` of CssPresentationEntry::pseudos under `box` at `next`, if it
// has one.
void placePseudo(PrCssPresentation* r, const PrDomElement* element, uint32_t which, PrLayoutNode box, PrLayoutNode& next) {
    uint32_t at = cssPresentationNodeEntry(r, element);
    CssPresentationPseudo* pseudo = at != kHashMissing ? r->entries.data[at].pseudos[which] : nullptr;
    uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(r, pseudo) : kHashMissing;
    if (own != kHashMissing && r->entries.data[own].layoutNode != kPrLayoutNodeNone)
        placeBox(r, box, r->entries.data[own].layoutNode, next);
}

// Returns true if `style` is the style of an element rendered in the top layer (css-position-4/#top-layer), whose box,
// if it has one, is a root of the layout tree, which the viewport lays out over the root's (layoutRootsOf).
bool rendersInTopLayer(const CssComputedStyle* PR_NULLABLE style) {
    return style != nullptr && (style->flags & CssStyleFlag_TopLayer) != 0;
}

// Returns true if an element rendered in the top layer at the entry `at` is a root of the layout tree.
bool layeredRoot(const PrCssPresentation* r, uint32_t at) {
    return at != kHashMissing && !isPseudo(r->entries.data[at].node) && rendersInTopLayer(r->entries.data[at].style);
}

// Returns true if `element`, styled by `style`, generates a box, where `parentBox` says whether its parent's box holds
// its children's. A foreignObject of SVG content has a box of its own, a root of the layout tree, whatever its
// parent's. An element rendered in the top layer has one only where its parent's box would hold it, which no ancestor
// of display none or replaced element does (css-position-4/#top-styling).
bool generatesOwnBox(const PrDomElement* element, const CssComputedStyle* style, bool parentBox) {
    return (parentBox || isForeignRoot(element)) && generatesBox(element, style);
}

// Marks for a restyle each element of the top layer in the flat subtree of `element`, without `element`, whose display
// or boxes changed. Those decide whether the elements of the top layer render there (layerHolds) and have a box
// (generatesOwnBox), which is a root, apart from the boxes of the subtree that come and go with the element's. The
// marks reach up to `element`, for a walk that visits it now. Returns true if it marked any.
bool markLayered(PrCssPresentation* r, PrDomElement* element) {
    bool marked = false;
    for (PrDomElement* layered : r->document->topLayer) {
        if (layered == element || !presentedWithin(layered, element))
            continue;
        marked = true;
        layered->pending |= DomStyleFlag_Self;
        for (PrDomNode* up = domFlatParent(layered); up != nullptr && up != element; up = domFlatParent(up)) {
            if ((up->pending & DomStyleFlag_Descendant) != 0)
                break;
            up->pending |= DomStyleFlag_Descendant;
        }
    }
    return marked;
}

// Puts the boxes of the element's children under `box`, from `next` on, in their order, between the boxes of its
// ::before and its ::after (css-pseudo-4/#generated-content). The box of its ::marker comes first, ahead of ::before
// (css-lists-3/#marker-pseudo). The root's page-margin boxes follow its ::after. A text control's ::field-content
// follows ::before. A child of display contents is replaced by the boxes of its own children, and its text is set in
// its record. A child rendered in the top layer, and its ::backdrop, have boxes of their own, which are roots
// (layoutRootsOf).
void placeChildren(PrCssPresentation* r, const PrDomElement* element, PrLayoutNode box, PrLayoutNode& next) {
    PrLayoutStyleIndex textStyle = kPrLayoutStyleNone;
    bool styled = false;
    placePseudo(r, element, kMarkerPseudo, box, next);
    placePseudo(r, element, kBeforePseudo, box, next);
    placePseudo(r, element, kFieldContentPseudo, box, next);
    domFlatEach(element, [&](PrDomNode* child) PR_FORCE_INLINE_LAMBDA {
        uint32_t at = cssPresentationNodeEntry(r, child);
        if (at != kHashMissing && r->entries.data[at].contents) {
            placeChildren(r, static_cast<const PrDomElement*>(child), box, next);
            return;
        }
        PrLayoutNode node = at != kHashMissing ? r->entries.data[at].layoutNode : PrLayoutNode(kPrLayoutNodeNone);
        if (node == kPrLayoutNodeNone || layeredRoot(r, at))
            return;
        if (domIsText(child)) {
            if (!styled)
                textStyle = textStyleOf(r, element);
            styled = true;
            prLayoutNodeSetStyle(r->tree, node, textStyle);
        }
        placeBox(r, box, node, next);
    });
    placePseudo(r, element, kAfterPseudo, box, next);
    // A paged presentation's page-margin boxes are the last children of the root's box. One erased with an earlier
    // root's box is gone.
    if (box == r->root) {
        for (uint32_t i = 0; i < r->pageMargins.nodes.count; ++i) {
            PrLayoutNode margin = r->pageMargins.nodes.data[i];
            if (prLayoutNodeIsValid(r->tree, margin))
                placeBox(r, box, margin, next);
        }
    }
}

// Puts the boxes of the element's children under its box, in their order, and removes the boxes that belong to no
// child. A box already in its place stays, so that children added after the others move nothing. The children's boxes
// keep their contents.
void reconcile(PrCssPresentation* r, PrDomElement* element, PrLayoutNode box) {
    PrLayoutNode next = prLayoutNodeFirstChild(r->tree, box);
    placeChildren(r, element, box, next);
    while (next != kPrLayoutNodeNone) {
        PrLayoutNode after = prLayoutNodeNextSibling(r->tree, next);
        prLayoutTreeRemove(r->tree, next);
        next = after;
    }
}

// Returns true if the pseudo-element `pseudo` of `element`, styled by `style`, generates a box.
//
// A ::before or ::after generates one if its content is neither none nor normal, which computes to none
// (css-content-3/#valdef-content-none), and its display generates one. display: contents generates none for now. Nor
// does a table column or column group, which is not in a table, and renders nothing of its own or of its content
// (CSS2/tables.html#columns).
//
// A list item's ::marker generates one if its content is not none, and if a content of normal has a marker image or a
// marker string to show (css-lists-3/#content-property). Its display does not apply to it.
//
// A text field's ::field-content generates one if its content is not none and its display generates one. It is the
// field's text, which content normal leaves empty until the field holds a value.
//
// A ::backdrop generates one while its element is rendered in the top layer, if its content is not none and its display
// generates one (css-position-4/#backdrop). Its content does not default to none, as that of ::before does.
bool generatesPseudo(const PrDomElement* element, CssPseudo pseudo, const CssComputedStyle* style) {
    PrCssKeyword content = cssComputedFirstKeyword(style, PrCssProperty_Content);
    if (pseudo == CssPseudo_Backdrop)
        return rendersInTopLayer(style) && content != PrCssKeyword_None && generatesBox(element, style);
    if (pseudo == CssPseudo_FieldContent)
        return isTextField(element) && content != PrCssKeyword_None && generatesBox(element, style);
    if (cssPseudoIsMarker(pseudo)) {
        if (content != PrCssKeyword_Normal)
            return content != PrCssKeyword_None;
        return cssComputedFirstKeyword(style, PrCssProperty_ListStyleImage) != PrCssKeyword_None ||
            cssComputedFirstKeyword(style, PrCssProperty_ListStyleType) != PrCssKeyword_None;
    }
    PrCssKeyword display = cssComputedFirstKeyword(style, PrCssProperty_Display);
    return content != PrCssKeyword_None && content != PrCssKeyword_Normal && generatesBox(element, style) &&
        display != PrCssKeyword_TableColumn && display != PrCssKeyword_TableColumnGroup;
}

// What a masked control shows for each code point of its value.
constexpr PrStringView kPasswordMark = "\xe2\x80\xa2";

// Returns true if the text control shows marks in place of its value, as input-security decides.
bool isMasked(const PrCssPresentation* r, const PrDomElement* element) {
    bool input = domIsHtml(element, PrDomTag_Input);
    if (!input || domInputType(domAttributeValue(element, "type")) != PrDomInputType_Password)
        return false;
    uint32_t at = cssPresentationNodeEntry(r, element);
    const CssComputedStyle* style = at != kHashMissing ? r->entries.data[at].style : nullptr;
    return style == nullptr || cssComputedFirstKeyword(style, PrCssProperty_InputSecurity) != PrCssKeyword_None;
}

// Returns what a pseudo-element's rules are filed under: a text control's ::field-content takes those of ::placeholder
// while its placeholder shows.
CssPseudo cascadedPseudo(const PrDomElement* element, CssPseudo kind) {
    bool shown = domElementPlaceholderShown(element) && domAttributeValue(element, "placeholder").size != 0;
    return kind == CssPseudo_FieldContent && shown ? CssPseudo_Placeholder : kind;
}

// Calls `text` with each run of the text of a pseudo-element's content (css-content-3/#content-property), and `image`
// with each image between them, as its computed value. Strings are text, and so are counter(), counters(), open-quote
// and close-quote, whose texts `counters` holds in order. The content ends at the alternative text after a `/`, which
// is for accessibility, which the engine does not expose. An image in a content list is a url() or a filter(), and a
// gradient there draws nothing.
//
// A marker whose content is normal shows its list item's marker image followed by a space, or its marker string if it
// has no image or the image failed to load (css-lists-3/#content-property). The marker image may be a generated image.
// A light-dark() image is the image that the used color scheme picks, and a none that it picks is a transparent image
// (css-color-5/#light-dark), whose value is the keyword none. Sets `readsOutside` if the pick read the user's preferred
// scheme. Gives the text that the ::field-content of `field` shows: its value, with a space after a value that is empty
// or ends in a line feed, so that the line that a caret stands on has text to place it. An empty control shows its
// placeholder, on one line in a one-line control. A masked control shows a mark for each code point of its value.
template <typename Text>
void fieldText(const PrDomElement* field, bool masked, Text text) {
    bool line = domIsHtml(field, PrDomTag_Input);
    PrStringView placeholder = domAttributeValue(field, "placeholder");
    if (domElementPlaceholderShown(field) && placeholder.size != 0) {
        PrTextBuffer shown{};
        for (size_t i = 0; i < placeholder.size; ++i) {
            char c = placeholder.data[i];
            if (!line || (c != '\n' && c != '\r'))
                prTextBufferAppend(&shown, PrStringView{&c, 1});
        }
        text(prTextBufferView(&shown));
        prTextBufferReset(&shown);
        return;
    }
    PrTextBuffer value{};
    domControlValue(field, &value);
    if (value.size == 0 || value.data[value.size - 1] == '\n')
        prTextBufferAppend(&value, " ");
    if (masked && value.size != 0 && value.data[0] != ' ') {
        PrTextBuffer marks{};
        for (uint32_t i = 0; i < value.size; ++i) {
            if ((uint8_t(value.data[i]) & 0xc0) != 0x80)
                prTextBufferAppend(&marks, kPasswordMark);
        }
        text(prTextBufferView(&marks));
        prTextBufferReset(&marks);
    } else {
        text(prTextBufferView(&value));
    }
    prTextBufferReset(&value);
}

template <typename Text, typename Image>
void eachGenerated(PrCssPresentation* r, const CssComputedStyle* style, CssPseudo pseudo,
        const PrDomElement* PR_NULLABLE originating, const CssCountingTexts& counters, bool* readsOutside, Text text,
        Image image) {
    if (pseudo == CssPseudo_FieldContent && originating != nullptr) {
        fieldText(originating, isMasked(r, originating), text);
        return;
    }
    // A ::backdrop's content decides only whether it generates a box. Like an element's, it holds no strings, counters
    // or images (css-content-3/#content-property).
    if (pseudo == CssPseudo_Backdrop)
        return;
    CssValueRun content = cssValueTreeScoped(cssComputedValue(style, PrCssProperty_Content), nullptr);
    auto counterText = [&](uint32_t at) {
        uint32_t start = at == 0 ? 0 : counters.ends.data[at - 1];
        uint32_t end = at < counters.ends.count ? counters.ends.data[at] : start;
        return PrStringView{counters.text.data + start, end - start};
    };
    if (cssPseudoIsMarker(pseudo) && cssValueRunFirstKeyword(content) == PrCssKeyword_Normal) {
        CssValueRun markerImage = cssComputedValue(style, PrCssProperty_ListStyleImage);
        bool scheme = markerImage.count != 0 && cssValueIsFunction(markerImage.values, PrCssKeyword_LightDark);
        if (scheme) {
            CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, readsOutside);
            markerImage = schemeImageOf(markerImage, ColorTarget{cssStyleColorContext(style, environment), 0});
        }
        bool shown = (scheme && cssValueRunFirstKeyword(markerImage) == PrCssKeyword_None) ||
            imageShows(r, markerImage, readsOutside);
        if (shown) {
            image(markerImage);
            text(" ");
        } else if (counters.ends.count != 0 && counters.ends.data[0] != 0) {
            text(counterText(0));
        }
        return;
    }
    PrTextBuffer run{};
    uint32_t next = 0;
    for (uint32_t i = 0; i < content.count; i += content.values[i].next) {
        const CssValueNode* item = &content.values[i];
        if (cssValueIsLiteral(item, '/'))
            break;
        PrStringView reference{};
        if (item->kind == PrCssValueKind_String) {
            prTextBufferAppend(&run, cssValueText(content, item));
        } else if (cssValueIsFunction(item, PrCssKeyword_Counter) || cssValueIsFunction(item, PrCssKeyword_Counters) ||
                cssValueIsKeyword(item, PrCssKeyword_OpenQuote) || cssValueIsKeyword(item, PrCssKeyword_CloseQuote)) {
            prTextBufferAppend(&run, counterText(next++));
        } else if (urlOf(cssValueSubtree(content, i), &reference) || generatedImage(cssValueSubtree(content, i))) {
            if (run.size != 0)
                text(prTextBufferView(&run));
            prTextBufferClear(&run);
            image(cssValueSubtree(content, i));
        }
    }
    if (run.size != 0)
        text(prTextBufferView(&run));
    prTextBufferReset(&run);
}

// Returns the record of an anonymous box in a box styled by `parent`, which inherits what inherits from it and takes
// the initial values of the rest (css-cascade-5/#inheriting), such as an image of generated content. The box shows the
// generated image `image` as its content if it is not empty. Sets `readsOutside` if a color resolved for the display's
// headroom or the user's preferred scheme.
PrLayoutStyleIndex anonymousRecord(PrCssPresentation* r, const CssComputedStyle* parent, CssValueRun image,
        bool* readsOutside) {
    CssComputedStyle anonymous{};
    for (uint32_t g = 0; g < CssStyleGroup_Count; ++g)
        anonymous.groups[g] = cssStyleGroupInherited(CssStyleGroup(g)) ? parent->groups[g] : r->styles.initial[g];
    anonymous.custom = parent->custom;
    anonymous.locale = parent->locale;
    anonymous.font = parent->font;
    return project(r, &anonymous, Presentation{.image = image}, CssAnimateSideEffects{}, readsOutside);
}

// The default object size of a marker image, in ems: 0.4em square, which csswg-drafts#4207 proposes in place of the 1em
// of css-lists-3/#image-markers. A 1em marker image dwarfs the text it numbers.
constexpr double kMarkerImageEms = 0.4;

// Returns the size of a marker image of natural dimensions `natural` in a marker of font size `em`, by the default
// sizing algorithm with no specified size (css-images-3/#default-sizing).
PrLayoutNaturalSize markerImageSize(PrLayoutNaturalSize natural, double em) {
    float side = float(em * kMarkerImageEms);
    bool hasWidth = natural.width.raw >= 0;
    bool hasHeight = natural.height.raw >= 0;
    if (hasWidth && hasHeight)
        return natural;
    float ratio = natural.ratio;
    PrVec2 size{side, side};
    if (hasWidth) {
        size.x = prLayoutUnitToPx(natural.width);
        size.y = ratio > 0 ? size.x / ratio : side;
    } else if (hasHeight) {
        size.y = prLayoutUnitToPx(natural.height);
        size.x = ratio > 0 ? size.y * ratio : side;
    } else if (ratio > 0) {
        // The largest box of the ratio that fits the default size, as `contain` fits it.
        size = ratio >= 1 ? PrVec2{side, side / ratio} : PrVec2{side * ratio, side};
    }
    return PrLayoutNaturalSize{
        .width = prLayoutUnitFromPx(size.x),
        .height = prLayoutUnitFromPx(size.y),
        .ratio = ratio,
    };
}

// Returns the box of the marker of the pseudo-element `entry`, or none if it has none.
PrLayoutNode markerBoxOf(const PrCssPresentation* r, const CssPresentationEntry& entry) {
    const CssPresentationPseudo* marker = entry.pseudos[kMarkerPseudo];
    uint32_t own = marker != nullptr ? cssPresentationNodeEntry(r, marker) : kHashMissing;
    return own != kHashMissing ? r->entries.data[own].layoutNode : PrLayoutNode(kPrLayoutNodeNone);
}

// Puts the box of the marker of the pseudo-element `entry`, if it has one, first among the boxes of its content.
void placeMarkerOf(PrCssPresentation* r, const CssPresentationEntry& entry) {
    PrLayoutNode marker = markerBoxOf(r, entry);
    if (marker == kPrLayoutNodeNone)
        return;
    PrLayoutNode next = prLayoutNodeFirstChild(r->tree, entry.layoutNode);
    placeBox(r, entry.layoutNode, marker, next);
}

// Puts the boxes of a pseudo-element's content (css-content-3/#content-property) under its box, in place of those
// there: a text box for each run of strings, and a replaced box for each image that has loaded, and for each generated
// image. An image that is loading has no box until it loads, and one that fails to load has none: a missing image
// leaves nothing where it would be (CSS2/generated-content's before-after-images-001). The boxes are anonymous: they
// present no node. The box of the pseudo-element's marker stays first.
void applyGenerated(PrCssPresentation* r, CssPresentationEntry& entry) {
    PrLayoutNode box = entry.layoutNode;
    PrDomNode* node = const_cast<PrDomNode*>(entry.node);
    const CssPresentationPseudo* pseudo = static_cast<const CssPresentationPseudo*>(entry.node);
    PrLayoutNode marker = markerBoxOf(r, entry);
    for (PrLayoutNode child = prLayoutNodeFirstChild(r->tree, box); child != kPrLayoutNodeNone;
            child = prLayoutNodeFirstChild(r->tree, box)) {
        prLayoutTreeRemove(r->tree, child);
        if (child != marker)
            r->erasing.push(child);
    }
    bool isMarker = cssPseudoIsMarker(pseudo->pseudo);
    PrLayoutStyleIndex record = kPrLayoutStyleNone;
    bool reads = false;
    const PrDomElement* originating = domElementFromNode(pseudo->parent);
    // An image that is loading projects the pseudo-element again when it loads.
    r->projecting = node;
    eachGenerated(r, entry.style, pseudo->pseudo, originating, pseudo->counters, &reads,
        [&](PrStringView text) { prLayoutNodeCreateText(r->tree, box, text); }, [&](CssValueRun value) {
            // A generated image, or a transparent image, which paints nothing. A generated image that cannot be
            // displayed has no box, as a missing image has none.
            bool generated = generatedImage(value);
            if (generated || cssValueRunFirstKeyword(value) == PrCssKeyword_None) {
                PrLayoutNaturalSize natural = prLayoutNaturalSizeNone();
                if (generated) {
                    CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, &reads);
                    ColorTarget target{cssStyleColorContext(entry.style, environment), 0};
                    if (!generatedNaturalOf(r, value, target, imageDrawingOf(r, entry.style), &natural))
                        return;
                }
                if (isMarker)
                    natural = markerImageSize(natural, entry.style->font.em);
                PrLayoutStyleIndex painted = anonymousRecord(r, entry.style, generated ? value : CssValueRun{}, &reads);
                PrLayoutNode image = prLayoutNodeCreateReplaced(r->tree, box, painted);
                prLayoutNodeSetNaturalSize(r->tree, image, natural);
                return;
            }
            PrStringView reference{};
            urlOf(value, &reference);
            CssPresentationImage* loaded = imageOf(r, reference);
            if (loaded != nullptr && loaded->state == CssPresentationImageState_Loading)
                loaded->waiting.push(node);
            if (loaded == nullptr || loaded->state != CssPresentationImageState_Loaded)
                return;
            if (record == kPrLayoutStyleNone)
                record = anonymousRecord(r, entry.style, CssValueRun{}, &reads);
            PrLayoutNode image = prLayoutNodeCreateReplaced(r->tree, box, record);
            CssPresentationImageDrawing drawing = imageDrawingOf(r, entry.style);
            PrLayoutNaturalSize natural = orientedSize(loaded->natural, loaded->image, drawing.oriented);
            if (isMarker)
                natural = markerImageSize(natural, entry.style->font.em);
            prLayoutNodeSetNaturalSize(r->tree, image, natural);
            PrLayoutContent content{};
            if (loaded->image != nullptr) {
                content.kind = PrLayoutContentKind_Image;
                content.image = loaded->image;
                content.upright = drawing.oriented;
                content.limit = drawing.limit;
                content.rendering = drawing.rendering;
            } else {
                content.kind = PrLayoutContentKind_Painter;
                content.painter = domImageVariantsPainter(loaded->variants, imageEnvironmentOf(r, drawing));
            }
            prLayoutNodeSetContent(r->tree, image, &content);
        });
    entry.contentReadsOutside = reads;
    r->readsOutside = r->readsOutside || reads;
    placeMarkerOf(r, entry);
}

// Returns a new pseudo-element of `parent`, which the presentation owns: an element, or the ::before or ::after whose
// marker it is.
CssPresentationPseudo* createPseudo(PrDomNode* parent, CssPseudo which) {
    CssPresentationPseudo* pseudo = allocZeroed<CssPresentationPseudo>();
    pseudo->serial = domNewSerial();
    pseudo->type = DomTargetType_PseudoElement;
    pseudo->flags = DomNodeFlag_OwnedOutside;
    pseudo->document = parent->document;
    pseudo->parent = parent;
    pseudo->pseudo = which;
    return pseudo;
}

// Keeps the styles before the update of `target`, whose entry is at `at`: `element` or one of the pseudo-elements that
// it originates, which layout may restyle again in the update. They are its base style `oldBase` and presented style
// `old`, null if the update styles it first. Its animations then wait for the update's layout
// (CssPresentationDeferredAnimation).
void holdBeforeChange(PrCssPresentation* r, uint32_t at, const PrDomNode* target, const PrDomElement* element,
        const CssComputedStyle* PR_NULLABLE oldBase, const CssComputedStyle* PR_NULLABLE old) {
    CssPresentationEntry& entry = r->entries.data[at];
    if (entry.deferredAnimation != 0)
        return;
    domNodeRetain(const_cast<PrDomElement*>(element));
    if (oldBase != nullptr)
        cssComputedStyleRetain(oldBase);
    if (old != nullptr)
        cssComputedStyleRetain(old);
    r->deferredAnimations.push(CssPresentationDeferredAnimation{
        .target = target,
        .element = element,
        .oldBase = oldBase,
        .old = old,
    });
    entry.deferredAnimation = r->deferredAnimations.count;
}

// Returns true if an earlier restyle of the entry's target in this update gave its animations a base style, which a
// later one replaces (CssPresentationDeferredAnimation::base).
bool restylesAnimations(const PrCssPresentation* r, const CssPresentationEntry& entry) {
    return entry.deferredAnimation != 0 && r->deferredAnimations.data[entry.deferredAnimation - 1].base != nullptr;
}

// Starts, changes and cancels the animations of `target`, whose entry is at `at`, as its base style changes from
// `oldBase` to `base` (cssAnimateRestyled). A target whose styles before the update are held (holdBeforeChange) waits
// for the update's layout instead, with `base` as its latest base style.
void restyleAnimations(PrCssPresentation* r, uint32_t at, const PrDomNode* target,
        const CssComputedStyle* PR_NULLABLE oldBase, const CssComputedStyle* PR_NULLABLE old,
        const CssComputedStyle* base, const CssAnimateContext& context, const CssColorEnvironment& environment) {
    CssPresentationEntry& entry = r->entries.data[at];
    if (entry.deferredAnimation == 0) {
        cssAnimateRestyled(r, target, oldBase, old, base, context, environment);
        return;
    }
    CssPresentationDeferredAnimation& deferred = r->deferredAnimations.data[entry.deferredAnimation - 1];
    cssComputedStyleRelease(deferred.base);
    cssComputedStyleRelease(deferred.parent);
    cssComputedStyleRetain(base);
    if (context.parent != nullptr)
        cssComputedStyleRetain(context.parent);
    deferred.base = base;
    deferred.parent = context.parent;
    deferred.rootFont = context.rootFont;
    deferred.environment = environment;
}

// Decides the animations of the restyles that waited for this update's layout (CssPresentationDeferredAnimation), from
// each target's styles before the update to its last base style, and marks each target that has animations to present
// them. Returns true if any did, which the update then styles and lays out again.
bool decideDeferredAnimations(PrCssPresentation* r) {
    if (r->deferredAnimations.count == 0)
        return false;
    bool decided = false;
    for (uint32_t i = 0; i < r->deferredAnimations.count; ++i) {
        CssPresentationDeferredAnimation& deferred = r->deferredAnimations.data[i];
        const PrDomNode* target = deferred.target;
        uint32_t own = target != nullptr ? cssPresentationNodeEntry(r, target) : kHashMissing;
        if (own != kHashMissing && r->entries.data[own].style == nullptr) {
            // A pseudo-element that the update ended without generating loses its animations.
            r->entries.data[own].deferredAnimation = 0;
            cssAnimateForget(r, target);
            domNodeRelease(const_cast<PrDomElement*>(deferred.element));
        } else if (target != nullptr && deferred.base == nullptr) {
            r->entries.data[own].deferredAnimation = 0;
            domNodeRelease(const_cast<PrDomElement*>(deferred.element));
        } else if (target != nullptr) {
            uint32_t at = cssPresentationNodeEntry(r, target);
            r->entries.data[at].deferredAnimation = 0;
            CssAnimateContext context{deferred.parent, deferred.rootFont, viewportOf(r)};
            // A target with no animations before the decision or after it presents its base style, as the walk did.
            bool animated = cssAnimateHas(r, target);
            cssAnimateRestyled(r, target, deferred.oldBase, deferred.old, deferred.base, context, deferred.environment);
            // What the keyframes' cascades read of containers is noted as a walk's reads are.
            noteQueryReads(r, r->threads.data[0].scratch.containerReads);
            if (animated || cssAnimateHas(r, target)) {
                mark(const_cast<PrDomNode*>(target), DomStyleFlag_Animate);
                r->changed = true;
                decided = true;
            }
            domNodeRelease(const_cast<PrDomElement*>(deferred.element));
        }
        cssComputedStyleRelease(deferred.oldBase);
        cssComputedStyleRelease(deferred.old);
        cssComputedStyleRelease(deferred.base);
        cssComputedStyleRelease(deferred.parent);
    }
    r->deferredAnimations.clear();
    return decided;
}

// Returns true if a pseudo-element of the entry at `at`, or a marker of one, has a change marked on it.
bool pseudoMarked(const PrCssPresentation* r, uint32_t at) {
    for (const CssPresentationPseudo* pseudo : r->entries.data[at].pseudos) {
        if (pseudo == nullptr)
            continue;
        uint32_t own = cssPresentationNodeEntry(r, pseudo);
        if (pseudo->pending != 0 || (own != kHashMissing && pseudoMarked(r, own)))
            return true;
    }
    return false;
}

void visitMarkerOf(Walk& w, uint32_t at, CssPseudo kind, PrDomElement* element,
    const CssComputedStyle* PR_NULLABLE style, bool restyle, bool suppressed);

// Leaves the element, which the top layer holds, or its ::backdrop, to the restyle after the layout whose restyle of a
// size query container's content reached it (Walk::scope, layeredStale).
void deferLayered(PrCssPresentation* r, PrDomElement* element) {
    mark(element, DomStyleFlag_Self);
    r->changed = true;
    r->layeredStale = true;
}

// Brings the pseudo-element `kind` that the entry at `at` holds at `which` up to date: its style, under `parent`, the
// presented style of what originates it, its animations, its box, and whether it takes part in the counter pass.
// `element` is the originating element, `restyle` says whether its style is computed again, and `generating` whether it
// may generate a box. `parent` may be null only if the pseudo-element generates no box. A ::before or an ::after that
// is a list item holds a marker of its own, which comes first among the boxes of its content. Returns true if the
// pseudo-element's box was made or erased, so that the boxes of its parent's children are placed again.
//
// The base style decides whether the pseudo-element exists, as an element's base style decides whether display: none
// cancels its animations. An animation that takes the box away, as one of display or content may, keeps the
// pseudo-element's styles and animations.
bool visitPseudo(Walk& w, uint32_t at, uint32_t which, CssPseudo kind, PrDomElement* element,
        const CssComputedStyle* PR_NULLABLE parent, bool restyle, bool generating, bool suppressed) {
    PrCssPresentation* r = w.presentation;
    CssPresentationPseudo* pseudo = r->entries.data[at].pseudos[which];
    if (pseudo == nullptr && !generating)
        return false;
    uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(r, pseudo) : kHashMissing;
    DomStyleFlags flags = pseudo != nullptr ? pseudo->pending : 0;
    if (pseudo != nullptr)
        pseudo->pending = 0;
    bool kept = own != kHashMissing && r->entries.data[own].style != nullptr;
    const CssComputedStyle* base = nullptr;
    // The input that the pseudo-element's style cascades from, alike for its base style and its animated custom
    // properties.
    CssCascadeInput input{
        .element = element,
        .parent = parent,
        .rootFont = w.rootFont,
        .viewport = viewportOf(r),
        .fresh = false,
        .matched = nullptr,
        .pseudo = cascadedPseudo(element, kind),
        .containers = &r->containers,
        .topLayer = pseudoInTopLayer(kind, parent),
    };
    if (restyle && generating) {
        PR_ASSERT(parent != nullptr);
        base = cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
    } else if (!restyle && !suppressed && kept) {
        const CssPresentationEntry& entry = r->entries.data[own];
        base = entry.base != nullptr ? entry.base : entry.style;
        cssComputedStyleRetain(base);
    }
    if (base == nullptr || !generatesPseudo(element, kind, base)) {
        cssComputedStyleRelease(base);
        if (own == kHashMissing)
            return false;
        bool changed = false;
        CssPresentationEntry& entry = r->entries.data[own];
        if (entry.boxed) {
            entry.boxed = false;
            queueBox(r, own, 0);
            changed = true;
        }
        if (entry.counts)
            cssCountersChanged(r, element);
        entry.counts = false;
        entry.listItem = false;
        // A pseudo-element that layout may generate again in the update keeps its animations, which the decision
        // forgets if it ends the update not generated (decideDeferredAnimations).
        if (restyle && w.contained && entry.style != nullptr)
            holdBeforeChange(r, own, pseudo, element, entry.base != nullptr ? entry.base : entry.style, entry.style);
        if (entry.animated && entry.deferredAnimation == 0)
            cssAnimateForget(r, pseudo);
        entry.animated = false;
        entry.sideEffects = CssAnimateSideEffects{};
        cssComputedStyleRelease(entry.style);
        cssComputedStyleRelease(entry.base);
        entry.style = nullptr;
        entry.base = nullptr;
        visitMarkerOf(w, own, kind, element, nullptr, false, true);
        return changed;
    }
    if (pseudo == nullptr) {
        PrDomNode* holder = const_cast<PrDomNode*>(r->entries.data[at].node);
        pseudo = createPseudo(holder, kind);
        r->entries.data[at].pseudos[which] = pseudo;
    }
    own = entryFor(r, pseudo);
    CssPresentationEntry& entry = r->entries.data[own];
    const CssComputedStyle* old = entry.style;
    const CssComputedStyle* oldBase = entry.base != nullptr ? entry.base : old;
    // The style that the pseudo-element presents: its base style with its animations, sampled again if the time moved
    // them.
    const CssComputedStyle* pseudoStyle = old;
    if (restyle && w.contained)
        holdBeforeChange(r, own, pseudo, element, old != nullptr ? oldBase : nullptr, old);
    if (restyle || ((flags & DomStyleFlag_Animate) != 0 && old != nullptr)) {
        bool animationReads = false;
        CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, &animationReads);
        const CssStyleValues* initial = r->styles.initial[CssStyleGroup_Animation];
        if (restyle && (entry.animated || restylesAnimations(r, entry) ||
                base->groups[CssStyleGroup_Animation] != initial || cssAnimateHas(r, pseudo))) {
            CssAnimateContext context{parent, w.rootFont, viewportOf(r)};
            restyleAnimations(r, own, pseudo, old != nullptr ? oldBase : nullptr, old, base, context, environment);
        }
        entry.animated = cssAnimateHas(r, pseudo);
        if (entry.animated) {
            CssAnimateContext context{parent, w.rootFont, viewportOf(r)};
            const CssComputedStyle* animatedBase = base;
            if (cssAnimateInvolvesCascade(r, pseudo, base, false))
                animatedBase = cssAnimateCascade(r, pseudo, base, input, false, context);
            else
                cssComputedStyleRetain(base);
            pseudoStyle = cssAnimateApply(r, pseudo, animatedBase, false, environment);
            cssComputedStyleRelease(animatedBase);
        } else {
            pseudoStyle = base;
            cssComputedStyleRetain(pseudoStyle);
        }
        entry.animationReadsOutside = entry.animated && animationReads;
        r->readsOutside = r->readsOutside || entry.animationReadsOutside;
        cssComputedStyleRelease(entry.base);
        entry.base = pseudoStyle != base ? base : nullptr;
        if (pseudoStyle == base)
            cssComputedStyleRelease(base);
    } else {
        cssComputedStyleRetain(pseudoStyle);
        cssComputedStyleRelease(base);
    }
    entry.style = pseudoStyle;
    CssAnimateSideEffects sideEffects = entry.animated ? cssAnimateSideEffects(r, pseudo) : CssAnimateSideEffects{};
    bool sideEffectsChanged =
        sideEffects.layer != entry.sideEffects.layer || sideEffects.will != entry.sideEffects.will;
    entry.sideEffects = sideEffects;
    if (!generatesPseudo(element, kind, pseudoStyle)) {
        bool changed = false;
        if (entry.boxed) {
            entry.boxed = false;
            queueBox(r, own, 0);
            changed = true;
        }
        if (entry.counts)
            cssCountersChanged(r, element);
        entry.counts = false;
        entry.listItem = false;
        cssComputedStyleRelease(old);
        visitMarkerOf(w, own, kind, element, nullptr, false, true);
        return changed;
    }
    // The content of a marker whose content is normal comes from its list style, and an image marker is sized by its
    // font.
    const CssStyleValues* const* now = pseudoStyle->groups;
    bool marker = cssPseudoIsMarker(kind);
    bool groups = old == nullptr || old->groups[CssStyleGroup_Generated] != now[CssStyleGroup_Generated] ||
        (marker && old->groups[CssStyleGroup_List] != now[CssStyleGroup_List]);
    bool sized = marker && old != nullptr && old->groups[CssStyleGroup_Font] != now[CssStyleGroup_Font];
    bool content = groups || sized || (flags & DomStyleFlag_Self) != 0;
    // Whether a marker is outside depends on its list item's style, which its record reads.
    bool outside = marker && parent != nullptr && isOutsideMarker(parent);
    bool restyled = pseudoStyle != old || sideEffectsChanged || entry.reprojectPending || outside != pseudo->outside;
    pseudo->outside = outside;
    bool counts = cssCountsPseudo(r, pseudoStyle, kind);
    // The marks of quotes come from the quotes and the languages of the pseudo-element's ancestors, which a restyle of
    // the originating element reaches.
    bool quotes = counts && restyle && cssReadsQuotes(pseudoStyle);
    if (counts != entry.counts || (counts && groups) || quotes)
        cssCountersChanged(r, element);
    entry.counts = counts;
    if (counts)
        cssCountsBelow(r, pseudo);
    if (pseudoStyle != old)
        pseudo->markerKept = false;
    entry.reprojectPending = false;
    entry.listItem = !marker && cssIsListItem(pseudoStyle);
    cssComputedStyleRelease(old);
    bool changed = false;
    if (!entry.boxed) {
        entry.boxed = true;
        queueBox(r, own, CssPresentationBoxOp_Style | CssPresentationBoxOp_Content);
        changed = true;
        restyle = true;
    } else {
        if (restyled)
            queueBox(r, own, CssPresentationBoxOp_Style);
        if (content)
            queueBox(r, own, CssPresentationBoxOp_Content);
    }
    visitMarkerOf(w, own, kind, element, pseudoStyle, restyle, false);
    return changed;
}

// Brings the marker of the ::before or ::after at `at`, styled by `style`, up to date, as visitPseudo does: a list item
// has one (css-lists-3/#marker-pseudo). `kind` is the pseudo-element. A box made or erased places the boxes of the
// pseudo-element's content again.
void visitMarkerOf(Walk& w, uint32_t at, CssPseudo kind, PrDomElement* element,
        const CssComputedStyle* PR_NULLABLE style, bool restyle, bool suppressed) {
    if (kind != CssPseudo_Before && kind != CssPseudo_After)
        return;
    PrCssPresentation* r = w.presentation;
    bool listItem = style != nullptr && cssIsListItem(style);
    if (r->entries.data[at].pseudos[kMarkerPseudo] == nullptr && !listItem)
        return;
    CssPseudo marker = kind == CssPseudo_Before ? CssPseudo_BeforeMarker : CssPseudo_AfterMarker;
    if (visitPseudo(w, at, kMarkerPseudo, marker, element, style, restyle, listItem && !suppressed,
            suppressed || !listItem))
        queueBox(r, at, CssPresentationBoxOp_Children);
}

// Brings the ::before, ::after, ::marker and ::field-content of the element at `at` up to date (visitPseudo), under
// `style`, the element's presented style. `holds` says whether the boxes of the element's children have a place, which
// the boxes of its pseudo-elements share, unless the element's box is unusual (css-pseudo-4/#generated-content).
// `restyle` says whether the element's style was computed again, which computes theirs again too. `generating` gives
// what cssCascadeGenerating gives for the element, if a prefetch found it, or kGeneratingUnknown. Returns true if a
// pseudo-element's box was made or erased, so that its parent's children are placed again.
bool visitPseudos(Walk& w, uint32_t at, PrDomElement* element, const CssComputedStyle* style, bool holds,
        bool restyle, uint32_t generating) {
    PrCssPresentation* r = w.presentation;
    bool changed = false;
    bool suppressed = !holds || unboxesToNothing(element);
    bool any = false;
    for (const CssPresentationPseudo* pseudo : r->entries.data[at].pseudos)
        any = any || pseudo != nullptr;
    // Their styles and boxes change only with the element's, or with what marked them, such as an image they show. Most
    // elements have pseudo-elements that match no rule that sets content, and nothing to do.
    if (!restyle && !(any && pseudoMarked(r, at)))
        return false;
    startThreads(r);
    if (suppressed || !restyle)
        generating = 0;
    else if (generating == kGeneratingUnknown)
        generating = cssCascadeGenerating(&r->rules, &r->threads.data[0].scratch, element);
    if (restyle && !suppressed && cachedMatches(r, at) != nullptr)
        r->entries.data[at].generating = generating;
    // Every list item has a marker, whose style shows whether it generates a box (css-lists-3/#marker-pseudo), and
    // every text field has the part that holds its text.
    if (restyle && !suppressed && r->entries.data[at].listItem)
        generating |= 1u << CssPseudo_Marker;
    // A text field's part is its own, which no rule for unusual boxes suppresses.
    if (restyle && holds && isTextField(element))
        generating |= 1u << CssPseudo_FieldContent;
    // An element rendered in the top layer has a ::backdrop while it has a box (css-position-4/#backdrop). Its box is a
    // root before the element's, rather than among the children's (layoutRootsOf).
    bool boxed = r->entries.data[at].boxed;
    if (restyle && boxed && rendersInTopLayer(style))
        generating |= 1u << CssPseudo_Backdrop;
    if (generating == 0 && !any)
        return false;
    for (uint32_t which = 0; which < kCssPresentationPseudos; ++which) {
        CssPseudo kind = CssPseudo(CssPseudo_Before + which);
        if (kind == CssPseudo_Backdrop && w.scope != nullptr) {
            if (restyle && ((generating & (1u << kind)) != 0 || r->entries.data[at].pseudos[which] != nullptr))
                deferLayered(r, element);
            continue;
        }
        bool hidden = kind == CssPseudo_FieldContent ? !holds : kind == CssPseudo_Backdrop ? !boxed : suppressed;
        bool made = visitPseudo(w, at, which, kind, element, style, restyle, (generating & (1u << kind)) != 0, hidden);
        if (kind != CssPseudo_Backdrop)
            changed = made || changed;
    }
    return changed;
}

// Brings an element up to date. Restyles it if it changed, if an ancestor's change reaches its subtree (`forced`), or
// if its parent's style changed under it. Then makes, erases or restyles its box, and visits the descendants that need
// it. `rematch` says that an ancestor's change can change what the element and its descendants match. If neither that
// nor the element's own change can, a restyle takes what the element matched last. `parentBox` says whether the parent
// has a box for the boxes of its children. Returns true if the element's box was made or erased.
bool visitElement(Walk& w, PrDomElement* element, const CssComputedStyle* PR_NULLABLE parentStyle, ParentChange parent,
        bool forced, bool rematch, bool parentBox) {
    PrCssPresentation* r = w.presentation;
    if (w.scope != nullptr && element != w.scope && r->document->topLayer.count != 0 && domTopLayerContains(element)) {
        deferLayered(r, element);
        return false;
    }
    ++r->accrued.elementsVisited;
    DomStyleFlags flags = element->pending;
    element->pending = 0;
    uint32_t at = entryFor(r, element);
    const CssComputedStyle* old = r->entries.data[at].style;
    const CssComputedStyle* oldBase = r->entries.data[at].base != nullptr ? r->entries.data[at].base : old;
    bool wasLayered = rendersInTopLayer(old);
    bool carried = r->features.count != 0 && carries(element, r->features.data, r->features.count);
    bool matches = w.all || rematch || old == nullptr || (flags & DomStyleFlag_Self) != 0 || carried;
    // The style that the element presents takes the parent's value of a property that does not inherit if its base
    // style or one of its animations does.
    bool restyle = matches || forced || parent == ParentChange_Inherited ||
        (parent == ParentChange_Reset && ((oldBase->flags | old->flags) & CssStyleFlag_InheritsReset) != 0);
    bool animate = (flags & DomStyleFlag_Animate) != 0 && old != nullptr;
    ParentChange change = ParentChange_None;
    bool customChanged = false;
    // The pseudo-elements that may generate a box, if a prefetch found them with the style.
    uint32_t generating = kGeneratingUnknown;
    // Whether the style that the element presents keeps its custom properties.
    bool sameCustom = true;
    // Whether the base styles' custom properties compared, and how.
    bool baseCompared = false;
    bool sameBaseCustom = false;
    // Whether the restyle changed the element's counter properties or whether it is a list item, and whether it changed
    // the element's style containment, which scopes the counters of its subtree.
    bool countersChanged = false;
    bool scopeChanged = false;
    // Whether the restyle changed a computed value, which is all that SVG content reads.
    bool valuesChanged = false;
    const CssComputedStyle* style = old;
    // Whether what container queries read of the element changed, its display changed while the top layer holds any
    // element, and its font changed, decided while its old style is held.
    bool queriesChanged = false;
    bool displayChanged = false;
    bool fontChanged = old == nullptr;
    if (restyle || animate) {
        const CssComputedStyle* base = oldBase;
        if (restyle) {
            if (w.contained)
                holdBeforeChange(r, at, element, element, old != nullptr ? oldBase : nullptr, old);
            base = takePrefetched(r, element, parentStyle, &generating);
            if (base == nullptr) {
                const RawArray<uint32_t>* cached = matches ? nullptr : cachedMatches(r, at);
                base = cascade(r, element, parentStyle, w.rootFont, false, cached, at);
                if (cached == nullptr)
                    keepMatches(r, at, r->threads.data[0].scratch);
            }
            ++r->accrued.elementsStyled;
            // What the element matched last decides its pseudo-elements, as it decides its style.
            if (!matches && cachedMatches(r, at) != nullptr && generating == kGeneratingUnknown)
                generating = r->entries.data[at].generating;
            sameBaseCustom = old != nullptr && cssCustomPropertiesEqual(oldBase->custom, base->custom);
            baseCompared = true;
            if (old != nullptr && sameStyle(oldBase, base, sameBaseCustom))
                ++r->accrued.elementsStyledUnchanged;
        } else {
            cssComputedStyleRetain(base);
        }
        // An element with no animations and an initial animation group starts no animations, and declares no timelines
        // unless it declared them before.
        CssPresentationEntry& entry = r->entries.data[at];
        const CssStyleValues* initial = r->styles.initial[CssStyleGroup_Animation];
        // Animated colors resolve for the display, as the box's colors do. A new headroom then restyles the element.
        bool animationReads = false;
        CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, &animationReads);
        if (restyle && (entry.animated || restylesAnimations(r, entry) ||
                base->groups[CssStyleGroup_Animation] != initial || cssAnimateHas(r, element) ||
                cssAnimateDeclaresTimelines(r, element))) {
            CssAnimateContext context{parentStyle, w.rootFont, viewportOf(r)};
            restyleAnimations(r, at, element, old != nullptr ? oldBase : nullptr, old, base, context, environment);
        }
        // The end of a transition that carried the element to display none stops its CSS animations. A restyle that
        // waits for the layout decides the element's transitions later.
        entry.animated = cssAnimateHas(r, element);
        if (entry.animated && entry.deferredAnimation == 0) {
            cssAnimateStopUnrendered(r, element, base);
            entry.animated = cssAnimateHas(r, element);
        }
        if (entry.animated) {
            // The animations of custom properties apply in the cascade, under those of the longhands. A compositor runs
            // the composited animations. The element's box keeps its base effects, as a layer.
            const CssComputedStyle* animatedBase = base;
            bool layered = layerHolds(r, element);
            if (cssAnimateInvolvesCascade(r, element, base, layered)) {
                CssAnimateContext context{parentStyle, w.rootFont, viewportOf(r)};
                CssCascadeInput input = cascadeInput(r, element, parentStyle, w.rootFont, false, cachedMatches(r, at));
                animatedBase = cssAnimateCascade(r, element, base, input, layered, context);
            } else {
                cssComputedStyleRetain(base);
            }
            style = cssAnimateApply(r, element, animatedBase, false, environment);
            cssComputedStyleRelease(animatedBase);
            if (animate)
                ++r->accrued.elementsAnimated;
        } else {
            style = base;
            cssComputedStyleRetain(style);
        }
        entry.animationReadsOutside = entry.animated && animationReads;
        r->readsOutside = r->readsOutside || entry.animationReadsOutside;
        if (restyle) {
            bool unknown = !r->rules.reads.direction || !automaticDirection(element);
            if (unknown)
                entry.direction = CssPresentationDirection_Unknown;
            else if (domElementRtl(element))
                entry.direction = CssPresentationDirection_Rtl;
            else
                entry.direction = CssPresentationDirection_Ltr;
        }
        // The custom properties presented are the base styles' unless animations gave them, which compared once.
        if (baseCompared && old != nullptr && old->custom == oldBase->custom && style->custom == base->custom)
            sameCustom = sameBaseCustom;
        else
            sameCustom = old != nullptr && cssCustomPropertiesEqual(old->custom, style->custom);
        change = changeOf(old, style, sameCustom);
        valuesChanged = style != old && (old == nullptr || !sameStyle(old, style, sameCustom));
        // A change to the custom properties restyles every descendant, because descendants inherit them.
        customChanged = old != nullptr && !sameCustom;
        // The box group holds display, which makes a list item, and the properties that give style containment.
        if (old == nullptr || style->groups[CssStyleGroup_Box] != old->groups[CssStyleGroup_Box]) {
            bool listItem = cssIsListItem(style);
            countersChanged = listItem != entry.listItem;
            entry.listItem = listItem;
            scopeChanged = old != nullptr && cssContainsStyle(style) != cssContainsStyle(old);
        }
        if (old != nullptr && style->groups[CssStyleGroup_Generated] != old->groups[CssStyleGroup_Generated])
            countersChanged = true;
        // A change to the style of a child, such as one that takes it out of its parent's flow, can change records that
        // this walk has passed.
        if (old != nullptr && r->refined && childStyleReaches(element, old, style))
            requeueReach(r, element->parent, CssBoxChange_Children);
        if (old != nullptr && r->refined && styleReaches(element, old, style))
            requeueReach(r, element, CssBoxChange_Style);
        queriesChanged = old != nullptr && style != old && r->queried && queriedChanged(old, style);
        displayChanged = r->document->topLayer.count != 0 && old != nullptr && style != old &&
            cssComputedFirstKeyword(old, PrCssProperty_Display) !=
            cssComputedFirstKeyword(style, PrCssProperty_Display);
        fontChanged = old == nullptr || old->groups[CssStyleGroup_Font] != style->groups[CssStyleGroup_Font];
        cssComputedStyleRelease(entry.base);
        cssComputedStyleRelease(old);
        entry.style = style;
        entry.base = style != base ? base : nullptr;
        if (style == base)
            cssComputedStyleRelease(base);
    }
    CssPresentationEntry& animatedEntry = r->entries.data[at];
    CssAnimateSideEffects sideEffects =
        animatedEntry.animated ? cssAnimateSideEffects(r, element) : CssAnimateSideEffects{};
    bool sideEffectsChanged =
        sideEffects.layer != animatedEntry.sideEffects.layer || sideEffects.will != animatedEntry.sideEffects.will;
    animatedEntry.sideEffects = sideEffects;
    bool restyled = style != old || sideEffectsChanged || r->entries.data[at].reprojectPending;
    r->entries.data[at].reprojectPending = false;
    // The content of svg elements reads the computed values, and any element may be in it or be referenced from it.
    if (valuesChanged)
        svgNote(r, element, CssPresentationSvgNoteKind_Style);
    // Only an element that originates a ::first-line or ::first-letter, or a rule set that may style one, restyles
    // them, so a page without such rules pays nothing for them.
    if ((restyle || style != old) && (r->entries.data[at].originates || stylesFirsts(r)))
        restyleFirsts(r, at, element, style);
    if (restyle || style != old || (flags & DomStyleFlag_Children) != 0)
        staleFirsts(r, element);
    if (parentStyle == nullptr) {
        // In every element, rem and rlh units are relative to the font size and line height of the root
        // (css-values-4/#font-relative-lengths).
        CssFontBases rootFont = cssStyleFontBases(style);
        // rex, rcap, rch and ric also read the root's font. A page that has measured no metric has never read it.
        bool metrics = r->readsMetrics && fontChanged;
        if ((rootFont.em != w.rootFont.em || rootFont.lh != w.rootFont.lh || metrics) && !w.all)
            w.all = true;
        w.rootFont = rootFont;
    }
    // A change to what container queries read of the element evaluates again the queries of its descendants that read
    // its size, as does a change that leaves it no box that layout gives a size in an axis that it gave one in. Layout
    // gives a size only to a box under size containment (PrLayoutQueryState), and the element forgets the size that its
    // content was styled for in each other axis, before its descendants are styled. Each such change changes or erases
    // the container's box, so that layout gives it its size again when it lays the box out.
    bool requeried = false;
    if (old != nullptr && style != old) {
        CssPresentationEntry& queried = r->entries.data[at];
        CssContainerAxisFlags sizable = 0;
        if (queried.querySized != 0 && queryContainable(element, style))
            sizable = cssContainerSizeAxes(style) & (CssContainerAxisFlag_Width | CssContainerAxisFlag_Height);
        bool unsized = (queried.querySized & ~sizable) != 0;
        if (unsized || queriesChanged) {
            queried.querySized &= sizable;
            if (queried.querySized == 0)
                queried.querySize = PrVec2{};
            queried.queryReads.clear();
            queried.lengthAxes = 0;
            requeried = markQueries(r, element, true);
        }
    }
    // Content that an earlier restyle left to layout is restyled with this one.
    bool wasDeferred = r->entries.data[at].contentsDeferred;
    bool rematchBefore = false;
    bool madeBefore = false;
    if (wasDeferred) {
        rematchBefore = r->entries.data[at].contentsRematch;
        madeBefore = r->entries.data[at].contentsMade;
        r->entries.data[at].contentsDeferred = false;
        r->entries.data[at].contentsRematch = false;
        r->entries.data[at].contentsMade = false;
    }
    bool subtree = forced || (flags & DomStyleFlag_Subtree) != 0 || customChanged || wasDeferred;
    // What the descendants match changes with a change that reaches the subtree, or with the features that this element
    // pushes.
    bool childRematch = rematch || (flags & DomStyleFlag_Subtree) != 0 || rematchBefore;
    // A restyle of every element of the content of a size query container leaves them to layout, which restyles them
    // once it gives the container its size (restyleContents). Styled here, at the size that layout gave the container
    // last, those whose styles read it would be styled again at a new one. A layout that keeps the container's box as
    // it was leaves them to the update, which styles them at that size (restyleDeferredContents).
    bool defer = w.defers && element != w.scope && (w.all || subtree) && parentBox && style != nullptr &&
        deferContents(r, element, at, style, w.all || childRematch || (flags & DomStyleFlag_Features) != 0,
            wasDeferred);
    // For a change that restyles every descendant, their styles are computed ahead in parallel.
    if (w.parallel && !defer && domFlatHasChildren(element) && (w.all || subtree))
        prefetch(r, element, style, w.rootFont, w.all || childRematch || (flags & DomStyleFlag_Features) != 0, w.defers);

    bool box = generatesOwnBox(element, style, parentBox);
    bool contents = parentBox && passesBoxes(element, style);
    CssBoxTraits traits = cssBoxTraits(element);
    bool replaced = traits.kind == CssBoxKind_Replaced;
    bool semiReplaced = traits.kind == CssBoxKind_Button || traits.kind == CssBoxKind_TextField;
    bool childBox = (box && !replaced && traits.kind != CssBoxKind_LineBreak) || contents;
    bool boxChanged = false;
    bool made = false;
    // The parent reconciles whether its box holds this element's children's boxes in the element's place.
    if (contents != r->entries.data[at].contents) {
        r->entries.data[at].contents = contents;
        boxChanged = true;
        made = contents;
    }
    if (!box && r->entries.data[at].boxed) {
        r->entries.data[at].boxed = false;
        queueBox(r, at, 0);
        boxChanged = true;
        dropPendingBoxes(r, element);
    } else if (box && !r->entries.data[at].boxed) {
        r->entries.data[at].boxed = true;
        queueBox(r, at, CssPresentationBoxOp_Style);
        boxChanged = true;
        made = true;
    } else if (box && (replaced != r->entries.data[at].replaced || semiReplaced != r->entries.data[at].semiReplaced)) {
        queueBox(r, at, CssPresentationBoxOp_Remake);
        boxChanged = true;
        made = true;
        dropPendingBoxes(r, element);
    } else if (box && restyled) {
        queueBox(r, at, CssPresentationBoxOp_Style);
        // A replaced element's image takes its orientation, its cap and its resampling with its content.
        if (replaced && imageDrawingOf(r, style) != r->entries.data[at].imageDrawing)
            queueBox(r, at, CssPresentationBoxOp_Content);
    }
    // A box rendered in the top layer is a root rather than a child of its parent's box.
    if (rendersInTopLayer(style) != wasLayered)
        boxChanged = true;
    bool relayered = r->document->topLayer.count != 0 && (boxChanged || displayChanged) && markLayered(r, element);
    if (box) {
        r->entries.data[at].replaced = replaced;
        r->entries.data[at].semiReplaced = semiReplaced;
    }
    // A box that a restyle made as it left the content to layout has its children's boxes found as the content is
    // styled.
    if (defer)
        r->entries.data[at].contentsMade = made || madeBefore;
    else
        made = made || madeBefore;
    // The counters change with a participant's counter properties, and with the boxes of the subtrees that hold
    // participants. An element whose counter properties, display and box are unchanged changes no counter.
    if (old == nullptr || countersChanged || scopeChanged || boxChanged) {
        bool counts = box && cssCountsElement(r, style, r->entries.data[at].listItem);
        CssPresentationEntry& counted = r->entries.data[at];
        if (counts != counted.counts || (counts && countersChanged) ||
                ((boxChanged || scopeChanged) && counted.countsBelow))
            cssCountersChanged(r, element);
        counted.counts = counts;
        if (counts)
            cssCountsBelow(r, element);
    }
    // Only a replaced element has content, although another element, such as an image button, may also load an image.
    if (box && replaced && !made && (flags & DomStyleFlag_Content) != 0)
        queueBox(r, at, CssPresentationBoxOp_Content);

    // Layout may restyle again the pseudo-elements and the flat subtree of a size query container.
    bool contained = w.contained;
    bool inner = contained || (style != nullptr && cssContainerSizeAxes(style) != 0);

    // The pseudo-elements' boxes are among the children's.
    w.contained = inner;
    bool pseudos = visitPseudos(w, at, element, style, childBox, restyle || style != old || boxChanged, generating);
    w.contained = contained;

    // The features by which an ancestor's change restyles descendants also apply under this element, together with the
    // element's own features.
    uint32_t features = r->features.count;
    if (!defer && (flags & DomStyleFlag_Features) != 0)
        pushFeatures(r, element);
    bool checking = r->features.count != 0;
    bool visit =
        !defer && (made || w.all || subtree || change != ParentChange_None || checking || requeried || relayered ||
            (flags & (DomStyleFlag_Descendant | DomStyleFlag_Children)) != 0);
    if (!visit) {
        if (pseudos && contents)
            return true;
        if (pseudos && childBox)
            queueBox(r, at, CssPresentationBoxOp_Children);
        return boxChanged;
    }
    bool children = made || pseudos || (flags & DomStyleFlag_Children) != 0;
    // A change that reaches every child, or added children, makes the walk look at each child. Otherwise only the
    // marked children have anything to do.
    bool every = children || checking || change != ParentChange_None || w.all || subtree;
    auto showsBox = [&](const PrDomNode* child) {
        return childBox && showsChildBoxes(traits, child);
    };
    w.contained = inner;
    domFlatEach(element, [&](PrDomNode* child) PR_FORCE_INLINE_LAMBDA {
        if (!every && child->pending == 0)
            return;
        if (PrDomElement* e = domElementFromNode(child)) {
            bool marked = e->pending != 0;
            uint32_t entry = cssPresentationNodeEntry(r, e);
            bool unseen = entry == kHashMissing || (showsBox(child) && !r->entries.data[entry].boxed && made);
            if (marked || unseen || checking || change != ParentChange_None || w.all || made || subtree)
                children |= visitElement(w, e, style, change, subtree, childRematch, showsBox(child));
        } else if (domIsText(child)) {
            bool fresh = cssPresentationNodeEntry(r, child) == kHashMissing;
            if (made || child->pending != 0 || w.all || fresh)
                children |= visitText(w, child, showsBox(child));
        }
    });
    w.contained = contained;
    r->features.count = features;
    // The boxes of the children of an element of display contents are children of its parent's box, and its text is set
    // in its record.
    if (contents)
        return boxChanged || children || restyled;
    if (childBox && children)
        queueBox(r, at, CssPresentationBoxOp_Children);
    return boxChanged;
}

// Appends the sheets of the document's trees to `out`: the document's own, then those of each connected shadow root, in
// shadow-including tree order. A document that has never had a shadow root has no other tree to walk for.
void treeSheets(PrDomDocument* document, RawArray<CssTreeSheets>& out) {
    const CssRoot* root = cssDocumentRoot(document);
    out.push(CssTreeSheets{
        .tree = document,
        .sheets = root->sheets.sheets.data,
        .count = root->sheets.sheets.count,
        .adopted = root->adopted.data,
        .adoptedCount = root->adopted.count,
    });
    if (document->slots == nullptr)
        return;
    for (PrDomNode* node = document; node != nullptr; node = domShadowIncludingNext(document, node)) {
        PrDomShadowRoot* shadow = domNodeShadowRoot(node);
        if (shadow == nullptr || shadow->style == nullptr ||
                shadow->style->sheets.sheets.count + shadow->style->adopted.count == 0)
            continue;
        uint32_t depth = 0;
        for (const PrDomShadowRoot* at = shadow; at != nullptr; at = domNodeShadowRoot(domNodeRoot(at->host)))
            ++depth;
        out.push(CssTreeSheets{
            .tree = shadow,
            .depth = depth,
            .sheets = shadow->style->sheets.sheets.data,
            .count = shadow->style->sheets.sheets.count,
            .adopted = shadow->style->adopted.data,
            .adoptedCount = shadow->style->adopted.count,
        });
    }
}

// Returns true if `element` is an SVG element that is never rendered, nor is its content (SVG2/render.html#Rendering).
bool neverRendered(const PrDomElement* element) {
    if (element->space != PrDomNamespace_Svg)
        return false;
    switch (element->tag) {
        case PrDomTag_ClipPath:
        case PrDomTag_Defs:
        case PrDomTag_Desc:
        case PrDomTag_LinearGradient:
        case PrDomTag_Marker:
        case PrDomTag_Mask:
        case PrDomTag_Metadata:
        case PrDomTag_Pattern:
        case PrDomTag_RadialGradient:
        case PrDomTag_Script:
        case PrDomTag_Style:
        case PrDomTag_Symbol:
        case PrDomTag_Title:
            return true;
        default:
            return false;
    }
}

// Returns the nearest ancestor of `element` whose children are fallback content, as a canvas's are, or null.
const PrDomElement* PR_NULLABLE fallbackAround(const PrDomElement* element) {
    for (const PrDomElement* at = domElementFromNode(element->parent); at != nullptr;
            at = domElementFromNode(at->parent)) {
        if ((cssBoxTraits(at).flags & CssBoxTraitFlag_HoldsFallback) != 0)
            return at;
    }
    return nullptr;
}

// Implements cssPresentationIsInteractive, as the last restyle left the styles. An element of SVG content has no box,
// since the content of its svg element draws it: it is rendered if it and its ancestors in that content are displayed
// and none is never rendered. An element there that the presentation did not style, such as an HTML element outside a
// foreignObject, is rendered if its parent is. A canvas's fallback content has no box either, and counts if it is
// displayed and the canvas is rendered (html/#being-used-as-relevant-canvas-fallback-content). An element that a modal
// dialog blocks is inert whatever its style (html/#blocked-by-a-modal-dialog).
bool interactive(const PrCssPresentation* r, const PrDomElement* element) {
    if (domBlockedBy(domModalBlocker(element->document), element))
        return false;
    const PrDomElement* parent = domElementFromNode(element->parent);
    bool svgContent = parent != nullptr && parent->space == PrDomNamespace_Svg && parent->tag != PrDomTag_ForeignObject;
    if (svgContent && neverRendered(element))
        return false;
    uint32_t at = cssPresentationNodeEntry(r, element);
    const CssPresentationEntry* entry = at != kHashMissing ? &r->entries.data[at] : nullptr;
    if (entry == nullptr || entry->style == nullptr)
        return svgContent && interactive(r, parent);
    bool displayed = cssComputedFirstKeyword(entry->style, PrCssProperty_Display) != PrCssKeyword_None;
    const PrDomElement* canvas = !svgContent && !entry->boxed && !entry->contents ? fallbackAround(element) : nullptr;
    const PrDomElement* around = svgContent ? parent : canvas;
    bool shown = around != nullptr ? displayed : entry->boxed || entry->contents;
    return shown && cssComputedFirstKeyword(entry->style, PrCssProperty_Visibility) == PrCssKeyword_Visible &&
        cssComputedFirstKeyword(entry->style, PrCssProperty_Interactivity) != PrCssKeyword_Inert &&
        (around == nullptr || interactive(r, around));
}

// Returns the layout node that presents `node`, or kPrLayoutNodeNone.
PrLayoutNode layoutNodeOf(const PrCssPresentation* r, const PrDomNode* node) {
    uint32_t at = cssPresentationNodeEntry(r, node);
    return at != kHashMissing ? r->entries.data[at].layoutNode : PrLayoutNode(kPrLayoutNodeNone);
}

// Returns the side of `property` if it is a margin or padding property, which `*padding` then says, or
// PrRectSide_Count.
uint32_t edgeSideOf(PrCssProperty property, bool* padding) {
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        *padding = property == kPaddings[side];
        if (property == kMargins[side] || *padding)
            return side;
    }
    return PrRectSide_Count;
}

// Returns true if the resolved value of `property` can be a used value, which a layout decides, or depends on one, as a
// transform's matrix resolves its percentages against the reference box. Only these read the layout tree.
bool resolvesFromLayout(PrCssProperty property) {
    bool padding = false;
    return edgeSideOf(property, &padding) != PrRectSide_Count || property == PrCssProperty_Width ||
        property == PrCssProperty_Height || property == PrCssProperty_Transform ||
        property == PrCssProperty_TransformOrigin || property == PrCssProperty_PerspectiveOrigin ||
        property == PrCssProperty_GridTemplateColumns || property == PrCssProperty_GridTemplateRows;
}

// Writes the used track list of the grid container `node` along `axis` (css-grid-1/#resolved-track-list): each track of
// its implicit grid as its size in pixels, with the names of each line before it in one bracketed set. A grid with no
// tracks writes none. A subgridded axis writes subgrid followed by one bracketed set per line, holding that line's
// names, which is empty for a line with no names (css-grid-2/#resolved-track-list-subgrid).
void serializeTrackList(PrTextBuffer* out, const PrCssPresentation* r, PrLayoutNode node, PrLayoutGridAxis axis) {
    uint32_t count = prLayoutNodeGridTrackSizes(r->tree, node, axis, nullptr, 0);
    bool subgrid = prLayoutNodeGridIsSubgridded(r->tree, node, axis);
    if (count == 0 && !subgrid) {
        prTextBufferAppend(out, "none");
        return;
    }
    RawArray<PrLayoutUnit> sizes;
    sizes.resize(count);
    prLayoutNodeGridTrackSizes(r->tree, node, axis, sizes.data, count);
    RawArray<PrLayoutGridLineName> names;
    names.resize(prLayoutNodeGridLineNames(r->tree, node, axis, nullptr, 0));
    prLayoutNodeGridLineNames(r->tree, node, axis, names.data, names.count);
    uint32_t next = 0;
    if (subgrid) {
        prTextBufferAppend(out, "subgrid");
        for (uint32_t line = 0; line <= count; ++line) {
            prTextBufferAppend(out, " [");
            for (uint32_t first = next; next < names.count && names.data[next].line == line; ++next) {
                if (next != first)
                    prTextBufferAppendChar(out, ' ');
                prTextBufferAppend(out, prLayoutNameText(r->tree, names.data[next].name));
            }
            prTextBufferAppendChar(out, ']');
        }
    } else {
        for (uint32_t line = 0; line <= count; ++line) {
            bool opened = false;
            for (; next < names.count && names.data[next].line == line; ++next) {
                prTextBufferAppend(out, opened ? " " : line != 0 ? " [" : "[");
                prTextBufferAppend(out, prLayoutNameText(r->tree, names.data[next].name));
                opened = true;
            }
            if (opened)
                prTextBufferAppendChar(out, ']');
            if (line == count)
                break;
            if (line != 0 || opened)
                prTextBufferAppendChar(out, ' ');
            cssSerializeNumber(out, double(prLayoutUnitToPx(sizes.data[line])));
            prTextBufferAppend(out, "px");
        }
    }
    sizes.reset();
    names.reset();
}

// Returns the extent in px of the reference box that the box's transform-box names (css-transforms-1/#transform-box).
PrVec2 referenceBoxOf(const PrCssPresentation* r, PrLayoutNode node) {
    PrLayoutStyle record = prLayoutStyleRecord(r->tree, prLayoutNodeStyle(r->tree, node));
    PrLayoutEffectStyle effects = prLayoutEffectStyleRecord(r->tree, record.groups[PrLayoutGroup_Effect]);
    if (effects.transformBox == PrLayoutTransformBox_ContentBox || effects.transformBox == PrLayoutTransformBox_FillBox)
        return prLayoutVecToPx(prLayoutNodeContentExtent(r->tree, node));
    PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(r->tree, node, PrLayoutCoordinates_Layout));
    return PrVec2{bounds.right - bounds.left, bounds.bottom - bounds.top};
}

// Writes `m` as matrix() if it is a 2D matrix, and as matrix3d() otherwise
// (css-transforms-2/#serialization-of-the-computed-value).
void serializeMatrix(PrTextBuffer* out, const PrMatrix4& m) {
    bool flat = m.m[2][0] == 0 && m.m[2][1] == 0 && m.m[0][2] == 0 && m.m[1][2] == 0 && m.m[2][2] == 1 &&
        m.m[3][0] == 0 && m.m[3][1] == 0 && m.m[3][2] == 0 && m.m[3][3] == 1 && m.m[2][3] == 0;
    // A matrix's arguments go column by column. matrix() leaves out the third row and column, and the fourth row.
    prTextBufferAppend(out, flat ? "matrix(" : "matrix3d(");
    bool first = true;
    for (uint32_t column = 0; column < 4; ++column) {
        if (flat && column == 2)
            continue;
        for (uint32_t row = 0; row < (flat ? 2u : 4u); ++row) {
            if (!first)
                prTextBufferAppend(out, ", ");
            first = false;
            // A negative zero is written as zero.
            cssSerializeNumber(out, double(m.m[row][column]) + 0.0);
        }
    }
    prTextBufferAppendChar(out, ')');
}

// The error that converting a length's unit to px can leave. Snapping must not round such a value down past a whole
// target pixel: 72pt is 96px, not 95.
constexpr double kSnapTolerance = 1e-6;

// Returns `px` snapped as a border width at `ratio` target pixels per px (css-values-4/#snap-as-a-line-width): a
// magnitude above zero and under one target pixel is one, and a greater one is rounded down to whole target pixels, the
// sign kept. Layout snaps the widths and offsets that it is given in the same way, so this is the length it uses.
double snapBorderWidth(double px, float ratio) {
    double pixels = prF64Abs(px) * double(ratio);
    if (pixels == 0)
        return 0;
    double snapped = (pixels < 1 ? 1 : prF64Floor(pixels + kSnapTolerance)) / double(ratio);
    return px < 0 ? -snapped : snapped;
}

// Returns true if the computed value of `property` is snapped as a border width: a <line-width>
// (css-backgrounds-3/#typedef-line-width), or outline-offset (w3c/csswg-drafts#12906).
bool snapsAsBorderWidth(PrCssProperty property) {
    return property == PrCssProperty_BorderTopWidth || property == PrCssProperty_BorderRightWidth ||
        property == PrCssProperty_BorderBottomWidth || property == PrCssProperty_BorderLeftWidth ||
        property == PrCssProperty_OutlineWidth || property == PrCssProperty_ColumnRuleWidth ||
        property == PrCssProperty_OutlineOffset;
}

// Writes the resolved value of the color `computed`, its used value, and returns true, or returns false if it is not a
// color that resolves: a keyword, currentcolor included, resolves to sRGB, written with rgb(), and a function that
// reads the element resolves in its own space, written as a legacy color if it is one (cssColorsAreLegacy)
// (cssom-1/#resolved-values).
bool writeResolvedColor(PrTextBuffer* out, CssValueRun computed, const CssColorContext& context) {
    CssColor color{};
    bool resolvable = computed.count != 0 && (computed.values[0].kind == PrCssValueKind_Keyword ||
        computed.values[0].kind == PrCssValueKind_Function);
    if (!resolvable || !cssResolveColorComponents(computed, 0, context, &color))
        return false;
    CssValuePool pool{};
    if (computed.values[0].kind == PrCssValueKind_Keyword) {
        PrColor srgb = cssColorToSrgb(color);
        auto channel = [](float c) { return uint8_t(prF32Clamp(c, 0, 1) * 255 + 0.5f); };
        cssValuePoolAddColor(&pool, PrColor8{channel(srgb.r), channel(srgb.g), channel(srgb.b), channel(srgb.a)});
    } else if (cssColorsAreLegacy(computed.values, 0, computed.count,
            cssUsesDarkScheme(context.style, context.environment), CssLegacyMissing_Modern)) {
        cssValuePoolAddLegacyColor(&pool, color, 0);
    } else {
        cssValuePoolAddColorComponents(&pool, color, 0);
    }
    cssSerializeValues(out, cssValuePoolRun(&pool, CssValueSpan{0, pool.values.count}));
    cssValuePoolReset(&pool);
    return true;
}

// Returns the document's base URL, which the engine resolves every URL of a style against
// (css-values-4/#relative-urls), serialized. The caller resets the string.
PrRawString documentBase(PrCssPresentation* r) {
    PrUrl* base = domDocumentBaseUrl(r->document);
    PrRawString href = prUrlSerialize(base, PrUrlSerialization_Whole);
    prUrlDestroy(base);
    return href;
}

// Serializes a computed value with each relative URL in it made absolute against the document's base URL. A URL of a
// fragment alone is a local URL and stays as written (css-values-4/#local-urls), as does one that does not parse.
void serializeAbsoluteUrls(PrTextBuffer* out, PrCssPresentation* r, CssValueRun computed) {
    if (!cssValueRunHasNonLocalUrl(computed)) {
        cssSerializeValues(out, computed);
        return;
    }
    CssValuePool pool{};
    CssValueSpan span = cssValuePoolAddRun(&pool, computed);
    PrRawString base = documentBase(r);
    cssValueResolveUrls(&pool, span, prRawStringView(&base));
    prRawStringReset(&base);
    cssSerializeValues(out, cssValuePoolRun(&pool, span));
    cssValuePoolReset(&pool);
}

// Writes `value`, the computed value of the registered property `registration`, with each relative URL in it resolved
// against the document's base URL.
void writeAbsoluteRegistered(PrTextBuffer* out, PrCssPresentation* r, const CssRegistration* registration, PrStringView value) {
    PrRawString href = documentBase(r);
    CssParser parser;
    cssParserInit(&parser);
    CssFontUnits units = 0;
    CssStyleContext context{};
    if (cssRegistrationCompute(&parser, registration, value, prRawStringView(&href), context, 0, &units, out) ==
            CssRegisteredValue_Invalid)
        prTextBufferAppend(out, value);
    cssParserReset(&parser);
    prRawStringReset(&href);
}

// Serializes the resolved value of `property` (cssom-1/#resolved-values). For width and height, this is the used value
// if the element generates a box that those properties apply to, which is every box except an inline box
// (CSS2/#the-width-property). For transform-origin and perspective-origin, it is the used offset in pixels from the
// reference box's top left, if the element generates a box that is not an inline box. For a border width, it is the
// used width, which the border's style decides (css-backgrounds-3/#border-width). A border width, an outline's width or
// offset, or a column rule's width is snapped as a border width at the media environment's resolution, the tree's
// target pixel ratio, as its computed value is specified to be. Layout snaps the unsnapped value that styles compute in
// the same way. For a margin or padding, it is the used length if the computed value is a percentage or a calculation.
// For grid-template-columns and grid-template-rows, it is the used track list of a grid container. For line-height, it
// is the used length, a number times the font size, or normal. For transform, it is the matrix that the list composes
// to over the reference box, which is empty if the element generates no box that is not an inline box. An element that
// its namespace sizes without a box, as SVG's rect is, resolves its width and height to the size that its namespace
// uses (CssBoxProvider::usedSize). For every other property, it is the computed value. `element` is null for a
// pseudo-element.
void serializeResolved(PrTextBuffer* out, PrCssPresentation* r, const CssComputedStyle* style, PrCssProperty property,
        PrLayoutNode node, const PrDomElement* PR_NULLABLE element) {
    for (uint32_t side = 0; side < PrRectSide_Count; ++side) {
        if (property == kBorderWidths[side] && !borderStyled(style, side)) {
            prTextBufferAppend(out, "0px");
            return;
        }
    }
    if (snapsAsBorderWidth(property)) {
        CssValueRun length = cssComputedValue(style, property);
        if (length.count == 1 && length.values[0].kind == PrCssValueKind_Dimension &&
                length.values[0].unit == PrCssUnit_Px) {
            float ratio = cssMediaEnvironmentPixelRatio(r->document->media);
            cssSerializeNumber(out, snapBorderWidth(length.values[0].number, ratio));
            prTextBufferAppend(out, "px");
            return;
        }
        // A column rule's width may be a list of widths (css-gaps-1/#column-row-rule-width), each of which snaps.
        if (length.count > 1) {
            float ratio = cssMediaEnvironmentPixelRatio(r->document->media);
            CssValuePool pool{};
            cssValuePoolAddRun(&pool, length);
            for (uint32_t i = 0; i < pool.values.count; ++i) {
                CssValueNode& value = pool.values.data[i];
                if (value.kind == PrCssValueKind_Dimension && value.unit == PrCssUnit_Px)
                    value.number = snapBorderWidth(value.number, ratio);
            }
            cssSerializeValues(out, CssValueRun{pool.values.data, pool.values.count, length.text});
            cssValuePoolReset(&pool);
            return;
        }
    }
    // A computed letter-spacing of zero resolves to normal, for legacy reasons (css-text-4/#letter-spacing-property).
    if (property == PrCssProperty_LetterSpacing) {
        CssValueRun spacing = cssComputedValue(style, PrCssProperty_LetterSpacing);
        if (spacing.count == 1 && spacing.values[0].kind == PrCssValueKind_Dimension && spacing.values[0].number == 0) {
            prTextBufferAppend(out, "normal");
            return;
        }
    }
    if (property == PrCssProperty_LineHeight) {
        CssValueRun lineHeight = cssComputedValue(style, PrCssProperty_LineHeight);
        if (lineHeight.count == 1 && lineHeight.values[0].kind == PrCssValueKind_Number) {
            cssSerializeNumber(out, cssStyleLineHeight(style));
            prTextBufferAppend(out, "px");
            return;
        }
    }
    // The tree is read only for a value that a layout decides, whose caller laid out and holds the tree.
    bool hasBox = resolvesFromLayout(property) && node != kPrLayoutNodeNone &&
        (prLayoutNodeKind(r->tree, node) == PrLayoutNodeKind_Replaced ||
            !prLayoutDisplayIsInlineBox(displayOf(cssComputedValue(style, PrCssProperty_Display))));
    if (property == PrCssProperty_Transform) {
        CssValueRun transform = cssComputedValue(style, PrCssProperty_Transform);
        if (transform.count == 0 || cssValueIsKeyword(transform.values, PrCssKeyword_None)) {
            prTextBufferAppend(out, "none");
            return;
        }
        CssValueRun empty{transform.values, 0, transform.text};
        PrLayoutTransformList list = cssTransformFunctions(empty, empty, empty, transform);
        serializeMatrix(out, prLayoutTransformListMatrix(&list, hasBox ? referenceBoxOf(r, node) : PrVec2{0, 0}));
        return;
    }
    if ((property == PrCssProperty_TransformOrigin || property == PrCssProperty_PerspectiveOrigin) && hasBox) {
        PrLayoutStyle record = prLayoutStyleRecord(r->tree, prLayoutNodeStyle(r->tree, node));
        PrLayoutEffectStyle effects = prLayoutEffectStyleRecord(r->tree, record.groups[PrLayoutGroup_Effect]);
        PrVec2 extent = referenceBoxOf(r, node);
        bool transform = property == PrCssProperty_TransformOrigin;
        double origin[2] = {};
        if (transform) {
            origin[0] = double(prLayoutUnitToPx(
                prLayoutLengthResolve(r->tree, effects.originX, prLayoutUnitFromPx(extent.x))));
            origin[1] = double(prLayoutUnitToPx(
                prLayoutLengthResolve(r->tree, effects.originY, prLayoutUnitFromPx(extent.y))));
        } else {
            positionPx(cssComputedValue(style, PrCssProperty_PerspectiveOrigin), extent, origin);
        }
        cssSerializeNumber(out, origin[0]);
        prTextBufferAppend(out, "px ");
        cssSerializeNumber(out, origin[1]);
        prTextBufferAppend(out, "px");
        if (transform && effects.originZ != 0) {
            prTextBufferAppend(out, " ");
            cssSerializeNumber(out, double(effects.originZ));
            prTextBufferAppend(out, "px");
        }
        return;
    }
    // A margin or padding that is a percentage or a calculation resolves against the containing block's inline size
    // that the box's layout read (cssom-1/#resolved-values). An auto margin stays auto.
    bool padding = false;
    uint32_t side = edgeSideOf(property, &padding);
    if (side != PrRectSide_Count && hasBox) {
        PrLayoutUnit base = prLayoutNodeContainingInlineSize(r->tree, node);
        PrLayoutStyle record = prLayoutStyleRecord(r->tree, prLayoutNodeStyle(r->tree, node));
        PrLayoutBoxStyle box = prLayoutBoxStyleRecord(r->tree, record.groups[PrLayoutGroup_Box]);
        PrLayoutLength length = padding ? box.padding[side] : box.margin[side];
        PrLayoutWordKind kind = prLayoutWordKind(length.bits);
        if (base >= PrLayoutUnit{0} && (kind == PrLayoutWordKind_Percent || kind == PrLayoutWordKind_Compound)) {
            cssSerializeNumber(out, double(prLayoutUnitToPx(prLayoutLengthResolve(r->tree, length, base))));
            prTextBufferAppend(out, "px");
            return;
        }
    }
    bool gridTracks = property == PrCssProperty_GridTemplateColumns || property == PrCssProperty_GridTemplateRows;
    if (gridTracks && hasBox && prLayoutNodeKind(r->tree, node) != PrLayoutNodeKind_Replaced) {
        PrLayoutStyle record = prLayoutStyleRecord(r->tree, prLayoutNodeStyle(r->tree, node));
        PrLayoutDisplay display = prLayoutBoxStyleRecord(r->tree, record.groups[PrLayoutGroup_Box]).display;
        if (display == PrLayoutDisplay_Grid || display == PrLayoutDisplay_InlineGrid) {
            bool columns = property == PrCssProperty_GridTemplateColumns;
            serializeTrackList(out, r, node, columns ? PrLayoutGridAxis_Columns : PrLayoutGridAxis_Rows);
            return;
        }
    }
    bool sizes = property == PrCssProperty_Width || property == PrCssProperty_Height;
    const CssRoot* root = element != nullptr ? element->document->style : nullptr;
    const CssBoxProvider* provider = nullptr;
    if (root != nullptr && element->space < kCssProviderNamespaces)
        provider = root->boxProviders[element->space];
    PrVec2 namespaceSize{};
    if (sizes && !hasBox && provider != nullptr && provider->usedSize != nullptr &&
            provider->usedSize(element, &namespaceSize)) {
        cssSerializeNumber(out, double(property == PrCssProperty_Width ? namespaceSize.x : namespaceSize.y));
        prTextBufferAppend(out, "px");
        return;
    }
    if (hasBox && !gridTracks && side == PrRectSide_Count) {
        PrLayoutStyle record = prLayoutStyleRecord(r->tree, prLayoutNodeStyle(r->tree, node));
        PrLayoutBoxStyle box = prLayoutBoxStyleRecord(r->tree, record.groups[PrLayoutGroup_Box]);
        bool width = property == PrCssProperty_Width;
        // The size of the box that box-sizing names: the border box, or the content box, whose padding layout resolved
        // against the containing block.
        float used = 0;
        if (box.boxSizing == PrLayoutBoxSizing_BorderBox) {
            PrRect bounds = prLayoutRectToPx(prLayoutNodeBounds(r->tree, node, PrLayoutCoordinates_Layout));
            used = width ? bounds.right - bounds.left : bounds.bottom - bounds.top;
        } else {
            PrVec2 content = prLayoutVecToPx(prLayoutNodeContentExtent(r->tree, node));
            used = width ? content.x : content.y;
        }
        cssSerializeNumber(out, double(used > 0 ? used : 0));
        prTextBufferAppend(out, "px");
        return;
    }
    // A color's resolved value is its used value: a keyword resolves to sRGB, written with rgb(), and a function that
    // reads the element resolves in its own space (cssom-1/#resolved-values).
    CssValueRun computed = cssComputedValue(style, property);
    // A caret-color of auto is the element's color (css-ui-4/#caret-color).
    bool automatic = computed.count == 1 && cssValueIsKeyword(computed.values, PrCssKeyword_Auto);
    if (property == PrCssProperty_CaretColor && automatic)
        computed = cssComputedValue(style, PrCssProperty_Color);
    // light-dark() resolves to the color that the used color scheme chooses (css-color-5/#light-dark), which resolves
    // as if it were written alone.
    while (cssIsColorProperty(property) && computed.count != 0 &&
            cssValueIsFunction(computed.values, PrCssKeyword_LightDark)) {
        uint32_t at = 1;
        if (cssUsesDarkScheme(style, colorEnvironmentOf(r, 0, nullptr)))
            at += computed.values[at].next + 1;
        computed = cssValueSubtree(computed, at);
    }
    CssColorContext context = cssStyleColorContext(style, colorEnvironmentOf(r, 0, nullptr));
    if (cssIsColorProperty(property) && writeResolvedColor(out, computed, context))
        return;
    // Each of box-shadow-color's colors resolves as a color property's does (css-borders-4/#box-shadow-color).
    if (property == PrCssProperty_BoxShadowColor && computed.count != 0) {
        CssListItems items = cssListItems(computed);
        uint32_t start = out->size;
        bool resolved = true;
        for (uint32_t i = 0; i < items.count && resolved; ++i) {
            if (i != 0)
                prTextBufferAppend(out, ", ");
            resolved = writeResolvedColor(out, cssListItem(computed, items, i), context);
        }
        if (resolved)
            return;
        out->size = start;
    }
    // drop-shadow()'s currentcolor resolves to the element's color, as a color property's does, and so does the
    // currentcolor of a paint, alone or as a paint server's fallback (css-color-4/#resolving-other-colors).
    bool filters = property == PrCssProperty_Filter || property == PrCssProperty_BackdropFilter;
    bool paint = property == PrCssProperty_Fill || property == PrCssProperty_Stroke;
    bool current = false;
    for (uint32_t i = 0; (filters || paint) && i < computed.count && !current; ++i)
        current = cssValueIsKeyword(&computed.values[i], PrCssKeyword_Currentcolor);
    if (current) {
        PrColor srgb = cssStyleColor(style, colorEnvironmentOf(r, 0, nullptr));
        auto channel = [](float c) { return uint8_t(prF32Clamp(c, 0, 1) * 255 + 0.5f); };
        PrColor8 resolved{channel(srgb.r), channel(srgb.g), channel(srgb.b), channel(srgb.a)};
        CssValuePool pool{};
        for (uint32_t i = 0; i < computed.count; i += computed.values[i].next) {
            if (cssValueIsKeyword(&computed.values[i], PrCssKeyword_Currentcolor)) {
                cssValuePoolAddColor(&pool, resolved);
                continue;
            }
            if (computed.values[i].kind != PrCssValueKind_Function) {
                cssValuePoolAddRun(&pool, cssValueSubtree(computed, i));
                continue;
            }
            uint32_t at = cssValuePoolAdd(&pool, computed.values[i]);
            for (uint32_t k = i + 1; k < i + computed.values[i].next; k += computed.values[k].next) {
                if (cssValueIsKeyword(&computed.values[k], PrCssKeyword_Currentcolor))
                    cssValuePoolAddColor(&pool, resolved);
                else
                    cssValuePoolAddRun(&pool, cssValueSubtree(computed, k));
            }
            pool.values.data[at].next = pool.values.count - at;
        }
        cssSerializeValues(out, CssValueRun{pool.values.data, pool.values.count, computed.text});
        cssValuePoolReset(&pool);
        return;
    }
    serializeAbsoluteUrls(out, r, computed);
}

// Returns true if a computed overflow is visible along both axes.
bool overflowsVisibly(const CssComputedStyle* style) {
    return overflowOf(cssComputedValue(style, PrCssProperty_OverflowX)) == PrLayoutOverflow_Visible &&
        overflowOf(cssComputedValue(style, PrCssProperty_OverflowY)) == PrLayoutOverflow_Visible;
}

// Returns true if any containment applies to an element styled by `style` (css-contain-2/#containment-types). The
// containment can come from contain, from a content-visibility other than visible, or from a container-type that sizes
// the element.
bool isContained(const CssComputedStyle* style) {
    return cssComputedFirstKeyword(style, PrCssProperty_Contain) != PrCssKeyword_None ||
        cssComputedFirstKeyword(style, PrCssProperty_ContentVisibility) != PrCssKeyword_Visible ||
        cssComputedFirstKeyword(style, PrCssProperty_ContainerType) != PrCssKeyword_Normal;
}

// Sets the tree's canvas color (prLayoutTreeSetCanvasColor): the Canvas system color in the root's used color scheme
// for a top-level document, and for a frame whose root uses another scheme than the frame's element, which is the
// preferred scheme. Any other frame's canvas is transparent, so that its embedder shows through. Sets `reads` if the
// canvas read the preferred scheme.
void setCanvasColor(PrCssPresentation* r, const CssComputedStyle* root, bool* reads) {
    CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, reads);
    CssValueNode canvas = cssKeywordValue(PrCssKeyword_Canvas);
    PrColor color{1, 1, 1, 1};
    cssResolveColor(CssValueRun{&canvas, 1, nullptr}, 0, cssStyleColorContext(root, environment), &color);
    if (r->embedding == PrCssPresentationEmbedding_Frame) {
        *reads = true;
        if (cssUsesDarkScheme(root, environment) == r->prefersDark)
            color = PrColor{0, 0, 0, 0};
    }
    prLayoutTreeSetCanvasColor(r->tree, prColor16FromColor(color));
}

// Sets the records of the root and the body. Each projects its own style, except for three things that an HTML root
// takes from its body. The root takes the body's background if it has none of its own, and the canvas paints it instead
// of the body (css-backgrounds-3/#body-background). The root takes the body's overflow if its own is visible, and the
// overflow becomes the viewport's and clips nothing of the body (css-overflow-3/#overflow-propagation). The root takes
// the body's writing-mode and direction, which are the principal writing mode, as its used values
// (css-writing-modes-4/#principal-flow). Containment on either element disables all three
// (css-contain-2/#containment-types).
void projectCanvas(PrCssPresentation* r, PrDomElement* root, PrDomElement* PR_NULLABLE body) {
    uint32_t rootAt = cssPresentationNodeEntry(r, root);
    uint32_t bodyAt = body != nullptr ? cssPresentationNodeEntry(r, body) : kHashMissing;
    if (rootAt == kHashMissing || r->entries.data[rootAt].layoutNode == kPrLayoutNodeNone)
        return;
    CssPresentationEntry& rootEntry = r->entries.data[rootAt];
    rootEntry.readsOutside = false;
    // If the body has no box, or containment applies, the root takes nothing from the body, whatever it took before.
    if (bodyAt == kHashMissing || r->entries.data[bodyAt].layoutNode == kPrLayoutNodeNone ||
            isContained(rootEntry.style) || isContained(r->entries.data[bodyAt].style)) {
        if (bodyAt != kHashMissing && r->entries.data[bodyAt].layoutNode != kPrLayoutNodeNone) {
            CssPresentationEntry& bodyEntry = r->entries.data[bodyAt];
            bodyEntry.readsOutside = false;
            r->projecting = body;
            prLayoutNodeSetStyle(r->tree, bodyEntry.layoutNode,
                project(r, bodyEntry.style, remembering(Presentation{}, body), bodyEntry.sideEffects,
                    &bodyEntry.readsOutside));
            noteRemembering(r, bodyEntry);
            r->readsOutside = r->readsOutside || bodyEntry.readsOutside;
        }
        r->projecting = root;
        setCanvasColor(r, rootEntry.style, &rootEntry.readsOutside);
        Presentation alone = remembering(Presentation{.fillsViewport = domIsOuterSvg(root)}, root);
        PrLayoutStyleIndex rootRecord =
            project(r, rootEntry.style, alone, rootEntry.sideEffects, &rootEntry.readsOutside);
        noteRemembering(r, rootEntry);
        prLayoutNodeSetStyle(r->tree, rootEntry.layoutNode, rootRecord);
        r->readsOutside = r->readsOutside || rootEntry.readsOutside;
        return;
    }
    CssPresentationEntry& bodyEntry = r->entries.data[bodyAt];
    // The canvas reads both boxes' backgrounds, so a headroom that either read projects both again.
    bool reads = false;
    PrColor background{};
    PrColor bodyBackground{};
    CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, &reads);
    cssResolveColor(cssComputedValue(rootEntry.style, PrCssProperty_BackgroundColor), 0,
        cssStyleColorContext(rootEntry.style, environment), &background);
    cssResolveColor(cssComputedValue(bodyEntry.style, PrCssProperty_BackgroundColor), 0,
        cssStyleColorContext(bodyEntry.style, environment), &bodyBackground);
    bool propagates = background.a == 0 && hasNoImages(cssComputedValue(rootEntry.style,
        PrCssProperty_BackgroundImage)) && (bodyBackground.a != 0 ||
            !hasNoImages(cssComputedValue(bodyEntry.style, PrCssProperty_BackgroundImage)));
    // Overflow propagates from a body element child of the root, which a frameset is not, though HTML's body element
    // can be one (css-overflow-3/#overflow-propagation).
    bool scrolls = overflowsVisibly(rootEntry.style) && !overflowsVisibly(bodyEntry.style) &&
        domIsHtml(body, PrDomTag_Body);
    Presentation rootShare = remembering(Presentation{
        .background = propagates ? bodyEntry.style : nullptr,
        .overflow = scrolls ? bodyEntry.style : nullptr,
        .flow = bodyEntry.style,
    }, root);
    setCanvasColor(r, rootEntry.style, &reads);
    Presentation bodyShare = remembering(Presentation{.dropBackground = propagates, .dropOverflow = scrolls}, body);
    r->projecting = root;
    prLayoutNodeSetStyle(r->tree, rootEntry.layoutNode, project(r, rootEntry.style, rootShare, rootEntry.sideEffects, &reads));
    noteRemembering(r, rootEntry);
    r->projecting = body;
    prLayoutNodeSetStyle(r->tree, bodyEntry.layoutNode, project(r, bodyEntry.style, bodyShare, bodyEntry.sideEffects, &reads));
    noteRemembering(r, bodyEntry);
    rootEntry.readsOutside = reads;
    bodyEntry.readsOutside = reads;
    r->readsOutside = r->readsOutside || reads;
}

// Returns the style that an entry's node presents now, with one reference that the caller holds. This is its cached
// style, with the composited animations that a compositor shows sampled at the presentation's time.
const CssComputedStyle* presentedStyle(PrCssPresentation* r, uint32_t at) {
    const CssPresentationEntry& entry = r->entries.data[at];
    if (!entry.sideEffects.layer) {
        cssComputedStyleRetain(entry.style);
        return entry.style;
    }
    const CssComputedStyle* base = cssAnimateCascadeStyle(r, entry.node);
    if (base == nullptr)
        base = entry.base != nullptr ? entry.base : entry.style;
    return cssAnimateApply(r, entry.node, base, true, colorEnvironmentOf(r, r->headroom, nullptr));
}

// Returns the entry of the pseudo-element `pseudo` of the element at `at`, if the presentation keeps a style for it, or
// kHashMissing.
uint32_t keptPseudoOf(const PrCssPresentation* r, uint32_t at, CssPseudo pseudo) {
    if (pseudo == CssPseudo_FirstLine || pseudo == CssPseudo_FirstLetter)
        return kHashMissing;
    CssPseudo holder = pseudo;
    if (pseudo == CssPseudo_BeforeMarker)
        holder = CssPseudo_Before;
    else if (pseudo == CssPseudo_AfterMarker)
        holder = CssPseudo_After;
    const CssPresentationPseudo* kept = r->entries.data[at].pseudos[holder - CssPseudo_Before];
    uint32_t own = kept != nullptr ? cssPresentationNodeEntry(r, kept) : kHashMissing;
    if (own != kHashMissing && holder != pseudo) {
        kept = r->entries.data[own].pseudos[kMarkerPseudo];
        own = kept != nullptr ? cssPresentationNodeEntry(r, kept) : kHashMissing;
    }
    return own != kHashMissing && r->entries.data[own].style != nullptr ? own : kHashMissing;
}

// Returns how many container reads the cascades of the presentation's first thread have recorded, for discardReads.
uint32_t readsMark(const PrCssPresentation* r) {
    return r->threads.data[0].scratch.containerReads.count;
}

// Forgets the container reads that the first thread's cascades recorded since `mark` (readsMark). A cascade outside a
// walk computes a style that the presentation does not keep, so nothing restyles for what it read, and its reads would
// outlive the rules and the elements that they name.
void discardReads(PrCssPresentation* r, uint32_t mark) {
    r->threads.data[0].scratch.containerReads.resize(mark);
}

// Returns the style of an entry's element as presented, or of its pseudo-element `pseudo`, with one reference that the
// caller holds. A pseudo-element's style is the one the presentation keeps, with its animations, or else is computed on
// request under the presented style of what originates it.
const CssComputedStyle* targetStyle(PrCssPresentation* r, uint32_t at, CssPseudo pseudo) {
    if (pseudo != CssPseudo_None) {
        uint32_t kept = keptPseudoOf(r, at, pseudo);
        if (kept != kHashMissing)
            return presentedStyle(r, kept);
    }
    const CssComputedStyle* style = presentedStyle(r, at);
    if (pseudo == CssPseudo_None)
        return style;
    startThreads(r);
    uint32_t reads = readsMark(r);
    auto cascadePseudo = [&](const CssComputedStyle* parent, CssPseudo target) {
        CssCascadeInput input{
            .element = static_cast<const PrDomElement*>(r->entries.data[at].node),
            .parent = parent,
            .rootFont = r->rootFont,
            .viewport = viewportOf(r),
            .fresh = false,
            .matched = nullptr,
            .pseudo = target,
            .containers = &r->containers,
            .topLayer = pseudoInTopLayer(target, parent),
        };
        const CssComputedStyle* made =
            cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
        cssComputedStyleRelease(parent);
        return made;
    };
    if (pseudo == CssPseudo_BeforeMarker)
        style = cascadePseudo(style, CssPseudo_Before);
    else if (pseudo == CssPseudo_AfterMarker)
        style = cascadePseudo(style, CssPseudo_After);
    else if (pseudo == CssPseudo_FirstLetter)
        style = cascadePseudo(style, CssPseudo_FirstLine);
    style = cascadePseudo(style, pseudo);
    discardReads(r, reads);
    return style;
}

// The properties that a computed style lists: the standard ones in the order of their names, then the vendor-prefixed
// ones in the order of theirs (cssom-1/#dom-window-getcomputedstyle).
struct ComputedOrder {
    PrCssProperty properties[PrCssProperty_Count];
    uint32_t count;
};

ComputedOrder buildComputedOrder() {
    ComputedOrder order{};
    for (uint32_t g = 0; g < CssStyleGroup_Count; ++g) {
        CssStyleGroupProperties group = cssStyleGroupProperties(CssStyleGroup(g));
        for (uint32_t i = 0; i < group.count && order.count < countOf(order.properties); ++i)
            order.properties[order.count++] = group.properties[i];
    }
    sortItems(Span(order.properties, order.count), [](PrCssProperty a, PrCssProperty b) {
        PrStringView aName = cssPropertyName(a);
        PrStringView bName = cssPropertyName(b);
        bool aPrefixed = aName.size != 0 && aName.data[0] == '-';
        bool bPrefixed = bName.size != 0 && bName.data[0] == '-';
        if (aPrefixed != bPrefixed)
            return bPrefixed;
        return prStringCompare(aName, bName) < 0;
    });
    return order;
}

const ComputedOrder& computedOrder() {
    static const ComputedOrder order = buildComputedOrder();
    return order;
}

// Returns the root's cached style, which rem units are relative to.
const CssComputedStyle* rootStyleOf(const PrCssPresentation* r, const PrDomElement* root) {
    uint32_t at = cssPresentationNodeEntry(r, root);
    PR_ASSERT(at != kHashMissing && r->entries.data[at].style != nullptr);
    return r->entries.data[at].style;
}

// Appends a short path to `node` for a report: each element's name, ID and first class, from the root down.
void describeNode(PrTextBuffer* out, const PrDomNode* node) {
    if (isPseudo(node)) {
        describeNode(out, node->parent);
        CssPseudo pseudo = static_cast<const CssPresentationPseudo*>(node)->pseudo;
        prTextBufferAppend(out, pseudo == CssPseudo_Before ? "::before" : pseudo == CssPseudo_After ? "::after" : "::marker");
        return;
    }
    const PrDomElement* element = domElementFromNode(const_cast<PrDomNode*>(node));
    if (element == nullptr) {
        if (node->parent != nullptr) {
            describeNode(out, node->parent);
            prTextBufferAppend(out, " > ");
        }
        prTextBufferAppend(out, "#text");
        return;
    }
    if (node->parent != nullptr && domElementFromNode(node->parent) != nullptr) {
        describeNode(out, node->parent);
        prTextBufferAppend(out, " > ");
    }
    prTextBufferAppend(out, domElementName(element));
    PrStringView id = domElementId(element);
    if (id.size != 0) {
        prTextBufferAppendChar(out, '#');
        prTextBufferAppend(out, id);
    }
    if (element->classes != kDomClassesNone) {
        DomClassList classes = domClassesList(element->document, element->classes);
        if (classes.count != 0) {
            prTextBufferAppendChar(out, '.');
            prTextBufferAppend(out, domClassesName(element->document, classes.atoms[0]));
        }
    }
}

// Returns the ::first-letter whose box is `box` (CssPresentationFirsts::letterBox), or null.
const CssPresentationFirsts* PR_NULLABLE letterAt(const PrCssPresentation* r, PrLayoutNode box) {
    if (box == kPrLayoutNodeNone)
        return nullptr;
    for (const CssPresentationFirsts& firsts : r->firsts) {
        if (firsts.letterBox == box)
            return &firsts;
    }
    return nullptr;
}

// The first difference prCssPresentationVerify found.
struct Difference {
    const PrDomNode* PR_NULLABLE node;
    PrTextBuffer what;
};

// Records the first difference, which is `what` at `node`.
bool differs(Difference* out, const PrDomNode* node, const char* what) {
    out->node = node;
    prTextBufferAppend(&out->what, what);
    return false;
}

// The names of the style groups, for reports.
constexpr const char* kGroupNames[] = {
    "font", "text", "color", "box", "flex", "legacy box", "decoration", "background", "effect", "compositing", "animation",
    "generated", "list", "interpolation", "svg", "svg geometry", "table", "typography", "grid", "fragmentation", "scroll",
};
static_assert(countOf(kGroupNames) == CssStyleGroup_Count);

// Appends the first property of `group` whose value differs between the cached style and a restyle from scratch, with
// both values.
void describeGroupDifference(PrTextBuffer* out, CssStyleGroup group, const CssComputedStyle* cached,
        const CssComputedStyle* fresh) {
    CssStyleGroupProperties properties = cssStyleGroupProperties(group);
    for (uint32_t i = 0; i < properties.count; ++i) {
        PrCssProperty property = properties.properties[i];
        PrTextBuffer was{};
        PrTextBuffer now{};
        cssSerializeValues(&was, cssComputedValue(cached, property));
        cssSerializeValues(&now, cssComputedValue(fresh, property));
        bool differ = prTextBufferView(&was) != prTextBufferView(&now);
        if (differ) {
            prTextBufferAppend(out, ", ");
            prTextBufferAppend(out, cssPropertyName(property));
            prTextBufferAppend(out, ": cached ");
            prTextBufferAppend(out, prTextBufferView(&was));
            prTextBufferAppend(out, ", fresh ");
            prTextBufferAppend(out, prTextBufferView(&now));
        }
        prTextBufferReset(&was);
        prTextBufferReset(&now);
        if (differ)
            return;
    }
}

// Returns true if the pseudo-element `kind` that the entry at `at` holds at `which` of CssPresentationEntry::pseudos
// has the style, the box, the record and the content that a restyle from scratch under `style`, the presented style of
// what originates it, gives it, and its box is at `expected`, which then moves past it. `element` is the originating
// element, and `generating` says whether the pseudo-element may generate a box. `holds` says whether the boxes of the
// element's children have a place. The marker of a ::before or an ::after is checked as its first box.
bool verifyPseudo(PrCssPresentation* r, PrDomElement* element, uint32_t at, uint32_t which, CssPseudo kind,
        const CssComputedStyle* PR_NULLABLE style, bool generating, bool holds, CssFontBases rootFont,
        Difference* out, PrLayoutNode& expected) {
    const CssComputedStyle* fresh = nullptr;
    if (generating) {
        CssCascadeInput input{
            .element = element,
            .parent = style,
            .rootFont = rootFont,
            .viewport = viewportOf(r),
            .fresh = true,
            .matched = nullptr,
            .pseudo = cascadedPseudo(element, kind),
            .containers = &r->containers,
            .topLayer = pseudoInTopLayer(kind, style),
        };
        fresh = cssCascadeStyle(&r->rules, &r->threads.data[0].builder, &r->threads.data[0].scratch, input);
    }
    bool generates = fresh != nullptr && generatesPseudo(element, kind, fresh);
    CssPresentationPseudo* pseudo = r->entries.data[at].pseudos[which];
    uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(r, pseudo) : kHashMissing;
    PrLayoutNode node = own != kHashMissing ? r->entries.data[own].layoutNode : PrLayoutNode(kPrLayoutNodeNone);
    const char* name = "its ::marker";
    if (kind == CssPseudo_Before)
        name = "its ::before";
    else if (kind == CssPseudo_After)
        name = "its ::after";
    else if (kind == CssPseudo_BeforeMarker)
        name = "its ::before::marker";
    else if (kind == CssPseudo_AfterMarker)
        name = "its ::after::marker";
    else if (kind == CssPseudo_FieldContent)
        name = "its ::field-content";
    else if (kind == CssPseudo_Backdrop)
        name = "its ::backdrop";
    bool same = true;
    bool kept = own != kHashMissing && r->entries.data[own].style != nullptr;
    // An element whose box holds no children keeps the styles of its pseudo-elements until its box holds them again,
    // which restyles them.
    if (holds && generates != kept) {
        same = differs(out, element, name);
        prTextBufferAppend(&out->what, generates ? " should have a style and has none" : " has a style it should not have");
    }
    if (same && generates && cssCountsPseudo(r, fresh, kind) && !r->entries.data[own].counts) {
        same = differs(out, element, name);
        prTextBufferAppend(&out->what, " takes part in the counter pass, and is not marked as a participant");
    }
    // The style without animations is what the cascade gives. The style with them is what is presented, and decides the
    // box.
    const CssComputedStyle* cached = kept ? r->entries.data[own].style : nullptr;
    const CssComputedStyle* base = kept && r->entries.data[own].base != nullptr ? r->entries.data[own].base : cached;
    for (uint32_t g = 0; same && generates && g < CssStyleGroup_Count; ++g) {
        if (fresh->groups[g] != base->groups[g]) {
            same = differs(out, element, name);
            prTextBufferAppend(&out->what, ": the computed values of the style group ");
            prTextBufferAppend(&out->what, kGroupNames[g]);
            describeGroupDifference(&out->what, CssStyleGroup(g), base, fresh);
        }
    }
    bool boxes = generates && same && kept && generatesPseudo(element, kind, cached);
    if (same && boxes != (node != kPrLayoutNodeNone)) {
        same = differs(out, element, name);
        prTextBufferAppend(&out->what, boxes ? " should generate a box and has none" : " has a box it should not generate");
    }
    if (same && boxes) {
        bool reads = false;
        PrLayoutStyleIndex record = recordOf(r, pseudo, cached, r->entries.data[own].sideEffects, &reads);
        if (same && record != prLayoutNodeStyle(r->tree, node)) {
            same = differs(out, element, name);
            prTextBufferAppend(&out->what, ": the box's layout record");
        }
        // The content's boxes: its marker's, its runs of text, and a replaced box for each image.
        PrLayoutNode run = prLayoutNodeFirstChild(r->tree, node);
        if (same && (kind == CssPseudo_Before || kind == CssPseudo_After)) {
            CssPseudo marker = kind == CssPseudo_Before ? CssPseudo_BeforeMarker : CssPseudo_AfterMarker;
            same = verifyPseudo(r, element, own, kMarkerPseudo, marker, cached, cssIsListItem(cached), true, rootFont, out, run);
        }
        bool content = true;
        bool contentReads = false;
        eachGenerated(r, cached, kind, element, pseudo->counters, &contentReads, [&](PrStringView generated) {
            // A first letter taken from generated text has its own box before the text's box, and the text's box holds
            // the rest of the text.
            const CssPresentationFirsts* taken = letterAt(r, run);
            if (taken != nullptr)
                run = prLayoutNodeNextSibling(r->tree, run);
            bool text = run != kPrLayoutNodeNone && prLayoutNodeKind(r->tree, run) == PrLayoutNodeKind_Text;
            if (taken != nullptr)
                content = content && text && taken->letterSource == run &&
                    PrStringView{taken->letterFull.data, taken->letterFull.count} == generated;
            else
                content = content && text && prLayoutNodeText(r->tree, run) == generated;
            run = run != kPrLayoutNodeNone ? prLayoutNodeNextSibling(r->tree, run) : run;
        }, [&](CssValueRun value) {
            PrStringView reference{};
            CssPresentationImage* loaded = urlOf(value, &reference) ? imageOf(r, reference) : nullptr;
            bool shown = cssValueRunFirstKeyword(value) == PrCssKeyword_None;
            if (generatedImage(value)) {
                // The verification registers no node to wait on an image.
                const PrDomNode* projecting = r->projecting;
                r->projecting = nullptr;
                bool reads = false;
                CssColorEnvironment environment = colorEnvironmentOf(r, r->headroom, &reads);
                ColorTarget target{cssStyleColorContext(cached, environment), 0};
                PrLayoutNaturalSize natural{};
                shown = generatedNaturalOf(r, value, target, imageDrawingOf(r, cached), &natural);
                r->projecting = projecting;
            } else if (!shown) {
                shown = loaded != nullptr && loaded->state == CssPresentationImageState_Loaded;
            }
            if (!shown)
                return;
            content = content && run != kPrLayoutNodeNone &&
                prLayoutNodeKind(r->tree, run) == PrLayoutNodeKind_Replaced;
            run = run != kPrLayoutNodeNone ? prLayoutNodeNextSibling(r->tree, run) : run;
        });
        content = content && run == kPrLayoutNodeNone;
        if (same && !content) {
            same = differs(out, element, name);
            prTextBufferAppend(&out->what, ": the boxes of its content");
        }
        // A ::backdrop's box is a root (layoutRootsOf).
        if (kind == CssPseudo_Backdrop) {
            if (same && prLayoutNodeParent(r->tree, node) != kPrLayoutNodeNone) {
                same = differs(out, element, name);
                prTextBufferAppend(&out->what, ": the box is not a root");
            }
        } else {
            if (same && node != expected) {
                same = differs(out, element, name);
                prTextBufferAppend(&out->what, ": the box is not at its place among its parent's boxes");
            }
            if (same)
                expected = prLayoutNodeNextSibling(r->tree, expected);
        }
    }
    cssComputedStyleRelease(fresh);
    return same;
}

// Returns true if the cached styles, boxes and records of the element and its descendants match a restyle from scratch
// under `parentStyle`, and the children of each box are the boxes of the element's children in order. Writes the first
// difference to `out`.
bool verifyElement(PrCssPresentation* r, PrDomElement* element, const CssComputedStyle* PR_NULLABLE parentStyle,
        bool parentBox, CssFontBases rootFont, Difference* out, PrLayoutNode& cursor) {
    const PrDomNode* domNode = element;
    uint32_t at = cssPresentationNodeEntry(r, element);
    if (at == kHashMissing || r->entries.data[at].style == nullptr)
        return differs(out, domNode, "the element has no cached style");
    const CssComputedStyle* fresh = cascade(r, element, parentStyle, rootFont, true);
    // The style without animations is what the cascade gives. The style with them is what is presented and inherited.
    const CssComputedStyle* cached = r->entries.data[at].style;
    const CssComputedStyle* base = r->entries.data[at].base != nullptr ? r->entries.data[at].base : cached;
    bool same = cssCustomPropertiesEqual(fresh->custom, base->custom);
    if (!same)
        differs(out, domNode, "custom properties");
    if (same && fresh->locale != base->locale)
        same = differs(out, domNode, "the locale");
    if (same && fresh->appearance != base->appearance)
        same = differs(out, domNode, "the used appearance");
    if (same && ((fresh->flags ^ base->flags) & CssStyleFlag_StaticInline) != 0)
        same = differs(out, domNode, "whether its display was inline-level before it was blockified");
    if (same && ((fresh->flags ^ base->flags) & CssStyleFlag_ChildrenAreItems) != 0)
        same = differs(out, domNode, "whether its children are flex or grid items");
    if (same && fresh->legacyItems != base->legacyItems)
        same = differs(out, domNode, "its legacy justify-items, which its children may take");
    if (same && ((fresh->flags ^ base->flags) & CssStyleFlag_LegacyClamp) != 0)
        same = differs(out, domNode, "whether its display is a legacy box whose lines clamp");
    if (same && ((fresh->flags ^ base->flags) & CssStyleFlag_ChildrenAreLegacyItems) != 0)
        same = differs(out, domNode, "whether its children are the items of a legacy box");
    if (same && ((fresh->flags ^ base->flags) & CssStyleFlag_LegacyItem) != 0)
        same = differs(out, domNode, "whether it is an item of a legacy box");
    if (same && ((fresh->flags ^ base->flags) & CssStyleFlag_TopLayer) != 0)
        same = differs(out, domNode, "whether it is rendered in the top layer");
    for (uint32_t g = 0; same && g < CssStyleGroup_Count; ++g) {
        if (fresh->groups[g] != base->groups[g]) {
            same = differs(out, domNode, "the computed values of the style group ");
            prTextBufferAppend(&out->what, kGroupNames[g]);
            describeGroupDifference(&out->what, CssStyleGroup(g), base, fresh);
        }
    }
    cssComputedStyleRelease(fresh);
    if (!same)
        return false;
    bool box = generatesOwnBox(element, cached, parentBox);
    bool contents = parentBox && passesBoxes(element, cached);
    if (contents != r->entries.data[at].contents)
        return differs(out, domNode, "whether its parent's box holds its children's boxes");
    PrLayoutNode node = r->entries.data[at].layoutNode;
    if (box != (node != kPrLayoutNodeNone))
        return differs(out, domNode, box ? "the element should generate a box and has none" : "the element has a box it "
            "should not generate");
    // The records of the root and the body hold the canvas's background, which projectCanvas decides.
    bool canvas = parentStyle == nullptr || element == domDocumentBody(r->document);
    if (box && !canvas) {
        bool reads = false;
        PrLayoutStyleIndex record = project(r, cached, presentationOf(element), r->entries.data[at].sideEffects, &reads);
        record = refineRecord(r, element, cached, record);
        if (record != prLayoutNodeStyle(r->tree, node))
            return differs(out, domNode, "the box's layout record");
    }
    bool replaced = isReplaced(element);
    if (box) {
        PrLayoutNodeKind kind = prLayoutNodeKind(r->tree, node);
        if ((kind == PrLayoutNodeKind_Replaced) != replaced ||
                (kind == PrLayoutNodeKind_SemiReplaced) != isSemiReplaced(element))
            return differs(out, domNode, "the box's kind");
        if (replaced) {
            CssPresentationImageDrawing drawing = imageDrawingOf(r, cached);
            PrLayoutNaturalSize natural = prLayoutNodeNaturalSize(r->tree, node);
            PrLayoutNaturalSize expected = naturalOf(r, element, drawing.oriented);
            if (natural.width != expected.width || natural.height != expected.height)
                return differs(out, domNode, "the replaced box's natural size");
            PrLayoutContent content = prLayoutNodeContent(r->tree, node);
            bool sized = expected.width.raw > 0 && expected.height.raw > 0 && embedOf(element) == 0;
            const PrTextureSource* picture = pictureOf(element);
            // The painter of an outermost svg element's content, or of an SVG image.
            PrLayoutPainter vector = element->state != nullptr ? element->state->vector : PrLayoutPainter{};
            if (element->state != nullptr && element->state->variants.painter != nullptr)
                vector = domImageVariantsPainter(element->state->variants, imageEnvironmentOf(r, drawing));
            bool painted = (domIsOuterSvg(element) && presentsSvg(r)) ||
                (embedOf(element) == 0 && !(sized && picture != nullptr) && vector.paint != nullptr);
            if ((content.kind == PrLayoutContentKind_Embed) != (embedOf(element) != 0) ||
                    (content.kind == PrLayoutContentKind_Embed && content.embed != embedOf(element)) ||
                    (content.kind == PrLayoutContentKind_Image) != (sized && picture != nullptr) ||
                    (content.kind == PrLayoutContentKind_Image &&
                        (content.image != picture || content.upright != drawing.oriented ||
                            !prTextureTimelineEqual(&content.timeline, &element->state->timeline))) ||
                    content.kind == PrLayoutContentKind_DrawList || (content.kind == PrLayoutContentKind_Painter) != painted ||
                    (content.kind == PrLayoutContentKind_Painter && !domIsOuterSvg(element) &&
                        (content.painter.context != vector.context ||
                            content.revision != element->state->vectorRevision)))
                return differs(out, domNode, "the replaced box's content");
            if (content.kind == PrLayoutContentKind_Image &&
                    (content.limit != drawing.limit || content.rendering != drawing.rendering))
                return differs(out, domNode, "how the replaced box's image is drawn");
        }
    }
    if (box && (prLayoutNodeKind(r->tree, node) == PrLayoutNodeKind_LineBreak) != isLineBreak(element))
        return differs(out, domNode, "the box's kind");
    // The box of an element rendered in the top layer, and that of its ::backdrop, are roots (layoutRootsOf).
    bool layered = box && rendersInTopLayer(cached);
    if (layered && prLayoutNodeParent(r->tree, node) != kPrLayoutNodeNone)
        return differs(out, domNode, "the box rendered in the top layer is not a root");
    PrLayoutNode backdrop = kPrLayoutNodeNone;
    if (!verifyPseudo(r, element, at, kBackdropPseudo, CssPseudo_Backdrop, cached, layered, box, rootFont, out, backdrop))
        return false;
    box = box && holdsChildren(element);
    // The boxes of the children of an element of display contents are children of its parent's box, starting at the
    // place that `cursor` names.
    PrLayoutNode own = box && node != kPrLayoutNodeNone ? prLayoutNodeFirstChild(r->tree, node) : kPrLayoutNodeNone;
    PrLayoutNode& expected = contents ? cursor : own;
    box = box || contents;
    // Every list item has a marker, whose style shows whether it generates a box (css-lists-3/#marker-pseudo), and
    // every text field has the part that holds its text.
    bool shows = box && !unboxesToNothing(element);
    uint32_t generating = shows ? cssCascadeGenerating(&r->rules, &r->threads.data[0].scratch, element) : 0;
    if (shows && cssIsListItem(cached))
        generating |= 1u << CssPseudo_Marker;
    if (box && isTextField(element))
        generating |= 1u << CssPseudo_FieldContent;
    auto pseudoSame = [&](uint32_t which) {
        CssPseudo kind = CssPseudo(CssPseudo_Before + which);
        return verifyPseudo(r, element, at, which, kind, cached, (generating & (1u << kind)) != 0, box, rootFont, out, expected);
    };
    if (!pseudoSame(kMarkerPseudo) || !pseudoSame(kBeforePseudo) || !pseudoSame(kFieldContentPseudo))
        return false;
    CssBoxTraits traits = cssBoxTraits(element);
    DomFlatChildren children = domFlatChildren(element);
    while (PrDomNode* child = domFlatNext(children)) {
        PrDomElement* e = domElementFromNode(child);
        bool shown = box && showsChildBoxes(traits, child);
        if (e != nullptr) {
            if (!verifyElement(r, e, cached, shown, rootFont, out, expected))
                return false;
        } else if (!domIsText(child)) {
            continue;
        } else if (shown && prRawStringView(&static_cast<PrDomCharacterData*>(child)->data).size != 0 &&
                layoutNodeOf(r, child) == kPrLayoutNodeNone) {
            return differs(out, child, "the text node should generate a box and has none");
        }
        // The box of a foreignObject or of an element rendered in the top layer is a root, among no box's children.
        bool root = e != nullptr && (isForeignRoot(e) || layeredRoot(r, cssPresentationNodeEntry(r, e)));
        PrLayoutNode childBox = root ? PrLayoutNode(kPrLayoutNodeNone) : layoutNodeOf(r, child);
        if (childBox != kPrLayoutNodeNone && domIsText(child)) {
            bool reads = false;
            PrLayoutStyleIndex textStyle = kPrLayoutStyleNone;
            if (contents)
                textStyle = project(r, cached, presentationOf(element), r->entries.data[at].sideEffects, &reads);
            if (prLayoutNodeStyle(r->tree, childBox) != textStyle)
                return differs(out, child, "the record the text is set in");
        }
        if (childBox != kPrLayoutNodeNone) {
            // A first letter taken from the text has its own box before the text's box.
            const CssPresentationFirsts* taken = letterAt(r, expected);
            if (taken != nullptr && taken->letterSource == childBox)
                expected = prLayoutNodeNextSibling(r->tree, expected);
            if (childBox != expected)
                return differs(out, child, "the box is not at its place among its parent's boxes");
            expected = prLayoutNodeNextSibling(r->tree, expected);
        }
    }
    if (!pseudoSame(kAfterPseudo))
        return false;
    if (!contents && expected != kPrLayoutNodeNone)
        return differs(out, domNode, "the box has children that no child generates");
    return true;
}

// Returns true if two sets of counter texts are equal.
bool sameCounterTexts(const CssCountingTexts& a, const CssCountingTexts& b) {
    if (a.text.count != b.text.count || a.ends.count != b.ends.count)
        return false;
    return (a.text.count == 0 || prMemEquals(a.text.data, b.text.data, a.text.count)) &&
        (a.ends.count == 0 || prMemEquals(a.ends.data, b.ends.data, a.ends.count * sizeof(uint32_t)));
}

// Returns true if the texts that the counters give each pseudo-element are those that a pass over every box gives. The
// pass walks the boxes as the last restyle left them, which the styles and boxes have been checked against. Writes the
// first difference to `out`.
bool verifyCounters(PrCssPresentation* r, Difference* out) {
    struct Check {
        Difference* out;
        bool same;
    };
    Check check{out, true};
    cssCountersRun(r, CssCountingWalk_Every, [](void* PR_NULLABLE context, CssPresentationPseudo* pseudo,
        const CssCountingTexts* texts) {
            Check* c = static_cast<Check*>(context);
            if (!c->same || sameCounterTexts(pseudo->counters, *texts))
                return;
            c->same = differs(c->out, pseudo, "the texts that counters give its content: cached ");
            prTextBufferAppend(&c->out->what, PrStringView{pseudo->counters.text.data, pseudo->counters.text.count});
            prTextBufferAppend(&c->out->what, ", fresh ");
            prTextBufferAppend(&c->out->what, PrStringView{texts->text.data, texts->text.count});
        }, &check);
    return check.same;
}

// Returns true if the boxes have each ::first-line and ::first-letter as their elements' styles last gave them: none is
// stale, and each letter's box is where applyFirsts put it.
bool verifyFirsts(const PrCssPresentation* r, Difference* out) {
    for (const CssPresentationFirsts& firsts : r->firsts) {
        if (firsts.stale)
            return differs(out, firsts.element, "a ::first-line or ::first-letter style that its boxes lack");
        if (!letterHolds(r, firsts))
            return differs(out, firsts.element, "the box of the first letter is not where it was put");
    }
    return true;
}

// Returns true if the content of each outermost svg element that has a box matches content built from scratch.
bool verifySvgs(PrCssPresentation* r, Difference* out) {
    for (uint32_t i = 0; i < r->svgs.count; ++i) {
        const CssPresentationSvg* svg = r->svgs.data[i];
        uint32_t at = cssPresentationNodeEntry(r, svg->element);
        if (at == kHashMissing || !r->entries.data[at].boxed || svg->functions == nullptr)
            continue;
        PrRawString report{};
        bool same = svg->functions->verify(svg->content, &report);
        if (!same) {
            differs(out, svg->element, "the content of its SVG tree: ");
            prTextBufferAppend(&out->what, prRawStringView(&report));
        }
        prRawStringReset(&report);
        if (!same)
            return false;
    }
    return true;
}

// Returns a version that no presentation has had (CssPresentation::version).
uint64_t newVersion() {
    static Atomic<uint64_t> versions;
    return versions.fetchAddRelaxed(1) + 1;
}
// Starts loading the faces that text requested, and brings the presentation's font set up to date with the document's
// fonts (css-fonts-4/#font-face-rule, css-font-loading-3/#font-face-load). The document's fonts are the CSS-connected
// faces of its sheets and the faces added to its FontFaceSet. The set holds each face as pending until it loads. Then
// it holds the face's font, derived by its descriptors, or marks it as failed. A change to the set marks the
// presentation, so that the next layout sees it.
void syncFonts(PrCssPresentation* r) {
    auto keyAt = [&](uint32_t at) { return r->fontFaces.data[at].key; };
    auto hashOf = [](const PrCssFontFace* face, const PrDomNode* PR_NULLABLE tree) {
        return prHashPointer(face, uint64_t(uintptr_t(tree)));
    };
    uint64_t keys[16];
    uint32_t count = 0;
    while ((count = prFontSetTakeLoads(r->fonts, keys, 16)) != 0) {
        for (uint32_t k = 0; k < count; ++k) {
            uint32_t at = r->fontFaceKeys.find(keys[k], keyAt);
            if (at == kHashMissing)
                continue;
            PrCssFontFace* face = r->fontFaces.data[at].face;
            if (face->status == PrCssFontFaceStatus_Unloaded)
                cssFontFaceLoad(face, r->document);
            // A shadow tree's face is in no set, and the document's set waits while it loads.
            if (r->fontFaces.data[at].tree != nullptr && face->status == PrCssFontFaceStatus_Loading)
                cssFontsEnvironmentLoading(r->document);
        }
    }
    CssRoot* style = cssDocumentRoot(r->document);
    if (style->fontsVersion == r->fontsVersion && !r->rulesStale && !r->restyleAll)
        return;
    r->fontsVersion = style->fontsVersion;
    // The document's faces, then those of each shadow tree's sheets (css-shadow-1/#shadow-names), each with its tree.
    RawArray<PrCssFontFace* PR_NONNULL> faces;
    cssDocumentFontFaces(r->document, &faces);
    uint32_t documentFaces = faces.count;
    RawArray<const PrDomNode*> trees;
    trees.resizeZeroed(faces.count);
    if (r->document->slots != nullptr) {
        for (PrDomNode* node = r->document; node != nullptr; node = domShadowIncludingNext(r->document, node)) {
            PrDomShadowRoot* shadow = domNodeShadowRoot(node);
            if (shadow == nullptr || shadow->style == nullptr)
                continue;
            cssTreeFontFaces(shadow->style, &faces);
            while (trees.count < faces.count)
                trees.push(shadow);
        }
    }
    auto entryOf = [&](const PrCssFontFace* face, const PrDomNode* PR_NULLABLE tree) {
        return r->fontFaceSources.find(hashOf(face, tree), [&](uint32_t at) {
            return r->fontFaces.data[at].face == face && r->fontFaces.data[at].tree == tree;
        });
    };
    // The faces that left the document leave the set. The indexes are rebuilt over the faces that stay.
    HashIndex current;
    for (uint32_t i = 0; i < faces.count; ++i)
        current.insert(hashOf(faces.data[i], trees.data[i]), i);
    bool changed = false;
    uint32_t kept = 0;
    for (uint32_t i = 0; i < r->fontFaces.count; ++i) {
        CssPresentationFontFace& known = r->fontFaces.data[i];
        uint32_t at = current.find(hashOf(known.face, known.tree), [&](uint32_t c) {
            return faces.data[c] == known.face && trees.data[c] == known.tree;
        });
        if (at != kHashMissing) {
            r->fontFaces.data[kept++] = known;
            continue;
        }
        if (known.described)
            prFontSetRemove(r->fonts, known.key);
        cssFontFaceRelease(known.face);
        changed = true;
    }
    current.reset();
    r->fontFaces.count = kept;
    r->fontFaceKeys.rebuild(r->fontFaces.count, keyAt);
    r->fontFaceSources.clear();
    for (uint32_t i = 0; i < r->fontFaces.count; ++i)
        r->fontFaceSources.insert(hashOf(r->fontFaces.data[i].face, r->fontFaces.data[i].tree), i);
    // The set ranks the faces in the order of the font source (css-font-loading-3/#fontfaceset-set-entries), so that a
    // face added for a rule that was put back ranks at the position of its rule.
    RawArray<uint64_t> order;
    bool added = false;
    PrTextBuffer scoped{};
    for (uint32_t i = 0; i < faces.count; ++i) {
        PrCssFontFace* face = faces.data[i];
        const PrDomNode* tree = trees.data[i];
        uint32_t index = entryOf(face, tree);
        PrRawString family = prRawStringNull();
        PrFontFaceDescriptor descriptor{};
        RawArray<PrFontCodePointRange> ranges;
        RawArray<PrFontVariation> variations;
        bool described = false;
        if (index == kHashMissing) {
            cssFontFaceRetain(face);
            described = cssFontFaceDescribe(face, &family, &descriptor, &ranges, &variations);
            // A shadow tree's face is of the tree's family, which references from the tree and the trees in it reach.
            if (described && tree != nullptr) {
                prTextBufferClear(&scoped);
                prTextBufferAppend(&scoped, descriptor.family);
                cssAppendTreeFamilyScope(&scoped, tree);
                descriptor.family = prTextBufferView(&scoped);
            }
            index = r->fontFaces.count;
            uint64_t key = ++r->nextFontFaceKey;
            r->fontFaces.push(CssPresentationFontFace{
                .face = face,
                .tree = tree,
                .key = key,
                .status = PrCssFontFaceStatus_Unloaded,
                .described = described,
            });
            r->fontFaceKeys.insert(key, index);
            r->fontFaceSources.insert(hashOf(face, tree), index);
            if (described) {
                prFontSetAddPending(r->fonts, &descriptor, key);
                // A face whose source the document has already decoded is set immediately, with no frame of fallback.
                // Its load, which takes the same font, updates its status in a task.
                if (const PrFont* cached = cssFontFaceCachedFont(face, r->document)) {
                    prFontSetLoaded(r->fonts, key, cached);
                    cssFontFaceLoad(face, r->document);
                    if (tree != nullptr && face->status == PrCssFontFaceStatus_Loading)
                        cssFontsEnvironmentLoading(r->document);
                }
            }
            changed = changed || described;
            added = added || described;
        }
        CssPresentationFontFace& known = r->fontFaces.data[index];
        if (known.described)
            order.push(known.key);
        if (known.described && face->status != known.status) {
            known.status = face->status;
            if (face->status == PrCssFontFaceStatus_Loaded) {
                // The set derives the face's font from its descriptors.
                prFontSetLoaded(r->fonts, known.key, face->font);
                changed = true;
            } else if (face->status == PrCssFontFaceStatus_Error) {
                prFontSetFailed(r->fonts, known.key);
                changed = true;
            }
        }
        prRawStringReset(&family);
        ranges.reset();
        variations.reset();
    }
    prTextBufferReset(&scoped);
    trees.reset();
    if (added)
        prFontSetOrder(r->fonts, order.data, order.count);
    order.reset();
    r->unloadedFaces = 0;
    r->unloadedFacesVersion = style->fontSetVersion;
    for (uint32_t i = 0; i < faces.count; ++i)
        r->unloadedFaces += faces.data[i]->status == PrCssFontFaceStatus_Unloaded ? 1 : 0;
    // The document's FontFaceSet holds the document's faces alone.
    faces.count = documentFaces;
    cssFontsSourceSynced(r->document, faces);
    faces.reset();
    if (!changed)
        return;
    r->changed = true;
    // The content of an svg element sets its text when it is built, in the fonts that the set held then.
    svgInvalidate(r);
    // A style that measured a font measured what the set held then.
    if (r->readsMetrics) {
        for (uint32_t i = 0; i < r->entries.count; ++i) {
            const CssPresentationEntry& entry = r->entries.data[i];
            if (entry.node != nullptr && entry.style != nullptr && (entry.style->flags & CssStyleFlag_Metrics) != 0)
                mark(seen(const_cast<PrDomNode*>(entry.node)), DomStyleFlag_Self);
        }
    }
}

// Sets the texts that counters give the content of a pseudo-element, if they changed, and queues the content of its box
// to be made again with them.
void setCounterTexts(void* PR_NULLABLE context, CssPresentationPseudo* pseudo, const CssCountingTexts* texts) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(context);
    CssCountingTexts& kept = pseudo->counters;
    if (sameCounterTexts(kept, *texts))
        return;
    kept.text.clear();
    kept.text.append(texts->text.span());
    kept.ends.clear();
    kept.ends.append(texts->ends.span());
    uint32_t at = cssPresentationNodeEntry(r, pseudo);
    if (r->entries.data[at].boxed)
        queueBox(r, at, CssPresentationBoxOp_Content);
}

// Returns a hash of what the counter styles of the document's tree and of each shadow tree hold, which differs if a
// rule changed in place or was replaced, at any address. The shadow trees are named by their serials.
uint64_t counterStylesHash(const CssRuleSet& rules) {
    uint64_t hash = rules.counterStyles.hash;
    for (const CssTreeCounterStyles& tree : rules.treeCounterStyles)
        hash = prHashMixKeys(prHashMixKeys(hash, tree.tree->serial), tree.styles->hash);
    return hash;
}

// Notes that the document's counter styles changed, which changes the text of every counter and marker. The next pass
// starts at the root, and makes every marker string again.
void counterStylesChanged(PrCssPresentation* r) {
    cssCountersChanged(r, nullptr);
    for (uint32_t i = 0; i < r->entries.count; ++i) {
        const PrDomNode* node = r->entries.data[i].node;
        if (node != nullptr && isPseudo(node))
            static_cast<CssPresentationPseudo*>(const_cast<PrDomNode*>(node))->markerKept = false;
    }
}

// Runs the counter pass over the participants, after a restyle that added, removed or changed one.
void updateCounters(PrCssPresentation* r) {
    r->countersStale = false;
    cssCountersRun(r, CssCountingWalk_Participants, setCounterTexts, r);
    r->accrued.counterSteps += r->counterScratch.steps.count;
}

// Styles again the hosts of the shadow trees whose @font-face rules define other families than `was` gave them, with
// their subtrees. Those families decide the computed font-family of the elements in the trees and in the trees in them
// (cssScopeFamilies), which their hosts' subtrees hold.
void familiesChanged(PrCssPresentation* r, const RawArray<CssTreeFamily>& was) {
    const RawArray<CssTreeFamily>& now = r->rules.treeFamilies;
    if (was.count == 0 && now.count == 0)
        return;
    auto hashOf = [](const CssTreeFamily& family) {
        return uint32_t(prHashString(prRawStringView(&family.family), uint64_t(uintptr_t(family.tree))));
    };
    auto indexOf = [&](const RawArray<CssTreeFamily>& families, HashIndex& index) {
        for (uint32_t i = 0; i < families.count; ++i)
            index.insert(hashOf(families.data[i]), i);
    };
    auto holds = [&](const RawArray<CssTreeFamily>& families, const HashIndex& index, const CssTreeFamily& family) {
        return index.find(hashOf(family), [&](uint32_t at) {
            return families.data[at].tree == family.tree &&
                prRawStringView(&families.data[at].family) == prRawStringView(&family.family);
        }) != kHashMissing;
    };
    HashIndex wasIndex;
    HashIndex nowIndex;
    indexOf(was, wasIndex);
    indexOf(now, nowIndex);
    HashIndex treeIndex;
    RawArray<const PrDomNode*> trees;
    auto listed = [&](const PrDomNode* tree) {
        auto same = [&](uint32_t at) { return trees.data[at] == tree; };
        return treeIndex.find(prHashPointer(tree, 0), same) != kHashMissing;
    };
    auto changed = [&](const RawArray<CssTreeFamily>& from, const RawArray<CssTreeFamily>& to, const HashIndex& index) {
        for (const CssTreeFamily& family : from) {
            if (!holds(to, index, family) && !listed(family.tree)) {
                treeIndex.insert(prHashPointer(family.tree, 0), trees.count);
                trees.push(family.tree);
            }
        }
    };
    changed(was, now, nowIndex);
    changed(now, was, wasIndex);
    // A tree that left the document is not visited, and its elements left with it.
    if (trees.count != 0) {
        RawArray<uint32_t> none;
        for (PrDomNode* node = r->document; node != nullptr; node = domShadowIncludingNext(r->document, node)) {
            PrDomShadowRoot* shadow = domNodeShadowRoot(node);
            if (shadow != nullptr && listed(shadow))
                restyleReach(r, shadow->host, true, false, false, true, none);
        }
    }
    wasIndex.reset();
    nowIndex.reset();
    treeIndex.reset();
    trees.reset();
}

// Brings styles up to date with the document, for a viewport of `extent`, decides which nodes have boxes, and queues
// the resulting changes to the tree (applyBoxes). It reads nothing of the tree. Returns true if anything changed, which
// leaves the tree out of date.
bool restyle(PrCssPresentation* r, PrLayoutVec extent) {

    syncFonts(r);
    bool resized = extent != r->extent;
    if (!r->changed && !resized)
        return false;
    PR_PERF_SCOPE("css.restyle");
    // The shadow trees of the uses that the document's changes reached are brought up to date, which marks what they
    // change for the walk. A change that makes a use stale is a change of the document, which the presentation has
    // heard.
    domUsesSync(r->document);
    // A style whose if() tested a media feature that changed may change with it, as a rule whose media query does.
    bool readsChanged = cssMediaReadsAny(r->mediaReads) &&
        !cssMediaReadsAgree(r->mediaReads, r->mediaRead, *r->document->media);
    if (r->mediaStale && !r->restyleAll && (readsChanged || cssRuleSetMediaChanged(&r->rules, r->document->media)))
        r->restyleAll = true;
    bool mediaChanged = r->mediaStale;
    r->mediaStale = false;
    // A new headroom or preferred scheme projects again the boxes whose records read state outside their styles, and
    // only those. New schemes for the page project every box again.
    float headroom = cssMediaEnvironmentHeadroom(r->document->media);
    bool prefersDark = cssMediaEnvironmentPrefersDark(r->document->media);
    CssColorSchemeFlags pageSchemes = r->pageSchemes;
    if (r->schemesStale) {
        r->schemesStale = false;
        pageSchemes = cssPageSchemes(r->document);
    }
    bool everyBox = pageSchemes != r->pageSchemes;
    // A change to the media environment may choose other variants of SVG images (DomImageVariants).
    bool outsideChanged = headroom != r->headroom || prefersDark != r->prefersDark || mediaChanged;
    bool reproject = everyBox || (outsideChanged && r->readsOutside);
    r->headroom = headroom;
    r->prefersDark = prefersDark;
    r->pageSchemes = pageSchemes;
    // The svg elements draw their colors for the display's headroom, the user's preferred scheme and the page's
    // schemes.
    if (outsideChanged || everyBox)
        svgInvalidate(r);
    // The replaced elements that show SVG images take their content again, because the variant that draws them may
    // change. An element that loads an image without showing it as a replaced element, as an image button that shows
    // its alternative text does, has no content to take.
    for (uint32_t i = 0; mediaChanged && i < r->entries.count; ++i) {
        const CssPresentationEntry& entry = r->entries.data[i];
        const PrDomElement* element = entry.node != nullptr ? domElementFromNode(entry.node) : nullptr;
        if (element != nullptr && entry.boxed && entry.replaced && element->state != nullptr &&
                element->state->variants.painter != nullptr)
            queueBox(r, i, CssPresentationBoxOp_Content);
    }
    for (uint32_t i = 0; reproject && i < r->entries.count; ++i) {
        const CssPresentationEntry& entry = r->entries.data[i];
        if (entry.node != nullptr &&
                (everyBox || entry.readsOutside || entry.animationReadsOutside || entry.contentReadsOutside)) {
            r->entries.data[i].reprojectPending = true;
            mark(const_cast<PrDomNode*>(r->entries.data[i].node), DomStyleFlag_Self);
        }
    }
    // Viewport units are relative to the extent. If a style reads a viewport unit, a new extent restyles every element,
    // in the same way as new sheets. A change to the document's conditions also restyles every element, because it
    // changes which user agent sheets apply. The parser can set quirks mode after the presentation's first update.
    PrCssSheetConditions conditions = 0;
    if (r->document->quirks == DomQuirks_Yes)
        conditions |= PrCssSheetCondition_Quirks;
    if (r->document->kind == DomDocumentKind_Html)
        conditions |= PrCssSheetCondition_HtmlDocument;
    if (prRawStringView(&r->document->contentType) == "text/markdown")
        conditions |= PrCssSheetCondition_Markdown;
    if (conditions != r->conditions) {
        r->conditions = conditions;
        r->restyleAll = true;
    }
    bool all = r->restyleAll || (resized && r->readsViewport);
    if (all)
        r->readsViewport = false;
    if (r->restyleAll)
        r->mediaReads = CssMediaReads{};
    // The user agent's rules change only with the document's conditions and media, either of which restyles every
    // element. A change to the document's sheets files them again over the same user agent's rules.
    if (r->restyleAll || r->userAgentRules.generation == 0) {
        cssRuleSetBuildUserAgent(&r->userAgentRules, r->document, r->userAgent.data, r->userAgent.count, conditions,
            r->document->media);
    }
    if (r->restyleAll || r->rulesStale) {
        RawArray<CssTreeSheets> trees;
        treeSheets(r->document, trees);
        // The counter styles are compared by what they hold: a rule that a script changed keeps its address, and a rule
        // that replaced a freed one may take its address.
        uint64_t counterStyles = counterStylesHash(r->rules);
        uint64_t palettes = r->rules.palettes.hash;
        RawArray<CssTreeFamily> families;
        for (const CssTreeFamily& family : r->rules.treeFamilies)
            families.push(CssTreeFamily{family.tree, prRawStringClone(&family.family)});
        cssRuleSetBuild(&r->rules, &r->userAgentRules, trees.data, trees.count, r->document->media);
        trees.reset();
        forgetQueryReads(r);
        familiesChanged(r, families);
        for (CssTreeFamily& family : families)
            prRawStringReset(&family.family);
        families.reset();
        if (counterStylesHash(r->rules) != counterStyles)
            counterStylesChanged(r);
        // The text fonts of every box take their palettes again.
        for (uint32_t i = 0; r->rules.palettes.hash != palettes && i < r->entries.count; ++i) {
            if (r->entries.data[i].node != nullptr) {
                r->entries.data[i].reprojectPending = true;
                mark(const_cast<PrDomNode*>(r->entries.data[i].node), DomStyleFlag_Self);
            }
        }
    }
    r->extent = extent;
    r->changed = false;
    r->restyleAll = false;
    r->rulesStale = false;
    startWalk(r);
    queuedDirections(r, all);
    PrDomElement* root = domDocumentElement(r->document);
    if (root != nullptr) {
        PrDomElement* body = domIsHtml(root, PrDomTag_Html) ? domDocumentBody(r->document) : nullptr;
        // The restyles that a rendering update makes as the document loads are background work, which uses only this
        // thread. A caller that waits for the restyle, as a script's or the user's read does, or a change once the
        // content is in, goes wide.
        bool background = r->settling && r->document->readiness == DomReadiness_Loading;
        // A new extent likely gives the size query containers new sizes, at which layout restyles their content anyway.
        // Any other change likely leaves them their sizes, and layout keeps their boxes as they were: content styled
        // here is then laid out in one pass, and that of a new box, which only its readers of the container's size need
        // restyled by layout, is styled in parallel with the rest of the walk.
        Walk w{
            .presentation = r,
            .all = all,
            .parallel = !background,
            .rootFont = r->rootFont,
            .body = body,
            .defers = resized,
        };
        visitElement(w, root, nullptr, ParentChange_None, false, false, true);
        r->rootFont = w.rootFont;
        if (r->countersStale)
            updateCounters(r);
    }
    dropPrefetch(r);
    r->invalidations.clear();
    r->invalidationIndex.clear();
    r->document->pending = 0;
    takeWalkReads(r);
    r->layoutStale = true;
    r->version = newVersion();
    // The CSS animations that name a timeline find it among the elements that are styled, as content that a restyle has
    // yet to take in is not yet rendered, and the targets of those that took another timeline are styled again on it.
    if (cssAnimateResolveTimelines(r))
        restyle(r, extent);
    // The root's style decides the room that viewport-relative lengths leave out, so a change to that room restyles
    // what reads them, as a new extent does.
    PrVec2 gutters = unitGuttersOf(r, root != nullptr ? cssPresentationStyle(r, root) : nullptr);
    if (gutters != r->unitGutters) {
        r->unitGutters = gutters;
        if (r->readsViewport) {
            r->restyleAll = true;
            r->changed = true;
            restyle(r, extent);
        }
    }
    return true;
}

// Returns whether a user's wheel anywhere over the document's viewport waits for the document. It does if the window,
// the document, its root or its body has a wheel listener that is not passive. A wheel event reaches those targets
// wherever the wheel is.
PrLayoutWheelEvents viewportWheelEvents(const PrCssPresentation* r) {
    PrDomDocument* document = r->document;
    const PrDomElement* root = domDocumentElement(document);
    const PrDomElement* body = root != nullptr ? domDocumentBody(document) : nullptr;
    bool waits = (document->global != nullptr && domHasBlockingWheelListener(document->global)) ||
        domHasBlockingWheelListener(document) || (root != nullptr && domHasBlockingWheelListener(root)) ||
        (body != nullptr && domHasBlockingWheelListener(body));
    return waits ? PrLayoutWheelEvents_Blocking : PrLayoutWheelEvents_Passive;
}

// Gives the tree what the media environment decides for every box: its target pixel ratio, the environment's
// resolution, which font metrics, border widths and painting snap to, and its scrollbars.
void applyEnvironment(PrCssPresentation* r) {
    prLayoutTreeSetTargetPixelRatio(r->tree, cssMediaEnvironmentPixelRatio(r->document->media));
    prLayoutTreeSetScrollbarKind(r->tree, cssMediaEnvironmentScrollbarKind(r->document->media));
    prLayoutTreeSetScrollbarsWhileActive(r->tree, cssMediaEnvironmentScrollbarsWhileActive(r->document->media));
    prLayoutTreeSetViewportScrollbars(r->tree, cssMediaEnvironmentViewportScrollbars(r->document->media));
}

// Brings the tree up to date with the changes that the restyles queued since it was last brought up to date. Erases the
// boxes of the nodes that no longer generate one, makes the boxes of the nodes that now do, sets their records and
// text, puts the children's boxes under their parents' boxes, and sets the root and what the canvas takes.
//
// A non-null `scope` is a size query container whose content layout restyles (restyleContents), when no box outside the
// container may change, since layout may be done with it. Its style containment keeps its counters and quotes in it
// (css-conditional-5/#container-type), so its content's restyle queues no box outside it. The ::first-line and
// ::first-letter that reach into it are left to applyFirsts.
void applyBoxes(PrCssPresentation* r, const PrDomElement* PR_NULLABLE scope) {
    bool boxesChanged = r->boxQueue.count != 0;
    PrDomElement* root = domDocumentElement(r->document);
    PrDomElement* body = root != nullptr && domIsHtml(root, PrDomTag_Html) ? domDocumentBody(r->document) : nullptr;
#if PR_ASSERTIONS
    for (const PrDomNode* node : r->boxQueue)
        PR_ASSERT(scope == nullptr || presentedWithin(node, scope));
#endif
    // The canvas takes the styles of the root and the body, so it is projected again if either box is made or restyled,
    // or if either element has a different box.
    bool canvas = false;
    // An entry's state says what to apply, so a node queued twice, or listed after it left, changes nothing more.
    for (uint32_t i = 0; i < r->boxQueue.count; ++i) {
        uint32_t at = cssPresentationNodeEntry(r, r->boxQueue.data[i]);
        if (at == kHashMissing || r->entries.data[at].layoutNode == kPrLayoutNodeNone)
            continue;
        if (r->entries.data[at].boxed) {
            if ((r->entries.data[at].ops & CssPresentationBoxOp_Remake) != 0) {
                eraseBox(r, at);
                r->entries.data[at].boxed = true;
            }
            continue;
        }
        // The boxes of the children of an element that changed to display contents outlive its box. They become
        // children of its parent's box, where reconciling the parent places them.
        PrLayoutNode box = r->entries.data[at].layoutNode;
        while (r->entries.data[at].contents && prLayoutNodeFirstChild(r->tree, box) != kPrLayoutNodeNone)
            prLayoutTreeRemove(r->tree, prLayoutNodeFirstChild(r->tree, box));
        eraseBox(r, at);
    }
    for (uint32_t i = 0; i < r->boxQueue.count; ++i) {
        uint32_t at = cssPresentationNodeEntry(r, r->boxQueue.data[i]);
        if (at == kHashMissing || !r->entries.data[at].boxed)
            continue;
        CssPresentationEntry& entry = r->entries.data[at];
        PrDomNode* node = const_cast<PrDomNode*>(entry.node);
        bool shared = node == static_cast<PrDomNode*>(root) || node == static_cast<PrDomNode*>(body);
        bool restyled = entry.layoutNode == kPrLayoutNodeNone || (entry.ops & CssPresentationBoxOp_Style) != 0;
        canvas = canvas || (shared && restyled);
        if (entry.layoutNode == kPrLayoutNodeNone) {
            PrLayoutNode box = kPrLayoutNodeNone;
            if (isPseudo(node)) {
                box = prLayoutNodeCreateElement(r->tree, kPrLayoutNodeNone, projectEntry(r, entry));
                prLayoutNodeSetRendered(r->tree, box, PrLayoutRenderedFlag_Skipped);
            } else if (domIsText(node)) {
                box = prLayoutNodeCreateText(r->tree, kPrLayoutNodeNone,
                    prRawStringView(&static_cast<PrDomCharacterData*>(node)->data));
            } else if (isReplaced(static_cast<PrDomElement*>(node))) {
                box = prLayoutNodeCreateReplaced(r->tree, kPrLayoutNodeNone, projectEntry(r, entry));
                applyContent(r, static_cast<PrDomElement*>(node), box);
            } else if (isLineBreak(node)) {
                box = prLayoutNodeCreateLineBreak(r->tree, kPrLayoutNodeNone, projectEntry(r, entry));
            } else if (isSemiReplaced(node)) {
                box = prLayoutNodeCreateSemiReplaced(r->tree, kPrLayoutNodeNone, projectEntry(r, entry));
            } else {
                box = prLayoutNodeCreateElement(r->tree, kPrLayoutNodeNone, projectEntry(r, entry));
                prLayoutNodeSetRendered(r->tree, box, renderedFlagsOf(static_cast<PrDomElement*>(node)));
            }
            present(r, box, node);
            r->entries.data[at].layoutNode = box;
            ++r->accrued.boxesCreated;
            // The content of the svg element that draws a foreignObject draws the root that its box is.
            const PrDomElement* made = domElementFromNode(node);
            if (made != nullptr && isForeignRoot(made)) {
                ++r->foreignBoxes;
                svgNote(r, made, CssPresentationSvgNoteKind_Box);
            }
            if (isPseudo(node))
                applyGenerated(r, r->entries.data[at]);
            continue;
        }
        if ((entry.ops & CssPresentationBoxOp_Style) != 0)
            prLayoutNodeSetStyle(r->tree, entry.layoutNode, projectEntry(r, entry));
        if ((entry.ops & CssPresentationBoxOp_Text) != 0) {
            const PrDomCharacterData* characters = static_cast<PrDomCharacterData*>(node);
            prLayoutNodeSetText(r->tree, entry.layoutNode, prRawStringView(&characters->data));
        }
        if ((entry.ops & CssPresentationBoxOp_Content) != 0 && isPseudo(node))
            applyGenerated(r, entry);
        else if ((entry.ops & CssPresentationBoxOp_Content) != 0)
            applyContent(r, static_cast<PrDomElement*>(node), entry.layoutNode);
    }
    for (uint32_t i = 0; i < r->boxQueue.count; ++i) {
        uint32_t at = cssPresentationNodeEntry(r, r->boxQueue.data[i]);
        if (at == kHashMissing)
            continue;
        CssPresentationEntry& entry = r->entries.data[at];
        bool children = (entry.ops & CssPresentationBoxOp_Children) != 0;
        if (children && entry.layoutNode != kPrLayoutNodeNone && isPseudo(entry.node))
            placeMarkerOf(r, entry);
        else if ((entry.ops & CssPresentationBoxOp_Children) != 0 && entry.layoutNode != kPrLayoutNodeNone)
            reconcile(r, static_cast<PrDomElement*>(const_cast<PrDomNode*>(entry.node)), entry.layoutNode);
        r->entries.data[at].ops = 0;
    }
    r->boxQueue.clear();
    releaseDroppedQueue(r);
    applyFirsts(r, scope);
    // The first-line styles that applying the boxes computed read container sizes as a walk's styles do.
    if (r->threads.count != 0)
        noteQueryReads(r, r->threads.data[0].scratch.containerReads);
    // No queue or box refers to the pseudo-elements dropped before now.
    for (uint32_t i = 0; i < r->retired.count; ++i)
        freePseudo(r->retired.data[i]);
    r->retired.clear();
    uint32_t at = root != nullptr ? cssPresentationNodeEntry(r, root) : kHashMissing;
    PrLayoutNode node = at != kHashMissing ? r->entries.data[at].layoutNode : PrLayoutNode(kPrLayoutNodeNone);
    r->root = node;
    uint32_t bodyAt = body != nullptr ? cssPresentationNodeEntry(r, body) : kHashMissing;
    PrLayoutNode bodyNode;
    if (bodyAt != kHashMissing)
        bodyNode = r->entries.data[bodyAt].layoutNode;
    else
        bodyNode = PrLayoutNode(kPrLayoutNodeNone);
    if (root != nullptr && (canvas || node != r->canvasRoot || bodyNode != r->canvasBody))
        projectCanvas(r, root, body);
    r->canvasRoot = node;
    r->canvasBody = bodyNode;
    eraseTaken(r);
    // No box paints the drawings retired before now.
    for (uint32_t i = 0; i < r->retiredSvgs.count; ++i)
        freeSvg(r->retiredSvgs.data[i]);
    r->retiredSvgs.clear();
    cssPresentationMarkSelection(r, boxesChanged);
}

// Appends to `out` the boxes rendered in the top layer, which the viewport lays out over the root's box, in the order
// of the top layer: for each element rendered there that has a box, the box of its ::backdrop, if it has one, and then
// its own (css-position-4/#top-layer).
void topLayerOf(const PrCssPresentation* r, RawArray<PrLayoutNode>* out) {
    if (r->root == kPrLayoutNodeNone)
        return;
    for (const PrDomElement* layered : r->document->topLayer) {
        uint32_t at = cssPresentationNodeEntry(r, layered);
        if (!layeredRoot(r, at) || r->entries.data[at].layoutNode == kPrLayoutNodeNone)
            continue;
        const CssPresentationPseudo* backdrop = r->entries.data[at].pseudos[kBackdropPseudo];
        uint32_t own = backdrop != nullptr ? cssPresentationNodeEntry(r, backdrop) : kHashMissing;
        if (own != kHashMissing && r->entries.data[own].layoutNode != kPrLayoutNodeNone)
            out->push(r->entries.data[own].layoutNode);
        out->push(r->entries.data[at].layoutNode);
    }
}

// Appends to `out` the roots that the presentation lays out besides the viewport's: the content of each foreignObject
// that the content of an svg element draws, at the size of its positioning rectangle. A foreignObject comes after those
// around it, whose drawings draw it (prLayoutNodeDraw).
void layoutRootsOf(const PrCssPresentation* r, RawArray<PrLayoutRoot>* out) {
    if (r->foreignBoxes == 0 || r->svgs.count == 0)
        return;
    struct Ordered {
        uint32_t depth;
        PrLayoutRoot root;
    };
    RawArray<Ordered> roots;
    for (uint32_t i = 0; i < r->svgs.count; ++i) {
        uint32_t at = cssPresentationNodeEntry(r, r->svgs.data[i]->element);
        if (at == kHashMissing || !r->entries.data[at].boxed)
            continue;
        const RawArray<CssPresentationSvgForeignObject>& found = r->svgs.data[i]->foreignObjects;
        for (uint32_t k = 0; k < found.count; ++k) {
            uint32_t depth = 0;
            for (const PrDomNode* up = found.data[k].element; up != nullptr; up = up->parent)
                ++depth;
            PrLayoutRoot root{.node = found.data[k].root, .extent = prLayoutVecFromPx(found.data[k].extent)};
            roots.push(Ordered{depth, root});
        }
    }
    sortItems(roots.span(), [](const Ordered& a, const Ordered& b) { return a.depth < b.depth; });
    for (uint32_t i = 0; i < roots.count; ++i)
        out->push(roots.data[i].root);
    roots.reset();
}

// Restyles the content of the size query container `element` for the size that its entry now holds: the elements in its
// flat subtree whose styles read a container's size, or all of them if a restyle left them to layout
// (CssPresentationEntry::contentsDeferred), which a walk from the container restyles as any walk does, with what that
// changes, and the container's pseudo-elements if their styles read its size. The walk changes nothing of the
// container's own style, which reads no size of its own, nor outside its subtree. The boxes that it changes apply at
// once, so that layout lays out the content in its new styles. If `defers`, the walk leaves to layout the content of
// the containers in the content (Walk::defers).
void restyleContents(PrCssPresentation* r, PrDomElement* element, bool defers) {
    uint32_t at = cssPresentationNodeEntry(r, element);
    bool self = r->entries.data[at].queriesSelf;
    r->entries.data[at].queriesSelf = false;
    // Content that is restyled whole needs no mark of the elements that read the container.
    if (!r->entries.data[at].contentsDeferred && !markQueries(r, element, true) && !self)
        return;
    element->pending |= DomStyleFlag_Descendant | (self ? DomStyleFlag_Self : 0);
    startWalk(r);
    const PrDomElement* parent = domElementFromNode(domFlatParent(element));
    uint32_t above = parent != nullptr ? cssPresentationNodeEntry(r, parent) : kHashMissing;
    const CssComputedStyle* parentStyle = above != kHashMissing ? r->entries.data[above].style : nullptr;
    PrDomElement* root = domDocumentElement(r->document);
    PrDomElement* body = root != nullptr && domIsHtml(root, PrDomTag_Html) ? domDocumentBody(r->document) : nullptr;
    Walk w{
        .presentation = r,
        .all = false,
        .parallel = true,
        .rootFont = r->rootFont,
        .body = body,
        .scope = element,
        .defers = defers,
    };
    visitElement(w, element, parentStyle, ParentChange_None, false, false, true);
    if (r->countersStale)
        updateCounters(r);
    dropPrefetch(r);
    takeWalkReads(r);
    ++r->version;
    applyBoxes(r, element);
}

// Brings the content of the size query container whose box is `container` to the size of its content box that `state`
// gives (PrLayoutStyler::styleContents). A size that gives every condition that the content's styles read of the
// container the truth that it gave before, and changes no axis that their container-relative lengths read, restyles
// nothing, unless a restyle left the content to layout (CssPresentationEntry::contentsDeferred).
void styleContents(void* PR_NULLABLE context, PrLayoutNode container, const PrLayoutQueryState* state) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(context);
    PrDomElement* element = domElementFromNode(cssPresentationNodeFromLayout(r, container));
    PR_ASSERT(element != nullptr);
    uint32_t at = cssPresentationNodeEntry(r, element);
    PrVec2 size = prLayoutVecToPx(state->contentBox);
    CssContainerAxisFlags sized = CssContainerAxisFlags(
        ((state->axes & PrLayoutQueryAxisFlag_Width) != 0 ? CssContainerAxisFlag_Width : 0) |
            ((state->axes & PrLayoutQueryAxisFlag_Height) != 0 ? CssContainerAxisFlag_Height : 0));
    CssPresentationEntry& entry = r->entries.data[at];
    bool deferred = entry.contentsDeferred;
    if (!deferred && entry.querySize == size && entry.querySized == sized)
        return;
    // The axes in which the size changed, or layout came to give or stopped giving one.
    CssContainerAxisFlags moved = CssContainerAxisFlags(entry.querySized ^ sized);
    if ((sized & entry.querySized & CssContainerAxisFlag_Width) != 0 && size.x != entry.querySize.x)
        moved |= CssContainerAxisFlag_Width;
    if ((sized & entry.querySized & CssContainerAxisFlag_Height) != 0 && size.y != entry.querySize.y)
        moved |= CssContainerAxisFlag_Height;
    entry.querySize = size;
    entry.querySized = sized;
    bool changed = deferred || (entry.lengthAxes & moved) != 0;
    startThreads(r);
    CssContainerAncestor described{};
    describeAncestor(r, element, &described);
    for (uint32_t i = 0; i < r->entries.data[at].queryReads.count && !changed; ++i) {
        const CssPresentationQueryRead& read = r->entries.data[at].queryReads.data[i];
        CssTruth truth = cssCascadeContainerQuery(&r->rules, &r->threads.data[0].scratch, read.condition,
            &r->containers, described, r->rootFont, viewportOf(r));
        changed = truth != read.truth;
    }
    if (!changed)
        return;
    r->entries.data[at].queryReads.clear();
    r->entries.data[at].lengthAxes = 0;
    // The containers in the content likely take new sizes with it.
    restyleContents(r, element, true);
}

// Restyles the content that a restyle left to layout (CssPresentationEntry::contentsDeferred) of each size query
// container that layout did not lay out, at the size that layout gave the container last: one whose box layout kept as
// it was, a box that a table column group holds, or one that a foreignObject holds, which layout lays out as SVG places
// it. Those restyles leave nothing more to layout, and the update lays out what they changed. Returns true if any
// content was restyled.
bool restyleDeferredContents(PrCssPresentation* r) {
    if (r->deferredContents.count == 0)
        return false;
    bool restyled = false;
    for (uint32_t i = 0; i < r->deferredContents.count; ++i) {
        PrDomElement* element = r->deferredContents.data[i];
        uint32_t at = cssPresentationNodeEntry(r, element);
        if (at != kHashMissing && r->entries.data[at].contentsDeferred) {
            r->entries.data[at].queryReads.clear();
            r->entries.data[at].lengthAxes = 0;
            restyleContents(r, element, false);
            restyled = true;
        }
        domNodeRelease(element);
    }
    r->deferredContents.clear();
    return restyled;
}

// Brings the content of the outermost svg elements up to date with what the restyles that the update made as it laid
// out noted for it (CssPresentation::svgUpdate). Returns true if the boxes are then to be laid out again.
bool updateSvgsAfterLayout(PrCssPresentation* r) {
    if (r->svgUpdate == nullptr || r->svgNotes.count == 0)
        return false;
    // The boxes that name a reference whose source changed take it again, as before the layout.
    if (r->svgUpdate(r)) {
        cssPresentationUpdateBoxes(r, r->extent);
        r->svgUpdate(r);
    }
    return r->layoutStale;
}

// Records the work done since the last update as the stats of this update.
void closeUpdate(PrCssPresentation* r) {
    cssPresentationStatsAdd(&r->sinceTaken, &r->accrued);
    r->stats = r->accrued;
    r->accrued = PrCssPresentationStats{};
}

// Redraws, in the next scene, the content of each painter of the tree whose revision changed. The caller owns the tree.
void repaintPainters(PrCssPresentation* r) {
    if (!r->paintersStale)
        return;
    r->paintersStale = false;
    prLayoutTreeRepaintPainters(r->tree);
}

// Returns the used appearance of the elements that a sheet for `appearance` styles, or None for every element.
CssAppearance appearanceOf(PrCssSheetAppearance appearance) {
    switch (appearance) {
        case PrCssSheetAppearance_Native: return CssAppearance_Native;
        case PrCssSheetAppearance_Base: return CssAppearance_Base;
        default: return CssAppearance_None;
    }
}

// The user agent's sheets, parsed once for the process. A host gives every presentation the same few sheets, and once
// parsed their rules are only read: no rule set or object retains them, and no change reaches them. So presentations on
// every thread share them, and they live as long as the process. A sheet is found by its text, which a host may build
// at run time.
struct UserAgentSheets {
    struct Entry {
        PrRawString source;
        uint64_t hash;
        CssSheetData* data;
    };

    PrMutex mutex;
    RawArray<Entry> entries;

    UserAgentSheets() { prMutexInit(&mutex); }
};

const CssSheetData* userAgentSheet(PrStringView source) {
    static UserAgentSheets sheets;
    uint64_t hash = prHashBytes(source.data, source.size, 0);
    prMutexLock(&sheets.mutex);
    for (const UserAgentSheets::Entry& entry : sheets.entries) {
        if (entry.hash == hash && prRawStringView(&entry.source) == source) {
            prMutexUnlock(&sheets.mutex);
            return entry.data;
        }
    }
    CssSheetData* data = cssSheetDataCreate();
    cssSheetDataParse(data, source, nullptr, CssOrigin_UserAgent);
    sheets.entries.push(UserAgentSheets::Entry{prRawStringCopy(source), hash, data});
    prMutexUnlock(&sheets.mutex);
    return data;
}

// Returns true if `node` is still a node of the tree, or is the viewport. A link of a scroller can outlive its box, as
// a smooth scroll of a container that a script removes does.
bool linkLives(const PrLayoutTree* tree, PrLayoutNode node) {
    return node == kPrLayoutNodeNone || prLayoutNodeIsValid(tree, node);
}

// Describes a scroll container of the presentation's tree for its scroller (PrLayoutScrollerHost::describe).
bool describeLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollLinkInfo* out) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(context);
    PrLayoutScrollInfo info{};
    if (!linkLives(r->tree, link.node) || !prLayoutNodeScrollInfo(r->tree, link.node, &info) || !info.scrollContainer)
        return false;
    *out = PrLayoutScrollLinkInfo{
        .kind = PrLayoutScrollLinkKind_Container,
        .userAxes = info.userAxes,
        .chainAxes = info.chainAxes,
        .offset = info.offset,
        .range = info.range,
        .port = info.portExtent,
    };
    return true;
}

// Moves a scroll container of the presentation's tree for its scroller, as the document's own scroll.
void moveLink(void* PR_NULLABLE context, PrLayoutScrollLink link, PrLayoutScrollVec offset) {
    PrCssPresentation* r = static_cast<PrCssPresentation*>(context);
    if (linkLives(r->tree, link.node))
        scrollTree(r, link.node, offset);
}

// Returns the extent of the document's viewport as its host now gives it, which may depend on another document's
// layout: a frame's on its iframe's box. A host that gives none leaves the extent that the presentation last had.
PrLayoutVec currentExtent(const PrCssPresentation* presentation) {
    const DomDocumentHost* host = presentation->document->host;
    PrVec2 viewport{};
    if (host != nullptr && host->viewport != nullptr && host->viewport(host->context, &viewport))
        return prLayoutVecFromPx(viewport);
    return presentation->extent;
}

// The physical axis of a scroll container that a progress-based timeline follows, and whether the container's scroll
// origin is at the far end of it: the right or the bottom (css-writing-modes-4/#logical-to-physical).
struct TimelineAxis {
    bool vertical;
    bool flipped;
};

// Returns the axis that `axis` names in the writing mode and direction of `style`, the scroll container's.
TimelineAxis timelineAxis(const CssComputedStyle* PR_NULLABLE style, PrCssScrollAxis axis) {
    PrCssKeyword mode = PrCssKeyword_HorizontalTb;
    bool rtl = false;
    if (style != nullptr) {
        mode = cssComputedFirstKeyword(style, PrCssProperty_WritingMode);
        rtl = cssComputedFirstKeyword(style, PrCssProperty_Direction) == PrCssKeyword_Rtl;
    }
    bool vertical = mode == PrCssKeyword_VerticalRl || mode == PrCssKeyword_VerticalLr ||
        mode == PrCssKeyword_SidewaysRl || mode == PrCssKeyword_SidewaysLr;
    // The block axis runs from the right in the right-to-left vertical modes, and the inline axis of a vertical mode
    // from the bottom where its lines run upward: rtl, or ltr in sideways-lr.
    bool flippedX = vertical ? mode == PrCssKeyword_VerticalRl || mode == PrCssKeyword_SidewaysRl : rtl;
    bool flippedY = vertical && (mode == PrCssKeyword_SidewaysLr ? !rtl : rtl);
    bool y = axis == PrCssScrollAxis_Y || (axis == PrCssScrollAxis_Block && !vertical) ||
        (axis == PrCssScrollAxis_Inline && vertical);
    return TimelineAxis{y, y ? flippedY : flippedX};
}

// Returns the element whose style decides how a scroll container scrolls: its own, or for the viewport, which
// kPrLayoutNodeNone stands for, the root's, which propagates to it.
const PrDomElement* PR_NULLABLE scrollStyleElementOf(PrCssPresentation* r, PrLayoutNode container) {
    if (container == kPrLayoutNodeNone)
        return domDocumentElement(r->document);
    const PrDomNode* node = cssPresentationBoxNode(r, container);
    return node != nullptr ? domElementFromNode(node) : nullptr;
}

// Returns true if the scroll container, or the viewport for kPrLayoutNodeNone, scrolls along `axis` in its writing
// mode: its overflow along it is not clip, nor for an element's box visible, which does not scroll
// (scroll-animations-1/#scroll-notation).
bool scrollsAlong(PrCssPresentation* r, PrLayoutNode container, PrCssScrollAxis axis) {
    const PrDomElement* element = scrollStyleElementOf(r, container);
    const CssComputedStyle* style = element != nullptr ? cssPresentationStyle(r, element) : nullptr;
    if (style == nullptr)
        return container == kPrLayoutNodeNone;
    bool vertical = timelineAxis(style, axis).vertical;
    PrCssKeyword overflow =
        cssComputedFirstKeyword(style, vertical ? PrCssProperty_OverflowY : PrCssProperty_OverflowX);
    return overflow != PrCssKeyword_Clip && (container == kPrLayoutNodeNone || overflow != PrCssKeyword_Visible);
}

// Returns the nearest scroll container around `box` that scrolls along `axis`, or kPrLayoutNodeNone for the viewport.
PrLayoutNode scrollContainerAlong(PrCssPresentation* r, PrLayoutNode box, PrCssScrollAxis axis) {
    PrLayoutNode container = prLayoutNodeScrollContainer(r->tree, box);
    while (container != kPrLayoutNodeNone && !scrollsAlong(r, container, axis))
        container = prLayoutNodeScrollContainer(r->tree, container);
    return container;
}

// Returns the box of the element, or of its pseudo-element `pseudo`, that a progress-based timeline follows, or
// kPrLayoutNodeNone.
PrLayoutNode timelineBox(PrCssPresentation* r, const PrDomElement* PR_NULLABLE element, CssPseudo pseudo) {
    if (element == nullptr || element->document != r->document || !domIsConnected(element))
        return kPrLayoutNodeNone;
    const PrDomNode* node = pseudo == CssPseudo_None ? element : cssPresentationPseudoNode(r, element, pseudo);
    return node != nullptr ? layoutNodeOf(r, node) : PrLayoutNode(kPrLayoutNodeNone);
}

// Returns the inset of a view progress timeline's visibility range from the start of the scrollport, or from its end if
// `end`, along an axis on which the scrollport is `size` px: auto, which is the scroll padding `padding` on that edge,
// or a <length-percentage> of the scrollport's size (scroll-animations-1/#view-timeline-inset). An item that gives one
// inset gives it to both edges.
double viewInset(const CssValueList& inset, bool end, double size, PrLayoutUnit padding) {
    CssValueRun run = cssValueListRun(&inset);
    uint32_t at = run.count;
    for (uint32_t i = 0, n = 0; i < run.count; i += run.values[i].next, ++n) {
        if (n == 0 || (end && n == 1))
            at = i;
    }
    double px = 0;
    if (at == run.count || cssValueIsKeyword(&run.values[at], PrCssKeyword_Auto) || !cssResolveLength(run, at, size, &px))
        return prLayoutUnitToPxDouble(padding);
    return px;
}

// The scroll container that a progress-based timeline follows, as a box, or kPrLayoutNodeNone for the viewport, and the
// axis along it.
struct TimelinePlace {
    PrLayoutNode container;
    TimelineAxis axis;
};

// Writes the box of what the progress-based timeline follows, and the scroll container that it follows in the last
// layout, with that container's scroll info. Returns false if the box has none, or if it finds no scroll container that
// scrolls along its axis where it looks for one: the nearest around the box, the viewport for root, or the box itself
// for self (scroll-animations-1/#scroll-notation).
bool timelineContainer(PrCssPresentation* r, const PrCssTimeline* timeline, PrLayoutNode* box, PrLayoutNode* container,
        PrLayoutScrollInfo* info) {
    const CssTimelineSource& source = timeline->source;
    *box = timelineBox(r, timeline->element, source.pseudo);
    if (*box == kPrLayoutNodeNone)
        return false;
    *container = scrollContainerAlong(r, *box, source.axis);
    // An element's own scroll is the viewport's if it is the document's scrolling element.
    bool viewportsOwn = timeline->element == prCssDocumentScrollingElement(r->document) &&
        source.pseudo == CssPseudo_None;
    if (timeline->kind == PrCssTimelineKind_Scroll && source.scroller == CssTimelineScroller_Root)
        *container = kPrLayoutNodeNone;
    else if (timeline->kind == PrCssTimelineKind_Scroll && source.scroller == CssTimelineScroller_Self)
        *container = viewportsOwn ? PrLayoutNode(kPrLayoutNodeNone) : *box;
    return prLayoutNodeScrollInfo(r->tree, *container, info) && info->scrollContainer &&
        scrollsAlong(r, *container, source.axis);
}

// Writes where the last layout put what the progress-based timeline follows, the element of the scroll container that
// it found, and, if `place` is not null, that container's place. Returns false if timelineContainer finds none.
bool timelineGeometry(PrCssPresentation* r, const PrCssTimeline* timeline, CssTimelineGeometry* out,
        PrDomElement* PR_NULLABLE* scroller, TimelinePlace* PR_NULLABLE place = nullptr) {
    *scroller = nullptr;
    const CssTimelineSource& source = timeline->source;
    PrLayoutNode box = kPrLayoutNodeNone;
    PrLayoutNode container = kPrLayoutNodeNone;
    PrLayoutScrollInfo info{};
    if (!timelineContainer(r, timeline, &box, &container, &info))
        return false;
    PrDomElement* scrolling = prCssDocumentScrollingElement(r->document);
    if (container == kPrLayoutNodeNone) {
        *scroller = scrolling;
    } else {
        const PrDomNode* node = cssPresentationBoxNode(r, container);
        *scroller = node != nullptr ? domElementFromNode(const_cast<PrDomNode*>(node)) : nullptr;
    }
    const PrDomElement* styled = scrollStyleElementOf(r, container);
    TimelineAxis axis = timelineAxis(styled != nullptr ? cssPresentationStyle(r, styled) : nullptr, source.axis);
    if (place != nullptr)
        *place = TimelinePlace{.container = container, .axis = axis};
    auto along = [&](PrDVec2 px) { return axis.vertical ? px.y : px.x; };
    double low = along(prLayoutScrollVecToPx(PrLayoutScrollVec{info.range.left, info.range.top}));
    double high = along(prLayoutScrollVecToPx(PrLayoutScrollVec{info.range.right, info.range.bottom}));
    double position = along(prLayoutScrollVecToPx(info.offset));
    *out = CssTimelineGeometry{};
    out->position = axis.flipped ? -position : position;
    out->range = axis.flipped ? -low : high;
    if (timeline->kind != PrCssTimelineKind_View)
        return true;
    // The subject's border box and the scrollport, unscrolled and untransformed, along the axis from the scroll origin
    // (scroll-animations-1/#view-timelines-ranges).
    PrLayoutRect port{};
    if (container != kPrLayoutNodeNone)
        port = prLayoutNodeBounds(r->tree, container, PrLayoutCoordinates_Layout);
    auto alongUnits = [&](PrLayoutVec vec) { return prLayoutUnitToPxDouble(axis.vertical ? vec.y : vec.x); };
    double portStart = prLayoutUnitToPxDouble(axis.vertical ? port.top : port.left) + alongUnits(info.portOffset);
    double portSize = alongUnits(info.portExtent);
    PrLayoutRect subject = prLayoutNodeBounds(r->tree, box, PrLayoutCoordinates_Layout);
    double subjectLow = prLayoutUnitToPxDouble(axis.vertical ? subject.top : subject.left) - portStart;
    double subjectHigh = prLayoutUnitToPxDouble(axis.vertical ? subject.bottom : subject.right) - portStart;
    out->subjectStart = axis.flipped ? portSize - subjectHigh : subjectLow;
    out->subjectEnd = axis.flipped ? portSize - subjectLow : subjectHigh;
    PrLayoutUnit padding[PrRectSide_Count] = {};
    prLayoutNodeScrollPadding(r->tree, container, padding);
    PrRectSide startSide = axis.vertical ? PrRectSide_Top : PrRectSide_Left;
    PrRectSide endSide = axis.vertical ? PrRectSide_Bottom : PrRectSide_Right;
    if (axis.flipped) {
        PrRectSide side = startSide;
        startSide = endSide;
        endSide = side;
    }
    out->visibleStart = viewInset(source.inset, false, portSize, padding[startSide]);
    out->visibleEnd = portSize - viewInset(source.inset, true, portSize, padding[endSide]);
    return true;
}

// Returns the layout node that shows the composited effects of a target, whose box is a layer for them, or
// kPrLayoutNodeNone if the target has none.
PrLayoutNode compositedNode(const PrCssPresentation* presentation, const PrDomNode* target) {
    uint32_t at = cssPresentationNodeEntry(presentation, target);
    if (at != kHashMissing && presentation->entries.data[at].sideEffects.layer)
        return presentation->entries.data[at].layoutNode;
    return kPrLayoutNodeNone;
}

// Brings the computed style of `element` up to date: restyles the document for `extent`, and lays it out if the style
// of the element or of one of its flat tree ancestors, which it may inherit, read the size of a query container, which
// layout gives as it styles the container's content (PrLayoutStyler).
void styleCurrent(PrCssPresentation* r, const PrDomElement* element, PrLayoutVec extent) {
    restyle(r, extent);
    // Animations that wait for the update's layout are decided as the update completes, and content that a restyle for
    // a new extent left to layout is styled as layout lays it out.
    if (r->deferredAnimations.count != 0 || r->deferredContents.count != 0) {
        cssPresentationFlush(r);
        return;
    }
    if (!r->layoutStale || !r->queried)
        return;
    for (const PrDomElement* at = element; at != nullptr; at = domElementFromNode(domFlatParent(at))) {
        uint32_t entry = cssPresentationNodeEntry(r, at);
        if (entry != kHashMissing && r->entries.data[entry].queries) {
            cssPresentationFlush(r);
            return;
        }
    }
}

} // namespace

void cssPresentationRuleChanged(PrCssPresentation* presentation, const CssRuleData* rule) {
    if (presentation->restyleAll)
        return;
    RawArray<uint32_t> features;
    PrDomElement* root = domDocumentElement(presentation->document);
    if (!cssRuleSubjectFeatures(rule, &features) || presentation->rules.reads.global) {
        features.reset();
        cssPresentationChanged(presentation);
        return;
    }
    presentation->changed = true;
    presentation->rulesStale = true;
    if (root != nullptr && features.count != 0) {
        // The elements that carry a feature are restyled, in the same way as the descendant invalidations of a change
        // at the root.
        if (carries(root, features.data, features.count))
            mark(root, DomStyleFlag_Self);
        addFeatures(presentation, root, features);
    }
    features.reset();
}

void cssPresentationReadStructure(PrCssPresentation* presentation, Span<const CssStructureRead> reads) {
    for (const CssStructureRead& read : reads) {
        uint32_t at = cssPresentationNodeEntry(presentation, read.node);
        if (at != kHashMissing)
            presentation->entries.data[at].structure |= read.flags;
    }
}

void cssPresentationResourceLoaded(PrCssPresentation* presentation) {
    presentation->changed = true;
}

void cssPresentationInserted(PrCssPresentation* presentation, PrDomNode* node) {
    mark(node, DomStyleFlag_Self | DomStyleFlag_Subtree);
    markChildren(presentation, node);
    markStructureReaders(presentation, node);
    reprojectReach(presentation, node->parent, CssBoxChange_Children);
    if (presentation->rules.reads.direction && invalidates(presentation))
        invalidateDirection(presentation, node);
    // The contents of the new subtree can make the :has() of an ancestor or an earlier sibling match.
    if (!presentation->restyleAll && presentation->rules.anchors.anchors.count != 0)
        invalidateAnchors(presentation, node, presentation->rules.anchors);
}

void cssPresentationRemoving(PrCssPresentation* presentation, PrDomNode* node) {
    reprojectReach(presentation, node->parent, CssBoxChange_Children);
    // The ancestors of a focused, hovered or active element lose :focus-within, :hover or :active when it is removed.
    const PrDomDocument* document = node->document;
    const PrDomElement* pointed[] = {document->focused, document->hovered, document->active};
    const CssPseudoClass focus[] = {CssPseudoClass_Focus, CssPseudoClass_FocusVisible, CssPseudoClass_FocusWithin};
    const CssPseudoClass hover = CssPseudoClass_Hover;
    const CssPseudoClass active = CssPseudoClass_Active;
    const CssPseudoClass* states[] = {focus, &hover, &active};
    const uint32_t counts[] = {3, 1, 1};
    for (uint32_t p = 0; p < 3; ++p) {
        bool inside = false;
        for (const PrDomNode* at = pointed[p]; at != nullptr && !inside; at = at->parent)
            inside = at == node;
        for (PrDomNode* at = inside ? node->parent : nullptr; at != nullptr; at = at->parent) {
            if (PrDomElement* ancestor = domElementFromNode(at))
                cssPresentationStateChanged(presentation, ancestor, states[p], counts[p]);
        }
    }
    if (!presentation->restyleAll && presentation->rules.anchors.anchors.count != 0)
        invalidateAnchors(presentation, node, presentation->rules.anchors);
    if (presentation->rules.reads.direction && invalidates(presentation))
        invalidateDirection(presentation, node);
    markStructureReaders(presentation, node);
    forget(presentation, node);
    markChildren(presentation, node);
}

void cssPresentationClassesChanged(PrCssPresentation* presentation, PrDomElement* element, PrStringView oldValue,
        PrStringView value) {
    if (domIsConnected(element) && element->document == presentation->document && invalidates(presentation))
        invalidateClasses(presentation, element, oldValue, value);
}

void cssPresentationAttributeChanged(PrCssPresentation* presentation, PrDomElement* element, DomNamespaceId space,
        PrStringView name, PrStringView oldValue, PrStringView value) {
    // HTML's attributes are in no namespace. An attribute in another namespace, such as xml:lang, reaches what reads
    // its local name.
    bool html = space == PrDomNamespace_None;
    // CSS hears the change first, and has dropped the hints that the attribute builds (css_hints.h).
    CssHintReach hinted = html ? cssHintsMapped(element, name) : CssHintReach_None;
    // An element's attributes can give its layout record, and the records of other elements, beyond their styles.
    if (html && presentation->refined)
        reprojectReach(presentation, element, CssBoxChange_Attributes);
    if (!invalidates(presentation))
        return;
    switch (hinted) {
        case CssHintReach_None: break;
        case CssHintReach_Self:
            presentation->changed = true;
            mark(element, DomStyleFlag_Self);
            break;
        case CssHintReach_Subtree:
            presentation->changed = true;
            mark(element, DomStyleFlag_Self | DomStyleFlag_Subtree);
            break;
        case CssHintReach_Readers:
            presentation->changed = true;
            mark(element, DomStyleFlag_Self);
            cssHintsEachReader(element, [](void*, PrDomElement* reader) { mark(reader, DomStyleFlag_Self); }, nullptr);
            break;
        case CssHintReach_Document:
            presentation->changed = true;
            presentation->restyleAll = true;
            break;
    }
    invalidate(presentation, element, cssFeatureHash(CssFeature_Attribute, name));
    // The element's language is part of its style, and a change of locale restyles its descendants (changeOf).
    bool language = name == "lang" && (space == PrDomNamespace_Xml ||
        (html && (element->space == PrDomNamespace_Html || element->space == PrDomNamespace_Svg)));
    if (language) {
        presentation->changed = true;
        mark(element, DomStyleFlag_Self);
    }
    if (!html)
        return;
    // A style that reads attributes through attr() restyles its element: the element's inline style, a rule whose
    // attr() takes its name from another function, or one whose attr() substitutes an attribute's value that holds an
    // attr() in turn.
    const CssElementStyle* style = element->style;
    if (presentation->rules.reads.attributes ||
            (style != nullptr && style->inlineStyle != nullptr && cssBlockReadsAttributes(&style->inlineStyle->block)) ||
            (presentation->rules.reads.nestedAttributes && cssElementNestsAttr(element))) {
        presentation->changed = true;
        mark(element, DomStyleFlag_Self);
    }
    // The style attribute styles only the element.
    if (name == "style") {
        presentation->changed = true;
        mark(element, DomStyleFlag_Self);
    }
    // What the element's markup gives its box, such as the spans of a table cell, comes from its attributes, not from
    // its style (CssBoxTraits).
    if (html && cssBoxReads(element, name)) {
        uint32_t at = cssPresentationNodeEntry(presentation, element);
        if (at != kHashMissing && presentation->entries.data[at].node != nullptr) {
            presentation->entries.data[at].reprojectPending = true;
            presentation->changed = true;
            // The traits may decide which children generate boxes.
            mark(element, DomStyleFlag_Self | DomStyleFlag_Subtree);
        }
    }
    if (name == "class") {
        invalidateClasses(presentation, element, oldValue, value);
    } else if (name == "id" && oldValue != value) {
        if (oldValue.size != 0)
            invalidate(presentation, element, cssFeatureHash(CssFeature_Id, oldValue));
        if (value.size != 0)
            invalidate(presentation, element, cssFeatureHash(CssFeature_Id, value));
    }
    // An attribute can decide a state of the element or of its descendants.
    if (presentation->rules.reads.states && decidesStates(name))
        invalidate(presentation, element, cssFeatureHash(CssFeature_State, ""));
}

void cssPresentationDataChanged(PrCssPresentation* presentation, PrDomNode* node) {
    presentation->changed = true;
    mark(node, DomStyleFlag_Self);
    markStructureReaders(presentation, node);
    // A text's content can give the layout records of its parent and of other elements beyond their styles.
    reprojectReach(presentation, node->parent, CssBoxChange_Children);
    if (presentation->rules.reads.direction && invalidates(presentation))
        invalidateDirection(presentation, node);
    // :empty in a :has() argument reads whether an element has text.
    if (!presentation->restyleAll && presentation->rules.reads.structure && presentation->rules.anchors.anchors.count != 0)
        invalidateAnchors(presentation, node, presentation->rules.anchors);
    // :empty reads whether an element has text.
    if (presentation->rules.reads.structure && node->parent != nullptr && readsEmpty(presentation, node->parent))
        mark(node->parent, DomStyleFlag_Self);
}

void cssPresentationContentChanged(PrCssPresentation* presentation, PrDomElement* element) {
    presentation->changed = true;
    mark(element, DomStyleFlag_Content);
}

void cssPresentationStateChanged(PrCssPresentation* presentation, PrDomElement* element, const CssPseudoClass* states,
        uint32_t count) {
    if (!invalidates(presentation))
        return;
    for (uint32_t i = 0; i < count; ++i)
        invalidate(presentation, element, cssFeatureHash(CssFeature_PseudoClass, kCssPseudoClassName[states[i]]));
}

void cssPresentationSlotChanged(PrCssPresentation* presentation, PrDomElement* slot,
        PrDomNode* const PR_NONNULL* PR_NULLABLE before, uint32_t beforeCount) {
    presentation->changed = true;
    uint32_t count = domSlotAssignedCount(slot);
    PrDomNode* const* now = domSlotAssigned(slot);
    auto holds = [](PrDomNode* const* PR_NULLABLE list, uint32_t size, const PrDomNode* node) {
        for (uint32_t i = 0; i < size; ++i) {
            if (list[i] == node)
                return true;
        }
        return false;
    };
    for (uint32_t i = 0; i < beforeCount; ++i) {
        PrDomNode* node = before[i];
        if (holds(now, count, node))
            continue;
        // A node that another slot took inherits from that slot now.
        if ((node->flags & DomNodeFlag_Slotted) != 0)
            mark(node, DomStyleFlag_Self | DomStyleFlag_Subtree);
        else
            forget(presentation, node);
    }
    for (uint32_t i = 0; i < count; ++i) {
        if (!holds(before, beforeCount, now[i]))
            mark(now[i], DomStyleFlag_Self | DomStyleFlag_Subtree);
    }
    // The slot's children are in the flat tree while it has nothing assigned.
    if ((beforeCount == 0) != (count == 0)) {
        for (PrDomNode* child = slot->first; child != nullptr; child = child->next) {
            if (count != 0)
                forget(presentation, child);
            else
                mark(child, DomStyleFlag_Self | DomStyleFlag_Subtree);
        }
    }
    mark(slot, DomStyleFlag_Children);
    // Whether a slot has slotted nodes, which :has-slotted reads, changes for the slot and for each slot that it is
    // assigned to in turn, whose flattened slottables include its own (css-shadow-1/#selectordef-has-slotted).
    for (PrDomNode* at = slot; at != nullptr && domIsSlot(at); at = domAssignedSlot(at))
        mark(at, DomStyleFlag_Self);
}

void cssPresentationShadowAttached(PrCssPresentation* presentation, PrDomElement* host) {
    presentation->changed = true;
    // The rules match by scope once the document has a shadow tree whose sheets style it alone, which a use element's
    // does not (dom_use.h). Filing them again changes no light element's matches.
    if (!presentation->rules.shadows && host->document->slots->scopes)
        presentation->rulesStale = true;
    for (PrDomNode* child = host->first; child != nullptr; child = child->next)
        forget(presentation, child);
    mark(host, DomStyleFlag_Children);
}

void cssPresentationWheelListenersChanged(PrCssPresentation* presentation, PrDomElement* element) {
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    if (at == kHashMissing || presentation->entries.data[at].node == nullptr)
        return;
    presentation->entries.data[at].reprojectPending = true;
    presentation->changed = true;
    mark(element, DomStyleFlag_Self);
}

void cssPresentationTopLayerChanged(PrCssPresentation* presentation, PrDomElement* element) {
    presentation->changed = true;
    presentation->layoutStale = true;
    mark(element, DomStyleFlag_Self);
}

void cssPresentationProcessTopLayerRemovals(PrCssPresentation* presentation) {
    PrDomDocument* document = presentation->document;
    if (document->topLayerRemovals.count == 0)
        return;
    RawArray<PrDomElement*> removed;
    for (PrDomElement* element : document->topLayerRemovals) {
        uint32_t at = cssPresentationNodeEntry(presentation, element);
        const CssPresentationEntry* entry = at != kHashMissing ? &presentation->entries.data[at] : nullptr;
        bool rendered = entry != nullptr && entry->style != nullptr && (entry->boxed || entry->contents);
        if (!rendered || cssComputedFirstKeyword(entry->style, PrCssProperty_Overlay) != PrCssKeyword_Auto)
            removed.push(element);
    }
    for (PrDomElement* element : removed)
        domTopLayerRemoveImmediately(element);
    removed.reset();
}

void cssPresentationStatesChanged(PrCssPresentation* presentation, PrDomElement* element) {
    if (invalidates(presentation) && presentation->rules.reads.states)
        invalidate(presentation, element, cssFeatureHash(CssFeature_State, ""));
}

void cssPresentationFieldChanged(PrCssPresentation* presentation, PrDomElement* element) {
    if (!isTextField(element))
        return;
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    if (at == kHashMissing)
        return;
    CssPresentationPseudo* pseudo = presentation->entries.data[at].pseudos[kFieldContentPseudo];
    uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(presentation, pseudo) : kHashMissing;
    if (own != kHashMissing && presentation->entries.data[own].boxed)
        queueBox(presentation, own, CssPresentationBoxOp_Content);
    // The value of a control decides its automatic direction.
    if (automaticDirection(element)) {
        if (presentation->entries.data[at].direction == CssPresentationDirection_Unknown) {
            invalidate(presentation, element, cssFeatureHash(CssFeature_Attribute, "dir"));
        } else if (!presentation->entries.data[at].directionQueued) {
            presentation->entries.data[at].directionQueued = true;
            presentation->directionQueue.push(at);
            presentation->changed = true;
        }
    }
}

void cssPresentationHostStatesChanged(PrCssPresentation* presentation, PrDomHostState states) {
    // An element that the presentation has not styled takes the host's answers when it is first styled.
    for (uint32_t i = 0; i < presentation->entries.count; ++i) {
        PrDomElement* element = domElementFromNode(const_cast<PrDomNode*>(presentation->entries.data[i].node));
        if (element == nullptr)
            continue;
        if ((states & PrDomHostState_Visited) != 0 && domElementLink(element)) {
            PrStringView href = domElementLinkHref(element);
            cssPresentationAttributeChanged(presentation, element, PrDomNamespace_None, "href", href, href);
        }
        if ((states & PrDomHostState_Autofill) != 0 && domIsHtml(element, PrDomTag_Input)) {
            CssPseudoClass autofill = CssPseudoClass_Autofill;
            cssPresentationStateChanged(presentation, element, &autofill, 1);
        }
    }
}

void cssPresentationFlush(PrCssPresentation* presentation) {
    const DomDocumentHost* host = presentation->document->host;
    if (host != nullptr && host->updatePresentation != nullptr) {
        host->updatePresentation(host->context);
        return;
    }
    prCssPresentationUpdate(presentation, currentExtent(presentation));
}

void cssPresentationRememberSizes(PrCssPresentation* presentation) {
    PrCssPresentation* r = presentation;
    for (PrDomElement* element : r->dropRemembered) {
        if (!domIsConnected(element)) {
            element->state->remembersInline = false;
            element->state->remembersBlock = false;
        }
        domNodeRelease(element);
    }
    r->dropRemembered.clear();
    cssPresentationFlush(r);
    for (const PrDomNode* node : r->remembering)
        rememberSize(r, r->entries.data[cssPresentationNodeEntry(r, node)]);
}

void cssPresentationUpdateBoxes(PrCssPresentation* presentation, PrLayoutVec extent) {
    restyle(presentation, extent);
    if (presentation->layoutStale || presentation->selectionStale) {
        applyEnvironment(presentation);
        applyBoxes(presentation, nullptr);
    }
    // The listeners that make the wheel wait over the whole viewport include the window's, which no change reports, so
    // each update finds them.
    prLayoutTreeSetViewportWheelEvents(presentation->tree, viewportWheelEvents(presentation));
}

bool cssPresentationUpdateLayout(PrCssPresentation* presentation, PrLayoutVec extent) {
    repaintPainters(presentation);
    RawArray<PrLayoutRoot> roots;
    RawArray<PrLayoutNode> layered;
    bool laidOut = false;
    for (;;) {
        // A viewport that lays out pages lays them out in their page boxes, so its extent changes no style or box. It
        // still places the pages across the viewport.
        if (presentation->layoutStale || extent != presentation->laidOutIn) {
            presentation->layoutStale = false;
            presentation->laidOutIn = extent;
            roots.clear();
            layoutRootsOf(presentation, &roots);
            layered.clear();
            topLayerOf(presentation, &layered);
            PrLayoutViewport viewport{
                .root = presentation->root,
                .extent = extent,
                .topLayer = layered.data,
                .topLayerCount = layered.count,
            };
            prLayoutTreeLayout(presentation->tree, &viewport, roots.data, roots.count);
            laidOut = true;
        }
        // The content left to layout that it did not lay out is styled. The animations of the restyles that waited for
        // the layout start from the styles before the update, and the update styles them again, and lays them out, to
        // present them. The ::first-line and ::first-letter that a layout's restyle of a container's content left stale
        // apply as well, and the elements of the top layer and the ::backdrop that it left (layeredStale) are styled.
        bool restyled = restyleDeferredContents(presentation);
        bool decided = decideDeferredAnimations(presentation);
        bool relayered = presentation->layeredStale;
        presentation->layeredStale = false;
        // The animations that name a timeline find it among what the layout's restyles styled, as after a restyle.
        bool retimed = cssAnimateResolveTimelines(presentation);
        if (restyled || decided || retimed || relayered || firstsStale(presentation)) {
            presentation->layoutStale = true;
            cssPresentationUpdateBoxes(presentation, presentation->extent);
            continue;
        }
        // The svg content takes what the restyles of the layout noted, as the update brings it up to date before it
        // lays out, and is laid out again if that changed its boxes.
        if (!updateSvgsAfterLayout(presentation))
            break;
    }
    roots.reset();
    layered.reset();
    // The update's work includes the restyles that its layout made.
    closeUpdate(presentation);
    if (!laidOut) {
        // A face that left with its sheet may have been the last face that the set waited for.
        cssFontsReadinessChanged(presentation->document);
        return false;
    }
    svgsResized(presentation);
    anchorsMoved(presentation);
    // The faces that the layout asked for start loading. A set that waited on this layout and loads no face is loaded.
    syncFonts(presentation);
    cssFontsReadinessChanged(presentation->document);
    return true;
}

bool cssPresentationMeasureTimeline(PrCssPresentation* presentation, const PrCssTimeline* timeline,
        CssTimelineGeometry* out, PrDomElement* PR_NULLABLE* scroller) {
    return timelineGeometry(presentation, timeline, out, scroller);
}

bool cssPresentationTimelineContainer(PrCssPresentation* presentation, const PrCssTimeline* timeline, PrLayoutNode* out) {
    PrLayoutNode box = kPrLayoutNodeNone;
    PrLayoutScrollInfo info{};
    return timelineContainer(presentation, timeline, &box, out, &info);
}

bool cssPresentationTrackScroll(PrCssPresentation* presentation, const PrCssTimeline* timeline, PrLayoutTrackScroll* out) {
    CssTimelineGeometry geometry{};
    PrDomElement* scroller = nullptr;
    TimelinePlace place{};
    if (!timelineGeometry(presentation, timeline, &geometry, &scroller, &place))
        return false;
    double start = 0;
    double end = 0;
    cssTimelineCoverRange(timeline->kind, geometry, &start, &end);
    *out = PrLayoutTrackScroll{
        .container = place.container,
        .vertical = place.axis.vertical,
        .flipped = place.axis.flipped,
        .start = start,
        .end = end,
        .limit = geometry.range,
    };
    return start < end;
}

void cssPresentationSampleTimeline(PrCssPresentation* presentation, PrCssTimeline* timeline) {
    CssTimelineGeometry geometry{};
    PrDomElement* scroller = nullptr;
    bool found = cssPresentationMeasureTimeline(presentation, timeline, &geometry, &scroller);
    cssTimelineSample(timeline, scroller, found ? &geometry : nullptr);
}

bool cssPresentationSvgsResized(PrCssPresentation* presentation) {
    return presentation->svgs.count != 0 && svgsResized(presentation);
}

PrLayoutNode cssPresentationBox(const PrCssPresentation* presentation, const PrDomNode* node) {
    return layoutNodeOf(presentation, node);
}

PrLayoutNode cssPresentationScrollBox(PrCssPresentation* presentation, const PrDomElement* element) {
    if (domIsHtml(element, PrDomTag_Input)) {
        PrLayoutNode text = prCssPresentationFieldText(presentation, element);
        if (text != kPrLayoutNodeNone)
            return prLayoutNodeParent(presentation->tree, text);
    }
    return cssPresentationBox(presentation, element);
}

PrDomNode* PR_NULLABLE cssPresentationNodeFromLayout(const PrCssPresentation* presentation, PrLayoutNode node) {
    return seen(presented(presentation, node));
}

void cssPresentationHits(PrCssPresentation* presentation, PrLayoutVec point, uint32_t limit, RawArray<PrDomNode*>* out) {
    PrLayoutTree* tree = presentation->tree;
    uint32_t start = out->count;
    // A node that a modal dialog makes inert hit tests as if its pointer-events were none, with the boxes that it
    // generates (html/#blocked-by-a-modal-dialog, css-ui-4/#inert).
    const PrDomElement* blocker = domModalBlocker(presentation->document);
    auto add = [&](PrDomNode* PR_NULLABLE node) {
        if (node != nullptr && out->count - start < limit && !domBlockedBy(blocker, node) &&
                out->find(node) == kArrayMissing)
            out->push(node);
    };
    // Most points hit few boxes, which one walk finds. Only if those boxes give too few nodes does a second walk find
    // the rest.
    RawArray<PrLayoutNode> boxes;
    boxes.resize(16);
    uint32_t total = prLayoutTreeHitTest(tree, point, boxes.data, boxes.count);
    uint32_t found = total < boxes.count ? total : boxes.count;
    for (uint32_t i = 0; i < total && out->count - start < limit; ++i) {
        if (i == found) {
            boxes.resize(total);
            prLayoutTreeHitTest(tree, point, boxes.data, boxes.count);
            found = total;
        }
        PrDomNode* node = seen(presenter(presentation, boxes.data[i]));
        const PrDomElement* element = node != nullptr ? domElementFromNode(node) : nullptr;
        const CssPresentationSvg* svg = element != nullptr ? svgFind(presentation, element) : nullptr;
        PrLayoutVec local{};
        if (svg != nullptr && svg->functions != nullptr && prLayoutNodeLocalPoint(tree, boxes.data[i], point, &local)) {
            // The content of an outermost svg element is hit in its content box, which is its viewport.
            PrLayoutRect box = prLayoutNodeReplacedContent(tree, boxes.data[i]);
            PrVec2 at = prLayoutVecToPx(PrLayoutVec{local.x - box.left, local.y - box.top});
            RawArray<CssPresentationSvgHit> hits;
            hits.resize(svg->functions->hitTest(svg->content, at, nullptr, 0));
            svg->functions->hitTest(svg->content, at, hits.data, hits.count);
            for (uint32_t k = 0; k < hits.count; ++k) {
                const CssPresentationSvgHit& hit = hits.data[k];
                // A foreignObject's content is a layout root of its own, which is hit before the foreignObject.
                if (hit.root != kPrLayoutNodeNone) {
                    RawArray<PrLayoutNode> inner;
                    PrLayoutVec within = prLayoutVecFromPx(hit.rootPoint);
                    inner.resize(prLayoutNodeHitTest(tree, hit.root, within, nullptr, 0));
                    prLayoutNodeHitTest(tree, hit.root, within, inner.data, inner.count);
                    for (uint32_t n = 0; n < inner.count; ++n)
                        add(seen(presenter(presentation, inner.data[n])));
                    inner.reset();
                }
                add(const_cast<PrDomElement*>(hit.element));
            }
            hits.reset();
        }
        // An element whose pointer-events is none is not hit itself. Layout returns such a box only for a replaced
        // element, whose content may still be hit.
        const CssComputedStyle* style = element != nullptr ? cssPresentationStyle(presentation, element) : nullptr;
        if (style == nullptr || cssComputedFirstKeyword(style, PrCssProperty_PointerEvents) != PrCssKeyword_None)
            add(node);
    }
    boxes.reset();
}

const CssComputedStyle* PR_NULLABLE cssPresentationStyle(const PrCssPresentation* presentation, const PrDomElement* element) {
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    return at != kHashMissing ? presentation->entries.data[at].style : nullptr;
}

bool cssPresentationIsInteractive(PrCssPresentation* presentation, const PrDomElement* element) {
    styleCurrent(presentation, element, presentation->extent);
    return interactive(presentation, element);
}

bool cssPresentationIsInert(PrCssPresentation* presentation, const PrDomElement* element) {
    if (domBlockedBy(domModalBlocker(element->document), element))
        return true;
    styleCurrent(presentation, element, presentation->extent);
    const CssComputedStyle* style = cssPresentationStyle(presentation, element);
    return style != nullptr && cssComputedFirstKeyword(style, PrCssProperty_Interactivity) == PrCssKeyword_Inert;
}

const PrDomNode* PR_NULLABLE cssPresentationBoxNode(const PrCssPresentation* presentation, PrLayoutNode box) {
    const PrDomNode* node = presented(presentation, box);
    return node != nullptr && !isPseudo(node) ? node : nullptr;
}

const PrDomNode* PR_NULLABLE cssPresentationTextSource(const PrCssPresentation* presentation, PrLayoutNode text,
        uint32_t* start) {
    *start = 0;
    PrLayoutTree* tree = presentation->tree;
    const PrDomNode* node = presented(presentation, text);
    if (node != nullptr) {
        if (!domIsText(node))
            return nullptr;
        for (const CssPresentationFirsts& firsts : presentation->firsts) {
            if (firsts.letterSource == text && firsts.letterBox != kPrLayoutNodeNone)
                *start = firsts.letterEnd;
        }
        return node;
    }
    // A first letter's text has no key: its box's parent is the letter's box.
    PrLayoutNode parent = prLayoutNodeIsValid(tree, text) ? prLayoutNodeParent(tree, text) : kPrLayoutNodeNone;
    for (const CssPresentationFirsts& firsts : presentation->firsts) {
        if (parent == kPrLayoutNodeNone || firsts.letterBox != parent)
            continue;
        const PrDomNode* source = presented(presentation, firsts.letterSource);
        if (source == nullptr || !domIsText(source))
            return nullptr;
        *start = firsts.letterStart;
        return source;
    }
    return nullptr;
}

bool cssPresentationTextBox(const PrCssPresentation* presentation, const PrDomNode* text, uint32_t offset, bool upstream,
        PrLayoutTextPosition* out) {
    PrLayoutTree* tree = presentation->tree;
    PrLayoutNode box = layoutNodeOf(presentation, text);
    bool shows = box != kPrLayoutNodeNone && prLayoutNodeIsValid(tree, box) &&
        prLayoutNodeKind(tree, box) == PrLayoutNodeKind_Text;
    if (!shows)
        return false;
    for (const CssPresentationFirsts& firsts : presentation->firsts) {
        if (firsts.letterSource != box || firsts.letterBox == kPrLayoutNodeNone ||
                !prLayoutNodeIsValid(tree, firsts.letterBox))
            continue;
        if (offset > firsts.letterEnd || (offset == firsts.letterEnd && !upstream)) {
            *out = PrLayoutTextPosition{box, offset - firsts.letterEnd};
            return true;
        }
        PrLayoutNode letter = prLayoutNodeFirstChild(tree, firsts.letterBox);
        if (letter == kPrLayoutNodeNone)
            return false;
        uint32_t at = offset > firsts.letterStart ? offset - firsts.letterStart : 0;
        *out = PrLayoutTextPosition{letter, at};
        return true;
    }
    *out = PrLayoutTextPosition{box, offset};
    return true;
}

const CssComputedStyle* cssPresentationStyleUnder(PrCssPresentation* presentation, const PrDomElement* element,
        const CssComputedStyle* PR_NULLABLE parent) {
    startThreads(presentation);
    cssStylePrepare(const_cast<PrDomElement*>(element));
    // The element is a copy, made again by each build of its tree, which may take the place of a copy that the matchers
    // learned of.
    cssCascadeScratchForget(&presentation->threads.data[0].scratch);
    CssCascadeInput input{
        .element = element,
        .parent = parent,
        .rootFont = presentation->rootFont,
        .viewport = viewportOf(presentation),
        .fresh = false,
        .matched = nullptr,
        .pseudo = CssPseudo_None,
    };
    topLayerInput(presentation, element, input);
    CssPresentationThread& thread = presentation->threads.data[0];
    uint32_t reads = readsMark(presentation);
    const CssComputedStyle* style = cssCascadeStyle(&presentation->rules, &thread.builder, &thread.scratch, input);
    discardReads(presentation, reads);
    return style;
}

const CssComputedStyle* PR_NULLABLE cssPresentationPseudoStyleUnder(PrCssPresentation* presentation,
        const PrDomElement* element, CssPseudo pseudo, const CssComputedStyle* PR_NULLABLE parent) {
    if (!stylesFirsts(presentation))
        return nullptr;
    startThreads(presentation);
    cssStylePrepare(const_cast<PrDomElement*>(element));
    cssCascadeScratchForget(&presentation->threads.data[0].scratch);
    if (cssCascadeOriginating(&presentation->rules, &presentation->threads.data[0].scratch, element, 1u << pseudo) == 0)
        return nullptr;
    uint32_t reads = readsMark(presentation);
    const CssComputedStyle* style = cascadeFirst(presentation, element, pseudo, parent);
    discardReads(presentation, reads);
    return style;
}

const CssComputedStyle* cssPresentationStyleOfBlocks(PrCssPresentation* presentation,
        const CssComputedStyle* PR_NULLABLE parent, CssPseudo pseudo,
        const CssDeclarationBlock* PR_NONNULL const* PR_NONNULL blocks, uint32_t count) {
    startThreads(presentation);
    PrDomElement* root = prDomDocumentElement(presentation->document);
    PR_ASSERT(root != nullptr);
    CssCascadeInput input{
        .element = root,
        .parent = parent,
        .rootFont = presentation->rootFont,
        .viewport = viewportOf(presentation),
        .pseudo = pseudo,
    };
    CssPresentationThread& thread = presentation->threads.data[0];
    return cssCascadeBlocks(&presentation->rules, &thread.builder, &thread.scratch, input, blocks, count);
}

PrLayoutStyleIndex cssPresentationRecord(PrCssPresentation* presentation, const CssComputedStyle* style) {
    bool reads = false;
    return project(presentation, style, Presentation{}, CssAnimateSideEffects{}, &reads);
}

PrLayoutStyleIndex cssPresentationAnonymousRecord(PrCssPresentation* presentation, const CssComputedStyle* parent) {
    bool reads = false;
    return anonymousRecord(presentation, parent, CssValueRun{}, &reads);
}

bool cssPresentationImageReady(PrCssPresentation* presentation, CssValueRun value) {
    PrStringView reference{};
    if (!urlOf(value, &reference))
        return false;
    CssPresentationImage* loaded = imageOf(presentation, reference);
    return loaded != nullptr && loaded->state == CssPresentationImageState_Loaded;
}

bool cssPresentationCreateImage(PrCssPresentation* presentation, PrLayoutNode box, const CssComputedStyle* style,
        CssValueRun value) {
    PrCssPresentation* r = presentation;
    PrStringView reference{};
    if (!urlOf(value, &reference))
        return false;
    CssPresentationImage* loaded = imageOf(r, reference);
    if (loaded == nullptr || loaded->state != CssPresentationImageState_Loaded)
        return false;
    PrLayoutNode image = prLayoutNodeCreateReplaced(r->tree, box, cssPresentationAnonymousRecord(r, style));
    CssPresentationImageDrawing drawing = imageDrawingOf(r, style);
    prLayoutNodeSetNaturalSize(r->tree, image, orientedSize(loaded->natural, loaded->image, drawing.oriented));
    PrLayoutContent content{};
    if (loaded->image != nullptr) {
        content.kind = PrLayoutContentKind_Image;
        content.image = loaded->image;
        content.upright = drawing.oriented;
        content.limit = drawing.limit;
        content.rendering = drawing.rendering;
    } else {
        content.kind = PrLayoutContentKind_Painter;
        content.painter = domImageVariantsPainter(loaded->variants, imageEnvironmentOf(r, drawing));
    }
    prLayoutNodeSetContent(r->tree, image, &content);
    return true;
}

void cssPresentationReconcileRoot(PrCssPresentation* presentation) {
    PrDomElement* root = prDomDocumentElement(presentation->document);
    if (root != nullptr && presentation->root != kPrLayoutNodeNone)
        reconcile(presentation, root, presentation->root);
}

void cssPresentationReprojectReferencing(PrCssPresentation* presentation) {
    reprojectReferencing(presentation);
}

CssColorEnvironment cssPresentationColorEnvironment(const PrCssPresentation* presentation) {
    return colorEnvironmentOf(presentation, presentation->headroom, nullptr);
}

CssColorContext cssPresentationColorContext(PrCssPresentation* presentation, const PrDomElement* element) {
    styleCurrent(presentation, element, presentation->extent);
    CssColorEnvironment environment = cssPresentationColorEnvironment(presentation);
    const CssComputedStyle* style = cssPresentationStyle(presentation, element);
    if (style == nullptr)
        return CssColorContext{.current = PrColor{0, 0, 0, 1}, .environment = environment};
    return cssStyleColorContext(style, environment);
}

const CssComputedStyle* PR_NULLABLE cssPresentationStyleCurrent(PrCssPresentation* presentation, const PrDomElement* element) {
    styleCurrent(presentation, element, presentation->extent);
    return cssPresentationStyle(presentation, element);
}

void cssPresentationRestyleDeferredContents(PrCssPresentation* presentation) {
    restyleDeferredContents(presentation);
}

void cssPresentationEffectChanged(PrCssPresentation* presentation, const PrDomElement* element) {
    if (!domIsConnected(element) || element->document != presentation->document)
        return;
    mark(const_cast<PrDomElement*>(element), DomStyleFlag_Self);
    presentation->changed = true;
}

void cssPresentationAttributesAnimated(PrCssPresentation* presentation, PrDomElement* element) {
    if (!domIsConnected(element) || element->document != presentation->document)
        return;
    if (presentation->refined)
        reprojectReach(presentation, element, CssBoxChange_Attributes);
    mark(element, DomStyleFlag_Self);
    presentation->changed = true;
}

void cssPresentationAnimateTarget(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo) {
    if (!domIsConnected(element) || element->document != presentation->document)
        return;
    const PrDomNode* target = pseudo == CssPseudo_None ? element : cssPresentationPseudoNode(presentation, element, pseudo);
    // A pseudo-element that is not generated yet is generated as its element is styled.
    if (target != nullptr)
        mark(const_cast<PrDomNode*>(target), DomStyleFlag_Animate);
    else
        mark(const_cast<PrDomElement*>(element), DomStyleFlag_Self);
    presentation->changed = true;
}

bool cssPresentationMapFromContent(PrCssPresentation* presentation, const PrDomElement* element, PrDVec2* points,
        uint32_t count) {
    PrLayoutTree* tree = presentation->tree;
    PrLayoutNode box = layoutNodeOf(presentation, element);
    if (box == kPrLayoutNodeNone)
        return false;
    PrLayoutRect content = prLayoutNodeReplacedContent(tree, box);
    for (uint32_t i = 0; i < count; ++i) {
        points[i].x += prLayoutUnitToPxDouble(content.left);
        points[i].y += prLayoutUnitToPxDouble(content.top);
    }
    return prLayoutNodeMapFromBox(tree, box, points, count);
}

void cssPresentationScrollTo(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutScrollVec offset, bool smooth) {
    PrCssPresentation* r = presentation;
    const CssMediaEnvironment* media = r->document->media;
    bool reduced = smooth && media != nullptr &&
        cssMediaEnvironmentKeyword(media, PrCssDescriptor_MediaPrefersReducedMotion) == PrCssKeyword_Reduce;
    PrLayoutScrollInfo info{};
    if (smooth && !reduced && prLayoutNodeScrollInfo(r->tree, node, &info) && info.scrollContainer) {
        // The smooth scroll ends within the range as the last layout left it, as an instant scroll does.
        PrLayoutScrollVec to = prLayoutScrollClamp(offset, info.range);
        if (to == info.offset) {
            prLayoutScrollerCancel(r->scroller, PrLayoutScrollLink{.node = node});
            return;
        }
        prLayoutScrollerScrollTo(r->scroller, PrLayoutScrollLink{.node = node}, to, true, r->scrollTime);
        return;
    }
    prLayoutScrollerCancel(r->scroller, PrLayoutScrollLink{.node = node});
    scrollTree(presentation, node, offset);
}

bool cssPresentationScrollsSmoothly(PrCssPresentation* presentation, PrLayoutNode node, PrCssScrollBehavior behavior) {
    if (behavior != PrCssScrollBehavior_Auto)
        return behavior == PrCssScrollBehavior_Smooth;
    const PrDomNode* owner = nullptr;
    if (node == kPrLayoutNodeNone)
        owner = prDomElementAsNode(domDocumentElement(presentation->document));
    else
        owner = cssPresentationBoxNode(presentation, node);
    const PrDomElement* element = owner != nullptr ? domElementFromNode(const_cast<PrDomNode*>(owner)) : nullptr;
    const CssComputedStyle* style = element != nullptr ? cssPresentationStyle(presentation, element) : nullptr;
    return style != nullptr && cssComputedFirstKeyword(style, PrCssProperty_ScrollBehavior) == PrCssKeyword_Smooth;
}

PrLayoutScrollVec cssPresentationScrollTrial(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutScrollVec offset) {
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(presentation->tree, node, &info) || !info.scrollContainer)
        return offset;
    PrLayoutScrollVec to = prLayoutScrollClamp(offset, info.range);
    prLayoutNodeSetScroll(presentation->tree, node, to);
    return to;
}

void cssPresentationStepSmoothScrolls(PrCssPresentation* presentation, PrClockTime time) {
    presentation->scrollTime = time;
    if (!prLayoutScrollerRunning(presentation->scroller))
        return;
    // A smooth scroll that arrives ends with scrollend, though its last step may move nothing, as one whose eased
    // offset already rounds to its target does.
    auto arrived = [](void* context, PrLayoutScrollLink link) {
        queueScrolled(static_cast<PrCssPresentation*>(context), link.node);
    };
    prLayoutScrollerStep(presentation->scroller, time, arrived, presentation);
}

void cssPresentationRunScrollSteps(PrCssPresentation* presentation) {
    for (uint32_t i = 0; i < presentation->anchorMoves.count; ++i) {
        if (presentation->anchorMoves.data[i].delta != PrLayoutScrollVec{})
            queueScrolled(presentation, presentation->anchorMoves.data[i].node);
    }
    presentation->anchorMoves.clear();
    if (presentation->scrolled.count == 0)
        return;
    // Event listeners can scroll again. Those scrolls wait for the next run. A target whose smooth scroll still runs
    // fires scroll alone: its scrollend comes with the run that ends it.
    RawArray<PrDomNode*> targets = presentation->scrolled;
    presentation->scrolled = {};
    auto ending = [&](PrDomNode* target) {
        PrLayoutNode node = kPrLayoutNodeNone;
        if (target != static_cast<PrDomNode*>(target->document)) {
            // A text control's smooth scroll runs on the field that scrolls for it.
            PrDomElement* element = domElementFromNode(target);
            node = element != nullptr ? cssPresentationScrollBox(presentation, element) : kPrLayoutNodeNone;
            if (node == kPrLayoutNodeNone)
                return true;
        }
        return !prLayoutScrollerScrolls(presentation->scroller, PrLayoutScrollLink{.node = node});
    };
    const PrStringView names[] = {"scroll", "scrollend"};
    for (PrStringView name : names) {
        for (uint32_t i = 0; i < targets.count; ++i) {
            PrDomNode* target = targets.data[i];
            if (name == "scrollend" && !ending(target))
                continue;
            PrDomEventInit init = prDomEventInitDefault();
            init.bubbles = target == target->document;
            domEventFire(target, name, domDocumentNow(target->document), init);
        }
    }
    for (uint32_t i = 0; i < targets.count; ++i)
        domNodeUnhold(targets.data[i]);
    targets.reset();
}

void cssPresentationSendAnimationEvents(PrCssPresentation* presentation) {
    // Listeners can start and cancel animations. The events of those animations wait for the next update.
    RawArray<CssAnimateEvent> events = cssAnimateTakeEvents(presentation->document);
    PrClockTime now = domDocumentNow(presentation->document);
    for (uint32_t i = 0; i < events.count; ++i) {
        CssAnimateEvent& e = events.data[i];
        PrDomEvent* event;
        if (e.kind == PrDomEventKind_AnimationPlayback) {
            PrCssAnimationPlaybackEventInit init = prCssAnimationPlaybackEventInitDefault();
            init.event.timeStamp = now;
            init.currentTime = e.currentTime;
            init.timelineTime = e.timelineTime;
            init.currentPercent = e.percent;
            init.timelinePercent = e.percent;
            event = prCssAnimationPlaybackEventCreate(e.type, &init);
        } else {
            PrDomEventInit init = prDomEventInitDefault();
            init.bubbles = true;
            init.timeStamp = now;
            if (e.kind == PrDomEventKind_Transition)
                event = domEventCreate<PrCssTransitionEvent>(e.type, init, PrDomEventKind_Transition);
            else
                event = domEventCreate<PrCssAnimationEvent>(e.type, init, PrDomEventKind_Animation);
            domEventSetAnimation(event, prRawStringView(&e.name), e.elapsedTime, cssPseudoName(e.pseudo));
        }
        event->trusted = true;
        domEventDispatch(e.target, event);
        domEventRelease(event);
        cssAnimateEventReset(&e);
    }
    events.reset();
    // Then the events of the document's other animations.
    RawArray<CssAnimationDriver> drivers;
    drivers.append(cssAnimations(presentation->document).drivers.span());
    for (uint32_t i = 0; i < drivers.count; ++i) {
        if (drivers.data[i].hasEvents(drivers.data[i].context))
            drivers.data[i].sendEvents(drivers.data[i].context);
    }
    drivers.reset();
}

const PrDomNode* PR_NULLABLE cssPresentationPseudoNode(const PrCssPresentation* presentation,
        const PrDomElement* element, CssPseudo pseudo) {
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    if (at == kHashMissing)
        return nullptr;
    for (uint32_t which = 0; which < kCssPresentationPseudos; ++which) {
        const CssPresentationPseudo* node = presentation->entries.data[at].pseudos[which];
        if (node != nullptr && node->pseudo == pseudo)
            return node;
    }
    return nullptr;
}

bool cssPresentationIsCurrent(const PrCssPresentation* presentation) {
    return !presentation->changed && !cssAnimations(presentation->document).awaitsRender &&
        !presentation->paintersStale && !prLayoutTreeTexturesStale(presentation->tree) &&
        cssDocumentRoot(presentation->document)->fontsVersion == presentation->fontsVersion &&
        !cssPresentationAwaitsFontRequests(presentation);
}

bool cssPresentationHasWork(const PrCssPresentation* presentation) {
    const CssAnimations& animations = cssAnimations(presentation->document);
    bool driven = false;
    for (uint32_t i = 0; i < animations.drivers.count && !driven; ++i)
        driven = animations.drivers.data[i].hasEvents(animations.drivers.data[i].context);
    // A smooth scroll moves, and fires scroll events, at each rendering update until it ends.
    return !cssPresentationIsCurrent(presentation) || presentation->scrolled.count != 0 ||
        presentation->anchorMoves.count != 0 || prLayoutScrollerRunning(presentation->scroller) ||
        animations.events.count != 0 || driven ||
        viewportWheelEvents(presentation) != prLayoutTreeViewportWheelEvents(presentation->tree);
}

bool cssPresentationAwaitsFontRequests(const PrCssPresentation* presentation) {
    const CssRoot* style = cssDocumentRoot(presentation->document);
    bool stale =
        presentation->changed || presentation->layoutStale || style->fontsVersion != presentation->fontsVersion;
    if (!stale)
        return false;
    // The count describes the faces as the last sync listed them. A face added or deleted, or a sheet or rule changed
    // since then, leaves the count stale, and a stale count may hide a face that layout will request. A face's status
    // leaves Unloaded and never returns to it, so a status change leaves the count no lower than the true value.
    bool counted = style->fontSetVersion == presentation->unloadedFacesVersion && !presentation->rulesStale &&
        !presentation->restyleAll;
    return !counted || presentation->unloadedFaces != 0;
}

bool cssPresentationLoadsTreeFaces(const PrCssPresentation* presentation) {
    for (const CssPresentationFontFace& known : presentation->fontFaces) {
        if (known.tree != nullptr && known.face->status == PrCssFontFaceStatus_Loading)
            return true;
    }
    return false;
}

void cssPresentationUpdateStyle(PrCssPresentation* presentation) {
    restyle(presentation, presentation->extent);
    // The sync may have settled what the set waited for, and no layout follows to report it.
    cssFontsReadinessChanged(presentation->document);
}

void cssPresentationComputedBlock(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo,
        CssDeclarationBlock* out, uint64_t* version) {
    cssPresentationFlush(presentation);
    if (*version == presentation->version)
        return;
    *version = presentation->version;
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    PrTextBuffer text{};
    if (at != kHashMissing && presentation->entries.data[at].style != nullptr) {
        const CssComputedStyle* style = targetStyle(presentation, at, pseudo);
        PrLayoutNode node = pseudo == CssPseudo_None ? presentation->entries.data[at].layoutNode : kPrLayoutNodeNone;
        const ComputedOrder& order = computedOrder();
        for (uint32_t i = 0; i < order.count; ++i) {
            prTextBufferAppend(&text, cssPropertyName(order.properties[i]));
            prTextBufferAppend(&text, ": ");
            serializeResolved(&text, presentation, style, order.properties[i], node,
                pseudo == CssPseudo_None ? element : nullptr);
            prTextBufferAppend(&text, "; ");
        }
        cssCustomEach(style->custom, [&](const CssCustomRow& row) {
            prTextBufferAppend(&text, row.name);
            prTextBufferAppend(&text, ": ");
            prTextBufferAppend(&text, row.value);
            prTextBufferAppend(&text, "; ");
        });
        cssComputedStyleRelease(style);
    }
    // The text is the engine's own serialization of the values, which may name its private keywords.
    cssDeclarationBlockParse(out, prTextBufferView(&text), nullptr, CssOrigin_UserAgent);
    prTextBufferReset(&text);
}

bool cssPresentationComputedValue(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo,
        PrCssProperty property, PrTextBuffer* out) {
    // A flow-relative property resolves as its physical counterpart, using the element's own writing mode and
    // direction.
    if (cssIsFlowRelative(property)) {
        styleCurrent(presentation, element, presentation->extent);
        uint32_t at = cssPresentationNodeEntry(presentation, element);
        if (at == kHashMissing || presentation->entries.data[at].style == nullptr)
            return true;
        const CssComputedStyle* style = targetStyle(presentation, at, pseudo);
        PrCssKeyword writingMode = cssValueKeyword(cssComputedValue(style, PrCssProperty_WritingMode).values);
        PrCssKeyword direction = cssValueKeyword(cssComputedValue(style, PrCssProperty_Direction).values);
        cssComputedStyleRelease(style);
        property = cssPhysicalProperty(property, writingMode, direction);
    }
    // Only a used size or origin reads the layout. Every other resolved value is the computed value, which a restyle
    // provides, unless the size of a query container decides it.
    if (resolvesFromLayout(property))
        cssPresentationFlush(presentation);
    else
        styleCurrent(presentation, element, presentation->extent);
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    if (at == kHashMissing || presentation->entries.data[at].style == nullptr ||
            cssStyleSlot(property).group == CssStyleGroup_Count)
        return true;
    const CssComputedStyle* style = targetStyle(presentation, at, pseudo);
    serializeResolved(out, presentation, style, property,
        pseudo == CssPseudo_None ? presentation->entries.data[at].layoutNode : kPrLayoutNodeNone,
        pseudo == CssPseudo_None ? element : nullptr);
    cssComputedStyleRelease(style);
    return true;
}

bool cssPresentationUnitPx(PrCssPresentation* presentation, const PrDomElement* element, PrCssUnit unit, double* out) {
    const CssComputedStyle* style = cssPresentationStyle(presentation, element);
    if (style == nullptr)
        return false;
    CssFontMetrics metrics{.measure = &presentation->fontMeasure};
    CssStyleContext context{
        .font = cssStyleFontBases(style),
        .root = presentation->rootFont,
        .viewport = viewportOf(presentation),
        .metrics = &metrics,
    };
    // Measure font metrics in the element's own font.
    context.font.style = style;
    return cssAbsoluteLength(1, unit, context, out);
}

bool cssPresentationStyledValue(PrCssPresentation* presentation, const PrDomElement* element, PrCssProperty property,
        PrTextBuffer* out) {
    const CssComputedStyle* style = cssPresentationStyle(presentation, element);
    if (style == nullptr || cssStyleSlot(property).group == CssStyleGroup_Count)
        return false;
    serializeResolved(out, presentation, style, property, kPrLayoutNodeNone, nullptr);
    return true;
}

bool cssPresentationComputedCustomValue(PrCssPresentation* presentation, const PrDomElement* element, CssPseudo pseudo,
        PrStringView name, PrTextBuffer* out) {
    // A custom property reads no layout, unless the size of a query container decides it, but its value may read the
    // viewport and the media environment.
    styleCurrent(presentation, element, currentExtent(presentation));
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    if (at == kHashMissing || presentation->entries.data[at].style == nullptr)
        return true;
    const CssComputedStyle* style = targetStyle(presentation, at, pseudo);
    PrStringView value{};
    if (cssCustomValue(style->custom, name, &value)) {
        // A registered URL that its sheet left relative is made absolute against the document's base URL, as for a
        // longhand (serializeAbsoluteUrls). A computed value computes to itself, so only its URLs change.
        const CssRegistration* registration = cssRegistryFind(&presentation->rules.registry, name, cssCustomHash(name));
        if (registration != nullptr && cssRegistrationHasUrl(registration) && prStringContains(value, "url("))
            writeAbsoluteRegistered(out, presentation, registration, value);
        else
            prTextBufferAppend(out, value);
    }
    cssComputedStyleRelease(style);
    return true;
}

void cssPresentationStatsAdd(PrCssPresentationStats* sum, const PrCssPresentationStats* add) {
    sum->elementsVisited += add->elementsVisited;
    sum->elementsStyled += add->elementsStyled;
    sum->elementsStyledAhead += add->elementsStyledAhead;
    sum->elementsStyledUnchanged += add->elementsStyledUnchanged;
    sum->elementsStyledCached += add->elementsStyledCached;
    sum->elementsAnimated += add->elementsAnimated;
    sum->boxesCreated += add->boxesCreated;
    sum->boxesErased += add->boxesErased;
    sum->counterSteps += add->counterSteps;
    sum->svgNodesBuilt += add->svgNodesBuilt;
    sum->svgsVisited += add->svgsVisited;
}

PrCssPresentationStats cssPresentationTakeFrameStats(PrCssPresentation* presentation) {
    PrCssPresentationStats taken = presentation->sinceTaken;
    presentation->sinceTaken = PrCssPresentationStats{};
    return taken;
}

bool cssPresentationUsesDarkScheme(const PrCssPresentation* presentation, const PrDomElement* element) {
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    const CssComputedStyle* style = at != kHashMissing ? presentation->entries.data[at].style : nullptr;
    return cssUsesDarkScheme(style, colorEnvironmentOf(presentation, presentation->headroom, nullptr));
}

} // namespace pr_impl

using namespace pr_impl;

PrCssPresentation* prCssPresentationCreate(const PrCssPresentationDesc* desc) {
    PrCssPresentation* r = allocZeroed<PrCssPresentation>();
    r->version = newVersion();
    r->embedding = desc->embedding;
    r->document = desc->document;
    domDocumentRetain(r->document);
    r->fonts = prFontSetCreate(prTextFontSet(desc->font));
    PrLayoutTreeDesc treeDesc{
        .font = desc->font,
        .shaper = desc->shaper,
        .targetPixelRatio = 1,
        .styler = PrLayoutStyler{.context = r, .styleContents = styleContents},
    };
    r->containers = CssContainerSource{nextAncestor, r};
    r->tree = prLayoutTreeCreate(&treeDesc);
    PrLayoutScrollerHost host{.context = r, .describe = describeLink, .move = moveLink};
    r->scroller = prLayoutScrollerCreate(&host);
    prLayoutTreeSetTextures(r->tree, desc->textures);
    r->textures = desc->textures;
    r->shaper = desc->shaper;
    for (uint32_t i = 0; i < desc->userAgentSheetCount; ++i) {
        const PrCssUserAgentSheet& sheet = desc->userAgentSheets[i];
        r->userAgent.push(CssParsedUserAgentSheet{
            .data = userAgentSheet(sheet.source),
            .conditions = sheet.conditions,
            .appearance = appearanceOf(sheet.appearance),
        });
    }
    r->extent = kDefaultExtent;
    r->schemesStale = true;
    r->rootFont = kCssInitialFontBases;
    r->fontMeasure = CssFontMeasure{measureFont, r};
    prMutexInit(&r->measuring);
    cssStyleTableInit(&r->styles);
    r->agent = desc->agent;
    r->changed = true;
    r->restyleAll = true;
    r->compositing = true;
    cssPresentationAttach(r, r->document);
    return r;
}

void prCssPresentationDestroy(PrCssPresentation* PR_NULLABLE presentation) {
    PrCssPresentation* r = presentation;
    if (r == nullptr)
        return;
    releaseDroppedQueue(r);
    r->boxQueueDropped.reset();
    cssPageMarginsReset(r->pageMargins);
    r->erasing.reset();
    r->invalidations.reset();
    r->invalidationIndex.reset();
    r->features.reset();
    r->directionQueue.reset();
    for (uint32_t i = 0; i < r->scrolled.count; ++i)
        domNodeUnhold(r->scrolled.data[i]);
    r->scrolled.reset();
    r->selected.reset();
    r->anchorMoves.reset();
    for (CssPresentationDeferredAnimation& deferred : r->deferredAnimations) {
        domNodeRelease(const_cast<PrDomElement*>(deferred.element));
        cssComputedStyleRelease(deferred.oldBase);
        cssComputedStyleRelease(deferred.old);
        cssComputedStyleRelease(deferred.base);
        cssComputedStyleRelease(deferred.parent);
    }
    r->deferredAnimations.reset();
    for (PrDomElement* element : r->deferredContents)
        domNodeRelease(element);
    r->deferredContents.reset();
    for (uint32_t i = 0; i < r->entries.count; ++i) {
        cssComputedStyleRelease(r->entries.data[i].style);
        cssComputedStyleRelease(r->entries.data[i].base);
        r->entries.data[i].matched.reset();
        r->entries.data[i].queryReads.reset();
        cssCascadeMemoReset(&r->entries.data[i].memo);
        for (CssPresentationPseudo* pseudo : r->entries.data[i].pseudos)
            freePseudo(pseudo);
    }
    for (uint32_t i = 0; i < r->retired.count; ++i)
        freePseudo(r->retired.data[i]);
    r->retired.reset();
    r->counterScratch.steps.reset();
    r->counterScratch.counters.reset();
    r->counterScratch.boundaries.reset();
    r->counterScratch.texts.text.reset();
    r->counterScratch.texts.ends.reset();
    prTextBufferReset(&r->counterScratch.text);
    r->counterScratch.names.reset();
    r->counterScratch.points.reset();
    cssCounterResumeReset(r->counterResume);
    r->counterChanges.reset();
    cssPresentationClearSvgNotes(r);
    r->svgNotes.reset();
    r->entries.reset();
    r->free.reset();
    r->entrySerials.reset();
    cssPresentationDetach(r, r->document);
    // The text fonts read the document's set. The tree, whose font groups refer to the text fonts, is destroyed first.
    // Its compositing groups refer to the references' sources too.
    prLayoutTreeDestroy(r->tree);
    prLayoutScrollerDestroy(r->scroller);
    // The tree no longer draws the content of svg elements.
    for (uint32_t i = 0; i < r->svgs.count; ++i)
        freeSvg(r->svgs.data[i]);
    r->svgs.reset();
    for (uint32_t i = 0; i < r->retiredSvgs.count; ++i)
        freeSvg(r->retiredSvgs.data[i]);
    r->retiredSvgs.reset();
    r->referencing.reset();
    r->remembering.reset();
    for (PrDomElement* element : r->dropRemembered)
        domNodeRelease(element);
    r->dropRemembered.reset();
    while (r->firsts.count != 0)
        dropFirsts(r, r->firsts.count - 1, false);
    r->firsts.reset();
    r->firstsIndex.reset();
    for (uint32_t i = 0; i < r->featureSets.count; ++i) {
        cssStyleValuesRelease(r->featureSets.data[i].group);
        prTextFeatureSetRelease(r->featureSets.data[i].set);
    }
    r->featureSets.reset();
    r->featureSetIndex.reset();
    textFontsReset(r->textFonts);
    textFontsReset(r->measured);
    prMutexReset(&r->measuring);
    prFontSetDestroy(r->fonts);
    for (uint32_t i = 0; i < r->fontFaces.count; ++i)
        cssFontFaceRelease(r->fontFaces.data[i].face);
    r->fontFaces.reset();
    r->fontFaceKeys.reset();
    r->fontFaceSources.reset();
    cssRuleSetReset(&r->rules);
    cssRuleSetReset(&r->userAgentRules);
    for (uint32_t i = 0; i < r->threads.count; ++i) {
        cssCascadeScratchReset(&r->threads.data[i].scratch);
        cssStyleBuilderReset(&r->threads.data[i].builder);
    }
    r->threads.reset();
    r->prefetched.reset();
    r->tasks.reset();
    cssStyleTableReset(&r->styles);
    r->userAgent.reset();
    r->calc.reset();
    r->gridTracks.reset();
    r->gridNames.reset();
    r->gridRepeatNames.reset();
    r->gridAreas.reset();
    r->maskLayers.reset();
    r->maskSpans.reset();
    r->shapePoints.reset();
    r->filters.reset();
    r->shadows.reset();
    for (uint32_t i = 0; i < r->imageFetches.count; ++i)
        r->imageFetches.data[i]->presentation = nullptr;
    r->imageFetches.reset();
    for (uint32_t i = 0; i < r->images.count; ++i) {
        prRawStringReset(&r->images.data[i].url);
        r->images.data[i].waiting.reset();
        prTextureSourceRelease(r->images.data[i].image);
        domImageVariantsRelease(r->images.data[i].variants);
    }
    r->images.reset();
    r->imageIndex.reset();
    r->backgroundLayers.reset();
    r->backgroundStops.reset();
    r->backgroundSpans.reset();
    r->imageFilters.reset();
    r->crossFadeItems.reset();
    r->crossFadeSpans.reset();
    r->imageSources.reset();
    domDocumentRelease(r->document);
    prMemoryFree(r);
}

bool prCssPresentationUpdate(PrCssPresentation* presentation, PrLayoutVec extent) {
    cssPresentationUpdateBoxes(presentation, extent);
    return cssPresentationUpdateLayout(presentation, extent);
}

void prCssPresentationSetTime(PrCssPresentation* presentation, double milliseconds) {
    cssAnimateUpdate(presentation, milliseconds);
}

void prCssPresentationSettle(PrCssPresentation* presentation) {
    presentation->settling = true;
    cssPresentationFlush(presentation);
    if (cssAnimateSettle(presentation))
        cssPresentationFlush(presentation);
    // The compositor moves no container whose offset drives what only the document computes.
    RawArray<PrLayoutNode> dependent;
    cssAnimateDependentScrolls(presentation, compositedNode, &dependent);
    prLayoutTreeSetDependentScrolls(presentation->tree, dependent.data, dependent.count);
    dependent.reset();
    presentation->settling = false;
}

uint32_t prCssPresentationTracks(PrCssPresentation* presentation, PrLayoutTrack* PR_NULLABLE out, uint32_t capacity) {
    auto baseOf = [](const PrCssPresentation* d, const PrDomNode* target) -> const CssComputedStyle* {
        return cssPresentationBaseStyle(d, target);
    };
    const RawArray<PrLayoutTrack>& tracks = cssAnimateTracks(presentation, compositedNode, baseOf);
    for (uint32_t i = 0; i < tracks.count && i < capacity; ++i)
        out[i] = tracks.data[i];
    return tracks.count;
}

bool prCssPresentationIsAnimating(const PrCssPresentation* presentation) {
    return cssAnimateIsAnimating(presentation->document) || prLayoutScrollerRunning(presentation->scroller);
}

PrCssPresentationStats prCssPresentationStats(const PrCssPresentation* presentation) {
    return presentation->stats;
}

bool prCssPresentationVerify(PrCssPresentation* presentation, PrRawString* PR_NULLABLE report) {
    PrCssPresentation* r = presentation;
    Difference found{nullptr, {}};
    PrDomElement* root = domDocumentElement(r->document);
    PrLayoutNode cursor = kPrLayoutNodeNone;
    // The fresh cascades read container sizes as the incremental ones did, which records nothing of their own.
    uint32_t reads = r->threads.count != 0 ? readsMark(r) : 0;
    bool same =
        root == nullptr || verifyElement(r, root, nullptr, true, cssStyleFontBases(rootStyleOf(r, root)), &found, cursor);
    if (same)
        same = verifyCounters(r, &found);
    if (same)
        same = verifyFirsts(r, &found);
    if (same)
        same = verifySvgs(r, &found);
    // What the matchers learned applies to the tree as it is now, not as the next update will find it.
    if (r->threads.count != 0) {
        cssCascadeScratchForget(&r->threads.data[0].scratch);
        discardReads(r, reads);
    }
    if (same) {
        PrLayoutTreeDifference difference{};
        same = prLayoutTreeVerify(r->tree, &difference);
        if (!same) {
            found.node = difference.node != kPrLayoutNodeNone ? prCssPresentationNode(r, difference.node) : nullptr;
            prTextBufferAppend(&found.what, prRawStringView(&difference.what));
            prRawStringReset(&difference.what);
        }
    }
    if (!same && report != nullptr) {
        PrTextBuffer text{};
        if (found.node != nullptr) {
            describeNode(&text, found.node);
            prTextBufferAppend(&text, ": ");
        }
        prTextBufferAppend(&text, prTextBufferView(&found.what));
        prRawStringReset(report);
        *report = prTextBufferTake(&text);
    }
    prTextBufferReset(&found.what);
    return same;
}

PrLayoutTree* prCssPresentationTree(PrCssPresentation* presentation) {
    return presentation->tree;
}

PrDomNode* PR_NULLABLE prCssPresentationNode(const PrCssPresentation* presentation, PrLayoutNode node) {
    return seen(presented(presentation, node));
}

PrLayoutNode prCssPresentationLayoutNode(const PrCssPresentation* presentation, const PrDomNode* node) {
    return layoutNodeOf(presentation, node);
}

PrLayoutNode prCssPresentationFieldText(const PrCssPresentation* presentation, const PrDomElement* element) {
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    if (at == kHashMissing)
        return kPrLayoutNodeNone;
    const CssPresentationPseudo* pseudo = presentation->entries.data[at].pseudos[kFieldContentPseudo];
    uint32_t own = pseudo != nullptr ? cssPresentationNodeEntry(presentation, pseudo) : kHashMissing;
    if (own == kHashMissing || !presentation->entries.data[own].boxed)
        return kPrLayoutNodeNone;
    return prLayoutNodeFirstChild(presentation->tree, presentation->entries.data[own].layoutNode);
}

bool prCssPresentationFieldMasked(const PrCssPresentation* presentation, const PrDomElement* element) {
    return isMasked(presentation, element);
}

void prCssPresentationSelectionColors(PrCssPresentation* presentation, const PrDomElement* element, PrColor16* color,
        PrColor16* background) {
    *color = PrColor16{};
    *background = PrColor16{};
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    const CssComputedStyle* own = at != kHashMissing ? presentation->entries.data[at].style : nullptr;
    if (own == nullptr)
        return;
    CssColorEnvironment environment = colorEnvironmentOf(presentation, 0, nullptr);
    // The highlight's currentcolor, which its color inherits from the root's highlight, is the element's color.
    CssColorContext colors = cssStyleColorContext(own, environment);
    const CssComputedStyle* style = highlightStyle(presentation, element, CssPseudo_Selection);
    PrColor fill{};
    if (style == nullptr || !style->highlightColors) {
        // The paired default highlight colors (css-pseudo-4/#highlight-ua-styles), in the element's color scheme.
        CssValueNode text = cssKeywordValue(PrCssKeyword_Highlighttext);
        CssValueNode highlight = cssKeywordValue(PrCssKeyword_Highlight);
        cssResolveColor(CssValueRun{&text, 1, nullptr}, 0, colors, &colors.current);
        cssResolveColor(CssValueRun{&highlight, 1, nullptr}, 0, colors, &fill);
    } else {
        cssResolveColor(cssComputedValue(style, PrCssProperty_Color), 0, colors, &colors.current);
        colors.style = style;
        cssResolveColor(cssComputedValue(style, PrCssProperty_BackgroundColor), 0, colors, &fill);
    }
    *color = prColor16FromColor(colors.current);
    *background = prColor16FromColor(fill);
    if (style != nullptr)
        cssComputedStyleRelease(style);
}

PrColor16 prCssPresentationCaretColor(PrCssPresentation* presentation, const PrDomElement* element) {
    uint32_t at = cssPresentationNodeEntry(presentation, element);
    const CssComputedStyle* style = at != kHashMissing ? presentation->entries.data[at].style : nullptr;
    if (style == nullptr)
        return prColor16FromColor(PrColor{0, 0, 0, 1});
    CssColorEnvironment environment = colorEnvironmentOf(presentation, 0, nullptr);
    PrColor color = cssStyleColor(style, environment);
    if (cssComputedFirstKeyword(style, PrCssProperty_CaretColor) != PrCssKeyword_Auto)
        cssResolveColor(cssComputedValue(style, PrCssProperty_CaretColor), 0, cssStyleColorContext(style, environment), &color);
    return prColor16FromColor(color);
}

void prCssPresentationSetScroll(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutScrollVec offset) {
    prLayoutScrollerCancel(presentation->scroller, PrLayoutScrollLink{.node = node});
    scrollTree(presentation, node, offset);
}

void prCssPresentationScrollTarget(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutScrollVec* out) {
    if (prLayoutScrollerScrolls(presentation->scroller, PrLayoutScrollLink{.node = node})) {
        prLayoutScrollerTarget(presentation->scroller, PrLayoutScrollLink{.node = node}, out);
        return;
    }
    PrLayoutScrollInfo info{};
    *out = prLayoutNodeScrollInfo(presentation->tree, node, &info) ? info.offset : PrLayoutScrollVec{};
}

void prCssPresentationReveal(PrCssPresentation* presentation, PrLayoutNode node, PrLayoutRect rect) {
    PrLayoutScrollVec offset{};
    while ((node = prLayoutNodeRevealStep(presentation->tree, node, &rect, &offset)) != kPrLayoutNodeNone)
        scrollTree(presentation, node, offset);
}

PrDomNode* PR_NULLABLE prCssPresentationHitTest(PrCssPresentation* presentation, PrLayoutVec point) {
    RawArray<PrDomNode*> hits;
    cssPresentationHits(presentation, point, 1, &hits);
    PrDomNode* first = hits.count != 0 ? hits.data[0] : nullptr;
    hits.reset();
    return first;
}

PrCssStyleProperties* prCssElementComputedStyle(PrDomElement* element, PrStringView pseudoElement) {
    return static_cast<PrCssStyleProperties*>(cssElementComputedStyle(element, pseudoElement));
}
