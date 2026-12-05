// Proxy objects and Reflect (js_proxy.h). A proxy's target is `target` and its handler `home`, which revocation clears
// together, and a revoke function holds its proxy in `target` until it runs.
//
// ecma262 - https://tc39.es/ecma262/#sec-proxy-objects

#include "js/src/js_proxy.h"

#include "pr/count_of.h"

#include "js/src/js_builtins.h"
#include "js/src/js_interp.h"
#include "js/src/js_module.h"
#include "js/src/js_object.h"
#include "js/src/js_observable_array.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

bool typeError(JsRealm* realm, PrStringView message) {
    return jsThrow(realm, PrJsErrorKind_TypeError, message);
}

JsKey nameKey(JsHeap* heap, PrStringView name) {
    return jsKeyOf(heap, jsNameString(heap, jsNameFromText(heap, name)));
}

// The proxy's target and handler, and the handler's trap named `name`, which is undefined if the handler has none. A
// revoked proxy throws. The target and the handler stay in the current scope: reading the trap, or the trap itself, can
// revoke the proxy, which then reaches neither, while the operation goes on with them.
bool trapOf(JsRealm* realm, JsObject* object, PrStringView name, JsObject** target, JsObject** handler, PrJsValue* trap) {
    const JsInternalObject* proxy = jsAs<JsInternalObject>(object);
    if (proxy->home == nullptr)
        return typeError(realm, "the proxy is revoked");
    *target = proxy->target;
    *handler = proxy->home;
    jsScopeKeep(realm->heap, jsCellValue(*target));
    jsScopeKeep(realm->heap, jsCellValue(*handler));
    return jsGetMethod(realm, jsCellValue(*handler), nameKey(realm->heap, name), trap);
}

// Calls a trap with the handler as its receiver.
bool callTrap(JsRealm* realm, JsObject* handler, PrJsValue trap, const PrJsValue* args, uint32_t argc, PrJsValue* out) {
    return jsCall(realm, trap, jsCellValue(handler), args, argc, out);
}

JsObject* arrayOf(JsRealm* realm, const PrJsValue* PR_NULLABLE args, uint32_t argc) {
    JsObject* array = jsArrayCreate(realm->heap, realm, 0);
    for (uint32_t i = 0; i < argc; ++i)
        jsArrayPush(array, args[i]);
    return array;
}

// CompletePropertyDescriptor (ecma262/#sec-completepropertydescriptor): the fields that a descriptor lacks, at their
// defaults.
void complete(JsDescriptor* descriptor) {
    if (descriptor->isAccessor()) {
        descriptor->fields |= JsDescriptorField_Get | JsDescriptorField_Set;
    } else {
        descriptor->fields |= JsDescriptorField_Value | JsDescriptorField_Writable;
    }
    descriptor->fields |= JsDescriptorField_Enumerable | JsDescriptorField_Configurable;
}

// CreateListFromArrayLike (ecma262/#sec-createlistfromarraylike), of strings and symbols: the property keys that an
// ownKeys trap answers.
bool keysFromArrayLike(JsRealm* realm, PrJsValue value, RawArray<JsKey>* out) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr)
        return typeError(realm, "the ownKeys trap answered something that is not an object");
    PrJsValue lengthValue = kJsUndefined;
    double length = 0;
    if (!jsGet(realm, value, jsKeyName(realm->heap->nameLength), &lengthValue) || !jsToNumber(realm, lengthValue, &length))
        return false;
    // The keys so far, so that a key that repeats is found at once.
    JsHashTable seen{};
    bool ok = true;
    for (uint32_t i = 0; ok && double(i) < length; ++i) {
        PrJsValue element = kJsUndefined;
        JsKey key = {};
        ok = jsGet(realm, value, jsKeyIndex(i), &element);
        if (ok && jsStringOf(element) == nullptr && jsSymbolOf(element) == nullptr)
            ok = typeError(realm, "the ownKeys trap answered a key that is not a string or a symbol");
        ok = ok && jsToPropertyKey(realm, element, &key);
        if (!ok)
            break;
        uint32_t* repeats = seen.findOrInsert(jsKeyTableKey(key), 0);
        if (*repeats != 0)
            ok = typeError(realm, "the ownKeys trap answered a key twice");
        *repeats = 1;
        out->push(key);
    }
    seen.reset();
    return ok;
}

// Proxy (ecma262/#sec-proxy-constructor).
bool proxyConstruct(JsCallInfo* call) {
    if (!call->construct)
        return typeError(call->realm, "Proxy must be called with new");
    JsObject* proxy = nullptr;
    return jsProxyCreate(call->realm, jsArg(call, 0), jsArg(call, 1), &proxy) && result(call, jsCellValue(proxy));
}

