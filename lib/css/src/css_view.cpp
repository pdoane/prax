// CSSOM View: the geometry and scrolling of elements and the viewport, as laid out by the presentation of their
// document.
//
// cssom-view-1 - https://drafts.csswg.org/cssom-view-1/

#include "pr/css_view.h"
#include "css/src/css_view.h"

#include "pr/css_presentation.h"
#include "pr/float.h"
#include "pr/layout_query.h"
#include "pr/layout_style.h"
#include "pr/layout_tree.h"
#include "pr/raw_array.h"
#include "pr/utf8.h"

#include "css/src/css_animation.h"
#include "css/src/css_boxes.h"
#include "css/src/css_presentation.h"
#include "css/src/css_presentation_hooks.h"
#include "css/src/css_root.h"
#include "css/src/css_selection.h"
#include "css/src/css_style.h"
#include "css/src/css_value.h"
#include "dom/src/dom_control.h"
#include "dom/src/dom_flat.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_range.h"
#include "dom/src/dom_selection.h"

namespace pr_impl {

namespace {

// Returns the record of the outermost svg element whose content holds `element`, if the element's box has content.
const CssPresentationSvg* PR_NULLABLE svgAround(const PrCssPresentation* presentation, const PrDomElement* element) {
    for (const PrDomNode* at = element; at != nullptr; at = domFlatParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        if (ancestor == nullptr || !domIsOuterSvg(ancestor))
            continue;
        const CssPresentationSvg* svg = cssPresentationSvgOf(presentation, ancestor);
        return svg != nullptr && svg->functions != nullptr ? svg : nullptr;
    }
    return nullptr;
}

// Returns the presentation of the node's document, brought up to date, if the node is connected in the document.
PrCssPresentation* PR_NULLABLE presentationFor(const PrDomNode* node) {
    PrCssPresentation* presentation = domIsConnected(node) ? cssPresentationOf(node->document) : nullptr;
    if (presentation != nullptr)
        cssPresentationFlush(presentation);
    return presentation;
}

// Convert layout units to pixels, which DOM geometry uses, and pixels to layout units.
double px(PrLayoutUnit unit) {
    return prLayoutUnitToPxDouble(unit);
}
PrLayoutUnit units(double value) {
    return prLayoutUnitFromPxDouble(value);
}

PrDomRect domRect(PrLayoutRect rect) {
    return PrDomRect{px(rect.left), px(rect.top), px(rect.right - rect.left), px(rect.bottom - rect.top)};
}

// Returns a measure rounded to the nearest integer, as a long attribute gives it.
int32_t integer(double value) {
    return prF64IsFinite(value) ? int32_t(prF64Floor(value + 0.5)) : 0;
}

double finiteOr0(double value) {
    return prF64IsFinite(value) ? value : 0;
}

// Returns true if a computed overflow value does not scroll. Such a value is visible, or clip, which clips without
// scrolling (css-overflow-3/#valdef-overflow-visible).
bool doesNotScroll(PrCssKeyword overflow) {
    return overflow == PrCssKeyword_Visible || overflow == PrCssKeyword_Clip;
}

// cssom-view-1/#potentially-scrollable, for the body element.
bool isPotentiallyScrollable(PrCssPresentation* presentation, PrDomElement* body) {
    PrDomElement* parent = domElementFromNode(body->parent);
    const CssComputedStyle* own = cssPresentationStyle(presentation, body);
    const CssComputedStyle* around = parent != nullptr ? cssPresentationStyle(presentation, parent) : nullptr;
    if (cssPresentationBox(presentation, body) == kPrLayoutNodeNone || own == nullptr || around == nullptr)
        return false;
    auto scrolls = [](const CssComputedStyle* style) {
        return !doesNotScroll(cssComputedFirstKeyword(style, PrCssProperty_OverflowX)) ||
            !doesNotScroll(cssComputedFirstKeyword(style, PrCssProperty_OverflowY));
    };
    return scrolls(around) && scrolls(own);
}

// The source of an element's scrolling.
enum {
    Scrolling_Own,                  // the element's own scrolling, if it is a scroll container
    Scrolling_Viewport,             // the viewport, if the element is the document's scrolling element
    Scrolling_None,                 // no scrolling, as for the root element of a document in quirks mode
};
typedef uint8_t Scrolling;

Scrolling scrollingOf(PrCssPresentation* presentation, PrDomElement* element) {
    PrDomDocument* document = element->document;
    bool quirks = document->quirks == DomQuirks_Yes;
    if (element == domDocumentElement(document))
        return quirks ? Scrolling_None : Scrolling_Viewport;
    if (quirks && element == domDocumentBody(document) && !isPotentiallyScrollable(presentation, element))
        return Scrolling_Viewport;
    return Scrolling_Own;
}

// Returns true if the element's dimensions are those of the viewport (cssom-view-1/#dom-element-clientwidth).
bool measuresViewport(const PrDomElement* element) {
    PrDomDocument* document = element->document;
    bool quirks = document->quirks == DomQuirks_Yes;
    return (element == domDocumentElement(document) && !quirks) || (element == domDocumentBody(document) && quirks);
}

// Writes the scrolling of the box that scrolls for the element (cssPresentationScrollBox). Returns false if it has no
// such box.
bool scrollerInfoOf(PrCssPresentation* presentation, const PrDomElement* element, PrLayoutScrollInfo* out) {
    PrLayoutNode box = cssPresentationScrollBox(presentation, element);
    return box != kPrLayoutNodeNone && prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), box, out);
}

// Writes the scrolling of the element's block box. Returns false if the element generates no block box.
bool scrollInfoOf(PrCssPresentation* presentation, PrDomElement* element, PrLayoutScrollInfo* out) {
    PrLayoutNode box = cssPresentationBox(presentation, element);
    return box != kPrLayoutNodeNone && prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), box, out);
}

