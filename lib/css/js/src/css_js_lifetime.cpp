// The lifetimes of the CSSOM's objects in lib/js: the roots that sheets and rules live by, and the handles of the
// objects that another object owns.

#include "css/js/src/css_js_lifetime.h"

#include "pr/alloc.h"
#include "pr/js_binding.h"
#include "pr/memory.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The key of the binding among its realm's data (prJsRealmSetData).
constexpr char kRealmKey = 0;
constexpr char kHeapKey = 0;

} // namespace

// The root of a sheet: its owner node's tree, through the sheets and rules that import it, or the outermost sheet.
PrJsOpaqueRoot cssJsSheetRoot(void* handle) {
    PrCssStyleSheet* sheet = static_cast<PrCssStyleSheet*>(handle);
    for (;;) {
        PrCssStyleSheet* parent = prCssStyleSheetParentStyleSheet(sheet);
        if (parent == nullptr)
            break;
        sheet = parent;
    }
    if (PrDomNode* owner = prCssStyleSheetOwnerNode(sheet))
        return prDomJsNodeRoot(owner);
    return {.identity = sheet, .kind = nullptr};
}

// The root of a rule: its sheet's, or the outermost rule's once it is in no sheet.
PrJsOpaqueRoot cssJsRuleRoot(void* handle) {
    PrCssRule* rule = static_cast<PrCssRule*>(handle);
    for (;;) {
        if (PrCssStyleSheet* sheet = prCssRuleParentStyleSheet(rule))
            return cssJsSheetRoot(sheet);
        PrCssRule* parent = prCssRuleParentRule(rule);
        if (parent == nullptr)
            return {.identity = rule, .kind = nullptr};
        rule = parent;
    }
}

CssJsOwned* cssJsOwnedOf(void* handle) {
    return static_cast<CssJsOwned*>(handle);
}

void cssJsOwnedRelease(void* handle) {
    CssJsOwned* owned = cssJsOwnedOf(handle);
    switch (owned->ownerKind) {
        case CssJsOwnerKind_Sheet:
            prCssStyleSheetRelease(static_cast<PrCssStyleSheet*>(owned->owner));
            break;
        case CssJsOwnerKind_Rule:
            prCssRuleRelease(static_cast<PrCssRule*>(owned->owner));
            break;
        default:
            prDomNodeRelease(static_cast<PrDomNode*>(owned->owner));
            break;
    }
    prMemoryFree(owned);
}

PrJsOpaqueRoot cssJsOwnedRoot(void* handle) {
    CssJsOwned* owned = cssJsOwnedOf(handle);
    switch (owned->ownerKind) {
        case CssJsOwnerKind_Sheet:
            return cssJsSheetRoot(owned->owner);
        case CssJsOwnerKind_Rule:
            return cssJsRuleRoot(owned->owner);
        default:
            return prDomJsNodeRoot(static_cast<PrDomNode*>(owned->owner));
    }
}

void cssJsBindingAttach(PrCssJs* binding) {
    // The heap holds its link, which it clears as it is destroyed.
    CssJsLink* link = static_cast<CssJsLink*>(prJsHeapData(binding->heap, &kHeapKey));
    if (link == nullptr) {
        link = allocZeroed<CssJsLink>();
        *link = {.references = 1, .heap = binding->heap};
        auto clear = [](void* data) {
            CssJsLink* held = static_cast<CssJsLink*>(data);
            held->heap = nullptr;
            cssJsLinkRelease(held);
        };
        prJsHeapSetData(binding->heap, &kHeapKey, link, clear, nullptr);
    }
    binding->link = link;
    // The realm keeps the binding for cssJsDocumentBinding. The binding's owner destroys it, as it frees the realm.
    prJsRealmSetData(binding->realm, &kRealmKey, binding, [](void*) {}, nullptr);
}

PrCssJs* cssJsRealmBinding(const PrJsRealm* realm) {
    PrCssJs* binding = static_cast<PrCssJs*>(prJsRealmData(realm, &kRealmKey));
    PR_ASSERT(binding != nullptr);
    return binding;
}

PrCssJs* cssJsDocumentBinding(PrCssJs* binding, PrDomDocument* document) {
    PrJsObject* wrapper = prDomJsWrap(binding->dom, prDomDocumentAsEventTarget(document));
    PrCssJs* owner = static_cast<PrCssJs*>(prJsRealmData(prJsWrapperRealm(wrapper), &kRealmKey));
    return owner != nullptr ? owner : binding;
}

CssJsLink* cssJsLinkRetain(PrCssJs* binding) {
    ++binding->link->references;
    return binding->link;
}

void cssJsLinkRelease(void* PR_NULLABLE context) {
    CssJsLink* link = static_cast<CssJsLink*>(context);
    PR_ASSERT(link->references > 0);
    if (--link->references == 0)
        prMemoryFree(link);
}

PrJsHeap* PR_NULLABLE cssJsLinkHeap(void* PR_NULLABLE context) {
    return static_cast<CssJsLink*>(context)->heap;
}

PrJsObject* cssJsOwnedWrap(PrCssJs* binding, const PrJsHostClass* hostClass, void* object, void* owner,
        CssJsOwnerKind ownerKind) {
    CssJsOwned* owned = allocZeroed<CssJsOwned>();
    *owned = {.object = object, .owner = owner, .ownerKind = ownerKind, .binding = binding};
    switch (ownerKind) {
        case CssJsOwnerKind_Sheet:
            prCssStyleSheetRetain(static_cast<PrCssStyleSheet*>(owner));
            break;
        case CssJsOwnerKind_Rule:
            prCssRuleRetain(static_cast<PrCssRule*>(owner));
            break;
        default:
            prDomNodeRetain(static_cast<PrDomNode*>(owner));
            break;
    }
    return prJsWrap(binding->realm, hostClass, owned);
}

PrJsValue cssJsSameOwned(PrJsObject* wrapper, uint32_t internal, const PrJsHostClass* hostClass, void* object,
        void* owner, CssJsOwnerKind ownerKind) {
    return jsSameObject(wrapper, internal, [&](PrJsRealm* home) {
        return prJsObjectValue(cssJsOwnedWrap(cssJsRealmBinding(home), hostClass, object, owner, ownerKind));
    });
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
