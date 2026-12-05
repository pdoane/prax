// Explicit resource management. A DisposeCapability's resources are triples of a value, its method and its
// JsDisposeHint in `elements`, in the order they were added. While it disposes of them, `length` counts the triples
// that remain, `magic` holds its DisposeFlags, and `primitive` the value that the completion threw. A DisposableStack
// or an AsyncDisposableStack holds its capability in `target`, and its state in `magic`: 1 once it is disposed.
//
// tc39/proposal-explicit-resource-management - https://tc39.es/proposal-explicit-resource-management/

#include "js/src/js_dispose.h"

#include "js/src/js_interp.h"
#include "js/src/js_iterator.h"
#include "js/src/js_object.h"
#include "js/src/js_promise.h"
#include "js/src/js_symbol.h"

namespace pr_impl {

namespace {

// What a disposal in progress knows, in its capability's `magic`.
enum {
    DisposeFlag_Thrown = 1 << 0,        // the completion is a throw, of `primitive`
    DisposeFlag_NeedsAwait = 1 << 1,    // a resource without a method awaits before the next sync one, or the end
    DisposeFlag_HasAwaited = 1 << 2,    // an async resource's method awaited
};
typedef uint32_t DisposeFlags;

constexpr uint32_t kResourceSize = 3;

bool result(JsCallInfo* call, PrJsValue value) {
    call->result = value;
    return true;
}

JsNativeObject* method(JsRealm* realm, JsObject* target, PrStringView name, uint32_t length, JsNativeFn fn,
        uint32_t magic = 0) {
    JsNativeObject* function = jsNativeCreate(realm, name, length, fn, magic);
    jsDefineNamed(realm, target, name, jsCellValue(function), JsPropertyFlag_Hidden);
    return function;
}

// Takes the exception that is pending, and returns false if it is one that stops script, which stays pending.
bool takeException(JsHeap* heap, PrJsValue* out) {
    if (heap->terminating)
        return false;
    *out = jsExceptionTake(heap);
    return true;
}

// A new SuppressedError (ecma262/#sec-suppressederror-objects) of `error`, which suppresses `suppressed`.
PrJsValue suppressedError(JsRealm* realm, PrJsValue error, PrJsValue suppressed) {
    JsHeap* heap = realm->heap;
    JsObject* object = jsObjectCreate(heap, realm->errorPrototypes[PrJsErrorKind_SuppressedError], JsObjectClass_Error);
    jsErrorCaptureStack(heap, object, nullptr);
    jsDefineNamed(realm, object, "error", error, JsPropertyFlag_Hidden);
    jsDefineNamed(realm, object, "suppressed", suppressed, JsPropertyFlag_Hidden);
    return jsCellValue(object);
}

// Adds a resource to the capability.
void addResource(JsInternalObject* capability, PrJsValue value, PrJsValue disposer, JsDisposeHint hint) {
    jsWriteBarrier(capability);
    capability->elements.push(value);
    capability->elements.push(disposer);
    capability->elements.push(jsNumber(hint));
}

// The function of an async resource whose method is its Symbol.dispose: calls the method, and gives a promise fulfilled
// with undefined, or rejected with what it throws (ecma262/#sec-getdisposemethod). The method is the function's
// `primitive`.
bool asyncFromSyncDispose(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* promise = jsPromiseCreate(realm);
    call->result = jsCellValue(promise);
    PrJsValue ignored = kJsUndefined;
    if (jsCall(realm, call->callee->primitive, call->receiver, nullptr, 0, &ignored))
        return jsPromiseResolve(realm, promise, kJsUndefined);
    PrJsValue error = kJsUndefined;
    if (!takeException(call->heap, &error))
        return false;
    jsPromiseReject(realm, promise, error);
    return true;
}

// GetDisposeMethod (ecma262/#sec-getdisposemethod): a value's Symbol.dispose, or for an async hint its
// Symbol.asyncDispose, or else a function of its Symbol.dispose that gives a promise.
bool disposeMethod(JsRealm* realm, PrJsValue value, JsDisposeHint hint, PrJsValue* out) {
    JsHeap* heap = realm->heap;
    if (hint == JsDisposeHint_Async) {
        if (!jsGetMethod(realm, value, jsWellKnownKey(heap, JsWellKnown_AsyncDispose), out))
            return false;
        if (!jsIsUndefined(*out))
            return true;
        if (!jsGetMethod(realm, value, jsWellKnownKey(heap, JsWellKnown_Dispose), out))
            return false;
        if (jsIsUndefined(*out))
            return true;
        JsNativeObject* function = jsNativeCreate(realm, "", 0, asyncFromSyncDispose);
        function->primitive = *out;
        *out = jsCellValue(function);
        return true;
    }
    return jsGetMethod(realm, value, jsWellKnownKey(heap, JsWellKnown_Dispose), out);
}

// Joins what a method threw, or an await rejected with, to the disposal's completion.
void joinError(JsRealm* realm, JsInternalObject* capability, PrJsValue error) {
    if ((capability->magic & DisposeFlag_Thrown) != 0) {
        capability->primitive = suppressedError(realm, error, capability->primitive);
    } else {
        capability->magic |= DisposeFlag_Thrown;
        capability->primitive = error;
    }
    // The disposals that came before ran script, which can have made the capability old.
    jsWriteBarrier(capability);
}

// ---------------------------------------------------------------------------------------------------------------------
// DisposableStack and AsyncDisposableStack

constexpr uint32_t kStackDisposed = 1;

// The receiver as a stack of `objectClass`, or a TypeError.
JsInternalObject* PR_NULLABLE thisStack(JsCallInfo* call, JsObjectClass objectClass) {
    JsObject* object = jsObjectOf(call->receiver);
    if (object == nullptr || object->objectClass != objectClass) {
        jsThrow(call->realm, PrJsErrorKind_TypeError,
            objectClass == JsObjectClass_DisposableStack ? "the receiver is not a DisposableStack" :
                "the receiver is not an AsyncDisposableStack");
        return nullptr;
    }
    return jsAs<JsInternalObject>(object);
}

// The receiver as a stack of `objectClass` that is not disposed, or a TypeError or a ReferenceError.
JsInternalObject* PR_NULLABLE pendingStack(JsCallInfo* call, JsObjectClass objectClass) {
    JsInternalObject* stack = thisStack(call, objectClass);
    if (stack != nullptr && stack->magic == kStackDisposed) {
        jsThrow(call->realm, PrJsErrorKind_ReferenceError, "the stack is disposed");
        return nullptr;
    }
    return stack;
}

JsInternalObject* stackCreate(JsRealm* realm, JsObject* prototype, JsObjectClass objectClass) {
    JsInternalObject* stack = jsObjectCreateAs<JsInternalObject>(realm->heap, prototype, objectClass);
    stack->target = jsDisposeCapabilityCreate(realm->heap);
    return stack;
}

JsInternalObject* capabilityOf(JsInternalObject* stack) {
    return jsAs<JsInternalObject>(stack->target);
}

bool isCallable(PrJsValue value) {
    JsObject* object = jsObjectOf(value);
    return object != nullptr && jsIsCallable(object);
}

// DisposableStack (ecma262/#sec-disposablestack) and AsyncDisposableStack (ecma262/#sec-asyncdisposablestack), by the
// magic: the stack's JsObjectClass.
bool stackConstruct(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    bool sync = objectClass == JsObjectClass_DisposableStack;
    if (!call->construct)
        return jsThrow(realm, PrJsErrorKind_TypeError,
            sync ? "DisposableStack is called without new" : "AsyncDisposableStack is called without new");
    JsObject* prototype = nullptr;
    auto intrinsic = [sync](const JsRealm* r) {
        return sync ? r->disposableStackPrototype : r->asyncDisposableStackPrototype;
    };
    if (!jsPrototypeFromConstructor(realm, call->newTarget, intrinsic, &prototype))
        return false;
    return result(call, jsCellValue(stackCreate(realm, prototype, objectClass)));
}

// get disposed (ecma262/#sec-get-disposablestack.prototype.disposed), of either stack by the magic: its JsObjectClass.
bool stackDisposed(JsCallInfo* call) {
    JsInternalObject* stack = thisStack(call, JsObjectClass(call->callee->magic));
    return stack != nullptr && result(call, jsBool(stack->magic == kStackDisposed));
}

// use (ecma262/#sec-disposablestack.prototype.use), of either stack by the magic: its JsObjectClass.
bool stackUse(JsCallInfo* call) {
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    JsInternalObject* stack = pendingStack(call, objectClass);
    JsDisposeHint hint = objectClass == JsObjectClass_DisposableStack ? JsDisposeHint_Sync : JsDisposeHint_Async;
    return stack != nullptr && jsAddDisposableResource(call->realm, capabilityOf(stack), jsArg(call, 0), hint) &&
        result(call, jsArg(call, 0));
}

// The function that adopt adds, which calls onDispose with the value: the value in `primitive`, and onDispose in
// `target`.
bool adoptedDispose(JsCallInfo* call) {
    PrJsValue value = call->callee->primitive;
    return jsCall(call->realm, jsCellValue(call->callee->target), kJsUndefined, &value, 1, &call->result);
}

// adopt (ecma262/#sec-disposablestack.prototype.adopt), of either stack by the magic: its JsObjectClass.
bool stackAdopt(JsCallInfo* call) {
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    JsInternalObject* stack = pendingStack(call, objectClass);
    if (stack == nullptr)
        return false;
    PrJsValue onDispose = jsArg(call, 1);
    if (!isCallable(onDispose))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "adopt takes a function");
    JsNativeObject* disposer = jsNativeCreate(call->realm, "", 0, adoptedDispose);
    disposer->primitive = jsArg(call, 0);
    disposer->target = jsObjectOf(onDispose);
    JsDisposeHint hint = objectClass == JsObjectClass_DisposableStack ? JsDisposeHint_Sync : JsDisposeHint_Async;
    addResource(capabilityOf(stack), kJsUndefined, jsCellValue(disposer), hint);
    return result(call, jsArg(call, 0));
}

// defer (ecma262/#sec-disposablestack.prototype.defer), of either stack by the magic: its JsObjectClass.
bool stackDefer(JsCallInfo* call) {
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    JsInternalObject* stack = pendingStack(call, objectClass);
    if (stack == nullptr)
        return false;
    if (!isCallable(jsArg(call, 0)))
        return jsThrow(call->realm, PrJsErrorKind_TypeError, "defer takes a function");
    JsDisposeHint hint = objectClass == JsObjectClass_DisposableStack ? JsDisposeHint_Sync : JsDisposeHint_Async;
    addResource(capabilityOf(stack), kJsUndefined, jsArg(call, 0), hint);
    return result(call, kJsUndefined);
}

// move (ecma262/#sec-disposablestack.prototype.move), of either stack by the magic: its JsObjectClass. The new stack
// takes the resources, and the receiver is disposed of none.
bool stackMove(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsObjectClass objectClass = JsObjectClass(call->callee->magic);
    JsInternalObject* stack = pendingStack(call, objectClass);
    if (stack == nullptr)
        return false;
    JsObject* prototype = realm->asyncDisposableStackPrototype;
    if (objectClass == JsObjectClass_DisposableStack)
        prototype = realm->disposableStackPrototype;
    JsInternalObject* moved = jsObjectCreateAs<JsInternalObject>(call->heap, prototype, objectClass);
    moved->target = stack->target;
    jsWriteBarrier(stack);
    stack->target = jsDisposeCapabilityCreate(call->heap);
    stack->magic = kStackDisposed;
    return result(call, jsCellValue(moved));
}

// DisposableStack.prototype.dispose (ecma262/#sec-disposablestack.prototype.dispose).
bool stackDispose(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* stack = thisStack(call, JsObjectClass_DisposableStack);
    if (stack == nullptr)
        return false;
    call->result = kJsUndefined;
    if (stack->magic == kStackDisposed)
        return true;
    stack->magic = kStackDisposed;
    JsInternalObject* capability = capabilityOf(stack);
    jsDisposeBegin(capability, false, kJsUndefined);
    bool awaits = false;
    PrJsValue awaited = kJsUndefined;
    if (!jsDisposeStep(realm, capability, &awaits, &awaited))
        return false;
    PR_ASSERT(!awaits);
    bool thrown = false;
    PrJsValue error = kJsUndefined;
    jsDisposeEnd(capability, &thrown, &error);
    return !thrown || jsThrowValue(call->heap, error);
}

bool runAsyncDisposal(JsRealm* realm, JsInternalObject* capability, JsInternalObject* promise);

// The functions that an async disposal's await calls, by the magic: 1 for a rejection. Each holds the capability in its
// target and the promise of disposeAsync in its home.
bool asyncDisposalResumed(JsCallInfo* call) {
    JsInternalObject* capability = jsAs<JsInternalObject>(call->callee->target);
    jsDisposeAwaited(call->realm, capability, call->callee->magic == 1, jsArg(call, 0));
    call->result = kJsUndefined;
    return runAsyncDisposal(call->realm, capability, jsAs<JsInternalObject>(call->callee->home));
}

// Runs an async disposal until it awaits, which resumes it, or ends, which settles `promise`.
bool runAsyncDisposal(JsRealm* realm, JsInternalObject* capability, JsInternalObject* promise) {
    for (;;) {
        bool awaits = false;
        PrJsValue awaited = kJsUndefined;
        if (!jsDisposeStep(realm, capability, &awaits, &awaited))
            return false;
        if (!awaits) {
            bool thrown = false;
            PrJsValue value = kJsUndefined;
            jsDisposeEnd(capability, &thrown, &value);
            if (thrown) {
                jsPromiseReject(realm, promise, value);
                return true;
            }
            return jsPromiseResolve(realm, promise, kJsUndefined);
        }
        JsInternalObject* wrapper = nullptr;
        if (!jsPromiseResolveValue(realm, awaited, &wrapper)) {
            PrJsValue error = kJsUndefined;
            if (!takeException(realm->heap, &error))
                return false;
            jsDisposeAwaited(realm, capability, true, error);
            continue;
        }
        JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, asyncDisposalResumed, 0);
        onFulfilled->target = capability;
        onFulfilled->home = promise;
        JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, asyncDisposalResumed, 1);
        onRejected->target = capability;
        onRejected->home = promise;
        jsPromiseThen(realm, wrapper, jsCellValue(onFulfilled), jsCellValue(onRejected));
        return true;
    }
}

