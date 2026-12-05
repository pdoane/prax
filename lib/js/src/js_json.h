// JSON: parse and stringify.
//
// ecma262 - https://tc39.es/ecma262/#sec-json-object

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines the realm's JSON object.
void jsJsonInit(JsRealm* realm);

// Parses `text`, which is WTF-8, as JSON.parse parses a string without a reviver (ecma262/#sec-json.parse), in the
// current scope. Returns false, with a SyntaxError pending, for text that is not JSON.
bool jsJsonParse(JsRealm* realm, PrStringView text, PrJsValue* out);

// Serializes `value` as JSON.stringify serializes it without a replacer or a space (ecma262/#sec-json.stringify):
// writes the text, a string, or undefined for a value that has none. Returns false with the exception that serializing
// threw pending.
bool jsJsonStringify(JsRealm* realm, PrJsValue value, PrJsValue* out);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
