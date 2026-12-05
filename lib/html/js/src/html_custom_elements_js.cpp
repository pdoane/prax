// Custom elements in lib/js (html_custom_elements_js.h). The window's registry keeps the definitions and does their
// steps. The realm is its host: the registry's object keeps each definition's script values, its constructor, its
// prototype and its callbacks, in an array by the definition's index, and the promises of whenDefined() by name.
//
// html - https://html.spec.whatwg.org/multipage/custom-elements.html

#include "html/js/src/html_custom_elements_js.h"

#include "pr/alloc.h"
#include "pr/count_of.h"
#include "pr/dom_js.h"
#include "pr/dom_js_binding.h"
#include "pr/html_custom_elements.h"
#include "pr/js_binding.h"
#include "pr/js_class.h"
#include "pr/memory.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"
#include "pr/string_array.h"
#include "pr/webidl_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

// The internal values of the registry's object: its definitions' values, and whenDefined()'s promises.
constexpr uint32_t kInternalDefinitions = 0;
constexpr uint32_t kInternalPromises = 1;

// The internal value of an ElementInternals: its CustomStateSet ([SameObject]), and of a CustomStateSet: its backing
// set, which mirrors the element's states.
constexpr uint32_t kInternalStates = 0;
constexpr uint32_t kInternalBacking = 0;

// The names of the lifecycle callbacks, by PrDomCustomCallback, and of a form-associated element's.
constexpr PrStringView kCallbackNames[] = {
    "connectedCallback", "disconnectedCallback", "adoptedCallback", "attributeChangedCallback",
};
constexpr PrStringView kFormCallbackNames[] = {
    "formAssociatedCallback", "formResetCallback", "formDisabledCallback", "formStateRestoreCallback",
};

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

bool typeError(PrJsRealm* realm, PrStringView message) {
    return prJsThrowError(realm, PrJsErrorKind_TypeError, message);
}

// ---------------------------------------------------------------------------------------------------------------------
// Views

// The registry's object is a view of its window, and ElementInternals and CustomStateSet are views of an element. Each
// lives by what it views.
struct WindowView {
    PrHtmlWindow* window;
};

struct ElementView {
    PrDomElement* element;
};

void windowViewRelease(void* handle) {
    prDomEventTargetRelease(prHtmlWindowAsEventTarget(static_cast<WindowView*>(handle)->window));
    prMemoryFree(handle);
}

PrJsOpaqueRoot windowViewRoot(void* handle) {
    PrHtmlWindow* window = static_cast<WindowView*>(handle)->window;
    return prDomJsTargetRoot(prHtmlWindowAsEventTarget(window));
}

void elementViewRelease(void* handle) {
    prDomNodeRelease(prDomElementAsNode(static_cast<ElementView*>(handle)->element));
    prMemoryFree(handle);
}

PrJsOpaqueRoot elementViewRoot(void* handle) {
    PrDomElement* element = static_cast<ElementView*>(handle)->element;
    return prDomJsTargetRoot(prDomElementAsEventTarget(element));
}

constexpr PrJsHostClass kRegistryClass = {
    .name = "CustomElementRegistry",
    .releaseFn = windowViewRelease,
    .rootFn = windowViewRoot,
};

constexpr PrJsHostClass elementViewClass(PrStringView name) {
    return {.name = name, .releaseFn = elementViewRelease, .rootFn = elementViewRoot};
}

constexpr PrJsHostClass kInternalsClass = elementViewClass("ElementInternals");
constexpr PrJsHostClass kStateSetClass = elementViewClass("CustomStateSet");

// Wraps a new view of `element`.
PrJsObject* wrapElementView(PrJsRealm* realm, const PrJsHostClass* hostClass, PrDomElement* element) {
    ElementView* view = allocZeroed<ElementView>();
    view->element = element;
    prDomNodeRetain(prDomElementAsNode(element));
    return prJsWrap(realm, hostClass, view);
}

