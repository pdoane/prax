// The top layer of a document
//
// css-position-4 - https://drafts.csswg.org/css-position-4/#top-layer
//
// A document's top layer holds the elements that render above the rest of the document, the last on top. It is the one
// part of lib/dom that no DOM spec defines: css-position-4 keeps it on the document for every language. The languages
// that put elements there, such as HTML's popovers and modal dialogs, change it through these algorithms alone, or
// through the public functions over them (prDomElementAddToTopLayer). Each change is reported to the document's
// subscribers (DomDocumentHooks::topLayerChanged). An element in the top layer that is not pending removal has
// `overlay: auto`, and every other element `overlay: none`, which no author declaration changes. An element pending
// removal stays rendered in the top layer while its overlay is auto, as an overlay transition keeps it, until the
// rendering update processes the removals (css-position-4/#process-top-layer-removals). An element that leaves the
// document leaves the top layer at once, among its removing steps.

#pragma once

#include "dom/src/dom_node.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if the document's top layer contains the element, pending removal or not.
bool domTopLayerContains(const PrDomElement* element);

// Returns true if the element is in the top layer and not pending removal (css-position-4/#in-the-top-layer).
bool domInTopLayer(const PrDomElement* element);

// Adds the element to the top of its document's top layer (css-position-4/#add-an-element-to-the-top-layer). An element
// that the top layer contains is pending removal, and moves to the top.
void domTopLayerAdd(PrDomElement* element);

// Requests the element's removal from the top layer
// (css-position-4/#request-an-element-to-be-removed-from-the-top-layer). Does nothing if the top layer does not contain
// it or its removal is already pending.
void domTopLayerRequestRemoval(PrDomElement* element);

// Removes the element from the top layer and from the pending removals at once
// (css-position-4/#remove-an-element-from-the-top-layer-immediately). Does nothing if the top layer does not contain
// it.
void domTopLayerRemoveImmediately(PrDomElement* element);

// Returns the modal dialog that blocks the document (html/#blocked-by-a-modal-dialog): the topmost dialog of its top
// layer whose is modal flag is set, or null.
const PrDomElement* PR_NULLABLE domModalBlocker(const PrDomDocument* document);

// Returns true if `node` is inert because the modal dialog `blocker`, which may be null, blocks its document: it is
// neither the dialog nor in its flat subtree (html/#blocked-by-a-modal-dialog).
bool domBlockedBy(const PrDomElement* PR_NULLABLE blocker, const PrDomNode* node);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