// A revoke function of Proxy.revocable (ecma262/#sec-proxy.revocable), which clears its proxy's target and handler
// once.
bool proxyRevoke(JsCallInfo* call) {
    if (JsObject* object = call->callee->target) {
        call->callee->target = nullptr;
        JsInternalObject* proxy = jsAs<JsInternalObject>(object);
        proxy->target = nullptr;
        proxy->home = nullptr;
    }
    return result(call, kJsUndefined);
}

// Proxy.revocable (ecma262/#sec-proxy.revocable).
bool proxyRevocable(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObject* proxy = nullptr;
    if (!jsProxyCreate(realm, jsArg(call, 0), jsArg(call, 1), &proxy))
        return false;
    JsNativeObject* revoke = jsNativeCreate(realm, "", 0, proxyRevoke);
    revoke->target = proxy;
    JsObject* object = jsObjectCreate(call->heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(realm, object, "proxy", jsCellValue(proxy), JsPropertyFlag_Default);
    jsDefineNamed(realm, object, "revoke", jsCellValue(revoke), JsPropertyFlag_Default);
    return result(call, jsCellValue(object));
}

void method(JsRealm* realm, JsObject* object, PrStringView name, uint32_t length, JsNativeFn fn) {
    jsDefineNamed(realm, object, name, jsCellValue(jsNativeCreate(realm, name, length, fn)), JsPropertyFlag_Hidden);
}

// ---------------------------------------------------------------------------------------------------------------------
// Reflect

// The arguments of a Reflect function, past the last of which each is undefined.
struct ReflectArgs {
    const PrJsValue* PR_NULLABLE data;
    uint32_t count;

    PrJsValue operator[](uint32_t index) const {
        return index < count ? data[index] : kJsUndefined;
    }
};

bool targetArgument(JsRealm* realm, ReflectArgs args, JsObject** out) {
    *out = jsObjectOf(args[0]);
    return *out != nullptr || typeError(realm, "Reflect's target is an object");
}

bool keyArgument(JsRealm* realm, ReflectArgs args, JsKey* out) {
    return jsToPropertyKey(realm, args[1], out);
}

bool written(PrJsValue* out, PrJsValue value) {
    *out = value;
    return true;
}

// CreateListFromArrayLike (ecma262/#sec-createlistfromarraylike), of any values: the arguments of Reflect.apply
// (ecma262/#sec-reflect.apply) and Reflect.construct (ecma262/#sec-reflect.construct), on the heap's value stack from
// `*base`, where the collector finds them as the elements' getters run. A length past the stack's room throws a
// RangeError. The caller restores the stack's count to `*base`, which this does on failure.
bool argumentsOf(JsRealm* realm, PrJsValue value, uint32_t* base, uint32_t* count) {
    JsHeap* heap = realm->heap;
    *base = heap->stack.count;
    *count = 0;
    JsObject* list = jsObjectOf(value);
    if (list == nullptr)
        return typeError(realm, "the arguments are an object");
    uint64_t length = 0;
    if (!jsLengthOfArrayLike(realm, list, &length))
        return false;
    if (!heap->stack.room(length))
        return jsThrow(realm, PrJsErrorKind_RangeError, "too many arguments");
    for (uint32_t i = 0; i < uint32_t(length); ++i)
        heap->stack.push(kJsUndefined);
    for (uint32_t i = 0; i < uint32_t(length); ++i) {
        PrJsValue element = kJsUndefined;
        if (!jsGet(realm, value, jsKeyIndex(i), &element)) {
            heap->stack.count = *base;
            return false;
        }
        heap->stack.data[*base + i] = element;
    }
    *count = uint32_t(length);
    return true;
}

// Reflect.apply (ecma262/#sec-reflect.apply).
bool reflectApply(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* function = jsObjectOf(args[0]);
    if (function == nullptr || !jsIsCallable(function))
        return typeError(realm, "Reflect.apply calls a function");
    JsHeap* heap = realm->heap;
    uint32_t base = 0;
    uint32_t count = 0;
    bool ok = argumentsOf(realm, args[2], &base, &count) &&
        jsCall(realm, args[0], args[1], heap->stack.data + base, count, out);
    heap->stack.count = base;
    return ok;
}

// Reflect.construct (ecma262/#sec-reflect.construct).
bool reflectConstruct(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    PrJsValue target = args[0];
    PrJsValue newTarget = args.count > 2 ? args[2] : target;
    if (!jsIsConstructor(target) || !jsIsConstructor(newTarget))
        return typeError(realm, "Reflect.construct constructs a constructor");
    JsHeap* heap = realm->heap;
    uint32_t base = 0;
    uint32_t count = 0;
    bool ok = argumentsOf(realm, args[1], &base, &count) &&
        jsConstruct(realm, target, heap->stack.data + base, count, newTarget, out);
    heap->stack.count = base;
    return ok;
}

// Reflect.defineProperty (ecma262/#sec-reflect.defineproperty).
bool reflectDefineProperty(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsKey key = {};
    JsDescriptor descriptor = {};
    bool done = false;
    return targetArgument(realm, args, &target) && keyArgument(realm, args, &key) &&
        jsToPropertyDescriptor(realm, args[2], &descriptor) &&
        jsDefineOwnProperty(realm, target, key, descriptor, &done) && written(out, jsBool(done));
}

// Reflect.deleteProperty (ecma262/#sec-reflect.deleteproperty).
bool reflectDeleteProperty(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsKey key = {};
    bool done = false;
    return targetArgument(realm, args, &target) && keyArgument(realm, args, &key) &&
        jsDeleteProperty(realm, target, key, false, &done) && written(out, jsBool(done));
}

// Reflect.get (ecma262/#sec-reflect.get).
bool reflectGet(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsKey key = {};
    PrJsValue receiver = args.count > 2 ? args[2] : args[0];
    return targetArgument(realm, args, &target) && keyArgument(realm, args, &key) &&
        jsGetFrom(realm, target, key, receiver, out);
}

// Reflect.getOwnPropertyDescriptor (ecma262/#sec-reflect.getownpropertydescriptor).
bool reflectGetOwnPropertyDescriptor(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsKey key = {};
    JsDescriptor descriptor = {};
    return targetArgument(realm, args, &target) && keyArgument(realm, args, &key) &&
        jsGetOwnProperty(realm, target, key, &descriptor) && written(out, jsFromPropertyDescriptor(realm, descriptor));
}

// Reflect.getPrototypeOf (ecma262/#sec-reflect.getprototypeof).
bool reflectGetPrototypeOf(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsObject* proto = nullptr;
    return targetArgument(realm, args, &target) && jsGetPrototypeOf(realm, target, &proto) &&
        written(out, proto != nullptr ? jsCellValue(proto) : kJsNull);
}

// Reflect.has (ecma262/#sec-reflect.has).
bool reflectHas(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsKey key = {};
    bool has = false;
    return targetArgument(realm, args, &target) && keyArgument(realm, args, &key) &&
        jsHasProperty(realm, target, key, &has) && written(out, jsBool(has));
}

// Reflect.isExtensible (ecma262/#sec-reflect.isextensible).
bool reflectIsExtensible(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    bool extensible = false;
    return targetArgument(realm, args, &target) && jsIsExtensible(realm, target, &extensible) &&
        written(out, jsBool(extensible));
}

// Reflect.ownKeys (ecma262/#sec-reflect.ownkeys).
bool reflectOwnKeys(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    if (!targetArgument(realm, args, &target))
        return false;
    RawArray<JsKey> keys{};
    bool ok = jsOwnPropertyKeys(realm, target, &keys);
    JsObject* array = jsArrayCreate(realm->heap, realm, 0);
    for (uint32_t i = 0; i < keys.count && ok; ++i)
        jsArrayPush(array, jsKeyValue(realm->heap, keys.data[i]));
    keys.reset();
    return ok && written(out, jsCellValue(array));
}

// Reflect.preventExtensions (ecma262/#sec-reflect.preventextensions).
bool reflectPreventExtensions(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    bool done = false;
    return targetArgument(realm, args, &target) && jsPreventExtensions(realm, target, &done) &&
        written(out, jsBool(done));
}

// Reflect.set (ecma262/#sec-reflect.set).
bool reflectSet(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    JsKey key = {};
    if (!targetArgument(realm, args, &target) || !keyArgument(realm, args, &key))
        return false;
    PrJsValue receiver = args.count > 3 ? args[3] : args[0];
    bool done = false;
    return jsSetOrdinary(realm, target, key, args[2], receiver, &done) && written(out, jsBool(done));
}

// Reflect.setPrototypeOf (ecma262/#sec-reflect.setprototypeof).
bool reflectSetPrototypeOf(JsRealm* realm, ReflectArgs args, PrJsValue* out) {
    JsObject* target = nullptr;
    PrJsValue proto = args[1];
    if (!targetArgument(realm, args, &target))
        return false;
    if (!jsIsNull(proto) && jsObjectOf(proto) == nullptr)
        return typeError(realm, "a prototype is an object or null");
    bool done = false;
    return jsSetPrototypeOf(realm, target, jsObjectOf(proto), &done) && written(out, jsBool(done));
}

typedef bool (*ReflectFn)(JsRealm* realm, ReflectArgs args, PrJsValue* out);

template <ReflectFn Fn>
bool reflectNative(JsCallInfo* call) {
    return Fn(call->realm, {call->args, call->argc}, &call->result);
}

// A Reflect function, by its name, and its native.
struct ReflectFunction {
    PrStringView name;
    uint32_t length;
    ReflectFn fn;
    JsNativeFn native;
};

constexpr ReflectFunction kReflectFunctions[] = {
    {"apply", 3, reflectApply, reflectNative<reflectApply>},
    {"construct", 2, reflectConstruct, reflectNative<reflectConstruct>},
    {"defineProperty", 3, reflectDefineProperty, reflectNative<reflectDefineProperty>},
    {"deleteProperty", 2, reflectDeleteProperty, reflectNative<reflectDeleteProperty>},
    {"get", 2, reflectGet, reflectNative<reflectGet>},
    {"getOwnPropertyDescriptor", 2, reflectGetOwnPropertyDescriptor, reflectNative<reflectGetOwnPropertyDescriptor>},
    {"getPrototypeOf", 1, reflectGetPrototypeOf, reflectNative<reflectGetPrototypeOf>},
    {"has", 2, reflectHas, reflectNative<reflectHas>},
    {"isExtensible", 1, reflectIsExtensible, reflectNative<reflectIsExtensible>},
    {"ownKeys", 1, reflectOwnKeys, reflectNative<reflectOwnKeys>},
    {"preventExtensions", 1, reflectPreventExtensions, reflectNative<reflectPreventExtensions>},
    {"set", 3, reflectSet, reflectNative<reflectSet>},
    {"setPrototypeOf", 2, reflectSetPrototypeOf, reflectNative<reflectSetPrototypeOf>},
};

// Refuses a change to an opaque object, which throws in either mode (wasm-js-api-2/#exported-gc-object).
bool opaqueRefuses(JsRealm* realm) {
    return typeError(realm, "the object is opaque, so it has no properties to change");
}

} // namespace