PrDomElement* PR_NULLABLE thisViewElement(PrJsCall* call, const PrJsHostClass* hostClass) {
    void* handle = prJsCallThisHandle(call, hostClass);
    return handle != nullptr ? static_cast<ElementView*>(handle)->element : nullptr;
}

PrJsValue wrapNode(HtmlJsRealm* realm, PrDomNode* PR_NULLABLE node) {
    return node != nullptr ? prJsObjectValue(prDomJsWrap(realm->dom, prDomNodeAsEventTarget(node))) : prJsNull();
}

// ---------------------------------------------------------------------------------------------------------------------
// The registry's object

// The realm's registry object, which its global keeps, made at its first use.
PrJsObject* registryObject(HtmlJsRealm* realm) {
    PrJsObject* global = prJsRealmGlobal(realm->realm);
    PrJsValue value = prJsWrapperInternal(global, kHtmlJsWindowCustomElements);
    if (PrJsObject* object = prJsValueObject(value))
        return object;
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    WindowView* view = allocZeroed<WindowView>();
    view->window = htmlJsRealmWindow(realm);
    prDomEventTargetRetain(prHtmlWindowAsEventTarget(view->window));
    PrJsObject* object = prJsWrap(realm->realm, &kRegistryClass, view);
    prJsWrapperSetInternal(object, kInternalDefinitions, prJsObjectValue(prJsObjectCreateArray(realm->realm)));
    prJsWrapperSetInternal(object, kInternalPromises, prJsObjectValue(prJsObjectCreate(heap)));
    prJsWrapperSetInternal(global, kHtmlJsWindowCustomElements, prJsObjectValue(object));
    return object;
}

// The object that holds a definition's values.
PrJsObject* definitionValues(HtmlJsRealm* realm, const PrHtmlCustomElementDefinition* definition) {
    PrJsValue definitions = prJsWrapperInternal(registryObject(realm), kInternalDefinitions);
    PrJsValue values = prJsUndefined();
    prJsValueIndex(realm->realm, definitions, prHtmlCustomElementDefinitionIndex(definition), &values);
    return prJsValueObject(values);
}

PrJsValue definitionValue(HtmlJsRealm* realm, const PrHtmlCustomElementDefinition* definition, PrStringView name) {
    return prJsObjectOwnProperty(prJsRealmHeap(realm->realm), definitionValues(realm, definition), name);
}

// The window's registry, or null with a TypeError of `current` pending for a window whose realm no longer hosts it.
PrHtmlCustomElementRegistry* PR_NULLABLE registryOf(HtmlJsRealm* realm, PrJsRealm* current) {
    PrHtmlWindow* window = htmlJsRealmWindow(realm);
    PrHtmlCustomElementRegistry* registry = window != nullptr ? prHtmlWindowCustomElementRegistry(window) : nullptr;
    if (registry == nullptr)
        typeError(current, "The window has no custom element registry");
    return registry;
}

// ---------------------------------------------------------------------------------------------------------------------
// The registry's host

bool hostConstruct(void* PR_NULLABLE context, const PrHtmlCustomElementDefinition* definition,
        PrDomElement* PR_NULLABLE* PR_NONNULL out) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue constructed = prJsUndefined();
    bool ok = prJsConstruct(realm->realm, definitionValue(realm, definition, "constructor"), nullptr, 0,
        prJsUndefined(), &constructed);
    *out = nullptr;
    if (ok) {
        PrDomNode* node = prDomJsNodeFromValue(constructed);
        *out = node != nullptr ? prDomElementQuery(prDomNodeAsEventTarget(node)) : nullptr;
    } else {
        htmlJsReport(realm->engine, realm->realm);
    }
    prJsScopeEnd(heap, scope);
    return ok;
}

PrJsValue stringOrNull(PrJsHeap* heap, PrStringView text) {
    return text.data != nullptr ? prJsString(heap, text) : prJsNull();
}

