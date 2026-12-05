// Observable arrays (webidl/#idl-observable-array): the values of a host's attributes of ObservableArray types. An
// observable array is a proxy of an empty array, as Web IDL makes it, whose handler is the array's state: its backing
// list, the object whose attribute it is, and the host's hooks (PrJsObservableArrayHooks). The proxy's internal methods
// answer for the handler's traps here, rather than calling them, which no script can reach.
//
// webidl - https://webidl.spec.whatwg.org/#es-observable-array

#pragma once

#include "js/src/js_interp.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Returns true if the proxy is an observable array.
inline bool jsIsObservableArray(const JsObject* proxy) {
    return (jsAs<JsInternalObject>(proxy)->magic & JsProxyFlag_ObservableArray) != 0;
}

// Creates an empty observable array for an attribute of `owner`, which the array keeps alive
// (webidl/#creating-an-observable-array-exotic-object).
JsObject* jsObservableArrayCreate(JsRealm* realm, PrJsValue owner, const PrJsObservableArrayHooks* hooks);

// The backing list of an observable array.
const RawArray<PrJsValue>& jsObservableArrayList(const JsObject* array);

// Replaces the backing list with the values of a sequence, each passed through the hooks, as the attribute's setter
// does (webidl/#js-attributes).
bool jsObservableArraySet(JsRealm* realm, JsObject* array, PrJsValue values);

// The internal methods of an observable array that its handler traps (webidl/#es-observable-array), which the proxy's
// internal methods of js_proxy.h call for one. A key that is neither "length" nor an index goes to the target.
bool jsObservableArrayGetOwnProperty(JsRealm* realm, JsObject* array, JsKey key, JsDescriptor* out);
bool jsObservableArrayDefineOwnProperty(JsRealm* realm, JsObject* array, JsKey key, const JsDescriptor& descriptor,
    bool* done);
bool jsObservableArrayHas(JsRealm* realm, JsObject* array, JsKey key, bool* out);
bool jsObservableArrayGet(JsRealm* realm, JsObject* array, JsKey key, PrJsValue receiver, PrJsValue* out);
bool jsObservableArraySetProperty(JsRealm* realm, JsObject* array, JsKey key, PrJsValue value, PrJsValue receiver, bool* done);
bool jsObservableArrayDelete(JsRealm* realm, JsObject* array, JsKey key, bool* done);
bool jsObservableArrayOwnKeys(JsRealm* realm, JsObject* array, RawArray<JsKey>* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