// Scrolls the source of the element's scrolling to the offsets of `options` that are given. The offsets are relative to
// the current offset if `by` is set, and absolute otherwise.
void scrollElement(PrDomElement* element, const PrCssScrollToOptions* options, bool by) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return;
    Scrolling scrolling = scrollingOf(presentation, element);
    if (scrolling == Scrolling_None)
        return;
    PrLayoutNode node;
    if (scrolling == Scrolling_Viewport)
        node = PrLayoutNode(kPrLayoutNodeNone);
    else
        node = cssPresentationScrollBox(presentation, element);
    if (scrolling == Scrolling_Own && node == kPrLayoutNodeNone)
        return;
    PrLayoutScrollInfo info{};
    if (!prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), node, &info) || !info.scrollContainer)
        return;
    PrLayoutVec to = info.offset;
    if (options->hasLeft)
        to.x = by ? to.x + units(finiteOr0(options->left)) : units(finiteOr0(options->left));
    if (options->hasTop)
        to.y = by ? to.y + units(finiteOr0(options->top)) : units(finiteOr0(options->top));
    cssPresentationScrollTo(presentation, node, to,
        cssPresentationScrollsSmoothly(presentation, node, options->behavior));
}

// Writes the border box of the first box of the element, as laid out and with sticky boxes at their offsets. Returns
// false if the element has no box.
bool firstBox(PrCssPresentation* presentation, const PrDomElement* element, PrLayoutRect* out) {
    PrLayoutNode box = cssPresentationBox(presentation, element);
    return box != kPrLayoutNodeNone &&
        prLayoutNodeBoxes(cssPresentationOwnTree(presentation), box, PrLayoutCoordinates_Positioned, out, 1) != 0;
}

// What decides whether a box belongs to the text of an element.
struct RenderedRoot {
    const PrCssPresentation* presentation;
    const PrDomNode* root;      // the root of the tree of the element
};

// The steps read the children of nodes, so the content of a shadow tree in the flat tree is not part of the text.
bool inOtherTree(void* PR_NULLABLE context, PrLayoutNode box) {
    const RenderedRoot* at = static_cast<const RenderedRoot*>(context);
    const PrDomNode* node = cssPresentationBoxNode(at->presentation, box);
    return node != nullptr && domNodeRoot(node) != at->root;
}

// Returns how far a scroll moves a scrollport from `portStart` to `portEnd` to bring a box from `start` to `end` to the
// place along one axis that `position` aligns it at (cssom-view-1/#determine-the-scroll-into-view-position).
double alignedScroll(PrCssScrollLogicalPosition position, double start, double end, double portStart, double portEnd) {
    double size = end - start;
    double portSize = portEnd - portStart;
    switch (position) {
        case PrCssScrollLogicalPosition_Start: return start - portStart;
        case PrCssScrollLogicalPosition_End: return end - portEnd;
        case PrCssScrollLogicalPosition_Center: return (start + end) / 2 - (portStart + portEnd) / 2;
        default:
            // Nearest: no scroll if the box is inside the scrollport or covers it, and otherwise align the edge that
            // moves least.
            if ((start >= portStart && end <= portEnd) || (start <= portStart && end >= portEnd))
                return 0.0;
            if ((start < portStart && size <= portSize) || (end > portEnd && size > portSize))
                return start - portStart;
            return end - portEnd;
    }
}

// Scrolls each scroll container that moves the box of `subject` as it scrolls, innermost first along its containing
// blocks, and then the viewport unless the box is fixed to it, so that the rect that `target` returns, in the viewport
// of the subject's document, is where `options` align it in the scrollport inset by the scroll container's scroll
// padding (css-scroll-snap-1/#scroll-padding). Only the first scrolling box scrolls if `options` says the nearest.
// Returns true if the scroll reached a scrolling box after which no other scrolls: the viewport, or the nearest. A
// scroll that scrolling into view tried, to start smoothly once every scroll is worked out: its scroll container in its
// presentation, where it was, and where the trial left it.
struct PlannedScroll {
    PrCssPresentation* presentation;
    PrLayoutNode node;
    PrLayoutVec from;
    PrLayoutVec to;
};

