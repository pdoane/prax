// The File API's Blob and File in lib/js, which other bindings take and make (prFetchJsCreate defines them).
//
// FileAPI - https://w3c.github.io/FileAPI/

#pragma once

#include "pr/fetch_blob.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// The blob that a Blob or a File is, or null for any other value.
const PrFetchBlob* PR_NULLABLE prFetchJsBlobFromValue(PrJsValue value);

// Returns a Blob of the realm, or a File for a blob that is one, in the current scope. It takes the caller's reference
// to `blob`.
PrJsObject* prFetchJsBlob(PrJsRealm* realm, const PrFetchBlob* blob);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
