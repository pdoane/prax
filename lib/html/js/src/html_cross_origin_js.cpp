// Cross-origin objects in lib/js (html_cross_origin_js.h). Each is a proxy of an empty object without a prototype,
// whose handler's traps hold the window's global, and implement the cross-origin [[GetOwnProperty]], [[Get]], [[Set]]
// and the rest (html/#windowproxy-getownproperty) for the realm whose script reaches them (viewerOf). Whether the
// window is cross-origin is a question of each operation, as its origin or document.domain may change, so a trap whose
// window has become same origin-domain with the viewer's forwards to the window's global, or its Location. The window's
// global keeps its one proxy, which every realm but the window's own sees once any has.
//
// html - https://html.spec.whatwg.org/multipage/

#include "html/js/src/html_cross_origin_js.h"

#include "pr/count_of.h"
#include "pr/integer.h"
#include "pr/js_binding.h"
#include "pr/webidl_js.h"

#include "html/js/src/html_message_js.h"
#include "html/js/src/html_window_js.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

using namespace pr;

namespace {

HtmlJsRealm* realmOf(void* PR_NULLABLE context) {
    return static_cast<HtmlJsRealm*>(context);
}

// The cross-origin methods, each a function of the viewing realm that performs its operation on the held window
// (html/#crossoriginpropertydescriptormap), whatever its `this`: Window's close, focus, blur and postMessage, and
// Location's replace, which navigates the window as a replacement.
template <JsName Name>
bool crossOriginMethod(void* PR_NULLABLE context, PrJsCall* call);

// A cross-origin property (html/#crossoriginproperties-(-o-)): a method, with the number of arguments that it takes, or
// an attribute, which has a cross-origin getter, a setter, or both ([[NeedsGet]] and [[NeedsSet]]).
struct Property {
    PrStringView name;
    PrJsNativeFn PR_NULLABLE method;
    uint32_t length;
    bool getter;
    bool setter;
};

constexpr Property kWindowProperties[] = {
    {"window", nullptr, 0, true, false}, {"self", nullptr, 0, true, false}, {"location", nullptr, 0, true, true},
    {"close", crossOriginMethod<"close">, 0, false, false}, {"closed", nullptr, 0, true, false},
    {"focus", crossOriginMethod<"focus">, 0, false, false}, {"blur", crossOriginMethod<"blur">, 0, false, false},
    {"frames", nullptr, 0, true, false}, {"length", nullptr, 0, true, false}, {"top", nullptr, 0, true, false},
    {"opener", nullptr, 0, true, false}, {"parent", nullptr, 0, true, false},
    {"postMessage", crossOriginMethod<"postMessage">, 1, false, false},
};

constexpr Property kLocationProperties[] = {
    {"href", nullptr, 0, false, true}, {"replace", crossOriginMethod<"replace">, 1, false, false},
};

// The key under which a cross-origin object's handler, which script never reaches, keeps the object.
constexpr PrStringView kProxyKey = "proxy";

bool securityError(PrJsRealm* realm) {
    return prWebIdlJsThrow(realm, "SecurityError", "The property of a cross-origin object cannot be reached");
}

// The realm whose script reaches a cross-origin object, which decides what the object shows: the incumbent's
// (html/#incumbent), or the realm that made the object for a call from no script of a window.
HtmlJsRealm* viewerOf(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* incumbent = htmlJsRealmOf(prJsCallIncumbentRealm(call));
    return incumbent != nullptr ? incumbent : realmOf(context);
}

// The window that a trap's held global is.
PrHtmlWindow* PR_NULLABLE heldWindow(HtmlJsRealm* realm, PrJsCall* call) {
    void* handle = prJsValueHandle(prJsCallHeld(call), &realm->engine->classes[HtmlJsClass_Window]);
    return handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
}

// An array index (ecma262/#array-index), which names a window's frame.
bool indexOf(PrStringView name, uint32_t* out) {
    if (name.size == 0 || name.size > 10 || (name.size > 1 && name.data[0] == '0'))
        return false;
    uint64_t value = 0;
    for (size_t i = 0; i < name.size; ++i) {
        if (name.data[i] < '0' || name.data[i] > '9')
            return false;
        value = value * 10 + uint64_t(name.data[i] - '0');
    }
    *out = uint32_t(value);
    return value < 0xFFFFFFFFu;
}

template <bool Location>
const Property* PR_NULLABLE propertyOf(PrStringView name) {
    const Property* properties = Location ? kLocationProperties : kWindowProperties;
    uint32_t count = Location ? countOf(kLocationProperties) : countOf(kWindowProperties);
    for (uint32_t i = 0; i < count; ++i) {
        if (properties[i].name == name)
            return &properties[i];
    }
    return nullptr;
}

// Whether a name is an array index, which names a window's frame rather than a property.
bool isIndexName(PrStringView name) {
    uint32_t index = 0;
    return indexOf(name, &index);
}

// The key that a trap receives, as a name, or false for a symbol, which no cross-origin property has.
bool keyName(PrJsCall* call, uint32_t index, PrStringView* out) {
    PrJsValue key = prJsCallArg(call, index);
    return !prJsValueIsSymbol(key) && prJsValueToString(prJsCallRealm(call), key, out);
}

// The cross-origin objects of a window for a realm, which keeps them on its own global as [global, window's object,
// Location's object] triples, those of windows that are no longer their browsing contexts' dropped when it adds one.
struct CrossOriginObjects {
    PrJsValue window;
    PrJsValue location;
};

template <bool Location>
PrJsObject* proxyOf(HtmlJsRealm* realm, PrJsValue global);

CrossOriginObjects crossOriginObjects(HtmlJsRealm* realm, PrHtmlWindow* window) {
    PrJsRealm* jsRealm = realm->realm;
    PrJsObject* holder = prJsRealmGlobal(jsRealm);
    PrJsValue global = htmlJsWindowGlobal(realm, window);
    PrJsValue entries = prJsWrapperInternal(holder, kHtmlJsWindowCrossOrigin);
    PrJsObject* kept = prJsObjectCreateArray(jsRealm);
    const PrJsHostClass* windowClass = &realm->engine->classes[HtmlJsClass_Window];
    for (uint32_t i = 0; !prJsValueIsUndefined(entries); i += 3) {
        PrJsValue entry[3] = {};
        bool read = true;
        for (uint32_t j = 0; j < 3; ++j)
            read = read && prJsValueIndex(jsRealm, entries, i + j, &entry[j]);
        if (!read || prJsValueIsUndefined(entry[0]))
            break;
        if (entry[0] == global)
            return {entry[1], entry[2]};
        void* handle = prJsValueHandle(entry[0], windowClass);
        PrHtmlWindow* held = handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
        if (held != nullptr && prHtmlBrowsingContextWindow(prHtmlWindowBrowsingContext(held)) == held) {
            for (PrJsValue value : entry)
                prJsArrayPush(kept, value);
        }
    }
    CrossOriginObjects objects = {
        .window = prJsObjectValue(proxyOf<false>(realm, global)),
        .location = prJsObjectValue(proxyOf<true>(realm, global)),
    };
    prJsArrayPush(kept, global);
    prJsArrayPush(kept, objects.window);
    prJsArrayPush(kept, objects.location);
    prJsWrapperSetInternal(holder, kHtmlJsWindowCrossOrigin, prJsObjectValue(kept));
    return objects;
}

// The value of a cross-origin property of a window or its location, or of a frame by index, as [[Get]] reads it. Writes
// false to `found` for a name that is no such property. A method is the same function at each read, which the handler
// keeps.
template <bool Location>
bool propertyValue(HtmlJsRealm* realm, PrJsCall* call, PrHtmlWindow* window, PrStringView name, PrJsValue* out, bool* found) {
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    *found = true;
    uint32_t index = 0;
    if (!Location && indexOf(name, &index)) {
        PrHtmlWindow* frame = prHtmlWindowFrame(window, index);
        *found = frame != nullptr;
        if (frame != nullptr)
            *out = htmlJsWindowValue(realm, frame);
        return true;
    }
    const Property* property = propertyOf<Location>(name);
    if (property == nullptr) {
        *found = false;
        return true;
    }
    if (property->method != nullptr) {
        PrJsObject* handler = prJsValueObject(prJsCallThis(call));
        PrJsValue method = prJsObjectOwnProperty(heap, handler, name);
        if (prJsValueIsUndefined(method)) {
            PrJsObject* function = prJsObjectCreateFunctionHolding(jsRealm, name, property->length, property->method,
                realm, prJsCallHeld(call));
            method = prJsObjectValue(function);
            prJsObjectDefine(heap, handler, name, method, 0);
        }
        *out = method;
        return true;
    }
    if (Location)
        return securityError(jsRealm);
    if (name == "window" || name == "self" || name == "frames") {
        *out = htmlJsWindowValue(realm, window);
    } else if (name == "location") {
        // The Location's object of the realm whose window's object this is, beside it.
        *out = crossOriginObjects(htmlJsRealmOf(jsRealm), window).location;
    } else if (name == "closed") {
        *out = prJsBool(prHtmlWindowIsClosed(window));
    } else if (name == "length") {
        *out = prJsNumber(prHtmlWindowLength(window));
    } else if (name == "opener") {
        *out = htmlJsBrowsingContextValue(realm, prHtmlWindowOpener(window));
    } else {
        PrHtmlWindow* parent = prHtmlWindowParent(window);
        if (name == "top") {
            while (parent != nullptr) {
                window = parent;
                parent = prHtmlWindowParent(window);
            }
        }
        *out = htmlJsWindowValue(realm, parent != nullptr ? parent : window);
    }
    return true;
}

// Whether `receiver`, of a get or a set, is the cross-origin object whose trap runs, which its handler, the trap's
// `this`, keeps (proxyOf), or the WindowProxy of the realm that made it, which presents a window's object: the receiver
// for which it stands for the window's global, or its Location. Another receiver is its own, as one that inherits from
// the object is.
template <bool Location>
bool isProxyReceiver(void* PR_NULLABLE context, PrJsCall* call, PrHtmlWindow* window, PrJsValue receiver) {
    PrJsValue proxy = prJsUndefined();
    if (!prJsValueProperty(prJsCallRealm(call), prJsCallThis(call), kProxyKey, &proxy))
        return false;
    return receiver == proxy || (!Location && receiver == htmlJsWindowValue(realmOf(context), window));
}

// A cross-origin attribute's getter, or its setter by `Set` (html/#crossorigingetownpropertyhelper-(-o,-p-)): a
// function of the viewing realm that the cross-origin object's handler keeps (accessorOf), which holds the object's
// window's global, the object, and the attribute's name. It acts for a receiver that is the object, or the WindowProxy
// that presents a window's, as the attribute's own getter or setter does for its `this`, and is that getter or setter
// of the current realm for any other receiver. A setter navigates the window, as setting its location or its location's
// href does.
template <bool Location, bool Set>
bool crossOriginAccessor(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsValue held = prJsCallHeld(call);
    PrJsValue global = prJsUndefined();
    PrJsValue object = prJsUndefined();
    PrJsValue nameValue = prJsUndefined();
    prJsValueIndex(jsRealm, held, 0, &global);
    prJsValueIndex(jsRealm, held, 1, &object);
    prJsValueIndex(jsRealm, held, 2, &nameValue);
    void* handle = prJsValueHandle(global, &realm->engine->classes[HtmlJsClass_Window]);
    PrHtmlWindow* window = handle != nullptr ? prHtmlWindowQuery(static_cast<PrDomEventTarget*>(handle)) : nullptr;
    if (window == nullptr)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the window is gone");
    PrJsValue receiver = prJsCallThis(call);
    if (receiver != object && (Location || receiver != htmlJsWindowValue(realmOf(context), window))) {
        // Any other receiver is the this of the attribute's own getter or setter, the current realm's, whose checks of
        // this it meets or not: a window's as the realm began, whatever script has since put in its place, and a
        // Location's, which script cannot replace.
        if (!Location) {
            PrJsValue accessors = prJsWrapperInternal(prJsRealmGlobal(jsRealm), kHtmlJsWindowIdlAccessors);
            PrRawString key = prRawStringCopy(Set ? "set " : "get ");
            prRawStringAppend(&key, prJsStringView(nameValue));
            PrJsValue function = prJsUndefined();
            if (prJsValueObject(accessors) != nullptr)
                function =
                    prJsObjectOwnProperty(prJsRealmHeap(jsRealm), prJsValueObject(accessors), prRawStringView(&key));
            prRawStringReset(&key);
            if (prJsValueIsCallable(function)) {
                PrJsValue argument = prJsCallArg(call, 0);
                PrJsValue result = prJsUndefined();
                if (!prJsCall(jsRealm, function, receiver, &argument, Set ? 1 : 0, &result))
                    return false;
                return prJsCallReturn(call, Set ? prJsUndefined() : result);
            }
        }
        PrJsValue holder = prJsObjectValue(prJsRealmGlobal(jsRealm));
        if (Location && !prJsValueProperty(jsRealm, holder, "location", &holder))
            return false;
        PrJsValue args[4] = {holder, nameValue, Set ? prJsCallArg(call, 0) : receiver, receiver};
        PrJsValue result = prJsUndefined();
        if (!prJsReflect(jsRealm, Set ? PrJsProxyTrap_Set : PrJsProxyTrap_Get, args, Set ? 4 : 3, &result))
            return false;
        return prJsCallReturn(call, Set ? prJsUndefined() : result);
    }
    if (Set) {
        PrStringView url = {};
        PrHtmlWindow* source = htmlJsRealmWindow(realm);
        if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &url))
            return false;
        if (source != nullptr && !htmlJsLocationStatus(jsRealm,
                prHtmlWindowSetLocation(window, source, PrUrlComponent_Href, url, PrHtmlHistoryHandling_Push)))
            return false;
        return prJsCallReturn(call, prJsUndefined());
    }
    PrJsValue value = prJsUndefined();
    bool found = false;
    return propertyValue<Location>(realm, call, window, prJsStringView(nameValue), &value, &found) &&
        prJsCallReturn(call, value);
}