void hostInvoke(void* PR_NULLABLE context, PrDomElement* element, const PrHtmlCustomElementDefinition* definition,
        const PrDomCustomReaction* reaction) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsValue callback = definitionValue(realm, definition, kCallbackNames[reaction->callback]);
    PrJsValue args[4] = {};
    uint32_t argc = 0;
    if (reaction->callback == PrDomCustomCallback_Adopted) {
        args[0] = wrapNode(realm, prDomDocumentAsNode(reaction->oldDocument));
        args[1] = wrapNode(realm, prDomDocumentAsNode(reaction->newDocument));
        argc = 2;
    } else if (reaction->callback == PrDomCustomCallback_AttributeChanged) {
        args[0] = stringOrNull(heap, reaction->name);
        args[1] = stringOrNull(heap, reaction->oldValue);
        args[2] = stringOrNull(heap, reaction->value);
        args[3] = stringOrNull(heap, reaction->namespaceUrl);
        argc = 4;
    }
    PrJsValue self = wrapNode(realm, prDomElementAsNode(element));
    if (prJsValueIsCallable(callback) && !prJsCall(realm->realm, callback, self, args, argc, nullptr))
        htmlJsReport(realm->engine, realm->realm);
    prJsScopeEnd(heap, scope);
}

void hostReport(void* PR_NULLABLE context, PrStringView name, PrStringView message) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    uint32_t scope = prJsScopeBegin(heap);
    if (name == "TypeError")
        typeError(realm->realm, message);
    else
        prWebIdlJsThrow(realm->realm, name, message);
    htmlJsReport(realm->engine, realm->realm);
    prJsScopeEnd(heap, scope);
}

void hostQueueMicrotask(void* PR_NULLABLE context, void (*run)(void* data), void (*drop)(void* data), void* data) {
    prJsRealmEnqueueJob(realmOf(context)->realm, run, drop, data);
}

// Resolves the promise that whenDefined() made for the definition's name, if it made one.
void hostDefined(void* PR_NULLABLE context, const PrHtmlCustomElementDefinition* definition) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    uint32_t scope = prJsScopeBegin(heap);
    PrJsObject* promises = prJsValueObject(prJsWrapperInternal(registryObject(realm), kInternalPromises));
    PrStringView name = prHtmlCustomElementDefinitionName(definition);
    if (PrJsObject* promise = prJsValueObject(prJsObjectOwnProperty(heap, promises, name))) {
        prJsPromiseResolve(realm->realm, promise, definitionValue(realm, definition, "constructor"));
        prJsObjectDefine(heap, promises, name, prJsUndefined(), PrJsAttribute_All);
    }
    prJsScopeEnd(heap, scope);
}

// ---------------------------------------------------------------------------------------------------------------------
// CustomElementRegistry (html/#customelementregistry)

// A sequence<DOMString>, whose strings it copies.
bool readStrings(PrJsRealm* realm, PrJsValue value, RawArray<PrRawString>* out) {
    struct Read {
        PrJsRealm* realm;
        RawArray<PrRawString>* out;
    } read = {.realm = realm, .out = out};
    auto item = [](void* PR_NULLABLE context, PrJsValue string) {
        Read* at = static_cast<Read*>(context);
        PrStringView text = {};
        if (!prJsValueToString(at->realm, string, &text))
            return false;
        at->out->push(prRawStringCopy(text));
        return true;
    };
    return prJsValueSequence(realm, value, item, &read);
}

// A lifecycle callback of the prototype, which is undefined or a function (webidl/#es-callback-function), which the
// definition's values keep. Writes whether it is present.
bool readCallback(PrJsRealm* realm, PrJsValue prototype, PrStringView name, PrJsObject* values, bool* present) {
    PrJsValue callback = prJsUndefined();
    if (!prJsValueProperty(realm, prototype, name, &callback))
        return false;
    *present = !prJsValueIsUndefined(callback);
    if (*present && !prJsValueIsCallable(callback))
        return typeError(realm, "A custom element's callback must be a function");
    prJsObjectDefine(prJsRealmHeap(realm), values, name, callback, PrJsAttribute_All);
    return true;
}