// AsyncDisposableStack.prototype.disposeAsync (ecma262/#sec-asyncdisposablestack.prototype.disposeAsync): a promise of
// the disposal, which rejects for a receiver that is not a stack.
bool stackDisposeAsync(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsInternalObject* promise = jsPromiseCreate(realm);
    call->result = jsCellValue(promise);
    JsInternalObject* stack = thisStack(call, JsObjectClass_AsyncDisposableStack);
    if (stack == nullptr) {
        PrJsValue error = kJsUndefined;
        if (!takeException(call->heap, &error))
            return false;
        jsPromiseReject(realm, promise, error);
        return true;
    }
    if (stack->magic == kStackDisposed)
        return jsPromiseResolve(realm, promise, kJsUndefined);
    stack->magic = kStackDisposed;
    JsInternalObject* capability = capabilityOf(stack);
    jsDisposeBegin(capability, false, kJsUndefined);
    return runAsyncDisposal(realm, capability, promise);
}

// ---------------------------------------------------------------------------------------------------------------------
// The iterators' disposal

// Iterator.prototype[Symbol.dispose]
// (tc39/proposal-explicit-resource-management/#sec-%iteratorprototype%-%symbol.dispose%): calls the receiver's return,
// if it has one.
bool iteratorDispose(JsCallInfo* call) {
    PrJsValue returnMethod = kJsUndefined;
    if (!jsGetMethod(call->realm, call->receiver, jsKeyName(jsNameFromText(call->heap, "return")), &returnMethod))
        return false;
    PrJsValue ignored = kJsUndefined;
    if (!jsIsUndefined(returnMethod) && !jsCall(call->realm, returnMethod, call->receiver, nullptr, 0, &ignored))
        return false;
    return result(call, kJsUndefined);
}