// The getter, or the setter by `set`, of a cross-origin attribute of the object whose trap runs, the same function at
// each read, which its handler keeps under the attribute's name after "get " or "set ".
template <bool Location>
PrJsValue accessorOf(void* PR_NULLABLE context, PrJsCall* call, PrStringView name, bool set) {
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    PrJsObject* handler = prJsValueObject(prJsCallThis(call));
    PrRawString key = prRawStringCopy(set ? "set " : "get ");
    prRawStringAppend(&key, name);
    PrJsValue function = prJsObjectOwnProperty(heap, handler, prRawStringView(&key));
    if (prJsValueIsUndefined(function)) {
        PrJsObject* held = prJsObjectCreateArray(jsRealm);
        prJsArrayPush(held, prJsCallHeld(call));
        prJsArrayPush(held, prJsObjectOwnProperty(heap, handler, kProxyKey));
        prJsArrayPush(held, prJsString(heap, name));
        PrJsNativeFn fn = set ? crossOriginAccessor<Location, true> : crossOriginAccessor<Location, false>;
        function = prJsObjectValue(prJsObjectCreateFunctionHolding(jsRealm, prRawStringView(&key), set ? 1 : 0, fn,
            context, prJsObjectValue(held)));
        prJsObjectDefine(heap, handler, prRawStringView(&key), function, 0);
    }
    prRawStringReset(&key);
    return function;
}