// The steps of define() that read the constructor's members (html/#dom-customelementregistry-define), into `desc` and
// the definition's values.
bool readDefinition(PrJsRealm* realm, PrJsValue constructor, PrJsObject* values, PrHtmlCustomElementDesc* desc,
        RawArray<PrRawString>* observed) {
    PrJsValue prototype = prJsUndefined();
    if (!prJsValueProperty(realm, constructor, "prototype", &prototype))
        return false;
    if (prJsValueObject(prototype) == nullptr)
        return typeError(realm, "A custom element's constructor's prototype must be an object");
    PrJsHeap* heap = prJsRealmHeap(realm);
    prJsObjectDefine(heap, values, "constructor", constructor, PrJsAttribute_All);
    prJsObjectDefine(heap, values, "prototype", prototype, PrJsAttribute_All);
    for (uint32_t i = 0; i < countOf(kCallbackNames); ++i) {
        bool present = false;
        if (!readCallback(realm, prototype, kCallbackNames[i], values, &present))
            return false;
        if (present)
            desc->callbacks |= PrHtmlCustomCallbacks(1u << i);
    }
    PrJsValue value = prJsUndefined();
    if ((desc->callbacks & (1u << PrDomCustomCallback_AttributeChanged)) != 0) {
        if (!prJsValueProperty(realm, constructor, "observedAttributes", &value) ||
                (!prJsValueIsUndefined(value) && !readStrings(realm, value, observed)))
            return false;
    }
    RawArray<PrRawString> disabled = {};
    bool ok = prJsValueProperty(realm, constructor, "disabledFeatures", &value) &&
        (prJsValueIsUndefined(value) || readStrings(realm, value, &disabled));
    for (uint32_t i = 0; i < disabled.count; ++i) {
        desc->disableInternals |= prRawStringView(&disabled.data[i]) == "internals";
        desc->disableShadow |= prRawStringView(&disabled.data[i]) == "shadow";
    }
    stringsReset(&disabled);
    if (!ok || !prJsValueProperty(realm, constructor, "formAssociated", &value))
        return false;
    desc->formAssociated = prJsValueToBoolean(value);
    for (uint32_t i = 0; desc->formAssociated && i < countOf(kFormCallbackNames); ++i) {
        bool present = false;
        if (!readCallback(realm, prototype, kFormCallbackNames[i], values, &present))
            return false;
    }
    return true;
}

// Throws the DOMException that a status of the registry stands for.
bool throwStatus(PrJsRealm* realm, PrStatus status) {
    return prWebIdlJsThrow(realm, status == PrStatus_Syntax ? "SyntaxError" : "NotSupportedError", "");
}

// The engine's realm of the registry that the call's this is, whose window's registry the call acts on, whichever
// realm's method it is, or null with a TypeError thrown for a this that is no registry.
HtmlJsRealm* PR_NULLABLE thisRegistryRealm(PrJsCall* call) {
    if (prJsCallThisHandle(call, &kRegistryClass) == nullptr)
        return nullptr;
    return htmlJsThisRealm(call);
}

