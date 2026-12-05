// Proxy objects, whose internal methods call their handlers' traps and hold the answers to the invariants of their
// targets, and the Proxy and Reflect builtins.
//
// ecma262 - https://tc39.es/ecma262/#sec-proxy-object-internal-methods-and-internal-slots

#pragma once

#include "js/src/js_interp.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// ProxyCreate (ecma262/#sec-proxycreate): a proxy of `target` with `handler`, callable and constructible as its target
// is. Throws a TypeError if either is no object.
bool jsProxyCreate(JsRealm* realm, PrJsValue target, PrJsValue handler, JsObject* PR_NULLABLE* PR_NONNULL out);

// Calls the Reflect function `name` (ecma262/#sec-reflect-object) with `args`, without reading the realm's Reflect.
bool jsReflect(JsRealm* realm, PrJsProxyTrap trap, const PrJsValue* PR_NULLABLE args, uint32_t argc, PrJsValue* out);

// The internal methods of a proxy (ecma262/#sec-proxy-object-internal-methods-and-internal-slots), which the object
// operations of js_interp.h call for one. Each throws a TypeError for a revoked proxy, or for a trap's answer that its
// target's invariants do not allow.
bool jsProxyGetPrototypeOf(JsRealm* realm, JsObject* proxy, JsObject* PR_NULLABLE* PR_NONNULL out);
bool jsProxySetPrototypeOf(JsRealm* realm, JsObject* proxy, JsObject* PR_NULLABLE proto, bool* done);
bool jsProxyIsExtensible(JsRealm* realm, JsObject* proxy, bool* out);
bool jsProxyPreventExtensions(JsRealm* realm, JsObject* proxy, bool* done);
bool jsProxyGetOwnProperty(JsRealm* realm, JsObject* proxy, JsKey key, JsDescriptor* out);
bool jsProxyDefineOwnProperty(JsRealm* realm, JsObject* proxy, JsKey key, const JsDescriptor& descriptor, bool* done);
bool jsProxyHas(JsRealm* realm, JsObject* proxy, JsKey key, bool* out);
bool jsProxyGet(JsRealm* realm, JsObject* proxy, JsKey key, PrJsValue receiver, PrJsValue* out);
bool jsProxySet(JsRealm* realm, JsObject* proxy, JsKey key, PrJsValue value, PrJsValue receiver, bool* done);
bool jsProxyDelete(JsRealm* realm, JsObject* proxy, JsKey key, bool* done);
bool jsProxyOwnKeys(JsRealm* realm, JsObject* proxy, RawArray<JsKey>* out);
bool jsProxyCall(JsRealm* realm, JsObject* proxy, PrJsValue receiver, const PrJsValue* PR_NULLABLE args, uint32_t argc,
    PrJsValue* out);
bool jsProxyConstruct(JsRealm* realm, JsObject* proxy, const PrJsValue* PR_NULLABLE args, uint32_t argc,
    PrJsValue newTarget, PrJsValue* out);

// Opaque objects (prJsObjectCreateOpaque): proxies whose internal methods answer for themselves, of a kind that the
// host names, which keep the host's cell in `primitive`.
JsObject* jsOpaqueCreate(JsRealm* realm, const void* kind, JsHostCell* PR_NULLABLE cell);
inline bool jsIsOpaque(const JsObject* proxy) {
    return (jsAs<JsInternalObject>(proxy)->magic & JsProxyFlag_Opaque) != 0;
}

// Defines Proxy and Reflect on the realm's global object.
void jsProxyInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
