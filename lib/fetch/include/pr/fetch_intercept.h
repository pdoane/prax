// Intercepting fetchers: a fetcher that hands each request to its host. The host answers the request with a response or
// a network error, or passes it on to a next fetcher. Hosts use this to serve their own resources, such as an
// application's files, a test's responses, a captured page, or the parts of a message.

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/fetch.h"
#include "pr/net.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A request for the host to answer, exactly once. `desc` is the request that its fetch was created with, with the URL
// serialized without its fragment and with a null callback and context. The views remain valid until the request is
// answered.
typedef struct PrFetchInterceptRequest {
    PrFetchRequestDesc desc;
} PrFetchInterceptRequest;

// Called on the loop with each request, after prFetchCreate has returned. The host answers each request exactly once,
// with prFetchInterceptRequestRespond, prFetchInterceptRequestFail or prFetchInterceptRequestPass, either during the
// call or later on the loop. Answering frees the request, even if its fetch has been destroyed.
typedef void (*PrFetchInterceptRequestFn)(void* PR_NULLABLE context, PrFetchInterceptRequest* request);

// How an intercepting fetcher runs and whom it asks.
typedef struct PrFetchInterceptDesc {
    PrNet* net;                 // runs the fetches on its loop

    // The clock for the fetches' timings, which must outlive the fetcher. If none is given, the next fetcher's is used,
    // or the network's (prNetClock) if there is no next fetcher.
    const PrClock* PR_NULLABLE clock;

    // Called with each request and `context`.
    PrFetchInterceptRequestFn request;
    void* PR_NULLABLE context;

    // The fetcher that passed requests go to, or null if requests are never passed. It must run on the same network and
    // outlive this fetcher.
    PrFetchNetwork* PR_NULLABLE next;

    // The fetcher's default User-Agent value (prFetchNetworkUserAgent), which is copied. The null view means the next
    // fetcher's value, or kPrFetchDefaultUserAgent if there is no next fetcher.
    PrStringView userAgent;
} PrFetchInterceptDesc;

// A response from the host. The fetch copies it.
typedef struct PrFetchInterceptResponse {
    uint16_t status;
    PrFetchResponseType type;
    const PrFetchHeader* PR_NULLABLE headers;
    uint32_t headerCount;
    PrByteView body;

    // The response's URL after any redirects that the host followed, without its fragment. The null view means the
    // request's URL.
    PrStringView url;
} PrFetchInterceptResponse;

// Creates an intercepting fetcher. Its fetches deliver each response exactly as the host gives it, all at once.
PrFetchNetwork* prFetchInterceptCreate(const PrFetchInterceptDesc* desc);

// Answers the request with `response`.
void prFetchInterceptRequestRespond(PrFetchInterceptRequest* request, const PrFetchInterceptResponse* response);

// Answers the request with a network error. `error` gives the reason and must not be None.
void prFetchInterceptRequestFail(PrFetchInterceptRequest* request, PrNetError error);

// Passes the request on to the next fetcher, which answers it. The next fetcher receives `request->desc` as it is at
// this call, so the host may change it first, for example to send no credentials. The fetcher must have a next fetcher.
void prFetchInterceptRequestPass(PrFetchInterceptRequest* request);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