// define(name, constructor, options) (html/#dom-customelementregistry-define).
bool registryDefine(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    HtmlJsRealm* realm = thisRegistryRealm(call);
    if (realm == nullptr)
        return false;
    // The current realm converts the arguments and throws, whatever the registry's
    // (webidl/#dfn-create-operation-function).
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrStringView name = {};
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &name))
        return false;
    PrJsValue constructor = prJsCallArg(call, 1);
    if (!prJsValueIsConstructor(constructor))
        return typeError(jsRealm, "A custom element's constructor must be a constructor");
    // ElementDefinitionOptions, whose extends names a customized built-in element.
    PrJsValue options = prJsCallArg(call, 2);
    bool extends = false;
    if (!prJsValueIsUndefined(options) && !prJsValueIsNull(options)) {
        if (prJsValueObject(options) == nullptr)
            return typeError(jsRealm, "ElementDefinitionOptions must be a dictionary");
        PrJsValue value = prJsUndefined();
        PrStringView text = {};
        if (!prJsValueProperty(jsRealm, options, "extends", &value) ||
                (!prJsValueIsUndefined(value) && !prJsValueToString(jsRealm, value, &text)))
            return false;
        extends = !prJsValueIsUndefined(value);
    }
    PrHtmlCustomElementRegistry* registry = registryOf(realm, jsRealm);
    if (registry == nullptr)
        return false;
    PrStatus status = prHtmlCustomElementRegistryDefineBegin(registry, name, prJsValueObject(constructor), extends);
    if (status != PrStatus_Ok)
        return throwStatus(jsRealm, status);
    PrJsObject* values = prJsObjectCreate(prJsRealmHeap(jsRealm));
    RawArray<PrRawString> observed = {};
    PrHtmlCustomElementDesc desc = {.name = name, .constructor = prJsValueObject(constructor)};
    bool ok = readDefinition(jsRealm, constructor, values, &desc, &observed);
    RawArray<PrStringView> views = {};
    for (uint32_t i = 0; i < observed.count; ++i)
        views.push(prRawStringView(&observed.data[i]));
    desc.observedAttributes = views.data;
    desc.observedAttributeCount = views.count;
    if (ok) {
        // The values go in before the definition, whose candidates and whenDefined() find them.
        PrJsObject* definitions = prJsValueObject(prJsWrapperInternal(registryObject(realm), kInternalDefinitions));
        prJsArrayPush(definitions, prJsObjectValue(values));
    }
    prHtmlCustomElementRegistryDefineEnd(registry, ok ? &desc : nullptr);
    views.reset();
    stringsReset(&observed);
    return ok;
}

// get(name) (html/#dom-customelementregistry-get).
bool registryGet(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    HtmlJsRealm* realm = thisRegistryRealm(call);
    PrStringView name = {};
    if (realm == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &name))
        return false;
    PrHtmlCustomElementRegistry* registry = registryOf(realm, prJsCallRealm(call));
    if (registry == nullptr)
        return false;
    PrHtmlCustomElementDefinition* definition = prHtmlCustomElementRegistryFind(registry, name);
    return prJsCallReturn(call,
        definition != nullptr ? definitionValue(realm, definition, "constructor") : prJsUndefined());
}

// getName(constructor) (html/#dom-customelementregistry-getname).
bool registryGetName(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    HtmlJsRealm* realm = thisRegistryRealm(call);
    if (realm == nullptr)
        return false;
    PrJsValue constructor = prJsCallArg(call, 0);
    if (!prJsValueIsCallable(constructor))
        return typeError(prJsCallRealm(call), "getName() takes a constructor");
    PrHtmlCustomElementRegistry* registry = registryOf(realm, prJsCallRealm(call));
    if (registry == nullptr)
        return false;
    PrHtmlCustomElementDefinition* definition =
        prHtmlCustomElementRegistryFindConstructor(registry, prJsValueObject(constructor));
    if (definition == nullptr)
        return prJsCallReturn(call, prJsNull());
    return prJsCallReturn(call,
        prJsString(prJsRealmHeap(prJsCallRealm(call)), prHtmlCustomElementDefinitionName(definition)));
}