// The symbols that every cross-origin object has as undefined, after "then" (html/#crossoriginpropertyfallback-(-p-)).
constexpr PrJsWellKnownSymbol kFallbackSymbols[] = {
    PrJsWellKnownSymbol_ToStringTag,
    PrJsWellKnownSymbol_HasInstance,
    PrJsWellKnownSymbol_IsConcatSpreadable,
};

// Whether a key is one that every cross-origin object has as undefined.
bool fallbackName(PrJsCall* call, uint32_t index) {
    PrJsValue key = prJsCallArg(call, index);
    PrJsHeap* heap = prJsRealmHeap(prJsCallRealm(call));
    if (prJsValueIsSymbol(key)) {
        for (PrJsWellKnownSymbol symbol : kFallbackSymbols) {
            if (key == prJsWellKnownSymbolValue(heap, symbol))
                return true;
        }
        return false;
    }
    PrStringView name = {};
    return prJsValueToString(prJsCallRealm(call), key, &name) && name == "then";
}

// get(target, key, receiver) (html/#windowproxy-get).
template <bool Location>
bool trapGet(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrHtmlWindow* window = heldWindow(realm, call);
    PrStringView name = {};
    if (window == nullptr || !keyName(call, 1, &name))
        return fallbackName(call, 1) ? prJsCallReturn(call, prJsUndefined()) : securityError(prJsCallRealm(call));
    // An attribute's value is its getter's for the receiver (html/#crossoriginget-(-o,-p,-receiver-)), which the object
    // stands in for, and which any other receiver is to the getter, with no getter a SecurityError.
    const Property* property = Location || !isIndexName(name) ? propertyOf<Location>(name) : nullptr;
    PrJsValue receiver = prJsCallArg(call, 2);
    if (property != nullptr && property->method == nullptr &&
            !isProxyReceiver<Location>(context, call, window, receiver)) {
        if (!property->getter)
            return securityError(prJsCallRealm(call));
        PrJsValue getter = accessorOf<Location>(context, call, name, false);
        PrJsValue value = prJsUndefined();
        return prJsCall(prJsCallRealm(call), getter, receiver, nullptr, 0, &value) && prJsCallReturn(call, value);
    }
    PrJsValue value = prJsUndefined();
    bool found = false;
    if (!propertyValue<Location>(realm, call, window, name, &value, &found))
        return false;
    if (found)
        return prJsCallReturn(call, value);
    return name == "then" ? prJsCallReturn(call, prJsUndefined()) : securityError(prJsCallRealm(call));
}