// The functions that settle %AsyncIteratorPrototype%[Symbol.asyncDispose]'s promise, in their home, as return's result
// settles, by the magic: fulfilled with undefined, or 1 for rejected with the reason.
bool asyncIteratorDisposed(JsCallInfo* call) {
    JsInternalObject* promise = jsAs<JsInternalObject>(call->callee->home);
    call->result = kJsUndefined;
    if (call->callee->magic == 1) {
        jsPromiseReject(call->realm, promise, jsArg(call, 0));
        return true;
    }
    return jsPromiseResolve(call->realm, promise, kJsUndefined);
}

// %AsyncIteratorPrototype%[Symbol.asyncDispose] (ecma262/#sec-%asynciteratorprototype%-%symbol.asyncdispose%): a
// promise of the receiver's return, fulfilled with undefined.
bool asyncIteratorDispose(JsCallInfo* call) {
    JsRealm* realm = call->realm;
    JsHeap* heap = call->heap;
    JsInternalObject* promise = jsPromiseCreate(realm);
    call->result = jsCellValue(promise);
    PrJsValue returnMethod = kJsUndefined;
    PrJsValue answer = kJsUndefined;
    JsInternalObject* wrapper = nullptr;
    bool ok = jsGetMethod(realm, call->receiver, jsKeyName(jsNameFromText(heap, "return")), &returnMethod);
    if (ok && jsIsUndefined(returnMethod))
        return jsPromiseResolve(realm, promise, kJsUndefined);
    ok = ok && jsCall(realm, returnMethod, call->receiver, nullptr, 0, &answer) && jsPromiseResolveValue(realm, answer, &wrapper);
    if (!ok) {
        PrJsValue error = kJsUndefined;
        if (!takeException(heap, &error))
            return false;
        jsPromiseReject(realm, promise, error);
        return true;
    }
    JsNativeObject* onFulfilled = jsNativeCreate(realm, "", 1, asyncIteratorDisposed, 0);
    onFulfilled->home = promise;
    JsNativeObject* onRejected = jsNativeCreate(realm, "", 1, asyncIteratorDisposed, 1);
    onRejected->home = promise;
    jsPromiseThen(realm, wrapper, jsCellValue(onFulfilled), jsCellValue(onRejected));
    return true;
}