template <typename Target>
bool scrollAround(PrCssPresentation* presentation, PrDomElement* subject, Target target,
        const PrCssScrollIntoViewOptions* options, RawArray<PlannedScroll>& planned) {
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    PrLayoutNode box = cssPresentationBox(presentation, subject);
    for (PrLayoutNode node = prLayoutNodeScrollContainer(tree, box);; node = prLayoutNodeScrollContainer(tree, node)) {
        bool viewport = node == kPrLayoutNodeNone;
        if (viewport && prLayoutNodeFixedToViewport(tree, box))
            return false;
        PrLayoutScrollInfo info{};
        if (!prLayoutNodeScrollInfo(tree, node, &info) || !info.scrollContainer)
            return false;
        PrDomRect rect = target();
        // The scrollport lies past the room that a scrollbar takes at the left or the top.
        PrLayoutRect port{
            info.portOffset.x, info.portOffset.y, info.portOffset.x + info.portExtent.x,
            info.portOffset.y + info.portExtent.y,
        };
        if (!viewport) {
            PrLayoutRect border = prLayoutNodeBounds(tree, node, PrLayoutCoordinates_Viewport);
            port = PrLayoutRect{
                border.left + info.portOffset.x, border.top + info.portOffset.y,
                border.left + info.portOffset.x + info.portExtent.x, border.top + info.portOffset.y + info.portExtent.y,
            };
        }
        PrLayoutUnit padding[PrRectSide_Count] = {};
        prLayoutNodeScrollPadding(tree, node, padding);
        port.left += padding[PrRectSide_Left];
        port.top += padding[PrRectSide_Top];
        port.right -= padding[PrRectSide_Right];
        port.bottom -= padding[PrRectSide_Bottom];
        // The positions are along the scrolling box's own axes (cssom-view-1/#element-scrolling-members): its block
        // axis runs across in a vertical writing mode, and an axis whose start is at the right or the bottom runs
        // backward.
        PrLayoutFontStyle font = prLayoutFontStyleRecord(tree,
            prLayoutStyleRecord(tree, prLayoutNodeStyle(tree, viewport ? prLayoutTreeRoot(tree) : node))
                .groups[PrLayoutGroup_Font]);
        bool vertical = font.writingMode != PrLayoutWritingMode_HorizontalTb;
        bool rtl = font.direction == PrTextDirection_Rtl;
        bool backwardX = rtl;
        if (vertical)
            backwardX = font.writingMode == PrLayoutWritingMode_VerticalRl ||
                font.writingMode == PrLayoutWritingMode_SidewaysRl;
        bool backwardY = vertical && rtl;
        auto along = [](PrCssScrollLogicalPosition position, bool backward, double start, double end, double portStart,
                double portEnd) {
            if (!backward)
                return alignedScroll(position, start, end, portStart, portEnd);
            return -alignedScroll(position, -end, -start, -portEnd, -portStart);
        };
        PrCssScrollLogicalPosition xPosition = vertical ? options->block : options->inlinePosition;
        PrCssScrollLogicalPosition yPosition = vertical ? options->inlinePosition : options->block;
        double dx = along(xPosition, backwardX, rect.x, rect.x + rect.width, px(port.left), px(port.right));
        double dy = along(yPosition, backwardY, rect.y, rect.y + rect.height, px(port.top), px(port.bottom));
        PrLayoutVec to = info.offset + PrLayoutVec{units(dx), units(dy)};
        // A smooth scroll is tried at once, so that the scrolls around it are worked out from where it ends, and starts
        // once they are.
        if (cssPresentationScrollsSmoothly(presentation, node, options->behavior))
            planned.push(PlannedScroll{presentation, node, info.offset, cssPresentationScrollTrial(presentation, node, to)});
        else
            cssPresentationScrollTo(presentation, node, to, false);
        tree = cssPresentationOwnTree(presentation);
        if (viewport || options->nearest)
            return true;
    }
}

// Appends the element's client rectangles (cssom-view-1/#dom-element-getclientrects) to `out`.
void appendClientRects(PrCssPresentation* presentation, const PrDomElement* element, RawArray<PrDomRect>& out) {
    PrLayoutNode box = cssPresentationBox(presentation, element);
    // An element of SVG content has no box. Its one rectangle is its bounding box
    // (cssom-view-1/#dom-element-getclientrects).
    const CssPresentationSvg* around = box == kPrLayoutNodeNone ? svgAround(presentation, element) : nullptr;
    if (around != nullptr) {
        PrDomRect rect{};
        if (around->functions->clientRect(around->content, element, &rect))
            out.push(rect);
        return;
    }
    if (box == kPrLayoutNodeNone)
        return;
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    uint32_t count = prLayoutNodeBoxes(tree, box, PrLayoutCoordinates_Viewport, nullptr, 0);
    RawArray<PrLayoutRect> rects;
    rects.resize(count);
    prLayoutNodeBoxes(tree, box, PrLayoutCoordinates_Viewport, rects.data, count);
    // The content of a foreignObject is a layout root of its own, whose rectangles are measured from its containing
    // block. The SVG content places that block on the page.
    const PrDomElement* foreign = nullptr;
    for (const PrDomNode* at = domFlatParent(element); at != nullptr && foreign == nullptr; at = domFlatParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        if (ancestor != nullptr && ancestor->space == PrDomNamespace_Svg && ancestor->tag == PrDomTag_ForeignObject)
            foreign = ancestor;
    }
    for (uint32_t i = 0; i < count; ++i) {
        PrDomRect rect = domRect(rects.data[i]);
        const CssPresentationSvg* drawing = foreign != nullptr ? svgAround(presentation, foreign) : nullptr;
        if (drawing != nullptr) {
            PrDVec2 corners[4] = {
                {rect.x, rect.y}, {rect.x + rect.width, rect.y},
                {rect.x + rect.width, rect.y + rect.height}, {rect.x, rect.y + rect.height},
            };
            if (drawing->functions->foreignToClient(drawing->content, foreign, corners, 4)) {
                double left = corners[0].x, top = corners[0].y, right = corners[0].x, bottom = corners[0].y;
                for (const PrDVec2& corner : corners) {
                    left = prF64Min(left, corner.x);
                    top = prF64Min(top, corner.y);
                    right = prF64Max(right, corner.x);
                    bottom = prF64Max(bottom, corner.y);
                }
                rect = PrDomRect{left, top, right - left, bottom - top};
            }
        }
        out.push(rect);
    }
    rects.reset();
}

// Returns the bounds of the rectangles that have an area, or the first if none has, or an empty rectangle if there are
// none (cssom-view-1/#dom-element-getboundingclientrect).
PrDomRect boundsOf(const RawArray<PrDomRect>& rects) {
    if (rects.count == 0)
        return PrDomRect{};
    PrDomRect bounds = rects.data[0];
    bool any = false;
    for (const PrDomRect& r : rects) {
        if (r.width == 0 || r.height == 0)
            continue;
        if (!any) {
            bounds = r;
            any = true;
            continue;
        }
        double left = prF64Min(bounds.x, r.x);
        double top = prF64Min(bounds.y, r.y);
        double right = prF64Max(bounds.x + bounds.width, r.x + r.width);
        double bottom = prF64Max(bounds.y + bounds.height, r.y + r.height);
        bounds = PrDomRect{left, top, right - left, bottom - top};
    }
    return bounds;
}