// set(target, key, value, receiver) (html/#windowproxy-set): a window's location, or its location's href, navigates it.
// Its setter is called with the receiver (html/#crossoriginset-(-o,-p,-v,-receiver-)), which navigates the window when
// the receiver is the object itself. The setter is a function of the current realm, so that another receiver meets the
// checks of `this` of the current realm's own setter, and fails them with its TypeError.
template <bool Location>
bool trapSet(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = heldWindow(realm, call);
    PrStringView name = {};
    if (window == nullptr || !keyName(call, 1, &name) || name != (Location ? "href" : "location"))
        return securityError(jsRealm);
    if (!isProxyReceiver<Location>(context, call, window, prJsCallArg(call, 3))) {
        PrJsValue holder = prJsObjectValue(prJsRealmGlobal(jsRealm));
        PrJsValue args[4] = {holder, prJsCallArg(call, 1), prJsCallArg(call, 2), prJsCallArg(call, 3)};
        PrJsValue done = prJsUndefined();
        if (Location && !prJsValueProperty(jsRealm, args[0], "location", &args[0]))
            return false;
        return prJsReflect(jsRealm, PrJsProxyTrap_Set, args, 4, &done) && prJsCallReturn(call, done);
    }
    PrStringView url = {};
    PrHtmlWindow* source = htmlJsRealmWindow(realm);
    if (!prJsValueToString(jsRealm, prJsCallArg(call, 2), &url))
        return false;
    if (source != nullptr && !htmlJsLocationStatus(jsRealm,
            prHtmlWindowSetLocation(window, source, PrUrlComponent_Href, url, PrHtmlHistoryHandling_Push)))
        return false;
    return prJsCallReturn(call, prJsBool(true));
}

