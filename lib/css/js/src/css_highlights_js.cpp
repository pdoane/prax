// The custom highlights of CSS in lib/js (css_highlights_js.h). A highlight is a setlike and a registry a maplike,
// whose wrappers keep their backing set and map (webidl/#dfn-set-entries), which hold the wrappers of a highlight's
// ranges and of the highlights that a registry names. A registry names its highlights without holding them, so its
// backing map holds them for script. A wrapper with a backing set or map holds state, so a registry's lives as long as
// its document, as do the highlights that it names.

#include "css/js/src/css_highlights_js.h"

#include "pr/count_of.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/js_binding.h"
#include "pr/raw_array.h"
#include "pr/webidl_js_binding.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal value of a highlight's and a registry's wrapper: its backing set or map.
constexpr uint32_t kInternalBacking = 0;

PrCssJs* bindingOf(void* PR_NULLABLE context) {
    return static_cast<PrCssJs*>(context);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

// ---------------------------------------------------------------------------------------------------------------------
// Highlight (css-highlight-api-1/#highlight), a setlike<AbstractRange>

PrCssHighlight* highlightOf(void* handle) {
    return static_cast<PrCssHighlight*>(handle);
}

constexpr PrJsHostClass kHighlightClass = {
    .name = "Highlight",
    .retainFn = [](void* handle) { prCssHighlightRetain(highlightOf(handle)); },
    .releaseFn = [](void* handle) { prCssHighlightRelease(highlightOf(handle)); },
};

// The highlight's backing set, which holds the wrappers of its ranges.
PrJsObject* highlightSync(PrCssJs* binding, PrJsObject* wrapper, PrCssHighlight* highlight) {
    PrJsObject* backing = jsBacking(wrapper, kInternalBacking, false);
    RawArray<PrJsValue> ranges = {};
    for (uint32_t i = 0; i < prCssHighlightSize(highlight); ++i)
        ranges.push(prJsObjectValue(prDomJsWrapRange(binding->dom, prCssHighlightAt(highlight, i))));
    prJsCollectionAssign(backing, ranges.data, nullptr, ranges.count);
    ranges.reset();
    return backing;
}

PrJsObject* PR_NULLABLE highlightBacking(void* PR_NULLABLE context, PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kHighlightClass);
    if (handle == nullptr)
        return nullptr;
    return highlightSync(bindingOf(context), prJsCallThisWrapper(call), highlightOf(handle));
}

PrCssHighlight* PR_NULLABLE thisHighlight(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kHighlightClass);
    return handle != nullptr ? highlightOf(handle) : nullptr;
}

// An AbstractRange argument. Throws a TypeError for anything else.
PrDomRange* PR_NULLABLE rangeArgument(PrJsRealm* realm, PrJsValue value) {
    PrDomRange* range = static_cast<PrDomRange*>(prJsValueHandle(value, &kDomJsAbstractRangeClass));
    if (range == nullptr)
        typeError(realm, "Expected an AbstractRange");
    return range;
}

// css-highlight-api-1/#dom-highlight-highlight: Highlight(...initialRanges).
bool highlightConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrJsRealm* realm = prJsCallRealm(call);
    if (!prJsCallIsConstruct(call))
        return typeError(realm, "Highlight's constructor must be called with new");
    for (uint32_t i = 0; i < prJsCallArgCount(call); ++i) {
        if (rangeArgument(realm, prJsCallArg(call, i)) == nullptr)
            return false;
    }
    PrCssHighlight* highlight = prCssHighlightCreate();
    for (uint32_t i = 0; i < prJsCallArgCount(call); ++i)
        prCssHighlightAdd(highlight, rangeArgument(realm, prJsCallArg(call, i)));
    PrJsObject* wrapper = prJsWrap(realm, &kHighlightClass, highlight);
    prCssHighlightRelease(highlight);
    highlightSync(binding, wrapper, highlight);
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

bool highlightAdd(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssHighlight* highlight = thisHighlight(call);
    PrDomRange* range = highlight != nullptr ? rangeArgument(prJsCallRealm(call), prJsCallArg(call, 0)) : nullptr;
    if (range == nullptr)
        return false;
    prCssHighlightAdd(highlight, range);
    highlightSync(bindingOf(context), prJsCallThisWrapper(call), highlight);
    return prJsCallReturn(call, prJsCallThis(call));
}