// Writes up to `capacity` of `rects` to `out`, releases them, and returns their count.
uint32_t takeRects(RawArray<PrDomRect>& rects, PrDomRect* PR_NULLABLE out, uint32_t capacity) {
    for (uint32_t i = 0; i < rects.count && i < capacity; ++i)
        out[i] = rects.data[i];
    uint32_t count = rects.count;
    rects.reset();
    return count;
}

// Appends to `out` the boxes of the part of the Text node `text` from UTF-16 offset `start` to `end`, through every
// transform, and for a part with no characters the caret there. The part takes in every code point that it holds part
// of.
void appendTextRects(PrCssPresentation* presentation, const PrDomNode* text, uint32_t start, uint32_t end,
        RawArray<PrDomRect>& out) {
    PrStringView data = prRawStringView(&static_cast<const PrDomCharacterData*>(text)->data);
    PrLayoutTextPosition from{};
    PrLayoutTextPosition to{};
    if (!cssPresentationTextBox(presentation, text, cssBytesOfUnits(data, start, false), false, &from) ||
            !cssPresentationTextBox(presentation, text, cssBytesOfUnits(data, end, true), true, &to))
        return;
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    uint32_t before = out.count;
    auto add = [&](PrLayoutNode node, uint32_t low, uint32_t high) {
        uint32_t count = prLayoutNodeTextRangeBoxes(tree, node, low, high, PrLayoutCoordinates_Viewport, nullptr, 0);
        RawArray<PrLayoutRect> rects;
        rects.resize(count);
        prLayoutNodeTextRangeBoxes(tree, node, low, high, PrLayoutCoordinates_Viewport, rects.data, count);
        for (const PrLayoutRect& rect : rects)
            out.push(domRect(rect));
        rects.reset();
    };
    // A ::first-letter shows the start of the data in a box of its own.
    if (from.node == to.node) {
        add(from.node, from.offset, to.offset);
    } else {
        add(from.node, from.offset, uint32_t(prLayoutNodeText(tree, from.node).size));
        add(to.node, 0, to.offset);
    }
    PrLayoutRect caret{};
    if (out.count == before && start == end &&
            prLayoutNodeTextCaret(tree, from.node, from.offset, PrTextAffinity_Downstream, PrLayoutCoordinates_Viewport,
                &caret)) {
        caret.right = caret.left;
        out.push(domRect(caret));
    }
}

// Appends the rectangles of the range from `start` to `end` (cssom-view-1/#dom-range-getclientrects) to `out`, in
// content order: an element that the range contains, whose parent it does not, comes before the text in it.
void appendRangeRects(PrCssPresentation* presentation, DomBoundary start, DomBoundary end, RawArray<PrDomRect>& out) {
    const PrDomNode* root = domNodeRoot(start.node);
    PrDomNode* node = start.node;
    PrDomNodeType type = node->type;
    bool characterData = type == PrDomNodeType_Text || type == PrDomNodeType_CdataSection ||
        type == PrDomNodeType_Comment || type == PrDomNodeType_ProcessingInstruction;
    // The offset of a boundary point in character data counts characters, and in any other node children.
    if (!characterData) {
        node = start.node->first;
        for (uint32_t i = 0; node != nullptr && i < start.offset; ++i)
            node = node->next;
        if (node == nullptr)
            node = domNodeNextSkipping(root, start.node);
    }
    for (; node != nullptr; node = domNodeNext(root, node)) {
        // A node that starts at or after the end is past the range.
        if (node->parent != nullptr && domBoundaryCompare(DomBoundary{node->parent, domNodeIndex(node)}, end) >= 0)
            break;
        if (domIsText(node)) {
            uint32_t low = node == start.node ? start.offset : 0;
            uint32_t high = node == end.node ? end.offset : domNodeLength(node);
            appendTextRects(presentation, node, low, high, out);
            continue;
        }
        PrDomElement* element = domElementFromNode(node);
        // A node is contained if it lies wholly between the range's ends (dom/#contained).
        auto contained = [&](const PrDomNode* at) {
            PrDomNode* inside = const_cast<PrDomNode*>(at);
            return at != nullptr && domNodeRoot(at) == root && domBoundaryCompare(DomBoundary{inside, 0}, start) > 0 &&
                domBoundaryCompare(DomBoundary{inside, domNodeLength(at)}, end) < 0;
        };
        if (element != nullptr && contained(node) && !contained(node->parent))
            appendClientRects(presentation, element, out);
    }
}

// Returns the range's presentation, brought up to date, or null if it is not in a document that is rendered.
PrCssPresentation* PR_NULLABLE rangePresentation(DomBoundary start, DomBoundary end) {
    if (!domIsConnected(start.node) || !domIsConnected(end.node))
        return nullptr;
    return presentationFor(start.node);
}

// Returns the text control whose field the text box `text` is, or null.
PrDomElement* PR_NULLABLE fieldOwner(PrCssPresentation* presentation, PrDomElement* PR_NULLABLE element, PrLayoutNode* field) {
    for (PrDomElement* at = element; at != nullptr; at = domElementFromNode(domShadowIncludingParent(at))) {
        *field = prCssPresentationFieldText(presentation, at);
        if (*field != kPrLayoutNodeNone)
            return at;
    }
    return nullptr;
}

// Returns the offset in a text control's value, in UTF-16 code units, of the byte `shown` of the text that its field
// shows, which for a masked control is three bytes for each code point.
uint32_t valueUnits(PrCssPresentation* presentation, PrDomElement* control, uint32_t shown) {
    PrStringView value = domControlText(domTextControlSync(control));
    if (!prCssPresentationFieldMasked(presentation, control))
        return cssUnitsOfBytes(value, shown);
    uint32_t points = shown / 3;
    uint32_t units = 0;
    for (size_t at = 0; at < value.size && points != 0; --points) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(value, at, &codePoint);
        units += codePoint > 0xffff ? 2 : 1;
    }
    return units;
}