// Defines a stack class: its constructor, prototype and methods, whose dispose is `disposeName` and the symbol
// `disposeSymbol` too.
JsObject* defineStack(JsRealm* realm, PrStringView name, JsObjectClass objectClass, PrStringView disposeName,
        JsNativeFn dispose, JsWellKnown disposeSymbol) {
    JsHeap* heap = realm->heap;
    JsObject* prototype = jsObjectCreate(heap, realm->objectPrototype, JsObjectClass_Plain);
    JsNativeObject* constructor = jsNativeCreate(realm, name, 0, stackConstruct, objectClass);
    constructor->isConstructor = true;
    jsDefineOwn(heap, constructor, jsKeyName(heap->namePrototype), jsCellValue(prototype), 0);
    jsDefineOwn(heap, prototype, jsKeyName(heap->nameConstructor), jsCellValue(constructor), JsPropertyFlag_Hidden);
    jsDefineNamed(realm, realm->global, name, jsCellValue(constructor), JsPropertyFlag_Hidden);
    JsAccessor* disposed = static_cast<JsAccessor*>(jsAllocate(heap, JsCellKind_Accessor, sizeof(JsAccessor)));
    disposed->getter = jsCellValue(jsNativeCreate(realm, "get disposed", 0, stackDisposed, objectClass));
    disposed->setter = kJsUndefined;
    jsDefineNamed(realm, prototype, "disposed", jsCellValue(disposed),
        JsPropertyFlag_Configurable | JsPropertyFlag_Accessor);
    JsNativeObject* disposer = method(realm, prototype, disposeName, 0, dispose);
    method(realm, prototype, "use", 1, stackUse, objectClass);
    method(realm, prototype, "adopt", 2, stackAdopt, objectClass);
    method(realm, prototype, "defer", 1, stackDefer, objectClass);
    method(realm, prototype, "move", 0, stackMove, objectClass);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, disposeSymbol), jsCellValue(disposer), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, prototype, jsWellKnownKey(heap, JsWellKnown_ToStringTag),
        jsCellValue(jsStringFromText(heap, name)), JsPropertyFlag_Configurable);
    return prototype;
}

} // namespace

