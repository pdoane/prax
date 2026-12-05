// The Fetch Standard in lib/js: Headers, Request and Response, over lib/fetch's objects (pr/fetch_api.h), and the File
// API's Blob and File (pr/fetch_blob_js.h).
//
// fetch - https://fetch.spec.whatwg.org/

#pragma once

#include "pr/dom_js.h"
#include "pr/fetch_api.h"
#include "pr/js.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A BodyInit that a binding has read (fetch/#bodyinit-unions), whose bytes it holds until it is reset: a Blob, a
// BufferSource's bytes, which it copies before script can change them, a FormData's encoding and the type that names
// its boundary, URLSearchParams' serialization, or a USVString.
typedef struct PrFetchJsBody {
    PrFetchBodyInit init;
    PrRawString bytes;
    PrRawString type;
    const PrFetchBlob* PR_NULLABLE blob;
} PrFetchJsBody;

// Reads `value` as a BodyInit, which extracting (fetch/#concept-bodyinit-extract) gives the bytes and the type of.
// Returns false with the exception that converting it threw pending.
bool prFetchJsBodyRead(PrJsRealm* realm, PrJsValue value, PrFetchJsBody* out);

// Lets go of what the body holds.
void prFetchJsBodyReset(PrFetchJsBody* body);

// The binding of a realm's Headers, Requests and Responses.
typedef struct PrFetchJs PrFetchJs;

// What a binding is created with.
typedef struct PrFetchJsDesc {
    // The realm's DOM binding, whose abort signals requests and responses follow.
    PrDomJs* dom;

    // Returns the realm's API base URL (html/#api-base-url), serialized, which a request's URL parses against, or the
    // null string for a realm without one. The caller resets it. Null for none.
    PrRawString (*PR_NULLABLE baseUrl)(void* PR_NULLABLE context);

    // Extracts a FormData's body (fetch/#concept-bodyinit-extract): returns true if `value` is a FormData, and writes
    // its multipart/form-data encoding to `bytes` and the type that names its boundary to `type`, which the caller
    // resets. A FormData of any realm of the heap's is one. Null for a realm without FormData.
    bool (*PR_NULLABLE formData)(void* PR_NULLABLE context, PrJsValue value, PrRawString* bytes, PrRawString* type);
    void* PR_NULLABLE context;
} PrFetchJsDesc;

// Defines Blob, File, Headers, Request and Response in the realm of `desc->dom`, which binds DOMException first
// (prWebIdlJsBind).
PrFetchJs* prFetchJsCreate(const PrFetchJsDesc* desc);

// Destroys the binding, before its realm's DOM binding.
void prFetchJsDestroy(PrFetchJs* PR_NULLABLE binding);

// Reads fetch()'s arguments as new Request(input, init) reads them (fetch/#dom-global-fetch), and writes the request,
// with a reference that the caller holds, and the signal that the request follows, valid while the current scope lasts.
// Returns false with a TypeError pending if they do not make a request.
bool prFetchJsRequestRead(PrFetchJs* binding, PrJsValue input, PrJsValue init,
    PrFetchRequest* PR_NULLABLE* PR_NONNULL request, PrDomAbortSignal* PR_NULLABLE* PR_NONNULL signal);

// Returns a Response of the binding's realm, in the current scope, which takes the caller's reference to `response`.
// Once `signal`, if not null, aborts, a read of the response's body rejects with its reason (fetch/#abort-fetch).
PrJsObject* prFetchJsResponse(PrFetchJs* binding, PrFetchResponse* response, PrDomAbortSignal* PR_NULLABLE signal);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