bool jsProxyCreate(JsRealm* realm, PrJsValue target, PrJsValue handler, JsObject* PR_NULLABLE* PR_NONNULL out) {
    JsObject* targetObject = jsObjectOf(target);
    JsObject* handlerObject = jsObjectOf(handler);
    if (targetObject == nullptr || handlerObject == nullptr)
        return typeError(realm, "a proxy's target and handler are objects");
    JsInternalObject* proxy = jsObjectCreateAs<JsInternalObject>(realm->heap, nullptr, JsObjectClass_Proxy);
    proxy->target = targetObject;
    proxy->home = handlerObject;
    if (jsIsCallable(targetObject))
        proxy->magic |= JsProxyFlag_Callable;
    if (jsIsConstructor(target))
        proxy->magic |= JsProxyFlag_Constructor;
    *out = proxy;
    return true;
}

bool jsReflect(JsRealm* realm, PrJsProxyTrap trap, const PrJsValue* PR_NULLABLE args, uint32_t argc, PrJsValue* out) {
    // The Reflect function of each trap, in the order of PrJsProxyTrap.
    constexpr ReflectFn kTraps[] = {
        reflectGetPrototypeOf,
        reflectSetPrototypeOf,
        reflectIsExtensible,
        reflectPreventExtensions,
        reflectGetOwnPropertyDescriptor,
        reflectDefineProperty,
        reflectHas,
        reflectGet,
        reflectSet,
        reflectDeleteProperty,
        reflectOwnKeys,
        reflectApply,
        reflectConstruct,
    };
    static_assert(countOf(kTraps) == PrJsProxyTrap_Construct + 1);
    PR_ASSERT(trap < countOf(kTraps));
    return kTraps[trap](realm, {args, argc}, out);
}