// Returns the byte of the text that a text control's field shows at `units` UTF-16 code units of its value.
uint32_t shownBytes(PrCssPresentation* presentation, PrDomElement* control, uint32_t units) {
    PrStringView value = domControlText(domTextControlSync(control));
    uint32_t bytes = cssBytesOfUnits(value, units, false);
    if (!prCssPresentationFieldMasked(presentation, control))
        return bytes;
    uint32_t marks = 0;
    for (uint32_t i = 0; i < bytes; ++i)
        marks += (uint8_t(value.data[i]) & 0xc0) != 0x80 ? 1 : 0;
    return 3 * marks;
}

} // namespace

PrLayoutVec cssViewViewportExtent(PrDomDocument* document) {
    PrCssPresentation* presentation = presentationFor(document);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), kPrLayoutNodeNone, &info))
        return PrLayoutVec{};
    return info.extent;
}

PrLayoutVec cssViewViewportPort(PrDomDocument* document) {
    PrCssPresentation* presentation = presentationFor(document);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), kPrLayoutNodeNone, &info))
        return PrLayoutVec{};
    return info.portExtent;
}

PrLayoutVec cssViewViewportScroll(PrDomDocument* document) {
    PrCssPresentation* presentation = presentationFor(document);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), kPrLayoutNodeNone, &info))
        return PrLayoutVec{};
    return info.offset;
}

void cssViewScrollViewport(PrDomDocument* document, PrLayoutVec offset, PrCssScrollBehavior behavior) {
    if (PrCssPresentation* presentation = presentationFor(document)) {
        bool smooth = cssPresentationScrollsSmoothly(presentation, kPrLayoutNodeNone, behavior);
        cssPresentationScrollTo(presentation, kPrLayoutNodeNone, offset, smooth);
    }
}

void cssViewScrollViewportBy(PrDomDocument* document, PrLayoutVec delta, PrCssScrollBehavior behavior) {
    cssViewScrollViewport(document, cssViewViewportScroll(document) + delta, behavior);
}

bool cssViewIsRendered(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return false;
    // A box that the last layout placed nothing for, as content that is laid out when it paints has none yet, is not
    // read.
    PrLayoutNode box = cssPresentationBox(presentation, element);
    return box != kPrLayoutNodeNone && prLayoutNodeBoxes(cssPresentationOwnTree(presentation), box,
        PrLayoutCoordinates_Layout, nullptr, 0) != 0;
}

PrRawString cssViewRenderedText(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    PR_ASSERT(presentation != nullptr);
    RenderedRoot root{presentation, domNodeRoot(element)};
    PrLayoutNodeFilter filter{.context = &root, .skips = element->document->slots != nullptr ? inOtherTree : nullptr};
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    return prLayoutNodeRenderedText(tree, cssPresentationBox(presentation, element), &filter);
}

PrDomElement* PR_NULLABLE cssViewOffsetParent(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    PrDomDocument* document = element->document;
    if (presentation == nullptr || cssPresentationBox(presentation, element) == kPrLayoutNodeNone ||
            element == domDocumentElement(document) || element == domDocumentBody(document))
        return nullptr;
    const CssComputedStyle* style = cssPresentationStyle(presentation, element);
    PrCssKeyword position = PrCssKeyword_Static;
    if (style != nullptr)
        position = cssComputedFirstKeyword(style, PrCssProperty_Position);
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    // The offset parent of a fixed box is the nearest containing block of fixed boxes, or none if no ancestor is one.
    // The offset parent of any other box is the nearest containing block of absolutely positioned boxes, or the body.
    // Layout decides which boxes are containing blocks.
    bool fixed = position == PrCssKeyword_Fixed;
    for (PrDomElement* ancestor = domElementFromNode(element->parent); ancestor != nullptr;
            ancestor = domElementFromNode(ancestor->parent)) {
        PrLayoutNode box = cssPresentationBox(presentation, ancestor);
        if (box == kPrLayoutNodeNone)
            continue;
        if (fixed) {
            if (prLayoutNodeHoldsFixed(tree, box))
                return ancestor;
            continue;
        }
        if (prLayoutNodeHoldsAbsolute(tree, box) || ancestor == domDocumentBody(document))
            return ancestor;
        if (position == PrCssKeyword_Static && (domIsHtml(ancestor, PrDomTag_Td) || domIsHtml(ancestor, PrDomTag_Th) ||
                domIsHtml(ancestor, PrDomTag_Table)))
            return ancestor;
    }
    return nullptr;
}

PrDomRect cssViewOffsetRect(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return PrDomRect{};
    PrLayoutNode box = cssPresentationBox(presentation, element);
    PrLayoutRect first{};
    if (box == kPrLayoutNodeNone || !firstBox(presentation, element, &first))
        return PrDomRect{};
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    PrLayoutRect bounds = prLayoutNodeBounds(tree, box, PrLayoutCoordinates_Layout);
    PrDomRect rect{px(first.left), px(first.top), px(bounds.right - bounds.left), px(bounds.bottom - bounds.top)};
    // The body's offset is zero, though it has a size (cssom-view-1/#dom-htmlelement-offsettop).
    if (element == domDocumentBody(element->document)) {
        rect.x = 0;
        rect.y = 0;
        return rect;
    }
    // A static body measures from the initial containing block, rather than from its padding box.
    PrDomElement* parent = cssViewOffsetParent(element);
    const CssComputedStyle* parentStyle = parent != nullptr ? cssPresentationStyle(presentation, parent) : nullptr;
    bool fromBody = parent == domDocumentBody(element->document) && (parentStyle == nullptr ||
        cssComputedFirstKeyword(parentStyle, PrCssProperty_Position) == PrCssKeyword_Static);
    PrLayoutRect from{};
    if (parent != nullptr && !fromBody && firstBox(presentation, parent, &from)) {
        PrLayoutNode parentBox = cssPresentationBox(presentation, parent);
        rect.x -= px(from.left + prLayoutNodeBorderWidth(tree, parentBox, PrRectSide_Left));
        rect.y -= px(from.top + prLayoutNodeBorderWidth(tree, parentBox, PrRectSide_Top));
    }
    return rect;
}

} // namespace pr_impl

