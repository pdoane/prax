#include "css/src/css_selection.h"

#include "pr/css_presentation.h"
#include "pr/hash.h"
#include "pr/hash_index.h"
#include "pr/layout_tree.h"
#include "pr/raw_array.h"
#include "pr/utf8.h"

#include "css/src/css_presentation.h"
#include "css/src/css_style.h"
#include "dom/src/dom_element_state.h"
#include "dom/src/dom_flat.h"
#include "dom/src/dom_node.h"
#include "dom/src/dom_selection.h"

namespace pr_impl {

namespace {

PrStringView dataOf(const PrDomNode* text) {
    return prRawStringView(&static_cast<const PrDomCharacterData*>(text)->data);
}

// Returns the element that a Text node's style comes from: its parent in the flat tree, which for a child of a shadow
// root is the host.
const PrDomElement* PR_NULLABLE flatParentElement(const PrDomNode* text) {
    const PrDomNode* parent = domFlatParent(text);
    return parent != nullptr ? domElementFromNode(parent) : nullptr;
}

// Returns true if `node` is a text box that `text` leaves out.
bool skipsText(const PrCssPresentation* presentation, PrLayoutNode node, CssText text) {
    PrLayoutTree* tree = presentation->tree;
    if (!prLayoutNodeIsValid(tree, node) || prLayoutNodeKind(tree, node) != PrLayoutNodeKind_Text)
        return false;
    uint32_t start = 0;
    const PrDomNode* source = cssPresentationTextSource(presentation, node, &start);
    if (source == nullptr)
        return true;
    const PrDomElement* parent = flatParentElement(source);
    if (text == CssText_Document || parent == nullptr)
        return false;
    const CssComputedStyle* style = cssPresentationStyle(presentation, parent);
    if (style != nullptr && cssComputedFirstKeyword(style, PrCssProperty_Visibility) != PrCssKeyword_Visible)
        return true;
    return !cssPresentationSelectable(presentation, parent);
}

bool skipsDocument(void* PR_NULLABLE context, PrLayoutNode node) {
    return skipsText(static_cast<const PrCssPresentation*>(context), node, CssText_Document);
}

bool skipsUnselectable(void* PR_NULLABLE context, PrLayoutNode node) {
    return skipsText(static_cast<const PrCssPresentation*>(context), node, CssText_Selectable);
}

// Text is shown in flat tree order (css-shadow-1/#flattening), which a document without shadow roots shares with its
// tree order. The walks below follow it.

// Returns the node after `node` in flat tree order, or null after the last.
PrDomNode* PR_NULLABLE flatNext(const PrDomNode* node) {
    if (node->document->slots == nullptr)
        return const_cast<PrDomNode*>(domNodeNext(domNodeRoot(node), node));
    DomFlatChildren children = domFlatChildren(node);
    PrDomNode* first = domFlatNext(children);
    return first != nullptr ? first : domFlatFollowing(node);
}

// Returns the node after `node` and its flat descendants, or null if there is none.
PrDomNode* PR_NULLABLE flatFollowing(const PrDomNode* node) {
    if (node->document->slots == nullptr)
        return const_cast<PrDomNode*>(domNodeNextSkipping(domNodeRoot(node), node));
    return domFlatFollowing(node);
}

// Returns the node before `node` in flat tree order, or null before the first.
PrDomNode* PR_NULLABLE flatPrevious(const PrDomNode* node) {
    if (node->document->slots != nullptr)
        return domFlatPrevious(node);
    PrDomNode* before = node->previous;
    if (before == nullptr)
        return node->parent;
    while (before->last != nullptr)
        before = before->last;
    return before;
}

// Returns the last of `node`'s flat descendants, or `node` if it has none.
PrDomNode* flatLast(PrDomNode* node) {
    for (;;) {
        PrDomNode* last = nullptr;
        if (node->document->slots == nullptr)
            last = node->last;
        else
            domFlatEach(node, [&](PrDomNode* child) { last = child; });
        if (last == nullptr)
            return node;
        node = last;
    }
}

// Returns true if `node` is in the flat tree under its parent: not a child of a shadow host that no slot takes, nor a
// slot's child that its assigned nodes replace.
bool inFlatTree(const PrDomNode* node) {
    return node->parent == nullptr || domFlatParent(node) != nullptr;
}

// Returns `at` moved out of shadow trees until it is in the tree whose root is `root`. A point in a shadow tree moves
// into its host, which orders it after the points before the host and before those after it.
DomBoundary retarget(DomBoundary at, const PrDomNode* root) {
    for (;;) {
        const PrDomNode* own = domNodeRoot(at.node);
        const PrDomShadowRoot* shadow = domNodeShadowRoot(own);
        if (own == root || shadow == nullptr)
            return at;
        at = DomBoundary{shadow->host, 0};
    }
}

// Compares boundary points that may be in different trees of a document, as their order in the flat tree does: a point
// in a shadow tree is in its host.
int flatCompare(DomBoundary a, DomBoundary b) {
    const PrDomNode* aRoot = domNodeRoot(a.node);
    const PrDomNode* bRoot = domNodeRoot(b.node);
    if (aRoot != bRoot) {
        DomBoundary inB = retarget(a, bRoot);
        if (domNodeRoot(inB.node) == bRoot) {
            a = inB;
        } else {
            DomBoundary inA = retarget(b, aRoot);
            if (domNodeRoot(inA.node) == aRoot) {
                b = inA;
            } else {
                a = retarget(a, nullptr);
                b = retarget(b, nullptr);
            }
        }
    }
    return domBoundaryCompare(a, b);
}

// Returns the child of `node` at `index`, or null past the last.
PrDomNode* PR_NULLABLE childAt(PrDomNode* node, uint32_t index) {
    PrDomNode* child = node->first;
    for (uint32_t i = 0; child != nullptr && i < index; ++i)
        child = child->next;
    return child;
}

// Returns the next text box after `node` in the tree order of the subtree of `root` that `filter` keeps, or none.
// Unlike prLayoutNodeTextNext, it reads the tree as it stands, laid out or not.
PrLayoutNode nextTextBox(PrLayoutTree* tree, PrLayoutNode root, PrLayoutNode node, const PrLayoutNodeFilter& filter) {
    PrLayoutNode at = node;
    for (;;) {
        PrLayoutNode child = prLayoutNodeFirstChild(tree, at);
        if (child != kPrLayoutNodeNone) {
            at = child;
        } else {
            while (at != root && prLayoutNodeNextSibling(tree, at) == kPrLayoutNodeNone)
                at = prLayoutNodeParent(tree, at);
            if (at == root || at == kPrLayoutNodeNone)
                return kPrLayoutNodeNone;
            at = prLayoutNodeNextSibling(tree, at);
        }
        if (prLayoutNodeKind(tree, at) == PrLayoutNodeKind_Text && !filter.skips(filter.context, at))
            return at;
    }
}

} // namespace

uint32_t cssBytesOfUnits(PrStringView text, uint32_t units, bool roundUp) {
    uint32_t counted = 0;
    size_t at = 0;
    while (at < text.size && counted < units) {
        uint32_t codePoint = 0;
        uint32_t size = prWtf8Decode(text, at, &codePoint);
        uint32_t width = codePoint > 0xffff ? 2 : 1;
        if (counted + width > units && !roundUp)
            break;
        counted += width;
        at += size;
    }
    return uint32_t(at);
}

uint32_t cssUnitsOfBytes(PrStringView text, uint32_t bytes) {
    uint32_t units = 0;
    for (size_t at = 0; at < text.size && at < bytes;) {
        uint32_t codePoint = 0;
        at += prWtf8Decode(text, at, &codePoint);
        units += codePoint > 0xffff ? 2 : 1;
    }
    return units;
}

bool cssPresentationSelectable(const PrCssPresentation* presentation, const PrDomElement* element) {
    // Inert content takes no selection (html/#inert-subtrees). Interactivity inherits, so the element's own style
    // answers for its ancestors.
    if (const CssComputedStyle* style = cssPresentationStyle(presentation, element);
            style != nullptr && cssComputedFirstKeyword(style, PrCssProperty_Interactivity) == PrCssKeyword_Inert)
        return false;
    for (const PrDomNode* at = element; at != nullptr; at = domShadowIncludingParent(at)) {
        const PrDomElement* ancestor = domElementFromNode(at);
        if (ancestor == nullptr)
            continue;
        if (ancestor->space == PrDomNamespace_Html && domElementReadWrite(ancestor))
            return true;
        const CssComputedStyle* style = cssPresentationStyle(presentation, ancestor);
        if (style == nullptr)
            continue;
        PrCssKeyword value = cssComputedFirstKeyword(style, PrCssProperty_UserSelect);
        if (value != PrCssKeyword_Auto)
            return value != PrCssKeyword_None;
    }
    return true;
}

PrLayoutNodeFilter cssPresentationTextFilter(const PrCssPresentation* presentation, CssText text) {
    return PrLayoutNodeFilter{
        .context = const_cast<PrCssPresentation*>(presentation),
        .skips = text == CssText_Document ? skipsDocument : skipsUnselectable,
    };
}

bool cssPresentationTextPosition(PrCssPresentation* presentation, DomBoundary at, bool forward, CssText text,
        const DomBoundary* PR_NULLABLE limit, PrLayoutTextPosition* out) {
    // A position in a Text node that a kept box shows.
    auto shown = [&](const PrDomNode* node, uint32_t byte) {
        return cssPresentationTextBox(presentation, node, byte, !forward, out) && !skipsText(presentation, out->node, text);
    };
    // The first node to look in. A point between children that the flat tree does not hold, as a shadow host's light
    // children are, looks past its node: the host's shadow tree shows in their place.
    PrDomNode* node = nullptr;
    if (domIsText(at.node)) {
        PrStringView data = dataOf(at.node);
        if (shown(at.node, cssBytesOfUnits(data, at.offset, !forward)))
            return true;
        node = forward ? flatNext(at.node) : flatPrevious(at.node);
    } else if (forward) {
        node = childAt(at.node, at.offset);
        if (node == nullptr || !inFlatTree(node))
            node = at.offset == 0 && node != nullptr ? flatNext(at.node) : flatFollowing(at.node);
    } else {
        PrDomNode* before = at.offset > 0 ? childAt(at.node, at.offset - 1) : nullptr;
        if (before != nullptr && inFlatTree(before))
            node = flatLast(before);
        else if (before != nullptr && before->next == nullptr)
            node = flatLast(at.node);
        else
            node = flatPrevious(at.node);
    }
    for (; node != nullptr; node = forward ? flatNext(node) : flatPrevious(node)) {
        if (!domIsText(node))
            continue;
        PrStringView data = dataOf(node);
        DomBoundary edge{node, forward ? 0 : cssUnitsOfBytes(data, uint32_t(data.size))};
        if (limit != nullptr && (forward ? flatCompare(edge, *limit) > 0 : flatCompare(edge, *limit) < 0))
            return false;
        if (shown(node, forward ? 0 : uint32_t(data.size)))
            return true;
    }
    return false;
}

bool cssPresentationBoundary(const PrCssPresentation* presentation, PrLayoutTextPosition at, DomBoundary* out) {
    uint32_t start = 0;
    const PrDomNode* node = cssPresentationTextSource(presentation, at.node, &start);
    if (node == nullptr)
        return false;
    *out = DomBoundary{const_cast<PrDomNode*>(node), cssUnitsOfBytes(dataOf(node), start + at.offset)};
    return true;
}

bool cssPresentationTextRange(PrCssPresentation* presentation, DomBoundary from, DomBoundary to, CssText text,
        PrLayoutTextPosition* start, PrLayoutTextPosition* end) {
    return cssPresentationTextPosition(presentation, from, true, text, &to, start) &&
        cssPresentationTextPosition(presentation, to, false, text, &from, end);
}

PrRawString cssPresentationRangeText(PrCssPresentation* presentation, DomBoundary from, DomBoundary to) {
    PrLayoutTextPosition start{};
    PrLayoutTextPosition end{};
    if (!cssPresentationTextRange(presentation, from, to, CssText_Selectable, &start, &end))
        return prRawStringEmpty();
    PrLayoutNodeFilter filter = cssPresentationTextFilter(presentation, CssText_Selectable);
    PrLayoutTree* tree = presentation->tree;
    return prLayoutRangeRenderedText(tree, prLayoutTreeRoot(tree), start, end, &filter);
}

void cssPresentationSelectionChanged(PrCssPresentation* presentation) {
    presentation->selectionStale = true;
    presentation->changed = true;
}

void cssPresentationMarkSelection(PrCssPresentation* presentation, bool boxesChanged) {
    PrCssPresentation* r = presentation;
    const PrDomSelection* selection = r->document->selection;
    const PrDomRange* range = selection != nullptr ? domSelectionRange(selection) : nullptr;
    // New boxes may show the selection's text, and the boxes that showed it may show other text.
    if (!r->selectionStale && !(boxesChanged && (range != nullptr || r->selected.count != 0)))
        return;
    r->selectionStale = false;
    PrLayoutTree* tree = r->tree;
    PrLayoutNode root = prLayoutTreeRoot(tree);
    PrLayoutTextPosition start{};
    PrLayoutTextPosition end{};
    bool shown = range != nullptr && domIsConnected(range->start.node) && domIsConnected(range->end.node) &&
        !domRangeCollapsed(range) && cssPresentationTextRange(r, range->start, range->end, CssText_Selectable, &start, &end);
    PrLayoutNodeFilter filter = cssPresentationTextFilter(r, CssText_Selectable);
    // The colors of the element that holds the last Text node marked, which its siblings share.
    const PrDomElement* colored = nullptr;
    PrColor16 color{};
    PrColor16 background{};
    // Highlights the part of the range that `node` holds, or nothing if it holds none.
    auto mark = [&](PrLayoutNode node) {
        uint32_t from = node == start.node ? start.offset : 0;
        uint32_t to = node == end.node ? end.offset : uint32_t(prLayoutNodeText(tree, node).size);
        uint32_t source = 0;
        const PrDomNode* data = cssPresentationTextSource(r, node, &source);
        const PrDomElement* element = data != nullptr ? flatParentElement(data) : nullptr;
        if (from >= to || element == nullptr) {
            prLayoutNodeSetHighlights(tree, node, nullptr, 0);
            return;
        }
        if (element != colored)
            prCssPresentationSelectionColors(r, element, &color, &background);
        colored = element;
        PrLayoutHighlight highlight{.start = from, .end = to, .color = color, .background = background};
        prLayoutNodeSetHighlights(tree, node, &highlight, 1);
    };
    auto clear = [&](PrLayoutNode node) {
        if (prLayoutNodeIsValid(tree, node) && prLayoutNodeKind(tree, node) == PrLayoutNodeKind_Text)
            prLayoutNodeSetHighlights(tree, node, nullptr, 0);
    };
    // Appends to `out` the text boxes from `from` in order, through the range's end or up to `stop`, whichever comes
    // first. Returns true if it reaches `stop`.
    auto walk = [&](PrLayoutNode from, PrLayoutNode stop, RawArray<PrLayoutNode>& out) {
        for (PrLayoutNode node = from; node != kPrLayoutNodeNone; node = nextTextBox(tree, root, node, filter)) {
            if (node == stop)
                return true;
            out.push(node);
            if (node == end.node)
                return false;
        }
        return false;
    };
    RawArray<PrLayoutNode>& old = r->selected;
    RawArray<PrLayoutNode> marked;
    // While the boxes stay, the text boxes that the old range and the new one share keep their highlights, but for
    // those at the ends of either, so that the work follows what the change adds and removes.
    bool kept = false;
    if (shown && !boxesChanged && old.count != 0) {
        uint32_t first = old.find(start.node);
        RawArray<PrLayoutNode> before;
        if (first == kArrayMissing && walk(start.node, old.data[0], before))
            first = 0;
        uint32_t last = first != kArrayMissing ? old.find(end.node) : kArrayMissing;
        RawArray<PrLayoutNode> after;
        if (last != kArrayMissing && last < first)
            first = kArrayMissing;
        if (first != kArrayMissing && last == kArrayMissing) {
            last = old.count - 1;
            PrLayoutNode next = nextTextBox(tree, root, old.data[last], filter);
            if (next == kPrLayoutNodeNone || walk(next, kPrLayoutNodeNone, after) || after.data[after.count - 1] != end.node)
                first = kArrayMissing;
        }
        if (first != kArrayMissing) {
            kept = true;
            for (uint32_t i = 0; i < first; ++i)
                clear(old.data[i]);
            for (uint32_t i = last + 1; i < old.count; ++i)
                clear(old.data[i]);
            for (PrLayoutNode node : before)
                mark(node);
            // The ends of the range that the two share, which are either range's ends or inside both.
            mark(old.data[first]);
            if (last != first)
                mark(old.data[last]);
            for (PrLayoutNode node : after)
                mark(node);
            marked.append(before.data, before.count);
            marked.append(old.data + first, last - first + 1);
            marked.append(after.data, after.count);
        }
        before.reset();
        after.reset();
    }
    if (!kept) {
        if (shown)
            walk(start.node, kPrLayoutNodeNone, marked);
        HashIndex now;
        auto hash = [](PrLayoutNode node) { return uint32_t(prHashMixKeys(node, 0)); };
        for (uint32_t i = 0; i < marked.count; ++i) {
            mark(marked.data[i]);
            now.insert(hash(marked.data[i]), i);
        }
        for (PrLayoutNode node : old) {
            if (now.find(hash(node), [&](uint32_t i) { return marked.data[i] == node; }) == kHashMissing)
                clear(node);
        }
        now.reset();
    }
    old.reset();
    old = marked;
    // A highlight is painted by the next layout of the tree.
    r->layoutStale = true;
}

} // namespace pr_impl
