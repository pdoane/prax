// Symbol: its constructor, its registry, the well-known symbols, and its prototype.
//
// ecma262 - https://tc39.es/ecma262/#sec-symbol-objects

#pragma once

#include "js/src/js_heap.h"
#include "js/src/js_object.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// SymbolDescriptiveString (ecma262/#sec-symboldescriptivestring): "Symbol(description)".
JsString* jsSymbolDescriptiveString(JsHeap* heap, const JsSymbol* symbol);

// Creates the well-known symbols of a heap, which its realms share, and the private name of an error's stack.
void jsSymbolHeapInit(JsHeap* heap);

// Defines Symbol and its prototype.
void jsSymbolInit(JsRealm* realm);

// The key of a well-known symbol.
inline JsKey jsWellKnownKey(const JsHeap* heap, JsWellKnown symbol) {
    return jsKeyName(jsSymbolName(heap->wellKnown[symbol]));
}

} // namespace pr_impl

PR_ASSUME_NONNULL_END
