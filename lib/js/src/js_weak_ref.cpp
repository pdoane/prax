// WeakRef and FinalizationRegistry, and the JsWeak cells that they and the weak collections share. A WeakRef's JsWeak
// has one entry, whose key is its target until the target dies. A registry's entries are its cells: a target, a held
// value, and an unregister token.
//
// ecma262 - https://tc39.es/ecma262/#sec-managing-memory

#include "js/src/js_weak_ref.h"

#include "js/src/js_interp.h"
#include "js/src/js_object.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

// Puts a registry's entry at `at` first in its token's chain.
void linkToken(JsWeak* weak, uint32_t at) {
    JsWeakEntry& entry = weak->entries.data[at];
    uint32_t* first = weak->index.findOrInsert(uintptr_t(entry.token), kJsNone);
    entry.sameTokenBefore = kJsNone;
    entry.sameTokenAfter = *first;
    if (*first != kJsNone)
        weak->entries.data[*first].sameTokenBefore = at;
    *first = at;
}

// Takes a registry's entry at `at` out of its token's chain.
void unlinkToken(JsWeak* weak, uint32_t at) {
    JsWeakEntry& entry = weak->entries.data[at];
    if (entry.token == nullptr)
        return;
    if (entry.sameTokenAfter != kJsNone)
        weak->entries.data[entry.sameTokenAfter].sameTokenBefore = entry.sameTokenBefore;
    if (entry.sameTokenBefore != kJsNone) {
        weak->entries.data[entry.sameTokenBefore].sameTokenAfter = entry.sameTokenAfter;
    } else if (entry.sameTokenAfter != kJsNone) {
        *weak->index.findOrInsert(uintptr_t(entry.token), 0) = entry.sameTokenAfter;
    } else {
        weak->index.remove(uintptr_t(entry.token));
    }
}

// CleanupFinalizationRegistry (ecma262/#sec-cleanup-finalization-registry): each cell whose target died leaves the
// registry, and the callback takes its held value, until none is left or the callback throws. What a callback
// unregisters is not called back, and a collection that a callback runs may empty more, which are taken too. The scan
// goes on from where it took the last cell, so that a long list costs no more than its length, and starts over for the
// cells that removals moved behind it.
bool cleanupRegistry(JsRealm* realm, const JsJob* job) {
    JsWeak* registry = static_cast<JsWeak*>(jsCellOf(job->values[0]));
    registry->cleanupQueued = false;
    JsHeap* heap = realm->heap;
    uint32_t at = 0;
    bool ok = true;
    while (ok && registry->emptyCells != 0) {
        if (at >= registry->entries.count)
            at = 0;
        if (registry->entries.data[at].key != nullptr) {
            ++at;
            continue;
        }
        uint32_t mark = heap->scope.count;
        PrJsValue held = registry->entries.data[at].value;
        jsScopeKeep(heap, held);
        jsWeakRemove(registry, at);
        PrJsValue ignored = kJsUndefined;
        ok = jsCall(realm, registry->cleanup, kJsUndefined, &held, 1, &ignored);
        jsScopeRestore(heap, mark);
    }
    return ok;
}

bool weakRefConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, "WeakRef is called without new");
    JsCell* target = jsWeakCellOf(jsArg(call, 0));
    if (target == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a WeakRef's target cannot be held weakly");
    JsObject* proto = nullptr;
    if (!jsPrototypeFromConstructor(realm, call->newTarget, [](const JsRealm* r) { return r->weakRefPrototype; }, &proto))
        return false;
    JsInternalObject* ref = jsObjectCreateAs<JsInternalObject>(call->heap, proto, JsObjectClass_WeakRef);
    jsWeakAdd(jsWeakCreate(call->heap, ref, JsWeakKind_Ref), target, kJsUndefined, nullptr);
    jsKeepDuringJob(call->heap, target);
    return result(call, jsCellValue(ref));
}

// WeakRef.prototype.deref (ecma262/#sec-weak-ref.prototype.deref).
bool weakRefDeref(JsCallInfo* call) {
    JsWeak* weak = jsWeakOf(call->receiver, JsObjectClass_WeakRef);
    if (weak == nullptr)
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "the receiver is not a WeakRef");
    JsCell* target = weak->entries.data[0].key;
    if (target == nullptr)
        return result(call, kJsUndefined);
    jsKeepDuringJob(call->heap, target);
    return result(call, jsCellValue(target));
}