// whenDefined(name) (html/#dom-customelementregistry-whendefined): one promise for each name, until it is defined.
bool registryWhenDefined(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    HtmlJsRealm* realm = thisRegistryRealm(call);
    if (realm == nullptr)
        return false;
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    PrStringView name = {};
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &name))
        return false;
    PrHtmlCustomElementRegistry* registry = registryOf(realm, jsRealm);
    if (registry == nullptr)
        return false;
    if (!prDomIsValidCustomElementName(name)) {
        PrJsObject* promise = prJsObjectCreatePromise(jsRealm);
        prWebIdlJsThrow(jsRealm, "SyntaxError", "");
        prJsPromiseReject(jsRealm, promise, prJsExceptionTake(heap));
        return prJsCallReturn(call, prJsObjectValue(promise));
    }
    if (PrHtmlCustomElementDefinition* definition = prHtmlCustomElementRegistryFind(registry, name)) {
        PrJsObject* promise = prJsObjectCreatePromise(jsRealm);
        prJsPromiseResolve(jsRealm, promise, definitionValue(realm, definition, "constructor"));
        return prJsCallReturn(call, prJsObjectValue(promise));
    }
    PrJsObject* promises = prJsValueObject(prJsWrapperInternal(registryObject(realm), kInternalPromises));
    PrJsValue promise = prJsObjectOwnProperty(heap, promises, name);
    if (prJsValueIsUndefined(promise)) {
        promise = prJsObjectValue(prJsObjectCreatePromise(jsRealm));
        prJsObjectDefine(heap, promises, name, promise, PrJsAttribute_All);
    }
    return prJsCallReturn(call, promise);
}

// upgrade(root) (html/#dom-customelementregistry-upgrade).
bool registryUpgrade(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    HtmlJsRealm* realm = thisRegistryRealm(call);
    if (realm == nullptr)
        return false;
    PrDomNode* root = prDomJsNodeFromValue(prJsCallArg(call, 0));
    if (root == nullptr)
        return typeError(prJsCallRealm(call), "upgrade() takes a Node");
    prDomNodeUpgrade(root);
    return true;
}

constexpr PrJsMember kRegistryMembers[] = {
    jsOperation("define", 2, registryDefine),
    jsOperation("get", 1, registryGet),
    jsOperation("getName", 1, registryGetName),
    jsOperation("whenDefined", 1, registryWhenDefined),
    jsOperation("upgrade", 1, registryUpgrade),
};

// Window's customElements (html/#dom-window-customelements).
bool windowCustomElements(void* PR_NULLABLE context, PrJsCall* call) {
    // The window's own registry, whatever realm the getter is of.
    HtmlJsRealm* realm = htmlJsThisWindowRealm(realmOf(context), call);
    return realm != nullptr && prJsCallReturn(call, prJsObjectValue(registryObject(realm)));
}

constexpr PrJsMember kWindowMembers[] = {jsAttribute("customElements", windowCustomElements)};

// ---------------------------------------------------------------------------------------------------------------------
// ElementInternals (html/#elementinternals) and CustomStateSet (html/#customstateset)

// attachInternals() (html/#dom-attachinternals).
bool attachInternals(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    void* handle = prJsCallThisHandle(call, &realm->engine->classes[HtmlJsClass_Element]);
    PrDomElement* element = handle != nullptr ? prDomElementQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (element == nullptr)
        return false;
    PrHtmlCustomElementRegistry* registry = registryOf(realm, realm->realm);
    if (registry == nullptr)
        return false;
    if (prHtmlCustomElementRegistryAttachInternals(registry, element) != PrStatus_Ok)
        return prWebIdlJsThrow(realm->realm, "NotSupportedError", "");
    return prJsCallReturn(call, prJsObjectValue(wrapElementView(realm->realm, &kInternalsClass, element)));
}

constexpr PrJsMember kHtmlElementMembers[] = {jsOperation("attachInternals", 0, attachInternals)};

// shadowRoot (html/#dom-elementinternals-shadowroot).
bool internalsShadowRoot(void* PR_NULLABLE context, PrJsCall* call) {
    PrDomElement* element = thisViewElement(call, &kInternalsClass);
    if (element == nullptr)
        return false;
    PrDomShadowRoot* shadow = prDomElementHostedShadowRoot(element);
    return prJsCallReturn(call, wrapNode(realmOf(context), shadow != nullptr ? prDomShadowRootAsNode(shadow) : nullptr));
}

