// Pointers: the active pointers of a top-level traversable, and their capture.

#include "pr/html_pointer.h"
#include "html/src/html_pointer.h"

#include "dom/src/dom_node.h"
#include "html/src/html_page.h"
#include "html/src/html_window.h"

namespace pr_impl {

namespace {

// Sets `*slot`, which holds its node (domNodeHold), to `node`: script meets the node again as the target or the related
// target of an event to come, though the document may have let it go. `Node` is PrDomNode or a handle that derives from
// it.
template <typename Node>
void assignNode(Node* PR_NULLABLE* PR_NONNULL slot, Node* PR_NULLABLE node) {
    if (node != nullptr)
        domNodeHold(node);
    domNodeUnhold(*slot);
    *slot = node;
}

// Releases what a pointer holds.
void releasePointer(HtmlPointer& pointer) {
    assignNode(&pointer.previous, static_cast<PrDomElement*>(nullptr));
    assignNode(&pointer.downTarget, static_cast<PrDomElement*>(nullptr));
    assignNode(&pointer.activeDocument, static_cast<PrDomDocument*>(nullptr));
    assignNode(&pointer.captureTarget, static_cast<PrDomNode*>(nullptr));
    assignNode(&pointer.pending, static_cast<PrDomElement*>(nullptr));
}

// Returns the active pointer `pointerId` of the traversable of an element's document, or null.
HtmlPointer* PR_NULLABLE pointerOf(PrDomElement* element, int32_t pointerId) {
    PrHtmlWindow* window = prHtmlDocumentDefaultView(element->document);
    PrHtmlPage* page = window != nullptr ? htmlPointerTraversable(window) : nullptr;
    return page != nullptr ? htmlPointerFind(page, pointerId) : nullptr;
}

} // namespace

PrHtmlPage* PR_NULLABLE htmlPointerTraversable(PrHtmlWindow* window) {
    PrHtmlWindow* top = htmlTopWindow(window);
    PrHtmlPage* page = htmlDocumentPage(top->document);
    return page != nullptr && page->window == top ? page : nullptr;
}

HtmlPointer* PR_NULLABLE htmlPointerFind(PrHtmlPage* page, int32_t id) {
    for (HtmlPointer& pointer : page->pointers) {
        if (pointer.id == id)
            return &pointer;
    }
    return nullptr;
}

HtmlPointer* htmlPointerActivate(PrHtmlPage* page, int32_t id, uint32_t hostId, PrAppPointerType type, bool primary) {
    HtmlPointer* found = htmlPointerFind(page, id);
    if (found != nullptr)
        return found;
    HtmlPointer& pointer = page->pointers.emplace();
    pointer = HtmlPointer{
        .hostId = hostId,
        .id = id,
        .type = type,
        .primary = type == PrAppPointerType_Mouse || primary,
    };
    return &pointer;
}

void htmlPointerRemove(PrHtmlPage* page, int32_t id) {
    for (uint32_t i = 0; i < page->pointers.count; ++i) {
        if (page->pointers.data[i].id != id)
            continue;
        releasePointer(page->pointers.data[i]);
        page->pointers.erase(i);
        return;
    }
}

void htmlPointerSetPrevious(HtmlPointer* pointer, PrDomElement* PR_NULLABLE element) {
    assignNode(&pointer->previous, element);
}

void htmlPointerSetDownTarget(HtmlPointer* pointer, PrDomElement* PR_NULLABLE element) {
    assignNode(&pointer->downTarget, element);
}

void htmlPointerSetActiveDocument(HtmlPointer* pointer, PrDomDocument* document) {
    assignNode(&pointer->activeDocument, document);
}

void htmlPointerSetPending(HtmlPointer* pointer, PrDomElement* PR_NULLABLE element) {
    assignNode(&pointer->pending, element);
}

void htmlPointerSetCaptureTarget(HtmlPointer* pointer, PrDomNode* PR_NULLABLE node) {
    assignNode(&pointer->captureTarget, node);
}

void htmlPointersReset(PrHtmlPage* page) {
    for (HtmlPointer& pointer : page->pointers)
        releasePointer(pointer);
    page->pointers.reset();
}

} // namespace pr_impl

using namespace pr_impl;

PrStatus prHtmlElementSetPointerCapture(PrDomElement* element, int32_t pointerId) {
    HtmlPointer* pointer = pointerOf(element, pointerId);
    if (pointer == nullptr)
        return PrStatus_NotFound;
    if (!domIsConnected(element))
        return PrStatus_InvalidState;
    // A pointer with no button down, or whose events go to another document, takes no capture.
    if (pointer->buttons == 0 || pointer->activeDocument != element->document)
        return PrStatus_Ok;
    htmlPointerSetPending(pointer, element);
    return PrStatus_Ok;
}

PrStatus prHtmlElementReleasePointerCapture(PrDomElement* element, int32_t pointerId) {
    HtmlPointer* pointer = pointerOf(element, pointerId);
    if (pointer == nullptr)
        return PrStatus_NotFound;
    if (pointer->pending == element)
        htmlPointerSetPending(pointer, nullptr);
    return PrStatus_Ok;
}

bool prHtmlElementHasPointerCapture(PrDomElement* element, int32_t pointerId) {
    HtmlPointer* pointer = pointerOf(element, pointerId);
    return pointer != nullptr && pointer->pending == element;
}
