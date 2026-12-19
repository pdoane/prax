// The DOM's wrapper classes, and traits structs for DOM objects, for the binding toolkit (js_binding.h). Libraries such
// as CSS and HTML use them for members whose `this`, arguments or results are DOM objects, and derive their own classes
// from them. The wrappers are those that the DOM binding creates (dom_js.h).
//
// The traits need the DOM binding of a member's context. A library supplies it with a struct whose dom() function
// returns it:
//
//     struct CssDom {
//         static PrDomJs* dom(void* PR_NULLABLE context);
//     };
//     using ElementTraits = DomJsElementTraits<CssDom>;

#pragma once

#include "pr/assert.h"
#include "pr/dom.h"
#include "pr/dom_js.h"
#include "pr/js.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr {

// ---------------------------------------------------------------------------------------------------------------------
// The DOM's wrapper classes
//
// A library uses them to accept DOM objects as `this` or as arguments, and derives its own classes from them with
// jsDerivedClass, as the window's class derives from EventTarget. Each is a constant, so every realm's wrappers and
// members share it.

// EventTarget's class, which a target that is no node has.
inline constexpr PrJsHostClass kDomJsEventTargetClass = {
    .name = "EventTarget",
    .retainFn = prDomJsTargetRetain,
    .releaseFn = prDomJsTargetRelease,
    .freedFn = prDomJsTargetFreed,
    .rootFn = prDomJsTargetRoot,
    .traceFn = prDomJsTargetTrace,
    .wrapperSlotFn = prDomJsTargetWrapperSlot,
};

// The class of a node interface, whose wrappers live by their trees.
constexpr PrJsHostClass domJsNodeClass(PrStringView name, const PrJsHostClass* parent) {
    return {
        .name = name,
        .parent = parent,
        .retainFn = prDomJsTargetRetain,
        .releaseFn = prDomJsTargetRelease,
        .freedFn = prDomJsTargetFreed,
        .rootFn = prDomJsNodeTargetRoot,
        .traceFn = prDomJsTargetTrace,
        .wrapperSlotFn = prDomJsTargetWrapperSlot,
    };
}

// The node interfaces that other libraries use or derive from.
inline constexpr PrJsHostClass kDomJsNodeClass = domJsNodeClass("Node", &kDomJsEventTargetClass);
inline constexpr PrJsHostClass kDomJsDocumentClass = domJsNodeClass("Document", &kDomJsNodeClass);
inline constexpr PrJsHostClass kDomJsDocumentFragmentClass = domJsNodeClass("DocumentFragment", &kDomJsNodeClass);
inline constexpr PrJsHostClass kDomJsShadowRootClass = domJsNodeClass("ShadowRoot", &kDomJsDocumentFragmentClass);
inline constexpr PrJsHostClass kDomJsElementClass = domJsNodeClass("Element", &kDomJsNodeClass);

// Event's class, from which the events of other libraries derive.
inline constexpr PrJsHostClass kDomJsEventClass = {
    .name = "Event",
    .retainFn = prDomJsEventRetain,
    .releaseFn = prDomJsEventRelease,
    .traceFn = prDomJsEventTrace,
};

// AbstractRange's class, which Range's and StaticRange's derive from.
inline constexpr PrJsHostClass kDomJsAbstractRangeClass = {
    .name = "AbstractRange",
    .retainFn = prDomJsRangeRetain,
    .releaseFn = prDomJsRangeRelease,
    .traceFn = prDomJsRangeTrace,
};

// Selection's class. A selection lives as long as its document, which its wrappers keep alive and whose tree they live
// by. Its stringifier, which reads the rendered text, is CSS's.
inline PrDomEventTarget* domJsSelectionDocument(void* handle) {
    PrDomDocument* document = prDomSelectionDocument(static_cast<PrDomSelection*>(handle));
    return prDomNodeAsEventTarget(prDomDocumentAsNode(document));
}
inline constexpr PrJsHostClass kDomJsSelectionClass = {
    .name = "Selection",
    .retainFn = [](void* handle) { prDomEventTargetRetain(domJsSelectionDocument(handle)); },
    .releaseFn = [](void* handle) { prDomEventTargetRelease(domJsSelectionDocument(handle)); },
    .rootFn = [](void* handle) { return prDomJsNodeTargetRoot(domJsSelectionDocument(handle)); },
};

