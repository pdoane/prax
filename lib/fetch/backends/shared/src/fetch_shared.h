// What the fetcher backends share: the header lists that a fetch owns, and the checks of main fetch (fetch/#main-fetch)
// that every backend applies to a response before it delivers the response.

#pragma once

#include "pr/fetch.h"
#include "pr/raw_array.h"
#include "pr/raw_string.h"

PR_ASSUME_NONNULL_BEGIN

namespace pr_impl {

// Header names and values that a fetch owns, and views of them in the same order. The views are valid until the list
// changes.
struct FetchHeaderList {
    RawArray<PrRawString> names;
    RawArray<PrRawString> values;
    RawArray<PrFetchHeader> views;
};

// Appends a copy of a header, or of each of `count` headers.
void fetchHeadersAdd(FetchHeaderList* list, PrStringView name, PrStringView value);
void fetchHeadersAppend(FetchHeaderList* list, const PrFetchHeader* PR_NULLABLE headers, uint32_t count);

// Removes every header and keeps the storage, or frees the storage.
void fetchHeadersClear(FetchHeaderList* list);
void fetchHeadersReset(FetchHeaderList* list);

// Returns the value of the first header named `name`, or the null view if the list has none.
PrStringView fetchHeadersFind(const FetchHeaderList* list, PrStringView name);

// Returns the value of the only header named `name`, or the null view if the list has none or more than one. A CORS
// response header that is sent twice combines to a value that matches nothing.
PrStringView fetchHeadersFindOnly(const FetchHeaderList* list, PrStringView name);

// Returns true if a response with `headers` passes the CORS check (fetch/#cors-check) for a request whose credentials
// mode is `credentials` and whose origin serializes as `origin` (fetch/#serializing-a-request-origin).
bool fetchPassesCors(const FetchHeaderList* headers, PrFetchCredentials credentials, PrStringView origin);

// A response that main fetch checks before the fetch delivers it.
struct FetchResponseCheck {
    PrStringView url;                       // the response's URL
    const FetchHeaderList* headers;         // the response's headers

    // The request's serialized origin, "null" for an opaque origin, which the cross-origin resource policy check reads,
    // and the origin that the CORS check compares, which is "null" too if the request's origin is tainted
    // (fetch/#serializing-a-request-origin).
    PrStringView origin;
    PrStringView corsOrigin;

    PrFetchDestination destination;
    PrFetchCredentials credentials;
    PrFetchEmbedderPolicy embedderPolicy;   // the embedder policy of the request's client
    PrFetchResponseType tainting;           // the response tainting (fetch/#concept-request-response-tainting)
    bool includesCredentials;               // fetch/#response-request-includes-credentials (fetchIncludesCredentials)
    bool redirectFollowed;                  // true for a redirect that the fetch follows, which is not the final one
};

// Returns true if the response's request includes credentials (fetch/#response-request-includes-credentials). That
// requires a credentials mode that includes them for the URL's origin, and an embedder policy that allows them
// (fetch/#cross-origin-embedder-policy-allows-credentials). Credentialless does not allow them for a no-cors request to
// another origin.
bool fetchIncludesCredentials(PrFetchCredentials credentials, PrFetchMode mode, PrFetchEmbedderPolicy embedderPolicy,
    PrFetchResponseType tainting);

// Returns true if the response may be delivered: the response to a CORS request passes the CORS check
// (fetch/#cors-check), an opaque response passes the cross-origin resource policy check
// (fetch/#cross-origin-resource-policy-check), and the final response has a MIME type that its destination accepts
// (prFetchIsBlockedByMimeType). A fetch whose response is refused fails with a network error.
bool fetchAdmitsResponse(const FetchResponseCheck& check);

} // namespace pr_impl

PR_ASSUME_NONNULL_END