bool highlightDelete(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssHighlight* highlight = thisHighlight(call);
    PrDomRange* range = highlight != nullptr ? rangeArgument(prJsCallRealm(call), prJsCallArg(call, 0)) : nullptr;
    if (range == nullptr)
        return false;
    bool deleted = prCssHighlightDelete(highlight, range);
    highlightSync(bindingOf(context), prJsCallThisWrapper(call), highlight);
    return prJsCallReturn(call, prJsBool(deleted));
}

bool highlightHas(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlight* highlight = thisHighlight(call);
    PrDomRange* range = highlight != nullptr ? rangeArgument(prJsCallRealm(call), prJsCallArg(call, 0)) : nullptr;
    return range != nullptr && prJsCallReturn(call, prJsBool(prCssHighlightHas(highlight, range)));
}

bool highlightClear(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssHighlight* highlight = thisHighlight(call);
    if (highlight == nullptr)
        return false;
    prCssHighlightClear(highlight);
    highlightSync(bindingOf(context), prJsCallThisWrapper(call), highlight);
    return true;
}

bool highlightPriority(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlight* highlight = thisHighlight(call);
    return highlight != nullptr && prJsCallReturn(call, prJsNumber(prCssHighlightPriority(highlight)));
}

bool highlightSetPriority(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlight* highlight = thisHighlight(call);
    double priority = 0;
    if (highlight == nullptr || !webIdlJsToInteger(prJsCallRealm(call), prJsCallArg(call, 0), 32, true, &priority))
        return false;
    prCssHighlightSetPriority(highlight, int32_t(priority));
    return true;
}

// css-highlight-api-1/#enumdef-highlighttype, by PrCssHighlightType.
constexpr PrStringView kHighlightTypes[] = {"highlight", "spelling-error", "grammar-error"};

bool highlightType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlight* highlight = thisHighlight(call);
    return highlight != nullptr && prJsCallReturn(call,
        prJsString(prJsRealmHeap(prJsCallRealm(call)), kHighlightTypes[prCssHighlightType(highlight)]));
}

// A value that is not a HighlightType leaves the type as it is (webidl/#js-enumeration, as an attribute's setter
// converts one).
bool highlightSetType(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlight* highlight = thisHighlight(call);
    PrStringView type = {};
    if (highlight == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &type))
        return false;
    for (uint32_t i = 0; i < countOf(kHighlightTypes); ++i) {
        if (type == kHighlightTypes[i])
            prCssHighlightSetType(highlight, PrCssHighlightType(i));
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------------
// HighlightRegistry (css-highlight-api-1/#highlight-registry), a maplike<DOMString, Highlight>

PrCssHighlightRegistry* registryOf(void* handle) {
    return static_cast<PrCssHighlightRegistry*>(handle);
}

PrDomNode* registryDocument(void* handle) {
    return prDomDocumentAsNode(prCssHighlightRegistryDocument(registryOf(handle)));
}

// A reference to a registry is one to its document, by whose tree it lives.
constexpr PrJsHostClass kRegistryClass = {
    .name = "HighlightRegistry",
    .retainFn = [](void* handle) { prDomNodeRetain(registryDocument(handle)); },
    .releaseFn = [](void* handle) { prDomNodeRelease(registryDocument(handle)); },
    .rootFn = [](void* handle) { return prDomJsNodeRoot(registryDocument(handle)); },
};

// The registry's backing map, from the names to the wrappers of the highlights that they name.
PrJsObject* registrySync(PrJsRealm* realm, PrJsObject* wrapper, PrCssHighlightRegistry* registry) {
    PrJsObject* backing = jsBacking(wrapper, kInternalBacking, true);
    RawArray<PrJsValue> names = {};
    RawArray<PrJsValue> highlights = {};
    for (uint32_t i = 0; i < prCssHighlightRegistrySize(registry); ++i) {
        names.push(prJsString(prJsRealmHeap(realm), prCssHighlightRegistryNameAt(registry, i)));
        highlights.push(prJsObjectValue(prJsWrap(realm, &kHighlightClass, prCssHighlightRegistryAt(registry, i))));
    }
    prJsCollectionAssign(backing, names.data, highlights.data, names.count);
    names.reset();
    highlights.reset();
    return backing;
}

PrJsObject* PR_NULLABLE registryBacking(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    void* handle = prJsCallThisHandle(call, &kRegistryClass);
    if (handle == nullptr)
        return nullptr;
    return registrySync(prJsCallRealm(call), prJsCallThisWrapper(call), registryOf(handle));
}

PrCssHighlightRegistry* PR_NULLABLE thisRegistry(PrJsCall* call) {
    void* handle = prJsCallThisHandle(call, &kRegistryClass);
    return handle != nullptr ? registryOf(handle) : nullptr;
}

bool registryGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssHighlightRegistry* registry = thisRegistry(call);
    PrStringView name = {};
    if (registry == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &name))
        return false;
    PrCssHighlight* highlight = prCssHighlightRegistryGet(registry, name);
    if (highlight == nullptr)
        return prJsCallReturn(call, prJsUndefined());
    return prJsCallReturn(call, prJsObjectValue(prJsWrap(realm, &kHighlightClass, highlight)));
}