bool registryConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError, "FinalizationRegistry is called without new");
    JsObject* cleanup = jsObjectOf(jsArg(call, 0));
    if (cleanup == nullptr || !jsIsCallable(cleanup))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a FinalizationRegistry's cleanup is not a function");
    JsObject* proto = nullptr;
    auto intrinsic = [](const JsRealm* r) { return r->finalizationRegistryPrototype; };
    if (!jsPrototypeFromConstructor(realm, call->newTarget, intrinsic, &proto))
        return false;
    JsInternalObject* registry = jsObjectCreateAs<JsInternalObject>(call->heap, proto,
        JsObjectClass_FinalizationRegistry);
    JsWeak* weak = jsWeakCreate(call->heap, registry, JsWeakKind_Registry);
    weak->realm = realm;
    weak->cleanup = jsArg(call, 0);
    return result(call, jsCellValue(registry));
}

// FinalizationRegistry.prototype.register (ecma262/#sec-finalization-registry.prototype.register).
bool registryRegister(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsWeak* weak = jsWeakOf(call->receiver, JsObjectClass_FinalizationRegistry);
    if (weak == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a FinalizationRegistry");
    JsCell* target = jsWeakCellOf(jsArg(call, 0));
    if (target == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a registry's target cannot be held weakly");
    if (jsSameValue(jsArg(call, 0), jsArg(call, 1)))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a registry's target cannot be its held value");
    JsCell* token = nullptr;
    if (!jsIsUndefined(jsArg(call, 2))) {
        token = jsWeakCellOf(jsArg(call, 2));
        if (token == nullptr)
            return jsThrow(realm, PrJsErrorKind_TypeError, "a registry's unregister token cannot be held weakly");
    }
    jsWeakAdd(weak, target, jsArg(call, 1), token);
    return result(call, kJsUndefined);
}

// FinalizationRegistry.prototype.unregister (ecma262/#sec-finalization-registry.prototype.unregister).
bool registryUnregister(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsWeak* weak = jsWeakOf(call->receiver, JsObjectClass_FinalizationRegistry);
    if (weak == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "the receiver is not a FinalizationRegistry");
    JsCell* token = jsWeakCellOf(jsArg(call, 0));
    if (token == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a registry's unregister token cannot be held weakly");
    // The chain of the token's entries, each of which leaves, the last entry taking its place.
    bool removed = false;
    for (uint32_t at = jsRegistryFirst(weak, token); at != kJsNone; at = jsRegistryFirst(weak, token)) {
        jsWeakRemove(weak, at);
        removed = true;
    }
    return result(call, jsBool(removed));
}

JsObject* define(JsRealm* realm, PrStringView name, uint32_t length, JsNativeFn fn, JsObject** prototype) {
    JsHeap* heap = realm->heap;
    *prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    JsObject* constructor = jsNativeCreate(realm, name, length, fn);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(*prototype), 0);
    jsDefineOwn(heap, *prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, *prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag), jsCellValue(jsStringFromText(heap, name)),
        JsPropertyFlag_Configurable);
    jsDefineNamed(realm, realm->global, name, jsCellValue(constructor), JsPropertyFlag_Hidden);
    return constructor;
}

void method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn) {
    jsDefineNamed(realm, target, name, jsCellValue(jsNativeCreate(realm, name, length, fn)), JsPropertyFlag_Hidden);
}

} // namespace

JsCell* PR_NULLABLE jsWeakCellOf(PrJsValue value) {
    if (JsObject* object = jsObjectOf(value))
        return object;
    JsSymbol* symbol = jsSymbolOf(value);
    return symbol != nullptr && !symbol->registered ? symbol : nullptr;
}

JsWeak* jsWeakCreate(JsHeap* heap, JsObject* owner, JsWeakKind kind) {
    JsWeak* weak = static_cast<JsWeak*>(jsAllocate(heap, JsCellKind_Weak, sizeof(JsWeak)));
    weak->weakKind = kind;
    weak->cleanup = kJsUndefined;
    jsAs<JsInternalObject>(owner)->primitive = jsCellValue(weak);
    return weak;
}