// states (html/#dom-elementinternals-states), the same object each time.
bool internalsStates(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisViewElement(call, &kInternalsClass);
    if (element == nullptr)
        return false;
    PrJsObject* internals = prJsCallThisWrapper(call);
    return prJsCallReturn(call, jsSameObject(internals, kInternalStates,
        [&](PrJsRealm* home) { return prJsObjectValue(wrapElementView(home, &kStateSetClass, element)); }));
}

// The members of a form-associated custom element's internals (html/#form-associated-custom-elements), which an element
// that is not form-associated, as no element is here, throws NotSupportedError for.
bool internalsFormMember(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    if (thisViewElement(call, &kInternalsClass) == nullptr)
        return false;
    return prWebIdlJsThrow(prJsCallRealm(call), "NotSupportedError", "The element is not form-associated");
}

constexpr PrJsMember kInternalsMembers[] = {
    jsAttribute("shadowRoot", internalsShadowRoot),
    jsOperation("setFormValue", 1, internalsFormMember),
    jsAttribute("form", internalsFormMember),
    jsOperation("setValidity", 0, internalsFormMember),
    jsAttribute("willValidate", internalsFormMember),
    jsAttribute("validity", internalsFormMember),
    jsAttribute("validationMessage", internalsFormMember),
    jsOperation("checkValidity", 0, internalsFormMember),
    jsOperation("reportValidity", 0, internalsFormMember),
    jsAttribute("labels", internalsFormMember),
    jsAttribute("states", internalsStates),
};

// Makes the set's backing set hold the element's states, in their order, as each change does, so that its iterators see
// the changes.
PrJsObject* syncStates(PrJsRealm* realm, PrJsObject* wrapper, PrDomElement* element) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* backing = jsBacking(wrapper, kInternalBacking, false);
    RawArray<PrJsValue> states = {};
    for (uint32_t i = 0; i < prDomElementCustomStateCount(element); ++i)
        states.push(prJsString(heap, prDomElementCustomState(element, i)));
    prJsCollectionAssign(backing, states.data, nullptr, states.count);
    states.reset();
    return backing;
}

PrJsObject* PR_NULLABLE stateBacking(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisViewElement(call, &kStateSetClass);
    if (element == nullptr)
        return nullptr;
    return syncStates(prJsCallRealm(call), prJsCallThisWrapper(call), element);
}

// add(value), delete(value) and has(value), which change and read the element's states, and clear().
bool stateAdd(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisViewElement(call, &kStateSetClass);
    PrStringView state = {};
    if (element == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &state))
        return false;
    prDomElementSetCustomState(element, state, true);
    syncStates(prJsCallRealm(call), prJsCallThisWrapper(call), element);
    return prJsCallReturn(call, prJsCallThis(call));
}

bool stateDelete(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisViewElement(call, &kStateSetClass);
    PrStringView state = {};
    if (element == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &state))
        return false;
    bool had = prDomElementHasCustomState(element, state);
    prDomElementSetCustomState(element, state, false);
    syncStates(prJsCallRealm(call), prJsCallThisWrapper(call), element);
    return prJsCallReturn(call, prJsBool(had));
}

bool stateHas(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisViewElement(call, &kStateSetClass);
    PrStringView state = {};
    if (element == nullptr || !prJsValueToString(prJsCallRealm(call), prJsCallArg(call, 0), &state))
        return false;
    return prJsCallReturn(call, prJsBool(prDomElementHasCustomState(element, state)));
}

bool stateClear(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    PrDomElement* element = thisViewElement(call, &kStateSetClass);
    if (element == nullptr)
        return false;
    prDomElementClearCustomStates(element);
    syncStates(prJsCallRealm(call), prJsCallThisWrapper(call), element);
    return true;
}

