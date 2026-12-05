// The Fetch API's objects (fetch/#fetch-api): Headers, Request and Response, with their bodies, whose state and steps a
// script binding presents. A binding converts script's values to the C types here, and back.
//
// A body is held whole: its bytes, read once. Each object is reference counted and single-threaded.
//
// fetch - https://fetch.spec.whatwg.org/

#pragma once

#include "pr/base.h"
#include "pr/byte_view.h"
#include "pr/fetch.h"
#include "pr/fetch_blob.h"
#include "pr/raw_string.h"
#include "pr/status.h"
#include "pr/string_view.h"

PR_ASSUME_NONNULL_BEGIN

#if defined(__cplusplus)
extern "C" {
#endif

// A Headers object's header list, a Request's or a Response's body, and the request and the response that a Request and
// a Response hold, each of which keeps its state and does its steps whatever presents it.
typedef struct PrFetchHeaders PrFetchHeaders;
typedef struct PrFetchBody PrFetchBody;
typedef struct PrFetchRequest PrFetchRequest;
typedef struct PrFetchResponse PrFetchResponse;

// ---------------------------------------------------------------------------------------------------------------------
// The names of the enumerations of RequestInit (fetch/#requestinit) and of a response's type
//
// Each FromName function returns false for a name that is not one of the enumeration's.

// The name of each value of an enumeration, and the value that a name names.
bool prFetchModeFromName(PrStringView name, PrFetchMode* out);
PrStringView prFetchModeName(PrFetchMode mode);
bool prFetchCredentialsFromName(PrStringView name, PrFetchCredentials* out);
PrStringView prFetchCredentialsName(PrFetchCredentials credentials);
bool prFetchCacheFromName(PrStringView name, PrFetchCache* out);
PrStringView prFetchCacheName(PrFetchCache cache);
bool prFetchRedirectFromName(PrStringView name, PrFetchRedirect* out);
PrStringView prFetchRedirectName(PrFetchRedirect redirect);

// A referrer policy's name (referrer-policy/#enumdef-referrerpolicy), the empty string for the default policy.
bool prFetchReferrerPolicyFromName(PrStringView name, PrFetchReferrerPolicy* out);
PrStringView prFetchReferrerPolicyName(PrFetchReferrerPolicy policy);

// ---------------------------------------------------------------------------------------------------------------------
// Headers (fetch/#headers-class)

// What a Headers object lets script change (fetch/#concept-headers-guard).
enum {
    PrFetchHeadersGuard_None,
    PrFetchHeadersGuard_Request,            // ignores forbidden request headers
    PrFetchHeadersGuard_RequestNoCors,      // keeps only no-CORS-safelisted request headers
    PrFetchHeadersGuard_Response,           // ignores forbidden response headers
    PrFetchHeadersGuard_Immutable,          // refuses every change
};
typedef uint8_t PrFetchHeadersGuard;

// Creates an empty header list with `guard`. The caller holds the one reference.
PrFetchHeaders* prFetchHeadersCreate(PrFetchHeadersGuard guard);

// Adds or releases a reference. The last release frees the headers.
void prFetchHeadersRetain(PrFetchHeaders* headers);
void prFetchHeadersRelease(PrFetchHeaders* PR_NULLABLE headers);

// The guard that the headers were created with, or that their request or response set.
PrFetchHeadersGuard prFetchHeadersGuard(const PrFetchHeaders* headers);

// The operations of Headers (fetch/#dom-headers-append and the others): a name and a value are ByteStrings. Each
// returns Syntax for a name or a value that a header cannot have, and ReadOnly for immutable headers, which a binding
// throws as a TypeError. A header that the guard does not let script set is ignored, which is Ok.
PrStatus prFetchHeadersAppend(PrFetchHeaders* headers, PrStringView name, PrStringView value);
PrStatus prFetchHeadersDelete(PrFetchHeaders* headers, PrStringView name);
PrStatus prFetchHeadersSet(PrFetchHeaders* headers, PrStringView name, PrStringView value);

// get(name), which writes the values of the headers that `name` names, joined with ", ", or the null string for none
// (fetch/#concept-header-list-get), and has(name). Each returns Syntax for a name that a header cannot have.
PrStatus prFetchHeadersValue(const PrFetchHeaders* headers, PrStringView name, PrRawString* out);
PrStatus prFetchHeadersHas(const PrFetchHeaders* headers, PrStringView name, bool* out);

// The values of the headers named Set-Cookie (fetch/#dom-headers-getsetcookie): their count, and one of them.
uint32_t prFetchHeadersSetCookieCount(const PrFetchHeaders* headers);
PrStringView prFetchHeadersSetCookie(const PrFetchHeaders* headers, uint32_t index);

// The header list (fetch/#concept-header-list), in order, with each name as the first header of the name has it. The
// array is valid until the headers change.
const PrFetchHeader* PR_NULLABLE prFetchHeadersList(PrFetchHeaders* headers, uint32_t* count);

// The sorted and combined list that headers iterate (fetch/#concept-header-list-sort-and-combine): each name lowered,
// once, with its values joined, except each Set-Cookie header, which stands alone. The array is valid until the headers
// change.
const PrFetchHeader* PR_NULLABLE prFetchHeadersSorted(PrFetchHeaders* headers, uint32_t* count);

// ---------------------------------------------------------------------------------------------------------------------
// Bodies (fetch/#bodies)

// What a body is extracted from (fetch/#concept-bodyinit-extract): bytes, as a BufferSource gives them, a blob, a
// form's application/x-www-form-urlencoded serialization, its multipart/form-data encoding, text, or a JSON text, as
// Response.json() serializes its data.
enum {
    PrFetchBodyKind_Bytes,
    PrFetchBodyKind_Blob,
    PrFetchBodyKind_Form,
    PrFetchBodyKind_Multipart,
    PrFetchBodyKind_Text,
    PrFetchBodyKind_Json,
};
typedef uint8_t PrFetchBodyKind;

// A body's source: `bytes`, which are UTF-8 for text, or `blob`. A multipart body has the type that names its boundary.
typedef struct PrFetchBodyInit {
    PrFetchBodyKind kind;
    PrByteView bytes;
    const PrFetchBlob* PR_NULLABLE blob;
    PrStringView multipartType;
} PrFetchBodyInit;

// The bytes that `init` extracts, and the type that it gives them, or the null view for a type that it does not give.
// Each is valid while `init`'s bytes or blob live.
PrByteView prFetchBodyInitBytes(const PrFetchBodyInit* init);
PrStringView prFetchBodyInitType(const PrFetchBodyInit* init);

// Returns true for the null body, which a request or a response without a body has.
bool prFetchBodyIsNull(const PrFetchBody* body);

// Returns true once a read consumed the body (fetch/#dom-body-bodyused).
bool prFetchBodyIsUsed(const PrFetchBody* body);

// Consumes the body (fetch/#concept-body-consume-body), and writes its bytes, valid while its request or response
// lives. The null body reads as no bytes, and stays unused. Returns InvalidState for a body that was used, which a
// binding rejects with a TypeError.
PrStatus prFetchBodyConsume(PrFetchBody* body, PrByteView* out);

// ---------------------------------------------------------------------------------------------------------------------
// Request (fetch/#request-class)

// The members of a RequestInit (fetch/#requestinit) that script gave, each with whether it is present, which a binding
// reads in the order of their names. Its headers are a header list that the binding filled from the HeadersInit, of any
// guard. The body is present only if it is neither undefined nor null.
typedef struct PrFetchRequestInit {
    bool hasBody;
    PrFetchBodyInit body;
    bool hasCache;
    PrFetchCache cache;
    bool hasCredentials;
    PrFetchCredentials credentials;
    PrFetchHeaders* PR_NULLABLE headers;
    bool hasIntegrity;
    PrStringView integrity;
    bool hasKeepalive;
    bool keepalive;
    bool hasMethod;
    PrStringView method;                    // a ByteString
    bool hasMode;
    PrFetchMode mode;
    bool hasRedirect;
    PrFetchRedirect redirect;
    bool hasReferrer;
    PrStringView referrer;
    bool hasReferrerPolicy;
    PrFetchReferrerPolicy referrerPolicy;
    bool hasWindow;                         // a window other than null, which no request may have
} PrFetchRequestInit;

// Creates a request (fetch/#dom-request) from `source`, a request whose members it copies, or else from `url`, which
// parses against `baseUrl`, the client's API base URL, and from `init`. A request made from `source` without a body of
// its own takes `source`'s body, which is then used. Returns InvalidData, with `*error` saying why, for what a binding
// throws as a TypeError. The caller holds the request's one reference.
PrStatus prFetchRequestCreate(PrFetchRequest* PR_NULLABLE source, PrStringView url, PrStringView baseUrl,
    const PrFetchRequestInit* PR_NULLABLE init, PrFetchRequest* PR_NULLABLE* PR_NONNULL out, PrStringView* PR_NONNULL error);

// Adds or releases a reference. The last release frees the request.
void prFetchRequestRetain(PrFetchRequest* request);
void prFetchRequestRelease(PrFetchRequest* PR_NULLABLE request);

// The request's members (fetch/#dom-request-method and the others). Its referrer is the empty string for no referrer,
// about:client for the client's, or a URL. Its headers live as long as it does.
PrStringView prFetchRequestUrl(const PrFetchRequest* request);
PrStringView prFetchRequestMethod(const PrFetchRequest* request);
PrFetchHeaders* prFetchRequestHeaders(PrFetchRequest* request);
PrStringView prFetchRequestReferrer(const PrFetchRequest* request);
PrFetchReferrerPolicy prFetchRequestReferrerPolicy(const PrFetchRequest* request);
PrFetchMode prFetchRequestMode(const PrFetchRequest* request);
PrFetchCredentials prFetchRequestCredentials(const PrFetchRequest* request);
PrFetchCache prFetchRequestCache(const PrFetchRequest* request);
PrFetchRedirect prFetchRequestRedirect(const PrFetchRequest* request);
PrStringView prFetchRequestIntegrity(const PrFetchRequest* request);
bool prFetchRequestKeepalive(const PrFetchRequest* request);
PrFetchBody* prFetchRequestBody(PrFetchRequest* request);

// Makes a copy of the request (fetch/#dom-request-clone), with a copy of its headers and its body. Returns InvalidState
// for a request whose body was used.
PrStatus prFetchRequestClone(PrFetchRequest* request, PrFetchRequest* PR_NULLABLE* PR_NONNULL out);

// Writes the request as a client fetches it, initiated by `initiator`, valid while the request lives and its headers do
// not change. A request whose body was used cannot be fetched: returns InvalidState. The fetch consumes the body.
PrStatus prFetchRequestToClient(PrFetchRequest* request, PrFetchInitiator initiator, PrFetchClientRequest* out);

// ---------------------------------------------------------------------------------------------------------------------
// Response (fetch/#response-class)

// The members of a ResponseInit (fetch/#responseinit) that script gave. The status is an unsigned short, and the status
// text a ByteString.
typedef struct PrFetchResponseInit {
    PrFetchHeaders* PR_NULLABLE headers;
    bool hasStatus;
    uint16_t status;
    bool hasStatusText;
    PrStringView statusText;
} PrFetchResponseInit;

// Creates a response (fetch/#dom-response) with `body`, or the null body for null, and `init`, or the defaults for
// null. Returns OutOfRange for a status outside 200 to 599, which a binding throws as a RangeError, and InvalidData,
// with `*error` saying why, for what it throws as a TypeError. The caller holds the response's one reference.
PrStatus prFetchResponseCreate(const PrFetchBodyInit* PR_NULLABLE body, const PrFetchResponseInit* PR_NULLABLE init,
    PrFetchResponse* PR_NULLABLE* PR_NONNULL out, PrStringView* PR_NONNULL error);

// Checks an init's status and status text as fetch/#initialize-a-response does before anything else: returns OutOfRange
// for a status outside 200 to 599, and InvalidData for a status text that is no reason phrase, with `*error` saying
// why. A binding checks them before it fills the init's headers, which may throw too.
PrStatus prFetchResponseInitCheck(const PrFetchResponseInit* PR_NULLABLE init, PrStringView* PR_NONNULL error);

// Creates a network error (fetch/#dom-response-error), whose type is error and whose headers are immutable.
PrFetchResponse* prFetchResponseCreateError(void);

// Creates a redirect to `url`, parsed against `baseUrl`, with `status` (fetch/#dom-response-redirect): its Location
// header names the URL, and its headers are immutable. Returns InvalidData for a URL that does not parse, and
// OutOfRange for a status that is no redirect status, with `*error` saying why. The caller holds the response's one
// reference.
PrStatus prFetchResponseCreateRedirect(PrStringView url, PrStringView baseUrl, uint16_t status,
    PrFetchResponse* PR_NULLABLE* PR_NONNULL out, PrStringView* PR_NONNULL error);

// Creates the response of a fetch's result, which arrived: its headers are immutable, and its body is the null body for
// an opaque response and a null body status (fetch/#null-body-status).
PrFetchResponse* prFetchResponseCreateFromResult(const PrFetchResult* result);

// Adds or releases a reference. The last release frees the response.
void prFetchResponseRetain(PrFetchResponse* response);
void prFetchResponseRelease(PrFetchResponse* PR_NULLABLE response);

// The response's members (fetch/#dom-response-type and the others): its type's name, which is error for a network error
// and default for a response that script made, its URL, the empty string for none, and its status and status text. Its
// headers live as long as it does.
PrStringView prFetchResponseTypeName(const PrFetchResponse* response);
PrStringView prFetchResponseUrl(const PrFetchResponse* response);
uint16_t prFetchResponseStatus(const PrFetchResponse* response);
PrStringView prFetchResponseStatusText(const PrFetchResponse* response);
PrFetchHeaders* prFetchResponseHeaders(PrFetchResponse* response);
PrFetchBody* prFetchResponseBody(PrFetchResponse* response);

// Makes a copy of the response (fetch/#dom-response-clone), with a copy of its headers and its body. Returns
// InvalidState for a response whose body was used.
PrStatus prFetchResponseClone(PrFetchResponse* response, PrFetchResponse* PR_NULLABLE* PR_NONNULL out);

#if defined(__cplusplus)
}
#endif

PR_ASSUME_NONNULL_END