using namespace pr_impl;

uint32_t prCssElementGetClientRects(PrDomElement* element, PrDomRect* PR_NULLABLE out, uint32_t capacity) {
    PrCssPresentation* presentation = presentationFor(element);
    RawArray<PrDomRect> rects;
    if (presentation != nullptr)
        appendClientRects(presentation, element, rects);
    return takeRects(rects, out, capacity);
}

PrDomRect prCssElementGetBoundingClientRect(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    RawArray<PrDomRect> rects;
    if (presentation != nullptr)
        appendClientRects(presentation, element, rects);
    PrDomRect bounds = boundsOf(rects);
    rects.reset();
    return bounds;
}

double prCssElementScrollTop(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return 0;
    switch (scrollingOf(presentation, element)) {
        case Scrolling_None:
            return 0;
        case Scrolling_Viewport:
            return px(cssViewViewportScroll(element->document).y);
        default:
            break;
    }
    PrLayoutScrollInfo info{};
    return scrollInfoOf(presentation, element, &info) ? px(info.offset.y) : 0;
}

double prCssElementScrollLeft(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return 0;
    switch (scrollingOf(presentation, element)) {
        case Scrolling_None:
            return 0;
        case Scrolling_Viewport:
            return px(cssViewViewportScroll(element->document).x);
        default:
            break;
    }
    PrLayoutScrollInfo info{};
    return scrollerInfoOf(presentation, element, &info) ? px(info.offset.x) : 0;
}

void prCssElementSetScrollTop(PrDomElement* element, double value) {
    PrCssScrollToOptions options{.hasTop = true, .top = value};
    scrollElement(element, &options, false);
}

void prCssElementSetScrollLeft(PrDomElement* element, double value) {
    PrCssScrollToOptions options{.hasLeft = true, .left = value};
    scrollElement(element, &options, false);
}

void prCssElementScroll(PrDomElement* element, const PrCssScrollToOptions* options) {
    scrollElement(element, options, false);
}

void prCssElementScrollBy(PrDomElement* element, const PrCssScrollToOptions* options) {
    scrollElement(element, options, true);
}

void prCssElementScrollIntoView(PrDomElement* element, const PrCssScrollIntoViewOptions* options) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr || cssPresentationBox(presentation, element) == kPrLayoutNodeNone)
        return;
    // The element's document, and then each document around a frame that holds the one before while they are same
    // origin (cssom-view-1/#scroll-a-target-into-view). In a document around a frame, the frame is the box that its
    // scroll containers move, and the target is the element's rect in the frame's content box.
    RawArray<PrDomElement*> frames;
    for (PrDomDocument* document = element->document;;) {
        const DomDocumentHost* host = document->host;
        PrDomElement* frame = nullptr;
        if (host != nullptr && host->sameOriginContainer != nullptr)
            frame = host->sameOriginContainer(host->context);
        if (frame == nullptr || presentationFor(frame) == nullptr)
            break;
        frames.push(frame);
        document = frame->document;
    }
    // Returns the target's rect in the viewport of the document `level` frames out from the element's, measured where
    // the scrolls so far left it: the element's border box, outset by its scroll margin
    // (css-scroll-snap-1/#scroll-margin), where it was laid out in any sticky box around it, or itself. A sticky box
    // stuck at an edge of the scrollport is shown already, and the scroll brings its place in flow into view.
    auto targetAt = [&](uint32_t level) {
        PrDomRect rect = prCssElementGetBoundingClientRect(element);
        PrLayoutTree* own = cssPresentationOwnTree(presentation);
        PrLayoutNode box = cssPresentationBox(presentation, element);
        PrLayoutRect laid = prLayoutNodeBounds(own, box, PrLayoutCoordinates_Layout);
        PrLayoutRect moved = prLayoutNodeBounds(own, box, PrLayoutCoordinates_Positioned);
        PrLayoutUnit margin[PrRectSide_Count] = {};
        prLayoutNodeScrollMargin(own, box, margin);
        rect.x -= px(moved.left - laid.left) + px(margin[PrRectSide_Left]);
        rect.y -= px(moved.top - laid.top) + px(margin[PrRectSide_Top]);
        rect.width += px(margin[PrRectSide_Left] + margin[PrRectSide_Right]);
        rect.height += px(margin[PrRectSide_Top] + margin[PrRectSide_Bottom]);
        for (uint32_t i = 0; i < level; ++i) {
            PrCssPresentation* around = presentationFor(frames.data[i]);
            PrDomRect border = prCssElementGetBoundingClientRect(frames.data[i]);
            PrLayoutRect content = prLayoutNodeReplacedContent(cssPresentationOwnTree(around),
                cssPresentationBox(around, frames.data[i]));
            rect.x += border.x + px(content.left);
            rect.y += border.y + px(content.top);
        }
        return rect;
    };
    RawArray<PlannedScroll> planned;
    for (uint32_t level = 0; level <= frames.count; ++level) {
        PrDomElement* subject = level == 0 ? element : frames.data[level - 1];
        if (scrollAround(presentationFor(subject), subject, [&] { return targetAt(level); }, options, planned) &&
                options->nearest)
            break;
    }
    // The tried scrolls go back, the outermost first, and then scroll smoothly to where they were tried.
    for (uint32_t i = planned.count; i-- > 0;) {
        const PlannedScroll& p = planned.data[i];
        prLayoutNodeSetScroll(cssPresentationOwnTree(p.presentation), p.node, p.from);
    }
    for (const PlannedScroll& p : planned)
        cssPresentationScrollTo(p.presentation, p.node, p.to, true);
    planned.reset();
    frames.reset();
}