JsInternalObject* jsDisposeCapabilityCreate(JsHeap* heap) {
    return jsObjectCreateAs<JsInternalObject>(heap, nullptr, JsObjectClass_DisposeCapability);
}

bool jsAddDisposableResource(JsRealm* realm, JsInternalObject* capability, PrJsValue value, JsDisposeHint hint) {
    // CreateDisposableResource (ecma262/#sec-createdisposableresource).
    if (jsIsNullish(value)) {
        if (hint == JsDisposeHint_Async)
            addResource(capability, kJsUndefined, kJsUndefined, hint);
        return true;
    }
    if (jsObjectOf(value) == nullptr)
        return jsThrow(realm, PrJsErrorKind_TypeError, "a disposable resource is not an object");
    PrJsValue disposer = kJsUndefined;
    if (!disposeMethod(realm, value, hint, &disposer))
        return false;
    if (jsIsUndefined(disposer))
        return jsThrow(realm, PrJsErrorKind_TypeError, "a disposable resource has no dispose method");
    addResource(capability, value, disposer, hint);
    return true;
}

void jsDisposeBegin(JsInternalObject* capability, bool thrown, PrJsValue value) {
    capability->length = capability->elements.count / kResourceSize;
    capability->magic = thrown ? DisposeFlag_Thrown : 0;
    jsWriteBarrier(capability);
    capability->primitive = thrown ? value : kJsUndefined;
}