// A property descriptor of `value`, which is never enumerable, and always configurable
// (html/#windowproxy-getownproperty).
PrJsValue descriptorOf(PrJsRealm* realm, PrJsValue value) {
    PrJsHeap* heap = prJsRealmHeap(realm);
    PrJsObject* descriptor = prJsObjectCreateInheriting(heap, nullptr);
    prJsObjectDefine(heap, descriptor, "value", value, PrJsAttribute_All);
    prJsObjectDefine(heap, descriptor, "writable", prJsBool(false), PrJsAttribute_All);
    prJsObjectDefine(heap, descriptor, "enumerable", prJsBool(false), PrJsAttribute_All);
    prJsObjectDefine(heap, descriptor, "configurable", prJsBool(true), PrJsAttribute_All);
    return prJsObjectValue(descriptor);
}

// getOwnPropertyDescriptor(target, key) (html/#windowproxy-getownproperty).
template <bool Location>
bool trapGetOwnProperty(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = heldWindow(realm, call);
    PrStringView name = {};
    PrJsValue value = prJsUndefined();
    bool found = false;
    bool named = window != nullptr && keyName(call, 1, &name);
    // An attribute's descriptor is an accessor's, of its cross-origin getter and setter, which it may lack.
    const Property* property = named && (Location || !isIndexName(name)) ? propertyOf<Location>(name) : nullptr;
    if (property != nullptr && property->method == nullptr) {
        PrJsHeap* heap = prJsRealmHeap(jsRealm);
        PrJsObject* descriptor = prJsObjectCreateInheriting(heap, nullptr);
        PrJsValue getter = property->getter ? accessorOf<Location>(context, call, name, false) : prJsUndefined();
        PrJsValue setter = property->setter ? accessorOf<Location>(context, call, name, true) : prJsUndefined();
        prJsObjectDefine(heap, descriptor, "get", getter, PrJsAttribute_All);
        prJsObjectDefine(heap, descriptor, "set", setter, PrJsAttribute_All);
        prJsObjectDefine(heap, descriptor, "enumerable", prJsBool(false), PrJsAttribute_All);
        prJsObjectDefine(heap, descriptor, "configurable", prJsBool(true), PrJsAttribute_All);
        return prJsCallReturn(call, prJsObjectValue(descriptor));
    }
    if (named && !propertyValue<Location>(realm, call, window, name, &value, &found))
        return false;
    if (found)
        return prJsCallReturn(call, descriptorOf(jsRealm, value));
    if (fallbackName(call, 1))
        return prJsCallReturn(call, descriptorOf(jsRealm, prJsUndefined()));
    return securityError(jsRealm);
}

