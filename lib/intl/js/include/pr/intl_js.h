// JavaScript binding of ECMA-402's Intl to lib/js, over lib/intl and lib/locale: the Intl namespace and its services,
// and the locale-sensitive methods of ECMAScript's builtins (ECMA-402 #locale-sensitive-functions), which it replaces
// in each realm that it binds.
//
// ECMA-402 - https://tc39.es/ecma402/

#pragma once

#include "pr/base.h"
#include "pr/js.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// Defines Intl on the realm's global object, and replaces its builtins' locale-sensitive methods with ECMA-402's.
void prIntlJsBind(PrJsRealm* realm);

// Sets the user's preferred languages for every realm of the heap: canonical locale identifiers, most preferred first,
// joined by commas, as prLocaleIdListCanonicalize gives them. The heap keeps a copy. Its default locale
// (prIntlDefaultLocale) is the first of them that is available, or `en-US` until a host sets them. The default time
// zone is the heap's local time zone (prJsHeapLocalTimeZone).
void prIntlJsSetLanguages(PrJsHeap* heap, PrStringView languages);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
