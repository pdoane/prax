// Uint8Array's base64 and hex (ecma262/#sec-additional-properties-of-the-uint8array-constructor): fromBase64 and
// fromHex on the constructor, and toBase64, toHex, setFromBase64 and setFromHex on its prototype.
//
// ecma262 - https://tc39.es/ecma262/

#pragma once

#include "js/src/js_heap.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Defines the methods on %Uint8Array% and its prototype, which jsTypedArrayInit defined.
void jsBase64Init(JsRealm* realm);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