// The class of a collection's wrappers, whose named properties, where it has them, are not enumerable
// ([LegacyUnenumerableNamedProperties]).
constexpr PrJsHostClass domJsCollectionClass(PrStringView name, bool named = false) {
    return {
        .name = name,
        .retainFn = prDomJsCollectionRetain,
        .releaseFn = prDomJsCollectionRelease,
        .rootFn = prDomJsCollectionRoot,
        .indexFn = prDomJsCollectionIndexedProperty,
        .namedFn = named ? prDomJsCollectionNamedProperty : nullptr,
        .namesFn = named ? prDomJsCollectionPropertyNames : nullptr,
        .namedFlags = PrJsNamedFlag_Unenumerable,
    };
}

// HTMLCollection's and NodeList's classes, from which HTML's collections derive.
inline constexpr PrJsHostClass kDomJsHtmlCollectionClass = domJsCollectionClass("HTMLCollection", true);
inline constexpr PrJsHostClass kDomJsNodeListClass = [] {
    PrJsHostClass nodeList = domJsCollectionClass("NodeList");
    nodeList.traceFn = prDomJsNodeListTrace;
    return nodeList;
}();

// ---------------------------------------------------------------------------------------------------------------------
// Traits

// Descriptions of the DOM interfaces that DomJsTraits supports. Each one gives the C type of the interface, its wrapper
// class, a function that casts an event target to the type, and a function that casts the type to an event target.
struct DomJsNode {
    using Type = PrDomNode;
    static constexpr const PrJsHostClass* kClass = &kDomJsNodeClass;
    static PrDomNode* PR_NULLABLE query(PrDomEventTarget* target) {
        return prDomNodeQuery(target);
    }
    static PrDomEventTarget* target(PrDomNode* node) {
        return prDomNodeAsEventTarget(node);
    }
};
struct DomJsDocument {
    using Type = PrDomDocument;
    static constexpr const PrJsHostClass* kClass = &kDomJsDocumentClass;
    static PrDomDocument* PR_NULLABLE query(PrDomEventTarget* target) {
        return prDomDocumentQuery(target);
    }
    static PrDomEventTarget* target(PrDomDocument* document) {
        return prDomDocumentAsEventTarget(document);
    }
};
struct DomJsElement {
    using Type = PrDomElement;
    static constexpr const PrJsHostClass* kClass = &kDomJsElementClass;
    static PrDomElement* PR_NULLABLE query(PrDomEventTarget* target) {
        return prDomElementQuery(target);
    }
    static PrDomEventTarget* target(PrDomElement* element) {
        return prDomElementAsEventTarget(element);
    }
};
struct DomJsShadowRoot {
    using Type = PrDomShadowRoot;
    static constexpr const PrJsHostClass* kClass = &kDomJsShadowRootClass;
    static PrDomShadowRoot* PR_NULLABLE query(PrDomEventTarget* target) {
        return prDomShadowRootQuery(target);
    }
    static PrDomEventTarget* target(PrDomShadowRoot* shadow) {
        return prDomShadowRootAsEventTarget(shadow);
    }
};

// The traits struct for the objects of `Interface`, one of the descriptions above. `Binding` supplies the DOM binding.
// A null result converts to JavaScript null.
template <typename Binding, typename Interface>
struct DomJsTraits : WebIdlJsTraits {
    using Type = typename Interface::Type;
    using Native = Type* PR_NONNULL;
    static const PrJsHostClass* hostClass() {
        return Interface::kClass;
    }
    static Type* PR_NONNULL fromHandle(void* handle) {
        Type* PR_NULLABLE object = Interface::query(static_cast<PrDomEventTarget*>(handle));
        PR_ASSERT(object != nullptr);
        return object;
    }
    static PrJsValue toValue(void* PR_NULLABLE context, Type* PR_NULLABLE object) {
        if (object == nullptr)
            return prJsNull();
        return prJsObjectValue(prDomJsWrap(Binding::dom(context), Interface::target(object)));
    }
};

// A traits struct for each supported interface.
template <typename Binding>
using DomJsNodeTraits = DomJsTraits<Binding, DomJsNode>;
template <typename Binding>
using DomJsDocumentTraits = DomJsTraits<Binding, DomJsDocument>;
template <typename Binding>
using DomJsElementTraits = DomJsTraits<Binding, DomJsElement>;
template <typename Binding>
using DomJsShadowRootTraits = DomJsTraits<Binding, DomJsShadowRoot>;

} // namespace pr

PR_ASSUME_NONNULL_END
