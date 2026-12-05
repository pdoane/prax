// The Encoding Standard's TextDecoder and TextEncoder in lib/js.
//
// encoding - https://encoding.spec.whatwg.org/

#pragma once

#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines TextDecoder and TextEncoder in the realm.
void prCharsetJsBind(PrJsRealm* realm);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