bool jsProxyGetPrototypeOf(JsRealm* realm, JsObject* proxy, JsObject* PR_NULLABLE* PR_NONNULL out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy)) {
            *out = nullptr;
            return true;
        }
        if (jsIsOpaque(proxy)) {
            *out = nullptr;
            return true;
        }
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "getPrototypeOf", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsGetPrototypeOf(realm, target, out);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target)};
        if (!callTrap(realm, handler, trap, args, 1, &answer))
            return false;
        if (!jsIsNull(answer) && jsObjectOf(answer) == nullptr)
            return typeError(realm, "the getPrototypeOf trap answered something that is not an object or null");
        *out = jsObjectOf(answer);
        bool extensible = false;
        if (!jsIsExtensible(realm, target, &extensible))
            return false;
        if (extensible)
            return true;
        JsObject* targetProto = nullptr;
        if (!jsGetPrototypeOf(realm, target, &targetProto))
            return false;
        return targetProto == *out || typeError(realm, "the getPrototypeOf trap answered another prototype than the target's");
    });
}

bool jsProxySetPrototypeOf(JsRealm* realm, JsObject* proxy, JsObject* PR_NULLABLE proto, bool* done) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        // A module's namespace is an immutable prototype exotic object (ecma262/#sec-set-immutable-prototype).
        if (jsIsModuleNamespace(proxy)) {
            *done = proto == nullptr;
            return true;
        }
        if (jsIsOpaque(proxy)) {
            *done = false;
            return true;
        }
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "setPrototypeOf", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsSetPrototypeOf(realm, target, proto, done);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target), proto != nullptr ? jsCellValue(proto) : kJsNull};
        if (!callTrap(realm, handler, trap, args, 2, &answer))
            return false;
        *done = jsToBoolean(answer);
        if (!*done)
            return true;
        bool extensible = false;
        if (!jsIsExtensible(realm, target, &extensible))
            return false;
        if (extensible)
            return true;
        JsObject* targetProto = nullptr;
        if (!jsGetPrototypeOf(realm, target, &targetProto))
            return false;
        return targetProto == proto || typeError(realm, "the setPrototypeOf trap changed a non-extensible target's prototype");
    });
}