// has(target, key): the cross-origin properties, which any other name's [[GetOwnProperty]] throws for.
template <bool Location>
bool trapHas(void* PR_NULLABLE context, PrJsCall* call) {
    if (!trapGetOwnProperty<Location>(context, call))
        return false;
    return prJsCallReturn(call, prJsBool(true));
}

// defineProperty and deleteProperty, which no cross-origin object takes (html/#windowproxy-defineownproperty).
bool trapRefuse(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return securityError(prJsCallRealm(call));
}

// ownKeys(target) (html/#crossoriginownpropertykeys-(-o-)): the frames' indices, the cross-origin properties, and the
// fallback keys.
template <bool Location>
bool trapOwnKeys(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    PrJsObject* keys = prJsObjectCreateArray(jsRealm);
    PrHtmlWindow* window = heldWindow(realm, call);
    uint32_t frames = !Location && window != nullptr ? prHtmlWindowLength(window) : 0;
    for (uint32_t i = 0; i < frames; ++i) {
        char digits[16];
        size_t size = prU64FormatDecimal(i, digits);
        prJsArrayPush(keys, prJsString(heap, PrStringView{digits, size}));
    }
    const Property* properties = Location ? kLocationProperties : kWindowProperties;
    uint32_t count = Location ? countOf(kLocationProperties) : countOf(kWindowProperties);
    for (uint32_t i = 0; i < count; ++i)
        prJsArrayPush(keys, prJsString(heap, properties[i].name));
    prJsArrayPush(keys, prJsString(heap, "then"));
    for (PrJsWellKnownSymbol symbol : kFallbackSymbols)
        prJsArrayPush(keys, prJsWellKnownSymbolValue(heap, symbol));
    return prJsCallReturn(call, prJsObjectValue(keys));
}

