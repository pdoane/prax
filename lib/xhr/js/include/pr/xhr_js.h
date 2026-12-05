// XMLHttpRequest, ProgressEvent and FileReader in lib/js.
//
// xhr - https://xhr.spec.whatwg.org/
// FileAPI - https://w3c.github.io/FileAPI/

#pragma once

#include "pr/dom_js.h"
#include "pr/js.h"
#include "pr/xhr.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The binding of a realm's requests and readers.
typedef struct PrXhrJs PrXhrJs;

// Defines the interfaces in the realm of `dom`, which binds Blob first (prFetchJsCreate). The realm's requests and
// readers fetch and run their tasks through `client`, the client of the realm's window, which must outlive the binding.
// A realm without a client, as one without a window, makes neither, whose constructors throw a TypeError.
PrXhrJs* prXhrJsCreate(PrDomJs* dom, const PrXhrClient* PR_NULLABLE client);

// Destroys the binding, before its realm's DOM binding.
void prXhrJsDestroy(PrXhrJs* PR_NULLABLE binding);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
