// The URL Standard's URL and URLSearchParams in lib/js.
//
// url - https://url.spec.whatwg.org/

#pragma once

#include "pr/js.h"
#include "pr/url.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines URL and URLSearchParams in the realm.
void prUrlJsBind(PrJsRealm* realm);

// The list of a URLSearchParams wrapper, or null if `value` is no URLSearchParams, as a body that is one converts.
PrUrlSearchParams* PR_NULLABLE prUrlJsSearchParamsFromValue(PrJsValue value);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