JsWeak* PR_NULLABLE jsWeakOf(PrJsValue value, JsObjectClass objectClass) {
    JsObject* object = jsObjectOf(value);
    if (object == nullptr || object->objectClass != objectClass)
        return nullptr;
    return static_cast<JsWeak*>(jsCellOf(jsAs<JsInternalObject>(object)->primitive));
}

uint32_t jsWeakFind(const JsWeak* weak, const JsCell* key) {
    uint32_t found = weak->index.find(uintptr_t(key));
    return found == kArrayMissing ? kJsNone : weak->index.values.data[found];
}

void jsWeakAdd(JsWeak* weak, JsCell* key, PrJsValue value, JsCell* PR_NULLABLE token) {
    jsWriteBarrier(weak);
    if (key->kind == JsCellKind_Object)
        static_cast<JsObject*>(key)->weaklyHeld = true;
    uint32_t at = weak->entries.count;
    if (weak->weakKind == JsWeakKind_Map)
        key->ephemeronKey = true;
    if (weak->weakKind == JsWeakKind_Map || weak->weakKind == JsWeakKind_Set)
        *weak->index.findOrInsert(uintptr_t(key), 0) = at;
    weak->entries.push({
        .key = key,
        .value = value,
        .token = token,
        .sameTokenBefore = kJsNone,
        .sameTokenAfter = kJsNone,
    });
    if (weak->weakKind == JsWeakKind_Registry && token != nullptr)
        linkToken(weak, at);
}

uint32_t jsRegistryFirst(const JsWeak* weak, const JsCell* token) {
    uint32_t found = weak->index.find(uintptr_t(token));
    return found != kArrayMissing ? weak->index.values.data[found] : kJsNone;
}

void jsRegistryRelinkTokens(JsWeak* weak) {
    weak->index.clear();
    for (uint32_t i = 0; i < weak->entries.count; ++i) {
        weak->entries.data[i].sameTokenBefore = kJsNone;
        weak->entries.data[i].sameTokenAfter = kJsNone;
        if (weak->entries.data[i].token != nullptr)
            linkToken(weak, i);
    }
}

void jsWeakRemove(JsWeak* weak, uint32_t entry) {
    bool registry = weak->weakKind == JsWeakKind_Registry;
    if (registry && weak->entries.data[entry].key == nullptr)
        --weak->emptyCells;
    if (registry)
        unlinkToken(weak, entry);
    else
        weak->index.remove(uintptr_t(weak->entries.data[entry].key));
    // The last entry takes the removed one's place, so that the entries stay dense, and what found the last finds it
    // there.
    uint32_t last = weak->entries.count - 1;
    if (entry != last) {
        JsWeakEntry& moved = weak->entries.data[entry];
        moved = weak->entries.data[last];
        if (!registry) {
            *weak->index.findOrInsert(uintptr_t(moved.key), 0) = entry;
        } else if (moved.token != nullptr) {
            if (moved.sameTokenBefore != kJsNone)
                weak->entries.data[moved.sameTokenBefore].sameTokenAfter = entry;
            else
                *weak->index.findOrInsert(uintptr_t(moved.token), 0) = entry;
            if (moved.sameTokenAfter != kJsNone)
                weak->entries.data[moved.sameTokenAfter].sameTokenBefore = entry;
        }
    }
    weak->entries.pop();
}

void jsWeakRefInit(JsRealm* realm) {
    JsObject* refs = nullptr;
    define(realm, "WeakRef", 1, weakRefConstruct, &refs);
    realm->weakRefPrototype = refs;
    method(realm, refs, "deref", 0, weakRefDeref);
    JsObject* registries = nullptr;
    define(realm, "FinalizationRegistry", 1, registryConstruct, &registries);
    realm->finalizationRegistryPrototype = registries;
    method(realm, registries, "register", 2, registryRegister);
    method(realm, registries, "unregister", 1, registryUnregister);
}

void jsWeakRefHeapInit(JsHeap* heap) {
    heap->registryCleanup = cleanupRegistry;
}

} // namespace pr_impl