int32_t prCssElementScrollWidth(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return 0;
    PrLayoutScrollInfo info{};
    bool found;
    if (measuresViewport(element))
        found = prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), kPrLayoutNodeNone, &info);
    else
        found = scrollerInfoOf(presentation, element, &info);
    if (!found)
        return 0;
    PrLayoutUnit width = info.content.right - info.content.left;
    // A field scrolls inside the element, whose padding the width includes as it does the element's client width.
    PrLayoutScrollInfo own{};
    if (!measuresViewport(element) && scrollInfoOf(presentation, element, &own))
        width = width + own.portExtent.x - info.portExtent.x;
    return integer(px(width));
}

int32_t prCssElementScrollHeight(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    if (presentation == nullptr)
        return 0;
    PrLayoutScrollInfo info{};
    bool found;
    if (measuresViewport(element))
        found = prLayoutNodeScrollInfo(cssPresentationOwnTree(presentation), kPrLayoutNodeNone, &info);
    else
        found = scrollInfoOf(presentation, element, &info);
    return found ? integer(px(info.content.bottom - info.content.top)) : 0;
}

int32_t prCssElementClientTop(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !scrollInfoOf(presentation, element, &info))
        return 0;
    PrLayoutNode box = cssPresentationBox(presentation, element);
    return integer(prLayoutUnitToPxDouble(
        prLayoutNodeBorderWidth(cssPresentationOwnTree(presentation), box, PrRectSide_Top)));
}

int32_t prCssElementClientLeft(PrDomElement* element) {
    PrCssPresentation* presentation = presentationFor(element);
    PrLayoutScrollInfo info{};
    if (presentation == nullptr || !scrollInfoOf(presentation, element, &info))
        return 0;
    PrLayoutNode box = cssPresentationBox(presentation, element);
    return integer(prLayoutUnitToPxDouble(
        prLayoutNodeBorderWidth(cssPresentationOwnTree(presentation), box, PrRectSide_Left)));
}

int32_t prCssElementClientWidth(PrDomElement* element) {
    if (measuresViewport(element))
        return integer(px(cssViewViewportPort(element->document).x));
    PrCssPresentation* presentation = presentationFor(element);
    PrLayoutScrollInfo info{};
    return presentation != nullptr && scrollInfoOf(presentation, element, &info) ? integer(px(info.portExtent.x)) : 0;
}

int32_t prCssElementClientHeight(PrDomElement* element) {
    if (measuresViewport(element))
        return integer(px(cssViewViewportPort(element->document).y));
    PrCssPresentation* presentation = presentationFor(element);
    PrLayoutScrollInfo info{};
    return presentation != nullptr && scrollInfoOf(presentation, element, &info) ? integer(px(info.portExtent.y)) : 0;
}

PrDomElement* PR_NULLABLE prCssDocumentScrollingElement(PrDomDocument* document) {
    if (document->quirks != DomQuirks_Yes)
        return domDocumentElement(document);
    PrDomElement* body = domDocumentBody(document);
    PrCssPresentation* presentation = presentationFor(document);
    if (body == nullptr || (presentation != nullptr && isPotentiallyScrollable(presentation, body)))
        return nullptr;
    return body;
}

uint32_t prCssDocumentElementsFromPoint(PrDomDocument* document, double x, double y,
        PrDomElement* PR_NULLABLE* PR_NULLABLE out, uint32_t capacity) {
    PrCssPresentation* presentation = presentationFor(document);
    if (presentation == nullptr)
        return 0;
    PrLayoutVec extent = cssViewViewportPort(document);
    if (!(x >= 0 && y >= 0 && x <= px(extent.x) && y <= px(extent.y)))
        return 0;
    RawArray<PrDomNode*> nodes;
    cssPresentationHits(presentation, PrLayoutVec{units(x), units(y)}, UINT32_MAX, &nodes);
    RawArray<PrDomElement*> elements;
    auto add = [&](PrDomElement* element) {
        if (elements.find(element) == kArrayMissing)
            elements.push(element);
    };
    for (uint32_t i = 0; i < nodes.count; ++i) {
        PrDomNode* node = nodes.data[i];
        PrDomElement* element = domElementFromNode(node);
        if (element == nullptr)
            element = domElementFromNode(node->parent);
        // An element of a shadow tree is retargeted against the document: its host stands for it (dom/#retarget).
        while (element != nullptr) {
            const PrDomShadowRoot* shadow = domNodeShadowRoot(domNodeRoot(element));
            if (shadow == nullptr)
                break;
            element = shadow->host;
        }
        if (element != nullptr)
            add(element);
    }
    PrDomElement* root = domDocumentElement(document);
    if (root != nullptr && (elements.count == 0 || elements.last() != root))
        elements.push(root);
    for (uint32_t i = 0; i < elements.count && i < capacity; ++i)
        out[i] = elements.data[i];
    uint32_t count = elements.count;
    nodes.reset();
    elements.reset();
    return count;
}

PrDomElement* PR_NULLABLE prCssDocumentElementFromPoint(PrDomDocument* document, double x, double y) {
    PrDomElement* first = nullptr;
    prCssDocumentElementsFromPoint(document, x, y, &first, 1);
    return first;
}

