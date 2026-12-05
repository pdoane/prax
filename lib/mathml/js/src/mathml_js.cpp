// MathML's elements in lib/js (pr/mathml_js.h).

#include "pr/mathml_js.h"

#include "pr/dom_js_binding.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/mathml.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

namespace {

// The binding's classes, which derive from the DOM's (jsDerivedClass).
constexpr PrJsHostClass kElementClass = jsDerivedClass(kDomJsElementClass, &kDomJsElementClass, "MathMLElement");
constexpr PrJsHostClass kAnchorClass = jsDerivedClass(kElementClass, &kElementClass, "MathMLAnchorElement");

// The class of a MathML element's wrapper.
const PrJsHostClass* PR_NULLABLE classify(void* PR_NULLABLE, PrDomEventTarget* target, const PrJsHostClass*) {
    if (prMathMlAnchorElementQuery(target) != nullptr)
        return &kAnchorClass;
    return prMathMlElementQuery(target) != nullptr ? &kElementClass : nullptr;
}

} // namespace

} // namespace pr_impl

using namespace pr_impl;

void prMathMlJsDefine(PrDomJs* dom) {
    PrJsRealm* realm = prDomJsRealm(dom);
    const PrJsClassDesc classes[] = {
        {.name = "MathMLElement", .parent = "Element", .hostClass = &kElementClass},
        {.name = "MathMLAnchorElement", .parent = "MathMLElement", .hostClass = &kAnchorClass},
    };
    for (const PrJsClassDesc& desc : classes)
        prJsRealmDefineClass(realm, &desc, nullptr);
    prDomJsAddTargetClassifier(dom, classify, nullptr);
}

PR_ASSUME_NONNULL_END
