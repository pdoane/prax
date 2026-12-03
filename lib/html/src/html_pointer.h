// Pointers: the active pointers of a top-level traversable, and their capture.
//
// pointerevents4 - https://w3c.github.io/pointerevents/
//
// The page of a top-level traversable owns its active pointers (pointerevents4/#dfn-active-pointer), so that a pointer
// keeps its state while the traversable navigates from one document to the next. The view that receives the host's
// input registers each pointer and updates its state as events arrive, and the capture calls on an element find the
// pointer through the traversable of the element's document. A pointer has two capture targets: the pending one, which
// setPointerCapture and releasePointerCapture set, and the one in force. The next pointer event copies the pending
// target into the one in force when it processes the pending capture (pointerevents4/#process-pending-pointer-capture).

#pragma once

#include "pr/app_input.h"
#include "pr/base.h"
#include "pr/dom.h"
#include "pr/html.h"
#include "pr/html_page.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// An active pointer. It holds a reference to each node that it names.
struct HtmlPointer {
    uint32_t hostId;            // the host's id of the pointer (PrAppPointerEvent::id)
    int32_t id;                 // its pointerId
    PrAppPointerType type;
    bool primary;
    uint16_t buttons;           // the buttons held, as bits of MouseEvent's buttons

    // The PREVENT MOUSE EVENT flag: a canceled pointerdown suppresses the compatibility mouse events of the press,
    // until its pointerup (pointerevents4/#mapping-for-devices-that-support-hover).
    bool preventMouse;

    PrDomElement* PR_NULLABLE previous;     // the target of its last pointer event, which its boundary events leave
    PrDomElement* PR_NULLABLE downTarget;   // the target of its pointerdown, for the click of its pointerup

    // The document of the target of its last pointerdown, pointermove or pointerup
    // (pointerevents4/#dfn-active-document), or null before the first.
    PrDomDocument* PR_NULLABLE activeDocument;

    // The capture target in force (pointerevents4/#dfn-pointer-capture-target-override): an element, the element's
    // former document after the element is removed, or null.
    PrDomNode* PR_NULLABLE captureTarget;

    // The pending capture target (pointerevents4/#dfn-pending-pointer-capture-target-override), or null.
    PrDomElement* PR_NULLABLE pending;
};

// Returns the page of the top-level traversable of `window`, which owns its active pointers, or null if no page shows
// that traversable's window.
PrHtmlPage* PR_NULLABLE htmlPointerTraversable(PrHtmlWindow* window);

// Returns the active pointer `id` of the top-level traversable `page`, or null if none is active. The pointer is valid
// until the traversable's pointers change.
HtmlPointer* PR_NULLABLE htmlPointerFind(PrHtmlPage* page, int32_t id);

// Returns the active pointer `id` of the top-level traversable `page`. If it was inactive, it is activated from the
// host's pointer `hostId` of `type`, with no buttons and no capture. The host's only mouse is primary, whatever
// `primary` says.
HtmlPointer* htmlPointerActivate(PrHtmlPage* page, int32_t id, uint32_t hostId, PrAppPointerType type, bool primary);

// Makes the pointer `id` of the top-level traversable `page` inactive, releasing what it holds.
void htmlPointerRemove(PrHtmlPage* page, int32_t id);

// Set the pointer's nodes, holding the new ones and releasing the old.
void htmlPointerSetPrevious(HtmlPointer* pointer, PrDomElement* PR_NULLABLE element);
void htmlPointerSetDownTarget(HtmlPointer* pointer, PrDomElement* PR_NULLABLE element);
void htmlPointerSetActiveDocument(HtmlPointer* pointer, PrDomDocument* document);
void htmlPointerSetPending(HtmlPointer* pointer, PrDomElement* PR_NULLABLE element);
void htmlPointerSetCaptureTarget(HtmlPointer* pointer, PrDomNode* PR_NULLABLE node);

// Makes every active pointer of the top-level traversable `page` inactive.
void htmlPointersReset(PrHtmlPage* page);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