bool prCssDocumentCaretPositionFromPoint(PrDomDocument* document, double x, double y,
        PrDomShadowRoot* const PR_NONNULL* PR_NULLABLE shadowRoots, uint32_t count, PrCssCaretPosition* out) {
    PrCssPresentation* presentation = presentationFor(document);
    if (presentation == nullptr)
        return false;
    PrLayoutVec extent = cssViewViewportPort(document);
    if (!(x >= 0 && y >= 0 && x <= px(extent.x) && y <= px(extent.y)))
        return false;
    PrLayoutVec point{units(x), units(y)};
    PrLayoutTree* tree = cssPresentationOwnTree(presentation);
    RawArray<PrDomNode*> nodes;
    cssPresentationHits(presentation, point, 1, &nodes);
    PrDomNode* hit = nodes.count != 0 ? nodes.data[0] : nullptr;
    nodes.reset();
    PrDomElement* element = hit != nullptr ? domElementFromNode(hit) : nullptr;
    if (hit != nullptr && element == nullptr)
        element = domElementFromNode(hit->parent);
    if (element == nullptr)
        element = domDocumentElement(document);
    if (element == nullptr)
        return false;
    PrLayoutNode field = kPrLayoutNodeNone;
    PrDomElement* control = fieldOwner(presentation, element, &field);
    PrCssCaretPosition found{prDomElementAsNode(element), 0};
    uint32_t offset = 0;
    PrTextAffinity affinity = PrTextAffinity_Downstream;
    PrLayoutNodeFilter filter = cssPresentationTextFilter(presentation, CssText_Document);
    PrLayoutNode box = cssPresentationBox(presentation, element);
    PrLayoutTextPosition position{};
    DomBoundary boundary{};
    if (control != nullptr) {
        // The caret of a text control is in its value.
        found.node = prDomElementAsNode(control);
        if (prLayoutTextOffsetNear(tree, field, point, &offset, &affinity))
            found.offset = valueUnits(presentation, control, offset);
    } else if (box != kPrLayoutNodeNone &&
            prLayoutTextPositionFromPoint(tree, box, point, PrLayoutCoordinates_Viewport, &filter, &position) &&
            cssPresentationBoundary(presentation, position, &boundary)) {
        found = PrCssCaretPosition{boundary.node, boundary.offset};
    }
    // A media element's controls are a shadow tree of the engine's, which no caller can name, so a position over one
    // moves out of it, before the element.
    bool media = domIsHtml(element, PrDomTag_Audio) || domIsHtml(element, PrDomTag_Video);
    if (control == nullptr && media && element->parent != nullptr)
        found = PrCssCaretPosition{element->parent, domNodeIndex(element)};
    // A position in a shadow tree that the caller did not name moves out to its host.
    auto named = [&](const PrDomShadowRoot* shadow) {
        for (uint32_t i = 0; i < count; ++i) {
            for (const PrDomNode* at = shadowRoots[i]; at != nullptr; at = domShadowIncludingParent(at)) {
                if (at == shadow)
                    return true;
            }
        }
        return false;
    };
    for (const PrDomShadowRoot* shadow = domNodeShadowRoot(domNodeRoot(found.node));
            shadow != nullptr && !named(shadow) && shadow->host->parent != nullptr;
            shadow = domNodeShadowRoot(domNodeRoot(found.node))) {
        found = PrCssCaretPosition{shadow->host->parent, domNodeIndex(shadow->host)};
    }
    *out = found;
    return true;
}

bool prCssCaretPositionGetClientRect(PrCssCaretPosition position, PrDomRect* out) {
    *out = PrDomRect{};
    PrDomElement* element = domElementFromNode(position.node);
    PrCssPresentation* presentation = domIsConnected(position.node) ? presentationFor(position.node) : nullptr;
    PrLayoutNode field = kPrLayoutNodeNone;
    if (presentation != nullptr && element != nullptr)
        field = prCssPresentationFieldText(presentation, element);
    if (field != kPrLayoutNodeNone) {
        PrLayoutRect caret{};
        uint32_t shown = shownBytes(presentation, element, position.offset);
        if (!prLayoutNodeTextCaret(cssPresentationOwnTree(presentation), field, shown, PrTextAffinity_Downstream,
                PrLayoutCoordinates_Viewport, &caret))
            return false;
        caret.right = caret.left;
        *out = domRect(caret);
        return true;
    }
    DomBoundary at{position.node, position.offset};
    RawArray<PrDomRect> rects;
    if (PrCssPresentation* shown = rangePresentation(at, at))
        appendRangeRects(shown, at, at, rects);
    *out = boundsOf(rects);
    rects.reset();
    return true;
}

uint32_t prCssRangeGetClientRects(PrDomRange* range, PrDomRect* PR_NULLABLE out, uint32_t capacity) {
    RawArray<PrDomRect> rects;
    if (PrCssPresentation* presentation = rangePresentation(range->start, range->end))
        appendRangeRects(presentation, range->start, range->end, rects);
    return takeRects(rects, out, capacity);
}

PrDomRect prCssRangeGetBoundingClientRect(PrDomRange* range) {
    RawArray<PrDomRect> rects;
    if (PrCssPresentation* presentation = rangePresentation(range->start, range->end))
        appendRangeRects(presentation, range->start, range->end, rects);
    PrDomRect bounds = boundsOf(rects);
    rects.reset();
    return bounds;
}

PrRawString prCssSelectionToString(PrDomSelection* selection) {
    const PrDomRange* range = domSelectionRange(selection);
    if (range == nullptr)
        return prRawStringEmpty();
    PrCssPresentation* presentation = rangePresentation(range->start, range->end);
    if (presentation == nullptr)
        return domRangeString(range);
    return cssPresentationRangeText(presentation, range->start, range->end);
}