bool registryHas(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlightRegistry* registry = thisRegistry(call);
    PrStringView name = {};
    if (registry == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    return prJsCallReturn(call, prJsBool(prCssHighlightRegistryGet(registry, name) != nullptr));
}

bool registrySet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssHighlightRegistry* registry = thisRegistry(call);
    PrStringView name = {};
    if (registry == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &name))
        return false;
    void* highlight = prJsValueHandle(prJsCallArg(call, 1), &kHighlightClass);
    if (highlight == nullptr)
        return typeError(realm, "Expected a Highlight");
    prCssHighlightRegistrySet(registry, name, highlightOf(highlight));
    registrySync(realm, prJsCallThisWrapper(call), registry);
    return prJsCallReturn(call, prJsCallThis(call));
}

bool registryDelete(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrJsRealm* realm = prJsCallRealm(call);
    PrCssHighlightRegistry* registry = thisRegistry(call);
    PrStringView name = {};
    if (registry == nullptr || !prJsValueToString(realm, prJsCallArg(call, 0), &name))
        return false;
    bool deleted = prCssHighlightRegistryDelete(registry, name);
    registrySync(realm, prJsCallThisWrapper(call), registry);
    return prJsCallReturn(call, prJsBool(deleted));
}

bool registryClear(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrCssHighlightRegistry* registry = thisRegistry(call);
    if (registry == nullptr)
        return false;
    prCssHighlightRegistryClear(registry);
    registrySync(prJsCallRealm(call), prJsCallThisWrapper(call), registry);
    return true;
}

// css-highlight-api-1/#dom-css-highlights: the registry of the global's document.
bool cssHighlights(void* PR_NULLABLE context, PrJsCall* call) {
    PrCssJs* binding = bindingOf(context);
    PrDomDocument* document = prDomJsGlobalDocument(binding->dom);
    if (document == nullptr)
        return typeError(prJsCallRealm(call), "The global has no document");
    return prJsCallReturn(call,
        prJsObjectValue(prJsWrap(binding->realm, &kRegistryClass, prCssDocumentHighlights(document))));
}

// ---------------------------------------------------------------------------------------------------------------------
// Classes

constexpr PrJsMember kHighlightMembers[] = {
    jsAttribute("priority", highlightPriority, highlightSetPriority),
    jsAttribute("type", highlightType, highlightSetType),
    jsOperation("has", 1, highlightHas),
    jsOperation("add", 1, highlightAdd),
    jsOperation("delete", 1, highlightDelete),
    jsOperation("clear", 0, highlightClear),
};

constexpr PrJsMember kRegistryMembers[] = {
    jsOperation("get", 1, registryGet),
    jsOperation("has", 1, registryHas),
    jsOperation("set", 2, registrySet),
    jsOperation("delete", 1, registryDelete),
    jsOperation("clear", 0, registryClear),
};

constexpr PrJsMember kCssMembers[] = {jsAttribute("highlights", cssHighlights)};

constexpr PrJsClassDesc kInterfaces[] = {
    {
        .name = "Highlight",
        .hostClass = &kHighlightClass,
        .constructor = highlightConstruct,
        .members = kHighlightMembers,
        .memberCount = countOf(kHighlightMembers),
    },
    {
        .name = "HighlightRegistry",
        .hostClass = &kRegistryClass,
        .members = kRegistryMembers,
        .memberCount = countOf(kRegistryMembers),
    },
};

} // namespace

void cssJsDefineHighlights(PrCssJs* binding, PrJsObject* css) {
    for (const PrJsClassDesc& interface : kInterfaces)
        prJsRealmDefineClass(binding->realm, &interface, binding);
    jsExtendCollection<highlightBacking>(binding->realm, "Highlight", false, binding);
    jsExtendCollection<registryBacking>(binding->realm, "HighlightRegistry", true, binding);
    prJsObjectDefineMembers(binding->realm, css, kCssMembers, countOf(kCssMembers), binding);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
