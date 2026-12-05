// The lifetimes of the CSSOM's objects in lib/js. A sheet's and a rule's wrapper lives by the root of the sheet or
// rule, and an object that another owns, such as a declaration block that a rule or an element owns, by its owner's.

#pragma once

#include "css/js/src/css_js_internal.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The root of a sheet: its owner node's tree, through the sheets and rules that import it, or the outermost sheet. And
// the root of a rule: its sheet's, or the outermost rule's once it is in no sheet.
PrJsOpaqueRoot cssJsSheetRoot(void* handle);
PrJsOpaqueRoot cssJsRuleRoot(void* handle);

// The Owned of a handle, its release, which releases the owner, and its root, which is the owner's.
CssJsOwned* cssJsOwnedOf(void* handle);
void cssJsOwnedRelease(void* handle);
PrJsOpaqueRoot cssJsOwnedRoot(void* handle);

// Keeps the binding among its realm's data, and gives it its heap's link, as a new binding starts. The heap clears the
// link as it is destroyed, so that a document that outlives the heap notifies no script.
void cssJsBindingAttach(PrCssJs* binding);

// The binding of a realm, which every realm that has wrappers of the binding's classes has.
PrCssJs* cssJsRealmBinding(const PrJsRealm* realm);

// The binding of the document's relevant realm (html/#concept-relevant-realm), whose objects of the document's are of
// that realm: the realm of its wrapper, which this makes through `binding` if it has none.
PrCssJs* cssJsDocumentBinding(PrCssJs* binding, PrDomDocument* document);

// Takes a reference to the link of the binding's heap, for a document's callback, whose releaseFn is cssJsLinkRelease.
// A notification reaches script through the wrapper of the object it is about, in the wrapper's realm, whichever
// binding asked for it, so that it outlives the realms of the bindings that asked.
CssJsLink* cssJsLinkRetain(PrCssJs* binding);
void cssJsLinkRelease(void* PR_NULLABLE context);

// The heap that a callback's link reaches, or null once the heap is destroyed.
PrJsHeap* PR_NULLABLE cssJsLinkHeap(void* PR_NULLABLE context);

// Returns a new wrapper of `hostClass` whose handle is an Owned of `object`, with a reference to `owner`.
PrJsObject* cssJsOwnedWrap(PrCssJs* binding, const PrJsHostClass* hostClass, void* object, void* owner,
    CssJsOwnerKind ownerKind);

// The [SameObject] value that `wrapper` keeps as the internal value `internal`: a wrapper of an Owned of `object`, made
// once by cssJsOwnedWrap, of the wrapper's realm (jsSameObject).
PrJsValue cssJsSameOwned(PrJsObject* wrapper, uint32_t internal, const PrJsHostClass* hostClass, void* object,
    void* owner, CssJsOwnerKind ownerKind);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