bool jsProxyIsExtensible(JsRealm* realm, JsObject* proxy, bool* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy)) {
            *out = false;
            return true;
        }
        if (jsIsOpaque(proxy)) {
            *out = false;
            return true;
        }
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "isExtensible", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsIsExtensible(realm, target, out);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target)};
        bool extensible = false;
        if (!callTrap(realm, handler, trap, args, 1, &answer) || !jsIsExtensible(realm, target, &extensible))
            return false;
        *out = jsToBoolean(answer);
        return *out == extensible || typeError(realm, "the isExtensible trap answered otherwise than its target");
    });
}

bool jsProxyPreventExtensions(JsRealm* realm, JsObject* proxy, bool* done) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy)) {
            *done = true;
            return true;
        }
        // webidl/#es-observable-array-preventExtensions
        if (jsIsObservableArray(proxy) || jsIsOpaque(proxy)) {
            *done = false;
            return true;
        }
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "preventExtensions", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsPreventExtensions(realm, target, done);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target)};
        if (!callTrap(realm, handler, trap, args, 1, &answer))
            return false;
        *done = jsToBoolean(answer);
        if (!*done)
            return true;
        bool extensible = false;
        if (!jsIsExtensible(realm, target, &extensible))
            return false;
        return !extensible || typeError(realm, "the preventExtensions trap left its target extensible");
    });
}

bool jsProxyGetOwnProperty(JsRealm* realm, JsObject* proxy, JsKey key, JsDescriptor* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy))
            return jsModuleNamespaceGetOwnProperty(realm, proxy, key, out);
        if (jsIsOpaque(proxy)) {
            *out = {};
            return true;
        }
        if (jsIsObservableArray(proxy))
            return jsObservableArrayGetOwnProperty(realm, proxy, key, out);
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "getOwnPropertyDescriptor", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsGetOwnProperty(realm, target, key, out);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target), jsKeyValue(realm->heap, key)};
        if (!callTrap(realm, handler, trap, args, 2, &answer))
            return false;
        if (!jsIsUndefined(answer) && jsObjectOf(answer) == nullptr)
            return typeError(realm, "the getOwnPropertyDescriptor trap answered something that is not an object");
        JsDescriptor targetDescriptor = {};
        bool extensible = false;
        if (!jsGetOwnProperty(realm, target, key, &targetDescriptor) || !jsIsExtensible(realm, target, &extensible))
            return false;
        *out = {};
        if (jsIsUndefined(answer)) {
            if (targetDescriptor.fields == 0)
                return true;
            if (!targetDescriptor.configurable)
                return typeError(realm, "the getOwnPropertyDescriptor trap hid a non-configurable property");
            return extensible || typeError(realm, "the getOwnPropertyDescriptor trap hid a property of a non-extensible target");
        }
        JsDescriptor descriptor = {};
        if (!jsToPropertyDescriptor(realm, answer, &descriptor))
            return false;
        complete(&descriptor);
        if (!jsIsCompatiblePropertyDescriptor(extensible, descriptor, targetDescriptor))
            return typeError(realm, "the getOwnPropertyDescriptor trap answered a descriptor that the target cannot have");
        if (!descriptor.configurable) {
            if (targetDescriptor.fields == 0 || targetDescriptor.configurable)
                return typeError(realm, "the getOwnPropertyDescriptor trap answered non-configurable for a configurable "
                    "property");
            if (descriptor.has(JsDescriptorField_Writable) && !descriptor.writable && targetDescriptor.writable)
                return typeError(realm, "the getOwnPropertyDescriptor trap answered read-only for a writable property");
        }
        *out = descriptor;
        return true;
    });
}

