// Web IDL in lib/js: DOMException, which the bindings of every module throw.
//
// webidl - https://webidl.spec.whatwg.org/

#pragma once

#include "pr/js.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines DOMException and QuotaExceededError on the realm's global object. A realm binds them once, before the modules
// that throw them.
void prWebIdlJsBind(PrJsRealm* realm);

// Returns a new DOMException of the realm named `name`, with `message`, as one to reject a promise with. A
// QuotaExceededError's quota and requested amount are null.
PrJsValue prWebIdlJsDomException(PrJsRealm* realm, PrStringView name, PrStringView message);

// Throws a new DOMException named `name`, with `message`, and returns false, for a native function to return.
bool prWebIdlJsThrow(PrJsRealm* realm, PrStringView name, PrStringView message);

// Throws a new QuotaExceededError (webidl/#quotaexceedederror) with `message`, whose quota and requested amount are NaN
// for null, and returns false.
bool prWebIdlJsThrowQuotaExceeded(PrJsRealm* realm, PrStringView message, double quota, double requested);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
