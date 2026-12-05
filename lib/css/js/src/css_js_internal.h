// The types that the sources of the CSSOM's binding to lib/js share: the binding, and the handle of an object that
// another object owns, such as a declaration block that a rule or an element owns.

#pragma once

#include "pr/css.h"
#include "pr/css_js.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

// What a document's notifications reach the binding through (PrCssFontCallback, PrCssAnimationCallback): a document can
// outlive the realm whose binding it notifies, so it holds a reference to the link, which the binding clears as it is
// destroyed, and a notification that finds no binding is dropped.
struct CssJsLink {
    uint32_t references;
    PrJsHeap* PR_NULLABLE heap;
};

// The binding of one realm (pr/css_js.h).
struct PrCssJs {
    PrDomJs* dom;
    PrJsRealm* realm;
    PrJsHeap* heap;
    CssJsLink* link;
    PrCssValue* PR_NULLABLE trees[4];                   // the Typed OM's empty values, which calls reuse
    uint32_t treeCount;
};

namespace pr_impl {

// What an Owned's owner is.
enum {
    CssJsOwnerKind_Sheet,
    CssJsOwnerKind_Rule,
    CssJsOwnerKind_Node,
};
typedef uint8_t CssJsOwnerKind;

// An object without a count of its own, such as a rule list or a declaration block, together with a reference to the
// object that owns it.
struct CssJsOwned {
    void* object;               // a PrCssRuleList, PrCssStyleDeclaration, PrCssMediaList, PrCssStyleSheetList or
                                // PrCssFontFeatureValuesMap
    void* owner;
    CssJsOwnerKind ownerKind;
    PrCssJs* binding;
};

} // namespace pr_impl

PR_ASSUME_NONNULL_END