bool jsProxyDefineOwnProperty(JsRealm* realm, JsObject* proxy, JsKey key, const JsDescriptor& descriptor, bool* done) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy))
            return jsModuleNamespaceDefineOwnProperty(realm, proxy, key, descriptor, done);
        if (jsIsOpaque(proxy))
            return opaqueRefuses(realm);
        if (jsIsObservableArray(proxy)) {
            // The array's handler is a trap (webidl/#es-observable-array-defineProperty), which reads its descriptor
            // from the object that FromPropertyDescriptor makes, and so sees what that object inherits.
            PrJsValue object = jsFromPropertyDescriptor(realm, descriptor);
            jsScopeKeep(realm->heap, object);
            JsDescriptor read = {};
            return jsToPropertyDescriptor(realm, object, &read) &&
                jsObservableArrayDefineOwnProperty(realm, proxy, key, read, done);
        }
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "defineProperty", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsDefineOwnProperty(realm, target, key, descriptor, done);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] =
            {jsCellValue(target), jsKeyValue(realm->heap, key), jsFromPropertyDescriptor(realm, descriptor)};
        if (!callTrap(realm, handler, trap, args, 3, &answer))
            return false;
        *done = jsToBoolean(answer);
        if (!*done)
            return true;
        JsDescriptor targetDescriptor = {};
        bool extensible = false;
        if (!jsGetOwnProperty(realm, target, key, &targetDescriptor) || !jsIsExtensible(realm, target, &extensible))
            return false;
        bool settingConfigurableFalse = descriptor.has(JsDescriptorField_Configurable) && !descriptor.configurable;
        if (targetDescriptor.fields == 0) {
            if (!extensible)
                return typeError(realm, "the defineProperty trap added a property to a non-extensible target");
            return !settingConfigurableFalse ||
                typeError(realm, "the defineProperty trap defined a non-configurable property that the target lacks");
        }
        if (!jsIsCompatiblePropertyDescriptor(extensible, descriptor, targetDescriptor))
            return typeError(realm, "the defineProperty trap defined a property that the target cannot have");
        if (settingConfigurableFalse && targetDescriptor.configurable)
            return typeError(realm, "the defineProperty trap defined non-configurable for a configurable property");
        if (targetDescriptor.isData() && !targetDescriptor.configurable && targetDescriptor.writable &&
                descriptor.has(JsDescriptorField_Writable) && !descriptor.writable)
            return typeError(realm, "the defineProperty trap defined read-only for a writable property");
        return true;
    });
}

bool jsProxyHas(JsRealm* realm, JsObject* proxy, JsKey key, bool* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy))
            return jsModuleNamespaceHas(realm, proxy, key, out);
        if (jsIsOpaque(proxy)) {
            *out = false;
            return true;
        }
        if (jsIsObservableArray(proxy))
            return jsObservableArrayHas(realm, proxy, key, out);
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "has", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsHasProperty(realm, target, key, out);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target), jsKeyValue(realm->heap, key)};
        if (!callTrap(realm, handler, trap, args, 2, &answer))
            return false;
        *out = jsToBoolean(answer);
        if (*out)
            return true;
        JsDescriptor targetDescriptor = {};
        if (!jsGetOwnProperty(realm, target, key, &targetDescriptor))
            return false;
        if (targetDescriptor.fields == 0)
            return true;
        if (!targetDescriptor.configurable)
            return typeError(realm, "the has trap hid a non-configurable property");
        bool extensible = false;
        if (!jsIsExtensible(realm, target, &extensible))
            return false;
        return extensible || typeError(realm, "the has trap hid a property of a non-extensible target");
    });
}