// getPrototypeOf, which is null, and setPrototypeOf, which takes only null (html/#windowproxy-getprototypeof).
bool trapGetPrototype(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return prJsCallReturn(call, prJsNull());
}

bool trapSetPrototype(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return prJsCallReturn(call, prJsBool(prJsValueIsNull(prJsCallArg(call, 1))));
}

// isExtensible, which is true, and preventExtensions, which fails (html/#windowproxy-preventextensions).
bool trapIsExtensible(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return prJsCallReturn(call, prJsBool(true));
}

bool trapPreventExtensions(void* PR_NULLABLE context, PrJsCall* call) {
    (void)context;
    return prJsCallReturn(call, prJsBool(false));
}

template <JsName Name>
bool crossOriginMethod(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = heldWindow(realm, call);
    PrStringView name = Name.view();
    if (window == nullptr)
        return prJsThrowError(jsRealm, PrJsErrorKind_TypeError, "the window is gone");
    if (name == "replace") {
        PrStringView url = {};
        PrHtmlWindow* source = htmlJsRealmWindow(realm);
        if (!prJsValueToString(jsRealm, prJsCallArg(call, 0), &url))
            return false;
        if (source != nullptr && !htmlJsLocationStatus(jsRealm,
                prHtmlWindowSetLocation(window, source, PrUrlComponent_Href, url, PrHtmlHistoryHandling_Replace)))
            return false;
        return prJsCallReturn(call, prJsUndefined());
    }
    if (name == "close")
        return htmlJsWindowClose(realm, call, window);
    if (name == "focus")
        return htmlJsWindowFocus(call, window);
    if (name == "blur")
        return prJsCallReturn(call, prJsUndefined());
    return htmlJsWindowPostMessage(realm, call, window);
}

// A trap of a cross-origin object: `CrossOrigin` while the viewer's window (viewerOf) is not same origin-domain with
// the held one (html/#isplatformobjectsameorigin-(-o-)), and otherwise the operation on the window's global, or its
// Location, for which the proxy stands when it is the receiver of a get or a set (isProxyReceiver). A forwarded
// property is configurable, as a proxy of an empty object reports any property.
template <PrJsProxyTrap Trap, bool Location, PrJsNativeFn CrossOrigin>
bool trap(void* PR_NULLABLE context, PrJsCall* call) {
    HtmlJsRealm* realm = viewerOf(context, call);
    PrJsRealm* jsRealm = prJsCallRealm(call);
    PrHtmlWindow* window = heldWindow(realm, call);
    PrHtmlWindow* viewer = htmlJsRealmWindow(realm);
    if (window == nullptr || viewer == nullptr || !prHtmlWindowIsSameOriginDomain(viewer, window))
        return CrossOrigin(context, call);
    PrJsValue target = prJsCallHeld(call);
    if (Location && !prJsValueProperty(jsRealm, target, "location", &target))
        return false;
    PrJsValue args[4] = {};
    uint32_t argc = prJsCallArgCount(call) < 4 ? prJsCallArgCount(call) : 4;
    for (uint32_t i = 0; i < argc; ++i)
        args[i] = prJsCallArg(call, i);
    args[0] = target;
    constexpr uint32_t kReceiver = Trap == PrJsProxyTrap_Get ? 2 : Trap == PrJsProxyTrap_Set ? 3 : 0;
    if (kReceiver != 0 && kReceiver < argc && isProxyReceiver<Location>(context, call, window, args[kReceiver]))
        args[kReceiver] = target;
    PrJsValue value = prJsUndefined();
    if (!prJsReflect(jsRealm, Trap, args, argc, &value))
        return false;
    if (Trap == PrJsProxyTrap_GetOwnPropertyDescriptor && !prJsValueIsUndefined(value))
        prJsObjectDefine(prJsRealmHeap(jsRealm), prJsValueObject(value), "configurable", prJsBool(true),
            PrJsAttribute_All);
    // Script sees a window's global only as its WindowProxy.
    if (value == prJsCallHeld(call))
        value = htmlJsWindowValue(realm, window);
    return prJsCallReturn(call, value);
}

