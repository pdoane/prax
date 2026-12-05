// Promises: their states and reactions, the jobs that run the reactions, and Promise and its methods.
//
// ecma262 - https://tc39.es/ecma262/#sec-promise-objects

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// The states of a promise, in its `magic`.
enum {
    JsPromiseState_Pending,
    JsPromiseState_Fulfilled,
    JsPromiseState_Rejected,
};
typedef uint8_t JsPromiseState;

// Creates a pending promise of %Promise%.
JsInternalObject* jsPromiseCreate(JsRealm* realm);

// Resolves a promise as its resolve function does: with a thenable, it follows the thenable in a job.
bool jsPromiseResolve(JsRealm* realm, JsInternalObject* promise, PrJsValue resolution);

// RejectPromise (ecma262/#sec-rejectpromise).
void jsPromiseReject(JsRealm* realm, JsInternalObject* promise, PrJsValue reason);

// Sets the promise's [[PromiseIsHandled]] (webidl/#mark-a-promise-as-handled).
void jsPromiseMarkHandled(JsInternalObject* promise);

// PromiseResolve (ecma262/#sec-promise-resolve) with %Promise%: the value if it is a promise of %Promise%, or a promise
// resolved with it.
bool jsPromiseResolveValue(JsRealm* realm, PrJsValue value, JsInternalObject* PR_NULLABLE* PR_NONNULL out);

// PerformPromiseThen (ecma262/#sec-performpromisethen) without a result capability: calls one of the handlers in a job
// once the promise settles.
void jsPromiseThen(JsRealm* realm, JsInternalObject* promise, PrJsValue onFulfilled, PrJsValue onRejected);

// Defines Promise and its prototype.
void jsPromiseInit(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