bool jsProxyGet(JsRealm* realm, JsObject* proxy, JsKey key, PrJsValue receiver, PrJsValue* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy))
            return jsModuleNamespaceGet(realm, proxy, key, out);
        if (jsIsOpaque(proxy)) {
            *out = kJsUndefined;
            return true;
        }
        if (jsIsObservableArray(proxy))
            return jsObservableArrayGet(realm, proxy, key, receiver, out);
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "get", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsGetFrom(realm, target, key, receiver, out);
        PrJsValue args[] = {jsCellValue(target), jsKeyValue(realm->heap, key), receiver};
        if (!callTrap(realm, handler, trap, args, 3, out))
            return false;
        JsDescriptor targetDescriptor = {};
        if (!jsGetOwnProperty(realm, target, key, &targetDescriptor))
            return false;
        if (targetDescriptor.fields == 0 || targetDescriptor.configurable)
            return true;
        if (targetDescriptor.isData() && !targetDescriptor.writable && !jsSameValue(*out, targetDescriptor.value))
            return typeError(realm, "the get trap answered another value than a read-only property's");
        if (targetDescriptor.isAccessor() && jsIsUndefined(targetDescriptor.get) && !jsIsUndefined(*out))
            return typeError(realm, "the get trap answered a value for a property without a getter");
        return true;
    });
}

bool jsProxySet(JsRealm* realm, JsObject* proxy, JsKey key, PrJsValue value, PrJsValue receiver, bool* done) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy)) {
            *done = false;
            return true;
        }
        if (jsIsOpaque(proxy))
            return opaqueRefuses(realm);
        if (jsIsObservableArray(proxy))
            return jsObservableArraySetProperty(realm, proxy, key, value, receiver, done);
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "set", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsSetOrdinary(realm, target, key, value, receiver, done);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target), jsKeyValue(realm->heap, key), value, receiver};
        if (!callTrap(realm, handler, trap, args, 4, &answer))
            return false;
        *done = jsToBoolean(answer);
        if (!*done)
            return true;
        JsDescriptor targetDescriptor = {};
        if (!jsGetOwnProperty(realm, target, key, &targetDescriptor))
            return false;
        if (targetDescriptor.fields == 0 || targetDescriptor.configurable)
            return true;
        if (targetDescriptor.isData() && !targetDescriptor.writable && !jsSameValue(value, targetDescriptor.value))
            return typeError(realm, "the set trap changed a read-only property");
        if (targetDescriptor.isAccessor() && jsIsUndefined(targetDescriptor.set))
            return typeError(realm, "the set trap set a property without a setter");
        return true;
    });
}

bool jsProxyDelete(JsRealm* realm, JsObject* proxy, JsKey key, bool* done) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy))
            return jsModuleNamespaceDelete(realm, proxy, key, done);
        if (jsIsOpaque(proxy))
            return opaqueRefuses(realm);
        if (jsIsObservableArray(proxy))
            return jsObservableArrayDelete(realm, proxy, key, done);
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "deleteProperty", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsDeleteProperty(realm, target, key, false, done);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target), jsKeyValue(realm->heap, key)};
        if (!callTrap(realm, handler, trap, args, 2, &answer))
            return false;
        *done = jsToBoolean(answer);
        if (!*done)
            return true;
        JsDescriptor targetDescriptor = {};
        if (!jsGetOwnProperty(realm, target, key, &targetDescriptor))
            return false;
        if (targetDescriptor.fields == 0)
            return true;
        if (!targetDescriptor.configurable)
            return typeError(realm, "the deleteProperty trap deleted a non-configurable property");
        bool extensible = false;
        if (!jsIsExtensible(realm, target, &extensible))
            return false;
        return extensible || typeError(realm, "the deleteProperty trap deleted a property of a non-extensible target");
    });
}