constexpr PrJsMember kStateSetMembers[] = {
    jsOperation("add", 1, stateAdd),
    jsOperation("delete", 1, stateDelete),
    jsOperation("has", 1, stateHas),
    jsOperation("clear", 0, stateClear),
};

} // namespace

bool htmlJsElementConstruct(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = realmOf(context);
    PrJsRealm* jsRealm = realm->realm;
    PrJsValue newTarget = prJsCallNewTarget(call);
    PrJsObject* own = prJsRealmClassConstructor(jsRealm, "HTMLElement");
    if (!prJsCallIsConstruct(call) || prJsValueObject(newTarget) == own)
        return typeError(jsRealm, "Illegal constructor");
    PrHtmlCustomElementRegistry* registry = registryOf(realm, realm->realm);
    if (registry == nullptr)
        return false;
    PrHtmlCustomElementDefinition* definition =
        prHtmlCustomElementRegistryFindConstructor(registry, prJsValueObject(newTarget));
    if (definition == nullptr)
        return typeError(jsRealm, "Illegal constructor");
    PrJsValue prototype = prJsUndefined();
    if (!prJsValueProperty(jsRealm, newTarget, "prototype", &prototype))
        return false;
    if (prJsValueObject(prototype) == nullptr)
        prototype = prJsObjectValue(prJsRealmClassPrototype(jsRealm, "HTMLElement"));
    PrDomElement* element = nullptr;
    if (prHtmlCustomElementRegistryConstruct(registry, definition, &element) != PrStatus_Ok)
        return typeError(jsRealm, "The element is already constructed");
    PrJsObject* wrapper = prDomJsWrap(realm->dom, prDomElementAsEventTarget(element));
    prJsObjectSetPrototype(prJsRealmHeap(jsRealm), wrapper, prJsValueObject(prototype));
    prDomNodeRelease(prDomElementAsNode(element));
    return prJsCallReturn(call, prJsObjectValue(wrapper));
}

void htmlJsDefineCustomElements(HtmlJsRealm* realm, PrHtmlWindow* window) {
    PrJsRealm* jsRealm = realm->realm;
    const PrJsClassDesc classes[] = {
        {
            .name = "CustomElementRegistry",
            .hostClass = &kRegistryClass,
            .members = kRegistryMembers,
            .memberCount = countOf(kRegistryMembers),
        },
        {
            .name = "ElementInternals",
            .hostClass = &kInternalsClass,
            .members = kInternalsMembers,
            .memberCount = countOf(kInternalsMembers),
        },
        {
            .name = "CustomStateSet",
            .hostClass = &kStateSetClass,
            .members = kStateSetMembers,
            .memberCount = countOf(kStateSetMembers),
        },
    };
    for (const PrJsClassDesc& desc : classes)
        prJsRealmDefineClass(jsRealm, &desc, realm);
    jsExtendCollection<stateBacking>(jsRealm, "CustomStateSet", false, realm);
    jsExtendClass(jsRealm, "Window", kWindowMembers, realm);
    jsExtendClass(jsRealm, "HTMLElement", kHtmlElementMembers, realm);
    const PrHtmlCustomElementHost host = {
        .context = realm,
        .construct = hostConstruct,
        .invoke = hostInvoke,
        .report = hostReport,
        .queueMicrotask = hostQueueMicrotask,
        .defined = hostDefined,
    };
    prHtmlWindowSetCustomElementHost(window, &host);
}

void htmlJsRealmRunReactions(HtmlJsRealm* realm, PrDomAgent* agent) {
    const PrJsHostCallScope scope = {
        .enter = [](void* PR_NULLABLE context) { prDomAgentReactionsPush(static_cast<PrDomAgent*>(context)); },
        .leave = [](void* PR_NULLABLE context) { prDomAgentReactionsPop(static_cast<PrDomAgent*>(context)); },
        .context = agent,
    };
    prJsRealmSetHostCallScope(realm->realm, &scope);
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
