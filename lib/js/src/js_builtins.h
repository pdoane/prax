// The builtins: the global object of a realm and the intrinsics that it holds.
//
// ecma262 - https://tc39.es/ecma262/

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Fills a realm, whose heap is set, with its global object and intrinsics.
void jsRealmInit(JsRealm* realm);

// Parses and compiles `source` and runs it as a script of `realm`, writing its completion value.
bool jsEvaluate(JsRealm* realm, PrStringView source, PrStringView name, uint32_t firstLine, PrJsValue* out);

// Makes a sloppy function of `realm` from the text of its parameters and its body (prJsFunctionCreate).
bool jsFunctionCreate(JsRealm* realm, PrStringView parameters, PrStringView body, const PrJsValue* PR_NULLABLE scopes,
    uint32_t scopeCount, PrStringView name, uint32_t firstLine, PrJsValue* out);

// Runs `source` as an indirect eval's code (ecma262/#sec-performeval) that `caller`'s code runs: its name and its
// imports are the caller's, or eval's own without a caller.
bool jsEvaluateFrom(JsRealm* realm, PrStringView source, const JsCode* PR_NULLABLE caller, PrJsValue* out);

// Runs `source` as the code of the direct eval `site` of `caller` (JsEvalSite), in `environment`, its caller's at the
// call, with its caller's this, `receiver`, and writes its completion value.
bool jsDirectEval(JsRealm* realm, const JsCode* caller, uint32_t site, JsEnvironment* PR_NULLABLE environment,
    PrJsValue receiver, PrStringView source, PrJsValue* out);

// Defines a constructor's Symbol.species (ecma262/#sec-symbol.species), a getter of the receiver.
void jsDefineSpecies(JsRealm* realm, JsObject* constructor);

// LengthOfArrayLike (ecma262/#sec-lengthofarraylike): the length of an array-like object, ToLength of its length.
bool jsLengthOfArrayLike(JsRealm* realm, JsObject* object, uint64_t* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