bool jsProxyOwnKeys(JsRealm* realm, JsObject* proxy, RawArray<JsKey>* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        if (jsIsModuleNamespace(proxy))
            return jsModuleNamespaceOwnKeys(realm, proxy, out);
        if (jsIsOpaque(proxy))
            return true;
        if (jsIsObservableArray(proxy))
            return jsObservableArrayOwnKeys(realm, proxy, out);
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "ownKeys", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsOwnPropertyKeys(realm, target, out);
        PrJsValue answer = kJsUndefined;
        PrJsValue args[] = {jsCellValue(target)};
        RawArray<JsKey> answered{};
        RawArray<JsKey> targetKeys{};
        RawArray<JsKey> fixed{};       // the target's non-configurable keys, which the answer must list
        RawArray<JsKey> configurable{};
        bool extensible = false;
        bool ok = callTrap(realm, handler, trap, args, 1, &answer) && keysFromArrayLike(realm, answer, &answered) &&
            jsIsExtensible(realm, target, &extensible) && jsOwnPropertyKeys(realm, target, &targetKeys);
        for (uint32_t i = 0; i < targetKeys.count && ok; ++i) {
            JsDescriptor descriptor = {};
            ok = jsGetOwnProperty(realm, target, targetKeys.data[i], &descriptor);
            if (ok && descriptor.fields != 0 && !descriptor.configurable)
                fixed.push(targetKeys.data[i]);
            else if (ok)
                configurable.push(targetKeys.data[i]);
        }
        // Each key of the target that the answer must list is struck from a copy of it, and what is left over must be
        // nothing for a non-extensible target, whose keys the answer lists exactly.
        if (ok && (!extensible || fixed.count != 0)) {
            // The answer's keys, each once (keysFromArrayLike), which a strike removes.
            JsHashTable unchecked{};
            for (uint32_t i = 0; i < answered.count; ++i)
                unchecked.findOrInsert(jsKeyTableKey(answered.data[i]), 0);
            auto strike = [&](JsKey key) {
                if (unchecked.find(jsKeyTableKey(key)) == kArrayMissing)
                    return false;
                unchecked.remove(jsKeyTableKey(key));
                return true;
            };
            for (uint32_t i = 0; i < fixed.count && ok; ++i) {
                if (!strike(fixed.data[i]))
                    ok = typeError(realm, "the ownKeys trap left out a non-configurable key");
            }
            for (uint32_t i = 0; i < configurable.count && ok && !extensible; ++i) {
                if (!strike(configurable.data[i]))
                    ok = typeError(realm, "the ownKeys trap left out a key of a non-extensible target");
            }
            if (ok && !extensible && unchecked.count != 0)
                ok = typeError(realm, "the ownKeys trap added a key to a non-extensible target");
            unchecked.reset();
        }
        for (uint32_t i = 0; i < answered.count && ok; ++i)
            out->push(answered.data[i]);
        answered.reset();
        targetKeys.reset();
        fixed.reset();
        configurable.reset();
        return ok;
    });
}

bool jsProxyCall(JsRealm* realm, JsObject* proxy, PrJsValue receiver, const PrJsValue* PR_NULLABLE args, uint32_t argc,
        PrJsValue* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "apply", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsCall(realm, jsCellValue(target), receiver, args, argc, out);
        PrJsValue trapArgs[] = {jsCellValue(target), receiver, jsCellValue(arrayOf(realm, args, argc))};
        return callTrap(realm, handler, trap, trapArgs, 3, out);
    });
}

bool jsProxyConstruct(JsRealm* realm, JsObject* proxy, const PrJsValue* PR_NULLABLE args, uint32_t argc,
        PrJsValue newTarget, PrJsValue* out) {
    // An operation on a proxy forwards to its target, which may be a proxy: a chain recurses as deep as the native
    // stack holds.
    return jsStackLevel(realm, [&] {
        JsObject* target = nullptr;
        JsObject* handler = nullptr;
        PrJsValue trap = kJsUndefined;
        if (!trapOf(realm, proxy, "construct", &target, &handler, &trap))
            return false;
        if (jsIsUndefined(trap))
            return jsConstruct(realm, jsCellValue(target), args, argc, newTarget, out);
        PrJsValue trapArgs[] = {jsCellValue(target), jsCellValue(arrayOf(realm, args, argc)), newTarget};
        if (!callTrap(realm, handler, trap, trapArgs, 3, out))
            return false;
        return jsObjectOf(*out) != nullptr || typeError(realm, "the construct trap answered something that is not an object");
    });
}

JsObject* jsOpaqueCreate(JsRealm* realm, const void* kind, JsHostCell* PR_NULLABLE cell) {
    // The target, which the internal methods never reach, is what IsArray and typeof see: an object that is neither an
    // array nor callable.
    JsObject* target = jsObjectCreate(realm->heap, nullptr, JsObjectClass_Plain);
    JsInternalObject* proxy = jsObjectCreateAs<JsInternalObject>(realm->heap, nullptr, JsObjectClass_Proxy);
    proxy->target = target;
    proxy->home = target;
    proxy->magic = JsProxyFlag_Opaque;
    proxy->opaqueKind = kind;
    proxy->primitive = cell != nullptr ? jsCellValue(cell) : kJsUndefined;
    return proxy;
}

void jsProxyInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    // Proxy has no prototype property, as its proxies have no prototype of their own.
    JsObject* proxy = jsNativeCreate(realm, "Proxy", 2, proxyConstruct);
    proxy->isConstructor = true;
    jsDefineNamed(realm, realm->global, "Proxy", jsCellValue(proxy), JsPropertyFlag_Hidden);
    method(realm, proxy, "revocable", 2, proxyRevocable);

    JsObject* reflect = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    jsDefineNamed(realm, realm->global, "Reflect", jsCellValue(reflect), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, reflect, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, "Reflect")),
        JsPropertyFlag_Configurable);
    for (const ReflectFunction& function : kReflectFunctions)
        method(realm, reflect, function.name, function.length, function.native);
}

} // namespace pr_impl
