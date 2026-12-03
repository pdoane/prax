// Pointer capture: an element takes the events of a pointer that is down, wherever the pointer goes.
//
// pointerevents4 - https://w3c.github.io/pointerevents/
//
// The active pointers belong to the top-level traversable of the element's document, and outlive its documents. The
// view that receives the host's input registers them (prHtmlViewEvent).

#pragma once

#include "pr/base.h"
#include "pr/dom.h"
#include "pr/status.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Sets the pending capture of the active pointer `pointerId` to `element` (pointerevents4/#setting-pointer-capture).
// The capture takes effect at the pointer's next event. Returns PrStatus_NotFound if no pointer with that id is active,
// and PrStatus_InvalidState if the element is not connected. Does nothing if the pointer has no button down or its
// events go to a document other than the element's.
PrStatus prHtmlElementSetPointerCapture(PrDomElement* element, int32_t pointerId);

// Clears the pending capture of the active pointer `pointerId` if it is `element`
// (pointerevents4/#releasing-pointer-capture). Returns PrStatus_NotFound if no pointer with that id is active.
PrStatus prHtmlElementReleasePointerCapture(PrDomElement* element, int32_t pointerId);

// Returns true if the pending capture of the active pointer `pointerId` is `element`
// (pointerevents4/#dom-element-haspointercapture).
bool prHtmlElementHasPointerCapture(PrDomElement* element, int32_t pointerId);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