// The handler of a cross-origin object's proxy, whose traps hold the window's global.
template <bool Location>
PrJsObject* handlerOf(HtmlJsRealm* realm, PrJsValue global) {
    PrJsRealm* jsRealm = realm->realm;
    PrJsHeap* heap = prJsRealmHeap(jsRealm);
    struct Trap {
        PrStringView name;
        PrJsNativeFn fn;
        uint32_t length;
    };
    const Trap traps[] = {
        {"get", trap<PrJsProxyTrap_Get, Location, trapGet<Location>>, 3},
        {"set", trap<PrJsProxyTrap_Set, Location, trapSet<Location>>, 4},
        {
            "getOwnPropertyDescriptor",
            trap<PrJsProxyTrap_GetOwnPropertyDescriptor, Location, trapGetOwnProperty<Location>>,
            2,
        },
        {"has", trap<PrJsProxyTrap_Has, Location, trapHas<Location>>, 2},
        {"defineProperty", trap<PrJsProxyTrap_DefineProperty, Location, trapRefuse>, 3},
        {"deleteProperty", trap<PrJsProxyTrap_DeleteProperty, Location, trapRefuse>, 2},
        {"ownKeys", trap<PrJsProxyTrap_OwnKeys, Location, trapOwnKeys<Location>>, 1},
        {"getPrototypeOf", trap<PrJsProxyTrap_GetPrototypeOf, Location, trapGetPrototype>, 1},
        {"setPrototypeOf", trap<PrJsProxyTrap_SetPrototypeOf, Location, trapSetPrototype>, 2},
        {"isExtensible", trap<PrJsProxyTrap_IsExtensible, Location, trapIsExtensible>, 1},
        {"preventExtensions", trap<PrJsProxyTrap_PreventExtensions, Location, trapPreventExtensions>, 1},
    };
    PrJsObject* handler = prJsObjectCreateInheriting(heap, nullptr);
    for (const Trap& trap : traps) {
        PrJsObject* function = prJsObjectCreateFunctionHolding(jsRealm, trap.name, trap.length, trap.fn, realm, global);
        prJsObjectDefine(heap, handler, trap.name, prJsObjectValue(function), 0);
    }
    return handler;
}

// The cross-origin object of the window's global, or its Location, which stands for the global, as a WindowProxy is its
// Window to the operations of the window that it is the `this` of.
template <bool Location>
PrJsObject* proxyOf(HtmlJsRealm* realm, PrJsValue global) {
    PrJsHeap* heap = prJsRealmHeap(realm->realm);
    PrJsObject* target = prJsObjectCreateInheriting(heap, nullptr);
    PrJsObject* standsFor = Location ? nullptr : prJsValueObject(global);
    PrJsObject* handler = handlerOf<Location>(realm, global);
    PrJsObject* proxy = prJsObjectCreateProxy(realm->realm, target, handler, standsFor);
    prJsObjectDefine(heap, handler, kProxyKey, prJsObjectValue(proxy), 0);
    return proxy;
}

} // namespace

PrJsValue htmlJsCrossOriginWindow(HtmlJsRealm* realm, PrHtmlWindow* window) {
    return crossOriginObjects(realm, window).window;
}

PrJsValue htmlJsCrossOriginLocation(HtmlJsRealm* realm, PrHtmlWindow* window) {
    return crossOriginObjects(realm, window).location;
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