bool jsDisposeStep(JsRealm* realm, JsInternalObject* capability, bool* awaits, PrJsValue* awaited) {
    *awaits = false;
    *awaited = kJsUndefined;
    while (capability->length != 0) {
        uint32_t at = (capability->length - 1) * kResourceSize;
        PrJsValue value = capability->elements.data[at];
        PrJsValue disposer = capability->elements.data[at + 1];
        JsDisposeHint hint = JsDisposeHint(jsNumberOf(capability->elements.data[at + 2]));
        // A sync resource after one without a method waits for the await that that one owes.
        if (hint == JsDisposeHint_Sync && (capability->magic & DisposeFlag_NeedsAwait) != 0 &&
                (capability->magic & DisposeFlag_HasAwaited) == 0) {
            capability->magic &= ~uint32_t(DisposeFlag_NeedsAwait);
            *awaits = true;
            return true;
        }
        --capability->length;
        if (jsIsUndefined(disposer)) {
            capability->magic |= DisposeFlag_NeedsAwait;
            continue;
        }
        PrJsValue answer = kJsUndefined;
        if (!jsCall(realm, disposer, value, nullptr, 0, &answer)) {
            PrJsValue error = kJsUndefined;
            if (!takeException(realm->heap, &error))
                return false;
            joinError(realm, capability, error);
            continue;
        }
        if (hint == JsDisposeHint_Async) {
            capability->magic |= DisposeFlag_HasAwaited;
            *awaits = true;
            *awaited = answer;
            return true;
        }
    }
    if ((capability->magic & DisposeFlag_NeedsAwait) != 0 && (capability->magic & DisposeFlag_HasAwaited) == 0) {
        capability->magic &= ~uint32_t(DisposeFlag_NeedsAwait);
        *awaits = true;
    }
    return true;
}

void jsDisposeAwaited(JsRealm* realm, JsInternalObject* capability, bool rejected, PrJsValue value) {
    if (rejected)
        joinError(realm, capability, value);
}

void jsDisposeEnd(JsInternalObject* capability, bool* thrown, PrJsValue* value) {
    *thrown = (capability->magic & DisposeFlag_Thrown) != 0;
    *value = capability->primitive;
    capability->elements.reset();
    capability->length = 0;
    capability->magic = 0;
    capability->primitive = kJsUndefined;
}

void jsDisposeInit(JsRealm* realm) {
    JsHeap* heap = realm->heap;
    realm->disposableStackPrototype = defineStack(realm, "DisposableStack", JsObjectClass_DisposableStack, "dispose",
        stackDispose, JsWellKnown_Dispose);
    realm->asyncDisposableStackPrototype = defineStack(realm, "AsyncDisposableStack",
        JsObjectClass_AsyncDisposableStack, "disposeAsync", stackDisposeAsync, JsWellKnown_AsyncDispose);

    jsDefineOwn(heap, realm->iteratorPrototype, jsWellKnownKey(heap, JsWellKnown_Dispose),
        jsCellValue(jsNativeCreate(realm, "[Symbol.dispose]", 0, iteratorDispose)), JsPropertyFlag_Hidden);
    jsDefineOwn(heap, realm->asyncIteratorPrototype, jsWellKnownKey(heap, JsWellKnown_AsyncDispose),
        jsCellValue(jsNativeCreate(realm, "[Symbol.asyncDispose]", 0, asyncIteratorDispose)), JsPropertyFlag_Hidden);
}

} // namespace pr_impl
